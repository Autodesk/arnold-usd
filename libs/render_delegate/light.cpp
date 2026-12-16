//
// SPDX-License-Identifier: Apache-2.0
//

// Copyright 2022 Luma Pictures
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
#include "light.h"
#include "mesh.h"
#include "instancer.h"
#include <pxr/base/trace/trace.h>

#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/usdLux/tokens.h>
#include <pxr/usd/usdLux/blackbody.h>

#include <pxr/usd/sdf/assetPath.h>

#include <vector>

#include <common_utils.h>
#include <constant_strings.h>

#include "node_graph.h"
#include "utils.h"

PXR_NAMESPACE_OPEN_SCOPE

namespace {

// These tokens are not exposed in 19.5.
// clang-format off
TF_DEFINE_PRIVATE_TOKENS(
    _tokens,
    // Shaping parameters are not part of HdTokens in older USD versions
    ((shapingFocus, "shaping:focus"))
    ((shapingFocusTint, "shaping:focusTint"))
    ((shapingConeAngle, "shaping:cone:angle"))
    ((shapingConeSoftness, "shaping:cone:softness"))
    ((shapingIesFile, "shaping:ies:file"))
    ((shapingIesAngleScale, "shaping:ies:angleScale"))
    ((shapingIesNormalize, "shaping:ies:normalize"))
    (treatAsPoint)
    // Barndoor parameters for Houdini
    (barndoorbottom)
    (barndoorbottomedge)
    (barndoorleft)
    (barndoorleftedge)
    (barndoorright)
    (barndoorrightedge)
    (barndoortop)
    (barndoortopedge)
    (filters)
    (GeometryLight)
    ((filtersArray, "filters:i"))
    ((emptyLink, "__arnold_empty_link__"))
);
// clang-format on

struct ParamDesc {
    ParamDesc(const char* aname, const TfToken& hname) : arnoldName(aname), hdName(hname) {}
    AtString arnoldName;
    TfToken hdName;
};

std::vector<ParamDesc> genericParams = {
    {"intensity", UsdLuxTokens->inputsIntensity},
    {"exposure", UsdLuxTokens->inputsExposure},
    {"color", UsdLuxTokens->inputsColor},
    {"diffuse", UsdLuxTokens->inputsDiffuse},
    {"specular", UsdLuxTokens->inputsSpecular},
    {"normalize", UsdLuxTokens->inputsNormalize},
    {"cast_shadows", UsdLuxTokens->inputsShadowEnable},
    {"shadow_color", UsdLuxTokens->inputsShadowColor},
};

std::vector<ParamDesc> pointParams = {
    {"radius", UsdLuxTokens->inputsRadius},
    {"shaping_focus", UsdLuxTokens->inputsShapingFocus},
    {"cone_angle", UsdLuxTokens->inputsShapingConeAngle},
    {"cone_softness", UsdLuxTokens->inputsShapingConeSoftness},
    {"shaping_focus_tint", UsdLuxTokens->inputsShapingFocusTint},
    {"filename", UsdLuxTokens->inputsShapingIesFile},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

std::vector<ParamDesc> spotParams = {
    {"radius", UsdLuxTokens->inputsRadius}, {"cosine_power", UsdLuxTokens->inputsShapingFocus}};

std::vector<ParamDesc> photometricParams = {
    {"filename", UsdLuxTokens->inputsShapingIesFile}, 
    {"radius", UsdLuxTokens->inputsRadius},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

std::vector<ParamDesc> distantParams = {{"angle", UsdLuxTokens->inputsAngle}};

std::vector<ParamDesc> diskParams = {
    {"radius", UsdLuxTokens->inputsRadius},
    {"shaping_focus", UsdLuxTokens->inputsShapingFocus},
    {"cone_angle", UsdLuxTokens->inputsShapingConeAngle},
    {"cone_softness", UsdLuxTokens->inputsShapingConeSoftness},
    {"shaping_focus_tint", UsdLuxTokens->inputsShapingFocusTint},
    {"filename", UsdLuxTokens->inputsShapingIesFile},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

std::vector<ParamDesc> quadParams = {
    {"shaping_focus", UsdLuxTokens->inputsShapingFocus},
    {"cone_angle", UsdLuxTokens->inputsShapingConeAngle},
    {"cone_softness", UsdLuxTokens->inputsShapingConeSoftness},
    {"shaping_focus_tint", UsdLuxTokens->inputsShapingFocusTint},
    {"filename", UsdLuxTokens->inputsShapingIesFile},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

std::vector<ParamDesc> cylinderParams = {
    {"radius", UsdLuxTokens->inputsRadius},
    {"cone_angle", UsdLuxTokens->inputsShapingConeAngle},
    {"cone_softness", UsdLuxTokens->inputsShapingConeSoftness},
    {"shaping_focus", UsdLuxTokens->inputsShapingFocus},
    {"shaping_focus_tint", UsdLuxTokens->inputsShapingFocusTint},
    {"filename", UsdLuxTokens->inputsShapingIesFile},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

std::vector<ParamDesc> meshParams = {
    {"cone_angle", UsdLuxTokens->inputsShapingConeAngle},
    {"cone_softness", UsdLuxTokens->inputsShapingConeSoftness},
    {"shaping_focus", UsdLuxTokens->inputsShapingFocus},
    {"shaping_focus_tint", UsdLuxTokens->inputsShapingFocusTint},
    {"filename", UsdLuxTokens->inputsShapingIesFile},
    {"angle_scale", UsdLuxTokens->inputsShapingIesAngleScale},
    {"ies_normalize", UsdLuxTokens->inputsShapingIesNormalize}};

void iterateParams(
    AtNode* light, const AtNodeEntry* nentry, const SdfPath& id, HdSceneDelegate* delegate,
    HdArnoldRenderDelegate* renderDelegate, const std::vector<ParamDesc>& params)
{
    for (const auto& param : params) {
        const auto* pentry = AiNodeEntryLookUpParameter(nentry, param.arnoldName);
        if (pentry == nullptr) {
            continue;
        }
        // Reset the parameter to its default when Hydra reports no value, so that
        // attributes removed since the previous Sync don't leak across renders.
        const VtValue value = delegate->GetLightParamValue(id, param.hdName);
        if (value.IsEmpty()) {
            AiNodeResetParameter(light, param.arnoldName);
        } else {
            HdArnoldSetParameter(light, pentry, value, renderDelegate);
        }
    }
}

void readUserData(
    AtNode* light, const SdfPath& id, HdSceneDelegate* delegate, HdArnoldRenderDelegate* renderDelegate)
{
    HdArnoldPrimvarMap primvars;
    std::vector<HdInterpolation> interpolations = {HdInterpolationConstant};
    HdDirtyBits dirtyBits = HdChangeTracker::Clean; // this value doesn't seem to be used in HdArnoldGetPrimvars
    HdArnoldGetPrimvars(delegate, id, dirtyBits, primvars, &interpolations);
    for (const auto &p : primvars) {
        // Get the parameter name, removing the arnold:prefix if any
        std::string paramName(TfStringStartsWith(p.first.GetString(), str::arnold_prefix.c_str()) ? p.first.GetString().substr(str::arnold_prefix.length()) : p.first.GetString());
        const auto* pentry = AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(light), AtString(paramName.c_str()));
        if (pentry) {
            HdArnoldSetParameter(light, pentry, p.second.value, renderDelegate);
        } else {
            HdArnoldSetConstantPrimvar(light, TfToken(paramName), p.second.role, p.second.value, nullptr,
                nullptr, nullptr, renderDelegate);
        }
    }
}
AtString getLightType(HdSceneDelegate* delegate, const SdfPath& id, HdArnoldRenderDelegate* renderDelegate)
{
    auto isDefault = [&](const TfToken& paramName, float defaultVal) -> bool {
        auto val = delegate->GetLightParamValue(id, paramName);
        if (val.IsEmpty()) {
            return true;
        }
        if (val.IsHolding<float>()) {
            return defaultVal == val.UncheckedGet<float>();
        }
        if (val.IsHolding<double>()) {
            return defaultVal == static_cast<float>(val.UncheckedGet<double>());
        }
        // If it's holding an unexpected type, we won't be
        // able to deal with that anyway, so treat it as
        // default
        return true;
    };
    auto hasIesFile = [&]() -> bool {
        auto val = delegate->GetLightParamValue(id, UsdLuxTokens->inputsShapingIesFile);
        if (val.IsEmpty()) {
            return false;
        }
        if (val.IsHolding<std::string>()) {
            return !val.UncheckedGet<std::string>().empty();
        }
        if (val.IsHolding<SdfAssetPath>()) {
            const auto path = val.UncheckedGet<SdfAssetPath>();
            return !path.GetResolvedPath().empty() || !path.GetAssetPath().empty();
        }
        return false;
    };
    // USD can have a light with spot shaping + photometric IES profile, but arnold 
    // doesn't support both together. Here we first check if a IES Path is set (#1316), 
    // and if so we translate this as an arnold photometric light (which won't have any spot cone).
    if (hasIesFile()) {
        // If usdlux_version is set (non-zero), default to point_light; otherwise use photometric_light
        AtNode* options = AiUniverseGetOptions(renderDelegate->GetUniverse());
        if (AiNodeGetInt(options, str::usdlux_version) != 0) {
            return str::point_light;
        }
        return str::photometric_light;
    }

    // Then, if any of the shaping params exists or non-default we have a spot light.
    if (!isDefault(UsdLuxTokens->inputsShapingFocus, 0.0f) ||
        !isDefault(UsdLuxTokens->inputsShapingConeAngle, 180.0f) ||
        !isDefault(UsdLuxTokens->inputsShapingConeSoftness, 0.0f)) {
        // If usdlux_version is enabled use a point light
        AtNode* options = AiUniverseGetOptions(renderDelegate->GetUniverse());
        if (AiNodeGetInt(options, str::usdlux_version) != 0)
            return str::point_light;
        else
            return str::spot_light;
    }
    // Finally, we default to a point light
    return str::point_light;
}

auto spotLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                        HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, spotParams);
    const auto treatAsPointValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->treatAsPoint);
    if (treatAsPointValue.IsHolding<bool>() && treatAsPointValue.UncheckedGet<bool>()) {
        AiNodeResetParameter(light, str::radius);
        AiNodeResetParameter(light, str::normalize);
    }
    const auto hdAngle =
        sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsShapingConeAngle).GetWithDefault(180.0f);
    const auto softness =
        sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsShapingConeSoftness).GetWithDefault(0.0f);
    const auto arnoldAngle = hdAngle * 2.0f;
    const auto penumbra = arnoldAngle * softness;
    AiNodeSetFlt(light, str::cone_angle, arnoldAngle);
    AiNodeSetFlt(light, str::penumbra_angle, penumbra);
    // Barndoor parameters are only exposed in houdini for now.
    auto hasBarndoor = false;
    auto getBarndoor = [&](const TfToken& name) -> float {
        const auto barndoor = AiClamp(sceneDelegate->GetLightParamValue(id, name).GetWithDefault(0.0f), 0.0f, 1.0f);
        if (barndoor > AI_EPSILON) {
            hasBarndoor = true;
        }
        return barndoor;
    };
    const auto barndoorbottom = getBarndoor(_tokens->barndoorbottom);
    const auto barndoorbottomedge = getBarndoor(_tokens->barndoorbottomedge);
    const auto barndoorleft = getBarndoor(_tokens->barndoorleft);
    const auto barndoorleftedge = getBarndoor(_tokens->barndoorleftedge);
    const auto barndoorright = getBarndoor(_tokens->barndoorright);
    const auto barndoorrightedge = getBarndoor(_tokens->barndoorrightedge);
    const auto barndoortop = getBarndoor(_tokens->barndoortop);
    const auto barndoortopedge = getBarndoor(_tokens->barndoortopedge);
    auto createBarndoor = [&](const std::string &name, const AtNode *procParent) 
    { *filter = renderDelegate->CreateArnoldNode(str::barndoor, AtString(name.c_str())); };
    if (hasBarndoor) {
        std::string filterName = id.GetString();
        filterName += std::string("@barndoor");

        // We check if the filter is non-zero and if it's a barndoor
        if (*filter == nullptr) {
            createBarndoor(filterName, renderDelegate->GetProceduralParent());
        } else if (!AiNodeIs(*filter, str::barndoor)) {
            renderDelegate->DestroyArnoldNode(*filter);
            createBarndoor(filterName, renderDelegate->GetProceduralParent());
        }
        // The edge parameters behave differently in Arnold vs Houdini.
        // For bottom left/right and right top/bottom we have to invert the Houdini value.
        AiNodeSetFlt(*filter, str::barndoor_bottom_left, 1.0f - barndoorbottom);
        AiNodeSetFlt(*filter, str::barndoor_bottom_right, 1.0f - barndoorbottom);
        AiNodeSetFlt(*filter, str::barndoor_bottom_edge, barndoorbottomedge);
        AiNodeSetFlt(*filter, str::barndoor_left_top, barndoorleft);
        AiNodeSetFlt(*filter, str::barndoor_left_bottom, barndoorleft);
        AiNodeSetFlt(*filter, str::barndoor_left_edge, barndoorleftedge);
        AiNodeSetFlt(*filter, str::barndoor_right_top, 1.0f - barndoorright);
        AiNodeSetFlt(*filter, str::barndoor_right_bottom, 1.0f - barndoorright);
        AiNodeSetFlt(*filter, str::barndoor_right_edge, barndoorrightedge);
        AiNodeSetFlt(*filter, str::barndoor_top_left, barndoortop);
        AiNodeSetFlt(*filter, str::barndoor_top_right, barndoortop);
        AiNodeSetFlt(*filter, str::barndoor_top_edge, barndoortopedge);
        AiNodeSetPtr(light, str::filters, *filter);
    } else {
        // We disconnect the filter.
        AiNodeSetArray(light, str::filters, AiArray(0, 1, AI_TYPE_NODE));
    }
    readUserData(light, id, sceneDelegate, renderDelegate);
};

