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
#include "instancer.h"
#include "shape_utils.h"
#include <pxr/base/trace/trace.h>
#include <pxr/base/gf/quaternion.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <constant_strings.h>
#include <algorithm>
#include <map>
PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (angularVelocities)
    (instanceTransform)
    (rotate)
    (scale)
    (translate)
    ((instanceTransforms,   "hydra:instanceTransforms"))
    ((instanceRotations,    "hydra:instanceRotations"))
    ((instanceScales,       "hydra:instanceScales"))
    ((instanceTranslations, "hydra:instanceTranslations"))
    ((matte, "arnold:matte"))
    ((visibility, "arnold:visibility"))
    ((visibilityPrefix, "arnold:visibility:"))
    ((visibilityShadow, "arnold:visibility:shadow"))
    ((visibilityDiffuseTransmit, "arnold:visibility:diffuse_transmit"))
    ((visibilitySpecularTransmit, "arnold:visibility:specular_transmit"))
    ((visibilityDiffuseReflect, "arnold:visibility:diffuse_reflect"))
    ((visibilitySpecularReflect, "arnold:visibility:specular_reflect"))
    ((visibilityVolume, "arnold:visibility:volume"))
    ((visibilitySubsurface, "arnold:visibility:subsurface"))
);

#if PXR_VERSION >= 2311
// see https://github.com/PixarAnimationStudios/OpenUSD/commit/7469ddd8bddd6a82ee5b3e7f8d6d92f9f06b2c51
inline const TfToken & GetInstanceTransformsToken() {return _tokens->instanceTransforms;}
inline const TfToken & GetRotateToken() {return _tokens->instanceRotations;}
inline const TfToken & GetScaleToken() {return _tokens->instanceScales;}
inline const TfToken & GetTranslateToken() {return _tokens->instanceTranslations;}
#else
inline const TfToken & GetInstanceTransformsToken() {return _tokens->instanceTransform;}
inline const TfToken & GetRotateToken() {return _tokens->rotate;}
inline const TfToken & GetScaleToken() {return _tokens->scale;}
inline const TfToken & GetTranslateToken() {return _tokens->translate;}
#endif
// clang-format on

namespace {

template <typename T1, typename T2>
void _AccumulateSampleTimes(const HdArnoldSampledType<T1>& in, HdArnoldSampledType<T2>& out)
{
    if (in.count > out.count) {
        out.Resize(in.count);
        out.times = in.times;
    }
}

} // namespace

HdArnoldInstancer::HdArnoldInstancer(
    HdArnoldRenderDelegate* renderDelegate, HdSceneDelegate* sceneDelegate, const SdfPath& id)
    : HdInstancer(sceneDelegate, id), _delegate(renderDelegate)
{
}

void HdArnoldInstancer::Sync(HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits)
{
    AiProfileBlock("hydra_proc:HdArnoldInstancer:Sync"); 
    TRACE_FUNCTION();
    if (!_delegate->CanUpdateScene())
        return;
 
    _UpdateInstancer(sceneDelegate, dirtyBits);

    if (HdChangeTracker::IsAnyPrimvarDirty(*dirtyBits, GetId())) {
        HdArnoldRenderParam *param = reinterpret_cast<HdArnoldRenderParam*>(renderParam);
        _SyncPrimvars(*dirtyBits, param);
    }
}

// Sample a primvar, check that the keys have the correct number of instances otherwise get only the sample at the keyframe
// We have to do this because hydra SamplePrimvar
template <typename VectorT>

static void SamplePrimvarChecked(
    HdSceneDelegate* delegate, const SdfPath& id, const TfToken& key, const GfVec2f& shutterRange, VectorT& out)
{
    HdArnoldSampledPrimvarType sample;
    SamplePrimvar(delegate, id, key, shutterRange, &sample);
    HdArnoldEnsureSamplesCount(shutterRange, sample);
    if (sample.count >= 1) {
        // We expect SamplePrimvar to return the same number of elements in sampled arrays.
        // However this number might be different than the number of element at the frame.
        const VtValue& firstSample = sample.values[0];
        if (firstSample.IsArrayValued()) {
            VtValue valueAtFrame = delegate->Get(id, key); // value at time 0
            if (firstSample.GetArraySize() != valueAtFrame.GetArraySize()) {
                for (size_t i=0; i < sample.count; ++i) {
                    sample.values[i] = valueAtFrame;
                }
            }
        }
    }

    HdArnoldUnboxResample(sample, shutterRange, out);
}

