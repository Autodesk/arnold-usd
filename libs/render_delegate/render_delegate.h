//
// SPDX-License-Identifier: Apache-2.0
//

// Copyright 2019 Luma Pictures
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Modifications Copyright 2022 Autodesk, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
/// @file render_delegate.h
///
/// Render Delegate class for Hydra.
#pragma once

#include <pxr/pxr.h>
#include "api.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/array.h>

#include <pxr/imaging/hd/light.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderThread.h>
#include <pxr/imaging/hd/resourceRegistry.h>
#include <pxr/imaging/hd/version.h>
#include <pxr/imaging/hgi/hgi.h>
#if HD_API_VERSION >= 90
#include <pxr/imaging/hd/renderDelegateInfo.h>
#endif

#include <tbb/concurrent_queue.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <unordered_set>
#include "hdarnold.h"
#include "render_param.h"
#include "api_adapter.h"
#include "constant_strings.h"

#if defined(HOUDINI_LOGGER_BUILD)
#include "houdini/houdini_logger.h"
#endif

#include <ai.h>

class HydraArnoldReader;

PXR_NAMESPACE_OPEN_SCOPE
class HdArnoldRenderBuffer;
struct HdArnoldRenderVar {
    /// Settings for the RenderVar.
    HdAovSettingsMap settings;
    /// Name of the render var.
    std::string name;
    /// Source name of the Render Var.
    std::string sourceName;
    /// Source type of the Render Var.
    TfToken sourceType;
    /// Data Type of the Render Var.
    TfToken dataType;
    /// Format of the AOV descriptor.
    HdFormat format = HdFormatFloat32Vec4;
    /// Clear Value, currently ignored.
    VtValue clearValue;
    /// Whether or not the render var is multisampled, currently ignored.
    bool multiSampled = true;
};

struct HdArnoldDelegateRenderProduct {
    /// List of RenderVars used by the RenderProduct.
    std::vector<HdArnoldRenderVar> renderVars;
    /// Map of settings for the RenderProduct.
    HdAovSettingsMap settings;
    /// Name of the product, this is equal to the output location.
    TfToken productName;
    /// Type of the render product, set to the arnold driver entry type
    TfToken productType;
};

class HydraArnoldAPI : public ArnoldAPIAdapter {
public:
    HydraArnoldAPI(HdArnoldRenderDelegate *renderDelegate) : 
        _renderDelegate(renderDelegate) {}
    AtNode *CreateArnoldNode(const char *type, const char *name) override; 
    
    // Does the caller really need the primvars ? as hydra should have taken care of it
    const std::vector<UsdGeomPrimvar> &GetPrimvars() const override {return _primvars;}

    void AddNodeName(const std::string &name, AtNode *node) override; 
    AtNode* LookupTargetNode(const char *targetName, const AtNode* source, ConnectionType c) override; 
    const AtNode *GetProceduralParent() const;
    const AtString& GetPxrMtlxPath() override;
    const std::string& GetOcioConfigPath() const override;

    HdArnoldRenderDelegate *_renderDelegate;
    // To be removed
    std::vector<UsdGeomPrimvar> _primvars;

};


