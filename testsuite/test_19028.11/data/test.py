# Material rebinds of a subdivided mesh without displacement must not subdivide it again. Arnold replaces an empty
# disp_map by NULL when it updates the polymesh, so resetting it from there counts as a change that subdivides the mesh
# again. The render delegate only resets the disp_map of a mesh whose new material has no displacement when it still
# holds one (assignMaterials in libs/render_delegate/mesh.cpp, ARNOLD-19200). See interactive_engine_test.py.
#
# The subdivisions are counted from the "[subdiv] <node>: ... subdivision done" debug message, in the log file the
# render delegate writes with the log:file and log:verbosity render settings. A log callback isn't used: it would be
# called from the Arnold threads, which would wait for the python GIL while Engine.Render holds it.
import os
import re
import sys

sys.path.insert(0, os.environ['ARNOLD_TESTSUITE_COMMON'])
from interactive_engine_test import (  # noqa: E402
    DELEGATE_HYDRA1, BindMaterial, Color, DefineCamera, DefineDistantLight, DefinePreviewMaterial, ExpectColor, Run,
    Scenario, SkippedModes, Step)

PLANE = '/World/plane'
RED = '/World/materials/red'
GREEN = '/World/materials/green'
DISPLACED = '/World/materials/displaced'

LOG_FILE = os.path.abspath('subdivisions.log')
# The node name is the prim path, it may have a prefix
SUBDIVISION_DONE = re.compile(r'\[subdiv\] \S*' + re.escape(PLANE) + r': .*subdivision done')


def create_stage():
    """A 3x3 square facing the camera, subdivided twice, with a red material. A green material, and a blue one with a
    noise displacement, are defined for the edits."""
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.Xform.Define(stage, '/World')
    DefineCamera(stage, '/World/camera', (0, 0, 6))
    DefineDistantLight(stage, '/World/light')

    plane = UsdGeom.Mesh.Define(stage, PLANE)
    plane.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.catmullClark)
    plane.CreatePointsAttr().Set(
        [Gf.Vec3f(-1.5, -1.5, 0), Gf.Vec3f(1.5, -1.5, 0), Gf.Vec3f(1.5, 1.5, 0), Gf.Vec3f(-1.5, 1.5, 0)])
    plane.CreateFaceVertexCountsAttr().Set([4])
    plane.CreateFaceVertexIndicesAttr().Set([0, 1, 2, 3])
    primvars = UsdGeom.PrimvarsAPI(plane)
    # Without it, the render delegate doesn't subdivide the mesh, whatever its subdivision scheme
    primvars.CreatePrimvar('arnold:subdiv_iterations', Sdf.ValueTypeNames.UChar, UsdGeom.Tokens.constant).Set(2)
    # A small height, so that the displaced plane still covers the center of the image
    primvars.CreatePrimvar('arnold:disp_height', Sdf.ValueTypeNames.Float, UsdGeom.Tokens.constant).Set(0.05)

    BindMaterial(stage, PLANE, DefinePreviewMaterial(stage, RED, (0.8, 0.05, 0.05)))
    DefinePreviewMaterial(stage, GREEN, (0.05, 0.8, 0.05))
    displaced = DefinePreviewMaterial(stage, DISPLACED, (0.05, 0.05, 0.8))
    noise = UsdShade.Shader.Define(stage, Sdf.Path(DISPLACED).AppendChild('noise'))
    noise.CreateIdAttr('arnold:noise')
    displaced.CreateOutput('arnold:displacement', Sdf.ValueTypeNames.Token).ConnectToSource(
        noise.CreateOutput('out', Sdf.ValueTypeNames.Color3f))
    # With an arnold output, the material is read in the arnold render context, which needs its own surface output
    displaced.CreateOutput('arnold:surface', Sdf.ValueTypeNames.Token).ConnectToSource(
        UsdShade.Shader.Get(stage, Sdf.Path(DISPLACED).AppendChild('surface')).GetOutput('surface'))
    return stage


def bind(material):
    def edit(stage):
        from pxr import UsdShade
        BindMaterial(stage, PLANE, UsdShade.Material.Get(stage, material))
    return edit


def num_subdivisions():
    if not os.path.exists(LOG_FILE):
        return 0
    with open(LOG_FILE, 'r', errors='replace') as log:
        return sum(1 for line in log if SUBDIVISION_DONE.search(line))


# Subdivisions counted by the previous checks. Each check counts the new ones since the previous check, so it relies on
# the checks being called once each, in the order of the steps, as _RunScenario does.
_counted = [0]


def expect(color, new_subdivisions):
    """The plane has the color at the center of the image, and was subdivided that many times by this step's render"""
    color_check = ExpectColor(color)

    def check(image):
        errors = [color_check(image)]
        total = num_subdivisions()
        count = total - _counted[0]
        _counted[0] = total
        if count != new_subdivisions:
            errors.append('the render subdivided the plane {} times, expected {}'.format(count, new_subdivisions))
        return ', '.join(error for error in errors if error)
    return check


# log:verbosity also sets the console flags, unless they're set in the environment. Keep the console to the info,
# warnings and errors, as for the other interactive tests. The render delegate reads it when it's created.
os.environ['HDARNOLD_log_flags_console'] = '7'

if os.path.exists(LOG_FILE):
    os.remove(LOG_FILE)

scenario = Scenario(create_stage, [
    # Verbosity 5 includes the debug messages
    Step('initial render', check=expect(Color.RED, 1),
         render_settings={'arnold:global:log:file': LOG_FILE, 'arnold:global:log:verbosity': 5}),
    # Neither material has a displacement: the rebind must not subdivide the plane again
    Step('rebinding a material without displacement', edit=bind(GREEN), check=expect(Color.GREEN, 0)),
    Step('rebinding a material without displacement again', edit=bind(RED), check=expect(Color.RED, 0)),
    # Adding and removing a displacement subdivide the plane again, which also shows that the subdivisions are counted
    Step('binding a material with displacement', edit=bind(DISPLACED), check=expect(Color.BLUE, 1)),
    Step('binding a material without displacement, removing the displacement', edit=bind(GREEN),
         check=expect(Color.GREEN, 1)),
    Step('rebinding a material without displacement after removing the displacement', edit=bind(RED),
         check=expect(Color.RED, 0)),
], skipped_modes=[SkippedModes(DELEGATE_HYDRA1, 'UsdImagingDelegate resyncs a prim whose material binding changes, so '
                               'the render delegate gets a new mesh, which is subdivided whatever its disp_map')])
sys.exit(Run(scenario))
