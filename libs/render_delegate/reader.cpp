//
// SPDX-License-Identifier: Apache-2.0
//

#include <ai.h>
#include <constant_strings.h>
#include <pxr/base/arch/env.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/trace/trace.h>
#include <iostream>
#include <vector>
#include <iostream>
#include <cassert>
#include <pxr/imaging/hd/camera.h>
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hd/engine.h>
#include <pxr/imaging/hd/pluginRenderDelegateUniqueHandle.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/rendererPlugin.h>
#include <pxr/imaging/hd/rendererPluginRegistry.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdRender/tokens.h>
#include "render_delegate.h"
#include "render_pass.h"
#include "utils.h"

#include "rendersettings_utils.h"
PXR_NAMESPACE_USING_DIRECTIVE
#include "api_adapter.h"
#include "reader.h"

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((hydraProcCamera, "/ArnoldHydraProceduralCamera"))
    (renderSettingsSrc)
    (hydraSceneRenderSettingsSrc)

);

// check pxr/imaging/hd/testenv/testHdRenderIndex.cpp
class HdArnoldSyncPass : public HdRenderPass
{
public:
    HdArnoldSyncPass(HdRenderIndex *index,
                              HdRprimCollection const &collection)
        : HdRenderPass(index, collection){}
    virtual ~HdArnoldSyncPass() {}
    void SetCameraPath(const SdfPath &cameraPath) {_cameraPath = cameraPath;} 
    void _Execute(HdRenderPassStateSharedPtr const &renderPassState,
                  TfTokenVector const &renderTags) override {
    }
    SdfPath _cameraPath;
};

class HdArnoldSyncTask final : public HdTask
{
public:
    HdArnoldSyncTask(HdRenderPassSharedPtr const &renderPass)
    : HdTask(SdfPath::EmptyPath())
    , _renderPass(renderPass)
    {
    }

    virtual void Sync(HdSceneDelegate*,
                      HdTaskContext*,
                      HdDirtyBits*) override
    {
        _renderPass->Sync();
    }

    virtual void Prepare(HdTaskContext* ctx,
                         HdRenderIndex* renderIndex) override
    {
    }

    virtual void Execute(HdTaskContext* ctx) override
    {
    }

private:
    HdRenderPassSharedPtr _renderPass;
};

// Subclass the UsdImagingDelegate that we use in our hydra reader,
// so that we can pass it the desired shutter values 
// (which can come from an arnold render camera that is *not* in USD)
class UsdArnoldProcImagingDelegate final : public UsdImagingDelegate
{
public:
    UsdArnoldProcImagingDelegate(HdRenderIndex *parentIndex,
                                SdfPath const& delegateID) : 
                                UsdImagingDelegate(parentIndex, delegateID)
    {
        // We must force "draw modes" to be disabled
        SetUsdDrawModesEnabled(false);
        // Tell the usdImagingDelegate parent class that there 
        // is a camera for sampling. This camera doesn't actually exist,
        // but this field is only used in GetCurrentTimeSamplingInterval
        // in order to get the camera shutter start / end.
        SdfPath fakeCameraPath(_tokens->hydraProcCamera);
        SetCameraForSampling(fakeCameraPath);
    }

    // Set the shutter values, that can possibly come from an arnold camera
    // that doesn't exist in the UsdStage
    void SetShutter(double start, double end)
    {
        _shutterStart = start;
        _shutterEnd = end;
    }
    virtual VtValue GetCameraParamValue(SdfPath const &id, 
                                     TfToken const &paramName) override
    {
        // Override the function GetCameraParamValue, only for the use case
        // where we ask for the shutter range of the "fake" render camera
        if (id.GetToken() == _tokens->hydraProcCamera) {
            // If the requested value is shutter Open / Close, then
            // return the expected value as a VtValue
            if (paramName == HdCameraTokens->shutterOpen)
                return VtValue(_shutterStart);
            
            if (paramName == HdCameraTokens->shutterClose)
                return VtValue(_shutterEnd);
            
            // If we're asking for any other attribute of this fake camera,
            // let's return an empty value
            return VtValue();
        }
        // Fallback to the original function if this isn't the fake camera
        return UsdImagingDelegate::GetCameraParamValue(id, paramName);
    }

#if USD_IMAGING_API_VERSION < 21
     virtual SdfPath GetDataSharingId(SdfPath const& primId) 
     {
         return SdfPath{};
     }
 #endif

private:
    double _shutterStart = 0.;
    double _shutterEnd = 0.;
};

