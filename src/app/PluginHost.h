// VST3 と旧形式（VST2）を探して読み込む部分（仕様書 9.2）。調べるのは別のプロセスで行い、落ちても本体を巻き込まない。
#pragma once

#include <JuceHeader.h>

#include "AppFiles.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <mutex>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#else
 #include <cerrno>
 #include <csignal>
 #include <spawn.h>
 #include <sys/wait.h>
 extern char** environ;
#endif

namespace unleashing {

class PluginHost {
public:
    PluginHost() { juce::addDefaultFormatsToManager(formats_); }

    juce::AudioPluginFormat* formatNamed(const juce::String& name) const
    {
        for (auto* f : formats_.getFormats())
            if (f->getName() == name)
                return f;
        return nullptr;
    }

    juce::AudioPluginFormat* vst3Format() const { return formatNamed("VST3"); }
    juce::AudioPluginFormat* vst2Format() const { return formatNamed("VST"); }
    juce::AudioPluginFormat* audioUnitFormat() const { return formatNamed("AudioUnit"); }

    static bool isVst2Path(const juce::String& path)
    {
#if JUCE_MAC
        return path.endsWithIgnoreCase(".vst");
#else
        return path.endsWithIgnoreCase(".dll");
#endif
    }

    static bool isAudioUnitIdentifier(const juce::String& source)
    {
        return source.startsWithIgnoreCase("AudioUnit:");
    }

    static bool sourceExists(const juce::PluginDescription& description)
    {
#if JUCE_INTERNAL_HAS_AU
        if (description.pluginFormatName == "AudioUnit")
            return isAudioUnitIdentifier(description.fileOrIdentifier)
                && juce::AudioUnitPluginFormat{}.doesPluginStillExist(description);
#endif
        return description.fileOrIdentifier.isNotEmpty() && juce::File(description.fileOrIdentifier).exists();
    }

    // 画面のスレッドから呼ぶ
    std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription& d, double sampleRate, int block, juce::String& error)
    {
        return formats_.createPluginInstance(d, sampleRate, block, error);
    }

    // 子プロセスの側。1 つのファイルを調べて、結果を XML で書き出す。落ちるときの窓を出さない
    int runScanChild(const juce::String& pluginPath, const juce::File& outFile)
    {
       #if JUCE_WINDOWS
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
       #endif
        auto* format = isVst2Path(pluginPath) ? vst2Format() : vst3Format();
#if JUCE_INTERNAL_HAS_AU
        if (isAudioUnitIdentifier(pluginPath))
            format = audioUnitFormat();
#endif
        if (!format)
            return 3;
        if (format == vst3Format()) {
            const auto listing = listVst3(pluginPath);
            // 中の VST の数を先に書く。親はこれを見て待つ時間を延ばす（仕様書 2.31。Waves のシェルは 1 本ずつ作るので時間が掛かる）
            if (listing.effects > 0)
                writeTextFile(outFile.getSiblingFile(outFile.getFileName() + ".count"), juce::String(listing.effects));
            // Waves のシェルと中身の多いものは、作らずに工場の一覧だけで登録する（仕様書 2.35）
            const bool forced = juce::SystemStats::getEnvironmentVariable("UNL_TEST_LIST_ONLY", {}).isNotEmpty();
            if (listing.loaded && (forced || listOnly(listing))) {
                juce::XmlElement root("SCAN");
                root.setAttribute("listOnly", 1);
                if (listing.descriptions.empty() && isWaves(listing))
                    root.setAttribute("emptyShell", 1);
                for (const auto& d : listing.descriptions)
                    root.addChildElement(d.createXml().release());
                return finishScan(writeTextFile(outFile, root.toString()));
            }
        }
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile(found, pluginPath);
        juce::XmlElement root("SCAN");
        for (auto* d : found)
            root.addChildElement(d->createXml().release());
        return finishScan(writeTextFile(outFile, root.toString()));
    }

    // 結果を書き終えたら、VST の後片付けを待たずに終える。Waves のシェルは終わるところで落ちることがあり（0xC0000005）、
    // そのままだと書き終えた結果まで「落ちました」で捨ててしまう（仕様書 2.35）
    static int finishScan(bool written)
    {
       #if JUCE_WINDOWS
        if (written)
            TerminateProcess(GetCurrentProcess(), 0);
       #endif
        return written ? 0 : 4;
    }

    // VST3 の工場（factory）の一覧を読んだ結果（仕様書 2.31・2.35）。VST は作らない
    struct Vst3Listing {
        bool loaded = false;   // 工場を読めたか
        int effects = 0;       // 中のエフェクトの数
        juce::String vendor;   // 工場の作り手の名前
        std::vector<juce::PluginDescription> descriptions;   // 作らずに作った説明。JUCE の作り方に合わせる
    };

