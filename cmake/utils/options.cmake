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

# When using a static build of USD, set BUILD_WITH_USD_STATIC to ON
# The following options are related to the USD configuration
option(BUILD_WITH_USD_STATIC "USD is built as a static, monolithic library." OFF)
option(USD_MONOLITHIC_BUILD "Monolithic build was used for USD." OFF)
option(TBB_STATIC_BUILD "TBB is built as a static library." OFF)
option(TBB_NO_EXPLICIT_LINKAGE "Explicit linkage of TBB libraries is disabled on windows." OFF)
option(BUILD_USE_CUSTOM_BOOST "Using a custom boost layout." OFF)
option(BUILD_BOOST_ALL_NO_LIB "Disable linking of boost libraries from boost headers." OFF)
option(BUILD_DISABLE_CXX11_ABI "Disable the use of the new CXX11 ABI" OFF)
option(BUILD_HEADERS_AS_SOURCES "Add headers are source files to the target to help when generating IDE projects." OFF)
option(BUILD_USE_PYTHON3 "Use python 3." ON)

# When building with USD static library, you will need to add the usd static dependencies in the build as well. They can be passed using the following variables:
set(USD_TRANSITIVE_STATIC_LIBS "" CACHE STRING "Usd transitive static libraries to embed in the procedural when usd is built in static monolithic. List of elements separated by a semi colon")
set(USD_TRANSITIVE_SHARED_LIBS "" CACHE STRING "Usd transitive libraries to link with. List of elements separated by a semi colon")
set(USD_TRANSITIVE_INCLUDE_DIRS "" CACHE STRING "Usd transitive include directory to compile with. List of elements separated by a semi colon")

# Plugins to build:
option(BUILD_BUNDLE "Build all the plugins in a bundle" OFF)
option(BUILD_SCENE_INDEX_PLUGIN "Build the scene index plugin" OFF)
option(BUILD_RENDER_DELEGATE "Builds the Render Delegate" ON)
option(BUILD_NDR_PLUGIN "Builds the NDR Plugin" ON)
option(BUILD_PROCEDURAL "Builds the Procedural" ON)
option(BUILD_PROC_SCENE_FORMAT "Enables the Procedural Scene format" ON)
option(BUILD_USD_IMAGING_PLUGIN "Builds the USD Imaging plugins" ON)
option(BUILD_SCHEMAS "Builds the USD Schemas" ON)
# Small helper class (HdArnoldHoudiniLogger, see libs/render_delegate/houdini/) composed
# into the one shared HdArnoldRenderDelegate, that bridges Arnold's AiMsg log and Pixar's
# Tf diagnostics into Houdini's Log Viewer panel. Not a separate delegate or
# plugin. Off by default: only the htoa build turns this on, so vanilla/Maya/Katana builds
# never compile or link it, and libs/common stays Houdini/HDK-free. Requires a Houdini
# build (HOUDINI_LOCATION), and links libHoudiniUT.
option(BUILD_HOUDINI_LOGGER "Build the Houdini-only Arnold/Tf log bridge helper" OFF)
set(HOUDINI_LOGGER_NAME "Arnold Delegate" CACHE STRING
    "Log Viewer source name used by BUILD_HOUDINI_LOGGER")


# Build additions
option(BUILD_DOCS "Builds the Documentation" OFF)
option(BUILD_TESTSUITE "Builds the testsuite" OFF)
option(BUILD_UNIT_TESTS "Build the unit tests" OFF)
option(BUILD_USDGENSCHEMA_ARNOLD "Build and use a custom usdgenschema" OFF)
set(SCHEMA_GEN_TIMEOUT "300" CACHE STRING
    "Timeout in seconds for each schema-generation hython/python subprocess (a Houdini/Arnold license-server problem hangs rather than fails).")
