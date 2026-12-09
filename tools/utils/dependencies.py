# vim: filetype=python
# Copyright 2022 Autodesk, Inc.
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
import os
from . import build_tools
from . import system

def get_boost_lib(env, lib):
    return env['BOOST_LIB_NAME'] % lib

def add_optional_libs(env, libs):
    if env['USD_HAS_PYTHON_SUPPORT']:
        libs += [env['PYTHON_LIBRARY']]
        if env['USD_VERSION_INT'] < 2411:
            libs += [get_boost_lib(env, 'python')]
    
    return libs

def get_tbb_lib(env):
    return env['TBB_LIB_NAME'] % 'tbb'

def add_plugin_deps(env, sources, libs, needs_dl):
    if env['USD_BUILD_MODE'] == 'monolithic':
        usd_deps = [
            env['USD_MONOLITHIC_LIBRARY'],
            get_tbb_lib(env),
        ]
        if needs_dl and system.is_linux:
            usd_deps = libs + ['dl']
        return (sources, add_optional_libs(env, usd_deps))
    else:
        usd_deps = [get_tbb_lib(env)]
        usd_libs, usd_sources = build_tools.link_usd_libraries(env, libs)
        usd_deps = usd_deps + usd_libs
        source_files = sources + usd_sources
        if needs_dl and system.is_linux:
            usd_deps = usd_deps + ['dl']
        return (source_files, add_optional_libs(env, usd_deps))

# Returns a list of usd dependencies and source files.
def render_delegate(env, sources):
    if env['USD_BUILD_MODE'] == 'static':
        # Static builds rely on a single monolithic static library, same as
        # translator() below -- there are no per-module usd_<lib> archives to link
        # against individually.
        if system.is_windows:
            # -WHOLEARCHIVE: pulls in every object file from libusd_m, including
            # ones this particular target may not otherwise reference (e.g. the
            # Alembic reader, Arch's stack-trace/file-access code) -- unlike a
            # normal static lib, the linker can't drop the unused ones. So, same
            # as plugins/procedural/SConscript's static-Windows branch, we need
            # both the system libs those pull in and EXTRA_STATIC_LIBS (Alembic,
            # MaterialX, ...) whole-archived alongside libusd_m.
            usd_deps = [
                '-WHOLEARCHIVE:libusd_m',
                get_tbb_lib(env),
                'Ws2_32',
                'Dbghelp',
                'Shlwapi',
                'advapi32',
            ]
            extra_static_libs = env.get('EXTRA_STATIC_LIBS')
            if extra_static_libs:
                for extra_lib in extra_static_libs.split(';'):
                    usd_deps.append('-WHOLEARCHIVE:{}'.format(extra_lib))
        else:
            usd_deps = ['libusd_m', get_tbb_lib(env)]
            if system.is_linux:
                # Not whole-archived here, so only symbols actually referenced
                # get pulled from libusd_m -- but this target does reference
                # Arch's stack-trace code, which needs pthread_join.
                usd_deps = usd_deps + ['dl', 'pthread']
        return (sources, add_optional_libs(env, usd_deps))
    usd_libs = [
        'arch',
        'plug',
        'trace',
        'tf',
        'vt',
        'gf',
        'work',
        'hf',
        'hd',
        'sdf',
        'usdImaging',
        'usdLux',
        'pxOsd',
        'cameraUtil',
        'usd', # common/rendersettings_utils.h
        'usdGeom', # common/rendersettings_utils.h
        'usdRender', # common/rendersettings_utils.h
        'pcp', # common
        'usdShade', # common
    ]
    if env['USD_VERSION_INT'] < 2005:
        usd_libs.append('hdx')
    if env['USD_VERSION_INT'] >= 2411:
        usd_libs += ['boost','python',]
    if env['USD_VERSION_INT'] >= 2505:
        usd_libs += ['hdsi','ts',]

    # needed for fast viewport code path, unless it reads into CPU buffers
    if env['USD_BUILD_MODE'] != 'static' and not env['DIRECT_OUTPUTS_CPU_BUFFER']:
        usd_libs += ['hgi', 'hgiGL', 'garch']

    source_files, usd_deps = add_plugin_deps(env, sources, usd_libs, True)
    # garch/hgiGL pull in Arch's stack-trace/file-access code, which needs pthread_join
    # on Linux (it must come after garch/tbb on the link line, since they're static
    # archives that don't carry their own system-lib dependencies) and SymInitialize/
    # SymFromAddr/gethostname/OpenProcessToken on Windows.
    if system.is_linux:
        usd_deps = usd_deps + ['pthread']
    elif system.is_windows:
        usd_deps = usd_deps + ['Ws2_32', 'Dbghelp', 'Shlwapi', 'advapi32']
    return (source_files, usd_deps)


