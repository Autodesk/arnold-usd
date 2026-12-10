#!/usr/bin/env python3
# Copyright 2026 Autodesk, Inc.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
'''Runs the testsuite of the CMake build, without SCons.

The testsuite targets of testsuite/CMakeLists.txt run this script with the JSON configuration they generate (--config):
the folders of the build and of its install, and the test programs that CMake built (the tests whose data/test.cpp is
compiled). It uses the tools/test framework without a SCons environment, the same framework as testsuite/SConscript.

The command line of a CMake target is fixed when the project is configured, so what changes from one run to the next is
read from environment variables, which default to the values of the configuration (the TESTSUITE_* cache variables,
see cmake/utils/options.cmake). E.g. in PowerShell:
   $env:TESTSUITE_PATTERNS="test_1234 test_1235"; cmake --build build --target testsuite

 TESTSUITE_PATTERNS           the tests to run, separated by spaces or semicolons: names, globs or groups as with
                              abuild, e.g. test_1234, "test_00*", testsuite:interactive_engine, or testsuite for all
 TESTSUITE_WORKERS            how many tests run in parallel
 TESTSUITE_UPDATE_REFERENCE   when true, the references of the tests run are updated
 TESTSUITE_OUTPUT             folder of the test results and reports
 TESTSUITE_JUNIT_NAME         name of the JUnit report (none when empty)
 TESTSUITE_REPORT_ONLY_FAILED when true, the HTML report only has the failed tests
 TESTSUITE_TIMELIMIT          time limit of each test, in seconds
 TESTSUITE_PASSES             passes of the tests (usd, hydra, hydra2), separated by spaces or semicolons
 TESTSUITE_TEST               name of the test that the maketest command creates, e.g. test_2900
'''

import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)

from test import Testsuite     # noqa: E402
from test.test import Test     # noqa: E402
from test.groups import Groups # noqa: E402
from utils import git, system  # noqa: E402


def to_bool(value):
    if isinstance(value, bool):
        return value
    return str(value).strip().upper() not in ('', '0', 'OFF', 'FALSE', 'NO', 'N', 'IGNORE', 'NOTFOUND')


def split_list(value):
    '''A list given as a string, separated by spaces or semicolons. Commas are part of the patterns of the tests, e.g.
    test_00*,test_01*:usd'''
    if isinstance(value, (list, tuple)):
        return [v for v in value if v]
    return [v for v in re.split(r'[\s;]+', str(value or '')) if v]


class Options(object):
    '''The options of a run: the environment variable TESTSUITE_<NAME> when set and not empty, else the value of the
    configuration'''
    def __init__(self, config):
        self.config = config

    def get(self, name, default=None):
        value = os.environ.get('TESTSUITE_' + name.upper(), '').strip()
        if value:
            return value
        value = self.config.get(name)
        return default if value is None or value == '' else value


def setup_environment(config):
    '''The environment of the tests: the variables of the configuration, and its folders before the ones of the
    environment of this process'''
    for name, value in config.get('environment', {}).items():
        # A list is joined with the path separator, its paths made native
        if isinstance(value, list):
            value = os.pathsep.join(os.path.normpath(v) if os.path.isabs(v) else v for v in value)
        os.environ[name] = value
    for name, paths in config.get('prepend_paths', {}).items():
        paths = [os.path.normpath(p) for p in paths]
        if os.environ.get(name):
            paths.append(os.environ[name])
        os.environ[name] = os.pathsep.join(paths)
    os.environ['ARNOLD_TESTSUITE_COMMON'] = os.path.join(config['source'], 'common')


def interactive_engine_unsupported_reason(config, usd_python):
    '''Why the python interactive render delegate tests (the 'interactive_engine' group) can't run, if they can't,
    see testsuite/common/interactive_engine_test.py and testsuite/SConscript'''
    if config.get('usd_build_mode') == 'static':
        return 'USD is static'
    if not to_bool(config.get('usd_has_python')):
        return 'USD has no python support'
    if not os.environ.get('TESTSUITE_PXR_PLUGINPATH_NAME') and not os.environ.get('PREFIX_TEST_RENDERDELEGATE'):
        return 'no render delegate'
    if not os.environ.get('INTERACTIVE_ENGINE_READBACK_PATH'):
        return 'no interactive_engine_readback module, build with BUILD_TESTSUITE_READBACK'
    if not usd_python:
        return 'no python interpreter for USD'
    try:
        completed = subprocess.run([usd_python, '-c', 'from pxr import UsdImagingGL'], env=os.environ.copy(),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, timeout=120)
    except (OSError, subprocess.SubprocessError) as error:
        return '{} can\'t be run: {}'.format(usd_python, error)
    if completed.returncode != 0:
        lines = completed.stdout.strip().splitlines()
        return '{} can\'t import UsdImagingGL: {}'.format(usd_python, lines[-1] if lines else 'error')
    return ''


