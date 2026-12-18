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
/// @file render_delegate/utils.h
///
/// General utilities for Hydra <> Arnold interop.
#pragma once

#include <pxr/pxr.h>
#include "api.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>

#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>

#include <pxr/usd/sdf/path.h>

#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>

#include <ai.h>

#include <algorithm>
#include <cstdint>
#include <vector>
#include <constant_strings.h>
#include "render_param.h"
#include <parameters_utils.h>

PXR_NAMESPACE_OPEN_SCOPE

template <typename T>
inline bool ExtractRayFlag(const VtValue& value, bool& flag)
{
    if (value.IsHolding<VtArray<T>>()) {
        const VtArray<T>& arrayValue = value.UncheckedGet<VtArray<T>>();
        // An empty array doesn't set the flag
        if (arrayValue.empty())
            return false;
        if (std::adjacent_find(arrayValue.begin(), arrayValue.end(), std::not_equal_to<>()) == arrayValue.end()) {
            flag = arrayValue[0];
            return true;
        } else {
            return false;
        }
    } else if (value.IsHolding<T>()) {
        flag = value.UncheckedGet<T>();
        return true;
    }
    return false;
}

template <typename T0, typename T1, typename... T>
inline bool ExtractRayFlag(const VtValue& value, bool& flag)
{
    return ExtractRayFlag<T0>(value, flag) || ExtractRayFlag<T1, T...>(value, flag);
}

/// Utility class to handle ray flags for shapes.
class HdArnoldRayFlags {
public:
    /// Default constructor.
    HdArnoldRayFlags() = default;

    /// Constructor to set up the hydra flag.
    ///
    /// @param hydraFlag Value of the Hydra flag.
    HdArnoldRayFlags(uint8_t hydraFlag) : _hydraFlag(hydraFlag) {}

    /// Compose the ray flags to set on an Arnold shape. Bitflags set from primvars will override flags from Hydra.
    ///
    /// @return Value of the composed ray flags.
    uint8_t Compose() const { return (_hydraFlag & ~_primvarFlagState) | (_primvarFlags & _primvarFlagState); }

    /// Sets the flags coming from Hydra.
    ///
    /// @param flag Value of the flags from Hydra.
    void SetHydraFlag(uint8_t flag) { _hydraFlag = flag; }

    /// Set the flag coming from primvars.
    ///
    /// @param flag
    /// @param state
    void SetPrimvarFlag(uint8_t flag, bool state)
    {
        _primvarFlags = state ? _primvarFlags | flag : _primvarFlags & ~flag;
        _primvarFlagState |= flag;
    }

    /// Clears the primvar flags and resets to their default state.
    void ClearPrimvarFlags()
    {
        _primvarFlags = AI_RAY_ALL;
        _primvarFlagState = 0;
    }

    void SetRayFlag(const char* rayName, const VtValue& value)
    {
        auto flag = true;

        // We also accept array values for ray as long as all the elements are equal.
        if (!ExtractRayFlag<bool, int, long>(value, flag)) return;
        auto charStartsWithToken = [&](const char *c, const TfToken& t) { return strncmp(c, t.GetText(), t.size()) == 0; };

        uint8_t bitFlag = 0;
        if (charStartsWithToken(rayName, str::t_camera)) {
            bitFlag = AI_RAY_CAMERA;
        } else if (charStartsWithToken(rayName, str::t_shadow)) {
            bitFlag = AI_RAY_SHADOW;
        } else if (charStartsWithToken(rayName, str::t_diffuse_transmit)) {
            bitFlag = AI_RAY_DIFFUSE_TRANSMIT;
        } else if (charStartsWithToken(rayName, str::t_specular_transmit)) {
            bitFlag = AI_RAY_SPECULAR_TRANSMIT;
        } else if (charStartsWithToken(rayName, str::t_volume)) {
            bitFlag = AI_RAY_VOLUME;
        } else if (charStartsWithToken(rayName, str::t_diffuse_reflect)) {
            bitFlag = AI_RAY_DIFFUSE_REFLECT;
        } else if (charStartsWithToken(rayName, str::t_specular_reflect)) {
            bitFlag = AI_RAY_SPECULAR_REFLECT;
        } else if (charStartsWithToken(rayName, str::t_subsurface)) {
            bitFlag = AI_RAY_SUBSURFACE;
        } else {
            // Invalid flag name, exit.
            return;
        }
        SetPrimvarFlag(bitFlag, flag);
    }

private:
    uint8_t _hydraFlag = 0;             ///< Ray flags coming from Hydra.
    uint8_t _primvarFlags = AI_RAY_ALL; ///< Ray flags coming from primvars.
    uint8_t _primvarFlagState = 0;      ///< State of each flag coming from primvars.
};

