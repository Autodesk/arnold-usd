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
#include "render_pass.h"

#include <pxr/base/tf/envSetting.h>
#include <pxr/base/tf/staticTokens.h>

#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>

#include <pxr/imaging/hd/renderPassState.h>

#include <algorithm>

#include <common_utils.h>
#include <constant_strings.h>

#include "camera.h"
#include "config.h"
#include "nodes/nodes.h"
#include "utils.h"
#include "rendersettings_utils.h"
#include "render_settings.h"
#include <regex>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <iomanip>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    (color)
    (depth)
    ((aovSetting, "arnold:"))
    ((aovSettingFilter, "arnold:filter"))
    ((arnoldFormat, "arnold:format"))
    ((aovDriverFormat, "driver:parameters:aov:format"))
    ((aovDriverName, "driver:parameters:aov:name"))
    ((tolerance, "arnold:layer_tolerance"))
    ((enableFiltering, "arnold:layer_enable_filtering"))
    ((halfPrecision, "arnold:layer_half_precision"))
    ((compression, "arnold:driver_exr:compression"))
    (sourceName)
    (sourceType)
    (dataType)
    (raw)
    (lpe)
    (primvar)
    ((_bool, "bool"))
    ((_int, "int"))
    (int64)
    ((_float, "float"))
    ((_double, "double"))
    ((_string, "string"))
    (token)
    (asset)
    (half2) (float2) (double2)
    (int3) (half3) (float3) (double3)
    (point3f) (point3d) (normal3f) (normal3d) (vector3f) (vector3d)
    (color3f) (color3d)
    (color4f) (color4d)
    (texCoord2f) (texCoord3f)
    (int4) (half4) (float4) (double4)
    (quath) (quatf) (quatd)
    // Additional entries from "Format" on Render Var LOP
    (color2f)
    (half) (float16)
    (color2h) (color3h) (color4h)
    (u8) (uint8)
    (color2u8) (color3u8) (color4u8)
    (i8) (int8)
    (color2i8) (color3i8) (color4i8)
    (int2)
    (uint) (uint2) (uint3) (uint4)
);
// clang-format on

TF_DEFINE_ENV_SETTING(HDARNOLD_default_filter, "box_filter", "Default filter type for RenderVars.");
TF_DEFINE_ENV_SETTING(HDARNOLD_default_filter_attributes, "", "Default filter attributes for RenderVars.");

#ifdef HYDRA_NORMALIZE_DEPTH
    static const char* _depthOutputValue = "P VECTOR";
#else
    static const char* _depthOutputValue = "Z FLOAT";
#endif

namespace {

template <typename T>
T _GetOptionalSetting(
    const decltype(HdRenderPassAovBinding::aovSettings)& settings, const TfToken& settingName, const T& defaultValue)
{
    const auto it = settings.find(settingName);
    if (it == settings.end()) {
        return defaultValue;
    }
    return it->second.IsHolding<T>() ? it->second.UncheckedGet<T>() : defaultValue;
}

const TfToken _GetTokenFromHdFormat(HdFormat format)
{
    switch (format) {
        case HdFormatUNorm8:
            return _tokens->uint8;
        case HdFormatUNorm8Vec2:
            return _tokens->color2u8;
        case HdFormatUNorm8Vec3:
            return _tokens->color3u8;
        case HdFormatUNorm8Vec4:
            return _tokens->color4u8;
        case HdFormatSNorm8:
            return _tokens->int8;
        case HdFormatSNorm8Vec2:
            return _tokens->color2i8;
        case HdFormatSNorm8Vec3:
            return _tokens->color3i8;
        case HdFormatSNorm8Vec4:
            return _tokens->color4i8;
        case HdFormatFloat16:
            return _tokens->half;
        case HdFormatFloat16Vec2:
            return _tokens->half2;
        case HdFormatFloat16Vec3:
            return _tokens->half3;
        case HdFormatFloat16Vec4:
            return _tokens->half4;
        case HdFormatFloat32:
            return _tokens->_float;
        case HdFormatFloat32Vec2:
            return _tokens->float2;
        case HdFormatFloat32Vec3:
            // We prefer RGB aovs instead of AI_TYPE_VECTOR.
            return _tokens->color3f;
        case HdFormatFloat32Vec4:
            return _tokens->float4;
        case HdFormatInt32:
            return _tokens->_int;
        case HdFormatInt32Vec2:
            return _tokens->int2;
        case HdFormatInt32Vec3:
            return _tokens->int3;
        case HdFormatInt32Vec4:
            return _tokens->int4;
        default:
            return _tokens->color4f;
    }
}

const TfToken _GetTokenFromRenderBufferType(const HdRenderBuffer* buffer)
{
    // Use a wide type to make sure all components are set.
    if (Ai_unlikely(buffer == nullptr)) {
        return _tokens->color4f;
    }
    return _GetTokenFromHdFormat(buffer->GetFormat());
}

CameraUtilFraming _GetFraming(const HdRenderPassStateSharedPtr& renderPassState)
{
    const auto& framing = renderPassState->GetFraming();
    if (framing.IsValid()) {
        return framing;
    } else {
        // For applications that use the old viewport API instead of
        // the new camera framing API.
        const auto& viewport = renderPassState->GetViewport();
        const auto viewportRect = GfRect2i(
            GfVec2i(int(viewport[0]), int(viewport[1])), 
            int(viewport[2]), int(viewport[3])
        );
        return CameraUtilFraming(viewportRect);
    }
}

void _ReadNodeParameters(AtNode* node, const TfToken& prefix, const HdAovSettingsMap& settings,
    HdArnoldRenderDelegate *renderDelegate)
{
    const AtNodeEntry* nodeEntry = AiNodeGetNodeEntry(node);
    for (const auto& setting : settings) {
        if (TfStringStartsWith(setting.first, prefix)) {
            const AtString parameterName(setting.first.GetText() + prefix.size());
            // name is special in arnold
            if (parameterName == str::name) {
                continue;
            }
            const auto* paramEntry = AiNodeEntryLookUpParameter(nodeEntry, parameterName);
            if (paramEntry != nullptr) {
                HdArnoldSetParameter(node, paramEntry, setting.second, renderDelegate);
            }
        }
    }
};

// The filters of the AOV bindings are recreated on every rebuild of the outputs, while the filters of the delegate
// render products and of their RenderVars are only recreated when the products change. They use distinct name
// prefixes so a binding filter can never be given the name of a product filter that is still alive:
// FindOrCreateArnoldNode would return the product filter, and _ClearRenderBuffers would then destroy it while the
// product still references it.
AtNode* _CreateFilter(
    HdArnoldRenderDelegate* renderDelegate, const HdAovSettingsMap& aovSettings, int filterIndex,
    const char* namePrefix = "HdArnoldRenderPass_filter")
{
    // We need to make sure that it's holding a string, then try to create it to make sure
    // it's a node type supported by Arnold.
    const auto filterType = _GetOptionalSetting(aovSettings, _tokens->aovSettingFilter, std::string{});
    if (filterType.empty()) {
        return nullptr;
    }
    const auto filterNameStr =
        renderDelegate->GetLocalNodeName(AtString{TfStringPrintf("%s_%d", namePrefix, filterIndex).c_str()});

    AtNode* filter = renderDelegate->FindOrCreateArnoldNode(AtString(filterType.c_str()), filterNameStr);
    if (filter == nullptr) {
        return nullptr;
    }
    
    // We are first checking for the filter parameters prefixed with "arnold:", then doing a second
    // loop to check for "arnold:filter_type:" prefixed parameters. The reason for two loops is
    // we want the second version to overwrite the first one, and with unordered_map, we are not
    // getting any sort of ordering.
    _ReadNodeParameters(filter, _tokens->aovSetting, aovSettings, renderDelegate);
    _ReadNodeParameters(
        filter, TfToken{TfStringPrintf("%s%s:", _tokens->aovSetting.GetText(), filterType.c_str())}, aovSettings, 
        renderDelegate);
    return filter;
}

void _DisableBlendOpacity(AtNode* node)
{
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), str::blend_opacity) != nullptr) {
        AiNodeSetBool(node, str::blend_opacity, false);
    }
}

const std::string _CreateAOV(
    HdArnoldRenderDelegate* renderDelegate, const ArnoldAOVTypes& arnoldTypes, const std::string& name,
    const TfToken& sourceType, const std::string& sourceName, AtNode*& writer, AtNode*& reader,
    std::vector<AtString>& lightPathExpressions, std::vector<AtNode*>& aovShaders)
{
    if (sourceType == _tokens->lpe) {
        // We have to add the light path expression to the outputs node in the format of:
        // "aov_name lpe" like "beauty C.*"
        lightPathExpressions.emplace_back(TfStringPrintf("%s %s", name.c_str(), sourceName.c_str()).c_str());
        return name;
    } else if (sourceType == _tokens->primvar) {
        const AtString writerName = renderDelegate->GetLocalNodeName(
            AtString{TfStringPrintf("HdArnoldRenderPass_aov_writer_%s", name.c_str()).c_str()});
        const AtString readerName = renderDelegate->GetLocalNodeName(
            AtString{TfStringPrintf("HdArnoldRenderPass_aov_reader_%s", name.c_str()).c_str()});

        // We need to add a aov write shader to the list of aov_shaders on the options node. Each
        // of this shader will be executed on every surface.
        writer = renderDelegate->FindOrCreateArnoldNode(arnoldTypes.aovWrite, writerName);
        if (sourceName == "st" || sourceName == "uv") { // st and uv are written to the built-in UV
            reader = renderDelegate->FindOrCreateArnoldNode(str::utility, readerName);
            AiNodeSetStr(reader, str::color_mode, str::uv);
            AiNodeSetStr(reader, str::shade_mode, str::flat);
        } else {
            reader = renderDelegate->FindOrCreateArnoldNode(arnoldTypes.userData, readerName);
            AiNodeSetStr(reader, str::attribute, AtString(sourceName.c_str()));
        }
        
        AiNodeSetStr(writer, str::aov_name, AtString(name.c_str()));
        _DisableBlendOpacity(writer);
        AiNodeLink(reader, str::aov_input, writer);
        // Note: do NOT push `writer` into aovShaders here. The sole caller (the
        // custom-product rebuild path) iterates _customProducts after this loop
        // and already pushes every non-null renderVar.writer to aovShaders. The
        // previous in-helper push caused every primvar RenderVar's writer to be
        // listed twice on the options node's aov_shaders array.
        return name;
    } else {
        return sourceName;
    }
}

} // namespace

