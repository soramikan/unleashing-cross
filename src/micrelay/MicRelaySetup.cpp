// Unleashing のマイクの中継（製品版）の付け外しの係。本体から管理者で呼ぶ。二重起動で直に開いてもよい。
//   UnleashingMicRelay.exe attach <デバイスID>          部品を入れて、その録音デバイスに付ける（前の値を 1 回だけ控える）
//   UnleashingMicRelay.exe detach <デバイスID>          控えた値に戻す
//   UnleashingMicRelay.exe switch <古いID> <新しいID>    古いのを外して新しいのに付ける（入れ直しは 1 回）
//   UnleashingMicRelay.exe repair <デバイスID>          付け直す（控えは残す。つなぎ直す用）
//   UnleashingMicRelay.exe uninstall                   控えのある全部を外し、登録と DLL と空になった置き場を消す（記録は残す）
//   UnleashingMicRelay.exe --self-check                埋め込んだ DLL の指紋だけ確かめる（管理者は要らない）
//   引数なし（ダブルクリック）                          「外して消しますか」を出して、はいなら uninstall
// デバイスID は {0.0.1.00000000}.{guid} の形。終わりのコードは MicRelayShared.h の ExitCode。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <knownfolders.h>
#include <sddl.h>
#include <shlobj.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "MicRelayInstall.h"     // 部品の置き方と外して消すの片付け（場所を引数に取る。試験もこれを使う）
#include "MicRelayShared.h"
#include "micrelay_hash.h"       // ビルド時に焼き込んだ DLL の SHA-256（kExpectedDllSha256）
#include "micrelay_resource.h"   // IDR_MICRELAY_DLL

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace {

using micrelay::ExitCode;
using micrelay::fileSha256;
using micrelay::sha256Hex;

const wchar_t* kStateParentKey = L"SOFTWARE\\Unleashing";   // HKLM。micrelay::kStateKey の親
const wchar_t* kCaptureRoot = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Capture\\";
const wchar_t* kLfxValue = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1";   // 混ぜる前（LFX）
const wchar_t* kGfxValue = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},2";   // 混ぜた後（GFX）
const wchar_t* kSfxValue = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5";   // 新しい形（SFX）
const wchar_t* kSfxModes = L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},5";   // SFX が使う処理のモード
// モードの部品（MFX）。Windows 10 以降は RAW のモードでも MFX を読む。RAW で開くアプリのために RAW を並べる（仕様書 2.33）
const wchar_t* kMfxValue = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},6";
const wchar_t* kMfxModes = L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},6";
// 端の部品（EFX）。資料では RAW にも掛かる置き場。モードは DEFAULT だけを書く決まり（仕様書 2.33）
const wchar_t* kEfxValue = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7";
const wchar_t* kEfxModes = L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},7";
const wchar_t* kDisableSysFx = L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5";
const wchar_t kDefaultMode[] = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}\0";   // ふつうのモード
// SFX が受け持つモード。通話用で開くアプリ（Discord など）は、録音デバイスが通話用のモードを持つとそちらへ回る（CABLE Output で確認）
const wchar_t kSfxModeList[] = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}\0"   // DEFAULT
                               L"{98951333-B9CD-48B1-A0A3-FF40682D73F7}\0"   // COMMUNICATIONS
                               L"{FC1CFC9B-B9D6-4CFA-B5E0-4BB2166878B2}\0"   // SPEECH
                               L"{4780004E-7133-41D8-8C74-660DADD2C0EE}\0"   // MEDIA
                               L"{28941CBA-3BE6-4A78-9A76-30FD91559B64}\0";  // FAR_FIELD_SPEECH
const wchar_t kRawModeList[] = L"{9E90EA20-B493-4FD1-A1A8-7E1361A956CF}\0";  // RAW
const wchar_t* kApoInterface = L"{FD7F2B29-24D0-4B5C-B177-592C39F9CA10}";     // IAudioProcessingObject

// --- 記録 -------------------------------------------------------------------

std::wstring knownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) {
        result = p;
        CoTaskMemFree(p);
    }
    return result;
}

std::wstring logFolder() { return knownFolder(FOLDERID_ProgramData) + L"\\" + micrelay::kLogSubfolder; }
std::wstring installParent() { return knownFolder(FOLDERID_ProgramFiles) + L"\\Unleashing"; }
std::wstring installFolder() { return knownFolder(FOLDERID_ProgramFiles) + L"\\" + micrelay::kInstallSubfolder; }
std::wstring installedDll() { return installFolder() + L"\\" + micrelay::kDllName; }

