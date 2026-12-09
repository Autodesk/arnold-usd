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
#include "read_geometry.h"
#include "registry.h"

#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/capsule.h>
#include <pxr/usd/usdGeom/cone.h>
#include <pxr/usd/usdGeom/cube.h>
#if PXR_VERSION >= 2208
#include <pxr/usd/usdGeom/plane.h>
#endif
#include <pxr/usd/usdGeom/curves.h>
#include <pxr/usd/usdGeom/cylinder.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>
#if PXR_VERSION >= 2603
#include <pxr/usd/usdVol/particleField3DGaussianSplat.h>
#endif

#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/transform.h>
#include <pxr/base/tf/stringUtils.h>
#if PXR_VERSION >= 2111
#include <pxr/usd/usdLux/nonboundableLightBase.h>
#include <pxr/usd/usdLux/boundableLightBase.h>
#else
#include <pxr/usd/usdLux/light.h>
#endif
#if PXR_VERSION >= 2302
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/tokens.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#endif

#include <constant_strings.h>
#include <shape_utils.h>
#include <parameters_utils.h>
#include "read_light.h"
#include "utils.h"

#include <unordered_map>

//-*************************************************************************

PXR_NAMESPACE_USING_DIRECTIVE

// clang-format off
TF_DEFINE_PRIVATE_TOKENS(
    _tokens,
    (LightAPI)
    (normals)
    ((PrimvarsArnoldLightShaders, "primvars:arnold:light:shaders"))
    ((PrimvarsArnoldNodeEntry, "primvars:arnold:node_entry"))
);

namespace {

static inline void _ReadPointsAndVertices(AtNode *node, const VtIntArray &numVerts,
                                    const VtIntArray &verts, const VtVec3fArray &points)
{
    size_t nsize = numVerts.size();
    VtArray<unsigned char> nsides;
    nsides.assign(numVerts.cbegin(), numVerts.cend());
    AiNodeSetArray(node, str::nsides, AiArrayConvert(nsize, 1, AI_TYPE_BYTE, nsides.cdata()));

    size_t vsize = verts.size();
    VtArray<unsigned int> vidxs;
    vidxs.assign(verts.cbegin(), verts.cend());
    AiNodeSetArray(node, str::vidxs, AiArrayConvert(vsize, 1, AI_TYPE_UINT, vidxs.cdata()));

    const GfVec3f *vlist = points.cdata();
    size_t psize = points.size();
    AiNodeSetArray(node, str::vlist, AiArrayConvert(psize, 1, AI_TYPE_VECTOR, vlist));
}

/**
 * Read a UsdGeomPointsBased points attribute to get its positions, as well as its velocities
 * If velocities are found, we just get the positions at the "current" frame, and interpolate
 * to compute the positions keys.
 * If no velocities are found, we get the positions at the different motion steps
 * Return true in the first case, false otherwise
 **/
static inline bool _ReadPointsAndVelocities(const UsdGeomPointBased &geom, AtNode *node,
                                        const char *attrName, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    UsdAttribute pointsAttr = geom.GetPointsAttr();
    UsdAttribute velAttr = geom.GetVelocitiesAttr();
    
    VtValue velValue;
    if (time.motionBlur && velAttr && velAttr.Get(&velValue, time.frame)) {
        // How many samples do we want
        // Arnold support only timeframed arrays with the same number of points which can be a problem
        // The timeframe are equally spaced
        std::vector<UsdTimeCode> timeSamples;
        int numKeys = ComputeTransformNumKeys(geom.GetPrim(), time);
        VtArray<GfVec3f> pointsTmp;
        // arnold points - that could probably be optimized, allocating only AtArray
        std::vector<GfVec3f> points;
        int numPoints = 0;
        for(int i = 0; i < numKeys; ++i) {
            pointsTmp.clear();
            double timeSample = time.frame;
            if (numKeys > 1) {
                timeSample += time.motionStart + i * (time.motionEnd - time.motionStart) / (numKeys - 1.0);
            }
            if (geom.ComputePointsAtTime(&pointsTmp, UsdTimeCode(timeSample), UsdTimeCode(time.frame))){
                numPoints = pointsTmp.size(); // We could check if the number of points are always the same, but 
                // ComputePointsAtTime is supposed to return the same number of points for each samples.

                // In the unlikely case where this geo has velocity and skinning.
                VtArray<GfVec3f> skinnedPosArray;
                UsdArnoldSkelData *skelData = context.GetSkelData();
                if (skelData && skelData->ApplyPointsSkinning(pointsAttr.GetPrim(), pointsTmp, skinnedPosArray, 
                                                context, time.frame, UsdArnoldSkelData::SKIN_POINTS)) {
                    // skinnedPosArray can be empty which can lead to the geometry not being set
                    points.insert(points.end(), skinnedPosArray.begin(), skinnedPosArray.end());
                } else {
                    points.insert(points.end(), pointsTmp.begin(), pointsTmp.end());
                }
            } else {
                TF_CODING_ERROR(
                    "%s -- unable to compute the point positions", 
                    pointsAttr.GetPrim().GetPath().GetText());
            }
        }
        // Make sure we have the right number of points before assigning them to arnold
        if (points.size() == size_t(numKeys * numPoints)) {
            AiNodeSetArray(node, AtString(attrName), AiArrayConvert(numPoints, numKeys, AI_TYPE_VECTOR, points.data()));
        }
        // We need to set the motion start and motion end
        // corresponding the array keys we've just set
        AiNodeSetFlt(node, str::motion_start, time.motionStart);
        AiNodeSetFlt(node, str::motion_end, time.motionEnd);
        return true;
    }
    unsigned int keySize = ReadTopology(pointsAttr, node, attrName, time, context);
    // No velocities, let's read the positions, eventually at different motion frames
    if (keySize > 1) {
        // We got more than 1 key, so we need to set the motion start/end
        AiNodeSetFlt(node, str::motion_start, time.motionStart);
        AiNodeSetFlt(node, str::motion_end, time.motionEnd);
    }
    return false;
}

static inline void _ReadSidedness(UsdGeomGprim &geom, AtNode *node, float frame) 
{
#if ARNOLD_VERSION_NUM >= 70500
    // For arnold 7.5.0 and up, the option's attribute usd_override_double_sided
    // tells us if we should consider doubleSided or ignore it (#2099)
    if (AiNodeGetBool(AiUniverseGetOptions(AiNodeGetUniverse(node)), str::usd_override_double_sided))
        return;
#endif

    VtValue value;
    if (geom.GetDoubleSidedAttr().Get(&value, frame) && VtValueGetBool(value))
        AiNodeSetByte(node, str::sidedness, AI_RAY_ALL);
    else {
        // USD defaults to single sided mesh.
        AiNodeSetByte(node, str::sidedness, AI_RAY_SUBSURFACE);
    }
}

// Returns the light:materialSyncMode of a mesh with the MeshLightAPI, or an empty token if it isn't one
static inline TfToken _GetMeshLightMaterialSyncMode(const UsdPrim &prim, float frame)
{
#if PXR_VERSION >= 2302
    // A mesh light created with primvars:arnold:light keeps the mesh material as it is
    UsdAttribute meshLightAttr = prim.GetAttribute(str::t_primvars_arnold_light);
    bool meshLight = false;
    if ((meshLightAttr && meshLightAttr.Get(&meshLight, frame) && meshLight) || !prim.HasAPI(TfToken("MeshLightAPI")))
        return TfToken();
    TfToken mode;
    UsdAttribute modeAttr = prim.GetAttribute(UsdLuxTokens->lightMaterialSyncMode);
    if (modeAttr && modeAttr.Get(&mode, frame) && !mode.IsEmpty())
        return mode;
    return UsdLuxTokens->materialGlowTintsLight; // Default of the MeshLightAPI
#else
    return TfToken();
#endif
}

// Reads the emission color of the material bound to a prim, i.e. its emission color times its emission
// weight. Returns false if there is no material, or if its emission can't be read as a constant value.
static inline bool _GetMaterialGlow(const UsdPrim &prim, float frame, GfVec3f &glow)
{
    UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(UsdShadeTokens->full);
    if (!material)
        return false;
    UsdPrim shaderPrim;
    GetMaterialTargets(material, shaderPrim);
    UsdShadeShader shader(shaderPrim);
    TfToken shaderId;
    if (!shader || !shader.GetShaderId(&shaderId))
        return false;
    // Reads an unconnected input, keeping the default value if it isn't authored
    auto readInput = [&](const char *name, auto &value) {
        UsdShadeInput input = shader.GetInput(TfToken(name));
        if (!input)
            return true;
        if (input.HasConnectedSource())
            return false;
        input.Get(&value, frame);
        return true;
    };
    float weight = 1.f;
    GfVec3f color(0.f);
    if (shaderId == TfToken("UsdPreviewSurface")) {
        if (!readInput("emissiveColor", color))
            return false;
    } else if (TfStringContains(shaderId.GetString(), "standard_surface")) {
        // arnold:standard_surface and the MaterialX ND_standard_surface_surfaceshader share these defaults
        weight = 0.f;
        color = GfVec3f(1.f);
        if (!readInput("emission", weight) || !readInput("emission_color", color))
            return false;
    } else {
        return false;
    }
    glow = color * weight;
    return true;
}

static inline void _ReadMeshLight(const UsdPrim &prim, UsdArnoldReaderContext &context, AtNode *node, const TimeSettings &time,
    uint8_t &visibilityMask)
{
    float frame = time.frame;
    // Check if there is a parameter primvars:arnold:light
    UsdAttribute meshLightAttr = prim.GetAttribute(str::t_primvars_arnold_light);
    bool meshLight = false;
    if (meshLightAttr && meshLightAttr.Get(&meshLight, frame) && meshLight) {
        // we have a geometry light for this mesh
        std::string lightName = AiNodeGetName(node);
        lightName += "/light";
        AtNode *meshLightNode = context.CreateArnoldNode("mesh_light", lightName.c_str());
        AiNodeSetPtr(meshLightNode, str::mesh, (void*)node);
        // Read the arnold parameters for this light
        ReadArnoldParameters(prim, context, meshLightNode, time, "primvars:arnold:light");
        ReadLightShaders(prim, prim.GetAttribute(_tokens->PrimvarsArnoldLightShaders), meshLightNode, context);
    } else {
#if PXR_VERSION >= 2302 
        if (prim.HasAPI(TfToken("MeshLightAPI"))) {
            std::string lightName = AiNodeGetName(node);
            lightName += "/light";
            AtNode *meshLightNode = context.CreateArnoldNode("mesh_light", lightName.c_str());
            AiNodeSetPtr(meshLightNode, str::mesh, (void*)node);
            ReadLightCommon(prim, meshLightNode, time);
            ReadLightNormalize(prim, meshLightNode, time);
            ReadLightShapingParams(prim, meshLightNode, time, false);
            ReadMatrix(prim, meshLightNode, time, context);
            // Apply arnold:light:* primvars (same as the primvars:arnold:light path)
            ReadArnoldParameters(prim, context, meshLightNode, time, "primvars:arnold:light");
            ReadLightShaders(prim, prim.GetAttribute(_tokens->PrimvarsArnoldLightShaders), meshLightNode, context);
            // Apply bare arnold:attr_name primvars if attr_name exists in the mesh_light node entry
            {
                const AtNodeEntry *nentry = AiNodeGetNodeEntry(meshLightNode);
                const static std::string s_lightPrefix = "arnold:light:";
                const static std::string s_arnoldPrefix = "arnold:";
                for (const UsdGeomPrimvar &primvar : context.GetPrimvars()) {
                    const std::string primvarName = primvar.GetPrimvarName().GetString();
                    if (primvarName.length() > s_arnoldPrefix.length() &&
                        TfStringStartsWith(primvarName, s_arnoldPrefix) &&
                        !TfStringStartsWith(primvarName, s_lightPrefix) &&
                        primvarName != "arnold:matrix") {
                        const std::string paramName = primvarName.substr(s_arnoldPrefix.length());
                        const AtParamEntry *paramEntry = AiNodeEntryLookUpParameter(nentry, AtString(paramName.c_str()));
                        if (paramEntry) {
                            ReadAttribute(primvar.GetAttr(), meshLightNode, paramName, time, context, AiParamGetType(paramEntry));
                        }
                    }
                }
            }
            const TfToken materialSyncMode = _GetMeshLightMaterialSyncMode(prim, frame);
            if (materialSyncMode == UsdLuxTokens->noMaterialResponse) {
                // The mesh shows the light instead of its material, whose binding the mesh reader skipped: a
                // flat shader with the radiance of the light. It is only visible to camera and shadow rays,
                // the light already handles the illumination.
                AtNode *surface = context.CreateArnoldNode("flat", (lightName + "/surface").c_str());
                AtRGB color = AiNodeGetRGB(meshLightNode, str::color) * AiNodeGetFlt(meshLightNode, str::intensity) *
                              powf(2.f, AiNodeGetFlt(meshLightNode, str::exposure));
                if (AiNodeGetBool(meshLightNode, str::normalize)) {
                    const float area = ArnoldUsdGetPolymeshWorldArea(node);
                    if (area > AI_EPSILON)
                        color *= 1.f / area;
                }
                AiNodeSetRGB(surface, str::color, color.r, color.g, color.b);
                AiNodeSetPtr(node, str::shader, (void*)surface);
                AiNodeResetParameter(node, str::shidxs);
                visibilityMask = AI_RAY_CAMERA | AI_RAY_SHADOW;
            } else if (materialSyncMode == UsdLuxTokens->materialGlowTintsLight) {
                // The light color is tinted by the emission of the material. Without a material, or with an
                // emission we can't read, the light keeps its own color.
                GfVec3f glow;
                if (_GetMaterialGlow(prim, frame, glow)) {
                    const AtRGB color = AiNodeGetRGB(meshLightNode, str::color);
                    AiNodeSetRGB(meshLightNode, str::color, color.r * glow[0], color.g * glow[1], color.b * glow[2]);
                }
            }
        }
#endif
    }
}

// Read the USD data that is common to geometries (matrix, visibility, materials, etc..)
static inline void _ReadGenericShape(const UsdPrim &prim, UsdArnoldReaderContext &context, AtNode *node, const TimeSettings &time, 
    const char *arnoldNamespace, PrimvarsRemapper *primvarsRemapper = nullptr, bool readMaterial = true)
{
    ReadMatrix(prim, node, time, context);

    float frame = time.frame;
    bool primVisibility = context.GetPrimVisibility(prim, frame);
    UsdArnoldReader *reader = context.GetReader();
    // If this primitive is being updated to become visible, we reset its visibity #2092
    if (primVisibility && reader != nullptr && reader->IsUpdating() && AiNodeGetByte(node, str::visibility) == 0) {
        AiNodeSetByte(node, str::visibility, AI_RAY_ALL);
    }

    // If requested, we can read the material bindings
    if (readMaterial) {
        int derivedType = AiNodeEntryGetDerivedType(AiNodeGetNodeEntry(node));
        // For volumes, we do not assign a default shader 
        // as it could cause problems in Arnold
        ReadMaterialBinding(prim, node, context, 
            derivedType != AI_NODE_SHAPE_PROCEDURAL);
    }
    
    uint8_t visibilityMask = AI_RAY_ALL;
    if (AiNodeIs(node, str::polymesh)) {
        // Currently, we only read sidedness and mesh light attributes for polymeshes
        UsdGeomGprim geom(prim);
        _ReadSidedness(geom, node, frame);
        _ReadMeshLight(prim, context, node, time, visibilityMask);
    }

    // Read the primvars (which are not namespaced with "arnold"), with an eventual primvars remapper
    ReadPrimvars(prim, node, time, context, primvarsRemapper);
    // Read the parameters that are explicitely namespaced for arnold
    ReadArnoldParameters(prim, context, node, time, arnoldNamespace);
    // The mesh light can restrict the rays seeing the mesh, whatever its arnold visibility
    if (visibilityMask != AI_RAY_ALL)
        AiNodeSetByte(node, str::visibility, AiNodeGetByte(node, str::visibility) & visibilityMask);
    // If this primitive is hidden, we must set the arnold visibility to 0
    if (!primVisibility) {
        AiNodeSetByte(node, str::visibility, 0);
    }
}

} // namespace

