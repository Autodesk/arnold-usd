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
/// @file render_pass.h
///
/// Utilities for handling Render Passes.
#pragma once

#include <pxr/pxr.h>
#include "api.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/renderPass.h>

#include "hdarnold.h"

#include "render_buffer.h"
#include "render_delegate.h"

#include <ai.h>

PXR_NAMESPACE_OPEN_SCOPE

class HdArnoldRenderSettings;

/// Utility class for handling Render Passes.
class HdArnoldRenderPass : public HdRenderPass {
public:
    /// Constructor for HdArnoldRenderPass.
    ///
    /// @param renderDelegate Pointer to the Render Delegate.
    /// @param index Pointer to the Render Index.
    /// @param collection RPrim Collection to bind for rendering.
    HDARNOLD_API
    HdArnoldRenderPass(
        HdArnoldRenderDelegate* renderDelegate, HdRenderIndex* index, const HdRprimCollection& collection);
    /// Destructor for HdArnoldRenderPass.
    HDARNOLD_API
    ~HdArnoldRenderPass() override;

    /// Returns true if the render has converged.
    ///
    /// @return True if the render has converged.
    bool IsConverged() const override { return _isConverged; }

protected:
    /// Executing the Render Pass.
    ///
    /// This function is continously executed, until IsConverged returns true.
    ///
    /// @param renderPassState Pointer to the Hydra Render Pass State.
    /// @param renderTags List of tags to render, currently unused.
    HDARNOLD_API
    void _Execute(const HdRenderPassStateSharedPtr& renderPassState, const TfTokenVector& renderTags) override;

    /// Computes the camera values reported through GetRenderStats() and hands them to the delegate.
    ///
    /// @param renderPassState Pointer to the Hydra Render Pass State.
    void _UpdateStatsCamera(const HdRenderPassStateSharedPtr& renderPassState);

    /// Tells if the aov bindings has changed.
    ///
    /// \param aovBindings Hydra AOV bindings from the render pass.
    /// \return Returns true if the aov bindings are the same, false otherwise.
    HDARNOLD_API
    bool _RenderBuffersChanged(const HdRenderPassAovBindingVector& aovBindings);

    /// Clears render buffers and destroys any assigned filter.
    HDARNOLD_API
    void _ClearRenderBuffers();

#if PXR_VERSION >= 2308
    /// Gets the driving hydra render settings prim.
    ///
    /// @return Pointer to the HdArnoldRenderSettings prim.
    HdArnoldRenderSettings* _GetHydraRenderSettingsPrim() const;
#endif

private:
    HdArnoldRenderBufferStorage _renderBuffers;   ///< Render buffer storage.
    std::vector<AtNode*> _aovShaders;             ///< Pointer to list of user aov shaders

    HdArnoldRenderDelegate* _renderDelegate; ///< Pointer to the Render Delegate.
    AtNode* _camera = nullptr;               ///< Pointer to the Arnold Camera.
    AtNode* _defaultFilter = nullptr;        ///< Pointer to the default Arnold Filter.
    AtNode* _closestFilter = nullptr;        ///< Pointer to the closest Arnold Filter.
    AtNode* _mainDriver = nullptr;           ///< Pointer to the Arnold Driver writing color, position and depth.
    AtNode* _primIdWriter = nullptr;         ///< Pointer to the Arnold prim ID writer shader.
    AtNode* _primIdReader = nullptr;         ///< Pointer to the Arnold prim ID reader shader.

    struct CustomRenderVar {
        /// Definition for the output string.
        AtString output;
        /// Optional writer node for each AOV.
        AtNode* writer = nullptr;
        /// Optional reader node for each AOV.
        AtNode* reader = nullptr;
        /// Optional per-RenderVar filter node. Previously the AOV-specific filter
        /// returned by _CreateFilter was only referenced from the output string and
        /// never destroyed, leaking one Arnold filter per RenderVar on every
        /// custom-product rebuild.
        AtNode* filter = nullptr;
    };

    // Each arnold driver can handle multiple AOVs.
    struct CustomProduct {
        /// List of the RenderVars.
        std::vector<CustomRenderVar> renderVars;
        /// Custom driver.
        AtNode* driver = nullptr;
        /// Filter for the custom driver.
        AtNode* filter = nullptr;
    };

    std::vector<CustomProduct> _customProducts; ///< List of Custom Render Products.

    GfMatrix4d _viewMtx; ///< View matrix of the camera.
    GfMatrix4d _projMtx; ///< Projection matrix of the camera.

    /// Scratch buffer of zero bytes used to clear HdArnoldRenderBuffers between
    /// render iterations. Kept as a per-instance member so it grows monotonically
    /// without being shared across HdArnoldRenderPass instances (which would
    /// be the case for a function-local static).
    std::vector<uint8_t> _zeroData;

    CameraUtilFraming _framing;
    SdfPath _conformedCameraId; ///< The scene camera conformed to the host framing, see HdArnoldCamera::SetHostConform.

    // Window NDC region, that can be used for overscan, or to adjust the frustum
    GfVec4f _windowNDC =  GfVec4f(0.f, 0.f, 1.f, 1.f);

    bool _acceleratedViewport = false;
    bool _useFraming = false;           ///< The host framing is used to place the film and the data window.
    bool _framingWarned = false;        ///< The data window warning has been issued, avoids flooding the log.
    bool _acceleratedFramingWarned = false; ///< Same for the accelerated viewport warning.
    bool _isConverged = false;          ///< State of the render convergence.
};

PXR_NAMESPACE_CLOSE_SCOPE
