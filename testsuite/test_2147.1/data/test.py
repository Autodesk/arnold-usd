import os
import re
import sys

# Regression test for arnold-usd #2147.
#
# The filename of the usd procedural is a file path, so the USD writer must author it
# as an asset attribute, like the other Arnold file parameters, and not as a string.

kick = os.path.join(os.environ['ARNOLD_BINARIES'], 'kick')
scene = 'output.usda'

cmd = '{} test.ass -resave {} -dp -v 2 2>&1'.format(kick, scene)
print(cmd)
print(os.popen(cmd).read())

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

print('Success! arnold:filename is authored as an asset.')
