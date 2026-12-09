//
// SPDX-License-Identifier: Apache-2.0
//

// Copyright 2022 Autodesk, Inc.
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
/// @file instancer.h
///
/// Utilities to support point instancers.
#pragma once

#include "api.h"

#include <ai_matrix.h>

#include <pxr/pxr.h>

#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/instancer.h>

#include <mutex>
#include <unordered_map>
#include <vector>

#include "render_delegate.h"
#include "utils.h"
#include "shared_arrays.h"

PXR_NAMESPACE_OPEN_SCOPE

/// Utility class for the point instancer.
class HdArnoldInstancer : public HdInstancer {
public:
    /// Creates an instance of HdArnoldInstancer.
    ///
    /// @param renderDelegate Pointer to the render delegate creating the
    ///  instancer.
    /// @param sceneDelegate Pointer to Hydra Scene Delegate.
    /// @param id Path to the instancer.
    HDARNOLD_API
    HdArnoldInstancer(HdArnoldRenderDelegate* renderDelegate, HdSceneDelegate* sceneDelegate, const SdfPath& id);

    /// Destructor for HdArnoldInstancer.
    ~HdArnoldInstancer() override = default;
    HDARNOLD_API
    void Sync(HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits) override;

    /// Selects the instance primvars set on an Arnold instancer node (see SetPrimvars).
    ///
    /// The instances of a mesh with a mesh light are made by two Arnold instancers, one for the
    /// mesh and one for the light (see HdArnoldShape::SetInstancedLight). The primvars setting
    /// mesh light parameters (see HdArnoldGetMeshLightParameter) go to the light one.
    enum class PrimvarFilter {
        All,         ///< All the primvars.
        NoMeshLight, ///< All the primvars but the ones setting mesh light parameters, and arnold:light.
        MeshLight,   ///< Only the primvars setting mesh light parameters, named after the parameters.
    };

    /// Calculates the matrices for all instances for a given shape, including sampling multiple times.
    ///
    /// @param prototypeId ID of the instanced shape.
    /// @param sampleArray Output struct to hold time sampled matrices.
    /// @param filter Instance primvars to set on the instancers.
    HDARNOLD_API
    void CreateArnoldInstancer(HdArnoldRenderDelegate* renderDelegate,
        const SdfPath& prototypeId, std::vector<AtNode *> &instancers,
        PrimvarFilter filter = PrimvarFilter::All);

    /// Creates a single Arnold instancer node rendering all the instances of a prototype, through
    /// this instancer and its parents, with their combined matrices instead of a chain of Arnold
    /// instancers (see CreateArnoldInstancer). The prototype nodes are not set.
    ///
    /// It is used for the mesh lights (see HdArnoldShape::SetInstancedLight): the Arnold instancer
    /// makes an instance of the mesh for each instance of a mesh light, but it doesn't render the
    /// ones of a mesh light instanced by a chain of instancers.
    ///
    /// The instance primvars of this instancer and of its parents are expanded over all the
    /// instances, the ones of the deeper instancers overriding the ones of their parents.
    ///
    /// @param prototypeId ID of the instanced prim.
    /// @param name Name of the Arnold instancer node.
    /// @param filter Instance primvars to set on the instancer.
    /// @return The Arnold instancer node, or nullptr if there are no instances.
    HDARNOLD_API
    AtNode* CreateFlattenedArnoldInstancer(
        HdArnoldRenderDelegate* renderDelegate, const SdfPath& prototypeId, const AtString& name,
        PrimvarFilter filter = PrimvarFilter::All);


    /// Instances the prototype node with its instance_matrix, and declares the instance primvars on it.
    ///
    /// @param instancePrimvars Output names of the instance primvars declared on the prototype node.
    HDARNOLD_API
    bool ComputeShapeInstancesTransforms(HdArnoldRenderDelegate* renderDelegate, const SdfPath& prototypeId,
        AtNode *prototypeNode, std::vector<TfToken>& instancePrimvars);

    HDARNOLD_API
    void ApplyInstancerVisibilityToArnoldNode(AtNode *node);

    /// Sets the primvars on the instancer node.
    ///
    /// Nested instance parameters are not currently supported. If the instanceCount does not match the number
    /// of values in a primvar, the primvar is going to be ignored.
    ///
    /// @param node Pointer to the Arnold instancer node.
    /// @param prototypeId ID of the prototype being instanced.
    /// @param totalInstanceCount Total number of instances.
    /// @param childInstanceCount Number of child instances (for nested instancers)
    /// @param parentInstanceCount Returns the number of parent instances (for nested instancers)
    /// @param filter Instance primvars to set.
    HDARNOLD_API
    void SetPrimvars(AtNode* node, const SdfPath& prototypeId, size_t totalInstanceCount, HdArnoldRenderDelegate* renderDelegate,
        PrimvarFilter filter = PrimvarFilter::All);

    /// Gathers the light-link categories of the instances of a prototype, from the instance
    /// categories of this instancer and of its parent instancers.
    ///
    /// Per-instance values can only be set on the leaf node of the Arnold instancer chain
    /// (see CreateArnoldInstancer), so the result is indexed by the instances of this
    /// instancer. The categories of the parent instances are added to all of them: when the
    /// parent instances don't share the same categories, their union is used.
    ///
    /// @param prototypeId ID of the instanced shape.
    /// @return The sorted categories of each instance, a single entry if all the instances
    ///  share the same categories, or nothing if none of them has categories.
    HDARNOLD_API
    std::vector<VtArray<TfToken>> ComputeInstanceCategories(const SdfPath& prototypeId);

