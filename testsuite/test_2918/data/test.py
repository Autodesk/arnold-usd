import os
import re
import sys
import time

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

# Tests the asset paths generated from the value clip templates by AiSceneGetAssetIterator.
# Only valid templates are expanded, and the number of asset paths of a template is limited.

MAX_TEMPLATE_ASSET_PATHS = 100000

# clip set prefix -> expected list of asset file names (None: only the count is checked)
EXPECTED = {
    'valid': ['valid.001.usda', 'valid.003.usda', 'valid.005.usda'],
    # USD ignores an asset typed template, it is still listed
    'asset_typed': ['asset_typed.001.usda', 'asset_typed.003.usda', 'asset_typed.005.usda'],
    # the frames 1.5 and 2.5 give the same paths as 1 and 2
    'fractional_stride': ['fractional_stride.001.usda', 'fractional_stride.002.usda', 'fractional_stride.003.usda'],
    'subframe': ['subframe.001.00.usda', 'subframe.001.25.usda', 'subframe.001.50.usda', 'subframe.001.75.usda',
                 'subframe.002.00.usda'],
    'negative': ['negative.-01.usda', 'negative.-02.usda', 'negative.000.usda'],
    'large': None,
    # the number of frames is bounded, they all give the same path
    'tiny_stride': ['tiny_stride.001.usda'],
    'zero_stride': [],
    'reversed': [],
    'large_end': [],
    'missing_stride': [],
}


def get_clip_assets(scene):
    params = AiParamValueMap()
    found = dict((prefix, []) for prefix in EXPECTED)
    it = AiSceneGetAssetIterator(scene, params)
    while not AiAssetIteratorFinished(it):
        asset = AiAssetIteratorGetNext(it)
        name = os.path.basename(str(AiAssetGetFilename(asset)))
        prefix = name.split('.')[0]
        if prefix in found:
            found[prefix].append(name)
    AiAssetIteratorDestroy(it)
    AiParamValueMapDestroy(params)
    return found


AiBegin()
start_time = time.time()
actual = get_clip_assets('scene.usda')
elapsed = time.time() - start_time
AiEnd()

print('asset listing took %.2fs' % elapsed)
errors = 0
for prefix, expected in sorted(EXPECTED.items()):
    names = actual[prefix]
    print('%s: %d asset paths' % (prefix, len(names)))
    if expected is not None and sorted(names) != expected:
        print('[ERROR] %s: found %s, expected %s' % (prefix, sorted(names), expected))
        errors += 1

large = actual['large']
if len(large) != MAX_TEMPLATE_ASSET_PATHS:
    print('[ERROR] large: found %d asset paths, expected %d' % (len(large), MAX_TEMPLATE_ASSET_PATHS))
    errors += 1
else:
    for name in ['large.0000000.usda', 'large.%07d.usda' % (MAX_TEMPLATE_ASSET_PATHS - 1)]:
        if name not in large:
            print('[ERROR] large: asset %s not found' % name)
            errors += 1

if errors:
    sys.exit(-1)

print('SUCCESS')
