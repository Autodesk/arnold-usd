// Interactive edits of a mesh light with the MeshLightAPI: its light:materialSyncMode, the emission of its material
// and its light color and intensity. A cube is the only light, in front of a grey wall, so that the color of the wall
// tells the color of the light. See interactive_usd_test.h.
#include <interactive_usd_test.h>

#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/meshLightAPI.h>
#include <pxr/usd/usdLux/tokens.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>

#include <cstdio>

using namespace interactive_usd_test;

namespace {

const SdfPath cubePath("/World/cube");
const SdfPath wallPath("/World/wall");
const SdfPath emissionPath("/World/materials/emission");
const SdfPath emissionShaderPath("/World/materials/emission/surface");

void DefineMesh(const UsdStageRefPtr& stage, const SdfPath& path, const VtVec3fArray& points, const VtIntArray& counts,
    const VtIntArray& indices)
{
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, path);
    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(counts);
    mesh.CreateFaceVertexIndicesAttr().Set(indices);
    mesh.CreateSubdivisionSchemeAttr().Set(TfToken("none"));
}

// An arnold standard_surface, only emissive. Not a MaterialX one, unknown to Hydra 1 in the test program.
UsdShadeMaterial DefineEmissionMaterial(const UsdStageRefPtr& stage, const GfVec3f& emissionColor)
{
    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, emissionPath);
    UsdShadeShader shader = UsdShadeShader::Define(stage, emissionShaderPath);
    shader.SetShaderId(TfToken("arnold:standard_surface"));
    shader.CreateInput(TfToken("base"), SdfValueTypeNames->Float).Set(0.f);
    shader.CreateInput(TfToken("specular"), SdfValueTypeNames->Float).Set(0.f);
    shader.CreateInput(TfToken("emission"), SdfValueTypeNames->Float).Set(1.f);
    shader.CreateInput(TfToken("emission_color"), SdfValueTypeNames->Color3f).Set(emissionColor);
    material.CreateSurfaceOutput(TfToken("arnold"))
        .ConnectToSource(shader.CreateOutput(TfToken("surface"), SdfValueTypeNames->Token));
    return material;
}

void SetMode(const UsdStageRefPtr& stage, const TfToken& mode)
{
    UsdLuxLightAPI(stage->GetPrimAtPath(cubePath)).GetMaterialSyncModeAttr().Set(mode);
}

// Checks the average color at a position, with a description of the expected color
Check ExpectRgb(const char* what, GfVec2f position, std::function<bool(const GfVec4f&)> isExpected)
{
    return [=](const Image& image) {
        const GfVec4f c = image.Average(position[0], position[1], 4);
        if (isExpected(c))
            return std::string();
        char message[256];
        std::snprintf(message, sizeof(message), "%s, got (%g, %g, %g)", what, c[0], c[1], c[2]);
        return std::string(message);
    };
}

} // namespace