struct MeshOrientation {
    MeshOrientation() : reverse(false) {}

    VtIntArray nsidesArray;
    bool reverse;
    template <class T>
    bool OrientFaceIndexAttribute(T& attr);
};
// Reverse an attribute of the face. Basically, it converts from the clockwise
// to the counterclockwise and back.
template <class T>
bool MeshOrientation::OrientFaceIndexAttribute(T& attr)
{
    if (!reverse)
        return true;

    size_t attrSize = attr.size();
    size_t counter = 0;
    for (auto npoints : nsidesArray) {
        for (size_t j = 0; j < (size_t) npoints / 2; j++) {
            size_t from = counter + j;
            size_t to = counter + npoints - 1 - j;
            if (from >= attrSize || to >= attrSize) 
                return false;
            std::swap(attr[from], attr[to]);
        }
        counter += npoints;
    }
    return true;
}

class MeshPrimvarsRemapper : public PrimvarsRemapper
{
public:
    MeshPrimvarsRemapper(MeshOrientation &orientation) : _orientation(orientation), _holeFilter(nullptr) {}
    MeshPrimvarsRemapper(MeshOrientation &orientation, const MeshHoleFilter *holeFilter)
        : _orientation(orientation), _holeFilter(holeFilter) {}
    virtual ~MeshPrimvarsRemapper() {}
    bool ReadPrimvar(const TfToken& primvar) override;  
    bool RemapValues(const UsdGeomPrimvar &primvar, const TfToken &interpolation, 
        VtValue &value) override;
    bool RemapIndexes(const UsdGeomPrimvar &primvar, const TfToken &interpolation, 
        std::vector<unsigned int> &indexes) override;
private:
    MeshOrientation &_orientation;
    const MeshHoleFilter *_holeFilter;
};
bool MeshPrimvarsRemapper::ReadPrimvar(const TfToken& primvar)
{
    // "normals" is translated as "nlist", we don't want to have it as user data
    if (primvar == _tokens->normals)
        return false;
    return true;
}

bool MeshPrimvarsRemapper::RemapValues(const UsdGeomPrimvar &primvar, const TfToken &interpolation,
        VtValue &value) 
{
    if (_holeFilter == nullptr || _holeFilter->Empty())
        return false;

    if (interpolation == UsdGeomTokens->uniform) {
        return _holeFilter->FilterUniformValue(value);
    }
    // Face-varying values are NOT filtered here — the index filtering in
    // RemapIndexes already skips hole-face entries, and the indices still
    // reference positions in the original (unfiltered) values array.
    return false;
}

bool MeshPrimvarsRemapper::RemapIndexes(const UsdGeomPrimvar &primvar, const TfToken &interpolation, 
        std::vector<unsigned int> &indexes) 
{
    if (interpolation != UsdGeomTokens->faceVarying)
        return false;

    // Filter hole faces from face-varying indices
    if (_holeFilter != nullptr && !_holeFilter->Empty()) {
        _holeFilter->FilterFaceVaryingArray(indexes);
    }

    if (!_orientation.OrientFaceIndexAttribute(indexes)) {
        const UsdAttribute &attr = primvar.GetAttr();

        AiMsgWarning(
                "[usd] Invalid primvar indices in %s.%s", attr.GetPrim().GetPath().GetString().c_str(),
                attr.GetName().GetString().c_str());

    }
    return true;
}
/** Reading a USD Mesh description to Arnold
 **/
AtNode* UsdArnoldReadMesh::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    // For some attributes, we should never try to read them with motion blur,
    // we use another timeSettings for them
    TimeSettings staticTime(time);
    staticTime.motionBlur = false;

    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    // Get mesh.
    UsdGeomMesh mesh(prim);

    UsdArnoldSkelData *skelData = context.GetSkelData();
    if (skelData) {
        std::string primName = context.GetArnoldNodeName(prim.GetPath().GetText());
        skelData->CreateAdapters(context, primName);
    }

    MeshOrientation meshOrientation;
    // Get orientation. If Left-handed, we will need to invert the vertex
    // indices
    {
        TfToken orientationToken;
        if (mesh.GetOrientationAttr().Get(&orientationToken, frame)) {
            if (orientationToken == UsdGeomTokens->leftHanded) {
                meshOrientation.reverse = true;
                mesh.GetFaceVertexCountsAttr().Get(&meshOrientation.nsidesArray, frame);
            }
        }
    }

    // Read subdivision scheme early — needed to determine hole handling
    TfToken subdiv;
    mesh.GetSubdivisionSchemeAttr().Get(&subdiv, time.frame);

    // Read holeIndices for non-subdivided meshes.
    // USD holeIndices marks faces as invisible (not rendered).
    // We handle this by removing hole faces from nsides/vidxs entirely.
    MeshHoleFilter holeFilter;
    VtIntArray originalNsides; // original nsides; only populated if there are holes
    if (subdiv == UsdGeomTokens->none) {
        VtIntArray holeIndices;
        mesh.GetHoleIndicesAttr().Get(&holeIndices, frame);
        if (!holeIndices.empty()) {
            mesh.GetFaceVertexCountsAttr().Get(&originalNsides, frame);
            holeFilter.Build(holeIndices, originalNsides);
        }
    }

    if (!holeFilter.Empty()) {
        // Filter nsides: exclude hole faces
        VtIntArray filteredNsides = originalNsides;
        holeFilter.FilterUniformArray(filteredNsides);
        // Match the non-hole path which uses AI_TYPE_BYTE for nsides.
        std::vector<uint8_t> nsides_byte(filteredNsides.begin(), filteredNsides.end());
        AiNodeSetArray(node, str::nsides, AiArrayConvert(nsides_byte.size(), 1, AI_TYPE_BYTE, nsides_byte.data()));

        // Filter vidxs: exclude vertex indices belonging to hole faces
        VtIntArray allVidxs;
        mesh.GetFaceVertexIndicesAttr().Get(&allVidxs, frame);
        holeFilter.FilterFaceVaryingArray(allVidxs);

        // Handle left-handed orientation
        if (meshOrientation.reverse) {
            meshOrientation.nsidesArray = filteredNsides;
            meshOrientation.OrientFaceIndexAttribute(allVidxs);
        }

        std::vector<unsigned int> vidxs_uint(allVidxs.begin(), allVidxs.end());
        AiNodeSetArray(node, str::vidxs, AiArrayConvert(vidxs_uint.size(), 1, AI_TYPE_UINT, vidxs_uint.data()));
    } else {
        // No holes: use standard attribute reading
        ReadAttribute(mesh.GetFaceVertexCountsAttr(), node, "nsides", staticTime,
            context, AI_TYPE_ARRAY, AI_TYPE_BYTE);

        if (!meshOrientation.reverse) {
            ReadAttribute(mesh.GetFaceVertexIndicesAttr(), node, "vidxs", staticTime,
                context, AI_TYPE_ARRAY, AI_TYPE_UINT);
        } else {
            VtIntArray array;
            mesh.GetFaceVertexIndicesAttr().Get(&array, frame);
            size_t size = array.size();
            if (size > 0) {
                meshOrientation.OrientFaceIndexAttribute(array);
                std::vector<unsigned int> arnold_vec(array.begin(), array.end());
                AiNodeSetArray(node, str::vidxs, AiArrayConvert(size, 1, AI_TYPE_UINT, arnold_vec.data()));
            } else
                AiNodeResetParameter(node, str::vidxs);
        }
    }

    bool hasVelocities = _ReadPointsAndVelocities(mesh, node, str::vlist, context);

    // Read USD builtin normals
    const bool wantNormals = subdiv == UsdGeomTokens->none;
    UsdAttribute normalsAttr = GetNormalsAttribute(mesh);
    if (normalsAttr.HasAuthoredValue() && wantNormals) {
        // normals need to have the same number of keys than vlist
        AtArray *vlistArray = AiNodeGetArray(node, str::vlist);
        const unsigned int vListKeys = (vlistArray) ? AiArrayGetNumKeys(vlistArray) : 1;
        // If velocities were authored, then we just want to check the values from the current frame
        GfInterval timeInterval = (vListKeys > 1 && !hasVelocities) ? 
                                GfInterval(time.start(), time.end()) :
                                GfInterval(frame, frame);

        std::vector<GfVec3f> normalsArray;
        std::vector<unsigned int> nidxs; // Flattened array that we are going to pass to arnold
        normalsArray.reserve(vListKeys * (vlistArray ? AiArrayGetNumElements(vlistArray) : 0));
        unsigned int normalsElemCount = 0;

        UsdGeomPrimvar normalsPrimvar(normalsAttr);
        TfToken normalsInterp = GetNormalsInterpolation(mesh);

        // We sample the normals at the same keys as the points
        for (unsigned int key = 0; key < vListKeys; ++key) {
            double timeSample = timeInterval.GetMin() +
                               ((double) key / (double)AiMax(1u, (vListKeys - 1))) * 
                               (timeInterval.GetMax() - timeInterval.GetMin());

            VtValue normalsValue;
            if (normalsAttr.Get(&normalsValue, timeSample)) {
                const VtArray<GfVec3f> &normalsVec = normalsValue.Get<VtArray<GfVec3f>>();
                const VtArray<GfVec3f> *outNormals = &normalsVec;
                // Right now hydra doesn't skin the normals, so we don't do it in the procedural anymore. When hydra will have this ability, the following lines
                // should be uncommented:
                // VtArray<GfVec3f> skinnedArray;
                // if (skelData && skelData->ApplyPointsSkinning(prim, normalsVec, skinnedArray, context, timeSample, UsdArnoldSkelData::SKIN_NORMALS)) {
                //     outNormals = &skinnedArray;
                // }
                if (key == 0)
                    normalsElemCount = outNormals->size();
                else if (outNormals->size() != normalsElemCount){
                    normalsArray.insert(normalsArray.end(), normalsArray.begin(), normalsArray.begin() + normalsElemCount);
                    continue;
                }
                normalsArray.insert(normalsArray.end(), outNormals->begin(), outNormals->end());
            }
        }
        // To follow hydra behavior, we reset the normals if the prim is skinned
        const bool primIsSkinned = skelData && skelData->HasSkinning(prim);
        if (normalsArray.empty() || primIsSkinned)
            AiNodeResetParameter(node, str::nlist);
        else {
            AiNodeSetArray(node, str::nlist, AiArrayConvert(normalsElemCount, vListKeys, AI_TYPE_VECTOR, normalsArray.data()));
            TfToken normalsInterp = GetNormalsInterpolation(mesh);
            // Arnold expects indexed normals, so we need to create the nidxs list accordingly
            if (normalsInterp == UsdGeomTokens->varying || (normalsInterp == UsdGeomTokens->vertex)) {
                if (normalsPrimvar && normalsPrimvar.IsIndexed()) {
                    VtIntArray normalsIndices;
                    normalsPrimvar.GetIndices(&normalsIndices, UsdTimeCode(timeInterval.GetMin())); // same timesample as normalsElemCount - is it correct ?
                    AtArray *vidxsArray = AiNodeGetArray(node, str::vidxs);   
                    const uint32_t nbIdx = AiArrayGetNumElements(vidxsArray);
                    for (uint32_t i=0; i < nbIdx; ++i) {
                        nidxs.push_back(normalsIndices[AiArrayGetUInt(vidxsArray, i)]);
                    }
                    AiNodeSetArray(node, str::nidxs, AiArrayConvert(nidxs.size(), 1, AI_TYPE_UINT, nidxs.data()));
                } else {
                    AiNodeSetArray(node, str::nidxs, AiArrayCopy(AiNodeGetArray(node, str::vidxs)));
                }
            }
            else if (normalsInterp == UsdGeomTokens->faceVarying) 
            {
                std::vector<unsigned int> nidxs;
                if (normalsPrimvar && normalsPrimvar.IsIndexed()) {
                    VtIntArray indices;
                    normalsPrimvar.GetIndices(&indices, UsdTimeCode(frame)); 
                    nidxs.reserve(indices.size());
                    for (int ind: indices) {
                        nidxs.push_back(ind);
                    }
                }
                if (nidxs.empty()) {
                    nidxs.resize(normalsElemCount);
                    // Fill it with 0, 1, ..., 99.
                    std::iota(std::begin(nidxs), std::end(nidxs), 0);
                }
                // Filter out face-varying entries belonging to hole faces
                if (!holeFilter.Empty()) {
                    holeFilter.FilterFaceVaryingArray(nidxs);
                }
                // If the mesh is left handed we need to reorder the indices
                if (meshOrientation.reverse) {
                    meshOrientation.OrientFaceIndexAttribute(nidxs);
                }
                AiNodeSetArray(node, str::nidxs, AiArrayConvert(nidxs.size(), 1, AI_TYPE_UINT, nidxs.data()));
            }
        }
    }

    // reset subdiv_iterations to 0, unless primvars:arnold:subdiv_iterations is 
    // explicitely set, in which case it would be applied during readArnoldParameter #1929
    if (!HasConstantPrimvar(context, str::t_primvars_arnold_subdiv_iterations))
        AiNodeSetByte(node, str::subdiv_iterations, 0);

    std::vector<UsdGeomSubset> subsets = UsdGeomSubset::GetAllGeomSubsets(mesh);
    // A mesh light with noMaterialResponse ignores the materials, _ReadMeshLight assigns its shader
    const bool readMaterial = _GetMeshLightMaterialSyncMode(prim, frame) != UsdLuxTokens->noMaterialResponse;

    if (!subsets.empty() && readMaterial) {
        // Currently, subsets are only used for shader & disp_map assignments
        VtIntArray faceVtxArray;
        mesh.GetFaceVertexCountsAttr().Get(&faceVtxArray, frame);
        ReadSubsetsMaterialBinding(prim, node, context, subsets, faceVtxArray.size());

        // If holes were removed, the shidxs array has entries for all original faces.
        // We need to filter it to match the reduced face count.
        if (!holeFilter.Empty()) {
            AtArray* shidxsArray = AiNodeGetArray(node, str::shidxs);
            if (shidxsArray) {
                const uint32_t numElements = AiArrayGetNumElements(shidxsArray);
                std::vector<uint8_t> shidxs(numElements);
                for (uint32_t i = 0; i < numElements; ++i)
                    shidxs[i] = AiArrayGetByte(shidxsArray, i);
                if (holeFilter.FilterUniformArray(shidxs)) {
                    AiNodeSetArray(node, str::shidxs,
                        AiArrayConvert(shidxs.size(), 1, AI_TYPE_BYTE, shidxs.data()));
                }
            }
        }
    } 

    UsdAttribute cornerWeightsAttr = mesh.GetCornerSharpnessesAttr();
    UsdAttribute creaseWeightsAttr = mesh.GetCreaseSharpnessesAttr();
    if (cornerWeightsAttr.HasAuthoredValue() || creaseWeightsAttr.HasAuthoredValue()) {
        VtIntArray cornerIndices;
        mesh.GetCornerIndicesAttr().Get(&cornerIndices, frame);
        VtArray<float> cornerWeights;
        cornerWeightsAttr.Get(&cornerWeights, frame);

        VtIntArray creaseIndices;
        mesh.GetCreaseIndicesAttr().Get(&creaseIndices, frame);
        VtArray<float> creaseWeights;
        creaseWeightsAttr.Get(&creaseWeights, frame);
        VtIntArray creaseLengths;
        mesh.GetCreaseLengthsAttr().Get(&creaseLengths, frame);
        ArnoldUsdReadCreases(node, cornerIndices, cornerWeights, creaseIndices, creaseLengths, creaseWeights);
    }

     MeshPrimvarsRemapper primvarsRemapper(meshOrientation, &holeFilter);
    _ReadGenericShape(prim, context, node, time, "primvars:arnold", &primvarsRemapper, subsets.empty() && readMaterial);

    // Check if subdiv_iterations were set in ReadArnoldParameters,
    // and only set the subdiv_type if it's > 0. If we don't do this,
    // we get smoothed normals by default.
    // Also, we only read the builtin subdivisionScheme if the arnold
    // attribute wasn't explcitely set above, through primvars:arnold (see #679)
    if ((!HasConstantPrimvar(context, str::t_primvars_arnold_subdiv_type)) &&
            (AiNodeGetByte(node, str::subdiv_iterations) > 0)) {
        if (subdiv == UsdGeomTokens->none)
            AiNodeSetStr(node, str::subdiv_type, str::none);
        else if (subdiv == UsdGeomTokens->catmullClark)
            AiNodeSetStr(node, str::subdiv_type, str::catclark);
        else if (subdiv == UsdGeomTokens->bilinear)
            AiNodeSetStr(node, str::subdiv_type, str::linear);
        else
            AiMsgWarning(
                "[usd] %s subdivision scheme not supported for mesh on path %s", subdiv.GetString().c_str(),
                mesh.GetPath().GetString().c_str());
    }

    return node;
}

