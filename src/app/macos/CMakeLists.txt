enable_language(OBJCXX)

juce_add_gui_app(UnleashingCross
    PRODUCT_NAME "Unleashing Cross"
    COMPANY_NAME "Yuruico Vaisravana"
    BUNDLE_ID io.github.soramikan.unleashing-cross
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Unleashing Cross uses your microphone for the mixer and headphone monitoring.")
function(configure_mixer_target target)
    juce_generate_juce_header(${target})
    target_sources(${target} PRIVATE MacMixerModel.mm MacMixerFeatures.cpp MacMixerSettings.cpp MacMixerPlugins.cpp)
    target_compile_definitions(${target} PRIVATE
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISABLE_JUCE_VERSION_PRINTING=1
        UNLEASHING_VERSION="${PROJECT_VERSION}")
    target_compile_options(${target} PRIVATE -ffp-contract=off)
    set_target_properties(${target} PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
    target_link_libraries(${target} PRIVATE
        juce::juce_audio_devices
        juce::juce_audio_formats
        juce::juce_audio_processors
        juce::juce_gui_basics
        "-framework AVFoundation")
endfunction()

configure_mixer_target(UnleashingCross)
target_sources(UnleashingCross PRIVATE MacMain.cpp)
file(GLOB UNL_LICENSE_FILES CONFIGURE_DEPENDS "${UNL_ROOT}/licenses/*.txt")
target_sources(UnleashingCross PRIVATE ${UNL_LICENSE_FILES})
set_source_files_properties(${UNL_LICENSE_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/licenses")

option(UNL_MACOS_TESTS "Build macOS mixer integration tests" OFF)
if(UNL_MACOS_TESTS)
    juce_add_console_app(test_macos_mixer PRODUCT_NAME "test_macos_mixer")
    configure_mixer_target(test_macos_mixer)
    target_sources(test_macos_mixer PRIVATE "${UNL_ROOT}/tests/test_macos_mixer.cpp")
    add_test(NAME test_macos_mixer COMMAND test_macos_mixer $<TARGET_FILE:UnleashingCross>)
    set_tests_properties(test_macos_mixer PROPERTIES TIMEOUT 60)
endif()

# Give local command-line builds a bundle signature for macOS microphone permission.
if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
    add_custom_command(TARGET UnleashingCross POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:UnleashingCross>"
        VERBATIM)
endif()