HydraArnoldReader::~HydraArnoldReader() 
{
    // Warn the render delegate that we're deleting it because the reader is being destroyed.
    // At this stage we don't want any AtNode to be deleted, the nodes ownership is now in the Arnold side
    // and here we're just clearing the usd stage. So we tell the render delegate that nodes
    // destruction should be skipped
    if (_renderDelegate)
        GetArnoldRenderDelegate()->EnableNodesDestruction(false);
    if (_imagingDelegate)
        delete _imagingDelegate;

    if (_renderIndex) {
        _renderIndex->RemoveSceneIndex(_sceneIndex);
        delete _renderIndex;
    }
    
    // Delete the render delegate
    _renderDelegate = nullptr;
}

HydraArnoldReader::HydraArnoldReader(AtUniverse *universe, AtNode *procParent) : 
        ProceduralReader(), 
        _purpose(UsdGeomTokens->render), 
        _universe(universe) 
{
    static AtMutex s_renderIndexCreationMutex;
    static AtMutex s_renderDelegateCreationMutex;
#ifdef ENABLE_SCENE_INDEX
    _useSceneIndex = HdArnoldIsSceneIndexEnabled();
#endif

    //
    // Create the render delegate using the plugin system. This allows the correct initialisation of the scene indices in hydra1
    //
    // Determine the actual session mode of the parent render we're expanding into,
    // so that the render delegate knows whether it runs inside a batch or an
    // interactive render. We used to hardcode is_batch=true / session_type=INTERACTIVE
    // here, which was wrong: an interactive Maya render also goes through this
    // procedural path, and reporting it as batch prevented nodes from being properly
    // destroyed on regeneration (naming conflicts). The procedural-specific behavior
    // that relied on these values is now guarded on the procedural_parent instead.
    const AtRenderSession* parentRenderSession = AiUniverseGetRenderSession(_universe);
    const AtSessionMode parentSessionMode =
        parentRenderSession ? AiGetSessionMode(parentRenderSession) : AI_SESSION_INTERACTIVE;
    const bool parentIsBatch = (parentSessionMode == AI_SESSION_BATCH);

    HdRenderSettingsMap settingsMap;
    settingsMap[TfToken("arnold:is_batch")] = VtValue(parentIsBatch);
    settingsMap[TfToken("arnold:context")] = VtValue(TfToken("kick"));
    settingsMap[TfToken("arnold:universe")] = VtValue(static_cast<void*>(_universe));
    settingsMap[TfToken("arnold:session_type")] = VtValue(parentSessionMode);
    settingsMap[TfToken("arnold:procedural_parent")] = VtValue(static_cast<void*>(procParent));
    {
        // We must lock the render delegate creation as if multiple procedurals create HdArnoldRendererPlugin, we end up with a messed up plugin registry.
        std::lock_guard<AtMutex> lock(s_renderDelegateCreationMutex);
        _renderDelegate = HdRendererPluginRegistry::GetInstance().CreateRenderDelegate(TfToken("HdArnoldRendererPlugin"), settingsMap);
    }

    //_renderDelegate = new HdArnoldRenderDelegate(true, TfToken("kick"), _universe, AI_SESSION_INTERACTIVE, procParent);
    if (!_renderDelegate) {
        // This happens when the plugin registry has no information about HdArnoldRendererPlugin,
        // typically when its plugInfo.json can't be found (#2793). We leave the reader without
        // a render index, all the functions below will skip their work.
        AiMsgError(
            "[usd] Could not create the HdArnoldRendererPlugin render delegate. "
            "Make sure its plugInfo.json is in PXR_PLUGINPATH_NAME");
        return;
    }
    {
        std::lock_guard<AtMutex> lock(s_renderIndexCreationMutex);
        _renderIndex = HdRenderIndex::New(GetArnoldRenderDelegate(), HdDriverVector());
    }
    GetArnoldRenderDelegate()->SetReader(this);
    _sceneDelegateId = SdfPath::AbsoluteRootPath();

    if (_useSceneIndex) {
#ifdef ENABLE_SCENE_INDEX
        UsdImagingCreateSceneIndicesInfo info;
        info.displayUnloadedPrimsWithBounds = false;
        info.overridesSceneIndexCallback =
            std::bind(
                &HydraArnoldReader::_AppendOverridesSceneIndices,
                this, std::placeholders::_1);

        const UsdImagingSceneIndices sceneIndices =
            UsdImagingCreateSceneIndices(info);
        
        _stageSceneIndex = sceneIndices.stageSceneIndex;
        _sceneIndex = sceneIndices.finalSceneIndex;

        _sceneIndex = _displayStyleSceneIndex =
            HdsiLegacyDisplayStyleOverrideSceneIndex::New(_sceneIndex);
        // Note: the Arnold renderer scene-index plugins are applied by
        // HdRenderIndex itself (at its terminal scene index) for any delegate
        // with a renderer display name. Applying them again here would run every
        // plugin twice; harmless for filtering plugins but the coordSys plugin
        // adds prims, so a second pass produced a duplicate coordSys camera.
        _renderIndex->InsertSceneIndex(_sceneIndex, _sceneDelegateId);
        _stageSceneIndex->SetTime(UsdTimeCode(_time.frame));
#endif        
    } else {        
        _imagingDelegate = new UsdArnoldProcImagingDelegate(_renderIndex, _sceneDelegateId);
        _imagingDelegate->SetTime(UsdTimeCode(_time.frame));
    }

    const char *debugScene = std::getenv("HDARNOLD_DEBUG_SCENE");
    if (debugScene)
        _debugScene = std::string(debugScene);

}