# This only works with monolithic and shared usd dependencies.
def ndr_plugin(env, sources):
    usd_libs = [
        'arch',
        'tf',
        'gf',
        'vt',
        'sdr',
        'sdf',
        'usd',
        'usdGeom', # common
        'usdRender', # common
        'pcp', # common
        'usdShade', # common
    ]
    if env['USD_VERSION_INT'] >= 2411:
        usd_libs += ['boost','python',]
    if env['USD_VERSION_INT'] < 2508:
        usd_libs += ['ndr',]
    return add_plugin_deps(env, sources, usd_libs, False)

def schemas_library(env, sources):
    usd_libs = [
        'ar',
        'arch',
        'gf',
        'plug',
        'tf',
        'vt',
        'work', # UsdGeomBBoxCache's inline destructor
        'sdf',
        'usd',
        'usdGeom',
    ]
    # USD headers reference pxr_boost::python from 24.11, when USD is built with python
    if env['USD_VERSION_INT'] >= 2411 and env['USD_HAS_PYTHON_SUPPORT']:
        usd_libs += ['boost','python',]
    return add_plugin_deps(env, sources, usd_libs, False)

def usd_imaging_plugin(env, sources):
    usd_libs = [
        'ar',
        'arch',
        'plug',
        'tf',
        'trace',
        'vt',
        'gf',
        'work',
        'sdf',
        'sdr',
        'hf',
        'hd',
        'hdsi',
        'usd',
        'usdGeom',
        'usdImaging',
        'usdLux',
        'usdShade',
        'usdRender', # common/rendersettings_utils.h
        'pcp', # common
    ]
    if env['USD_VERSION_INT'] >= 2411:
        usd_libs += ['boost','python',]
    if env['USD_VERSION_INT'] >= 2505:
        usd_libs += ['ts',]
    if env['USD_VERSION_INT'] < 2508:
        usd_libs += ['ndr',]
    return add_plugin_deps(env, sources, usd_libs, True)

def scene_index_plugin(env, sources):
    usd_libs = [
        'ar',
        'arch',
        'plug',
        'tf',
        'trace',
        'vt',
        'gf',
        'work',
        'sdf',
        'sdr',
        'hf',
        'hd',
        'hdsi',
        'usdSkel',
        'usd',
        'usdGeom',
        'usdImaging',
        'usdLux',
        'usdShade',
        'usdRender', # common/rendersettings_utils.h
        'pcp', # common
    ]
    if env['USD_VERSION_INT'] >= 2411:
        usd_libs += ['boost','python',]
    if env['USD_VERSION_INT'] >= 2505:
        usd_libs += ['ts',]
    if env['USD_VERSION_INT'] < 2508:
        usd_libs += ['ndr',]
    return add_plugin_deps(env, sources, usd_libs, True)


def translator(env, sources):
    if env['USD_BUILD_MODE'] == 'monolithic':
        usd_deps = [
            'usd_translator',
            env['USD_MONOLITHIC_LIBRARY'],
            get_tbb_lib(env),
        ]
        return (sources, add_optional_libs(env, usd_deps))
    elif env['USD_BUILD_MODE'] == 'static':
        # static builds rely on a monolithic static library
        if system.is_windows:
            usd_deps = [
                '-WHOLEARCHIVE:libusd_m',
                get_tbb_lib(env),
                'Ws2_32',
                'Dbghelp',
                'Shlwapi',
                'advapi32'
            ]
            # Same reasoning as render_delegate()'s static-Windows branch above:
            # -WHOLEARCHIVE:libusd_m pulls in objects (e.g. the Alembic reader)
            # whose symbols only resolve if EXTRA_STATIC_LIBS is whole-archived too.
            extra_static_libs = env.get('EXTRA_STATIC_LIBS')
            if extra_static_libs:
                for extra_lib in extra_static_libs.split(';'):
                    usd_deps.append('-WHOLEARCHIVE:{}'.format(extra_lib))
        else:
            usd_deps = [
                'libusd_m', 
                get_tbb_lib(env),
            ]

            if system.is_linux:
                usd_deps = usd_deps + ['dl', 'pthread']
        return (sources, add_optional_libs(env, ['usd_translator'] + usd_deps))
    else:  # shared libs
        usd_libs = [
            'sdf',
            'tf',
            'usd',
            'ar',
            'usdGeom',
            'usdShade',
            'usdUtils',
            'vt',
            'usdLux',
            'gf',
            'usdVol',
            'usdSkel',
            'usdRender',
            'work',
        ]

        if env['USD_VERSION_INT'] >= 2411:
            usd_libs += ['boost','python',]
        
        usd_deps = [get_tbb_lib(env)]

        usd_libs, usd_sources = build_tools.link_usd_libraries(env, usd_libs)
        source_files = sources + usd_sources
        return (source_files, add_optional_libs(env, ['usd_translator'] + usd_deps + usd_libs))
