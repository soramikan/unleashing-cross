// Windows の起動時に開く（仕様書 2.38）。スタートアップのフォルダーのショートカットで持つ。
// レジストリの Run には書かない。ウイルス対策の点数を上げないためと、ユーザーが自分で見つけて消せるように。
// 入と切はショートカットがあるかどうかで決める。ユーザーが消したら切に戻り、勝手に作り直さない。
#pragma once

#include <JuceHeader.h>

#include <vector>

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "uuid.lib")

namespace unleashing {

class StartupShortcut final {
public:
    static constexpr const char* kArgument = "--startup";

    // folder が空なら本物のスタートアップのフォルダー。試験では別のフォルダーを渡す
    explicit StartupShortcut(const juce::File& folder = {}) : folder_(folder == juce::File() ? startupFolder() : folder) {}

    static juce::File startupFolder()
    {
        PWSTR path = nullptr;
        juce::File folder;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &path)))
            folder = juce::File(juce::String(path));
        CoTaskMemFree(path);
        return folder;
    }

    juce::File file() const { return folder_.getChildFile("Unleashing.lnk"); }
    bool exists() const { return folder_ != juce::File() && file().existsAsFile(); }

    // ショートカットの向き先の exe。読めなければ空
    juce::File target() const
    {
        if (!exists())
            return {};
        const ComScope com;
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> persist;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) || FAILED(link.As(&persist))
            || FAILED(persist->Load(file().getFullPathName().toWideCharPointer(), STGM_READ)))
            return {};
        wchar_t path[MAX_PATH] = {};
        if (FAILED(link->GetPath(path, MAX_PATH, nullptr, SLGP_RAWPATH)))
            return {};
        return juce::File(juce::String(path));
    }

    // ショートカットに付けた引数（試験用）
    juce::String arguments() const
    {
        if (!exists())
            return {};
        const ComScope com;
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> persist;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) || FAILED(link.As(&persist))
            || FAILED(persist->Load(file().getFullPathName().toWideCharPointer(), STGM_READ)))
            return {};
        wchar_t args[MAX_PATH] = {};
        if (FAILED(link->GetArguments(args, MAX_PATH)))
            return {};
        return juce::String(args);
    }

    bool create(const juce::File& exe)
    {
        if (folder_ == juce::File() || !folder_.createDirectory())
            return false;
        const ComScope com;
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> persist;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) || FAILED(link.As(&persist)))
            return false;
        link->SetPath(exe.getFullPathName().toWideCharPointer());
        link->SetArguments(juce::String(kArgument).toWideCharPointer());
        link->SetWorkingDirectory(exe.getParentDirectory().getFullPathName().toWideCharPointer());
        link->SetDescription(L"Unleashing - Extra Stream Mixer -");
        link->SetIconLocation(exe.getFullPathName().toWideCharPointer(), 0);
        return SUCCEEDED(persist->Save(file().getFullPathName().toWideCharPointer(), TRUE)) && exists();
    }

    bool remove() { return !exists() || file().deleteFile(); }

    // ショートカットがあって、ほかの exe を向いていれば今の exe へ向け直す。向け直したら true。
    // 今の exe が一時フォルダーの下なら向け直さない。zip の中から直に開くと、エクスプローラーが一時フォルダーへ取り出して動かす。
    // そこへ向け直すと、一時フォルダーが消えた後のサインインで何も起動しなかった（最終チェック 1 回目の E9）
    bool refresh(const juce::File& exe)
    {
        if (!exists() || target() == exe || isInTempFolder(exe))
            return false;
        return create(exe);
    }

    // 一時フォルダーの下か。Windows の一時フォルダーの名前は短い形（8.3）で来ることがあるので、どちらも長い形に直して比べる
    static bool isInTempFolder(const juce::File& file)
    {
        const auto temp = longPathOf(juce::File::getSpecialLocation(juce::File::tempDirectory));
        return temp != juce::File() && longPathOf(file).isAChildOf(temp);
    }

    // タスクマネージャーで無効にしたか。Windows の StartupApproved を読むだけで、書き換えない
    bool disabledInTaskManager() const
    {
        if (!exists())
            return false;
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
            return false;
        BYTE data[16] = {};
        DWORD size = sizeof data;
        DWORD type = 0;
        const bool read = RegQueryValueExW(key, file().getFileName().toWideCharPointer(), nullptr, &type, data, &size) == ERROR_SUCCESS && type == REG_BINARY && size >= 1;
        RegCloseKey(key);
        // 先頭が 2 なら有効、3 なら無効（奇数が無効）
        return read && (data[0] & 1) != 0;
    }

private:
    // 長い形の名前。読めなければ（ないファイルなど）そのまま
    static juce::File longPathOf(const juce::File& file)
    {
        std::vector<wchar_t> buffer(32768);
        const auto length = GetLongPathNameW(file.getFullPathName().toWideCharPointer(), buffer.data(), static_cast<DWORD>(buffer.size()));
        return length > 0 && length < buffer.size() ? juce::File(juce::String(buffer.data())) : file;
    }

    // COM を使う間だけ初期化する。画面のスレッドはもう初期化してあるので、そのときは何もしない
    struct ComScope {
        ComScope() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
        ~ComScope()
        {
            if (SUCCEEDED(hr))
                CoUninitialize();
        }
        HRESULT hr;
    };

    juce::File folder_;
};

} // namespace unleashing