const std::vector<AtNode *> &HydraArnoldReader::GetNodes() const {
    return _renderDelegate.Get() ? GetArnoldRenderDelegate()->GetProceduralNodes() : _nodes; }

void HydraArnoldReader::SetCameraForSampling(UsdStageRefPtr stage, const SdfPath &cameraPath)
{
    if (_imagingDelegate)
        _imagingDelegate->SetCameraForSampling(cameraPath);
    if (_renderIndex && _stageSceneIndex && stage) {
        UsdGeomCamera cameraPrim(stage->GetPrimAtPath(cameraPath));
        // Initialize with USD's defaults (UsdGeomCamera::GetShutterOpenAttr() / CloseAttr()
        // default to 0). UsdAttribute::Get() returns false when the attribute has no
        // authored or fallback value, and in that case leaves these locals uninitialized.
        double shutterOpen = 0.0;
        double shutterClose = 0.0;
        UsdTimeCode timeCode = _stageSceneIndex->GetTime();
        if (cameraPrim) {
            cameraPrim.GetShutterOpenAttr().Get<double>(&shutterOpen, timeCode);
            cameraPrim.GetShutterCloseAttr().Get<double>(&shutterClose, timeCode);
            _shutter = GfVec2f(shutterOpen, shutterClose);
        }
    }
}