auto pointLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                         HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, pointParams);
    const VtValue treatAsPointValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->treatAsPoint);
    if (treatAsPointValue.IsHolding<bool>() && treatAsPointValue.UncheckedGet<bool>()) {
        AiNodeResetParameter(light, str::radius);
        AiNodeResetParameter(light, str::normalize);
    }
    readUserData(light, id, sceneDelegate, renderDelegate);
};

auto photometricLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                               HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, photometricParams);

    const VtValue treatAsPointValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->treatAsPoint);
    if (treatAsPointValue.IsHolding<bool>() && treatAsPointValue.UncheckedGet<bool>()) {
        AiNodeResetParameter(light, str::radius);
        AiNodeResetParameter(light, str::normalize);
    }

    readUserData(light, id, sceneDelegate, renderDelegate);
};

// Spot lights are sphere lights with shaping parameters

auto distantLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                           HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, distantParams);
    readUserData(light, id, sceneDelegate, renderDelegate);

    bool ignoreNormalize = true;

#if ARNOLD_VERSION_NUM >= 70400
    AtNode* options = AiUniverseGetOptions(renderDelegate->GetUniverse());
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(options), str::usd_legacy_distant_light_normalize)) {
        ignoreNormalize = AiNodeGetBool(options, str::usd_legacy_distant_light_normalize);
    }    
