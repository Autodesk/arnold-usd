//
// SPDX-License-Identifier: Apache-2.0
//

#include "asset_utils.h"

#define USE_COMPUTE_ALL_DEPENDENCIES 0

// Asset API was added in Arnold 7.4.5.0
#if ARNOLD_VERSION_NUM >= 70405

#include <pxr/pxr.h>
#include <pxr/base/tf/fileUtils.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/layerUtils.h>
#include <pxr/usd/sdf/payload.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/variantSets.h>
#include <pxr/usd/usdRender/settings.h>
#include <common_utils.h>
#include <rendersettings_utils.h>
#include <parameters_utils.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdLux/boundableLightBase.h>
#include <pxr/usd/usdLux/nonboundableLightBase.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/nodeGraph.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/udimUtils.h>
#include <pxr/usd/usdUtils/dependencies.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

PXR_NAMESPACE_OPEN_SCOPE

typedef std::unordered_map<std::string, std::pair<std::string, std::string>> SeenReferenceMap;
typedef std::unordered_map<std::string, std::unordered_set<std::string>> VariantSelectionMap;

struct SdfPrimSpecHandleHash
{
    size_t operator()(const SdfPrimSpecHandle& spec) const noexcept
    {
        return std::hash<std::string>()(spec->GetLayer()->GetIdentifier()) ^ (std::hash<std::string>()(spec->GetPath().GetString()) << 1);
    }
};

struct SdfPrimSpecHandleEqual
{
    bool operator()(const SdfPrimSpecHandle& a,
                    const SdfPrimSpecHandle& b) const noexcept
    {
        return a->GetLayer()->GetIdentifier() == b->GetLayer()->GetIdentifier()
            && a->GetPath().GetString() == b->GetPath().GetString();
    }
};

typedef std::unordered_map<const SdfPrimSpecHandle, std::vector<UsdPrim>, SdfPrimSpecHandleHash, SdfPrimSpecHandleEqual> UsdPrimMap;

/**
 * A wrapper over the AiBegin/AiEnd calls to follow the RAII technique,
 * and close the session when the object goes out of scope.
 * Also makes sure we open the session only if needed.
 */
class ArnoldSession
{
public:
    ArnoldSession()
    {
        if (!AiArnoldIsActive())
        {
            AiBegin();
            m_ownArnoldSession = true;
        }
    }

    ~ArnoldSession()
    {
        if (m_ownArnoldSession)
            AiEnd();
    }

private:
    bool m_ownArnoldSession = false;
};

/**
 * Helper function to check if the given prim
 * is a specific Arnold shader.
 */
inline bool IsArnoldShader(const SdfPrimSpecHandle& prim, const TfToken& shaderType)
{
    if (!prim)
        return false;
    if (shaderType.IsEmpty())
        return false;
    if (prim->GetTypeName().GetString() != "Shader")
        return false;

    SdfAttributeSpecHandle idAttr = prim->GetAttributes().get(TfToken("info:id"));
    if (!idAttr || !idAttr->GetDefaultValue().IsHolding<TfToken>())
        return false;

    const TfToken& idToken = idAttr->GetDefaultValue().Get<TfToken>();
    return idToken == TfToken(std::string("arnold:") + shaderType.GetString());
}

/**
 * Returns true if the given Arnold node parameter is a 'path' type parameter.
 */
inline bool IsArnoldPathParameter(const AtNodeEntry* nentry, const AtParamEntry* pentry)
{
    if (nentry == nullptr || pentry == nullptr)
        return false;

    // must be a string
    if (AiParamGetType(pentry) != AI_TYPE_STRING)
        return false;

    // path type parameters define the `path = "file"` metadata
    AtString pathMetaData;
    if (AiMetaDataGetStr(nentry, AiParamGetName(pentry), AtString("path"), &pathMetaData) &&
        pathMetaData == AtString("file"))
        return true;

    // OSL shaders define the `widget = "filename"` metadata
    AtString widget;
    if (AiMetaDataGetStr(nentry, AiParamGetName(pentry), AtString("widget"), &widget) && widget == AtString("filename"))
        return true;

    return false;
}

/**
 * Converts an absolute path to a path relative to the scene file.
 */
inline std::string ComputeRelativePathToRoot(UsdStageRefPtr stage, const std::string& absPath)
{
    std::string rootLayerPath = stage->GetRootLayer()->GetRealPath();
    std::string rootDir = TfGetPathName(rootLayerPath);

    std::string relative;
    // This is a basic implementation replacing std::filesystem::relative().
    // We assume that the paths are normalized absolute paths (no '.' or '..')
    // and just cut the root folder.
    {
        // normalize the paths
        std::string absPathNorm = TfNormPath(absPath);
        std::string rootDirNorm = TfNormPath(rootDir);
#ifdef WIN32
        // Windows is not case-sensitive, therefore we convert paths to lower case
        // before comparing them as strings
        std::transform(absPathNorm.begin(), absPathNorm.end(), absPathNorm.begin(), ::tolower);
        std::transform(rootDirNorm.begin(), rootDirNorm.end(), rootDirNorm.begin(), ::tolower);
#endif
        // add trailing '/' to root dir
        if (rootDirNorm.back() != '/')
            rootDirNorm += "/";

        // check if our path is under the root folder
        if (absPathNorm.find(rootDirNorm) == 0)
        {
            // make the path relative to the root folder
            relative = absPath.substr(rootDir.length());
            // always use forward-slashes in the returned relative path
            std::replace(relative.begin(), relative.end(), '\\', '/');
        }
    }

    return relative;
}

// Maximum number of asset paths generated from the template of one clip set.
static constexpr int64_t s_maxTemplateAssetPaths = 100000;
// Maximum number of asset paths generated from all the clip set templates of a scene.
static constexpr int64_t s_maxTotalTemplateAssetPaths = 1000000;

/**
 * Helper struct that passed to dependency collector functions.
 */
struct DependencyData
{
    UsdStageRefPtr stage;
    SdfLayerHandle layer;
    std::vector<USDDependency> dependencies;
    SeenReferenceMap seenReferences;
    ArResolver& resolver = ArGetResolver();
    UsdPrimMap usdPrimMap;
    // number of asset paths that can still be generated from clip set templates
    int64_t templateAssetPathBudget = s_maxTotalTemplateAssetPaths;
    bool templateAssetPathBudgetExceeded = false;
};

void TraversePrimSpecs(const SdfPrimSpecHandle& prim, DependencyData& data);

bool GetAttributeCustomDataBool(const SdfLayerHandle& layer, const SdfPath& attrPath, 
    const TfToken& key, bool defaultValue)
{
    if (!layer || !attrPath.IsPropertyPath())
        return defaultValue;

    SdfSpecHandle spec = layer->GetObjectAtPath(attrPath);
    SdfAttributeSpecHandle attr = TfDynamic_cast<SdfAttributeSpecHandle>(spec);
    if (!attr)
        return defaultValue;

    VtDictionary dict = attr->GetCustomData();

    auto it = dict.find(key);
    if (it == dict.end())
        return defaultValue;

    VtValue& v = it->second;

    // defined as bool 
    if (v.IsHolding<bool>())
        return v.UncheckedGet<bool>();

    // defined as int
    if (v.IsHolding<int>())
        return v.UncheckedGet<int>() != 0;

    return defaultValue;
}

inline std::string ResolvePath(const std::string ref, SdfLayerHandle& layer, ArResolver& resolver)
{
    // The resolver can not resolve UDIM paths, they require a dedicated API call
    if (UsdShadeUdimUtils::IsUdimIdentifier(ref))
        return UsdShadeUdimUtils::ResolveUdimPath(ref, layer);

    // First convert the apth to an absolute path if it's relative to the layer
    std::string refAbsPath = SdfComputeAssetPathRelativeToLayer(layer, ref);
    // Then resolve the path with the resolver
    return resolver.Resolve(refAbsPath);
}

