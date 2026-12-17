# The testsuite target installs the build, then runs the tests of this folder against the install with
# tools/run_testsuite.py, which uses the same test framework as the SCons build (tools/test), without SCons. The tests
# whose data/test.cpp is a program are built here, see "Test programs" below.
#
# What changes from one run to the next (the tests to run, how many run in parallel, updating the references, the
# reports, ...) is read by tools/run_testsuite.py when the target is built, from environment variables that default to
# the TESTSUITE_* cache variables, so that it doesn't need a configure. E.g. in PowerShell:
#    $env:TESTSUITE_PATTERNS="test_1234 test_1235"; cmake --build build --target testsuite

# If the bundle is built it will be used instead of the procedural
if (BUILD_BUNDLE)
    set(_testsuite_proc_target ArnoldUsdBundle)
    set(_testsuite_proc_folder "${CMAKE_INSTALL_PREFIX}/${PREFIX_BUNDLE}")
else ()
    set(_testsuite_proc_target ${USD_PROCEDURAL_NAME}_proc)
    set(_testsuite_proc_folder "${CMAKE_INSTALL_PREFIX}/${PREFIX_PROCEDURAL}")
endif ()

if (BUILD_WITH_USD_STATIC)
    set(_testsuite_usd_build_mode static)
elseif (USD_MONOLITHIC_BUILD)
    set(_testsuite_usd_build_mode monolithic)
else ()
    set(_testsuite_usd_build_mode shared_libs)
endif ()
list(LENGTH CMAKE_OSX_ARCHITECTURES _testsuite_osx_arch_count)
set(_testsuite_universal OFF)
if (APPLE AND _testsuite_osx_arch_count GREATER 1)
    set(_testsuite_universal ON)
endif ()

# The python interpreter of USD, if it has one, runs the python interactive render delegate tests
# (testsuite/common/interactive_engine_test.py). The runner can run with any python 3.
set(_testsuite_usd_python "")
if (Python3_EXECUTABLE)
    set(_testsuite_usd_python "${Python3_EXECUTABLE}")
endif ()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_testsuite_python "${Python3_EXECUTABLE}")

# ==============================================================================
# usd_proc guard
# ==============================================================================
# A plugin named like the SDK's usd_proc, that installs no node, so that the tests never load the usd procedural shipped
# in the Arnold SDK. The runner appends its folder to ARNOLD_PLUGIN_PATH, see testsuite/common/usd_proc_guard.cpp. It is
# named with the extension of the SDK's usd_proc, as Arnold compares the full file names.
add_library(usd_proc_guard SHARED EXCLUDE_FROM_ALL "${CMAKE_CURRENT_SOURCE_DIR}/common/usd_proc_guard.cpp")
target_include_directories(usd_proc_guard PRIVATE "${ARNOLD_INCLUDE_DIR}")
target_link_libraries(usd_proc_guard PRIVATE "${ARNOLD_LIBRARY}")
set_target_properties(usd_proc_guard PROPERTIES
    PREFIX ""
    OUTPUT_NAME usd_proc
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/usd_proc_guard"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/usd_proc_guard"
    # Not next to the plugin, where Arnold would look at them
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/usd_proc_guard_lib"
    # Nor built by the Build Solution of Visual Studio, only by the testsuite target
    EXCLUDE_FROM_DEFAULT_BUILD ON
    FOLDER testsuite)

# ==============================================================================
# Test programs
# ==============================================================================
# A test with a data/test.cpp is run by its program. Its README selects how it's built, with
# PARAMS: {'program_env': '<name>'}, as in testsuite/SConscript:
#  - no program_env: a program using the Arnold API
#  - 'render_delegate': a program constructing the Hydra render delegate in C++ (e.g. test_2719). It also links the
#    render_delegate and common libraries, and USD.
#  - 'interactive_usd': an interactive USD test, whose test.cpp describes a scenario (a UsdStage and edits to render)
#    that testsuite/common/interactive_usd_test renders with the usd procedural and with the render delegate, see
#    interactive_usd_test.h. All these tests are linked in a single program, which runs the test named by its first
#    argument: with a static USD this avoids a link of the whole USD per test. The program and the procedural must
#    share the same USD, so with a static USD the program embeds the procedural and the hydra plugins, the same way
#    usd_proc does (see plugins/procedural/CMakeLists.txt), and with a shared USD it loads the installed ones.
# A test whose program isn't built by this configuration is skipped by the runner. The gtest unit tests (in the
# unit_* groups) are built by BUILD_UNIT_TESTS instead.
# The programs are only built by the testsuite target, all of them whatever tests are run: after the first build,
# running a test only rebuilds what changed.

