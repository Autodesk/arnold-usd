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
#pragma once

#include <ai_nodes.h>

#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/primvar.h>

#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

class UsdArnoldWriterRegistry;

/**
 *  Class handling the translation of Arnold data to USD.
 *  A registry provides the desired primWriter for a given Arnold node entry
 *name.
 **/

class UsdArnoldWriter {
public:
    UsdArnoldWriter()
        : _universe(nullptr),
          _registry(nullptr),
          _writeBuiltin(true),
          _writeMaterialBindings(true),
          _mask(AI_NODE_ALL),
          _shutterStart(0.f),
          _shutterEnd(0.f),
          _allAttributes(false),
          _time(UsdTimeCode::Default()),
          _metersPerUnit(-1.f)
    {
    }
    ~UsdArnoldWriter() {}

    void Write(const AtUniverse *universe);  // convert a given arnold universe
    void WritePrimitive(const AtNode *node); // write a primitive (node)

    void SetRegistry(UsdArnoldWriterRegistry *registry);

    void SetUsdStage(UsdStageRefPtr stage) { _stage = stage; }
    const UsdStageRefPtr &GetUsdStage() { return _stage; }

    void SetUniverse(const AtUniverse *universe) { _universe = universe; }
    const AtUniverse *GetUniverse() const { return _universe; }

    void SetWriteBuiltin(bool b) { _writeBuiltin = b; }
    bool GetWriteBuiltin() const { return _writeBuiltin; }

    void SetMask(int m) { _mask = m; }
    int GetMask() const { return _mask; }

    float GetShutterStart() const { return _shutterStart; }
    float GetShutterEnd() const { return _shutterEnd; }

    void SetWriteAllAttributes(bool b) {_allAttributes = b;}
    bool GetWriteAllAttributes() const {return _allAttributes;}

    UsdTimeCode GetTime() const { return _time;}
    UsdTimeCode GetTime(float delta) const { return _time.IsDefault() ? UsdTimeCode(delta) : UsdTimeCode(_time.GetValue() + delta);}
    void SetFrame(float frame) {_time = UsdTimeCode(frame);}
    
    bool IsNodeExported(const std::string &name) { return _exportedNodes.count(name) == 1; }

    const std::string &GetScope() const {return _scope;}
    void SetScope(const std::string &scope) {
        _scope = scope;
        if (!_scope.empty()) { 
            // First character needs to be a slash
            if (_scope[0] != '/')
                _scope = std::string("/") + _scope;
            // Last character should *not* be slash, otherwise we could have 
            // double slashes in the nodes names, which can crash usd
            if (_scope.back() == '/')
                _scope = _scope.substr(0, _scope.length() - 1);            
        }
        
    }
    const std::string &GetMtlScope() const {return _mtlScope;}
    void SetMtlScope(const std::string &scope) {
        _mtlScope = scope;
        if (!_mtlScope.empty()) { 
            // First character needs to be a slash
            if (_mtlScope[0] != '/')
                _mtlScope = std::string("/") + _mtlScope;
            // Last character should *not* be slash, otherwise we could have 
            // double slashes in the nodes names, which can crash usd
            if (_mtlScope.back() == '/')
                _mtlScope = _mtlScope.substr(0, _mtlScope.length() - 1);            
        }
        
    }
    const std::string &GetStripHierarchy() const {return _stripHierarchy;}
    void SetStripHierarchy(const std::string &s) {
        _stripHierarchy = s;
        if (!_stripHierarchy.empty() && _stripHierarchy.back() == '/') {
            _stripHierarchy = 
                _stripHierarchy.substr(0, _stripHierarchy.length() - 1);            
        }
        
    }
    
    const std::string &GetDefaultPrim() const {return _defaultPrim;}
    void SetDefaultPrim(const std::string &defaultPrim) {_defaultPrim = defaultPrim;}

    bool GetWriteMaterialBindings() const {return _writeMaterialBindings;}
    void SetWriteMaterialBindings(bool b) {_writeMaterialBindings = b;}

    void CreateHierarchy(const SdfPath &path, bool leaf = true);
    void CreateScopeHierarchy(const SdfPath &path);

