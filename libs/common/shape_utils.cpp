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
#include "shape_utils.h"

#include "constant_strings.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/matrix4d.h>

#include <pxr/base/tf/staticTokens.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#if PXR_VERSION >= 2505
#include <pxr/usd/usd/colorSpaceAPI.h>
#endif

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((matrix, "arnold:matrix"))
    ((disp_map, "arnold:disp_map"))
    ((visibility, "arnold:visibility"))
    ((name, "arnold:name"))
    ((shader, "arnold:shader"))
    ((id, "arnold:id"))
    ((shCoeffs, "radiance:sphericalHarmonicsCoefficients"))
    ((shCoeffsh, "radiance:sphericalHarmonicsCoefficientsh"))
    ((displayColor, "primvars:displayColor"))
    (raw)
    (identity)
    (data)
    (unknown)
);
// clang-format on

void ArnoldUsdReadCreases(
    AtNode* node, const VtIntArray& cornerIndices, const VtFloatArray& cornerWeights, const VtIntArray& creaseIndices,
    const VtIntArray& creaseLengths, const VtFloatArray& creaseWeights)
{
    // Hydra/USD has two types of subdiv tags, corners anc creases. Arnold supports both, but corners
    // are emulated by duplicating the indices of the corner and treating it like a crease.
    // Corners and creases are validated separately, so that invalid creases don't discard valid corners.
    size_t numCorners = cornerIndices.size();
    if (numCorners > 0 && cornerWeights.size() < numCorners) {
        AiMsgWarning(
            "%s : Found %zu corner sharpnesses for %zu corner indices, ignoring the corners", AiNodeGetName(node),
            cornerWeights.size(), numCorners);
        numCorners = 0;
    }

    // A crease of N points has N - 1 edges, each edge becomes an Arnold crease segment.
    bool useCreases = !creaseLengths.empty();
    size_t creaseLengthSum = 0;
    size_t creaseSegmentCount = 0;
    for (const int creaseLength : creaseLengths) {
        if (creaseLength < 0) {
            useCreases = false;
            break;
        }
        creaseLengthSum += static_cast<size_t>(creaseLength);
        if (creaseLength > 1)
            creaseSegmentCount += static_cast<size_t>(creaseLength - 1);
    }
    // USD allows either one sharpness per crease, or one per crease edge.
    bool sharpnessPerEdge = false;
    if (!creaseLengths.empty() && !useCreases) {
        AiMsgWarning("%s : Found negative crease lengths, ignoring the creases", AiNodeGetName(node));
    } else if (useCreases && creaseLengthSum != creaseIndices.size()) {
        AiMsgWarning(
            "%s : The crease lengths add up to %zu, but %zu crease indices were found, ignoring the creases",
            AiNodeGetName(node), creaseLengthSum, creaseIndices.size());
        useCreases = false;
    } else if (useCreases && creaseWeights.size() != creaseLengths.size()) {
        if (creaseWeights.size() == creaseSegmentCount) {
            sharpnessPerEdge = true;
        } else {
            AiMsgWarning(
                "%s : Found %zu crease sharpnesses for %zu creases and %zu crease edges, ignoring the creases",
                AiNodeGetName(node), creaseWeights.size(), creaseLengths.size(), creaseSegmentCount);
            useCreases = false;
        }
    }
    if (!useCreases)
        creaseSegmentCount = 0;

    // Arnold arrays hold at most UINT32_MAX elements.
    if ((numCorners + creaseSegmentCount) * 2 > std::numeric_limits<uint32_t>::max()) {
        AiMsgWarning("%s : Too many corners and creases, ignoring them", AiNodeGetName(node));
        numCorners = 0;
        creaseSegmentCount = 0;
    }

    const auto creaseSharpnessCount = static_cast<uint32_t>(numCorners + creaseSegmentCount);
    auto* creaseIdxsArray = AiArrayAllocate(creaseSharpnessCount * 2, 1, AI_TYPE_UINT);
    auto* creaseSharpnessArray = AiArrayAllocate(creaseSharpnessCount, 1, AI_TYPE_FLOAT);

    auto* creaseIdxs = static_cast<uint32_t*>(AiArrayMap(creaseIdxsArray));
    auto* creaseSharpness = static_cast<float*>(AiArrayMap(creaseSharpnessArray));

    // Corners are creases with duplicated indices.
    size_t ii = 0;
    for (size_t corner = 0; corner < numCorners; ++corner, ++ii) {
        creaseIdxs[ii * 2] = cornerIndices[corner];
        creaseIdxs[ii * 2 + 1] = cornerIndices[corner];
        creaseSharpness[ii] = cornerWeights[corner];
    }

    if (creaseSegmentCount > 0) {
        // Index of the first point of the current crease in the crease indices.
        size_t creaseStart = 0;
        // Index of the current edge across all creases.
        size_t edge = 0;
        for (size_t crease = 0; crease < creaseLengths.size(); ++crease) {
            const auto creaseLength = static_cast<size_t>(creaseLengths[crease]);
            for (size_t k = 1; k < creaseLength; ++k, ++ii, ++edge) {
                creaseIdxs[ii * 2] = creaseIndices[creaseStart + k - 1];
                creaseIdxs[ii * 2 + 1] = creaseIndices[creaseStart + k];
                creaseSharpness[ii] = creaseWeights[sharpnessPerEdge ? edge : crease];
            }
            creaseStart += creaseLength;
        }
    }

    AiArrayUnmap(creaseIdxsArray);
    AiArrayUnmap(creaseSharpnessArray);

    AiNodeSetArray(node, str::crease_idxs, creaseIdxsArray);
    AiNodeSetArray(node, str::crease_sharpness, creaseSharpnessArray);
}

