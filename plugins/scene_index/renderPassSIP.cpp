// Copyright 2024 Pixar
//
// Licensed under the terms set forth in the LICENSE.txt file available at
// https://openusd.org/license.

// This is a modified version of hdprman render pass scene index plugin

#include "renderPassSIP.h"

#ifdef ENABLE_SCENE_INDEX
#include "constant_strings.h"
#include <pxr/base/tf/smallVector.h>
#include <pxr/base/trace/trace.h>
#include <pxr/imaging/hd/collectionSchema.h>
#include <pxr/imaging/hd/collectionsSchema.h>
#include <pxr/imaging/hd/containerDataSourceEditor.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/dependenciesSchema.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderPassSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/sceneGlobalsSchema.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/sceneIndexPrimView.h>
#include <pxr/imaging/hd/schema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/version.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hdsi/utils.h>

PXR_NAMESPACE_OPEN_SCOPE
// clang-format off
TF_DEFINE_PRIVATE_TOKENS(
    _tokens, 
    (renderVisibility)
    (cameraVisibility)
    (matte)
    (prune)
    ((sceneIndexPluginName, "HdArnoldRenderPassSceneIndexPlugin"))
);
// clang-format on

/* static */
HdArnoldRenderPassSceneIndexRefPtr HdArnoldRenderPassSceneIndex::New(const HdSceneIndexBaseRefPtr &inputSceneIndex)
{
    return TfCreateRefPtr(new HdArnoldRenderPassSceneIndex(inputSceneIndex));
}

HdArnoldRenderPassSceneIndex::HdArnoldRenderPassSceneIndex(const HdSceneIndexBaseRefPtr &inputSceneIndex)
    : HdSingleInputFilteringSceneIndexBase(inputSceneIndex)
{
    SetDisplayName("Arnold: render passes");
}

static bool _IsGeometryType(const TfToken &primType)
{
    // Additional gprim types supported by HdPrman, beyond those in
    // HdPrimTypeIsGprim().
    static const TfTokenVector extraGeomTypes = {
        HdPrimTypeTokens->cone, HdPrimTypeTokens->cylinder, HdPrimTypeTokens->sphere};
    return HdPrimTypeIsGprim(primType) ||
           std::find(extraGeomTypes.begin(), extraGeomTypes.end(), primType) != extraGeomTypes.end();
}

// Returns true if the renderVisibility rules apply to this prim type.
static bool _ShouldApplyPassVisibility(const TfToken &primType)
{
    return _IsGeometryType(primType) || HdPrimTypeIsLight(primType) || primType == HdPrimTypeTokens->lightFilter;
}

static bool _IsVisible(const HdContainerDataSourceHandle &primSource)
{
    if (const auto visSchema = HdVisibilitySchema::GetFromParent(primSource)) {
        if (const HdBoolDataSourceHandle visDs = visSchema.GetVisibility()) {
            return visDs->GetTypedValue(0.0f);
        }
    }
    return true;
}

static bool _IsVisibleToCamera(const HdContainerDataSourceHandle &primSource)
{
    if (const HdPrimvarsSchema primvarsSchema = HdPrimvarsSchema::GetFromParent(primSource)) {
        // TODO: we should also check the arnold:visibility parameter
        if (HdPrimvarSchema primvarSchema = primvarsSchema.GetPrimvar(str::t_visibilityCamera)) {
            if (const auto sampledDataSource = primvarSchema.GetPrimvarValue()) {
                const VtValue value = sampledDataSource->GetValue(0);
                if (!value.IsEmpty()) {
                    if (value.IsHolding<VtArray<bool>>()) {
                        return value.UncheckedGet<bool>();
                    }
                }
            }
        }
    }
    return true;
}

bool HdArnoldRenderPassSceneIndex::_RenderPassState::DoesOverrideMatte(
    SdfPath const &primPath, HdSceneIndexPrim const &prim) const
{
    return matteEval && _IsGeometryType(prim.primType) && matteEval->Match(primPath);
}

bool HdArnoldRenderPassSceneIndex::_RenderPassState::DoesOverrideVis(
    SdfPath const &primPath, HdSceneIndexPrim const &prim) const
{
    return renderVisEval && _ShouldApplyPassVisibility(prim.primType) && !renderVisEval->Match(primPath) &&
           _IsVisible(prim.dataSource);
}

