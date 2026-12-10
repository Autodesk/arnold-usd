// Regression test for #451: the render buffers must be cleared to the clearValue of their AOV binding.
//
// The render delegate cleared every render buffer to 0, whatever the clearValue of the AOV binding. The pixels Arnold
// doesn't render, and the components an AOV doesn't write (the alpha of an RGB or VECTOR AOV rendered in a 4
// component buffer), must keep the clear value instead, like hdEmbree and Storm do: usdview and the Hydra task
// controller clear the color with the clear color, the depth to 1 and the ids to -1.
//
// The test builds an HdArnoldRenderDelegate directly, like test_2851, and renders an empty scene through a host framing
// whose data window is a part of the render buffers, like usdview does when it crops to the camera viewport. Every
// pixel outside of the data window must hold the clear value, the ones inside what Arnold rendered.
//
// Like test_2719, no Arnold plugin is loaded: this executable statically links USD, and loading usd_proc, which embeds
// its own copy of USD, could crash the process (see testsuite/common/usd_proc_guard.cpp).
#include <ai.h>

#include <render_buffer.h>
#include <render_delegate.h>
#include <render_param.h>

#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/tokens.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

bool g_success = true;

bool Check(bool condition, const std::string& message)
{
    if (!condition) {
        AiMsgError("[test_451] %s", message.c_str());
        g_success = false;
    }
    return condition;
}

constexpr int kWidth = 32;
constexpr int kHeight = 24;
// The data window, y-down like the host framing: away from the buffer origin, and not centered vertically so a
// flipped image is caught.
const GfRect2i kDataWindow(GfVec2i(8, 2), 16, 16);

HdArnoldRenderParam::Status RunToCompletion(HdArnoldRenderParam* renderParam, int timeoutMs)
{
    const auto start = std::chrono::steady_clock::now();
    HdArnoldRenderParam::Status status = HdArnoldRenderParam::Status::Converging;
    while (status == HdArnoldRenderParam::Status::Converging) {
        status = renderParam->UpdateRender();
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        if (elapsed.count() > timeoutMs)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return status;
}

HdRenderPassAovBinding Binding(const TfToken& aovName, HdRenderBuffer* buffer, const VtValue& clearValue)
{
    HdRenderPassAovBinding binding;
    binding.aovName = aovName;
    binding.renderBuffer = buffer;
    binding.renderBufferId = buffer->GetId();
    binding.clearValue = clearValue;
    return binding;
}

// Whether the pixel, in the buffer layout (bottom row first), is in the data window (y-down).
bool InDataWindow(int x, int row)
{
    const int y = kHeight - 1 - row;
    return kDataWindow.Contains(GfVec2i(x, y));
}

std::string PixelName(const char* buffer, int x, int row)
{
    return std::string(buffer) + " pixel (" + std::to_string(x) + ", " + std::to_string(kHeight - 1 - row) + ")";
}

// Checks every component of every pixel of a buffer against the clear value outside of the data window, and the
// expected rendered value inside, reporting the first mismatch of each.
template <typename T, int N>
void CheckBuffer(
    const char* name, HdArnoldRenderBuffer& buffer, const T (&clearValue)[N], const T (&renderedValue)[N],
    bool checkRendered = true)
{
    const auto* data = static_cast<const T*>(buffer.Map());
    if (!Check(data != nullptr, std::string("The ") + name + " buffer can't be mapped")) {
        buffer.Unmap();
        return;
    }
    bool clearOk = true;
    bool renderedOk = true;
    for (int row = 0; row < kHeight; ++row) {
        for (int x = 0; x < kWidth; ++x) {
            const T* pixel = data + (row * kWidth + x) * N;
            const bool inside = InDataWindow(x, row);
            if (inside && !checkRendered)
                continue;
            const T* expected = inside ? renderedValue : clearValue;
            for (int c = 0; c < N; ++c) {
                if (pixel[c] == expected[c])
                    continue;
                bool& ok = inside ? renderedOk : clearOk;
                if (ok) {
                    Check(false, PixelName(name, x, row) + " component " + std::to_string(c) + " is " +
                                     std::to_string(pixel[c]) + " instead of " + std::to_string(expected[c]) +
                                     (inside ? " (rendered)" : " (clear value)"));
                }
                ok = false;
            }
        }
    }
    buffer.Unmap();
}

} // namespace