def load_testsuite(config, options, skip_groups=None):
    usd_python = config.get('usd_python') or ''
    passes = split_list(options.get('passes')) or ['usd', 'hydra']
    tools = {'arnold': config['arnold_path'], 'usd_python': usd_python or sys.executable}
    programs = {name: [os.path.normpath(command[0])] + command[1:] for name, command in config.get('programs', {}).items()}
    return Testsuite.load(config['source'], tools, passes, skip_groups, programs)


def print_config_skips(testsuite, config, passes):
    '''A summary of what this configuration doesn't run, after the results, so that a run that passes isn't mistaken
    for one testing everything'''
    lines = []
    for reason, tests in getattr(testsuite, 'config_skips', []):
        lines.append('  {} test(s) need {}: {}'.format(len(tests), reason, ' '.join(tests)))
    for name, reason in sorted(config.get('passes_not_run', {}).items()):
        if name not in passes:
            lines.append("  the '{}' pass isn't run: {}".format(name, reason))
    if not lines:
        return
    system.print_safe('WARNING: this configuration doesn\'t run all the selected tests, see testsuite/CMakeLists.txt:',
        flush=True)
    for line in lines:
        system.print_safe(line, flush=True)


def command_run(config, options, patterns):
    usd_python = config.get('usd_python') or ''
    # The groups that this configuration can't run, from testsuite/CMakeLists.txt, and the interactive_engine group
    # when its python tests can't run
    skip_groups = dict(config.get('skip_groups', {}))
    if 'interactive_engine' not in skip_groups:
        reason = interactive_engine_unsupported_reason(config, usd_python)
        if reason:
            skip_groups['interactive_engine'] = reason
    testsuite = load_testsuite(config, options, skip_groups)

    target = os.path.abspath(options.get('output'))
    workers = int(options.get('workers', 1))
    timeout = float(options.get('timelimit', 60))
    reruns = int(options.get('reruns', 1))
    update_passes = ['usd'] if to_bool(options.get('update_reference', False)) else []
    print('Found {} tests in {}'.format(len(testsuite.tests_found), testsuite.source))
    print('Filtering tests with patterns: {} ...'.format(' '.join(patterns)))
    testsuite.prepare(
        path=target,
        patterns=patterns,
        env=None,
        timeout=timeout,
        update_passes=update_passes,
        kick_params=options.get('kick_params', '-v 6'),
        report_params={
            'project': 'arnold-usd',
            'arnold_version': config.get('arnold_version', ''),
            'revision': (git.sha1() or '')[:8] or 'not found',
            'repo_url': git.remote_url() or 'not found',
            'custom1_name': 'USD',
            'custom1_value': config.get('usd_version', ''),
        },
        # Keep the results of the other tests, as abuild does
        clean=False)
    if not testsuite.tests_prepared:
        print('ERROR: No tests found matching "{}"'.format(' '.join(patterns)))
        print_config_skips(testsuite, config, testsuite.passes)
        return 1
    # The tests can use the files of the common folder from the results folder (e.g. ../common)
    shutil.copytree(os.path.join(testsuite.source, 'common'), os.path.join(target, 'common'), dirs_exist_ok=True)

    action = 'update and run' if update_passes else 'run'
    print('Testsuite will {} {} tests with {} workers'.format(action, len(testsuite.tests_prepared), workers), flush=True)
    testsuite.run(workers=workers, timeout=timeout, reruns=reruns, update_passes=update_passes)

    if len(testsuite.tests_prepared) == 1:
        # As abuild, no report for a test run alone, whose output was shown
        test = testsuite.tests[testsuite.tests_prepared[0]]
        print_config_skips(testsuite, config, testsuite.passes)
        return 0 if test.status in (Test.Status.OK, Test.Status.SKIPPED) else 1
    testsuite.report_json()
    junit_name = options.get('junit_name')
    if junit_name:
        testsuite.report_junit_xml(junit_name, options.get('junit_url'))
    testsuite.report_html(only_failed_tests=to_bool(options.get('report_only_failed', False)))
    system.print_safe(testsuite.report_text(), flush=True)
    system.print_safe('View testsuite results at: file://{}'.format(os.path.join(target, 'index.html')), flush=True)
    print_config_skips(testsuite, config, testsuite.passes)
    return 1 if testsuite.failed(float(options.get('instability_threshold', 0.1)), verbose=True) else 0