ArnoldUsdCurvesData::ArnoldUsdCurvesData(int vmin, int vstep, const VtIntArray& vertexCounts)
    : _vertexCounts(vertexCounts), _vmin(vmin), _vstep(vstep), _numPerVertex(0), _numPoints(0),
      _validVertexCounts(true)
{
}

// We are pre-calculating the per vertex counts for the Arnold curves object, which is different
// from USD's.
// Arnold only supports per segment user data, so we need to precalculate.
// Arnold always requires segment + 1 number of user data per each curve.
// For linear curves, the number of user data is always the same as the number of vertices.
// For non-linear curves, we can use vstep and vmin to calculate it.

void ArnoldUsdCurvesData::InitVertexCounts()
{
    if (!_arnoldVertexCounts.empty())
        return;

    const size_t numVertexCounts = _vertexCounts.size();
    _arnoldVertexCounts.resize(numVertexCounts);
    for (size_t i = 0; i < numVertexCounts; i++) {
        const int vertexCount = _vertexCounts[i];
        // Computed in 64 bits, the vertex count can be any int value.
        const int64_t numSegments = (static_cast<int64_t>(vertexCount) - _vmin) / _vstep + 1;
        const int64_t arnoldVertexCount = numSegments + 1;
        if (vertexCount > 0)
            _numPoints += static_cast<size_t>(vertexCount);
        // Values can't be remapped for curves without vertices or with fewer vertices than a segment needs.
        if (vertexCount < 1 || arnoldVertexCount < 1) {
            _validVertexCounts = false;
            _arnoldVertexCounts[i] = 0;
            continue;
        }
        // Not more than vertexCount, as vmin is at least 2.
        _arnoldVertexCounts[i] = static_cast<int>(arnoldVertexCount);
        _numPerVertex += static_cast<size_t>(arnoldVertexCount);
    }
}

/// Sets radius attribute on an Arnold shape from a VtValue holding VtFloatArray. We expect this to be a width value,
/// so a (*0.5) function will be applied to the values.
///
/// @param node Pointer to an Arnold node.
/// @param value Value holding a VtFloatfArray.