/// Main class point for the Arnold Render Delegate.
class HdArnoldRenderDelegate final : public HdRenderDelegate {
public:
    HDARNOLD_API
    HdArnoldRenderDelegate(bool isBatch, const TfToken &context, 
        AtUniverse *universe = nullptr, AtSessionMode sessionTtype = AI_SESSION_INTERACTIVE, AtNode* procParent = nullptr); ///< Constructor for the Render Delegate.
    HDARNOLD_API
    ~HdArnoldRenderDelegate() override; ///< Destuctor for the Render Delegate.
    /// Returns an instance of HdArnoldRenderParam.
    ///
    /// @return Pointer to an instance of HdArnoldRenderParam.
    HDARNOLD_API
    HdRenderParam* GetRenderParam() const override;
    /// Returns the list of RPrim type names that the Render Delegate supports.
    ///
    /// This list contains renderable primitive types, like meshes, curves,
    /// volumes and so on.
    ///
    /// @return VtArray holding the name of the supported RPrim types.
    HDARNOLD_API
    const TfTokenVector& GetSupportedRprimTypes() const override;
    /// Returns the list of SPrim type names that the Render Delegate supports.
    ///
    /// This list contains state primitive types, like cameras, materials and
    /// lights.
    ///
    /// @return VtArray holding the name of the supported SPrim types.
    HDARNOLD_API
    const TfTokenVector& GetSupportedSprimTypes() const override;
    /// Returns the list of BPrim type names that the Render Delegate supports.
    ///
    /// This list contains buffer primitive types, like render buffers,
    /// openvdb assets and so on.
    ///
    /// @return VtArray holding the name of the supported BPrim types.
    HDARNOLD_API
    const TfTokenVector& GetSupportedBprimTypes() const override;
    /// Sets the Render Setting for the given key.
    ///
    /// @param key Name of the Render Setting to set.
    /// @param value Value of the Render Setting.
    HDARNOLD_API
    void SetRenderSetting(const TfToken& key, const VtValue& value) override;
    /// Gets the Render Setting for the given key.
    ///
    /// @param key Name of the Render Setting to get.
    /// @return Value of the Render Setting.
    HDARNOLD_API
    VtValue GetRenderSetting(const TfToken& _key) const override;
    /// Gets the list of Render Setting descriptors.
    ///
    /// @return std::vector holding HdRenderSettingDescriptor for all the
    ///  possible Render Settings.
    HDARNOLD_API
    HdRenderSettingDescriptorList GetRenderSettingDescriptors() const override;
    /// Returns an open-format dictionary of render statistics
    ///
    /// @return VtDictionary holding the render stats.
    HDARNOLD_API
    VtDictionary GetRenderStats() const override;
    /// Stores the camera matrices and clipping range reported in the render stats.
    ///
    /// @param worldToCamera World to camera (view) matrix.
    /// @param worldToNDC World to NDC matrix (view composed with projection).
    /// @param clipNear Camera near clipping distance.
    /// @param clipFar Camera far clipping distance.
    HDARNOLD_API
    void SetStatsCamera(const GfMatrix4d& worldToCamera, const GfMatrix4d& worldToNDC, double clipNear, double clipFar);
    /// Gets the Resource Registry.
    ///
    /// @return Pointer to the shared HdResourceRegistry.
    HDARNOLD_API
    HdResourceRegistrySharedPtr GetResourceRegistry() const override;
    /// Creates a new Render Pass.
    ///
    /// @param index Pointer to HdRenderIndex.
    /// @param collection RPrim collection to bind to the newly created Render
    ///  Pass.
    /// @return A shared pointer to the new Render Pass or nullptr on error.
    HDARNOLD_API
    HdRenderPassSharedPtr CreateRenderPass(HdRenderIndex* index, HdRprimCollection const& collection) override;
    /// Request to create a new instancer.
    ///
    /// @param id The unique identifier of this instancer.
    /// @return A pointer to the new instancer or nullptr on error.
    HdInstancer* CreateInstancer(HdSceneDelegate* delegate, SdfPath const& id) override;
    /// Destroys a Point Instancer.
    ///
    /// @param instancer Pointer to an instance of HdInstancer.
    HDARNOLD_API
    void DestroyInstancer(HdInstancer* instancer) override;
    /// Creates a new RPrim.
    ///
    /// @param typeId Type name of the primitive.
    /// @param rprimId Path to the primitive.
    /// @return Pointer to the newly created RPrim or nullptr on error.
    HDARNOLD_API
    HdRprim* CreateRprim(TfToken const& typeId, SdfPath const& rprimId) override;
    /// Destroys an RPrim.
    ///
    /// @param rPrim Pointer to an RPrim.
    HDARNOLD_API
    void DestroyRprim(HdRprim* rPrim) override;
    /// Creates a new SPrim.
    ///
    /// @param typeId Type of the SPrim to create.
    /// @param sprimId Path to the primitive.
    /// @return Pointer to a new SPrim or nullptr on error.
    HDARNOLD_API
    HdSprim* CreateSprim(TfToken const& typeId, SdfPath const& sprimId) override;
    /// Creates a fallback SPrim.
    ///
    /// @param typeId Type of the fallback SPrim to create.
    /// @return Pointer to a fallback SPrim or nullptr on error.
    HDARNOLD_API
    HdSprim* CreateFallbackSprim(TfToken const& typeId) override;
    /// Destroys an SPrim.
    ///
    /// @param sPrim Pointer to an SPrim.
    HDARNOLD_API
    void DestroySprim(HdSprim* sPrim) override;
    /// Creates a new BPrim.
    ///
    /// @param typeId Type of the new BPrim to create.
    /// @param bprimId Path to the primitive.
    /// @return Pointer to the newly created BPrim or nullptr on error.
    HDARNOLD_API
    HdBprim* CreateBprim(TfToken const& typeId, SdfPath const& bprimId) override;
    /// Creates a fallback BPrim.
    ///
    /// @param typeId Type of the fallback Bprim to create.
    /// @return Pointer to the fallback BPrim or nullptr on error.
    HDARNOLD_API
    HdBprim* CreateFallbackBprim(TfToken const& typeId) override;
    /// Destroys a BPrim.
    ///
    /// @param bPrim Pointer to the BPrim.
    HDARNOLD_API
    void DestroyBprim(HdBprim* bPrim) override;
    /// Commits resources to the Render Delegate.
    ///
    /// This is a callback for a Render Delegate to move, update memory for
    /// resources.
    ///
    /// @param tracker Pointer to the Change Tracker.
    HDARNOLD_API
    void CommitResources(HdChangeTracker* tracker) override;
    /// Returns a token to indicate wich material binding should be used.
    ///
    /// The function currently returns "full", to indicate production renders,
    /// not the default "preview" value.
    ///
    /// @return Name of the preferred material binding.
    HDARNOLD_API
    TfToken GetMaterialBindingPurpose() const override;
    /// Returns a list, in decending order of preference, that can be used to
    /// select among multiple material network implementations. The default
    /// list contains an empty token.
    ///
    /// Since USD 21.05 GetMaterialNetworkSelector is deprecated.
    ///
    /// @return List of material render contexts.
    HDARNOLD_API
    TfTokenVector GetMaterialRenderContexts() const override;
#if HD_API_VERSION >= 90
    /// Returns the render delegate info matching what an HdArnoldRenderDelegate instance reports,
    /// usable without creating one. HdArnoldRendererPlugin advertises it to the scene indices
    /// created before the render delegate.
    ///
    /// Keep it in sync with the HdRenderDelegate overrides it mirrors: GetMaterialBindingPurpose,
    /// GetMaterialRenderContexts, GetRenderSettingsNamespaces, IsPrimvarFilteringNeeded,
    /// GetShaderSourceTypes and IsCoordSysSupported.
    ///
    /// @return The render delegate info.
    HDARNOLD_API
    static HdRenderDelegateInfo GetRenderDelegateInfo();
#endif
    /// Suffixes Node names with the Render Delegate's paths.
    ///
    /// @param name Name of the Node.
    /// @return The Node's name suffixed by the Render Delegate's path.
    HDARNOLD_API
    AtString GetLocalNodeName(const AtString& name) const;
    /// Gets the active Arnold Universe.
    ///
    /// @return Pointer to the Arnold Universe used by the Render Delegate.
    HDARNOLD_API
    AtUniverse* GetUniverse() const;
    /// Gets the active Arnold Render Session.
    ///
    /// @return Pointer to the Render Session used by the Render Delegate.
    HDARNOLD_API
    AtRenderSession* GetRenderSession() const;
    /// Gets the Arnold Options node.
    ///
    /// @return Pointer to the Arnold Options Node.
    HDARNOLD_API
    AtNode* GetOptions() const;
    /// Gets the fallback Arnold Shader.
    ///
    /// The fallback shader is a "utility" shader, with "shade_mode" of "flat",
    /// "color_mode" of "color" and a "user_data_rgba" is connected to "color",
    /// which reads the "color" attribute with the default value of
    /// AtRGBA(1.0f, 1.0f, 1.0f, 1.0).
    ///
    /// @return Pointer to the fallback Arnold Shader.
    HDARNOLD_API
    AtNode* GetFallbackSurfaceShader();
    /// Gets fallback Arnold Volume shader.
    ///
    /// The fallback shader is just an instances of standard_volume.
    ///
    /// @return Pointer to the fallback Arnold Volume Shader.
    HDARNOLD_API
    AtNode* GetFallbackVolumeShader();
    /// Gets the default settings for supported aovs.
    HDARNOLD_API
    HdAovDescriptor GetDefaultAovDescriptor(const TfToken& name) const override;

