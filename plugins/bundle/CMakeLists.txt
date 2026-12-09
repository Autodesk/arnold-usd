# This is a test to build a bundle plugin containing the procedural and the render_delegate

# We want only 2 possible configurations:
#
# 1. Arnold usd procedural only compiled with a usd static version embedded in the plugin
#    we will call it usd_proc.dll
# 2. Arnold usd procedural and all the USD/Hydra plugins dynamically linked to a shared usd library.
#    we will call it ArnoldUsdBundle_proc.dll -> proc is because arnold can only use _proc libraries .......
#

if (NOT BUILD_WITH_USD_STATIC)

set(BUNDLE_NAME "ArnoldUsdBundle")

add_library(${BUNDLE_NAME} SHARED) # or usdbundle_proc

# should not start with "lib", so set the prefix to ""
set_target_properties(${BUNDLE_NAME} PROPERTIES PREFIX "")
target_sources(${BUNDLE_NAME} PRIVATE
	${CMAKE_CURRENT_LIST_DIR}/../render_delegate/renderer_plugin.cpp
	# Keeps the bundle loaded once Arnold loaded it as a plugin, called by its node_loader (#2857)
	${CMAKE_CURRENT_LIST_DIR}/pin_bundle.cpp
)

# The procedural half of the bundle. USD_PROCEDURAL_NAME, ARNOLD_HAS_SCENE_FORMAT_API and
# ENABLE_HYDRA_IN_USD_PROCEDURAL below are read only by procedural/main.cpp, and
# asset_utils is used only by main.cpp, so the whole group gates together and the
# remaining plugins link unchanged.
if (ENABLE_PROCEDURAL_IN_BUNDLE)
	target_sources(${BUNDLE_NAME} PRIVATE
		${CMAKE_CURRENT_LIST_DIR}/../procedural/main.cpp
		${CMAKE_CURRENT_LIST_DIR}/../procedural/asset_utils.cpp
	)
	target_compile_definitions(${BUNDLE_NAME} PRIVATE USD_PROCEDURAL_NAME=${USD_PROCEDURAL_NAME})
	# main.cpp registers the plugInfo files installed next to the bundle (#2793)
	target_compile_definitions(${BUNDLE_NAME} PRIVATE ARNOLD_USD_BUNDLE)
	# translator doesn't forward plug, which RegisterBundlePlugins() calls
	target_link_libraries(${BUNDLE_NAME} PRIVATE plug)
	if (${BUILD_PROC_SCENE_FORMAT})
		target_compile_definitions(${BUNDLE_NAME} PRIVATE ARNOLD_HAS_SCENE_FORMAT_API)
	endif()
else()
	# A node_loader that installs no node, so that Arnold doesn't unload the bundle right after loading it (#2857)
	target_sources(${BUNDLE_NAME} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/bundle_loader.cpp)
endif()


