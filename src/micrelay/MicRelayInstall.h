// マイクの橋の係（MicRelaySetup.cpp）が Program Files とレジストリに置く物の、置き方と片付け。
// 場所を引数に取るので、試験（MicRelayTest.cpp）は本物の Program Files とレジストリを使わずに、
// 試験用のフォルダーと試験用のハイブ（そのフォルダーの中のファイルだけのレジストリ）で同じ関数を試せる
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include <cwchar>
#include <string>
#include <vector>

#include "MicRelayShared.h"   // ExitCode

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")

namespace micrelay {

// --- 指紋（SHA-256）----------------------------------------------------------

inline std::wstring sha256Hex(const BYTE* data, size_t size)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return L"";
    BYTE digest[32] = {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::wstring hex;
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        if (BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0) == 0 && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            wchar_t text[65] = {};
            for (int i = 0; i < 32; ++i)
                swprintf_s(text + i * 2, 3, L"%02x", digest[i]);
            hex = text;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return hex;
}

inline std::wstring fileSha256(const std::wstring& path)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return L"";
    std::vector<BYTE> bytes;
    BYTE buffer[65536];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got > 0)
        bytes.insert(bytes.end(), buffer, buffer + got);
    CloseHandle(file);
    return sha256Hex(bytes.data(), bytes.size());
}

// --- 部品の DLL を置く --------------------------------------------------------

// 書きかけの名前。同じフォルダーに置くので、入れ替えは同じドライブの中の名前の付け替えで済む
inline std::wstring partialPath(const std::wstring& path) { return path + L".new"; }

// data（指紋は expectedHex）を path に置く。すでに同じ中身なら書き直さない。
// 前はその場で上書きしたので、途中で書けないと（C: の空きが足りないなど）前の部品が 0 バイトか途中までになり、
// 登録は壊れた DLL を指したまま残った（最終チェック 1 回目の E2）。今は書きかけ（.new）に書いてディスクまで書き出し、
// 指紋を確かめてから入れ替える。どこかで失敗したら書きかけを消して、前の部品をそのまま残す
inline bool installFile(const std::wstring& path, const BYTE* data, DWORD size, const std::wstring& expectedHex)
{
    if (_wcsicmp(fileSha256(path).c_str(), expectedHex.c_str()) == 0)
        return true;   // すでに同じ中身
    const std::wstring partial = partialPath(path);
    HANDLE file = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD wrote = 0;
    bool ok = WriteFile(file, data, size, &wrote, nullptr) && wrote == size;
    ok = FlushFileBuffers(file) && ok;
    CloseHandle(file);
    ok = ok && _wcsicmp(fileSha256(partial).c_str(), expectedHex.c_str()) == 0;
    ok = ok && MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok)
        DeleteFileW(partial.c_str());
    return ok;
}

// --- 外して消すの片付け --------------------------------------------------------

// DLL と置き場のフォルダーを消し、親のフォルダー（Program Files\Unleashing）も空になったら消す。
// DLL が使われていて消せなければ false（呼ぶ側が再起動の後に消す予約をする）。
// 前は置き場のフォルダーだけを消したので、空の親が残った（最終チェック 1 回目の E7）
inline bool removeInstalledFiles(const std::wstring& dll, const std::wstring& folder, const std::wstring& parent)
{
    DeleteFileW(partialPath(dll).c_str());   // 置く途中で止まった書きかけ（残るとフォルダーを消せない）
    const bool dllGone = DeleteFileW(dll.c_str()) || GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES;
    RemoveDirectoryW(folder.c_str());
    RemoveDirectoryW(parent.c_str());   // 空のときだけ消える。ほかの物があれば残る
    return dllGone;
}

// 控えの鍵（stateKey）を消し、親の鍵（SOFTWARE\Unleashing）も鍵と値が残っていなければ消す。
// 前は控えの鍵だけを消したので、空の親の鍵が残った（最終チェック 1 回目の E7）
inline void removeStateKeys(HKEY root, const std::wstring& stateKey, const std::wstring& parentKey)
{
    RegDeleteTreeW(root, stateKey.c_str());
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, parentKey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return;
    DWORD subkeys = 0, values = 0;
    const bool empty = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS &&
                       subkeys == 0 && values == 0;
    RegCloseKey(key);
    if (empty)
        RegDeleteKeyW(root, parentKey.c_str());
}

// 終わった命令の結果を setup.log に書くか。command はダブルクリックのとき空。
// 外して消した後は書き足さない。記録のフォルダー（ProgramData）は調べるときに要るので残すが、増やさない（最終チェック 1 回目の E7）。
// ダブルクリックで「いいえ」を選んだときは何も消していないので、今までどおり書く
inline bool logsResultOf(const std::wstring& command, int code)
{
    const bool removed = command == L"uninstall" || (command.empty() && code != ExitCode::kCancelled);
    return !removed;
}

}   // namespace micrelay