/**
 * Adds the given dependency to our list.
 */
inline void AddDependency(const std::string& ref, USDDependency::Type type,
    const SdfPath& primPath, const TfToken& primTypeName, const SdfPath& attribute,
    DependencyData& data)
{
    if (ref.empty())
        return;

    std::string anchoredPath;
    std::string resolvedPath;

    // the reference was already processed, use the resolved paths
    std::string layerName = data.layer ? data.layer->GetIdentifier() : std::string();
    std::string refId = layerName + "#" + ref;
    if (data.seenReferences.find(refId) != data.seenReferences.end())
    {
        auto refPaths = data.seenReferences[refId];
        anchoredPath = refPaths.first;
        resolvedPath = refPaths.second;
    }
    else
    {
        anchoredPath = ref;

        // resolve the reference to an absolute path
        resolvedPath = ResolvePath(ref, data.layer, data.resolver);

        // If USD can not resolve the path this could be an Arnold specific path, like UDIM.
        // If the asset comes from a prim attribute, check if the "arnold_relative_path" metadata 
        // is defined on an attribute, which means Arnold needs to resolve the relative path.
        // If not defined, then use the absolute path returned by SdfComputeAssetPathRelativeToLayer.
        if (resolvedPath.empty() && TfIsRelativePath(ref))
        {
            bool remap = true;
            if (type == USDDependency::Type::Attribute)
            {
                bool isArnoldRelativePath = GetAttributeCustomDataBool(data.layer, attribute, TfToken("arnold_relative_path"), false);
                remap = !isArnoldRelativePath;
            }

            if (remap)
                resolvedPath = SdfComputeAssetPathRelativeToLayer(data.layer, ref);
        }

        // convert a relative reference relative to the main scene
        if (!resolvedPath.empty() && TfIsRelativePath(ref))
        {
            std::string relativeToRoot = ComputeRelativePathToRoot(data.stage, resolvedPath);
            // convert only if the file is located under the root folder
            if (!relativeToRoot.empty() && relativeToRoot.at(0) != '.')
                anchoredPath = relativeToRoot;
        }

        // store the resolved path in our map so it won't be resolved again
        data.seenReferences[refId] = std::make_pair(anchoredPath, resolvedPath);
    }

    // create a dependency
    data.dependencies.push_back(USDDependency(type, anchoredPath,
        resolvedPath, data.layer, primPath, primTypeName, attribute));
}

/**
 * Helper function to read the value of a prim attribute
 * and add it as a file dependency. Handles time samples.
 */
template <typename T>
inline void CollectAttrDependencies(
    const SdfAttributeSpecHandle& attr,
    const SdfLayerHandle& layer,
    const std::function<void(const T&)>& process_func)
{
    // collect attribute value
    VtValue defaultVal = attr->GetDefaultValue();
    if (defaultVal.IsHolding<T>())
    {
        T value = defaultVal.UncheckedGet<T>();
        process_func(value);
    }
        
    // collect time samples
    std::set<double> timeSamples = layer->ListTimeSamplesForPath(attr->GetPath());
    for (double t : timeSamples)
    {
        T value_t;
        if (layer->QueryTimeSample(attr->GetPath(), t, &value_t))
        {
            process_func(value_t);
        }
    }
}

/**
 * Returns true if the extension of the file is a common image format.
 * NOTE The Arnold core uses the list of extensions of OpenImageIO.
 */
inline bool IsImageFile(const std::string& filename)
{
    static const std::unordered_set<std::string> extensions = {
        "exr", "png", "jpg", "jpeg", "jpe", "jfif", "tif", "tiff", "tx", "tex", "tga", "bmp", "gif", "hdr", "rgbe",
        "psd", "pic", "pnm", "ppm", "pgm", "pbm", "pfm", "dds", "dpx", "cin", "ico", "iff", "fits", "rla", "sgi",
        "bw", "rgb", "rgba", "webp", "heic", "heif", "avif", "jp2", "j2k", "j2c", "jpx", "sxr", "zfile", "tpic", "targa"};
    std::string extension = TfGetExtension(filename);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return extensions.count(extension) > 0;
}

/**
 * Returns all dependencies of an Arnold OSL shader node.
 * 
 * To be able to tell if an OSL shader parameter refers to a file,
 * we need to load the OSL code into an Arnold shader
 * and check the meta data of the node parameters.
 */
inline void CollectOslShaderDependencies(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    // read the osl shader code
    SdfAttributeSpecHandle codeAttr = prim->GetAttributes().get(TfToken("inputs:code"));
    if (!codeAttr || !codeAttr->GetDefaultValue().IsHolding<std::string>())
        return;

    const std::string& code = codeAttr->GetDefaultValue().Get<std::string>();
    if (code.empty())
        return;

    // load the OSL shader in an Arnold universe
    AtUniverse* universe = AiUniverse();
    if (universe == nullptr)
    {
        AiMsgError("[usd] Failed to create Arnold universe");
        return;
    }
    AtNode* osl = AiNode(universe, AtString("osl"), AtString("osl_tmp"));
    if (osl == nullptr)
    {
        AiMsgError("[usd] Failed to create Arnold sl shader node");
        AiUniverseDestroy(universe);
        return;
    }
    AiNodeSetStr(osl, AtString("code"), AtString(code.c_str()));

    // find path type parameters
    const AtNodeEntry* nentry = AiNodeGetNodeEntry(osl);
    AtParamIterator* piter = AiNodeEntryGetParamIterator(nentry);
    while (!AiParamIteratorFinished(piter))
    {
        const AtParamEntry* pentry = AiParamIteratorGetNext(piter);
        if (IsArnoldPathParameter(nentry, pentry))
        {
            // read the parameter value from the USD prim
            // NOTE The inputs of OSL shaders keep the "param_" prefix of the Arnold parameters
            // (inputs:param_filename), the usd readers look the attribute name up as authored.
            SdfAttributeSpecHandle pathAttr = prim->GetAttributes().get(
                TfToken(std::string("inputs:") + AiParamGetName(pentry).c_str()));
            if (!pathAttr || !pathAttr->GetDefaultValue().IsHolding<std::string>())
                continue;

            // OSL shaders don't define the file type. We assume that an image file is a texture
            // that is opened through the Arnold texture handler, so ignore_textures skips it.
            // A shader can define the 'arnold_texture_asset=0' metadata to mark an image that is not a texture.
            int textureAsset = 1;
            AiMetaDataGetInt(nentry, AiParamGetName(pentry), AtString("arnold_texture_asset"), &textureAsset);

            CollectAttrDependencies<std::string>(pathAttr, data.layer,
                [&](const std::string& val) {
                    const size_t numDependencies = data.dependencies.size();
                    AddDependency(val, USDDependency::Type::Attribute,
                        prim->GetPath(), prim->GetTypeName(), pathAttr->GetPath(), data);
                    if (data.dependencies.size() > numDependencies)
                        data.dependencies.back().isTexture = textureAsset != 0 && IsImageFile(val);
                });
        }
    }
    AiParamIteratorDestroy(piter);

    // cleanup
    AiUniverseDestroy(universe);
}

/**
 * Returns all Usd prims that include the given Sdf prim spec.
 */
inline std::vector<UsdPrim> FindUsdPrims(const SdfPrimSpecHandle& primSpec, UsdPrimMap& usdPrimMap)
{
    auto it = usdPrimMap.find(primSpec);
    return it != usdPrimMap.end() ? it->second : std::vector<UsdPrim>();
}

/**
 * Builds an (Sdf prim - Usd prim list) map.
 * It lists all Usd prims that an Sdf prim is contributing to.
 */
inline void CreateUsdPrimMap(const UsdStageRefPtr& stage, UsdPrimMap& usdPrimMap)
{
    for (const UsdPrim& usdPrim : UsdPrimRange::Stage(stage))
    {
        if (!usdPrim)
            continue;

        for (const SdfPrimSpecHandle& spec : usdPrim.GetPrimStack())
        {
            if (!spec)
                continue;

            usdPrimMap[spec].push_back(usdPrim);
        }
    }
}

