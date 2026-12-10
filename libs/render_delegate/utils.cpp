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
#include "utils.h"

#include <pxr/base/arch/env.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4h.h>

#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/stringUtils.h>

#include <pxr/usd/sdf/assetPath.h>

#include "pxr/imaging/hd/extComputationUtils.h"
#include <pxr/imaging/hd/dataSource.h>
#ifdef ENABLE_SCENE_INDEX // Hydra2
#include <pxr/imaging/hd/dataSourceLegacyPrim.h>
#include <pxr/imaging/hd/dataSourceTypeDefs.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#endif // ENABLE_SCENE_INDEX // Hydra2

#include "render_delegate.h"

#include <algorithm>
#include <type_traits>
#include <unordered_set>
#include <parameters_utils.h>
#include <shape_utils.h>
#include <iostream>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((arnoldMotionEnd, "arnold:motion_end"))
    ((arnoldMotionStart, "arnold:motion_start"))
    ((arnoldMatrix, "arnold:matrix"))
    ((arnoldName, "arnold:name"))
    ((arnoldVisibility, "arnold:visibility"))
    ((visibilityPrefix, "visibility:"))
    ((sidednessPrefix, "sidedness:"))
    ((autobumpVisibilityPrefix, "autobump_visibility:"))
);
// clang-format on

namespace {


const std::vector<HdInterpolation> primvarInterpolations{
    HdInterpolationConstant, HdInterpolationUniform,     HdInterpolationVarying,
    HdInterpolationVertex,   HdInterpolationFaceVarying, HdInterpolationInstance,
};


inline bool _TokenStartsWithToken(const TfToken& t0, const TfToken& t1)
{
    return strncmp(t0.GetText(), t1.GetText(), t1.size()) == 0;
}

} // namespace

// Build-time default for the Hydra 1 / Hydra 2 choice, set from the ENABLE_HYDRA2 build
// option. This is deliberately independent of ENABLE_SCENE_INDEX: that one says whether the
// scene index filters are compiled in at all, and Hydra 1 needs them just as much as Hydra 2
// does (HdRenderIndex applies the per-renderer filters under scene index emulation, which is
// on by default in either mode). Hosts that are not ready for Hydra 2 build with
// ENABLE_HYDRA2=False and must keep BUILD_SCENE_INDEX_PLUGIN enabled.
#ifndef ARNOLD_ENABLE_HYDRA2
#define ARNOLD_ENABLE_HYDRA2 1
#endif

bool HdArnoldIsSceneIndexEnabled()
{
    if (!ArchHasEnv("USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX"))
        return ARNOLD_ENABLE_HYDRA2 != 0;

    std::string useSceneIndex = ArchGetEnv("USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX");
    std::string::size_type i = useSceneIndex.find(" ");
    while (i != std::string::npos) {
        useSceneIndex.erase(i, 1);
        i = useSceneIndex.find(" ");
    }
    return useSceneIndex != "0";
}

void HdArnoldSetTransform(AtNode* node, HdSceneDelegate* sceneDelegate, const SdfPath& id, GfVec2f samplingInterval)
{
    HdArnoldSampledMatrixType xf{};

    SampleTransform(sceneDelegate, id, samplingInterval, &xf);
    const float timeStart = samplingInterval[0];
    const float timeEnd = samplingInterval[1];
    HdArnoldEnsureSamplesCount(samplingInterval, xf);

    if (Ai_unlikely(xf.count == 0)) {
        AiNodeSetArray(node, str::matrix, AiArray(1, 1, AI_TYPE_MATRIX, AiM4Identity()));
        AiNodeResetParameter(node, str::motion_start);
        AiNodeResetParameter(node, str::motion_end);
        return;
    }
    int transformKeys = 0;
    VtValue transformKeysVal = sceneDelegate->Get(id, str::t_transformKeys);
    if (transformKeysVal.IsHolding<int>()) {
        transformKeys = transformKeysVal.UncheckedGet<int>();
    } else {
        // If transform_keys is not set, check deform_keys for backwards compatibility
        transformKeysVal = sceneDelegate->Get(id, str::t_deformKeys);
        if (transformKeysVal.IsHolding<int>()) {
            transformKeys = transformKeysVal.UncheckedGet<int>();
        }
    }
    if (transformKeys > 0) {
        auto xfOrig = xf;
        xf.count = transformKeys;
        xf.times.resize(transformKeys);
        xf.values.resize(transformKeys);
        // If an amount of transform keys is provided, we must resample
        // the times & values to match the new amount
        const float divisor = std::max(static_cast<float>(transformKeys) - 1.f, 1.f);
        for (int i = 0; i < transformKeys; ++i) {
            xf.times[i] = (transformKeys == 1)
                ? timeStart
                : timeStart + i * (timeEnd - timeStart) / divisor;
            xf.values[i] = xfOrig.Resample(xf.times[i]);
        }
    }

    AtArray* matrices = AiArrayAllocate(1, xf.count, AI_TYPE_MATRIX);
    AtMatrix mtx;

    for (size_t i = 0; i < xf.count; i++) {
        if (i == 0 || i == xf.count - 1) {
            // For first & last keys, we can just use the sample value
            ConvertValue(mtx, xf.values[i]);
        } else {
            // The input time samples might not be regularly spaced.
            // In that case we must resample the values to regular time samples, 
            // since Arnold only supports regular keys in arrays. 
            // We first compute the time expected by Arnold for this key
            float time = timeStart + i * (timeEnd - timeStart) /
                (static_cast<float>(xf.count)-1.f);
            
            // Now we compare the arnold "key" time to the sample time
            if (std::abs(xf.times[i] - time) < AI_EPSILON) {
                // The time sample is at the expected key for arnold
                // so we can just use its returned value
                ConvertValue(mtx, xf.values[i]);
            }
            else {
                // The input time sample does not match the time expected by Arnold,
                // so we must resample the value 
                ConvertValue(mtx, xf.Resample(time));
            }
        }
        AiArraySetMtx(matrices, i, mtx);
    }  
    AiNodeSetArray(node, str::matrix, matrices);
    // We expect the samples to be sorted, and we reset motion start and motion end if there is only one sample.
    // This might be an [] in older USD versions, so not using standard container accessors.
    if (xf.count > 1) {
        AiNodeSetFlt(node, str::motion_start, samplingInterval[0]);
        AiNodeSetFlt(node, str::motion_end, samplingInterval[1]);
    } else {
        AiNodeResetParameter(node, str::motion_start);
        AiNodeResetParameter(node, str::motion_end);
    }
}

