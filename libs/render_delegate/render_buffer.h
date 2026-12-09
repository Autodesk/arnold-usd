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
/// @file render_delegate/render_buffer.h
///
/// Utilities to store and load rendered data.
#pragma once

#include <pxr/pxr.h>

#include "api.h"
#include "config.h"

#include "hdarnold.h"

#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>

#include <atomic>
#include <mutex>
#include <unordered_map>

struct AtNode;

PXR_NAMESPACE_OPEN_SCOPE

class HdArnoldRenderDelegate;

/// Utility class for handling render data.
class HdArnoldRenderBuffer : public HdRenderBuffer {
public:
    HDARNOLD_API
    HdArnoldRenderBuffer(HdArnoldRenderDelegate* renderDelegate, const SdfPath& id);

    HDARNOLD_API
    ~HdArnoldRenderBuffer() override = default;

    HDARNOLD_API
    bool Allocate(const GfVec3i& dimensions, HdFormat format, bool multiSampled) override;

    /// Get the buffer's width.
    ///
    /// @return The width of the buffer.
    virtual unsigned int GetWidth() const override { return _width; }
    /// Get the buffer's height.
    ///
    /// @return The height of the buffer.
    unsigned int GetHeight() const override { return _height; }
    /// Get the buffer's depth.
    ///
    /// @return Always one, as this is a 2d buffer.
    unsigned int GetDepth() const override { return 1; }
    /// Get the buffer's per-pixel format.
    virtual HdFormat GetFormat() const override { return _format; }

    /// Get whether the buffer is multisampled.
    /// @return True if multisampled, false otherwise.
    bool IsMultiSampled() const override { return true; }

    /// Map the buffer for reading.
    /// @return The render buffer mapped to memory.
    HDARNOLD_API
    void* Map() override;
    /// Unmap the buffer. It is no longer safe to read from the buffer.
    HDARNOLD_API
    void Unmap() override;
    /// Return whether the buffer is currently mapped by anybody.
    ///
    /// @return True if mapped, false otherwise.
    HDARNOLD_API
    bool IsMapped() const override;

    /// Returns the GPU texture backing this render buffer, wrapped in a VtValue.
    /// Returns an empty VtValue when no Hgi was provided (CPU path), and always when built with
    /// DIRECT_OUTPUTS_CPU_BUFFER, where Map() reads the accelerated viewport back instead.
    HDARNOLD_API
    VtValue GetResource(bool multiSampled) const override;


    /// Resolve the buffer so that reads reflect the latest writes.
    /// This buffer does not need any resolving.
    void Resolve() override {}

    /// Return whether the buffer is converged (whether the renderer is
    /// still adding samples or not).
    ///
    /// @return True if converged, false otherwise.
    bool IsConverged() const override { return _converged; }

    /// Sets the convergence of the render buffer.
    ///
    /// @param converged True if the render buffer is converged, false otherwise.
    void SetConverged(bool converged) { _converged = converged; }

    bool IsEmpty() const { return _buffer.empty() && !_texture && !_aovTexture; }

    HDARNOLD_API
    void WriteBucket(
        unsigned int bucketXO, unsigned int bucketYo, unsigned int bucketWidth, unsigned int bucketHeight,
        HdFormat format, const void* bucketData);
    
    /// Utility class for storing render buffers.
    struct BufferDefinition {
        HdAovSettingsMap settings;              ///< Filter and AOV settings for the Render Buffer.
        HdArnoldRenderBuffer* buffer = nullptr; ///< HdArnoldRenderBuffer pointer.
        AtNode* filter = nullptr;               ///< Arnold filter.
        AtNode* writer = nullptr;               ///< Arnold AOV write node for primvar AOVs.
        AtNode* reader = nullptr;               ///< Arnold user data reader for primvar AOVs.
        VtValue clearValue;                     ///< Clear value of the AOV binding.

        /// Default constructor.
        BufferDefinition() = default;
        
    };

    /// Provide the host Hgi instance to take the GPU path. Passing nullptr keeps the CPU path active.
    /// The GPU textures are created lazily by EnsureGpuTexture().
    HDARNOLD_API
    void SetHgi(Hgi* hgi);

#ifdef ACCELERATED_VIEWPORT_GL_TEXTURES
    /// Ensures the GPU textures have been created with a valid GL id, and destroys the textures queued on the
    /// render delegate. Only call this with the GL context current (GetResource() does): Hgi textures must be
    /// created and destroyed on the main thread.
    HDARNOLD_API
    void EnsureGpuTexture();
#endif

    /// Returns true if this buffer is backed by a GPU texture.
    bool HasGpuTexture() const { return static_cast<bool>(_texture); }