void setupLog(const wchar_t* format, ...)
{
    const std::wstring path = logFolder() + L"\\setup.log";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"a") != 0 || f == nullptr)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fwprintf(f, L"%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    va_list args;
    va_start(args, format);
    std::vfwprintf(f, format, args);
    va_end(args);
    std::fputwc(L'\n', f);
    std::fclose(f);
}

// --- 指紋（SHA-256。計算は MicRelayInstall.h）--------------------------------

// 埋め込んだ DLL の場所と大きさ
bool embeddedDll(const BYTE*& data, DWORD& size)
{
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_MICRELAY_DLL), RT_RCDATA);
    if (res == nullptr)
        return false;
    HGLOBAL handle = LoadResource(nullptr, res);
    if (handle == nullptr)
        return false;
    data = static_cast<const BYTE*>(LockResource(handle));
    size = SizeofResource(nullptr, res);
    return data != nullptr && size > 0;
}

std::wstring expectedHex()
{
    std::wstring want;
    for (const char* p = kExpectedDllSha256; *p != 0; ++p)
        want.push_back(static_cast<wchar_t>(*p));
    return want;
}

// 埋め込んだ DLL の指紋が、焼き込んだ値と合うか（書き出す前に必ず確かめる。仕様書 8.5）
bool embeddedTrusted()
{
    const BYTE* data = nullptr;
    DWORD size = 0;
    if (!embeddedDll(data, size))
        return false;
    return _wcsicmp(sha256Hex(data, size).c_str(), expectedHex().c_str()) == 0;
}

// --- 権限と場所 --------------------------------------------------------------

bool isAdmin()
{
    BOOL admin = FALSE;
    PSID group = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &group)) {
        CheckTokenMembership(nullptr, group, &admin);
        FreeSid(group);
    }
    return admin != FALSE;
}

// デバイスID から guid の部分（{guid}）を取り出す。形が違えば空
std::wstring guidOf(const std::wstring& id)
{
    const size_t p = id.find(L"}.");
    if (id.empty() || id[0] != L'{' || p == std::wstring::npos)
        return L"";
    return id.substr(p + 2);
}

std::wstring fxPath(const std::wstring& guid) { return std::wstring(kCaptureRoot) + guid + L"\\FxProperties"; }
std::wstring backupPath(const std::wstring& guid) { return std::wstring(micrelay::kStateKey) + L"\\Backup\\" + guid; }

bool keyExists(const std::wstring& path)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    RegCloseKey(key);
    return true;
}

// 録音デバイスが登録にあるか。付け替えや取り外しで消えていれば、何も変えずに「見つかりません」を返すための確認
bool endpointExists(const std::wstring& guid) { return keyExists(std::wstring(kCaptureRoot) + guid); }

// --- 記録の置き場を作る（audiodg = LOCAL SERVICE が書けるように）--------------

void makeLogFolder()
{
    const std::wstring parent = knownFolder(FOLDERID_ProgramData) + L"\\Unleashing";
    CreateDirectoryW(parent.c_str(), nullptr);
    const std::wstring folder = logFolder();
    PSECURITY_DESCRIPTOR sd = nullptr;
    // SYSTEM と管理者は全部・LOCAL SERVICE と書き込みを絞った権限（WR）は読み書き・ふつうの利用者は読み（仕様書 8.5 と試作）
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;LS)(A;OICI;0x1301bf;;;WR)(A;OICI;FR;;;BU)", SDDL_REVISION_1, &sd, nullptr)) {
        SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
        if (!CreateDirectoryW(folder.c_str(), &sa))
            SetFileSecurityW(folder.c_str(), DACL_SECURITY_INFORMATION, sd);
        LocalFree(sd);
    } else {
        CreateDirectoryW(folder.c_str(), nullptr);
    }
}

// --- レジストリの小物 --------------------------------------------------------

bool setString(const std::wstring& path, const wchar_t* name, const std::wstring& value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LSTATUS s = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return s == ERROR_SUCCESS;
}

bool setDword(const std::wstring& path, const wchar_t* name, DWORD value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const LSTATUS s = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return s == ERROR_SUCCESS;
}

struct Value {
    std::wstring name;
    DWORD type = 0;
    std::vector<BYTE> data;
};

