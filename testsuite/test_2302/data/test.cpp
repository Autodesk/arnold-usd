// Regression test for #2302: husk -o accepts a comma separated list of filenames, one per render product in order.
// husk sets each of them as the productName of its product in the delegateRenderProducts render setting, and also gives
// the whole -o value to the render delegate in the batchCommandLine render setting. The render delegate used that whole
// value as the filename of the first product holding the beauty, so it was written to "a.exr,b.exr".
//
// husk is the only host setting delegateRenderProducts, and its layout (a VtArray of HdAovSettingsMap, see
// https://www.sidefx.com/docs/hdk/_h_d_k__u_s_d_hydra.html#HDK_USDHydraHuskDRP) isn't wrapped in python, so this test
// builds the render settings husk sets in C++, like test_2851, renders, and checks the images that are written.
//
// Like test_2719, no Arnold plugin is loaded: this executable statically links USD, and loading usd_proc, which embeds
// its own copy of USD, could crash the process (see testsuite/common/usd_proc_guard.cpp).
#include <ai.h>

#include <render_buffer.h>
#include <render_delegate.h>
#include <render_param.h>

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPass.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/tokens.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

bool g_success = true;

bool Check(bool condition, const std::string& message)
{
    if (!condition) {
        AiMsgError("[test_2302] %s", message.c_str());
        g_success = false;
    }
    return condition;
}

using DataType = VtArray<HdAovSettingsMap>;

// A RenderVar as husk sends it
HdAovSettingsMap RenderVar(const std::string& sourceName, const std::string& dataType)
{
    HdAovSettingsMap aovSettings;
    aovSettings[TfToken("driver:parameters:aov:name")] = VtValue(sourceName);

    HdAovSettingsMap renderVar;
    renderVar[TfToken("sourceName")] = VtValue(sourceName);
    renderVar[TfToken("sourceType")] = VtValue(TfToken("raw"));
    renderVar[TfToken("dataType")] = VtValue(TfToken(dataType));
    renderVar[TfToken("aovDescriptor.aovSettings")] = VtValue(aovSettings);
    return renderVar;
}

// An arnold RenderProduct, whose productName husk has already replaced by its filename in the -o list
HdAovSettingsMap Product(const std::string& productName, const HdAovSettingsMap& renderVar)
{
    HdAovSettingsMap product;
    product[TfToken("productType")] = VtValue(TfToken("arnold"));
    product[TfToken("productName")] = VtValue(TfToken(productName));
    product[TfToken("arnold:driver")] = VtValue(std::string("driver_exr"));
    product[TfToken("orderedVars")] = VtValue(DataType{renderVar});
    return product;
}

bool FileExists(const std::string& filename)
{
    std::ifstream file(filename, std::ios::binary);
    return file.good();
}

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

    const std::string beautyFilename = "test_2302_a.exr";
    const std::string normalsFilename = "test_2302_b.exr";
    const std::string outputList = beautyFilename + "," + normalsFilename;
    std::remove(beautyFilename.c_str());
    std::remove(normalsFilename.c_str());
    std::remove(outputList.c_str());

    AiBegin(AI_SESSION_INTERACTIVE);
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);

    {
        HdArnoldRenderDelegate delegate(false, TfToken());
        AtUniverse* universe = delegate.GetUniverse();
        delegate.SetRenderSetting(TfToken("arnold:global:AA_samples"), VtValue(1));
        delegate.SetRenderSetting(TfToken("resolution"), VtValue(GfVec2i(16, 16)));
        // What husk sets for "husk -o test_2302_a.exr,test_2302_b.exr scene.usda"
        const VtStringArray commandLine = {"husk", "-o", outputList, "scene.usda"};
        delegate.SetRenderSetting(TfToken("batchCommandLine"), VtValue(commandLine));

        DataType products;
        products.push_back(Product(beautyFilename, RenderVar("RGBA", "color4f")));
        products.push_back(Product(normalsFilename, RenderVar("N", "normal3f")));
        delegate.SetRenderSetting(TfToken("delegateRenderProducts"), VtValue(products));

        HdRenderIndex* renderIndex = HdRenderIndex::New(&delegate, HdDriverVector());
        Check(renderIndex != nullptr, "Could not create the render index");
        if (renderIndex != nullptr) {
            HdRenderPassSharedPtr renderPass = delegate.CreateRenderPass(
                renderIndex, HdRprimCollection(HdTokens->geometry, HdReprSelector(HdReprTokens->hull)));
            HdRenderPassStateSharedPtr renderPassState = delegate.CreateRenderPassState();
            // husk binds the AOVs of the render vars to render buffers too, the render pass expects at least one
            HdArnoldRenderBuffer colorBuffer(&delegate, SdfPath("/colorBuffer"));
            colorBuffer.Allocate(GfVec3i(16, 16, 1), HdFormatFloat16Vec4, false);
            HdRenderPassAovBinding colorBinding;
            colorBinding.aovName = HdAovTokens->color;
            colorBinding.renderBuffer = &colorBuffer;
            colorBinding.renderBufferId = colorBuffer.GetId();
            renderPassState->SetAovBindings({colorBinding});
            renderPass->Execute(renderPassState, TfTokenVector{HdRenderTagTokens->geometry});

            auto* renderParam = static_cast<HdArnoldRenderParam*>(delegate.GetRenderParam());
            const auto status = RunToCompletion(renderParam, 60000);
            Check(status == HdArnoldRenderParam::Status::Converged, "Render did not converge by the end of the test");

            // Log the outputs, to help debugging
            const AtArray* outputs = AiNodeGetArray(AiUniverseGetOptions(universe), AtString("outputs"));
            const uint32_t numOutputs = outputs ? AiArrayGetNumElements(outputs) : 0;
            for (uint32_t i = 0; i < numOutputs; ++i) {
                const std::string output = AiArrayGetStr(outputs, i).c_str();
                AiMsgInfo("[test_2302] output \"%s\"", output.c_str());
            }

            renderPass.reset();
            delete renderIndex;
        }
    }

    AiEnd();

    Check(FileExists(beautyFilename), "The image " + beautyFilename + " of the first product was not written");
    Check(FileExists(normalsFilename), "The image " + normalsFilename + " of the second product was not written");
    Check(!FileExists(outputList), "An image was written to \"" + outputList + "\"");
    return g_success ? 0 : 1;
}
