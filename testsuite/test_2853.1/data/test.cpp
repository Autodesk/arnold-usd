// Interactive edits of the arnold light group primvars (primvars:arnold:use_light_group / primvars:arnold:light_group)
// on the prototype of native instances, each instance being linked to a different light with UsdLux. The arnold light
// group of the prototype takes precedence over the per-instance light linking (#2853). See interactive_usd_test.h.
#include <interactive_usd_test.h>

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/references.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/sphere.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdLux/distantLight.h>
#include <pxr/usd/usdLux/lightAPI.h>

using namespace interactive_usd_test;

namespace {

const SdfPath kPrototype("/Prototype");
const SdfPath kPrototypeGeo("/Prototype/geo");
const SdfPath kLeft("/World/instances/left");
const SdfPath kCenter("/World/instances/center");
const SdfPath kRight("/World/instances/right");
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

// Links the shape to the given lights only, with its arnold light (or shadow) group
void SetArnoldGroup(
    const UsdStageRefPtr& stage, const SdfPath& shape, const std::vector<std::string>& lights, bool shadow = false)
{
    UsdGeomPrimvarsAPI primvars(stage->GetPrimAtPath(shape));
    primvars
        .CreatePrimvar(
            TfToken(shadow ? "arnold:use_shadow_group" : "arnold:use_light_group"), SdfValueTypeNames->Bool,
            UsdGeomTokens->constant)
        .Set(true);
    primvars
        .CreatePrimvar(
            TfToken(shadow ? "arnold:shadow_group" : "arnold:light_group"), SdfValueTypeNames->StringArray,
            UsdGeomTokens->constant)
        .Set(VtStringArray(lights.begin(), lights.end()));
}

void RemoveArnoldGroup(const UsdStageRefPtr& stage, const SdfPath& shape, bool shadow = false)
{
    UsdPrim prim = stage->GetPrimAtPath(shape);
    prim.RemoveProperty(TfToken(shadow ? "primvars:arnold:use_shadow_group" : "primvars:arnold:use_light_group"));
    prim.RemoveProperty(TfToken(shadow ? "primvars:arnold:shadow_group" : "primvars:arnold:light_group"));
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
    const std::string red = kRedLight.GetString();
    const std::string green = kGreenLight.GetString();
    const std::string blue = kBlueLight.GetString();

    Scenario scenario;
    scenario.createStage = [&]() {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        UsdGeomXform::Define(stage, SdfPath("/World"));
        DefineCamera(stage, scenario.camera, GfVec3d(0, 0, 6));
        DefinePreviewMaterial(stage, SdfPath("/World/materials/grey"), GfVec3f(0.5f, 0.5f, 0.5f));
        // Three native instances of a grey sphere, the prototype being a class so that it isn't rendered itself
        stage->CreateClassPrim(kPrototype);
        UsdGeomSphere::Define(stage, kPrototypeGeo).CreateRadiusAttr().Set(0.8);
        BindMaterial(stage, kPrototypeGeo, UsdShadeMaterial::Get(stage, SdfPath("/World/materials/grey")));
        UsdGeomXform::Define(stage, SdfPath("/World/instances"));
        for (const auto& instance : {std::make_pair(kLeft, -1.8), std::make_pair(kCenter, 0.0),
                                     std::make_pair(kRight, 1.8)}) {
            UsdPrim prim = UsdGeomXform::Define(stage, instance.first).GetPrim();
            prim.GetReferences().AddInternalReference(kPrototype);
            prim.SetInstanceable(true);
            SetTranslate(stage, instance.first, GfVec3d(instance.second, 0, 0));
        }
        DefineColoredLight(stage, kRedLight, GfVec3f(1.f, 0.f, 0.f));
        DefineColoredLight(stage, kGreenLight, GfVec3f(0.f, 1.f, 0.f));
        DefineColoredLight(stage, kBlueLight, GfVec3f(0.f, 0.f, 1.f));
        // Each instance is linked to a different light, so they need per-instance light groups
        SetLinks(stage, kRedLight, {kLeft});
        SetLinks(stage, kGreenLight, {kCenter});
        SetLinks(stage, kBlueLight, {kRight});
        return stage;
    };

    const Check usdLuxLinks =
        AllOf({ExpectColor(Color::Red, left), ExpectColor(Color::Green, center), ExpectColor(Color::Blue, right)});
    scenario.steps = {
        {"initial render, each instance lit by its UsdLux linked light", nullptr, usdLuxLinks},
        {"an arnold light group with the blue light on the prototype, taking precedence over the UsdLux links",
            [&](const UsdStageRefPtr& stage) { SetArnoldGroup(stage, kPrototypeGeo, {blue}); },
            AllOf({ExpectColor(Color::Blue, left), ExpectColor(Color::Blue, center), ExpectColor(Color::Blue, right)})},
        {"the arnold light group of the prototype changed to the green light",
            [&](const UsdStageRefPtr& stage) { SetArnoldGroup(stage, kPrototypeGeo, {green}); },
            AllOf({ExpectColor(Color::Green, left), ExpectColor(Color::Green, center),
                   ExpectColor(Color::Green, right)})},
        {"UsdLux collections edited, the red light lighting the center instance, which the arnold light group ignores",
            [](const UsdStageRefPtr& stage) {
                SetLinks(stage, kRedLight, {kCenter});
                SetLinks(stage, kGreenLight, {kLeft});
            },
            AllOf({ExpectColor(Color::Green, left), ExpectColor(Color::Green, center),
                   ExpectColor(Color::Green, right)})},
        {"the arnold light group primvars of the prototype removed, the per-instance UsdLux links apply again",
            [](const UsdStageRefPtr& stage) { RemoveArnoldGroup(stage, kPrototypeGeo); },
            AllOf({ExpectColor(Color::Green, left), ExpectColor(Color::Red, center), ExpectColor(Color::Blue, right)})},
        {"UsdLux collections restored",
            [](const UsdStageRefPtr& stage) {
                SetLinks(stage, kRedLight, {kLeft});
                SetLinks(stage, kGreenLight, {kCenter});
            },
            usdLuxLinks},
        {"an arnold shadow group on the prototype, the per-instance UsdLux light links still apply",
            [&](const UsdStageRefPtr& stage) { SetArnoldGroup(stage, kPrototypeGeo, {red}, true); }, usdLuxLinks},
        {"the arnold shadow group primvars of the prototype removed",
            [](const UsdStageRefPtr& stage) { RemoveArnoldGroup(stage, kPrototypeGeo, true); }, usdLuxLinks},
    };
    // The reference image is the render with the arnold light group of the prototype
    scenario.referenceStep = 2;
    // As in test_2343.5, the legacy reader doesn't update native instances when their prototype changes. test_2853
    // covers its arnold light groups on native instances.
    scenario.skippedModes = {{ProceduralLegacyReader,
        "this test covers the hydra code paths, the legacy reader doesn't update native instances when their "
        "prototype changes"}};
    return Run(scenario);
}