class CurvesPrimvarsRemapper : public PrimvarsRemapper
{
public:
    CurvesPrimvarsRemapper(bool remapValues, bool pinnedCurve, ArnoldUsdCurvesData &curvesData) : 
                    _remapValues(remapValues), _pinnedCurve(pinnedCurve), _curvesData(curvesData) {}
    virtual ~CurvesPrimvarsRemapper() {}
    bool ReadPrimvar(const TfToken& primvar) override;
    bool RemapValues(const UsdGeomPrimvar &primvar, const TfToken &interpolation, 
        VtValue &value) override;
    void RemapPrimvar(TfToken &name, std::string &interpolation) override;
private:
    bool _remapValues, _pinnedCurve;
    ArnoldUsdCurvesData &_curvesData;
};
bool CurvesPrimvarsRemapper::ReadPrimvar(const TfToken& primvar)
{
    // "normals" is translated as "orientations", we don't want to have it as user data
    if (primvar == _tokens->normals)
        return false;
    return true;
}

bool CurvesPrimvarsRemapper::RemapValues(const UsdGeomPrimvar &primvar, const TfToken &interpolation, 
    VtValue &value)
{
    if (!_remapValues)
        return false;

    if (interpolation != UsdGeomTokens->vertex && interpolation != UsdGeomTokens->varying) 
        return false;

    if (_pinnedCurve && interpolation == UsdGeomTokens->vertex)
        return false;

    // Try to read any of the following types, depending on which type the value is holding
    return _curvesData.RemapCurvesVertexPrimvar<float, double, GfVec2f, GfVec2d, GfVec3f, 
                GfVec3d, GfVec4f, GfVec4d, int, unsigned int, unsigned char, bool>(value);

}
void CurvesPrimvarsRemapper::RemapPrimvar(TfToken &name, std::string &interpolation)
{
    // primvars:st should be converted to curves "uvs" #957
    if (name == str::t_st)
        name = str::t_uvs;
}

AtNode* UsdArnoldReadCurves::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    // For some attributes, we should never try to read them with motion blur,
    // we use another timeSettings for them
    TimeSettings staticTime(time);
    staticTime.motionBlur = false;

    UsdGeomCurves curves(prim);
    UsdArnoldSkelData *skelData = context.GetSkelData();
    if (skelData) {
        std::string primName = context.GetArnoldNodeName(prim.GetPath().GetText());
        skelData->CreateAdapters(context, primName);
    }  

    AtNode *node = context.CreateArnoldNode("curves", prim.GetPath().GetText());
    AtString basis = str::linear;
    bool isValidPinnedCurve = false;
    if (prim.IsA<UsdGeomBasisCurves>()) {
        // TODO: use a scope_pointer for curves and basisCurves.
        UsdGeomBasisCurves basisCurves(prim);
        TfToken curveType, wrapMode;
        basisCurves.GetTypeAttr().Get(&curveType, frame);
        basisCurves.GetWrapAttr().Get(&wrapMode, frame);
        if (curveType == UsdGeomTokens->cubic) {
            TfToken basisType;
            basisCurves.GetBasisAttr().Get(&basisType, frame);
            if (basisType == UsdGeomTokens->bezier)
                basis = str::bezier;
            else if (basisType == UsdGeomTokens->bspline)
                basis = str::b_spline;
            else if (basisType == UsdGeomTokens->catmullRom)
                basis = str::catmull_rom;
#if ARNOLD_VERSION_NUM >= 70103
            if (basisType == UsdGeomTokens->bspline || basisType == UsdGeomTokens->catmullRom) {
                AiNodeSetStr(node, str::wrap_mode, AtString(wrapMode.GetText()));
                if (wrapMode == UsdGeomTokens->pinned)
                    isValidPinnedCurve = true;
            }
#endif
        }
    }

    AiNodeSetStr(node, str::basis, basis);

    // CV counts per curve
    ReadAttribute(curves.GetCurveVertexCountsAttr(), node, "num_points", staticTime,
            context, AI_TYPE_ARRAY, AI_TYPE_UINT);
    
    // CVs positions
    _ReadPointsAndVelocities(curves, node, "points", context);

    // Widths
    // We need to divide the width by 2 in order to get the radius for arnold points
    VtIntArray vertexCounts;
    curves.GetCurveVertexCountsAttr().Get(&vertexCounts, frame);
    const auto vstep = basis == str::bezier ? 3 : 1;
    const auto vmin = basis == str::linear ? 2 : 4;
    ArnoldUsdCurvesData curvesData(vmin, vstep, vertexCounts);

    VtValue widthValues;
    if (curves.GetWidthsAttr().Get(&widthValues, frame)) {
        TfToken widthInterpolation = curves.GetWidthsInterpolation();
        if ((widthInterpolation == UsdGeomTokens->vertex || widthInterpolation == UsdGeomTokens->varying) &&
                basis != str::linear) {
            // if radius data is per-vertex and the curve is pinned, then don't remap
            if (!(widthInterpolation == UsdGeomTokens->vertex && isValidPinnedCurve))
                curvesData.RemapCurvesVertexPrimvar<float, double>(widthValues);
            curvesData.SetRadiusFromValue(node, widthValues);
        } else {
            curvesData.SetRadiusFromValue(node, widthValues);
        }
    } else {
        // Width isn't defined, we assume a constant width equal to 1
        AiNodeSetFlt(node, str::radius, 0.5);
    }
    VtValue normalsValues;
    if (curves.GetNormalsAttr().Get(&normalsValues, frame)) {
        if (basis == str::linear)
            AiMsgWarning("%s : Orientations not supported on linear curves", AiNodeGetName(node));
        else
            curvesData.SetOrientationFromValue(node, normalsValues);
    }
    std::vector<UsdGeomSubset> subsets = UsdGeomSubset::GetAllGeomSubsets(curves);

    if (!subsets.empty()) {
        // Currently, subsets are only used for shader & disp_map assignments
        VtIntArray curveVtxArray;
        curves.GetCurveVertexCountsAttr().Get(&curveVtxArray, frame);
        ReadSubsetsMaterialBinding(prim, node, context, subsets, curveVtxArray.size());
    }

    CurvesPrimvarsRemapper primvarsRemapper((basis != str::linear), isValidPinnedCurve, curvesData);
    // note that sidedness wasn't being tested here
    _ReadGenericShape(prim, context, node, time, "primvars:arnold", &primvarsRemapper, subsets.empty());
    return node;
}

AtNode* UsdArnoldReadPoints::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    AtNode *node = context.CreateArnoldNode("points", prim.GetPath().GetText());
    
    UsdGeomPoints points(prim);
    // Points positions
    UsdArnoldSkelData *skelData = context.GetSkelData();
    if (skelData) {
        std::string primName = context.GetArnoldNodeName(prim.GetPath().GetText());
        skelData->CreateAdapters(context, primName);
    }
    _ReadPointsAndVelocities(points, node, "points", context);

    AtArray *pointsArray = AiNodeGetArray(node, AtString("points"));
    unsigned int pointsSize = (pointsArray) ? AiArrayGetNumElements(pointsArray) : 0;

    // --- Houdini Gaussian Splat detection -----------------------------------
    // Houdini exports gaussian splats as a UsdGeomPoints prim with a
    // primvars:GS_Alpha attribute (linear opacity). The other GS attributes
    // are: primvars:displayColor (gs_sh DC, already normalized),
    // primvars:scale (gs_scale, linear), primvars:orient (rotation, GfQuatf).
    UsdGeomPrimvarsAPI primvarsAPI(prim);
    if (primvarsAPI.HasPrimvar(TfToken("GS_Alpha"))) {
        AiNodeSetStr(node, str::mode, str::gaussian);

        // gs_sh from primvars:displayColor (values already = raw_f_dc * C0 + 0.5)
        UsdGeomPrimvar displayColorPv = primvarsAPI.GetPrimvar(TfToken("displayColor"));
        if (displayColorPv) {
            VtArray<GfVec3f> displayColor;
            if (displayColorPv.Get(&displayColor, frame) && !displayColor.empty())
                AiNodeSetArray(node, str::gs_sh,
                    AiArrayConvert(displayColor.size(), 1, AI_TYPE_RGB, displayColor.cdata()));
        }

        // gs_opacity from primvars:GS_Alpha (already linear [0,1])
        UsdGeomPrimvar gsAlphaPv = primvarsAPI.GetPrimvar(TfToken("GS_Alpha"));
        {
            VtArray<float> opacities;
            if (gsAlphaPv.Get(&opacities, frame) && !opacities.empty())
                AiNodeSetArray(node, str::gs_opacity,
                    AiArrayConvert(opacities.size(), 1, AI_TYPE_FLOAT, opacities.cdata()));
        }

        // gs_scale from primvars:scale (already linear, exp() already applied by Houdini)
        UsdGeomPrimvar scalePv = primvarsAPI.GetPrimvar(TfToken("scale"));
        if (scalePv) {
            VtArray<GfVec3f> scales;
            if (scalePv.Get(&scales, frame) && !scales.empty())
                AiNodeSetArray(node, str::gs_scale,
                    AiArrayConvert(scales.size(), 1, AI_TYPE_VECTOR, scales.cdata()));
        }

        // gs_rotation from primvars:orient: GfQuatf is (w, x, y, z),
        // Arnold gs_rotation expects 4 floats per splat as [x, y, z, w]
        UsdGeomPrimvar orientPv = primvarsAPI.GetPrimvar(TfToken("orient"));
        if (orientPv) {
            VtArray<GfQuatf> orientations;
            if (orientPv.Get(&orientations, frame) && !orientations.empty()) {
                const size_t n = orientations.size();
                AtArray* rotArray = AiArrayAllocate(n * 4, 1, AI_TYPE_FLOAT);
                float* out = static_cast<float*>(AiArrayMap(rotArray));
                for (size_t i = 0; i < n; ++i) {
                    const GfVec3f& imag = orientations[i].GetImaginary();
                    const float    w    = orientations[i].GetReal();
                    out[i * 4 + 0] = imag[0]; // x
                    out[i * 4 + 1] = imag[1]; // y
                    out[i * 4 + 2] = imag[2]; // z
                    out[i * 4 + 3] = w;        // w
                }
                AiArrayUnmap(rotArray);
                AiNodeSetArray(node, str::gs_rotation, rotArray);
            }
        }

        // Set gaussian_splat_shader if no material will be bound
        AtUniverse* universe = AiNodeGetUniverse(node);
        AtNode* gsShader = AiNodeLookUpByName(universe, str::gaussian_splat_shader);
        if (gsShader == nullptr)
            gsShader = AiNode(universe, str::gaussian_splat_shader, str::gaussian_splat_shader);
        AiNodeSetPtr(node, str::shader, gsShader);

        // USD color space of displayColor, primvars:arnold:gs_input_color_space overrides it below
        ArnoldUsdSetGaussianSplatColorSpace(node, ArnoldUsdComputeGaussianSplatColorSpace(prim));

        _ReadGenericShape(prim, context, node, time, "primvars:arnold");
        return node;
    }
    // --- end Houdini Gaussian Splat -----------------------------------------

    // Points radius
    // We need to divide the width by 2 in order to get the radius for arnold points
    VtArray<float> widthArray;
    if (points.GetWidthsAttr().Get(&widthArray, frame)) {
        size_t widthCount = widthArray.size();
        if (widthCount <= 1 && pointsSize > widthCount) {
            // USD accepts empty width attributes, or a constant width for all points,
            // but arnold fails in that case. So we need to generate a dedicated array
            float radiusVal = (widthCount == 0) ? 0.f : widthArray[0] * 0.5f;
            // Create an array where each point has the same radius
            std::vector<float> radiusVec(pointsSize, radiusVal);
            AiNodeSetArray(node, str::radius, AiArrayConvert(pointsSize, 1, AI_TYPE_FLOAT, &radiusVec[0]));
        } else if (widthCount > 0) {
            AtArray *radiusArray = AiArrayAllocate(widthCount, 1, AI_TYPE_FLOAT);
            float *out = static_cast<float *>(AiArrayMap(radiusArray));
            for (unsigned int i = 0; i < widthCount; ++i) {
                out[i] = widthArray[i] * 0.5f;
            }
            AiArrayUnmap(radiusArray);
            AiNodeSetArray(node, str::radius, radiusArray);
        }
    }

    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    
    return node;
}