bool HdArnoldRenderPassSceneIndex::_RenderPassState::DoesOverrideCameraVis(
    SdfPath const &primPath, HdSceneIndexPrim const &prim) const
{
    return cameraVisEval && _ShouldApplyPassVisibility(prim.primType) && !cameraVisEval->Match(primPath) &&
           _IsVisibleToCamera(prim.dataSource);
}

bool HdArnoldRenderPassSceneIndex::_RenderPassState::DoesPrune(SdfPath const &primPath) const
{
    return pruneEval && pruneEval->Match(primPath);
}

// The prototypes of native instances are an internal detail of instancing: render pass
// collections cannot target them, so pass rules are applied per instance on the instancer
// instead (see GetRenderVisPerInstance). Native instancers are identified by their
// instanceLocations.
// Point instancer prototypes are also instancedBy their instancer, but they are authored
// prims that collections can target, and the point instancer has no instanceLocations to
// filter, so the pass rules are still applied to them. Unless the point instancer is itself
// inside a native instance prototype: its prototypes are then under the native prototype
// too, so the instancedBy chain is followed up to a native instancer.
static bool _IsInNativeInstancePrototype(
    HdSceneIndexBase const &inputSceneIndex, HdContainerDataSourceHandle const &primDataSource, int depth = 0)
{
    // Guard against instancedBy cycles in malformed scenes.
    constexpr int maxDepth = 32;
    if (depth > maxDepth) {
        return false;
    }
    // The instancedBy schema can be present on prims that are not instanced, so
    // we also need to check that it holds a non-empty list of paths.
    const HdInstancedBySchema instancedBy = HdInstancedBySchema::GetFromParent(primDataSource);
    if (!instancedBy) {
        return false;
    }
    const HdPathArrayDataSourceHandle pathsDs = instancedBy.GetPaths();
    if (!pathsDs) {
        return false;
    }
    for (const SdfPath &instancerPath : pathsDs->GetTypedValue(0.0f)) {
        const HdSceneIndexPrim instancer = inputSceneIndex.GetPrim(instancerPath);
        const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(instancer.dataSource);
        if (topology) {
            if (const HdPathArrayDataSourceHandle locationsDs = topology.GetInstanceLocations()) {
                if (!locationsDs->GetTypedValue(0.0f).empty()) {
                    return true;
                }
            }
        }
        // A point instancer inside a native instance prototype is instancedBy the native instancer.
        if (_IsInNativeInstancePrototype(inputSceneIndex, instancer.dataSource, depth + 1)) {
            return true;
        }
    }
    return false;
}

VtArray<bool> HdArnoldRenderPassSceneIndex::_RenderPassState::GetRenderVisPerInstance(
    HdSceneIndexPrim const &prim) const
{
    if (!renderVisEval || prim.primType != HdPrimTypeTokens->instancer) {
        return {};
    }
    const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(prim.dataSource);
    if (!topology) {
        return {};
    }
    const HdPathArrayDataSourceHandle locationsDs = topology.GetInstanceLocations();
    if (!locationsDs) {
        return {};
    }
    const VtArray<SdfPath> locations = locationsDs->GetTypedValue(0.0f);
    if (locations.empty()) {
        return {};
    }
    VtArray<bool> existingMask;
    if (const HdBoolArrayDataSourceHandle maskDs = topology.GetMask()) {
        existingMask = maskDs->GetTypedValue(0.0f);
    }
    // An empty mask means all instances are enabled.
    VtArray<bool> mask = existingMask.size() == locations.size() ? existingMask : VtArray<bool>(locations.size(), true);
    bool modified = false;
    for (size_t i = 0; i < locations.size(); ++i) {
        if (mask[i] && !renderVisEval->Match(locations[i])) {
            mask[i] = false;
            modified = true;
        }
    }
    return modified ? mask : VtArray<bool>();
}

class HdArnoldRenderPassSceneIndex::_InstancerDataSource : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(_InstancerDataSource);

    TfTokenVector GetNames() override { return _prim.dataSource->GetNames(); }

    HdDataSourceBaseHandle Get(const TfToken &name) override
    {
        HdDataSourceBaseHandle result = _prim.dataSource->Get(name);
        if (name != HdInstancerTopologySchema::GetSchemaToken() || !_sceneIndex) {
            return result;
        }
        // The pass state is read when the topology is requested. When it changes,
        // _UpdateActiveRenderPassState dirties the instancer topology.
        const VtArray<bool> renderVisPerInstance = _sceneIndex->_activeRenderPass.GetRenderVisPerInstance(_prim);
        if (renderVisPerInstance.empty()) {
            return result;
        }
        return HdOverlayContainerDataSource::New(
            HdInstancerTopologySchema::Builder()
                .SetMask(HdRetainedTypedSampledDataSource<VtArray<bool>>::New(renderVisPerInstance))
                .Build(),
            HdContainerDataSource::Cast(result));
    }

