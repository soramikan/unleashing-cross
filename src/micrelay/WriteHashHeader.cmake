# 部品（DLL）の SHA-256 を計算して、係の exe に焼き込むヘッダーを書く。
# ビルド時に DLL が出来てから呼ぶ（cmake -DDLL=... -DOUT=... -P WriteHashHeader.cmake）
if(NOT DEFINED DLL OR NOT DEFINED OUT)
  message(FATAL_ERROR "DLL と OUT が要ります")
endif()
file(SHA256 "${DLL}" HASH)
string(TOLOWER "${HASH}" HASH)
file(WRITE "${OUT}" "// 自動生成。ビルド時に DLL の SHA-256 を焼き込む（仕様書 8.5）\n#pragma once\ninline constexpr const char* kExpectedDllSha256 = \"${HASH}\";\n")