    // 中にこれだけ以上入っているファイルは、1 本ずつ作らずに一覧だけで登録する（仕様書 2.35）
    static constexpr int kListOnlyFrom = 20;

    // 作者名が Waves か（仕様書 2.146）。「Wavesfactory」など、名前に Waves を含む別の作者は外す。Waves の殻の作者名は「Waves」か「Waves Audio …」
    static bool isWaves(const Vst3Listing& l)
    {
        const auto v = l.vendor.trim();
        return v.startsWithIgnoreCase("Waves") && (v.length() == 5 || !juce::CharacterFunctions::isLetterOrDigit(v[5]));
    }

    // 作らずに一覧だけで登録するか。Waves のシェルは作るたびに時間が掛かり、環境によっては作るところで失敗する
    static bool listOnly(const Vst3Listing& l) { return isWaves(l) || l.effects >= kListOnlyFrom; }

    // JUCE が VST3 に付ける番号（juce_VST3PluginFormatImpl.h の getHashForRange と getNormalisedTUID と同じ計算）
    static int vst3DeprecatedUid(const char* cid)
    {
        std::uint32_t value = 0;
        for (int i = 0; i < 16; ++i)
            value = value * 31u + static_cast<std::uint32_t>(cid[i]);
        return static_cast<int>(value);
    }

    static int vst3UniqueId(const char* cid)
    {
        const auto* d = reinterpret_cast<const std::uint8_t*>(cid);
        const auto make = [](std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t e) {
            return (static_cast<std::uint32_t>(a) << 24) | (static_cast<std::uint32_t>(b) << 16) | (static_cast<std::uint32_t>(c) << 8) | static_cast<std::uint32_t>(e);
        };
        // Windows の並び（COM_COMPATIBLE）
        const std::uint32_t longs[4] = {make(d[3], d[2], d[1], d[0]), make(d[5], d[4], d[7], d[6]), make(d[8], d[9], d[10], d[11]), make(d[12], d[13], d[14], d[15])};
        std::uint32_t value = 0;
        for (const auto l : longs)
            value = value * 31u + l;
        return static_cast<int>(value);
    }

