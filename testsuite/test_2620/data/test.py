import os
import sys

#############################

# Hydra 2 ignores the log render settings (#2893), so render with Hydra 1
os.environ['USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX'] = '0'
# Only the log is checked, skip the license lookup
os.environ['ARNOLD_LICENSE_ORDER'] = 'none'

kick_path = os.path.join(os.environ['ARNOLD_BINARIES'], 'kick')

with open('scene.usda', 'r') as f:
    scene = f.read()

# For each arnold:global:log:verbosity, the messages that kick -v shows
# (True) or hides (False) at the same level
checks = {
    1: {'render done': True, '% done': False, 'ray counts': False},
    2: {'render done': True, '% done': True, 'ray counts': False},
    3: {'render done': True, '% done': True, 'ray counts': True},
}

success = True
for verbosity, messages in checks.items():
    scene_file = 'scene_{}.usda'.format(verbosity)
    with open(scene_file, 'w') as f:
        f.write(scene.replace('arnold:global:log:verbosity = 3', 'arnold:global:log:verbosity = {}'.format(verbosity)))

    cmd = '{} {} -o testrender.tif -dw -dp -set options.abort_on_license_fail false 2>&1'.format(kick_path, scene_file)
    print(cmd)
    result = os.popen(cmd).read()
    print(result)
    for message, expected in messages.items():
        if (message in result) != expected:
            print('Failure! verbosity {}: "{}" should {}be logged'.format(verbosity, message, '' if expected else 'not '))
            success = False

if not success:
    sys.exit(-1)
print('Success! the log verbosity matches kick -v')