std::optional<std::vector<Value>> readValues(HKEY key)
{
    DWORD maxName = 0, maxData = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                         nullptr, &maxName, &maxData, nullptr, nullptr) != ERROR_SUCCESS)
        return std::nullopt;
    std::vector<wchar_t> name(maxName + 1);
    std::vector<BYTE> data(maxData);
    std::vector<Value> values;
    for (DWORD i = 0;; ++i) {
        DWORD nameLen = static_cast<DWORD>(name.size()), size = maxData, type = 0;
        const auto status = RegEnumValueW(key, i, name.data(), &nameLen, nullptr, &type, data.data(), &size);
        if (status == ERROR_NO_MORE_ITEMS)
            return values;
        if (status != ERROR_SUCCESS || size > maxData)
            return std::nullopt;
        values.push_back({std::wstring(name.data(), nameLen), type, {data.begin(), data.begin() + size}});
    }
}

bool writeValues(HKEY key, const std::vector<Value>& values)
{
    for (const auto& v : values)
        if (RegSetValueExW(key, v.name.c_str(), 0, v.type, v.data.data(), static_cast<DWORD>(v.data.size())) != ERROR_SUCCESS)
            return false;
    return true;
}

bool saveBackup(const std::wstring& path, const std::vector<Value>& values)
{
    const auto staging = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".pending";
    const auto removed = RegDeleteTreeW(HKEY_LOCAL_MACHINE, staging.c_str());
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
        return false;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, staging.c_str(), 0, nullptr, 0, KEY_WRITE | DELETE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto leaf = path.substr(path.find_last_of(L'\\') + 1);
    const bool saved = writeValues(key, values) && RegRenameKey(key, nullptr, leaf.c_str()) == ERROR_SUCCESS;
    RegCloseKey(key);
    if (!saved)
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, staging.c_str());
    return saved;
}

// --- Windows Audio の入れ直し（SCM）------------------------------------------
// audiosrv と、audiosrv に頼っているサービスを止めて、また動かす。
// AudioEndpointBuilder は audiosrv が頼っている側なので止めない（仕様書の鍵の事実）。

bool waitState(SC_HANDLE svc, DWORD want, DWORD timeoutMs)
{
    SERVICE_STATUS_PROCESS status = {};
    DWORD need = 0;
    // 64 ビットの時計で比べる。32 ビットの GetTickCount に足すと、起動から約 49.7 日の手前で回り込んですぐ「時間切れ」になり、
    // Windows Audio が止まりきる前に次へ進んで止めたままにしうる（最終チェック 1 回目の E4）
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &need))
            return false;
        if (status.dwCurrentState == want)
            return true;
        if (GetTickCount64() > deadline)
            return false;
        Sleep(100);
    }
}

bool stopOne(SC_HANDLE scm, const std::wstring& name)
{
    SC_HANDLE svc = OpenServiceW(scm, name.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (svc == nullptr)
        return false;
    SERVICE_STATUS_PROCESS status = {};
    DWORD need = 0;
    bool ok = QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &need) != FALSE;
    if (ok && status.dwCurrentState != SERVICE_STOPPED) {
        SERVICE_STATUS st = {};
        ControlService(svc, SERVICE_CONTROL_STOP, &st);
        ok = waitState(svc, SERVICE_STOPPED, 30000);
    }
    CloseServiceHandle(svc);
    return ok;
}

bool startService(SC_HANDLE svc)
{
    SERVICE_STATUS_PROCESS status = {};
    DWORD need = 0;
    if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &need))
        return false;
    if (status.dwCurrentState == SERVICE_RUNNING)
        return true;
    if (status.dwCurrentState == SERVICE_STOP_PENDING && !waitState(svc, SERVICE_STOPPED, 30000))
        return false;
    StartServiceW(svc, 0, nullptr);
    return waitState(svc, SERVICE_RUNNING, 30000);
}

bool startOne(SC_HANDLE scm, const std::wstring& name)
{
    SC_HANDLE svc = OpenServiceW(scm, name.c_str(), SERVICE_START | SERVICE_QUERY_STATUS);
    if (svc == nullptr)
        return false;
    const bool ok = startService(svc);
    CloseServiceHandle(svc);
    return ok;
}