#endif
    if (ignoreNormalize) {
        // For distant lights, we want to ignore the normalize attribute, as it's not behaving
        // as expected in arnold (see #1191)
        AiNodeResetParameter(light, str::normalize);
    }
};

auto diskLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                        HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, diskParams);
    readUserData(light, id, sceneDelegate, renderDelegate);
};

auto rectLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                        HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    float width = 1.0f;
    float height = 1.0f;
    const auto& widthValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsWidth);
    if (widthValue.IsHolding<float>()) {
        width = widthValue.UncheckedGet<float>();
    }
    const auto& heightValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsHeight);
    if (heightValue.IsHolding<float>()) {
        height = heightValue.UncheckedGet<float>();
    }

    width /= 2.0f;
    height /= 2.0f;

    AiNodeSetArray(
        light, str::vertices,
        AiArray(
            4, 1, AI_TYPE_VECTOR, AtVector(width, -height, 0.0f), AtVector(-width, -height, 0.0f),
            AtVector(-width, height, 0.0f), AtVector(width, height, 0.0f)));

    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, quadParams);
    readUserData(light, id, sceneDelegate, renderDelegate);
};

auto geometryLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                            HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate)
{
    TF_UNUSED(filter);
    VtValue geomValue = sceneDelegate->Get(id, str::t_geometry);
    if (geomValue.IsHolding<SdfPath>()) {
        SdfPath geomPath = geomValue.UncheckedGet<SdfPath>();
        //const HdArnoldMesh *hdMesh = dynamic_cast<const HdArnoldMesh*>(sceneDelegate->GetRenderIndex().GetRprim(geomPath));
        AtNode *mesh = renderDelegate->LookupNode(geomPath.GetText());
        if (mesh != nullptr && !AiNodeIs(mesh, str::polymesh))
            mesh = nullptr;
        AiNodeSetPtr(light, str::mesh,(void*) mesh);
    }
#ifdef ENABLE_SCENE_INDEX
    {
        // With the scene index filter meshLightResolvingSIP.cpp, we create an hydra mesh light prim just under the mesh
        // Since we know that the mesh is the parent of the light, we try to get the arnold node there
        // It is possible that the mesh node hasn't been created yet
        AtNode* mesh = renderDelegate->LookupNode(id.GetParentPath().GetText());
        if (mesh != nullptr && !AiNodeIs(mesh, str::polymesh))
            mesh = nullptr;
        AiNodeSetPtr(light, str::mesh, (void*)mesh);
    }
#endif
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, meshParams);
    readUserData(light, id, sceneDelegate, renderDelegate);