void HdArnoldSetTransform(const std::vector<AtNode*>& nodes, HdSceneDelegate* sceneDelegate, const SdfPath& id, GfVec2f samplingInterval)
{
    HdArnoldSampledMatrixType xf{};
    SampleTransform(sceneDelegate, id, samplingInterval, &xf);
    HdArnoldEnsureSamplesCount(samplingInterval, xf);
    const auto nodeCount = nodes.size();
    if (Ai_unlikely(xf.count == 0)) {
        // The normal path below explicitly handles nodes[0] outside the loop; the
        // fallback must do the same or nodes[0] would keep its stale matrix while
        // every other node was reset to identity.
        for (auto i = decltype(nodeCount){0}; i < nodeCount; ++i) {
            AiNodeSetArray(nodes[i], str::matrix, AiArray(1, 1, AI_TYPE_MATRIX, AiM4Identity()));
            AiNodeResetParameter(nodes[i], str::motion_start);
            AiNodeResetParameter(nodes[i], str::motion_end);
        }
        return;
    }
    AtArray* matrices = AiArrayAllocate(1, xf.count, AI_TYPE_MATRIX);
    AtMatrix mtx;
    for (auto i = decltype(xf.count){0}; i < xf.count; ++i) {
        ConvertValue(mtx, xf.values[i]);
        AiArraySetMtx(matrices, i, mtx);
    }
    const auto motionStart = samplingInterval[0];
    const auto motionEnd = samplingInterval[1];
    auto setMotion = [&](AtNode* node) {
        if (xf.count > 1) {
            AiNodeSetFlt(node, str::motion_start, motionStart);
            AiNodeSetFlt(node, str::motion_end, motionEnd);
        } else {
            AiNodeResetParameter(node, str::motion_start);
            AiNodeResetParameter(node, str::motion_end);
        }
    };
    if (nodeCount > 0) {
        // You can't set the same array on two different nodes,
        // because it causes a double-free.
        // TODO(pal): we need to check if it's still the case with Arnold 5.
        for (auto i = decltype(nodeCount){1}; i < nodeCount; ++i) {
            AiNodeSetArray(nodes[i], str::matrix, AiArrayCopy(matrices));
            setMotion(nodes[i]);
        }
        AiNodeSetArray(nodes[0], str::matrix, matrices);
        setMotion(nodes[0]);
    }
}

void HdArnoldSetParameter(AtNode* node, const AtParamEntry* pentry, const VtValue& value, 
    HdArnoldRenderDelegate *renderDelegate)
{
    if (value.IsEmpty() || pentry == nullptr)
        return;

    const AtString paramName = AiParamGetName(pentry);
    const uint8_t paramType = AiParamGetType(pentry);

    if (paramType == AI_TYPE_STRING && paramName == str::name) {
        // If attribute "name" is set in the usd prim, we need to set the node name
        // accordingly. We also store this node original name in a map, that we
        // might use later on, when processing connections.
        VtValue nameValue;
        std::string nameStr = VtValueGetString(value);
        std::string nodeName = AiNodeGetName(node);
        if ((!nameStr.empty()) && nameStr != nodeName) {
            AiNodeSetStr(node, str::name, AtString(nameStr.c_str()));
            renderDelegate->GetAPIAdapter().AddNodeName(nameStr, node);
        }
        return;
    }

    uint8_t arrayType = 0;
    if (paramType == AI_TYPE_ARRAY) {
        auto* defaultParam = AiParamGetDefault(pentry);
        if (defaultParam->ARRAY() == nullptr) {
            return;
        }
        arrayType = AiArrayGetType(defaultParam->ARRAY());
    }

    InputAttribute attr;
    attr.value = value;
    std::string paramNameStr(paramName.c_str());
    TimeSettings time; // dummy time settings    
    ReadAttribute(attr, node, paramNameStr, time, renderDelegate->GetAPIAdapter(), paramType, arrayType);
}