    /// Registers a light in a light linking collection.
    ///
    /// @param name Name of the collection.
    /// @param light Pointer to the Hydra Light object.
    /// @param isShadow If the clection is for shadow or light linking.
    HDARNOLD_API
    void RegisterLightLinking(const TfToken& name, HdLight* light, bool isShadow = false);

    /// Deregisters a light in a light linking collection.
    ///
    /// @param name Name of the collection.
    /// @param light Pointer to the Hydra Light object.
    /// @param isShadow If the clection is for shadow or light linking.
    HDARNOLD_API
    void DeregisterLightLinking(const TfToken& name, HdLight* light, bool isShadow = false);

    /// Apply light linking to a node and rprim id.
    /// @param delegate scene delegate.
    /// @param node Pointer to the Arnold Shape.
    /// @param id ID of the rprim.
    /// Instanced rprims are skipped, see the overload taking the instance categories.
    HDARNOLD_API
    void ApplyLightLinking(HdSceneDelegate *delegate, AtNode* node, SdfPath const& id);

    /// Apply light linking to the shape of an instanced rprim.
    ///
    /// The instance categories are added to the shape when all the instances share them.
    ///
    /// @param delegate scene delegate.
    /// @param node Pointer to the Arnold Shape.
    /// @param id ID of the rprim.
    /// @param instanceCategories Categories of the instances (see
    ///  HdArnoldInstancer::ComputeInstanceCategories).
    HDARNOLD_API
    void ApplyLightLinking(
        HdSceneDelegate* delegate, AtNode* node, SdfPath const& id,
        const std::vector<VtArray<TfToken>>& instanceCategories);

    /// Apply per-instance light linking to the leaf Arnold instancer of an instanced rprim,
    /// for instances that don't all share the same light-link categories.
    ///
    /// Each instance gets the lights of the rprim categories combined with its own instance
    /// categories, through the instance_light_group / instance_shadow_group parameters. The
    /// parameters are removed if @p instanceCategories is empty or there is no light linking,
    /// and for a group enabled by the arnold primvars of the rprim (arnold:use_light_group or
    /// arnold:use_shadow_group), which takes precedence over the UsdLux light linking.
    ///
    /// @param delegate scene delegate.
    /// @param instancerNode Pointer to the leaf Arnold instancer instancing the rprim.
    /// @param id ID of the rprim.
    /// @param instanceCategories Categories of each instance, or a single entry shared by
    ///  all the instances (see HdArnoldInstancer::ComputeInstanceCategories).
    HDARNOLD_API
    void ApplyInstanceLightLinking(
        HdSceneDelegate* delegate, AtNode* instancerNode, SdfPath const& id,
        const std::vector<VtArray<TfToken>>& instanceCategories);

    /// Returns true if any light is restricted to a light or shadow linking collection.
    ///
    /// @return True if the scene uses light linking.
    HDARNOLD_API
    bool HasLightLinking();

    /// Eventually mark some hydra primitives as being dirty
    /// in which case we'll have another sync iteration pending
    ///
    /// @param renderIndex Pointer to the Hydra Render Index.
    /// @param shutterOpen Shutter Open value of the active camera.
    /// @param shutterClose Shutter Close value of the active camera.
    /// @return True if hydra has pending changes.
    HDARNOLD_API
    bool HasPendingChanges(HdRenderIndex* renderIndex, const SdfPath& cameraId, const GfVec2f& shutter);

    /// Returns whether the Arnold scene can be updated or
    /// if Hydra changes should be ignored.
    ///
    /// @return True if the Arnold scene can be modified
    HDARNOLD_API
    bool CanUpdateScene();

    using DelegateRenderProducts = std::vector<HdArnoldDelegateRenderProduct>;
    /// Returns the list of available Delegate Render Products.
    ///
    /// @return Const Reference to the list of Delegate Render Products.
    const DelegateRenderProducts& GetDelegateRenderProducts() const { return _delegateRenderProducts; }

    /// Check if we need to update the render delegate products.
    /// The "dirty" flag is cleaned during this function
    bool NeedsDelegateProductsUpdate() {
        const bool needsDelegateProductsUpdate = 
            !_delegateRenderProducts.empty() && _delegateRenderProductsDirty;
        _delegateRenderProductsDirty = false;
        return needsDelegateProductsUpdate;
    }

    /// Clear the existing list of delegate render products. This is needed when the render pass
    /// didn't manage to create any render product based on the delegate list
    void ClearDelegateRenderProducts() {
        _delegateRenderProducts.clear(); 
        _delegateRenderProductsDirty = true;
    }
    /// Advertise whether this delegate supports pausing and resuming of
    /// background render threads. True when Arnold provides the resumable
    /// AiRenderPause()/AiRenderResume() API, false otherwise.
    ///
    /// @return True if pause/resume is supported.
    HDARNOLD_API
    bool IsPauseSupported() const override;

    // HdRenderDelegate::IsPaused()/IsStopped() were only added in USD 22.03.
#if PXR_VERSION >= 2203
    /// Query the delegate's pause state.
    ///
    /// @return True if a Pause() call is currently in effect (i.e. no Resume(),
    ///  Restart(), or scene edit has cancelled it since).
    HDARNOLD_API
    bool IsPaused() const override;
#endif

    /// Advertise whether this delegate supports stopping and restarting of
    /// background render threads. Default implementation returns false.
    ///
    /// @return True if stop/restart is supported.
    HDARNOLD_API
    bool IsStopSupported() const override;

#if PXR_VERSION >= 2203
    /// Advertise whether the render was stopped or if it's in progress
    /// @return True if no render is in progress
    HDARNOLD_API
    bool IsStopped() const override;
#endif

#if PXR_VERSION >= 2203
    /// Stop all of this delegate's background rendering threads. Default
    /// implementation does nothing.
    ///
    /// @return True if successful.
    HDARNOLD_API
    bool Stop(bool blocking = true) override;
#else
    bool Stop() override;
#endif

    /// Restart all of this delegate's background rendering threads previously
    /// paused by a call to Stop. Default implementation does nothing.
    ///
    /// @return True if successful.
    HDARNOLD_API
    bool Restart() override;

    /// Pause all of this delegate's background rendering threads. Only takes
    /// effect when IsPauseSupported() returns true; preserves render progress
    /// via AiRenderPause() rather than interrupting the render.
    ///
    /// @return True if successful.
    HDARNOLD_API
    bool Pause() override;