INTERACTIVE_USD_TEST_MAIN()
{
    const GfVec2f cube = ScreenPosition(GfVec3d(0, 0, 0.5));
    const GfVec2f wall = ScreenPosition(GfVec3d(1.6, 0, -1.5));

    Scenario scenario;
    scenario.createStage = [&]() {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        UsdGeomXform::Define(stage, SdfPath("/World"));
        DefineCamera(stage, scenario.camera, GfVec3d(0, 0, 6));
        DefineMesh(stage, cubePath,
            {{-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 0.5f},
             {-0.5f, 0.5f, -0.5f}, {0.5f, 0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}},
            {4, 4, 4, 4, 4, 4}, {0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4});
        UsdPrim cubePrim = stage->GetPrimAtPath(cubePath);
        UsdLuxMeshLightAPI::Apply(cubePrim);
        UsdLuxLightAPI light(cubePrim);
        light.CreateColorAttr().Set(GfVec3f(0, 1, 0));
        light.CreateIntensityAttr().Set(5.f);
        light.CreateMaterialSyncModeAttr().Set(UsdLuxTokens->independent);
        UsdShadeMaterialBindingAPI::Apply(cubePrim).Bind(DefineEmissionMaterial(stage, GfVec3f(1, 0, 0)));
        DefineMesh(stage, wallPath, {{-5, -4, -1.5f}, {5, -4, -1.5f}, {5, 4, -1.5f}, {-5, 4, -1.5f}}, {4}, {0, 1, 2, 3});
        BindMaterial(stage, wallPath, DefinePreviewMaterial(stage, SdfPath("/World/materials/wall"), GfVec3f(0.8f)));
        return stage;
    };

    // The procedural renders without GI: the wall only gets the light, the render delegate adds the emission of the
    // cube. The checks are about the light, they pass with or without the emission.
    const float lit = 0.002f;
    const std::vector<KnownIssue> modeIssue = {{ProceduralHydra1 | DelegateHydra1,
        "with Hydra 1, editing only light:materialSyncMode doesn't update the mesh light"}};
    scenario.steps = {
        {"independent: the cube shows its red material, the light is green", nullptr,
            AllOf({ExpectColor(Color::Red, cube),
                ExpectRgb("a green light", wall, [=](const GfVec4f& c) { return c[1] > lit; })})},
        {"noMaterialResponse: the cube shows the green light, which is the only light on the wall",
            [](const UsdStageRefPtr& stage) { SetMode(stage, UsdLuxTokens->noMaterialResponse); },
            AllOf({ExpectColor(Color::Green, cube),
                ExpectRgb("only a green light", wall, [=](const GfVec4f& c) { return c[1] > lit && c[0] < 0.1f * c[1]; })}),
            modeIssue},
        {"materialGlowTintsLight: the cube shows its red material, the light is green tinted by red, black",
            [](const UsdStageRefPtr& stage) { SetMode(stage, UsdLuxTokens->materialGlowTintsLight); },
            AllOf({ExpectColor(Color::Red, cube),
                ExpectRgb("a black light", wall, [=](const GfVec4f& c) { return c[1] < lit && c[2] < lit; })}),
            modeIssue},
        {"yellow emission: the light is green tinted by yellow, green",
            [](const UsdStageRefPtr& stage) {
                UsdShadeShader::Get(stage, emissionShaderPath)
                    .GetInput(TfToken("emission_color"))
                    .Set(GfVec3f(1, 1, 0));
            },
            ExpectRgb("a green light", wall, [=](const GfVec4f& c) { return c[1] > lit && c[1] > 1.5f * c[0]; }),
            {{ProceduralLegacyReader, "the legacy reader doesn't read the mesh light again when its material changes"}}},
        {"blue light: tinted by yellow, it is black",
            [](const UsdStageRefPtr& stage) {
                UsdLuxLightAPI(stage->GetPrimAtPath(cubePath)).GetColorAttr().Set(GfVec3f(0, 0, 1));
            },
            ExpectRgb("a black light", wall, [=](const GfVec4f& c) { return c[1] < 1.3f * c[0] + lit && c[2] < lit; })},
        {"independent again: the light is blue",
            [](const UsdStageRefPtr& stage) { SetMode(stage, UsdLuxTokens->independent); },
            ExpectRgb("a blue light", wall, [=](const GfVec4f& c) { return c[2] > lit; }), modeIssue},
        {"noMaterialResponse and a higher intensity: the cube shows the blue light, the only light on the wall",
            [](const UsdStageRefPtr& stage) {
                SetMode(stage, UsdLuxTokens->noMaterialResponse);
                UsdLuxLightAPI(stage->GetPrimAtPath(cubePath)).GetIntensityAttr().Set(10.f);
            },
            AllOf({ExpectColor(Color::Blue, cube),
                ExpectRgb("only a blue light", wall,
                    [=](const GfVec4f& c) { return c[2] > lit && c[0] < 0.1f * c[2] && c[1] < 0.1f * c[2]; })})},
    };
    return Run(scenario);
}