#ifdef ENABLE_SCENE_INDEX
    // In Hydra 2 the light prim is a synthetic child of the mesh prim (meshLightResolvingSIP).
    // Primvars are blocked on the child, so read arnold:light:* / arnold:* attrs from the parent mesh.
    {
        HdArnoldPrimvarMap primvars;
        std::vector<HdInterpolation> interpolations = {HdInterpolationConstant};
        HdDirtyBits dirtyBits = HdChangeTracker::Clean;
        HdArnoldGetPrimvars(sceneDelegate, id.GetParentPath(), dirtyBits, primvars, &interpolations);

        const static std::string s_lightPrefix = "arnold:light:";
        const static std::string s_arnoldPrefix = "arnold:";

        for (const auto& p : primvars) {
            std::string primvarStr = p.first.GetString();
            bool shouldSetOnLight = false;

            if (primvarStr.length() > s_lightPrefix.length() &&
                TfStringStartsWith(primvarStr, s_lightPrefix)) {
                primvarStr.erase(7, 6); // "arnold:light:attr" -> "arnold:attr"
                shouldSetOnLight = true;
            } else if (primvarStr.length() > s_arnoldPrefix.length() &&
                       TfStringStartsWith(primvarStr, s_arnoldPrefix) &&
                       primvarStr != "arnold:matrix") {
                const std::string paramName = primvarStr.substr(s_arnoldPrefix.length());
                shouldSetOnLight = AiNodeEntryLookUpParameter(
                    AiNodeGetNodeEntry(light), AtString(paramName.c_str())) != nullptr;
            }

            if (shouldSetOnLight) {
                if (primvarStr == "arnold:shaders") {
                    HdArnoldLight::ComputeLightShaders(sceneDelegate, renderDelegate,
                        id.GetParentPath(),
                        TfToken(("primvars:" + std::string(p.first.GetText())).c_str()), light);
                } else {
                    HdArnoldSetConstantPrimvar(
                        light, TfToken(primvarStr.c_str()), p.second.role, p.second.value,
                        nullptr, nullptr, nullptr, renderDelegate);
                }
            }
        }
    }
#endif
};

auto cylinderLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                            HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    iterateParams(light, nentry, id, sceneDelegate, renderDelegate, cylinderParams);
    float length = 1.0f;
    const auto& lengthValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsLength);
    if (lengthValue.IsHolding<float>()) {
        length = lengthValue.UncheckedGet<float>();
    }
    length /= 2.0f;
    AiNodeSetVec(light, str::bottom, -length, 0.0f, 0.0f);
    AiNodeSetVec(light, str::top, length, 0.0f, 0.0f);
    readUserData(light, id, sceneDelegate, renderDelegate);
};

auto domeLightSync = [](AtNode* light, AtNode** filter, const AtNodeEntry* nentry, const SdfPath& id,
                        HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate* renderDelegate) {
    TF_UNUSED(filter);
    const auto& formatValue = sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsTextureFormat);
    if (formatValue.IsHolding<TfToken>()) {
        const auto& textureFormat = formatValue.UncheckedGet<TfToken>();
        if (textureFormat == UsdLuxTokens->latlong) {
            AiNodeSetStr(light, str::format, str::latlong);
        } else if (textureFormat == UsdLuxTokens->mirroredBall) {
            AiNodeSetStr(light, str::format, str::mirrored_ball);
        } else {
            AiNodeSetStr(light, str::format, str::angular); // default value
        }
    }
    readUserData(light, id, sceneDelegate, renderDelegate);
};

/// Utility class to translate Hydra lights for th Render Delegate.
class HdArnoldGenericLight : public HdLight {
public:
    using SyncParams = void (*)(
        AtNode*, AtNode** filter, const AtNodeEntry*, const SdfPath&, HdSceneDelegate*, HdArnoldRenderDelegate*);

    /// Internal constructor for creating HdArnoldGenericLight.
    ///
    /// @param delegate Pointer to the Render Delegate.
    /// @param id Path to the Hydra Primitive.
    /// @param arnoldType The type of the Arnold light.
    /// @param sync Function object syncing light specific parameters between
    ///  the Hydra Primitive and the Arnold Light.
    /// @param supportsTexture Value to indicate if the light supports textures.
    HdArnoldGenericLight(
        HdArnoldRenderDelegate* delegate, const SdfPath& id, const AtString& arnoldType, const SyncParams& sync,
        bool supportsTexture = false);

    /// Destructor for the Arnold Light.
    ///
    /// Destroys Arnold Light and any shaders created.
    ~HdArnoldGenericLight() override;

    /// Syncing parameters from the Hydra primitive to the Arnold light.
    ///
    /// @param sceneDelegate Pointer to the Scene Delegate.
    /// @param renderParam Pointer to HdArnoldRenderParam.
    /// @param dirtyBits Dirty Bits of the Hydra primitive.
    void Sync(HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits) override;

    /// Returns the set of initial dirty bits.
    ///
    /// @return Value of the initial dirty bits.
    HdDirtyBits GetInitialDirtyBitsMask() const override;

    /// Sets up the texture for the Arnold Light.
    ///
    /// @param value Value holding an SdfAssetPath to the texture.
    void SetupTexture(const VtValue& value);

    /// Returns the stored arnold light node.
    ///
    /// @return The arnold light node stored.
    AtNode* GetLightNode() const;

private:
    SyncParams _syncParams;            ///< Function object to sync light parameters.
    HdArnoldRenderDelegate* _delegate; ///< Pointer to the Render Delegate.
    AtNode* _light = nullptr;          ///< Pointer to the Arnold Light.
    AtNode* _texture = nullptr;        ///< Pointer to the Arnold Texture Shader.
    AtNode* _filter = nullptr;         ///< Pointer to the Arnold Light filter for barndoor effects.
    TfToken _lightLink;                ///< Light Link collection the light belongs to.
    TfToken _shadowLink;               ///< Shadow Link collection the light belongs to.
    bool _supportsTexture = false;     ///< Value indicating texture support.
    bool _hasNodeGraphs = false;
    std::vector<AtNode*> _instancers;        ///< Pointer to the Arnold instancer and its parent instancers if any.
    /// Parameters of a mesh light that its mesh uses for the materialSyncMode (see HdArnoldMesh::_ApplyMaterialSyncMode)
    struct MeshLightState {
        AtRGB color = AI_RGB_BLACK;
        float intensity = 0.f;
        float exposure = 0.f;
        bool normalize = false;
        AtNode* colorLink = nullptr; ///< Shader of the light on its color, other than the glow tint of its mesh.
        TfToken materialSyncMode;
        bool operator==(const MeshLightState& other) const
        {
            return color.r == other.color.r && color.g == other.color.g && color.b == other.color.b &&
                   intensity == other.intensity && exposure == other.exposure && normalize == other.normalize &&
                   colorLink == other.colorLink && materialSyncMode == other.materialSyncMode;
        }
    };
    MeshLightState _meshLightState;    ///< State of the mesh light at its last sync.
    bool _hasMeshLightState = false;   ///< Whether _meshLightState was set.
};