#if PXR_VERSION >= 2603
AtNode* UsdArnoldReadGaussianSplat::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    AtNode *node = context.CreateArnoldNode("points", prim.GetPath().GetText());

    UsdVolParticleField3DGaussianSplat gs(prim);

    // Enable gaussian splat mode
    AiNodeSetStr(node, str::mode, str::gaussian);

    // --- Positions ----------------------------------------------------------
    {
        UsdAttribute posAttr;
        bool isFloat = gs.UsesFloatPositions(&posAttr);
        if (posAttr) {
            if (isFloat) {
                VtArray<GfVec3f> positions;
                if (posAttr.Get(&positions, frame) && !positions.empty()) {
                    AiNodeSetArray(node, str::points,
                        AiArrayConvert(positions.size(), 1, AI_TYPE_VECTOR, positions.cdata()));
                }
            } else {
                VtArray<GfVec3h> positionsh;
                if (posAttr.Get(&positionsh, frame) && !positionsh.empty()) {
                    std::vector<GfVec3f> positions(positionsh.size());
                    for (size_t i = 0; i < positionsh.size(); ++i)
                        positions[i] = GfVec3f(positionsh[i]);
                    AiNodeSetArray(node, str::points,
                        AiArrayConvert(positions.size(), 1, AI_TYPE_VECTOR, positions.data()));
                }
            }
        }
    }

    // --- Scales -------------------------------------------------------------
    {
        UsdAttribute scaleAttr;
        bool isFloat = gs.UsesFloatScales(&scaleAttr);
        if (scaleAttr) {
            if (isFloat) {
                VtArray<GfVec3f> scales;
                if (scaleAttr.Get(&scales, frame) && !scales.empty()) {
                    AiNodeSetArray(node, str::gs_scale,
                        AiArrayConvert(scales.size(), 1, AI_TYPE_VECTOR, scales.cdata()));
                }
            } else {
                VtArray<GfVec3h> scalesh;
                if (scaleAttr.Get(&scalesh, frame) && !scalesh.empty()) {
                    std::vector<GfVec3f> scales(scalesh.size());
                    for (size_t i = 0; i < scalesh.size(); ++i)
                        scales[i] = GfVec3f(scalesh[i]);
                    AiNodeSetArray(node, str::gs_scale,
                        AiArrayConvert(scales.size(), 1, AI_TYPE_VECTOR, scales.data()));
                }
            }
        }
    }

    // --- Orientations -------------------------------------------------------
    // Arnold gs_rotation stores 4 floats per point as [x, y, z, w].
    // USD GfQuatf stores GetReal()=w and GetImaginary()=(x,y,z).
    {
        UsdAttribute orientAttr;
        bool isFloat = gs.UsesFloatOrientations(&orientAttr);
        if (orientAttr) {
            VtArray<GfQuatf> orientations;
            if (!isFloat) {
                VtArray<GfQuath> orientationsh;
                if (orientAttr.Get(&orientationsh, frame) && !orientationsh.empty()) {
                    orientations.resize(orientationsh.size());
                    for (size_t i = 0; i < orientationsh.size(); ++i)
                        orientations[i] = GfQuatf(orientationsh[i]);
                }
            } else {
                orientAttr.Get(&orientations, frame);
            }
            if (!orientations.empty()) {
                size_t n = orientations.size();
                AtArray *rotArray = AiArrayAllocate(n * 4, 1, AI_TYPE_FLOAT);
                float *out = static_cast<float *>(AiArrayMap(rotArray));
                for (size_t i = 0; i < n; ++i) {
                    const GfVec3f &imag = orientations[i].GetImaginary();
                    float w = orientations[i].GetReal();
                    out[i * 4 + 0] = imag[0]; // x
                    out[i * 4 + 1] = imag[1]; // y
                    out[i * 4 + 2] = imag[2]; // z
                    out[i * 4 + 3] = w;       // w
                }
                AiArrayUnmap(rotArray);
                AiNodeSetArray(node, str::gs_rotation, rotArray);
            }
        }
    }

    // --- Opacities ----------------------------------------------------------
    {
        UsdAttribute opAttr;
        bool isFloat = gs.UsesFloatOpacities(&opAttr);
        if (opAttr) {
            if (isFloat) {
                VtArray<float> opacities;
                if (opAttr.Get(&opacities, frame) && !opacities.empty()) {
                    AiNodeSetArray(node, str::gs_opacity,
                        AiArrayConvert(opacities.size(), 1, AI_TYPE_FLOAT, opacities.cdata()));
                }
            } else {
                VtArray<GfHalf> opacitiesh;
                if (opAttr.Get(&opacitiesh, frame) && !opacitiesh.empty()) {
                    std::vector<float> opacities(opacitiesh.size());
                    for (size_t i = 0; i < opacitiesh.size(); ++i)
                        opacities[i] = static_cast<float>(opacitiesh[i]);
                    AiNodeSetArray(node, str::gs_opacity,
                        AiArrayConvert(opacities.size(), 1, AI_TYPE_FLOAT, opacities.data()));
                }
            }
        }
    }

    // --- Spherical harmonics coefficients -----------------------------------
    // Arnold's gaussianEvalSh expects the DC SH coefficient (index 0 per
    // particle) pre-stored as (raw_f_dc * C0 + 0.5), where
    // C0 = 0.28209479177387814 (the l=0 SH basis constant).
    // USD radiance:sphericalHarmonicsCoefficients stores raw coefficients;
    // apply the transformation here before building the Arnold atarray.
    bool gsShSet = false;
    {
        UsdAttribute shAttr;
        bool isFloat = gs.UsesFloatRadianceCoefficients(&shAttr);
        if (shAttr) {
            std::vector<GfVec3f> shCoeffs;
            if (isFloat) {
                VtArray<GfVec3f> tmp;
                if (shAttr.Get(&tmp, frame) && !tmp.empty())
                    shCoeffs.assign(tmp.begin(), tmp.end());
            } else {
                VtArray<GfVec3h> tmph;
                if (shAttr.Get(&tmph, frame) && !tmph.empty()) {
                    shCoeffs.resize(tmph.size());
                    for (size_t i = 0; i < tmph.size(); ++i)
                        shCoeffs[i] = GfVec3f(tmph[i]);
                }
            }
            if (!shCoeffs.empty()) {
                // Determine how many SH coefficients exist per point so we
                // can locate the DC term (index 0 per particle).
                AtArray* ptsArray = AiNodeGetArray(node, str::points);
                if (ptsArray) {
                    const size_t nPts = AiArrayGetNumElements(ptsArray);
                    if (nPts > 0 && shCoeffs.size() % nPts == 0) {
                        const size_t nPerPt = shCoeffs.size() / nPts;
                        if (nPerPt == 1 || nPerPt == 4 || nPerPt == 9 || nPerPt == 16) {
                            constexpr float C0 = 0.28209479177387814f;
                            for (size_t i = 0; i < nPts; ++i) {
                                GfVec3f& dc = shCoeffs[i * nPerPt];
                                dc = dc * C0 + GfVec3f(0.5f);
                            }
                        }
                    }
                }
                AiNodeSetArray(node, str::gs_sh,
                    AiArrayConvert(shCoeffs.size(), 1, AI_TYPE_RGB, shCoeffs.data()));
                gsShSet = true;
            }
        }
    }

    // --- Spherical harmonics fallback: primvars:displayColor ----------------
    // When Houdini's Bake GSplat SOP creates a ParticleField3DGaussianSplat prim,
    // it stores the degree-0 splat color in primvars:displayColor instead of
    // radiance coefficients. When no coefficients are present, use displayColor
    // as the degree-0 DC term. The values are already the final DC color
    // (raw_f_dc * C0 + 0.5), so they are passed through directly without normalization.
    if (!gsShSet) {
        UsdGeomPrimvarsAPI primvarsAPI(prim);
        UsdGeomPrimvar displayColorPv = primvarsAPI.GetPrimvar(TfToken("displayColor"));
        if (displayColorPv) {
            VtArray<GfVec3f> displayColor;
            if (displayColorPv.Get(&displayColor, frame) && !displayColor.empty())
                AiNodeSetArray(node, str::gs_sh,
                    AiArrayConvert(displayColor.size(), 1, AI_TYPE_RGB, displayColor.cdata()));
        }
    }

    // Use gaussian_splat_shader as the default shader.
    // We call _ReadGenericShape with readMaterial=false to prevent it from
    // overwriting our shader with GetDefaultShader() when no material is bound.
    // ReadMaterialBinding is called separately with assignDefault=false so that
    // an explicitly bound material still takes effect via a deferred connection.
    {
        AtUniverse* universe = AiNodeGetUniverse(node);
        AtNode* gsShader = AiNodeLookUpByName(universe, str::gaussian_splat_shader);
        if (gsShader == nullptr)
            gsShader = AiNode(universe, str::gaussian_splat_shader, str::gaussian_splat_shader);
        AiNodeSetPtr(node, str::shader, gsShader);
    }

    // USD color space of the splat colors, primvars:arnold:gs_input_color_space overrides it below
    ArnoldUsdSetGaussianSplatColorSpace(node, ArnoldUsdComputeGaussianSplatColorSpace(prim));

    _ReadGenericShape(prim, context, node, time, "primvars:arnold", nullptr, false);
    ReadMaterialBinding(prim, node, context, false);

    return node;
}
#endif

/**
 *   Convert the basic USD shapes (cube, sphere, cylinder, cone,...)
 *   to Arnold. There are 2 main differences so far :
 *      - capsules don't exist in arnold
 *      - cylinders are different (one is closed the other isn't)
 **/
AtNode* UsdArnoldReadCube::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    if (!HasConstantPrimvar(context, str::t_primvars_arnold_smoothing))
        AiNodeSetBool(node, str::smoothing, false);
    
    static const VtIntArray numVerts { 4, 4, 4, 4, 4, 4 };
    static const VtIntArray verts { 0, 1, 2, 3,
                                    4, 5, 6, 7,
                                    0, 6, 5, 1,
                                    4, 7, 3, 2,
                                    0, 3, 7, 6,
                                    4, 2, 1, 5 };
    VtVec3fArray points {   GfVec3f( 0.5f,  0.5f,  0.5f),
                            GfVec3f(-0.5f,  0.5f,  0.5f),
                            GfVec3f(-0.5f, -0.5f,  0.5f),
                            GfVec3f( 0.5f, -0.5f,  0.5f),
                            GfVec3f(-0.5f, -0.5f, -0.5f),
                            GfVec3f(-0.5f,  0.5f, -0.5f),
                            GfVec3f( 0.5f,  0.5f, -0.5f),
                            GfVec3f( 0.5f, -0.5f, -0.5f) };

    UsdGeomCube cube(prim);

    VtValue sizeValue;
    if (!cube.GetSizeAttr().Get(&sizeValue, frame))
        AiMsgWarning("Could not evaluate size attribute on prim %s",
            prim.GetPath().GetText());
    float size = VtValueGetFloat(sizeValue);

    GfMatrix4d scale(   size,  0.0,  0.0, 0.0,
                        0.0, size,  0.0, 0.0,
                        0.0,  0.0, size, 0.0,
                        0.0,  0.0,  0.0, 1.0);
    for (GfVec3f& pt : points)
        pt = MatTransform(scale, pt);

    _ReadPointsAndVertices(node, numVerts, verts, points);

    _ReadGenericShape(prim, context, node, time, "primvars:arnold");

    return node;
}

