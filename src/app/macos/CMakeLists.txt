enable_language(OBJCXX)

juce_add_gui_app(UnleashingCross
    PRODUCT_NAME "Unleashing Cross"
    COMPANY_NAME "Yuruico Vaisravana"
    BUNDLE_ID io.github.soramikan.unleashing-cross
    PLUGINHOST_AU TRUE
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Unleashing Cross uses your microphone for the mixer and headphone monitoring."
    PLIST_TO_MERGE "<plist version=\"1.0\"><dict><key>NSAudioCaptureUsageDescription</key><string>Unleashing Cross captures desktop and application audio for your mixer.</string></dict></plist>")
function(configure_plugin_host target)
    juce_generate_juce_header(${target})
    target_compile_definitions(${target} PRIVATE
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_VST=1
        FST_DONT_DEPRECATE_UNKNOWN=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_DISABLE_JUCE_VERSION_PRINTING=1
        UNLEASHING_VERSION="${PROJECT_VERSION}")
    target_include_directories(${target} PRIVATE "${UNL_ROOT}/external/FST")
    target_compile_options(${target} PRIVATE -ffp-contract=off)
    target_link_libraries(${target} PRIVATE juce::juce_audio_processors juce::juce_gui_basics)
endfunction()

function(configure_mixer_target target)
    configure_plugin_host(${target})
    target_sources(${target} PRIVATE
        MacMixerModel.mm MacMixerFeatures.cpp MacMixerSettings.cpp MacMixerPlugins.cpp
        MacMixerPcAudio.cpp MacPcAudio.cpp MacProcessTap.mm)
    set_target_properties(${target} PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
    target_link_libraries(${target} PRIVATE
        juce::juce_audio_devices
        juce::juce_audio_formats
        "-framework AVFoundation"
        "-framework CoreAudio")
endfunction()

juce_add_gui_app(UnleashingPluginScanner
    PRODUCT_NAME "Unleashing Plugin Scanner"
    COMPANY_NAME "Yuruico Vaisravana"
    BUNDLE_ID io.github.soramikan.unleashing-cross.plugin-scan
    PLUGINHOST_AU TRUE
    PLIST_TO_MERGE "<plist version=\"1.0\"><dict><key>LSUIElement</key><true/></dict></plist>")
configure_plugin_host(UnleashingPluginScanner)
target_sources(UnleashingPluginScanner PRIVATE MacPluginScan.cpp)

configure_mixer_target(UnleashingCross)
target_sources(UnleashingCross PRIVATE MacMain.cpp)
file(GLOB UNL_LICENSE_FILES CONFIGURE_DEPENDS "${UNL_ROOT}/licenses/*.txt")
target_sources(UnleashingCross PRIVATE ${UNL_LICENSE_FILES})
set_source_files_properties(${UNL_LICENSE_FILES} PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/licenses")

option(UNL_MACOS_TESTS "Build macOS mixer integration tests" OFF)
if(UNL_MACOS_TESTS)
    juce_add_console_app(test_macos_mixer PRODUCT_NAME "test_macos_mixer" PLUGINHOST_AU TRUE)
    configure_mixer_target(test_macos_mixer)
    target_sources(test_macos_mixer PRIVATE "${UNL_ROOT}/tests/test_macos_mixer.cpp")
    add_dependencies(test_macos_mixer UnleashingCross)
    add_test(NAME test_macos_mixer COMMAND test_macos_mixer $<TARGET_FILE:UnleashingCross>)
    set_tests_properties(test_macos_mixer PROPERTIES TIMEOUT 60)
endif()

include("${UNL_ROOT}/cmake/SignMacBundle.cmake")
unl_sign_macos_bundle(UnleashingPluginScanner)
add_dependencies(UnleashingCross UnleashingPluginScanner)
set_property(TARGET UnleashingCross APPEND PROPERTY LINK_DEPENDS "$<TARGET_FILE:UnleashingPluginScanner>")
set(embedded_scanner "$<TARGET_BUNDLE_DIR:UnleashingCross>/Contents/Helpers/$<TARGET_BUNDLE_DIR_NAME:UnleashingPluginScanner>")
add_custom_command(TARGET UnleashingCross POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${embedded_scanner}"
    COMMAND /usr/bin/ditto "$<TARGET_BUNDLE_DIR:UnleashingPluginScanner>" "${embedded_scanner}"
    VERBATIM)
unl_sign_macos_bundle(UnleashingCross)