HdArnoldGenericLight::HdArnoldGenericLight(
    HdArnoldRenderDelegate* delegate, const SdfPath& id, const AtString& arnoldType,
    const HdArnoldGenericLight::SyncParams& sync, bool supportsTexture)
    : HdLight(id),
      _syncParams(sync),
      _delegate(delegate),
      _lightLink(_tokens->emptyLink),
      _shadowLink(_tokens->emptyLink),
      _supportsTexture(supportsTexture)
{
    if (!arnoldType.empty()) {
        _light = delegate->CreateArnoldNode(arnoldType, AtString(id.GetText()));
        if (id.IsEmpty()) {
            AiNodeSetFlt(_light, str::intensity, 0.0f);
        } 
    }
}

HdArnoldGenericLight::~HdArnoldGenericLight()
{
    if (_lightLink != _tokens->emptyLink) {
        _delegate->DeregisterLightLinking(_lightLink, this, false);
    }
    if (_shadowLink != _tokens->emptyLink) {
        _delegate->DeregisterLightLinking(_shadowLink, this, true);
    }
    _delegate->DestroyArnoldNode(_light);
    _delegate->DestroyArnoldNode(_texture);
    _delegate->DestroyArnoldNode(_filter);
    _delegate->ClearDependencies(GetId());
    for (auto &instancer : _instancers) {
        _delegate->DestroyArnoldNode(instancer);
    }
}