bool ConvertPrimvarToRayFlag(AtNode* node, const TfToken& name, const VtValue& value, HdArnoldRayFlags* visibility, 
    HdArnoldRayFlags* sidedness, HdArnoldRayFlags* autobumpVisibility)
{
    if (!_TokenStartsWithToken(name, str::t_arnold_prefix)) {
        return false;
    }

    // In addition to parameters like arnold:visibility:camera, etc...
    // we also want to support arnold:visibility as this is what the writer 
    // will author. Note that we could be trying to set this attribute on a node 
    // that doesn't have any visibility attribute (e.g. a light), so we need to check
    // the HdArnoldRayFlags pointer exists (see #1535)
    if (visibility && name == _tokens->arnoldVisibility) {
        uint8_t visibilityValue = VtValueGetInt(value);
        AiNodeSetByte(node, str::visibility, visibilityValue);
        // In this case we want to force the visibility to be this current value.
        // So we first need to remove any visibility flag, and then we set the new one
        visibility->SetPrimvarFlag(~visibilityValue, false);
        return true;
    }
    const auto* paramName = name.GetText() + str::t_arnold_prefix.size();    
    // We are checking if it's a visibility flag in form of
    // primvars:arnold:visibility:xyz where xyz is a name of a ray type.
    auto charStartsWithToken = [&](const char *c, const TfToken& t) { return strncmp(c, t.GetText(), t.size()) == 0; };

    if (visibility && charStartsWithToken(paramName, _tokens->visibilityPrefix)) {
        const auto* rayName = paramName + _tokens->visibilityPrefix.size();
        visibility->SetRayFlag(rayName, value);
        return true;
    }
    if (sidedness && charStartsWithToken(paramName, _tokens->sidednessPrefix)) {
        const auto* rayName = paramName + _tokens->sidednessPrefix.size();
        sidedness->SetRayFlag(rayName, value);
        return true;
    }
    if (autobumpVisibility && charStartsWithToken(paramName, _tokens->autobumpVisibilityPrefix)) {
        const auto* rayName = paramName + _tokens->autobumpVisibilityPrefix.size();
        autobumpVisibility->SetRayFlag(rayName, value);
        return true;
    }
    // This attribute wasn't meant for one of the 3 ray flag attributes
    return false;
}

bool ConvertPrimvarToBuiltinParameter(
    AtNode* node, const TfToken& name, const VtValue& value, HdArnoldRayFlags* visibility, HdArnoldRayFlags* sidedness,
    HdArnoldRayFlags* autobumpVisibility, HdArnoldRenderDelegate *renderDelegate)
{
    if (!_TokenStartsWithToken(name, str::t_arnold_prefix)) {
        return false;
    }
    if (name == _tokens->arnoldMotionStart || name == _tokens->arnoldMotionEnd)
        return true;

    // In addition to parameters like arnold:visibility:camera, etc...
    // we also want to support arnold:visibility as this is what the arnold-usd writer 
    // will author
    if (visibility && name == _tokens->arnoldVisibility) {
        uint8_t visibilityValue = VtValueGetInt(value);
        AiNodeSetByte(node, str::visibility, visibilityValue);
        // In this case we want to force the visibility to be this current value.
        // So we first need to remove any visibility flag, and then we set the new one
        visibility->SetPrimvarFlag(~visibilityValue, false);
        return true;
    }

    if (ConvertPrimvarToRayFlag(node, name, value, visibility, sidedness, autobumpVisibility)) {
        return true;
    }

    // Extract the arnold prefix from the primvar name
    const auto* paramName = name.GetText() + str::t_arnold_prefix.size();    
    const auto* nodeEntry = AiNodeGetNodeEntry(node);
    const auto* paramEntry = AiNodeEntryLookUpParameter(nodeEntry, AtString(paramName));
    if (paramEntry != nullptr) {
        HdArnoldSetParameter(node, paramEntry, value, renderDelegate);
        return true;
    }
    // This attribute hasn't been recognized, let's return false so that it can be treated
    // as a user data eventually
    return false;
}

void HdArnoldSetConstantPrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, HdArnoldRayFlags* visibility,
    HdArnoldRayFlags* sidedness, HdArnoldRayFlags* autobumpVisibility, 
    HdArnoldRenderDelegate *renderDelegate)
{
    // Remap primvars:arnold:xyz parameters to xyz parameters on the node.
    if (ConvertPrimvarToBuiltinParameter(node, name, value, visibility, sidedness, autobumpVisibility, renderDelegate)) {
        return;
    }
    // If this attribute already exists in the node entry parameters list, 
    // we must skip it #1961
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), AtString(name.GetText())) != nullptr) {
        return;
    }

    DeclareAndAssignParameter(node, name, 
         str::t_constant, value, renderDelegate->GetAPIAdapter(), 
         role == HdPrimvarRoleTokens->color);
}

void HdArnoldSetConstantPrimvar(
    AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate, const HdPrimvarDescriptor& primvarDesc,
    HdArnoldRayFlags* visibility, HdArnoldRayFlags* sidedness, HdArnoldRayFlags* autobumpVisibility, 
    HdArnoldRenderDelegate *renderDelegate)
{
    HdArnoldSetConstantPrimvar(
        node, primvarDesc.name, primvarDesc.role, sceneDelegate->Get(id, primvarDesc.name), visibility, sidedness,
        autobumpVisibility, renderDelegate);
}

void HdArnoldSetUniformPrimvar(AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, const VtIntArray* indices,
    HdArnoldRenderDelegate *renderDelegate)
{
    // If this attribute already exists in the node entry parameters list, 
    // we must skip it #1961
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), AtString(name.GetText())) != nullptr) {
        return;
    }

    VtValue uniformValue = value;
    if (indices && !indices->empty()) {
        // This uniform-interpolated primvar is also indexed. We need to flatten it
        // so that arnold can support it
        VtValue flattened;
        if (FlattenIndexedValue(value, *indices, flattened))
            uniformValue = flattened;
    }

    DeclareAndAssignParameter(node, name, 
         str::t_uniform, uniformValue, renderDelegate->GetAPIAdapter(), 
         role == HdPrimvarRoleTokens->color);
}