target_include_directories(${BUNDLE_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/translator/reader")
target_include_directories(${BUNDLE_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/translator/writer")
target_include_directories(${BUNDLE_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/render_delegate")

target_compile_definitions(${BUNDLE_NAME} PRIVATE "HDARNOLD_EXPORTS=1")
if (ENABLE_PROCEDURAL_IN_BUNDLE)
	target_compile_definitions(${BUNDLE_NAME} PUBLIC ENABLE_HYDRA_IN_USD_PROCEDURAL=1)
endif()


if (ENABLE_SCENE_INDEX_IN_BUNDLE)
	target_compile_definitions(${BUNDLE_NAME} PUBLIC ENABLE_SCENE_INDEX=1)
endif()

if (MTOA_BUILD)
	target_compile_definitions(${BUNDLE_NAME} PUBLIC MTOA_BUILD=1)
endif()

if (HOUDINI_BUILD)
	target_compile_definitions(${BUNDLE_NAME} PUBLIC HOUDINI_BUILD=1)
endif()

target_link_libraries(${BUNDLE_NAME} PRIVATE translator common usdImaging ndrObjects usdImagingArnoldObjects sdr hd hf trace cameraUtil pxOsd)
# Whether ndr still exists is per-distribution, not per-USD-version: H21 ships it on USD 0.25.5,
# MayaUSD does not (see FindUSD.cmake). Unguarded, CMake would pass the bare name to the linker.
if (TARGET ndr)
	target_link_libraries(${BUNDLE_NAME} PRIVATE ndr)
endif()
target_link_libraries(${BUNDLE_NAME} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,render_delegate>")
# The accelerated viewport code path (SUPPORT_ACCELERATED_VIEWPORT) in render_delegate
# references garch's GLApi (glGetIntegerv, ...) and hgiGL, so the bundle needs those too
# since it links the render delegate as a whole archive. Distributions that ship
# pxrConfig.cmake get them transitively, but the ones using FindUSD's flat imported
# targets (e.g. the 3ds Max USD SDK) do not, hence the explicit link. Same TARGET guard
# rationale as ndr above: don't pass a bare name to the linker if the lib isn't there.
# Builds that read the accelerated viewport into CPU buffers don't use them.
if (USD_HAS_HGI_GL AND NOT DIRECT_OUTPUTS_CPU_BUFFER)
    foreach (_gl_lib garch hgiGL)
        if (TARGET ${_gl_lib})
            target_link_libraries(${BUNDLE_NAME} PRIVATE ${_gl_lib})
        endif()
    endforeach()
endif()
  if (${USD_VERSION} VERSION_GREATER_EQUAL "0.25.5")
      target_link_libraries(${BUNDLE_NAME} PRIVATE hdsi;ts)                                                                                                                     
  endif()
  if (ENABLE_SCENE_INDEX_IN_BUNDLE)                                                                                                                                             
      target_link_libraries(${BUNDLE_NAME} PRIVATE sceneIndexArnoldObjects)                                                                                                     
  endif()
# The usdArnold schema code (compute extent functions). The usdArnoldObjects target is defined
# later in schemas/, target names are resolved at generation time.
if (ENABLE_SCHEMAS_IN_BUNDLE)
	target_link_libraries(${BUNDLE_NAME} PRIVATE usdArnoldObjects)
endif()

# Install the Bundle inside a new directory to avoid any collision with other installed plugins
install(TARGETS ${BUNDLE_NAME} DESTINATION "${PREFIX_BUNDLE}")
install_symbols(${BUNDLE_NAME} "${PREFIX_BUNDLE}")

# Install procedural usd directory as well - we shouldn't need to install this directory
#install(DIRECTORY "${USD_LIBRARY_DIR}/usd"
#		DESTINATION "${PREFIX_BUNDLE}")

# Install each bundle plugins in different directory, reusing installation code
install_ndr_arnold_pluginfo(
	../${BUNDLE_NAME} 
	"${CMAKE_CURRENT_BINARY_DIR}/nodeRegistryArnold/resources/plugInfo.json"
	"${PREFIX_BUNDLE}")

# install the usd imaging arnold pluginfo
install_usdimaging_arnold_pluginfo(
	../${BUNDLE_NAME}
	"${CMAKE_CURRENT_BINARY_DIR}/usdImagingArnold/resources/plugInfo.json"
	"${PREFIX_BUNDLE}")

# install the render delegate arnold pluginfo
set(LIB_EXTENSION ${CMAKE_SHARED_LIBRARY_SUFFIX})
install_hdarnold_arnold_pluginfo(
	../${BUNDLE_NAME}
	"${CMAKE_CURRENT_BINARY_DIR}/hdArnold/resources/plugInfo.json"
	"${PREFIX_BUNDLE}")

# install the scene index if we include it
message(STATUS "USDVERSION ${USD_VERSION}")
if (ENABLE_SCENE_INDEX_IN_BUNDLE)
	install_sceneindex_arnold_pluginfo(
		../${BUNDLE_NAME}
		"${CMAKE_CURRENT_BINARY_DIR}/sceneIndexArnold/resources/plugInfo.json"
		"${PREFIX_BUNDLE}")
endif ()

endif() # NOT BUILD_WITH_USD_STATIC