/**
 * Creates a map that contains selected variants of each variant set.
 */
inline VariantSelectionMap GetVariantSelection(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    VariantSelectionMap selectionMap;

    // Read selections defined in the prim spec
    const SdfVariantSelectionMap specSelections = prim->GetVariantSelections();

    // Read selections from composed usd prims
    // The sdf prim contains selections defined within the layer that authors the prim,
    // while the usd prim contains composed selections across all layers
    // A prim spec can contribute to multiple usd prims
    std::vector<UsdPrim> usdPrims = FindUsdPrims(prim, data.usdPrimMap);

    const auto vsets = prim->GetVariantSets();
    for (const auto& vsetIt : vsets.items())
    {
        const std::string setName = vsetIt.first;

        std::unordered_set<std::string>& selectedVariants = selectionMap[setName];

        // Read the selection from the composed usd prims. It is the one that counts,
        // because a stronger layer can override the selection authored in the prim spec.
        for (const UsdPrim usdPrim : usdPrims)
        {
            UsdVariantSet usdVset = usdPrim.GetVariantSet(setName);
            if (usdVset)
            {
                std::string selected = usdVset.GetVariantSelection();
                if (!selected.empty())
                    selectedVariants.insert(selected);
            }
        }

        // If the prim spec does not contribute to any composed prim,
        // then fall back to the selection authored in the prim spec
        if (usdPrims.empty())
        {
            const auto it = specSelections.find(setName);
            if (it != specSelections.end())
            {
                const std::string& selected = it->second;
                if (!selected.empty())
                    selectedVariants.insert(selected);
            }
        }
    }

    return selectionMap;
}

/**
 * Returns dependencies found in the selected variants of a prim.
 */
inline void CollectDependenciesFromVariants(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    // skip when no variant sets are defined in the prim
    const auto variantSets = prim->GetVariantSets();
    if (variantSets.empty())
        return;

    // find the selected variants in each set
    VariantSelectionMap variantSelection = GetVariantSelection(prim, data);

    // interate the variant sets
    for (const auto& vsetit : variantSets.items())
    {
        const std::string setName = vsetit.first;
        const SdfVariantSetSpecHandle& vset = vsetit.second;
        if (!vset)
            continue;

        // find the selected variants in this set
        const std::unordered_set<std::string>& selectedVariants = variantSelection[setName];

        // iterate all variants in this set
        for (const SdfVariantSpecHandle& variant : vset->GetVariants())
        {
            if (!variant)
                continue;

            // skip unselected variants
            const std::string variantName = variant->GetName();
            if (!selectedVariants.count(variantName))
                continue;

            // get the root prim spec for the variant
            const SdfPrimSpecHandle vPrim = variant->GetPrimSpec();
            if (!vPrim)
                continue;

            // scan the variant-authored prim spec
            TraversePrimSpecs(vPrim, data);
        }
    }
}

/**
 * Reads a numeric field of a clip set dictionary as a double.
 * Returns false if the field is missing or is not a number.
 */
inline bool GetNumericDictField(const VtDictionary& dict, const std::string& key, double& value)
{
    auto it = dict.find(key);
    if (it == dict.end())
        return false;

    const VtValue& v = it->second;

    if (v.IsHolding<double>())         value = v.UncheckedGet<double>();
    else if (v.IsHolding<float>())     value = static_cast<double>(v.UncheckedGet<float>());
    else if (v.IsHolding<int>())       value = static_cast<double>(v.UncheckedGet<int>());
    else if (v.IsHolding<long>())      value = static_cast<double>(v.UncheckedGet<long>());
    else if (v.IsHolding<long long>()) value = static_cast<double>(v.UncheckedGet<long long>());
    else return false;

    return true;
}

/**
 * Reads a template time field (templateStartTime, templateEndTime) of a clip set.
 * Like USD, the frame number of a template asset path is the integer part of the time,
 * so the value must be finite and within the int range.
 */
inline bool GetTemplateTimeField(const VtDictionary& dict, const std::string& key, double& value)
{
    if (!GetNumericDictField(dict, key, value))
        return false;
    return std::isfinite(value) &&
        value >= static_cast<double>(std::numeric_limits<int>::min()) &&
        value <= static_cast<double>(std::numeric_limits<int>::max());
}

// Template asset paths longer than this are not expanded.
static constexpr size_t s_maxTemplateAssetPathLength = 1024;

// Like USD (_DeriveClipInfo in pxr/usd/usd/clipSetDefinition.cpp), the template times are shifted by this factor
// to step consistently with a fractional stride.
static constexpr double s_templateTimePromotion = 10000.0;

/**
 * Returns the number of frames of a clip set template, from start to end (included) by stride.
 * The arguments must be finite, with a positive stride and a start not greater than the end.
 * The result isn't bounded (it is infinite for a tiny stride).
 */
inline double GetTemplateFrameCount(double start, double end, double stride)
{
    const double p = s_templateTimePromotion;
    return std::floor((end * p - start * p) / (stride * p)) + 1.0;
}

/**
 * Template asset path is a convenience mechanism in value clips that lets you define
 * a pattern for clip filenames, instead of listing every file explicitly in assetPaths.
 * It is a string pattern like "clip.###.usd" where '#' characters represent a padded frame number.
 * This function resolves the '#' characters in the pattern for the given time, like USD (_DeriveClipTimeString):
 * "clip.###.usd" gives the integer part of the time formatted with "%03d", and a second group of '#'
 * after a dot ("clip.###.##.usd") gives the first decimals of the time.
 */
inline std::string ResolveTemplateAssetPath(const std::string& pattern, double time)
{
    const std::size_t firstHash = pattern.find('#');
    if (firstHash == std::string::npos)
        return pattern;

    std::size_t endHash = pattern.find_first_not_of('#', firstHash);
    if (endHash == std::string::npos)
        endHash = pattern.size();

    std::string result = pattern.substr(0, firstHash) +
        TfStringPrintf("%0*d", static_cast<int>(endHash - firstHash), static_cast<int>(time));

    // subframe group
    if (endHash + 1 < pattern.size() && pattern[endHash] == '.' && pattern[endHash + 1] == '#')
    {
        const std::size_t firstDecimal = endHash + 1;
        endHash = pattern.find_first_not_of('#', firstDecimal);
        if (endHash == std::string::npos)
            endHash = pattern.size();
        const std::string decimals = TfStringPrintf("%.*f", static_cast<int>(endHash - firstDecimal), time);
        result += decimals.substr(decimals.find('.'));
    }

    return result + pattern.substr(endHash);
}

/**
 * Stores asset paths from the given clip dictionary.
 */