void HydraArnoldReader::ReadStage(UsdStageRefPtr stage,
                                const std::string &path)
{
    HdArnoldRenderDelegate *arnoldRenderDelegate = GetArnoldRenderDelegate();
    if (arnoldRenderDelegate == 0)
        return;
    AiProfileBlock("hydra_proc:read_stage"); 
    TRACE_FUNCTION();
    if (stage == nullptr) {
        AiMsgError("[usd] Unable to create USD stage from %s", _filename.c_str());
        return;
    }
    
    // if we have a procedural parent, we want to skip certain kind of prims
    int procMask = (arnoldRenderDelegate->GetProceduralParent()) ?
        (AI_NODE_CAMERA | AI_NODE_LIGHT | AI_NODE_SHAPE | AI_NODE_SHADER | AI_NODE_OPERATOR)
        : AI_NODE_ALL;
        
    arnoldRenderDelegate->SetMask(procMask);
    if (arnoldRenderDelegate->GetProceduralParent())
        arnoldRenderDelegate->SetNodeId(_id);

    AtNode *universeCamera = AiUniverseGetCamera(_universe);
    _renderCameraPath = SdfPath();

    // Find the camera as its motion blur values influence how hydra generates the geometry
    if (!arnoldRenderDelegate->GetProceduralParent()) {
        if (universeCamera) {
            UsdPrim cameraPrim = stage->GetPrimAtPath(SdfPath(AiNodeGetName(universeCamera)));
            if (cameraPrim)
                _renderCameraPath = SdfPath(cameraPrim.GetPath());
        }

        // Unlike UsdArnoldReader, this isn't gated on the AI_NODE_OPTIONS mask: the mask given to SetMask() is
        // overwritten with AI_NODE_ALL above when there's no procedural parent, and the delegate has no getter for it.
        ReadStageUpAxis(stage, _universe);

        {
            TRACE_SCOPE("ChooseRenderSettings");
            ChooseRenderSettings(stage, _renderSettings, _time);
        }

        if (!_renderSettings.empty()) {
            TRACE_SCOPE("ReadRenderSettings");
            // Sets the default parameters on the Arnold option node (AA_samples, GI_diffuse_depth, ...)
            SetArnoldDefaultOptions(_universe);
            // We want to use the RenderSetting hydra prim only if we use the scene index system
            if (_useSceneIndex) {
                // TODO set metadata only if it it not already set
                VtValue val(_tokens->hydraSceneRenderSettingsSrc);
                // Tell the arnold render delegate to use the hydra render settings
                arnoldRenderDelegate->SetRenderSetting(_tokens->renderSettingsSrc, val);
                stage->SetMetadata(UsdRenderTokens->renderSettingsPrimPath, _renderSettings);
            } else {
                UsdPrim renderSettingsPrim = stage->GetPrimAtPath(SdfPath(_renderSettings));
                ReadRenderSettings(renderSettingsPrim, arnoldRenderDelegate->GetAPIAdapter(), this, _time, _universe, _renderCameraPath);
            }
        }
    } 

    if (arnoldRenderDelegate->GetProceduralParent() && universeCamera != nullptr) {
        // When we render this through a procedural, there is no camera prim
        // as it is not in the usd file. We need to pass the render camera's shutter
        // range to our custom imaging delegate
        double shutter_start = AiNodeGetFlt(universeCamera, str::shutter_start);
        double shutter_end = AiNodeGetFlt(universeCamera, str::shutter_end);
        
        if (_imagingDelegate)
            _imagingDelegate->SetShutter(shutter_start, shutter_end);

        _shutter = {static_cast<float>(shutter_start), static_cast<float>(shutter_end)};
    } else {
        if (!_renderCameraPath.IsEmpty()) {
            SetCameraForSampling(stage, _renderCameraPath);
        } else {
            // Use the first camera available
            for (const auto &it: stage->Traverse()) {
                if (it.IsA<UsdGeomCamera>()) {
                    UsdPrim cameraPrim = it;
                    _renderCameraPath = cameraPrim.GetPath();
                    SetCameraForSampling(stage, _renderCameraPath);
                    break;
                }
            }
        }
    }
    
    // Populates the rootPrim in the HdRenderIndex.
    // This creates the arnold nodes, but they don't contain any data
    SdfPath rootPath = (path.empty()) ? SdfPath::AbsoluteRootPath() : SdfPath(path.c_str());
    UsdPrim rootPrim = stage->GetPrimAtPath(rootPath);

    {
		TRACE_SCOPE("Populate/SetStage");
		// We want to render the purpose that this reader was assigned to.
		// We also support the purposes "default" and "geometry" that are always rendered
		// so we don't need to provide it here
		TfTokenVector purpose;
		purpose.push_back(_purpose);
		arnoldRenderDelegate->SetRenderTags(purpose);

		// This will return a "hidden" render tag if a primitive is of a disabled type
		if (_imagingDelegate) {
			_imagingDelegate->SetDisplayRender(_purpose == UsdGeomTokens->render);
			_imagingDelegate->SetDisplayProxy(_purpose == UsdGeomTokens->proxy);
			_imagingDelegate->SetDisplayGuides(_purpose == UsdGeomTokens->guide);
		}

		if (_useSceneIndex) {
			if (!path.empty()) {
				UsdStagePopulationMask mask({SdfPath(path)});
				stage->SetPopulationMask(mask);
			}
			_stageSceneIndex->SetStage(stage);
		} else {
			SdfPathVector _excludedPrimPaths; // excluding nothing
			_imagingDelegate->Populate(rootPrim, _excludedPrimPaths);
		}
		if (!path.empty() && !_useSceneIndex) {
			UsdGeomXformCache xformCache(_imagingDelegate->GetTime());
			const GfMatrix4d xf = xformCache.GetLocalToWorldTransform(rootPrim);
			_imagingDelegate->SetRootTransform(xf);
		}
    } // end TRACE_SCOPE("Populate/SetStage")
    
    // Not sure about the meaning of collection geometry -- should that be extended ?
    _collection = HdRprimCollection (HdTokens->geometry, HdReprSelector(HdReprTokens->hull));
    _syncPass = HdRenderPassSharedPtr(new HdArnoldSyncPass(_renderIndex, _collection));
    
    if (_imagingDelegate) {
        GfInterval timeInterval = _imagingDelegate->GetCurrentTimeSamplingInterval();
        UsdTimeCode time = _imagingDelegate->GetTime();
        _shutter = GfVec2f(timeInterval.GetMin(),timeInterval.GetMax());
        if (!time.IsDefault()) {
            _shutter -= GfVec2f(time.GetValue());
        }
    }
    // Update the shutter so that SyncAll translates nodes with the correct shutter #1994
    static_cast<HdArnoldRenderParam*>(arnoldRenderDelegate->GetRenderParam())->UpdateShutter(_shutter);
    if (_tasks.empty())
        _tasks.push_back(std::make_shared<HdArnoldSyncTask>(_syncPass));
    // SdfPathVector root;
    // root.push_back(SdfPath("/"));
    // collection.SetRootPaths(root);
    {
        TRACE_SCOPE("SyncAll");
        _renderIndex->SyncAll(&_tasks, &_taskContext);
    }
    {
        TRACE_SCOPE("ProcessConnections");
        arnoldRenderDelegate->ProcessConnections();
    }
        
    // The scene might not be up to date, because of light links, etc, that were generated during the first sync.
    _SyncPendingChanges(arnoldRenderDelegate);

#ifndef ENABLE_SHARED_ARRAYS
    // If we're not doing an interactive render, we want to destroy the render delegate in order to release
    // the usd stage.
    // However, if shared arrays are enabled, we shouldn't destroy anything until the render finishes
    if (!_interactive) {
        // At this stage we don't want any AtNode to be deleted, the nodes ownership is now in the Arnold side
        // and here we're just clearing the usd stage. So we tell the render delegate that nodes
        // destruction should be skipped
        arnoldRenderDelegate->EnableNodesDestruction(false);

        if (_imagingDelegate) {
            delete _imagingDelegate;
            _imagingDelegate = nullptr;
        }
        if (_renderIndex) {
            _renderIndex->RemoveSceneIndex(_sceneIndex);
            delete _renderIndex;
            _renderIndex = nullptr;
        }
        // The reader is now kept until the procedural is destroyed, so release everything
        // that references the render index or the usd stage (the stage scene index holds it)
        _tasks.clear();
        _syncPass.reset();
        _rootOverridesSceneIndex.Reset();
        _lightPruningSceneIndex.Reset();
        _materialPruningSceneIndex.Reset();
#ifdef ENABLE_SCENE_INDEX
        _sceneGlobalsSceneIndex.Reset();
#endif
        _displayStyleSceneIndex.Reset();
        _sceneIndex.Reset();
        _stageSceneIndex.Reset();

        // Copy the render delegate list of nodes to the reader
        // so that it can be passed through procedural_get_nodes
        arnoldRenderDelegate->SwapProceduralNodes(_nodes);
        
        _renderDelegate = nullptr;
    }
#endif

    if (!_debugScene.empty())
        WriteDebugScene();
}
void HydraArnoldReader::SetFrame(float frame) {    

    if (frame == _time.frame)
        return;
    _time.frame = frame;
    if (_useSceneIndex) {
        if (_stageSceneIndex)
            _stageSceneIndex->SetTime(UsdTimeCode(frame));
    } else if (_imagingDelegate) {
        _imagingDelegate->SetTime(UsdTimeCode(frame));
    }
}
void HydraArnoldReader::SetMotionBlur(bool motionBlur, float motionStart , float motionEnd ) {}
void HydraArnoldReader::SetConvertPrimitives(bool b) {}
void HydraArnoldReader::SetMask(int m) {
    if (HdArnoldRenderDelegate *arnoldRenderDelegate = GetArnoldRenderDelegate())
        arnoldRenderDelegate->SetMask(m);
}
void HydraArnoldReader::SetPurpose(const std::string &p) { _purpose = TfToken(p.c_str()); }
void HydraArnoldReader::SetId(unsigned int id) { _id = id; }
void HydraArnoldReader::SetRenderSettings(const std::string &renderSettings) {_renderSettings = renderSettings;}
void HydraArnoldReader::SetRenderPass(const std::string &renderPass) {
#ifdef ENABLE_SCENE_INDEX
    if (_sceneGlobalsSceneIndex) {
        SdfPath renderPassPrimPath(renderPass);
        if (!renderPassPrimPath.IsEmpty()) {
            _sceneGlobalsSceneIndex->SetActiveRenderPassPrimPath(renderPassPrimPath);
        }
    }
#endif
}