    static Vst3Listing listVst3(const juce::String& path)
    {
        Vst3Listing out;
       #if JUCE_WINDOWS
        juce::File file(path);
        if (file.isDirectory())
            file = file.getChildFile("Contents").getChildFile("x86_64-win").getChildFile(file.getFileName());
        if (!file.existsAsFile())
            return out;
        // VST3 の決まりの形だけを書く（pluginterfaces/base/ipluginbase.h）
        struct FactoryInfo {
            char vendor[64];
            char url[256];
            char email[128];
            std::int32_t flags;
        };
        struct ClassInfo {
            char cid[16];
            std::int32_t cardinality;
            char category[32];
            char name[64];
        };
        struct ClassInfo2 {
            char cid[16];
            std::int32_t cardinality;
            char category[32];
            char name[64];
            std::uint32_t classFlags;
            char subCategories[128];
            char vendor[64];
            char version[64];
            char sdkVersion[64];
        };
        struct ClassInfoW {
            char cid[16];
            std::int32_t cardinality;
            char category[32];
            char16_t name[64];
            std::uint32_t classFlags;
            char subCategories[128];
            char16_t vendor[64];
            char16_t version[64];
            char16_t sdkVersion[64];
        };
        static_assert(sizeof(FactoryInfo) == 452 && sizeof(ClassInfo) == 116 && sizeof(ClassInfo2) == 440 && sizeof(ClassInfoW) == 696, "VST3 の形");
        struct Unknown {
            virtual std::int32_t __stdcall queryInterface(const char* iid, void** obj) = 0;
            virtual std::uint32_t __stdcall addRef() = 0;
            virtual std::uint32_t __stdcall release() = 0;
        };
        struct Factory : Unknown {
            virtual std::int32_t __stdcall getFactoryInfo(FactoryInfo* info) = 0;
            virtual std::int32_t __stdcall countClasses() = 0;
            virtual std::int32_t __stdcall getClassInfo(std::int32_t index, ClassInfo* info) = 0;
            virtual std::int32_t __stdcall createInstance(const char* cid, const char* iid, void** obj) = 0;
        };
        struct Factory2 : Factory {
            virtual std::int32_t __stdcall getClassInfo2(std::int32_t index, ClassInfo2* info) = 0;
        };
        struct Factory3 : Factory2 {
            virtual std::int32_t __stdcall getClassInfoUnicode(std::int32_t index, ClassInfoW* info) = 0;
            virtual std::int32_t __stdcall setHostContext(Unknown* context) = 0;
        };
        // INLINE_UID の Windows の並び
        const auto iid = [](std::uint32_t l1, std::uint32_t l2, std::uint32_t l3, std::uint32_t l4) {
            std::array<char, 16> b{};
            const std::uint32_t parts[16] = {l1, l1 >> 8, l1 >> 16, l1 >> 24, l2 >> 16, l2 >> 24, l2, l2 >> 8,
                                             l3 >> 24, l3 >> 16, l3 >> 8, l3, l4 >> 24, l4 >> 16, l4 >> 8, l4};
            for (size_t i = 0; i < 16; ++i)
                b[i] = static_cast<char>(static_cast<std::uint8_t>(parts[i] & 0xFFu));
            return b;
        };
        const auto iidFactory2 = iid(0x0007B650, 0xF24B4C0B, 0xA464EDB9, 0xF00B2ABB);
        const auto iidFactory3 = iid(0x4555A2AB, 0xC1234E57, 0x9B122910, 0x36878931);
        const auto text8 = [](const char* s, size_t size) { return juce::String::fromUTF8(s, static_cast<int>(strnlen(s, size))).trim(); };
        const auto text16 = [](const char16_t* s, size_t size) {
            size_t n = 0;
            while (n < size && s[n] != 0)
                ++n;
            return juce::String(juce::CharPointer_UTF16(reinterpret_cast<const juce::CharPointer_UTF16::CharType*>(s)), n).trim();
        };

        // 読み込んだままにする。この後 JUCE が同じものを読むことがあるので、二重に初期化も解放もしない
        HMODULE module = LoadLibraryW(file.getFullPathName().toWideCharPointer());
        if (module == nullptr)
            return out;
        using InitDll = bool (*)();
        using GetFactory = Factory* (*)();
        auto init = reinterpret_cast<InitDll>(GetProcAddress(module, "InitDll"));
        auto get = reinterpret_cast<GetFactory>(GetProcAddress(module, "GetPluginFactory"));
        if (get == nullptr || (init != nullptr && !init()))
            return out;
        Factory* factory = get();
        if (factory == nullptr)
            return out;
        out.loaded = true;
        FactoryInfo factoryInfo{};
        factory->getFactoryInfo(&factoryInfo);
        out.vendor = text8(factoryInfo.vendor, sizeof factoryInfo.vendor);
        Factory2* factory2 = nullptr;
        Factory3* factory3 = nullptr;
        if (factory->queryInterface(iidFactory2.data(), reinterpret_cast<void**>(&factory2)) != 0)
            factory2 = nullptr;
        if (factory->queryInterface(iidFactory3.data(), reinterpret_cast<void**>(&factory3)) != 0)
            factory3 = nullptr;
        // JUCE はフォルダの形の VST3 では中の DLL の場所を名前にする
        const auto fileTime = file.getLastModificationTime();
        const auto now = juce::Time::getCurrentTime();
        juce::StringArray names;
        const int classes = factory->countClasses();
        for (int i = 0; i < classes && i < 100000; ++i) {
            ClassInfo info{};
            if (factory->getClassInfo(i, &info) != 0 || std::strncmp(info.category, "Audio Module Class", sizeof(info.category)) != 0)
                continue;
            ++out.effects;
            // ここから下は JUCE の findDescriptionsSlow と createPluginDescription に合わせる。入出力の数だけは作らないと分からないので 0（moduleinfo.json から読むときと同じ）
            const auto name = text8(info.name, sizeof info.name);
            if (names.contains(name, true))
                continue;
            names.add(name);
            juce::PluginDescription d;
            d.fileOrIdentifier = file.getFullPathName();
            d.lastFileModTime = fileTime;
            d.lastInfoUpdateTime = now;
            d.manufacturerName = out.vendor;
            d.name = name;
            d.descriptiveName = name;
            d.pluginFormatName = "VST3";
            d.numInputChannels = 0;
            d.numOutputChannels = 0;
            d.deprecatedUid = vst3DeprecatedUid(info.cid);
            d.uniqueId = vst3UniqueId(info.cid);
            ClassInfoW infoW{};
            ClassInfo2 info2{};
            if (factory3 != nullptr && factory3->getClassInfoUnicode(i, &infoW) == 0) {
                d.version = text16(infoW.version, 64);
                d.category = text8(infoW.subCategories, sizeof infoW.subCategories);
                if (d.manufacturerName.isEmpty())
                    d.manufacturerName = text16(infoW.vendor, 64);
            } else if (factory2 != nullptr && factory2->getClassInfo2(i, &info2) == 0) {
                d.version = text8(info2.version, sizeof info2.version);
                d.category = text8(info2.subCategories, sizeof info2.subCategories);
                if (d.manufacturerName.isEmpty())
                    d.manufacturerName = text8(info2.vendor, sizeof info2.vendor);
            }
            if (d.category.isEmpty())
                d.category = text8(info.category, sizeof info.category);
            d.isInstrument = d.category.containsIgnoreCase("Instrument");
            if (d.uniqueId != 0)
                out.descriptions.push_back(d);
        }
        if (factory3 != nullptr)
            factory3->release();
        if (factory2 != nullptr)
            factory2->release();
        factory->release();
       #else
        juce::ignoreUnused(path);
       #endif
        return out;
    }

