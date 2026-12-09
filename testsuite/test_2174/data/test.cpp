#include <ai.h>

#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

// Return the paths of the Shader prims defined in a usda file. The prim hierarchy is
// tracked with the braces opening and closing the prims definitions
std::set<std::string> GetShaderPaths(const char *filename)
{
    std::set<std::string> shaderPaths;
    std::ifstream file(filename);
    std::vector<std::string> stack;
    std::string pending;
    std::string line;
    while (std::getline(file, line)) {
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos)
            continue;
        const size_t last = line.find_last_not_of(" \t\r");
        const std::string trimmed = line.substr(first, last - first + 1);
        if (trimmed.compare(0, 4, "def ") == 0) {
            const size_t start = trimmed.find('"');
            const size_t end = (start == std::string::npos) ? start : trimmed.find('"', start + 1);
            if (end == std::string::npos)
                continue;
            pending = trimmed.substr(start + 1, end - start - 1);
            if (trimmed.compare(0, 11, "def Shader ") == 0) {
                std::string path;
                for (const auto &name : stack)
                    if (!name.empty())
                        path += "/" + name;
                shaderPaths.insert(path + "/" + pending);
            }
        } else if (trimmed.back() == '{') {
            stack.push_back(pending);
            pending.clear();
        } else if (trimmed == "}" && !stack.empty()) {
            stack.pop_back();
        }
    }
    return shaderPaths;
}

bool CheckNode(const char *name)
{
    if (AiNodeLookUpByName(nullptr, AtString(name)) == nullptr) {
        std::cerr << "Node " << name << " not found" << std::endl;
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "scene.ass", nullptr);
    AiSceneWrite(nullptr, "scene.usda", nullptr);
    AiEnd();

    bool success = true;
    // None of the shaders is assigned, they must all be written under the mtl scope.
    // The operator is also written as a Shader prim, but it stays at the root
    const std::set<std::string> expected = {"/mtl/upstreamShader", "/mtl/unassignedShader",
        "/mtl/requiredUpstream", "/mtl/requiredShader", "/op"};
    const std::set<std::string> shaderPaths = GetShaderPaths("scene.usda");
    if (shaderPaths != expected) {
        std::cerr << "Shader prims written in scene.usda:";
        for (const auto &path : shaderPaths)
            std::cerr << " " << path;
        std::cerr << std::endl;
        success = false;
    }

    // The shader referenced by the operator is loaded from the written file through the
    // ArnoldUnassignedShaders node graph, and it keeps its arnold name
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, "scene.usda", nullptr);
    success &= CheckNode("requiredShader");
    success &= CheckNode("requiredUpstream");
    AtNode *shader = AiNodeLookUpByName(nullptr, AtString("requiredShader"));
    AtNode *link = shader ? AiNodeGetLink(shader, AtString("base_color")) : nullptr;
    if (shader && (link == nullptr || AtString(AiNodeGetName(link)) != AtString("requiredUpstream"))) {
        std::cerr << "requiredShader.base_color isn't linked to requiredUpstream" << std::endl;
        success = false;
    }
    AiEnd();

    return success ? 0 : 1;
}
