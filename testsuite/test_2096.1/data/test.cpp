// Interactive edits of primvars:arnold:subdiv_iterations inherited by native instances (#2096). The instances must be
// subdivided like the non-instanced cube, and follow the edits of the inherited primvar and of the prototype's own one.
// See interactive_usd_test.h.
#include <interactive_usd_test.h>

#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/inherits.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xform.h>

using namespace interactive_usd_test;

namespace {

const SdfPath kProto("/Proto");
const SdfPath kProtoCube("/Proto/cube");
const SdfPath kGroup("/World/group");
const TfToken kSubdivIterations("arnold:subdiv_iterations");
// The x position of the non-instanced cube, then of the two instances
const double kCubes[] = {-1.5, 0, 1.5};

void SetSubdivIterations(const UsdStageRefPtr& stage, const SdfPath& path, int iterations)
{
    UsdGeomPrimvarsAPI(stage->GetPrimAtPath(path))
        .CreatePrimvar(kSubdivIterations, SdfValueTypeNames->Int, UsdGeomTokens->constant)
        .Set(iterations);
}

void RemoveSubdivIterations(const UsdStageRefPtr& stage, const SdfPath& path)
{
    UsdGeomPrimvarsAPI(stage->GetPrimAtPath(path)).RemovePrimvar(kSubdivIterations);
}

// The corners of the front face of a cube that isn't subdivided are rendered, lit or not: the smoothed normals of the
// cube corners can face away from the light.
Check ExpectOpaque(const GfVec2f& position)
{
    return [position](const Image& image) -> std::string {
        const GfVec4f color = image.Average(position[0], position[1]);
        if (color[3] > 0.9f)
            return {};
        return TfStringPrintf("expected an opaque surface at (%.2f, %.2f), got an alpha of %.4f", position[0],
            position[1], color[3]);
    };
}

} // namespace

INTERACTIVE_USD_TEST_MAIN()
{
    // The center of the front face of each cube is rendered whether it is subdivided or not, a point close to the corner
    // of the front face only when the cube isn't subdivided. The outer corner is checked, the camera sees the inner
    // side of the cubes that aren't in the center.
    auto cubeChecks = [](bool subdivided) {
        std::vector<Check> checks;
        for (const double x : kCubes) {
            const double corner = x < 0 ? x - 0.38 : x + 0.38;
            checks.push_back(ExpectColor(Color::Grey, ScreenPosition(GfVec3d(x, 0, 0.5))));
            checks.push_back(
                subdivided ? ExpectColor(Color::Empty, ScreenPosition(GfVec3d(corner, 0.38, 0.5)))
                           : ExpectOpaque(ScreenPosition(GfVec3d(corner, 0.38, 0.5))));
        }
        return AllOf(checks);
    };
    const Check subdivided = cubeChecks(true);
    const Check notSubdivided = cubeChecks(false);
    // A mesh whose subdiv_iterations went to 0 keeps no subdivision when they are set again, see the README
    const std::vector<KnownIssue> subdivTypeIssue = {
        {AnyMode, "the subdiv_type of a mesh whose subdiv_iterations were 0 stays none when they are set again"}};

    Scenario scenario;
    scenario.createStage = [&]() {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        UsdGeomXform::Define(stage, SdfPath("/World"));
        DefineCamera(stage, scenario.camera, GfVec3d(0, 0, 6));
        DefineDistantLight(stage, SdfPath("/World/light"));

        // The prototype of the instances, a grey subdivision cube
        stage->CreateClassPrim(kProto);
        UsdGeomMesh cube = UsdGeomMesh::Define(stage, kProtoCube);
        cube.CreateSubdivisionSchemeAttr().Set(UsdGeomTokens->catmullClark);
        cube.CreatePointsAttr().Set(VtVec3fArray{GfVec3f(-0.5f, -0.5f, 0.5f), GfVec3f(0.5f, -0.5f, 0.5f),
            GfVec3f(-0.5f, 0.5f, 0.5f), GfVec3f(0.5f, 0.5f, 0.5f), GfVec3f(-0.5f, 0.5f, -0.5f),
            GfVec3f(0.5f, 0.5f, -0.5f), GfVec3f(-0.5f, -0.5f, -0.5f), GfVec3f(0.5f, -0.5f, -0.5f)});
        cube.CreateFaceVertexCountsAttr().Set(VtIntArray{4, 4, 4, 4, 4, 4});
        cube.CreateFaceVertexIndicesAttr().Set(
            VtIntArray{0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4});
        cube.CreateDisplayColorPrimvar(UsdGeomTokens->constant).Set(VtVec3fArray{GfVec3f(0.5f, 0.5f, 0.5f)});

        // The subdivision iterations, inherited by a non-instanced cube and by two instances of the prototype
        UsdGeomXform::Define(stage, kGroup);
        SetSubdivIterations(stage, kGroup, 3);
        const char* names[] = {"plain", "instance1", "instance2"};
        for (int i = 0; i < 3; ++i) {
            const SdfPath path = kGroup.AppendChild(TfToken(names[i]));
            UsdPrim prim = UsdGeomXform::Define(stage, path).GetPrim();
            prim.GetInherits().AddInherit(kProto);
            prim.SetInstanceable(i > 0);
            SetTranslate(stage, path, GfVec3d(kCubes[i], 0, 0));
        }
        return stage;
    };

    scenario.steps = {
        {"initial render, all the cubes are subdivided", nullptr, subdivided},
        // The primvar of the prototype mesh takes precedence over the inherited one
        {"subdiv_iterations of the prototype mesh set to 0",
            [](const UsdStageRefPtr& stage) { SetSubdivIterations(stage, kProtoCube, 0); }, notSubdivided},
        {"subdiv_iterations of the prototype mesh removed",
            [](const UsdStageRefPtr& stage) { RemoveSubdivIterations(stage, kProtoCube); }, subdivided,
            subdivTypeIssue},
        {"inherited subdiv_iterations removed",
            [](const UsdStageRefPtr& stage) { RemoveSubdivIterations(stage, kGroup); }, notSubdivided},
        {"inherited subdiv_iterations authored again",
            [](const UsdStageRefPtr& stage) { SetSubdivIterations(stage, kGroup, 2); }, subdivided, subdivTypeIssue},
        {"inherited subdiv_iterations set to 0",
            [](const UsdStageRefPtr& stage) { SetSubdivIterations(stage, kGroup, 0); }, notSubdivided},
    };
    // The initial render is the same in all the modes
    scenario.referenceStep = 0;
    return Run(scenario);
}