// audiosrv を止めている間に効果の欄や DLL を入れ替える。止めるときは頼っているサービスを先に止め、
// 動かすときは audiosrv を先に動かす。AudioEndpointBuilder は audiosrv が頼っている側なので止めない（鍵の事実）
struct AudioStopper {
    SC_HANDLE scm = nullptr;
    SC_HANDLE audio = nullptr;
    std::vector<std::wstring> stoppedDependents;
    bool restoreAudio = false;

    // audiosrv とその依存を止める。DLL のロックが外れ、効果の欄の変更が次の起動で効く
    bool stop()
    {
        scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
        if (scm == nullptr)
            return false;
        audio = OpenServiceW(scm, L"Audiosrv", SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_ENUMERATE_DEPENDENTS);
        if (audio == nullptr)
            return false;
        SERVICE_STATUS_PROCESS status = {};
        DWORD need = 0;
        if (!QueryServiceStatusEx(audio, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status), sizeof(status), &need))
            return false;
        if (status.dwCurrentState == SERVICE_STOPPED)
            return true;

        DWORD count = 0;
        need = 0;
        if (!EnumDependentServicesW(audio, SERVICE_ACTIVE, nullptr, 0, &need, &count) && GetLastError() != ERROR_MORE_DATA)
            return false;
        if (need > 0) {
            std::vector<BYTE> buffer(need);
            auto* list = reinterpret_cast<LPENUM_SERVICE_STATUSW>(buffer.data());
            if (!EnumDependentServicesW(audio, SERVICE_ACTIVE, list, need, &need, &count))
                return false;
            for (DWORD i = 0; i < count; ++i) {
                stoppedDependents.emplace_back(list[i].lpServiceName);
                if (!stopOne(scm, stoppedDependents.back()))
                    return false;
            }
        }

        restoreAudio = true;
        SERVICE_STATUS control = {};
        ControlService(audio, SERVICE_CONTROL_STOP, &control);
        return waitState(audio, SERVICE_STOPPED, 30000);
    }

    bool start()
    {
        bool ok = true;
        if (restoreAudio) {
            ok = startService(audio);
            restoreAudio = false;
        }
        for (auto it = stoppedDependents.rbegin(); it != stoppedDependents.rend(); ++it)
            ok = startOne(scm, *it) && ok;
        stoppedDependents.clear();
        return ok;
    }

    bool stopOrRestore()
    {
        if (stop())
            return true;
        if (!start())
            setupLog(L"audio: could not restore one or more stopped services");
        return false;
    }

    ~AudioStopper()
    {
        if (audio != nullptr)
            CloseServiceHandle(audio);
        if (scm != nullptr)
            CloseServiceHandle(scm);
    }
};

// --- 部品の置き場と登録 ------------------------------------------------------

// 埋め込んだ DLL を Program Files へ書く。同じなら書き直さない。違っていて使用中なら、呼ぶ側が先に audiosrv を止めている。
// 書きかけに書いて指紋を確かめてから入れ替えるので、失敗しても前の部品は壊れない（micrelay::installFile）
bool placeDll()
{
    if (!embeddedTrusted())
        return false;
    const BYTE* data = nullptr;
    DWORD size = 0;
    if (!embeddedDll(data, size))
        return false;
    CreateDirectoryW(installParent().c_str(), nullptr);
    CreateDirectoryW(installFolder().c_str(), nullptr);
    return micrelay::installFile(installedDll(), data, size, expectedHex());
}

// 同じ部品を置き場ごとの番号で登録する（仕様書 2.33）
bool registerApoAs(const std::wstring& clsid)
{
    const std::wstring dll = installedDll();
    const std::wstring com = L"SOFTWARE\\Classes\\CLSID\\" + clsid;
    bool ok = setString(com, nullptr, micrelay::kApoFriendlyName);
    ok = setString(com + L"\\InprocServer32", nullptr, dll) && ok;
    ok = setString(com + L"\\InprocServer32", L"ThreadingModel", L"Both") && ok;
    const std::wstring apo = L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + clsid;
    ok = setString(apo, L"FriendlyName", micrelay::kApoFriendlyName) && ok;
    ok = setString(apo, L"Copyright", L"Copyright (C) 2026 Yuruico Vaisravana") && ok;
    ok = setDword(apo, L"MajorVersion", 1) && ok;
    ok = setDword(apo, L"MinorVersion", 0) && ok;
    ok = setDword(apo, L"Flags", 0x0F) && ok;
    ok = setDword(apo, L"MinInputConnections", 1) && ok;
    ok = setDword(apo, L"MaxInputConnections", 1) && ok;
    ok = setDword(apo, L"MinOutputConnections", 1) && ok;
    ok = setDword(apo, L"MaxOutputConnections", 1) && ok;
    ok = setDword(apo, L"MaxInstances", 0xFFFFFFFF) && ok;
    ok = setDword(apo, L"NumAPOInterfaces", 1) && ok;
    ok = setString(apo, L"APOInterface0", kApoInterface) && ok;
    return ok;
}

