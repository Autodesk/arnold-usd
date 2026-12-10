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
#include "mesh.h"
#include "coord_sys.h"
#include "light.h"
#include <pxr/base/trace/trace.h>

#include <pxr/base/gf/vec2f.h>
#include <pxr/imaging/pxOsd/tokens.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usdLux/tokens.h>

#include <constant_strings.h>
#include <shape_utils.h>

#include "hdarnold.h"
#include "instancer.h"
#include "node_graph.h"

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (st)
    (uv)
    (catmark)
    ((arnoldSubdivIterations, "arnold:subdiv_iterations"))
    ((arnoldSubdivType, "arnold:subdiv_type"))
    ((arnoldUseLightGroup, "arnold:use_light_group"))
    ((arnoldLightGroup, "arnold:light_group"))
    ((arnoldUseShadowGroup, "arnold:use_shadow_group"))
    ((arnoldShadowGroup, "arnold:shadow_group"))
    ((arnoldIntensity, "arnold:intensity"))
    ((arnoldLightIntensity, "arnold:light:intensity"))
    // Name of the light prim that meshLightResolvingSIP adds under a mesh with the MeshLightAPI
    (arnoldMeshLight)
);
// clang-format on

namespace {

int HdArnoldSharePositionFromPrimvar(AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate, const AtString& paramName,
    const HdArnoldRenderParam* param, int deformKeys = HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES,
    const HdArnoldPrimvarMap* primvars = nullptr,  HdArnoldSampledPrimvarType *pointsSample = nullptr,  HdMesh *mesh=nullptr)
{
   // HdArnoldSampledPrimvarType sample;
    if (pointsSample != nullptr) {
        
        // If pointsSamples has counts it means that the points are computed (skinned)
        if (pointsSample->count == 0) {
            SamplePrimvar(
                sceneDelegate, id, HdTokens->points, param->GetShutterRange(), pointsSample);
        }

        // Check if we can/should extrapolate positions based on velocities/accelerations.
        HdArnoldSampledType<VtVec3fArray> xf;
        HdArnoldUnboxSample(*pointsSample, xf);
        const auto extrapolatedCount = ExtrapolatePositions(node, paramName, xf, param, deformKeys, primvars);
        if (extrapolatedCount != 0) {
            // If the points were extrapolated, we used an arnold array and we don't need the pointsSamples anymore,
            // we need to delete its content.
            pointsSample->Resize(0);
            return extrapolatedCount;
        }

        // Check if we have varying topology
        if (IsVaryingTopology(xf)) {
            // Varying topology, and no velocity. Let's choose which time sample to pick.
            // Ideally we'd want time = 0, as this is what will correspond to the amount of 
            // expected vertices in other static arrays (like vertex indices). But we might
            // not always have this time in our list, so we'll use the first positive time
            int timeIndex = GetReferenceTimeIndex(xf);

            // Just export a single key since the number of vertices change along the shutter range,
            // and we don't have any velocity / acceleration data
            auto value = xf.values[timeIndex];
            auto time = xf.times[timeIndex];
            pointsSample->Resize(1);
            pointsSample->values[0] = VtValue(value);
            pointsSample->times[0] = time;
        } else {
            // Arnold needs equaly spaced samples, we want to make sure the pointsamples are correct
            TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> timeSamples;
            GetShutterTimeSamples(param->GetShutterRange(), xf.count, timeSamples);
            for (size_t index = 0; index < xf.count; index++) {
                pointsSample->values[index] = xf.Resample(timeSamples[index]);
                pointsSample->times[index] = timeSamples[index];
            }
        }
        return pointsSample->count;
    }

    return 1;
}

/** 
  If normals have a different amount of keys than the vertex positions,
  Arnold will return an error. This function will handle the remapping, 
  by eventually interpolating the input values.
**/

void _RemapNormalKeys(size_t requiredCount, HdArnoldSampledPrimvarType &sample)
{
    auto origValues = sample.values;
    size_t inputCount = sample.count;
    sample.values.clear();
    sample.times.clear();

    for (size_t t = 0; t < requiredCount; ++t) {
        float remappedInput = (requiredCount > 1) ? 
            float(t) / float(requiredCount - 1) : 0;

        sample.times.push_back(remappedInput);
        remappedInput *= inputCount;
        int floorIndex = (int) remappedInput;
        float remappedDelta = remappedInput - floorIndex;
        if (remappedDelta < AI_EPSILON || size_t(floorIndex + 1) >= inputCount) {
            // If there's no need to interpolate, we copy the input VtValue for this key
            sample.values.push_back(origValues[std::min(floorIndex, (int)inputCount - 1)]);
        } else {
            // We need to interpolate between 2 keys
            VtValue valueFloor = origValues[floorIndex];
            VtValue valueCeil = origValues[floorIndex + 1];
            if (valueFloor.IsHolding<VtArray<GfVec3f>>() && 
                valueCeil.IsHolding<VtArray<GfVec3f>>()) {
                // Since the VtValues hold an array of vectors, we need to interpolate
                // each of them separately 
                const VtArray<GfVec3f> &normalsFloor = valueFloor.Get<VtArray<GfVec3f>>();
                VtArray<GfVec3f> normalsInterp = normalsFloor;
                
                const VtArray<GfVec3f> &normalsCeil = valueCeil.Get<VtArray<GfVec3f>>();
                if (normalsFloor.size() == normalsCeil.size()) {
                    for (size_t n = 0; n < normalsFloor.size(); ++n) {
                        normalsInterp[n] = (normalsCeil[n] * remappedDelta) +
                            (normalsFloor[n] * (1.f - remappedDelta));
                        normalsInterp[n].Normalize(); // normals need to be normalized
                    }
                } 
                sample.values.push_back(VtValue::Take(normalsInterp));
            }
        }
    }
    sample.count = requiredCount;
}

} // namespace