inline void CollectClipDependencies(
    const std::string& clipSetName, const VtDictionary& clipSetDict, const SdfPrimSpecHandle& prim, DependencyData& data)
{
    // manifest asset path
    const VtValue* manifestAssetPathValue = clipSetDict.GetValueAtPath("manifestAssetPath");
    if (manifestAssetPathValue && manifestAssetPathValue->IsHolding<SdfAssetPath>())
    {
        SdfAssetPath v = manifestAssetPathValue->UncheckedGet<SdfAssetPath>();
        AddDependency(v.GetAssetPath(), USDDependency::Type::Clip,
            prim->GetPath(), prim->GetTypeName(), SdfPath(), data);
    }

    // asset paths
    const VtValue* assetPathsValue = clipSetDict.GetValueAtPath("assetPaths");
    if (assetPathsValue && assetPathsValue->IsHolding<VtArray<SdfAssetPath>>())
    {
        const auto& arr = assetPathsValue->UncheckedGet<VtArray<SdfAssetPath>>();
        for (SdfAssetPath v : arr)
        {
            AddDependency(v.GetAssetPath(), USDDependency::Type::Clip,
                prim->GetPath(), prim->GetTypeName(), SdfPath(), data);
        }
    }

    // template asset path
    // USD stores it as a string (UsdClipsAPI::SetClipTemplateAssetPath). USD ignores an asset value,
    // which is still accepted here as it was listed before.
    std::string templateAssetPath;
    const VtValue* templateAssetPathValue = clipSetDict.GetValueAtPath("templateAssetPath");
    if (templateAssetPathValue && templateAssetPathValue->IsHolding<std::string>())
        templateAssetPath = templateAssetPathValue->UncheckedGet<std::string>();
    else if (templateAssetPathValue && templateAssetPathValue->IsHolding<SdfAssetPath>())
        templateAssetPath = templateAssetPathValue->UncheckedGet<SdfAssetPath>().GetAssetPath();
    if (templateAssetPath.find('#') == std::string::npos)
        return;

    // Like USD, the template asset paths are only expanded if the start time, end time and stride are
    // all authored, with a positive stride and a start time that isn't greater than the end time.
    double start = 0.0, end = 0.0, stride = 0.0;
    if (templateAssetPath.size() > s_maxTemplateAssetPathLength ||
        !GetTemplateTimeField(clipSetDict, "templateStartTime", start) ||
        !GetTemplateTimeField(clipSetDict, "templateEndTime", end) ||
        !GetNumericDictField(clipSetDict, "templateStride", stride) ||
        !std::isfinite(stride) || stride <= 0.0 || start > end)
    {
        AiMsgWarning("[usd] %s: invalid template in clip set %s, the template asset paths are not listed",
            prim->GetPath().GetText(), clipSetName.c_str());
        return;
    }

    // bound the number of asset paths, per template and for the whole scene
    const double frameCount = GetTemplateFrameCount(start, end, stride);
    int64_t count = s_maxTemplateAssetPaths;
    if (frameCount <= static_cast<double>(s_maxTemplateAssetPaths))
        count = static_cast<int64_t>(frameCount);
    else
        AiMsgWarning("[usd] %s: the template of clip set %s has more than %lld frames, only the first %lld asset paths are listed",
            prim->GetPath().GetText(), clipSetName.c_str(),
            static_cast<long long>(s_maxTemplateAssetPaths), static_cast<long long>(s_maxTemplateAssetPaths));

    if (count > data.templateAssetPathBudget)
    {
        // only warn once per scene
        if (!data.templateAssetPathBudgetExceeded)
            AiMsgWarning("[usd] the clip set templates of the scene have more than %lld frames, the next template asset paths are not listed",
                static_cast<long long>(s_maxTotalTemplateAssetPaths));
        count = data.templateAssetPathBudget;
        data.templateAssetPathBudgetExceeded = true;
    }
    data.templateAssetPathBudget -= count;

    std::string previousPath;
    const double p = s_templateTimePromotion;
    for (int64_t i = 0; i < count; ++i)
    {
        const double time = std::min((start * p + static_cast<double>(i) * stride * p) / p, end);
        std::string path = ResolveTemplateAssetPath(templateAssetPath, time);
        // a fractional stride gives the same path for the times that the pattern can't tell apart
        if (path == previousPath)
            continue;
        AddDependency(path, USDDependency::Type::Clip, prim->GetPath(), prim->GetTypeName(), SdfPath(), data);
        previousPath = std::move(path);
    }
}

/**
 * Stores dependencies found in the clips metadata on a prim.
 * Value clips are a mechanism for providing time-varying data from external USD files.
 */
inline void CollectDependenciesFromClips(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    if (!prim)
        return;

    static const TfToken clipsToken("clips");
    const VtValue clipsValue = prim->GetInfo(clipsToken);

    if (!clipsValue.IsHolding<VtDictionary>())
        return;

    const VtDictionary& clipsDict = clipsValue.UncheckedGet<VtDictionary>();

    // clips = {
    //   dictionary <clipSetName> = {
    //       ...
    //       asset manifestAssetPath = ...
    //       asset[] assetPaths = [...]
    //   }
    // }
    for (const auto& clipSetIt : clipsDict)
    {
        const std::string& clipSetName = clipSetIt.first;
        const VtValue& clipSetValue = clipSetIt.second;

        if (!clipSetValue.IsHolding<VtDictionary>())
            continue;

        const VtDictionary& clipSetDict = clipSetValue.UncheckedGet<VtDictionary>();
        CollectClipDependencies(clipSetName, clipSetDict, prim, data);
    }
}

/**
 * Returns dependencies found in a prim. This includes dependencies
 * defined in asset type attributes, references and payloads.
 */
inline void CollectPrimDependencies(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    // collect dependencies from attributes
    for (const SdfAttributeSpecHandle& attr : prim->GetAttributes())
    {
        if (!attr)
            continue;

        const std::string attrName = attr->GetName();

        // asset type attribute
        if (attr->GetTypeName() == SdfValueTypeNames->Asset)
        {
            CollectAttrDependencies<SdfAssetPath>(attr, data.layer,
                [&](const SdfAssetPath& val) {
                    AddDependency(val.GetAssetPath(), USDDependency::Type::Attribute, 
                        prim->GetPath(), prim->GetTypeName(), attr->GetPath(), data);
                });
        }

        // asset array type attribute
        else if (attr->GetTypeName() == SdfValueTypeNames->AssetArray)
        {
            CollectAttrDependencies<VtArray<SdfAssetPath>>(attr, data.layer,
                [&](const VtArray<SdfAssetPath>& arr) {
                    for (SdfAssetPath val : arr)
                    {
                        AddDependency(val.GetAssetPath(), USDDependency::Type::Attribute,
                            prim->GetPath(), prim->GetTypeName(), attr->GetPath(), data);
                    }
                });
        }

        // NOTE filename in ArnoldUsd is an asset type, but older files author it
        // as a string type, therefore it needs special care
        if (attrName == "arnold:filename" && prim->GetTypeName().GetString() == "ArnoldUsd")
        {
            CollectAttrDependencies<std::string>(attr, data.layer,
                [&](const std::string& val) {
                    AddDependency(val, USDDependency::Type::Attribute, 
                        prim->GetPath(), prim->GetTypeName(), attr->GetPath(), data);
                });
        }
    }

    // collect dependencies from Arnold OSL shader
    if (IsArnoldShader(prim, TfToken("osl")))
        CollectOslShaderDependencies(prim, data);
        
    // collect references
    const auto refList = prim->GetReferenceList();
    SdfReferenceVector refs;
    {
        const auto prependedItems = refList.GetPrependedItems();
        const auto appendedItems = refList.GetAppendedItems();
        const auto addedItems = refList.GetAddedItems();
        const auto explicitItems = refList.GetExplicitItems();

        // combine all authored list-op opinions
        refs.insert(refs.end(), prependedItems.begin(), prependedItems.end());
        refs.insert(refs.end(), appendedItems.begin(), appendedItems.end());
        refs.insert(refs.end(), addedItems.begin(), addedItems.end());
        refs.insert(refs.end(), explicitItems.begin(), explicitItems.end());
    }
    for (const SdfReference& ref : refs)
    {
        AddDependency(ref.GetAssetPath(), USDDependency::Type::Reference, 
            prim->GetPath(), prim->GetTypeName(), SdfPath(), data);
    }

    // collect payloads
    const auto payloadList = prim->GetPayloadList();
    SdfPayloadVector payloads;
    {
        const auto prependedItems = payloadList.GetPrependedItems();
        const auto appendedItems = payloadList.GetAppendedItems();
        const auto addedItems = payloadList.GetAddedItems();
        const auto explicitItems = payloadList.GetExplicitItems();
        // combine all authored list-op opinions
        payloads.insert(payloads.end(), prependedItems.begin(), prependedItems.end());
        payloads.insert(payloads.end(), appendedItems.begin(), appendedItems.end());
        payloads.insert(payloads.end(), addedItems.begin(), addedItems.end());
        payloads.insert(payloads.end(), explicitItems.begin(), explicitItems.end());
    }
    for (const SdfPayload& p : payloads)
    {
        AddDependency(p.GetAssetPath(), USDDependency::Type::Payload,
            prim->GetPath(), prim->GetTypeName(), SdfPath(), data);
    }

    // collect dependencies from value clips
    CollectDependenciesFromClips(prim, data);

    // collect dependencies from variants
    CollectDependenciesFromVariants(prim, data);
}