void ArnoldUsdCurvesData::SetRadiusFromValue(AtNode* node, const VtValue& value)
{
    AtArray* arr = nullptr;
    if (value.IsHolding<VtFloatArray>()) {
        const auto& values = value.UncheckedGet<VtFloatArray>();
        arr = AiArrayAllocate(values.size(), 1, AI_TYPE_FLOAT);
        auto* out = static_cast<float*>(AiArrayMap(arr));
        std::transform(values.begin(), values.end(), out, [](const float w) -> float { return w * 0.5f; });
        AiArrayUnmap(arr);
    } else if (value.IsHolding<VtDoubleArray>()) {
        const auto& values = value.UncheckedGet<VtDoubleArray>();
        arr = AiArrayAllocate(values.size(), 1, AI_TYPE_FLOAT);
        auto* out = static_cast<float*>(AiArrayMap(arr));
        std::transform(
            values.begin(), values.end(), out, [](const double w) -> float { return static_cast<float>(w * 0.5); });
        AiArrayUnmap(arr);
    } else if (value.IsHolding<VtHalfArray>()) {
        const auto& values = value.UncheckedGet<VtHalfArray>();
        arr = AiArrayAllocate(values.size(), 1, AI_TYPE_FLOAT);
        auto* out = static_cast<float*>(AiArrayMap(arr));
        std::transform(
            values.begin(), values.end(), out, [](const GfHalf w) -> float { return static_cast<float>(w) * 0.5f; });
        AiArrayUnmap(arr);
    } else if (value.IsHolding<float>()) {
        arr = AiArray(1, 1, AI_TYPE_FLOAT, value.UncheckedGet<float>() / 2.0f);
    } else if (value.IsHolding<double>()) {
        arr = AiArray(1, 1, AI_TYPE_FLOAT, static_cast<float>(value.UncheckedGet<double>() / 2.0));
    } else if (value.IsHolding<GfHalf>()) {
        arr = AiArray(1, 1, AI_TYPE_FLOAT, static_cast<float>(value.UncheckedGet<GfHalf>()) / 2.0f);
    } else {
        return;
    }

    AiNodeSetArray(node, str::radius, arr);
}

// Set the Arnold curves orientation from a VtValue.
void ArnoldUsdCurvesData::SetOrientationFromValue(AtNode* node, const VtValue& value)
{    
    // Only consider Vec3f arrays for now
    if (!value.IsHolding<VtVec3fArray>())
        return;

    InitVertexCounts();

    const VtVec3fArray& values = value.UncheckedGet<VtVec3fArray>();
    // Arnold requires the amount of orientation values to be the same as the amount of points
    if (values.size() == _numPoints) {
        AiNodeSetArray(node, str::orientations, AiArrayConvert(values.size(), 1, AI_TYPE_VECTOR, values.data()));
        // If orientation is set on the arnold curves, then the mode needs to be "oriented"
        AiNodeSetStr(node, str::mode, str::oriented);
    } else {
        // Ignore other use cases for now. 
        AiMsgWarning("%s : Found %zu curves normals, expected %zu", AiNodeGetName(node), values.size(), _numPoints);
    }
}


bool ArnoldUsdIgnoreUsdParameter(const TfToken& name)
{
    return name == _tokens->matrix || name == _tokens->disp_map || 
           name == _tokens->name || name == _tokens->shader || name == _tokens->id;
}

bool ArnoldUsdIgnoreParameter(const AtString& name)
{
    return name == str::matrix || name == str::disp_map || name == str::visibility ||
           name == str::name || name == str::shader || name == str::id;
}
AtArray* GenerateVertexIdxs(const VtIntArray& indices, const VtIntArray* vertexCounts)
{
    const auto numIdxs = static_cast<uint32_t>(indices.size());
    if (numIdxs < 3) {
        return AiArrayAllocate(0, 1, AI_TYPE_UINT);
    }
    auto* array = AiArrayAllocate(numIdxs, 1, AI_TYPE_UINT);
    if (numIdxs > 0) {
        auto* out = static_cast<uint32_t*>(AiArrayMap(array));
        if (vertexCounts != nullptr && !vertexCounts->empty()) {
            unsigned int vertexId = 0;
            for (auto vertexCount : *vertexCounts) {
                if (Ai_unlikely(vertexCount <= 0) || Ai_unlikely(vertexId + vertexCount > numIdxs)) {
                    continue;
                }
                for (auto vertex = decltype(vertexCount){0}; vertex < vertexCount; vertex += 1) {
                    out[vertexId + vertex] = indices[vertexId + vertexCount - vertex - 1];
                }
                vertexId += vertexCount;
            }
        } else {
            std::copy(indices.begin(), indices.end(), out);
        }

        AiArrayUnmap(array);
    }
    return array;
}

