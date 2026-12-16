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
/// @file mesh.h
///
/// Utilities for translating Hydra Meshes for the Render Delegate.
#pragma once

#include "api.h"

#include <ai.h>
#include <mutex>

#include <pxr/pxr.h>

#include <pxr/imaging/hd/mesh.h>

#include "hdarnold.h"
#include "render_delegate.h"
#include "rprim.h"
#include "utils.h"
#include "shared_arrays.h"
#include <shape_utils.h>

PXR_NAMESPACE_OPEN_SCOPE

/// Utility class for translating Hydra Mesh to Arnold Polymesh.
class HdArnoldMesh : public HdArnoldRprim<HdMesh> {
public:
    /// Constructor for HdArnoldMesh.
    ///
    /// @param renderDelegate Pointer to the Render Delegate.
    /// @param id Path to the mesh.
    HDARNOLD_API
    HdArnoldMesh(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id);

    /// Destructor for HdArnoldMesh.
    ///
    /// Destory all Arnold Polymeshes and Ginstances.
    ~HdArnoldMesh();

    /// Syncs the Hydra Mesh to the Arnold Polymesh.
    ///
    /// @param sceneDelegate Pointer to the Scene Delegate.
    /// @param renderParam Pointer to a HdArnoldRenderParam instance.
    /// @param dirtyBits Dirty Bits to sync.
    /// @param reprToken Token describing the representation of the mesh.
    HDARNOLD_API
    void Sync(
        HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits,
        const TfToken& reprToken) override;

    /// Returns the initial Dirty Bits for the Primitive.
    ///
    /// @return Initial Dirty Bits.
    HDARNOLD_API
    HdDirtyBits GetInitialDirtyBitsMask() const override;

protected:
    HDARNOLD_API
    AtNode *_GetMeshLight(HdSceneDelegate* sceneDelegate, const SdfPath& id);

    /// Returns true if this mesh has a mesh light.
    bool _HasMeshLight(HdSceneDelegate* sceneDelegate, const SdfPath& id) const;

    /// Returns the mesh light of a mesh with the UsdLux MeshLightAPI, or nullptr.
    AtNode *_GetMeshLightAPINode(HdSceneDelegate* sceneDelegate, const SdfPath& id) const;

    /// Applies the UsdLux light:materialSyncMode of the mesh light to the shaders assigned to this mesh,
    /// to its visibility and to the color of the light.
    ///
    /// @param shaders The shaders assigned to the mesh, the last one being the shader of the whole mesh.
    void _ApplyMaterialSyncMode(HdSceneDelegate* sceneDelegate, const SdfPath& id, AtNode** shaders, size_t numShaders);

    /// Unlinks the light color from the glow tint of materialGlowTintsLight, giving it back its own color.
    void _UnlinkGlowTint();

    /// Destroys the nodes created by _ApplyMaterialSyncMode.
    void _ClearMaterialSyncNodes();

    /// Updates the dependencies of this mesh : the materials assigned to it, and the
    /// UsdLux light filters of its mesh light.
    void _TrackDependencies(const SdfPath& id);

    HdArnoldRenderDelegate::PathSetWithDirtyBits _materialDependencies; ///< Materials assigned to this mesh.
    SdfPathVector _lightFilterPaths;  ///< Light filters (light:filters) of the mesh light.
    VtArray<std::string> _nodeGraphLightFilters; ///< Names of the mesh light filters coming from its node graph.
    bool _hasLightFilters = false;    ///< Whether filters were set on the mesh light.
    HdArnoldPrimvarMap _primvars;     ///< Precomputed list of primvars.
    size_t _lightGroupsHash = 0;      ///< Hash of the arnold light and shadow group primvars, 0 when there are none.
    HdArnoldSubsets _subsets;         ///< Material ids from subsets.
    VtValue _vertexCountsVtValue;      ///< Vertex nsides. We need to keep it alive for left handed geometries.
    bool _isLeftHanded = false;       ///< Whether the geometry is left handed or not.
    bool _useSubdiv = false;       ///< Whether the geometry use subdivision.
    size_t _vertexCountSum = 0;       ///< Sum of the vertex counts array.
    size_t _numberOfPositionKeys = 1; ///< Number of vertex position keys for the mesh.
    MeshHoleFilter _holeFilter;       ///< Cached membership/offset tables for USD holeIndices filtering.
    AtNode *_geometryLight = nullptr; ///< Eventual mesh light for this polymesh
    // Nodes for the materialSyncMode of the mesh light, see _ApplyMaterialSyncMode.
    AtNode *_lightSurface = nullptr;      ///< noMaterialResponse: flat shader showing the light on the mesh.
    AtNode *_lightSurfaceColor = nullptr; ///< noMaterialResponse: the radiance of the light, for _lightSurface.
    AtNode *_glowColor = nullptr;         ///< materialGlowTintsLight: emission color times weight of the material.
    AtNode *_glowTint = nullptr;          ///< materialGlowTintsLight: _glowColor times the light color.
    std::string _glowTintLight;           ///< Name of the light whose color is linked to _glowTint.
    SdfPath _meshLightAPIPath;            ///< Light prim of the MeshLightAPI, that the mesh depends on.
    SdfPath _glowMaterialPath;            ///< Material whose emission tints the light, that the mesh depends on.
    ArrayHandler _arrayHandler; ///< Structure managing the Vt and At arrays of the scene
};

PXR_NAMESPACE_CLOSE_SCOPE