    /// Gathers the arnold primvars of the instances of a prototype (primvars:arnold:xyz) that set a
    /// parameter of the prototype node which an Arnold ginstance doesn't have, so that the instances
    /// can't override it (e.g. subdiv_iterations, inherited from an ancestor of native instances, #2096).
    ///
    /// The prototype node is shared by all the instances, so a primvar is only returned when all the
    /// instances have the same value. The primvars of this instancer take precedence over the ones of
    /// its parent instancers.
    ///
    /// @param prototypeId ID of the instanced shape.
    /// @param prototypeEntry Node entry of the Arnold node of the instanced shape.
    /// @param primvars Output constant primvars, with the value shared by all the instances.
    HDARNOLD_API
    void ComputePrototypeParameterPrimvars(
        const SdfPath& prototypeId, const AtNodeEntry* prototypeEntry, HdArnoldPrimvarMap& primvars);

protected:
    /// Syncs the primvars for the instancer.
    ///
    /// Safe to call on multiple threads.
    HDARNOLD_API
    void _SyncPrimvars(HdDirtyBits dirtyBits, HdArnoldRenderParam* renderParam);

    /// Saves the sampling interval used for sampling the primvars related to the transform
    /// Returns true if the value has changed
    inline bool UpdateSamplingInterval(GfVec2f samplingInterval)
    {
        bool hasChanged = samplingInterval != _samplingInterval;
        _samplingInterval = samplingInterval;
        return hasChanged;
    }
    /// @brief Resamples the stored sampled primvars. This is necessary when the sampling interval has changed
    void ResampleInstancePrimvars();

    void AddInstancePrimvarsWithIndices(HdArnoldRenderDelegate* renderDelegate, AtNode* prototypeNode,
        const VtIntArray& expandedIndices, std::vector<TfToken>& instancePrimvars);

    HdArnoldRenderDelegate* _delegate = nullptr;
    std::mutex _mutex;                                ///< Mutex to safe-guard calls to _SyncPrimvars.
    HdArnoldPrimvarMap _primvars;                     ///< Unordered map to store all the primvars.
    HdArnoldSampledType<VtMatrix4dArray> _transforms; ///< Sampled instance transform values.
    HdArnoldSampledType<VtVec3fArray> _translates;    ///< Sampled instance translate values.
    // Newer versions use GfQuatH arrays instead of GfVec4f arrays.
    HdArnoldSampledType<VtQuathArray> _rotates; ///< Sampled instance rotate values.
    HdArnoldSampledType<VtVec3fArray> _scales; ///< Sampled instance scale values.
    int _deformKeys = -1; ///< Number of samples to consider, -1 means deactivated

private:
    /// Queries the Hydra visibility of the instancer prim.
    ///
    /// Mirrors HdStInstancer / hdPrman: when the point instancer prim itself is hidden
    /// (e.g. USD visibility=invisible flattened onto the instancer), instance creation must
    /// be gated off. This is queried live rather than cached because the prototype rprim's
    /// _SyncInstances (which drives instance creation) may run before this instancer's Sync.
    ///
    /// @return true if the instancer prim is visible.
    bool _IsInstancerVisible() const { return GetDelegate()->GetVisible(GetId()); }

    /// Sets the instance primvars on an Arnold instancer node (see SetPrimvars).
    ///
    /// @param indices Index of the primvar value of each instance of the node.
    void _SetPrimvars(AtNode* node, const VtIntArray& indices, PrimvarFilter filter, HdArnoldRenderDelegate* renderDelegate);

    /// Sets the instance primvars of this instancer and of its parents on a flattened instancer
    /// node (see CreateFlattenedArnoldInstancer).
    void _SetFlattenedPrimvars(AtNode* node, const SdfPath& prototypeId, size_t totalInstanceCount,
        PrimvarFilter filter, HdArnoldRenderDelegate* renderDelegate);

    void ComputeSampleMatrixArray(HdArnoldRenderDelegate* renderDelegate, const VtIntArray &instanceIndices, HdArnoldSampledMatrixArrayType &sampleArray);
    // Internal helper: returns combined matrices in double precision for recursive combination.
    int ComputeSampleMatrixArrayRecursiveInternal(HdArnoldRenderDelegate *renderDelegate, HdArnoldSampledMatrixArrayType &sampleArray, const SdfPath& prototypeId);
    // Public entry point: outputs VtArray<GfMatrix4f> values (same layout as AtMatrix) for direct
    // sharing with Arnold, avoiding a separate double-precision allocation at the call site.
    int ComputeSampleMatrixArrayRecursive(HdArnoldRenderDelegate *renderDelegate, HdArnoldSampledPrimvarType &sampleArray, const SdfPath& prototypeId);

    GfVec2f _samplingInterval = {0.f, 0.f}; //< Keep track of the primvar sampling interval used 
    ArrayHandler _arrayHandler; ///< Manages shared matrix array buffers to avoid extra copies in Arnold

};

PXR_NAMESPACE_CLOSE_SCOPE
