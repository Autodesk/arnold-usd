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

# Tests the ignore unused assets flag with MaterialX shaders.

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
    ('test_materialx', 'test.usda', [], {'uvgrid.jpg', 'base.jpg', 'bump.jpg', 'arnold_bump.jpg', 'orphan.jpg'}),
    # the textures of the orphan material are skipped
    ('test_materialx_ignore_unused', 'test.usda', ['ignore_unused'], {'uvgrid.jpg', 'base.jpg', 'bump.jpg', 'arnold_bump.jpg'}),
    # all textures are skipped
    ('test_materialx_ignore_textures', 'ignore_textures.usda', ['ignore_unused'], {}),
    # bump textures are skipped, both the MaterialX ND_bump and the Arnold ARNOLD_ND_bump2d ones
    ('test_materialx_ignore_bump', 'ignore_bump.usda', ['ignore_unused'], {'uvgrid.jpg', 'base.jpg'}),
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