HdArnoldMesh::HdArnoldMesh(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
    : HdArnoldRprim<HdMesh>(str::polymesh, renderDelegate, id)
{
    // The default value is 1, which won't work well in a Hydra context.
    AiNodeSetByte(GetArnoldNode(), str::subdiv_iterations, 0);
    // Before Arnold 7.2.0.0, polymesh smoothing was disabled by default.
    // But we actually want it to default to true as in the arnold plugins
#if ARNOLD_VERSION_NUM < 70200    
    AiNodeSetBool(GetArnoldNode(), str::smoothing, true);
#endif
}

HdArnoldMesh::~HdArnoldMesh() {
    _ReleaseGeometryDedup();
    _ClearMaterialSyncNodes();
    if (_geometryLight) {
        _renderDelegate->UnregisterMeshLight(_geometryLight);
    }
#if SHARED_ARRAYS_USE_GLOBAL_MAP == 0
    // Reset the shared buffers
    // We are assuming there is only one reference pointing on each of them. If this is not the
    // case, the following code will not correctly deallocate the VtValue and pointers in Arnold could
    // be pointing to deallocated memory.
    AtNode *node = GetArnoldNode();
    if (node && !_arrayHandler.empty()) {
        AiNodeResetParameter(node, str::nsides);
        AiNodeResetParameter(node, str::vidxs);
        AiNodeResetParameter(node, str::vlist);
        AiNodeResetParameter(node, str::nlist);
        AiNodeResetParameter(node, str::nidxs); // nidxs might be shared with vidx so we need to reset it as well
        AiNodeResetParameter(node, str::uvlist);
        AiNodeResetParameter(node, str::uvidxs);// uvidxs might be shared with vidx so we need to reset it as well
    }

    // We the ArrayHolder should be empty, otherwise it means that we are potentially destroying
    // shared VtArray buffers still used in Arnold. We check this condition in debug mode.
    assert(_arrayHandler.empty());
#endif
}

void HdArnoldMesh::Sync(
    HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits, const TfToken& reprToken)
{
    AiProfileBlock("hydra_proc:HdArnoldMesh:Sync"); 
    TRACE_FUNCTION();
    if (!GetRenderDelegate()->CanUpdateScene())
        return;

    TF_UNUSED(reprToken);
    HdArnoldRenderParamInterrupt param(renderParam);
    const auto& id = GetId();
    AtNode* node = GetArnoldNode();

    // If the primitive is invisible for hydra, we want to skip it here
    if (SkipHiddenPrim(sceneDelegate, id, dirtyBits, param))
        return;
    HdArnoldSampledPrimvarType _pointsSample;
    // DirtyNormals must also trigger the primvar refresh below: when a deforming mesh advances in
    // time, Hydra reports authored normal changes as DirtyNormals (not DirtyPrimvar), so gating only
    // on DirtyPrimvar leaves the Arnold nlist stale relative to the updated points.
    bool dirtyPrimvars = HdArnoldGetComputedPrimvars(sceneDelegate, id, *dirtyBits, _primvars, nullptr, &_pointsSample) ||
                               (*dirtyBits & (HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyNormals));

    // We need to set the deform keys first if it is specified
    VtValue deformKeysVal = sceneDelegate->Get(id, str::t_deformKeys);
    if (deformKeysVal.IsHolding<int>()) {
        SetDeformKeys(deformKeysVal.UncheckedGet<int>());
    } else {
        SetDeformKeys(-1);
    }
    
    bool positionsChanged = false;

    // The primvars that don't exist anymore, whose values must be removed from the polymesh
    TfTokenVector removedPrimvars;
    if (dirtyPrimvars) {
        // This needs to be called before HdArnoldSetPositionFromPrimvar otherwise
        // the velocity primvar might not be present in our list #1994
        HdArnoldGetPrimvars(sceneDelegate, id, *dirtyBits, _primvars, nullptr, &removedPrimvars);
    }
    // The arnold light group primvars change the light linking, which is applied again after the primvars (#2835).
    // Only check them on DirtyPrimvar, so that deforming meshes don't apply the light linking on every frame.
    // HdArnoldGetPrimvars flags all the primvars as dirtied, so the values are hashed to only apply the light linking
    // again (and sync the instances of an instanced mesh) when a group primvar was added, removed or edited.
    bool dirtyLightGroups = false;
    if (*dirtyBits & HdChangeTracker::DirtyPrimvar) {
        size_t lightGroupsHash = 0;
        for (const auto& groupPrimvar : {_tokens->arnoldUseLightGroup, _tokens->arnoldLightGroup,
                                         _tokens->arnoldUseShadowGroup, _tokens->arnoldShadowGroup}) {
            auto it = _primvars.find(groupPrimvar);
            if (it != _primvars.end())
                lightGroupsHash = TfHash::Combine(lightGroupsHash, groupPrimvar, it->second.value.GetHash());
        }
        dirtyLightGroups = lightGroupsHash != _lightGroupsHash;
        _lightGroupsHash = lightGroupsHash;
    }

    // Fetched at most once per Sync, for both the deduplication and the topology translation.
    std::optional<HdMeshTopology> topologyCache;
    auto getMeshTopology = [&]() -> const HdMeshTopology& {
        if (!topologyCache.has_value())
            topologyCache = GetMeshTopology(sceneDelegate);
        return *topologyCache;
    };

    _SyncGeometryDedup(
        sceneDelegate, id, str::polymesh, _primvars, _pointsSample, true, dirtyBits, dirtyPrimvars, param,
        [&](uint64_t& hash) {
            // Geom subsets and mesh lights are not supported.
            const HdMeshTopology& topology = getMeshTopology();
            if (!topology.GetGeomSubsets().empty() || _HasMeshLight(sceneDelegate, id))
                return false;
            // Creases are not part of the topology, and the display style sets the subdivision.
            hash = TfHash::Combine(
                topology.ComputeHash(), GetSubdivTags(sceneDelegate).ComputeHash(),
                GetDisplayStyle(sceneDelegate).refineLevel);
            return true;
        });
    node = GetArnoldNode();

    // A duplicate shares the geometry of its canonical, and has no geom subsets.
    if (_IsDuplicate()) {
        _subsets.clear();
    } else if (_primvars.count(HdTokens->points) != 0) {
        _numberOfPositionKeys = 1;
    } else if (HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points)) {
        param.Interrupt();
        _numberOfPositionKeys = HdArnoldSharePositionFromPrimvar(node, id, sceneDelegate, str::vlist, param(), GetDeformKeys(), &_primvars, &_pointsSample, this);
        // If the points were extrapolated, _pointsSample is now empty
        if (_pointsSample.count) {
            AiNodeSetArray(node, str::vlist, _arrayHandler.CreateAtArrayFromTimeSamples<VtVec3fArray>(_pointsSample));
        }
    }
    TfToken scheme;
    // We have to flip the orientation if it's left handed.
    const auto dirtyTopology = HdChangeTracker::IsTopologyDirty(*dirtyBits, id);
    if (dirtyTopology && !_IsDuplicate()) {
        const HdMeshTopology& topology = getMeshTopology();
        _isLeftHanded = topology.GetOrientation() == PxOsdOpenSubdivTokens->leftHanded;
        param.Interrupt();
        // Keep a reference on the vertex buffers as long as this object is live
        // We try to keep the buffer consts as otherwise usd will duplicate them (COW)
        const VtIntArray &vertexCounts = topology.GetFaceVertexCounts();
        const VtIntArray &vertexIndices = topology.GetFaceVertexIndices();

        auto numFaces = topology.GetNumFaces();

        // Determine hole faces for non-subdivided meshes.
        // USD holeIndices marks faces as invisible — we remove them from the topology.
        const VtIntArray &holeIndices = topology.GetHoleIndices();
        const bool isSubdivided = topology.GetScheme() != PxOsdOpenSubdivTokens->none;
        if (!isSubdivided && !holeIndices.empty()) {
            _holeFilter.Build(holeIndices, vertexCounts);
        } else {
            _holeFilter.Clear();
        }

        // Build filtered topology if there are holes
        VtIntArray filteredCounts;
        VtIntArray filteredIndices;
        const VtIntArray *activeCounts = &vertexCounts;
        const VtIntArray *activeIndices = &vertexIndices;

        if (!_holeFilter.Empty()) {
            filteredCounts = vertexCounts;
            _holeFilter.FilterUniformArray(filteredCounts);
            filteredIndices = vertexIndices;
            _holeFilter.FilterFaceVaryingArray(filteredIndices);
            numFaces = static_cast<int>(filteredCounts.size());
            activeCounts = &filteredCounts;
            activeIndices = &filteredIndices;
        }

        // Check if the vertex count buffer contains negative value
        const bool hasNegativeValues = std::any_of(activeCounts->cbegin(), activeCounts->cend(), [](int i) {return i < 0;});
        _vertexCountSum = 0;
        // If the buffer is left handed or has negative values, we must allocate a new one to make it work with arnold
        if (_isLeftHanded || hasNegativeValues) {
            VtIntArray vertexCountsTmp = *activeCounts;
            VtIntArray vertexIndicesTmp = *activeIndices;
            assert(vertexCountsTmp.size() == (size_t)numFaces);
            if (Ai_unlikely(hasNegativeValues)) {
                std::transform(vertexCountsTmp.cbegin(), vertexCountsTmp.cend(), vertexCountsTmp.begin(), [] (const int i){return i < 0 ? 0 : i;});
            }
            if (_isLeftHanded) {
                for (int i = 0; i < numFaces; ++i) {
                    const int vertexCount = vertexCountsTmp[i];
                    for (int vertexIdx = 0; vertexIdx < vertexCount; vertexIdx += 1) {
                        vertexIndicesTmp[_vertexCountSum + vertexCount - vertexIdx - 1] = (*activeIndices)[_vertexCountSum + vertexIdx];
                    }
                    _vertexCountSum += vertexCount;
                }
            } else {
                _vertexCountSum = std::accumulate(activeCounts->cbegin(), activeCounts->cend(), 0);
            }
            // Keep the buffers alive
            _vertexCountsVtValue = VtValue(vertexCountsTmp);
            AiNodeSetArray(GetArnoldNode(), str::nsides, _arrayHandler.CreateAtArrayFromVtArray(vertexCountsTmp, AI_TYPE_UINT));
            AiNodeSetArray(GetArnoldNode(), str::vidxs, _arrayHandler.CreateAtArrayFromVtArray(vertexIndicesTmp, AI_TYPE_UINT));

        } else {
            _vertexCountSum = std::accumulate(activeCounts->cbegin(), activeCounts->cend(), 0);
            // Keep the buffers alive
            _vertexCountsVtValue = VtValue(*activeCounts);
            AiNodeSetArray(GetArnoldNode(), str::nsides, _arrayHandler.CreateAtArrayFromVtArray(*activeCounts, AI_TYPE_UINT));
            AiNodeSetArray(GetArnoldNode(), str::vidxs, _arrayHandler.CreateAtArrayFromVtArray(*activeIndices, AI_TYPE_UINT));
        }

        scheme = topology.GetScheme();
        bool useSubdiv = scheme != PxOsdOpenSubdivTokens->none;
        if (useSubdiv != _useSubdiv) {
            dirtyPrimvars = true;
        }
        _useSubdiv = useSubdiv;
        if (_useSubdiv && (scheme == PxOsdOpenSubdivTokens->catmullClark || scheme == _tokens->catmark)) {
            AiNodeSetStr(node, str::subdiv_type, str::catclark);
        } else {
            AiNodeSetStr(node, str::subdiv_type, str::none);
        }
        // Build shidxs; if holes were removed we need to filter the result
        AiNodeSetArray(node, str::shidxs, HdArnoldGetShidxs(topology.GetGeomSubsets(), topology.GetNumFaces(), _subsets));
        if (!_holeFilter.Empty()) {
            AtArray* shidxsArray = AiNodeGetArray(node, str::shidxs);
            if (shidxsArray) {
                const uint32_t numElements = AiArrayGetNumElements(shidxsArray);
                std::vector<uint8_t> shidxs(numElements);
                for (uint32_t i = 0; i < numElements; ++i)
                    shidxs[i] = AiArrayGetByte(shidxsArray, i);
                if (_holeFilter.FilterUniformArray(shidxs)) {
                    AiNodeSetArray(node, str::shidxs,
                        AiArrayConvert(shidxs.size(), 1, AI_TYPE_BYTE, shidxs.data()));
                }
            }
        }
    }

    CheckVisibilityAndSidedness(sceneDelegate, id, dirtyBits, param);
    if (HdChangeTracker::IsDisplayStyleDirty(*dirtyBits, id) && !_IsDuplicate()) {
        param.Interrupt();
        const auto displayStyle = GetDisplayStyle(sceneDelegate);
        // In Hydra, GetDisplayStyle will return a refine level between [0, 8]. 
        // But this is too much for Arnold subdivision iterations, which will quadruple the amount of polygons 
        // at every iteration. So we're remapping this to be between 0 and 3 (see #931)
        int subdivLevel = (displayStyle.refineLevel <= 0) ? 0 : int(std::log2(float(displayStyle.refineLevel)));
        AiNodeSetByte(
            node, str::subdiv_iterations, static_cast<uint8_t>(subdivLevel));
    }

    HdArnoldRenderParam * arnoldRenderParam = reinterpret_cast<HdArnoldRenderParam*>(_renderDelegate->GetRenderParam());
    auto transformDirtied = false;
    if (HdChangeTracker::IsTransformDirty(*dirtyBits, id)) {
        param.Interrupt();
        HdArnoldSetTransform(node, sceneDelegate, GetId(), arnoldRenderParam->GetShutterRange());
        transformDirtied = true;
    }

    if (HdChangeTracker::IsSubdivTagsDirty(*dirtyBits, id) && !_IsDuplicate()) {
        param.Interrupt();
        const auto subdivTags = GetSubdivTags(sceneDelegate);
        ArnoldUsdReadCreases(
            node, subdivTags.GetCornerIndices(), subdivTags.GetCornerWeights(),
            subdivTags.GetCreaseIndices(), subdivTags.GetCreaseLengths(), subdivTags.GetCreaseWeights());
    }
    auto materialsAssigned = false;
    auto assignMaterials = [&]() {
        // Materials have already been assigned.
        if (materialsAssigned) {
            return;
        }
        materialsAssigned = true;
        const auto numSubsets = _subsets.size();
        const auto numShaders = numSubsets + 1;
        const auto isVolume = !_IsDuplicate() && _IsVolume();
        // Shared materials bound by different rprims to different cameras each
        // resolve to their own camera through this per-rprim remap (see the
        // remap-aware HdArnoldNodeGraph::GetCached*Shader).
        const auto coordSysBinding = HdArnoldGetCoordSysBinding(sceneDelegate, id);
        auto* shaderArray = AiArrayAllocate(numShaders, 1, AI_TYPE_POINTER);
        auto* dispMapArray = AiArrayAllocate(numShaders, 1, AI_TYPE_POINTER);
        auto* shader = static_cast<AtNode**>(AiArrayMap(shaderArray));
        auto* dispMap = static_cast<AtNode**>(AiArrayMap(dispMapArray));
        HdArnoldRenderDelegate::PathSetWithDirtyBits nodeGraphs;
        auto setMaterial = [&](const SdfPath& materialId, size_t arrayId) {
            nodeGraphs.insert({materialId, HdChangeTracker::DirtyMaterialId});
            auto* material = HdArnoldNodeGraph::GetNodeGraph(sceneDelegate->GetRenderIndex(), materialId, _renderDelegate);
            if (material == nullptr) {
                shader[arrayId] = isVolume ? GetRenderDelegate()->GetFallbackVolumeShader()
                                           : GetRenderDelegate()->GetFallbackSurfaceShader();
                dispMap[arrayId] = nullptr;
            } else {
                shader[arrayId] = isVolume ? material->GetCachedVolumeShader(coordSysBinding)
                                           : material->GetCachedSurfaceShader(coordSysBinding);
                dispMap[arrayId] = material->GetCachedDisplacementShader(coordSysBinding);
            }
        };
        for (auto subset = decltype(numSubsets){0}; subset < numSubsets; ++subset) {
            setMaterial(_subsets[subset], subset);
        }
        setMaterial(sceneDelegate->GetMaterialId(id), numSubsets);
        if (!isVolume) {
            _ApplyMaterialSyncMode(sceneDelegate, id, shader, numShaders);
        }
        // Keep track of the materials assigned to this mesh
        _materialDependencies = std::move(nodeGraphs);
        _TrackDependencies(id);

        // The displacement belongs to the geometry, shared by a duplicate.
        if (_IsDuplicate()) {
            AiArrayUnmap(dispMapArray);
            AiArrayDestroy(dispMapArray);
        } else if (std::any_of(dispMap, dispMap + numShaders, [](AtNode* disp) { return disp != nullptr; })) {
            AiArrayUnmap(dispMapArray);
            AiNodeSetArray(node, str::disp_map, dispMapArray);
        } else {
            AiArrayUnmap(dispMapArray);
            AiArrayDestroy(dispMapArray);
            // Arnold drops a disp_map holding no displacement to null, and resetting it from
            // there counts as a change that rebuilds the mesh, so only reset one that still
            // holds a displacement.
            const auto* currentDispMap = AiNodeGetArray(node, str::disp_map);
            if (currentDispMap != nullptr && AiArrayGetNumElements(currentDispMap) > 0) {
                AiNodeResetParameter(node, str::disp_map);
            }
        }
        AiArrayUnmap(shaderArray);
        AiNodeSetArray(node, str::shader, shaderArray);
    };

    if (dirtyPrimvars && !_IsDuplicate()) {
        _visibilityFlags.ClearPrimvarFlags();
        _sidednessFlags.ClearPrimvarFlags();
        _autobumpVisibilityFlags.ClearPrimvarFlags();
        param.Interrupt();
        const auto isVolume = _IsVolume();
        AtNode *meshLight = _GetMeshLight(sceneDelegate, id);
        if (meshLight == nullptr) {
            _nodeGraphLightFilters.clear();
            _hasLightFilters = false;
        }
        const VtIntArray *leftHandedVertexCounts = _isLeftHanded ? & _vertexCountsVtValue.UncheckedGet<VtIntArray>() : nullptr;
        // These primvars set builtin parameters of the polymesh (see below)
        static const HdArnoldBuiltinPrimvars builtinPrimvars = {
            {HdTokens->normals, str::nlist}, {HdTokens->normals, str::nidxs},
            {_tokens->st, str::uvlist}, {_tokens->st, str::uvidxs},
            {_tokens->uv, str::uvlist}, {_tokens->uv, str::uvidxs}};
        HdArnoldRemovePrimvars(node, removedPrimvars, builtinPrimvars);
        if (meshLight) {
            // A removed intensity primvar resets the light intensity. The intensity of an instanced
            // mesh light is given back first, so that the next light instancer doesn't keep the
            // removed value (see HdArnoldShape::RestoreInstancedLightIntensity). If the other
            // spelling of the primvar is still authored, it is set again below.
            for (const auto& intensityPrimvar : {_tokens->arnoldIntensity, _tokens->arnoldLightIntensity}) {
                if (std::find(removedPrimvars.begin(), removedPrimvars.end(), intensityPrimvar) ==
                    removedPrimvars.end())
                    continue;
                GetShape().RestoreInstancedLightIntensity();
                AiNodeResetParameter(meshLight, str::intensity);
                for (const auto& otherPrimvar : {_tokens->arnoldIntensity, _tokens->arnoldLightIntensity}) {
                    auto it = _primvars.find(otherPrimvar);
                    if (it != _primvars.end())
                        it->second.dirtied = true;
                }
                break;
            }
        }
        for (const auto& removedPrimvar : removedPrimvars) {
            // Without these primvars, the subdivision comes back from the display style and the scheme
            if (removedPrimvar == _tokens->arnoldSubdivIterations) {
                const int refineLevel = GetDisplayStyle(sceneDelegate).refineLevel;
                AiNodeSetByte(node, str::subdiv_iterations,
                    static_cast<uint8_t>(refineLevel <= 0 ? 0 : int(std::log2(float(refineLevel)))));
            } else if (removedPrimvar == _tokens->arnoldSubdivType) {
                const TfToken scheme = getMeshTopology().GetScheme();
                AiNodeSetStr(node, str::subdiv_type,
                    (scheme == PxOsdOpenSubdivTokens->catmullClark || scheme == _tokens->catmark) ? str::catclark
                                                                                              : str::none);
            }
        }
        for (auto& primvar : _primvars) {
            auto& desc = primvar.second;
            // If the positions have changed, then all non-constant primvars must be updated
            // again, even if they haven't changed on the usd side, to avoid an arnold bug #2159
            bool needsUpdate = desc.NeedsUpdate() || 
                (positionsChanged && (desc.interpolation != HdInterpolationConstant));
            if (!needsUpdate) {
                continue;
            }

            if (desc.interpolation == HdInterpolationConstant) {
                // If we have a mesh light, we want to check for light attributes 
                // with a "light:" namespace
                if (meshLight) {
                    // ignore the attribute arnold:light which is just meant
                    // to trigger the creation of the mesh light
                    if (primvar.first == str::t_arnold_light)
                        continue;

                    // Normalize "arnold:light:attr" → "arnold:attr" so both prefixes
                    // share the same dispatch below. The instance primvars follow the same
                    // rule (see HdArnoldInstancer::PrimvarFilter).
                    const TfToken lightParam = HdArnoldGetMeshLightParameter(primvar.first);
                    if (!lightParam.IsEmpty()) {
                        const std::string primvarStr = "arnold:" + lightParam.GetString();
                        if (primvarStr == "arnold:shaders") {
                            // The filters of the node graph are kept, to be set below together with the
                            // UsdLux light filters. This primvar isn't visited in the syncs where it doesn't change.
                            std::vector<AtNode*> nodeGraphFilters;
                            HdArnoldLight::ComputeLightShaders(sceneDelegate, _renderDelegate, id,
                                TfToken(("primvars:" + std::string(primvar.first.GetText())).c_str()), meshLight,
                                &nodeGraphFilters);
                            _nodeGraphLightFilters = HdArnoldLight::GetLightFilterNames(nodeGraphFilters);
                        } else {
                            // The intensity of an instanced mesh light is carried by its instancer,
                            // which is rebuilt with the new one (see HdArnoldShape::SetInstancedLight).
                            if (primvarStr == "arnold:intensity")
                                GetShape().RestoreInstancedLightIntensity();
                            HdArnoldSetConstantPrimvar(
                                _geometryLight, TfToken(primvarStr.c_str()), desc.role, desc.value,
                                nullptr, nullptr, nullptr, _renderDelegate);
                        }
                        continue;
                    }
                }

                HdArnoldSetConstantPrimvar(
                    node, primvar.first, desc.role, desc.value, &_visibilityFlags, &_sidednessFlags,
                    &_autobumpVisibilityFlags, _renderDelegate);
            } else if (desc.interpolation == HdInterpolationVertex || desc.interpolation == HdInterpolationVarying) {
                if (primvar.first == _tokens->st || primvar.first == _tokens->uv) {
                    AiNodeSetArray(node, str::uvlist, _arrayHandler.CreateAtArrayFromVtValue<VtArray<GfVec2f>>(desc.value));
                    AiNodeSetArray(node, str::uvidxs, GenerateVertexIdxs(desc.valueIndices, AiNodeGetArray(node, str::vidxs)));    
                } else if (primvar.first == HdTokens->normals) {
                    // We only pass the normals if there is no subdivision, if there is subdivision the normals 
                    // will be regenerated by Arnold
                    if (!_useSubdiv) {
                        HdArnoldSampledPrimvarType sample;
                        sample.count = _numberOfPositionKeys;
                        VtIntArray arrayIndices;
                        // The number of motion keys has to be matched between points and normals, so if there are multiple
                        // position keys, so we are forcing the user to use the SamplePrimvars function.
                        if (desc.value.IsEmpty() || _numberOfPositionKeys > 1) {
                            SamplePrimvar(
                                sceneDelegate, id, HdTokens->normals, arnoldRenderParam->GetShutterRange(), &sample);
                            HdArnoldEnsureSamplesCount(arnoldRenderParam->GetShutterRange(), sample);
                        } else {
                            // HdArnoldSampledPrimvarType will be initialized with 3 samples.
                            // Here we need to clear them before we push the new description value
                            sample.values.clear();
                            sample.times.clear();
                            sample.values.push_back(desc.value);
                            sample.times.push_back(0.f);
                            sample.count = 1;
                            arrayIndices = desc.valueIndices;
                        }
                        if (sample.count != _numberOfPositionKeys) {
                            _RemapNormalKeys(_numberOfPositionKeys, sample);
                        }
                        AiNodeSetArray(node, str::nlist, _arrayHandler.CreateAtArrayFromTimeSamples<VtVec3fArray>(sample));
                        AiNodeSetArray(node, str::nidxs, GenerateVertexIdxs(desc.valueIndices, AiNodeGetArray(node, str::vidxs)));
                    } else {
                        AiNodeResetParameter(node, str::nlist);
                        AiNodeResetParameter(node, str::nidxs);
                    }
                } else {
                    // If we get to points here, it's a computed primvar, so we need to use a different function.
                    if (primvar.first == HdTokens->points) {
                        HdArnoldSetPositionFromValue(node, str::vlist, desc.value);
                    } else {
                        HdArnoldSetVertexPrimvar(node, primvar.first, desc.role, desc.value, &desc.valueIndices, GetRenderDelegate());
                    }
                }
            } else if (desc.interpolation == HdInterpolationUniform) {
                // Filter uniform primvar values/indices for hole faces
                VtValue uniformValue = desc.value;
                VtIntArray uniformIndices = desc.valueIndices;
                if (!_holeFilter.Empty()) {
                    if (!uniformIndices.empty()) {
                        _holeFilter.FilterUniformArray(uniformIndices);
                    } else {
                        _holeFilter.FilterUniformValue(uniformValue);
                    }
                }
                HdArnoldSetUniformPrimvar(node, primvar.first, desc.role, uniformValue, &uniformIndices, GetRenderDelegate());
            } else if (desc.interpolation == HdInterpolationFaceVarying) {
                // Filter face-varying primvar values/indices for hole faces
                VtValue fvValue = desc.value;
                VtIntArray fvIndices = desc.valueIndices;
                if (!_holeFilter.Empty()) {
                    if (!fvIndices.empty()) {
                        _holeFilter.FilterFaceVaryingArray(fvIndices);
                    } else {
                        _holeFilter.FilterFaceVaryingValue(fvValue);
                    }
                }
                if (primvar.first == _tokens->st || primvar.first == _tokens->uv) {
                    AiNodeSetArray(node, str::uvlist, _arrayHandler.CreateAtArrayFromVtValue<VtArray<GfVec2f>>(fvValue));
                    if (!fvIndices.empty()) {
                       AiNodeSetArray(node, str::uvidxs, GenerateVertexIdxs(fvIndices, leftHandedVertexCounts));
                    } else {
                        int numIdxs = AiArrayGetNumElements(AiNodeGetArray(node, str::uvlist));
                        AiNodeSetArray(node, str::uvidxs, GenerateVertexIdxs(numIdxs, leftHandedVertexCounts, &_vertexCountSum));
                    }
                } else if (primvar.first == HdTokens->normals) {
                    if (!_useSubdiv) {
                        // The number of motion keys has to be matched between points and normals, so if there are multiple
                        // position keys, so we are forcing the user to use the SamplePrimvars function.
                        if (fvValue.IsEmpty() || _numberOfPositionKeys > 1) {
                            HdArnoldIndexedSampledPrimvarType sample;
                            SampleIndexedPrimvar(
                                sceneDelegate, id, primvar.first, arnoldRenderParam->GetShutterRange(), &sample);
                            HdArnoldEnsureSamplesCount(arnoldRenderParam->GetShutterRange(), sample);  
                            if (sample.count != _numberOfPositionKeys) {
                            _RemapNormalKeys(_numberOfPositionKeys, sample);
                            }
                            AiNodeSetArray(node, str::nlist, _arrayHandler.CreateAtArrayFromTimeSamples<VtArray<GfVec3f>>(sample));
                            if (!fvIndices.empty()) {
                                AiNodeSetArray(node, str::nidxs, GenerateVertexIdxs(fvIndices, leftHandedVertexCounts));
                            } else {
                                int numIdxs = AiArrayGetNumElements(AiNodeGetArray(node, str::nlist));
                                AiNodeSetArray(node, str::nidxs, GenerateVertexIdxs(numIdxs, leftHandedVertexCounts, &_vertexCountSum));
                            }
                        } else {
                            AiNodeSetArray(node, str::nlist, _arrayHandler.CreateAtArrayFromVtValue<VtArray<GfVec3f>>(fvValue));
                            if (!fvIndices.empty()) {
                                AiNodeSetArray(node, str::nidxs, GenerateVertexIdxs(fvIndices, leftHandedVertexCounts));
                            } else {
                                int numIdxs = AiArrayGetNumElements(AiNodeGetArray(node, str::nlist));
                                AiNodeSetArray(node, str::nidxs, GenerateVertexIdxs(numIdxs, leftHandedVertexCounts, &_vertexCountSum));
                            }
                        }
                    } else {
                        AiNodeResetParameter(node, str::nlist);
                        AiNodeResetParameter(node, str::nidxs);
                    }
                } else {
                    HdArnoldSetFaceVaryingPrimvar(
                        // TODO check leftHandedVertexCounts
                        node, primvar.first, desc.role, fvValue, GetRenderDelegate(), fvIndices, leftHandedVertexCounts,
                        &_vertexCountSum);
                }
            }
        }

        // Set the filters of the mesh light : the ones of its node graph (primvars:arnold:light:shaders), stored
        // when that primvar was last updated, followed by the UsdLux light filters (light:filters).
        SdfPathVector lightFilterPaths;
        if (meshLight) {
            VtArray<std::string> filterNames = _nodeGraphLightFilters;
            for (const std::string &filterName : HdArnoldLight::GetLightFilterNames(
                    HdArnoldLight::ComputeUsdLuxLightFilters(sceneDelegate, _renderDelegate, id, &lightFilterPaths))) {
                filterNames.push_back(filterName);
            }
            if (!filterNames.empty()) {
                HdArnoldLight::SetLightFilters(meshLight, filterNames, _renderDelegate);
                _hasLightFilters = true;
            } else if (_hasLightFilters) {
                // All the filters were removed, they must not stay linked to the light
                AiNodeResetParameter(meshLight, str::filters);
                _hasLightFilters = false;
            }
        }
        // Make sure the mesh is updated when one of its light filters changes
        if (lightFilterPaths != _lightFilterPaths) {
            _lightFilterPaths = std::move(lightFilterPaths);
            _TrackDependencies(id);
        }

        UpdateVisibilityAndSidedness();
        const auto autobumpVisibility = _autobumpVisibilityFlags.Compose();
        AiNodeSetByte(node, str::autobump_visibility, autobumpVisibility);
        // The mesh has changed, so we need to reassign materials.
        if (isVolume != _IsVolume()) {
            assignMaterials();
        }
    
        // As it's done in the procedural for #679, we want to disable subdivision
        // if subdiv iterations is equal to 0
        if (AiNodeGetByte(node, str::subdiv_iterations) == 0) {
            AiNodeSetStr(node, str::subdiv_type, str::none);
        }        
    }

    if (dirtyPrimvars && _IsNonInstancedDuplicate()) {
        _SyncDuplicateConstantPrimvars(_primvars, param, [](const TfToken&) { return false; });
    } else if (dirtyPrimvars && _IsDuplicate()) {
        _SyncInstancedDuplicateVisibility(_primvars, param);
    }

    // The light linking is applied after the primvars: the arnold light group primvars take precedence over the
    // UsdLux light linking, which applies again when they are removed (#2835).
    if ((*dirtyBits & HdChangeTracker::DirtyCategories) || dirtyLightGroups) {
        param.Interrupt();
        _renderDelegate->ApplyLightLinking(sceneDelegate, node, id);
    }

    // We are forcing reassigning materials if topology is dirty and the mesh has geom subsets,
    // or if the coordinate-system bindings changed (assignMaterials rewrites each material's
    // "space" inputs to the cameras bound here - see the remap-aware GetCached*Shader).
    // They are also assigned again when the light of the MeshLightAPI was synced, as it is dirtied with the
    // primvars (see _TrackDependencies), to apply the materialSyncMode to the light again.
    if (*dirtyBits & (HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyCategories) ||
        (dirtyTopology && !_subsets.empty()) ||
        (!_meshLightAPIPath.IsEmpty() && (*dirtyBits & HdChangeTracker::DirtyPrimvar))) {
        param.Interrupt();
        assignMaterials();
    }

    // Note: we deliberately do not export the bound coordinate-system cameras as a
    // "coord_sys" user attribute on the shape. Arnold's OSL render services resolve
    // named spaces globally by camera node name and never consult such an array, so
    // it would have no consumer - while holding AtNode pointers that dangle if the
    // coordinate system is removed without this rprim being re-synced.

    // The light linking of an instanced mesh is applied by its instances, ApplyLightLinking above skips it.
    SyncShape(*dirtyBits, sceneDelegate, param, transformDirtied, dirtyLightGroups);
    
    *dirtyBits = HdChangeTracker::Clean;
}