void HdArnoldGenericLight::Sync(HdSceneDelegate* sceneDelegate, HdRenderParam* renderParam, HdDirtyBits* dirtyBits)
{
    AiProfileBlock("hydra_proc:HdArnoldGenericLight:Sync"); 
    TRACE_FUNCTION();

    if (!_delegate->CanUpdateScene())
        return;
    auto* param = reinterpret_cast<HdArnoldRenderParam*>(renderParam);
    TF_UNUSED(sceneDelegate);
    TF_UNUSED(dirtyBits);
    const auto& id = GetId();
    const AtNodeEntry* nentry = _light ? AiNodeGetNodeEntry(_light) : nullptr;
    const AtString lightType = nentry ? AiNodeEntryGetNameAtString(nentry) : AtString();

    // TODO find why we're not getting the proper dirtyBits for mesh lights, even though the 
    // adapter is returning HdLight::AllDirty
    if ((*dirtyBits & HdLight::DirtyParams) || lightType == str::mesh_light || _light == nullptr) {
        param->Interrupt();

        // If the params have changed, we need to see if any of the shaping parameters were applied to the
        // sphere light.
        if (_light == nullptr || lightType == str::spot_light || lightType == str::point_light || lightType == str::photometric_light) {
            const auto newLightType = getLightType(sceneDelegate, id, _delegate);
            if (newLightType != lightType) {
                if (_light) {
                    AiNodeSetStr(_light, str::name, AtString());
                    _delegate->DestroyArnoldNode(_light);
                }
                
                _light = _delegate->CreateArnoldNode(newLightType, AtString(id.GetText())); 
                nentry = AiNodeGetNodeEntry(_light);
                if (newLightType == str::point_light) {
                    _syncParams = pointLightSync;
                } else if (newLightType == str::spot_light) {
                    _syncParams = spotLightSync;
                } else {
                    _syncParams = photometricLightSync;
                }
                if (_lightLink != _tokens->emptyLink) {
                    _delegate->DeregisterLightLinking(_lightLink, this, false);
                    _lightLink = _tokens->emptyLink;
                }
                if (_shadowLink != _tokens->emptyLink) {
                    _delegate->DeregisterLightLinking(_shadowLink, this, true);
                    _shadowLink = _tokens->emptyLink;
                }
            }
        }
        // Clear any incoming connections on parameters that can be driven by a node
        // graph (color, filters). The subsequent value writes and shader/texture
        // links below depend on starting from a disconnected state, and Arnold's
        // AiNodeSetRGB/SetArray do not implicitly remove existing links.
        // The mesh of a mesh light can link its color to a glow tint (materialSyncMode). The reset removes
        // that link, it is set again below.
        AtNode* glowTint = nullptr;
        if (AiNodeIs(_light, str::mesh_light)) {
            AtNode* colorLink = AiNodeGetLink(_light, str::color.c_str());
            if (colorLink && TfStringEndsWith(AiNodeGetName(colorLink), HdArnoldLight::MaterialSyncGlowTintSuffix))
                glowTint = colorLink;
        }
        AiNodeResetParameter(_light, str::color);
        AiNodeResetParameter(_light, str::filters);

        // convert the generic lights parameters
        iterateParams(_light, nentry, id, sceneDelegate, _delegate, genericParams);
        // convert the light specific attributes
        _syncParams(_light, &_filter, nentry, id, sceneDelegate, _delegate);
        
        // Primvars are not officially supported on lights, but pre-20.11 the query functions checked for primvars
        // on all primitives uniformly. We have to pass the full name of the primvar post-20.11 to make this bit still
        // work.
        for (const auto& primvar : sceneDelegate->GetPrimvarDescriptors(id, HdInterpolation::HdInterpolationConstant)) {
            ConvertPrimvarToBuiltinParameter(
                _light, primvar.name,
                sceneDelegate->Get(
                  id,
#if PXR_VERSION < 2111
                  TfToken { TfStringPrintf("primvars:%s", primvar.name.GetText()) }
#else
                  primvar.name
#endif
                  ),
               nullptr, nullptr, nullptr, _delegate);
        }
        // Compute the light shaders, through primvars:arnold:shaders, that will eventually
        // connect shaders to the color, or some light filters.
        // The filters of the node graph and the UsdLux light filters (light:filters) are set together,
        // the node graph ones first. The filters were reset above, so there is nothing to remove if both are empty.
        std::vector<AtNode*> lightFilters;
        SdfPath lightShaderPath = HdArnoldLight::ComputeLightShaders(sceneDelegate, _delegate, id, TfToken("primvars:arnold:shaders"), _light, &lightFilters);
        SdfPathVector lightFilterPaths;
        const std::vector<AtNode*> usdLuxFilters = HdArnoldLight::ComputeUsdLuxLightFilters(sceneDelegate, _delegate, id, &lightFilterPaths);
        lightFilters.insert(lightFilters.end(), usdLuxFilters.begin(), usdLuxFilters.end());
        HdArnoldLight::SetLightFilters(_light, HdArnoldLight::GetLightFilterNames(lightFilters), _delegate);

        // If a light shader was specified, we don't need to take into account the light temperature
        // nor the eventual file texture, as it will be overridden by the connection #2307
        if (!AiNodeIsLinked(_light, str::color)) {

            // Check if light temperature is enabled, and eventually set the light color properly
            const TfToken enableColorTemperatureToken(UsdLuxTokens->inputsEnableColorTemperature);
            const TfToken colorTemperatureToken(UsdLuxTokens->inputsColorTemperature);

            const auto enableTemperatureValue = 
                sceneDelegate->GetLightParamValue(id, enableColorTemperatureToken);
            // We only apply the temperature color if there's no shader connected to the light color
            if (enableTemperatureValue.IsHolding<bool>() && enableTemperatureValue.UncheckedGet<bool>()) {
                const auto temperature =
                    sceneDelegate->GetLightParamValue(id, colorTemperatureToken).GetWithDefault(6500.f);

                // Get the light color that was previously set in iterateParams, 
                // then multiply it with the temperature color      
                GfVec3f tempColor = UsdLuxBlackbodyTemperatureAsRgb(temperature);
                AtRGB atTempColor(tempColor[0], tempColor[1], tempColor[2]);
                AtRGB color = AiNodeGetRGB(_light, str::color);
                color *= atTempColor;
                AiNodeSetRGB(_light, str::color, color[0], color[1], color[2]);
            }
            if (_supportsTexture) {
                SetupTexture(sceneDelegate->GetLightParamValue(id, UsdLuxTokens->inputsTextureFile));
            }
        }

        const auto filtersValue = sceneDelegate->GetLightParamValue(id, _tokens->filters);
        if (filtersValue.IsHolding<SdfPathVector>()) {
            const auto& filterPaths = filtersValue.UncheckedGet<SdfPathVector>();
            std::vector<AtNode*> filters;
            filters.reserve(filterPaths.size());
            for (const auto& filterPath : filterPaths) {
                auto* filterMaterial = HdArnoldNodeGraph::GetNodeGraph(sceneDelegate->GetRenderIndex(), filterPath, _delegate);
                if (filterMaterial == nullptr) {
                    continue;
                }
                auto* filter = filterMaterial->GetCachedSurfaceShader();
                if (filter == nullptr) {
                    continue;
                }
                auto* filterEntry = AiNodeGetNodeEntry(filter);
                // Light filters are shaders with a none output type.
                if (AiNodeEntryGetOutputType(filterEntry) == AI_TYPE_NONE) {
                    filters.push_back(filter);
                }
            }
            if (filters.empty()) {
                // Note: 0 keys is invalid for AtArray; use 1 key like the sibling disconnect at line 315.
                AiNodeSetArray(_light, str::filters, AiArray(0, 1, AI_TYPE_NODE));
            } else {
                AiNodeSetArray(_light, str::filters, AiArrayConvert(filters.size(), 1, AI_TYPE_NODE, filters.data()));
            }
        }
        AiNodeSetDisabled(_light, !sceneDelegate->GetVisible(id));
    
        // Get an eventual hydra instancer and rebuild the arnold instancer nodes.
        for (auto &instancerNode : _instancers) {
            _delegate->DestroyArnoldNode(instancerNode);
        }
        _instancers.clear();

        const SdfPath &instancerId = sceneDelegate->GetInstancerId(id);
        if (!instancerId.IsEmpty()) {
            auto& renderIndex = sceneDelegate->GetRenderIndex();
            // static_cast can't catch the wrong-type case (only null), so use dynamic_cast.
            auto* instancer = dynamic_cast<HdArnoldInstancer*>(renderIndex.GetInstancer(instancerId));
            if (instancer != nullptr) {

                // The Sync function seems to be called automatically for shapes, but 
                // not for lights. The parent instancers must be synced too, for their
                // instance matrices.
                for (HdInstancer* syncedInstancer = instancer; syncedInstancer != nullptr;) {
                    HdDirtyBits bits = HdChangeTracker::AllDirty;
                    syncedInstancer->Sync(sceneDelegate, renderParam, &bits);
                    const SdfPath& parentId = syncedInstancer->GetParentId();
                    syncedInstancer = parentId.IsEmpty() ? nullptr : renderIndex.GetInstancer(parentId);
                }
                if (AiNodeIs(_light, str::mesh_light) && !instancer->GetParentId().IsEmpty()) {
                    // The Arnold instancer doesn't render the instances of a mesh light made by a chain of
                    // instancers, the nested instances are flattened into a single instancer (#2193).
                    // A single level keeps CreateArnoldInstancer, which also sets the per-instance
                    // primvars, the instancer visibility and the cryptomatte offset.
                    AtNode* instancerNode = instancer->CreateFlattenedArnoldInstancer(_delegate, id,
                        AtString((instancerId.GetString() + "_prototype_" + id.GetString() + "_instancer").c_str()));
                    if (instancerNode != nullptr)
                        _instancers.push_back(instancerNode);
                } else {
                    instancer->CreateArnoldInstancer(_delegate, id, _instancers);
                }
                const TfToken renderTag = sceneDelegate->GetRenderTag(id);
                float lightIntensity = AiNodeGetFlt(_light, str::intensity);
                // For instance of lights, we need to disable the prototype light
                // by setting its intensity to 0. The instancer can then have a user data
                // instance_intensity with the actual intensity value to use for each instance, 
                // and this will be applied to each instance
                const bool isMeshLight = AiNodeIs(_light, str::mesh_light);
                for (size_t i = 0; i < _instancers.size(); ++i) {
                    AiNodeSetPtr(_instancers[i], str::nodes, (i == 0) ? _light : _instancers[i - 1]);
                    _delegate->TrackRenderTag(_instancers[i], renderTag);
                    // The instancers are new: an instance_intensity on the one of a mesh light comes from
                    // its instance primvars (primvars:arnold:intensity), and replaces the prototype one.
                    // Its instancer isn't chained (see above), so it is the only node to check.
                    if (isMeshLight && AiNodeLookUpUserParameter(_instancers[i], str::instance_intensity) != nullptr)
                        continue;
                    AiNodeDeclare(_instancers[i], str::instance_intensity, "constant ARRAY FLOAT");
                    // If the instance array has a single element, it will be applied to all instances,
                    // which is what we need to do here for the light intensity
                    AiNodeSetArray(_instancers[i], str::instance_intensity, 
                        AiArrayConvert(1, 1, AI_TYPE_FLOAT, &lightIntensity));                
                }
                // Ensure the prototype light is hidden
                AiNodeSetFlt(_light, str::intensity, 0.f);
            }
        }

        if (AiNodeIs(_light, str::mesh_light)) {
            MeshLightState state;
            state.color = AiNodeGetRGB(_light, str::color);
            state.intensity = AiNodeGetFlt(_light, str::intensity);
            state.exposure = AiNodeGetFlt(_light, str::exposure);
            state.normalize = AiNodeGetBool(_light, str::normalize);
            state.colorLink = AiNodeGetLink(_light, str::color.c_str());
            const VtValue modeValue = sceneDelegate->GetLightParamValue(id, HdTokens->materialSyncMode);
            if (modeValue.IsHolding<TfToken>())
                state.materialSyncMode = modeValue.UncheckedGet<TfToken>();
            // Link the glow tint again, with the new color, unless the light now has a shader on its color: its
            // mesh will then link the shader to the glow tint
            if (glowTint && state.colorLink == nullptr) {
                AiNodeUnlink(glowTint, str::input2.c_str());
                AiNodeSetRGB(glowTint, str::input2, state.color.r, state.color.g, state.color.b);
                AiNodeLink(glowTint, str::color.c_str(), _light);
            }
            // The mesh applies its materialSyncMode with these parameters, it must be synced again when they
            // change. It isn't done on every sync, as syncing the mesh can dirty this light again.
            if (!_hasMeshLightState || !(state == _meshLightState)) {
                _meshLightState = state;
                _hasMeshLightState = true;
                _delegate->DirtyDependency(id);
            }
        }

        HdArnoldRenderDelegate::PathSetWithDirtyBits pathSet;
        if (!lightShaderPath.IsEmpty())
            pathSet.insert({lightShaderPath, HdLight::DirtyParams});
        // The light must be updated when one of its UsdLux light filters changes
        for (const SdfPath &lightFilterPath : lightFilterPaths)
            pathSet.insert({lightFilterPath, HdLight::DirtyParams});

        // Instanced lights are Sprims, and Hydra does not re-sync them when only their Point
        // Instancer animates - the instancer's prototype chain has no Rprim to carry the dirty
        // notification, so the light's Sync is never called again after the first frame and the
        // instanced lights stay frozen. Depend on the instancer here so that the render delegate
        // (HasPendingChanges) can re-dirty this light whenever the instancer changes, letting the
        // instanced lights animate. See issue #2641.
        if (!instancerId.IsEmpty())
            pathSet.insert({instancerId, HdLight::DirtyParams});

        // If we previously had node graph connected, we need to call TrackDependencies
        // even if our list is empty. This is needed to clear the previous dependencies
        if (_hasNodeGraphs || !pathSet.empty()) {
            _delegate->TrackDependencies(id, pathSet);
        }
        _hasNodeGraphs = !pathSet.empty();
    }

    if (*dirtyBits & HdLight::DirtyTransform) {
        param->Interrupt();
        // Sample the transform over the shutter interval, like the other primitives do, so that
        // the light gets motion keys. Otherwise a light moving with the camera is blurred.
        HdArnoldSetTransform(_light, sceneDelegate, id, param->GetShutterRange());
    }

    if (*dirtyBits & (DirtyParams | DirtyShadowParams | DirtyCollection)) {
        auto updateLightLinking = [&](TfToken& currentLink, const TfToken& linkName, bool isShadow) {
            auto linkValue = sceneDelegate->GetLightParamValue(id, linkName);
            // A light may not have a link value, in that case it illuminates everything.
            // Initialize with empty TfToken value and register light linking.
            const TfToken link = linkValue.IsHolding<TfToken>() ? linkValue.UncheckedGet<TfToken>() : TfToken{};
            if (currentLink != link) {
                param->Interrupt();
                // The empty link value only exists when creating the class, so link can never match emptyLink.
                if (currentLink != _tokens->emptyLink) {
                    _delegate->DeregisterLightLinking(currentLink, this, isShadow);
                }
                _delegate->RegisterLightLinking(link, this, isShadow);
                currentLink = link;
            }
        };
        updateLightLinking(_lightLink, UsdLuxTokens->lightLink, false);
        updateLightLinking(_shadowLink, UsdLuxTokens->shadowLink, true);
    }
    *dirtyBits = HdLight::Clean;
}

