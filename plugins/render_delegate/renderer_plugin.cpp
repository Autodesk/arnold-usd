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
#include "renderer_plugin.h"

#include <pxr/imaging/hd/rendererPluginRegistry.h>
// HdRendererPlugin::GetSceneIndexInputArgs and HdSceneIndexInputArgsSchema were added in HD_API_VERSION 90
// (USD 26.03), then renamed to GetSceneIndexCreateArgs and HdSceneIndexCreateArgsSchema in HD_API_VERSION 101
// (USD 26.08). Both schemas have the same fields.
#if HD_API_VERSION >= 101
#include <pxr/imaging/hd/sceneIndexCreateArgsSchema.h>
#elif HD_API_VERSION >= 90
#include <pxr/imaging/hd/sceneIndexInputArgsSchema.h>
#endif
#if HD_API_VERSION >= 90
#include <pxr/imaging/hd/renderDelegateInfo.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#endif

#include "render_delegate.h"

#include <constant_strings.h>
#include <pxr/base/tf/getenv.h>

PXR_NAMESPACE_OPEN_SCOPE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((houdini_renderer, "houdini:renderer"))
    (batchCommandLine)
    );

// clang-format on

// Register the Ai plugin with the renderer plugin system.
TF_REGISTRY_FUNCTION(TfType) { HdRendererPluginRegistry::Define<HdArnoldRendererPlugin>(); }

HdRenderDelegate* HdArnoldRendererPlugin::CreateRenderDelegate() { return new HdArnoldRenderDelegate(false, str::t_hydra, nullptr, AI_SESSION_INTERACTIVE); }

HdRenderDelegate* HdArnoldRendererPlugin::CreateRenderDelegate(const HdRenderSettingsMap& settingsMap)
{
    TfToken context = str::t_hydra;
    bool isBatch = false;
    AtSessionMode sessionType = AI_SESSION_INTERACTIVE;    
    const auto* houdiniRenderer = TfMapLookupPtr(settingsMap, _tokens->houdini_renderer);
    if (houdiniRenderer != nullptr &&
        ((houdiniRenderer->IsHolding<TfToken>() && houdiniRenderer->UncheckedGet<TfToken>() == str::t_husk) ||
         (houdiniRenderer->IsHolding<std::string>() &&
          houdiniRenderer->UncheckedGet<std::string>() == str::t_husk.GetString()))) {
        context = str::t_husk;
        isBatch = true;
        // We set the session type to batch since we're batch rendering.
        // However, the husk command line can specify an amount of frames with the -n argument, 
        // in which case the session is only created once and each new frame is treated as
        // being interactive changes. Therefore, if the -n argument is used to render multiple frames
        // we roll back to an interactive session
        sessionType = AI_SESSION_BATCH;
        for (const auto& setting : settingsMap) {
            if (setting.first != _tokens->batchCommandLine) 
                continue;
            if (setting.second.IsHolding<VtStringArray>()) {
                const VtStringArray &commandLine = setting.second.UncheckedGet<VtArray<std::string>>();
                for (unsigned int i = 0; i < commandLine.size(); ++i) {
                    if ((commandLine[i] == "-n") 
                            && i < commandLine.size() - 2) {
                        int numFrames = std::atoi(commandLine[++i].c_str());
                        if (numFrames > 1) {
                            // We need an interactive session since we're rendering 
                            // multiple frames in a single render session
                            sessionType = AI_SESSION_INTERACTIVE;                    
                        }
                        break;                    
                    }
                }
            }
        }
    }

    // kick hydra specific settings
    if (const VtValue *value = TfMapLookupPtr(settingsMap, TfToken("arnold:is_batch"))) {
        isBatch = value->UncheckedGet<bool>();
    }
    if (const VtValue *value = TfMapLookupPtr(settingsMap, TfToken("arnold:context"))) {
        context = value->UncheckedGet<TfToken>();
    }
    AtUniverse *universe = nullptr;
    if (const VtValue *value = TfMapLookupPtr(settingsMap, TfToken("arnold:universe"))) {
        universe = static_cast<AtUniverse*>(value->UncheckedGet<void *>());
    }
    if (const VtValue *value = TfMapLookupPtr(settingsMap, TfToken("arnold:session_type"))) {
        sessionType = value->UncheckedGet<AtSessionMode>();
    }
    AtNode* procParent = nullptr;
    if (const VtValue *value = TfMapLookupPtr(settingsMap, TfToken("arnold:procedural_parent"))) {
        procParent = static_cast<AtNode*>(value->UncheckedGet<void *>());
    }

    if (isBatch && TfGetenv("ARNOLD_FORCE_ABORT_ON_LICENSE_FAIL", "0") != "0" && !AiLicenseIsAvailable()) {
        AiMsgError("Arborting: ARNOLD_FORCE_ABORT_ON_LICENSE_FAIL is set and Arnold license not found");
        return nullptr;
    }

    HdRenderDelegate* delegate = new HdArnoldRenderDelegate(isBatch, context, universe, sessionType, procParent);

    for (const auto& setting : settingsMap) {
        delegate->SetRenderSetting(setting.first, setting.second);
    }
    return delegate;
}

void HdArnoldRendererPlugin::DeleteRenderDelegate(HdRenderDelegate* renderDelegate) { delete renderDelegate; }

// The bool/no-argument IsSupported overloads were removed from HdRendererPlugin in USD 26.08
// (HD_API_VERSION 103), in favor of the HdRendererCreateArgsSchema overload defined below.
#if PXR_VERSION < 2608
#ifdef USD_HAS_RENDERER_PLUGIN_GPU_ENABLE_PARAM
bool HdArnoldRendererPlugin::IsSupported(bool /*gpuEnabled*/) const { return true; }
#else
bool HdArnoldRendererPlugin::IsSupported() const { return true; }
#endif
#endif // PXR_VERSION < 2608
#if PXR_VERSION >= 2511
bool HdArnoldRendererPlugin::IsSupported(
    HdRendererCreateArgs const &rendererCreateArgs, std::string *reasonWhyNot) const
{
    return true;
};
#endif

#if HD_API_VERSION >= 90
namespace {

#if HD_API_VERSION >= 101
using _SceneIndexArgsSchema = HdSceneIndexCreateArgsSchema;
#else
using _SceneIndexArgsSchema = HdSceneIndexInputArgsSchema;
#endif

HdContainerDataSourceHandle _SceneIndexArgs()
{
    const auto boolDataSource = [](bool value) { return HdRetainedTypedSampledDataSource<bool>::New(value); };
    return _SceneIndexArgsSchema::Builder()
        .SetMotionBlurSupport(boolDataSource(true))
        .SetCameraMotionBlurSupport(boolDataSource(true))
        .SetLegacyRenderDelegateInfo(
            HdRetainedTypedSampledDataSource<HdRenderDelegateInfo>::New(HdArnoldRenderDelegate::GetRenderDelegateInfo()))
        .Build();
}

} // namespace

#if HD_API_VERSION >= 101
HdContainerDataSourceHandle HdArnoldRendererPlugin::GetSceneIndexCreateArgs() const { return _SceneIndexArgs(); }
#else
HdContainerDataSourceHandle HdArnoldRendererPlugin::GetSceneIndexInputArgs() const { return _SceneIndexArgs(); }
#endif
#endif // HD_API_VERSION >= 90

PXR_NAMESPACE_CLOSE_SCOPE
