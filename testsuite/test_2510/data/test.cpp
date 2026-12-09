#include <ai.h>

#include <iostream>

namespace {

// The shaders are only referenced by name through string primvars of the mesh,
// so they're only loaded because the ArnoldUnassignedShaders node graph points at them
bool CheckScene(const char *step)
{
    bool success = true;
    for (const char *shaderName : {"myRefShader", "myRefShaderList"}) {
        if (AiNodeLookUpByName(nullptr, AtString(shaderName)) == nullptr) {
            std::cerr << step << ": shader " << shaderName << " not found" << std::endl;
            success = false;
        }
    }
    return success;
}

} // namespace

int main(int argc, char **argv)
{
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "test.usda", nullptr);
    bool success = CheckScene("test.usda");
    AiSceneWrite(nullptr, "scene.usda", nullptr);
    AiEnd();

    // The shaders must still be loaded from the written file
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "scene.usda", nullptr);
    success &= CheckScene("scene.usda");
    AiEnd();

    return success ? 0 : 1;
}