void HdArnoldGenericLight::SetupTexture(const VtValue& value)
{
    
    std::string path;
    if (value.IsHolding<SdfAssetPath>()) {
        const auto& assetPath = value.UncheckedGet<SdfAssetPath>();
        path = assetPath.GetResolvedPath();
        if (path.empty()) {
            path = assetPath.GetAssetPath();
        }
    }

    if (path.empty()) {
        // no texture to connect, let's delete the eventual previous texture
        if (_texture)    
            _delegate->DestroyArnoldNode(_texture);
        _texture = nullptr;        
        return;
    }

    std::string imageName(AiNodeGetName(_light));
    imageName += "/texture_file";

    if (_texture == nullptr)
        _texture = _delegate->CreateArnoldNode(str::image, AtString(imageName.c_str()));
    
    AiNodeSetStr(_texture, str::filename, AtString(path.c_str()));
    const auto* nentry = AiNodeGetNodeEntry(_light);
    if (AiNodeEntryGetNameAtString(nentry) == str::quad_light) {
        //Set mirror to false when usdlux version is at least 25.05
        AtNode* options = AiUniverseGetOptions(_delegate->GetUniverse());
        AiNodeSetBool(_texture, str::sflip, (AiNodeGetInt(options, str::usdlux_version) == 0));
    }
    AtRGB color = AiNodeGetRGB(_light, str::color);
    AiNodeSetRGB(_texture, str::multiply, color[0], color[1], color[2]);
    AiNodeResetParameter(_light, str::color);
    AiNodeLink(_texture, str::color, _light);
}