namespace {

// Replace frame tokens in filenames with the current frame value. This is based on 
// the format supported by Houdini's husk command (#2569)
// Supported tokens:
//   - $F, $FF, $F4:     current frame (plain, 2-digit padding, N-digit padding)
//   - <F>, <FF>, <F4>:  frame UDIM style
//   - %d, %g, %04d:     frame printf style
static std::string ResolveFilenameTokens(const std::string &in, float frameF)
{
    if (in.find('$') == std::string::npos && in.find('<') == std::string::npos && in.find('%') == std::string::npos)
        return in;

    const int frame = static_cast<int>(std::lround(frameF));
    std::string out = in;

    // Highest padding width of a frame token, the width is read from the stage.
    // Static so that the lambda below uses it without a capture, which MSVC requires.
    static constexpr unsigned int maxWidth = 32;
    auto parseWidth = [](const std::string& digits) -> int {
        unsigned int width = maxWidth;
        ArnoldUsdParseUnsigned(digits, maxWidth, width);
        return static_cast<int>(width);
    };
    auto formatInt = [&](int value, int width) {
        std::ostringstream ss;
        if (width > 0)
            ss << std::setw(width) << std::setfill('0') << value;
        else
            ss << value;
        return ss.str();
    };

    // Handle $F<num> (e.g. $F4) and $F repeated (e.g. $FF)
    {
        std::regex re_dollar_F_num("\\$F(\\d+)");
        std::smatch m;
        std::string tmp = out;
        out.clear();
        std::string::const_iterator searchStart(tmp.cbegin());
        while (std::regex_search(searchStart, tmp.cend(), m, re_dollar_F_num)) {
            out.append(m.prefix().first, m.prefix().second);
            int w = parseWidth(m[1].str());
            out += formatInt(frame, w);
            searchStart = m.suffix().first;
        }
        out.append(searchStart, tmp.cend());
    }

    // Handle $F repeated like $FF, $FFF etc.
    {
        std::regex re_dollar_Fs("\\$F{2,}");
        std::smatch m2;
        std::string tmp2 = out;
        out.clear();
        std::string::const_iterator searchStart2(tmp2.cbegin());
        while (std::regex_search(searchStart2, tmp2.cend(), m2, re_dollar_Fs)) {
            out.append(m2.prefix().first, m2.prefix().second);
            int w = std::min(static_cast<int>(m2.str().size() - 1), static_cast<int>(maxWidth));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%0*d", w, frame);
            out += buf;
            searchStart2 = m2.suffix().first;
        }
        out.append(searchStart2, tmp2.cend());
    }

    // Single $F -> plain integer
    {
        std::regex re_dollar_F("\\$F(?![0-9F])");
        out = std::regex_replace(out, re_dollar_F, formatInt(frame, 0));
    }

    // Angle bracket style <F>, <FF>, <F4>
    {
        std::regex re_angle_num("<F(\\d+)>");
        std::smatch m;
        std::string tmp = out;
        out.clear();
        std::string::const_iterator searchStart(tmp.cbegin());
        while (std::regex_search(searchStart, tmp.cend(), m, re_angle_num)) {
            out.append(m.prefix().first, m.prefix().second);
            int w = parseWidth(m[1].str());
            out += formatInt(frame, w);
            searchStart = m.suffix().first;
        }
        out.append(searchStart, tmp.cend());

        std::regex re_angle_fs("<F{2,}>");
        std::smatch m3;
        std::string tmp3 = out;
        out.clear();
        std::string::const_iterator searchStart3(tmp3.cbegin());
        while (std::regex_search(searchStart3, tmp3.cend(), m3, re_angle_fs)) {
            out.append(m3.prefix().first, m3.prefix().second);
            int w = std::min(static_cast<int>(m3.str().size() - 2), static_cast<int>(maxWidth));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%0*d", w, frame);
            out += buf;
            searchStart3 = m3.suffix().first;
        }
        out.append(searchStart3, tmp3.cend());

        std::regex re_angle_F("<F>");
        out = std::regex_replace(out, re_angle_F, formatInt(frame, 0));
    }
    
    // printf style: %04d, %d, %g
    {
        std::regex re_printf("%(0?)(\\d*)[dg]");
        std::smatch m;
        std::string tmp = out;
        out.clear();
        std::string::const_iterator searchStart(tmp.cbegin());
        while (std::regex_search(searchStart, tmp.cend(), m, re_printf)) {
            out.append(m.prefix().first, m.prefix().second);
            // The format is rebuilt from its parts, with the width capped
            const bool zeroPadding = m[1].length() > 0;
            const int width = m[2].length() > 0 ? parseWidth(m[2].str()) : 0;
            char buf[128] = {0};
            if (m[0].str().back() == 'g') {
                double frameD = static_cast<double>(frameF);
                std::snprintf(buf, sizeof(buf), zeroPadding ? "%0*g" : "%*g", width, frameD);
            } else {
                // assume integer
                std::snprintf(buf, sizeof(buf), zeroPadding ? "%0*d" : "%*d", width, frame);
            }
            out += buf;
            searchStart = m.suffix().first;
        }
        out.append(searchStart, tmp.cend());
    }

    return out;
}

} // namespace

HdArnoldRenderPass::HdArnoldRenderPass(
    HdArnoldRenderDelegate* renderDelegate, HdRenderIndex* index, const HdRprimCollection& collection)
    : HdRenderPass(index, collection),
      _renderDelegate(renderDelegate)
{
    auto* universe = _renderDelegate->GetUniverse();
    _camera = _renderDelegate->CreateArnoldNode(str::persp_camera, 
        _renderDelegate->GetLocalNodeName(str::renderPassCamera));
    AiNodeSetPtr(AiUniverseGetOptions(universe), str::camera, _camera);
    const auto defaultFilter = TfGetEnvSetting(HDARNOLD_default_filter);
    AtString filterStr(defaultFilter.c_str());
    
    // In case the defaultFilter string is an invalid filter type.
    const AtNodeEntry *filterEntry = AiNodeEntryLookUp(filterStr);
    if (filterEntry == nullptr || AiNodeEntryGetType(filterEntry) != AI_NODE_FILTER)
        filterStr = str::box_filter;

    const auto defaultFilterAttributes = TfGetEnvSetting(HDARNOLD_default_filter_attributes);
    _defaultFilter = _renderDelegate->CreateArnoldNode(filterStr,
        _renderDelegate->GetLocalNodeName(str::renderPassFilter));
    
    if (!defaultFilterAttributes.empty()) {
        AiNodeSetAttributes(_defaultFilter, defaultFilterAttributes.c_str());
    }
    _closestFilter = _renderDelegate->CreateArnoldNode(str::closest_filter,
        _renderDelegate->GetLocalNodeName(str::renderPassClosestFilter));
    
    _mainDriver = _renderDelegate->CreateArnoldNode(str::HdArnoldDriverMain,
        _renderDelegate->GetLocalNodeName(str::renderPassMainDriver));
    _primIdWriter = _renderDelegate->CreateArnoldNode(str::aov_write_int,
        _renderDelegate->GetLocalNodeName(str::renderPassPrimIdWriter));
    
    AiNodeSetStr(_primIdWriter, str::aov_name, str::hydraPrimId);
    _primIdReader = _renderDelegate->CreateArnoldNode(str::user_data_int,
        _renderDelegate->GetLocalNodeName(str::renderPassPrimIdReader));
    
    AiNodeSetStr(_primIdReader, str::attribute, str::hydraPrimId);
    AiNodeLink(_primIdReader, str::aov_input, _primIdWriter);

    
    const auto& config = HdArnoldConfig::GetInstance();
    AiNodeSetFlt(_camera, str::shutter_start, config.shutter_start);
    AiNodeSetFlt(_camera, str::shutter_end, config.shutter_end);
}

HdArnoldRenderPass::~HdArnoldRenderPass()
{
    auto* renderParam = reinterpret_cast<HdArnoldRenderParam*>(_renderDelegate->GetRenderParam());
    renderParam->Interrupt();
    // The outputs AiGetRenderOutput reads from go away with this pass.
    renderParam->ResetViewportUpdate();
    // The constructor wrote `_camera` into the universe options' camera slot.
    // If we destroy `_camera` without clearing that slot, the universe is left
    // holding a dangling pointer that subsequent code (other render passes,
    // delegate teardown) may dereference. Clear it first when it still matches.
    if (AtNode* universeOptions = AiUniverseGetOptions(_renderDelegate->GetUniverse())) {
        if (static_cast<AtNode*>(AiNodeGetPtr(universeOptions, str::camera)) == _camera) {
            AiNodeSetPtr(universeOptions, str::camera, nullptr);
        }
    }
    _renderDelegate->DestroyArnoldNode(_camera);
    _renderDelegate->DestroyArnoldNode(_defaultFilter);
    _renderDelegate->DestroyArnoldNode(_closestFilter);
    _renderDelegate->DestroyArnoldNode(_mainDriver);
    _renderDelegate->DestroyArnoldNode(_primIdWriter);
    _renderDelegate->DestroyArnoldNode(_primIdReader);
    
    for (auto& customProduct : _customProducts) {
        if (customProduct.driver != nullptr) {
            _renderDelegate->DestroyArnoldNode(customProduct.driver);
        }
        if (customProduct.filter != nullptr) {
            _renderDelegate->DestroyArnoldNode(customProduct.filter);
        }
        for (auto& renderVar : customProduct.renderVars) {
            if (renderVar.writer != nullptr) {
                _renderDelegate->DestroyArnoldNode(renderVar.writer);
            }
            if (renderVar.reader != nullptr) {
                _renderDelegate->DestroyArnoldNode(renderVar.reader);
            }
            if (renderVar.filter != nullptr) {
                _renderDelegate->DestroyArnoldNode(renderVar.filter);
            }
        }
    }
    _ClearRenderBuffers();
}

void HdArnoldRenderPass::_UpdateStatsCamera(const HdRenderPassStateSharedPtr& renderPassState)
{
    // Stats only: reported through GetRenderStats() for the EXR headers written by husk.
    // The headers follow Houdini's coordinate system convention so tools that read them
    // (e.g. Houdini's ML gsplat preprocessing) work unchanged: camera space looks down +Z,
    // whereas Hydra's view matrix looks down -Z, and the z column of worldToNDC is the
    // camera depth measured from the near plane instead of Hydra's clip-space depth.
    // TODO: in framing mode projMtx only covers the data window, not the display window, so
    // world_to_screen is offset (see #2819).
    const GfMatrix4d projMtx = renderPassState->GetProjectionMatrix();
    const GfMatrix4d viewMtx = renderPassState->GetWorldToViewMatrix();
    const auto* camera = reinterpret_cast<const HdArnoldCamera*>(renderPassState->GetCamera());

    double clipNear = 0.0;
    double clipFar = 0.0;
    if (camera) {
        const GfRange1f clipRange = camera->GetClippingRange();
        clipNear = static_cast<double>(clipRange.GetMin());
        clipFar = static_cast<double>(clipRange.GetMax());
    } else if (projMtx[2][3] != 0.0) {
        // Owned camera, perspective: recover the clipping range from the projection matrix.
        clipNear = projMtx[3][2] / (projMtx[2][2] - 1.0);
        clipFar = projMtx[3][2] / (projMtx[2][2] + 1.0);
    } else if (projMtx[2][2] != 0.0) {
        // Owned camera, orthographic.
        clipNear = (projMtx[3][2] + 1.0) / projMtx[2][2];
        clipFar = (projMtx[3][2] - 1.0) / projMtx[2][2];
    }

    GfMatrix4d zFlip(1.0);
    zFlip[2][2] = -1.0;
    const GfMatrix4d worldToCamera = viewMtx * zFlip;
    GfMatrix4d worldToNDC = viewMtx * projMtx;
    for (int row = 0; row < 4; ++row) {
        worldToNDC[row][2] = worldToCamera[row][2];
    }
    worldToNDC[3][2] -= clipNear;
    _renderDelegate->SetStatsCamera(worldToCamera, worldToNDC, clipNear, clipFar);
}