    /// Resume all of this delegate's background rendering threads previously
    /// paused by a call to Pause.
    ///
    /// @return True if successful.
    HDARNOLD_API
    bool Resume() override;

    using NativeRprimParamList = std::unordered_map<TfToken, const AtParamEntry*, TfToken::HashFunctor>;

    /// Returns a list of parameters for each native rprim.
    ///
    /// @param arnoldNodeType Type of the arnold node.
    /// @return Constant Pointer to the list of parameters for each native rprim.
    HDARNOLD_API
    const NativeRprimParamList* GetNativeRprimParamList(const AtString& arnoldNodeType) const;

    using PathSet = std::unordered_set<SdfPath, SdfPath::Hash>;

    struct HashPathAndDirtyBits {
        size_t operator () (const std::pair<SdfPath, HdDirtyBits> &key) const {
            return TfHash::Combine(key.first, key.second);
        }
    };

    using PathSetWithDirtyBits = std::unordered_set<std::pair<SdfPath, HdDirtyBits>, HashPathAndDirtyBits>;

    /// Track dependencies from one prim to others
    ///
    /// @param shape Id of the prim to track.
    /// @param targets list of dependencies for a given source. This will override eventually existing ones.
    HDARNOLD_API
    void TrackDependencies(const SdfPath& source, const PathSetWithDirtyBits& targets);

    /// Untrack all dependencies assigned to a source
    ///
    /// @param source Id of the source prim
    void ClearDependencies(const SdfPath& source);

    /// Tells all nodes that rely on a dependency that they need to be updated
    ///
    /// @param id Path to the dependency target.
    HDARNOLD_API
    void DirtyDependency(const SdfPath& id);

    /// Remove node graph from the list tracking dependencies between shapes and node graphs.
    ///
    /// @param id Path to the node graph.
    HDARNOLD_API
    void RemoveDependency(const SdfPath& id);

    /// Registers a new shape and render tag.
    ///
    /// @param node Pointer to the Arnold node.
    /// @param tag Render tag of the node.
    HDARNOLD_API
    void TrackRenderTag(AtNode* node, const TfToken& tag);

    bool IsVisibleRenderTag(const TfToken& tag) const
    {
        return tag == str::t__default || tag == str::t_geometry || std::find(_renderTags.begin(), _renderTags.end(), tag) != _renderTags.end();
    }

    /// Sets render tags to display.
    ///
    /// @param renderTags List of render tags to display.
    HDARNOLD_API
    bool SetRenderTags(const TfTokenVector& renderTags);

    /// Get the background shader.
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the background shader, nullptr if no shader is set.
    HDARNOLD_API
    AtNode* GetBackground(HdRenderIndex* renderIndex);

    /// Get the atmosphere shader.
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the atmosphere shader, nullptr if no shader is set.
    HDARNOLD_API
    AtNode* GetAtmosphere(HdRenderIndex* renderIndex);

    /// Get the camera used for subdivision dicing
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the camera node, nullptr if no camera is set.
    HDARNOLD_API
    AtNode* GetSubdivDicingCamera(HdRenderIndex* renderIndex);

    /// Get the aov shaders.
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Vector of Pointer to the aov shaders.
    HDARNOLD_API
    std::vector<AtNode*> GetAovShaders(HdRenderIndex* renderIndex);

    /// Get the root of the imager graph
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the imager node.
    HDARNOLD_API
    AtNode* GetImager(HdRenderIndex* renderIndex);

    /// Get the shader_override node.
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the shader_override shader, nullptr if no shader is set.
    HDARNOLD_API
    AtNode* GetShaderOverride(HdRenderIndex* renderIndex);

    /// Get the operator node.
    ///
    /// @param renderIndex Pointer to the Hydra render index.
    /// @return Pointer to the operator node, nullptr if no operator is set.
    HDARNOLD_API
    AtNode* GetOperator(HdRenderIndex* renderIndex);

    // Store the list of cryptomatte driver names, so that we can get the cryptomatte
    // metadatas in their attribute "custom_attributes"
    /// @param driver Name of a driver used for a cryptomatte AOVs (crypto_material, crypto_asset, crypto_object)
    HDARNOLD_API
    void RegisterCryptomatteDriver(const AtString& driver);

    // Clear the list of cryptomatte driver names, before outputs are setup
    HDARNOLD_API
    void ClearCryptomatteDrivers();

    /// Get the current Window NDC, as a resolution-independant value, 
    /// defaulting to (0,0,1,1)
    ///
    /// @return Vector4 window relative to the resolution, as (minX, minY, maxX, maxY)
    HDARNOLD_API
    GfVec4f GetWindowNDC() const {return _windowNDC;}

    /// Get the current pixel aspect ratio, defaulting to 1
    ///
    /// @return Float Pixel Aspect Ratio value, as defined in the Render Settings
    
    HDARNOLD_API
    float GetPixelAspectRatio() const {return _pixelAspectRatio;}


    /// Get the current resolution, as returned from the render settings
    ///
    /// @return width / height resolution, as a Vec2i
    HDARNOLD_API
    GfVec2i GetResolution() const {return _resolution;}

    bool IsBatchContext() const {return _isBatch;}

    /// Receives the host application's Hgi instance via the standard
    /// HdRenderDelegate driver interface. Stored as a borrowed pointer.
    HDARNOLD_API
    void SetDrivers(HdDriverVector const& drivers) override;

    /// Returns the borrowed Hgi instance, or nullptr if the host application
    /// did not provide one (e.g. batch / husk without a GL context).
    Hgi* GetHgi() const { return _hgi; }

    /// Returns true if the host application provided a render driver, i.e. it can show the accelerated
    /// viewport. Only tracked for builds that read the accelerated viewport into CPU buffers.
    bool HasRenderDriver() const { return _hasRenderDriver; }

    /// Queues a GPU texture for destruction on the thread that owns the GL context.
    ///
    /// Hgi textures must be created and destroyed on the main thread, but render buffers are allocated and
    /// destroyed while Hydra syncs, which hosts may do on another thread.
    ///
    /// @param texture Texture to destroy, left empty.
    HDARNOLD_API
    void QueueTextureDestruction(HgiTextureHandle& texture);

    /// Destroys every queued texture. Only call this with the GL context current.
    HDARNOLD_API
    void FlushTextureDestructions();

    HydraArnoldAPI &GetAPIAdapter() {return _apiAdapter;}
    
    /// @brief Get the procedural parent
    /// @return 
    const AtNode *GetProceduralParent() const { return _procParent; }

