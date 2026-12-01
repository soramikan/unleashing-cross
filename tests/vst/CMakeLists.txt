# VST を読み込む部分の試験（仕様書 13 章）。機材は使わない
cmake_minimum_required(VERSION 3.22)
project(UnleashingVstTests VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(UNL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_subdirectory("${UNL_ROOT}/external/JUCE" "${CMAKE_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)

# 試験用の VST3。調べる段階の試験のために、moduleinfo は作らない（必ず DLL を読ませる）
function(add_test_plugin target name code format)
    juce_add_plugin(${target}
        VERSION 0.0.1
        COMPANY_NAME "UnleashingTest"
        PLUGIN_MANUFACTURER_CODE UnlT
        PLUGIN_CODE ${code}
        FORMATS ${format}
        PRODUCT_NAME "${name}"
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        VST3_AUTO_MANIFEST FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE)
    juce_generate_juce_header(${target})
    target_sources(${target} PRIVATE TestPlugin.cpp)
    target_compile_definitions(${target} PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        NOMINMAX
        ${ARGN})
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
    target_link_libraries(${target} PRIVATE juce::juce_audio_processors juce::juce_audio_utils)
endfunction()

if(APPLE)
    juce_set_vst2_sdk_path("${UNL_ROOT}/external/FST")
    add_test_plugin(UnlTestLegacy "UnlTestLegacy" UtLg VST FST_DONT_DEPRECATE_UNKNOWN=1)
    add_custom_command(TARGET UnlTestLegacy_VST POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:UnlTestLegacy_VST>"
        VERBATIM)
    return()
endif()

add_test_plugin(UnlTestFx "UnlTestFx" UtFx VST3)
add_test_plugin(UnlTestByp "UnlTestByp" UtBy VST3 UNL_TEST_HAS_BYPASS=1)
add_test_plugin(UnlTestMono "UnlTestMono" UtMo VST3 UNL_TEST_MONO_ONLY=1)
add_test_plugin(UnlTestSide "UnlTestSide" UtSd VST3 UNL_TEST_SIDECHAIN=1)
add_test_plugin(UnlTestSideOff "UnlTestSideOff" UtSf VST3 UNL_TEST_SIDECHAIN=2)
add_test_plugin(UnlTestMove "UnlTestMove" UtMv VST3 UNL_TEST_SELF_MOVING=1)
add_test_plugin(UnlTestMulti "UnlTestMulti" UtMu VST3 UNL_TEST_MULTI_OUT=1)

# 試験の本体
juce_add_console_app(test_vst PRODUCT_NAME "test_vst")
juce_generate_juce_header(test_vst)
target_sources(test_vst PRIVATE test_vst.cpp)
target_compile_definitions(test_vst PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=1
    FST_DONT_DEPRECATE_UNKNOWN=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    NOMINMAX)
target_compile_options(test_vst PRIVATE /utf-8)
# 試験は音の処理の部品（MixerEngine）をスタックに置く。0.32 で部品が大きくなって、1 MB では testRedesign の前であふれた（2026-11-11）
target_link_options(test_vst PRIVATE /STACK:16777216)
target_include_directories(test_vst PRIVATE "${UNL_ROOT}/external/FST")   # 旧形式の VST（仕様書 9.2）
target_link_libraries(test_vst PRIVATE juce::juce_audio_processors juce::juce_audio_utils)
add_dependencies(test_vst UnlTestFx_VST3 UnlTestByp_VST3 UnlTestMono_VST3 UnlTestSide_VST3 UnlTestSideOff_VST3 UnlTestMove_VST3 UnlTestMulti_VST3)