void HdArnoldRenderPass::_Execute(const HdRenderPassStateSharedPtr& renderPassState, const TfTokenVector& renderTags)
{
    HdArnoldRenderParam* renderParam = reinterpret_cast<HdArnoldRenderParam*>(_renderDelegate->GetRenderParam());
#if PXR_VERSION >= 2308
    // _GetHydraRenderSettingsPrim and HdArnoldRenderSettings (the Bprim
    // subclass used below) are only available when building against USD 23.08+.
    // Without this guard the call below fails to compile on older USD because
    // the declaration in the header is itself gated on PXR_VERSION >= 2308.
    if (_renderDelegate->IsUsingHydraRenderSettings()) {
        // If we are using the hydra render settings, we let the render settings prim handle the conversion.
        // We need to provide a camera pas
        const HdArnoldRenderSettings* renderSettings = _GetHydraRenderSettingsPrim();
        if (renderSettings) {
            bool hasPendingChanges = _renderDelegate->HasPendingChanges(
                GetRenderIndex(), renderSettings->GetHydraCameraPath(), renderSettings->GetHydraCameraShutter());

            // If we still have pending Hydra changes, we don't want to start / update the render just yet,
            // as we'll receive shortly another sync. In particular in the case of batch renders, this prevents
            // from rendering the final scene #2154
            const auto renderStatus =
                hasPendingChanges ? HdArnoldRenderParam::Status::Converging : renderParam->UpdateRender();
            _isConverged = renderStatus != HdArnoldRenderParam::Status::Converging;
            for (const HdRenderPassAovBinding& aovBinding : renderPassState->GetAovBindings()) {
                // Assuming we created the render buffers, we want to mark them converged if the render has finished.
                // This is the way to communicate to the render delegate user that the render is done.
                // TODO When batch rendering we could potentially avoid to allocate those buffers ? since they won't be used
                HdArnoldRenderBuffer* renderBuffer = static_cast<HdArnoldRenderBuffer*>(
                    GetRenderIndex()->GetBprim(HdPrimTypeTokens->renderBuffer, aovBinding.renderBufferId));
                if (renderBuffer)
                    renderBuffer->SetConverged(_isConverged);
            }
            _UpdateStatsCamera(renderPassState);
            return;
        }
        // We couldn't use the render settings, we fall back to the original code
    }
#endif

    if (_renderDelegate->SetRenderTags(renderTags)) {
        // Render tags have changed, let's iterate through all the nodes
        // in order to update their "disabled" status
        renderParam->Interrupt();
        AtNodeIterator* nodeIter = AiUniverseGetNodeIterator(_renderDelegate->GetUniverse(), AI_NODE_SHAPE | AI_NODE_LIGHT);
        while (!AiNodeIteratorFinished(nodeIter))
        {
            AtNode *node = AiNodeIteratorGetNext(nodeIter);
            if (!AiNodeLookUpUserParameter(node, str::usd_purpose))
                continue;
            AtString purpose = AiNodeGetStr(node, str::usd_purpose);
            if (!purpose.empty()) {
                AiNodeSetDisabled(node, !_renderDelegate->IsVisibleRenderTag(TfToken(purpose.c_str())));
            }
        }        
        AiNodeIteratorDestroy(nodeIter);
    }

    AtNode *options = AiUniverseGetOptions(_renderDelegate->GetUniverse());
    bool isOrtho = false;
    const auto* currentUniverseCamera =
        static_cast<const AtNode*>(AiNodeGetPtr(options, str::camera));
    const auto* camera = reinterpret_cast<const HdArnoldCamera*>(renderPassState->GetCamera());
    const SdfPath cameraId = camera ? camera->GetId() : SdfPath();
    const auto useOwnedCamera = camera == nullptr;
    AtNode* currentCamera = nullptr;
    // If camera is nullptr from the render pass state, we are using a camera created by the renderpass.
    if (useOwnedCamera) {
        currentCamera = _camera;
        if (currentUniverseCamera != _camera) {
            renderParam->Interrupt();
            AiNodeSetPtr(options, str::camera, _camera);
        }
    } else {
        currentCamera = camera->GetCamera();
        if (currentUniverseCamera != currentCamera) {
            renderParam->Interrupt();
            AiNodeSetPtr(options, str::camera, currentCamera);
        }
        // TODO: We should test the type of the arnold camera instead ?
        isOrtho =  camera->GetProjection() == HdCamera::Projection::Orthographic;
    }

    const auto projMtx = renderPassState->GetProjectionMatrix();
    const auto viewMtx = renderPassState->GetWorldToViewMatrix();
    _UpdateStatsCamera(renderPassState);
    if (projMtx != _projMtx || viewMtx != _viewMtx) {
        _projMtx = projMtx;
        _viewMtx = viewMtx;
        renderParam->Interrupt(true, false);
        auto* mainDriverData = static_cast<DriverMainData*>(AiNodeGetLocalData(_mainDriver));
        if (mainDriverData != nullptr) {
            mainDriverData->projMtx = GfMatrix4f{_projMtx};
            mainDriverData->viewMtx = GfMatrix4f{_viewMtx};
        } else {
            AtMatrix projMtx; 
            ConvertValue(projMtx, _projMtx);
            AiNodeSetMatrix(_mainDriver, str::projMtx, projMtx);
            AtMatrix viewMtx;
            ConvertValue(viewMtx, _viewMtx);
            AiNodeSetMatrix(_mainDriver, str::viewMtx, viewMtx);
        }

        // TODO: in framing mode, the ortho screen window should come from the unframed camera projection, as
        // Arnold maps it onto the display window and not onto the data window (see #2819).
        if (currentCamera && isOrtho) {  // TODO do it once, if proj or size has changed
            GfVec4f screen = HdArnoldCamera::GetScreenWindowFromOrthoProjection(projMtx);
            AiNodeSetVec2(currentCamera, str::screen_window_min, screen[0], screen[1]);
            AiNodeSetVec2(currentCamera, str::screen_window_max, screen[2], screen[3]);
        }

        if (useOwnedCamera) {
            // TODO: in framing mode _projMtx is framed (it maps the data window), while Arnold applies the display
            // window itself, so this fov is only right when both windows have the same size (see #2819).
            const auto fov = static_cast<float>(GfRadiansToDegrees(atan(1.0 / _projMtx[0][0]) * 2.0));
            AiNodeSetFlt(_camera, str::fov, fov);
            AtMatrix invViewMtx;
            ConvertValue(invViewMtx, _viewMtx.GetInverse());
            AiNodeSetMatrix(_camera, str::matrix, invViewMtx);
        }
    }

    CameraUtilFraming newFraming = _GetFraming(renderPassState);
    GfVec2i delegateResolution = _renderDelegate->GetResolution();

    GfVec4f windowNDC = _renderDelegate->GetWindowNDC();
    float pixelAspectRatio = _renderDelegate->GetPixelAspectRatio();
    // check if we have a non-default window
    bool hasWindowNDC = (!GfIsClose(windowNDC[0], 0.0f, AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[1], 0.0f, AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[2], 1.0f, AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[3], 1.0f, AI_EPSILON));

    // "Framing mode": the host sends a CameraUtilFraming whose display window differs from its data window
    // (film translate, pan/zoom, overscan, render region...), or whose display window is offset from the buffer
    // origin. Only then the display window positions the film and the data window is the part of the host's
    // render buffers that gets filled. In every other case (no framing, display window == data window at the
    // origin, render settings resolution, dataWindowNDC) the code below behaves as it always did, which keeps
    // Houdini and husk unchanged.
    // A host framing combined with a render settings dataWindowNDC is not supported, the windowNDC path wins.
    const CameraUtilFraming& hostFraming = renderPassState->GetFraming();
    const bool useFraming = hostFraming.IsValid() && delegateResolution[0] <= 0 && delegateResolution[1] <= 0 &&
        !hasWindowNDC &&
        hostFraming.displayWindow.GetSize()[0] >= 0.5 && hostFraming.displayWindow.GetSize()[1] >= 0.5 &&
        (GfRange2f(
             GfVec2f(hostFraming.dataWindow.GetMin()),
             GfVec2f(hostFraming.dataWindow.GetMax() + GfVec2i(1, 1))) != hostFraming.displayWindow ||
         // Display window == data window but away from the buffer origin (e.g. usdview cropping to the camera
         // viewport): the region and the buffer position still have to be offset.
         hostFraming.displayWindow.GetMin() != GfVec2f(0.0f, 0.0f));
    // The display window origin in framing mode, Arnold's pixel (0, 0) is located there.
    GfVec2i displayMin(0, 0);

    int width = static_cast<int>(newFraming.displayWindow.GetSize()[0]);
    int height = static_cast<int>(newFraming.displayWindow.GetSize()[1]);
    if (useFraming) {
        // Same rounding for the origin and the size, the display window can have a fractional origin.
        displayMin = GfVec2i(
            static_cast<int>(std::round(newFraming.displayWindow.GetMin()[0])),
            static_cast<int>(std::round(newFraming.displayWindow.GetMin()[1])));
        width = static_cast<int>(std::round(newFraming.displayWindow.GetSize()[0]));
        height = static_cast<int>(std::round(newFraming.displayWindow.GetSize()[1]));
        // The host framing's pixel aspect ratio multiplies the render settings one.
        pixelAspectRatio *= newFraming.pixelAspectRatio;
    }

    // Like Storm, conform the scene camera to the display window with the render pass window policy whenever the
    // host sends a framing, also when the display window is the data window (usdview without "crop to camera
    // viewport"). Houdini never sends a framing and uses its own conform policy, a render settings resolution
    // or dataWindowNDC keep today's behavior, the camera matching its horizontal aperture across xres (#2819).
    // The pixel aspect ratio only counts in framing mode, as it's only given to Arnold there.
    const bool conformToHost = hostFraming.IsValid() && delegateResolution[0] <= 0 && delegateResolution[1] <= 0 &&
        !hasWindowNDC && newFraming.displayWindow.GetSize()[0] > 0.f && newFraming.displayWindow.GetSize()[1] > 0.f;
    auto* hostCamera = const_cast<HdArnoldCamera*>(camera);
    if (_conformedCameraId != cameraId && !_conformedCameraId.IsEmpty()) {
        // The previous camera may still be used without a framing, give it its own screen window back.
        if (auto* previousCamera = dynamic_cast<HdArnoldCamera*>(
                GetRenderIndex()->GetSprim(HdPrimTypeTokens->camera, _conformedCameraId))) {
            previousCamera->SetHostConform(false, CameraUtilFit, 1.0, renderParam);
        }
    }
    if (hostCamera != nullptr) {
        const double displayAspect = conformToHost ? (useFraming ? newFraming.pixelAspectRatio : 1.0) *
                                                         newFraming.displayWindow.GetSize()[0] /
                                                         newFraming.displayWindow.GetSize()[1]
                                                   : 1.0;
        hostCamera->SetHostConform(conformToHost, renderPassState->GetWindowPolicy(), displayAspect, renderParam);
    }
    _conformedCameraId = (hostCamera != nullptr && conformToHost) ? cameraId : SdfPath();

    int framingWidth = width;
    int framingHeight = height;
    if (delegateResolution[0] > 0 && delegateResolution[1] > 0 && 
        (delegateResolution[0] != width || delegateResolution[1] != height)) {

        // If a resolution is provided through the render settings, we use
        // that instead of the viewport.
        width = delegateResolution[0];
        height = delegateResolution[1];
        newFraming = CameraUtilFraming(GfRect2i(
            GfVec2i(0, 0), width, height));
    }

    // We are checking if the current aov bindings match the ones we already created, if not,
    // then rebuild the driver setup. This has to happen before anything reads _renderBuffers:
    // hydra owns the buffers and destroys them when the bindings change, and we only hold raw
    // pointers to them.
    HdRenderPassAovBindingVector aovBindings = renderPassState->GetAovBindings();
    // These buffers are not supported, but we still need to allocate and set them up for hydra.
    aovBindings.erase(
        std::remove_if(
            aovBindings.begin(), aovBindings.end(),
            [](const HdRenderPassAovBinding& binding) -> bool {
                if (binding.aovName == HdAovTokens->elementId || binding.aovName == HdAovTokens->instanceId ||
                    binding.aovName == HdAovTokens->pointId) {
                    // Set these buffers to converged, as we never write any data.
                    if (binding.renderBuffer != nullptr && !binding.renderBuffer->IsConverged()) {
                        auto* renderBuffer = dynamic_cast<HdArnoldRenderBuffer*>(binding.renderBuffer);
                        if (Ai_likely(renderBuffer != nullptr)) {
                            renderBuffer->SetConverged(true);
                        }
                    }
                    return true;
                } else {
                    return false;
                }
            }),
        aovBindings.end());

    TF_VERIFY(!aovBindings.empty(), "No AOV bindings to render into!");

    if (useFraming) {
        // Like hdEmbree, the data window has to be contained in the host's buffers, we never resize them.
        bool dataWindowFits = true;
        bool regionMatchesBuffer = true;
        const GfRect2i& dataWindow = newFraming.dataWindow;
        for (const auto& binding : aovBindings) {
            if (binding.renderBuffer == nullptr || binding.renderBuffer->GetWidth() == 0 ||
                binding.renderBuffer->GetHeight() == 0) {
                continue;
            }
            const int bufferWidth = static_cast<int>(binding.renderBuffer->GetWidth());
            const int bufferHeight = static_cast<int>(binding.renderBuffer->GetHeight());
            if (dataWindow.GetMinX() < 0 || dataWindow.GetMinY() < 0 || dataWindow.GetMaxX() >= bufferWidth ||
                dataWindow.GetMaxY() >= bufferHeight) {
                dataWindowFits = false;
            }
            if (dataWindow.GetWidth() != bufferWidth || dataWindow.GetHeight() != bufferHeight) {
                regionMatchesBuffer = false;
            }
        }
        if (!dataWindowFits) {
            if (!_framingWarned) {
                _framingWarned = true;
                TF_WARN("The framing's data window is larger than the render buffers, skipping the render.");
            }
            // Nothing is going to be rendered, don't keep the host waiting for convergence.
            _isConverged = true;
            for (const auto& binding : aovBindings) {
                if (auto* renderBuffer = dynamic_cast<HdArnoldRenderBuffer*>(binding.renderBuffer)) {
                    renderBuffer->SetConverged(true);
                }
            }
            return;
        }
        // TODO: the accelerated viewport readback copies Arnold's whole render region into a buffer of the
        // same size, it can't write a sub-rect of the host's buffer yet. It skips the readback in that case.
        if (!regionMatchesBuffer && _renderDelegate->IsAcceleratedViewport() && !_acceleratedFramingWarned) {
            _acceleratedFramingWarned = true;
            TF_WARN("The accelerated viewport doesn't support a framing data window smaller than the render "
                    "buffers yet, the image won't be updated.");
        }
    } else {
        _framingWarned = false;
        _acceleratedFramingWarned = false;
    }

    const bool renderBuffersChanged = _RenderBuffersChanged(aovBindings);
    if (renderBuffersChanged) {
        // The Arnold side is rebuilt further down, but the pointers we are holding may already
        // be dangling, so forget them now rather than clearing or resizing freed buffers.
        for (auto& buffer : _renderBuffers) {
            buffer.second.buffer = nullptr;
        }
    }

    const bool framingChanged = newFraming != _framing || useFraming != _useFraming;
    const bool acceleratedViewportChanged = _acceleratedViewport != _renderDelegate->IsAcceleratedViewport();

    // check if the window has changed since the last _Execute
    bool windowChanged = (!GfIsClose(windowNDC[0], _windowNDC[0], AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[1], _windowNDC[1], AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[2], _windowNDC[2], AI_EPSILON)) || 
                        (!GfIsClose(windowNDC[3], _windowNDC[3], AI_EPSILON));

    auto clearBuffers = [&](HdArnoldRenderBufferStorage& storage, bool allocate, int w, int h) {
        // Use a per-instance scratch vector instead of a function-local static.
        // A static vector would be shared across all HdArnoldRenderPass instances
        // in the process, which makes the resize() call a data race when multiple
        // render passes drive their own viewports.
        if (!useFraming) {
            _zeroData.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        }
        for (auto& buffer : storage) {
            HdArnoldRenderBuffer *renderBuffer = buffer.second.buffer;
            if (renderBuffer != nullptr && !renderBuffer->IsEmpty()) {
                if (useFraming) {
                    // The buffers belong to the host, never resize them, clear them at their own size.
                    w = static_cast<int>(renderBuffer->GetWidth());
                    h = static_cast<int>(renderBuffer->GetHeight());
                    _zeroData.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                } else if (allocate && (renderBuffer->GetWidth() != w || renderBuffer->GetHeight() != h))
                    renderBuffer->Allocate(GfVec3i(w, h, 0), renderBuffer->GetFormat(), renderBuffer->IsMultiSampled());
                renderBuffer->WriteBucket(0, 0, w, h, HdFormatUNorm8Vec4, _zeroData.data());
            }
        }
    };

    if (framingChanged || acceleratedViewportChanged) {
        // The render resolution has changed, we need to update the arnold options
        renderParam->Interrupt(true, false);
        // Arnold's direct output buffers keep the old size until the next frame starts.
        renderParam->ResetViewportUpdate();
        _framing = newFraming;
        _useFraming = useFraming;
        auto* options = _renderDelegate->GetOptions();
        AiNodeSetInt(options, str::xres, width);
        AiNodeSetInt(options, str::yres, height);

        _acceleratedViewport = _renderDelegate->IsAcceleratedViewport();
        clearBuffers(_renderBuffers, true, width, height);
        // The data window is rendered at its own position in the host's buffers in framing mode, at the origin
        // otherwise.
        AiNodeSetInt(_mainDriver, str::buffer_offset_x, useFraming ? _framing.dataWindow.GetMinX() : 0);
        AiNodeSetInt(_mainDriver, str::buffer_offset_y, useFraming ? _framing.dataWindow.GetMinY() : 0);
        // In framing mode, Arnold's pixel (0, 0) is the display window origin, so the region is expressed
        // relatively to it. Both windows are y-down like Arnold's region.
        AiNodeSetInt(options, str::region_min_x, _framing.dataWindow.GetMinX() - displayMin[0]);
        AiNodeSetInt(options, str::region_max_x, _framing.dataWindow.GetMaxX() - displayMin[0]);
        AiNodeSetInt(options, str::region_min_y, _framing.dataWindow.GetMinY() - displayMin[1]);
        AiNodeSetInt(options, str::region_max_y, _framing.dataWindow.GetMaxY() - displayMin[1]);
#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
        // Toggling the accelerated viewport on lands here too, so the region is current whenever it is read back.
        if (_acceleratedViewport) {
            for (auto& buffer : _renderBuffers) {
                if (buffer.second.buffer != nullptr) {
                    buffer.second.buffer->SetRegionSize(
                        _framing.dataWindow.GetWidth(), _framing.dataWindow.GetHeight());
                }
            }
        }
#endif
        // With the ortho camera we need to update the screen_window_min/max when the window changes
        // This is unfortunate as we won't be able to have multiple viewport with the same ortho camera
        // Another option would be to keep an ortho camera on this class and update it ?
        if (currentCamera && isOrtho) {
            GfVec4f screen = HdArnoldCamera::GetScreenWindowFromOrthoProjection(projMtx);
            AiNodeSetVec2(currentCamera, str::screen_window_min, screen[0], screen[1]);
            AiNodeSetVec2(currentCamera, str::screen_window_max, screen[2], screen[3]);
        }

        // if we have a window, then we need to recompute it anyway
        if (hasWindowNDC)
            windowChanged = true;
    }

    if (windowChanged) {
        renderParam->Interrupt(true, false);
        if (hasWindowNDC) {
            _windowNDC = windowNDC;
            
            // Keep the original y-up NDC range: when an explicit resolution is set, the Y region
            // must be snapped to pixels in this space to match Houdini's convention exactly (see
            // below), before being flipped into Arnold's y-down region.
            float windowMinYUp = windowNDC[1];
            float windowMaxYUp = windowNDC[3];

            // Need to invert the window range in the Y axis
            float minY = 1. - windowNDC[3];
            float maxY = 1. - windowNDC[1];
            windowNDC[1] = minY;
            windowNDC[3] = maxY;

            // Ensure the user isn't setting invalid ranges
            if (windowNDC[0] > windowNDC[2])
                std::swap(windowNDC[0], windowNDC[2]);
            if (windowNDC[1] > windowNDC[3])
                std::swap(windowNDC[1], windowNDC[3]);
            if (windowMinYUp > windowMaxYUp)
                std::swap(windowMinYUp, windowMaxYUp);


            // Reconcile the snapped region of a given axis X or Y against the resolution and the
            // render buffer size we received from hydra. regionMinFlt / regionMaxFlt are the
            // unsnapped floating point pixel coordinates, region is the snapped integer region.
            const auto adjustRegion = [&](float regionMinFlt, float regionMaxFlt, GfVec2i region,
                                          int settingsRes, int bufferRes, int expectedFraming) -> GfVec2i {
                // If we have a specific render settings resolution with a windowNDC, but applying it
                // returns a 1-offset as compared to the expected buffer we had from the framing, then 
                // we want to adjust the values to this offset
                if (settingsRes <= 0 || std::abs(region[1] - region[0] + 1 - expectedFraming) == 1) {
                    // In the arnold options attributes, we need 
                    // region_max_x - region_min_x = width - 1
                    // region_max_y - region_min_y = height - 1
                    // so that the render buffer matches the expected output. 
                    int usedBufferRes = (settingsRes <= 0) ? bufferRes : expectedFraming;
                    int mismatchDelta = region[1] - region[0] - usedBufferRes + 1;
                    if (mismatchDelta != 0) {
                        // There could have been a precision issue, in that case we want to adjust either the region min or the max
                        float deltaMin = std::abs(regionMinFlt - region[0]);
                        float deltaMax = std::abs(regionMaxFlt - region[1]);
                        // We want to tweak whichever between min & max float value is the most distant from the 
                        // rounded integer we used
                        if (deltaMin > deltaMax)
                            region[0] += mismatchDelta > 0 ? 1 : -1;
                        // if deltaMax is higher, then it's the regionMax that will automatically be tweaked,
                        // here we are just returning the region min
                    }
                    region[1] = region[0] + usedBufferRes - 1;
                }
                return region;
            };

            // we want the output render buffer to have a resolution equal to 
            // width/height. This means we need to adjust xres/yres, so that
            // region min/max corresponds to the render resolution
            float xDelta = windowNDC[2] - windowNDC[0]; // maxX - minX
            float yDelta = windowNDC[3] - windowNDC[1]; // maxY - minY

            if (xDelta > AI_EPSILON) {
                float xInvDelta = 1.f / xDelta;
                // If no resolution was explicitely set in the render settings, 
                // we use the framing window which has possibly been affected by 
                // the dataWindowNDC, providing only the renderable buffer size.
                // In this case, we need to extrapolate and find what is the 
                // "full" resolution that would provide the expected buffer size for 
                // this windowNDC
                if (delegateResolution[0] <= 0) {
                    AiNodeSetInt(options, str::xres, std::round(width * (xInvDelta)));
                    // Normalize windowNDC so that its delta is 1
                    windowNDC[0] *= xInvDelta;
                    windowNDC[2] *= xInvDelta;
                }                
            }
            
            // Snap the NDC window to integer pixel coordinates with ceil, matching the convention
            // used by Houdini (SYSceil in XUSD_RenderSettings::computeImageWindows and in karma's
            // BRAY_HdPass::updateSceneResolution). This is required so that the data window baked
            // into files written by native Arnold drivers ("arnold" product type in husk) lines up
            // exactly with the window husk itself applies when writing the hydra render buffers
            // ("raster" product type). We previously snapped with std::round, which could land one
            // pixel off from husk's window whenever res * windowNDC has a fractional part, showing
            // up as a 1-pixel shift between the two product types when overscan is used.
            const int xRes = delegateResolution[0] > 0 ? delegateResolution[0] : width;
            const float regionMinXFlt = windowNDC[0] * xRes;
            const float regionMaxXFlt = windowNDC[2] * xRes - 1;
            GfVec2i regionX = adjustRegion(
                regionMinXFlt, regionMaxXFlt,
                GfVec2i(std::ceil(regionMinXFlt), std::ceil(regionMaxXFlt)),
                delegateResolution[0], width, framingWidth);
            
            AiNodeSetInt(options, str::region_min_x, regionX[0]);
            AiNodeSetInt(options, str::region_max_x, regionX[1]);
            
            if (yDelta > AI_EPSILON) {
                float yInvDelta = 1.f / yDelta;
                if (delegateResolution[1] <= 0) {
                    AiNodeSetInt(options, str::yres, std::round(height * (yInvDelta)));
                    windowNDC[1] *= yInvDelta;    
                    windowNDC[3] *= yInvDelta;
                }
               
                // For interactive renders, need to adjust the pixel aspect ratio to match the window NDC
                if (!_renderDelegate->IsBatchContext()) {
                    pixelAspectRatio *= xDelta / yDelta;
                }
            
            } 
            GfVec2i regionY;
            if (delegateResolution[1] > 0) {
                // To match Houdini's convention exactly, the ceil has to be computed in the
                // original y-up NDC space with the very same float expression husk uses, and only
                // then can the resulting integer (inclusive) range be flipped into Arnold's y-down
                // region. Snapping the flipped floating point values instead can land on the wrong
                // pixel when res * windowNDC is close to an integer, because float precision
                // errors round differently in the two spaces.
                const int yRes = delegateResolution[1];
                const float yMinUpFlt = windowMinYUp * yRes;
                const float yMaxUpFlt = windowMaxYUp * yRes - 1;
                const int yMinUp = std::ceil(yMinUpFlt);
                const int yMaxUp = std::ceil(yMaxUpFlt);
                regionY = adjustRegion(
                    yRes - 1 - yMaxUpFlt, yRes - 1 - yMinUpFlt,
                    GfVec2i(yRes - 1 - yMaxUp, yRes - 1 - yMinUp),
                    delegateResolution[1], height, framingHeight);
            } else {
                // No explicit resolution was set: yres was extrapolated above and the flipped
                // windowNDC normalized accordingly, so snap directly in the flipped space.
                // floor is the y-down equivalent of the y-up ceil convention,
                // since ceil(R - x) == R - floor(x).
                const float regionMinYFlt = windowNDC[1] * height;
                const float regionMaxYFlt = windowNDC[3] * height - 1;
                regionY = adjustRegion(
                    regionMinYFlt, regionMaxYFlt,
                    GfVec2i(std::floor(regionMinYFlt), std::floor(regionMaxYFlt)),
                    delegateResolution[1], height, framingHeight);
            }
            AiNodeSetInt(options, str::region_min_y, regionY[0]);
            AiNodeSetInt(options, str::region_max_y, regionY[1]);
            clearBuffers(_renderBuffers, true, regionX[1] - regionX[0] + 1, regionY[1] - regionY[0] + 1);;
            
        } else {
            // the window was restored to defaults, we need to reset the region
            // attributes, as well as xres,yres, that could have been adjusted
            // in previous iterations
            AiNodeResetParameter(options, str::region_min_x);
            AiNodeResetParameter(options, str::region_min_y);
            AiNodeResetParameter(options, str::region_max_x);
            AiNodeResetParameter(options, str::region_max_y);
            AiNodeSetInt(options, str::xres, width);
            AiNodeSetInt(options, str::yres, height);
            if (useFraming) {
                // The region comes from the host framing, restore it.
                AiNodeSetInt(options, str::region_min_x, _framing.dataWindow.GetMinX() - displayMin[0]);
                AiNodeSetInt(options, str::region_max_x, _framing.dataWindow.GetMaxX() - displayMin[0]);
                AiNodeSetInt(options, str::region_min_y, _framing.dataWindow.GetMinY() - displayMin[1]);
                AiNodeSetInt(options, str::region_max_y, _framing.dataWindow.GetMaxY() - displayMin[1]);
            }
            _windowNDC = GfVec4f(0.f, 0.f, 1.f, 1.f);
        }
    }
    float currentPixelAspectRatio = AiNodeGetFlt(options, str::pixel_aspect_ratio);
    if (!GfIsClose(currentPixelAspectRatio, pixelAspectRatio, AI_EPSILON)) {
        renderParam->Interrupt(true, false);
        AiNodeSetFlt(options, str::pixel_aspect_ratio, pixelAspectRatio);
    }    

    auto checkShader = [&] (AtNode* shader, const AtString& paramName) {
        auto* options = _renderDelegate->GetOptions();
        if (shader != static_cast<AtNode*>(AiNodeGetPtr(options, paramName))) {
            renderParam->Interrupt(true, false);
            AiNodeSetPtr(options, paramName, shader);
        }
    };

    checkShader(_renderDelegate->GetBackground(GetRenderIndex()), str::background);
    checkShader(_renderDelegate->GetAtmosphere(GetRenderIndex()), str::atmosphere);
    checkShader(_renderDelegate->GetShaderOverride(GetRenderIndex()), str::shader_override);
    checkShader(_renderDelegate->GetOperator(GetRenderIndex()), str::_operator);

    // check if the user aov shaders have changed
    auto aovShaders = _renderDelegate->GetAovShaders(GetRenderIndex());
    bool updateAovs = false;
    if (_aovShaders != aovShaders) {
        _aovShaders = aovShaders;
        updateAovs = true;
    }

    bool updateImagers = false;
    AtNode* imager = _renderDelegate->GetImager(GetRenderIndex());
    if (imager != static_cast<AtNode*>(AiNodeGetPtr(_mainDriver, str::input)))
        updateImagers = true;
    // Custom-product drivers also feed from the imager (see below) but they are
    // only refreshed when needsDelegateProductsUpdate is true. If the imager
    // changes interactively without a product change, they would otherwise be
    // left pointing at the previous imager node, so detect that case here.
    if (!updateImagers) {
        for (const auto& customProduct : _customProducts) {
            if (customProduct.driver != nullptr &&
                imager != static_cast<AtNode*>(AiNodeGetPtr(customProduct.driver, str::input))) {
                updateImagers = true;
                break;
            }
        }
    }

    // Eventually set the subdiv dicing camera in the options
    const AtNode *subdivDicingCamera = _renderDelegate->GetSubdivDicingCamera(GetRenderIndex());
    const AtNode *currentSubdivDicingCamera = (const AtNode*)AiNodeGetPtr(options, str::subdiv_dicing_camera);
    if (currentSubdivDicingCamera != subdivDicingCamera) {
        renderParam->Interrupt(true, false);
        AiNodeSetPtr(options, str::subdiv_dicing_camera, (void*)subdivDicingCamera);
    }

    // AOV bindings exists, so first we are checking if anything has changed.
    // If something has changed, then we rebuild the local storage class, and the outputs definition.
    // We expect Hydra to resize the render buffers.
    const bool needsDelegateProductsUpdate = _renderDelegate->NeedsDelegateProductsUpdate();

    // Toggling the accelerated viewport changes which AOVs get an Arnold output, so the outputs
    // must be rebuilt even when the bindings themselves are unchanged.
    if (renderBuffersChanged || needsDelegateProductsUpdate ||
        acceleratedViewportChanged || updateAovs || updateImagers) {

        renderParam->Interrupt();
        // The outputs AiGetRenderOutput reads from are about to change.
        renderParam->ResetViewportUpdate();
        if (_mainDriver)
            AiNodeResetParameter(_mainDriver, str::render_outputs);

        _ClearRenderBuffers();
        _renderDelegate->ClearCryptomatteDrivers();
        AiNodeSetPtr(_mainDriver, str::color_pointer, nullptr);
        AiNodeSetPtr(_mainDriver, str::depth_pointer, nullptr);
        AiNodeSetPtr(_mainDriver, str::id_pointer, nullptr);
        // Rebuilding render buffers
        const auto numBindings = static_cast<unsigned int>(aovBindings.size());
        std::vector<AtString> outputs;
        outputs.reserve(numBindings);
        std::vector<AtString> lightPathExpressions;
        std::vector<AtNode*> aovShaders;
        // `_primIdWriter` is a single shared shader created in the constructor.
        // Both the AOV-binding primId branch and every custom-product primId
        // RenderVar push it onto `aovShaders` unconditionally — so any scene that
        // has more than one primId output ends up with the writer listed two or
        // more times, making Arnold execute the same shader repeatedly per surface
        // for no benefit. Push it at most once and reuse the flag from both paths.
        bool primIdWriterPushed = false;
        // When creating the outputs array we follow this logic:
        // - color -> RGBA RGBA for the beauty box filter by default
        // - depth -> Z FLOAT closest filter by default
        //     (if HYDRA_NORMALIZE_DEPTH is defined, use P VECTOR instead)
        // - primId -> ID UINT closest filter by default
        // - everything else -> aovName RGB closest filter by default
        // We are using box filter for the color and closest for everything else.
        const auto* boxName = AiNodeGetName(_defaultFilter);
        const auto* closestName = AiNodeGetName(_closestFilter);
        const auto* mainDriverName = AiNodeGetName(_mainDriver);
        int bufferIndex = 0;
        int filterIndex = 0;
        std::vector<AtString> buffer_names;
        std::vector<void*> buffer_pointers;

        for (const auto& binding : aovBindings) {
            auto& buffer = _renderBuffers[binding.aovName];
            // Sadly we only get a raw pointer here, so we have to expect hydra not clearing up render buffers
            // while they are being used.
            buffer.buffer = dynamic_cast<HdArnoldRenderBuffer*>(binding.renderBuffer);
            buffer.settings = binding.aovSettings;
            buffer.filter = _CreateFilter(_renderDelegate, binding.aovSettings, ++filterIndex);
            const auto* filterName = buffer.filter != nullptr ? AiNodeGetName(buffer.filter) : boxName;
            // Different possible filter for P and ID AOVs.
            const auto* filterGeoName = buffer.filter != nullptr ? AiNodeGetName(buffer.filter) : closestName;
            const auto sourceType =
                _GetOptionalSetting<TfToken>(binding.aovSettings, _tokens->sourceType, _tokens->raw);
            const auto sourceName = _GetOptionalSetting<std::string>(
                binding.aovSettings, _tokens->sourceName, binding.aovName.GetString());

            // The beauty output will show up as a LPE AOV called "color" with the expression as "C.*"
            // But Arnold won't recognize this as being the actual beauty and adaptive sampling
            // won't apply properly (see #1006). So we want to detect which output is the actual beauty 
            // and treat it as Arnold would expect.
            bool isBeauty = binding.aovName == HdAovTokens->color;

            // When using a raw buffer, we have special behavior for color, depth and ID. Otherwise we are creating
            // an aov with the same name. We can't just check for the source name; for example: using a primvar
            // type and displaying a "color" or a "depth" user data is a valid use case.
            const auto isRaw = sourceType == _tokens->raw;

            // The accelerated viewport reads the raw color and depth back from the GPU. Hosts name the beauty
            // binding after their render var (Houdini uses "C"), so it has to be identified through sourceName.
            const bool isGpuBacked = _acceleratedViewport && isRaw &&
                (sourceName == HdAovTokens->color || sourceName == HdAovTokens->depth);
            if (buffer.buffer != nullptr) {
#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
                buffer.buffer->SetDirectOutput(isGpuBacked && _renderDelegate->HasRenderDriver());
                if (isGpuBacked) {
                    buffer.buffer->SetRegionSize(
                        _framing.dataWindow.GetWidth(), _framing.dataWindow.GetHeight());
                }
#else
                buffer.buffer->SetHgi(isGpuBacked ? _renderDelegate->GetHgi() : nullptr);
#endif
            }
            if (_acceleratedViewport && !isBeauty && !isGpuBacked) {
                // Every other AOV is skipped. It gets no Arnold output, so there is nothing to read back, and
                // zeroing it keeps the host from reading what the last non-accelerated render left behind.
                if (buffer.buffer != nullptr) {
                    buffer.buffer->SetAovName(TfToken());
                    buffer.buffer->Clear();
                }
                continue;
            }

            AtString output;
            if (isRaw && sourceName == HdAovTokens->color) {
                output = AtString{TfStringPrintf("RGBA RGBA %s %s", filterName, mainDriverName).c_str()};
                AiNodeSetPtr(_mainDriver, str::color_pointer, binding.renderBuffer);
                buffer.buffer->SetAovName(_acceleratedViewport ? str::t_final_output : str::t_RGBA);                
            } else if (isRaw && sourceName == HdAovTokens->depth) {
                output = AtString{TfStringPrintf("%s %s %s", _depthOutputValue, filterGeoName, mainDriverName).c_str()};
                AiNodeSetPtr(_mainDriver, str::depth_pointer, binding.renderBuffer);
                buffer.buffer->SetAovName(str::t_Z);
            } else if (isRaw && sourceName == HdAovTokens->primId) {
                if (!primIdWriterPushed) {
                    aovShaders.push_back(_primIdWriter);
                    primIdWriterPushed = true;
                }
                output =
                    AtString{TfStringPrintf("%s INT %s %s", str::hydraPrimId.c_str(), filterGeoName, mainDriverName)
                                 .c_str()};
                AiNodeSetPtr(_mainDriver, str::id_pointer, binding.renderBuffer);
                buffer.buffer->SetAovName(str::t_id);
                
            } else {
                // Querying the data format from USD, with a default value of color3f.
                TfToken format = _GetOptionalSetting<TfToken>(
                    binding.aovSettings, _tokens->dataType, _GetTokenFromRenderBufferType(buffer.buffer));

                const auto driverFormatIt = binding.aovSettings.find(_tokens->aovDriverFormat);
                if (driverFormatIt != binding.aovSettings.end()) {
                    if (driverFormatIt->second.IsHolding<TfToken>())
                        format = driverFormatIt->second.UncheckedGet<TfToken>();
                    else if (driverFormatIt->second.IsHolding<std::string>())
                        format = TfToken(driverFormatIt->second.UncheckedGet<std::string>());
                }

                const auto it = binding.aovSettings.find(_tokens->arnoldFormat);
                if (it != binding.aovSettings.end()) {
                    if (it->second.IsHolding<TfToken>())
                        format = it->second.UncheckedGet<TfToken>();
                    else if (it->second.IsHolding<std::string>())
                        format = TfToken(it->second.UncheckedGet<std::string>());
                }

                // const auto arnoldTypes = _GetArnoldAOVTypeFromTokenType(format);
                const ArnoldAOVTypes arnoldTypes = GetArnoldTypesFromFormatToken(format);

                const char* aovName = nullptr;
                // The beauty output will show up as a lpe but we want to treat it differently
                if (sourceType == _tokens->lpe && !isBeauty) {
                    aovName = binding.aovName.GetText();
                    // We have to add the light path expression to the outputs node in the format of:
                    // "aov_name lpe" like "beauty C.*"
                    lightPathExpressions.emplace_back(
                        TfStringPrintf("%s %s", binding.aovName.GetText(), sourceName.c_str()).c_str());
                } else if (sourceType == _tokens->primvar) {
                    aovName = binding.aovName.GetText();
                    const auto writerName = _renderDelegate->GetLocalNodeName(
                        AtString{TfStringPrintf("HdArnoldRenderPass_aov_writer_%s", aovName).c_str()});
                    const auto readerName = _renderDelegate->GetLocalNodeName(
                        AtString{TfStringPrintf("HdArnoldRenderPass_aov_reader_%s", aovName).c_str()});

                    // We need to add a aov write shader to the list of aov_shaders on the options node. Each
                    // of this shader will be executed on every surface.
                    buffer.writer = _renderDelegate->FindOrCreateArnoldNode(arnoldTypes.aovWrite,
                        writerName);
                    if (sourceName == "st" || sourceName == "uv") { // st and uv are written to the built-in UV
                        buffer.reader = _renderDelegate->FindOrCreateArnoldNode(str::utility,
                            readerName);
                        AiNodeSetStr(buffer.reader, str::color_mode, str::uv);
                        AiNodeSetStr(buffer.reader, str::shade_mode, str::flat);
                    } else {
                        // Mirror _CreateAOV: use the dedicated readerName and explicitly set the
                        // `attribute` parameter so user_data_* knows which primvar to read.
                        // Previously this was created with the bare sourceName as the node name and
                        // no attribute set, so the reader would emit nothing.
                        buffer.reader = _renderDelegate->FindOrCreateArnoldNode(arnoldTypes.userData,
                            readerName);
                        AiNodeSetStr(buffer.reader, str::attribute, AtString(sourceName.c_str()));
                    }
                    
                    AiNodeSetStr(buffer.writer, str::aov_name, AtString(aovName));
                    _DisableBlendOpacity(buffer.writer);
                    AiNodeLink(buffer.reader, str::aov_input, buffer.writer);
                    aovShaders.push_back(buffer.writer);
                } else {
                    // the beauty output should be called "RGBA" for arnold
                    aovName = isBeauty ? "RGBA" : sourceName.c_str();
                }
                std::string layerName(aovName);
                layerName = _GetOptionalSetting<std::string>(
                    binding.aovSettings, _tokens->aovDriverName, layerName);

                // If this driver is meant for one of the cryptomatte AOVs, it will be filled with the
                // cryptomatte metadatas through the user data "custom_attributes". We want to store
                // the driver node names in the render delegate, so that we can lookup this user data
                // during GetRenderStats. We also flip the _hasCryptomatte flag — the custom-product
                // code path below already did so for product RenderVars but the AOV-bindings path
                // here didn't, leaving the render delegate believing no cryptomatte AOV was active
                // when the user only configured cryptomatte via HdAovBindings.
                if (binding.aovName == str::t_crypto_asset ||
                    binding.aovName == str::t_crypto_material ||
                    binding.aovName == str::t_crypto_object) {
                    _renderDelegate->RegisterCryptomatteDriver(AtString(mainDriverName));
                    _renderDelegate->SetHasCryptomatte(true);
                }
                
                buffer_pointers.push_back((void*)buffer.buffer);
                buffer_names.push_back(AtString(layerName.c_str()));                

                output = AtString{
                    TfStringPrintf(
                        "%s %s %s %s %s", aovName, arnoldTypes.outputString, filterName, mainDriverName, layerName.c_str())
                        .c_str()};

                buffer.buffer->SetAovName(TfToken(layerName.c_str()));
            }
            outputs.push_back(output);
        }
        if (buffer_names.empty() || buffer_names.size() != buffer_pointers.size()) {
            AiNodeResetParameter(_mainDriver, str::buffer_names);
            AiNodeResetParameter(_mainDriver, str::buffer_pointers);
        } else {
            AiNodeSetArray(_mainDriver, str::buffer_names, AiArrayConvert(buffer_names.size(), 1, AI_TYPE_STRING, &buffer_names[0]));
            AiNodeSetArray(_mainDriver, str::buffer_pointers, AiArrayConvert(buffer_pointers.size(), 1, AI_TYPE_POINTER, &buffer_pointers[0]));
        }
        // We haven't initialized the custom products yet.
        // At the moment this won't work if delegate render products are set interactively, as this is only meant to
        // override the output driver for batch renders. In Solaris, 
        // delegate render products are only set when rendering in husk.
        if (needsDelegateProductsUpdate) {
            const auto& delegateRenderProducts = _renderDelegate->GetDelegateRenderProducts();
            // Destroy any Arnold nodes owned by previously created custom products
            // before clearing the vector. Otherwise the drivers, filters and primvar
            // writer/reader shaders are leaked on every rebuild and will only ever
            // be released when this render pass is destroyed. The cleanup mirrors
            // the destructor (see ~HdArnoldRenderPass).
            for (auto& customProduct : _customProducts) {
                if (customProduct.driver != nullptr) {
                    _renderDelegate->DestroyArnoldNode(customProduct.driver);
                }
                if (customProduct.filter != nullptr) {
                    _renderDelegate->DestroyArnoldNode(customProduct.filter);
                }
                for (auto& renderVar : customProduct.renderVars) {
                    if (renderVar.writer != nullptr) {
                        _renderDelegate->DestroyArnoldNode(renderVar.writer);
                    }
                    if (renderVar.reader != nullptr) {
                        _renderDelegate->DestroyArnoldNode(renderVar.reader);
                    }
                    if (renderVar.filter != nullptr) {
                        _renderDelegate->DestroyArnoldNode(renderVar.filter);
                    }
                }
            }
            _customProducts.clear();
            _customProducts.reserve(delegateRenderProducts.size());
            // The product and RenderVar filters have their own name prefix and counter, see _CreateFilter. The
            // previous ones were destroyed above, so their names can be reused.
            const char* productFilterPrefix = "HdArnoldRenderPass_product_filter";
            int productFilterIndex = 0;
            // Get an eventual output override string. We only want to use it if no outputs 
            // were added above with hydra drives, since they will render to the same filename
            // and we don't want several drivers writing to the same image
            const std::string &outputOverride = _renderDelegate->GetOutputOverride();
            // Output overrides can be set to force an output filename.
            // However we don't always want to do this for arnold product types
            // to avoid having multiple drivers writing to the same filename #2187
            bool hasOutputOverride = !outputOverride.empty();

            for (const auto& product : delegateRenderProducts) {
                CustomProduct customProduct;
                if (product.renderVars.empty()) {
                    continue;
                }
                // if the outputs are empty, we always assume this is a beauty AOV
                bool isBeauty = outputs.empty();
                if (hasOutputOverride && !isBeauty) {
                    // Check if one of this render product's AOVs is the beauty.
                    // If not, we'll ignore the output override
                    for (const auto& renderVar : product.renderVars) {
                        if (renderVar.sourceName == HdAovTokens->color || renderVar.sourceName == "RGBA") {
                            isBeauty = true;
                            break;
                        }
                    }
                }
                const AtString customDriverName =
                    AtString{TfStringPrintf("HdArnoldRenderPass_driver_%s_%d", product.productType.GetText(), ++bufferIndex).c_str()};
                customProduct.driver = _renderDelegate->FindOrCreateArnoldNode(AtString(product.productType.GetText()),
                    customDriverName);
                if (Ai_unlikely(customProduct.driver == nullptr)) {
                    continue;
                }

                // Not every driver writes a file: driver_no_op has no filename, and must
                // not use up the output image override meant for the beauty
                const bool hasFilename =
                    AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(customProduct.driver), str::filename) != nullptr;
                if (!hasFilename) {
                    // nothing to set
                } else if (hasOutputOverride && isBeauty) {
                    // If the delegate has an output image override, we want to use this for this driver.
                    // Note we can only use it once as multiple drivers pointing to the same filename
                    // will cause errors. outputOverride is resolved for frame tokens: $F/$FF/$F4, 
                    // <F>/<FF>/<F4>, and printf-style %d/%g/%04d.
                    std::string resolved = ResolveFilenameTokens(outputOverride, _renderDelegate->GetFrame());
                    AiNodeSetStr(customProduct.driver, str::filename, AtString(resolved.c_str()));
                    hasOutputOverride = false;
                } else {
                    // default use case : set the product name as the output image filename
                    AiNodeSetStr(customProduct.driver, str::filename, AtString(product.productName.GetText()));
                }
                // One filter per custom driver.
                customProduct.filter =
                    _CreateFilter(_renderDelegate, product.settings, ++productFilterIndex, productFilterPrefix);
                const auto* filterName =
                    customProduct.filter != nullptr ? AiNodeGetName(customProduct.filter) : boxName;
                // For geometric AOVs (depth, primId) we want a closest filter rather than
                // the box default — box-filtering discontinuous geometric values produces
                // wrong results. The AOV-bindings code path uses filterGeoName for the
                // same reason; mirror that here for the custom-product depth/primId outputs.
                const auto* filterGeoName =
                    customProduct.filter != nullptr ? AiNodeGetName(customProduct.filter) : closestName;
                // The drivers are reused across updates, so a compression array set during a
                // previous one would survive the user removing the per-RenderVar overrides.
                // _ReadNodeParameters below restores the RenderProduct-level value, if any
                if (AiNodeIs(customProduct.driver, str::driver_exr))
                    AiNodeResetParameter(customProduct.driver, str::compression);

                // Applying custom parameters to the driver.
                // First we read parameters simply prefixed with arnold: (do we still need this ?)
                _ReadNodeParameters(customProduct.driver, _tokens->aovSetting, product.settings, _renderDelegate);

                // Then we read parameters prefixed with arnold:{driverType}: (e.g. arnold:driver_exr:)
                std::string driverPrefix = std::string("arnold:") + product.productType.GetString() + std::string(":");
                _ReadNodeParameters(customProduct.driver, TfToken(driverPrefix.c_str()), product.settings, _renderDelegate);

                // Arnold supports multiple deepexr settings per AOV, by setting the parameters
                // layer_tolerance, layer_half_precision, layer_enable_filtering.
                // If we see those parameters set on RenderVars, we want to set those array 
                // attributes accordingly (#2260)
                const bool isDeepExrDriver = AiNodeIs(customProduct.driver, str::driver_deepexr);
                const auto numRenderVars = static_cast<uint32_t>(product.renderVars.size());
                std::vector<float> tolerances;
                std::vector<bool> enableFiltering;
                std::vector<bool> halfPrecision;

                // Similarly, driver_exr.compression is a positional array where element i applies
                // to render_outputs[i], and RenderVars can author arnold:driver_exr:compression
                // (ARNOLD-15669)
                const bool isExrDriver = AiNodeIs(customProduct.driver, str::driver_exr);
                std::vector<std::string> compressions;

                // Loop through render vars in case we have AOV-specific parameters
                for (const auto& renderVar : product.renderVars) {
                    CustomRenderVar customRenderVar;
                    int renderVarIndex = customProduct.renderVars.size();

                    const auto toleranceIt = renderVar.settings.find(_tokens->tolerance);
                    if (toleranceIt != renderVar.settings.end() && toleranceIt->second.IsHolding<float>()) {
                        // The array attribute layer_tolerance should default to the value set in the driver                    
                        if (tolerances.empty())
                            tolerances.assign(numRenderVars, AiNodeGetFlt(customProduct.driver, str::depth_tolerance));
                        tolerances[renderVarIndex] = toleranceIt->second.UncheckedGet<float>();
                    }
                    const auto enableFilteringIt = renderVar.settings.find(_tokens->enableFiltering);
                    if (enableFilteringIt != renderVar.settings.end() && enableFilteringIt->second.IsHolding<bool>()) {
                        if (enableFiltering.empty())
                            enableFiltering.assign(numRenderVars, true);
                        enableFiltering[renderVarIndex] = enableFilteringIt->second.UncheckedGet<bool>();
                    }
                    const auto halfPrecisionIt = renderVar.settings.find(_tokens->halfPrecision);
                    if (halfPrecisionIt != renderVar.settings.end() && halfPrecisionIt->second.IsHolding<bool>()) {
                        if (halfPrecision.empty())
                            halfPrecision.assign(numRenderVars, AiNodeGetBool(customProduct.driver, str::depth_half_precision));
                        halfPrecision[renderVarIndex] = halfPrecisionIt->second.UncheckedGet<bool>();
                    }
                    if (isExrDriver) {
                        const auto compressionIt = renderVar.settings.find(_tokens->compression);
                        if (compressionIt != renderVar.settings.end()) {
                            const std::string compression = VtValueGetString(compressionIt->second);
                            if (!compression.empty()) {
                                // Entries left empty fall back to the RenderProduct-level value
                                if (compressions.empty())
                                    compressions.assign(numRenderVars, std::string());
                                compressions[renderVarIndex] = compression;
                            }
                        }
                    }

                    // A filter authored on the RenderVar (arnold:filter) takes precedence over the
                    // RenderProduct one and over the defaults, for every kind of output: color,
                    // depth and primId included (ARNOLD-19000). Track it on the CustomRenderVar so
                    // it is destroyed when the render pass rebuilds or shuts down.
                    const auto arnoldAovFilterName =
                        _GetOptionalSetting<std::string>(renderVar.settings, _tokens->aovSettingFilter, "");
                    AtNode* aovFilterNode = arnoldAovFilterName.empty()
                                                ? nullptr
                                                : _CreateFilter(
                                                      _renderDelegate, renderVar.settings, ++productFilterIndex,
                                                      productFilterPrefix);
                    customRenderVar.filter = aovFilterNode;
                    const auto* renderVarFilterName = aovFilterNode ? AiNodeGetName(aovFilterNode) : filterName;
                    const auto* renderVarFilterGeoName =
                        aovFilterNode ? AiNodeGetName(aovFilterNode) : filterGeoName;

                    const auto isRaw = renderVar.sourceType == _tokens->raw;
                    if (isRaw && renderVar.sourceName == HdAovTokens->color) {
                        customRenderVar.output = AtString{
                            TfStringPrintf("RGBA RGBA %s %s", renderVarFilterName, customDriverName.c_str()).c_str()};
                    } else if (isRaw && renderVar.sourceName == HdAovTokens->depth) {
                        // Use _depthOutputValue so HYDRA_NORMALIZE_DEPTH builds correctly emit
                        // "P VECTOR" instead of "Z FLOAT" — previously the custom-product path
                        // hardcoded "Z FLOAT" and silently ignored the macro that the
                        // AOV-bindings path honors. Also use the geometric (closest) filter.
                        customRenderVar.output =
                            AtString{TfStringPrintf("%s %s %s", _depthOutputValue, renderVarFilterGeoName, customDriverName.c_str()).c_str()};
                    } else if (isRaw && renderVar.sourceName == HdAovTokens->primId) {
                        if (!primIdWriterPushed) {
                            aovShaders.push_back(_primIdWriter);
                            primIdWriterPushed = true;
                        }
                        // primId is a discontinuous geometric value, so it needs the closest
                        // filter (filterGeoName), not the default box filter the previous
                        // code was using.
                        customRenderVar.output = AtString{
                            TfStringPrintf(
                                "%s INT %s %s", str::hydraPrimId.c_str(), renderVarFilterGeoName, customDriverName.c_str())
                                .c_str()};
                    } else {
                        // Querying the data format from USD, with a default value of color3f.
                        // If we have arnold:format defined, we use its value for the format.
                        // The setting may be stored either as a TfToken or as a plain std::string,
                        // so we need to check both representations. Previously only TfToken was
                        // honored, which caused string-typed arnold:format / driver:parameters:aov:format
                        // settings to be silently dropped on RenderProducts (unlike the AOV binding
                        // code path above which already handles both types).
                        const TfToken hydraFormat = _GetOptionalSetting<TfToken>(
                            renderVar.settings, _tokens->dataType, _GetTokenFromHdFormat(renderVar.format));
                        auto _readFormatToken = [](const HdAovSettingsMap& settings, const TfToken& key) {
                            const auto it = settings.find(key);
                            if (it == settings.end()) {
                                return TfToken();
                            }
                            if (it->second.IsHolding<TfToken>()) {
                                return it->second.UncheckedGet<TfToken>();
                            }
                            if (it->second.IsHolding<std::string>()) {
                                return TfToken(it->second.UncheckedGet<std::string>());
                            }
                            return TfToken();
                        };
                        const TfToken arnoldFormat = _readFormatToken(renderVar.settings, _tokens->arnoldFormat);
                        const TfToken driverAovFormat = _readFormatToken(renderVar.settings, _tokens->aovDriverFormat);
                        const TfToken format = !arnoldFormat.IsEmpty() ? arnoldFormat
                                              : (!driverAovFormat.IsEmpty() ? driverAovFormat : hydraFormat);
                        const ArnoldAOVTypes arnoldTypes = GetArnoldTypesFromFormatToken(format);

                        const auto aovName = _CreateAOV(
                            _renderDelegate, arnoldTypes, renderVar.name, renderVar.sourceType,
                            renderVar.sourceName, customRenderVar.writer, customRenderVar.reader, lightPathExpressions,
                            aovShaders);
                        
                        if (aovName == "crypto_object" || aovName == "crypto_asset"
                            || aovName == "crypto_material") {
                            _renderDelegate->SetHasCryptomatte(true);
                            // Mirror the AOV-bindings path: also register the driver so that
                            // cryptomatte metadata (custom_attributes user data) can be looked
                            // up on it during GetRenderStats. Without this, custom-product
                            // cryptomatte drivers were silently dropped from the metadata pass.
                            _renderDelegate->RegisterCryptomatteDriver(customDriverName);
                        }
                        
                        std::string output = TfStringPrintf(
                            "%s %s %s %s", aovName.c_str(), arnoldTypes.outputString, renderVarFilterName,
                            customDriverName.c_str());
                        if (!renderVar.name.empty() && renderVar.name != renderVar.sourceName) {
                            output += TfStringPrintf(" %s", renderVar.name.c_str());
                        }
                        if (arnoldTypes.isHalf && !isDeepExrDriver) {
                            output += " HALF";
                        }
                        customRenderVar.output = AtString{output.c_str()};
                    }
                    customProduct.renderVars.push_back(customRenderVar);
                }

                if (isDeepExrDriver) {
                    // For deep exr AOVs, check for AOV-specific values
                    if (!tolerances.empty()) {
                        AiNodeSetArray(customProduct.driver, str::layer_tolerance, 
                            AiArrayConvert(tolerances.size(), 1, AI_TYPE_FLOAT, tolerances.data()));
                    } else {
                        AiNodeResetParameter(customProduct.driver, str::layer_tolerance);
                    }
                    if (!enableFiltering.empty()) {
                        AtArray *filteringArray = AiArrayAllocate(enableFiltering.size(), 1, AI_TYPE_BOOLEAN);
                        bool* filteringValues = static_cast<bool*>(AiArrayMap(filteringArray));
                        for (size_t i = 0; i < enableFiltering.size(); ++i)
                            filteringValues[i] = enableFiltering[i];
                        AiArrayUnmap(filteringArray);
                        AiNodeSetArray(customProduct.driver, str::layer_enable_filtering, filteringArray);
                    } else {
                        AiNodeResetParameter(customProduct.driver, str::layer_enable_filtering);
                    }  
                    if (!halfPrecision.empty()) {
                        AtArray *halfPrecisionArray = AiArrayAllocate(halfPrecision.size(), 1, AI_TYPE_BOOLEAN);
                        bool* halfPrecisionValues = static_cast<bool*>(AiArrayMap(halfPrecisionArray));
                        for (size_t i = 0; i < halfPrecision.size(); ++i)
                            halfPrecisionValues[i] = halfPrecision[i];
                        AiArrayUnmap(halfPrecisionArray);
                        AiNodeSetArray(customProduct.driver, str::layer_half_precision, halfPrecisionArray);

                    } else {
                        AiNodeResetParameter(customProduct.driver, str::layer_half_precision);
                    }
                }
                // Unlike the deep exr arrays above, there's no reset here as the compression was
                // already cleared before the RenderProduct parameters were read
                SetDriverExrCompressions(customProduct.driver, compressions);
                AiNodeSetPtr(customProduct.driver, str::input, imager);
                _customProducts.push_back(std::move(customProduct));
            }

            if (_customProducts.empty()) {
                // if we didn't manage to create any custom product, we want
                // the render delegate to clear its list. Otherwise the function
                // NeedsDelegateProductsUpdate will keep returning true,
                // triggering changes and the render will start over and over
                _renderDelegate->ClearDelegateRenderProducts();
            }
        }
        // Add custom products to the outputs list.
        if (!_customProducts.empty()) {
            for (const auto& product : _customProducts) {
                for (const auto& renderVar : product.renderVars) {
                    if (renderVar.writer != nullptr) {
                        aovShaders.push_back(renderVar.writer);
                    }
                    outputs.push_back(renderVar.output);
                }
            }
        }
        // finally add the user aov_shaders at the end so they can access all the AOVs
        aovShaders.insert(aovShaders.end(), _aovShaders.begin(), _aovShaders.end());

        // add the imager to the main driver
        AiNodeSetPtr(_mainDriver, str::input, imager);
        // Custom-product drivers also consume the imager. When only the imager
        // changed (needsDelegateProductsUpdate == false) the loop above did not
        // touch them, so propagate the new imager here.
        for (const auto& customProduct : _customProducts) {
            if (customProduct.driver != nullptr) {
                AiNodeSetPtr(customProduct.driver, str::input, imager);
            }
        }

        // Always set the outputs array (even if empty), otherwise a previous
        // frame's outputs remain on the options node and Arnold continues to write
        // to stale render buffers. We mirror the handling used below for
        // light_path_expressions and aov_shaders.
        if (!outputs.empty()) {
            AiNodeSetArray(
                _renderDelegate->GetOptions(), str::outputs,
                AiArrayConvert(static_cast<uint32_t>(outputs.size()), 1, AI_TYPE_STRING, outputs.data()));
        } else {
            AiNodeSetArray(_renderDelegate->GetOptions(), str::outputs, AiArray(0, 1, AI_TYPE_STRING));
        }
        AiNodeSetArray(
            _renderDelegate->GetOptions(), str::light_path_expressions,
            lightPathExpressions.empty() ? AiArray(0, 1, AI_TYPE_STRING)
                                         : AiArrayConvert(
                                               static_cast<uint32_t>(lightPathExpressions.size()), 1,
                                               AI_TYPE_STRING, lightPathExpressions.data()));
        AiNodeSetArray(
            _renderDelegate->GetOptions(), str::aov_shaders,
            aovShaders.empty()
                ? AiArray(0, 1, AI_TYPE_NODE)
                : AiArrayConvert(static_cast<uint32_t>(aovShaders.size()), 1, AI_TYPE_NODE, aovShaders.data()));
        int bufferWidth = width;
        int bufferHeight = height;
        if (hasWindowNDC) {
            int regionMinX = AiNodeGetInt(options, str::region_min_x);
            int regionMaxX = AiNodeGetInt(options, str::region_max_x);
            int regionMinY = AiNodeGetInt(options, str::region_min_y);
            int regionMaxY = AiNodeGetInt(options, str::region_max_y);
            // Arnold's region attributes use inclusive max coordinates, so a single
            // pixel region has regionMax == regionMin (size = max - min + 1 = 1).
            // The previous check `> 0` rejected such valid 1-pixel regions and fell
            // back to the framing width/height, causing the render buffer to be
            // allocated at the wrong size.
            if (regionMaxX >= regionMinX && regionMaxY >= regionMinY) {
                bufferWidth = regionMaxX - regionMinX + 1;
                bufferHeight = regionMaxY - regionMinY + 1;
            }
        }
        clearBuffers(_renderBuffers, true, bufferWidth, bufferHeight);
    }

    // Match coordinate-system projection cameras to the render frame aspect ratio now
    // that xres/yres are finalized for this render, so named-camera projections stay
    // independent of the render camera aspect / resolution. This only writes (and thus
    // only restarts the render) when the aspect actually changed.
    _renderDelegate->UpdateCoordSysCameraProjections();

    // Check if hydra still has pending changes that will be processed in the next iteration.
    bool hasPendingChanges = _renderDelegate->HasPendingChanges(
        GetRenderIndex(), cameraId,
        {AiNodeGetFlt(currentCamera, str::shutter_start), AiNodeGetFlt(currentCamera, str::shutter_end)});
    
    // If we still have pending Hydra changes, we don't want to start / update the render just yet,
    // as we'll receive shortly another sync. In particular in the case of batch renders, this prevents
    // from rendering the final scene #2154
    const auto renderStatus = hasPendingChanges ? 
        HdArnoldRenderParam::Status::Converging : renderParam->UpdateRender();
    _isConverged = renderStatus != HdArnoldRenderParam::Status::Converging;

    // We need to set the converged status of the render buffers.
    if (!aovBindings.empty()) {
        // Clearing all AOVs if render was aborted.
        if (renderStatus == HdArnoldRenderParam::Status::Aborted) {
            // When a windowNDC is active the actual render buffers are sized to
            // the data region, not to `width`/`height`. Using width/height here
            // would tell clearBuffers to wipe a window of the wrong dimensions,
            // leaving part of the buffer uncleared on abort.
            int abortWidth = width;
            int abortHeight = height;
            if (hasWindowNDC) {
                const int regionMinX = AiNodeGetInt(options, str::region_min_x);
                const int regionMaxX = AiNodeGetInt(options, str::region_max_x);
                const int regionMinY = AiNodeGetInt(options, str::region_min_y);
                const int regionMaxY = AiNodeGetInt(options, str::region_max_y);
                if (regionMaxX >= regionMinX && regionMaxY >= regionMinY) {
                    abortWidth = regionMaxX - regionMinX + 1;
                    abortHeight = regionMaxY - regionMinY + 1;
                }
            }
            clearBuffers(_renderBuffers, false, abortWidth, abortHeight);
        }
        for (auto& buffer : _renderBuffers) {
            if (buffer.second.buffer != nullptr) {
                buffer.second.buffer->SetConverged(_isConverged);
            }
        }
    }
}