void HdArnoldSetVertexPrimvar(AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, 
    const VtIntArray* indices, HdArnoldRenderDelegate *renderDelegate)
{
    // If this attribute already exists in the node entry parameters list, 
    // we must skip it #1961
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), AtString(name.GetText())) != nullptr) {
        return;
    }

    VtValue vertexValue = value;
    if (indices && !indices->empty()) {
        // This vertex-interpolated primvar is also indexed. We need to flatten it
        // so that arnold can support it
        VtValue flattened;
        if (FlattenIndexedValue(value, *indices, flattened))
            vertexValue = flattened;
    }
    DeclareAndAssignParameter(node, name, 
        str::t_varying, vertexValue, renderDelegate->GetAPIAdapter(), 
        role == HdPrimvarRoleTokens->color);
}

void HdArnoldSetFaceVaryingPrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtValue& value, HdArnoldRenderDelegate *renderDelegate, 
    const VtIntArray& valueIndices,
    const VtIntArray* vertexCounts, const size_t* vertexCountSum)
{
    // If this attribute already exists in the node entry parameters list, 
    // we must skip it #1961
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), AtString(name.GetText())) != nullptr) {
        return;
    }

    const uint32_t numElements = DeclareAndAssignParameter(node, name, 
        str::t_indexed, value, renderDelegate->GetAPIAdapter(), 
        role == HdPrimvarRoleTokens->color);

    // 0 means the array can't be extracted from the VtValue.
    // 1 means the array had a single element, and it was set as a constant user data.
    if (numElements <= 1) {
        return;
    }

    auto* indices =
        !valueIndices.empty() ? GenerateVertexIdxs(valueIndices, vertexCounts) :
                              GenerateVertexIdxs(numElements, vertexCounts, vertexCountSum);

    AiNodeSetArray(node, AtString(TfStringPrintf("%sidxs", name.GetText()).c_str()), indices);
}

void HdArnoldSetInstancePrimvar(
    AtNode* node, const TfToken& name, const TfToken& role, const VtIntArray& indices, const VtValue& value, HdArnoldRenderDelegate* renderDelegate)
{
    VtValue instanceValue;
    if (indices.empty() || !FlattenIndexedValue(value, indices, instanceValue))
        instanceValue = value;
    
    DeclareAndAssignParameter(node, TfToken{TfStringPrintf("instance_%s", name.GetText())}, 
         str::t_constantArray, instanceValue, renderDelegate->GetAPIAdapter(), 
         role == HdPrimvarRoleTokens->color);

}

TfToken HdArnoldGetMeshLightParameter(const TfToken& primvarName)
{
    static const std::string lightPrefix = "arnold:light:";
    static const std::string arnoldPrefix = "arnold:";
    const std::string& name = primvarName.GetString();
    if (name.size() > lightPrefix.size() && TfStringStartsWith(name, lightPrefix))
        return TfToken(name.substr(lightPrefix.size()));
    if (name.size() > arnoldPrefix.size() && TfStringStartsWith(name, arnoldPrefix) && name != "arnold:matrix") {
        const std::string paramName = name.substr(arnoldPrefix.size());
        if (AiNodeEntryLookUpParameter(AiNodeEntryLookUp(str::mesh_light), AtString(paramName.c_str())) != nullptr)
            return TfToken(paramName);
    }
    return TfToken();
}

size_t HdArnoldSetPositionFromPrimvar(
    AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate, const AtString& paramName,
    const HdArnoldRenderParam* param, int deformKeys, const HdArnoldPrimvarMap* primvars, HdArnoldSampledPrimvarType *pointsSample)
{
    HdArnoldSampledPrimvarType sample;
    if (pointsSample != nullptr && pointsSample->count > 0) {
        sample = *pointsSample;
    } else {
        SamplePrimvar(sceneDelegate, id, HdTokens->points, param->GetShutterRange(), &sample);
    }
    HdArnoldSampledType<VtVec3fArray> xf;
    HdArnoldUnboxSample(sample, xf);
    if (xf.count == 0) {
        return 0;
    }
    const auto& v0 = xf.values[0];
    if (Ai_unlikely(v0.empty())) {
        return 0;
    }
    // Check if we can/should extrapolate positions based on velocities/accelerations.
    const auto extrapolatedCount = ExtrapolatePositions(node, paramName, xf, param, deformKeys, primvars);
    if (extrapolatedCount != 0) {
        return extrapolatedCount;
    }

    if (!IsVaryingTopology(xf)) {
        TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> timeSamples;
        GetShutterTimeSamples(param->GetShutterRange(), xf.count, timeSamples);
        auto* arr = AiArrayAllocate(v0.size(), xf.count, AI_TYPE_VECTOR);
        for (size_t index = 0; index < xf.count; index++) {
            const auto data = xf.Resample(timeSamples[index]);
            AiArraySetKey(arr, index, data.data());
        }  
        AiNodeSetArray(node, paramName, arr);
        return xf.count;
    }

    // Varying topology, and no velocity. Let's choose which time sample to pick.
    // Ideally we'd want time = 0, as this is what will correspond to the amount of 
    // expected vertices in other static arrays (like vertex indices). But we might
    // not always have this time in our list, so we'll use the first positive time
    int timeIndex = GetReferenceTimeIndex(xf);
    
    // Just export a single key since the number of vertices change along the shutter range,
    // and we don't have any velocity / acceleration data
    auto* arr = AiArrayAllocate(xf.values[timeIndex].size(), 1, AI_TYPE_VECTOR);
    AiArraySetKey(arr, 0, xf.values[timeIndex].data());
    AiNodeSetArray(node, paramName, arr);

    return 1;

}