/**
 * Helper function to iterate over all prims in a layer.
 */
inline void TraversePrimSpecs(const SdfPrimSpecHandle& prim, DependencyData& data)
{
    // collect dependencies from the prim
    CollectPrimDependencies(prim, data);

    // iterate descendants
    for (const auto& child : prim->GetNameChildren())
        TraversePrimSpecs(child, data);
}

/**
 * Helper function to iterate over all prims in a layer.
 */
inline void TraverseLayer(const SdfLayerHandle& layer, DependencyData& data)
{
    SdfPrimSpecHandle root = layer->GetPseudoRoot();

    for (const auto& prim : root->GetNameChildren())
        TraversePrimSpecs(prim, data);
}

/**
 * Returns all dependencies found in the given layer.
 */
inline void CollectDependenciesFromLayer(const SdfLayerHandle& layer, DependencyData& data)
{
    if (!layer)
        return;

    data.layer = layer;

    // collect sublayers
    for (const std::string& sub : layer->GetSubLayerPaths())
    {
        AddDependency(sub, USDDependency::Type::Sublayer, SdfPath(), TfToken(), SdfPath(), data);
    }

    // iterate all prims in this layer
    TraverseLayer(layer, data);
}

/**
 * Returns all dependencies found in a USD scene.
 *
 * The function iterates over all prims in all used layers
 * and collects dependencies defined in asset type attributes.
 * Also collects sublayers, references and payloads.
 */
std::vector<USDDependency> CollectDependencies(UsdStageRefPtr stage)
{
    DependencyData data;
    data.stage = stage;

    // create a map that lists all UsdPrims that include an SdfPrim
    CreateUsdPrimMap(stage, data.usdPrimMap);

    // collect dependencies from all used layers
    SdfLayerHandleVector usedLayers = stage->GetUsedLayers();
    for (auto &layer : usedLayers)
        CollectDependenciesFromLayer(layer, data);

    return data.dependencies;
}

/**
 * Helper function to convert an std::string to AtString.
 */
inline AtString StdToAtString(const std::string& str)
{
    return !str.empty() ? AtString(str.c_str()) : AtString();
}

/**
 * Helper function to define the Arnold file type based on the dependency.
 */
inline AtFileType GetArnoldFileTypeFromDependency(const USDDependency& dep)
{
    // Set Procedural type for an Arnold Procedural scene file.
    // This tells Arnold to collect assets from this scene file.
    if (dep.type == USDDependency::Type::Attribute && dep.attribute.GetName() == "arnold:filename")
    {
       if (dep.primTypeName == TfToken("ArnoldProcedural") || dep.primTypeName == TfToken("ArnoldUsd")
          || dep.primTypeName == TfToken("ArnoldAlembic"))
          return AtFileType::Procedural;
    }

    // We consider dependencies defined by prim attributes as 'Asset' type,
    // thus they can be resolved using the Arnold asset search path.
    //
    // TODO This is not entirely correct, because not all of these dependencies
    // might be translated as Arnold assets.
    // We would need to explicitly define which dependency is an Arnold asset.
    return dep.type == USDDependency::Type::Attribute ? AtFileType::Asset : AtFileType::Custom;
}

/**
 * Helper function to define the node name of an AtAsset reference.
 * This is the node that defines the asset in an Arnold scene, 
 * but of course node is an Arnold term and needs to be interpreted
 * differently in a USD scene based on the dependency.
 */
inline std::string GetNodeNameFromDependency(const USDDependency& dep)
{
    switch (dep.type)
    {
        // if the dependency comes from a prim (attribute, reference, payload)
        // we use the prim path
        case USDDependency::Type::Attribute:
        case USDDependency::Type::Reference:
        case USDDependency::Type::Payload:
        case USDDependency::Type::Clip:
            return dep.primPath.GetString();
        // otherwise (sublayer)
        // we use the layer name
        default:
            return dep.layer->GetDisplayName();
    }
}

/**
 * Helper function to define the node parameter of an AtAsset reference.
 * This is the node parameter that defines the asset in an Arnold scene, 
 * but of course node is an Arnold term and needs to be interpreted
 * differently in a USD scene based on the dependency.
 */
inline std::string GetNodeParameterFromDependency(const USDDependency& dep)
{
    switch (dep.type)
    {
        // if the dependency comes from a prim attribute
        // we use the attribute name
        case USDDependency::Type::Attribute: 
        {
            SdfAttributeSpecHandle attr = dep.layer->GetAttributeAtPath(dep.attribute);
            return attr ? attr->GetName() : std::string();
        }
        // if the dependency is a sublayer, reference or payload
        // we use a specific string
        case USDDependency::Type::Sublayer: return "sublayer";
        case USDDependency::Type::Reference: return "reference";
        case USDDependency::Type::Payload: return "payload";
        case USDDependency::Type::Clip: return "clips";
        // return empty string for everything else
        default: return std::string();
    }
}

/**
 * Returns true if the prim is a MaterialX image node that falls back to its default value
 * when the file is missing. MaterialX image shaders are rendered as OSL shaders and the OSL code
 * of these nodes (mx_image_*, mx_hextiledimage_*, mx_hextilednormalmap_*, and ND_tiledimage_* that is a node graph
 * of an image node) passes the default
 * value as "missingcolor" to texture(). In that case Arnold doesn't report an error for a missing
 * file and uses the default value.
 */
inline bool IsMtlxImageNodeWithMissingColor(const SdfPrimSpecHandle& prim)
{
    if (!prim || prim->GetTypeName().GetString() != "Shader")
        return false;

    SdfAttributeSpecHandle idAttr = prim->GetAttributes().get(TfToken("info:id"));
    if (!idAttr || !idAttr->GetDefaultValue().IsHolding<TfToken>())
        return false;

    const VtValue idValue = idAttr->GetDefaultValue();
    const std::string& id = idValue.Get<TfToken>().GetString();
    return TfStringStartsWith(id, "ND_image_") || TfStringStartsWith(id, "ND_tiledimage_")
        || TfStringStartsWith(id, "ND_hextiledimage_")
        || TfStringStartsWith(id, "ND_hextilednormalmap_");
}

/**
 * Helper function to define if an asset needs to be ignored,
 * if the file is missing. Typically Arnold image nodes
 * define this flag, called 'ignore_missing_textures'.
 */
inline bool GetIgnoreMissingFromDependency(const USDDependency& dep)
{
    // Arnold image shader
    if (dep.type == USDDependency::Type::Attribute && dep.attribute.GetName() == "inputs:filename" && dep.layer)
    {
        SdfPrimSpecHandle prim = dep.layer->GetPrimAtPath(dep.primPath);
        if (IsArnoldShader(prim, TfToken("image")))
        {
            SdfAttributeSpecHandle ignoreMissingAttr = prim->GetAttributes().get(TfToken("inputs:ignore_missing_textures"));
            return ignoreMissingAttr && ignoreMissingAttr->GetDefaultValue().Get<bool>();
        }
    }

    // MaterialX image shader: a missing file is not an error, the OSL shader uses its default value
    if (dep.type == USDDependency::Type::Attribute && dep.attribute.GetName() == "inputs:file" && dep.layer)
    {
        if (IsMtlxImageNodeWithMissingColor(dep.layer->GetPrimAtPath(dep.primPath)))
            return true;
    }

    return false;
}