void HdArnoldMesh::_TrackDependencies(const SdfPath& id)
{
    HdArnoldRenderDelegate::PathSetWithDirtyBits dependencies = _materialDependencies;
    for (const SdfPath& filterPath : _lightFilterPaths) {
        dependencies.insert({filterPath, HdChangeTracker::DirtyPrimvar});
    }
    // The glow tint copies emission values of the material, which are edited without changing its terminals
    if (!_glowMaterialPath.IsEmpty()) {
        dependencies.insert({HdArnoldNodeGraph::GetParametersDependency(_glowMaterialPath), HdChangeTracker::DirtyPrimvar});
    }
    if (!_meshLightAPIPath.IsEmpty()) {
        // Not DirtyMaterialId: with the scene index, it dirties the material bindings of the mesh, and
        // meshLightResolvingSIP dirties the light again for them
        dependencies.insert({_meshLightAPIPath, HdChangeTracker::DirtyPrimvar});
    }
    GetRenderDelegate()->TrackDependencies(id, dependencies);
}

HdDirtyBits HdArnoldMesh::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::InitRepr | HdChangeTracker::DirtyPoints |
           HdChangeTracker::DirtyNormals | HdChangeTracker::DirtyDisplayStyle | HdChangeTracker::DirtyDoubleSided |
           HdChangeTracker::DirtySubdivTags | HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyTransform |
           HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyVisibility | 
           HdChangeTracker::DirtyCategories | HdArnoldShape::GetInitialDirtyBitsMask();
}