constexpr unsigned int HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES = 3;
template <typename T>
using HdArnoldSampledType = HdTimeSampleArray<T, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES>;
using HdArnoldSampledPrimvarType = HdArnoldSampledType<VtValue>;
using HdArnoldSampledMatrixType = HdArnoldSampledType<GfMatrix4d>;
using HdArnoldSampledMatrixArrayType = HdArnoldSampledType<VtMatrix4dArray>;
template <typename T>
using HdArnoldIndexedSampledType = HdIndexedTimeSampleArray<T, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES>;
using HdArnoldIndexedSampledPrimvarType = HdArnoldIndexedSampledType<VtValue>;

/// Maximum number of keys in an Arnold array, the key count of AiArrayAllocate is an 8 bits value.
constexpr int HD_ARNOLD_MAX_MOTION_KEYS = ARNOLD_USD_MAX_MOTION_KEYS;

/// Clamps a number of motion keys between 1 and HD_ARNOLD_MAX_MOTION_KEYS.
inline int HdArnoldClampMotionKeys(int64_t keys)
{
    return static_cast<int>(std::max<int64_t>(1, std::min<int64_t>(keys, HD_ARNOLD_MAX_MOTION_KEYS)));
}

/// Keeps at most HD_ARNOLD_MAX_MOTION_KEYS samples, picked evenly between the first and the last sample.
///
/// @param samples Time samples, modified in place.
template <typename SampledType>
inline void HdArnoldLimitSampleCount(SampledType& samples)
{
    constexpr size_t maxKeys = HD_ARNOLD_MAX_MOTION_KEYS;
    const size_t count = samples.count;
    if (count <= maxKeys)
        return;
    // The source index grows faster than the destination index, so the samples can be moved in place.
    for (size_t i = 1; i < maxKeys; ++i) {
        const size_t src = i * (count - 1) / (maxKeys - 1);
        samples.times[i] = samples.times[src];
        samples.values[i] = std::move(samples.values[src]);
    }
    samples.Resize(maxKeys);
}

/// Same as above for indexed time samples, the indices of the kept samples are kept as well.
template <typename T, unsigned int CAPACITY>
inline void HdArnoldLimitSampleCount(HdIndexedTimeSampleArray<T, CAPACITY>& samples)
{
    constexpr size_t maxKeys = HD_ARNOLD_MAX_MOTION_KEYS;
    const size_t count = samples.count;
    if (count <= maxKeys)
        return;
    for (size_t i = 1; i < maxKeys; ++i) {
        const size_t src = i * (count - 1) / (maxKeys - 1);
        samples.times[i] = samples.times[src];
        samples.values[i] = std::move(samples.values[src]);
        samples.indices[i] = std::move(samples.indices[src]);
    }
    samples.Resize(maxKeys);
}

/// Struct storing the cached primvars.
struct HdArnoldPrimvar {
    VtValue value; ///< Copy-On-Write Value of the primvar.
    VtIntArray valueIndices; ///< Copy-On-Write face-varyiong indices of the primvar.
    TfToken role;                  ///< Role of the primvar.
    HdInterpolation interpolation; ///< Type of interpolation used for the value.
    bool dirtied;                  ///< If the primvar has been dirtied.;

    ///< Constructor for creating the primvar description.
    ///
    /// @param _value Value to be stored for the primvar.
    /// @param _interpolation Interpolation type for the primvar.
    HdArnoldPrimvar(
        const VtValue& _value,
        const VtIntArray& _valueIndices,
        const TfToken& _role, HdInterpolation _interpolation)
        : value(_value),
          valueIndices(_valueIndices),
          role(_role),
          interpolation(_interpolation),
          dirtied(true)
    {
    }

    bool NeedsUpdate()
    {
        if (dirtied) {
            dirtied = false;
            return true;
        }
        return false;
    }
};

/// @brief Sample the shutter range with count equally spaced values. Fills outTimeSamples with the result.
/// @param shutter The shutter range.
/// @param count The number of samples desired.
/// @param outTimeSamples The returned time samples.
inline
void GetShutterTimeSamples(const GfVec2f &shutter, int count, TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> &outTimeSamples) {
    outTimeSamples.resize(count);
    if (count == 1) {
        outTimeSamples[0] = 0.0;
    } else {
        outTimeSamples[0] = shutter[0];
        for (int i = 1; i < count - 1; i += 1) {
            outTimeSamples[i] = AiLerp(static_cast<float>(i) / static_cast<float>(count - 1), shutter[0], shutter[1]);
        }
        outTimeSamples[count - 1] = shutter[1];
    }
}