private:
    _InstancerDataSource(HdArnoldRenderPassSceneIndexConstPtr const &sceneIndex, HdSceneIndexPrim const &prim)
        : _sceneIndex(sceneIndex), _prim(prim)
    {
    }

    // Weak pointer: the data source can outlive the scene index.
    const HdArnoldRenderPassSceneIndexConstPtr _sceneIndex;
    const HdSceneIndexPrim _prim;
};

HdSceneIndexPrim HdArnoldRenderPassSceneIndex::GetPrim(const SdfPath &primPath) const
{
    // Pruning
    //
    // Note that we also apply pruning in GetChildPrimPaths(), but
    // this ensures that even if a downstream scene index asks
    // for a pruned path, it will remain pruned.
    if (_activeRenderPass.DoesPrune(primPath)) {
        return HdSceneIndexPrim();
    }

    HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(primPath);

    // If no render pass is active, do nothing.
    if (_activeRenderPass.renderPassPath.IsEmpty()) {
        return prim;
    }

    // Do not apply render pass rules to the prims of native instance prototypes.
    if (_IsInNativeInstancePrototype(*_GetInputSceneIndex(), prim.dataSource)) {
        return prim;
    }

    // Temp storage for overriding primvars.
    TfSmallVector<TfToken, 2> primvarNames;
    TfSmallVector<HdDataSourceBaseHandle, 2> primvarVals;

    // Render Visibility -> HdVisibilitySchema
    //
    // Renderable prims that are visible in the upstream scene index,
    // but excluded from the pass renderVisibility collection, get their
    // visibility overriden to 0.
    //
    if (_activeRenderPass.DoesOverrideVis(primPath, prim)) {
        static const HdContainerDataSourceHandle invisDs = HdRetainedContainerDataSource::New(
            HdVisibilitySchema::GetSchemaToken(),
            HdVisibilitySchema::Builder().SetVisibility(HdRetainedTypedSampledDataSource<bool>::New(0)).Build());
        prim.dataSource = HdOverlayContainerDataSource::New(invisDs, prim.dataSource);
    }

    // Instancer Render Visibility -> HdInstancerTopologySchema mask
    //
    // The renderVisibility collection is matched against each instance location
    // and the instances that are excluded are masked out. The mask is computed
    // lazily, only when the instancer topology is requested.
    //
    if (prim.primType == HdPrimTypeTokens->instancer && prim.dataSource) {
        prim.dataSource = _InstancerDataSource::New(TfCreateWeakPtr(this), prim);
    }

    // Camera Visibility -> arnold:visibility:camera
    //
    // Renderable prims that are camera-visible in the upstream scene index,
    // but excluded from the pass cameraVisibility collection
    //
    // TODO: Since we have also the arnold:visibility parameter, we should merge visibility:camera with visibility 
    if (_activeRenderPass.DoesOverrideCameraVis(primPath, prim)) {
        static const HdContainerDataSourceHandle cameraInvisDs =
            HdPrimvarSchema::Builder()
                .SetPrimvarValue(HdRetainedTypedSampledDataSource<bool>::New(false))
                .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                .Build();
        primvarNames.push_back(str::t_visibilityCamera);
        primvarVals.push_back(cameraInvisDs);
    }

    // Matte -> arnold:matte
    // If the matte pattern matches this prim, set arnold:matte=1.
    // Matte only applies to geometry types.
    if (_activeRenderPass.DoesOverrideMatte(primPath, prim)) {
        static const HdContainerDataSourceHandle matteDs =
            HdPrimvarSchema::Builder()
                .SetPrimvarValue(HdRetainedTypedSampledDataSource<bool>::New(true))
                .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->constant))
                .Build();
        primvarNames.push_back(str::t_arnold_matte);
        primvarVals.push_back(matteDs);
    }

    // Apply any accumulated primvar overrides.
    if (!primvarNames.empty()) {
        prim.dataSource = HdOverlayContainerDataSource::New(
            HdRetainedContainerDataSource::New(
                HdPrimvarsSchema::GetSchemaToken(),
                HdPrimvarsSchema::BuildRetained(primvarNames.size(), primvarNames.data(), primvarVals.data())),
            prim.dataSource);
    }

    return prim;
}