AtNode *HdArnoldMesh::_GetMeshLight(HdSceneDelegate* sceneDelegate, const SdfPath& id)
{
    const bool hasMeshLight = _HasMeshLight(sceneDelegate, id);
    if (hasMeshLight) {
        if (_geometryLight == nullptr) {
            // We need to create the mesh light, pointing to the current mesh.
            // We'll name it based on the mesh name, adding a light suffix
            std::string lightName = AiNodeGetName(GetArnoldNode());
            lightName += "/light";
            _geometryLight = _renderDelegate->CreateArnoldNode(str::mesh_light, AtString(lightName.c_str()));
        }
        AiNodeSetPtr(_geometryLight, str::mesh, (void*)GetArnoldNode());
        _renderDelegate->RegisterMeshLight(_geometryLight);
        // The light must be instanced with the mesh (#2193)
        GetShape().SetInstancedLight(_geometryLight);
    } else if (_geometryLight) {
        // if a geometry light was previously set and it's not there anymore, 
        // we need to unregister and clear it now
        GetShape().SetInstancedLight(nullptr);
        _renderDelegate->UnregisterMeshLight(_geometryLight);
        _renderDelegate->DestroyArnoldNode(_geometryLight);
        _geometryLight = nullptr;    
    }
    return _geometryLight;
}