option(BUILD_TURNTABLE "Build the turntable tool" OFF)
# The python module the interactive render delegate tests read the AOVs back with (libs/test_support). Needs a
# shared USD with python support, and is installed under PREFIX_TESTSUITE_PYTHON.
option(BUILD_TESTSUITE_READBACK "Build the readback python module of the interactive render delegate tests" OFF)
# With a static USD, the procedural only finds the USD plugins installed next to it, e.g. the Autodesk asset resolver
# of USD_LOCATION/plugin/usd, which the tests reading or writing USD files need.
option(INSTALL_USD_PLUGIN_RESOURCES "With a static USD, also install the content of USD_LOCATION/plugin/usd with the procedural" OFF)

# Configurations:
option(ENABLE_HYDRA_IN_USD_PROCEDURAL "Enable hydra in the procedural" ON)
option(ENABLE_SHARED_ARRAYS "Enable using shared arrays" OFF)
# Unrelated to BUILD_SCENE_INDEX_PLUGIN / ENABLE_SCENE_INDEX_IN_BUNDLE: those say whether the
# scene index filters are compiled in, which Hydra 1 needs too. This one only picks the
# default traversal mode, and USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX still overrides it.
option(ENABLE_HYDRA2 "Traverse the stage with the scene index (Hydra 2) by default" ON)
option(ENABLE_SCENE_INDEX_IN_BUNDLE "Add the scene index filters in the bundle" OFF)
# The bundle embeds the procedural alongside the USD/Hydra plugins. Hosts that ship the
# procedural from an Arnold distribution instead only want the plugins, and embedding a
# second copy would duplicate it and make the bundle something Arnold has to discover as
# well as USD. ON preserves the existing behaviour.
option(ENABLE_PROCEDURAL_IN_BUNDLE "Include the Arnold procedural in the bundle" ON)
# The usdArnold schema library (the procedural compute extent functions) is built as a
# separate library by default. When enabled, its code is linked in the bundle instead and the
# schema plugInfo.json loads the bundle.
option(ENABLE_SCHEMAS_IN_BUNDLE "Add the usdArnold schema library in the bundle" OFF)
option(ENABLE_TRACING "Enable USD trace instrumentation (TRACE_FUNCTION/TRACE_SCOPE)." OFF)
if (NOT ENABLE_TRACING)
    # Apply globally, matching SConstruct:386-387 which appends TRACE_ENABLE=0 to the
    # whole environment. libs/render_delegate sets it on its own target, so the
    # delegate is covered but nodeRegistryArnold, sceneIndexArnold and
    # usdImagingArnold are not, and they end up with USD trace instrumentation
    # compiled in where the SCons build has none.
    add_compile_definitions(TRACE_ENABLE=0)
endif()
# Matches ENABLE_SYMBOLS in the SConstruct, where opt is the mode with no debug info. Here
# Release and MinSizeRel are the configurations without it.
option(ENABLE_SYMBOLS "Keep what separate symbol files are made from after the build: debug info in Release and MinSizeRel, a build-id on Linux, the installed .pdb of each binary in MSVC Release and MinSizeRel builds, and the debug map of the procedural on macOS." OFF)
option(MTOA_BUILD "Build MtoA-specific plugins (e.g. the ai<Name> primvar remap scene index)" OFF)
if (MTOA_BUILD AND BUILD_BUNDLE)
    # The MtoA primvar remap SIP is useful only if the scene index ships in the bundle.
    set(ENABLE_SCENE_INDEX_IN_BUNDLE ON CACHE BOOL "Add the scene index filters in the bundle" FORCE)
endif()

option(HOUDINI_BUILD "Build Houdini-specific plugins (e.g. scene index filters). Enabled automatically when HOUDINI_LOCATION is set" OFF)
if (HOUDINI_LOCATION)
    set(HOUDINI_BUILD ON CACHE BOOL "Build Houdini-specific plugins" FORCE)
endif()

option(DIRECT_OUTPUTS_CPU_BUFFER "If true, the accelerated viewport is read back into CPU buffers through Map() instead of GL textures through GetResource(), for hosts that no longer display the latter" OFF)