/// Hash map for storing precomputed primvars.
using HdArnoldPrimvarMap = std::unordered_map<TfToken, HdArnoldPrimvar, TfToken::HashFunctor>;

/// Per-element double-to-float array conversion helpers (issue #480).
///
/// Each overload below converts a VtValue that is known to hold a
/// double-precision array (e.g. VtVec3dArray) into the matching
/// single-precision VtArray<T>. The generic fallback template returns false
/// for any other target type, so the entry point HdArnoldUnboxArrayValue
/// can be used uniformly with any T — non-float-array T just behaves as it
/// did before this change.
///
/// Mirrors the per-type "double -> float" operator() overloads that
/// hdPrman uses inside _VtValueToRtPrimVar (third_party/renderman/plugin/
/// hdPrman/utils.cpp). Arnold's array storage is single-precision only, so
/// the conversion is unconditional once the source matches.
template <typename T>
inline bool HdArnoldDowncastDoubleArray(const VtValue&, T&)
{
    return false;
}

inline bool HdArnoldDowncastDoubleArray(const VtValue& in, VtFloatArray& out)
{
    if (!in.IsHolding<VtDoubleArray>()) return false;
    const auto& src = in.UncheckedGet<VtDoubleArray>();
    out.resize(src.size());
    std::transform(src.begin(), src.end(), out.begin(),
        [](double v) { return static_cast<float>(v); });
    return true;
}

inline bool HdArnoldDowncastDoubleArray(const VtValue& in, VtVec2fArray& out)
{
    if (!in.IsHolding<VtVec2dArray>()) return false;
    const auto& src = in.UncheckedGet<VtVec2dArray>();
    out.resize(src.size());
    std::transform(src.begin(), src.end(), out.begin(),
        [](const GfVec2d& v) { return GfVec2f(v); });
    return true;
}

inline bool HdArnoldDowncastDoubleArray(const VtValue& in, VtVec3fArray& out)
{
    if (!in.IsHolding<VtVec3dArray>()) return false;
    const auto& src = in.UncheckedGet<VtVec3dArray>();
    out.resize(src.size());
    std::transform(src.begin(), src.end(), out.begin(),
        [](const GfVec3d& v) { return GfVec3f(v); });
    return true;
}

inline bool HdArnoldDowncastDoubleArray(const VtValue& in, VtVec4fArray& out)
{
    if (!in.IsHolding<VtVec4dArray>()) return false;
    const auto& src = in.UncheckedGet<VtVec4dArray>();
    out.resize(src.size());
    std::transform(src.begin(), src.end(), out.begin(),
        [](const GfVec4d& v) { return GfVec4f(v); });
    return true;
}

/// Try to populate `out` (a VtArray of single-precision floats) from a
/// VtValue that may hold either the matching float array or its double
/// counterpart. Float arrays are pass-through (VtArray is copy-on-write).
/// Double arrays are converted element-by-element. Anything else returns
/// false and leaves `out` untouched. (issue #480)
template <typename T>
inline bool HdArnoldUnboxArrayValue(const VtValue& in, T& out)
{
    if (in.IsHolding<T>()) {
        out = in.UncheckedGet<T>();
        return true;
    }
    return HdArnoldDowncastDoubleArray(in, out);
}

/// Unboxing sampled type with type checking and no error codes thrown. Count on @param out will be equal to the number
/// of samples that could be converted. Sample conversion exits as soon as a single sample doesn't hold the correct
/// type.
///
/// Alternative to HdTimeSampleArray::UnboxFrom which uses the error-throwing VtValue::Get function.
///
/// In addition to strict type matching, double-precision array variants
/// (VtVec3dArray vs VtVec3fArray, etc.) are accepted and converted to the
/// target float type. (issue #480)
///
/// @param in Input value holding the boxed samples.
/// @param out Output value with the specified type.
template <typename T>
void HdArnoldUnboxSample(const HdArnoldSampledType<VtValue>& in, HdArnoldSampledType<T>& out)
{
    const auto count = std::min<uint32_t>(std::min<uint32_t>(in.count, in.values.size()), in.times.size());
    out.Resize(count);
    out.count = 0;
    for (auto i = decltype(count){0}; i < count; i += 1, out.count += 1) {
        // HdArnoldUnboxArrayValue accepts either the requested T or, for
        // T == VtFloatArray / VtVec[234]fArray, the matching double-precision
        // variant (with element-by-element conversion). For any other T, it
        // degrades to the original strict IsHolding<T> check.
        if (!HdArnoldUnboxArrayValue(in.values[i], out.values[i])) {
            break;
        }
        out.times[i] = in.times[i];
    }
}

