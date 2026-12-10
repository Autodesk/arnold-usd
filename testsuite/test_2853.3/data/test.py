# The scenario of test_2853.1 (data/test.cpp), with the render delegate only: its skipped mode is a procedural one.
import os
import sys

sys.path.insert(0, os.environ['ARNOLD_TESTSUITE_COMMON'])
from interactive_engine_test import (  # noqa: E402
    AllOf, BindMaterial, Color, DefineCamera, DefineDistantLight, DefinePreviewMaterial, ExpectColor, Run, Scenario,
    ScreenPosition, SetTranslate, Step)

PROTOTYPE = '/Prototype'
PROTOTYPE_GEO = '/Prototype/geo'
LEFT = '/World/instances/left'
CENTER = '/World/instances/center'
RIGHT = '/World/instances/right'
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


def set_arnold_group(stage, shape, lights, shadow=False):
    """Links the shape to the given lights only, with its arnold light (or shadow) group"""
    from pxr import Sdf, UsdGeom
    primvars = UsdGeom.PrimvarsAPI(stage.GetPrimAtPath(shape))
    kind = 'shadow' if shadow else 'light'
    primvars.CreatePrimvar('arnold:use_{}_group'.format(kind), Sdf.ValueTypeNames.Bool,
                           UsdGeom.Tokens.constant).Set(True)
    primvars.CreatePrimvar('arnold:{}_group'.format(kind), Sdf.ValueTypeNames.StringArray,
                           UsdGeom.Tokens.constant).Set(lights)


def remove_arnold_group(stage, shape, shadow=False):
    prim = stage.GetPrimAtPath(shape)
    kind = 'shadow' if shadow else 'light'
    prim.RemoveProperty('primvars:arnold:use_{}_group'.format(kind))
    prim.RemoveProperty('primvars:arnold:{}_group'.format(kind))


def define_colored_light(stage, path, color):
    from pxr import Gf
    DefineDistantLight(stage, path).CreateColorAttr().Set(Gf.Vec3f(*color))


def create_stage():
    from pxr import Usd, UsdGeom, UsdShade
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, '/World')
    DefineCamera(stage, '/World/camera', (0, 0, 6))
    DefinePreviewMaterial(stage, '/World/materials/grey', (0.5, 0.5, 0.5))
    # Three native instances of a grey sphere, the prototype being a class so that it isn't rendered itself
    stage.CreateClassPrim(PROTOTYPE)
    UsdGeom.Sphere.Define(stage, PROTOTYPE_GEO).CreateRadiusAttr().Set(0.8)
    BindMaterial(stage, PROTOTYPE_GEO, UsdShade.Material.Get(stage, '/World/materials/grey'))
    UsdGeom.Xform.Define(stage, '/World/instances')
    for path, x in ((LEFT, -1.8), (CENTER, 0.0), (RIGHT, 1.8)):
        prim = UsdGeom.Xform.Define(stage, path).GetPrim()
        prim.GetReferences().AddInternalReference(PROTOTYPE)
        prim.SetInstanceable(True)
        SetTranslate(stage, path, (x, 0, 0))
    define_colored_light(stage, RED_LIGHT, (1, 0, 0))
    define_colored_light(stage, GREEN_LIGHT, (0, 1, 0))
    define_colored_light(stage, BLUE_LIGHT, (0, 0, 1))
    # Each instance is linked to a different light, so they need per-instance light groups
    set_links(stage, RED_LIGHT, [LEFT])
    set_links(stage, GREEN_LIGHT, [CENTER])
    set_links(stage, BLUE_LIGHT, [RIGHT])
    return stage


def edit_links(stage):
    set_links(stage, RED_LIGHT, [CENTER])
    set_links(stage, GREEN_LIGHT, [LEFT])


def restore_links(stage):
    set_links(stage, RED_LIGHT, [LEFT])
    set_links(stage, GREEN_LIGHT, [CENTER])


def expect_all(color):
    return AllOf(ExpectColor(color, left), ExpectColor(color, center), ExpectColor(color, right))


usdlux_links = AllOf(ExpectColor(Color.RED, left), ExpectColor(Color.GREEN, center), ExpectColor(Color.BLUE, right))

scenario = Scenario(create_stage, [
    Step('initial render, each instance lit by its UsdLux linked light', check=usdlux_links),
    Step('an arnold light group with the blue light on the prototype, taking precedence over the UsdLux links',
         edit=lambda stage: set_arnold_group(stage, PROTOTYPE_GEO, [BLUE_LIGHT]), check=expect_all(Color.BLUE)),
    Step('the arnold light group of the prototype changed to the green light',
         edit=lambda stage: set_arnold_group(stage, PROTOTYPE_GEO, [GREEN_LIGHT]), check=expect_all(Color.GREEN)),
    Step('UsdLux collections edited, the red light lighting the center instance, which the arnold light group ignores',
         edit=edit_links, check=expect_all(Color.GREEN)),
    Step('the arnold light group primvars of the prototype removed, the per-instance UsdLux links apply again',
         edit=lambda stage: remove_arnold_group(stage, PROTOTYPE_GEO),
         check=AllOf(ExpectColor(Color.GREEN, left), ExpectColor(Color.RED, center), ExpectColor(Color.BLUE, right))),
    Step('UsdLux collections restored', edit=restore_links, check=usdlux_links),
    Step('an arnold shadow group on the prototype, the per-instance UsdLux light links still apply',
         edit=lambda stage: set_arnold_group(stage, PROTOTYPE_GEO, [RED_LIGHT], shadow=True), check=usdlux_links),
    Step('the arnold shadow group primvars of the prototype removed',
         edit=lambda stage: remove_arnold_group(stage, PROTOTYPE_GEO, shadow=True), check=usdlux_links),
], reference_step=2)  # the render with the arnold light group of the prototype

sys.exit(Run(scenario))