AtArray* GenerateVertexIdxs(unsigned int numIdxs, const VtIntArray* vertexCounts, const size_t* vertexCountSum)
{
    if (vertexCountSum != nullptr && numIdxs != *vertexCountSum) {
        return AiArrayAllocate(0, 1, AI_TYPE_UINT);
    }
    auto* array = AiArrayAllocate(numIdxs, 1, AI_TYPE_UINT);
    if (numIdxs > 0) {
        auto* out = static_cast<uint32_t*>(AiArrayMap(array));
        // Flip indices per polygon to support left handed topologies.
        if (vertexCounts != nullptr && !vertexCounts->empty()) {
            unsigned int vertexId = 0;
            for (auto vertexCount : *vertexCounts) {
                if (Ai_unlikely(vertexCount <= 0)) {
                    continue;
                }
                for (auto vertex = decltype(vertexCount){0}; vertex < vertexCount; vertex += 1) {
                    out[vertexId + vertex] = vertexId + vertexCount - vertex - 1;
                }
                vertexId += vertexCount;
            }
        } else {
            for (auto index = decltype(numIdxs){0}; index < numIdxs; index += 1) {
                out[index] = index;
            }
        }
        AiArrayUnmap(array);
    }
    return array;
}

/* Returns the indices AtArray for a primvar with vertex interpolation.
    
  By default it returns a copy of the vertex indices (vidxs) array that was previously set
  in the Arnold mesh. 
  However, USD also supports primvars with vertex interpolations along with an indexed list,
  whereas Arnold assumes that indexed attributes are always per face-vertex. 
  When indices are present for this primvar, this function will remap them to have the same size
  as vidxs.
**/
AtArray* GenerateVertexIdxs(const VtIntArray& indices, AtArray* vidxs)
{    
    if (vidxs == nullptr || AiArrayGetNumElements(vidxs) == 0) {
        return AiArrayAllocate(0, 1, AI_TYPE_UINT);
    }
    // This primvar has no indices, so we return a copy of vidxs
    // NOTE that if vidx is a shared array, it will create a shallow copy of it and reference it internally
    // which can will potentially lead to a call on double free memory error
    if (indices.empty())
        return AiArrayCopy(vidxs);

    const auto numIdxs = static_cast<uint32_t>(AiArrayGetNumElements(vidxs));
    AtArray* array = AiArrayAllocate(numIdxs, 1, AI_TYPE_UINT);
    uint32_t* out = static_cast<uint32_t*>(AiArrayMap(array));
    const uint32_t* in = static_cast<const uint32_t*>(AiArrayMapConst(vidxs));
   
    for (unsigned int i = 0; i < numIdxs; ++i) {
        if (in[i] >= indices.size()) {
            out[i] = {};
            continue;            
        }
        out[i] = indices[in[i]];
    }

    AiArrayUnmap(array);
    AiArrayUnmapConst(vidxs);
    return array;
}

template <typename T>
inline bool _FlattenIndexedValue(const VtValue& in, const VtIntArray& idx, VtValue& out)
{
    if (!in.IsHolding<VtArray<T>>())
        return false;

    const VtArray<T>& inArray = in.UncheckedGet<VtArray<T>>();
    if (inArray.empty())
        return false;

    VtArray<T> outArray;
    outArray.resize(idx.size());

    std::vector<size_t> invalidIndexPositions;
    for (size_t i = 0; i < idx.size(); i++) {
        outArray[i] = inArray[AiClamp(idx[i], 0, int(inArray.size()) - 1)];
    }
    out = VtValue::Take(outArray);
    return true;
}

template <typename T0, typename T1, typename... T>
inline bool _FlattenIndexedValue(const VtValue& in, const VtIntArray& idx, VtValue& out)
{
    return _FlattenIndexedValue<T0>(in, idx, out) || _FlattenIndexedValue<T1, T...>(in, idx, out);
}

bool FlattenIndexedValue(const VtValue& in, const VtIntArray& idx, VtValue& out)
{
    if (!in.IsArrayValued())
        return false;
    if (idx.empty())
        return false;

    return _FlattenIndexedValue<float, double, GfVec2f, GfVec2d, GfVec3f, 
                GfVec3d, GfVec4f, GfVec4d, int, unsigned int, unsigned char, bool, std::string,
                TfToken, GfHalf, GfVec2h, GfVec3h, GfVec4h, GfMatrix4f, GfMatrix4d>(in, idx, out);

}

// ---------------------------------------------------------------------------
// MeshHoleFilter
// ---------------------------------------------------------------------------

void MeshHoleFilter::Clear()
{
    _isHole.clear();
    _offsets.clear();
    _holeCount = 0;
}

