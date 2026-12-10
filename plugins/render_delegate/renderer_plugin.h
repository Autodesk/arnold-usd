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
/// @file renderer_plugin.h
///
/// Renderer plugin for the Render Delegate.
#pragma once

#include <pxr/pxr.h>
#include "api.h"

#include "hdarnold.h"

#include <pxr/imaging/hd/rendererPlugin.h>
#include <pxr/imaging/hd/version.h>

PXR_NAMESPACE_OPEN_SCOPE

class HdArnoldRendererPlugin final : public HdRendererPlugin {
public:
    /// Default constructor for HdArnoldRendererPlugin.
    HDARNOLD_API
    HdArnoldRendererPlugin() = default;
    /// Default destructor for HdArnoldRendererPlugin.
    HDARNOLD_API
    ~HdArnoldRendererPlugin() override = default;

    /// This class does not support copying.
    HdArnoldRendererPlugin(const HdArnoldRendererPlugin&) = delete;
    /// This class does not support copying.
    HdArnoldRendererPlugin& operator=(const HdArnoldRendererPlugin&) = delete;

    /// Creates a new Arnold Render Delegate.
    ///
    /// @return Pointer to the newly created Arnold Render Delegate.
    HDARNOLD_API
    HdRenderDelegate* CreateRenderDelegate() override;

    /// Factory a Render Delegate object, that Hydra can use to
    /// factory prims and communicate with a renderer.  Pass in initial
    /// settings.
    ///
    /// @param settingsMap Initial render settings for the Render Delegate.
    /// @return Pointer to the newly created Arnold Render Delegate.
    HDARNOLD_API
    HdRenderDelegate* CreateRenderDelegate(const HdRenderSettingsMap& settingsMap) override;

    /// Deletes an Arnold Render Delegate.
    ///
    /// @param renderDelegate Pointer to the Arnold Render Delegate to delete.
    HDARNOLD_API
    void DeleteRenderDelegate(HdRenderDelegate* renderDelegate) override;

    /// Returns true if the Render Delegate is supported.
    ///
    /// @return Value indicating if the Render Delegate is supported.
    // The bool/no-argument IsSupported overloads were removed from HdRendererPlugin in USD 26.08
    // (HD_API_VERSION 103), in favor of the HdRendererCreateArgsSchema overload declared below.
#if PXR_VERSION < 2608
    HDARNOLD_API
#ifdef USD_HAS_RENDERER_PLUGIN_GPU_ENABLE_PARAM
    bool IsSupported(bool gpuEnabled = true) const override;
#else
    bool IsSupported() const override;
#endif
#endif // PXR_VERSION < 2608

#if PXR_VERSION >= 2511
    bool IsSupported(
        HdRendererCreateArgs const& rendererCreateArgs, std::string* reasonWhyNot = nullptr) const override;
#endif

    // GetSceneIndexInputArgs was added in HD_API_VERSION 90 (USD 26.03) and renamed to GetSceneIndexCreateArgs
    // in HD_API_VERSION 101 (USD 26.08).
#if HD_API_VERSION >= 101
    /// Returns the arguments applications should pass to the scene indices they create, following
    /// HdSceneIndexCreateArgsSchema.
    ///
    /// @return Container data source describing motion blur support and the legacy render delegate info.
    HDARNOLD_API
    HdContainerDataSourceHandle GetSceneIndexCreateArgs() const override;
#elif HD_API_VERSION >= 90
    /// Returns the arguments applications should pass to the scene indices they create, following
    /// HdSceneIndexInputArgsSchema.
    ///
    /// @return Container data source describing motion blur support and the legacy render delegate info.
    HDARNOLD_API
    HdContainerDataSourceHandle GetSceneIndexInputArgs() const override;
#endif
};

PXR_NAMESPACE_CLOSE_SCOPE