bool registerApo()
{
    bool ok = true;
    for (const auto* clsid : micrelay::kApoClsidTexts)
        ok = registerApoAs(clsid) && ok;
    return ok;
}

void unregisterApo()
{
    for (const auto* text : micrelay::kApoClsidTexts) {
        const std::wstring clsid = text;
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + clsid).c_str());
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Classes\\CLSID\\" + clsid).c_str());
    }
}

// --- RAW に対応しているかの値（仕様書 8.5・2026-11-07 の実機）------------------
// Discord は録音デバイスが RAW に対応していると RAW で開くらしく、効果（部品）を通らなかった（C922 と CABLE Output）。
// 付けている間はこの値を「対応していない」にして、ふつうの開き方にしてもらう。前の値は控えて、外すときに戻す
const wchar_t* kRawSupported = L"{8943b373-388c-4395-b557-bc6dbaffafdb},2";   // PKEY_Devices_AudioDevice_RawProcessingSupported
std::wstring propsPath(const std::wstring& guid) { return std::wstring(kCaptureRoot) + guid + L"\\Properties"; }
std::wstring rawBackupPath(const std::wstring& guid) { return backupPath(guid) + L"\\Raw"; }

void turnRawOff(const std::wstring& guid)
{
    HKEY props = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, propsPath(guid).c_str(), 0, KEY_READ | KEY_SET_VALUE, &props) != ERROR_SUCCESS) {
        setupLog(L"raw: cannot open the properties of %s", guid.c_str());
        return;
    }
    DWORD type = 0, size = 0;
    const auto original = RegQueryValueExW(props, kRawSupported, nullptr, &type, nullptr, &size);
    const bool exists = original == ERROR_SUCCESS;
    std::vector<BYTE> before(size);
    if ((exists && size > 0 && RegQueryValueExW(props, kRawSupported, nullptr, &type, before.data(), &size) != ERROR_SUCCESS)
        || (!exists && original != ERROR_FILE_NOT_FOUND)) {
        RegCloseKey(props);
        return;
    }
    before.resize(size);
    if (!keyExists(rawBackupPath(guid))) {
        const DWORD stored = exists ? type : 1;
        const auto* bytes = reinterpret_cast<const BYTE*>(&stored);
        std::vector<Value> values{{exists ? L"type" : L"missing", REG_DWORD, {bytes, bytes + sizeof(stored)}}};
        if (exists)
            values.push_back({L"value", REG_BINARY, before});
        if (!saveBackup(rawBackupPath(guid), values)) {
            RegCloseKey(props);
            setupLog(L"raw: cannot keep the original value, left as is");
            return;
        }
    }
    // 保存の形は VT_BOOL（0x0B）・1・値。false は 0
    static const BYTE kFalse[12] = {0x0b, 0, 0, 0, 0x01, 0, 0, 0, 0, 0, 0, 0};
    const LSTATUS s = RegSetValueExW(props, kRawSupported, 0, exists ? type : REG_BINARY, kFalse, sizeof(kFalse));
    RegCloseKey(props);
    setupLog(L"raw: turned off for %s (%ld, was %s)", guid.c_str(), static_cast<long>(s), exists && before.size() >= 10 && before[8] != 0 ? L"on" : L"off or missing");
}