void MeshHoleFilter::Build(const VtIntArray& holeIndices, const VtIntArray& originalFaceVertexCounts)
{
    Clear();
    if (holeIndices.empty() || originalFaceVertexCounts.empty())
        return;

    const size_t numFaces = originalFaceVertexCounts.size();
    _isHole.assign(numFaces, false);
    for (int idx : holeIndices) {
        if (idx >= 0 && static_cast<size_t>(idx) < numFaces && !_isHole[idx]) {
            _isHole[idx] = true;
            ++_holeCount;
        }
    }
    if (_holeCount == 0) {
        _isHole.clear();
        return;
    }

    // Prefix sum of face vertex counts so face-varying ranges can be copied directly.
    _offsets.resize(numFaces + 1);
    _offsets[0] = 0;
    for (size_t i = 0; i < numFaces; ++i) {
        const int count = originalFaceVertexCounts[i];
        _offsets[i + 1] = _offsets[i] + (count > 0 ? static_cast<size_t>(count) : 0);
    }
}

namespace {

template <typename T>
inline bool _TryFilterUniform(const MeshHoleFilter& f, VtValue& value)
{
    if (!value.IsHolding<VtArray<T>>())
        return false;
    VtArray<T> arr = value.UncheckedGet<VtArray<T>>();
    if (f.FilterUniformArray(arr))
        value = VtValue(std::move(arr));
    return true;
}

template <typename T>
inline bool _TryFilterFaceVarying(const MeshHoleFilter& f, VtValue& value)
{
    if (!value.IsHolding<VtArray<T>>())
        return false;
    VtArray<T> arr = value.UncheckedGet<VtArray<T>>();
    if (f.FilterFaceVaryingArray(arr))
        value = VtValue(std::move(arr));
    return true;
}

} // namespace

bool MeshHoleFilter::FilterUniformValue(VtValue& value) const
{
    if (Empty())
        return false;
    return _TryFilterUniform<float>(*this, value) ||
           _TryFilterUniform<double>(*this, value) ||
           _TryFilterUniform<int>(*this, value) ||
           _TryFilterUniform<bool>(*this, value) ||
           _TryFilterUniform<GfVec2f>(*this, value) ||
           _TryFilterUniform<GfVec3f>(*this, value) ||
           _TryFilterUniform<GfVec4f>(*this, value) ||
           _TryFilterUniform<GfVec2d>(*this, value) ||
           _TryFilterUniform<GfVec3d>(*this, value) ||
           _TryFilterUniform<TfToken>(*this, value) ||
           _TryFilterUniform<std::string>(*this, value);
}

bool MeshHoleFilter::FilterFaceVaryingValue(VtValue& value) const
{
    if (Empty())
        return false;
    return _TryFilterFaceVarying<float>(*this, value) ||
           _TryFilterFaceVarying<double>(*this, value) ||
           _TryFilterFaceVarying<int>(*this, value) ||
           _TryFilterFaceVarying<bool>(*this, value) ||
           _TryFilterFaceVarying<GfVec2f>(*this, value) ||
           _TryFilterFaceVarying<GfVec3f>(*this, value) ||
           _TryFilterFaceVarying<GfVec4f>(*this, value) ||
           _TryFilterFaceVarying<GfVec2d>(*this, value) ||
           _TryFilterFaceVarying<GfVec3d>(*this, value) ||
           _TryFilterFaceVarying<TfToken>(*this, value) ||
           _TryFilterFaceVarying<std::string>(*this, value);
}

UsdAttribute ArnoldUsdGetGaussianSplatColorAttribute(const UsdPrim& prim)
{
    // Same precedence as the readers: the float coefficients, the half ones, then displayColor
    for (const TfToken& name : {_tokens->shCoeffs, _tokens->shCoeffsh}) {
        UsdAttribute attr = prim.GetAttribute(name);
        if (attr && attr.HasAuthoredValue())
            return attr;
    }
    if (UsdAttribute attr = prim.GetAttribute(_tokens->displayColor))
        return attr;
    // No color is authored, the splats use the schema's fallback coefficients
    return prim.GetAttribute(_tokens->shCoeffs);
}

