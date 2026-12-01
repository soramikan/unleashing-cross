# OBS プラグインと、OBS の本体（libobs）まで通す試験。JUCE は使わない
cmake_minimum_required(VERSION 3.22)
project(UnleashingObs LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_options(/utf-8 /W3)
add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS)

set(UNL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(OBS_INC "${UNL_ROOT}/external/obs-studio/libobs")
set(OBS_LIB "${UNL_ROOT}/build/obs-import/obs.lib")

# libobs のヘッダーが読む生成ファイルの代わり（値は使わない）
file(WRITE "${CMAKE_BINARY_DIR}/gen/obsconfig.h" "#pragma once\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n#define OBS_INSTALL_PREFIX \"\"\n#define OBS_DATA_PATH \"\"\n#define OBS_PLUGIN_PATH \"\"\n#define OBS_PLUGIN_DESTINATION \"\"\n#define OBS_VERSION \"32.2.2\"\n#define OBS_VERSION_CANONICAL \"32.2.2\"\n")
include_directories("${CMAKE_BINARY_DIR}/gen")

add_library(unleashing-obs MODULE "${UNL_ROOT}/src/obs-plugin/unleashing-obs.cpp")
target_include_directories(unleashing-obs PRIVATE "${OBS_INC}")
target_link_libraries(unleashing-obs PRIVATE "${OBS_LIB}" avrt)
set_target_properties(unleashing-obs PROPERTIES PREFIX "")

# 配る形（仕様書 8.3）。C:\ProgramData\obs-studio\plugins\ の下に、この形のまま置く。
# OBS 32 系は bin\64bit の下を読み、33 系からは直下を先に読む。両方に置けば 1 つのフォルダーでどちらでも動く
set(UNL_PACKAGE "${CMAKE_BINARY_DIR}/package/unleashing-obs")
add_custom_command(TARGET unleashing-obs POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${UNL_PACKAGE}/bin/64bit"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:unleashing-obs>" "${UNL_PACKAGE}/bin/64bit/"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:unleashing-obs>" "${UNL_PACKAGE}/"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${UNL_ROOT}/src/obs-plugin/data" "${UNL_PACKAGE}/data")

add_executable(test_obs test_obs.cpp)
target_include_directories(test_obs PRIVATE "${OBS_INC}")
target_link_libraries(test_obs PRIVATE "${OBS_LIB}" winmm)
add_dependencies(test_obs unleashing-obs)