/**
 * The shading and render nodes of a USD stage, and the question we ask about them:
 * is a node used to render.
 *
 * It adapts the concept of the Arnold asset iterator. A link is a reference from a prim (the
 * consumer) to another prim (the input): an attribute connection, the material bound to a
 * geometry, or a light filter of a light. The graph walks forward through the links of the
 * roots and collects the used prims. The ignore flags are applied while walking, so that
 * ignored nodes are never reached:
 * - ignored lights are not roots, so neither they nor the shaders connected only to them are used
 * - links into ignored imagers, operators and image nodes are not followed
 * - ignore_shaders cuts the shader terminals of the materials of the shapes (surface, volume),
 *   ignore_bump the bump map of bump shaders, and ignore_displacement the displacement of materials
 * A node that is also reachable in another way is still used.
 *
 * Roots are all the prims that are not graph nodes (geometry, cameras, options, render settings...)
 * and the lights. Graph nodes are shaders, light filters, node graphs and materials, operators,
 * imagers and drivers: these are used only through the prims that refer to them. The operator and
 * the imager are reached through the connections of the render settings.
 *
 * The graph is built on the first query.
 * NOTE Nodes that are referenced by name can't be followed, for instance shaders that are
 * assigned by operators.
 */
class UsdNodeGraph
{
public:
    UsdNodeGraph(const UsdStageRefPtr& stage, const ArnoldIgnoreFlags& flags, bool isProcedural) :
        m_stage(stage), m_flags(flags), m_isProcedural(isProcedural)
    {
    }

    /// Returns true if the prim is a node of the graph, so it is used only if it is reachable from a root.
    bool IsGraphNode(const UsdPrim& prim) const
    {
        return GetKind(prim) != Kind::Other;
    }

    /// Returns true if the prim is reachable from a root with the current ignore flags.
    bool IsUsed(const SdfPath& path)
    {
        if (!m_built)
        {
            m_built = true;
            CollectUsedPrims();
        }
        return m_used.count(path) > 0;
    }

private:
    enum class Kind { Other, Light, Shader, NodeGraph, Operator, Imager, Driver };

    struct Link
    {
        SdfPath input;
        std::string param;
    };

    /// Arnold node types of the Arnold schema prim types (ArnoldGobo, ArnoldSetParameter...)
    /// The map is built on the first lookup, from the node entries that are loaded at that time. It is not shared
    /// between the graphs, so the plugins that are loaded for a scene are taken into account.
    int GetArnoldNodeType(const std::string& primTypeName) const
    {
        if (!m_nodeTypesBuilt)
        {
            m_nodeTypesBuilt = true;
            AtNodeEntryIterator* iter = AiUniverseGetNodeEntryIterator(AI_NODE_ALL);
            while (!AiNodeEntryIteratorFinished(iter))
            {
                const AtNodeEntry* entry = AiNodeEntryIteratorGetNext(iter);
                std::string usdName = ArnoldUsdMakeCamelCase(AiNodeEntryGetName(entry));
                if (usdName.empty())
                    continue;
                usdName[0] = (char)std::toupper(usdName[0]);
                m_nodeTypes["Arnold" + usdName] = AiNodeEntryGetType(entry);
            }
            AiNodeEntryIteratorDestroy(iter);
        }
        auto it = m_nodeTypes.find(primTypeName);
        return it != m_nodeTypes.end() ? it->second : -1;
    }

    static Kind GetKindFromNodeType(int nodeType)
    {
        switch (nodeType)
        {
            case AI_NODE_LIGHT: return Kind::Light;
            case AI_NODE_SHADER: return Kind::Shader;
            case AI_NODE_OPERATOR: return Kind::Operator;
            case AI_NODE_IMAGER: return Kind::Imager;
            case AI_NODE_DRIVER: return Kind::Driver;
            default: return Kind::Other;
        }
    }

    Kind GetKind(const UsdPrim& prim) const
    {
        if (prim.IsA<UsdShadeShader>())
        {
            // imagers and operators are authored as Shader prims with an arnold: shader id
            TfToken id;
            if (UsdShadeShader(prim).GetShaderId(&id) && TfStringStartsWith(id.GetString(), "arnold:"))
            {
                const AtNodeEntry* entry = AiNodeEntryLookUp(AtString(id.GetText() + 7));
                if (entry)
                {
                    const Kind kind = GetKindFromNodeType(AiNodeEntryGetType(entry));
                    if (kind == Kind::Imager || kind == Kind::Operator)
                        return kind;
                }
            }
            return Kind::Shader;
        }
        // Material is a node graph
        if (prim.IsA<UsdShadeNodeGraph>())
            return Kind::NodeGraph;

        const std::string typeName = prim.GetTypeName().GetString();
        // The graphs that the render settings, the lights, the shapes... refer to, they are not Imageable roots
        if (typeName == "ArnoldNodeGraph")
            return Kind::NodeGraph;
        if (typeName == "LightFilter")
            return Kind::Shader;
        // all the UsdLux lights, including PortalLight, PluginLight and the custom ones
        if (prim.IsA<UsdLuxBoundableLightBase>() || prim.IsA<UsdLuxNonboundableLightBase>())
            return Kind::Light;

        return GetKindFromNodeType(GetArnoldNodeType(typeName));
    }

    static std::string GetShaderId(const UsdPrim& prim)
    {
        TfToken id;
        if (prim.IsA<UsdShadeShader>() && UsdShadeShader(prim).GetShaderId(&id))
            return id.GetString();
        return std::string();
    }

    static bool IsImageNode(const UsdPrim& prim)
    {
        const std::string id = GetShaderId(prim);
        return id == "arnold:image" || id == "UsdUVTexture" || TfStringStartsWith(id, "ND_image")
            || TfStringStartsWith(id, "ARNOLD_ND_image")
            || prim.GetTypeName() == TfToken("ArnoldImage");
    }

    /// Returns true if the prim is of a type that is ignored by the flags.
    bool IsIgnoredNode(const UsdPrim& prim) const
    {
        switch (GetKind(prim))
        {
            case Kind::Light: return m_flags.ignoreLights;
            case Kind::Operator: return m_flags.ignoreOperators;
            case Kind::Imager: return m_flags.ignoreImagers;
            case Kind::Shader: return m_flags.ignoreTextures && IsImageNode(prim);
            default: return false;
        }
    }

    /// Returns true if the link from the consumer, through the param, to the input must not be followed.
    bool IsIgnoredLink(const UsdPrim& consumer, const std::string& param, const UsdPrim& input) const
    {
        if (m_flags.ignoreBump)
        {
            // normal maps are not bumps
            const std::string id = GetShaderId(consumer);
            if ((id == "arnold:bump2d" || id == "arnold:bump3d" || id == "ARNOLD_ND_bump2d" || id == "ARNOLD_ND_bump3d")
                && param == "inputs:bump_map")
                return true;
            if (TfStringStartsWith(id, "ND_bump_") && param == "inputs:height")
                return true;
        }
        // The displacement of a shape (disp_map) comes from the displacement terminal of its material
        const bool isMaterial = consumer.IsA<UsdShadeMaterial>();
        const bool isDisplacement = isMaterial && (param == "outputs:displacement" || param == "outputs:arnold:displacement");
        if (m_flags.ignoreDisplacement)
        {
            // ignore_displacement cuts the disp_map of the shapes
            if (isDisplacement)
                return true;
            if (GetKind(consumer) == Kind::Other && param == "arnold:disp_map")
                return true;
            // UsdPreviewSurface is a shader that carries the displacement as an input
            if (GetShaderId(consumer) == "UsdPreviewSurface" && param == "inputs:displacement")
                return true;
        }
        // ignore_shaders replaces the shaders of the shapes with the default shader.
        // Shaders that other nodes link to (lights, light filters, displacement) are still used.
        if (m_flags.ignoreShaders && isMaterial && !isDisplacement && TfStringStartsWith(param, "outputs:"))
            return true;
        return IsIgnoredNode(input);
    }

