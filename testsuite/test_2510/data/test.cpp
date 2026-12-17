#include <ai.h>

#include <fstream>
#include <iostream>
#include <vector>

namespace {

bool CheckShaders(const char *step, const std::vector<const char *> &shaderNames)
{
    bool success = true;
    for (const char *shaderName : shaderNames) {
        if (AiNodeLookUpByName(nullptr, AtString(shaderName)) == nullptr) {
            std::cerr << step << ": shader " << shaderName << " not found" << std::endl;
            success = false;
        }
    }
    return success;
}

// The shaders are only referenced by name through string primvars of the mesh,
// so they're only loaded because the ArnoldUnassignedShaders node graph points at them
const std::vector<const char *> s_sceneShaders = {"myRefShader", "myRefShaderList", "myRefShaderUniform"};

// shaderB is only referenced by name through a string primvar of shaderA, which is
// itself only referenced by a string primvar of the mesh. shaderB is created first,
// so it is iterated before shaderA marks it as required when writing the shaders.
// shaderY is only referenced by name through a string primvar of the mesh, and is linked
// to shaderX, which nothing references. shaderX is created first, so shaderY is written
// as an input of shaderX, before the iterator reaches it
const std::vector<const char *> s_chainShaders = {"shaderA", "shaderB", "shaderY"};

// Required shaders must be listed in the ArnoldUnassignedShaders node graph, even when
// they're written as the input of another shader that is listed itself
bool CheckRequiredTerminals(const char *filename, const std::vector<const char *> &shaderNames)
{
    // Collect the node graph terminals. Other prims can be connected to the same shaders,
    // so we only look at the outputs:arnold:i* lines
    std::ifstream file(filename);
    std::string line, terminals;
    while (std::getline(file, line)) {
        if (line.find("outputs:arnold:i") != std::string::npos)
            terminals += line + "\n";
    }
    bool success = true;
    for (const char *shaderName : shaderNames) {
        const std::string target = std::string("</") + shaderName + ".outputs:out>";
        if (terminals.find(target) == std::string::npos) {
            std::cerr << filename << ": no ArnoldUnassignedShaders terminal for " << shaderName << std::endl;
            success = false;
        }
    }
    return success;
}

void CreateChainScene()
{
    AtNode *shaderX = AiNode(nullptr, AtString("flat"), AtString("shaderX"));
    AtNode *shaderY = AiNode(nullptr, AtString("flat"), AtString("shaderY"));
    AiNodeLink(shaderY, "color", shaderX);

    AiNode(nullptr, AtString("flat"), AtString("shaderB"));
    AtNode *shaderA = AiNode(nullptr, AtString("flat"), AtString("shaderA"));
    AiNodeDeclare(shaderA, AtString("ref"), "constant STRING");
    AiNodeSetStr(shaderA, AtString("ref"), AtString("shaderB"));
    AtNode *mesh = AiNode(nullptr, AtString("polymesh"), AtString("mesh"));
    AiNodeDeclare(mesh, AtString("ref"), "constant STRING");
    AiNodeSetStr(mesh, AtString("ref"), AtString("shaderA"));
    AiNodeDeclare(mesh, AtString("refLinked"), "constant STRING");
    AiNodeSetStr(mesh, AtString("refLinked"), AtString("shaderY"));
}

} // namespace

int main(int argc, char **argv)
{
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "test.usda", nullptr);
    bool success = CheckShaders("test.usda", s_sceneShaders);
    AiSceneWrite(nullptr, "scene.usda", nullptr);
    AiEnd();

    // The shaders must still be loaded from the written file
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "scene.usda", nullptr);
    success &= CheckShaders("scene.usda", s_sceneShaders);
    AiEnd();

    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    CreateChainScene();
    AiSceneWrite(nullptr, "chain.usda", nullptr);
    AiEnd();
    success &= CheckRequiredTerminals("chain.usda", s_chainShaders);

    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "chain.usda", nullptr);
    success &= CheckShaders("chain.usda", s_chainShaders);
    AiEnd();

    return success ? 0 : 1;
}