SdfPathVector HdArnoldRenderPassSceneIndex::GetChildPrimPaths(const SdfPath &primPath) const
{
    if (_activeRenderPass.pruneEval) {
        SdfPathVector childPathVec = _GetInputSceneIndex()->GetChildPrimPaths(primPath);
        HdsiUtilsRemovePrunedChildren(primPath, *_activeRenderPass.pruneEval, &childPathVec);
        return childPathVec;
    } else {
        return _GetInputSceneIndex()->GetChildPrimPaths(primPath);
    }
}

/*

General notes on change processing and invalidation:

- Rather than lazily evaluate the active render pass state,
  and be prepared to do so from multiple caller threads, we
  instead greedily set up the active render pass state.
  Though greedy, this is a small amount of computation,
  and only triggered on changes to two specific scene locations:
  the root scope where HdSceneGlobalsSchema lives, and the
  scope where the designated active render pass lives.

- The list of entries for prims added, dirtied, or removed
  must be filtered against the active render pass prune collection.

- The list of entries for prims added, dirtied, or removed
  can imply changes to which render pass is active, or to the
  contents of the active render pass.  In either case, if the
  effective render pass state changes, downstream observers
  must be notified about the effects.

*/

// Helper to scan an entry vector for an entry that
// could affect the active render pass.
template <typename ENTRIES>
inline static bool _EntryCouldAffectPass(const ENTRIES &entries, SdfPath const &activeRenderPassPath)
{
    for (const auto &entry : entries) {
        // The prim at the root path contains the HdSceneGlobalsSchema.
        // The prim at the render pass path controls its behavior.
        if (entry.primPath.IsAbsoluteRootPath() || entry.primPath == activeRenderPassPath) {
            return true;
        }
    }
    return false;
}

// Helper to apply pruning to an entry list.
// Returns true if any pruning was applied, putting surviving entries
// into *postPruneEntries.
template <typename ENTRIES>
inline static bool _PruneEntries(
    std::optional<HdCollectionExpressionEvaluator> &pruneEval, const ENTRIES &entries, ENTRIES *postPruneEntries)
{
    if (!pruneEval) {
        // No pruning active.
        return false;
    }
    // Pre-pass to see if any prune applies to the list.
    bool foundEntryToPrune = false;
    for (const auto &entry : entries) {
        if (pruneEval->Match(entry.primPath)) {
            foundEntryToPrune = true;
            break;
        }
    }
    if (!foundEntryToPrune) {
        // No entries to prune.
        return false;
    } else {
        // Prune matching entries.
        for (const auto &entry : entries) {
            if (!pruneEval->Match(entry.primPath)) {
                // Accumulate survivors.
                postPruneEntries->push_back(entry);
            }
        }
        return true;
    }
}

void HdArnoldRenderPassSceneIndex::_PrimsAdded(
    const HdSceneIndexBase &sender, const HdSceneIndexObserver::AddedPrimEntries &entries)
{
    HdSceneIndexObserver::AddedPrimEntries extraAddedEntries;
    HdSceneIndexObserver::DirtiedPrimEntries extraDirtyEntries;
    HdSceneIndexObserver::RemovedPrimEntries extraRemovedEntries;

    // Check if any entry could affect the active render pass.
    if (_EntryCouldAffectPass(entries, _activeRenderPass.renderPassPath)) {
        _UpdateActiveRenderPassState(&extraAddedEntries, &extraDirtyEntries, &extraRemovedEntries);
    }

    // Filter entries against any active render pass prune collection.
    if (!_PruneEntries(_activeRenderPass.pruneEval, entries, &extraAddedEntries)) {
        _SendPrimsAdded(entries);
    }

    _SendPrimsAdded(extraAddedEntries);
    _SendPrimsRemoved(extraRemovedEntries);
    _SendPrimsDirtied(extraDirtyEntries);
}