/// Resample and unbox the values
/// @param in Input value holding the boxed samples.
/// @param shutter The shutter range.
/// @param out Output value with the specified type.
///
/// As with HdArnoldUnboxSample, double-precision array variants are
/// accepted and converted to the requested float type. (issue #480)
template <typename T>
void HdArnoldUnboxResample(const HdArnoldSampledType<VtValue>& in, GfVec2f shutter, HdArnoldSampledType<T>& out)
{
    const uint32_t count = std::min<uint32_t>(std::min<uint32_t>(in.count, in.values.size()), in.times.size());
    TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> timeSamples;
    GetShutterTimeSamples(shutter, count, timeSamples);
    out.Resize(count);
    out.count = 0;
    for (uint32_t i = 0; i < count; i += 1, out.count += 1) {
        out.times[i] = timeSamples[i];
        const VtValue resampled = in.Resample(out.times[i]);
        if (!HdArnoldUnboxArrayValue(resampled, out.values[i])) {
            break;
        }
    }
}


/// @brief Hydra2 helper to ensure the samples count is at least 2 or zero when there is a shutter interval.
///  This function can be useful only when samples.count is used later on as the number of samples to pass to Arnold. 
///  
/// @param shutter 
/// @param samples
template <typename T>
void HdArnoldEnsureSamplesCount(const GfVec2f& shutter, HdArnoldSampledType<T>& samples)
{
    if (shutter[0] != shutter[1]) {
        if (samples.count == 1) {
            const T value = samples.values[0];
            samples.Resize(2);
            samples.times[0] = shutter[0];
            samples.times[1] = shutter[1];
            samples.values[0] = value;
            samples.values[1] = value;
        }
    }
}

using HdArnoldSubsets = std::vector<SdfPath>;

/// Sets the transform on an Arnold node from a Hydra Primitive.
///
/// @param node Pointer to the Arnold Node.
/// @param sceneDelegate Pointer to the Scene Delegate.
/// @param id Path to the primitive.
HDARNOLD_API
void HdArnoldSetTransform(AtNode* node, HdSceneDelegate* sceneDelegate, const SdfPath& id, GfVec2f samplingInterval = {0.f, 0.f});
/// Sets the transform on multiple Arnold nodes from a single Hydra Primitive.
///
/// @param node Vector holding all the Arnold Nodes.
/// @param sceneDelegate Pointer to the Scene Delegate.
/// @param id Path to the primitive.
HDARNOLD_API
void HdArnoldSetTransform(const std::vector<AtNode*>& nodes, HdSceneDelegate* sceneDelegate, const SdfPath& id, GfVec2f samplingInterval = {0.f, 0.f});
/// Sets a Parameter on an Arnold Node from a VtValue.
///
/// @param node Pointer to the Arnold Node.
/// @param pentry Pointer to a Constant AtParamEntry struct for the Parameter.
/// @param value VtValue of the Value to be set.
/// @param renderDelegate Pointer to the current render delegate
HDARNOLD_API
void HdArnoldSetParameter(AtNode* node, const AtParamEntry* pentry, 
    const VtValue& value, HdArnoldRenderDelegate *renderDelegate);
/// Converts constant scope primvars to built-in parameters. When the attribute holds an array, the first element will
/// be used.
///
/// If @param visibility is not a nullptr, the visibility calculation will store the value in the pointed uint8_t
/// instead of setting it on the node.
///
/// @param node Pointer to an Arnold node.
/// @param delegate Pointer to the Scene Delegate.
/// @param name Name of the primvar.
/// @param value Value of the primvar.
/// @param visibility Pointer to the output visibility parameter.
/// @param sidedness Pointer to the output sidedness parameter.
/// @param autobumpVisibility Pointer to the output autobump_visibility parameter.
/// @param renderDelegate Pointer to the current Render Delegate.
/// @return Returns true if the conversion was successful.
HDARNOLD_API
bool ConvertPrimvarToBuiltinParameter(
    AtNode* node, const TfToken& name, const VtValue& value, HdArnoldRayFlags* visibility, HdArnoldRayFlags* sidedness,
    HdArnoldRayFlags* autobumpVisibility, HdArnoldRenderDelegate *renderDelegate);