void HdArnoldSetPositionFromValue(AtNode* node, const AtString& paramName, const VtValue& value)
{
    // Accept both VtVec3fArray and VtVec3dArray; the helper does the
    // double->float per-element conversion when needed. (issue #480)
    VtVec3fArray values;
    if (!HdArnoldUnboxArrayValue(value, values)) {
        return;
    }
    AiNodeSetArray(node, paramName, AiArrayConvert(values.size(), 1, AI_TYPE_VECTOR, values.data()));
}

void HdArnoldSetRadiusFromPrimvar(AtNode* node, const SdfPath& id, HdSceneDelegate* sceneDelegate)
{
    HdArnoldSampledPrimvarType sample;
    sceneDelegate->SamplePrimvar(id, HdTokens->widths, &sample); // TODO Sampling Interval and ensure count
    HdArnoldSampledType<VtFloatArray> xf;
    HdArnoldUnboxSample(sample, xf);
    if (xf.count == 0) {
        AtArray *pointsArray = AiNodeGetArray(node, str::points);
        unsigned int pointsCount = pointsArray ? AiArrayGetNumElements(pointsArray) : 0;
        if (pointsCount > 0) {
            // USD accepts empty width attributes, or a constant width for all points,
            // but arnold fails in that case. So we need to generate a dedicated array
            std::vector<float> radiusVec(1, 0.5);
            AiNodeSetArray(node, str::radius, AiArrayConvert(1, 1, AI_TYPE_FLOAT, &radiusVec[0]));
        }
        return;
    }
    int timeIndex = GetReferenceTimeIndex(xf);
    const auto& v0 = xf.values[timeIndex];
    auto* arr = AiArrayAllocate(v0.size(), 1, AI_TYPE_FLOAT);
    auto* out = static_cast<float*>(AiArrayMap(arr));
    auto convertWidth = [](const float w) -> float { return w * 0.5f; };
    std::transform(v0.begin(), v0.end(), out, convertWidth);
    AiArrayUnmap(arr);
    AiNodeSetArray(node, str::radius, arr);
}

void HdArnoldSetNormalsFromPrimvar(AtNode* node, const SdfPath& id, const TfToken& primvarName, const AtString& arnoldAttr, HdSceneDelegate* sceneDelegate, const HdArnoldRenderParam* param)
{
    GfVec2f samplingInterval = param->GetShutterRange();
    HdArnoldSampledPrimvarType sample;
    SamplePrimvar(sceneDelegate, id, primvarName, samplingInterval, &sample);
    HdArnoldEnsureSamplesCount(samplingInterval, sample);
    HdArnoldSampledType<VtArray<GfVec3f>> xf;
    HdArnoldUnboxSample(sample, xf);
    if (xf.count == 0) {
        return;
    }
    TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> timeSamples;
    GetShutterTimeSamples(samplingInterval, xf.count, timeSamples);

    int timeIndex = GetReferenceTimeIndex(xf);
    const auto& v0 = xf.values[timeIndex];
    AtArray* arr = AiArrayAllocate(v0.size(), xf.count, AI_TYPE_VECTOR);
    for (size_t i = 0; i < xf.count; ++i) {
        const auto data = xf.Resample(timeSamples[i]);
        AiArraySetKey(arr, i, data.data());
    }
    AiNodeSetArray(node, arnoldAttr, arr);
}


void HdArnoldInsertPrimvar(
    HdArnoldPrimvarMap& primvars, const TfToken& name, const TfToken& role, HdInterpolation interpolation,
    const VtValue& value,
    const VtIntArray& valueIndices
)
{
    auto it = primvars.find(name);
    if (it == primvars.end()) {
        primvars.insert({name,
                         {value,
                          valueIndices,
                          role, interpolation}});
    } else {
        it->second.value = value;
        it->second.valueIndices = valueIndices;
        it->second.role = role;
        it->second.interpolation = interpolation;
        it->second.dirtied = true;
    }
}

bool HdArnoldGetComputedPrimvars(
    HdSceneDelegate* delegate, const SdfPath& id, HdDirtyBits dirtyBits, HdArnoldPrimvarMap& primvars,
    const std::vector<HdInterpolation>* interpolations, HdArnoldSampledPrimvarType *pointsSample)
{
    // First we are querying which primvars need to be computed, and storing them in a list to rely on
    // the batched computation function in HdExtComputationUtils.
    HdExtComputationPrimvarDescriptorVector dirtyPrimvars;
    HdExtComputationPrimvarDescriptorVector pointsPrimvars;
    for (auto interpolation : (interpolations == nullptr ? primvarInterpolations : *interpolations)) {
        const auto computedPrimvars = delegate->GetExtComputationPrimvarDescriptors(id, interpolation);
        for (const auto& primvar : computedPrimvars) {
            if (HdChangeTracker::IsPrimvarDirty(dirtyBits, id, primvar.name)) {
                if (primvar.name == HdTokens->points)
                    pointsPrimvars.emplace_back(primvar);
                else
                {

                    dirtyPrimvars.emplace_back(primvar);
                }
            }
        }
    }
    
    bool changed = false;
    if (pointsSample && !pointsPrimvars.empty()) {
        HdExtComputationUtils::SampledValueStore<HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> valueStore;
        // The returned samples count will be clamped to the maxSamples value.
        // This number is arbitrary, but could be considered as a safeguard, to avoid
        // getting arnold arrays that are completely overkill. #1992
        const size_t maxSamples = 30;
        HdExtComputationUtils::SampleComputedPrimvarValues(
            pointsPrimvars, delegate, maxSamples, &valueStore);
        
        const auto itComputed = valueStore.find(pointsPrimvars[0].name);
            
        if (itComputed != valueStore.end() && itComputed->second.count > 0) {
            changed = true;
            // Store points separately, with sampled results
            *pointsSample = itComputed->second;
        }
    }

    if (!dirtyPrimvars.empty()) {

        auto valueStore = HdExtComputationUtils::GetComputedPrimvarValues(dirtyPrimvars, delegate);

        for (const auto& primvar : dirtyPrimvars) {
            const auto itComputed = valueStore.find(primvar.name);
            if (itComputed == valueStore.end()) {
                continue;
            }
            changed = true;
            
            HdArnoldInsertPrimvar(primvars, primvar.name, primvar.role, primvar.interpolation, itComputed->second, {});
        }
    }

    return changed;
}

