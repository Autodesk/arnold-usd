//
// SPDX-License-Identifier: Apache-2.0
//

#pragma once
#include <string>
#include <vector>

#include <pxr/pxr.h>
#include <pxr/usd/usd/stage.h>
#include <ai.h>
#include "timesettings.h"
#include "api_adapter.h"
#include "procedural_reader.h"

// TODO: get rid of that and mode the code in the render_option.h

PXR_NAMESPACE_OPEN_SCOPE

struct ArnoldAOVTypes {
    const char *outputString;
    const AtString aovWrite;
    const AtString userData;
    bool isHalf;

    ArnoldAOVTypes(const char *_outputString, const AtString &_aovWrite, const AtString &_userData, bool _isHalf)
        : outputString(_outputString), aovWrite(_aovWrite), userData(_userData), isHalf(_isHalf)
    {
    }
};

ArnoldAOVTypes GetArnoldTypesFromFormatToken(const TfToken& type);

/// Finds the path of the primitive holding the render settings / Arnold options, without modifying anything.
/// The renderSettingsPrimPath stage metadata is used first, then "/options", then (if searchStage is true)
/// the first RenderSettings primitive under "/Render" or, if there's no "/Render", the first
/// RenderSettings / ArnoldOptions primitive in the stage. Returns an empty string if nothing was found.
std::string FindRenderSettingsPath(UsdStageRefPtr stage, bool searchStage=true);
void ChooseRenderSettings(UsdStageRefPtr stage, std::string &renderSettingsPath, TimeSettings &_time, UsdPrim *rootPrimPtr=nullptr);
AtNode* ReadRenderSettings(const UsdPrim &renderSettingsPrim, ArnoldAPIAdapter &context, ProceduralReader *reader, const TimeSettings &time, AtUniverse *universe, SdfPath& camera);
// Sets the string user data "up_axis" on the options node if the stage up axis is Z. This is meant for the main scene
// only, the callers must skip it when the stage is read by a procedural, as the options belong to the host scene.
void ReadStageUpAxis(const UsdStageRefPtr &stage, AtUniverse *universe);
void ComputeMotionRange(UsdStageRefPtr _stage, const UsdPrim &options,  TimeSettings &_time);
void ComputeUsdLuxVersion(UsdStageRefPtr _stage, const UsdPrim &options,  TimeSettings &_time, const AtUniverse *universe);
void SetArnoldDefaultOptions(AtUniverse *universe);
void SetRegion(AtNode* options, const GfVec4f& windowNDC, const GfVec2i& resolution);

// Compression applying to layer #index of an exr driver, based on what is currently set on the
// node (i.e. the RenderProduct-level value, if any), following arnold's own positional rule:
// element #index, else element 0, else "zip".
std::string GetDriverCompressionFallback(const AtNode *driver, size_t index);

// Set the positional per-layer compression array on a driver_exr node, gathered from the
// arnold:driver_exr:compression attribute of each RenderVar. RenderVars use the fully qualified
// name, rather than the arnold:{parameter} of the other per-RenderVar settings, because
// compression is also a RenderProduct-level parameter.
// compressions must be index-aligned with the outputs of this driver, and empty entries fall back
// to GetDriverCompressionFallback. Does nothing if no entry was authored, so callers reusing their
// driver nodes across updates need to reset the parameter beforehand, see
// HdArnoldRenderPass::_Execute.
void SetDriverExrCompressions(AtNode *driver, const std::vector<std::string> &compressions);

// Color manager helper functions
AtNode* GetOrCreateColorManager(const UsdPrim &renderSettingsPrim, ArnoldAPIAdapter &context, 
                                 const TimeSettings &time, AtNode *options);
void SetupColorManagerColorSpaces(AtNode *colorManager, const UsdPrim &renderSettingsPrim, 
                                   ArnoldAPIAdapter &context, const TimeSettings &time);

PXR_NAMESPACE_CLOSE_SCOPE