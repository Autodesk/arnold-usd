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
#include "basis_curves.h"
#include <pxr/base/trace/trace.h>

#include <constant_strings.h>
#include <shape_utils.h>

#include "coord_sys.h"
#include "node_graph.h"
#include "utils.h"

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>

#include <pxr/usd/sdf/assetPath.h>
#include <ai.h>

/*
 * TODO:
 *  - Add support for per instance variables.
 *  - Investigate periodic and pinned curves.
 *  - Convert normals to orientations.
 *  - Allow overriding basis via a primvar and remap all the parameters.
 *  - Correctly handle degenerate curves using KtoA as an example.
 */

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(
    _tokens,
    (pscale)
    ((basis, "arnold:basis"))
    ((orientations, "arnold:orientations"))
);
// clang-format on

namespace {

} // namespace


// Function to convert a GfVec3f array to a GfVec2f array, skipping the last component.
// It could be used more generally later by registering it as a VtValue Cast:
//
//     VtValue::RegisterCast<VtVec3fArray, VtVec2fArray>(&Vec3fToVec2f);
//
//  then simply call the Cast function as follows:
//
//     value = VtValue::Cast<VtVec2fArray>(desc.value);
//
VtValue Vec3fToVec2f(VtValue const &val) {
    if (val.IsHolding<VtVec3fArray>()) {
        const auto& vec3 = val.UncheckedGet<VtVec3fArray>();
        VtVec2fArray vec2(vec3.size());
        std::transform(
            vec3.cbegin(), vec3.cend(), vec2.begin(),
            [](const GfVec3f& in) -> GfVec2f {
                return {in[0], in[1]};
            });
        return VtValue::Take(vec2);
    }
    return {};
}

namespace {

// Set the orientations of oriented curves from their normals. The orientations must have the same number of
// motion keys as the points, so the points must be set first #2342
uint32_t _GetPointsKeyCount(const AtNode* node)
{
    const AtArray* pointsArray = AiNodeGetArray(node, str::points);
    return pointsArray ? AiArrayGetNumKeys(pointsArray) : 1;
}

void _SetOrientationsFromNormals(
    AtNode* node, HdSceneDelegate* sceneDelegate, const SdfPath& id, const GfVec2f& shutter,
    ArnoldUsdCurvesData& curvesData, const VtValue& value)
{
    const uint32_t numKeys = _GetPointsKeyCount(node);
    if (numKeys <= 1) {
        curvesData.SetOrientationFromValue(node, value);
        return;
    }
    std::vector<VtVec3fArray> keys = HdArnoldSampleNormals(sceneDelegate, id, HdTokens->normals, shutter, numKeys);
    if (keys.empty() && value.IsHolding<VtVec3fArray>()) {
        // Static normals are replicated over the keys
        keys.assign(numKeys, value.UncheckedGet<VtVec3fArray>());
    }
    curvesData.SetOrientationFromValues(node, keys);
}

} // namespace

HdArnoldBasisCurves::HdArnoldBasisCurves(HdArnoldRenderDelegate* delegate, const SdfPath& id)
    : HdArnoldRprim<HdBasisCurves>(str::curves, delegate, id), _interpolation(HdTokens->linear)
{
}

HdArnoldBasisCurves::~HdArnoldBasisCurves()
{
    _ReleaseGeometryDedup();
}

