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

# Tests that the ignore_unused parameter follows the node parameters that are authored as strings holding the path of a
# prim, like the reader does: arnold:shader of a shape that points to a Shader prim, and the graph of the background of the
# render settings. Nothing follows the orphan graph and the orphan shader, so their textures are skipped.

ALL = {'string_used.png', 'background.png', 'orphan_graph.png', 'orphan_shader.png'}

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
    ('test_string_paths', 'test.usda', [], ALL),
    # only the textures that are reached through the string paths are kept
    ('test_string_paths_ignore_unused', 'test.usda', ['ignore_unused'], {'string_used.png', 'background.png'}),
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
