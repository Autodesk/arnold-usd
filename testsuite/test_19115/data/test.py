import os
import sys

sys.path.append(os.path.join(os.environ['ARNOLD_PATH'], 'python'))
from arnold import *

# Tests the ignore_unused parameter of the scene_get_assets method of the usd scene format,
# combined with the arnold:global:ignore_bump and arnold:global:ignore_textures flags authored
# in the RenderSettings prim of the scene. See test.usda for the textures of the scene.
# ignore_bump.usda and ignore_textures.usda add a RenderSettings prim with one of the flags to test.usda.

ALL = {'bump_only.png', 'shared.png', 'chain.png', 'normal.png', 'base.png', 'lone.png'}


def get_textures(scene, flags):
    params = AiParamValueMap()
    for flag in flags:
        AiParamValueMapSetBool(params, flag, True)
    found = set()
    it = AiSceneGetAssetIterator(scene, params)
    while not AiAssetIteratorFinished(it):
        asset = AiAssetIteratorGetNext(it)
        name = os.path.basename(str(AiAssetGetFilename(asset)))
        if name in ALL:
            found.add(name)
    AiAssetIteratorDestroy(it)
    AiParamValueMapDestroy(params)
    return found


CASES = [
    # ignore_textures: all the image textures are skipped
    ('ignore_textures.usda', ['ignore_unused'], set()),
    # ignore_bump: textures only used as a bump, directly or through a chain, are skipped
    ('ignore_bump.usda', ['ignore_unused'], {'shared.png', 'normal.png', 'base.png', 'lone.png'}),
]

AiBegin()
errors = []
for scene, flags, expected in CASES:
    result = get_textures(scene, flags)
    result_sorted = sorted(result)
    expected_sorted = sorted(expected)
    print('%s %s -> %s' % (scene, flags, result_sorted))
    if result_sorted != expected_sorted:
        errors.append('%s %s: expected %s, got %s' % (scene, flags, expected_sorted, result_sorted))
AiEnd()

if errors:
    for e in errors:
        print('FAIL: %s' % e)
    sys.exit(-1)

print('SUCCESS')