void HdArnoldBasisCurves::Sync(
    HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits, const TfToken& reprToken)
{
    AiProfileBlock("hydra_proc:sync:HdArnoldBasisCurves"); 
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

    HdArnoldSampledPrimvarType pointsSample;
    bool dirtyTopology = HdChangeTracker::IsTopologyDirty(*dirtyBits, id);
    bool dirtyPrimvars = HdArnoldGetComputedPrimvars(sceneDelegate, id, *dirtyBits, _primvars, nullptr, &pointsSample) ||
                               (*dirtyBits & (HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyWidths));
    // We need to set the deform keys first if it is specified
    VtValue deformKeysVal = sceneDelegate->Get(id, str::t_deformKeys);
    if (deformKeysVal.IsHolding<int>()) {
        SetDeformKeys(deformKeysVal.UncheckedGet<int>());
    } else {
        SetDeformKeys(-1);
    }
    bool dirtyPoints = HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points);
    // The primvars that don't exist anymore, whose values must be removed from the curves
    TfTokenVector removedPrimvars;
    if (dirtyPrimvars) {
        // This needs to be called before HdArnoldSetPositionFromPrimvar otherwise
        // the velocity primvar might not be present in our list #1994
        HdArnoldGetPrimvars(sceneDelegate, id, *dirtyBits, _primvars, nullptr, &removedPrimvars);
    }

    HdBasisCurvesTopology topology;
    bool hasTopology = false;
    _SyncGeometryDedup(
        sceneDelegate, id, str::curves, _primvars, pointsSample, false, dirtyBits, dirtyPrimvars, param,
        [&](uint64_t& hash) {
            topology = GetBasisCurvesTopology(sceneDelegate);
            hasTopology = true;
            hash = topology.ComputeHash();
            return true;
        });
    node = GetArnoldNode();
    dirtyTopology = HdChangeTracker::IsTopologyDirty(*dirtyBits, id);
    dirtyPoints = HdChangeTracker::IsPrimvarDirty(*dirtyBits, id, HdTokens->points);

    TfToken curveType;

    if (dirtyTopology || dirtyPoints || dirtyPrimvars) {
        // If topology / points / primvars have changed and this curve has a linear basis
        // then we need to ensure all of these attributes are updated, because
        // Arnold converts linear curves to bezier on the fly #1861
        if (!hasTopology)
            topology = GetBasisCurvesTopology(sceneDelegate);
        curveType = topology.GetCurveType();
        if (curveType == HdTokens->linear) {
            dirtyTopology = dirtyPoints = dirtyPrimvars = true;
        }
    }

    // Points can either come through accessing HdTokens->points, or driven by UsdSkel.
    // If we already have a primvar for points, it will be translated below, in the 
    // primvars conversion section. A duplicate shares the geometry of its canonical.
    if (dirtyPoints && _primvars.count(HdTokens->points) == 0 && !_IsDuplicate()) {
        param.Interrupt();
        HdArnoldSetPositionFromPrimvar(node, id, sceneDelegate, str::points, param(), GetDeformKeys(), &_primvars, &pointsSample);

        // We need to set the widths/radius along with the positions. If they are not set, it will create a default value
        HdArnoldSetRadiusFromPrimvar(node, id, sceneDelegate);
    }

    if (dirtyTopology && !_IsDuplicate()) {
        param.Interrupt();
        const auto curveBasis = topology.GetCurveBasis();            
        const auto curveWrap = topology.GetCurveWrap();
        if (curveType == HdTokens->linear) {
            AiNodeSetStr(node, str::basis, str::linear);
            _interpolation = HdTokens->linear;
        } else {
            if (curveBasis == HdTokens->bezier) {
                AiNodeSetStr(node, str::basis, str::bezier);
                _interpolation = HdTokens->bezier;
            } else if (curveBasis == HdTokens->bSpline) {
                AiNodeSetStr(node, str::basis, str::b_spline);
                _interpolation = HdTokens->bSpline;
            } else if (curveBasis == HdTokens->catmullRom) {
                AiNodeSetStr(node, str::basis, str::catmull_rom);
                _interpolation = HdTokens->catmullRom;
            } else {
                AiNodeSetStr(node, str::basis, str::linear);
                _interpolation = HdTokens->linear;
            }
#if ARNOLD_VERSION_NUM >= 70103
            if (curveBasis == HdTokens->bSpline || curveBasis == HdTokens->catmullRom)
                AiNodeSetStr(node, str::wrap_mode, AtString{curveWrap.GetText()});
#endif
        }
        const auto& vertexCounts = topology.GetCurveVertexCounts();
        // When interpolation is linear, we clear out stored vertex counts, because we don't need them anymore.
        // Otherwise we need to store vertex counts for remapping primvars.
        if (_interpolation == HdTokens->linear) {
            decltype(_vertexCounts){}.swap(_vertexCounts);
        } else {
            _vertexCounts = vertexCounts;
        }
        const auto numVertexCounts = vertexCounts.size();
        auto* numPointsArray = AiArrayAllocate(numVertexCounts, 1, AI_TYPE_UINT);
        if (numVertexCounts > 0) {
            auto* numPoints = static_cast<uint32_t*>(AiArrayMap(numPointsArray));
            std::transform(vertexCounts.cbegin(), vertexCounts.cend(), numPoints, [](const int i) -> uint32_t {
                return static_cast<uint32_t>(i);
            });
            AiArrayUnmap(numPointsArray);
        }
        AiNodeSetArray(node, str::num_points, numPointsArray);
    }

    CheckVisibilityAndSidedness(sceneDelegate, id, dirtyBits, param);

    auto transformDirtied = false;
    if (HdChangeTracker::IsTransformDirty(*dirtyBits, id)) {
        param.Interrupt();
        HdArnoldRenderParam * renderParam = reinterpret_cast<HdArnoldRenderParam*>(_renderDelegate->GetRenderParam());
        HdArnoldSetTransform(node, sceneDelegate, GetId(), renderParam->GetShutterRange());
        transformDirtied = true;
    }

    // DirtyCategories carries the coordinate-system bindings, and the material's
    // "space" inputs are rewritten to the cameras bound here, so a binding change
    // has to re-assign the material (see HdArnoldGetCoordSysBinding).
    if (*dirtyBits & (HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyCategories)) {
        param.Interrupt();
        const auto materialId = sceneDelegate->GetMaterialId(id);
        // Ensure the reference from this shape to its material is properly tracked
        // by the render delegate
        GetRenderDelegate()->TrackDependencies(id, HdArnoldRenderDelegate::PathSetWithDirtyBits {{materialId, HdChangeTracker::DirtyMaterialId}});
        auto* material = HdArnoldNodeGraph::GetNodeGraph(sceneDelegate->GetRenderIndex(), materialId, _renderDelegate);
        if (material != nullptr) {
            AiNodeSetPtr(node, str::shader, material->GetCachedSurfaceShader(HdArnoldGetCoordSysBinding(sceneDelegate, id)));
        } else {
            AiNodeSetPtr(node, str::shader, GetRenderDelegate()->GetFallbackSurfaceShader());
        }
    }
    if (*dirtyBits & HdChangeTracker::DirtyCategories) {
        param.Interrupt();
        GetRenderDelegate()->ApplyLightLinking(sceneDelegate, node, id);
    }

    if (dirtyPrimvars && !_IsDuplicate()) {
        _visibilityFlags.ClearPrimvarFlags();
        _sidednessFlags.ClearPrimvarFlags();
        param.Interrupt();
        const auto vstep = _interpolation == HdTokens->bezier ? 3 : 1;
        const auto vmin = _interpolation == HdTokens->linear ? 2 : 4;

        ArnoldUsdCurvesData curvesData(vmin, vstep, _vertexCounts);

        // For pinned curves, we might have to remap primvars differently #1240
        bool isPinned = (AiNodeGetStr(node, str::wrap_mode) == str::pinned);
        // These primvars set builtin parameters of the curves (see below)
        static const HdArnoldBuiltinPrimvars builtinPrimvars = {
            {str::t_uv, str::uvs}, {str::t_st, str::uvs}, {HdTokens->normals, str::orientations}};
        HdArnoldRemovePrimvars(node, removedPrimvars, builtinPrimvars);
        if (std::find(removedPrimvars.begin(), removedPrimvars.end(), HdTokens->widths) != removedPrimvars.end())
            HdArnoldSetRadiusFromPrimvar(node, id, sceneDelegate); // Sets the default radius

        for (auto& primvar : _primvars) {
            auto& desc = primvar.second;
            if (!desc.NeedsUpdate()) {
                continue;
            }

            if (primvar.first == HdTokens->widths) {
                // For pinned curves, vertex interpolation primvars shouldn't be remapped
                if (((desc.interpolation == HdInterpolationVertex && !isPinned)|| 
                    desc.interpolation == HdInterpolationVarying) &&
                    _interpolation != HdTokens->linear) {
                    auto value = desc.value;
                    curvesData.RemapCurvesVertexPrimvar<float, double, GfHalf>(value);
                    ArnoldUsdCurvesData::SetRadiusFromValue(node, value);
                } else {
                    ArnoldUsdCurvesData::SetRadiusFromValue(node, desc.value);
                }
                continue;
            }

            // The curves node only knows the "uvs" parameter, so we have to rename the attribute
            TfToken arnoldAttributeName = primvar.first;
            auto value = desc.value;
            bool forceDeclare = false;
            if (primvar.first == str::t_uv || primvar.first == str::t_st) {
                arnoldAttributeName = str::t_uvs;
                // Primvars which correspond to an attribute in the arnold node entry will be skipped
                // by default #1961. Here we want to make an exception since uvs is a builtin attribute in Arnold
                // even though it's a primvar in USD
                forceDeclare = true;
                // Special case if the uvs attribute has 3 dimensions
                if (desc.value.IsHolding<VtVec3fArray>()) {
                    value = Vec3fToVec2f(desc.value);
                }
            }
            
            if (desc.interpolation == HdInterpolationConstant) {
                // The orientations must have the same number of motion keys as the points, which are set above #2342
                if (primvar.first == _tokens->orientations) {
                    HdArnoldSetNormalsFromPrimvar(
                        node, id, _tokens->orientations, str::orientations, sceneDelegate, param(),
                        _GetPointsKeyCount(node));
                } else if (primvar.first != _tokens->basis) {
                    // We skip reading the basis for now as it would require remapping the vertices, widths and
                    // all the primvars.
                    HdArnoldSetConstantPrimvar(
                        node, arnoldAttributeName, desc.role, value, &_visibilityFlags, &_sidednessFlags,
                        nullptr, GetRenderDelegate());
                }

            } else if (desc.interpolation == HdInterpolationUniform) {
                if (forceDeclare) {
                    DeclareAndAssignParameter(node, arnoldAttributeName, 
                        str::t_uniform, value, GetRenderDelegate()->GetAPIAdapter(), 
                        desc.role == HdPrimvarRoleTokens->color);

                } else {
                    HdArnoldSetUniformPrimvar(node, arnoldAttributeName, desc.role, value, &desc.valueIndices,
                        GetRenderDelegate());
                }
            } else if (desc.interpolation == HdInterpolationVertex || desc.interpolation == HdInterpolationVarying) {
                if (primvar.first == HdTokens->points) {
                    HdArnoldSetPositionFromValue(node, str::points, value);
                } else if (primvar.first == HdTokens->normals) {
                    if (_interpolation == HdTokens->linear) {
                        AiMsgWarning("%s : Orientations not supported on linear curves", AiNodeGetName(node));
                    } else {
                        _SetOrientationsFromNormals(
                            node, sceneDelegate, id, param()->GetShutterRange(), curvesData, value);
                    }
                } else {
                    if (!desc.valueIndices.empty()) {
                        // This vertex-interpolated primvar is also indexed. Since we might have to remap them 
                        // below with RemapCurvesVertexPrimvar, we first need to flatten the values and get rid 
                        // of the indices                    
                        VtValue flattened;
                        if (FlattenIndexedValue(value, desc.valueIndices, flattened))
                            value = flattened;
                    }
                    // For pinned curves, vertex interpolation primvars shouldn't be remapped
                    if (_interpolation != HdTokens->linear && 
                        !(isPinned && desc.interpolation == HdInterpolationVertex)) {
                        curvesData.RemapCurvesVertexPrimvar<
                            bool, VtUCharArray::value_type, unsigned int, int, float, GfVec2f, GfVec3f, GfVec4f,
                            std::string, TfToken, SdfAssetPath>(value);
                    }
                    if (forceDeclare) {
                        DeclareAndAssignParameter(node, arnoldAttributeName, 
                            str::t_varying, value, GetRenderDelegate()->GetAPIAdapter(), 
                            desc.role == HdPrimvarRoleTokens->color);
                    } else {
                        // we're not assing the valueIndices here as we already flattened the values above
                        // (before the remapping)
                        HdArnoldSetVertexPrimvar(node, arnoldAttributeName, desc.role, value, 
                            nullptr, GetRenderDelegate());
                    }
                }
            }
        }
        UpdateVisibilityAndSidedness();
    }

    // When only the points change, the orientations primvars aren't updated above, but the points can get a
    // different number of motion keys (e.g. static points becoming time sampled). The orientations must then be set
    // again with the new number of keys #2342
    if (dirtyPoints && !dirtyPrimvars && !_IsDuplicate()) {
        const AtArray* orientations = AiNodeGetArray(node, str::orientations);
        const AtArray* points = AiNodeGetArray(node, str::points);
        if (orientations && points && AiArrayGetNumElements(orientations) > 0 &&
            AiArrayGetNumKeys(orientations) != AiArrayGetNumKeys(points)) {
            const auto orientationsIt = _primvars.find(_tokens->orientations);
            const auto normalsIt = _primvars.find(HdTokens->normals);
            if (orientationsIt != _primvars.end() && orientationsIt->second.interpolation == HdInterpolationConstant) {
                param.Interrupt();
                HdArnoldSetNormalsFromPrimvar(
                    node, id, _tokens->orientations, str::orientations, sceneDelegate, param(),
                    AiArrayGetNumKeys(points));
            } else if (
                normalsIt != _primvars.end() && _interpolation != HdTokens->linear &&
                (normalsIt->second.interpolation == HdInterpolationVertex ||
                 normalsIt->second.interpolation == HdInterpolationVarying)) {
                param.Interrupt();
                const auto vstep = _interpolation == HdTokens->bezier ? 3 : 1;
                ArnoldUsdCurvesData curvesData(4, vstep, _vertexCounts);
                _SetOrientationsFromNormals(
                    node, sceneDelegate, id, param()->GetShutterRange(), curvesData, normalsIt->second.value);
            }
        }
    }

    if (dirtyPrimvars && _IsNonInstancedDuplicate()) {
        _SyncDuplicateConstantPrimvars(_primvars, param, [](const TfToken& name) {
            return name == _tokens->orientations || name == _tokens->basis;
        });
    } else if (dirtyPrimvars && _IsDuplicate()) {
        _SyncInstancedDuplicateVisibility(_primvars, param);
    }

    // Set motion_start / motion_end if we have a non null shutter range
    if (!_IsDuplicate()) {
        HdArnoldRenderParam * renderParam = reinterpret_cast<HdArnoldRenderParam*>(_renderDelegate->GetRenderParam());
        if (renderParam->GetShutterRange()[0] != renderParam->GetShutterRange()[1]) {
            AiNodeSetFlt(node, str::motion_start, renderParam->GetShutterRange()[0]);
            AiNodeSetFlt(node, str::motion_end, renderParam->GetShutterRange()[1]);
        }
    }

    SyncShape(*dirtyBits, sceneDelegate, param, transformDirtied);

    *dirtyBits = HdChangeTracker::Clean;
}

HdDirtyBits HdArnoldBasisCurves::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology |
           HdChangeTracker::DirtyTransform | HdChangeTracker::DirtyVisibility | HdChangeTracker::DirtyDoubleSided |
           HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyNormals | HdChangeTracker::DirtyWidths |
           HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyCategories |
           HdArnoldShape::GetInitialDirtyBitsMask();
}

PXR_NAMESPACE_CLOSE_SCOPE
