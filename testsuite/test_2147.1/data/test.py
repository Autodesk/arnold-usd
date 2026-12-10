import os
import re
import subprocess
import sys

# Regression test for arnold-usd #2147.
#
# The filename of the usd procedural is a file path, so the ArnoldUsd schema must declare
# arnold:filename as an asset, and the USD writer must author it as an asset attribute,
# like the other Arnold file parameters, and not as a string.

def find_arnold_usd_filename_type():
    """Returns the type of arnold:filename in the ArnoldUsd class of the generated schema."""
    search_paths = [os.path.join(path, 'usd') for path in os.environ.get('ARNOLD_PLUGIN_PATH', '').split(os.pathsep) if path]
    search_paths += [path for path in os.environ.get('PXR_PLUGINPATH_NAME', '').split(os.pathsep) if path]
    for path in search_paths:
        schema_file = os.path.join(path, 'usdArnold', 'resources', 'generatedSchema.usda')
        if not os.path.exists(schema_file):
            continue
        with open(schema_file, 'r') as f:
            content = f.read()
        match = re.search(r'^class ArnoldUsd "ArnoldUsd"(.*?)^}', content, re.MULTILINE | re.DOTALL)
        if not match:
            continue
        attr = re.search(r'^\s*(\w+) arnold:filename\b', match.group(1), re.MULTILINE)
        if attr:
            print('Found arnold:filename of type {} in {}'.format(attr.group(1), schema_file))
            return attr.group(1)
    return None

filename_type = find_arnold_usd_filename_type()
if filename_type is None:
    print('Failure! The ArnoldUsd schema or its arnold:filename attribute was not found')
    sys.exit(-1)
if filename_type != 'asset':
    print('Failure! The ArnoldUsd schema declares arnold:filename as {} instead of asset'.format(filename_type))
    sys.exit(-1)

kick = os.path.join(os.environ['ARNOLD_BINARIES'], 'kick')
scene = 'output.usda'

cmd = [kick, 'test.ass', '-resave', scene, '-dp', '-v', '2']
print(' '.join(cmd))
result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
print(result.stdout)

if not os.path.exists(scene):
    print('Failure! kick did not resave the scene as {}'.format(scene))
    sys.exit(-1)

with open(scene, 'r') as f:
    content = f.read()
print(content)

if not re.search(r'def ArnoldUsd "proc"', content):
    print('Failure! The usd procedural was not written as an ArnoldUsd prim')
    sys.exit(-1)

if not re.search(r'^\s*asset arnold:filename = @assets/sphere.usda@', content, re.MULTILINE):
    print('Failure! arnold:filename is not authored as an asset')
    sys.exit(-1)

# The relative filename keeps the Arnold way of handling relative paths, as image filenames do
if not re.search(r'asset arnold:filename = @assets/sphere.usda@\s*\(\s*customData = \{\s*bool arnold_relative_path = 1',
                 content, re.MULTILINE):
    print('Failure! The relative arnold:filename does not have the arnold_relative_path custom data')
    sys.exit(-1)

print('Success! arnold:filename is authored as an asset.')
