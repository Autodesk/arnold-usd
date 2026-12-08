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
#include "write_options.h"

#include <ai.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usdRender/var.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "registry.h"
#include "constant_strings.h"

//-*************************************************************************

PXR_NAMESPACE_USING_DIRECTIVE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(_tokens,
    ((aovSettingFilter, "arnold:filter"))
    ((aovSettingWidth, "arnold:width"))
    ((aovSettingCamera, "arnold:camera"))
    ((aovFormat, "arnold:format"))
    ((aovDriver, "arnold:driver"))
    ((aovColorSpace, "arnold:color_space"))
    ((aaSamples, "arnold:AA_samples"))
    ((giDiffuseDepth, "arnold:GI_diffuse_depth"))
    ((giSpecularDepth, "arnold:GI_specular_depth"))
    ((giTransmissionDepth, "arnold:GI_transmission_depth"))
    ((aovDriverFormat, "driver:parameters:aov:format"))
    ((aovSettingName,"driver:parameters:aov:name"))
    ((aovGlobalAtmosphere, "arnold:global:atmosphere"))
    ((aovGlobalBackground, "arnold:global:background"))
    ((aovGlobalImager, "arnold:global:imager"))
    ((aovGlobalAovs, "arnold:global:aov_shaders"))
    ((colorManagerEntry, "arnold:color_manager:node_entry"))
    ((colorSpaceLinear, "arnold:global:color_space_linear"))
    ((colorSpaceNarrow, "arnold:global:color_space_narrow"))
    ((logFile, "arnold:global:log:file"))
    ((logVerbosity, "arnold:global:log:verbosity"))
    ((outputsInput, "outputs:input"))
    ((outputsBackground, "outputs:background"))
    (ArnoldNodeGraph)
    (Scope)
    ((_int, "int"))
    ((_float, "float"))
    (half) 
    (float2) (float3) (float4)
    (half2) (half3) (half4)
    (color2f) (color3f) (color4f)
    (color2h) (color3h) (color4h)
    ((_string, "string"))    
    );
// clang-format on

// Structure representing an arnold render output.
// It can be represented in arnold in different ways
struct ArnoldOutput {
    AtNode *driver = nullptr;
    AtNode *filter = nullptr;
    AtNode *camera = nullptr;
    std::string aovName;
    std::string aovType;
    std::string layerName;
    bool halfPrecision = false;
};