def command_list(config, options, patterns):
    '''Lists the tests matching the patterns, with their summary (abuild testlist)'''
    testsuite = load_testsuite(config, options)
    names = sorted(testsuite.filter(testsuite.tests_found, patterns))
    for name in names:
        with open(os.path.join(testsuite.source, name, 'README'), 'r') as f:
            system.print_safe('{}: {}'.format(name, f.readline().strip()))
    system.print_safe('{} matches'.format(len(names)))
    return 0


def command_groups(config, options, patterns):
    '''Lists the groups of tests, with their number of tests (abuild testgroups)'''
    groups = Groups(os.path.join(config['source'], 'groups'))
    for group in sorted(groups.get()):
        system.print_safe('{}({})'.format(group, len(groups.get_tests(group))))
    return 0


def command_errors(config, options, patterns):
    '''Lists the tests that didn't pass in the results folder, with the errors and warnings of their logs (abuild
    testerrors)'''
    target = os.path.abspath(options.get('output'))
    for test_json in sorted(glob.glob(os.path.join(target, 'test_*', 'test_*.json'))):
        name = os.path.basename(os.path.dirname(test_json))
        if os.path.basename(test_json) != name + '.json':
            continue
        with open(test_json, 'r') as f:
            result = json.load(f).get('result')
        if result == Test.Status.OK:
            continue
        system.print_safe('{}: {}'.format(name, Test.Status.name.get(result, result)))
        for log in sorted(glob.glob(os.path.join(os.path.dirname(test_json), name + '.*.log'))):
            with open(log, 'r', errors='replace') as f:
                for line in f:
                    if 'error' in line.lower() or 'warning' in line.lower():
                        system.print_safe('  ' + line.rstrip('\n'))
    return 0


def command_maketest(config, options, patterns):
    '''Creates a new test from the templates of testsuite/common (abuild maketest)'''
    name = options.get('test') or (patterns[0] if patterns and patterns != ['testsuite'] else '')
    if not name:
        print('ERROR: give the name of the test to create with TESTSUITE_TEST, e.g. TESTSUITE_TEST=test_2900')
        return 1
    if not name.startswith('test_'):
        name = 'test_' + name
    path = os.path.join(config['source'], name)
    if os.path.exists(path):
        print('ERROR: Test {} already exists!'.format(name))
        return 1
    common = os.path.join(config['source'], 'common')
    os.makedirs(os.path.join(path, 'data'))
    os.makedirs(os.path.join(path, 'ref'))
    shutil.copy(os.path.join(common, 'README.template'), os.path.join(path, 'README'))
    shutil.copy(os.path.join(common, 'test.ass.template'), os.path.join(path, 'data', 'test.ass'))
    print('Created {}'.format(path))
    return 0


COMMANDS = {
    'run': command_run,
    'list': command_list,
    'groups': command_groups,
    'errors': command_errors,
    'maketest': command_maketest,
}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--config', required=True, help='JSON configuration generated by testsuite/CMakeLists.txt')
    parser.add_argument('command', nargs='?', default='run', choices=sorted(COMMANDS))
    parser.add_argument('patterns', nargs='*', help='tests to run, instead of TESTSUITE_PATTERNS')
    args = parser.parse_args(argv)

    with open(args.config, 'r') as f:
        config = json.load(f)
    options = Options(config)
    setup_environment(config)
    patterns = args.patterns or split_list(options.get('patterns')) or ['testsuite']
    return COMMANDS[args.command](config, options, patterns)


if __name__ == '__main__':
    sys.exit(main())