void HdArnoldRenderPassSceneIndex::_PrimsRemoved(
    const HdSceneIndexBase &sender, const HdSceneIndexObserver::RemovedPrimEntries &entries)
{
    HdSceneIndexObserver::AddedPrimEntries extraAddedEntries;
    HdSceneIndexObserver::DirtiedPrimEntries extraDirtyEntries;
    HdSceneIndexObserver::RemovedPrimEntries extraRemovedEntries;

    // Check if any entry could affect the active render pass.
    if (_EntryCouldAffectPass(entries, _activeRenderPass.renderPassPath)) {
        _UpdateActiveRenderPassState(&extraAddedEntries, &extraDirtyEntries, &extraRemovedEntries);
    }

    // Filter entries against any active render pass prune collection.
    if (!_PruneEntries(_activeRenderPass.pruneEval, entries, &extraRemovedEntries)) {
        _SendPrimsRemoved(entries);
    }

    _SendPrimsAdded(extraAddedEntries);
    _SendPrimsRemoved(extraRemovedEntries);
    _SendPrimsDirtied(extraDirtyEntries);
}

void HdArnoldRenderPassSceneIndex::_PrimsDirtied(
    const HdSceneIndexBase &sender, const HdSceneIndexObserver::DirtiedPrimEntries &entries)
{
    HdSceneIndexObserver::AddedPrimEntries extraAddedEntries;
    HdSceneIndexObserver::DirtiedPrimEntries extraDirtyEntries;
    HdSceneIndexObserver::RemovedPrimEntries extraRemovedEntries;

    // Check if any entry could affect the active render pass.
    if (_EntryCouldAffectPass(entries, _activeRenderPass.renderPassPath)) {
        _UpdateActiveRenderPassState(&extraAddedEntries, &extraDirtyEntries, &extraRemovedEntries);
    }

    // Filter entries against any active render pass prune collection.
    if (!_PruneEntries(_activeRenderPass.pruneEval, entries, &extraDirtyEntries)) {
        _SendPrimsDirtied(entries);
    }

    _SendPrimsAdded(extraAddedEntries);
    _SendPrimsRemoved(extraRemovedEntries);
    _SendPrimsDirtied(extraDirtyEntries);
}

HdArnoldRenderPassSceneIndex::~HdArnoldRenderPassSceneIndex() = default;

// Helper method to compile a collection evaluator.
static void _CompileCollection(
    HdCollectionsSchema &collections, TfToken const &collectionName, HdSceneIndexBaseRefPtr const &sceneIndex,
    SdfPathExpression *expr, std::optional<HdCollectionExpressionEvaluator> *eval)
{
    if (HdCollectionSchema collection = collections.GetCollection(collectionName)) {
        if (HdPathExpressionDataSourceHandle pathExprDs = collection.GetMembershipExpression()) {
            *expr = pathExprDs->GetTypedValue(0.0);
            if (!expr->IsEmpty()) {
                *eval = HdCollectionExpressionEvaluator(sceneIndex, *expr);
            }
        }
    }
}

