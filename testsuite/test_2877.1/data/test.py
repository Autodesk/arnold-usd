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

# Tests which textures scene_get_assets returns for prims with variants: only the assets of the
# selected variants. See test.usda for the scene: the textures of the red and blue variants of the
# material, and the same for an orphan material that is not bound to any shape. override.usda selects
# the blue variant of the material in a stronger layer.

ALL = {'common.png', 'red.png', 'blue.png', 'orphan_red.png', 'orphan_blue.png'}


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
    # only the selected variants are returned
    ('test_variants', 'test.usda', [], {'common.png', 'red.png', 'orphan_red.png'}),
    # the textures of the orphan material are skipped
    ('test_variants_ignore_unused', 'test.usda', ['ignore_unused'], {'common.png', 'red.png'}),
    # the selection of a stronger layer is used
    ('test_variant_override', 'override.usda', [], {'common.png', 'blue.png', 'orphan_red.png'}),
    ('test_variant_override_ignore_unused', 'override.usda', ['ignore_unused'], {'common.png', 'blue.png'}),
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