    juce::StringArray findVst3Files(const juce::File& folder) const
    {
        auto* format = vst3Format();
        if (!format)
            return {};
        return format->searchPathsForPlugins(juce::FileSearchPath(folder.getFullPathName()), true, false);
    }

#if JUCE_MAC
    juce::StringArray defaultVstFolders() const
    {
        juce::StringArray folders;
        for (auto* format : {vst3Format(), vst2Format()}) {
            if (format == nullptr)
                continue;
            const auto paths = format->getDefaultLocationsToSearch();
            for (int i = 0; i < paths.getNumPaths(); ++i)
                folders.addIfNotAlreadyThere(paths[i].getFullPathName());
        }
        return folders;
    }

    juce::StringArray findAudioUnits() const
    {
        juce::StringArray effects;
        if (auto* format = audioUnitFormat())
            for (const auto& id : format->searchPathsForPlugins({}, false, false))
                if (id.startsWithIgnoreCase("AudioUnit:Effects/"))
                    effects.add(id);
        return effects;
    }
#endif

    // VST3 と旧形式の両方を探す
    juce::StringArray findPluginFiles(const juce::File& folder) const
    {
        auto files = findVst3Files(folder);
        if (auto* format = vst2Format())
            for (const auto& path : format->searchPathsForPlugins(juce::FileSearchPath(folder.getFullPathName()), true, false))
#if JUCE_MAC
                if (isVst2Path(path))
#else
                if (!path.containsIgnoreCase(".vst3") && isVst2File(path))
#endif
                    files.add(path);
        return files;
    }

