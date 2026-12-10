# The scenario of test_2853.2 (data/test.cpp), with the render delegate only: its known issues are the legacy reader's.
import os
import sys

sys.path.insert(0, os.environ['ARNOLD_TESTSUITE_COMMON'])
from interactive_engine_test import (  # noqa: E402
    AllOf, BindMaterial, Color, DefineCamera, DefineDistantLight, DefinePreviewMaterial, ExpectColor, Run, Scenario,
    ScreenPosition, Step)

INSTANCER = '/World/instancer'
PROTOTYPE = '/World/instancer/Prototypes/sphere'
RED_LIGHT = '/World/red_light'
GREEN_LIGHT = '/World/green_light'
BLUE_LIGHT = '/World/blue_light'

left = ScreenPosition((-1.8, 0, 0))
right = ScreenPosition((1.8, 0, 0))
center = ScreenPosition((0, 0, 0))


def set_links(stage, light, prims):
    """Links the light to the given prims only, with its UsdLux light link collection"""
    from pxr import UsdLux
    collection = UsdLux.LightAPI(stage.GetPrimAtPath(light)).GetLightLinkCollectionAPI()
    collection.CreateIncludeRootAttr().Set(False)
    collection.CreateIncludesRel().SetTargets(prims)


def set_arnold_light_group(stage, shape, lights):
    """Links the shape to the given lights only, with its arnold light group"""
    from pxr import Sdf, UsdGeom
    primvars = UsdGeom.PrimvarsAPI(stage.GetPrimAtPath(shape))
    primvars.CreatePrimvar('arnold:use_light_group', Sdf.ValueTypeNames.Bool, UsdGeom.Tokens.constant).Set(True)
    primvars.CreatePrimvar('arnold:light_group', Sdf.ValueTypeNames.StringArray, UsdGeom.Tokens.constant).Set(lights)


def remove_arnold_light_group(stage, shape):
    prim = stage.GetPrimAtPath(shape)
    prim.RemoveProperty('primvars:arnold:use_light_group')
    prim.RemoveProperty('primvars:arnold:light_group')


def define_colored_light(stage, path, color):
    from pxr import Gf
    DefineDistantLight(stage, path).CreateColorAttr().Set(Gf.Vec3f(*color))


def create_stage():
    from pxr import Gf, Usd, UsdGeom, UsdShade
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, '/World')
    DefineCamera(stage, '/World/camera', (0, 0, 6))
    DefinePreviewMaterial(stage, '/World/materials/grey', (0.5, 0.5, 0.5))
    # Three instances of a grey sphere. USD can only link the point instancer, so they share their light links.
    instancer = UsdGeom.PointInstancer.Define(stage, INSTANCER)
    UsdGeom.Sphere.Define(stage, PROTOTYPE).CreateRadiusAttr().Set(0.8)
    BindMaterial(stage, PROTOTYPE, UsdShade.Material.Get(stage, '/World/materials/grey'))
    instancer.CreatePrototypesRel().SetTargets([PROTOTYPE])
    instancer.CreatePositionsAttr().Set([Gf.Vec3f(-1.8, 0, 0), Gf.Vec3f(0, 0, 0), Gf.Vec3f(1.8, 0, 0)])
    instancer.CreateProtoIndicesAttr().Set([0, 0, 0])
    define_colored_light(stage, RED_LIGHT, (1, 0, 0))
    define_colored_light(stage, GREEN_LIGHT, (0, 1, 0))
    define_colored_light(stage, BLUE_LIGHT, (0, 0, 1))
    # Only the red light lights the instances with UsdLux
    set_links(stage, RED_LIGHT, [INSTANCER])
    set_links(stage, GREEN_LIGHT, [])
    set_links(stage, BLUE_LIGHT, [])
    return stage


def link_blue_light(stage):
    set_links(stage, RED_LIGHT, [])
    set_links(stage, BLUE_LIGHT, [INSTANCER])


def expect_all(color):
    return AllOf(ExpectColor(color, left), ExpectColor(color, center), ExpectColor(color, right))


scenario = Scenario(create_stage, [
    Step('initial render, the instances lit by the red light, linked to the point instancer',
         check=expect_all(Color.RED)),
    Step('an arnold light group with the green light on the prototype, taking precedence over the UsdLux links',
         edit=lambda stage: set_arnold_light_group(stage, PROTOTYPE, [GREEN_LIGHT]), check=expect_all(Color.GREEN)),
    Step('the arnold light group primvars of the prototype removed, the UsdLux links apply again',
         edit=lambda stage: remove_arnold_light_group(stage, PROTOTYPE), check=expect_all(Color.RED)),
    Step('the arnold light group with the green light added again to the prototype',
         edit=lambda stage: set_arnold_light_group(stage, PROTOTYPE, [GREEN_LIGHT]), check=expect_all(Color.GREEN)),
    Step('UsdLux collections edited, the blue light lighting the point instancer, which the arnold light group ignores',
         edit=link_blue_light, check=expect_all(Color.GREEN)),
    Step('the arnold light group primvars of the prototype removed, the edited UsdLux links apply',
         edit=lambda stage: remove_arnold_light_group(stage, PROTOTYPE), check=expect_all(Color.BLUE)),
], reference_step=1)  # the render with the arnold light group of the prototype

sys.exit(Run(scenario))
