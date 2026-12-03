# Camera render stats (world_to_camera, world_to_screen, camera_near_far) reported through GetRenderStats() for a
# perspective and an orthographic camera. They are written by husk in the EXR headers, in Houdini's convention: camera
# space looks down +Z and the z column of world_to_screen is the depth measured from the near plane. See
# interactive_engine_test.py.
import os
import sys

sys.path.insert(0, os.environ['ARNOLD_TESTSUITE_COMMON'])
from interactive_engine_test import (  # noqa: E402
    AllOf, BindMaterial, Color, DefineCamera, DefineDistantLight, DefinePreviewMaterial, ExpectColor, Run, Scenario,
    Step)

SPHERE = '/World/sphere'
CAMERA = '/World/camera'
CAMERA_Z = 6.0
NEAR = 2.0
FAR = 500.0
TOLERANCE = 1e-4
# Half the horizontal aperture over the focal length of DefineCamera, and the 4:3 aspect ratio
TAN_HALF_FOV = 18.0 / 35.0
ASPECT = 0.75


def create_stage():
    from pxr import Gf, Usd, UsdGeom
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, '/World')
    camera = DefineCamera(stage, CAMERA, (0, 0, CAMERA_Z))
    camera.CreateClippingRangeAttr().Set(Gf.Vec2f(NEAR, FAR))
    DefineDistantLight(stage, '/World/light')
    UsdGeom.Sphere.Define(stage, SPHERE).CreateRadiusAttr().Set(1.0)
    BindMaterial(stage, SPHERE, DefinePreviewMaterial(stage, '/World/materials/red', (0.8, 0.05, 0.05)))
    return stage


def set_orthographic(stage):
    from pxr import UsdGeom
    UsdGeom.Camera(stage.GetPrimAtPath(CAMERA)).CreateProjectionAttr().Set(UsdGeom.Tokens.orthographic)


def check_stats(perspective):
    def check(image):
        from pxr import Gf
        stats = image.stats
        for key in ('world_to_camera', 'world_to_screen', 'camera_near_far'):
            if key not in stats:
                return 'the {} stat is missing'.format(key)

        near_far = stats['camera_near_far']
        if abs(near_far[0] - NEAR) > TOLERANCE or abs(near_far[1] - FAR) > TOLERANCE * FAR:
            return 'camera_near_far is {}, it should be ({}, {})'.format(tuple(near_far), NEAR, FAR)

        world_to_camera = stats['world_to_camera']
        world_to_screen = stats['world_to_screen']
        # Points on and around the sphere, the camera looking down -Z in the world but down +Z in its space
        for point in ((0, 0, 0), (1, 0, 0), (0, 1, 0), (0.5, -0.5, -1.0), (0, 0, 1.5)):
            in_camera = Gf.Vec4d(*point, 1.0) * world_to_camera
            depth = CAMERA_Z - point[2]
            expected = (point[0], point[1], depth)
            if any(abs(in_camera[i] - expected[i]) > TOLERANCE for i in range(3)):
                return 'world_to_camera sends {} to {}, it should be {}'.format(
                    point, tuple(in_camera)[:3], expected)

            clip = Gf.Vec4d(*point, 1.0) * world_to_screen
            if perspective:
                # w is the depth, x and y are in [-1, 1] over the film, z is the depth from the near plane
                if abs(clip[3] - depth) > TOLERANCE:
                    return 'world_to_screen has w={} for {}, it should be {}'.format(clip[3], point, depth)
                expected_ndc = (point[0] / (depth * TAN_HALF_FOV), point[1] / (depth * TAN_HALF_FOV * ASPECT))
                ndc = (clip[0] / clip[3], clip[1] / clip[3])
                if any(abs(ndc[i] - expected_ndc[i]) > TOLERANCE for i in range(2)):
                    return 'world_to_screen sends {} to NDC {}, it should be {}'.format(point, ndc, expected_ndc)
            elif abs(clip[3] - 1.0) > TOLERANCE:
                return 'world_to_screen has w={} for {} with an orthographic camera, it should be 1'.format(
                    clip[3], point)
            if abs(clip[2] - (depth - NEAR)) > TOLERANCE:
                return 'world_to_screen has the depth {} for {}, it should be {} (from the near plane)'.format(
                    clip[2], point, depth - NEAR)
        return ''
    return check


scenario = Scenario(create_stage, [
    Step('perspective camera', check=AllOf(ExpectColor(Color.RED), check_stats(True))),
    Step('orthographic camera', edit=set_orthographic, check=check_stats(False)),
])

sys.exit(Run(scenario))
