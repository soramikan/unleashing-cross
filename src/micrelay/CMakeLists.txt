# Unleashing の「Windows のマイクとして送る」部品（APO）・付ける係・試験。本体とは別に作る。JUCE は使わない
cmake_minimum_required(VERSION 3.22)
project(UnleashingMicRelay LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Visual C++ の実行部品を別に入れなくても動くように、実行部品を中に入れる（audiodg.exe に読ませる）
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX)
add_compile_options(/utf-8 /W4 /permissive-)

# --- 部品（APO の DLL）------------------------------------------------------
add_library(UnleashingMicRelay SHARED MicRelayApo.cpp MicRelayApo.def)
target_link_libraries(UnleashingMicRelay PRIVATE ole32 advapi32 shell32 wtsapi32)

# --- 部品を係の exe に焼き込む下ごしらえ ------------------------------------
# DLL が出来てから、そのコピーと SHA-256 のヘッダーを作る。DLL が変わると係の exe も作り直す
set(EMBED_DLL "${CMAKE_CURRENT_BINARY_DIR}/micrelay_embed.dll")
set(HASH_HDR "${CMAKE_CURRENT_BINARY_DIR}/micrelay_hash.h")
add_custom_command(
  OUTPUT "${EMBED_DLL}" "${HASH_HDR}"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:UnleashingMicRelay>" "${EMBED_DLL}"
  COMMAND "${CMAKE_COMMAND}" "-DDLL=$<TARGET_FILE:UnleashingMicRelay>" "-DOUT=${HASH_HDR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/WriteHashHeader.cmake"
  DEPENDS UnleashingMicRelay
  VERBATIM)
add_custom_target(micrelay_embed DEPENDS "${EMBED_DLL}" "${HASH_HDR}")
# rc.exe は埋め込むファイル（RCDATA）の変化を知らせないので、明示する。
# これがないと DLL だけ作り直したときに古い DLL が埋まり、指紋が合わなくなる（2026-11-07 に起きた）
set_source_files_properties(micrelay_admin.rc micrelay_asinvoker.rc PROPERTIES OBJECT_DEPENDS "${EMBED_DLL};${HASH_HDR}")

# --- 付ける係（管理者で動く製品版の exe）------------------------------------
add_executable(UnleashingMicRelay_exe MicRelaySetup.cpp micrelay_admin.rc)
set_target_properties(UnleashingMicRelay_exe PROPERTIES OUTPUT_NAME "UnleashingMicRelay")
target_include_directories(UnleashingMicRelay_exe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(UnleashingMicRelay_exe PRIVATE bcrypt advapi32 shell32 ole32)
# CMake が足す既定のマニフェスト（asInvoker）と二重にならないよう、自分のマニフェストだけにする
target_link_options(UnleashingMicRelay_exe PRIVATE /MANIFEST:NO)
add_dependencies(UnleashingMicRelay_exe micrelay_embed)

# --- 試験用の係（管理者に上げない同じ中身の exe）----------------------------
# 管理者の要らない --self-check と引数の確認だけを、ここで動かして試す
add_executable(micrelay-setup-check MicRelaySetup.cpp micrelay_asinvoker.rc)
target_include_directories(micrelay-setup-check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(micrelay-setup-check PRIVATE bcrypt advapi32 shell32 ole32)
target_link_options(micrelay-setup-check PRIVATE /MANIFEST:NO)
add_dependencies(micrelay-setup-check micrelay_embed)

# --- 試験本体（管理者も本物の音のデバイスも要らない）------------------------
add_executable(micrelay-test MicRelayTest.cpp)
target_link_libraries(micrelay-test PRIVATE ole32 advapi32)
add_dependencies(micrelay-test UnleashingMicRelay micrelay-setup-check)