bool restoreRaw(const std::wstring& guid)
{
    HKEY backup = nullptr;
    const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, rawBackupPath(guid).c_str(), 0, KEY_READ, &backup);
    if (opened != ERROR_SUCCESS)
        return opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND;
    DWORD missing = 0, size = sizeof(missing);
    const bool wasMissing = RegQueryValueExW(backup, L"missing", nullptr, nullptr, reinterpret_cast<BYTE*>(&missing), &size) == ERROR_SUCCESS && missing != 0;
    DWORD type = REG_BINARY, valueSize = 0;
    size = sizeof(type);
    bool hasValue = RegQueryValueExW(backup, L"type", nullptr, nullptr, reinterpret_cast<BYTE*>(&type), &size) == ERROR_SUCCESS
        && RegQueryValueExW(backup, L"value", nullptr, nullptr, nullptr, &valueSize) == ERROR_SUCCESS;
    std::vector<BYTE> value(valueSize);
    if (hasValue && valueSize > 0)
        hasValue = RegQueryValueExW(backup, L"value", nullptr, nullptr, value.data(), &valueSize) == ERROR_SUCCESS;
    RegCloseKey(backup);
    if (!wasMissing && !hasValue)
        return false;
    HKEY props = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, propsPath(guid).c_str(), 0, KEY_SET_VALUE, &props) != ERROR_SUCCESS)
        return false;
    const auto status = wasMissing ? RegDeleteValueW(props, kRawSupported)
                                   : RegSetValueExW(props, kRawSupported, 0, type, value.data(), valueSize);
    RegCloseKey(props);
    return status == ERROR_SUCCESS || (wasMissing && status == ERROR_FILE_NOT_FOUND);
}

// --- 効果の欄の書き換え（audiosrv を止めている間に呼ぶ）----------------------

// 選んだ録音デバイスの効果の欄に部品を書く。前の値は最初の 1 回だけ控える
ExitCode writeFx(const std::wstring& guid)
{
    const std::wstring fx = fxPath(guid);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, fx.c_str(), 0, nullptr, 0, KEY_READ | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return ExitCode::kRegistryFailed;
    // 前の値を控える（上書きしない）。控えられないときは付けない
    if (!keyExists(backupPath(guid))) {
        const auto before = readValues(key);
        if (!before || !saveBackup(backupPath(guid), *before)) {
            RegCloseKey(key);
            return ExitCode::kRegistryFailed;
        }
    }
    // 置き場ごとに別の番号を書く。中身は同じ部品（仕様書 2.33）
    const auto put = [key](const wchar_t* name, const wchar_t* clsid) {
        return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(clsid), static_cast<DWORD>((wcslen(clsid) + 1) * sizeof(wchar_t)));
    };
    // 古い形の欄（LFX と GFX）と新しい形（SFX）に書く（鍵の事実。audiodg は古い形でないと読まない）
    LSTATUS a = put(kLfxValue, micrelay::kApoClsidText);
    LSTATUS b = put(kGfxValue, micrelay::kApoClsidGfxText);
    LSTATUS c = put(kSfxValue, micrelay::kApoClsidSfxText);
    RegSetValueExW(key, kSfxModes, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(kSfxModeList), sizeof(kSfxModeList));
    const LSTATUS m = put(kMfxValue, micrelay::kApoClsidMfxText);
    RegSetValueExW(key, kMfxModes, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(kRawModeList), sizeof(kRawModeList));
    // Discord は RAW に対応する録音デバイスを RAW で開き、LFX・GFX・SFX を飛ばす（2026-11-07 の実機）。EFX は RAW でも通る
    const LSTATUS e = put(kEfxValue, micrelay::kApoClsidEfxText);
    RegSetValueExW(key, kEfxModes, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(kDefaultMode), sizeof(kDefaultMode));
    setupLog(L"fx: wrote LFX %ld, GFX %ld, SFX %ld, MFX %ld, EFX %ld", static_cast<long>(a), static_cast<long>(b), static_cast<long>(c), static_cast<long>(m), static_cast<long>(e));
    // 「オーディオの拡張機能」が切ってあれば入れる
    DWORD zero = 0;
    if (RegQueryValueExW(key, kDisableSysFx, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
        RegSetValueExW(key, kDisableSysFx, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
    RegCloseKey(key);
    if (a == ERROR_SUCCESS && b == ERROR_SUCCESS && c == ERROR_SUCCESS)
        turnRawOff(guid);   // Discord などが RAW で開いて部品を飛ばさないように
    return (a == ERROR_SUCCESS && b == ERROR_SUCCESS && c == ERROR_SUCCESS) ? ExitCode::kOk : ExitCode::kRegistryFailed;
}

ExitCode restoreFx(const std::wstring& guid)
{
    HKEY backup = nullptr;
    const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, backupPath(guid).c_str(), 0, KEY_READ, &backup);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND)
        return ExitCode::kNothingToRestore;
    if (opened != ERROR_SUCCESS)
        return ExitCode::kRegistryFailed;
    const auto saved = readValues(backup);
    RegCloseKey(backup);
    if (!saved)
        return ExitCode::kRegistryFailed;
    const std::wstring fx = fxPath(guid);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, fx.c_str(), 0, nullptr, 0, KEY_READ | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return ExitCode::kRegistryFailed;
    const auto current = readValues(key);
    bool restored = current && writeValues(key, *saved);
    if (restored) {
        for (const auto& v : *current) {
            if (std::any_of(saved->begin(), saved->end(), [&](const Value& original) {
                    return _wcsicmp(v.name.c_str(), original.name.c_str()) == 0;
                }))
                continue;
            const auto status = RegDeleteValueW(key, v.name.c_str());
            restored = (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND) && restored;
        }
    }
    RegCloseKey(key);
    if (!restored || !restoreRaw(guid))
        return ExitCode::kRegistryFailed;
    return RegDeleteTreeW(HKEY_LOCAL_MACHINE, backupPath(guid).c_str()) == ERROR_SUCCESS
        ? ExitCode::kOk : ExitCode::kRegistryFailed;
}

