# 音の処理の中心を、本物の ASIO と WASAPI で動かす確認用のプログラム
cmake_minimum_required(VERSION 3.22)
project(UnleashingEngineRunner VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(UNL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_subdirectory("${UNL_ROOT}/external/JUCE" "${CMAKE_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)

juce_add_console_app(engine_runner PRODUCT_NAME "engine_runner")
juce_generate_juce_header(engine_runner)
target_sources(engine_runner PRIVATE engine_runner.cpp)
target_compile_definitions(engine_runner PRIVATE
    JUCE_ASIO=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=1
    FST_DONT_DEPRECATE_UNKNOWN=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=0
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    NOMINMAX)
target_compile_options(engine_runner PRIVATE /utf-8)
target_include_directories(engine_runner PRIVATE "${UNL_ROOT}/external/FST")   # 旧形式の VST（仕様書 9.2）
target_link_libraries(engine_runner PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_events
    avrt)

# 「デスクトップ音声を直接」の揃い方を実機で測る（仕様書 16 章の #8）
juce_add_console_app(direct_check PRODUCT_NAME "direct_check")
juce_generate_juce_header(direct_check)
target_sources(direct_check PRIVATE direct_check.cpp)
target_compile_definitions(direct_check PRIVATE
    JUCE_ASIO=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=0
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    NOMINMAX)
target_compile_options(direct_check PRIVATE /utf-8)
target_link_libraries(direct_check PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_core
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    avrt)