// Function to create an ArnoldNodeGraph for a given options attribute
static void _CreateNodeGraph(UsdPrim& prim, const AtNode* node, const AtString& attr,  
    UsdArnoldWriter &writer)
{
    std::vector<AtNode*> nodesArray; // list of connected nodes

    // Get the arnold attribute type
    const AtParamEntry *paramEntry = 
        AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), attr);
    int attrType = AiParamGetType(paramEntry);

    if (attrType == AI_TYPE_NODE) {
        // Node attribute: if a node is referenced, we add it to our list
        AtNode *target = (AtNode*)AiNodeGetPtr(node, attr);
        if (target == nullptr)
            return;
        nodesArray.push_back(target);
    } else if (attrType == AI_TYPE_ARRAY) {
        // Array attribute : we add each of the nodes to our list
        AtArray* array = AiNodeGetArray(node, attr);
        int numElements = array ? AiArrayGetNumElements(array) : 0;
        if (numElements == 0)
            return;
        nodesArray.resize(numElements);
        for (int i = 0; i < numElements; ++i) {
            nodesArray[i] = (AtNode*) AiArrayGetPtr(array, i);
        }
    }
    std::string attrStr(attr.c_str());
    static const std::string arnoldPrefix("arnold:global:");
    static const std::string graphBasename("/nodeGraph");
    static const std::string outputPrefix("outputs:");
    std::string mtlScope = (attr == str::_operator) ? writer.GetRenderScope().GetString() : writer.GetMtlScope();
    mtlScope += std::string("/");

    // The node graphs will go under the materials scope (/mtl by default)
    SdfPath scope(mtlScope + attrStr);
    writer.CreateScopeHierarchy(scope);
    UsdStageRefPtr stage = writer.GetUsdStage();

    // Get the previous writer scope to restore it at the end of this function
    std::string prevScope = writer.GetScope();

    // Name of the nodegraph, e.g. /mtl/background/nodeGraph
    std::string nodeGraphName = mtlScope + attrStr + graphBasename;
    // Set the nodeGraph path as a scope, so that the shaders we'll create below
    // go under its hierarchy
    writer.SetScope(nodeGraphName); 
    const std::string stripHierarchy = writer.GetStripHierarchy();

    // Create the ArnoldNodeGraph primitive
    UsdPrim nodeGraphPrim = stage->DefinePrim(SdfPath(nodeGraphName), _tokens->ArnoldNodeGraph);

    // Author the local path under primvars:arnold:name so the prim can still
    // be resolved when this file is referenced and the runtime path gets
    // remapped under a different namespace.
    nodeGraphPrim.CreateAttribute(str::t_primvars_arnold_name, SdfValueTypeNames->String, false)
        .Set(nodeGraphName);

    // Reference the nodeGraph in our RenderSetting's attribute (e.g. arnold:global:background)
    TfToken terminal(arnoldPrefix + attrStr);
    UsdAttribute nodeGraphTerminal =
        prim.CreateAttribute(terminal, SdfValueTypeNames->String, false);
    nodeGraphTerminal.Set(nodeGraphName);

    std::string idSuffix;
    // For array attributes (aov_shaders) the ":iN" suffix used to be derived
    // from the loop index directly. That meant a null entry in the source
    // array — or an entry whose USD prim couldn't be resolved — produced
    // outputs:aov_shaders:i2 with no i1, and the reader walks i1, i2, … and
    // stops at the first missing slot. Track our own contiguous counter and
    // only bump it when an entry is actually authored.
    int outputIndex = 1;
    // Loop through each of the nodes to write
    for (size_t i = 0; i < nodesArray.size(); ++i) {
        AtNode* target = nodesArray[i];
        if (target == nullptr)
            continue;
        std::string targetName = UsdArnoldPrimWriter::GetArnoldNodeName(target, writer);

        std::string hierarchyPath = TfGetPathName(targetName);
        if (hierarchyPath != "/")
            writer.SetStripHierarchy(hierarchyPath);

        // Author the target shader, under the nodeGraph scope
        writer.WritePrimitive(target);
        UsdPrim targetPrim = stage->GetPrimAtPath(SdfPath(targetName));
        if (!targetPrim) {
            if (hierarchyPath != "/")
                writer.SetStripHierarchy(stripHierarchy);
            continue;
        }

        // e.g. outputs:aov_shaders:i1
        if (attrType == AI_TYPE_ARRAY)
            idSuffix = TfStringPrintf(":i%d", outputIndex);

        // Create the node graph terminal
        TfToken outputGraphAttr(outputPrefix + attrStr + idSuffix);
        UsdAttribute nodeGraphAttr = nodeGraphPrim.CreateAttribute(outputGraphAttr,
            SdfValueTypeNames->Token, false);

        // Ensure the target shader has an output attribute (outputs:out)
        UsdAttribute targetOutputAttr = targetPrim.CreateAttribute(str::t_outputs_out, SdfValueTypeNames->Token, false);
        SdfPath targetOutput(targetName + std::string(".outputs:out"));
        // Connect the node graph terminal to the target shader
        nodeGraphAttr.AddConnection(targetOutput);
        // Eventually restore the previous stripHierarchy
        if (hierarchyPath != "/")
            writer.SetStripHierarchy(stripHierarchy);
        outputIndex++;
    }
    // Restore the previous scope
    writer.SetScope(prevScope);
}

static TfToken _GetUsdDataType(const std::string& aovType, bool isHalf)
{
    if (aovType == "RGB")
        return isHalf ? _tokens->color3h : _tokens->color3f;
    if (aovType == "RGBA")
        return isHalf ? _tokens->color4h : _tokens->color4f;
    if (aovType == "VECTOR" || aovType == "POINT")
        return isHalf ? _tokens->half3 : _tokens->float3;
    if (aovType == "VECTOR2" || aovType == "POINT2")
        return isHalf ? _tokens->half2 : _tokens->float2;
    if (aovType == "FLOAT")
        return isHalf ? _tokens->half : _tokens->_float;
    if (aovType == "INT" || aovType == "BOOLEAN" || aovType == "BYTE" || aovType == "UINT")
        return _tokens->_int;
    if (aovType == "STRING")
        return _tokens->_string;

    return TfToken(aovType.c_str());
}