    // 中身を動かさずに入口の名前だけを見る。VST と関係のない DLL と 32 ビットの DLL をここで落とす。
    // DLL は写さずに、ファイルの書き出しの表（PE の export）を読んで探す（最終チェック 1 回目の C3）。前は DONT_RESOLVE_DLL_REFERENCES で
    // 写していたので、調べの最中に画面のスレッドが同じ DLL を VST として読むと、Windows は初期化していない同じ DLL を返し、入口を呼んだ所で落ちた
    static bool isVst2File(const juce::String& path)
    {
       #if JUCE_WINDOWS
        juce::FileInputStream in{juce::File(path)};
        if (!in.openedOk())
            return false;
        const auto size = in.getTotalLength();
        const auto readAt = [&](juce::int64 offset, void* out, size_t bytes) {
            return offset >= 0 && bytes <= 0x7fffffff && offset + static_cast<juce::int64>(bytes) <= size && in.setPosition(offset)
                && in.read(out, static_cast<int>(bytes)) == static_cast<int>(bytes);
        };
        IMAGE_DOS_HEADER dos{};
        if (!readAt(0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
            return false;
        IMAGE_NT_HEADERS64 nt{};
        if (!readAt(dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE)
            return false;
        // 64 ビットの DLL だけ（32 ビットはこのプロセスで読めない。前の LoadLibraryExW も読めずに落としていた）
        if (nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) == 0)
            return false;
        if (nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
            return false;
        const auto exportDir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        const int sectionCount = nt.FileHeader.NumberOfSections;
        if (exportDir.VirtualAddress == 0 || exportDir.Size == 0 || sectionCount <= 0 || sectionCount > 96)
            return false;
        std::vector<IMAGE_SECTION_HEADER> sections(static_cast<size_t>(sectionCount));
        const auto sectionsAt = static_cast<juce::int64>(dos.e_lfanew) + static_cast<juce::int64>(offsetof(IMAGE_NT_HEADERS64, OptionalHeader)) + nt.FileHeader.SizeOfOptionalHeader;
        if (!readAt(sectionsAt, sections.data(), sizeof(IMAGE_SECTION_HEADER) * sections.size()))
            return false;
        const auto fileOffset = [&](DWORD rva) -> juce::int64 {
            for (const auto& s : sections) {
                const DWORD span = std::max(s.Misc.VirtualSize, s.SizeOfRawData);
                if (rva >= s.VirtualAddress && rva - s.VirtualAddress < span) {
                    const DWORD delta = rva - s.VirtualAddress;
                    return delta < s.SizeOfRawData ? static_cast<juce::int64>(s.PointerToRawData) + delta : -1;
                }
            }
            return -1;
        };
        IMAGE_EXPORT_DIRECTORY exports{};
        if (!readAt(fileOffset(exportDir.VirtualAddress), &exports, sizeof exports))
            return false;
        const DWORD nameCount = std::min<DWORD>(exports.NumberOfNames, 65536);
        std::vector<DWORD> nameRvas(nameCount);
        if (nameCount == 0 || !readAt(fileOffset(exports.AddressOfNames), nameRvas.data(), sizeof(DWORD) * nameRvas.size()))
            return false;
        for (const DWORD rva : nameRvas) {
            const auto at = fileOffset(rva);
            if (at < 0 || at >= size)
                continue;
            char name[16] = {};
            const auto bytes = static_cast<size_t>(std::min<juce::int64>(sizeof name - 1, size - at));
            if (!readAt(at, name, bytes))
                continue;
            if (std::strcmp(name, "VSTPluginMain") == 0 || std::strcmp(name, "main") == 0)
                return true;
        }
        return false;
       #else
        juce::ignoreUnused(path);
        return false;
       #endif
    }

private:
    juce::AudioPluginFormatManager formats_;
};

// 子プロセスを起動して見張る。JUCE の ChildProcess はプロセス番号を教えてくれないので自前で持つ
#if JUCE_WINDOWS
class ChildRunner {
public:
    ChildRunner() = default;
    ~ChildRunner()
    {
        if (process_ != nullptr)
            CloseHandle(process_);
    }
    ChildRunner(const ChildRunner&) = delete;
    ChildRunner& operator=(const ChildRunner&) = delete;

    bool start(const juce::StringArray& args)
    {
        juce::String line;
        for (const auto& a : args) {
            auto arg = a;
            if (arg.containsAnyOf("\" "))
                arg = arg.replace("\"", "\\\"").quoted();
            line << arg << " ";
        }
        std::wstring buffer(line.trim().toWideCharPointer());
        STARTUPINFOW startup{};
        startup.cb = sizeof startup;
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
            return false;
        CloseHandle(info.hThread);
        process_ = info.hProcess;
        pid_ = info.dwProcessId;
        return true;
    }

    bool waitFor(int milliseconds) const { return WaitForSingleObject(process_, static_cast<DWORD>(milliseconds)) == WAIT_OBJECT_0; }

    void kill() const
    {
        TerminateProcess(process_, 1);
        WaitForSingleObject(process_, 5000);
    }

    juce::uint32 exitCode() const
    {
        DWORD code = 0;
        GetExitCodeProcess(process_, &code);
        return static_cast<juce::uint32>(code);
    }

    juce::uint32 pid() const { return static_cast<juce::uint32>(pid_); }

private:
    HANDLE process_ = nullptr;
    DWORD pid_ = 0;
};

#else
class ChildRunner {
public:
    ~ChildRunner() { kill(); }
    ChildRunner() = default;
    ChildRunner(const ChildRunner&) = delete;
    ChildRunner& operator=(const ChildRunner&) = delete;

    bool start(const juce::StringArray& args)
    {
        std::vector<std::string> storage;
        for (const auto& arg : args)
            storage.push_back(arg.toStdString());
        std::vector<char*> argv;
        for (auto& arg : storage)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t child = 0;
        if (posix_spawn(&child, argv.front(), nullptr, nullptr, argv.data(), environ) != 0)
            return false;
        pid_ = child;
        return true;
    }

    bool waitFor(int milliseconds) const
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + milliseconds;
        while (!reaped_) {
            const auto result = waitpid(pid_, &status_, WNOHANG);
            if (result == pid_ || (result < 0 && errno != EINTR)) {
                if (result < 0)
                    status_ = 1 << 8;
                reaped_ = true;
            } else if (juce::Time::getMillisecondCounterHiRes() >= deadline) {
                break;
            } else {
                juce::Thread::sleep(5);
            }
        }
        return reaped_;
    }

    void kill() const
    {
        if (pid_ <= 0 || reaped_ || waitFor(0))
            return;
        ::kill(pid_, SIGKILL);
        while (waitpid(pid_, &status_, 0) < 0 && errno == EINTR) {}
        reaped_ = true;
    }

    juce::uint32 exitCode() const
    {
        return static_cast<juce::uint32>(WIFEXITED(status_) ? WEXITSTATUS(status_) : 128 + WTERMSIG(status_));
    }
    juce::uint32 pid() const { return static_cast<juce::uint32>(pid_); }

private:
    pid_t pid_ = 0;
    mutable int status_ = 0;
    mutable bool reaped_ = false;
};
#endif

// 調べた結果の一覧。ファイルの日付が変わっていなければ調べ直さない
class PluginCatalog {
public:
    // 画面を出した VST を外したときの理由（仕様書 2.140 で「窓」を「ウィンドウ」にした。前の言葉は読むときに置き換える）
    static constexpr const char* kWindowShownFailure = "ウィンドウが出たので閉じました";
    static constexpr const char* kOldWindowShownFailure = "窓が出たので閉じました";
    struct Entry {
        juce::String path;
        juce::int64 modified = 0;
        std::vector<juce::PluginDescription> plugins;
        juce::String failure;   // 空なら成功
        bool instrumentOnly = false;   // 楽器だけのファイル。失敗ではないが一覧には出さない
        // 記録用（保存しない）
        bool listOnly = false;   // 作らずに一覧だけで登録した（仕様書 2.35）
        int count = 0;           // 中のエフェクトの数
        double seconds = 0.0;    // 調べるのに掛かった時間
    };

    // 1 ファイルに 195 本入っている VST で 45 秒掛かった実例があるので、余裕を持たせる
    static constexpr int kDefaultTimeoutMs = 120000;
    // 中の数が分かったら、1 本につきこれだけ待つ。30 分より長くはしない（仕様書 2.31。Waves V17 は 1 本 2.4 秒だった）
    static constexpr int kPerEffectMs = 6000;
    static constexpr int kLongestMs = 30 * 60 * 1000;
    // 1 本だけ調べ直すときの最初の待ち時間。ライセンスの窓などに答える時間を見る
    static constexpr int kSingleTimeoutMs = 10 * 60 * 1000;
    // 一覧の作り方の版。2 は Waves のシェルを作らずに一覧だけで登録する版（仕様書 2.35）
    static constexpr int kScannerVersion = 2;

    // 調べている間に定期的に呼ぶ。true を返すと子プロセスを止める
    using ChildWatcher = std::function<bool(const juce::String& path, juce::uint32 pid)>;
    ChildWatcher childWatcher;

    // 親の側。自分自身を子プロセスとして起動して 1 つ調べる
    static Entry scanInChildProcess(const juce::File& thisExe, const juce::String& pluginPath, int timeoutMs, const ChildWatcher& watcher = {},
                                    const std::function<void(int count)>& onCount = {}, const std::atomic<bool>* cancel = nullptr)
    {
        // 記録用に、掛かった時間と中の数を残す
        const double started = juce::Time::getMillisecondCounterHiRes();
        int count = 0;
        auto e = scanChild(thisExe, pluginPath, timeoutMs, watcher, onCount, cancel, count);
        e.count = count;
        e.seconds = (juce::Time::getMillisecondCounterHiRes() - started) / 1000.0;
        return e;
    }

private:
    static Entry scanChild(const juce::File& thisExe, const juce::String& pluginPath, int timeoutMs, const ChildWatcher& watcher,
                           const std::function<void(int count)>& onCount, const std::atomic<bool>* cancel, int& count)
    {
        Entry e;
        e.path = pluginPath;
        e.modified = sourceChangedAt(pluginPath);
        // 4 つのスレッドから作るので、同じ乱数で同じ名前になることがある。プロセスの番号と通し番号で必ず別の名前にする（検査・2026-11-12）
#if JUCE_WINDOWS
        static std::atomic<juce::uint32> serial{0};
        const auto out = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("unleashing-scan-" + juce::String(static_cast<juce::int64>(GetCurrentProcessId())) + "-" + juce::String(++serial) + ".xml");
#else
        const juce::TemporaryFile result(".xml");
        const auto out = result.getFile();
#endif
        out.deleteFile();
        juce::StringArray args;
        args.add(thisExe.getFullPathName());
        args.add("--scan-one");
        args.add(pluginPath);
        args.add(out.getFullPathName());
        ChildRunner child;
        if (!child.start(args)) {
            e.failure = juce::String::fromUTF8("調べるプロセスを起動できませんでした");
            return e;
        }
        const double start = juce::Time::getMillisecondCounterHiRes();
        double deadline = start + timeoutMs;
        const auto countFile = out.getSiblingFile(out.getFileName() + ".count");
        bool finished = false;
        for (;;) {
            const int remaining = static_cast<int>(deadline - juce::Time::getMillisecondCounterHiRes());
            if (remaining <= 0)
                break;
            finished = child.waitFor(std::min(100, remaining));
            if (finished)
                break;
            // 中の数が分かったら待つ時間を延ばす（仕様書 2.31）
            if (count == 0 && countFile.existsAsFile()) {
                count = juce::jmax(0, countFile.loadFileAsString().trim().getIntValue());
                if (count > 0) {
                    const double wanted = juce::jlimit(static_cast<double>(timeoutMs), static_cast<double>(kLongestMs), static_cast<double>(count) * kPerEffectMs);
                    deadline = juce::jmax(deadline, start + wanted);
                    if (onCount)
                        onCount(count);
                }
            }
            if (cancel != nullptr && cancel->load()) {
                child.kill();
                e.failure = juce::String::fromUTF8("やめました");
                out.deleteFile();
                countFile.deleteFile();
                return e;
            }
            if (watcher && watcher(pluginPath, child.pid())) {
                child.kill();
                e.failure = juce::String::fromUTF8(kWindowShownFailure);
                out.deleteFile();
                countFile.deleteFile();
                return e;
            }
        }
        // すぐ終わったときは、待っている間に数を読んでいない
        if (count == 0 && countFile.existsAsFile()) {
            count = juce::jmax(0, countFile.loadFileAsString().trim().getIntValue());
            if (count > 0 && onCount)
                onCount(count);
        }
        countFile.deleteFile();
        if (!finished) {
            child.kill();
            e.failure = juce::String::fromUTF8("時間が掛かりすぎました");
            out.deleteFile();
            return e;
        }
        const auto code = child.exitCode();
        if (code != 0) {
            e.failure = juce::String::fromUTF8("調べている最中に落ちました（") + juce::String::toHexString(static_cast<juce::int64>(code)) + juce::String::fromUTF8("）");
            out.deleteFile();
            return e;
        }
        bool emptyShell = false;
        if (auto xml = juce::XmlDocument::parse(out)) {
            e.listOnly = xml->getBoolAttribute("listOnly", false);
            emptyShell = xml->getBoolAttribute("emptyShell", false);
            for (auto* x : xml->getChildIterator()) {
                juce::PluginDescription d;
                if (!d.loadFromXml(*x))
                    continue;
                if (d.isInstrument)
                    e.instrumentOnly = true;
                else
                    e.plugins.push_back(d);
            }
        }
        out.deleteFile();
        if (!e.plugins.empty())
            e.instrumentOnly = false;
        if (e.plugins.empty() && !e.instrumentOnly)
            // Waves のシェルは、その版のプラグインが入っていないと空になる（仕様書 2.35）
            e.failure = juce::String::fromUTF8(emptyShell ? "このバージョンの Waves のプラグインが入っていません" : "エフェクトが見つかりませんでした");
        return e;
    }

public:
    // 別のスレッドから呼んでよい。progress は調べ終えるたびに呼ばれる（呼ばれるスレッドは決まらない）
    void rescan(const juce::File& thisExe, const juce::StringArray& files, int workers = 4, int timeoutMs = kDefaultTimeoutMs,
                std::function<void(const Entry&, int done, int total)> progress = {}, std::atomic<bool>* cancel = nullptr,
                std::function<void(const juce::String& path, int count)> onCount = {})
    {
        juce::StringArray todo;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // 無くなったファイルは一覧から消す
            for (auto it = entries_.begin(); it != entries_.end();) {
                if (!files.contains(it->first))
                    it = entries_.erase(it);
                else
                    ++it;
            }
            for (const auto& f : files) {
                const auto modified = sourceChangedAt(f);
                auto it = entries_.find(f);
                if (it == entries_.end() || it->second.modified != modified || needsAudioUnitRescan(it->second))
                    todo.add(f);
            }
        }

        std::atomic<int> next{0};
        std::atomic<int> done{0};
        const int total = todo.size();
        auto work = [&] {
            for (;;) {
                const int i = next.fetch_add(1);
                if (i >= total || (cancel != nullptr && cancel->load()))
                    return;
                const auto path = todo[i];
                auto entry = scanInChildProcess(thisExe, path, timeoutMs, childWatcher, [&onCount, path](int count) {
                    if (onCount)
                        onCount(path, count);
                }
#if !JUCE_WINDOWS
                , cancel
#endif
                );
                // やめた分は調べ終えていない。失敗として残さず、次の回に調べ直す
                if (cancel != nullptr && cancel->load())
                    return;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    entries_[todo[i]] = entry;
                }
                const int d = done.fetch_add(1) + 1;
                if (progress)
                    progress(entry, d, total);
            }
        };
        std::vector<std::thread> threads;
        for (int t = 0; t < std::max(1, workers); ++t)
            threads.emplace_back(work);
        for (auto& t : threads)
            t.join();
    }