AtNode* UsdArnoldReadPlane::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    // Plane primitives were added in USD 22.08
#if PXR_VERSION >= 2208
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    UsdGeomPlane plane(prim);

    static const VtIntArray numVerts{4};
    static const VtIntArray verts{0,1,2,3};
    
    VtVec3fArray points(4);
    VtValue widthValue;
    if (!plane.GetWidthAttr().Get(&widthValue, frame))
        AiMsgWarning("Could not evaluate width attribute on prim %s",
            prim.GetPath().GetText());
    float width = VtValueGetFloat(widthValue);
    VtValue lengthValue;
    if (!plane.GetLengthAttr().Get(&lengthValue, frame))
        AiMsgWarning("Could not evaluate length attribute on prim %s",
            prim.GetPath().GetText());
    float length = VtValueGetFloat(lengthValue);
    
    VtValue axisValue;
    if (!plane.GetAxisAttr().Get(&axisValue, frame))
        AiMsgWarning("Could not evaluate axis attribute on prim %s",
            prim.GetPath().GetText());
    TfToken axis = UsdGeomTokens->z;
    if (axisValue.IsHolding<TfToken>()) 
        axis = axisValue.UncheckedGet<TfToken>();

    if (axis == UsdGeomTokens->x) {
        points = { GfVec3f( 0.0f,  0.5f * length, 0.5f * width ),
                   GfVec3f( 0.0f, -0.5f * length, 0.5f * width ),
                   GfVec3f( 0.0f, -0.5f * length,-0.5f * width ),
                   GfVec3f( 0.0f,  0.5f * length,-0.5f * width ) };
    } else if (axis == UsdGeomTokens->y) {
        points = { GfVec3f(-0.5f * width, 0.0f, 0.5f * length ),
                   GfVec3f( 0.5f * width, 0.0f, 0.5f * length ),
                   GfVec3f( 0.5f * width, 0.0f,-0.5f * length ),
                   GfVec3f(-0.5f * width, 0.0f,-0.5f * length ) };
    } else {
        points = { GfVec3f( 0.5f * width, 0.5f * length, 0.0f ),
                   GfVec3f(-0.5f * width, 0.5f * length, 0.0f ),
                   GfVec3f(-0.5f * width,-0.5f * length, 0.0f ),
                   GfVec3f( 0.5f * width,-0.5f * length, 0.0f ) };
    }

    _ReadPointsAndVertices(node, numVerts, verts, points);
    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    
    return node;
#else
    return nullptr;
#endif
}

AtNode* UsdArnoldReadSphere::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    
    static const VtIntArray numVerts{
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 
        4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 
        3, 3, 3, 3, 3, 3, 3, 3, 3, 3};

    static const VtIntArray verts{
        // Tris
        2, 1, 0,  3, 2, 0,  4, 3, 0,  5, 4, 0,  6, 5, 0, 
        7, 6, 0,  8, 7, 0,  9, 8, 0,  10, 9, 0, 1, 10, 0, 
        // Quads
        1, 2, 12, 11, 2, 3, 13, 12, 3, 4, 14, 13, 4, 5, 15, 14,
        5, 6, 16, 15, 6, 7, 17, 16, 7, 8, 18, 17, 8, 9, 19, 18, 
        9, 10, 20, 19, 10, 1, 11, 20, 11, 12, 22, 21, 12, 13, 23, 22,
        13, 14, 24, 23, 14, 15, 25, 24, 15, 16, 26, 25, 16, 17, 27, 26,
        17, 18, 28, 27, 18, 19, 29, 28, 19, 20, 30, 29, 20, 11, 21, 30,
        21, 22, 32, 31, 22, 23, 33, 32, 23, 24, 34, 33, 24, 25, 35, 34,
        25, 26, 36, 35, 26, 27, 37, 36, 27, 28, 38, 37, 28, 29, 39, 38,
        29, 30, 40, 39, 30, 21, 31, 40, 31, 32, 42, 41, 32, 33, 43, 42,
        33, 34, 44, 43, 34, 35, 45, 44, 35, 36, 46, 45, 36, 37, 47, 46,
        37, 38, 48, 47, 38, 39, 49, 48, 39, 40, 50, 49, 40, 31, 41, 50,
        41, 42, 52, 51, 42, 43, 53, 52, 43, 44, 54, 53, 44, 45, 55, 54,
        45, 46, 56, 55, 46, 47, 57, 56, 47, 48, 58, 57, 48, 49, 59, 58,
        49, 50, 60, 59, 50, 41, 51, 60, 51, 52, 62, 61, 52, 53, 63, 62,
        53, 54, 64, 63, 54, 55, 65, 64, 55, 56, 66, 65, 56, 57, 67, 66,
        57, 58, 68, 67, 58, 59, 69, 68, 59, 60, 70, 69, 60, 51, 61, 70,
        61, 62, 72, 71, 62, 63, 73, 72, 63, 64, 74, 73, 64, 65, 75, 74,
        65, 66, 76, 75, 66, 67, 77, 76, 67, 68, 78, 77, 68, 69, 79, 78,
        69, 70, 80, 79, 70, 61, 71, 80, 71, 72, 82, 81, 72, 73, 83, 82,
        73, 74, 84, 83, 74, 75, 85, 84, 75, 76, 86, 85, 76, 77, 87, 86,
        77, 78, 88, 87, 78, 79, 89, 88, 79, 80, 90, 89, 80, 71, 81, 90,
        // Tris
        81, 82, 91,  82, 83, 91,  83, 84, 91,   84, 85, 91,   85, 86, 91,
        86, 87, 91,  87, 88, 91,  88, 89, 91,   89, 90, 91,   90, 81, 91};

    VtVec3fArray points{
        GfVec3f(0, 0, -1),                            GfVec3f(0.30901697, 0, -0.95105654), 
        GfVec3f(0.24999999, 0.18163562, -0.95105654), GfVec3f(0.09549149, 0.29389262, -0.95105654), 
        GfVec3f(-0.09549154, 0.2938926, -0.95105654), GfVec3f(-0.25, 0.1816356, -0.95105654), 
        GfVec3f(-0.30901697, -2.7015123e-8, -0.95105654), GfVec3f(-0.24999991, -0.18163571, -0.95105654),
        GfVec3f(-0.09549153, -0.2938926, -0.95105654), GfVec3f(0.095491536, -0.2938926, -0.95105654), 
        GfVec3f(0.24999997, -0.18163563, -0.95105654), GfVec3f(0.5877853, 0, -0.809017), 
        GfVec3f(0.4755283, 0.34549153, -0.809017), GfVec3f(0.18163563, 0.55901706, -0.809017),
        GfVec3f(-0.18163574, 0.559017, -0.809017), GfVec3f(-0.47552833, 0.3454915, -0.809017),
        GfVec3f(-0.5877853, -5.1385822e-8, -0.809017), GfVec3f(-0.47552815, -0.3454917, -0.809017),
        GfVec3f(-0.18163571, -0.559017, -0.809017), GfVec3f(0.18163572, -0.559017, -0.809017),
        GfVec3f(0.47552827, -0.34549156, -0.809017), GfVec3f(0.809017, 0, -0.58778524),
        GfVec3f(0.65450853, 0.47552827, -0.58778524), GfVec3f(0.24999999, 0.7694209, -0.58778524),
        GfVec3f(-0.25000012, 0.76942086, -0.58778524), GfVec3f(-0.65450853, 0.4755282, -0.58778524),
        GfVec3f(-0.809017, -7.0726514e-8, -0.58778524), GfVec3f(-0.6545083, -0.4755285, -0.58778524),
        GfVec3f(-0.2500001, -0.76942086, -0.58778524), GfVec3f(0.25000012, -0.76942086, -0.58778524),
        GfVec3f(0.6545085, -0.4755283, -0.58778524), GfVec3f(0.95105654, 0, -0.30901697), 
        GfVec3f(0.7694209, 0.559017, -0.30901697), GfVec3f(0.29389262, 0.90450853, -0.30901697),
        GfVec3f(-0.29389277, 0.9045085, -0.30901697), GfVec3f(-0.769421, 0.55901694, -0.30901697),
        GfVec3f(-0.95105654, -8.3144e-8, -0.30901697), GfVec3f(-0.7694207, -0.5590173, -0.30901697),
        GfVec3f(-0.29389274, -0.9045085, -0.30901697), GfVec3f(0.29389274, -0.9045085, -0.30901697),
        GfVec3f(0.76942086, -0.55901706, -0.30901697), GfVec3f(1, 0, 0),
        GfVec3f(0.809017, 0.58778524, 0), GfVec3f(0.30901697, 0.95105654, 0), 
        GfVec3f(-0.30901715, 0.9510565, 0), GfVec3f(-0.80901706, 0.5877852, 0),
        GfVec3f(-1, -8.742278e-8, 0), GfVec3f(-0.80901676, -0.58778554, 0),
        GfVec3f(-0.3090171, -0.9510565, 0), GfVec3f(0.30901712, -0.9510565, 0),
        GfVec3f(0.80901694, -0.5877853, 0), GfVec3f(0.9510565, 0, 0.30901706),
        GfVec3f(0.76942086, 0.55901694, 0.30901706), GfVec3f(0.2938926, 0.9045085, 0.30901706),
        GfVec3f(-0.29389277, 0.9045084, 0.30901706), GfVec3f(-0.7694209, 0.5590169, 0.30901706),
        GfVec3f(-0.9510565, -8.3143995e-8, 0.30901706), GfVec3f(-0.7694206, -0.55901724, 0.30901706),
        GfVec3f(-0.2938927, -0.9045084, 0.30901706), GfVec3f(0.29389274, -0.9045084, 0.30901706),
        GfVec3f(0.7694208, -0.559017, 0.30901706), GfVec3f(0.809017, 0, 0.58778524), 
        GfVec3f(0.65450853, 0.47552827, 0.58778524), GfVec3f(0.24999999, 0.7694209, 0.58778524),
        GfVec3f(-0.25000012, 0.76942086, 0.58778524), GfVec3f(-0.65450853, 0.4755282, 0.58778524),
        GfVec3f(-0.809017, -7.0726514e-8, 0.58778524), GfVec3f(-0.6545083, -0.4755285, 0.58778524),
        GfVec3f(-0.2500001, -0.76942086, 0.58778524), GfVec3f(0.25000012, -0.76942086, 0.58778524),
        GfVec3f(0.6545085, -0.4755283, 0.58778524), GfVec3f(0.58778524, 0, 0.809017),
        GfVec3f(0.47552827, 0.3454915, 0.809017), GfVec3f(0.18163562, 0.559017, 0.809017),
        GfVec3f(-0.18163572, 0.55901694, 0.809017), GfVec3f(-0.4755283, 0.34549147, 0.809017),
        GfVec3f(-0.58778524, -5.138582e-8, 0.809017), GfVec3f(-0.47552812, -0.34549168, 0.809017),
        GfVec3f(-0.1816357, -0.55901694, 0.809017), GfVec3f(0.18163571, -0.55901694, 0.809017),
        GfVec3f(0.4755282, -0.34549153, 0.809017), GfVec3f(0.30901706, 0, 0.9510565),
        GfVec3f(0.25000006, 0.18163566, 0.9510565), GfVec3f(0.09549151, 0.2938927, 0.9510565),
        GfVec3f(-0.09549157, 0.29389268, 0.9510565), GfVec3f(-0.2500001, 0.18163565, 0.9510565),
        GfVec3f(-0.30901706, -2.701513e-8, 0.9510565), GfVec3f(-0.24999999, -0.18163577, 0.9510565),
        GfVec3f(-0.09549155, -0.29389268, 0.9510565), GfVec3f(0.095491566, -0.29389268, 0.9510565),
        GfVec3f(0.25000003, -0.1816357, 0.9510565), GfVec3f(0, 0, 1)};

    // Get implicit geom scale transform
    UsdGeomSphere sphere(prim);

    VtValue radiusValue;
    if (sphere.GetRadiusAttr().Get(&radiusValue, frame)) {
        double radius = VtValueGetFloat(radiusValue);
        if (std::abs(radius - 1.f) > AI_EPSILON) {
            GfMatrix4d scale(radius,  0.0,  0.0, 0.0,
                            0.0, radius,  0.0, 0.0,
                            0.0,  0.0, radius, 0.0,
                            0.0,  0.0,  0.0, 1.0);
            for (GfVec3f& pt : points)
                pt = MatTransform(scale, pt);
        }
    }

    _ReadPointsAndVertices(node, numVerts, verts, points);
    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    
    return node;
}

// Conversion code that is common to cylinder, cone and capsule
template <class T>
GfMatrix4d exportCylindricalTransform(const UsdPrim &prim, AtNode *node, float frame)
{
    T geom(prim);

    VtValue radiusValue;
    if (!geom.GetRadiusAttr().Get(&radiusValue, frame))
        AiMsgWarning("Could not evaluate radius attribute on prim %s",
            prim.GetPath().GetText());
    float radius = VtValueGetFloat(radiusValue);

    VtValue heightValue;
    if (!geom.GetHeightAttr().Get(&heightValue, frame))
        AiMsgWarning("Could not evaluate height attribute on prim %s",
            prim.GetPath().GetText());
    float height = VtValueGetFloat(heightValue);

    TfToken axis = UsdGeomTokens->z;
    if (!geom.GetAxisAttr().Get(&axis, frame))
        AiMsgWarning("Could not evaluate axis attribute on prim %s",
            prim.GetPath().GetText());

    const double diameter = 2.0 * radius;
    GfMatrix4d scale;
    if (axis == UsdGeomTokens->x) {
        scale.Set(     0.0, diameter,      0.0, 0.0,
                               0.0,      0.0, diameter, 0.0,
                            height,      0.0,      0.0, 0.0,
                               0.0,      0.0,      0.0, 1.0);
    }
    else if (axis == UsdGeomTokens->y) {
        scale.Set(     0.0,      0.0, diameter, 0.0,
                          diameter,      0.0,      0.0, 0.0,
                               0.0,   height,      0.0, 0.0,
                               0.0,      0.0,      0.0, 1.0);
    }
    else { // (axis == UsdGeomTokens->z)
        scale.Set(diameter,      0.0,      0.0, 0.0,
                               0.0, diameter,      0.0, 0.0,
                               0.0,      0.0,   height, 0.0,
                               0.0,      0.0,      0.0, 1.0);
    }

    return scale;
}