#
# With a shared USD, a process can only have one copy of the render delegate: a second one registers the same USD types
# and debug symbols again, and USD aborts with "multiple debug symbol definitions for 'HDARNOLD_RENDER_SETTINGS'".
# Arnold loads the tested procedural in every test, which has a copy when it embeds hydra. So:
#  - with the bundle, which has the procedural and the render delegate, the 'render_delegate' programs link the
#    installed bundle, the one Arnold loads, and the 'interactive_usd' program loads it as the procedural and as the
#    hdArnold USD plugin.
#  - with a static USD, the procedural's USD and render delegate are private to it, and the 'interactive_usd' program
#    embeds the procedural.
#  - with a shared USD and the separate plugins, the procedural must be built without hydra
#    (ENABLE_HYDRA_IN_USD_PROCEDURAL=OFF): hydra in the procedural needs the hdArnold plugin, which has another copy
#    of the render delegate. Use the bundle to test hydra in the procedural with a shared USD.
set(_testsuite_render_delegate_supported OFF)
set(_testsuite_interactive_usd_supported OFF)
set(_testsuite_two_render_delegates OFF)
if (BUILD_BUNDLE)
    set(_testsuite_render_delegate_supported ON)
    if (ENABLE_PROCEDURAL_IN_BUNDLE)
        set(_testsuite_interactive_usd_supported ON)
    endif ()
elseif (BUILD_WITH_USD_STATIC)
    if (TARGET render_delegate AND (BUILD_RENDER_DELEGATE OR ENABLE_HYDRA_IN_USD_PROCEDURAL))
        set(_testsuite_render_delegate_supported ON)
    endif ()
    # The static procedural only embeds the hydra plugins with ENABLE_HYDRA_IN_USD_PROCEDURAL
    if (ENABLE_HYDRA_IN_USD_PROCEDURAL AND _testsuite_render_delegate_supported)
        set(_testsuite_interactive_usd_supported ON)
    endif ()
elseif (ENABLE_HYDRA_IN_USD_PROCEDURAL)
    set(_testsuite_two_render_delegates ON)
    message(WARNING "The testsuite can't test hydra in the procedural with a shared USD and the separate plugins: "
        "the procedural needs the render delegate plugin, and the two copies of the render delegate can't be loaded "
        "together. The hydra passes, the interactive_engine tests and the test programs of the 'render_delegate' and "
        "'interactive_usd' environments are skipped. Build the bundle (BUILD_BUNDLE), or the procedural without hydra "
        "(ENABLE_HYDRA_IN_USD_PROCEDURAL=OFF), to run them.")
elseif (BUILD_RENDER_DELEGATE)
    set(_testsuite_render_delegate_supported ON)
    set(_testsuite_interactive_usd_supported ON)
endif ()
if (_testsuite_universal)
    set(_testsuite_interactive_usd_supported OFF)
endif ()
set(_testsuite_scene_index OFF)
if (BUILD_SCENE_INDEX_PLUGIN OR (BUILD_BUNDLE AND ENABLE_SCENE_INDEX_IN_BUNDLE))
    set(_testsuite_scene_index ON)
endif ()

# The USD libraries of the render delegate, with a shared USD. A static USD is linked whole by the translator library.
set(_testsuite_render_delegate_usd_deps arch plug trace tf vt gf work sdf hf hd usdImaging usdLux pxOsd cameraUtil)
if (${USD_VERSION} VERSION_GREATER_EQUAL "0.25.05")
    list(APPEND _testsuite_render_delegate_usd_deps hdsi ts)
endif ()