bool HdArnoldRenderPass::_RenderBuffersChanged(const HdRenderPassAovBindingVector& aovBindings)
{
    if (aovBindings.size() != _renderBuffers.size()) {
        return true;
    }
    for (const auto& binding : aovBindings) {
        const auto it = _renderBuffers.find(binding.aovName);
        // The buffer pointer is part of the comparison: hydra can hand us a new buffer under an
        // unchanged name and settings, and the one we stored is freed memory by then.
        if (it == _renderBuffers.end() || it->second.settings != binding.aovSettings ||
            it->second.buffer != dynamic_cast<HdArnoldRenderBuffer*>(binding.renderBuffer)) {
            return true;
        }
    }

    return false;
}

void HdArnoldRenderPass::_ClearRenderBuffers()
{
#if ARNOLD_VERSION_NUM >= 70405
    
    AiNodeResetParameter(_renderDelegate->GetOptions(), str::drivers);
    // With Arnold 7.4.5.0 and up, arnold converts the options outputs strings as render_output nodes.
    // Here we are destroying the filters & drivers, but we also have to destroy the render_outputs
    // in order to avoid possible crashes during interactive updates. This can go away when we directly
    // create render outputs here
    if (!_renderDelegate->GetProceduralParent()) {
        AtNodeIterator* nodeIter = AiUniverseGetNodeIterator(_renderDelegate->GetUniverse(), AI_NODE_RENDER_OUTPUT);
        while (!AiNodeIteratorFinished(nodeIter))
        {
           AtNode *node = AiNodeIteratorGetNext(nodeIter);
           AiNodeDestroy(node);
        }
        AiNodeIteratorDestroy(nodeIter);
    }
#endif


    for (auto& buffer : _renderBuffers) {
        if (buffer.second.filter != nullptr) {
            _renderDelegate->DestroyArnoldNode(buffer.second.filter);
        }
        if (buffer.second.writer != nullptr) {
            _renderDelegate->DestroyArnoldNode(buffer.second.writer);
        }
        if (buffer.second.reader != nullptr) {
            _renderDelegate->DestroyArnoldNode(buffer.second.reader);
        }
    }
    decltype(_renderBuffers){}.swap(_renderBuffers);
}

#if PXR_VERSION >= 2308
HdArnoldRenderSettings*
HdArnoldRenderPass::_GetHydraRenderSettingsPrim() const
{
    HdArnoldRenderParam* renderParam =
        static_cast<HdArnoldRenderParam*>(
            static_cast<HdArnoldRenderDelegate*>(_renderDelegate)->GetRenderParam());
    return dynamic_cast<HdArnoldRenderSettings*>(
        GetRenderIndex()->GetBprim(HdPrimTypeTokens->renderSettings,
        renderParam->GetHydraRenderSettingsPrimPath()));
}
#endif

PXR_NAMESPACE_CLOSE_SCOPE