bool HdArnoldMesh::_HasMeshLight(HdSceneDelegate* sceneDelegate, const SdfPath& id) const
{
    VtValue lightValue = sceneDelegate->Get(id, str::t_arnold_light);
    if (lightValue.IsHolding<bool>() && lightValue.UncheckedGet<bool>())
        return true;
#ifndef ENABLE_SCENE_INDEX
    // In Hydra 2 the meshLightResolvingSIP already handles MeshLightAPI by injecting a
    // synthetic meshLight child sprim handled by light.cpp — don't create a second node here.
    VtValue isLightValue = sceneDelegate->GetLightParamValue(id, HdTokens->isLight);
    if (isLightValue.IsHolding<bool>() && isLightValue.UncheckedGet<bool>())
        return true;
#endif
    return false;
}

namespace {

// Sets an input of a node from a parameter of another node: the same link, or its value. A float value is
// set on all the channels of a color input.
void _CopyInput(const AtNode* src, const AtString& srcParam, AtNode* dst, const AtString& dstParam)
{
    int outputParam = -1;
    int outputComp = -1;
    AtNode* link = AiNodeGetLinkOutput(src, srcParam.c_str(), outputParam, outputComp);
    if (link) {
        const AtNodeEntry* linkEntry = AiNodeGetNodeEntry(link);
        std::string output;
        int outputType = AiNodeEntryGetOutputType(linkEntry);
        if (outputParam >= 0) {
            const AtParamEntry* outputEntry = AiNodeEntryGetOutput(linkEntry, outputParam);
            output = AiParamGetName(outputEntry).c_str();
            outputType = AiParamGetType(outputEntry);
        }
        if (outputComp >= 0) {
            const bool isVector = outputType == AI_TYPE_VECTOR || outputType == AI_TYPE_VECTOR2;
            const char* components = isVector ? "xyz" : "rgba";
            if (!output.empty())
                output += ".";
            output += components[outputComp];
        }
        AiNodeLinkOutput(link, output.c_str(), dst, dstParam.c_str());
        return;
    }
    // AiNodeSet* keeps the links, they must be removed for the value to be used
    AiNodeUnlink(dst, dstParam.c_str());
    const AtParamEntry* srcEntry = AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(src), srcParam);
    if (srcEntry && AiParamGetType(srcEntry) == AI_TYPE_FLOAT) {
        const float value = AiNodeGetFlt(src, srcParam);
        AiNodeSetRGB(dst, dstParam, value, value, value);
    } else {
        const AtRGB value = AiNodeGetRGB(src, srcParam);
        AiNodeSetRGB(dst, dstParam, value.r, value.g, value.b);
    }
}

} // namespace