/// Converts constant scope primvars to Arnold ray flags. They can be used for parameters "visibility", "sidedness" 
/// and "autobump_visibility". The attributes can come as separate components for ray types, e.g.
/// "arnold:visibility:camera = 0". We need to concatenate each of these statements into a single HdArnoldRayFlags,
/// before we finally compose them into a single AtByte arnold parameter
/// @param node Pointer to an Arnold node.
/// @param name Name of the primvar
/// @param value Value of the primvar.
/// @param visibility Pointer to the output visibility parameter.
/// @param sidedness Pointer to the output sidedness parameter.
/// @param autobumpVisibility Pointer to the output autobump_visibility parameter.
/// @return Returns true if the primvar was actually for a ray flag, false otherwise
HDARNOLD_API
bool ConvertPrimvarToRayFlag(AtNode* node, const TfToken& name, const VtValue& value, HdArnoldRayFlags* visibility, HdArnoldRayFlags* sidedness,
    HdArnoldRayFlags* autobumpVisibility);

/// Sets a Constant scope Primvar on an Arnold node from a Hydra Primitive.
///
/// There is some additional type remapping done to deal with various third
/// party apps:
/// bool -> bool / int / long
/// int -> int / long
/// float -> float / double
///
/// The function also calls ConvertPrimvarToBuiltinParameter.
///
/// @param node Pointer to an Arnold Node.
/// @param name Name of the primvar.
/// @param role Role of the primvar.
/// @param value Value of the primvar.
/// @param visibility Pointer to the output visibility parameter.
/// @param sidedness Pointer to the output sidedness parameter.
/// @param autobumpVisibility Pointer to the output autobump_visibility parameter.
/// @param renderDelegate Pointer to the current Render Delegate.
HDARNOLD_API
void HdArnoldSetConstantPrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, HdArnoldRayFlags* visibility,
    HdArnoldRayFlags* sidedness, HdArnoldRayFlags* autobumpVisibility, 
    HdArnoldRenderDelegate *renderDelegate);
/// Sets a Constant scope Primvar on an Arnold node from a Hydra Primitive.
///
/// There is some additional type remapping done to deal with various third
/// party apps:
/// bool -> bool / int / long
/// int -> int / long
/// float -> float / double
///
/// The function also calls ConvertPrimvarToBuiltinParameter.
///
/// @param node Pointer to an Arnold Node.
/// @param id Path to the Primitive.
/// @param sceneDelegate Pointer to the Scene Delegate.
/// @param primvarDesc Description of the primvar.
/// @param visibility Pointer to the output visibility parameter.
/// @param sidedness Pointer to the output sidedness parameter.
/// @param autobumpVisibility Pointer to the output autobump_visibility parameter.
/// @param renderDelegate Pointer to the current render delegate.
HDARNOLD_API
void HdArnoldSetConstantPrimvar(
    AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate, const HdPrimvarDescriptor& primvarDesc,
    HdArnoldRayFlags* visibility, HdArnoldRayFlags* sidedness, HdArnoldRayFlags* autobumpVisibility,
    HdArnoldRenderDelegate *renderDelegate);
/// Sets a Uniform scope Primvar on an Arnold node from a Hydra Primitive.
///
/// @param node Pointer to an Arnold Node.
/// @param name Name of the primvar.
/// @param role Role of the primvar.
/// @param value Value of the primvar.
HDARNOLD_API
void HdArnoldSetUniformPrimvar(AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, 
    const VtIntArray* indices, HdArnoldRenderDelegate *renderDelegate);
/// Sets a Vertex scope Primvar on an Arnold node from a Hydra Primitive.
///
/// @param node Pointer to an Arnold Node.
/// @param name Name of the primvar.
/// @param role Role of the primvar.
/// @param value Value of the primvar.
HDARNOLD_API
void HdArnoldSetVertexPrimvar(AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, 
    const VtIntArray* indices, HdArnoldRenderDelegate *renderDelegate);