AtNode* UsdArnoldReadCylinder::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    
    static const VtIntArray numVerts{ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                                      4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
                                      3, 3, 3, 3, 3, 3, 3, 3, 3, 3 };
    static const VtIntArray verts{
        // Tris
         2,  1,  0,    3,  2,  0,    4,  3,  0,    5,  4,  0,    6,  5,  0,
         7,  6,  0,    8,  7,  0,    9,  8,  0,   10,  9,  0,    1, 10,  0,
        // Quads
        11, 12, 22, 21,   12, 13, 23, 22,   13, 14, 24, 23,   14, 15, 25, 24,
        15, 16, 26, 25,   16, 17, 27, 26,   17, 18, 28, 27,   18, 19, 29, 28,
        19, 20, 30, 29,   20, 11, 21, 30,
        // Tris
        31, 32, 41,   32, 33, 41,   33, 34, 41,   34, 35, 41,   35, 36, 41,
        36, 37, 41,   37, 38, 41,   38, 39, 41,   39, 40, 41,   40, 31, 41 };

    VtVec3fArray points{
        GfVec3f( 0.0000,  0.0000, -0.5000), GfVec3f( 0.5000,  0.0000, -0.5000),
        GfVec3f( 0.4045,  0.2939, -0.5000), GfVec3f( 0.1545,  0.4755, -0.5000),
        GfVec3f(-0.1545,  0.4755, -0.5000), GfVec3f(-0.4045,  0.2939, -0.5000),
        GfVec3f(-0.5000,  0.0000, -0.5000), GfVec3f(-0.4045, -0.2939, -0.5000),
        GfVec3f(-0.1545, -0.4755, -0.5000), GfVec3f( 0.1545, -0.4755, -0.5000),
        GfVec3f( 0.4045, -0.2939, -0.5000), GfVec3f( 0.5000,  0.0000, -0.5000),
        GfVec3f( 0.4045,  0.2939, -0.5000), GfVec3f( 0.1545,  0.4755, -0.5000),
        GfVec3f(-0.1545,  0.4755, -0.5000), GfVec3f(-0.4045,  0.2939, -0.5000),
        GfVec3f(-0.5000,  0.0000, -0.5000), GfVec3f(-0.4045, -0.2939, -0.5000),
        GfVec3f(-0.1545, -0.4755, -0.5000), GfVec3f( 0.1545, -0.4755, -0.5000),
        GfVec3f( 0.4045, -0.2939, -0.5000), GfVec3f( 0.5000,  0.0000,  0.5000),
        GfVec3f( 0.4045,  0.2939,  0.5000), GfVec3f( 0.1545,  0.4755,  0.5000),
        GfVec3f(-0.1545,  0.4755,  0.5000), GfVec3f(-0.4045,  0.2939,  0.5000),
        GfVec3f(-0.5000,  0.0000,  0.5000), GfVec3f(-0.4045, -0.2939,  0.5000),
        GfVec3f(-0.1545, -0.4755,  0.5000), GfVec3f( 0.1545, -0.4755,  0.5000),
        GfVec3f( 0.4045, -0.2939,  0.5000), GfVec3f( 0.5000,  0.0000,  0.5000),
        GfVec3f( 0.4045,  0.2939,  0.5000), GfVec3f( 0.1545,  0.4755,  0.5000),
        GfVec3f(-0.1545,  0.4755,  0.5000), GfVec3f(-0.4045,  0.2939,  0.5000),
        GfVec3f(-0.5000,  0.0000,  0.5000), GfVec3f(-0.4045, -0.2939,  0.5000),
        GfVec3f(-0.1545, -0.4755,  0.5000), GfVec3f( 0.1545, -0.4755,  0.5000),
        GfVec3f( 0.4045, -0.2939,  0.5000), GfVec3f( 0.0000,  0.0000,  0.5000)};

    // Get implicit geom scale transform
    GfMatrix4d scale = exportCylindricalTransform<UsdGeomCylinder>(prim, node, frame);
    for (GfVec3f& pt : points)
        pt = MatTransform(scale, pt);

    UsdGeomCylinder cylinder(prim);

    _ReadPointsAndVertices(node, numVerts, verts, points);
    
    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    
    return node;
}

AtNode* UsdArnoldReadCone::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    
    static const VtIntArray numVerts{ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
                                      4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };
    static const VtIntArray verts{
        // Tris
         2,  1,  0,    3,  2,  0,    4,  3,  0,    5,  4,  0,    6,  5,  0,
         7,  6,  0,    8,  7,  0,    9,  8,  0,   10,  9,  0,    1, 10,  0,
        // Quads
        11, 12, 22, 21,   12, 13, 23, 22,   13, 14, 24, 23,   14, 15, 25, 24,
        15, 16, 26, 25,   16, 17, 27, 26,   17, 18, 28, 27,   18, 19, 29, 28,
        19, 20, 30, 29,   20, 11, 21, 30 };

    VtVec3fArray points{
        GfVec3f( 0.0000,  0.0000, -0.5000), GfVec3f( 0.5000,  0.0000, -0.5000),
        GfVec3f( 0.4045,  0.2939, -0.5000), GfVec3f( 0.1545,  0.4755, -0.5000),
        GfVec3f(-0.1545,  0.4755, -0.5000), GfVec3f(-0.4045,  0.2939, -0.5000),
        GfVec3f(-0.5000,  0.0000, -0.5000), GfVec3f(-0.4045, -0.2939, -0.5000),
        GfVec3f(-0.1545, -0.4755, -0.5000), GfVec3f( 0.1545, -0.4755, -0.5000),
        GfVec3f( 0.4045, -0.2939, -0.5000), GfVec3f( 0.5000,  0.0000, -0.5000),
        GfVec3f( 0.4045,  0.2939, -0.5000), GfVec3f( 0.1545,  0.4755, -0.5000),
        GfVec3f(-0.1545,  0.4755, -0.5000), GfVec3f(-0.4045,  0.2939, -0.5000),
        GfVec3f(-0.5000,  0.0000, -0.5000), GfVec3f(-0.4045, -0.2939, -0.5000),
        GfVec3f(-0.1545, -0.4755, -0.5000), GfVec3f( 0.1545, -0.4755, -0.5000),
        GfVec3f( 0.4045, -0.2939, -0.5000), GfVec3f( 0.0000,  0.0000,  0.5000),
        GfVec3f( 0.0000,  0.0000,  0.5000), GfVec3f( 0.0000,  0.0000,  0.5000),
        GfVec3f( 0.0000,  0.0000,  0.5000), GfVec3f( 0.0000,  0.0000,  0.5000),
        GfVec3f( 0.0000,  0.0000,  0.5000), GfVec3f( 0.0000,  0.0000,  0.5000),
        GfVec3f( 0.0000,  0.0000,  0.5000), GfVec3f( 0.0000,  0.0000,  0.5000),
        GfVec3f( 0.0000,  0.0000,  0.5000) };

    // Get implicit geom scale transform
    GfMatrix4d scale = exportCylindricalTransform<UsdGeomCone>(prim, node, frame);
    for (GfVec3f& pt : points)
        pt = MatTransform(scale, pt);

    UsdGeomCone cone(prim);
    
    _ReadPointsAndVertices(node, numVerts, verts, points);
    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    
    return node;
}

// Note that we don't have capsule shapes in Arnold. Do we want to make a
// special case, and combine cylinders with spheres, or is it enough for now ?
AtNode* UsdArnoldReadCapsule::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());
    
    // slices are segments around the mesh
    static constexpr int _capsuleSlices = 10;
    // stacks are segments along the spine axis
    static constexpr int _capsuleStacks = 1;
    // capsules have additional stacks along the spine for each capping hemisphere
    static constexpr int _capsuleCapStacks = 4;

    const int numCounts =
        _capsuleSlices * (_capsuleStacks + 2 * _capsuleCapStacks);
    const int numIndices =
        4 * _capsuleSlices * _capsuleStacks             // cylinder quads
        + 4 * 2 * _capsuleSlices * (_capsuleCapStacks-1)  // hemisphere quads
        + 3 * 2 * _capsuleSlices;                         // end cap tris

        VtIntArray numVerts(numCounts);
        int * counts = numVerts.data();

        VtIntArray verts(numIndices);
        int * indices = verts.data();

        // populate face counts and face indices
        int face = 0, index = 0, ptr = 0;

        // base hemisphere end cap triangles
        int base = ptr++;
        for (int i=0; i<_capsuleSlices; ++i) {
            counts[face++] = 3;
            indices[index++] = ptr + (i+1)%_capsuleSlices;
            indices[index++] = ptr + i;
            indices[index++] = base;
        }

        // middle and hemisphere quads
        for (int i=0; i<_capsuleStacks+2*(_capsuleCapStacks-1); ++i) {
            for (int j=0; j<_capsuleSlices; ++j) {
                float x0 = 0;
                float x1 = x0 + _capsuleSlices;
                float y0 = j;
                float y1 = (j + 1) % _capsuleSlices;
                counts[face++] = 4;
                indices[index++] = ptr + x0 + y0;
                indices[index++] = ptr + x0 + y1;
                indices[index++] = ptr + x1 + y1;
                indices[index++] = ptr + x1 + y0;
            }
            ptr += _capsuleSlices;
        }

        // top hemisphere end cap triangles
        int top = ptr + _capsuleSlices;
        for (int i=0; i<_capsuleSlices; ++i) {
            counts[face++] = 3;
            indices[index++] = ptr + i;
            indices[index++] = ptr + (i+1)%_capsuleSlices;
            indices[index++] = top;
        }

    UsdGeomCapsule capsule(prim);

    // Get implicit geom scale transform
    VtValue heightValue;
    if (!capsule.GetHeightAttr().Get(&heightValue, frame))
        AiMsgWarning("Could not evaluate height attribute on prim %s",
            prim.GetPath().GetText());
    float height = VtValueGetFloat(heightValue);

    VtValue radiusValue;
    if (!capsule.GetRadiusAttr().Get(&radiusValue, frame))
        AiMsgWarning("Could not evaluate radius attribute on prim %s",
            prim.GetPath().GetText());
    float radius = VtValueGetFloat(radiusValue);

    TfToken axis = UsdGeomTokens->z;
    if (!capsule.GetAxisAttr().Get(&axis, frame))
        AiMsgWarning("Could not evaluate axis attribute on prim %s",
            prim.GetPath().GetText());

    // choose basis vectors aligned with the spine axis
    GfVec3f u, v, spine;
    if (axis == UsdGeomTokens->x) {
        u = GfVec3f::YAxis();
        v = GfVec3f::ZAxis();
        spine = GfVec3f::XAxis();
    } else if (axis == UsdGeomTokens->y) {
        u = GfVec3f::ZAxis();
        v = GfVec3f::XAxis();
        spine = GfVec3f::YAxis();
    } else { // (axis == UsdGeomTokens->z)
        u = GfVec3f::XAxis();
        v = GfVec3f::YAxis();
        spine = GfVec3f::ZAxis();
    }

    // compute a ring of points with unit radius in the uv plane
    std::vector<GfVec3f> ring(_capsuleSlices);
    for (int i=0; i<_capsuleSlices; ++i) {
        float a = float(2 * M_PI * i) / _capsuleSlices;
        ring[i] = u * cosf(a) + v * sinf(a);
    }

    const int numPoints =
        _capsuleSlices * (_capsuleStacks + 1)       // cylinder
      + 2 * _capsuleSlices * (_capsuleCapStacks-1)  // hemispheres
      + 2;                                          // end points

    // populate points
    VtVec3fArray points(numPoints);
    GfVec3f * p = points.data();

    // base hemisphere
    *p++ = spine * (-height/2-radius);
    for (int i=0; i<_capsuleCapStacks-1; ++i) {
        float a = float(M_PI / 2) * (1.0f - float(i+1) / _capsuleCapStacks);
        float r = radius * cosf(a);
        float w = radius * sinf(a);

        for (int j=0; j<_capsuleSlices; ++j) {
            *p++ = r * ring[j] + spine * (-height/2-w);
        }
    }

    // middle
    for (int i=0; i<=_capsuleStacks; ++i) {
        float t = float(i) / _capsuleStacks;
        float w = height * (t - 0.5f);

        for (int j=0; j<_capsuleSlices; ++j) {
            *p++ = radius * ring[j] + spine * w;
        }
    }

    // top hemisphere
    for (int i=0; i<_capsuleCapStacks-1; ++i) {
        float a = float(M_PI / 2) * (float(i+1) / _capsuleCapStacks);
        float r = radius * cosf(a);
        float w = radius * sinf(a);

        for (int j=0; j<_capsuleSlices; ++j) {
            *p++ = r *  ring[j] + spine * (height/2+w);
        }
    }
    *p++ = spine * (height/2.0f+radius);

    _ReadPointsAndVertices(node, numVerts, verts, points);
    _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    return node;
}

void ApplyInputMatrix(AtNode *node, const AtParamValueMap* params)
{
    if (params == nullptr)
        return;
    AtArray* parentMatrices = nullptr;
    if (!AiParamValueMapGetArray(params, str::matrix, &parentMatrices))
        return;
    if (parentMatrices == nullptr || AiArrayGetNumElements(parentMatrices) == 0)
        return;

    AtArray *matrix = AiNodeGetArray(node, str::matrix);
    AtMatrix m;
    if (matrix != nullptr && AiArrayGetNumElements(matrix) > 0)
        m = AiM4Mult(AiArrayGetMtx(parentMatrices, 0), AiArrayGetMtx(matrix, 0));
    else
        m = AiArrayGetMtx(parentMatrices, 0);

    AiArraySetMtx(matrix, 0, m);
}

AtNode* UsdArnoldReadBounds::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    if (!context.GetPrimVisibility(prim, frame))
        return nullptr;

    AtNode *node = context.CreateArnoldNode("box", prim.GetPath().GetText());
    if (!prim.IsA<UsdGeomBoundable>())
        return node;

    ReadMatrix(prim, node, time, context);
    ApplyInputMatrix(node, _params);

    UsdGeomBoundable boundable(prim);
    VtVec3fArray extent;

    UsdGeomBoundable::ComputeExtentFromPlugins(boundable, UsdTimeCode(frame), &extent);

    AiNodeSetVec(node, str::_min, extent[0][0], extent[0][1], extent[0][2]);
    AiNodeSetVec(node, str::_max, extent[1][0], extent[1][1], extent[1][2]);
    
    // Check the primitive visibility, set the AtNode visibility to 0 if it's meant to be hidden
    if (!context.GetPrimVisibility(prim, frame))
        AiNodeSetByte(node, str::visibility, 0);
    return node;
}