void HydraArnoldReader::Update()
{
    // The render index was released at the end of ReadStage (non-interactive reader),
    // there is nothing we can update anymore
    if (_renderIndex == nullptr)
        return;
    HdArnoldRenderDelegate *arnoldRenderDelegate = GetArnoldRenderDelegate();
    if (arnoldRenderDelegate == nullptr || _renderIndex == nullptr)
        return;
    if (_useSceneIndex) {
#ifdef ENABLE_SCENE_INDEX
        _stageSceneIndex->ApplyPendingUpdates();
#endif
    }
    else
        _imagingDelegate->ApplyPendingUpdates();        

    // Dirty the prims that depend on changes made outside of a sync (e.g. instancers dirtied by a frame change),
    // so that the sync below translates them. Its result doesn't matter, the sync always runs.
    arnoldRenderDelegate->HasPendingChanges(_renderIndex, _renderCameraPath, _shutter);
    _renderIndex->SyncAll(&_tasks, &_taskContext);
    // Connections may have been made as part of the sync pass, so we need to process them
    // again to make sure that the nodes are up to date. (#2269)
    arnoldRenderDelegate->ProcessConnections();
    // As in ReadStage, the sync may have changed light links or mesh lights, which are only applied
    // to the shapes by HasPendingChanges and another sync. Without this, these changes would only
    // be applied at the next update, and the shapes could still reference destroyed lights (#2822).
    _SyncPendingChanges(arnoldRenderDelegate);
}