/// Sets a Face-Varying scope Primvar on an Arnold node from a Hydra Primitive. If @p vertexCounts is not a nullptr
/// and it is not empty, it is used to reverse the order of the generated face vertex indices, to support
/// left handed topologies.
///
/// @param node Pointer to an Arnold Node.
/// @param name Name of the primvar.
/// @param role Role of the primvar.
/// @param value Value of the primvar.
/// @param valueIndices Face-varying indices for the primvar.
/// @param vertexCounts Optional pointer to the VtIntArray holding the face vertex counts for the mesh.
/// @param vertexCountSum Optional size_t with sum of the vertexCounts.
HDARNOLD_API
void HdArnoldSetFaceVaryingPrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, HdArnoldRenderDelegate *renderDelegate,
    const VtIntArray& valueIndices,
    const VtIntArray* vertexCounts = nullptr, const size_t* vertexCountSum = nullptr);
/// Sets instance primvars on an instancer node.
///
/// @param node Pointer to the Arnold instancer node.
/// @param name Name of the variable to be set.
/// @param role Role of the primvar.
/// @param indices Indices telling us which values we need from the array.
/// @param value Value holding a VtArray<T>.
/// @param parentInstanceCount Number of parent instances (for nested instancers)
/// @param childInstanceCount Number of child instances (for nested instancers)
HDARNOLD_API
void HdArnoldSetInstancePrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtIntArray& indices, 
    const VtValue& value, HdArnoldRenderDelegate* renderDelegate);
/// Returns the mesh light parameter set by a primvar of a mesh with a mesh light (primvars:arnold:light).
///
/// The parameter is X for arnold:light:X, and for arnold:X when X is a parameter of the mesh_light
/// node (except matrix). The other primvars apply to the mesh.
///
/// @param primvarName Name of the primvar, without the primvars: prefix.
/// @return The name of the mesh_light parameter, or an empty token.
HDARNOLD_API
TfToken HdArnoldGetMeshLightParameter(const TfToken& primvarName);
/// Sets positions attribute on an Arnold shape from a VtVec3fArray primvar.
///
/// If velocities or accelerations are non-zero, the shutter range is non-instantaneous and the scene delegate only
/// returns a single primvar sample, velocities and accelerations are used to extrapolate positions.
///
/// @param node Pointer to an Arnold node.
/// @param paramName Name of the positions parameter on the Arnold node.
/// @param id Path to the Hydra Primitive.
/// @param sceneDelegate Pointer to the Scene Delegate.
/// @param param Constant pointer to the Arnold Render param struct.
/// @param deformKeys Number of geometry time samples to extrapolate when using acceleration.
/// @param primvars Optional constant pointer to all the available primvars on a primitive.
/// @return Number of keys for the position.
HDARNOLD_API
size_t HdArnoldSetPositionFromPrimvar(
    AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate, const AtString& paramName,
    const HdArnoldRenderParam* param, int deformKeys = HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES,
    const HdArnoldPrimvarMap* primvars = nullptr,  HdArnoldSampledPrimvarType *pointsSample = nullptr);
/// Sets positions attribute on an Arnold shape from a VtValue holding VtVec3fArray.
///
/// @param node Pointer to an Arnold node.
/// @param paramName Name of the positions parameter on the Arnold node.
/// @param value Value holding a VtVec3fArray.
HDARNOLD_API
void HdArnoldSetPositionFromValue(AtNode* node, const AtString& paramName, const VtValue& value);
/// Sets radius attribute on an Arnold shape from a float primvar.
///
/// This function looks for a widths primvar, which will be multiplied by 0.5
/// before set on the node.
///
/// @param node Pointer to an Arnold node.
/// @param paramName Name of the positions parameter on the Arnold node.
/// @param id Path to the Hydra Primitive.
/// @param sceneDelegate Pointer to the Scene Delegate.
HDARNOLD_API
void HdArnoldSetRadiusFromPrimvar(AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate);

HDARNOLD_API
void HdArnoldSetNormalsFromPrimvar(AtNode* node, const SdfPath& id, const TfToken& primvarName, const AtString& arnoldAttr, HdSceneDelegate* sceneDelegate, const HdArnoldRenderParam* param);

/// Insert a primvar into a primvar map. Add a new entry if the primvar is not part of the map, otherwise update
/// the existing entry.
///
/// @param primvars Output reference to the primvar map.
/// @param name Name of the primvar.
/// @param role Role of the primvar.
/// @param interpolation Interpolation of the primvar.
/// @param value Value of the primvar.
/// @param valueIndices Face-varying indices of the primvar.
HDARNOLD_API
void HdArnoldInsertPrimvar(
    HdArnoldPrimvarMap& primvars, const TfToken& name, const TfToken& role, HdInterpolation interpolation,
    const VtValue& value,
    const VtIntArray& valueIndices
);
/// Get the computed primvars using HdExtComputation.
///
/// @param delegate Pointer to the Hydra Scene Delegate.
/// @param id Path to the Hyra Primitive.
/// @param dirtyBits Dirty bits of what has changed for the current sync.
/// @param primvars Output variable to store the computed primvars.
/// @return Returns true if anything computed False otherwise.
/// @param interpolations Optional variable to specify which interpolations to query.
HDARNOLD_API
bool HdArnoldGetComputedPrimvars(
    HdSceneDelegate* delegate, const SdfPath& id, HdDirtyBits dirtyBits, HdArnoldPrimvarMap& primvars,
    const std::vector<HdInterpolation>* interpolations = nullptr, HdArnoldSampledPrimvarType *pointsSample = nullptr);

