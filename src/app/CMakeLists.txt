# Unleashing の本体（仕様書 4 章）
cmake_minimum_required(VERSION 3.22)
if(CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0")
endif()
project(UnleashingApp VERSION 1.00 LANGUAGES C CXX)   # 版は仕様書の版と揃える。設定画面の下に出る

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(UNL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
get_filename_component(UNL_ROOT_ABS "${UNL_ROOT}" ABSOLUTE)
file(TO_NATIVE_PATH "${UNL_ROOT_ABS}" UNL_ROOT_NATIVE)
add_subdirectory("${UNL_ROOT}/external/JUCE" "${CMAKE_BINARY_DIR}/juce" EXCLUDE_FROM_ALL)

if(APPLE)
    enable_testing()
    add_subdirectory(macos)
    return()
endif()

juce_add_gui_app(Unleashing PRODUCT_NAME "Unleashing" COMPANY_NAME "Yuruico Vaisravana")
juce_generate_juce_header(Unleashing)
target_sources(Unleashing PRIVATE Main.cpp)
# アプリのアイコン（2026-11-06 ゆるいこ）。16〜256 の 8 つの大きさを入れる。窓とタスクバーも exe のアイコンを使う
set(UNL_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/unleashing.ico")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/resources/unleashing.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/unleashing-icon.rc" @ONLY)
target_sources(Unleashing PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/unleashing-icon.rc")
target_compile_definitions(Unleashing PRIVATE
    # VST の例外を時計・後回しの処理・描画で受け止めて記録する（仕様書 2.24）
    JUCE_CATCH_UNHANDLED_EXCEPTIONS=1
    JUCE_ASIO=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=1
    FST_DONT_DEPRECATE_UNKNOWN=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=1   # WASAPI で動かす（仕様書 2.36）
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    UNLEASHING_VERSION="${PROJECT_VERSION}"   # スキンと設定のバックアップに残す版（仕様書 2.69・2.70）
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:Unleashing,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:Unleashing,JUCE_VERSION>"
    NOMINMAX)
target_compile_options(Unleashing PRIVATE /utf-8)
# 配る実行ファイルに作った PC のフォルダーの場所を残さない（仕様書 2.131）。JUCE は知らせのためにソースの場所（__FILE__）を
# 埋め込むので、頭のフォルダーを切って「\external\JUCE\…」の形にする。JUCE の部品もこの実行ファイルの中で作るので効く。
# 試験の実行ファイルには付けない（試験はソースの場所から試験のデータを探す）。
# 最後の「\」は付けない（引数の終わりの「\"」がコマンドラインで崩れるため）
target_compile_options(Unleashing PRIVATE "/d1trimfile:${UNL_ROOT_NATIVE}")
target_include_directories(Unleashing PRIVATE "${UNL_ROOT}/external/FST")   # 旧形式の VST（仕様書 9.2）
target_link_libraries(Unleashing PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra   # タスクトレイ（仕様書 2.37）
    avrt)

# 画面の部品の試験（機材なし・マウスを動かさない）
juce_add_console_app(test_ui PRODUCT_NAME "test_ui")
juce_generate_juce_header(test_ui)
target_sources(test_ui PRIVATE "${UNL_ROOT}/tests/ui/test_ui.cpp")
target_compile_definitions(test_ui PRIVATE
    JUCE_PLUGINHOST_VST3=0
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_ASIO=0
    JUCE_WASAPI=0
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    UNLEASHING_VERSION="${PROJECT_VERSION}"   # スキンと設定のバックアップに残す版（仕様書 2.69・2.70）
    NOMINMAX)
target_compile_options(test_ui PRIVATE /utf-8 /Zi)
# 落ちたときの記録（ミニダンプ）と呼び出しの並びに関数の名前を出すため、試験だけ PDB を作る（配る本体には付けない）
# スタックは 16 MB。試験は画面全体（MainComponent）を関数の中の変数として何個も作るので、1 MB では足りずに
# 落ちることがあった（最終チェック 1 回目の T2。本体は画面全体を 1 つだけヒープに作るので関係ない）
target_link_options(test_ui PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /STACK:16777216)
target_link_libraries(test_ui PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    avrt)

# 操作込みの耐久試験（マウスを動かさない）。tests/ui/test_soak.cpp の先頭を参照
juce_add_console_app(test_soak PRODUCT_NAME "test_soak")
juce_generate_juce_header(test_soak)
target_sources(test_soak PRIVATE "${UNL_ROOT}/tests/ui/test_soak.cpp")
target_compile_definitions(test_soak PRIVATE
    # VST の例外を時計・後回しの処理・描画で受け止めて記録する（仕様書 2.24）
    JUCE_CATCH_UNHANDLED_EXCEPTIONS=1
    JUCE_ASIO=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=1
    FST_DONT_DEPRECATE_UNKNOWN=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=1   # WASAPI で動かす（仕様書 2.36）
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    UNLEASHING_VERSION="${PROJECT_VERSION}"   # スキンと設定のバックアップに残す版（仕様書 2.69・2.70）
    JUCE_DISPLAY_SPLASH_SCREEN=0
    NOMINMAX)
target_compile_options(test_soak PRIVATE /utf-8)
target_link_options(test_soak PRIVATE /STACK:16777216)   # test_ui と同じ（最終チェック 1 回目の T2）
target_link_options(test_soak PRIVATE /MAP)   # 止まったときの呼び出し履歴を名前へ戻すため
target_include_directories(test_soak PRIVATE "${UNL_ROOT}/external/FST")   # 旧形式の VST（仕様書 9.2）
target_link_libraries(test_soak PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    avrt
    psapi)

# 本物の本体で VST を調べて足すまでを通す試験（ASIO は開かない・マウスを動かさない）
juce_add_console_app(test_app PRODUCT_NAME "test_app")
juce_generate_juce_header(test_app)
target_sources(test_app PRIVATE "${UNL_ROOT}/tests/ui/test_app.cpp")
target_compile_definitions(test_app PRIVATE
    # VST の例外を時計・後回しの処理・描画で受け止めて記録する（仕様書 2.24）
    JUCE_CATCH_UNHANDLED_EXCEPTIONS=1
    JUCE_ASIO=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=1
    FST_DONT_DEPRECATE_UNKNOWN=1
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_WASAPI=1   # WASAPI で動かす（仕様書 2.36）
    JUCE_DIRECTSOUND=0
    JUCE_DISABLE_JUCE_VERSION_PRINTING=1
    UNLEASHING_VERSION="${PROJECT_VERSION}"   # スキンと設定のバックアップに残す版（仕様書 2.69・2.70）
    JUCE_DISPLAY_SPLASH_SCREEN=0
    NOMINMAX)
target_compile_options(test_app PRIVATE /utf-8)
target_link_options(test_app PRIVATE /STACK:16777216)   # test_ui と同じ（最終チェック 1 回目の T2）
target_include_directories(test_app PRIVATE "${UNL_ROOT}/external/FST")   # 旧形式の VST（仕様書 9.2）
target_link_libraries(test_app PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    avrt)