namespace {

// GetIndexedPrimvar only returns indices authored as int[]. Indices authored as uint[] (e.g. Alembic
// files converted to USD) are dropped, so we fetch them directly and convert them.
bool _GetUIntPrimvarIndices(
    HdSceneDelegate* delegate, const SdfPath& id, const TfToken& name, HdContainerDataSourceHandle& primDataSource,
    bool& primDataSourceFetched, VtIntArray& indices)
{
    VtValue value;
    // Delegate holding the raw indices attribute, used with Hydra 1.
    HdSceneDelegate* rawDelegate = delegate;
#ifdef ENABLE_SCENE_INDEX // Hydra2
    if (!primDataSourceFetched) {
        primDataSourceFetched = true;
        if (HdSceneIndexBaseRefPtr sceneIndex = delegate->GetRenderIndex().GetTerminalSceneIndex()) {
            primDataSource = sceneIndex->GetPrim(id).dataSource;
        }
    }
    if (primDataSource) {
        using SceneDelegateDataSource = HdTypedSampledDataSource<HdSceneDelegate*>;
        if (SceneDelegateDataSource::Handle sceneDelegateDs =
                SceneDelegateDataSource::Cast(primDataSource->Get(HdSceneIndexEmulationTokens->sceneDelegate))) {
            // With Hydra 1, the prim is emulated from the usd imaging delegate. Its indices data source
            // calls GetIndexedPrimvar again, reading the whole value only to return empty indices, so we
            // ask the usd imaging delegate directly.
            rawDelegate = sceneDelegateDs->GetTypedValue(0.0f);
        } else {
            // With Hydra 2, the indices data source holds the authored uint array. Without an indices
            // data source, the primvar isn't indexed.
            HdContainerDataSourceHandle primvar =
                HdPrimvarsSchema::GetFromParent(primDataSource).GetPrimvar(name).GetContainer();
            if (!primvar) {
                return false;
            }
            HdSampledDataSourceHandle ds = HdSampledDataSource::Cast(primvar->Get(HdPrimvarSchemaTokens->indices));
            if (!ds) {
                return false;
            }
            value = ds->GetValue(0.0f);
            rawDelegate = nullptr;
        }
    }
#else
    TF_UNUSED(primDataSource);
    TF_UNUSED(primDataSourceFetched);
#endif // ENABLE_SCENE_INDEX // Hydra2
    // With Hydra 1, the usd imaging delegate returns the raw indices attribute. It first looks it up as a
    // primvar, which posts coding errors for the reserved "indices" name, so we discard them.
    if (rawDelegate) {
        TfErrorMark errorMark;
        value = rawDelegate->Get(id, TfToken(TfStringPrintf("primvars:%s:indices", name.GetText())));
        errorMark.Clear();
    }
    if (!value.IsHolding<VtUIntArray>()) {
        return false;
    }
    const VtUIntArray& uintIndices = value.UncheckedGet<VtUIntArray>();
    indices.assign(uintIndices.begin(), uintIndices.end());
    return true;
}

} // namespace

void HdArnoldGetPrimvars(
    HdSceneDelegate* delegate, const SdfPath& id, HdDirtyBits dirtyBits, 
    HdArnoldPrimvarMap& primvars, const std::vector<HdInterpolation>* interpolations,
    TfTokenVector* removedPrimvars)
{
    const auto& queriedInterpolations = interpolations == nullptr ? primvarInterpolations : *interpolations;
    // The names of the primvars that still exist, to find the removed ones
    std::unordered_set<TfToken, TfToken::HashFunctor> existingPrimvars;
    HdContainerDataSourceHandle primDataSource;
    bool primDataSourceFetched = false;
    for (auto interpolation : queriedInterpolations) {
        const auto primvarDescs = delegate->GetPrimvarDescriptors(id, interpolation);
        if (removedPrimvars) {
            for (const auto& primvarDesc : primvarDescs)
                existingPrimvars.insert(primvarDesc.name);
            for (const auto& computedDesc : delegate->GetExtComputationPrimvarDescriptors(id, interpolation))
                existingPrimvars.insert(computedDesc.name);
        }
        for (const auto& primvarDesc : primvarDescs) {
            // Point positions either come from computed primvars using a different function or have a dedicated
            // dirty bit.
            if (primvarDesc.name == HdTokens->points) {
                continue;
            }
    
            VtIntArray valueIndices;
            const auto value = delegate->GetIndexedPrimvar(id, primvarDesc.name, &valueIndices);
            // The descriptor is flagged as indexed whatever the type of the authored indices, so this
            // only falls back for indexed primvars whose indices couldn't be returned as int[].
            if (primvarDesc.indexed && valueIndices.empty() && !value.IsEmpty() &&
                primvarDesc.interpolation != HdInterpolationConstant) {
                _GetUIntPrimvarIndices(
                    delegate, id, primvarDesc.name, primDataSource, primDataSourceFetched, valueIndices);
            }
            HdArnoldInsertPrimvar(
                primvars, primvarDesc.name, primvarDesc.role, primvarDesc.interpolation, value, valueIndices);
        }
    }
    if (removedPrimvars == nullptr)
        return;
    for (auto it = primvars.begin(); it != primvars.end();) {
        const bool queried = std::find(queriedInterpolations.begin(), queriedInterpolations.end(),
                                 it->second.interpolation) != queriedInterpolations.end();
        // The points are set by the shapes through their own dirty bit
        if (!queried || it->first == HdTokens->points || existingPrimvars.count(it->first) != 0) {
            ++it;
            continue;
        }
        removedPrimvars->push_back(it->first);
        it = primvars.erase(it);
    }
}