    /// @brief Get the USD environment variable used to store custom materialx node definitions
    /// @return Environment variable, as an arnold AtString
    const AtString &GetPxrMtlxPath() const { return _pxrMtlxPath;}

    /// @brief set the node mask for translation. Default behaviour is AI_NODE_ALL which will
    /// support all arnold types. By setting it to a different value, some node types will be filtered
    /// out, following the arnold rules for node masks.
    /// @param mask as an integer, combining the different bits for node types (e.g. AI_NODE_SHAPE, AI_NODE_SHADER, etc...)
    void SetMask(int mask) {_mask = mask;}

    void SetNodeId(int id) {_nodeId = id;}

#if PXR_VERSION >= 2108
    /// Get the descriptors for the commands supported by this render delegate.
    HDARNOLD_API
    virtual HdCommandDescriptors GetCommandDescriptors() const override;

    /// Invoke a HdArnoldRenderDelegate command
    HDARNOLD_API
    virtual bool InvokeCommand(const TfToken& command, const HdCommandArgs& args = HdCommandArgs()) override;
#endif

    const std::string &GetOutputOverride() const {return _outputOverride;}
    /// Current frame, as set by the host through the houdini:frame render setting.
    float GetFrame() const {return _frame;}
    
    /// Method used to create any node in the context of the render delegate. 
    /// This method should always be called, instead of explicit AiNode() creations
    inline 
    AtNode* CreateArnoldNode(const AtString &nodeType, const AtString &nodeName) {
        AtNode* node = AiNode(GetUniverse(), nodeType, nodeName, _procParent);
        if (_procParent) {

            // All shape nodes should have an id parameter if we're coming from a parent procedural
            if (AiNodeEntryGetType(AiNodeGetNodeEntry(node)) == AI_NODE_SHAPE) {
                AiNodeSetUInt(node, str::id, _nodeId);
            }
            
            std::lock_guard<std::mutex> lock(_nodesMutex);
            // A destroyed node's address can be reused by a new node, which then already has
            // its entry in _nodes. This assumes that _removedNodes only holds nodes of _nodes,
            // see DestroyArnoldNode.
            if (_removedNodes.erase(node) == 0)
                _nodes.push_back(node);
        }
        return node;
    };

    /// Returns the nodes created under the procedural parent, without the ones destroyed since.
    /// The returned list is not protected by the lock: it must not be used while nodes can be
    /// created or destroyed, which the procedural guarantees when it collects them.
    const std::vector<AtNode*>& GetProceduralNodes()
    {
        std::lock_guard<std::mutex> lock(_nodesMutex);
        _CompactProceduralNodes();
        return _nodes;
    }

    /// Moves the nodes created under the procedural parent, without the ones destroyed since,
    /// into @p nodes, and gets the previous content of @p nodes instead.
    void SwapProceduralNodes(std::vector<AtNode*>& nodes)
    {
        std::lock_guard<std::mutex> lock(_nodesMutex);
        _CompactProceduralNodes();
        std::swap(_nodes, nodes);
    }

    // Lookup for a node of a given name and type and return it, otherwise create a new one
    inline 
    AtNode* FindOrCreateArnoldNode(const AtString &nodeType, const AtString &nodeName) {
        AtNode* node = LookupNode(nodeName.c_str());
        if (node != nullptr && AiNodeIs(node, nodeType))
            return node;

        return CreateArnoldNode(nodeType, nodeName);
    }


    /// Method used to destroy nodes in the context of the render delegate.
    /// This method should always be called, instead of explicit AiNodeDestroy() 
    inline 
    void DestroyArnoldNode(AtNode *node)
    {
        /// When the render delegate is used through a HydraArnoldReader, it can be deleted
        /// after the translation to Arnold was completed. In that case, we want to 
        /// skip any nodes destruction, as their ownership was already passed on to Arnold.
        if (node == nullptr || !_enableNodesDestruction)
            return;
        {
            std::lock_guard<std::mutex> guard(_nodeNamesMutex);
            auto nodeIt = _nodeNames.find(AiNodeGetName(node));
            if (nodeIt != _nodeNames.end())
                _nodeNames.erase(nodeIt);
        }
        // If we have a procedural parent and the parent render is a batch render,
        // we must avoid deleting nodes: this can happen during procedural_update,
        // which is not allowed in batch sessions. Arnold also refuses to destroy nodes
        // while rendering, which is when a procedural is usually expanded.
        if (!(_procParent && _isBatch) && AiNodeDestroy(node)) {
            // The node must not be returned to the procedural parent anymore. It must have been
            // created by CreateArnoldNode, otherwise its address would stay in _removedNodes
            // and a new node reusing it would not be returned to the procedural.
            if (_procParent) {
                std::lock_guard<std::mutex> lock(_nodesMutex);
                _removedNodes.insert(node);
            }
            return;
        }
        // Retire the node instead: disable it, and free its name when possible, otherwise
        // regenerating a node with the same name (e.g. the geometry deduplication replacing a
        // shape node) causes naming conflicts (see #2277). Under a procedural parent,
        // it is still returned to it, which owns it and destroys it along with its children.
        RenameToUniqueName(node, AiNodeGetName(node), "retired");
        AiNodeSetDisabled(node, true);
    }

    /// Renames @p node to "<base>/__arnold_<tag>_<n>", a unique name, to free its current one.
    /// Under a procedural parent, a node is only renamed once the procedural has collected it:
    /// before that, its name is registered in the procedural's scope, but Arnold would rename
    /// it in the global one.
    ///
    /// @return True if the node was renamed.
    bool RenameToUniqueName(AtNode* node, const std::string& base, const char* tag)
    {
        if (_procParent != nullptr && AiNodeGetParent(node) == nullptr)
            return false;
        const std::string name =
            base + "/__arnold_" + tag + "_" + std::to_string(++_uniqueNameCounter);
        AiNodeSetStr(node, str::name, AtString(name.c_str()));
        return true;
    }

    inline void AddNodeName(const std::string &name, AtNode *node)
    {
        std::lock_guard<std::mutex> guard(_nodeNamesMutex);
        _nodeNames[name] = node;
    }

    // Register an ArnoldNodeGraph's original (source-file) name so that lookups
    // by that name still resolve when the file is referenced and the runtime
    // SdfPath is remapped. See HdArnoldNodeGraph::Sync, which reads
    // primvars:arnold:name on the prim.
    inline void AddNodeGraphName(const std::string &name, const SdfPath &path)
    {
        std::lock_guard<std::mutex> guard(_nodeGraphNamesMutex);
        _nodeGraphNames[name] = path;
    }

