// 「Windows のマイクとして送る」（仕様書 8.5）のうち、管理者の要らない部分。
// 録音デバイスの一覧とレート・部品が付いているか（レジストリを読むだけ）・その録音デバイスを今録っているアプリの数・つなぐ係の呼び出し
#pragma once

#include <JuceHeader.h>

#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <cstring>
#include <vector>

#include "../micrelay/MicRelayShared.h"

namespace unleashing {

struct MicEndpoint {
    juce::String id;
    juce::String name;
    int rate = 0;   // 共有モードの形式のレート。読めなければ 0
};

namespace micendpoints {

inline int mixRate(IMMDevice* device)
{
    Microsoft::WRL::ComPtr<IAudioClient> client;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)))
        return 0;
    WAVEFORMATEX* mix = nullptr;
    if (FAILED(client->GetMixFormat(&mix)) || mix == nullptr)
        return 0;
    const int rate = static_cast<int>(mix->nSamplesPerSec);
    CoTaskMemFree(mix);
    return rate;
}

// 使える録音デバイス。名前の順に並べる
inline std::vector<MicEndpoint> list()
{
    using Microsoft::WRL::ComPtr;
    std::vector<MicEndpoint> out;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &devices)))
        return out;
    UINT count = 0;
    devices->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(devices->Item(i, &device)))
            continue;
        MicEndpoint e;
        LPWSTR id = nullptr;
        if (SUCCEEDED(device->GetId(&id)) && id != nullptr) {
            e.id = juce::String(id);
            CoTaskMemFree(id);
        }
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
                e.name = juce::String(v.pwszVal);
            PropVariantClear(&v);
        }
        e.rate = mixRate(device.Get());
        if (e.id.isNotEmpty())
            out.push_back(e);
    }
    std::sort(out.begin(), out.end(), [](const MicEndpoint& a, const MicEndpoint& b) { return a.name.compareNatural(b.name) < 0; });
    return out;
}

inline int rateOf(const juce::String& id)
{
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (id.isEmpty() || FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)))
        return 0;
    return mixRate(device.Get());
}

// 部品が付いているか（仕様書 8.5 の見張り）。レジストリを読むだけなので管理者は要らない
enum class State { Missing, NotAttached, Disabled, Attached };

inline State stateOf(const juce::String& id)
{
    // ID は {0.0.1.00000000}.{guid} の形。後ろの {guid} がレジストリの鍵の名前
    const int dot = id.indexOf("}.{");
    if (dot < 0)
        return State::Missing;
    const auto guid = id.substring(dot + 2);
    const auto path = juce::String("SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Capture\\") + guid;
    HKEY endpoint = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.toWideCharPointer(), 0, KEY_READ | KEY_WOW64_64KEY, &endpoint) != ERROR_SUCCESS)
        return State::Missing;
    RegCloseKey(endpoint);
    HKEY fx = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (path + "\\FxProperties").toWideCharPointer(), 0, KEY_READ | KEY_WOW64_64KEY, &fx) != ERROR_SUCCESS)
        return State::NotAttached;
    const auto readString = [fx](const wchar_t* name) {
        wchar_t buffer[128] = {};
        DWORD size = sizeof(buffer) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegQueryValueExW(fx, name, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size) != ERROR_SUCCESS || type != REG_SZ)
            return juce::String();
        return juce::String(buffer);
    };
    // 置き場ごとに番号が違う（仕様書 2.33）。0.28 までは LFX と GFX に同じ番号を書いていた
    const auto isOurs = [](const juce::String& value) {
        for (const auto* clsid : micrelay::kApoClsidTexts)
            if (value.equalsIgnoreCase(juce::String(clsid)))
                return true;
        return false;
    };
    bool attached = false;
    for (const auto* slot : {L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1", L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},2", L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5",
                             L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},6", L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},7"})
        attached = attached || isOurs(readString(slot));
    DWORD disabled = 0, size = sizeof(disabled), type = 0;
    const bool off = RegQueryValueExW(fx, L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5", nullptr, &type, reinterpret_cast<BYTE*>(&disabled), &size) == ERROR_SUCCESS && type == REG_DWORD && disabled != 0;
    RegCloseKey(fx);
    if (!attached)
        return State::NotAttached;
    return off ? State::Disabled : State::Attached;
}