/// Get the non-computed primvars and ignoring the points primvar. If multiple position keys are used, the function
/// does not query the value of the normals.
///
/// @param delegate Pointer to the Hydra Scene Delegate.
/// @param id Path to the Hyra Primitive.
/// @param dirtyBits Dirty bits of what has changed for the current sync.
/// @param multiplePositionKeys If the points primvar has multiple position keys.
/// @param primvars Output variable to store the primvars.
/// @param interpolations Optional variable to specify which interpolations to query.
/// @param removedPrimvars Optional output: when given, the primvars of @p primvars that the scene delegate doesn't
///  provide anymore (neither as primvars nor as computed primvars, for the queried interpolations) are erased from
///  @p primvars, and their names are returned here. The points are never reported as removed.
HDARNOLD_API
void HdArnoldGetPrimvars(
    HdSceneDelegate* delegate, const SdfPath& id, HdDirtyBits dirtyBits, 
    HdArnoldPrimvarMap& primvars, const std::vector<HdInterpolation>* interpolations = nullptr,
    TfTokenVector* removedPrimvars = nullptr);

/// Removes from an arnold shape what was set by primvars that don't exist anymore: the user parameters declared
/// for them (and their indices), and the builtin parameters set by primvars:arnold:xyz primvars. The ray flags
/// (primvars:arnold:visibility:xyz, etc.) are recomposed by the shapes and are not handled here. The render must be
/// interrupted before calling this function.
///
/// @param node The arnold shape.
/// @param removedPrimvars The names of the removed primvars, as returned by HdArnoldGetPrimvars.
/// @param builtinPrimvars The primvars that the shape converts to builtin parameters, with these parameters, which
///  are reset when the primvars are removed.
using HdArnoldBuiltinPrimvars = std::vector<std::pair<TfToken, AtString>>;
HDARNOLD_API
void HdArnoldRemovePrimvars(
    AtNode* node, const TfTokenVector& removedPrimvars, const HdArnoldBuiltinPrimvars& builtinPrimvars = {});

/// Sets the gs_input_color_space of gaussian splats from the USD color space of their colors, read from the colorSpace
/// of their color primvar in the scene index (Hydra 2 only), which the usdImagingArnold plugin sets. The parameter is left alone when
/// primvars:arnold:gs_input_color_space overrides it, and reset when no color space is authored.
///
/// @param node Arnold points node in gaussian mode.
/// @param delegate Pointer to the Scene Delegate.
/// @param id Path to the primitive.
/// @param primvars The primvars of the shape, without the removed ones.
HDARNOLD_API
void HdArnoldSetGaussianSplatColorSpace(
    AtNode* node, HdSceneDelegate* delegate, const SdfPath& id, const HdArnoldPrimvarMap& primvars);

/// Get the shidxs from a topology and save the material paths to @param arnoldSubsets.
///
/// @param subsets Const reference to HdGeomSubsets of the shape.
/// @param numFaces Number of faces on the object.
/// @param arnoldSubsets Output parameter containing the path to all the materials for each geometry subset. The
/// ordering
///  of the materials matches the ordering of the shader indices in the returned array.
/// @return Arnold array of uint8_t, with the shader indices for each face.
HDARNOLD_API
AtArray* HdArnoldGetShidxs(const HdGeomSubsets& subsets, int numFaces, HdArnoldSubsets& arnoldSubsets);

/// Returns whether the Hydra scene index should be used, based on the
/// USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX environment variable. Defaults to
/// true, matching USD's own default (26.03+), when the variable is unset.
HDARNOLD_API
bool HdArnoldIsSceneIndexEnabled();

/// Use the velocities and accelerations primvars to extrapolate the positions.
///
///
size_t ExtrapolatePositions(AtNode* node, const AtString& paramName, HdArnoldSampledType<VtVec3fArray>& xf, const HdArnoldRenderParam* param, int deformKeys, const HdArnoldPrimvarMap* primvars);