    inline SdfPath LookupNodeGraphPath(const std::string &name) const
    {
        std::lock_guard<std::mutex> guard(_nodeGraphNamesMutex);
        auto it = _nodeGraphNames.find(name);
        return it == _nodeGraphNames.end() ? SdfPath() : it->second;
    }

    /// Method used to lookup a node in the current universe.
    /// This method should always be called, instead of explicit AiNodeLookUpByName
    inline 
    AtNode *LookupNode(const char *name, bool checkParent = true) const
    {
        {
            std::lock_guard<std::mutex> guard(_nodeNamesMutex);
            auto it = _nodeNames.find(std::string(name));
            if (it != _nodeNames.end())
                return it->second;        
        }
        
        AtNode *node = AiNodeLookUpByName(_universe, AtString(name), _procParent);
        // We don't want to take into account nodes that were created by a parent procedural
        // (see #172). It happens that calling AiNodeGetParent on a child node that was just
        // created by this procedural returns nullptr. I guess we'll get a correct result only
        // after the procedural initialization is finished. The best test we can do now is to
        // ignore the node returned by AiNodeLookupByName if it has a non-null parent that
        // is different from the current procedural parent
        if (checkParent && node) {
            AtNode *parent = AiNodeGetParent(node);
            if (parent != nullptr && parent != _procParent)
                node = nullptr;
        }
        return node;
    }

    void ProcessConnections();

#if ARNOLD_VERSION_NUM > 70203
    const AtNodeEntry * GetMtlxCachedNodeEntry (const std::string &nodeEntryKey, const AtString &nodeType, AtParamValueMap *params);
#endif
#if ARNOLD_VERSION_NUM >= 70104
    AtString GetCachedOslCode (const std::string &oslCacheKey, const AtString &nodeType, AtParamValueMap *params);
#endif

    std::vector<AtNode*> _nodes;
    std::unordered_set<AtNode*> _removedNodes;     ///< Nodes destroyed since they were added to _nodes.
    std::atomic<uint32_t> _uniqueNameCounter{0};   ///< See RenameToUniqueName.

    void RegisterMeshLight(AtNode *meshLight) {
        std::lock_guard<std::mutex> guard(_meshLightsMutex);
        _meshLights.insert(meshLight);
        _meshLightsChanged.store(true, std::memory_order_release);
    }
    void UnregisterMeshLight(AtNode *meshLight) {
        std::lock_guard<std::mutex> guard(_meshLightsMutex);
        _meshLights.erase(meshLight);
        _meshLightsChanged.store(true, std::memory_order_release);
    }

    /// Register a coordinate-system projection camera together with its aperture
    /// ratio (verticalAperture / horizontalAperture). The vertical screen window
    /// of these cameras is (re)computed from the actual render resolution in
    /// UpdateCoordSysCameraProjections(), so the projection stays independent of
    /// the render camera aspect / resolution (see HdArnoldCoordSys).
    void RegisterCoordSysCamera(AtNode* camera, float apertureRatio) {
        std::lock_guard<std::mutex> guard(_coordSysCamerasMutex);
        _coordSysCameras[camera] = apertureRatio;
    }
    void UnregisterCoordSysCamera(AtNode* camera) {
        std::lock_guard<std::mutex> guard(_coordSysCamerasMutex);
        _coordSysCameras.erase(camera);
    }
    /// Recompute the vertical screen window of every registered coordinate-system
    /// camera from the current render frame aspect ratio. Must be called after the
    /// options' xres/yres are set for the render (see HdArnoldRenderPass).
    void UpdateCoordSysCameraProjections();

    void EnableNodesDestruction(bool b) {_enableNodesDestruction = b;}
    /// Returns false when the nodes belong to Arnold, and must be left as they are (see DestroyArnoldNode).
    bool IsNodesDestructionEnabled() const { return _enableNodesDestruction; }
    
    // Return true if the render delegate supports shape instancing
    bool SupportShapeInstancing () const {return _supportShapeInstancing;}

    // Return true if nested instances should be flattened into shape instancing
    // instead of using nested arnold instancer nodes
    bool FlattenInstancing () const {return _flattenInstancing;}

    /// Which geometrically identical geometries (meshes or curves) are rendered as instances
    /// of a single canonical Arnold node instead of being duplicated.
    enum class GeometryDedupMode {
        None = 0,       ///< No deduplication.
        Instances = 1,  ///< Only point-instancer prototypes (the flattening case). Default.
        All = 2         ///< Every eligible geometry, including plain non-instanced duplicates.
    };

    // Returns the active geometry deduplication mode.
    GeometryDedupMode GetGeometryDedupMode () const {return _geometryDedupMode;}

    // Return true if any geometry deduplication is enabled.
    bool DeduplicateGeometry () const {return _geometryDedupMode != GeometryDedupMode::None;}

    /// Geometry deduplication registry, used by the geometry rprims (see HdArnoldRprim) to
    /// share a single canonical Arnold node between geometrically identical geometries. Each
    /// rprim keeps the @p hash it is registered under, and calls these accordingly.
    ///
    /// Registers a duplicate of the geometry identified by @p hash and returns the canonical
    /// node to instance. When no rprim owns this geometry yet, a non-null @p candidate becomes
    /// its canonical and nullptr is returned; a null @p candidate registers nothing.
    HDARNOLD_API
    AtNode* AcquireCanonicalGeometry(uint64_t hash, AtNode* candidate);

    /// Releases a duplicate registered with AcquireCanonicalGeometry. Destroys the canonical
    /// node if it was adopted and this was its last duplicate.
    HDARNOLD_API
    void ReleaseCanonicalGeometry(uint64_t hash);

    /// Releases the canonical @p node the rprim @p id owns for @p hash. Arnold instances point at
    /// their prototype's arrays instead of copying them, so a canonical node cannot be destroyed
    /// while duplicates reference it: in that case the render delegate adopts it until its last
    /// duplicate is released, and returns true. The caller must then relinquish the node
    /// without destroying it.
    HDARNOLD_API
    bool LeaveCanonicalGeometry(uint64_t hash, AtNode* node, const SdfPath& id);

    HydraArnoldReader *GetReader() {return _reader;} 
    void SetReader(HydraArnoldReader *r) {_reader = r;} 
    bool HasCryptomatte() const {return _hasCryptomatte;}
    void SetHasCryptomatte(bool b);
    void SetInstancerCryptoOffset(AtNode *node, size_t numInstances);