# Links the libraries of a program of the 'render_delegate' or 'interactive_usd' environments
function(_testsuite_link_usd target)
    target_include_directories(${target} PRIVATE
        "${PROJECT_SOURCE_DIR}/libs/render_delegate"
        "${PROJECT_SOURCE_DIR}/libs/common")
    target_link_libraries(${target} PRIVATE common)
    if (BUILD_WITH_USD_STATIC)
        # Links the whole static USD, as for usd_proc
        target_link_libraries(${target} PRIVATE translator)
    else ()
        # usdUtils for UsdUtilsStageCache, through which the procedural finds the stage of an interactive test
        add_common_dependencies(TARGET_NAME ${target} USD_DEPENDENCIES ${_testsuite_render_delegate_usd_deps} usdUtils)
    endif ()
    target_link_libraries(${target} PRIVATE "${ARNOLD_LIBRARY}" ${TBB_LIBRARIES})
    if (LINUX)
        target_link_libraries(${target} PRIVATE dl pthread)
    elseif (APPLE AND BUILD_WITH_USD_STATIC)
        # A static USD's Arch library needs Foundation (NSTemporaryDirectory, objc_msgSend)
        target_link_libraries(${target} PRIVATE "-framework Foundation")
    endif ()
endfunction()

# Links the render delegate of a program of the 'render_delegate' environment
function(_testsuite_link_render_delegate target)
    if (NOT BUILD_BUNDLE)
        target_link_libraries(${target} PRIVATE render_delegate)
        return()
    endif ()
    # The render delegate of the bundle, which exports its API. Built with the same definitions, as they change its
    # classes, but without linking a copy of it.
    target_include_directories(${target} PRIVATE "$<TARGET_PROPERTY:render_delegate,INTERFACE_INCLUDE_DIRECTORIES>")
    target_compile_definitions(${target} PRIVATE "$<TARGET_PROPERTY:render_delegate,INTERFACE_COMPILE_DEFINITIONS>")
    target_link_libraries(${target} PRIVATE ArnoldUsdBundle)
    # The program must load the installed bundle, the one Arnold loads from ARNOLD_PLUGIN_PATH, not the one of the
    # build folder. On Windows, the runner puts its folder first in PATH.
    set_target_properties(${target} PROPERTIES BUILD_RPATH "${_testsuite_proc_folder}")
endfunction()

function(_testsuite_program_properties target output_dir)
    target_include_directories(${target} PRIVATE "${ARNOLD_INCLUDE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/common")
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${output_dir}"
        # Only built by the testsuite target, not by ALL_BUILD (EXCLUDE_FROM_ALL) nor by the Build Solution of Visual
        # Studio
        EXCLUDE_FROM_DEFAULT_BUILD ON
        FOLDER testsuite)
endfunction()