// 控えのある録音デバイスの guid を全部集める
std::optional<std::vector<std::wstring>> backedUp()
{
    std::vector<std::wstring> guids;
    HKEY key = nullptr;
    const auto opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (std::wstring(micrelay::kStateKey) + L"\\Backup").c_str(), 0, KEY_READ, &key);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND)
        return guids;
    if (opened != ERROR_SUCCESS)
        return std::nullopt;
    LSTATUS status;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256];
        DWORD len = 256;
        status = RegEnumKeyExW(key, i, name, &len, nullptr, nullptr, nullptr, nullptr);
        if (status != ERROR_SUCCESS)
            break;
        const std::wstring guid(name, len);
        if (!guid.ends_with(L".pending"))
            guids.push_back(guid);
    }
    RegCloseKey(key);
    return status == ERROR_NO_MORE_ITEMS ? std::make_optional(std::move(guids)) : std::nullopt;
}

// --- それぞれの命令 ----------------------------------------------------------

ExitCode attach(const std::wstring& id)
{
    const std::wstring guid = guidOf(id);
    if (guid.empty())
        return ExitCode::kBadArguments;
    if (!endpointExists(guid))
        return ExitCode::kEndpointNotFound;
    if (!embeddedTrusted())
        return ExitCode::kInstallFailed;
    makeLogFolder();
    AudioStopper audio;
    if (!audio.stopOrRestore())
        return ExitCode::kAudioStopFailed;
    const bool installed = placeDll() && registerApo();
    const ExitCode fx = installed ? writeFx(guid) : ExitCode::kInstallFailed;
    const bool restarted = audio.start();
    if (!installed)
        return ExitCode::kInstallFailed;
    if (fx != ExitCode::kOk)
        return fx;
    return restarted ? ExitCode::kOk : ExitCode::kAudioRestartFailed;
}

ExitCode detach(const std::wstring& id)
{
    const std::wstring guid = guidOf(id);
    if (guid.empty())
        return ExitCode::kBadArguments;
    if (!keyExists(backupPath(guid)))
        return ExitCode::kNothingToRestore;
    AudioStopper audio;
    if (!audio.stopOrRestore())
        return ExitCode::kAudioStopFailed;
    const ExitCode restored = restoreFx(guid);
    const bool restarted = audio.start();
    if (restored != ExitCode::kOk)
        return restored;
    return restarted ? ExitCode::kOk : ExitCode::kAudioRestartFailed;
}

ExitCode switchDevice(const std::wstring& oldId, const std::wstring& newId)
{
    const std::wstring oldGuid = guidOf(oldId);
    const std::wstring newGuid = guidOf(newId);
    if (oldGuid.empty() || newGuid.empty())
        return ExitCode::kBadArguments;
    if (!endpointExists(newGuid))
        return ExitCode::kEndpointNotFound;
    if (!embeddedTrusted())
        return ExitCode::kInstallFailed;
    makeLogFolder();
    AudioStopper audio;
    if (!audio.stopOrRestore())
        return ExitCode::kAudioStopFailed;
    const bool installed = placeDll() && registerApo();
    // 古いのは控えがあれば戻す（なければ何もしない）
    auto fx = installed ? ExitCode::kOk : ExitCode::kInstallFailed;
    if (fx == ExitCode::kOk && oldGuid != newGuid) {
        const auto restored = restoreFx(oldGuid);
        if (restored != ExitCode::kNothingToRestore)
            fx = restored;
    }
    if (fx == ExitCode::kOk)
        fx = writeFx(newGuid);
    const bool restarted = audio.start();
    if (!installed)
        return ExitCode::kInstallFailed;
    if (fx != ExitCode::kOk)
        return fx;
    return restarted ? ExitCode::kOk : ExitCode::kAudioRestartFailed;
}

