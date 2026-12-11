import os
import re
import sys

sys.path.append(os.path.join(os.environ['ARNOLD_PATH'], 'python'))
from arnold import *

# The asset API was added in Arnold 7.4.5.0
MIN_ARNOLD_VERSION = (7, 4, 5, 0)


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

# Tests the ignore_missing flag of the assets returned by AiSceneGetAssetIterator.
# The MaterialX image nodes fall back to their default value when the file is missing (OSL "missingcolor"),
# so their assets are flagged. The arnold image nodes use ignore_missing_textures.
# Arnold only sets the flag, the filtering of the assets is done by the client, so the test doesn't
# depend on the ignore_unused parameter.

# texture file name -> expected ignore_missing flag
EXPECTED = {
    'mtlx_color3.png': True,
    'mtlx_float.exr': True,
    'mtlx_vector3.exr': True,
    'mtlx_hextiled.png': True,
    'mtlx_tiled.png': True,
    'arnold_ignore.png': True,
    'arnold_strict.png': False,
}


def get_assets(scene, flags):
    params = AiParamValueMap()
    for flag in flags:
        AiParamValueMapSetBool(params, flag, True)
    found = {}
    it = AiSceneGetAssetIterator(scene, params)
    while not AiAssetIteratorFinished(it):
        asset = AiAssetIteratorGetNext(it)
        name = os.path.basename(str(AiAssetGetFilename(asset)))
        if not name.endswith('.usda'):
            found[name] = bool(AiAssetGetIgnoreMissing(asset))
    AiAssetIteratorDestroy(it)
    AiParamValueMapDestroy(params)
    return found


AiBegin()
cases = [('without_ignore_unused', []), ('ignore_unused', ['ignore_unused'])]
errors = 0
for label, flags in cases:
    actual = get_assets('scene.usda', flags)
    print('%s: %s' % (label, sorted(actual.items())))
    for name, expected in sorted(EXPECTED.items()):
        if name not in actual:
            print('[ERROR] %s: asset %s not found' % (label, name))
            errors += 1
        elif actual[name] != expected:
            print('[ERROR] %s: asset %s has ignore_missing=%s, expected %s' % (label, name, actual[name], expected))
            errors += 1
AiEnd()

if errors:
    sys.exit(-1)

print('SUCCESS')