    bool IsAcceleratedViewport() const {return _acceleratedViewport;}
    bool IsUsingHydraRenderSettings() const {return _useHydraRenderSettings;}

    /// Path to the OCIO config file, as provided by the host application through the
    /// "ocioConfigPath" render setting. It is only meant to be used when the OCIO
    /// environment variable is not set, which always takes precedence (#2730).
    const std::string& GetOcioConfigPath() const {return _ocioConfigPath;}

private:    
    HdArnoldRenderDelegate(const HdArnoldRenderDelegate&) = delete;
    HdArnoldRenderDelegate& operator=(const HdArnoldRenderDelegate&) = delete;

    void _SetRenderSetting(const TfToken& _key, const VtValue& value);

    /// Removes the destroyed nodes from _nodes. _nodesMutex must be locked.
    void _CompactProceduralNodes()
    {
        if (_removedNodes.empty())
            return;
        _nodes.erase(
            std::remove_if(_nodes.begin(), _nodes.end(),
                           [this](AtNode* node) { return _removedNodes.count(node) != 0; }),
            _nodes.end());
        _removedNodes.clear();
    }

    /// Drops every reference the main drivers hold to a render buffer that is about to be destroyed.
    ///
    /// @param renderBuffer Render buffer being destroyed.
    void _ForgetRenderBuffer(const HdArnoldRenderBuffer* renderBuffer);

    /// Returns the color manager to be used for this render, creating it if needed.
    ///
    /// The OCIO config is looked up in the OCIO environment variable first, then in the
    /// "ocioConfigPath" render setting (#2730). When neither is set, arnold's default
    /// color manager is returned, which can be a null pointer if it doesn't exist.
    AtNode* _GetOrCreateColorManager();

    /// Applies the color spaces received through the render settings to the given color
    /// manager. This is needed as the color manager can be created after the color spaces
    /// were set, in which case they would otherwise be lost.
    void _ApplyColorSpaces(AtNode* colorManager);

    void _ParseDelegateRenderProducts(const VtValue& value);

    /// Apply the UsdLux light linking of the categories to the shape.
    ///
    /// @param keepLightGroup The light group of the shape is authored by its arnold:use_light_group
    ///  primvar, which takes precedence over the UsdLux light linking (#2835).
    /// @param keepShadowGroup Same for the shadow group and arnold:use_shadow_group.
    void _ApplyLightLinking(
        AtNode* shape, const VtArray<TfToken>& categories, bool keepLightGroup = false, bool keepShadowGroup = false);

    void _SetHasCryptomatte(bool b);

    /// Mutex for the shared Resource Registry.
    static std::mutex _mutexResourceRegistry;
    /// Atomic counter for the shared Resource Registry.
    static std::atomic_int _counterResourceRegistry;
    /// Pointer to the shared Resource Registry.
    static HdResourceRegistrySharedPtr _resourceRegistry;

    using LightLinkingMap = std::unordered_map<TfToken, std::unordered_set<HdLight*>, TfToken::HashFunctor>;

    /// Returns the categories of an rprim and of its instancer. The instancer categories are
    /// ignored when the instances have their own @p instanceCategories.
    VtArray<TfToken> _GetRprimCategories(
        HdSceneDelegate* sceneDelegate, const SdfPath& id, const std::vector<VtArray<TfToken>>& instanceCategories);

    /// Returns the Arnold lights linked to any of @p categories in @p links, along with the
    /// lights without a collection and the mesh lights. Must run once the lights exist.
    std::vector<AtNode*> _GetLinkedLights(const VtArray<TfToken>& categories, const LightLinkingMap& links);

    using NativeRprimTypeMap = std::unordered_map<TfToken, AtString, TfToken::HashFunctor>;
    using NativeRprimParams = std::unordered_map<AtString, NativeRprimParamList, AtStringHash>;
    
    using PathDependenciesMap = std::unordered_map<SdfPath, PathSet, SdfPath::Hash>;
    using DependencyChangesQueue = tbb::concurrent_queue<SdfPath>;

    struct SdfPathPairHash {
        std::size_t operator()(const std::pair<SdfPath, SdfPath>& paths) const
        {
            return TfHash::Combine(paths.first, paths.second);
        }
    };

    using DirtyBitsMap = std::unordered_map<std::pair<SdfPath, SdfPath>, HdDirtyBits, SdfPathPairHash>;

    // Every time we call TrackDependencies, we will store each of these changes
    // in a thread-safe queue. We need the source path, as well as each of its 
    // dependencies
    struct ArnoldDependencyChange {
        SdfPath source;
        PathSetWithDirtyBits targets;

        ArnoldDependencyChange() = default;

        ArnoldDependencyChange(const SdfPath& _source, const PathSetWithDirtyBits& _targets)
            : source(_source), targets(_targets)
        {
        }
    };
    using ArnoldDependencyChangesQueue = tbb::concurrent_queue<ArnoldDependencyChange>;

    HydraArnoldAPI _apiAdapter;
    TfTokenVector _renderTags; ///< List of current render tags.

    ArnoldDependencyChangesQueue _dependencyTrackQueue;    ///< Queue to track new dependencies for each source
    DependencyChangesQueue       _dependencyDirtyQueue;  ///< Queue to update the sources for a given dependency
    DependencyChangesQueue       _dependencyRemovalQueue;///< Queue to track dependencies removal events

    // We need to store maps in both directions, from sources to targets, 
    // and from targets to sources
    PathDependenciesMap _sourceToTargetsMap;       ///< Map to track dependencies between a source and its targets
    PathDependenciesMap _targetToSourcesMap;       ///< Map to track dependencies between a target and its sources   
    DirtyBitsMap _dependencyToDirtyBitsMap;  //< Map to track the dirty bits per dependencies
    