ExitCode uninstall()
{
    AudioStopper audio;
    if (!audio.stopOrRestore())
        return ExitCode::kAudioStopFailed;
    const auto backups = backedUp();
    if (!backups) {
        audio.start();
        return ExitCode::kRegistryFailed;
    }
    for (const auto& guid : *backups) {
        const auto restored = restoreFx(guid);
        if (restored != ExitCode::kOk) {
            audio.start();
            return restored;
        }
    }
    unregisterApo();
    const std::wstring dll = installedDll();
    if (!micrelay::removeInstalledFiles(dll, installFolder(), installParent())) {
        // DLL がまだ使われていて今は消せない。再起動の後に DLL を消し、続けて置き場と親のフォルダーも消す
        // （フォルダーは空のときだけ Windows が消す。前は DLL だけを予約したので、空のフォルダーがずっと残った。最終チェック 1 回目の E7）
        MoveFileExW(dll.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(installFolder().c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(installParent().c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    micrelay::removeStateKeys(HKEY_LOCAL_MACHINE, micrelay::kStateKey, kStateParentKey);
    const bool restarted = audio.start();
    return restarted ? ExitCode::kOk : ExitCode::kAudioRestartFailed;
}

ExitCode confirmAndUninstall()
{
    const int answer = MessageBoxW(nullptr, L"Unleashing の「Windows のマイクとして送る」部品を外して消しますか。\n付けてある録音デバイスは元の音に戻ります。Windows の音が数秒止まります。",
                                   L"Unleashing Mic Relay", MB_YESNO | MB_ICONQUESTION);
    if (answer != IDYES)
        return ExitCode::kCancelled;
    return uninstall();
}

}   // namespace

int wmain(int argc, wchar_t** argv)
{
    // まず DLL の読み込み先を System32 だけに絞る（すり替えを避ける。仕様書 8.5）
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    _setmode(_fileno(stdout), _O_U8TEXT);
    const std::wstring command = argc >= 2 ? argv[1] : L"";

    // 指紋だけの確認。管理者は要らない（レジストリも音のデバイスも触らない）
    if (command == L"--self-check")
        return embeddedTrusted() ? ExitCode::kOk : ExitCode::kInstallFailed;

    // 引数なしはダブルクリック。外して消すかを尋ねる
    if (command.empty()) {
        if (!isAdmin())
            return ExitCode::kNotAdmin;
        const ExitCode code = confirmAndUninstall();
        if (micrelay::logsResultOf(command, code))
            setupLog(L"(double-click) uninstall -> %d", static_cast<int>(code));
        return code;
    }

    const bool okShape = (command == L"attach" && argc >= 3) || (command == L"detach" && argc >= 3) || (command == L"repair" && argc >= 3) ||
                         (command == L"switch" && argc >= 4) || (command == L"uninstall");
    if (!okShape) {
        std::wprintf(L"使い方: UnleashingMicRelay.exe attach <ID> | detach <ID> | switch <古いID> <新しいID> | repair <ID> | uninstall | --self-check\n");
        return ExitCode::kBadArguments;
    }
    if (!isAdmin())
        return ExitCode::kNotAdmin;

    ExitCode code = ExitCode::kBadArguments;
    if (command == L"attach")
        code = attach(argv[2]);
    else if (command == L"repair")
        code = attach(argv[2]);   // つなぎ直す。控えは残したまま付け直す
    else if (command == L"detach")
        code = detach(argv[2]);
    else if (command == L"switch")
        code = switchDevice(argv[2], argv[3]);
    else if (command == L"uninstall")
        code = uninstall();

    if (micrelay::logsResultOf(command, code))
        setupLog(L"%ls %ls%ls%ls -> %d", command.c_str(), argc >= 3 ? argv[2] : L"", argc >= 4 ? L" " : L"", argc >= 4 ? argv[3] : L"", static_cast<int>(code));
    return code;
}
