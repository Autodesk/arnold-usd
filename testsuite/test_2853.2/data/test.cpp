// Interactive edits of the arnold light group primvars (primvars:arnold:use_light_group / primvars:arnold:light_group)
// on the prototype of a point instancer linked to a light with UsdLux. Adding and removing the primvars applies the
// light linking of the instances again (#2853). See interactive_usd_test.h.
#include <interactive_usd_test.h>

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdLux/distantLight.h>
#include <pxr/usd/usdLux/lightAPI.h>

using namespace interactive_usd_test;

namespace {

const SdfPath kInstancer("/World/instancer");
const SdfPath kPrototype("/World/instancer/Prototypes/sphere");
const SdfPath kRedLight("/World/red_light");
const SdfPath kGreenLight("/World/green_light");
const SdfPath kBlueLight("/World/blue_light");

// Links the light to the given prims only, with its UsdLux light link collection
void SetLinks(const UsdStageRefPtr& stage, const SdfPath& light, const SdfPathVector& prims)
{
    UsdCollectionAPI collection = UsdLuxLightAPI(stage->GetPrimAtPath(light)).GetLightLinkCollectionAPI();
    collection.CreateIncludeRootAttr().Set(false);
    collection.CreateIncludesRel().SetTargets(prims);
}

// Links the shape to the given lights only, with its arnold light group
void SetArnoldLightGroup(const UsdStageRefPtr& stage, const SdfPath& shape, const std::vector<std::string>& lights)
{
    UsdGeomPrimvarsAPI primvars(stage->GetPrimAtPath(shape));
    primvars.CreatePrimvar(TfToken("arnold:use_light_group"), SdfValueTypeNames->Bool, UsdGeomTokens->constant)
        .Set(true);
    primvars.CreatePrimvar(TfToken("arnold:light_group"), SdfValueTypeNames->StringArray, UsdGeomTokens->constant)
        .Set(VtStringArray(lights.begin(), lights.end()));
}

void RemoveArnoldLightGroup(const UsdStageRefPtr& stage, const SdfPath& shape)
{
    UsdPrim prim = stage->GetPrimAtPath(shape);
    prim.RemoveProperty(TfToken("primvars:arnold:use_light_group"));
    prim.RemoveProperty(TfToken("primvars:arnold:light_group"));
}

void DefineColoredLight(const UsdStageRefPtr& stage, const SdfPath& path, const GfVec3f& color)
{
    DefineDistantLight(stage, path);
    UsdLuxDistantLight::Get(stage, path).CreateColorAttr().Set(color);
}

} // namespace

INTERACTIVE_USD_TEST_MAIN()
{
    const GfVec2f left = ScreenPosition(GfVec3d(-1.8, 0, 0));
    const GfVec2f right = ScreenPosition(GfVec3d(1.8, 0, 0));
    const GfVec2f center = ScreenPosition(GfVec3d(0, 0, 0));
    const std::string green = kGreenLight.GetString();

    Scenario scenario;
    scenario.createStage = [&]() {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        UsdGeomXform::Define(stage, SdfPath("/World"));
        DefineCamera(stage, scenario.camera, GfVec3d(0, 0, 6));
        DefinePreviewMaterial(stage, SdfPath("/World/materials/grey"), GfVec3f(0.5f, 0.5f, 0.5f));
        // Three instances of a grey sphere. USD can only link the point instancer, so they share their light links.
        UsdGeomPointInstancer instancer = UsdGeomPointInstancer::Define(stage, kInstancer);
        UsdGeomSphere::Define(stage, kPrototype).CreateRadiusAttr().Set(0.8);
        BindMaterial(stage, kPrototype, UsdShadeMaterial::Get(stage, SdfPath("/World/materials/grey")));
        instancer.CreatePrototypesRel().SetTargets({kPrototype});
        instancer.CreatePositionsAttr().Set(
            VtVec3fArray{GfVec3f(-1.8f, 0.f, 0.f), GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.8f, 0.f, 0.f)});
        instancer.CreateProtoIndicesAttr().Set(VtIntArray{0, 0, 0});
        DefineColoredLight(stage, kRedLight, GfVec3f(1.f, 0.f, 0.f));
        DefineColoredLight(stage, kGreenLight, GfVec3f(0.f, 1.f, 0.f));
        DefineColoredLight(stage, kBlueLight, GfVec3f(0.f, 0.f, 1.f));
        // Only the red light lights the instances with UsdLux
        SetLinks(stage, kRedLight, {kInstancer});
        SetLinks(stage, kGreenLight, {});
        SetLinks(stage, kBlueLight, {});
        return stage;
    };

    // The legacy reader doesn't apply the edits of the arnold light group primvars of the prototype: the instances
    // keep the light linking of the initial render.
    const std::vector<KnownIssue> legacyIssue = {{ProceduralLegacyReader,
        "the legacy reader doesn't apply the edits of the arnold light group primvars of a point instancer prototype"}};
    auto expectAll = [&](Color color) {
        return AllOf({ExpectColor(color, left), ExpectColor(color, center), ExpectColor(color, right)});
    };
    scenario.steps = {
        {"initial render, the instances lit by the red light, linked to the point instancer", nullptr,
            expectAll(Color::Red)},
        {"an arnold light group with the green light on the prototype, taking precedence over the UsdLux links",
            [&](const UsdStageRefPtr& stage) { SetArnoldLightGroup(stage, kPrototype, {green}); },
            expectAll(Color::Green), legacyIssue},
        {"the arnold light group primvars of the prototype removed, the UsdLux links apply again",
            [](const UsdStageRefPtr& stage) { RemoveArnoldLightGroup(stage, kPrototype); }, expectAll(Color::Red)},
        {"the arnold light group with the green light added again to the prototype",
            [&](const UsdStageRefPtr& stage) { SetArnoldLightGroup(stage, kPrototype, {green}); },
            expectAll(Color::Green), legacyIssue},
        {"UsdLux collections edited, the blue light lighting the point instancer, which the arnold light group ignores",
            [](const UsdStageRefPtr& stage) {
                SetLinks(stage, kRedLight, {});
                SetLinks(stage, kBlueLight, {kInstancer});
            },
            expectAll(Color::Green), legacyIssue},
        {"the arnold light group primvars of the prototype removed, the edited UsdLux links apply",
            [](const UsdStageRefPtr& stage) { RemoveArnoldLightGroup(stage, kPrototype); }, expectAll(Color::Blue),
            legacyIssue},
    };
    // The reference image is the render with the arnold light group of the prototype
    scenario.referenceStep = 1;
    return Run(scenario);
}
