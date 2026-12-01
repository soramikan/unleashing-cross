enable_language(OBJCXX)

juce_add_gui_app(UnleashingCross
    PRODUCT_NAME "Unleashing Cross"
    BUNDLE_ID io.github.soramikan.unleashing-cross
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Unleashing Cross uses your microphone for the mixer and headphone monitoring.")
juce_generate_juce_header(UnleashingCross)
target_sources(UnleashingCross PRIVATE MacMain.cpp MacMixerModel.mm)
target_compile_definitions(UnleashingCross PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    UNLEASHING_VERSION="${PROJECT_VERSION}")
target_compile_options(UnleashingCross PRIVATE -ffp-contract=off)
set_target_properties(UnleashingCross PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
target_link_libraries(UnleashingCross PRIVATE
    juce::juce_audio_devices
    juce::juce_audio_processors
    juce::juce_gui_basics
    "-framework AVFoundation")

# Give local command-line builds a bundle signature for macOS microphone permission.
if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
    add_custom_command(TARGET UnleashingCross POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:UnleashingCross>"
        VERBATIM)
endif()