    const std::vector<float> &GetAuthoredFrames() const {return _authoredFrames;}
    const std::vector<float> &GetNearestFrames() const {return _nearestFrames;}
    /** Set a parameter value on a usd attribute. If we're appending data from varying times, 
     *  this function will take care of creating time samples if needed, or just keeping a 
     *  constant value otherwise. A sub-frame can eventually be provided, in case we need to 
     *  set motion time samples for the current frame
    **/
    template <typename T>
    void SetAttribute(const UsdAttribute &attr, const T& value, float *subFrame = nullptr) const
    {
        if (_time.IsDefault()) {
            // no time was provided, we just want to set a constant value, unless we were
            // provided a subframe for motion blurred data
            attr.Set(value, subFrame ? UsdTimeCode(*subFrame) : UsdTimeCode::Default());            
        } else {
            // A specific time was provided, let's check if there were previously authored frames
            if (!_authoredFrames.empty()) {
                // some frames were previously, authored, we need to check if a time sample is
                // required for this attribute or not
                if (!attr.ValueMightBeTimeVarying()) {
                    // so far it just has a constant value. 
                    // We want to check if it's different from the current one
                    VtValue previousVal;
                    if (!attr.HasAuthoredValue()) {
                        // No previously authored value at all. This can happen when an 
                        // object first appears mid-animation. Write as default so that 
                        // constant attributes don't get spurious time samples. For motion  
                        // blur sub-frame keys we still need actual time samples.
                        attr.Set(value, subFrame ? GetTime(*subFrame) : UsdTimeCode::Default());
                    } else if (!attr.Get(&previousVal))
                    {
                        // Has authored value but can't read at default time (e.g. only 
                        // has time samples from motion blur keys). Write at current time.
                        attr.Set(value, subFrame ? GetTime(*subFrame) : GetTime());
                    } else if (previousVal != value) {
                        // the attribute value has changed since the previously 
                        // authored frame ! We need to make it time-varying now

                        // First, let's clear the default attribute value
                        attr.ClearDefault();

                        // Set the previous constant value as time samples on the surrounding nearest
                        // frames that were previously authored
                        for (auto nearestFrame : _nearestFrames)
                            attr.Set(previousVal, UsdTimeCode(nearestFrame));

                        // finally, set the desired value as a time sample for the current time.
                        attr.Set(value, subFrame ? GetTime(*subFrame) : GetTime());
                    }
                } else {
                    // this attribute is already time-varying, for now let's just write it as a time sample.
                    // TODO : we could optimize the amount of time samples and avoid writing identical values 
                    // if they're unchanged for multiple frames
                    attr.Set(value, subFrame ? GetTime(*subFrame) : GetTime());
                }

            } else {
                // if a time is provided, but we're not in append mode, we want to just set the plain value.
                // Otherwise, all parameters will always have time samples
                attr.Set(value, subFrame ? GetTime(*subFrame) : UsdTimeCode::Default());
            }            
        }
    }

    template <typename T>
    void SetPrimVar(UsdGeomPrimvar &primvar, const T& value, float *subFrame = nullptr) const
    {
        UsdAttribute attr = primvar.GetAttr();
        SetAttribute(attr, value, subFrame);
    }
    template <typename T>
    void SetPrimVarIndices(UsdGeomPrimvar &primvar, const T& value, float *subFrame = nullptr) const
    {
        UsdAttribute attr = primvar.CreateIndicesAttr();
        SetAttribute(attr, value, subFrame);
    }

    // Remember that this shader was already exported, possibly under a material's scope.
    // We won't want to author it again in the last shader loop (#1067)
    void SetExportedShader(const AtNode *shader)
    {
        if (shader)
            _exportedShaders.insert(shader);
    }
    void RequiresShader(AtNode* node)
    {
        _requiredShaders.insert(node);
    }
    // Scope in which the shaders that aren't assigned to any geometry are being written,
    // i.e. the materials scope (#2174). Empty outside of the unassigned shaders loop
    const std::string &GetUnassignedShadersScope() const {return _unassignedShadersScope;}

    static const SdfPath &GetRenderScope();
    static const SdfPath &GetRenderProductsScope();
    static const SdfPath &GetRenderVarsScope();

    void SetAppendFile(bool b )
    {
        _appendFile = b;
    }
    bool GetAppendFile() const
    {
        return _appendFile;
    }

    void SetUpAxis(const std::string &upAxis) { _upAxis = upAxis; }
    const std::string &GetUpAxis() const { return _upAxis; }

    void SetMetersPerUnit(float metersPerUnit) { _metersPerUnit = metersPerUnit; }
    float GetMetersPerUnit() const { return _metersPerUnit; }

private:
    const AtUniverse *_universe;        // Arnold universe to be converted
    UsdArnoldWriterRegistry *_registry; // custom registry used for this writer. If null, a global
                                        // registry will be used.
    UsdStageRefPtr _stage;              // USD stage where the primitives are added
    bool _writeBuiltin;                 // do we want to create usd-builtin primitives, or arnold schemas
    bool _writeMaterialBindings;        // do we want to write usd material bindings (otherwise save arnold shader connections)
    int _mask;                          // Mask based on arnold flags (AI_NODE_SHADER, etc...),
                                        // determining what arnold nodes must be saved out
    float _shutterStart;
    float _shutterEnd;

    std::unordered_set<std::string> _exportedNodes; // List of node names that were exported (including material scope)
    std::unordered_set<const AtNode *> _exportedShaders; // list of shader nodes that were exported
    std::string _scope;                // scope in which the primitives must be written
    std::string _mtlScope = "/mtl";    // specific scope for materials (on top of the eventual generic scope)
    std::string _stripHierarchy;       // When writing out a primitive, strip a given hierarchy from the arnold node name
    bool _allAttributes;               // write all attributes to usd prims, even if they're left to default
    UsdTimeCode _time;                 // current time required by client code
    std::vector<float> _authoredFrames;// list of frames that were previously authored in this usd stage
    std::vector<float> _nearestFrames; // based on the _authoredFrames list, we store the 1 or 2 nearest frames
    std::string _defaultPrim;          // usd files have a defaultPrim that can be used for file references
    std::unordered_set<AtNode*> _requiredShaders;
    std::string _unassignedShadersScope;
    bool _appendFile = false;
    std::string _upAxis;
    float _metersPerUnit;
};