AtNode* UsdArnoldReadGenericPolygons::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;
    // For some attributes, we should never try to read them with motion blur,
    // we use another timeSettings for them
    TimeSettings staticTime(time);
    staticTime.motionBlur = false;

    if (!context.GetPrimVisibility(prim, frame))
        return nullptr;

    AtNode *node = context.CreateArnoldNode("polymesh", prim.GetPath().GetText());

    if (!prim.IsA<UsdGeomMesh>())
        return node;

    ReadMatrix(prim, node, time, context);
    ApplyInputMatrix(node, _params);

    UsdGeomMesh mesh(prim);
    MeshOrientation meshOrientation;
    // Get orientation. If Left-handed, we will need to invert the vertex
    // indices
    {
        TfToken orientationToken;
        if (mesh.GetOrientationAttr().Get(&orientationToken, frame)) {
            if (orientationToken == UsdGeomTokens->leftHanded) {
                meshOrientation.reverse = true;
                mesh.GetFaceVertexCountsAttr().Get(&meshOrientation.nsidesArray, frame);
            }
        }
    }
    ReadAttribute(mesh.GetFaceVertexCountsAttr(), node, "nsides", staticTime,
            context, AI_TYPE_ARRAY, AI_TYPE_BYTE);   

    if (!meshOrientation.reverse) {
        // Basic right-handed orientation, no need to do anything special here
        ReadAttribute(mesh.GetFaceVertexIndicesAttr(), node, "vidxs", staticTime,
            context, AI_TYPE_ARRAY, AI_TYPE_UINT);
    } else {
        // We can't call ReadArray here because the orientation requires to
        // reverse face attributes. So we're duplicating the function here.
        VtIntArray array;
        mesh.GetFaceVertexIndicesAttr().Get(&array, frame);
        size_t size = array.size();
        if (size > 0) {
            meshOrientation.OrientFaceIndexAttribute(array);

            // Need to convert the data from int to unsigned int
            std::vector<unsigned int> arnold_vec(array.begin(), array.end());
            AiNodeSetArray(node, str::vidxs, AiArrayConvert(size, 1, AI_TYPE_UINT, arnold_vec.data()));
        } else
            AiNodeResetParameter(node, str::vidxs);
    }
    ReadAttribute(mesh.GetPointsAttr(), node, "vlist", time,
            context, AI_TYPE_ARRAY, AI_TYPE_VECTOR);
    
    // Check the primitive visibility, set the AtNode visibility to 0 if it's meant to be hidden
    if (!context.GetPrimVisibility(prim, frame))
        AiNodeSetByte(node, str::visibility, 0);

    return node;
}

AtNode* UsdArnoldReadGenericPoints::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    AtNode *node = context.CreateArnoldNode("points", prim.GetPath().GetText());

    if (!prim.IsA<UsdGeomPointBased>())
        return node;

    ReadMatrix(prim, node, time, context);
    ApplyInputMatrix(node, _params);

    UsdGeomPointBased points(prim);
    ReadAttribute(points.GetPointsAttr(), node, "points", time,
            context, AI_TYPE_ARRAY, AI_TYPE_VECTOR);
        
    // Check the primitive visibility, set the AtNode visibility to 0 if it's meant to be hidden
    if (!context.GetPrimVisibility(prim, frame))
        AiNodeSetByte(node, str::visibility, 0);
    return node;
}

class InstancerPrimvarsRemapper : public PrimvarsRemapper
{
public:
    InstancerPrimvarsRemapper() {}
    virtual ~InstancerPrimvarsRemapper() {}
    void RemapPrimvar(TfToken &name, std::string &interpolation) override;
    
private:
};

template <class T>
static bool CopyArrayElement(VtValue &value, unsigned int index)
{
    if (!value.IsHolding<VtArray<T>>())
        return false;

    const VtArray<T> &array = value.UncheckedGet<VtArray<T>>();
    if (index < array.size()) {
        value = array[index];
    }
    return true;
}
template <typename T0, typename T1, typename... T>
inline bool CopyArrayElement(VtValue &value, unsigned int index)
{
    return CopyArrayElement<T0>(value, index) || CopyArrayElement<T1, T...>(value, index);
}

void InstancerPrimvarsRemapper::RemapPrimvar(TfToken &name, std::string &interpolation)
{
    std::string instancerName = "instance_";
    instancerName += name.GetText();
    name = TfToken(instancerName.c_str());
    interpolation = "constant ARRAY";
}

/**
 *    Convert the Point Instancer node to Arnold. Since there is no such node in Arnold (yet),
 *    we need to convert it as ginstances, one for each instance.
 *    There are however certain use case that are more complex :
 *        - a point instancer instantiating another point instancer (how to handle the recursion ?)
 *        - one of the "proto nodes" to be instantiated is a Xform in the middle of the hierarchy, and thus doesn't
 match an existing arnold node (here we'd need to create one ginstance per leaf node below this xform)
 *
 *     A simple way to address these issues, is to check if each "proto node" exists in the Arnold scene
 *     or not. If it doesn't, then we create a usd procedural with object_path pointing at this path. This way,
 *     each instance of this usd procedural will properly instantiate the whole contents of this path.
 **/

AtNode* UsdArnoldReadPointInstancer::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    UsdArnoldReader *reader = context.GetReader();
    if (reader == nullptr)
        return nullptr;

    const TimeSettings &time = context.GetTimeSettings();
    float frame = time.frame;

    TimeSettings staticTime(time);
    staticTime.motionBlur = false;

    UsdGeomPointInstancer pointInstancer(prim);

    // this will be used later to contruct the name of the instances
    std::string primName = prim.GetPath().GetText();

    // get all proto paths (i.e. input nodes to be instantiated)
    SdfPathVector protoPaths;
    pointInstancer.GetPrototypesRel().GetTargets(&protoPaths);

    // get the visibility of each prototype, so that we can apply its visibility to all of its instances
    std::vector<unsigned char> protoVisibility(protoPaths.size(), AI_RAY_ALL);

    // get proto type index for all instances
    VtIntArray protoIndices;
    pointInstancer.GetProtoIndicesAttr().Get(&protoIndices, frame);

    // the size of the protoIndices array gives us the amount of instances
    size_t numInstances = protoIndices.size();

    if (numInstances == 0 || protoPaths.empty())
        return nullptr;

    AtNode *node = context.CreateArnoldNode("instancer", prim.GetPath().GetText());

    ReadMatrix(prim, node, time, context);    
    // initialize the nodes array to the proper size    
    std::vector<AtNode *> nodesVec(protoPaths.size(), nullptr);
    std::vector<std::string> nodesRefs(protoPaths.size());

    // We want to keep track of how which prototypes rely on a child usd procedural,
    // as they need to treat instance matrices differently
    std::vector<bool> nodesChildProcs(protoPaths.size(), false);    
    int numChildProc = 0;    
    std::vector<float> protoLightIntensities;

    for (size_t i = 0; i < protoPaths.size(); ++i) {
        const SdfPath &protoPath = protoPaths.at(i);
        // get the proto primitive, and ensure it's properly exported to arnold,
        // since we don't control the order in which nodes are read.
        UsdPrim protoPrim = reader->GetStage()->GetPrimAtPath(protoPath);

        if (!protoPrim)
            continue;
        
        // If some of the prototypes are lights we'll need to set a user data
        // instance_intensity, as we do for meshes visibility. 
        // There are currently different ways of having light primitives in USD.
        // Typed schemas can derive from UsdLuxBoundableLightBase or UsdLuxNonboundableLightBase.
        // But the LightAPI schema can also be applied to any primitive
        if (
#if PXR_VERSION >= 2111
            protoPrim.IsA<UsdLuxBoundableLightBase>() || 
            protoPrim.IsA<UsdLuxNonboundableLightBase>() 
#if PXR_VERSION >= 2302
            || protoPrim.HasAPI(_tokens->LightAPI)
#endif
#else
            protoPrim.IsA<UsdLuxLight>()      
#endif
            ) {
            
            // This prototype is a light, let's initialize our 
            // vector to a default intensity of 1
            if (protoLightIntensities.empty())
                protoLightIntensities.assign(protoPaths.size(), 1.f);

            // Get the intensity value from the light primitive
            UsdAttribute intensityAttr = protoPrim.GetAttribute(str::t_inputs_intensity);
            VtValue intensityValue;
            if (intensityAttr && intensityAttr.Get(&intensityValue, frame)) {
                protoLightIntensities[i] = VtValueGetFloat(intensityValue);
            }
        }

        std::string objType = (protoPrim) ? protoPrim.GetTypeName().GetText() : "";

        if (protoPrim)
        {
            // Compute the USD visibility of this prototype. If it's hidden, we want all its instances
            // to be hidden too #458
            if (!IsPrimVisible(protoPrim, reader, frame)) {
                protoVisibility[i] = 0;
            }
        }

        // I need to create a new proto node in case this primitive isn't directly translated as an Arnold AtNode.
        // As of now, this only happens for Xform or non-typed prims, so I'm checking for these types,
        // and also I'm verifying if the registry is able to read nodes of this type.
        // In the future we might want to make this more robust, we could eventually add a function in
        // the primReader telling us if this primitive will generate an arnold node with the same name or not.
        bool createProto = (objType == "Xform" || objType.empty() ||
             (reader->GetRegistry()->GetPrimReader(objType) == nullptr));

        if (createProto) {
            // There's no AtNode for this proto, we need to create a usd procedural that loads
            // the same usd file but points only at this object path

            nodesVec[i] = reader->CreateNestedProc(protoPath.GetText(), context);

            // we keep track that this prototype relies on a child usd procedural
            nodesChildProcs[i] = true;
            numChildProc++;
        } else {
            nodesRefs[i] = protoPath.GetText();
        }
    }
    AiNodeSetArray(node, str::nodes, AiArrayConvert(nodesVec.size(), 1, AI_TYPE_NODE, &nodesVec[0]));
    for (unsigned i = 0; i < nodesRefs.size(); ++i) {
        if (nodesRefs[i].empty())
            continue;
        std::string nodesAttrElem = TfStringPrintf("nodes[%d]", i);
        context.AddConnection(
            node, nodesAttrElem, nodesRefs[i], ArnoldAPIAdapter::CONNECTION_PTR);
    }
    
    std::vector<UsdTimeCode> times;
    if (time.motionBlur) {
        int numKeys = ComputeTransformNumKeys(prim, time);
        if (numKeys > 1) {
            for (int i = 0; i < numKeys; ++i) {
                times.push_back(time.frame + time.motionStart + i * (time.motionEnd - time.motionStart) / (numKeys-1));
            }
        }
    }
    if (times.empty()) {
        times.push_back(frame);
    }
    std::vector<bool> pruneMaskValues = pointInstancer.ComputeMaskAtTime(frame);
    if (!pruneMaskValues.empty() && pruneMaskValues.size() != numInstances) {
        // If the amount of prune mask elements doesn't match the amount of instances,
        // then something is wrong. We dump an error and clear the mask vector.
        AiMsgError("[usd] Point instancer %s : Mismatch in length of indices and mask", primName.c_str());
        pruneMaskValues.clear();
    }
    
    // First, get the velocities and accelerations at the current frame.
    // If set, they will be used to compute the motion blur
    VtVec3fArray velocities;
    pointInstancer.GetVelocitiesAttr().Get(&velocities, frame);
    VtVec3fArray angularVelocities;
    pointInstancer.GetAngularVelocitiesAttr().Get(&angularVelocities, frame);
    VtVec3fArray accelerations;
    pointInstancer.GetAccelerationsAttr().Get(&accelerations, frame);
    
    bool hasVelocities = (velocities.size() > 0 || 
                          accelerations.size() > 0 || 
                          angularVelocities.size() > 0);
    // Usually we'd get all the instance matrices, taking into account the prototype's transform (IncludeProtoXform),
    // and the arnold instances will be created with inherit_xform = false. But when the prototype is a child usd proc
    // then this doesn't work as inherit_xform will ignore the matrix of the child usd proc itself. The transform of the
    // root primitive will still be applied, so we will get double transformations #956

    // So, if all prototypes are child procs, we just need to call ComputeInstanceTransformsAtTimes 
    // with the ExcludeProtoXform flag 
    std::vector<VtArray<GfMatrix4d> > xformsArray;
    size_t numKeys = times.size();
    xformsArray.resize(numKeys);
    VtVec3fArray positions, scales;
    VtQuathArray orientations;
    UsdAttribute positionsAttr = pointInstancer.GetPositionsAttr();
    UsdAttribute orientationsAttr = pointInstancer.GetOrientationsAttr();
    UsdAttribute scalesAttr = pointInstancer.GetScalesAttr();

    UsdStageWeakPtr stagePtr = static_cast<UsdStageWeakPtr>(
        const_cast<UsdStageRefPtr&>(reader->GetStage()));
    // However, if some prototypes are child procs AND other prototypes are simple geometries, then we need 
    // to get both instance matrices with / without the prototype xform and use the appropriate one.
    // Note that this can seem overkill, but the assumption is that in practice this use case shouldn't be 
    // the most frequent one
    std::vector<VtArray<GfMatrix4d> > excludedXformsArray;
    bool mixedProtos = numChildProc > 0 && numChildProc < (int) protoPaths.size();
    if (mixedProtos)
        excludedXformsArray.resize(numKeys);

    for (size_t i = 0; i < numKeys; ++i) {
        // Sample positions/orientations/scales at the first key,
        // and eventually the following ones too if the value is time-varying.
        // Note that if we have velocities/accelerations, we want to sample the positions at
        // the current frame, so that we can extrapolate them for each key
        if (i == 0 || (hasVelocities == false && positionsAttr.ValueMightBeTimeVarying())) 
            positionsAttr.Get(&positions, hasVelocities ? frame : times[i]);
        if (i == 0 || orientationsAttr.ValueMightBeTimeVarying())
            orientationsAttr.Get(&orientations, hasVelocities ? frame : times[i]);
        if (i == 0 || scalesAttr.ValueMightBeTimeVarying())
            scalesAttr.Get(&scales, hasVelocities ? frame : times[i]);

        if (positions.empty())
            continue;
        // We're calling this PointInstancer API for each time key,
        // with the proper samples that are needed for each attribute.
        // We used to call ComputeInstanceTransformsAtTimes just once
        // with a list of times, but this function has too many restrictions about
        // velocities samples, which prevents from having motion blur in 
        // several scenes (see #1868). 
        pointInstancer.ComputeInstanceTransformsAtTime(
                &xformsArray[i], 
                stagePtr,
                times[i], // time being evaluated
                protoIndices,
                positions,
                velocities,
                frame, // reference time used for the velocities
                accelerations,
                scales,
                orientations,
                angularVelocities,
                frame,
                // This SdfPathVector is used to eventually include the proto xform.
                // An empty vector will ignore this prototype transform, which is 
                // what we want if all protos are child procs
                (numChildProc == (int) protoPaths.size()) ? 
                    SdfPathVector() : protoPaths, 
                std::vector<bool>(), // mask
                1); // velocity scale
        
        if (mixedProtos) {
            // If needed we also compute the transforms and ignore protos xforms.
            pointInstancer.ComputeInstanceTransformsAtTime(
                &excludedXformsArray[i], 
                stagePtr,
                times[i], // time being evaluated
                protoIndices,
                positions,
                velocities,
                frame, // reference time used for the velocities
                accelerations,
                scales,
                orientations,
                angularVelocities,
                frame, 
                SdfPathVector(), // empty vector, so that we ignore proto xforms
                std::vector<bool>(), // mask
                1); // velocity scale
        }
    }
    
    std::vector<unsigned char> instanceVisibilities(numInstances, AI_RAY_ALL);
    std::vector<unsigned int> instanceIdxs(numInstances, 0);

    std::vector<float> instanceIntensities;
    if (!protoLightIntensities.empty())
        instanceIntensities.assign(numInstances, 0.f);

    // Create a big matrix array with all the instance matrices for the first key, 
    // then all matrices for the second key, etc..
    std::vector<AtMatrix> instance_matrices(numKeys * numInstances);
    for (size_t i = 0; i < numInstances; ++i) {
        // This instance has to be pruned, let's skip it
        if ((!pruneMaskValues.empty() && pruneMaskValues[i] == false) || 
            (protoIndices[i] >= (int) protoVisibility.size()))
            instanceVisibilities[i] = 0;
        else {
            instanceVisibilities[i] = protoVisibility[protoIndices[i]];
            if (!protoLightIntensities.empty())
                instanceIntensities[i] = protoLightIntensities[protoIndices[i]];
        }

        // loop over all the motion steps and append the matrices as a big list of floats
        for (size_t t = 0; t < numKeys; ++t) {

            // use the proper matrix, that was computed either with/without the proto's xform.
            // It depends on whether the prototype is a child usd proc or a simple geometry
            std::vector<VtArray<GfMatrix4d> > &inputXform = (mixedProtos && nodesChildProcs[protoIndices[i]]) ? excludedXformsArray : xformsArray;
            
            if (t < inputXform.size() && i < inputXform[t].size()) {
                const GfMatrix4d& inputMtx = inputXform[t][i];
                
                AtMatrix &outMtx = instance_matrices[i + t * numInstances];
                ConvertValue(outMtx, inputMtx);
            }
            
        }
        instanceIdxs[i] = protoIndices[i];
    }
    AiNodeSetArray(node, str::instance_matrix, AiArrayConvert(numInstances, numKeys, AI_TYPE_MATRIX, &instance_matrices[0]));
    AiNodeSetArray(node, str::instance_visibility, AiArrayConvert(numInstances, 1, AI_TYPE_BYTE, &instanceVisibilities[0]));
    AiNodeSetArray(node, str::node_idxs, AiArrayConvert(numInstances, 1, AI_TYPE_UINT, &instanceIdxs[0]));

    // If some of the prototypes are lights, we need to set the instance_intensity user data
    // because the source prototype has its intensity set to 0
    if (!instanceIntensities.empty()) {
        AiNodeDeclare(node, str::instance_intensity, "constant ARRAY FLOAT");
        AiNodeSetArray(node, str::instance_intensity, AiArrayConvert(numInstances, 1, AI_TYPE_FLOAT, &instanceIntensities[0]));
    }

    InstancerPrimvarsRemapper primvarsRemapper;
    // For instancer primvars, we want to remove motion blur as it's causing errors #1298
    ReadPrimvars(prim, node, staticTime, context, &primvarsRemapper);
    ReadMaterialBinding(prim, node, context, false); // don't assign the default shader

    ReadArnoldParameters(prim, context, node, time, "primvars:arnold");
    // Check the prim visibility, set the AtNode visibility to 0 if it's hidden
    if (!context.GetPrimVisibility(prim, time.frame))
        AiNodeSetByte(node, str::visibility, 0);

    AiNodeSetFlt(node, str::motion_start, time.motionStart);
    AiNodeSetFlt(node, str::motion_end, time.motionEnd);
    return node;
}