TfToken ArnoldUsdComputeGaussianSplatColorSpace(const UsdPrim& prim)
{
#if PXR_VERSION >= 2505
    // The attribute's color space resolves up to the colorSpace:name of the prim and its ancestors
    if (UsdAttribute attr = ArnoldUsdGetGaussianSplatColorAttribute(prim))
        return UsdColorSpaceAPI::ComputeColorSpaceName(attr);
    // Only for a prim without any color attribute
    return UsdColorSpaceAPI::ComputeColorSpaceName(prim);
#else
    TF_UNUSED(prim);
    return {};
#endif
}

void ArnoldUsdSetGaussianSplatColorSpace(AtNode* node, const TfToken& colorSpace)
{
    AtString arnoldColorSpace;
    if (colorSpace.IsEmpty() || colorSpace == _tokens->unknown) {
        // When no color space is authored, the UsdColorSpaceAPI rules default to linear Rec.709, but we keep Arnold's
        // sRGB default: the spherical harmonics of splats are usually sRGB, and existing scenes keep rendering the same
        const AtParamEntry* paramEntry =
            AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), str::gs_input_color_space);
        if (paramEntry == nullptr)
            return;
        arnoldColorSpace = AiParamGetDefault(paramEntry)->STR();
    } else if (colorSpace == _tokens->raw || colorSpace == _tokens->identity || colorSpace == _tokens->data) {
        // Arnold's color manager can't transform from these spaces, "linear" leaves the colors untouched
        arnoldColorSpace = str::linear;
    } else {
        // Arnold's default OCIO config knows the USD color space names (lin_rec709_scene, srgb_rec709_scene...)
        arnoldColorSpace = AtString(colorSpace.GetText());
    }
    // Changing this parameter reinitializes the points, don't set it again on unrelated updates
    if (AiNodeGetStr(node, str::gs_input_color_space) != arnoldColorSpace)
        AiNodeSetStr(node, str::gs_input_color_space, arnoldColorSpace);
}

#if ARNOLD_VERSION_NUM >= 70504
std::unordered_map<std::string, int> ArnoldUsdGetVolumeFileChannelTypes(const std::string& filename)
{
    // The volume plugin initializes OpenVDB when the first volume node is created, and never uninitializes it.
    // Creating that first node here, before any query, means the queries find OpenVDB initialized and leave it
    // alone, so they can run in parallel. Otherwise a query could initialize OpenVDB, let the plugin believe it
    // was already done, and uninitialize it on return. Plugin initialization is process-wide, so the temporary
    // node goes into a throwaway universe, which leaves the scene untouched.
    static std::once_flag initFlag;
    static bool openVdbInitialized = false;
    std::call_once(initFlag, []() {
        // AiUniverse returns null when the universe limit is reached. Don't let AiNode fall back to the
        // default universe then, it would leave a stray volume node in the scene.
        AtUniverse* tmpUniverse = AiUniverse();
        AtNode* tmpVolume = tmpUniverse ? AiNode(tmpUniverse, str::volume) : nullptr;
        openVdbInitialized = tmpVolume != nullptr;
        if (tmpUniverse)
            AiUniverseDestroy(tmpUniverse);
        if (!openVdbInitialized)
            AiMsgWarning("[usd] Could not create a volume node to initialize OpenVDB, vdb files will be queried serially");
    });

    // Fallback in case OpenVDB couldn't be initialized: serialize the queries, which can then still
    // initialize and uninitialize OpenVDB.
    static std::mutex queryMutex;
    std::unique_lock<std::mutex> lock(queryMutex, std::defer_lock);
    if (!openVdbInitialized)
        lock.lock();

    std::unordered_map<std::string, int> types;
    AtArray* channels = AiVolumeFileGetChannels(filename.c_str());
    AtArray* channelTypes = AiVolumeFileGetChannelTypes(filename.c_str());
    if (channels != nullptr && channelTypes != nullptr) {
        const uint32_t numChannels = std::min(AiArrayGetNumElements(channels), AiArrayGetNumElements(channelTypes));
        for (uint32_t i = 0; i < numChannels; ++i) {
            types[AiArrayGetStr(channels, i).c_str()] = AiArrayGetInt(channelTypes, i);
        }
    }
    if (channels != nullptr)
        AiArrayDestroy(channels);
    if (channelTypes != nullptr)
        AiArrayDestroy(channelTypes);
    return types;
}
#endif

PXR_NAMESPACE_CLOSE_SCOPE