void HdArnoldRenderPassSceneIndex::_UpdateActiveRenderPassState(
    HdSceneIndexObserver::AddedPrimEntries *addedEntries, HdSceneIndexObserver::DirtiedPrimEntries *dirtyEntries,
    HdSceneIndexObserver::RemovedPrimEntries *removedEntries)
{
    TRACE_FUNCTION();

    // Swap out the prior pass state to compare against.
    _RenderPassState &state = _activeRenderPass;
    _RenderPassState priorState;
    std::swap(state, priorState);

    // Check upstream scene index for an active render pass.
    HdSceneIndexBaseRefPtr inputSceneIndex = _GetInputSceneIndex();
    HdSceneGlobalsSchema globals = HdSceneGlobalsSchema::GetFromSceneIndex(inputSceneIndex);
    if (HdPathDataSourceHandle pathDs = globals.GetActiveRenderPassPrim()) {
        state.renderPassPath = pathDs->GetTypedValue(0.0);
    }
    if (state.renderPassPath.IsEmpty() && priorState.renderPassPath.IsEmpty()) {
        // Avoid further work if no render pass was or is active.
        return;
    }
    if (!state.renderPassPath.IsEmpty()) {
        const HdSceneIndexPrim passPrim = inputSceneIndex->GetPrim(state.renderPassPath);
        if (HdCollectionsSchema collections = HdCollectionsSchema::GetFromParent(passPrim.dataSource)) {
            // Prepare evaluators for render pass collections.
            _CompileCollection(collections, _tokens->matte, inputSceneIndex, &state.matteExpr, &state.matteEval);
            _CompileCollection(
                collections, _tokens->renderVisibility, inputSceneIndex, &state.renderVisExpr, &state.renderVisEval);
            _CompileCollection(
                collections, _tokens->cameraVisibility, inputSceneIndex, &state.cameraVisExpr, &state.cameraVisEval);
            _CompileCollection(collections, _tokens->prune, inputSceneIndex, &state.pruneExpr, &state.pruneEval);
        }
    }

    // Short-circuit the analysis below based on which patterns changed.
    const bool visOrMatteExprDidChange = state.matteExpr != priorState.matteExpr ||
                                         state.renderVisExpr != priorState.renderVisExpr ||
                                         state.cameraVisExpr != priorState.cameraVisExpr;

    if (state.pruneExpr == priorState.pruneExpr && !visOrMatteExprDidChange) {
        // No patterns changed; nothing to invalidate.
        return;
    }

    // Generate change entries for affected prims.
    // Consider all upstream prims.
    //
    // TODO: HdCollectionExpressionEvaluator::PopulateAllMatches()
    // should be used here instead, since in the future it will handle
    // instance matches as well as parallel traversal.
    //
    for (const SdfPath &path : HdSceneIndexPrimView(_GetInputSceneIndex())) {
        if (priorState.DoesPrune(path)) {
            // The prim had been pruned.
            if (!state.DoesPrune(path)) {
                // The prim is no longer pruned, so add it back.
                HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
                addedEntries->push_back({path, prim.primType});
            } else {
                // The prim is still pruned, so nothing to do.
            }
        } else if (state.DoesPrune(path)) {
            // The prim is newly pruned, so remove it.
            removedEntries->push_back({path});
        } else if (visOrMatteExprDidChange) {
            // Determine which (if any) locators on the upstream prim
            // are dirtied by the change in render pass state.
            const HdSceneIndexPrim prim = _GetInputSceneIndex()->GetPrim(path);
            // GetPrim does not apply the pass rules to native instance prototypes, nothing to dirty.
            if (_IsInNativeInstancePrototype(*_GetInputSceneIndex(), prim.dataSource)) {
                continue;
            }
            const bool visibilityDidChange =
                (priorState.DoesOverrideVis(path, prim) != state.DoesOverrideVis(path, prim));
            const bool primvarsDidChange =
                (priorState.DoesOverrideCameraVis(path, prim) != state.DoesOverrideCameraVis(path, prim)) ||
                (priorState.DoesOverrideMatte(path, prim) != state.DoesOverrideMatte(path, prim));
            const bool instancerTopologyDidChange =
                priorState.GetRenderVisPerInstance(prim) != state.GetRenderVisPerInstance(prim);
            if (primvarsDidChange || visibilityDidChange || instancerTopologyDidChange) {
                HdDataSourceLocatorSet locators;
                if (instancerTopologyDidChange) {
                    locators.insert(HdInstancerTopologySchema::GetDefaultLocator());
                }
                if (primvarsDidChange) {
                    locators.insert(HdPrimvarsSchema::GetDefaultLocator());
                }
                if (visibilityDidChange) {
                    locators.insert(HdVisibilitySchema::GetDefaultLocator());
                }
                dirtyEntries->push_back({path, locators});
            }
        }
    }
}

TF_REGISTRY_FUNCTION(TfType) { HdSceneIndexPluginRegistry ::Define<HdArnoldRenderPassSceneIndexPlugin>(); }

TF_REGISTRY_FUNCTION(HdSceneIndexPlugin)
{
    // We need an "insertion point" that's *after* general material resolve.
    const HdSceneIndexPluginRegistry::InsertionPhase insertionPhase = 115;
    HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
        "Arnold", _tokens->sceneIndexPluginName,
        nullptr, // No input args.
        insertionPhase, HdSceneIndexPluginRegistry::InsertionOrderAtStart);
}

HdArnoldRenderPassSceneIndexPlugin::HdArnoldRenderPassSceneIndexPlugin() = default; 

HdSceneIndexBaseRefPtr HdArnoldRenderPassSceneIndexPlugin::_AppendSceneIndex(
    const HdSceneIndexBaseRefPtr &inputScene, const HdContainerDataSourceHandle &inputArgs)
{
    return HdArnoldRenderPassSceneIndex::New(inputScene);
}

PXR_NAMESPACE_CLOSE_SCOPE
#endif // ENABLE_SCENE_INDEX