void UsdArnoldWriteOptions::Write(const AtNode *node, UsdArnoldWriter &writer)
{
    UsdStageRefPtr stage = writer.GetUsdStage();    // Get the USD stage defined in the writer
    const AtUniverse* universe = writer.GetUniverse();
    std::string nodeName = GetArnoldNodeName(node, writer); // This will return /Render/settings
    SdfPath renderScope("/Render");
    writer.CreateScopeHierarchy(renderScope);
    SdfPath objPath(nodeName);    
    UsdRenderSettings renderSettings = UsdRenderSettings::Define(stage, objPath);
    UsdPrim prim = renderSettings.GetPrim();

    writer.SetAttribute(renderSettings.CreatePixelAspectRatioAttr(), AiNodeGetFlt(node, str::pixel_aspect_ratio));
    _exportedAttrs.insert("pixel_aspect_ratio");

    GfVec2i resolution(AiNodeGetInt(node, str::xres), AiNodeGetInt(node, str::yres));
    writer.SetAttribute(renderSettings.CreateResolutionAttr(), resolution);
    _exportedAttrs.insert("xres");
    _exportedAttrs.insert("yres");

    GfVec4f cropRegion(AiNodeGetInt(node, str::region_min_x),
                       AiNodeGetInt(node, str::region_min_y),
                       AiNodeGetInt(node, str::region_max_x),
                       AiNodeGetInt(node, str::region_max_y));

    if (cropRegion[0] >= 0 && cropRegion[1] >= 0 &&
        cropRegion[2] >= 0 && cropRegion[3] >= 0) {
        cropRegion[0] /= resolution[0];
        cropRegion[1] /= resolution[1];
        cropRegion[2] = (cropRegion[2] + 1.f) / resolution[0];
        cropRegion[3] = (cropRegion[3] + 1.f) / resolution[1];

        cropRegion[1] = 1.f - cropRegion[1];
        cropRegion[3] = 1.f - cropRegion[3];

        if (cropRegion[1] > cropRegion[3])
            std::swap(cropRegion[1], cropRegion[3]);
        
        writer.SetAttribute(renderSettings.CreateDataWindowNDCAttr(), cropRegion);
    }
    _exportedAttrs.insert("region_min_x");
    _exportedAttrs.insert("region_min_y");
    _exportedAttrs.insert("region_max_x");
    _exportedAttrs.insert("region_max_y");

    if (AiNodeGetBool(node, str::ignore_motion_blur)) {
        writer.SetAttribute(renderSettings.CreateInstantaneousShutterAttr(), true);
    }
    _exportedAttrs.insert("ignore_motion_blur");
    AtNode* camera = (AtNode*) AiNodeGetPtr(node, str::camera);
    if (camera) {
        writer.WritePrimitive(camera); // ensure the camera is written first
        std::string cameraName = UsdArnoldPrimWriter::GetArnoldNodeName(camera, writer);
        renderSettings.CreateCameraRel().AddTarget(SdfPath(cameraName));
    }
    std::string prevScope = writer.GetScope();
    writer.SetScope("");

    _exportedAttrs.insert("camera");
    // outputs and drivers will be handled below
    _exportedAttrs.insert("outputs");
    _exportedAttrs.insert("drivers");

    // The following attributes have a different default in Arnold core than in 
    // plugins, so we always want to author them
    writer.SetAttribute(
        prim.CreateAttribute(_tokens->aaSamples, SdfValueTypeNames->Int), 
        AiNodeGetInt(node, str::AA_samples));
    _exportedAttrs.insert("AA_samples");

    writer.SetAttribute(
        prim.CreateAttribute(_tokens->giDiffuseDepth, SdfValueTypeNames->Int), 
        AiNodeGetInt(node, str::GI_diffuse_depth));
    _exportedAttrs.insert("GI_diffuse_depth");

    writer.SetAttribute(
        prim.CreateAttribute(_tokens->giSpecularDepth, SdfValueTypeNames->Int), 
        AiNodeGetInt(node, str::GI_specular_depth));
    _exportedAttrs.insert("GI_specular_depth");

    writer.SetAttribute(
        prim.CreateAttribute(_tokens->giTransmissionDepth, SdfValueTypeNames->Int), 
        AiNodeGetInt(node, str::GI_transmission_depth));
    _exportedAttrs.insert("GI_transmission_depth");

    AtNode* colorManager = (AtNode*) AiNodeGetPtr(node, str::color_manager);
    // If the options node has a color manager set, we want to author it in the render settings #1965
    if (colorManager) {
        const AtNodeEntry* cmEntry = AiNodeGetNodeEntry(colorManager);
        // write the node entry of the connected color manager node
        writer.SetAttribute(
            prim.CreateAttribute(_tokens->colorManagerEntry, SdfValueTypeNames->String), 
            AiNodeEntryGetName(cmEntry));

        // write the color manager attributes with the namespace "arnold:color_manager"
        _WriteArnoldParameters(colorManager, writer, prim, "arnold:color_manager");
        // Also author the rendering color space attribute which 
        // exists in UsdRenderSettings since USD 22.11
#if PXR_VERSION >= 2211
        AtString renderingSpace = AiNodeGetStr(colorManager, str::color_space_linear);
        TfToken renderingSpaceToken(renderingSpace.c_str());
        writer.SetAttribute(renderSettings.CreateRenderingColorSpaceAttr(), renderingSpaceToken);
#endif
    }
    _exportedAttrs.insert("color_manager");

    _CreateNodeGraph(prim, node, str::background, writer);
    _exportedAttrs.insert("background");

    _CreateNodeGraph(prim, node, str::atmosphere, writer);
    _exportedAttrs.insert("atmosphere");

    _CreateNodeGraph(prim, node, str::aov_shaders, writer);
    _exportedAttrs.insert("aov_shaders");

    _CreateNodeGraph(prim, node, str::_operator, writer);
    _exportedAttrs.insert("operator");

    _CreateNodeGraph(prim, node, str::shader_override, writer);
    _exportedAttrs.insert("shader_override");

    // The up_axis user data of the options is already translated to the stage upAxis (#2876), so we don't author it
    // again as a primvar when it's redundant. It's skipped when it matches the stage upAxis, or when the upAxis was
    // explicitly set on the writer, as it would contradict the stage and take precedence over it when read back.
    const AtUserParamEntry *upAxisEntry = AiNodeLookUpUserParameter(node, str::up_axis);
    if (upAxisEntry != nullptr && AiUserParamGetType(upAxisEntry) == AI_TYPE_STRING) {
        std::string optionsUpAxis = AiNodeGetStr(node, str::up_axis).c_str();
        std::string stageUpAxis = UsdGeomGetStageUpAxis(stage).GetString();
        for (char &c : optionsUpAxis)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (char &c : stageUpAxis)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (!writer.GetUpAxis().empty() || optionsUpAxis == stageUpAxis)
            _exportedAttrs.insert("up_axis");
    }

    // write the remaining Arnold attributes with the arnold: namespace    
    _WriteArnoldParameters(node, writer, prim, "arnold");

    std::vector<ArnoldOutput> outputs;
    
    AtArray *outputsList = AiNodeGetArray(node, str::outputs);
    unsigned int outputsListSize = outputsList ? AiArrayGetNumElements(outputsList) : 0;
    if (outputsListSize > 0) {
        outputs.reserve(outputsListSize);
        for (unsigned int i = 0; i < outputsListSize; ++i) {
            // manually parse the outputs string to extract the different elements
            ArnoldOutput output;
            AtString outputAtStr = AiArrayGetStr(outputsList, i);
            if (outputAtStr.empty())
                continue;
            std::string outputStr(outputAtStr.c_str());

            std::vector<std::string> tokens;
            std::stringstream f(outputAtStr.c_str());
            std::string s;    
            while (std::getline(f, s, ' ')) {
                tokens.push_back(s);
            }

            if (tokens.size() < 4) {
                // not enough tokens in the output string
                continue;
            }
            size_t tokenIndex = 0;
            AtNode* camNode = AiNodeLookUpByName(universe, AtString(tokens[0].c_str()));
            if (camNode != nullptr && tokens.size() >= 5 &&
                    AiNodeEntryGetType(AiNodeGetNodeEntry(camNode)) == AI_NODE_CAMERA) {
                output.camera = camNode;
                tokenIndex++;
            }
            
            output.aovName = tokens[tokenIndex++];
            output.aovType = tokens[tokenIndex++];
            
            output.filter = AiNodeLookUpByName(universe, AtString(tokens[tokenIndex++].c_str()));
            if (output.filter == nullptr)
                continue;
            
            std::string driverName = tokens[tokenIndex++];
            output.driver = AiNodeLookUpByName(universe, AtString(driverName.c_str()));
            if (output.driver == nullptr)
                continue;

            if(tokens.size() > tokenIndex) {
                // there are still remaining tokens
                // it can either be 
                if (tokens[tokenIndex] == "HALF") {
                    output.halfPrecision = true;
                } else {
                    output.layerName = tokens[tokenIndex++];
                    if (tokens.size() > tokenIndex && tokens[tokenIndex] == "HALF")
                        output.halfPrecision = true;

                }
            }
            outputs.push_back(output);
        }
    }

    // Starting with 7.4.5.0, Arnold options have an attribute "drivers" 
    // with a new representation of the outputs
    if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(node), str::drivers)) {
        AtArray *driversList = AiNodeGetArray(node, str::drivers);
        unsigned int numDrivers = driversList ? AiArrayGetNumElements(driversList) : 0;
        if (numDrivers > 0) {
            // Loop through the drivers assigned to the options
            for (unsigned int i = 0; i < numDrivers; ++i) {
                AtNode *driverNode = (AtNode*)AiArrayGetPtr(driversList, i);
                if (driverNode == nullptr)
                    continue;
                
                // For each driver, list the render_output nodes
                AtArray *renderOutputsList = AiNodeGetArray(driverNode, str::render_outputs);
                unsigned int renderOutputsSize = renderOutputsList ? AiArrayGetNumElements(renderOutputsList) : 0;
                if (renderOutputsSize == 0)
                    continue;

                // For each render_output node, create an AOV                
                for (unsigned int j = 0; j < renderOutputsSize; ++j) {
                    AtNode *renderOutputNode = (AtNode*)AiArrayGetPtr(renderOutputsList, j);
                    if (renderOutputNode == nullptr)
                        continue;
                    
                    ArnoldOutput output;
                    output.driver = driverNode;
                    output.filter = (AtNode*)AiNodeGetPtr(renderOutputNode, str::filter);
                    if (output.filter == nullptr)
                        continue;
                    output.camera = (AtNode*)AiNodeGetPtr(renderOutputNode, str::camera);
                    output.aovName = AiNodeGetStr(renderOutputNode, str::aov_name).c_str();
                    output.aovType = AiNodeGetStr(renderOutputNode, str::type).c_str();
                    std::transform(output.aovType.begin(), output.aovType.end(), output.aovType.begin(), [](unsigned char c) { return toupper(c); });
                    output.layerName = AiNodeGetStr(renderOutputNode, str::layer_name).c_str();
                    output.halfPrecision = AiNodeGetBool(renderOutputNode, str::half_precision);
                    outputs.push_back(output);
                }
            }
        }
    }

    UsdRelationship productsList = renderSettings.CreateProductsRel();
    std::unordered_set<AtNode*> drivers;
    std::unordered_set<std::string> aovNames;

    if (!outputs.empty()) {
        writer.CreateScopeHierarchy(writer.GetRenderVarsScope());
        const std::string renderVarsPrefix = writer.GetRenderVarsScope().GetString() + std::string("/");

        for (const auto &output : outputs) {            
            // Now we'll author a new prim for Render Vars,
            // let's clear _exportedAttrs so that it doesn't
            // conflict between different nodes
            _exportedAttrs.clear();
            
            // Create the RenderVar for this AOV.
            //
            // Arnold uses a trailing '*' to mean "all light groups" (e.g.
            // RGBA*). '*' is not a valid character in a USD identifier, so we
            // need to rewrite it to a textual suffix before turning it into
            // an SdfPath. The strip used to happen AFTER the duplicate-name
            // loop, which meant that the SECOND occurrence of "RGBA*" became
            // "/Render/Vars/RGBA*1" — last character is '1', not '*', so the
            // strip was skipped and the path kept the illegal asterisk. Do
            // the rewrite on the base AOV name first.
            std::string baseAovName = output.aovName;
            if (!baseAovName.empty() && baseAovName.back() == '*') {
                baseAovName.pop_back();
                baseAovName += std::string("all");
            }
            std::string varName = renderVarsPrefix + baseAovName;
            int aovIndex = 0;
            while (aovNames.find(varName) != aovNames.end()) {
                varName = renderVarsPrefix + baseAovName + std::to_string(++aovIndex);
            }
            aovNames.insert(varName);

            SdfPath aovPath(varName);
            UsdRenderVar renderVar = UsdRenderVar::Define(stage, aovPath);
            UsdPrim renderVarPrim = renderVar.GetPrim();
            writer.SetAttribute(
                renderVar.CreateSourceNameAttr(), output.aovName);
            const TfToken usdDataType = _GetUsdDataType(output.aovType, output.halfPrecision);
            writer.SetAttribute(
                renderVar.CreateDataTypeAttr(), usdDataType);
            // sourceType will tell us if this AOVs is a LPE, a primvar, etc...

            if (!output.layerName.empty()) {
                writer.SetAttribute(
                    renderVarPrim.CreateAttribute(_tokens->aovSettingName, SdfValueTypeNames->String), output.layerName);
            }
            if (output.camera) {
                // Use the raw Arnold node name so the value matches what the
                // node will be called after readback (when primvars:arnold:name
                // is round-tripped). Arnold core parses this string directly
                // when resolving the AOV output line, bypassing the reader's
                // path-to-node remapping map. Fall back to the sanitized USD
                // path only if the node has no name (#2654).
                std::string cameraName = AiNodeGetName(output.camera);
                if (cameraName.empty())
                    cameraName = UsdArnoldPrimWriter::GetArnoldNodeName(output.camera, writer);
                writer.SetAttribute(
                    renderVarPrim.CreateAttribute(_tokens->aovSettingCamera, SdfValueTypeNames->String), cameraName);
            }

            std::string filterType = AiNodeEntryGetName(AiNodeGetNodeEntry(output.filter));
            writer.SetAttribute(
                renderVarPrim.CreateAttribute(_tokens->aovSettingFilter, SdfValueTypeNames->String),
                filterType);

            // We always author the width as arnold:width
            if (AiNodeEntryLookUpParameter(AiNodeGetNodeEntry(output.filter), str::width)) {
                writer.SetAttribute(
                    renderVarPrim.CreateAttribute(_tokens->aovSettingWidth, SdfValueTypeNames->Float),
                    AiNodeGetFlt(output.filter, str::width));
                // _exportedAttrs was cleared at the top of this iteration, so
                // _WriteArnoldParameters below will iterate every filter
                // parameter including "width" and re-author it as
                // arnold:<filterType>:width — leaving two competing values
                // for the same logical setting on the RenderVar. The canonical
                // form is arnold:width (just authored above), so mark "width"
                // exported to suppress the duplicate.
                _exportedAttrs.insert("width");
            }
            // Author the filter attributes with the arnold:{filterType}: prefix
            std::string filterAttrPrefix = std::string("arnold:") + filterType;
            _WriteArnoldParameters(output.filter, writer, renderVarPrim, filterAttrPrefix);

            // Ensure the render product is authored
            writer.WritePrimitive(output.driver);
            const SdfPath driverPath(GetArnoldNodeName(output.driver, writer).c_str());
            
            if (drivers.find(output.driver) == drivers.end()) {
                // First AOV using this driver, let's add it to the 
                // products list
                productsList.AddTarget(driverPath);
                drivers.insert(output.driver);
            }
            UsdRenderProduct renderProduct(stage->GetPrimAtPath(driverPath));
            if (renderProduct) {
                renderProduct.GetOrderedVarsRel().AddTarget(aovPath);
            }
        }
    }
    writer.SetScope(prevScope);
}