    std::mutex _lightLinkingMutex;                  ///< Mutex to lock all light linking operations.
    LightLinkingMap _lightLinks;                    ///< Light Link categories.
    LightLinkingMap _shadowLinks;                   ///< Shadow Link categories.
    std::atomic<bool> _lightLinkingChanged;         ///< Whether or not Light Linking have changed.
    DelegateRenderProducts _delegateRenderProducts; ///< Delegate Render Products for batch renders via husk.
    bool _delegateRenderProductsDirty = false;      ///< Flag to know if the arnold render products have been modified
    TfTokenVector _supportedRprimTypes;             ///< List of supported rprim types.
    NativeRprimTypeMap _nativeRprimTypes;           ///< Remapping between the native rprim type names and arnold types.
    NativeRprimParams _nativeRprimParams;           ///< List of parameters for native rprims.
    /// Pointer to an instance of HdArnoldRenderParam.
    ///
    /// This is shared with all the primitives, so they can control the flow of
    /// rendering.
    std::unique_ptr<HdArnoldRenderParam> _renderParam;
    SdfPath _id;           ///< Path of the Render Delegate.
    SdfPath _background;   ///< Path to the background shader.
    SdfPath _atmosphere;   ///< Path to the atmosphere shader.
    SdfPathVector _aov_shaders;  ///< Path to the aov shaders.
    SdfPath _imager;      ///< Path to the root imager node.
    SdfPath _subdiv_dicing_camera;  ///< Path to the subdiv dicing camera
    SdfPath _shader_override;  ///< Path to the shader_override material
    SdfPath _operator;  ///< Path to the operator node graph
    AtUniverse* _universe = nullptr; ///< Universe used by the Render Delegate.
    AtRenderSession* _renderSession = nullptr; ///< Render session used by the Render Delegate.
    AtNode* _options = nullptr;          ///< Pointer to the Arnold Options Node.
    AtNode* _fallbackShader = nullptr;   ///< Pointer to the fallback Arnold Shader.
    AtNode* _fallbackVolumeShader = nullptr; ///< Pointer to the fallback Arnold Volume Shader.
    AtNode* _procParent = nullptr;
    AtSessionMode _renderSessionType = AI_SESSION_INTERACTIVE;
    std::string _logFile;
    std::string _reportFile;
    std::string _statsFile;
    std::string _profileFile;
    /// OCIO config file path set by the host application, see GetOcioConfigPath.
    std::string _ocioConfigPath;
    /// OCIO config file path set by the scene (color_manager:config), which takes precedence
    /// over _ocioConfigPath.
    std::string _sceneOcioConfigPath;
    /// Color spaces received through the render settings, kept so that they can be applied
    /// to a color manager that is created after them.
    std::string _colorSpaceLinear;
    std::string _colorSpaceNarrow;
    AtString _pxrMtlxPath;

    std::mutex _meshLightsMutex;
    std::mutex _defaultShadersMutex;

    std::atomic<bool> _meshLightsChanged;
    std::set<AtNode*> _meshLights;

    /// Geometry deduplication registry entry (see AcquireCanonicalGeometry).
    struct CanonicalGeometry {
        AtNode* node = nullptr;  ///< Canonical node, instanced by the duplicates.
        uint32_t duplicates = 0; ///< Number of rprims instancing node.
        bool adopted = false;    ///< The owning rprim left: node is destroyed with the last duplicate.
    };
    std::mutex _canonicalGeometryMutex;
    std::unordered_map<uint64_t, CanonicalGeometry> _canonicalGeometry; ///< geometry hash -> canonical

    std::mutex _coordSysCamerasMutex;
    std::unordered_map<AtNode*, float> _coordSysCameras; ///< coordSys camera node -> aperture ratio (vAp/hAp)

    /// FPS value from render settings.
    float _fps;
    // window used for overscan or to adjust the camera frustum
    GfVec4f _windowNDC = GfVec4f(0, 0, 1, 1);
    // resolution as returned from the render settings
    GfVec2i _resolution = GfVec2i(0, 0);
    float _pixelAspectRatio = 1.f;
    int _nodeId = 0;
    /// Top level render context using Hydra. Ie. Hydra, Solaris, Husk.
    TfToken _context;
    bool _isBatch = false; // are we in a batch rendering context (e.g. Husk, or a batch parent render when running under a procedural)
    int _verbosityLogFlags = AI_LOG_WARNINGS | AI_LOG_ERRORS;
    std::unordered_set<AtString, AtStringHash> _cryptomatteDrivers;
    std::string _outputOverride;
    // Current frame. Only set on the options node in batch renders, see _SetRenderSetting.
    float _frame = 0.f;
    int _mask = AI_NODE_ALL;  // mask for node types to be translated
    bool _hasCryptomatte = false;
    std::mutex _nodesMutex;
    mutable std::mutex _nodeNamesMutex;
    bool _renderDelegateOwnsUniverse;
    bool _enableNodesDestruction = true;
    bool _supportShapeInstancing = true;
    bool _flattenInstancing = false;
    GeometryDedupMode _geometryDedupMode = GeometryDedupMode::Instances;
    bool _forceIgnoreMotionBlur = false;
    bool _useHydraRenderSettings = false;
    std::unordered_map<std::string, AtNode *> _nodeNames;
    bool _acceleratedViewport = false;
    bool _gpuRenderingEnabled = false; ///< Last explicitly requested "Enable GPU Rendering" state, used to restore the render device when accelerated viewport is disabled.
    Hgi* _hgi = nullptr;            ///< Borrowed pointer to the host application's Hgi (set via SetDrivers).
    bool _hasRenderDriver = false;  ///< Whether the host provided a render driver (set via SetDrivers).
    std::vector<HgiTextureHandle> _texturesToDestroy; ///< Textures waiting for the GL thread.
    std::mutex _texturesToDestroyMutex;               ///< Guards _texturesToDestroy.

    mutable std::mutex _nodeGraphNamesMutex;
    std::unordered_map<std::string, SdfPath> _nodeGraphNames;


    // We store a list of functions that must be run once all the prims are synced
    // They will be ran in HasPendingChanges
    std::mutex _deferredFunctionCallsMutex;
    std::vector<std::function<void()>> _deferredFunctionCalls;
    HydraArnoldReader *_reader = nullptr;

    // Camera values reported through GetRenderStats() (used by husk for EXR headers).
    // Guards the members below: written by the render pass, read by GetRenderStats() possibly from another thread.
    mutable std::mutex _statsCameraMutex;
    GfMatrix4d _statsWorldToCamera{1.0};
    GfMatrix4d _statsWorldToNDC{1.0};
    double _statsClipNear = 0.0;
    double _statsClipFar = 0.0;
    bool _hasStatsCamera = false;

#if defined(HOUDINI_LOGGER_BUILD)
    std::unique_ptr<HdArnoldHoudiniLogger> _houdiniLogger;
#endif
};

PXR_NAMESPACE_CLOSE_SCOPE
