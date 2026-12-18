// The render delegate sets the constant arnold:orientations primvar of curves with the same number of motion keys as
// their points, including a single key for static points with an open shutter, and when only the points are edited:
// static points becoming time sampled, then static again. See interactive_usd_test.h.
#include <interactive_usd_test.h>

#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xform.h>

#include <string>

using namespace interactive_usd_test;

namespace {

const SdfPath kCurves("/World/curves");
constexpr int kNumVertices = 6;

// A vertical curve of 6 vertices at the given x
VtVec3fArray CurvePoints(float x)
{
    VtVec3fArray points(kNumVertices);
    for (int i = 0; i < kNumVertices; ++i)
        points[i] = GfVec3f(x, -1.5f + 3.f * i / (kNumVertices - 1), 0.f);
    return points;
}

// The curves are red at x, and nothing is rendered at -x
Check ExpectCurvesAt(float x)
{
    return AllOf({ExpectColor(Color::Red, ScreenPosition(GfVec3d(x, 0, 0))),
        ExpectColor(Color::Empty, ScreenPosition(GfVec3d(-x, 0, 0)))});
}

} // namespace

INTERACTIVE_USD_TEST_MAIN()
{
    Scenario scenario;
    // The scene is evaluated at a time, and the motion blur needs the shutter of the camera, read by the render
    // delegate only
    scenario.methods = RenderDelegate;
    scenario.time = 1.0;
    scenario.createStage = [&]() {
        UsdStageRefPtr stage = UsdStage::CreateInMemory();
        UsdGeomXform::Define(stage, SdfPath("/World"));
        DefineCamera(stage, scenario.camera, GfVec3d(0, 0, 6));
        UsdGeomCamera camera(stage->GetPrimAtPath(scenario.camera));
        camera.CreateShutterOpenAttr().Set(-0.25);
        camera.CreateShutterCloseAttr().Set(0.25);
        DefineDistantLight(stage, SdfPath("/World/light"), 2.f);

        // Static points and a static constant arnold:orientations array: Arnold oriented curves, facing the camera
        UsdGeomBasisCurves curves = UsdGeomBasisCurves::Define(stage, kCurves);
        curves.CreateTypeAttr().Set(UsdGeomTokens->cubic);
        curves.CreateBasisAttr().Set(UsdGeomTokens->bspline);
        curves.CreateWrapAttr().Set(UsdGeomTokens->nonperiodic);
        curves.CreateCurveVertexCountsAttr().Set(VtIntArray{kNumVertices});
        curves.CreatePointsAttr().Set(CurvePoints(-1.f));
        UsdGeomPrimvarsAPI primvars(curves.GetPrim());
        primvars.CreatePrimvar(TfToken("arnold:orientations"), SdfValueTypeNames->Vector3fArray, UsdGeomTokens->constant)
            .Set(VtVec3fArray(kNumVertices, GfVec3f(0.f, 0.f, 1.f)));
        primvars.CreatePrimvar(TfToken("arnold:mode"), SdfValueTypeNames->String, UsdGeomTokens->constant)
            .Set(std::string("oriented"));
        curves.CreateWidthsAttr().Set(VtFloatArray{0.5f});
        curves.SetWidthsInterpolation(UsdGeomTokens->constant);
        curves.CreateDisplayColorPrimvar(UsdGeomTokens->constant).Set(VtVec3fArray{GfVec3f(1.f, 0.f, 0.f)});
        return stage;
    };

    scenario.steps = {
        {"static points", nullptr, ExpectCurvesAt(-1.f)},
        // The points get 2 motion keys, the orientations must have 2 keys too
        {"the points become time sampled, moving the curves to x = 1",
            [](const UsdStageRefPtr& stage) {
                UsdAttribute points = UsdGeomBasisCurves(stage->GetPrimAtPath(kCurves)).GetPointsAttr();
                points.Set(CurvePoints(0.5f), UsdTimeCode(0.0));
                points.Set(CurvePoints(1.5f), UsdTimeCode(2.0));
            },
            ExpectCurvesAt(1.f)},
        // The points get a single key again, so must the orientations
        {"the points are static again, at x = -1",
            [](const UsdStageRefPtr& stage) {
                UsdAttribute points = UsdGeomBasisCurves(stage->GetPrimAtPath(kCurves)).GetPointsAttr();
                points.ClearAtTime(UsdTimeCode(0.0));
                points.ClearAtTime(UsdTimeCode(2.0));
            },
            ExpectCurvesAt(-1.f)},
    };
    // The render of the time sampled points is compared against the reference image
    scenario.referenceStep = 1;
    return Run(scenario);
}