void HydraArnoldReader::_SyncPendingChanges(HdArnoldRenderDelegate *arnoldRenderDelegate)
{
    TRACE_SCOPE("PendingChanges");
    // HasPendingChanges updates the dirty bits for a resync, as in our hydra render pass. The changes usually settle
    // after one or two more syncs; the cap avoids hanging the host on changes that never settle, since Update runs
    // at every procedural_update.
    constexpr int maxSyncs = 8;
    int numSyncs = 0;
    while (arnoldRenderDelegate->HasPendingChanges(_renderIndex, _renderCameraPath, _shutter)) {
        if (numSyncs++ == maxSyncs) {
            AiMsgWarning("[usd] The hydra scene still has pending changes after %d syncs, some changes might not "
                         "be applied", maxSyncs);
            break;
        }
        _renderIndex->SyncAll(&_tasks, &_taskContext);
        arnoldRenderDelegate->ProcessConnections();
    }
}

void HydraArnoldReader::WriteDebugScene() const
{
    if (_debugScene.empty())
        return;
    
    AiMsgWarning("Saving debug arnold scene as \"%s\"", _debugScene.c_str());
    AtParamValueMap* params = AiParamValueMap();
    AiParamValueMapSetBool(params, str::binary, false);
    AiSceneWrite(_universe, AtString(_debugScene.c_str()), params);
    AiParamValueMapDestroy(params);
}