    /// Provide the Arnold AOV name used when calling AiGetRenderOutput on this buffer. An empty name means the
    /// buffer has no Arnold output to read back.
    HDARNOLD_API
    void SetAovName(const TfToken& aovName)
    {
        if (_aovName != aovName) {
            _readbackWarned = false;
            _hasReadback = false;
        }
        _aovName = aovName;
    }

#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
    /// Marks the buffer as read back from Arnold's direct outputs by Map(), rather than written by the driver.
    ///
    /// @param directOutput Whether the accelerated viewport reads this buffer.
    HDARNOLD_API
    void SetDirectOutput(bool directOutput);

    /// Provide the size of the render region Arnold renders, which is what AiGetRenderOutput copies.
    ///
    /// Call this after HdArnoldRenderParam::ResetViewportUpdate(), so a readback never pairs the new size with a
    /// frame rendered at the old one.
    ///
    /// @param width Region width.
    /// @param height Region height.
    HDARNOLD_API
    void SetRegionSize(unsigned int width, unsigned int height);
#endif

    /// Fills the CPU buffer with a clear value, leaving its allocation alone.
    ///
    /// An AOV that Arnold stops writing keeps whatever the last render left in it, which the host keeps reading:
    /// stale ids in the primId AOV pick the wrong prims. The pixels Arnold doesn't render, and the components an
    /// AOV with fewer components than the buffer doesn't write (like the alpha of an RGB AOV in a 4 component
    /// buffer), keep the clear value. Like WriteBucket(), this does nothing to the buffers that Arnold's direct
    /// outputs fill for the accelerated viewport.
    ///
    /// @param clearValue Clear value of the AOV binding: a float, double or int, or a GfVec2/3/4 of floats,
    ///  doubles or ints. The components it doesn't provide are zero, an empty or unsupported value zeroes the buffer.
    HDARNOLD_API
    void Clear(const VtValue& clearValue = VtValue());

private:
    /// Deallocates the data stored in the buffer.
    HDARNOLD_API
    void _Deallocate() override;

    /// Hands the GPU textures to the render delegate, which destroys them on the GL thread.
    void _QueueTexturesForDestruction();

    /// WriteBucket() for a caller already holding the buffer's mutex.
    void _WriteBucketUnlocked(
        unsigned int bucketXO, unsigned int bucketYO, unsigned int bucketWidth, unsigned int bucketHeight,
        HdFormat format, const void* bucketData);

#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
    /// Copies Arnold's latest direct output for this buffer's AOV into the CPU buffer with AiGetRenderOutput(),
    /// for hosts that read the accelerated viewport through Map() rather than GetResource(). Caller holds the
    /// buffer's mutex.
    void _ReadDirectOutput();
#endif

#ifdef ACCELERATED_VIEWPORT_GL_TEXTURES
    /// Blit from _aovTexture into _texture with a Y flip (Arnold top-origin -> OpenGL).
    /// @return True if _texture was updated, false to use _aovTexture as-is.
    bool _FlipAovToDisplayTexture() const;
#endif

    std::vector<uint8_t> _buffer;                    ///< Storing render data (CPU path only).
#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
    std::vector<uint8_t> _readBuffer;                ///< AiGetRenderOutput() target, in Arnold's layout.
#endif
    Hgi* _hgi = nullptr;                             ///< Borrowed Hgi instance, owned by the render delegate's host.
    mutable HgiTextureHandle _aovTexture;            ///< AiGetRenderOutput target (Arnold image-space Y).
    mutable HgiTextureHandle _texture;               ///< Hydra-facing texture after Y flip (GPU path only).
    std::atomic<bool> _gpuInit = false;
    std::mutex _mutex;                               ///< Mutex for the parallel writes.
    unsigned int _width = 0;                         ///< Buffer width.
    unsigned int _height = 0;                        ///< Buffer height.
#if defined(SUPPORT_ACCELERATED_VIEWPORT) && defined(DIRECT_OUTPUTS_CPU_BUFFER)
    bool _directOutput = false;                      ///< Read back from Arnold's direct outputs by Map().
    unsigned int _regionWidth = 0;                   ///< Width of the render region Arnold renders.
    unsigned int _regionHeight = 0;                  ///< Height of the render region Arnold renders.
#endif
    HdFormat _format = HdFormat::HdFormatUNorm8Vec4; ///< Internal format of the buffer.
    HdArnoldRenderDelegate* _renderDelegate = nullptr; ///< Borrowed delegate pointer for accessing the render session.
    bool _converged = false;                         ///< Store if the render buffer has converged.
    TfToken _aovName;                                ///< AOV name passed to AiGetRenderOutput.
    mutable bool _readbackWarned = false;            ///< Keeps a failing readback from warning on every redraw.
    mutable bool _hasReadback = false;               ///< _texture holds the result of a successful readback.
    bool _mapped = false;                            ///< Whether Map() left the mutex held; consulted by Unmap().
};

using HdArnoldRenderBufferStorage =
    std::unordered_map<TfToken, HdArnoldRenderBuffer::BufferDefinition, TfToken::HashFunctor>;

PXR_NAMESPACE_CLOSE_SCOPE
