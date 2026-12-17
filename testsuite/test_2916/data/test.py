import os
import subprocess
import sys

# The render settings of scene.usda set a log file and a stats file. These files are only written when
# ARNOLD_USD_ALLOW_STAGE_LOG_FILES is set, otherwise they're ignored with a warning.
#
# The Hydra 2 render settings don't read these settings yet, so in that pass we only check that no
# file is written.

kick_path = os.path.join(os.environ['ARNOLD_BINARIES'], 'kick')
hydra2 = os.environ.get('USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX', '0') == '1'
files = ['scene_log.log', 'scene_stats.json']
failures = []


def render(allow):
    for f in files:
        if os.path.exists(f):
            os.remove(f)
    env = dict(os.environ)
    env.pop('ARNOLD_USD_ALLOW_STAGE_LOG_FILES', None)
    if allow:
        env['ARNOLD_USD_ALLOW_STAGE_LOG_FILES'] = '1'
    cmd = [kick_path, 'scene.usda', '-o', 'testrender.exr', '-dw', '-dp', '-v', '2']
    print('ARNOLD_USD_ALLOW_STAGE_LOG_FILES={} {}'.format(env.get('ARNOLD_USD_ALLOW_STAGE_LOG_FILES', ''), ' '.join(cmd)))
    output = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            universal_newlines=True).stdout
    print(output)
    return output


# Without the environment variable, the files are ignored with a warning
output = render(False)
for f in files:
    if os.path.exists(f):
        failures.append('{} was written without ARNOLD_USD_ALLOW_STAGE_LOG_FILES'.format(f))
if not hydra2:
    for setting in ['log:file', 'stats:file']:
        if 'Ignoring {}'.format(setting) not in output:
            failures.append('no warning for the ignored {}'.format(setting))

# With the environment variable, the files are written
output = render(True)
if not hydra2:
    for f in files:
        if not os.path.exists(f):
            failures.append('{} wasn\'t written with ARNOLD_USD_ALLOW_STAGE_LOG_FILES=1'.format(f))
if 'Ignoring ' in output:
    failures.append('a file was ignored with ARNOLD_USD_ALLOW_STAGE_LOG_FILES=1')

for f in files:
    if os.path.exists(f):
        os.remove(f)

if failures:
    print('Failure! ' + '; '.join(failures))
    sys.exit(-1)
print('Success!')