AtNode* HdArnoldMesh::_GetMeshLightAPINode(HdSceneDelegate* sceneDelegate, const SdfPath& id) const
{
    const VtValue isLight = sceneDelegate->GetLightParamValue(id, HdTokens->isLight);
    if (!isLight.IsHolding<bool>() || !isLight.UncheckedGet<bool>())
        return nullptr;
    if (_geometryLight)
        return _geometryLight;
    // With the scene index, the light is a prim of its own under the mesh (meshLightResolvingSIP). It is
    // already synced, as Hydra syncs the sprims before the rprims.
    AtNode* light = _renderDelegate->LookupNode(id.AppendChild(_tokens->arnoldMeshLight).GetText());
    return (light && AiNodeIs(light, str::mesh_light)) ? light : nullptr;
}

void HdArnoldMesh::_UnlinkGlowTint()
{
    if (_glowTint == nullptr || _glowTintLight.empty())
        return;
    AtNode* light = _renderDelegate->LookupNode(_glowTintLight.c_str());
    _glowTintLight.clear();
    if (light == nullptr || AiNodeGetLink(light, str::color.c_str()) != _glowTint)
        return;
    // The light sync sets its color value under our link: unless the light has a shader of its own on its
    // color, unlinking it is enough
    if (AiNodeIsLinked(_glowTint, str::input2.c_str()))
        _CopyInput(_glowTint, str::input2, light, str::color);
    else
        AiNodeUnlink(light, str::color.c_str());
}