void HdArnoldInstancer::_SyncPrimvars(HdDirtyBits dirtyBits, HdArnoldRenderParam* renderParam)
{
    auto& changeTracker = GetDelegate()->GetRenderIndex().GetChangeTracker();
    const auto& id = GetId();

    if (!HdChangeTracker::IsAnyPrimvarDirty(dirtyBits, id)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    dirtyBits = changeTracker.GetInstancerDirtyBits(id);

    // We want to read the deformkeys first as it is used to determine the number of sample
    VtValue deformKeysVal = GetDelegate()->Get(id, str::t_deformKeys);
    if (deformKeysVal != VtValue() && deformKeysVal.IsHolding<int>()) {
        _deformKeys = deformKeysVal.Get<int>();
        _deformKeys = _deformKeys > 0 ? _deformKeys : 0; 
    } else {
        _deformKeys = -1; // -1 means there is no value set
    }

    if (HdChangeTracker::IsAnyPrimvarDirty(dirtyBits, id)) {
        const auto primvarDescs = GetDelegate()->GetPrimvarDescriptors(id, HdInterpolationInstance);
        // The descriptors only list the primvars that exist: the ones that were removed must not keep their
        // previous values (the arnold instancers are rebuilt from these values).
        TfToken::HashSet primvarNames;
        for (const auto& primvar : primvarDescs) {
            primvarNames.insert(primvar.name);
        }
        auto hasPrimvar = [&](const TfToken& name) { return primvarNames.count(name) > 0; };
        if (!hasPrimvar(GetInstanceTransformsToken())) {
            _transforms.Resize(0);
        }
        if (!hasPrimvar(GetRotateToken())) {
            _rotates.Resize(0);
        }
        if (!hasPrimvar(GetScaleToken())) {
            _scales.Resize(0);
        }
        if (!hasPrimvar(GetTranslateToken())) {
            _translates.Resize(0);
        }
        for (auto it = _primvars.begin(); it != _primvars.end();) {
            if (hasPrimvar(it->first)) {
                ++it;
            } else {
                it = _primvars.erase(it);
            }
        }
        for (const auto& primvar : primvarDescs) {
            if (!HdChangeTracker::IsPrimvarDirty(dirtyBits, id, primvar.name)) {
                continue;
            }
            if (primvar.name == GetInstanceTransformsToken()) {
                SamplePrimvarChecked(GetDelegate(), id, primvar.name, renderParam->GetShutterRange(), _transforms);
            } else if (primvar.name == GetRotateToken()) {
                SamplePrimvarChecked(GetDelegate(), id, primvar.name, renderParam->GetShutterRange(), _rotates);
            } else if (primvar.name == GetScaleToken()) {
                SamplePrimvarChecked(GetDelegate(), id, primvar.name, renderParam->GetShutterRange(), _scales);
            } else if (primvar.name == GetTranslateToken()) {
                SamplePrimvarChecked(GetDelegate(), id, primvar.name, renderParam->GetShutterRange(), _translates);
            } else {
                VtValue value = GetDelegate()->Get(id, primvar.name);
                // A primvar without value (e.g. blocked) is removed as well.
                if (value.IsEmpty()) {
                    _primvars.erase(primvar.name);
                } else {
                    HdArnoldInsertPrimvar(_primvars, primvar.name, primvar.role, primvar.interpolation, value, {});
                }
            }
        }
    }

    // NOTE: it shouldn't be necessary to mark the instancer clean as it is done later on by hydra
    changeTracker.MarkInstancerClean(id);
}

void HdArnoldInstancer::ResampleInstancePrimvars()
{
    // Ensure the parent instancers also update their primvars
    const auto parentId = GetParentId();
    if (!parentId.IsEmpty()) {
        auto* parentInstancer = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
        if (parentInstancer)
            parentInstancer->ResampleInstancePrimvars();
    }

    const auto& id = GetId();
    std::lock_guard<std::mutex> lock(_mutex);
    // Recompute the sampled primvars only if they were previously sampled
    if (_transforms.count) {
        SamplePrimvarChecked(GetDelegate(), id, GetInstanceTransformsToken(), _samplingInterval, _transforms);
    }
    if (_rotates.count) {
        SamplePrimvarChecked(GetDelegate(), id, GetRotateToken(), _samplingInterval, _rotates);
    }
    if (_scales.count) {
        SamplePrimvarChecked(GetDelegate(), id, GetScaleToken(), _samplingInterval, _scales);
    }
    if (_translates.count) {
        SamplePrimvarChecked(GetDelegate(), id, GetTranslateToken(), _samplingInterval, _translates);
    }
}


// Should that be SyncPrototypeTransforms
// This method use the instance_matrix feature to create instances
bool HdArnoldInstancer::ComputeShapeInstancesTransforms(
    HdArnoldRenderDelegate* renderDelegate, const SdfPath& prototypeId, AtNode* prototypeNode,
    std::vector<TfToken>& instancePrimvars)
{
    instancePrimvars.clear();
    const SdfPath& instancerId = GetId();
    if (!prototypeNode)
        return false;
    // An invisible instancer produces no instances; returning false makes the caller
    // (HdArnoldShape::_SyncInstances) hide the prototype source mesh. See instancer.h::_IsInstancerVisible.
    if (!_IsInstancerVisible())
        return false;
    HdArnoldRenderParam * renderParam = reinterpret_cast<HdArnoldRenderParam*>(renderDelegate->GetRenderParam());

    // If the sampling interval has changed we need to resample the translate, orientations and scales
    if (UpdateSamplingInterval(renderParam->GetShutterRange()))
        ResampleInstancePrimvars();
    
    HdArnoldSampledPrimvarType sampleArray;
    int instanceCount = ComputeSampleMatrixArrayRecursive(renderDelegate, sampleArray, prototypeId);
    if (instanceCount == 0 || sampleArray.count == 0)
        return false;

    AtArray* matrices = _arrayHandler.CreateAtArrayFromTimeSamples<VtArray<GfMatrix4f>>(sampleArray);

    HdArnoldRenderParam* param = reinterpret_cast<HdArnoldRenderParam*>(renderDelegate->GetRenderParam());
    param->Interrupt();

    // Declare instance_matrix as a user param
    if (!AiNodeLookUpUserParameter(prototypeNode, str::instance_matrix)) {
        AiNodeDeclare(prototypeNode, str::instance_matrix, "constant ARRAY MATRIX");
    }
    AiNodeSetArray(prototypeNode, str::instance_matrix, matrices);
    AiNodeSetFlt(prototypeNode, str::motion_start, sampleArray.times[0]);
    AiNodeSetFlt(prototypeNode, str::motion_end, sampleArray.times[sampleArray.count - 1]);

    // Build chain from leaf (this) to parent instancer
    struct InstancerChain {
        HdArnoldInstancer* instancer = nullptr;
        VtIntArray instanceIndices;
        int childInstanceMult = 1;
    };
    std::vector<InstancerChain> instancers;
    SdfPath childId = prototypeId;
    HdArnoldInstancer* current = this;
    // For each instancer, we want to know how many child instances there are, 
    // as it requires to duplicate a value for each of them.
    int childInstanceMult = 1;
    // Store all the instancers in a list, to be able
    while (current) {
        const SdfPath &currentId = current->GetId();
        const VtIntArray instanceIndices = GetDelegate()->GetInstanceIndices(currentId, childId);
        if (instanceIndices.empty())
            break;
        instancers.push_back(InstancerChain{current, instanceIndices, childInstanceMult});
        const auto parentId = current->GetParentId();
        if (parentId.IsEmpty())
            break;
        auto* parentInstancer = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
        if (!parentInstancer)
            break;
        childId = currentId;
        current = parentInstancer;
        childInstanceMult *= instanceIndices.size();        
    }

    // Add primvars from root to leaf so child overwrites parent for same name. Each level uses
    // expanded indices so that the primvar index corresponds to the instance index in the full, 
    // flattened list
    // Store a multiplier for parent instances as the primvars need to be duplicated
    int parentInstancesMult = 1;
    VtIntArray expandedIndices;
    for (size_t i = instancers.size(); i > 0; --i) {
        const InstancerChain& entry = instancers[i - 1];
        if (parentInstancesMult <= 1 && entry.childInstanceMult <= 1) {
            // Simpler use case, just a single instancer
            expandedIndices = entry.instanceIndices;
        } else {
            expandedIndices.clear();
            expandedIndices.reserve(instanceCount);
            // Duplicate the primvar index for each parent instancer and each child instancer
            for (int p = 0; p < parentInstancesMult; ++p) {
                for (const auto &idx : entry.instanceIndices) {
                    for (int c = 0; c < entry.childInstanceMult; ++c)
                        expandedIndices.push_back(idx);
                }
            }
        }
        // Ask this instancer to add its primvars to the prototype node as an "instance" user data
        entry.instancer->AddInstancePrimvarsWithIndices(renderDelegate, prototypeNode, expandedIndices, instancePrimvars);
        parentInstancesMult *= entry.instanceIndices.size();
    }
    return true;
}

std::vector<VtArray<TfToken>> HdArnoldInstancer::ComputeInstanceCategories(const SdfPath& prototypeId)
{
    std::vector<VtArray<TfToken>> result;
    std::vector<TfToken> parentCategories;
    bool hasCategories = false;
    SdfPath childId = prototypeId;
    HdArnoldInstancer* current = this;
    while (current) {
        const SdfPath& currentId = current->GetId();
        const VtIntArray instanceIndices = GetDelegate()->GetInstanceIndices(currentId, childId);
        if (instanceIndices.empty())
            break;
        if (current == this)
            result.resize(instanceIndices.size());
        // Indexed by instance slot, not by the instances of childId.
        const std::vector<VtArray<TfToken>> instanceCategories = GetDelegate()->GetInstanceCategories(currentId);
        if (!instanceCategories.empty()) {
            bool sameCategories = true;
            const VtArray<TfToken>* firstCategories = nullptr;
            for (size_t i = 0; i < instanceIndices.size(); ++i) {
                const int index = instanceIndices[i];
                if (index < 0 || static_cast<size_t>(index) >= instanceCategories.size())
                    continue;
                const VtArray<TfToken>& categories = instanceCategories[index];
                hasCategories |= !categories.empty();
                if (current == this) {
                    result[i] = categories;
                } else {
                    parentCategories.insert(parentCategories.end(), categories.begin(), categories.end());
                    if (firstCategories == nullptr)
                        firstCategories = &categories;
                    else if (sameCategories && categories != *firstCategories)
                        sameCategories = false;
                }
            }
            if (!sameCategories) {
                AiMsgWarning(
                    "%s: per-instance light linking is not supported on nested instancers, the light-link "
                    "categories of all the instances of %s are combined",
                    prototypeId.GetText(), currentId.GetText());
            }
        }
        const SdfPath& parentId = current->GetParentId();
        if (parentId.IsEmpty())
            break;
        childId = currentId;
        current = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
    }
    if (!hasCategories)
        return {};

    // The parent categories apply to all the instances, only keep them once.
    std::sort(parentCategories.begin(), parentCategories.end());
    parentCategories.erase(std::unique(parentCategories.begin(), parentCategories.end()), parentCategories.end());

    // Sort the categories so that instances with the same categories compare equal. Instances usually
    // share a few sets of categories: each set is only sorted once, and the instances share its array.
    std::map<std::vector<TfToken>, VtArray<TfToken>> sortedCategories;
    for (auto& categories : result) {
        auto inserted = sortedCategories.emplace(
            std::vector<TfToken>(categories.cbegin(), categories.cend()), VtArray<TfToken>());
        if (inserted.second) {
            std::vector<TfToken> sorted = inserted.first->first;
            sorted.insert(sorted.end(), parentCategories.begin(), parentCategories.end());
            std::sort(sorted.begin(), sorted.end());
            sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
            inserted.first->second.assign(sorted.begin(), sorted.end());
        }
        categories = inserted.first->second;
    }
    // Comparing arrays sharing the same data is cheap.
    if (std::all_of(result.begin(), result.end(), [&](const VtArray<TfToken>& c) { return c == result.front(); }))
        result.resize(1);
    return result;
}

void HdArnoldInstancer::ComputePrototypeParameterPrimvars(
    const SdfPath& prototypeId, const AtNodeEntry* prototypeEntry, HdArnoldPrimvarMap& primvars)
{
    primvars.clear();
    if (prototypeEntry == nullptr)
        return;
    const AtNodeEntry* ginstanceEntry = AiNodeEntryLookUp(str::ginstance);
    SdfPath childId = prototypeId;
    HdArnoldInstancer* current = this;
    while (current) {
        const SdfPath& currentId = current->GetId();
        const VtIntArray instanceIndices = GetDelegate()->GetInstanceIndices(currentId, childId);
        if (instanceIndices.empty())
            break;
        {
            std::lock_guard<std::mutex> lock(current->_mutex);
            for (const auto& primvar : current->_primvars) {
                // Visited from the leaf instancer to the root, the child instancers take precedence
                if (primvars.count(primvar.first) != 0)
                    continue;
                const std::string& name = primvar.first.GetString();
                if (!TfStringStartsWith(name, str::t_arnold_prefix.GetString()))
                    continue;
                const AtString paramName(name.c_str() + str::t_arnold_prefix.size());
                // The parameters of the ginstance are set per instance on the instancers (see SetPrimvars)
                if (AiNodeEntryLookUpParameter(prototypeEntry, paramName) == nullptr ||
                    AiNodeEntryLookUpParameter(ginstanceEntry, paramName) != nullptr)
                    continue;
                const auto& desc = primvar.second;
                // The value of each instance, as a single element array
                VtValue value;
                bool sameValue = true;
                for (const int index : instanceIndices) {
                    VtValue instanceValue;
                    if (!FlattenIndexedValue(desc.value, VtIntArray{index}, instanceValue))
                        instanceValue = desc.value;
                    if (value.IsEmpty()) {
                        value = instanceValue;
                    } else if (instanceValue != value) {
                        sameValue = false;
                        break;
                    }
                }
                if (!sameValue) {
                    AiMsgWarning(
                        "%s: the instances of %s have different values of primvars:%s, which can't be set per "
                        "instance, it is ignored",
                        prototypeId.GetText(), currentId.GetText(), name.c_str());
                    // Don't let a parent instancer set it instead
                    primvars.emplace(primvar.first, HdArnoldPrimvar(VtValue(), {}, desc.role, HdInterpolationConstant));
                    continue;
                }
                HdArnoldInsertPrimvar(primvars, primvar.first, desc.role, HdInterpolationConstant, value, {});
            }
        }
        const SdfPath& parentId = current->GetParentId();
        if (parentId.IsEmpty())
            break;
        childId = currentId;
        current = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
    }
    // Drop the primvars without a value shared by all the instances
    for (auto it = primvars.begin(); it != primvars.end();) {
        if (it->second.value.IsEmpty())
            it = primvars.erase(it);
        else
            ++it;
    }
}

void HdArnoldInstancer::ApplyInstancerVisibilityToArnoldNode(AtNode *node)
{
    const SdfPath& instancerId = GetId();

    // Hydra visibility=invisible on the instancer prim does not author any arnold:visibility
    // primvar, so it is handled explicitly here. This also covers nested chains where a node was
    // populated before the hide. See instancer.h::_IsInstancerVisible.
    if (!_IsInstancerVisible()) {
        AiNodeSetByte(node, str::visibility, 0);
        return;
    }

    VtValue matteVal = GetDelegate()->Get(instancerId, _tokens->matte);
    if (!matteVal.IsEmpty())
        AiNodeSetBool(node, str::matte, VtValueGetBool(matteVal));

    VtValue visVal = GetDelegate()->Get(instancerId, _tokens->visibility);
    if (!visVal.IsEmpty()) {
        AiNodeSetByte(node, str::visibility, static_cast<uint8_t>(VtValueGetInt(visVal)));
    } else {
        bool assignVisibility = false;
        HdArnoldRayFlags rayFlags{AI_RAY_ALL};
        auto applyRayFlags = [&](const TfToken& attr) {
            visVal = GetDelegate()->Get(instancerId, attr);
            if (!visVal.IsEmpty()) {
                assignVisibility = true;
                const char* rayName = attr.GetText() + _tokens->visibilityPrefix.size();
                rayFlags.SetRayFlag(rayName, visVal);
            }
        };
        applyRayFlags(str::t_visibilityCamera);
        applyRayFlags(_tokens->visibilityShadow);
        applyRayFlags(_tokens->visibilityDiffuseTransmit);
        applyRayFlags(_tokens->visibilitySpecularTransmit);
        applyRayFlags(_tokens->visibilityDiffuseReflect);
        applyRayFlags(_tokens->visibilitySpecularReflect);
        applyRayFlags(_tokens->visibilityVolume);
        applyRayFlags(_tokens->visibilitySubsurface);
        if (assignVisibility)
            AiNodeSetByte(node, str::visibility, rayFlags.Compose());
    }
}

void HdArnoldInstancer::AddInstancePrimvarsWithIndices(HdArnoldRenderDelegate* renderDelegate, AtNode* prototypeNode,
    const VtIntArray& expandedIndices, std::vector<TfToken>& instancePrimvars)
{
    if (!prototypeNode || expandedIndices.empty())
        return;
    std::lock_guard<std::mutex> lock(_mutex);
    for (auto& primvar : _primvars) {
        auto& desc = primvar.second;
        const char* paramName = primvar.first.GetText();

        VtValue instanceValue;
        if (!FlattenIndexedValue(desc.value, expandedIndices, instanceValue))
            instanceValue = desc.value;

        if (DeclareAndAssignParameter(prototypeNode, TfToken{paramName},
                str::t_instance, instanceValue, renderDelegate->GetAPIAdapter(),
                desc.role == HdPrimvarRoleTokens->color) > 0)
            instancePrimvars.push_back(primvar.first);
    }
}


// private
void HdArnoldInstancer::ComputeSampleMatrixArray(HdArnoldRenderDelegate* renderDelegate, const VtIntArray &instanceIndices, HdArnoldSampledMatrixArrayType &sampleArray) {
    const SdfPath& instancerId = GetId();
    HdArnoldSampledType<GfMatrix4d> instancerTransforms;
    SampleInstancerTransform(GetDelegate(), instancerId, _samplingInterval, &instancerTransforms);
    HdArnoldEnsureSamplesCount(_samplingInterval, instancerTransforms);

    // Similarly to the HdPrman render delegate, we take a look at the sampled values, and take the one with the
    // most samples and use its time range.
    // TODO(pal): Improve this further by using the widest time range and calculate sample count based on that.
    _AccumulateSampleTimes(instancerTransforms, sampleArray);
    {
        // Another mesh can be resampling the instances primvars, we need to lock 
        std::lock_guard<std::mutex> lock(_mutex);
        _AccumulateSampleTimes(_transforms, sampleArray);
        _AccumulateSampleTimes(_translates, sampleArray);
        _AccumulateSampleTimes(_rotates, sampleArray);
        _AccumulateSampleTimes(_scales, sampleArray);
    }


    // By default _deformKeys will take over sample counts
    if (sampleArray.count <= 2 && _deformKeys < 2 && _deformKeys > -1 ) {
        sampleArray.Resize(1);
        sampleArray.times[0] = 0.0;
    } else if (_deformKeys > 1 /*&& _deformKeys > sampleArray.times.size()*/) {
        // If none of the _AccumulateSampleTimes calls above pushed any sample times into
        // sampleArray, min/max_element would return end() and we'd UB on dereference.
        // Fall back to a single key at t=0 in that case.
        if (sampleArray.times.empty()) {
            sampleArray.Resize(1);
            sampleArray.times[0] = 0.0;
        } else {
            const float minTime = *std::min_element(sampleArray.times.begin(), sampleArray.times.end());
            const float maxTime = *std::max_element(sampleArray.times.begin(), sampleArray.times.end());
            sampleArray.Resize(_deformKeys);
            for(int i = 0; i < _deformKeys; ++i) {
                sampleArray.times[i] = minTime + i * (maxTime - minTime) / (_deformKeys - 1);
            }
        }
    }
    const auto numSamples = sampleArray.count;
    if (numSamples == 0) {
        return;
    }

    const float fps = 1.0f / (reinterpret_cast<HdArnoldRenderParam*>(renderDelegate->GetRenderParam())->GetFPS());
    const float fps2 = fps * fps;
    VtValue velValue = GetDelegate()->Get(instancerId, HdTokens->velocities);
    VtVec3fArray emptyVelocities;
    const VtVec3fArray& velocities =
        velValue.IsHolding<VtVec3fArray>() ? velValue.UncheckedGet<VtVec3fArray>() : emptyVelocities;

    VtValue accelValue = GetDelegate()->Get(instancerId, HdTokens->accelerations);
    VtVec3fArray emptyAccelerations;
    const VtVec3fArray& accelerations =
        accelValue.IsHolding<VtVec3fArray>() ? accelValue.UncheckedGet<VtVec3fArray>() : emptyAccelerations;

    VtValue angularVelocitiesValue = GetDelegate()->Get(instancerId, _tokens->angularVelocities);
    VtVec3fArray emptyAngularVelocities;
    const VtVec3fArray& angularVelocities =
        angularVelocitiesValue.IsHolding<VtVec3fArray>() ? angularVelocitiesValue.UncheckedGet<VtVec3fArray>() : emptyAngularVelocities;

    const bool hasVelocities = !velocities.empty();
    const bool hasAccelerations = !accelerations.empty();
    const bool hasAngularVelocities = !angularVelocities.empty();
    const bool velBlur = hasAccelerations || hasVelocities || hasAngularVelocities;
    const size_t numInstances = instanceIndices.size();

    // TODO(pal): This resamples the values for all the instance indices, not only the ones belonging to the processed prototype.
    for (auto sample = decltype(numSamples){0}; sample < numSamples; sample += 1) {
        const float t = sampleArray.times[sample];
        const float t2 = t * t;

        sampleArray.values[sample].resize(numInstances);

        GfMatrix4d instancerTransform(1.0);
        if (instancerTransforms.count > 0) {
            instancerTransform = instancerTransforms.Resample(t);
        }
        const VtMatrix4dArray transforms = _transforms.count > 0 ? _transforms.Resample(t) : VtMatrix4dArray();
        const VtVec3fArray translates = _translates.count > 0 ? _translates.Resample(velBlur ? 0.f : t) : VtVec3fArray();
        const VtQuathArray rotates =_rotates.count > 0 ? _rotates.Resample(velBlur ? 0.f : t) : VtQuathArray();
        const VtVec3fArray scales = _scales.count > 0 ? _scales.Resample(velBlur ? 0.f : t) : VtVec3fArray();

        for (auto instance = decltype(numInstances){0}; instance < numInstances; instance += 1) {
            const auto instanceIndex = instanceIndices[instance];
            auto matrix = instancerTransform;
            if (translates.size() > static_cast<size_t>(instanceIndex)) {
                GfMatrix4d m(1.0);
                GfVec3f translate = translates[instanceIndex];
                // For velocity blur, we add the velocity and/or acceleration 
                // to the current position
                if (hasVelocities) {
                    translate += velocities[instanceIndex] * fps * t;
                }
                if (hasAccelerations) {
                    translate += accelerations[instanceIndex] * fps2 * t2 * 0.5f;
                }
                m.SetTranslate(translate);
                matrix = m * matrix;
            }
            if (rotates.size() > static_cast<size_t>(instanceIndex)) {
                GfMatrix4d m(1.0);
                m.SetRotate(rotates[instanceIndex]);
                matrix = m * matrix;
                if (hasAngularVelocities) {
                    GfVec3f angularVelocity = angularVelocities[instanceIndex];
                    GfMatrix4d rotation;
                    rotation.SetRotate(GfRotation(angularVelocity, fps * t * angularVelocity.GetLength()));
                    matrix = rotation * matrix;
                }
            }
            if (scales.size() > static_cast<size_t>(instanceIndex)) {
                GfMatrix4d m(1.0);
                m.SetScale(scales[instanceIndex]);
                matrix = m * matrix;
            }
            if (transforms.size() > static_cast<size_t>(instanceIndex)) {
                matrix = transforms[instanceIndex] * matrix;
            }
            sampleArray.values[sample][instance] = matrix;
        }
    }
}

int HdArnoldInstancer::ComputeSampleMatrixArrayRecursiveInternal(HdArnoldRenderDelegate *renderDelegate, HdArnoldSampledMatrixArrayType &sampleArray, const SdfPath& prototypeId)
{
    const auto parentId = GetParentId();
    HdArnoldSampledMatrixArrayType parentSampleArray;
    int parentInstanceCount = 0;
    if (!parentId.IsEmpty()) {
        auto* parentInstancer = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
        if (parentInstancer) {
            parentInstanceCount = parentInstancer->ComputeSampleMatrixArrayRecursiveInternal(renderDelegate, parentSampleArray, GetId());
            if (parentInstanceCount == 0)
                return 0;
        }
    }

    const SdfPath& instancerId = GetId();
    const auto instanceIndices = GetDelegate()->GetInstanceIndices(instancerId, prototypeId);
    const int instanceCount = static_cast<int>(instanceIndices.size());
    if (!instanceIndices.empty()) {
        ComputeSampleMatrixArray(renderDelegate, instanceIndices, sampleArray);
    }

    if (parentInstanceCount == 0 || parentSampleArray.count == 0) {
        // Parent had no time samples; use child result only.
        return instanceCount;
    }

    // Use the sample times that have the biggest amount of keys. The time samples
    // should be regular so we don't need to consider the union of both time steps.
    const auto & samples = sampleArray.count >= parentSampleArray.count ?
        sampleArray : parentSampleArray;
    const size_t numSamples = samples.count;
    if (numSamples == 0) {
        return 0;
    }
    const auto &sampleTimes = samples.times;
    const int totalInstanceCount = parentInstanceCount * instanceCount;
    HdArnoldSampledMatrixArrayType outArray;
    outArray.Resize(static_cast<int>(numSamples));
    outArray.count = static_cast<int>(numSamples);
    for (size_t s = 0; s < numSamples; ++s) {
        const float t = sampleTimes[s];
        outArray.times[s] = t;
        const VtMatrix4dArray parentMats = parentSampleArray.Resample(t);
        const VtMatrix4dArray childMats = sampleArray.Resample(t);
        outArray.values[s].reserve(totalInstanceCount);
        for (int i = 0; i < parentInstanceCount; ++i) {
            const GfMatrix4d& parentMatrix = parentMats[i];
            for (int j = 0; j < instanceCount; ++j) {
                outArray.values[s].push_back(childMats[j] * parentMatrix);
            }
        }
    }
    sampleArray = std::move(outArray);
    return totalInstanceCount;
}

int HdArnoldInstancer::ComputeSampleMatrixArrayRecursive(HdArnoldRenderDelegate *renderDelegate, HdArnoldSampledPrimvarType &sampleArray, const SdfPath& prototypeId)
{
    // Compute combined matrices in double precision (needed for accurate matrix multiplication
    // across nesting levels), then convert to GfMatrix4f for the output. GfMatrix4f has the same
    // memory layout as AtMatrix so the resulting VtArray can be shared directly with Arnold.
    HdArnoldSampledMatrixArrayType doubleSamples;
    const int instanceCount = ComputeSampleMatrixArrayRecursiveInternal(renderDelegate, doubleSamples, prototypeId);
    if (instanceCount == 0)
        return 0;

    sampleArray.Resize(doubleSamples.count);
    sampleArray.count = doubleSamples.count;
    for (size_t n = 0; n < doubleSamples.count; ++n) {
        sampleArray.times[n] = doubleSamples.times[n];
        const auto& src = doubleSamples.values[n];
        VtArray<GfMatrix4f> dst(src.size());
        for (size_t i = 0; i < src.size(); ++i) {
            dst[i] = GfMatrix4f(src[i]);
        }
        // Release the double-precision sample immediately after conversion to avoid
        // holding both representations in memory simultaneously.
        doubleSamples.values[n] = VtMatrix4dArray();
        sampleArray.values[n] = VtValue(std::move(dst));
    }
    return instanceCount;
}

void HdArnoldInstancer::CreateArnoldInstancer(HdArnoldRenderDelegate* renderDelegate, 
    const SdfPath& prototypeId, std::vector<AtNode *> &instancers, PrimvarFilter filter)
{
    const SdfPath& instancerId = GetId();

    // Match HdStInstancer / hdPrman: an invisible instancer produces no instances. The prototype
    // source mesh is left hidden by the caller (HdArnoldShape::_SyncInstances) when the instancers
    // vector stays empty. See instancer.h::_IsInstancerVisible.
    if (!_IsInstancerVisible()) {
        return;
    }

    const auto instanceIndices = GetDelegate()->GetInstanceIndices(instancerId, prototypeId);
    if (instanceIndices.empty()) {
        return;
    }
    // If the sampling interval has changed we need to resample the translate, orientations and scales
    // (see ComputeShapeInstancesTransforms). Resampling also updates the parent instancers.
    HdArnoldRenderParam* renderParam = reinterpret_cast<HdArnoldRenderParam*>(renderDelegate->GetRenderParam());
    if (UpdateSamplingInterval(renderParam->GetShutterRange()))
        ResampleInstancePrimvars();

    HdArnoldSampledMatrixArrayType sampleArray;
    ComputeSampleMatrixArray(renderDelegate, instanceIndices, sampleArray);

    // Implementation with the arnold instancer.
    // The arnold instancer node name must be globally unique. A separate chain of arnold
    // instancer nodes is built per prototype shape (see HdArnoldShape), so when several shapes
    // share the same (parentInstancer, childInstancer) pair, naming a node solely from those
    // ids collides. We therefore derive the name from the unique child node we just created.
    //
    // Invariant: both callers (HdArnoldShape / HdArnoldLight) clear the instancers vector before
    // the first call, and the parent recursion below only runs after a node has been pushed, so
    // an empty vector here means this is the innermost (leaf) call. For the leaf we combine the
    // instancer id with the prototype (shape) id; for parents we prefix the child node's name,
    // which is already unique by induction. See NESTED_INSTANCER_CRASHES.md.
    std::stringstream ss;
    if (instancers.empty()) {
        ss << instancerId << "_prototype_" << prototypeId << "_instancer";
    } else {
        ss << AiNodeGetName(instancers.back()) << "_parent_" << instancerId;
    }
    AtNode *instancerNode = renderDelegate->CreateArnoldNode(str::instancer, AtString(ss.str().c_str()));
    instancers.push_back(instancerNode);

    if (AiNodeLookUpUserParameter(instancerNode, str::instance_inherit_xform) == nullptr)
        AiNodeDeclare(instancerNode, str::instance_inherit_xform, "constant array BOOL");
    AiNodeSetArray(instancerNode, str::instance_inherit_xform, AiArray(1, 1, AI_TYPE_BOOLEAN, true));

    if (sampleArray.count == 0 || sampleArray.values.front().empty()) {
        AiNodeResetParameter(instancerNode, str::instance_matrix);
        AiNodeResetParameter(instancerNode, str::node_idxs);
        AiNodeResetParameter(instancerNode, str::instance_visibility);
    } else {
        const auto sampleCount = sampleArray.count;
        const auto instanceCount = sampleArray.values.front().size();

#ifdef ENABLE_SCENE_INDEX // Hydra2
        if (renderDelegate->HasCryptomatte())
            renderDelegate->SetInstancerCryptoOffset(instancerNode, instanceCount);
#endif        
        auto* matrixArray = AiArrayAllocate(instanceCount, sampleCount, AI_TYPE_MATRIX);
        auto* nodeIdxsArray = AiArrayAllocate(instanceCount, sampleCount, AI_TYPE_UINT);
        auto* matrices = static_cast<AtMatrix*>(AiArrayMap(matrixArray));
        auto* nodeIdxs = static_cast<uint32_t*>(AiArrayMap(nodeIdxsArray));
        std::fill(nodeIdxs, nodeIdxs + instanceCount*sampleCount, 0);
        AiArrayUnmap(nodeIdxsArray);
        auto convertMatrices = [&](size_t sample) {
            std::transform(
                sampleArray.values[sample].begin(), sampleArray.values[sample].end(),
                matrices + sample * instanceCount,
                [](const GfMatrix4d& in) -> AtMatrix { AtMatrix res; ConvertValue(res, in); return res; });
        };
        convertMatrices(0);
        for (auto sample = decltype(sampleCount){1}; sample < sampleCount; sample += 1) {
            // We check if there is enough data to do the conversion, otherwise we are reusing the first sample.
            if (ARCH_UNLIKELY(sampleArray.values[sample].size() != instanceCount)) {
                std::copy(matrices, matrices + instanceCount, matrices + sample * instanceCount);
            } else {
                convertMatrices(sample);
            }
        }
        auto setMotionParam = [&](const char* name, float value) {
            if (AiNodeLookUpUserParameter(instancerNode, AtString(name)) == nullptr) {
                AiNodeDeclare(instancerNode, AtString(name), str::constantArrayFloat);
            }
            AiNodeSetArray(instancerNode, AtString(name), AiArray(1, 1, AI_TYPE_FLOAT, value));
        };
        if (sampleCount > 1) {
            setMotionParam(str::instance_motion_start, sampleArray.times.front());
            setMotionParam(str::instance_motion_end, sampleArray.times[sampleCount - 1]);
        } else {
            setMotionParam(str::instance_motion_start, 0.0f);
            setMotionParam(str::instance_motion_end, 1.0f);
        }
        AiArrayUnmap(matrixArray);
        AiNodeSetArray(instancerNode, str::instance_matrix, matrixArray);
        AiNodeSetArray(instancerNode, str::node_idxs, nodeIdxsArray);
        SetPrimvars(instancerNode, prototypeId, instanceCount, renderDelegate, filter);
    }

    ApplyInstancerVisibilityToArnoldNode(instancerNode);
    
    const auto parentId = GetParentId();
    if (parentId.IsEmpty()) {
        return;
    }
    auto* parentInstancer = dynamic_cast<HdArnoldInstancer*>(GetDelegate()->GetRenderIndex().GetInstancer(parentId));
    if (ARCH_UNLIKELY(parentInstancer == nullptr)) {
        return;
    }
    parentInstancer->CreateArnoldInstancer(renderDelegate, instancerId, instancers, filter);
    AiNodeSetByte(instancerNode, str::visibility, 0);
}


AtNode* HdArnoldInstancer::CreateFlattenedArnoldInstancer(
    HdArnoldRenderDelegate* renderDelegate, const SdfPath& prototypeId, const AtString& name, PrimvarFilter filter)
{
    // As in CreateArnoldInstancer, an invisible instancer produces no instances, nor its children.
    for (const HdArnoldInstancer* instancer = this; instancer != nullptr;) {
        if (!instancer->_IsInstancerVisible())
            return nullptr;
        const SdfPath& parentId = instancer->GetParentId();
        instancer = parentId.IsEmpty() ? nullptr
                                       : dynamic_cast<const HdArnoldInstancer*>(
                                             GetDelegate()->GetRenderIndex().GetInstancer(parentId));
    }
    // If the sampling interval has changed we need to resample the translate, orientations and scales.
    // Resampling also updates the parent instancers.
    HdArnoldRenderParam* renderParam = reinterpret_cast<HdArnoldRenderParam*>(renderDelegate->GetRenderParam());
    if (UpdateSamplingInterval(renderParam->GetShutterRange()))
        ResampleInstancePrimvars();

    HdArnoldSampledMatrixArrayType sampleArray;
    const int instanceCount = ComputeSampleMatrixArrayRecursiveInternal(renderDelegate, sampleArray, prototypeId);
    if (instanceCount <= 0 || sampleArray.count == 0 || sampleArray.values.front().size() != size_t(instanceCount))
        return nullptr;

    AtNode* instancerNode = renderDelegate->CreateArnoldNode(str::instancer, name);
    // The instances inherit the transform of the prototype, as in CreateArnoldInstancer
    if (AiNodeLookUpUserParameter(instancerNode, str::instance_inherit_xform) == nullptr)
        AiNodeDeclare(instancerNode, str::instance_inherit_xform, str::constantArrayBool);
    AiNodeSetArray(instancerNode, str::instance_inherit_xform, AiArray(1, 1, AI_TYPE_BOOLEAN, true));

    const size_t sampleCount = sampleArray.count;
    AtArray* matrixArray = AiArrayAllocate(instanceCount, sampleCount, AI_TYPE_MATRIX);
    AtMatrix* matrices = static_cast<AtMatrix*>(AiArrayMap(matrixArray));
    for (size_t sample = 0; sample < sampleCount; ++sample) {
        // Reuse the first sample if there isn't enough data in this one
        const VtMatrix4dArray& values = sampleArray.values[sample].size() == size_t(instanceCount)
                                            ? sampleArray.values[sample]
                                            : sampleArray.values.front();
        for (int i = 0; i < instanceCount; ++i)
            ConvertValue(matrices[sample * instanceCount + i], values[i]);
    }
    AiArrayUnmap(matrixArray);
    AiNodeSetArray(instancerNode, str::instance_matrix, matrixArray);
    const float motionStart = sampleCount > 1 ? sampleArray.times.front() : 0.f;
    const float motionEnd = sampleCount > 1 ? sampleArray.times[sampleCount - 1] : 1.f;
    for (const auto& motionParam : {std::make_pair(str::instance_motion_start, motionStart),
                                    std::make_pair(str::instance_motion_end, motionEnd)}) {
        if (AiNodeLookUpUserParameter(instancerNode, motionParam.first) == nullptr)
            AiNodeDeclare(instancerNode, motionParam.first, str::constantArrayFloat);
        AiNodeSetArray(instancerNode, motionParam.first, AiArray(1, 1, AI_TYPE_FLOAT, motionParam.second));
    }
    _SetFlattenedPrimvars(instancerNode, prototypeId, size_t(instanceCount), filter, renderDelegate);
    return instancerNode;
}

void HdArnoldInstancer::_SetFlattenedPrimvars(AtNode* node, const SdfPath& prototypeId, size_t totalInstanceCount,
    PrimvarFilter filter, HdArnoldRenderDelegate* renderDelegate)
{
    // The instancers from this one to the root, with the instance indices of what they instance.
    std::vector<std::pair<HdArnoldInstancer*, VtIntArray>> levels;
    size_t levelsInstanceCount = 1;
    SdfPath instancedId = prototypeId;
    for (HdArnoldInstancer* instancer = this; instancer != nullptr;) {
        VtIntArray instanceIndices = GetDelegate()->GetInstanceIndices(instancer->GetId(), instancedId);
        levelsInstanceCount *= instanceIndices.size();
        levels.emplace_back(instancer, std::move(instanceIndices));
        instancedId = instancer->GetId();
        const SdfPath& parentId = instancer->GetParentId();
        instancer = parentId.IsEmpty() ? nullptr
                                       : dynamic_cast<HdArnoldInstancer*>(
                                             GetDelegate()->GetRenderIndex().GetInstancer(parentId));
    }
    // The matrices weren't combined with all the parents (see ComputeSampleMatrixArrayRecursiveInternal).
    if (levelsInstanceCount != totalInstanceCount || totalInstanceCount == 0)
        return;
    // The flattened instances are ordered as ((i_root * n_1 + i_1) * n_2 + ...) * n_leaf + i_leaf, where i_l
    // is the instance of the level l and n_l its number of instances (see ComputeSampleMatrixArrayRecursiveInternal).
    // The instance of a level is then (index / stride) % n_l, the stride being the product of the numbers
    // of instances of the deeper levels. The root is set first, so that the deeper levels override it.
    std::vector<size_t> strides(levels.size());
    size_t stride = 1;
    for (size_t level = 0; level < levels.size(); ++level) {
        strides[level] = stride;
        stride *= levels[level].second.size();
    }
    for (size_t level = levels.size(); level-- > 0;) {
        const VtIntArray& instanceIndices = levels[level].second;
        VtIntArray expandedIndices(totalInstanceCount);
        for (size_t i = 0; i < totalInstanceCount; ++i)
            expandedIndices[i] = instanceIndices[(i / strides[level]) % instanceIndices.size()];
        levels[level].first->_SetPrimvars(node, expandedIndices, filter, renderDelegate);
    }
}

void HdArnoldInstancer::SetPrimvars(AtNode* node, const SdfPath& prototypeId, size_t totalInstanceCount, HdArnoldRenderDelegate* renderDelegate,
    PrimvarFilter filter)
{

    VtIntArray instanceIndices = GetDelegate()->GetInstanceIndices(GetId(), prototypeId);
    size_t instanceCount = instanceIndices.size();

    if (instanceCount == 0 || instanceCount != totalInstanceCount)
        return;
    _SetPrimvars(node, instanceIndices, filter, renderDelegate);
}

void HdArnoldInstancer::_SetPrimvars(AtNode* node, const VtIntArray& indices, PrimvarFilter filter, HdArnoldRenderDelegate* renderDelegate)
{
    // The ray flags lambda below takes non-const indices
    VtIntArray instanceIndices = indices;
        
    // We can receive primvars that have visibility components (e.g. visibility:camera, sidedness:reflection, etc...)
    // In that case we need to concatenate all the component values before we compose them into a single 
    // AtByte visibility. Since each instance can have different data, we need to store a HdArnoldRayFlags for
    // each instance
    std::vector<HdArnoldRayFlags> visibilityFlags;
    std::vector<HdArnoldRayFlags> sidednessFlags;
    std::vector<HdArnoldRayFlags> autobumpVisibilityFlags;
    
    auto charStartsWithToken = [&](const char *c, const TfToken &t) { return strncmp(c, t.GetText(), t.size()) == 0; };
    auto applyRayFlags = [&](const char *primvar, const TfToken& prefix, const VtValue &value, std::vector<HdArnoldRayFlags> &rayFlags) {
        // check if the primvar name starts with the provided prefix
        if (!charStartsWithToken(primvar, prefix))
            return false;

        // Store a default HdArnoldRayFlags, with the proper values
        HdArnoldRayFlags defaultFlags;
        defaultFlags.SetHydraFlag(AI_RAY_ALL);
       
        if (value.IsHolding<VtBoolArray>()) {
            const VtBoolArray &array = value.UncheckedGet<VtBoolArray>();
            if (array.size() > rayFlags.size()) {                        
                rayFlags.resize(array.size(), defaultFlags);
            }
            // extract the attribute namespace, to get the ray type component (camera, etc...)
            const auto* rayName = primvar + prefix.size();                    
            for (size_t i = 0; i < array.size(); ++i) {
                // apply the ray flag for each instance
                rayFlags[i].SetRayFlag(rayName, VtValue(array[i]));
            }
        }
        return true;
    };

    // Loop over this instancer primvars
    for (auto& primvar : _primvars) {
        auto& desc = primvar.second;
        const char* paramName = primvar.first.GetText();
        
        // We don't need to call NeedsUpdate here, as this function is called once per Prototype, not
        // once per instancer.        

        if (filter != PrimvarFilter::All) {
            // Same rule as for the constant primvars of a mesh with a mesh light (see HdArnoldMesh::Sync)
            const TfToken lightParam = HdArnoldGetMeshLightParameter(primvar.first);
            if (filter == PrimvarFilter::MeshLight) {
                if (!lightParam.IsEmpty())
                    HdArnoldSetInstancePrimvar(node, lightParam, desc.role, instanceIndices, desc.value, renderDelegate);
                continue;
            }
            if (!lightParam.IsEmpty() || primvar.first == str::t_arnold_light)
                continue;
        }

        // For arnold primvars, we want to remove the arnold: prefix in the primvar name. This way, 
        // primvars:arnold:matte will end up as instance_matte in the arnold instancer, which is supported.
        if (charStartsWithToken(paramName, str::t_arnold_prefix)) {
            // extract the arnold prefix from the primvar name
            paramName = primvar.first.GetText() + str::t_arnold_prefix.size();
            // Apply each component value to the corresponding ray flag
            if (applyRayFlags(paramName, str::t_visibility_prefix, desc.value, visibilityFlags))
                continue;
            if (applyRayFlags(paramName, str::t_sidedness_prefix, desc.value, sidednessFlags))
                continue;
            if (applyRayFlags(paramName, str::t_autobump_visibility_prefix, desc.value, autobumpVisibilityFlags))
                continue;
            
        }
        HdArnoldSetInstancePrimvar(node, TfToken(paramName), desc.role, instanceIndices, desc.value, renderDelegate);
    }
    // Compose the ray flags and get a single AtByte value for each instance. Then make it a single array VtValue
    // and provide it to HdArnoldSetInstancePrimvar
    auto getRayInstanceValue = [&](std::vector<HdArnoldRayFlags> &rayFlags, const TfToken &attrName, AtNode *node,
                VtIntArray &instanceIndices) {
        if (rayFlags.empty())
            return false;

        VtUCharArray valueArray;
        valueArray.reserve(rayFlags.size());
        for (auto &rayFlag : rayFlags) {
            valueArray.push_back(rayFlag.Compose());
        }
        HdArnoldSetInstancePrimvar(node, attrName, HdPrimvarRoleTokens->none, instanceIndices, 
            VtValue(valueArray), renderDelegate);
        return true;    
    };
     
    getRayInstanceValue(visibilityFlags, str::t_visibility, node, instanceIndices);
    getRayInstanceValue(sidednessFlags, str::t_sidedness, node, instanceIndices);
    getRayInstanceValue(autobumpVisibilityFlags, str::t_autobump_visibility, node, instanceIndices);

}

PXR_NAMESPACE_CLOSE_SCOPE