#ifdef ENABLE_SCENE_INDEX

HdSceneIndexBaseRefPtr
HydraArnoldReader::_AppendOverridesSceneIndices(
    HdSceneIndexBaseRefPtr const &inputScene)
{
    static AtMutex s_appendOverridesSceneIndices;
    std::lock_guard<AtMutex> lock(s_appendOverridesSceneIndices);
    HdSceneIndexBaseRefPtr sceneIndex = inputScene;

    static HdContainerDataSourceHandle const materialPruningInputArgs =
        HdRetainedContainerDataSource::New(
            HdsiPrimTypePruningSceneIndexTokens->primTypes,
            HdRetainedTypedSampledDataSource<TfTokenVector>::New(
                { HdPrimTypeTokens->material }),
            HdsiPrimTypePruningSceneIndexTokens->bindingToken,
            HdRetainedTypedSampledDataSource<TfToken>::New(
                HdMaterialBindingsSchema::GetSchemaToken()));
    // Note: coordSys prims (needed for named coordinate spaces) are added by the
    // Arnold renderer scene-index plugin (HdArnoldCoordSysSceneIndexPlugin,
    // applied below via AppendSceneIndicesForRenderer), so that every Hydra host
    // gets them, not just the procedural.

    // Add a SceneGlobals scene index that we can use to set the render pass, render settings
    // shutter, frame, etc.
    sceneIndex = _sceneGlobalsSceneIndex =
        HdsiSceneGlobalsSceneIndex::New(sceneIndex);

    // Prune scene materials prior to flattening inherited
    // materials bindings and resolving material bindings
    sceneIndex = _materialPruningSceneIndex =
        HdsiPrimTypePruningSceneIndex::New(
            sceneIndex, materialPruningInputArgs);

    static HdContainerDataSourceHandle const lightPruningInputArgs =
        HdRetainedContainerDataSource::New(
            HdsiPrimTypePruningSceneIndexTokens->primTypes,
            HdRetainedTypedSampledDataSource<TfTokenVector>::New(
                HdLightPrimTypeTokens()),
            HdsiPrimTypePruningSceneIndexTokens->doNotPruneNonPrimPaths,
            HdRetainedTypedSampledDataSource<bool>::New(
                false));

    sceneIndex = _lightPruningSceneIndex =
        HdsiPrimTypePruningSceneIndex::New(
            sceneIndex, lightPruningInputArgs);

    sceneIndex = _rootOverridesSceneIndex =
        UsdImagingRootOverridesSceneIndex::New(sceneIndex);
    return sceneIndex;
}
#endif