option(HYDRA_NORMALIZE_DEPTH "If true, return a normalized depth by using the P AOV. Otherwise, simply return the Z AOV for the depth" OFF)

option(ZERO_DEPTH_BACKGROUND "If true, write 0.0 in the depth AOV for background pixels (Z at or beyond the camera far_clip) rather than Arnold's raw Z value, as Houdini expects. Off by default so existing hosts (e.g. mayaHydra) keep their current behavior unless they opt in" OFF)

set(USD_OVERRIDE_PLUGINPATH_NAME "PXR_PLUGINPATH_NAME" CACHE STRING "Override the plugin path name for the USD libraries. Used when running the testsuite with a static procedural")

set(PREFIX_PROCEDURAL "procedural" CACHE STRING "Directory to install the procedural under.")
set(PREFIX_PLUGINS "plugin" CACHE STRING "Directory to install the plugins (Hydra and Ndr) under.")
set(PREFIX_BUNDLE "bundle" CACHE STRING "Directory to install the bundled plugins under.")
set(PREFIX_HEADERS "include" CACHE STRING "Directory to install the headers under.")
set(PREFIX_SCHEMA "schema" CACHE STRING "Directory to install the schemas under.")
set(PREFIX_BIN "bin" CACHE STRING "Directory to install the binaries under.")
set(PREFIX_DOCS "docs" CACHE STRING "Directory to install the documentation under.")
set(PREFIX_TESTSUITE_PYTHON "testsuite/python" CACHE STRING "Directory to install the python modules of the tests under.")
# The options of the testsuite target. They're defaults: an environment variable of the same name overrides each one
# when the target is built, without reconfiguring, e.g. TESTSUITE_PATTERNS="test_1234 test_1235" to run two tests. See
# tools/run_testsuite.py, which also reads TESTSUITE_UPDATE_REFERENCE and TESTSUITE_PASSES from the environment.
set(TESTSUITE_PATTERNS "testsuite" CACHE STRING "Tests run by the testsuite target, as abuild targets: test names, globs or groups (e.g. testsuite:interactive_engine), separated by spaces or semicolons.")
# 8 rather than the number of cores, as each test renders: more makes the timings and the failures unreliable
set(TESTSUITE_WORKERS "8" CACHE STRING "Number of tests run in parallel by the testsuite target.")
# Reports and limits of the testsuite target, given to abuild only when set (the SCons variables TESTSUITE_OUTPUT,
# JUNIT_TESTSUITE_NAME, REPORT_ONLY_FAILED_TESTS and TIMELIMIT), e.g. for a CI writing a JUnit report.
set(TESTSUITE_OUTPUT "" CACHE PATH "Folder the testsuite target writes the test results and reports to (abuild's default when empty).")
set(TESTSUITE_JUNIT_NAME "" CACHE STRING "Name of the JUnit report of the testsuite target (no JUnit name when empty).")
option(TESTSUITE_REPORT_ONLY_FAILED "Keep only the results of the failed tests in the reports of the testsuite target" OFF)
set(TESTSUITE_TIMELIMIT "" CACHE STRING "Time limit of each test of the testsuite target, in seconds (abuild's default when empty).")

set(TEST_DIFF_HARDFAIL "0.0157" CACHE STRING "Hard failure of an image comparison test.")
set(TEST_DIFF_FAIL "0.00001" CACHE STRING "Failure of an image comparison test.")
set(TEST_DIFF_FAILPERCENT "33.334" CACHE STRING "Failure percentage of an image comparison test.")
set(TEST_DIFF_WARNPERCENT "0.0" CACHE STRING "Warning percentage of an image comparison test.")
set(TEST_RESOLUTION "160 120" CACHE STRING "Resolution of unit tests.")
set(TEST_MAKE_THUMBNAILS "Enables the generation of test thumbnails." ON)
option(TEST_WITH_HYDRA "Run the tests using the hydra procedural." OFF)

set(USD_PROCEDURAL_NAME "usd" CACHE STRING "Name of the usd procedural node.")