// その録音デバイスを今録っているアプリの数（本体は録らないので、そのまま数える）
inline int activeCaptures(const juce::String& id)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioSessionManager2> manager;
    ComPtr<IAudioSessionEnumerator> sessions;
    if (id.isEmpty() || FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)) ||
        FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) || FAILED(manager->GetSessionEnumerator(&sessions)))
        return 0;
    int count = 0, active = 0;
    sessions->GetCount(&count);
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> control;
        AudioSessionState state = AudioSessionStateInactive;
        if (SUCCEEDED(sessions->GetSession(i, &control)) && SUCCEEDED(control->GetState(&state)) && state == AudioSessionStateActive)
            ++active;
    }
    return active;
}

// つなぐ係を管理者で動かして、終わるまで待つ（画面のスレッドでは呼ばない）。
// 終わりのコード（micrelay::ExitCode）を返す。許可されなかったら kCancelled、係が見つからなければ −1
// 付けてある部品が、同じ zip のつなぐ係の中の部品と同じか（仕様書 2.33）。上書きで新しい版にしたときに古いまま残るので確かめる。
// 係の exe は資源として読むだけで動かさない。管理者は要らない
enum class PartState { Current, Outdated, NotInstalled, Unknown };

inline PartState installedPart(const juce::File& helper)
{
    // 64 ビットの本体なので C:\Program Files（係が部品を置く場所と同じ）
    const juce::File installed = juce::File::getSpecialLocation(juce::File::globalApplicationsDirectory)
                                     .getChildFile(juce::String(micrelay::kInstallSubfolder))
                                     .getChildFile(juce::String(micrelay::kDllName));
    if (!installed.existsAsFile())
        return PartState::NotInstalled;
    HMODULE module = LoadLibraryExW(helper.getFullPathName().toWideCharPointer(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (module == nullptr)
        return PartState::Unknown;
    PartState result = PartState::Unknown;
    if (HRSRC res = FindResourceW(module, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10))) {   // IDR_MICRELAY_DLL（micrelay_resource.h）
        if (HGLOBAL handle = LoadResource(module, res)) {
            const auto* bundled = static_cast<const char*>(LockResource(handle));
            const auto size = static_cast<size_t>(SizeofResource(module, res));
            juce::MemoryBlock current;
            if (bundled != nullptr && size > 0 && installed.loadFileAsData(current))
                result = current.getSize() == size && std::memcmp(current.getData(), bundled, size) == 0 ? PartState::Current : PartState::Outdated;
        }
    }
    FreeLibrary(module);
    return result;
}

inline int runHelper(const juce::File& helper, const juce::String& arguments)
{
    if (!helper.existsAsFile())
        return -1;
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"runas";
    const auto path = helper.getFullPathName();
    info.lpFile = path.toWideCharPointer();
    info.lpParameters = arguments.toWideCharPointer();
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || info.hProcess == nullptr)
        return GetLastError() == ERROR_CANCELLED ? micrelay::kCancelled : -1;
    // 係は Windows Audio の入れ直しで 30 秒ずつ 4 回まで待つので、2 分を超えることがある。
    // 2 分で諦めると「見つかりません」と出て、まだ動いている係をもう一度起動できた（v0.34 の検査 1 回目）
    WaitForSingleObject(info.hProcess, 10 * 60 * 1000);
    DWORD code = static_cast<DWORD>(-1);
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    return code == STILL_ACTIVE ? -3 : static_cast<int>(code);
}

} // namespace micendpoints
} // namespace unleashing
