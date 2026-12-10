import os
import sys

#############################

kick_path = os.path.join(os.environ['ARNOLD_BINARIES'], 'kick')
# The image shader points to a missing texture, so the render must log errors
# even though arnold:global:log:verbosity is set in the render settings
cmd = '{} scene.usda -o testrender.tif -dw -dp 2>&1'.format(kick_path)
print(cmd)
result = os.popen(cmd).read()
print(result)

if 'ERROR' in result and 'this_texture_does_not_exist_1875' in result:
    print('Success! the errors are logged')
else:
    print('Failure! the errors were not logged')
    sys.exit(-1)

# Verbosity 1 must still filter out the info messages
if 'bucket workers' in result:
    print('Failure! the info messages were logged with verbosity 1')
    sys.exit(-1)
print('Success! the info messages are filtered out')