    /// Appends a link if the string is the path of a prim of the stage.
    void AddPathLink(const UsdPrim& prim, const UsdAttribute& attr, const std::string& str, std::vector<Link>& links) const
    {
        if (str.empty() || str[0] != '/' || !SdfPath::IsValidPathString(str))
            return;
        const SdfPath path(str);
        if (path != prim.GetPath() && m_stage->GetPrimAtPath(path))
            links.push_back({path, attr.GetName().GetString()});
    }

    /// Appends all the links of the prim: the prims that it refers to.
    void GetLinks(const UsdPrim& prim, std::vector<Link>& links)
    {
        // attribute connections: shader inputs, material outputs, render settings...
        for (const UsdAttribute& attr : prim.GetAuthoredAttributes())
        {
            SdfPathVector targets;
            if (!attr.HasAuthoredConnections() || !attr.GetConnections(&targets))
                continue;
            for (const SdfPath& target : targets)
            {
                if (target.GetPrimPath() != prim.GetPath())
                    links.push_back({target.GetPrimPath(), attr.GetName().GetString()});
            }
        }

        // Node parameters that the reader resolves from strings holding a prim path: arnold:shader of the shapes,
        // arnold:filters of the lights, arnold:global:background, atmosphere, imager... of the render settings.
        // The paths are resolved on the stage, a prim that was remapped by a reference (primvars:arnold:name)
        // is not found.
        for (const UsdAttribute& attr : prim.GetAuthoredAttributes())
        {
            const SdfValueTypeName typeName = attr.GetTypeName();
            if (typeName != SdfValueTypeNames->String && typeName != SdfValueTypeNames->StringArray)
                continue;
            VtValue value;
            if (!attr.Get(&value, UsdTimeCode::EarliestTime()))
                continue;
            if (value.IsHolding<VtArray<std::string>>())
            {
                for (const std::string& str : value.UncheckedGet<VtArray<std::string>>())
                    AddPathLink(prim, attr, str, links);
            }
            else
                AddPathLink(prim, attr, VtValueGetString(value), links);
        }

        // light filters
        if (UsdRelationship filters = prim.GetRelationship(TfToken("light:filters")))
        {
            SdfPathVector targets;
            if (filters.GetTargets(&targets))
            {
                for (const SdfPath& target : targets)
                    links.push_back({target.GetPrimPath(), "light:filters"});
            }
        }

        // material bound to the geometry or to its subsets (UsdGeomSubset is not Imageable)
        if (GetKind(prim) == Kind::Other && (prim.IsA<UsdGeomImageable>() || prim.IsA<UsdGeomSubset>()))
        {
            // use the same purpose as the reader
            UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(
                &m_bindingsCache, &m_collectionQueryCache, UsdShadeTokens->full);
            if (material)
                links.push_back({material.GetPath(), "material:binding"});
        }
    }

    bool IsRoot(const UsdPrim& prim) const
    {
        switch (GetKind(prim))
        {
            case Kind::Other:
                // a procedural does not load the render settings
                return !(m_isProcedural && (prim.IsA<UsdRenderSettings>() || prim.GetTypeName() == TfToken("ArnoldOptions")));
            case Kind::Light:
                return !m_flags.ignoreLights;
            default:
                return false;
        }
    }

    void CollectUsedPrims()
    {
        std::vector<SdfPath> stack;
        for (const UsdPrim& prim : UsdPrimRange::Stage(m_stage, UsdTraverseInstanceProxies()))
        {
            if (IsRoot(prim) && m_used.insert(prim.GetPath()).second)
                stack.push_back(prim.GetPath());
        }

        std::vector<Link> links; // reused for all prims
        while (!stack.empty())
        {
            SdfPath path = stack.back();
            stack.pop_back();
            UsdPrim prim = m_stage->GetPrimAtPath(path);
            if (!prim)
                continue;

            links.clear();
            GetLinks(prim, links);
            for (const Link& link : links)
            {
                UsdPrim input = m_stage->GetPrimAtPath(link.input);
                if (!input || IsIgnoredLink(prim, link.param, input))
                    continue;
                if (m_used.insert(link.input).second)
                    stack.push_back(link.input);
            }
        }
    }

    UsdStageRefPtr m_stage;
    ArnoldIgnoreFlags m_flags;
    bool m_isProcedural;

    bool m_built = false;
    mutable bool m_nodeTypesBuilt = false;
    mutable std::unordered_map<std::string, int> m_nodeTypes;
    std::unordered_set<SdfPath, SdfPath::Hash> m_used;
    UsdShadeMaterialBindingAPI::BindingsCache m_bindingsCache;
    UsdShadeMaterialBindingAPI::CollectionQueryCache m_collectionQueryCache;
};

// Use UsdUtilsComputeAllDependencies and compare the dependencies found by USD
// This might return more dependencies than needed
#if USE_COMPUTE_ALL_DEPENDENCIES
/**
 * Collects dependencies using standard USD API.
 *
 * This function returns only resolved paths, but can not tell
 * how and where these files are referenced in the scene.
 */
inline void ComputeAllDependencies(UsdStageRefPtr& stage, std::vector<std::string>& dependencies)
{
    // collect all asset dependencies (layers, references, payloads, unresolved) for a USD file
    // prepare containers for outputs
    std::vector<SdfLayerRefPtr> layerDeps;
    std::vector<std::string> assetDeps;
    std::vector<std::string> unresolvedDeps;

    // read dependencies
    std::string rootLayerPath = stage->GetRootLayer()->GetIdentifier();
    SdfAssetPath rootLayerAssetPath(rootLayerPath);
    bool ok = UsdUtilsComputeAllDependencies(
        rootLayerAssetPath,
        &layerDeps,
        &assetDeps,
        &unresolvedDeps);

    if (!ok)
    {
        AiMsgWarning("Could not resolve dependencies via UsdUtilsComputeAllDependencies");
        return;
    }

    // layer dependencies (opened as layers)
    for (auto const &layerPtr : layerDeps)
    {
        const std::string& layerPath = layerPtr->GetIdentifier();
        // ignore the root layer
        if (layerPath != rootLayerPath)
            dependencies.push_back(layerPath);
    }
    // other asset dependencies (references, payloads, clips, etc)
    for (const std::string& path : assetDeps)
        dependencies.push_back(path);

    /* - we don't care about unresolved dependencies for now
    // unresolved asset paths (could not resolve)
    for (const std::string& unresolvedPath : unresolvedDeps)
        dependencies.push_back(unresolvedPath);
    */
}

inline std::string NormalizePath(const std::string path)
{
#ifdef WIN32
    std::string normalizedPath = path;
    std::replace(normalizedPath.begin(), normalizedPath.end(), '\\', '/');
    std::transform(normalizedPath.begin(), normalizedPath.end(), normalizedPath.begin(), [](unsigned char c) { return (unsigned char)std::tolower(c); });
    return normalizedPath;
#else
    return path;
#endif
}

inline void AddMissedDependencies(UsdStageRefPtr& stage, const std::vector<USDDependency>& dependencies, std::vector<AtAsset*>& assets)
{
    std::unordered_set<std::string> foundDependencies;
    for (const USDDependency& dep : dependencies)
        foundDependencies.insert(NormalizePath(dep.resolvedPath));

    std::vector<std::string> stageDependencies;
    ComputeAllDependencies(stage, stageDependencies);

    int numAdditionalDependencies = 0;
    for (const std::string& resolvedPath : stageDependencies)
    {
        if (!foundDependencies.count(NormalizePath(resolvedPath)))
        {
            AiMsgDebug("[usd] additional dependency: %s", resolvedPath.c_str());

            // add the dependency to the asset list
            AtAsset* asset = AiAsset(resolvedPath.c_str(), AtFileType::Custom);
            assets.push_back(asset);

            ++numAdditionalDependencies;
        }
    }

    if (numAdditionalDependencies)
        AiMsgDebug("[usd] %d additional dependencies found", numAdditionalDependencies);
}
#endif // USE_COMPUTE_ALL_DEPENDENCIES