void HdArnoldRemovePrimvars(
    AtNode* node, const TfTokenVector& removedPrimvars, const HdArnoldBuiltinPrimvars& builtinPrimvars)
{
    if (node == nullptr)
        return;
    const AtNodeEntry* nodeEntry = AiNodeGetNodeEntry(node);
    for (const auto& name : removedPrimvars) {
        // The delegate sets these parameters itself: the motion range from the shutter (see
        // ConvertPrimvarToBuiltinParameter), the matrix from the transform, and the node name
        if (name == _tokens->arnoldMotionStart || name == _tokens->arnoldMotionEnd || name == _tokens->arnoldMatrix ||
            name == _tokens->arnoldName)
            continue;
        // The builtin parameters that the shape sets from this primvar
        for (const auto& builtinPrimvar : builtinPrimvars) {
            if (builtinPrimvar.first == name)
                AiNodeResetParameter(node, builtinPrimvar.second);
        }
        // primvars:arnold:xyz set the builtin parameter xyz (see ConvertPrimvarToBuiltinParameter)
        if (_TokenStartsWithToken(name, str::t_arnold_prefix)) {
            const AtString paramName(name.GetText() + str::t_arnold_prefix.size());
            if (AiNodeEntryLookUpParameter(nodeEntry, paramName) != nullptr) {
                AiNodeResetParameter(node, paramName);
                continue;
            }
        }
        // Otherwise, they were declared as user data, with indices for the indexed ones. Resetting a user
        // parameter removes it.
        const AtString userParamName(name.GetText());
        if (AiNodeLookUpUserParameter(node, userParamName) != nullptr)
            AiNodeResetParameter(node, userParamName);
        const AtString indicesName(TfStringPrintf("%sidxs", name.GetText()).c_str());
        if (AiNodeLookUpUserParameter(node, indicesName) != nullptr)
            AiNodeResetParameter(node, indicesName);
    }
}

void HdArnoldSetGaussianSplatColorSpace(
    AtNode* node, HdSceneDelegate* delegate, const SdfPath& id, const HdArnoldPrimvarMap& primvars)
{
    // The arnold primvar is set as any primvars:arnold:xyz and takes precedence over the USD color space
    if (primvars.count(str::t_arnold_gs_input_color_space) != 0)
        return;
    TfToken colorSpace;
#ifdef ENABLE_SCENE_INDEX
    // The color space of the primvar holding the splat colors, the coefficients when they're authored. The
    // usdImagingArnold plugin sets it on the coefficients, which UsdImaging leaves without a color space as they
    // have no color role.
    static const TfToken shCoeffs("radiance:sphericalHarmonicsCoefficients");
    const TfToken& colorPrimvar = primvars.count(shCoeffs) != 0 ? shCoeffs : HdTokens->displayColor;
    if (HdSceneIndexBaseRefPtr sceneIndex = delegate->GetRenderIndex().GetTerminalSceneIndex()) {
        const HdSceneIndexPrim prim = sceneIndex->GetPrim(id);
        if (HdTokenDataSourceHandle colorSpaceDs = HdTokenDataSource::Cast(HdContainerDataSource::Get(
                prim.dataSource, HdPrimvarsSchema::GetDefaultLocator().Append(colorPrimvar).Append(str::t_colorSpace))))
            colorSpace = colorSpaceDs->GetTypedValue(0.0f);
    }
#else
    TF_UNUSED(delegate);
    TF_UNUSED(id);
#endif
    ArnoldUsdSetGaussianSplatColorSpace(node, colorSpace);
}

AtArray* HdArnoldGetShidxs(const HdGeomSubsets& subsets, int numFaces, HdArnoldSubsets& arnoldSubsets)
{
    HdArnoldSubsets{}.swap(arnoldSubsets);
    const auto numSubsets = subsets.size();
    // Arnold stores shader indices in 1 byte unsigned integer, so we can only represent 255 subsets.
    if (numSubsets == 0 || numSubsets > 255) {
        return AiArray(0, 1, AI_TYPE_BYTE);
    }

    arnoldSubsets.reserve(numSubsets);
    auto* shidxsArray = AiArrayAllocate(numFaces, 1, AI_TYPE_BYTE);
    if (numFaces > 0) {
        auto* shidxs = static_cast<uint8_t*>(AiArrayMap(shidxsArray));
        uint8_t subsetId = 0;
        std::fill(shidxs, shidxs + numFaces, static_cast<uint8_t>(numSubsets));
        for (const auto& subset : subsets) {
            arnoldSubsets.push_back(subset.materialId);
            for (auto id : subset.indices) {
                if (Ai_likely(id >= 0 && id < numFaces)) {
                    shidxs[id] = subsetId;
                }
            }
            subsetId += 1;
        }
        AiArrayUnmap(shidxsArray);
    }
    return shidxsArray;
}

