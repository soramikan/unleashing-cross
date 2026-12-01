cmake_minimum_required(VERSION 3.22)
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0")
endif()
project(UnleashingObs VERSION 1.00 LANGUAGES CXX)

if(NOT APPLE)
    message(FATAL_ERROR "Use scripts/build-obs.cmd to build the Windows OBS plugin.")
endif()

set(UNL_OBS_APP "/Applications/OBS.app" CACHE PATH "Installed macOS OBS bundle to link against")
set(obs_frameworks "${UNL_OBS_APP}/Contents/Frameworks")
set(obs_library "${obs_frameworks}/libobs.framework/Versions/A/libobs")
if(NOT EXISTS "${obs_library}")
    message(FATAL_ERROR "libobs was not found in ${UNL_OBS_APP}. Set UNL_OBS_APP to your OBS.app path.")
endif()

find_path(UNL_SIMDE_INCLUDE_DIR simde/x86/sse2.h)
if(NOT UNL_SIMDE_INCLUDE_DIR)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    include(FetchContent)
    FetchContent_Declare(simde
        URL https://codeload.github.com/simd-everywhere/simde/tar.gz/refs/tags/v0.8.2
        URL_HASH SHA256=ed2a3268658f2f2a9b5367628a85ccd4cf9516460ed8604eed369653d49b25fb
        SOURCE_SUBDIR cmake-unused)
    FetchContent_MakeAvailable(simde)
    set(UNL_SIMDE_INCLUDE_DIR "${simde_SOURCE_DIR}")
endif()

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(obs_headers "${root}/external/obs-studio/libobs")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/include/obsconfig.h" CONTENT [=[
#pragma once
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
#define OBS_INSTALL_PREFIX ""
#define OBS_DATA_PATH ""
#define OBS_PLUGIN_PATH ""
#define OBS_PLUGIN_DESTINATION ""
]=])

add_library(unl_obs_sdk INTERFACE)
target_compile_features(unl_obs_sdk INTERFACE cxx_std_20)
target_include_directories(unl_obs_sdk SYSTEM INTERFACE
    "${obs_headers}" "${CMAKE_CURRENT_BINARY_DIR}/include" "${UNL_SIMDE_INCLUDE_DIR}")
target_link_libraries(unl_obs_sdk INTERFACE "${obs_library}")

add_library(unleashing-obs MODULE unleashing-obs.cpp)
target_link_libraries(unleashing-obs PRIVATE unl_obs_sdk)
set_target_properties(unleashing-obs PROPERTIES
    PREFIX ""
    BUNDLE TRUE
    BUNDLE_EXTENSION plugin
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "@executable_path/../Frameworks")

file(GLOB locales CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/locale/*.ini")
target_sources(unleashing-obs PRIVATE ${locales} "${root}/licenses/NOTICE.txt" "${root}/licenses/GPL-2.0.txt")
set_source_files_properties(${locales} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/locale")
set_source_files_properties("${root}/licenses/NOTICE.txt" "${root}/licenses/GPL-2.0.txt"
    PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/licenses")

include("${root}/cmake/SignMacBundle.cmake")
unl_sign_macos_bundle(unleashing-obs)

add_custom_target(package_obs_macos
    COMMAND /usr/bin/ditto -c -k --keepParent "$<TARGET_BUNDLE_DIR:unleashing-obs>"
        "${CMAKE_CURRENT_BINARY_DIR}/unleashing-obs-macos.zip"
    DEPENDS unleashing-obs
    VERBATIM)

option(UNL_MACOS_OBS_TESTS "Build the macOS OBS recording verification program" OFF)
if(UNL_MACOS_OBS_TESTS)
    add_executable(test_macos_recording "${root}/tests/obs/test_macos_recording.cpp")
    target_link_libraries(test_macos_recording PRIVATE unl_obs_sdk)
    target_compile_options(test_macos_recording PRIVATE -ffp-contract=off)
    add_custom_command(TARGET test_macos_recording POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E create_symlink
            "${UNL_OBS_APP}/Contents/MacOS/obs-ffmpeg-mux"
            "$<TARGET_FILE_DIR:test_macos_recording>/obs-ffmpeg-mux"
        VERBATIM)
endif()
