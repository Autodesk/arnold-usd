set(SRC
    main.cpp
    asset_utils.cpp)

set(PROC_NAME "${USD_PROCEDURAL_NAME}_proc")

add_library(${PROC_NAME} SHARED ${SRC})
set_target_properties(${PROC_NAME} PROPERTIES PREFIX "")


target_include_directories(${PROC_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/translator/reader")
target_include_directories(${PROC_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/translator/writer")

target_compile_definitions(${PROC_NAME} PRIVATE USD_PROCEDURAL_NAME=${USD_PROCEDURAL_NAME})
target_compile_definitions(${PROC_NAME} PRIVATE ARNOLD_HAS_SCENE_FORMAT_API)

if (LINUX)
    string(APPEND CMAKE_SHARED_LINKER_FLAGS " -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/plugin.map -Wl,--exclude-libs=ALL")
endif ()

# Hiding exported symbols
if (LINUX)
    target_compile_options(${PROC_NAME} PRIVATE -fvisibility=hidden)
elseif (APPLE)
    if (BUILD_WITH_USD_STATIC)
        if (${ARNOLD_VERSION} VERSION_GREATER_EQUAL "6.0.3.0")
            target_link_options(${PROC_NAME} PRIVATE
                "LINKER:-x"
                "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/macos_export_list")
            # -S leaves out the debug map, which dsymutil needs to make a .dSYM
            if (NOT ENABLE_SYMBOLS)
                target_link_options(${PROC_NAME} PRIVATE "LINKER:-S")
            endif ()
        endif ()
    endif ()
endif ()

if (ENABLE_HYDRA_IN_USD_PROCEDURAL)
    target_compile_definitions(${PROC_NAME} PUBLIC ENABLE_HYDRA_IN_USD_PROCEDURAL=1)
endif()

if (BUILD_SCENE_INDEX_PLUGIN OR ENABLE_SCENE_INDEX_IN_BUNDLE)
    target_compile_definitions(${PROC_NAME} PUBLIC ENABLE_SCENE_INDEX=1)
endif()

# LINK
target_link_libraries(${PROC_NAME} PRIVATE translator common)
if (ENABLE_HYDRA_IN_USD_PROCEDURAL)
    target_link_libraries(${PROC_NAME} PRIVATE ndrObjects usdImagingArnoldObjects hdArnoldObjects)
    if (BUILD_SCENE_INDEX_PLUGIN OR ENABLE_SCENE_INDEX_IN_BUNDLE)
        target_link_libraries(${PROC_NAME} PRIVATE sceneIndexArnoldObjects)
    endif()
    target_link_libraries(${PROC_NAME} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,render_delegate>")
    if (NOT BUILD_WITH_USD_STATIC)
        target_link_libraries(${PROC_NAME} PRIVATE usdImaging)
        if (${USD_VERSION} VERSION_GREATER_EQUAL "0.25.05")
            target_link_libraries(${PROC_NAME} PRIVATE hdsi;ts)
        endif ()
    endif()
endif()

if (APPLE OR LINUX)
    target_link_libraries(${PROC_NAME} PRIVATE dl)
endif ()

# TODO: Normally TBB should have already been added by add_common_dependencies on the dependent libraries,
# we need to investigate why this is not the case.
target_link_libraries(${PROC_NAME} PRIVATE ${TBB_LIBRARIES})

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${SRC} ${HDR})

install(TARGETS ${PROC_NAME}
    DESTINATION "${PREFIX_PROCEDURAL}")
install_symbols(${PROC_NAME} "${PREFIX_PROCEDURAL}")

if (BUILD_WITH_USD_STATIC)
    # We need to install the plugInfos for the included usd plugins coming with the static usd lib.
    install(DIRECTORY "${USD_LIBRARY_DIR}/usd"
            DESTINATION "${PREFIX_PROCEDURAL}")
    # The plugins of the USD distribution (e.g. the Autodesk asset resolver), as the SCons build does
    if (INSTALL_USD_PLUGIN_RESOURCES AND EXISTS "${USD_LOCATION}/plugin/usd")
        install(DIRECTORY "${USD_LOCATION}/plugin/usd"
                DESTINATION "${PREFIX_PROCEDURAL}")
    endif ()

    if (ENABLE_HYDRA_IN_USD_PROCEDURAL)
        # Install the ndr arnold pluginfo
        install_ndr_arnold_pluginfo(
            ../../usd_proc 
            "${CMAKE_CURRENT_BINARY_DIR}/usd/nodeRegistryArnold/resources/plugInfo.json"
            "${PREFIX_PROCEDURAL}/usd")

        # install the usd imaging arnold pluginfo
        install_usdimaging_arnold_pluginfo(
            ../../usd_proc
            "${CMAKE_CURRENT_BINARY_DIR}/usd/usdImagingArnold/resources/plugInfo.json"
            "${PREFIX_PROCEDURAL}/usd")

        # install the render delegate arnold pluginfo
        set(LIB_EXTENSION ${CMAKE_SHARED_LIBRARY_SUFFIX})
        install_hdarnold_arnold_pluginfo(
            ../../usd_proc
            "${CMAKE_CURRENT_BINARY_DIR}/usd/hdArnold/resources/plugInfo.json"
            "${PREFIX_PROCEDURAL}/usd")

         # install the scene index arnold pluginfo
        if (BUILD_SCENE_INDEX_PLUGIN)
            install_sceneindex_arnold_pluginfo(
                ../../usd_proc
                "${CMAKE_CURRENT_BINARY_DIR}/usd/sceneIndexArnold/resources/plugInfo.json"
                "${PREFIX_PROCEDURAL}/usd")
        endif()

        # Install the render delegate plugInfo.json
        set(LIB_PATH "../../${USD_PROCEDURAL_NAME}_proc") # for plugInfo.json.in
        set(HDARNOLD_PLUGINFO "${CMAKE_CURRENT_BINARY_DIR}/usd/hdArnold/resources/plugInfo.json")
        configure_file(
            "${HDARNOLD_PLUGINFO_SRC}"
            "${HDARNOLD_PLUGINFO}"
        )
        install(FILES "${HDARNOLD_PLUGINFO}"
                DESTINATION "${PREFIX_PROCEDURAL}/usd/hdArnold/resources")
    endif()
endif ()