# JSON string of a value (a path, a name)
function(_testsuite_json_string out_var value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(${out_var} "\"${value}\"" PARENT_SCOPE)
endfunction()

# JSON list of strings
function(_testsuite_json_list out_var)
    set(_items "")
    foreach (_item IN LISTS ARGN)
        _testsuite_json_string(_json "${_item}")
        list(APPEND _items "${_json}")
    endforeach ()
    list(JOIN _items ", " _items)
    set(${out_var} "[${_items}]" PARENT_SCOPE)
endfunction()

set(_testsuite_programs_dir "${CMAKE_CURRENT_BINARY_DIR}/programs")
set(_testsuite_program_targets "")
set(_testsuite_programs_json "")   # "<test>": [<command line>] entries of the configuration
set(_testsuite_interactive_tests "")
set(_testsuite_interactive_sources "")

file(GLOB _testsuite_test_cpps CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test_*/data/test.cpp")
foreach (_cpp IN LISTS _testsuite_test_cpps)
    get_filename_component(_data_dir "${_cpp}" DIRECTORY)
    get_filename_component(_test_dir "${_data_dir}" DIRECTORY)
    get_filename_component(_test "${_test_dir}" NAME)
    set(_readme "${_test_dir}/README")
    if (NOT EXISTS "${_readme}")
        continue()
    endif ()
    # Reconfigure when the program_env of a test changes
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_readme}")
    file(READ "${_readme}" _readme_content)
    set(_program_env "")
    if (_readme_content MATCHES "'program_env'[ \t]*:[ \t]*'([A-Za-z0-9_]+)'")
        set(_program_env "${CMAKE_MATCH_1}")
    endif ()
    file(READ "${_cpp}" _cpp_content)
    if (_cpp_content MATCHES "gtest/gtest.h")
        continue()
    endif ()
    string(MAKE_C_IDENTIFIER "${_test}" _test_id)
    set(_target "testsuite_${_test_id}")

    if (_program_env STREQUAL "")
        add_executable(${_target} EXCLUDE_FROM_ALL "${_cpp}")
        target_link_libraries(${_target} PRIVATE "${ARNOLD_LIBRARY}")
    elseif (_program_env STREQUAL "render_delegate" AND _testsuite_render_delegate_supported)
        add_executable(${_target} EXCLUDE_FROM_ALL "${_cpp}")
        _testsuite_link_render_delegate(${_target})
        _testsuite_link_usd(${_target})
    elseif (_program_env STREQUAL "interactive_usd" AND _testsuite_interactive_usd_supported)
        # Linked below in the program shared by these tests, as test_entry_<test>()
        if (NOT _cpp_content MATCHES "INTERACTIVE_USD_TEST_MAIN")
            message(FATAL_ERROR "${_test}: data/test.cpp must define its entry point with INTERACTIVE_USD_TEST_MAIN() "
                "instead of main(), as the tests using the 'interactive_usd' program_env share a program")
        endif ()
        set_source_files_properties("${_cpp}" PROPERTIES COMPILE_DEFINITIONS "TEST_PROGRAM_ENTRY=test_entry_${_test_id}")
        list(APPEND _testsuite_interactive_tests "${_test}")
        list(APPEND _testsuite_interactive_sources "${_cpp}")
        continue()
    else ()
        # This configuration doesn't build this program_env, the runner skips the test
        continue()
    endif ()
    set_target_properties(${_target} PROPERTIES OUTPUT_NAME test)
    _testsuite_program_properties(${_target} "${_testsuite_programs_dir}/${_test}")
    list(APPEND _testsuite_program_targets ${_target})
    _testsuite_json_string(_json_test "${_test}")
    list(APPEND _testsuite_programs_json "${_json_test}: [\"$<TARGET_FILE:${_target}>\"]")
endforeach ()

if (_testsuite_interactive_tests)
    set(_target testsuite_interactive_usd)
    # Its main() runs the test named by its first argument, as the program generated by tools/test/testsuite.py
    set(_main "// Generated by testsuite/CMakeLists.txt, runs the test named by the first argument\n")
    string(APPEND _main "#include <cstdio>\n#include <cstring>\n\n")
    set(_main_tests "")
    foreach (_test IN LISTS _testsuite_interactive_tests)
        string(MAKE_C_IDENTIFIER "${_test}" _test_id)
        string(APPEND _main "int test_entry_${_test_id}(int, char**);\n")
        string(APPEND _main_tests "        {\"${_test}\", test_entry_${_test_id}},\n")
    endforeach ()
    string(APPEND _main "
int main(int argc, char** argv)
{
    struct Test { const char* name; int (*entry)(int, char**); };
    const Test tests[] = {
${_main_tests}    };
    if (argc >= 2) {
        for (const Test& test : tests) {
            if (std::strcmp(argv[1], test.name) == 0) {
                // The test gets the arguments following its name
                argv[1] = argv[0];
                return test.entry(argc - 1, argv + 1);
            }
        }
    }
    std::fprintf(stderr, \"Usage: %s <test>, with one of these tests:\\n\", argv[0]);
    for (const Test& test : tests)
        std::fprintf(stderr, \"  %s\\n\", test.name);
    return 1;
}
")
    # Only rewritten when it changes, not to rebuild it at every configure
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/interactive_usd_main.cpp.tmp" "${_main}")
    configure_file("${CMAKE_CURRENT_BINARY_DIR}/interactive_usd_main.cpp.tmp"
        "${CMAKE_CURRENT_BINARY_DIR}/interactive_usd_main.cpp" COPYONLY)

    add_executable(${_target} EXCLUDE_FROM_ALL
        "${CMAKE_CURRENT_BINARY_DIR}/interactive_usd_main.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/common/interactive_usd_test.cpp"
        ${_testsuite_interactive_sources})
    if (_testsuite_scene_index)
        target_compile_definitions(${_target} PRIVATE ENABLE_SCENE_INDEX)
    endif ()
    if (BUILD_WITH_USD_STATIC)
        # Embedded: the program has the procedural and the hydra plugins, linked as in usd_proc
        target_sources(${_target} PRIVATE
            "${PROJECT_SOURCE_DIR}/plugins/procedural/main.cpp"
            "${PROJECT_SOURCE_DIR}/plugins/procedural/asset_utils.cpp")
        target_include_directories(${_target} PRIVATE
            "${PROJECT_SOURCE_DIR}/plugins/procedural"
            "${PROJECT_SOURCE_DIR}/libs/translator/reader"
            "${PROJECT_SOURCE_DIR}/libs/translator/writer")
        target_compile_definitions(${_target} PRIVATE
            USD_PROCEDURAL_NAME=${USD_PROCEDURAL_NAME}
            ENABLE_HYDRA_IN_USD_PROCEDURAL
            INTERACTIVE_USD_EMBEDDED
            ARNOLD_HAS_SCENE_FORMAT_API)
        target_link_libraries(${_target} PRIVATE ndrObjects usdImagingArnoldObjects hdArnoldObjects)
        if (BUILD_SCENE_INDEX_PLUGIN)
            target_link_libraries(${_target} PRIVATE sceneIndexArnoldObjects)
        endif ()
        target_link_libraries(${_target} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,render_delegate>")
    else ()
        # Shared: the program only links USD, and loads the installed procedural and render delegate, or the bundle
        # that has both
        if (BUILD_BUNDLE)
            target_compile_definitions(${_target} PRIVATE INTERACTIVE_USD_PROCEDURAL_HYDRA)
        endif ()
    endif ()
    _testsuite_link_usd(${_target})
    _testsuite_program_properties(${_target} "${_testsuite_programs_dir}/interactive_usd")
    list(APPEND _testsuite_program_targets ${_target})
    foreach (_test IN LISTS _testsuite_interactive_tests)
        _testsuite_json_string(_json_test "${_test}")
        list(APPEND _testsuite_programs_json "${_json_test}: [\"$<TARGET_FILE:${_target}>\", ${_json_test}]")
    endforeach ()
endif ()

# ==============================================================================
# Configuration of tools/run_testsuite.py
# ==============================================================================

# The passes this configuration can't run, with why, for the summary of the runner
set(_testsuite_passes usd)
set(_testsuite_passes_not_run "")
set(_testsuite_skip_groups "")
if (_testsuite_two_render_delegates)
    set(_testsuite_two_render_delegates_reason
        "hydra in the procedural can't be tested with a shared USD and the separate plugins, build the bundle")
    _testsuite_json_string(_json_reason "${_testsuite_two_render_delegates_reason}")
    list(APPEND _testsuite_passes_not_run "\"hydra\": ${_json_reason}" "\"hydra2\": ${_json_reason}")
    list(APPEND _testsuite_skip_groups "\"interactive_engine\": ${_json_reason}")
elseif (NOT BUILD_BUNDLE AND NOT ENABLE_HYDRA_IN_USD_PROCEDURAL)
    # The procedural would render the hydra passes with the legacy reader, as the usd pass: they would test nothing,
    # and the tests written for hydra would fail
    set(_json_reason "\"the procedural is built without hydra, see ENABLE_HYDRA_IN_USD_PROCEDURAL\"")
    list(APPEND _testsuite_passes_not_run "\"hydra\": ${_json_reason}" "\"hydra2\": ${_json_reason}")
else ()
    list(APPEND _testsuite_passes hydra)
    if (_testsuite_scene_index)
        list(APPEND _testsuite_passes hydra2)
    else ()
        list(APPEND _testsuite_passes_not_run "\"hydra2\": \"no scene index plugin, see BUILD_SCENE_INDEX_PLUGIN\"")
    endif ()
endif ()
list(JOIN _testsuite_passes_not_run ", " _testsuite_passes_not_run)
list(JOIN _testsuite_skip_groups ", " _testsuite_skip_groups)
set(_testsuite_output "${TESTSUITE_OUTPUT}")
if (NOT _testsuite_output)
    set(_testsuite_output "${CMAKE_BINARY_DIR}/testsuite_results")
endif ()

# The environment of the tests. Lists are joined with the path separator of the platform by the runner.
set(_testsuite_env "")
macro (_testsuite_env_var name)
    _testsuite_json_list(_json_value ${ARGN})
    list(APPEND _testsuite_env "\"${name}\": ${_json_value}")
endmacro ()
_testsuite_env_var(USDIMAGINGGL_ENGINE_ENABLE_SCENE_INDEX 1)
# Read by the python tests, as set by the SCons build
_testsuite_env_var(ARNOLD_PATH "${ARNOLD_LOCATION}")
_testsuite_env_var(ARNOLD_BINARIES "${ARNOLD_BINARY_DIR}")
_testsuite_env_var(PREFIX_BIN "${CMAKE_INSTALL_PREFIX}/${PREFIX_BIN}")
_testsuite_env_var(PREFIX_PROCEDURAL "${_testsuite_proc_folder}")
# The procedural tested, loaded by Arnold from this folder, and the USD plugins of the schemas
_testsuite_env_var(TESTSUITE_ARNOLD_PLUGIN_PATH "${_testsuite_proc_folder}")
# With a shared USD and the separate plugins, also the render delegate plugin, e.g. for the interactive_engine tests
set(_testsuite_pxr_plugin_paths "${CMAKE_INSTALL_PREFIX}/${PREFIX_SCHEMA}" "${_testsuite_proc_folder}")
if (NOT BUILD_WITH_USD_STATIC AND NOT BUILD_BUNDLE AND BUILD_RENDER_DELEGATE AND NOT _testsuite_two_render_delegates)
    list(APPEND _testsuite_pxr_plugin_paths "${CMAKE_INSTALL_PREFIX}/${PREFIX_PLUGINS}")
endif ()
_testsuite_env_var(TESTSUITE_PXR_PLUGINPATH_NAME ${_testsuite_pxr_plugin_paths})
_testsuite_env_var(USD_PROCEDURAL_PATH "${_testsuite_proc_folder}/$<TARGET_FILE_NAME:${_testsuite_proc_target}>")
_testsuite_env_var(USD_PROCEDURAL_GUARD_PATH "$<TARGET_FILE_DIR:usd_proc_guard>")
# The arnold USD plugins that the interactive USD tests register, with a shared USD
if (BUILD_BUNDLE)
    _testsuite_env_var(PREFIX_TEST_RENDERDELEGATE "${_testsuite_proc_folder}" "${CMAKE_INSTALL_PREFIX}/${PREFIX_SCHEMA}")
else ()
    _testsuite_env_var(PREFIX_TEST_RENDERDELEGATE "${CMAKE_INSTALL_PREFIX}/${PREFIX_PLUGINS}" "${CMAKE_INSTALL_PREFIX}/${PREFIX_SCHEMA}")
endif ()
if (TARGET interactive_engine_readback)
    _testsuite_env_var(INTERACTIVE_ENGINE_READBACK_PATH "${CMAKE_INSTALL_PREFIX}/${PREFIX_TESTSUITE_PYTHON}")
endif ()
list(JOIN _testsuite_env ",\n    " _testsuite_env)

# The folders of the libraries and executables of the tests, before the ones of the environment
_testsuite_json_list(_json_library_paths
    "${USD_LOCATION}/lib" "${USD_LOCATION}/bin" "${ARNOLD_LOCATION}/bin" "${_testsuite_proc_folder}")
_testsuite_json_list(_json_python_paths "${ARNOLD_PYTHON_DIR}" "${USD_LOCATION}/lib/python")

list(JOIN _testsuite_programs_json ",\n    " _testsuite_programs_json)
_testsuite_json_string(_json_source "${CMAKE_CURRENT_SOURCE_DIR}")
_testsuite_json_string(_json_arnold "${ARNOLD_LOCATION}")
_testsuite_json_string(_json_output "${_testsuite_output}")
_testsuite_json_string(_json_usd_python "${_testsuite_usd_python}")
_testsuite_json_string(_json_patterns "${TESTSUITE_PATTERNS}")
_testsuite_json_string(_json_workers "${TESTSUITE_WORKERS}")
_testsuite_json_string(_json_timelimit "${TESTSUITE_TIMELIMIT}")
_testsuite_json_string(_json_junit_name "${TESTSUITE_JUNIT_NAME}")
_testsuite_json_string(_json_report_only_failed "${TESTSUITE_REPORT_ONLY_FAILED}")
_testsuite_json_string(_json_usd_has_python "${USD_HAS_PYTHON}")
_testsuite_json_string(_json_arnold_version "${ARNOLD_VERSION}")
_testsuite_json_string(_json_usd_version "${USD_VERSION}")
_testsuite_json_list(_json_passes ${_testsuite_passes})


set(_testsuite_config "${CMAKE_CURRENT_BINARY_DIR}/testsuite_$<CONFIG>.json")
file(GENERATE OUTPUT "${_testsuite_config}" CONTENT "{
  \"source\": ${_json_source},
  \"arnold_path\": ${_json_arnold},
  \"output\": ${_json_output},
  \"passes\": ${_json_passes},
  \"passes_not_run\": {${_testsuite_passes_not_run}},
  \"skip_groups\": {${_testsuite_skip_groups}},
  \"usd_build_mode\": \"${_testsuite_usd_build_mode}\",
  \"usd_has_python\": ${_json_usd_has_python},
  \"usd_python\": ${_json_usd_python},
  \"arnold_version\": ${_json_arnold_version},
  \"usd_version\": ${_json_usd_version},
  \"patterns\": ${_json_patterns},
  \"workers\": ${_json_workers},
  \"timelimit\": ${_json_timelimit},
  \"junit_name\": ${_json_junit_name},
  \"report_only_failed\": ${_json_report_only_failed},
  \"kick_params\": \"-v 6\",
  \"reruns\": 1,
  \"instability_threshold\": 0.1,
  \"environment\": {
    ${_testsuite_env}
  },
  \"prepend_paths\": {
    \"PATH\": ${_json_library_paths},
    \"LD_LIBRARY_PATH\": ${_json_library_paths},
    \"DYLD_LIBRARY_PATH\": ${_json_library_paths},
    \"PYTHONPATH\": ${_json_python_paths}
  },
  \"programs\": {
    ${_testsuite_programs_json}
  }
}
")

# ==============================================================================
# Targets
# ==============================================================================

set(_testsuite_runner "${_testsuite_python}" "${PROJECT_SOURCE_DIR}/tools/run_testsuite.py" --config "${_testsuite_config}")

# Only the procedural reads the schemas from its own folder
set(_testsuite_copy_schemas "")
if (BUILD_PROCEDURAL)
    set(_testsuite_copy_schemas COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_INSTALL_PREFIX}/${PREFIX_SCHEMA}/usdArnold" "${CMAKE_INSTALL_PREFIX}/${PREFIX_PROCEDURAL}/usd")
endif ()

add_custom_target(testsuite
    # The tests run against the install of this build
    COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" "$<$<BOOL:$<CONFIG>>:--config;$<CONFIG>>"
        --prefix "${CMAKE_INSTALL_PREFIX}"
    ${_testsuite_copy_schemas}
    COMMAND ${_testsuite_runner} run
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    # Shows the output of the tests while they run, rather than once they're all done (e.g. with Ninja)
    USES_TERMINAL
    VERBATIM
    COMMAND_EXPAND_LISTS)
foreach (_tested_target ${_testsuite_proc_target} interactive_engine_readback usd_proc_guard ${_testsuite_program_targets})
    if (TARGET ${_tested_target})
        add_dependencies(testsuite ${_tested_target})
    endif ()
endforeach ()

# The install of the testsuite target installs every target, so it builds what the all target builds. This is done at
# the end of the configure of the project, once all its targets are declared.
function(_testsuite_depend_on_all directory)
    get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach (_target IN LISTS _targets)
        get_target_property(_type ${_target} TYPE)
        get_target_property(_excluded ${_target} EXCLUDE_FROM_ALL)
        if (NOT _target STREQUAL "testsuite" AND NOT _type STREQUAL "INTERFACE_LIBRARY" AND NOT _excluded)
            add_dependencies(testsuite ${_target})
        endif ()
    endforeach ()
    get_property(_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach (_subdirectory IN LISTS _subdirectories)
        _testsuite_depend_on_all("${_subdirectory}")
    endforeach ()
endfunction()
cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL _testsuite_depend_on_all "${PROJECT_SOURCE_DIR}")

# The other commands of the runner, as the abuild targets of the same names: testlist lists the tests of
# TESTSUITE_PATTERNS, testgroups the groups, testerrors the tests that failed in the results, and maketest creates the
# test named by TESTSUITE_TEST from the templates of the common folder.
foreach (_command list groups errors maketest)
    set(_name test${_command})
    if (_command STREQUAL "maketest")
        set(_name maketest)
    endif ()
    add_custom_target(${_name}
        COMMAND ${_testsuite_runner} ${_command}
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        USES_TERMINAL
        VERBATIM)
endforeach ()