// Find the index of the reference time (time == 0) or above

template<typename SampledTyped>
inline
int GetReferenceTimeIndex(const SampledTyped &xf) {
    int timeIndex = 0;
    for (size_t i = 0; i < xf.times.size(); ++i) {
        if (xf.times[i] >= 0) {
            timeIndex = i;
            break;
        }
    }
    return timeIndex;
}

// Find the index of the sample USD holds at the frame when the array sizes differ: the sample at the reference time
// (time == 0) if there's one, otherwise the last sample before it, otherwise the first sample. Its size matches the
// arrays that aren't interpolated, like the topology.

template<typename SampledTyped>
inline
int GetHeldFrameTimeIndex(const SampledTyped &xf) {
    int timeIndex = 0;
    for (size_t i = 0; i < xf.count && xf.times[i] <= 0; ++i) {
        timeIndex = static_cast<int>(i);
    }
    return timeIndex;
}

template<typename SampledTyped>
inline
bool IsVaryingTopology(const SampledTyped &xf) {
    if (xf.count == 0) return false;
    const auto& v0 = xf.values[0];
    for (size_t i = 0; i < xf.count; ++i) {
        const auto& vi = xf.values[i];
        if (vi.size() != v0.size()) {
            return true;
        }
    }
    return false;
}

template <typename SampledPrimvarType>
inline void SamplePrimvar(
    HdSceneDelegate* sceneDelegate, const SdfPath& id, const TfToken& key, const GfVec2f& shutterRange,
    SampledPrimvarType* samples)
{
#ifdef ENABLE_SCENE_INDEX
    sceneDelegate->SamplePrimvar(id, key, shutterRange[0], shutterRange[1], samples);
#else
    sceneDelegate->SamplePrimvar(id, key, samples);
#endif
    // A stage can author more time samples than an Arnold array can hold.
    HdArnoldLimitSampleCount(*samples);
}

template <typename SampledPrimvarType>
inline void SampleIndexedPrimvar(
    HdSceneDelegate* sceneDelegate, const SdfPath& id, const TfToken& key, const GfVec2f& shutterRange,
    SampledPrimvarType* samples)
{
#ifdef ENABLE_SCENE_INDEX
    sceneDelegate->SampleIndexedPrimvar(id, key, shutterRange[0], shutterRange[1], samples);
#else
    sceneDelegate->SampleIndexedPrimvar(id, key, samples);
#endif
    // A stage can author more time samples than an Arnold array can hold.
    HdArnoldLimitSampleCount(*samples);
}

template <typename SampledPrimvarType>
inline void SampleInstancerTransform(
    HdSceneDelegate* sceneDelegate, const SdfPath& id, const GfVec2f& shutterRange,
    SampledPrimvarType* samples)
{
#ifdef ENABLE_SCENE_INDEX
    sceneDelegate->SampleInstancerTransform(id, shutterRange[0], shutterRange[1], samples);
#else
    sceneDelegate->SampleInstancerTransform(id, samples);
#endif
    // A stage can author more time samples than an Arnold array can hold.
    HdArnoldLimitSampleCount(*samples);
}

template <typename SampledPrimvarType>
inline void SampleTransform(
    HdSceneDelegate* sceneDelegate, const SdfPath& id, const GfVec2f& shutterRange,
    SampledPrimvarType* samples)
{
#ifdef ENABLE_SCENE_INDEX
    sceneDelegate->SampleTransform(id, shutterRange[0], shutterRange[1], samples);
#else
    sceneDelegate->SampleTransform(id, samples);
#endif
    // A stage can author more time samples than an Arnold array can hold.
    HdArnoldLimitSampleCount(*samples);
}

#ifdef ZERO_DEPTH_BACKGROUND
/// A ray that hits nothing - including a visible skydome or background shader - reports a
/// Z at or beyond the camera's far_clip. Houdini drives viewport camera moves from the
/// depth under the cursor, so these pixels need to read back as 0 instead, the same as
/// Karma writes (alpha can't be used for this: a visible skydome has an alpha of 1).
///
/// @param universe The Arnold universe to read the active camera's far_clip from.
/// @return The Z value at or above which a pixel should be treated as background and
/// written as 0. Includes a small tolerance for the float rounding of a Z clamped to
/// far_clip.
HDARNOLD_API
float HdArnoldGetBackgroundDepthZ(AtUniverse* universe);
#endif

PXR_NAMESPACE_CLOSE_SCOPE