void HdArnoldMesh::_ClearMaterialSyncNodes()
{
    // When the translation is complete, the nodes belong to Arnold: the light must stay linked to its tint
    if (!_renderDelegate->IsNodesDestructionEnabled())
        return;
    _UnlinkGlowTint();
    for (AtNode** node : {&_lightSurface, &_lightSurfaceColor, &_glowColor, &_glowTint}) {
        if (*node) {
            _renderDelegate->DestroyArnoldNode(*node);
            *node = nullptr;
        }
    }
}

void HdArnoldMesh::_ApplyMaterialSyncMode(
    HdSceneDelegate* sceneDelegate, const SdfPath& id, AtNode** shaders, size_t numShaders)
{
    // Start from the light and the mesh as their own syncs set them
    _UnlinkGlowTint();
    _visibilityMask = AI_RAY_ALL;

    AtNode* light = _GetMeshLightAPINode(sceneDelegate, id);
    // The light sync resets its color, which removes the link to the glow tint: the materials of the mesh
    // must be assigned again after it, see _TrackDependencies
    _meshLightAPIPath = (light && light != _geometryLight) ? id.AppendChild(_tokens->arnoldMeshLight) : SdfPath();
    TfToken mode = UsdLuxTokens->independent;
    if (light) {
        mode = UsdLuxTokens->materialGlowTintsLight; // Default of the MeshLightAPI
        const VtValue modeValue = sceneDelegate->GetLightParamValue(id, HdTokens->materialSyncMode);
        if (modeValue.IsHolding<TfToken>() && !modeValue.UncheckedGet<TfToken>().IsEmpty())
            mode = modeValue.UncheckedGet<TfToken>();
    }
    const std::string nodePrefix = std::string(AiNodeGetName(GetArnoldNode())) + "/materialSyncMode/";
    auto getNode = [&](AtNode*& node, const AtString& type, const char* name) {
        if (node == nullptr)
            node = _renderDelegate->CreateArnoldNode(type, AtString((nodePrefix + name).c_str()));
        return node;
    };
    bool useLightSurface = false;
    bool useGlowTint = false;
    _glowMaterialPath = SdfPath();

    if (mode == UsdLuxTokens->noMaterialResponse) {
        // The mesh shows the light instead of its material: a flat shader with the radiance of the light.
        // It is only visible to camera and shadow rays, the light already handles the illumination.
        useLightSurface = true;
        AtNode* surfaceColor = getNode(_lightSurfaceColor, str::multiply, "surface_color");
        AtNode* surface = getNode(_lightSurface, str::flat, "surface");
        _CopyInput(light, str::color, surfaceColor, str::input1);
        float scale = AiNodeGetFlt(light, str::intensity) * powf(2.f, AiNodeGetFlt(light, str::exposure));
        if (AiNodeGetBool(light, str::normalize)) {
            const float area = ArnoldUsdGetPolymeshWorldArea(GetArnoldNode());
            if (area > AI_EPSILON)
                scale /= area;
        }
        AiNodeSetRGB(surfaceColor, str::input2, scale, scale, scale);
        AiNodeLink(surfaceColor, str::color.c_str(), surface);
        for (size_t i = 0; i < numShaders; ++i)
            shaders[i] = surface;
        _visibilityMask = AI_RAY_CAMERA | AI_RAY_SHADOW;
    } else if (mode == UsdLuxTokens->materialGlowTintsLight && numShaders > 0) {
        // The light color is tinted by the emission of the material. Without a material, or with a shader
        // whose emission we can't read, the light keeps its own color.
        AtNode* surface = shaders[numShaders - 1];
        if (surface && surface != GetRenderDelegate()->GetFallbackSurfaceShader() &&
            AiNodeIs(surface, str::standard_surface)) {
            useGlowTint = true;
            AtNode* glowColor = getNode(_glowColor, str::multiply, "glow_color");
            AtNode* glowTint = getNode(_glowTint, str::multiply, "glow_tint");
            _CopyInput(surface, str::emission_color, glowColor, str::input1);
            _CopyInput(surface, str::emission, glowColor, str::input2);
            AiNodeLink(glowColor, str::input1.c_str(), glowTint);
            _CopyInput(light, str::color, glowTint, str::input2);
            AiNodeLink(glowTint, str::color.c_str(), light);
            _glowTintLight = AiNodeGetName(light);
            _glowMaterialPath = sceneDelegate->GetMaterialId(id);
        }
    }

    // Remove the nodes of the other modes
    auto destroyNodes = [&](std::initializer_list<AtNode**> nodes) {
        for (AtNode** node : nodes) {
            if (*node) {
                _renderDelegate->DestroyArnoldNode(*node);
                *node = nullptr;
            }
        }
    };
    if (!useLightSurface)
        destroyNodes({&_lightSurface, &_lightSurfaceColor});
    if (!useGlowTint)
        destroyNodes({&_glowColor, &_glowTint});
    UpdateVisibilityAndSidedness();
}

PXR_NAMESPACE_CLOSE_SCOPE