void UsdArnoldWriteDriver::Write(const AtNode *node, UsdArnoldWriter &writer)
{
    writer.CreateScopeHierarchy(writer.GetRenderProductsScope());
    std::string prevScope = writer.GetScope();
    writer.SetScope("");

    UsdStageRefPtr stage = writer.GetUsdStage(); // Get the USD stage defined in the writer
    std::string driverName = GetArnoldNodeName(node, writer); // This will return /Render/settings
    const SdfPath driverPath(driverName.c_str());

    UsdRenderProduct renderProduct = UsdRenderProduct::Define(stage, driverPath);
    UsdPrim renderProductPrim = renderProduct.GetPrim();

    const AtNodeEntry* driverEntry = AiNodeGetNodeEntry(node);
    std::string driverType = AiNodeEntryGetName(driverEntry);
    writer.SetAttribute(renderProductPrim.CreateAttribute(_tokens->aovDriver, SdfValueTypeNames->String),
        driverType);
    // Not every driver writes a file: driver_no_op has neither filename nor color_space.
    const bool hasFilename = AiNodeEntryLookUpParameter(driverEntry, str::filename) != nullptr;
    if (hasFilename) {
        AtString filename = AiNodeGetStr(node, str::filename);
        _exportedAttrs.insert("filename");
        writer.SetAttribute(renderProduct.CreateProductNameAttr(), TfToken(filename.c_str()));
    }
    renderProduct.CreateOrderedVarsRel();
    // loop through driver attributes, set them in the render product with the driverType prefix
   std::string attrPrefix = std::string("arnold:") + driverType;
   
   // FIXME add color space as arnold:color_space
   AtString colorSpace = AiNodeEntryLookUpParameter(driverEntry, str::color_space) ?
        AiNodeGetStr(node, str::color_space) : AtString();
    if (!colorSpace.empty()) {
        writer.SetAttribute(
            renderProductPrim.CreateAttribute(_tokens->aovColorSpace, SdfValueTypeNames->String),
            std::string(colorSpace.c_str())); 
    }
    // Skip render_outputs attribute that is already exported in write_options
    _exportedAttrs.insert("render_outputs");

    // If this driver has an input imager, we need to create a node graph #2025
    AtNode* input = (AtNode*)AiNodeGetPtr(node, str::input);
    if (input) {
        // We want the node graph to be placed under /Render/Imagers.
        // It will have the same name as the "root" imager, suffixed by "NodeGraph"
        writer.CreateScopeHierarchy(SdfPath("/Render/Imagers"));
        std::string imagerName = GetArnoldNodeName(input, writer);
        SdfPath imagerPath(imagerName);
        std::string imagerGraphName = std::string("/Render/Imagers") + imagerName + std::string("NodeGraph");
        SdfPath imagerNodeGraphPath(imagerGraphName);
        // Create the ArnoldNodeGraph primitive
        UsdPrim nodeGraphPrim = stage->DefinePrim(imagerNodeGraphPath, _tokens->ArnoldNodeGraph);
        // Author the local path under primvars:arnold:name so the prim can
        // still be resolved when this file is referenced and the runtime path
        // gets remapped under a different namespace.
        nodeGraphPrim.CreateAttribute(str::t_primvars_arnold_name, SdfValueTypeNames->String, false)
            .Set(imagerGraphName);
        // Ensure the imager is authored
        writer.WritePrimitive(input);
        UsdPrim imagerPrim = stage->GetPrimAtPath(imagerPath);
        // connect the nodeGraph to the render product
        TfToken arnoldInput = TfToken(attrPrefix + std::string(":input"));
        UsdAttribute arnoldInputAttr = 
            renderProductPrim.CreateAttribute(arnoldInput, SdfValueTypeNames->String, false);
        arnoldInputAttr.Set(imagerGraphName);
        // connect the imager to the nodeGraph
        UsdAttribute nodeGraphAttr = nodeGraphPrim.CreateAttribute(_tokens->outputsInput, 
            SdfValueTypeNames->Token, false);
        UsdAttribute imagerOutputAttr = imagerPrim.CreateAttribute(str::t_outputs_out, SdfValueTypeNames->Token, false);
        SdfPath imagerOutput(imagerName + std::string(".outputs:out"));
        nodeGraphAttr.AddConnection(imagerOutput);
    }
   _exportedAttrs.insert("input");
    
   // driver_exr.compression is a positional array, aligned with the render_outputs loop above
   // and therefore with the orderedVars it authored. Don't reorder that loop
   _WriteArnoldParameters(node, writer, renderProductPrim, attrPrefix);
   writer.SetScope(prevScope);

}