int main(int, char**)
{
    // See test_2719: only the usd_proc guard is in the plugin path, so no usd_proc gets loaded
    const char* guardPath = std::getenv("USD_PROCEDURAL_GUARD_PATH");
#ifdef _WIN32
    _putenv_s("ARNOLD_PLUGIN_PATH", guardPath ? guardPath : "");
#else
    if (guardPath)
        setenv("ARNOLD_PLUGIN_PATH", guardPath, 1);
    else
        unsetenv("ARNOLD_PLUGIN_PATH");
#endif

    AiBegin(AI_SESSION_INTERACTIVE);
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);

    {
        HdArnoldRenderDelegate delegate(false, TfToken());
        delegate.SetRenderSetting(TfToken("arnold:global:AA_samples"), VtValue(1));

        HdRenderIndex* renderIndex = HdRenderIndex::New(&delegate, HdDriverVector());
        Check(renderIndex != nullptr, "Could not create the render index");
        if (renderIndex != nullptr) {
            HdRenderPassSharedPtr renderPass = delegate.CreateRenderPass(
                renderIndex, HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->hull)));
            HdRenderPassStateSharedPtr renderPassState = delegate.CreateRenderPassState();

            const GfVec3i dimensions(kWidth, kHeight, 1);
            HdArnoldRenderBuffer colorBuffer(&delegate, SdfPath("/colorBuffer"));
            colorBuffer.Allocate(dimensions, HdFormatFloat32Vec4, false);
            HdArnoldRenderBuffer depthBuffer(&delegate, SdfPath("/depthBuffer"));
            depthBuffer.Allocate(dimensions, HdFormatFloat32, false);
            HdArnoldRenderBuffer primIdBuffer(&delegate, SdfPath("/primIdBuffer"));
            primIdBuffer.Allocate(dimensions, HdFormatInt32, false);
            // A VECTOR AOV in a 4 component buffer, Arnold only writes the first 3 components
            HdArnoldRenderBuffer normalBuffer(&delegate, SdfPath("/normalBuffer"));
            normalBuffer.Allocate(dimensions, HdFormatFloat32Vec4, false);

            const float colorClear[4] = {0.25f, 0.5f, 0.75f, 1.0f};
            // Hosts clear the depth to 1, which is also the normalized depth of the background (HYDRA_NORMALIZE_DEPTH):
            // another value tells the rendered pixels apart.
            const float depthClear[1] = {0.5f};
            const int primIdClear[1] = {-1};
            const float normalClear[4] = {0.125f, 0.375f, 0.625f, 1.0f};

            HdRenderPassAovBinding normalBinding =
                Binding(TfToken("N"), &normalBuffer, VtValue(GfVec4f(normalClear)));
            normalBinding.aovSettings[TfToken("sourceName")] = VtValue(std::string("N"));
            normalBinding.aovSettings[TfToken("sourceType")] = VtValue(TfToken("raw"));
            normalBinding.aovSettings[TfToken("dataType")] = VtValue(TfToken("normal3f"));
            renderPassState->SetAovBindings({
                Binding(HdAovTokens->color, &colorBuffer, VtValue(GfVec4f(colorClear))),
                Binding(HdAovTokens->depth, &depthBuffer, VtValue(depthClear[0])),
                Binding(HdAovTokens->primId, &primIdBuffer, VtValue(primIdClear[0])),
                normalBinding,
            });
            // The display window is the data window, away from the buffer origin: like usdview cropping to the
            // camera viewport, Arnold only renders the data window of the buffers.
            renderPassState->SetFraming(CameraUtilFraming(
                GfRange2f(GfVec2f(kDataWindow.GetMin()), GfVec2f(kDataWindow.GetMax() + GfVec2i(1, 1))),
                kDataWindow));

            renderPass->Execute(renderPassState, TfTokenVector{HdRenderTagTokens->geometry});
            auto* renderParam = static_cast<HdArnoldRenderParam*>(delegate.GetRenderParam());
            const auto status = RunToCompletion(renderParam, 60000);
            Check(status == HdArnoldRenderParam::Status::Converged, "Render did not converge");
            // Hydra executes the render pass until the buffers are converged
            renderPass->Execute(renderPassState, TfTokenVector{HdRenderTagTokens->geometry});

            // The scene is empty: Arnold renders a transparent black background without any prim, and no normal.
            // It writes every component of the color, so the alpha of the clear color doesn't show through, but only
            // the first 3 of the normal: its 4th one keeps the clear value.
            const float colorRendered[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            const int primIdRendered[1] = {-1};
            const float normalRendered[4] = {0.0f, 0.0f, 0.0f, normalClear[3]};
            CheckBuffer("color", colorBuffer, colorClear, colorRendered);
            // The background depth is Arnold's, only check it isn't the clear value below
            CheckBuffer("depth", depthBuffer, depthClear, depthClear, false);
            CheckBuffer("primId", primIdBuffer, primIdClear, primIdRendered);
            CheckBuffer("N", normalBuffer, normalClear, normalRendered);

            const auto* depth = static_cast<const float*>(depthBuffer.Map());
            if (depth != nullptr) {
                const int row = kHeight - 1 - kDataWindow.GetMinY();
                const float rendered = depth[row * kWidth + kDataWindow.GetMinX()];
                AiMsgInfo("[test_451] rendered background depth: %g", rendered);
                Check(rendered != depthClear[0], "The depth of the data window wasn't rendered");
            }
            depthBuffer.Unmap();

            renderPass.reset();
            delete renderIndex;
        }
    }

    AiEnd();
    return g_success ? 0 : 1;
}