AtNode* UsdArnoldReadVolume::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    UsdArnoldReader *reader = context.GetReader();
    if (reader == nullptr)
        return nullptr;

    UsdVolVolume volume(prim);
    const TimeSettings &time = context.GetTimeSettings();
    UsdVolVolume::FieldMap fields = volume.GetFieldPaths();
    std::string filename;
    std::vector<std::string> grids;
    std::vector<std::string> pointsGrids;

#if ARNOLD_VERSION_NUM >= 70504
    // Since Arnold 7.5.4.0, AiVolumeFileGetChannelTypes lets us know if a given vdb grid stores
    // OpenVDB points rather than a regular volume/SDF grid. Arnold volume nodes can't render
    // points grids, so those are routed to a dedicated points node instead (#2740). The query
    // reopens and reparses the whole file, so its result is cached per filename.
    std::unordered_map<std::string, std::unordered_map<std::string, int>> channelTypesCache;
    auto getChannelType = [&channelTypesCache](const std::string &file, const std::string &grid) -> int {
        auto cacheIt = channelTypesCache.find(file);
        if (cacheIt == channelTypesCache.end()) {
            std::unordered_map<std::string, int> types;
            AtArray *channels = AiVolumeFileGetChannels(file.c_str());
            AtArray *channelTypes = AiVolumeFileGetChannelTypes(file.c_str());
            if (channels != nullptr && channelTypes != nullptr) {
                const unsigned numChannels = AiArrayGetNumElements(channels);
                for (unsigned i = 0; i < numChannels; ++i) {
                    types[AiArrayGetStr(channels, i).c_str()] = AiArrayGetInt(channelTypes, i);
                }
            }
            cacheIt = channelTypesCache.emplace(file, std::move(types)).first;
        }
        auto typeIt = cacheIt->second.find(grid);
        return typeIt == cacheIt->second.end() ? AI_VOLUME_CHANNEL_TYPE_UNKNOWN : typeIt->second;
    };
#endif

    // Loop over all the fields in this volume node.
    // Note that arnold doesn't support grids from multiple vdb files, as opposed to USD volumes.
    // So we can only use the first .vdb that is found, and we'll dump a warning if needed.
    for (UsdVolVolume::FieldMap::iterator it = fields.begin(); it != fields.end(); ++it) {
        UsdPrim fieldPrim = reader->GetStage()->GetPrimAtPath(it->second);
        if (!fieldPrim || !fieldPrim.IsA<UsdVolOpenVDBAsset>()) {
            AiMsgWarning("[usd] Volume field primitive is invalid %s", it->second.GetText());
            continue;
        }
        UsdVolOpenVDBAsset vdbAsset(fieldPrim);

        VtValue vdbFilePathValue;

        const UsdAttribute& filePathAttr(vdbAsset.GetFilePathAttr());
        if (filePathAttr.Get(&vdbFilePathValue, time.frame)) {
            std::string fieldFilename = VtValueGetString(vdbFilePathValue);
            if (filename.empty())
                filename = fieldFilename;
            else if (fieldFilename != filename) {
                AiMsgWarning("[usd] %s: arnold volume nodes only support a single .vdb file. ", prim.GetPath().GetText());
            }
            TfToken vdbGrid;
            if (vdbAsset.GetFieldNameAttr().Get(&vdbGrid, time.frame)) {
                std::string gridName = vdbGrid.GetString();
#if ARNOLD_VERSION_NUM >= 70504
                if (getChannelType(fieldFilename, gridName) == AI_VOLUME_CHANNEL_TYPE_POINTS) {
                    pointsGrids.push_back(gridName);
                    continue;
                }
#endif
                int fieldIndex = 0;
                if (vdbAsset.GetFieldIndexAttr().Get(&fieldIndex, time.frame)) {
                    gridName += std::string("[") + std::to_string(fieldIndex) + std::string("]");
                }
                grids.push_back(gridName);
            }
        }
    }

    AtNode *node = nullptr;
    // Only skip creating the arnold volume node when every field turned out to be a points grid.
    // If nothing was found at all, we still create an (empty) volume node, matching prior behavior.
    if (!grids.empty() || pointsGrids.empty()) {
        node = context.CreateArnoldNode("volume", prim.GetPath().GetText());
        // Now set the first vdb filename that was found
        AiNodeSetStr(node, str::filename, AtString(filename.c_str()));

        // Set all the grids that are needed
        AtArray *gridsArray = AiArrayAllocate(grids.size(), 1, AI_TYPE_STRING);
        for (size_t i = 0; i < grids.size(); ++i) {
            AiArraySetStr(gridsArray, i, AtString(grids[i].c_str()));
        }
        AiNodeSetArray(node, str::grids, gridsArray);

        _ReadGenericShape(prim, context, node, time, "primvars:arnold");
    }

#if ARNOLD_VERSION_NUM >= 70504
    // Arnold's points node can only source a single grid per node (file_grid), so each points
    // grid found on this volume prim gets its own points node.
    for (size_t i = 0; i < pointsGrids.size(); ++i) {
        std::string pointsName = prim.GetPath().GetText();
        if (node != nullptr || pointsGrids.size() > 1) {
            pointsName += "/points_";
            pointsName += pointsGrids[i];
        }
        AtNode *pointsNode = context.CreateArnoldNode("points", pointsName.c_str());
        AiNodeSetStr(pointsNode, str::file_name, AtString(filename.c_str()));
        AiNodeSetStr(pointsNode, str::file_grid, AtString(pointsGrids[i].c_str()));
        // Points don't support the same feature set as volumes (e.g. no volume shading, no
        // interior/exterior shaders), so we fall back to the generic shape reading path used
        // by regular geometry: standard material binding, primvars and arnold parameters.
        _ReadGenericShape(prim, context, pointsNode, time, "primvars:arnold");
        if (node == nullptr)
            node = pointsNode;
    }
#endif

    return node;
}

AtNode* UsdArnoldReadProceduralCustom::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    // This schema is meant for custom procedurals. Its attribute "node_entry" will
    // indicate what is the node entry name for this node.
    UsdAttribute attr = prim.GetAttribute(str::t_arnold_node_entry);

    // We can also support primvars:arnold:node_entry
    if (!attr || !attr.HasAuthoredValue())
        attr = prim.GetAttribute(_tokens->PrimvarsArnoldNodeEntry);

    // for backward compatibility, check the attribute without namespace
    if (!attr || !attr.HasAuthoredValue())
        attr = prim.GetAttribute(str::t_node_entry);
    
    const TimeSettings &time = context.GetTimeSettings();
    VtValue value;
    // If the attribute "node_entry" isn't defined, we don't know what type of node
    // to create, so there is nothing we can do
    if (!attr || !attr.Get(&value, time.frame)) {
        return nullptr;
    }
    std::string nodeType = VtValueGetString(value);
    AtNode *node = context.CreateArnoldNode(nodeType.c_str(), prim.GetPath().GetText());
    ReadMaterialBinding(prim, node, context, false); // don't assign the default shader

    _ReadGenericShape(prim, context, node, time, "arnold", nullptr, false);
    // Attributes could also be authored as "primvars:arnold"
    ReadArnoldParameters(prim, context, node, time, "primvars:arnold"); 

    return node;
}

AtNode* UsdArnoldReadProcViewport::Read(const UsdPrim &prim, UsdArnoldReaderContext &context)
{
    UsdArnoldReader *reader = context.GetReader();
    if (reader == nullptr)
        return nullptr;

    AtUniverse *universe = reader->GetUniverse();
    const TimeSettings &time = context.GetTimeSettings();

    std::string filename;
    std::string nodeType = _procName;

    if (!_procName.empty()) {
        // Get the filename of this ass/usd/abc procedural
        UsdAttribute attr = prim.GetAttribute(str::t_arnold_filename);
        // for backward compatibility, check the attribute without namespace
        if (!attr)
            attr = prim.GetAttribute(str::t_filename);

        VtValue value;
        if (!attr || !attr.Get(&value, time.frame)) {
            return nullptr;
        }
        filename = VtValueGetString(value);
    } else {
        // There's not a determined procedural node type, this is a custom procedural.
        // We get this information from the attribute "node_entry"
        UsdAttribute attr = prim.GetAttribute(str::t_arnold_node_entry);
        // for backward compatibility, check the attribute without namespace
        if (!attr)
            attr = prim.GetAttribute(str::t_node_entry);

        VtValue value;
        if (!attr || !attr.Get(&value, time.frame)) {
            return nullptr;
        }
        nodeType = VtValueGetString(value);
    }

    // create a temporary universe to create a dummy procedural
    AtUniverse *tmpUniverse = AiUniverse();

    // copy the asset search path string from the input universe
    AiNodeSetStr(
#if ARNOLD_VERSION_NUM <= 70403
        AiUniverseGetOptions(tmpUniverse), str::procedural_searchpath,
        AiNodeGetStr(AiUniverseGetOptions(universe), str::procedural_searchpath)
#else
        AiUniverseGetOptions(tmpUniverse), str::asset_searchpath,
        AiNodeGetStr(AiUniverseGetOptions(universe), str::asset_searchpath)
#endif
    );

    // Create a procedural with the given node type
    AtNode *proc = AiNode(tmpUniverse, AtString(nodeType.c_str()), AtString("viewport_proc"));

    // Set the eventual filename
    if (!filename.empty()) {
        AiNodeSetStr(proc, str::filename, AtString(filename.c_str()));
    }
    // read the matrix and apply the eventual input one from the AtParamsValueMap
    // This node's matrix won't be taken into account but we'll apply it to the params map
    ReadMatrix(prim, proc, time, context);
    ApplyInputMatrix(proc, _params);
    bool setMatrixParam = false;
    AtArray *matrices = AiNodeGetArray(proc, str::matrix);
    if (matrices && AiArrayGetNumElements(matrices) > 0)
        setMatrixParam = (!AiM4IsIdentity(AiArrayGetMtx(matrices, 0)));

    // ensure we read all the parameters from the procedural
    ReadArnoldParameters(prim, context, proc, time, "arnold");
    ReadPrimvars(prim, proc, time, context);

    AtParamValueMap *params =
            (_params) ? AiParamValueMapClone(_params) : AiParamValueMap();
    AiParamValueMapSetInt(params, str::mask, AI_NODE_SHAPE);
    // if needed, propagate the matrix to the child nodes
    if (setMatrixParam)
        AiParamValueMapSetArray(params, str::matrix, matrices);

    AiProceduralViewport(proc, universe, _mode, params);
    AiParamValueMapDestroy(params);

    AiUniverseDestroy(tmpUniverse);
    return nullptr;
}