size_t ExtrapolatePositions(
    AtNode* node, const AtString& paramName, HdArnoldSampledType<VtVec3fArray>& xf, const HdArnoldRenderParam* param,
    int deformKeys, const HdArnoldPrimvarMap* primvars)
{
    // If velocity or acceleration primvars are present, we want to use them to extrapolate 
    // the positions for motion blur, instead of relying on positions at different time samples. 
    // This allow to support varying topologies with motion blur
    if (primvars == nullptr || Ai_unlikely(param == nullptr) || param->InstananeousShutter()) {
        return 0;
    }

    // Check if primvars or positions exists. These arrays are COW.
    VtVec3fArray emptyVelocities;
    VtVec3fArray emptyAccelerations;
    auto primvarIt = primvars->find(HdTokens->velocities);
    const VtVec3fArray& velocities = (primvarIt != primvars->end() && primvarIt->second.value.IsHolding<VtVec3fArray>())
                                         ? primvarIt->second.value.UncheckedGet<VtVec3fArray>()
                                         : emptyVelocities;

    primvarIt = primvars->find(HdTokens->accelerations);
    const VtVec3fArray& accelerations =
        (primvarIt != primvars->end() && primvarIt->second.value.IsHolding<VtVec3fArray>())
            ? primvarIt->second.value.UncheckedGet<VtVec3fArray>()
            : emptyAccelerations;

    // The positions in xf contain several several time samples, but the amount of vertices 
    // can change in each sample. We want to consider the positions at the proper time, so 
    // that we can apply the velocities/accelerations
    // First, let's check if one of the times is 0 (current frame)
    int timeIndex = -1;
    for (size_t i = 0; i < xf.times.size(); ++i) {
        if (xf.times[i] == 0) {
            timeIndex = i;
            break;
        }
    }
    // If no proper time was found, let's pick the first sample that has the same
    // size as the velocities
    size_t velocitiesSize = velocities.size();
    if (timeIndex < 0) {
        for (size_t i = 0; i < xf.values.size(); ++i) {
            if (velocitiesSize > 0 && xf.values[i].size() == velocitiesSize) {
                timeIndex = i;
                break;
            }
        }    
    }
    // If we still couldn't find a proper time, let's pick the first sample that has the same
    // size as the accelerations    
    size_t accelerationsSize = accelerations.size();
    if (timeIndex < 0) {
        for (size_t i = 0; i < xf.values.size(); ++i) {
            if (accelerationsSize > 0 && xf.values[i].size() == accelerationsSize) {
                timeIndex = i;
                break;
            }
        }    
    }

    if (timeIndex < 0) 
        return 0; // We couldn't find a proper time sample to read positions
    
    const auto& positions = xf.values[timeIndex];
    const auto numPositions = positions.size();
    const auto hasVelocity = !velocities.empty() && numPositions == velocities.size();
    const auto hasAcceleration = !accelerations.empty() && numPositions == accelerations.size();
    
    if (!hasVelocity && !hasAcceleration) {
        // No velocity or acceleration, or incorrect sizes for both.
        return 0;
    }
    const auto& t0 = xf.times[timeIndex];
    auto shutter = param->GetShutterRange();
    const auto numKeys = hasAcceleration ? deformKeys : std::min(2, deformKeys);
    TfSmallVector<float, HD_ARNOLD_DEFAULT_PRIMVAR_SAMPLES> times;
    times.resize(numKeys);
    if (numKeys == 1) {
        times[0]  = 0.0;
    } else {
        times[0] = shutter[0];
        for (auto i = decltype(numKeys){1}; i < numKeys - 1; i += 1) {
            times[i] = AiLerp(static_cast<float>(i) / static_cast<float>(numKeys - 1), shutter[0], shutter[1]);
        }
        times[numKeys - 1] = shutter[1];
    }
    const auto fps = 1.0f / param->GetFPS();
    const auto fps2 = fps * fps;
    auto* array = AiArrayAllocate(numPositions, numKeys, AI_TYPE_VECTOR);
    if (numPositions > 0 && numKeys > 0) {
        auto* data = reinterpret_cast<GfVec3f*>(AiArrayMap(array));
        for (auto pid = decltype(numPositions){0}; pid < numPositions; pid += 1) {
            const auto p = positions[pid];
            const auto v = hasVelocity ? velocities[pid] * fps : GfVec3f{0.0f};
            const auto a = hasAcceleration ? accelerations[pid] * fps2 : GfVec3f{0.0f};
            for (auto tid = decltype(numKeys){0}; tid < numKeys; tid += 1) {
                const auto t = t0 + times[tid];
                data[pid + tid * numPositions] = p + (v + a * t * 0.5f) * t;
            }
        }
        AiArrayUnmap(array);
    }
    AiNodeSetArray(node, paramName, array);
    return numKeys;
}

#ifdef ZERO_DEPTH_BACKGROUND
float HdArnoldGetBackgroundDepthZ(AtUniverse* universe)
{
    const AtNode* options = AiUniverseGetOptions(universe);
    const AtNode* camera = static_cast<const AtNode*>(AiNodeGetPtr(options, str::camera));
    const float farClip = camera != nullptr ? AiNodeGetFlt(camera, str::far_clip) : AI_INFINITE;
    return farClip * (1.0f - 1e-5f);
}
#endif

PXR_NAMESPACE_CLOSE_SCOPE