HdDirtyBits HdArnoldGenericLight::GetInitialDirtyBitsMask() const
{
    return HdLight::DirtyParams | HdLight::DirtyTransform;
}

AtNode* HdArnoldGenericLight::GetLightNode() const { return _light; }

} // namespace

namespace HdArnoldLight {

HdLight* CreatePointLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    // Special case for Hydra point lights. They can correspond to multiple arnold light types
    // (point, spot, photometric). So we give it an empty node type to defer the node creation
    // to the Sync function (where the actual type will be known)
    return new HdArnoldGenericLight(renderDelegate, id, AtString(), pointLightSync);
}

HdLight* CreateDistantLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::distant_light, distantLightSync);
}

HdLight* CreateDiskLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::disk_light, diskLightSync);
}

HdLight* CreateRectLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::quad_light, rectLightSync, true);
}

HdLight* CreateCylinderLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::cylinder_light, cylinderLightSync);
}
HdLight* CreateGeometryLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::mesh_light, geometryLightSync);
}

HdLight* CreateDomeLight(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id)
{
    return new HdArnoldGenericLight(renderDelegate, id, str::skydome_light, domeLightSync, true);
}

AtNode* GetLightNode(const HdLight* light)
{
    if (Ai_unlikely(light == nullptr))
        return nullptr;
    return static_cast<const HdArnoldGenericLight*>(light)->GetLightNode();
}

SdfPath ComputeLightShaders(HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate *renderDelegate, const SdfPath &id, const TfToken &attr, AtNode *light,
    std::vector<AtNode*> *nodeGraphFilters)
{
    // Get the value of the parameter on the light
    VtValue lightParamValue = sceneDelegate->GetLightParamValue(id, attr);
    // We might also be querying a mesh, in that case try to get the primvar (hydra2)
    if (lightParamValue.IsEmpty()) { // Try as a regular primvar
        const TfToken attrWoPrimvar =
            TfStringStartsWith(attr.GetString(), "primvars:") ? TfToken(attr.GetString().substr(9)) : attr;
        float time = 0;
        sceneDelegate->SamplePrimvar(id, attrWoPrimvar, 1, &time, &lightParamValue);
    }
    // get the sdf path for the light shader arnold node graph container
    SdfPath lightShaderPath;
    ArnoldUsdCheckForSdfPathValue(lightParamValue, [&](const SdfPath& p) { lightShaderPath = p; });

    AtNode *color = nullptr;
    std::vector<AtNode *> lightFilters;
    if (!lightShaderPath.IsEmpty()) {
        HdArnoldNodeGraph *nodeGraph = HdArnoldNodeGraph::GetNodeGraph(&sceneDelegate->GetRenderIndex(), lightShaderPath, renderDelegate);
        if (nodeGraph) {
            color = nodeGraph->GetOrCreateTerminal(sceneDelegate, str::t_color);
            if (color) {
                // Only certain types of light can be linked
                if (AiNodeIs(light, str::skydome_light) ||
                        AiNodeIs(light, str::quad_light) ||
                        AiNodeIs(light, str::mesh_light)) {
                    AiNodeLink(color, str::color, light);
                } else {
                    AiMsgWarning("%s : Cannot connect shader to light's color for \"%s\"", AiNodeGetName(light), AiNodeEntryGetName(AiNodeGetNodeEntry(light)));
                }
            } 
            
            lightFilters = nodeGraph->GetOrCreateTerminals(sceneDelegate, _tokens->filtersArray);
        }
    }

    if (nodeGraphFilters)
        nodeGraphFilters->insert(nodeGraphFilters->end(), lightFilters.begin(), lightFilters.end());
    else
        SetLightFilters(light, GetLightFilterNames(lightFilters), renderDelegate);
    return lightShaderPath;
}

std::vector<AtNode*> ComputeUsdLuxLightFilters(HdSceneDelegate* sceneDelegate, HdArnoldRenderDelegate *renderDelegate,
    const SdfPath &id, SdfPathVector *filterPaths)
{
    // UsdLux light filters : the light:filters relationship is exposed by Hydra 2 as the "filters"
    // entry of the light. Each target is a LightFilter prim, translated as a node graph with a "lightFilter" terminal.
    std::vector<AtNode*> lightFilters;
    const VtValue filtersValue = sceneDelegate->GetLightParamValue(id, HdTokens->filters);
    if (!filtersValue.IsHolding<SdfPathVector>())
        return lightFilters;

    for (const SdfPath &filterPath : filtersValue.UncheckedGet<SdfPathVector>()) {
        if (filterPaths)
            filterPaths->push_back(filterPath);
        HdArnoldNodeGraph *filterGraph = HdArnoldNodeGraph::GetNodeGraph(&sceneDelegate->GetRenderIndex(), filterPath, renderDelegate);
        if (filterGraph) {
            AtNode *filterNode = filterGraph->GetOrCreateTerminal(sceneDelegate, HdMaterialTerminalTokens->lightFilter);
            if (filterNode)
                lightFilters.push_back(filterNode);
        }
    }
    return lightFilters;
}

VtArray<std::string> GetLightFilterNames(const std::vector<AtNode*> &filters)
{
    VtArray<std::string> filterNames;
    filterNames.reserve(filters.size());
    for (const AtNode *node : filters) {
        filterNames.push_back(AiNodeGetName(node));
    }
    return filterNames;
}

void SetLightFilters(AtNode *light, const VtArray<std::string> &filterNames, HdArnoldRenderDelegate *renderDelegate)
{
    if (filterNames.empty())
        return;
    // Here we use HdArnoldSetParameter instead of AiNodeSetArray because it will defer connecting the filters
    // to the ProcessConnection method which happens later in the process. This is how the procedural behaves.
    HdArnoldSetParameter(light, AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(light), str::filters), VtValue(filterNames), renderDelegate);
}

} // namespace HdArnoldLight

PXR_NAMESPACE_CLOSE_SCOPE
