import os
import re
import sys

sys.path.append(os.path.join(os.environ['ARNOLD_PATH'], 'python'))
from arnold import *

# The ignore_unused parameter is passed to the scene format plugins only by the Arnold versions
# where the asset iterator supports it, older versions would return all the assets.
MIN_ARNOLD_VERSION = (7, 5, 5, 0)


def get_arnold_version():
    version = []
    for part in AiGetVersion():
        if isinstance(part, bytes):
            part = part.decode()
        match = re.match(r'\d+', part)
        version.append(int(match.group()) if match else 0)
    return tuple(version)


if get_arnold_version() < MIN_ARNOLD_VERSION:
    print('SKIPPED: requires Arnold %s or newer, found %s' % (
        '.'.join(str(v) for v in MIN_ARNOLD_VERSION), '.'.join(str(v) for v in get_arnold_version())))
    sys.exit(0)

# Tests the ignore_unused parameter of the scene_get_assets method of the usd scene format,
# combined with the arnold:global:ignore_bump and arnold:global:ignore_textures flags authored
# in the RenderSettings prim of the scene. See test.usda for the textures of the scene.
# ignore_bump.usda, ignore_lights.usda, ignore_displacement.usda, ignore_shaders.usda and ignore_textures.usda add a RenderSettings prim with one of the flags
# to test.usda.

USED = {'bump_only.png', 'shared.png', 'chain.png', 'normal.png', 'base.png', 'lone.png', 'dome.png', 'disp.png', 'osl.png'}
ALL = USED | {'orphan.png'}
IMAGER_OPERATOR = {'imager_font.ttf', 'operator_look.mtlx'}


def get_textures(scene, flags):
    params = AiParamValueMap()
    for flag in flags:
        AiParamValueMapSetBool(params, flag, True)
    found = set()
    it = AiSceneGetAssetIterator(scene, params)
    while not AiAssetIteratorFinished(it):
        asset = AiAssetIteratorGetNext(it)
        name = os.path.basename(str(AiAssetGetFilename(asset)))
        if not name.endswith(".usda"):
            found.add(name)
    AiAssetIteratorDestroy(it)
    AiParamValueMapDestroy(params)
    return found


# (name, scene, params, expected textures)
CASES = [
    # without ignore_unused nothing is skipped
    ('test_all_assets', 'test.usda', [], ALL),
    ('test_bump_without_ignore_unused', 'ignore_bump.usda', [], ALL),
    ('test_lights_without_ignore_unused', 'ignore_lights.usda', [], ALL),
    ('test_shaders_without_ignore_unused', 'ignore_shaders.usda', [], ALL),
    ('test_textures_without_ignore_unused', 'ignore_textures.usda', [], ALL),
    ('test_displacement_without_ignore_unused', 'ignore_displacement.usda', [], ALL),
    # the textures of orphan materials are skipped
    ('test_ignore_unused', 'test.usda', ['ignore_unused'], USED),
    # all the image textures are skipped
    ('test_ignore_unused_textures', 'ignore_textures.usda', ['ignore_unused'], set()),
    ('test_ignore_unused_textures_global', 'ignore_textures_global.usda', ['ignore_unused'], set()),
    # the shaders of the shapes are replaced by the default shader, the texture of the light and
    # the displacement are still used
    ('test_ignore_unused_shaders', 'ignore_shaders.usda', ['ignore_unused'], {'dome.png', 'disp.png'}),
    # the lights are not roots, so the texture of the light is skipped
    ('test_ignore_unused_lights', 'ignore_lights.usda', ['ignore_unused'], USED - {'dome.png'}),
    # textures only used as a bump, directly or through a chain, are skipped
    ('test_ignore_unused_bump', 'ignore_bump.usda', ['ignore_unused'], USED - {'bump_only.png', 'chain.png'}),
    # the displacement of the materials is cut
    ('test_ignore_unused_displacement', 'ignore_displacement.usda', ['ignore_unused'], USED - {'disp.png'}),
    # imagers and operators authored as Shader prims with an arnold: id
    ('test_imagers_operators_without_ignore_unused', 'imagers_operators.usda', [], IMAGER_OPERATOR),
    ('test_ignore_unused_imagers_operators', 'imagers_operators.usda', ['ignore_unused'], IMAGER_OPERATOR),
    ('test_ignore_unused_imagers', 'ignore_imagers.usda', ['ignore_unused'], IMAGER_OPERATOR - {'imager_font.ttf'}),
    ('test_ignore_unused_operators', 'ignore_operators.usda', ['ignore_unused'], IMAGER_OPERATOR - {'operator_look.mtlx'}),
]

AiBegin()
results = []  # (name, scene, params, expected, actual)
for name, scene, params, expected in CASES:
    actual = get_textures(scene, params)
    results.append((name, scene, params, sorted(expected), sorted(actual)))
    print('%s: %s %s -> %s' % (name, scene, params, sorted(actual)))
AiEnd()

# summary
failed = [r for r in results if r[3] != r[4]]
print('')
print('=' * 70)
print('SUMMARY: %d of %d test cases passed' % (len(results) - len(failed), len(results)))
print('=' * 70)
for name, scene, params, expected, actual in results:
    if expected == actual:
        print('PASS  %s' % name)
    else:
        print('FAIL  %s (%s %s)' % (name, scene, params))
        print('        expected: %s' % expected)
        print('        actual:   %s' % actual)
        missing = [t for t in expected if t not in actual]
        unexpected = [t for t in actual if t not in expected]
        if missing:
            print('        missing:    %s' % missing)
        if unexpected:
            print('        unexpected: %s' % unexpected)

if failed:
    sys.exit(-1)

print('SUCCESS')