    // 1 本だけ調べ直した結果を入れる（仕様書 2.31）
    void put(const Entry& entry)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_[entry.path] = entry;
    }

    // 同じファイルを次に調べ直すようにする
    void forget(const juce::String& path)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.erase(path);
    }

    bool isEmpty() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.empty();
    }

    void forgetAll()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

private:
    static juce::int64 sourceChangedAt(const juce::String& source)
    {
#if JUCE_INTERNAL_HAS_AU
        if (PluginHost::isAudioUnitIdentifier(source))
            return 0;
#endif
        return changedAt(juce::File(source));
    }

    static bool needsAudioUnitRescan(const Entry& entry)
    {
#if JUCE_INTERNAL_HAS_AU
        if (PluginHost::isAudioUnitIdentifier(entry.path) && !entry.plugins.empty())
            return juce::AudioUnitPluginFormat{}.pluginNeedsRescanning(entry.plugins.front());
#else
        juce::ignoreUnused(entry);
#endif
        return false;
    }

public:
    // フォルダ形式の VST3 は、中の DLL を入れ替えてもフォルダの日付が変わらない。中の新しい方を見る（0.31・C8）
    static juce::int64 changedAt(const juce::File& file)
    {
        auto time = file.getLastModificationTime().toMilliseconds();
#if JUCE_MAC
        if (file.isDirectory())
            for (const auto& inner : file.getChildFile("Contents").getChildFile("MacOS").findChildFiles(juce::File::findFiles, false))
#else
        if (file.isDirectory())
            for (const auto& inner : file.getChildFile("Contents").getChildFile("x86_64-win").findChildFiles(juce::File::findFiles, false, "*.vst3"))
#endif
                time = std::max(time, inner.getLastModificationTime().toMilliseconds());
        return time;
    }

    // 保存したときの場所に VST がないときに、一覧から同じ VST を探す（0.31・E2）。名前と番号が同じもの。
    // 書いてある場所が一覧にあれば、その場所を先に使う。バックアップの VST を一覧と照らすときに、同じ VST が一覧の 2 か所にあると
    // 書いてある場所と違う方へ替えてしまうため（最終チェック 1 回目の D2）
    bool findMoved(const juce::PluginDescription& wanted, juce::PluginDescription& found) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const juce::PluginDescription* other = nullptr;
        for (const auto& [path, e] : entries_) {
            if (!e.failure.isEmpty())
                continue;
            for (const auto& d : e.plugins) {
                if (d.pluginFormatName != wanted.pluginFormatName || (d.uniqueId != wanted.uniqueId && d.deprecatedUid != wanted.deprecatedUid))
                    continue;
                const bool same = d.fileOrIdentifier.equalsIgnoreCase(wanted.fileOrIdentifier);
                // 書いてある場所と同じなら名前は見ない。バージョンの更新で表示の名前だけが変わる VST がある（再検査の後戻り 2）。
                // 1 つのファイルに何本も入っている VST（Waves のシェル）は番号で分かれる
                if (!same && d.name != wanted.name)
                    continue;
                if ((!same && other != nullptr) || !PluginHost::sourceExists(d))
                    continue;
                if (same) {
                    found = d;
                    return true;
                }
                other = &d;
            }
        }
        if (other == nullptr)
            return false;
        found = *other;
        return true;
    }

    // エフェクトの一覧。名前の順
    std::vector<juce::PluginDescription> effects() const
    {
        std::vector<juce::PluginDescription> out;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& [path, e] : entries_)
                if (e.failure.isEmpty())
                    out.insert(out.end(), e.plugins.begin(), e.plugins.end());
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name.compareIgnoreCase(b.name) < 0; });
        return out;
    }

    std::vector<Entry> entries() const
    {
        std::vector<Entry> out;
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [path, e] : entries_)
            out.push_back(e);
        return out;
    }

    // 一覧から外したファイルと、その理由
    std::vector<Entry> failures() const
    {
        std::vector<Entry> out;
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [path, e] : entries_)
            if (e.failure.isNotEmpty())
                out.push_back(e);
        return out;
    }

    bool save(const juce::File& file) const
    {
        juce::XmlElement root("CATALOG");
        root.setAttribute("scanner", kScannerVersion);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& [path, e] : entries_) {
                auto* x = root.createNewChildElement("FILE");
                x->setAttribute("path", e.path);
                x->setAttribute("modified", juce::String(e.modified));
                x->setAttribute("failure", e.failure);
                x->setAttribute("instrumentOnly", e.instrumentOnly);
                for (const auto& d : e.plugins)
                    x->addChildElement(d.createXml().release());
            }
        }
        return writeTextAtomically(file, root.toString());
    }

    bool load(const juce::File& file)
    {
        auto xml = juce::XmlDocument::parse(file);
        if (xml == nullptr || !xml->hasTagName("CATALOG"))
            return false;
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        for (auto* x : xml->getChildWithTagNameIterator("FILE")) {
            Entry e;
            e.path = x->getStringAttribute("path");
            e.modified = x->getStringAttribute("modified").getLargeIntValue();
            e.failure = x->getStringAttribute("failure");
            // 2.140 より前の一覧に残っている理由も新しい言葉で出す
            if (e.failure == juce::String::fromUTF8(kOldWindowShownFailure))
                e.failure = juce::String::fromUTF8(kWindowShownFailure);
            e.instrumentOnly = x->getBoolAttribute("instrumentOnly", false);
            for (auto* p : x->getChildIterator()) {
                juce::PluginDescription d;
                if (d.loadFromXml(*p))
                    e.plugins.push_back(d);
            }
            entries_[e.path] = e;
        }
        // 前の版で外れた Waves のシェルは、次に調べるときにもう一度調べる（仕様書 2.35）
        if (xml->getIntAttribute("scanner", 1) < kScannerVersion) {
            for (auto it = entries_.begin(); it != entries_.end();) {
                if (it->second.failure.isNotEmpty() && juce::File(it->first).getFileName().containsIgnoreCase("WaveShell"))
                    it = entries_.erase(it);
                else
                    ++it;
            }
        }
        return true;
    }

private:
    mutable std::mutex mutex_;
    std::map<juce::String, Entry> entries_;
};

} // namespace unleashing
