#include <ai.h>

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

// Return the connections of the ArnoldUnassignedShaders node graph in a usda file
std::vector<std::string> GetNodeGraphConnections(const char *filename)
{
    std::vector<std::string> connections;
    std::ifstream file(filename);
    std::string line;
    bool inNodeGraph = false;
    while (std::getline(file, line)) {
        if (line.find("def ArnoldNodeGraph \"ArnoldUnassignedShaders\"") != std::string::npos) {
            inNodeGraph = true;
            continue;
        }
        if (!inNodeGraph)
            continue;
        if (line.find('}') != std::string::npos)
            break;
        if (line.find("outputs:arnold:i") == std::string::npos)
            continue;
        const size_t start = line.find('<');
        const size_t end = line.find('>', start);
        if (start != std::string::npos && end != std::string::npos)
            connections.push_back(line.substr(start + 1, end - start - 1));
    }
    return connections;
}

// Hydra names the shaders of a node graph after its path, unless they're already under it
AtNode *LookUpShader(const char *name, std::string &nodeName)
{
    for (const std::string prefix : {"", "/mtl/ArnoldUnassignedShaders"}) {
        nodeName = prefix + name;
        AtNode *node = AiNodeLookUpByName(nullptr, AtString(nodeName.c_str()));
        if (node)
            return node;
    }
    return nullptr;
}

// The node graph must only list the shader that nothing references. The texture is
// linked from it so it doesn't need to be listed, and the hydra fallback shader of
// the mesh is created internally
bool CheckFile(const char *filename, const std::string &shaderName)
{
    const std::vector<std::string> connections = GetNodeGraphConnections(filename);
    if (connections.size() != 1 || connections[0] != shaderName + ".outputs:out") {
        std::cerr << filename << ": unexpected ArnoldUnassignedShaders connections:";
        for (const auto &connection : connections)
            std::cerr << " " << connection;
        std::cerr << std::endl;
        return false;
    }
    return true;
}

// Load a file, check that the unreferenced shaders were created and write it again
bool ResaveScene(const char *input, const char *output)
{
    bool success = true;
    AiBegin();
    AiMsgSetConsoleFlags(nullptr, AI_LOG_ALL);
    AiSceneLoad(nullptr, input, nullptr);
    std::string shaderName, textureName;
    AtNode *shader = LookUpShader("/mtl/unrefShader", shaderName);
    AtNode *texture = LookUpShader("/mtl/unrefTexture", textureName);
    if (shader == nullptr || texture == nullptr) {
        std::cerr << input << ": unreferenced shaders not found" << std::endl;
        success = false;
    } else if (AiNodeGetLink(shader, AtString("base_color")) != texture) {
        std::cerr << input << ": the texture isn't linked to the shader" << std::endl;
        success = false;
    }
    if (output)
        AiSceneWrite(nullptr, output, nullptr);
    AiEnd();
    if (output)
        success &= CheckFile(output, shaderName);
    return success;
}

} // namespace

int main(int argc, char **argv)
{
    bool success = ResaveScene("test.usda", "scene1.usda");
    // Resaving the written file must give the same node graph
    success &= ResaveScene("scene1.usda", "scene2.usda");
    // The shaders must still be created from the last file
    success &= ResaveScene("scene2.usda", nullptr);
    return success ? 0 : 1;
}