/**
 * Reads the Arnold ignore flags (ignore_*) from the render settings prim, from the primvars:arnold:,
 * arnold: and arnold:global: namespaces.
 */
ArnoldIgnoreFlags ReadArnoldIgnoreFlags(UsdStageRefPtr stage)
{
    ArnoldIgnoreFlags flags;
    if (!stage)
        return flags;

    std::string optionsPath = FindRenderSettingsPath(stage);
    if (optionsPath.empty())
        return flags;
    UsdPrim options = stage->GetPrimAtPath(SdfPath(optionsPath));
    if (!options)
        return flags;

    // The options are read from these namespaces, in this order. A value authored in a later
    // namespace overrides the earlier ones, as when the render settings are translated
    // (see ChooseRenderSettings/ReadRenderSettings in rendersettings_utils.cpp).
    static const char* namespaces[] = {"primvars:arnold:", "arnold:", "arnold:global:"};
    auto readFlag = [&options](const char* name, bool& value) {
        for (const char* ns : namespaces)
        {
            UsdAttribute attr = options.GetAttribute(TfToken(std::string(ns) + name));
            bool authored = false;
            if (attr && attr.Get(&authored))
                value = authored;
        }
    };

    readFlag("ignore_textures", flags.ignoreTextures);
    readFlag("ignore_shaders", flags.ignoreShaders);
    readFlag("ignore_lights", flags.ignoreLights);
    readFlag("ignore_imagers", flags.ignoreImagers);
    readFlag("ignore_operators", flags.ignoreOperators);
    readFlag("ignore_bump", flags.ignoreBump);
    readFlag("ignore_displacement", flags.ignoreDisplacement);
    return flags;
}

inline void LogDependency(const USDDependency& dep, const char* msg)
{
    std::string src = GetNodeNameFromDependency(dep);        
    if (dep.type == USDDependency::Type::Attribute && !dep.attribute.IsEmpty())
        src = dep.attribute.GetString();
    AiMsgDebug("[usd] %s: %s (ref: %s, type: %s, src: %s, layer: %s)",
               msg, !dep.resolvedPath.empty() ? dep.resolvedPath.c_str() : dep.authoredPath.c_str(),
               dep.authoredPath.c_str(), USDDependency::GetTypeName(dep.type).c_str(), !src.empty() ? src.c_str() : "", 
               dep.layer->GetIdentifier().c_str());
}

/**
 * Removes the dependencies that are not used to render with the given ignore flags
 * from the list. See UsdNodeGraph.
 */
inline void FilterUnusedDependencies(const UsdStageRefPtr& stage, const ArnoldIgnoreFlags& ignoreFlags,
                                     bool isProcedural, std::vector<USDDependency>& dependencies)
{
    UsdNodeGraph graph(stage, ignoreFlags, isProcedural);
    UsdPrimMap usdPrimMap;
    CreateUsdPrimMap(stage, usdPrimMap);

    std::vector<USDDependency> filtered;
    std::copy_if(dependencies.begin(), dependencies.end(), std::back_inserter(filtered),
        [&](const USDDependency& dep) {
            // the image files of OSL shaders are textures
            if (ignoreFlags.ignoreTextures && dep.isTexture)
            {
                LogDependency(dep, "skip dependency because it is unused or ignored");
                return false;
            }

            // the textures of lights are translated to image nodes
            if (ignoreFlags.ignoreTextures && dep.type == USDDependency::Type::Attribute
                && dep.attribute.GetName() == "inputs:texture:file"
                && (dep.primTypeName == TfToken("DomeLight") || dep.primTypeName == TfToken("RectLight")))
            {
                LogDependency(dep, "skip dependency because it is unused or ignored");
                return false;
            }

            // only the assets of attributes are filtered. The composition arcs (references, payloads, clips)
            // and the sublayers are always kept, the stage composes them whether or not the prim is rendered.
            if (dep.type != USDDependency::Type::Attribute)
                return true;

            // dependencies that are not authored on a prim are always kept
            if (!dep.layer || dep.primPath.IsEmpty())
                return true;

            // the dependency is skipped only if all the prims it contributes to are unused nodes
            SdfPrimSpecHandle primSpec = dep.layer->GetPrimAtPath(dep.primPath);
            if (!primSpec)
                return true;
            std::vector<UsdPrim> usdPrims = FindUsdPrims(primSpec, usdPrimMap);
            if (usdPrims.empty())
                return true;
            for (const UsdPrim& usdPrim : usdPrims)
            {
                if (!graph.IsGraphNode(usdPrim) || graph.IsUsed(usdPrim.GetPath()))
                    return true;
            }

            LogDependency(dep, "skip dependency because it is unused or ignored");
            return false;
        });
    dependencies = std::move(filtered);
}

/**
 * Returns all assets found in the given USD scene.
 * 
 * The function collects all dependencies 
 * and converts them to Arnold assets.
 */
bool CollectSceneAssets(const std::string& filename, const CollectSceneAssetsSettings& settings,
                        std::vector<AtAsset*>& assets)
{
    // open the scene file
    UsdStageRefPtr stage = UsdStage::Open(filename);

    if (!stage)
    {
        AiMsgError("Failed to open stage: %s", filename.c_str());
        return false;
    }

    // NOTE We need an open Arnold session to be able
    // to collect assets from OSL shaders,
    // or filter dependencies by node entry type (ignore_shaders).
    ArnoldSession arnoldSession;

    // collect dependencies from the USD scene
    std::vector<USDDependency> dependencies = CollectDependencies(stage);

    // if the scene is loaded as a procedural, we need to ignore the render settings
    // only cameras, lights, shapes, shaders and operators are permitted
    if (settings.isProcedural)
    {
        std::vector<USDDependency> filtered;
        std::copy_if(dependencies.begin(), dependencies.end(), std::back_inserter(filtered),
            [](const USDDependency& dep) {
                return dep.primTypeName != TfToken("RenderSettings");
            });
        dependencies = std::move(filtered);
    }

    // skip the dependencies that are not used, according to the ignore flags
    // NOTE A procedural gets the flags of the main scene in the settings,
    // otherwise they are authored in the render settings of the scene.
    if (settings.ignoreUnused)
    {
        ArnoldIgnoreFlags ignoreFlags = settings.isProcedural ? settings.ignoreFlags : ReadArnoldIgnoreFlags(stage);
        FilterUnusedDependencies(stage, ignoreFlags, settings.isProcedural, dependencies);
    }

    // log dependencies
    for (const USDDependency& dep : dependencies)
        LogDependency(dep, "scene dependency");

    // convert dependencies to assets
    for (const USDDependency& dep : dependencies)
    {
        if (dep.authoredPath.empty())
            continue;

        std::string resolvedPath = dep.resolvedPath;
        // if could not resolve the path, then use the scene reference
        // potentially these are paths that can be resolved by Arnold, like UDIM textures
        if (resolvedPath.empty())
            resolvedPath = dep.authoredPath;

        // add the dependency to the asset list
        AtAsset* asset = AiAsset(resolvedPath.c_str(), GetArnoldFileTypeFromDependency(dep));
        AiAssetSetIgnoreMissing(asset, GetIgnoreMissingFromDependency(dep));
        AiAssetAddReference(asset, StdToAtString(dep.authoredPath),
            StdToAtString(GetNodeNameFromDependency(dep)),
            StdToAtString(GetNodeParameterFromDependency(dep)));
        assets.push_back(asset);
    }
#if USE_COMPUTE_ALL_DEPENDENCIES
    // look for missed dependencies
    if (!isProcedural)
    {
        AddMissedDependencies(stage, dependencies, assets);
    }
#endif
    return true;
}

PXR_NAMESPACE_CLOSE_SCOPE

#endif // Asset API

