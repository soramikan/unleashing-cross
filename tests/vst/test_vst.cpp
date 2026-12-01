// VST を読み込む部分の試験（仕様書 13 章）。機材は使わない。
//   test_vst                     試験用の VST で全部の項目を確かめる
//   test_vst --compat a.vst3 ... 本物の VST の互換を調べて JSON に書く
#include <JuceHeader.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/MixerController.h"
#include "../../src/app/PluginHost.h"
#include "../../src/app/ProcessWatch.h"
#include "../../src/app/VstChain.h"
#include "../../src/app/VstWindow.h"
#include "../../src/core/AudioWatchdog.h"

#include <shellapi.h>
#include <tlhelp32.h>

#include <map>
#include <mutex>
#include <set>

using namespace unleashing;

// --- メモリ確保の数え上げ。この exe の中だけを数える（VST の中は別の C ランタイム） ---
static std::atomic<long long> g_allocations{0};
static std::atomic<bool> g_countAllocations{false};

void* operator new(std::size_t size)
{
    if (g_countAllocations.load(std::memory_order_relaxed))
        g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRate = 48000.0;
constexpr int kBlock = 256;
// ブロックの切れ目が波の同じ位置に来ないように、割り切れない周波数にする
constexpr double kTone = 997.0;

int g_failed = 0;
int g_passed = 0;

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    if (ok)
        ++g_passed;
    else
        ++g_failed;
    std::printf("  %s %s %s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.c_str());
    std::fflush(stdout);
}

std::string num(double v, const char* f = "%.3f")
{
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

void setEnv(const char* name, const char* value) { SetEnvironmentVariableA(name, value); }

juce::File thisExe() { return juce::File::getSpecialLocation(juce::File::currentExecutableFile); }

juce::String pluginPath(const juce::String& name)
{
    // build/vst-tests/test_vst_artefacts/Release/test_vst.exe から見た場所。
    // AddressSanitizer の版は RelWithDebInfo に作るので、試験の VST も exe と同じ構成の名前のフォルダーから探す
    const auto config = thisExe().getParentDirectory().getFileName();
    return thisExe().getParentDirectory().getParentDirectory().getParentDirectory()
        .getChildFile(name + "_artefacts/" + config + "/VST3/" + name + ".vst3").getFullPathName();
}

struct Io {
    explicit Io(int n) : l(static_cast<size_t>(n), 0.0f), r(static_cast<size_t>(n), 0.0f)
    {
        p[0] = l.data();
        p[1] = r.data();
    }
    std::vector<float> l, r;
    float* p[2];
};

double nowSeconds() { return juce::Time::getMillisecondCounterHiRes() / 1000.0; }

juce::PluginDescription describe(const juce::String& name)
{
    auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath(name), 20000);
    if (e.plugins.empty()) {
        std::printf("  FAIL 調べられません %s : %s\n", name.toRawUTF8(), e.failure.toRawUTF8());
        return {};
    }
    return e.plugins.front();
}

std::shared_ptr<VstSlot> makeSlot(PluginHost& host, const juce::PluginDescription& d, const char* config, double rate = kRate, int block = kBlock)
{
    auto s = std::make_shared<VstSlot>();
    s->description = d;
    juce::String error;
    setEnv("UNL_TEST_CONFIG", config);
    auto inst = host.create(d, rate, block, error);
    setEnv("UNL_TEST_CONFIG", nullptr);
    s->attach(std::move(inst), rate, block, error);
    return s;
}

// 正弦波をスロットに通して、全部の出力を返す
std::vector<float> runSine(VstSlot& s, int blocks, float amp, int& phase, int block = kBlock, double rate = kRate)
{
    std::vector<float> out;
    Io io(block);
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < block; ++i) {
            const float v = amp * static_cast<float>(std::sin(2.0 * kPi * kTone * phase / rate));
            io.l[static_cast<size_t>(i)] = v;
            io.r[static_cast<size_t>(i)] = v;
            ++phase;
        }
        s.process(io.p, block);
        out.insert(out.end(), io.l.begin(), io.l.end());
    }
    return out;
}

double rmsOf(const std::vector<float>& v, size_t from = 0)
{
    double acc = 0.0;
    for (size_t i = from; i < v.size(); ++i)
        acc += static_cast<double>(v[i]) * v[i];
    return v.size() > from ? std::sqrt(acc / static_cast<double>(v.size() - from)) : 0.0;
}

// --- 1. 調べる ---------------------------------------------------------------
void testScan()
{
    std::printf("[調べる]\n");
    {
        auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestFx"), 20000);
        check(e.failure.isEmpty() && e.plugins.size() == 1 && e.plugins[0].name == "UnlTestFx", "1 本を調べられる", e.failure.toStdString());
        if (!e.plugins.empty())
            check(!e.plugins[0].isInstrument, "エフェクトとして見える");
    }
    {
        setEnv("UNL_TEST_CRASH_ON_SCAN", "UnlTestFx");
        auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestFx"), 20000);
        setEnv("UNL_TEST_CRASH_ON_SCAN", nullptr);
        check(e.failure.contains(juce::String::fromUTF8("落ちました")) && e.plugins.empty(), "調べている最中に落ちても本体は続く", e.failure.toStdString());
    }
    {
        setEnv("UNL_TEST_HANG_ON_SCAN", "UnlTestFx");
        const double t0 = nowSeconds();
        auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestFx"), 1500);
        setEnv("UNL_TEST_HANG_ON_SCAN", nullptr);
        const double took = nowSeconds() - t0;
        check(e.failure.contains(juce::String::fromUTF8("時間")) && took < 3.0, "固まる VST は時間切れで外す", e.failure.toStdString() + " " + num(took) + " s");
    }
    {
        // 中の VST の数を先に数えて知らせる（仕様書 2.31）。待つ時間はこの数で延ばす
        int counted = -1;
        auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestFx"), 20000, {}, [&](int count) { counted = count; });
        check(e.failure.isEmpty() && counted == 1, "中の VST の数が分かる", std::to_string(counted));
    }
    {
        // 1 本だけ調べ直しているときの「やめる」（仕様書 2.31）
        setEnv("UNL_TEST_HANG_ON_SCAN", "UnlTestFx");
        std::atomic<bool> cancel{false};
        std::thread stopper([&] {
            Sleep(300);
            cancel.store(true);
        });
        const double t0 = nowSeconds();
        auto e = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestFx"), PluginCatalog::kSingleTimeoutMs, {}, {}, &cancel);
        stopper.join();
        setEnv("UNL_TEST_HANG_ON_SCAN", nullptr);
        const double took = nowSeconds() - t0;
        check(e.failure == juce::String::fromUTF8("やめました") && took < 2.0, "やめると子のプロセスを止める", e.failure.toStdString() + " " + num(took) + " s");
    }
    {
        // 作らずに工場の一覧だけで登録する（仕様書 2.35）。JUCE が作って調べたときと同じ番号と名前になる
        for (const char* name : {"UnlTestFx", "UnlTestMono", "UnlTestByp"}) {
            const auto slow = PluginCatalog::scanInChildProcess(thisExe(), pluginPath(name), 20000);
            setEnv("UNL_TEST_LIST_ONLY", "1");
            const auto fast = PluginCatalog::scanInChildProcess(thisExe(), pluginPath(name), 20000);
            setEnv("UNL_TEST_LIST_ONLY", nullptr);
            bool same = slow.plugins.size() == 1 && fast.plugins.size() == 1 && fast.listOnly && !slow.listOnly && fast.count == 1;
            std::string detail = std::to_string(slow.plugins.size()) + " / " + std::to_string(fast.plugins.size());
            if (same) {
                const auto& a = slow.plugins[0];
                const auto& b = fast.plugins[0];
                same = a.uniqueId == b.uniqueId && a.deprecatedUid == b.deprecatedUid && a.name == b.name && a.descriptiveName == b.descriptiveName
                    && a.manufacturerName == b.manufacturerName && a.category == b.category && a.version == b.version && a.isInstrument == b.isInstrument
                    && a.fileOrIdentifier == b.fileOrIdentifier && a.pluginFormatName == b.pluginFormatName && a.lastFileModTime == b.lastFileModTime;
                detail.clear();
                const auto differs = [&detail](bool ok, const char* field, const juce::String& x, const juce::String& y) {
                    if (!ok)
                        detail += std::string(field) + " " + x.toStdString() + " / " + y.toStdString() + " ";
                };
                differs(a.uniqueId == b.uniqueId, "uniqueId", juce::String::toHexString(a.uniqueId), juce::String::toHexString(b.uniqueId));
                differs(a.deprecatedUid == b.deprecatedUid, "deprecatedUid", juce::String::toHexString(a.deprecatedUid), juce::String::toHexString(b.deprecatedUid));
                differs(a.name == b.name && a.descriptiveName == b.descriptiveName, "name", a.descriptiveName, b.descriptiveName);
                differs(a.manufacturerName == b.manufacturerName, "manufacturer", a.manufacturerName, b.manufacturerName);
                differs(a.category == b.category, "category", a.category, b.category);
                differs(a.version == b.version, "version", a.version, b.version);
                differs(a.fileOrIdentifier == b.fileOrIdentifier, "file", a.fileOrIdentifier, b.fileOrIdentifier);
                differs(a.lastFileModTime == b.lastFileModTime, "fileTime", a.lastFileModTime.toString(true, true, true, true), b.lastFileModTime.toString(true, true, true, true));
                differs(a.isInstrument == b.isInstrument && a.pluginFormatName == b.pluginFormatName, "kind", a.pluginFormatName, b.pluginFormatName);
            }
            check(same, std::string("一覧だけで作った説明が JUCE と同じ：") + name, detail);
        }
        // 作らないので、作るところで落ちる VST も一覧に入る。その説明から本当に作れる
        setEnv("UNL_TEST_LIST_ONLY", "1");
        setEnv("UNL_TEST_CRASH_ON_LOAD", "UnlTestMono");
        const auto fast = PluginCatalog::scanInChildProcess(thisExe(), pluginPath("UnlTestMono"), 20000);
        setEnv("UNL_TEST_CRASH_ON_LOAD", nullptr);
        setEnv("UNL_TEST_LIST_ONLY", nullptr);
        check(fast.failure.isEmpty() && fast.plugins.size() == 1 && fast.listOnly, "作らずに登録するので、作るところで落ちる VST も一覧に入る", fast.failure.toStdString());
        if (!fast.plugins.empty()) {
            PluginHost host;
            auto s = makeSlot(host, fast.plugins[0], "gain=1");
            check(s->status == VstSlot::Status::Loaded && s->isMonoOnly(), "一覧だけの説明から作れて、モノの VST をモノと判定する", s->failReason.toStdString());
        }
    }
    {
        // 前の版の一覧で外れた Waves のシェルは、もう一度調べる（仕様書 2.35）
        const auto file = juce::File::createTempFile(".xml");
        file.replaceWithText("<CATALOG><FILE path=\"C:/VST3/WaveShell1-VST3 17.1_x64.vst3\" modified=\"1\" failure=\"x\" instrumentOnly=\"0\"/>"
                             "<FILE path=\"C:/VST3/Other.vst3\" modified=\"1\" failure=\"x\" instrumentOnly=\"0\"/></CATALOG>");
        PluginCatalog old;
        old.load(file);
        const auto f1 = old.failures();
        check(f1.size() == 1 && f1[0].path.endsWith("Other.vst3"), "前のバージョンで外れた Waves のシェルだけを調べ直す", std::to_string(f1.size()));
        old.save(file);
        const bool marked = file.loadFileAsString().contains("scanner=\"2\"");
        file.replaceWithText("<CATALOG scanner=\"2\"><FILE path=\"C:/VST3/WaveShell1-VST3 17.1_x64.vst3\" modified=\"1\" failure=\"x\" instrumentOnly=\"0\"/></CATALOG>");
        PluginCatalog again;
        again.load(file);
        check(marked && again.failures().size() == 1, "今のバージョンで外れた Waves のシェルは、そのまま残す");
        // 2.140 より前の一覧の「窓が出たので閉じました」は「ウィンドウ」の言葉で出す
        file.replaceWithText(juce::String::fromUTF8("<CATALOG scanner=\"2\"><FILE path=\"C:/VST3/Licensed.vst3\" modified=\"1\" failure=\"窓が出たので閉じました\" instrumentOnly=\"0\"/></CATALOG>"));
        PluginCatalog older;
        older.load(file);
        const auto f2 = older.failures();
        check(f2.size() == 1 && f2[0].failure == juce::String::fromUTF8("ウィンドウが出たので閉じました"), "前の一覧の「窓」の理由は「ウィンドウ」の言葉で出す（仕様書 2.140）",
              f2.empty() ? std::string() : f2[0].failure.toStdString());
        file.deleteFile();
    }
    {
        const auto cacheFile = juce::File::createTempFile(".xml");
        juce::StringArray files;
        files.add(pluginPath("UnlTestFx"));
        files.add(pluginPath("UnlTestByp"));
        files.add(pluginPath("UnlTestMono"));
        PluginCatalog catalog;
        setEnv("UNL_TEST_CRASH_ON_SCAN", "UnlTestByp");
        std::atomic<int> scanned{0};
        catalog.rescan(thisExe(), files, 2, 20000, [&](const PluginCatalog::Entry&, int, int) { ++scanned; });
        setEnv("UNL_TEST_CRASH_ON_SCAN", nullptr);
        check(scanned.load() == 3, "3 本を 2 つ並行で調べる");
        check(catalog.effects().size() == 2, "落ちた 1 本は一覧に出ない", std::to_string(catalog.effects().size()));
        const auto failures = catalog.failures();
        check(failures.size() == 1 && failures[0].path == pluginPath("UnlTestByp"), "外した理由が残る", failures.empty() ? "" : failures[0].failure.toStdString());

        check(catalog.save(cacheFile), "一覧を保存できる");
        PluginCatalog restored;
        check(restored.load(cacheFile) && restored.effects().size() == 2 && restored.failures().size() == 1, "一覧を読み戻せる");

        scanned = 0;
        restored.rescan(thisExe(), files, 2, 20000, [&](const PluginCatalog::Entry&, int, int) { ++scanned; });
        check(scanned.load() == 0, "変わっていないファイルは調べ直さない");
        restored.forget(pluginPath("UnlTestByp"));
        restored.rescan(thisExe(), files, 2, 20000, [&](const PluginCatalog::Entry&, int, int) { ++scanned; });
        check(scanned.load() == 1 && restored.effects().size() == 3 && restored.failures().empty(), "指定すれば調べ直して一覧に戻せる");

        juce::StringArray two;
        two.add(pluginPath("UnlTestFx"));
        two.add(pluginPath("UnlTestMono"));
        restored.rescan(thisExe(), two, 2);
        check(restored.effects().size() == 2, "無くなったファイルは一覧から消える");
        cacheFile.deleteFile();
    }
}

// --- 旧形式（仕様書 9.2）。本物のプラグインがある PC でだけ、読み込みまで確かめる --------
void testLegacy(PluginHost& host)
{
    std::printf("[旧形式]\n");
    check(host.vst2Format() != nullptr, "旧形式の読み込みが入っている");
    check(PluginHost::isVst2Path("a.DLL") && !PluginHost::isVst2Path("a.vst3"), "拡張子で形式を分ける");
    check(!PluginHost::isVst2File("C:\\Windows\\System32\\kernel32.dll"), "VST と関係のない DLL は調べない");
    check(!PluginHost::isVst2File("C:\\no-such-plugin.dll"), "ない DLL は調べない");
    const juce::File real("C:\\Program Files\\VSTPlugins\\OTT_x64.dll");
    if (!real.existsAsFile()) {
        std::printf("  skip 本物の旧形式がない\n");
        return;
    }
    check(PluginHost::isVst2File(real.getFullPathName()), "本物の旧形式を見分ける");
    check(host.findPluginFiles(real.getParentDirectory()).contains(real.getFullPathName()), "フォルダから見つかる");
    {
        // 調べ（isVst2File）の最中に同じ DLL を VST として読んでも、初期化されていない DLL を受け取らない（最終チェック 1 回目の C3）。
        // DLL の関数は呼ばずに、読み込んだ DLL の輸入の表が解決されているかだけを見る
        const auto path = real.getFullPathName();
        const auto importsResolved = [](HMODULE m) {
            auto* base = reinterpret_cast<const unsigned char*>(m);
            auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
            const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (dir.VirtualAddress == 0)
                return true;
            auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
            if (d->FirstThunk == 0 || d->OriginalFirstThunk == 0)
                return true;
            const auto iat = *reinterpret_cast<const ULONGLONG*>(base + d->FirstThunk);
            const auto orig = *reinterpret_cast<const ULONGLONG*>(base + d->OriginalFirstThunk);
            return iat != orig;
        };
        std::atomic<bool> stop{false};
        std::thread prober([&] {
            while (!stop.load())
                PluginHost::isVst2File(path);
        });
        int bad = 0, loads = 0;
        const auto until = juce::Time::getMillisecondCounterHiRes() + 3000.0;
        while (juce::Time::getMillisecondCounterHiRes() < until && bad == 0) {
            if (HMODULE m = LoadLibraryW(path.toWideCharPointer())) {
                ++loads;
                if (!importsResolved(m))
                    ++bad;
                FreeLibrary(m);
            }
        }
        stop.store(true);
        prober.join();
        check(bad == 0, "調べの最中に読んでも、初期化された DLL を受け取る", std::to_string(bad) + " / " + std::to_string(loads));
    }
    juce::OwnedArray<juce::PluginDescription> found;
    host.vst2Format()->findAllTypesForFile(found, real.getFullPathName());
    check(found.size() == 1 && found[0]->pluginFormatName == "VST", "調べられる");
    if (found.isEmpty())
        return;
    auto s = makeSlot(host, *found[0], "");
    check(s->status == VstSlot::Status::Loaded, "左右を別々に報告する旧形式を読める", s->failReason.toStdString());
    if (s->status != VstSlot::Status::Loaded)
        return;
    check(!s->isMonoOnly() && s->totalChannels() == 2, "モノと間違えずステレオで読む", std::to_string(s->totalChannels()));
    int phase = 0;
    const auto out = runSine(*s, 80, 0.25f, phase);
    const double level = rmsOf(out, 2048);
    check(std::isfinite(level) && level > 0.01, "音が通る", num(level));
}

// --- 2. 1 本の動き -------------------------------------------------------------
void testSlot(PluginHost& host)
{
    std::printf("[1 本の動き]\n");
    const auto fx = describe("UnlTestFx");
    const auto byp = describe("UnlTestByp");
    const auto mono = describe("UnlTestMono");
    const auto side = describe("UnlTestSide");

    {
        auto s = makeSlot(host, fx, "gain=0.5");
        check(s->status == VstSlot::Status::Loaded && !s->isMonoOnly() && s->totalChannels() == 2, "ステレオで読み込む");
        int phase = 0;
        const auto out = runSine(*s, 40, 0.5f, phase);
        const double expected = 0.25 / std::sqrt(2.0);
        check(std::abs(rmsOf(out, 2048) - expected) < 1e-3, "VST の処理が音に効く", num(rmsOf(out, 2048)) + " 期待 " + num(expected));
    }
    {
        auto s = makeSlot(host, fx, "latency=480");
        check(s->latencySamples() == 480, "VST の遅延を読める", std::to_string(s->latencySamples()));
        Io io(kBlock);
        int found = -1;
        for (int b = 0; b < 8 && found < 0; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.0f);
            std::fill(io.r.begin(), io.r.end(), 0.0f);
            if (b == 0) {
                io.l[10] = 1.0f;
                io.r[10] = 1.0f;
            }
            s->process(io.p, kBlock);
            for (int i = 0; i < kBlock; ++i)
                if (io.l[static_cast<size_t>(i)] > 0.5f)
                    found = b * kBlock + i;
        }
        check(found == 490, "遅延のとおりに音が出る", std::to_string(found));
    }
    {
        auto s = makeSlot(host, mono, "gain=1");
        check(s->status == VstSlot::Status::Loaded && s->isMonoOnly(), "モノのみの VST をモノと判定する");
        Io io(kBlock);
        for (int b = 0; b < 4; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.6f);
            std::fill(io.r.begin(), io.r.end(), 0.2f);
            s->process(io.p, kBlock);
        }
        check(std::abs(io.l[100] - 0.4f) < 1e-5f && std::abs(io.r[100] - 0.4f) < 1e-5f, "モノは (L+R)/2 を両方へ出す", num(io.l[100]) + " " + num(io.r[100]));
    }
    {
        auto s = makeSlot(host, side, "gain=0.5");
        check(s->status == VstSlot::Status::Loaded && !s->isMonoOnly(), "サイドチェイン付きの VST も読み込む", std::to_string(s->totalChannels()) + " ch");
        int phase = 0;
        const auto out = runSine(*s, 40, 0.5f, phase);
        check(std::abs(rmsOf(out, 2048) - 0.25 / std::sqrt(2.0)) < 1e-3, "サイドチェイン付きでも本線に効く");
    }
    {
        // 出力が 10 組ある VST は切らずに全部つなぐ。SYNCROOM の VST3 1.1.2 は切った出力にも書いて落ちた（仕様書 2.75）
        auto s = makeSlot(host, describe("UnlTestMulti"), "gain=0.5");
        bool allEnabled = s->instance() != nullptr;
        if (allEnabled)
            for (int b = 0; b < s->instance()->getBusCount(false); ++b)
                allEnabled = allEnabled && s->instance()->getBus(false, b)->isEnabled() && s->instance()->getChannelCountOfBus(false, b) == 2;
        check(s->status == VstSlot::Status::Loaded && s->totalChannels() == 20 && allEnabled, "出力が 10 組ある VST は全部つないで読む", std::to_string(s->totalChannels()) + " ch");
        int phase = 0;
        const auto out = runSine(*s, 40, 0.5f, phase);
        check(std::abs(rmsOf(out, 2048) - 0.25 / std::sqrt(2.0)) < 1e-3, "2 組目から先の音は混ぜずに 1 組目だけを使う", num(rmsOf(out, 2048)));
    }

    // ON/OFF はいつも本体でつなぐ（仕様書 9.1）。自前の bypass の有無で動きを変えない
    for (const auto* desc : {&fx, &byp}) {
        const std::string which = desc == &byp ? "（bypass を持つ VST）" : "";
        auto s = makeSlot(host, *desc, "gain=0.5;latency=480");
        int phase = 0;
        runSine(*s, 40, 0.5f, phase);
        s->on.store(false);
        runSine(*s, 10, 0.5f, phase);   // つなぎが終わるまで
        const int first = phase;
        const auto out = runSine(*s, 20, 0.5f, phase);
        double worst = 0.0;
        for (size_t i = 0; i < out.size(); ++i) {
            const double ref = 0.5 * std::sin(2.0 * kPi * kTone * (first + static_cast<int>(i) - 480) / kRate);
            worst = std::max(worst, std::abs(out[i] - ref));
        }
        check(worst < 1e-5, "OFF は遅れた元の音と一致する" + which, num(worst, "%.2e"));
        check(s->latencySamples() == 480, "OFF でも遅延は残る" + which);
        s->on.store(true);
        runSine(*s, 10, 0.5f, phase);
        const auto back = runSine(*s, 20, 0.5f, phase);
        check(std::abs(rmsOf(back, 2048) - 0.25 / std::sqrt(2.0)) < 1e-3, "ON に戻すと VST の音に戻る" + which, num(rmsOf(back, 2048)));
    }
    {
        // ミキサーの OFF は VST の中身を変えない。VST の画面で押した bypass はそのまま効く
        auto s = makeSlot(host, byp, "gain=0.5");
        auto* bypass = s->instance()->getBypassParameter();
        int phase = 0;
        runSine(*s, 40, 0.5f, phase);
        const auto before = s->currentState();
        s->on.store(false);
        runSine(*s, 40, 0.5f, phase);
        check(bypass != nullptr && bypass->getValue() == 0.0f, "OFF にしても VST の bypass には触らない");
        check(s->currentState() == before, "OFF にしても VST の中身は変わらない");
        s->on.store(true);
        runSine(*s, 20, 0.5f, phase);
        check(bypass != nullptr && bypass->getValue() == 0.0f, "ON に戻しても VST の bypass には触らない");
        if (bypass != nullptr)
            bypass->setValueNotifyingHost(1.0f);
        runSine(*s, 20, 0.5f, phase);
        const auto own = runSine(*s, 40, 0.5f, phase);
        check(std::abs(rmsOf(own, 4096) - 0.5 / std::sqrt(2.0)) < 1e-3, "VST の画面で押した bypass はそのまま効く", num(rmsOf(own, 4096)));
    }
    for (const auto* desc : {&fx, &byp}) {
        const std::string which = desc == &byp ? "（bypass を持つ VST）" : "";
        auto s = makeSlot(host, *desc, "gain=0.5");
        int phase = 0;
        runSine(*s, 40, 0.5f, phase);
        double worst = 0.0;
        for (int t = 0; t < 6; ++t) {
            s->on.store(t % 2 != 0);
            const auto out = runSine(*s, 12, 0.5f, phase);
            for (size_t i = 1; i < out.size(); ++i)
                worst = std::max(worst, static_cast<double>(std::abs(out[i] - out[i - 1])));
        }
        const double slope = 0.5 * 2.0 * kPi * kTone / kRate;
        check(worst < slope * 1.05, "ON/OFF でクリックが出ない" + which, "最大の段差 " + num(worst, "%.4f") + " 上限 " + num(slope * 1.05, "%.4f"));
    }

    // 壊れた VST（仕様書 5.4）
    {
        auto s = makeSlot(host, fx, "nanAfter=10;latency=480");
        Io io(kBlock);
        int isolatedAt = -1;
        bool allFinite = true;
        for (int b = 0; b < 40; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            s->process(io.p, kBlock);
            allFinite = allFinite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
            if (isolatedAt < 0 && s->isolated.load())
                isolatedAt = b + 1;
        }
        check(allFinite, "NaN を外へ出さない");
        check(isolatedAt == 30 && s->badBlocks.load() == 20, "20 ブロック続いたら止める", "止めたのは " + std::to_string(isolatedAt) + " ブロック目、壊れた数 " + std::to_string(s->badBlocks.load()));
        check(s->latencySamples() == 480, "止めても遅延は残す");
        check(std::abs(io.l[200] - 0.25f) < 1e-6f, "止めた後は素通し", num(io.l[200]));
        check(!s->isProcessing(), "止めた VST は動いていない扱い");

        s->resume();
        bool finiteAfter = true;
        for (int b = 0; b < 60; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            s->process(io.p, kBlock);
            finiteAfter = finiteAfter && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
        }
        check(finiteAfter && !s->isolated.load() && s->isProcessing(), "再開すると VST を初期化して戻る");
    }
    {
        auto s = makeSlot(host, fx, "nanAfter=10;nanFor=5");
        Io io(kBlock);
        for (int b = 0; b < 40; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            s->process(io.p, kBlock);
        }
        check(!s->isolated.load() && s->badBlocks.load() == 5, "短く壊れただけなら止めない", std::to_string(s->badBlocks.load()));
    }
    {
        // OFF の間も VST を呼んでいるので、壊れたら同じように止める
        auto s = makeSlot(host, fx, "nanAfter=10;latency=480");
        s->on.store(false);
        Io io(kBlock);
        bool allFinite = true;
        for (int b = 0; b < 40; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            s->process(io.p, kBlock);
            allFinite = allFinite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
        }
        check(allFinite && s->isolated.load() && s->badBlocks.load() == 20, "OFF の間に壊れても止める", std::to_string(s->badBlocks.load()));
        check(std::abs(io.l[200] - 0.25f) < 1e-6f, "OFF の間に壊れても元の音は途切れない", num(io.l[200]));
    }

    // SYNCROOM のレートの制限（仕様書 9.3）
    {
        auto s = std::make_shared<VstSlot>();
        s->description = fx;
        s->description.name = "Syncroom vst bridge";
        juce::String error;
        setEnv("UNL_TEST_CONFIG", "gain=0.5");
        auto inst = host.create(fx, kRate, kBlock, error);
        setEnv("UNL_TEST_CONFIG", nullptr);
        s->attach(std::move(inst), kRate, kBlock, error);
        check(!s->rateBlocked.load(), "48 kHz では動く");
        s->reconfigure(96000.0, kBlock);
        check(s->rateBlocked.load() && s->failReason.contains(juce::String::fromUTF8("レート")), "96 kHz では止めて理由を出す", s->failReason.toStdString());
        int phase = 0;
        const auto out = runSine(*s, 20, 0.5f, phase, kBlock, 96000.0);
        check(rmsOf(out, 2048) > 0.3, "止めている間も音は通す（無音にしない）", num(rmsOf(out, 2048)));
        s->reconfigure(44100.0, kBlock);
        check(!s->rateBlocked.load() && s->failReason.isEmpty(), "44.1 kHz に戻せば動く");
    }

    // レートとバッファの変更
    {
        auto s = makeSlot(host, fx, "gain=0.5;latency=64");
        bool ok = true;
        for (const double rate : {44100.0, 48000.0, 96000.0})
            for (const int block : {64, 256, 2048}) {
                s->reconfigure(rate, block);
                int phase = 0;
                const auto out = runSine(*s, 20, 0.5f, phase, block, rate);
                ok = ok && s->latencySamples() == 64 && std::abs(rmsOf(out, static_cast<size_t>(block) * 4) - 0.25 / std::sqrt(2.0)) < 2e-3;
            }
        check(ok, "44.1 / 48 / 96 kHz と 64 / 256 / 2048 で動く");
    }

    // 音のスレッドの決まり（仕様書 12 章）
    {
        auto on = makeSlot(host, byp, "gain=0.5;latency=480");
        auto off = makeSlot(host, byp, "gain=0.5;latency=480");
        off->on.store(false);
        auto offNoOwnBypass = makeSlot(host, fx, "gain=0.5");
        offNoOwnBypass->on.store(false);
        auto mo = makeSlot(host, mono, "gain=0.5");
        auto bad = makeSlot(host, fx, "nanAfter=5");
        auto empty = std::make_shared<VstSlot>();
        std::vector<std::shared_ptr<VstSlot>> slots{on, off, offNoOwnBypass, mo, bad, empty};
        VstChain chain(slots);
        Io io(kBlock);
        for (int b = 0; b < 100; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            chain.process(io.p, kBlock);
        }
        g_allocations = 0;
        g_countAllocations = true;
        for (int b = 0; b < 2000; ++b) {
            std::fill(io.l.begin(), io.l.end(), 0.25f);
            std::fill(io.r.begin(), io.r.end(), 0.25f);
            chain.process(io.p, kBlock);
            (void) chain.latencySamples();
            (void) chain.hasActiveProcessing();
        }
        g_countAllocations = false;
        check(g_allocations.load() == 0, "並びの処理でメモリを確保しない（JUCE のホスト部分を含む）", std::to_string(g_allocations.load()) + " 回");
    }
}

// --- 3. 音の処理と組み合わせる -------------------------------------------------
struct EngineRig {
    explicit EngineRig(const juce::File& folder, double rate = kRate, int block = kBlock)
        : l(block), r(block), silence(block), rate_(rate), block_(block), controller(engine, host, folder)
    {
        engine.params.startupFade.store(false);
        engine.params.eqOn.store(false);
        MixerEngine::Config cfg;
        cfg.sampleRate = rate;
        cfg.maxBlock = block;
        engine.prepare(cfg);
        controller.setFormat(rate, block);
    }

    // VST の遅延だけを数で比べる試験で呼ぶ。声の内蔵リミッターは最初から ON（仕様書 2.97）で、ON だと声に 0.5 ms 足すため
    void voiceLimiterOff()
    {
        for (int s = 0; s < kVoiceStrips; ++s)
            engine.params.stripFx[static_cast<size_t>(stripFxOfVoice(s))].limiterOn.store(false);
    }

    // 音を動かす前に呼ぶ。遅延線も今の並びで作り直す
    void start()
    {
        controller.applyBeforeStart();
        MixerEngine::Config cfg;
        cfg.sampleRate = rate_;
        cfg.maxBlock = block_;
        engine.prepare(cfg);
        controller.setAudioRunning(true);
    }

    void block(const float* micL, const float* micR)
    {
        engine.processWithOke(micL, micR, l.l.data(), l.r.data(), block_, time);
        time += block_ / rate_;
    }

    void runBlocks(int count)
    {
        for (int b = 0; b < count; ++b) {
            std::fill_n(engine.okeInputBuffer()[0], block_, 0.0f);
            std::fill_n(engine.okeInputBuffer()[1], block_, 0.0f);
            block(silence.l.data(), silence.r.data());
            controller.pump(time);
        }
    }

    // 入れ替えが終わるまで音を進める
    bool settle(int maxBlocks = 4000)
    {
        for (int b = 0; b < maxBlocks; ++b) {
            if (!controller.isBusy())
                return true;
            runBlocks(1);
        }
        return false;
    }

    MixerEngine engine;
    PluginHost host;
    Io l, r, silence;
    double rate_;
    int block_;
    double time = 1.0;
    MixerController controller;
};

juce::File makeFolder(const char* name)
{
    auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test").getChildFile(name);
    f.deleteRecursively();
    f.createDirectory();
    return f;
}

juce::MemoryBlock stateWith(PluginHost& host, const juce::PluginDescription& d, const char* config)
{
    auto s = makeSlot(host, d, config);
    return s->currentState();
}

void addWithConfig(EngineRig& rig, Column col, const juce::PluginDescription& d, const char* config)
{
    juce::String error;
    setEnv("UNL_TEST_CONFIG", config);
    rig.controller.addPlugin(col, d, error);
    setEnv("UNL_TEST_CONFIG", nullptr);
}

// 声とPC の音へ同時にインパルスを入れて、マスターに出る位置を調べる
void findImpulses(EngineRig& rig, int& voiceAt, int& okeAt)
{
    voiceAt = okeAt = -1;
    Io mic(kBlock);
    const int total = 40;
    for (int pass = 0; pass < 2; ++pass) {
        int found = -1;
        for (int b = 0; b < total; ++b) {
            std::fill(mic.l.begin(), mic.l.end(), 0.0f);
            std::fill(mic.r.begin(), mic.r.end(), 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            if (b == 2) {
                if (pass == 0) {
                    mic.l[7] = 1.0f;
                    mic.r[7] = 1.0f;
                } else {
                    rig.engine.okeInputBuffer()[0][7] = 1.0f;
                    rig.engine.okeInputBuffer()[1][7] = 1.0f;
                }
            }
            rig.block(mic.l.data(), mic.r.data());
            const float* m = rig.engine.tap(MasterOut)[0];
            for (int i = 0; i < kBlock; ++i)
                if (found < 0 && m[i] > 0.5f)
                    found = (b - 2) * kBlock + i - 7;
        }
        (pass == 0 ? voiceAt : okeAt) = found;
    }
}

// C++ の例外を投げる VST で本体が落ちない（仕様書 2.24。Clarity Vx V17 で 0.27 が abort した報告）
// VST を別のフォルダへ動かしたとき（0.31・E2）
void testMovedPlugin()
{
    std::printf("[動かした VST]\n");
    const auto folder = makeFolder("moved");
    const auto real = describe("UnlTestFx");
    auto old = real;
    old.fileOrIdentifier = folder.getChildFile("no-such-folder").getChildFile("UnlTestFx.vst3").getFullPathName();
    {
        // 一覧から探す
        PluginCatalog catalog;
        const auto cache = folder.getChildFile("catalog.xml");
        juce::XmlElement root("CATALOG");
        root.setAttribute("scanner", 99);
        auto* entry = root.createNewChildElement("FILE");
        entry->setAttribute("path", real.fileOrIdentifier);
        entry->setAttribute("modified", "1");
        entry->setAttribute("failure", "");
        entry->addChildElement(real.createXml().release());
        cache.replaceWithText(root.toString());
        check(catalog.load(cache), "試験の前提：一覧を読める");
        juce::PluginDescription found;
        check(catalog.findMoved(old, found) && found.fileOrIdentifier == real.fileOrIdentifier, "同じ名前と番号の VST を一覧から探す", found.fileOrIdentifier.toStdString());
        auto other = old;
        other.name = "Another";
        check(!catalog.findMoved(other, found), "名前が違えば別の VST");
    }
    {
        EngineRig rig(folder);
        rig.controller.findMovedPlugin = [&](const juce::PluginDescription& wanted, juce::PluginDescription& found) {
            found = real;
            return wanted.name == real.name;
        };
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, old, error);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier, "保存した場所になくても一覧の場所から読む", error.toStdString());
    }
    {
        EngineRig rig(folder);
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, old, error);
        check(slot == nullptr || slot->status != VstSlot::Status::Loaded, "探す係がなければ今までどおり読めない");
    }
}

// 人からもらったバックアップの VST は、この PC で調べた一覧にあるものだけを読む（最終チェック 1 回目の D2）。
// 書いてある場所をそのまま読むと、相手が書いた DLL がこの PC で動いた。一覧にない場所は名前と番号で一覧から探し直し、
// それでもなければ「読み込めませんでした」の行にする。\\ で始まる場所と相対の場所も読まない。自分で保存したセーブデータは今のまま
void testBackupUnknownPlugin()
{
    std::printf("[一覧にない VST のバックアップ]\n");
    const auto folder = makeFolder("backup-unknown");
    const auto real = describe("UnlTestFx");
    // 一覧の外の場所へ写す（もらったファイルに書かれた相手の場所の代わり）
    const juce::File from(real.fileOrIdentifier);
    const auto copyTo = [&](const char* sub) {
        const auto to = folder.getChildFile(sub).getChildFile(from.getFileName());
        to.getParentDirectory().createDirectory();
        return (from.isDirectory() ? from.copyDirectoryTo(to) : from.copyFileTo(to)) ? to : juce::File();
    };
    const auto outside = copyTo("outside");
    check(outside.exists(), "試験の前提：一覧の外へ写す");
    auto stranger = real;
    stranger.fileOrIdentifier = outside.getFullPathName();
    // 本物と同じ一覧の係で探す。一覧には元の場所だけがある
    PluginCatalog catalog;
    const auto writeCatalog = [&](const std::vector<juce::PluginDescription>& listed) {
        juce::XmlElement root("CATALOG");
        root.setAttribute("scanner", 99);
        for (const auto& d : listed) {
            auto* entry = root.createNewChildElement("FILE");
            entry->setAttribute("path", d.fileOrIdentifier);
            entry->setAttribute("modified", "1");
            entry->setAttribute("failure", "");
            entry->addChildElement(d.createXml().release());
        }
        const auto cache = folder.getChildFile("catalog-in.xml");
        cache.replaceWithText(root.toString());
        return catalog.load(cache);
    };
    check(writeCatalog({real}), "試験の前提：一覧を読める");
    const auto useCatalog = [&](MixerController& c) {
        c.findMovedPlugin = [&](const juce::PluginDescription& wanted, juce::PluginDescription& found) { return catalog.findMoved(wanted, found); };
    };
    const auto backup = folder.getChildFile("gift.unleashing");
    {
        EngineRig rig(folder);
        juce::String error;
        rig.controller.addPlugin(Column::Voice, stranger, error);
        check(rig.controller.saveAs("own"), "試験の前提：自分のセーブデータに一覧の外の場所を書く");
        check(rig.controller.writeBackup(backup, "1.00"), "試験の前提：相手の場所を書いたバックアップを作る");
    }
    // バックアップの最初の VST の名前と場所を書き替えた写しを作る（もらったファイルの代わり）
    const auto variant = [&](const char* fileName, const juce::String& name, const juce::String& path) {
        auto xml = juce::XmlDocument::parse(backup);
        juce::XmlElement* plugin = nullptr;
        if (xml != nullptr)
            if (auto* col = xml->getChildByName("COLUMN"))
                if (auto* slot = col->getChildByName("SLOT"))
                    plugin = slot->getFirstChildElement();
        const auto out = folder.getChildFile(fileName);
        if (plugin == nullptr)
            return juce::File();
        plugin->setAttribute("name", name);
        plugin->setAttribute("file", path);
        out.replaceWithText(xml->toString());
        return out;
    };
    // 入れたセーブデータに書いた最初の VST の場所
    const auto savedPath = [&](MixerController& c, const juce::String& save) {
        auto xml = juce::XmlDocument::parse(c.saveFile(save));
        if (xml != nullptr)
            for (auto* col : xml->getChildWithTagNameIterator("COLUMN"))
                for (auto* slot : col->getChildWithTagNameIterator("SLOT"))
                    if (auto* plugin = slot->getFirstChildElement())
                        return plugin->getStringAttribute("file");
        return juce::String("（なし）");
    };
    const auto first = [](MixerController& c) { return c.slots(Column::Voice).empty() ? nullptr : c.slots(Column::Voice).front(); };
    {
        EngineRig rig(folder);
        useCatalog(rig.controller);
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(backup, "gift", &report) && rig.controller.switchSave("gift"), "試験の前提：バックアップを入れて切り替える");
        check(report.refusedPlugins.isEmpty(), "一覧で見つかった VST は知らせに並べない", report.refusedPlugins.joinIntoString(",").toStdString());
        const auto slot = first(rig.controller);
        const bool loadedOutside = slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == stranger.fileOrIdentifier;
        check(!loadedOutside, "一覧にない場所の VST は読み込まない");
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier,
              "名前と番号で一覧から探し直して、一覧の場所から読む", slot != nullptr ? slot->description.fileOrIdentifier.toStdString() : std::string("行がない"));
    }
    {
        // 一覧の外の場所で、名前も一覧にない（番号だけ同じ）。前は書いてある場所の DLL を開いてから断っていた（開いた時点で中のコードが動く）
        const auto nobody = variant("nobody.unleashing", "Nobody", stranger.fileOrIdentifier);
        EngineRig rig(folder);
        useCatalog(rig.controller);
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(nobody, "nobody", &report) && rig.controller.switchSave("nobody"), "試験の前提：名前の違う VST のバックアップを入れて切り替える");
        check(report.refusedPlugins == juce::StringArray{"Nobody"}, "読み込まない VST の名前を知らせに並べる", report.refusedPlugins.joinIntoString(",").toStdString());
        const auto slot = first(rig.controller);
        check(slot != nullptr && slot->status == VstSlot::Status::LoadFailed && slot->description.name == "Nobody",
              "一覧で見つからない VST は「読み込めませんでした」の行として残す", slot != nullptr ? slot->description.fileOrIdentifier.toStdString() : std::string("行がない"));
        check(savedPath(rig.controller, "nobody").isEmpty(), "入れたセーブデータにも相手の場所を残さない", savedPath(rig.controller, "nobody").toStdString());
    }
    {
        // \\ で始まる場所。切り替えると Windows がそこへつなぎにいくので、場所が消えたときだけ切り替える
        const auto remote = variant("remote.unleashing", real.name, "\\\\127.0.0.1\\nothere\\UnlTestFx.vst3");
        EngineRig rig(folder);
        useCatalog(rig.controller);
        check(rig.controller.installBackup(remote, "remote"), "試験の前提：ネットワークの場所のバックアップを入れる");
        const auto path = savedPath(rig.controller, "remote");
        check(!path.startsWith("\\\\"), "\\\\ で始まる場所は入れたセーブデータに残さない", path.toStdString());
        if (!path.startsWith("\\\\")) {
            check(rig.controller.switchSave("remote"), "試験の前提：切り替える");
            const auto slot = first(rig.controller);
            check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier, "一覧の同じ VST の場所から読む");
        }
    }
    {
        // 相対の場所。読むときの今のフォルダーから探してしまう。名前も一覧にない
        const auto relative = variant("relative.unleashing", "Nobody", "UnlTestFx.vst3");
        EngineRig rig(folder);
        useCatalog(rig.controller);
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(relative, "relative", &report), "試験の前提：相対の場所のバックアップを入れる");
        const auto path = savedPath(rig.controller, "relative");
        check(path.isEmpty(), "相対の場所は入れたセーブデータに残さない", path.toStdString());
        check(report.refusedPlugins.contains("Nobody"), "相対の場所の VST も知らせに並べる");
    }
    {
        // まだ一覧を作っていない PC。入れた VST は読まずに置き、調べ終わって一覧に載れば読む（retryMovedSlots）
        PluginCatalog none;
        EngineRig rig(folder);
        rig.controller.findMovedPlugin = [&](const juce::PluginDescription& wanted, juce::PluginDescription& found) { return none.findMoved(wanted, found); };
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(backup, "early", &report) && rig.controller.switchSave("early"), "試験の前提：一覧が空のままバックアップを入れて切り替える");
        auto slot = first(rig.controller);
        check(report.refusedPlugins.contains(real.name) && slot != nullptr && slot->status == VstSlot::Status::LoadFailed, "一覧が空なら読み込まない");
        useCatalog(rig.controller);
        rig.controller.retryMovedSlots();
        slot = first(rig.controller);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier, "調べ終わって一覧に載れば、一覧の場所から読む");
    }
    {
        // 一覧にある場所はそのまま読む。同じ VST が一覧の 2 か所にあっても、書いてある場所を使う
        const auto second = copyTo("second");
        auto again = real;
        again.fileOrIdentifier = second.getFullPathName();
        check(second.exists() && writeCatalog({real, again}), "試験の前提：同じ VST が一覧の 2 か所にある");
        EngineRig rig(folder);
        useCatalog(rig.controller);
        const auto listed = variant("listed.unleashing", real.name, real.fileOrIdentifier);
        check(rig.controller.installBackup(listed, "listed") && rig.controller.switchSave("listed"), "試験の前提：一覧にある場所のバックアップを入れて切り替える");
        const auto slot = first(rig.controller);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier,
              "一覧にある場所の VST はその場所から読む", slot != nullptr ? slot->description.fileOrIdentifier.toStdString() : std::string("行がない"));
        writeCatalog({real});
    }
    {
        // 一覧にある場所で形式と番号が同じなら、名前が違っても読む（再検査の後戻り 2）。
        // バージョンの更新で表示の名前だけが変わる VST がある。ほかの PC で作ったバックアップは前の名前のまま
        const auto renamed = variant("renamed.unleashing", "UnlTestFx Old Name", real.fileOrIdentifier);
        EngineRig rig(folder);
        useCatalog(rig.controller);
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(renamed, "renamed", &report) && rig.controller.switchSave("renamed"), "試験の前提：名前だけが違う VST のバックアップを入れて切り替える");
        check(report.refusedPlugins.isEmpty(), "一覧にある場所で番号が同じなら、名前が違っても断らない", report.refusedPlugins.joinIntoString(",").toStdString());
        const auto slot = first(rig.controller);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == real.fileOrIdentifier && slot->description.name == real.name,
              "一覧の説明に替えて、一覧の場所から読む", slot != nullptr ? slot->description.name.toStdString() : std::string("行がない"));
    }
    {
        // 自分で保存したセーブデータは今のまま（一覧の外の場所でも読む）
        EngineRig rig(folder);
        useCatalog(rig.controller);
        check(rig.controller.switchSave("own"), "試験の前提：自分のセーブデータへ切り替える");
        const auto slot = first(rig.controller);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded && slot->description.fileOrIdentifier == stranger.fileOrIdentifier, "自分で保存したセーブデータの VST は今までどおり読む");
    }
}

// バックアップのネットワークの場所（\\ で始まる場所）は入れるときに外す。自分で保存したセーブデータは今のまま（最終チェック 1 回目の D5）。
// どちらも切り替えるだけで、曲と効果音のファイルは開かない（EngineRig には読む係がない）
void testBackupNetworkPaths()
{
    std::printf("[バックアップのネットワークの場所]\n");
    const auto folder = makeFolder("backup-network");
    const juce::String remote("\\\\127.0.0.1\\nothere\\");
    const auto base = folder.getChildFile("base.unleashing");
    {
        EngineRig rig(folder);
        check(rig.controller.writeBackup(base, "1.00"), "試験の前提：もとのバックアップを作る");
    }
    auto xml = juce::XmlDocument::parse(base);
    check(xml != nullptr, "試験の前提：バックアップを読める");
    if (xml == nullptr)
        return;
    auto* sends = xml->getChildByName("SENDS");
    if (sends == nullptr)
        sends = xml->createNewChildElement("SENDS");
    const int padAt = kMaxSends - 1, bgmAt = kMaxSends - 2;
    auto* pads = sends->createNewChildElement("SEND");
    pads->setAttribute("index", padAt);
    pads->setAttribute("kind", SlotPad);
    pads->setAttribute("name", "pads");
    auto* pad = pads->createNewChildElement("PAD");
    pad->setAttribute("index", 0);
    pad->setAttribute("path", remote + "b.wav");
    pad->setAttribute("keyCode", 0x70);   // F1
    auto* local = pads->createNewChildElement("PAD");
    local->setAttribute("index", 1);
    local->setAttribute("path", "C:\\sounds\\local.wav");
    auto* bgm = sends->createNewChildElement("SEND");
    bgm->setAttribute("index", bgmAt);
    bgm->setAttribute("kind", SlotJukebox);
    bgm->setAttribute("name", "BGM");
    auto* song = bgm->createNewChildElement("SONG");
    song->setAttribute("index", 0);
    song->setAttribute("path", "//127.0.0.1/nothere/a.wav");   // / で書いても Windows は同じ場所として開く
    juce::XmlElement* voice = nullptr;
    for (auto* c : xml->getChildWithTagNameIterator("COLUMN"))
        if (c->getIntAttribute("index", -1) == 0)
            voice = c;
    if (voice == nullptr) {
        voice = xml->createNewChildElement("COLUMN");
        voice->setAttribute("index", 0);
    }
    juce::PluginDescription remoteFx;
    remoteFx.name = "RemoteFx";
    remoteFx.pluginFormatName = "VST3";
    remoteFx.fileOrIdentifier = remote + "RemoteFx.vst3";
    voice->createNewChildElement("SLOT")->addChildElement(remoteFx.createXml().release());
    const auto gift = folder.getChildFile("net.unleashing");
    gift.replaceWithText(xml->toString());
    {
        EngineRig rig(folder);
        MixerController::BackupInstallReport report;
        check(rig.controller.installBackup(gift, "net", &report), "試験の前提：ネットワークの場所のバックアップを入れる");
        const auto saved = rig.controller.saveFile("net").loadFileAsString();
        check(saved.isNotEmpty() && !saved.contains("127.0.0.1"), "入れたセーブデータにネットワークの場所が残らない（曲・効果音・VST）");
        check(report.networkItems == 3, "外した数を数える", std::to_string(report.networkItems));
        check(report.refusedPlugins.contains("RemoteFx"), "場所を外した VST は一覧から探し直し、なければ読み込まない");
        if (saved.isNotEmpty() && !saved.contains("127.0.0.1")) {
            check(rig.controller.switchSave("net"), "試験の前提：切り替える");
            const auto& pads = rig.controller.send(padAt);
            check(pads.exists && pads.padFiles[0].isEmpty() && pads.padKeys[0].key == 0x70u, "効果音は場所だけ外してキーは残す");
            check(pads.padFiles[1] == "C:\\sounds\\local.wav", "この PC の場所の効果音はそのまま");
            check(rig.controller.songs()[0].isEmpty(), "ネットワークの場所の曲は外す");
        }
    }
    {
        // 自分のセーブデータとして置いたものは今のまま読む（入れる道を通らない）
        EngineRig rig(folder);
        rig.controller.savesFolder().createDirectory();
        auto own = juce::XmlDocument::parse(gift);
        if (own != nullptr) {
            own->removeAttribute("backupName");
            own->removeAttribute("backupVersion");
            own->removeAttribute("backupTime");
            // VST は外す（切り替えると読みにいくため）
            for (auto* c : own->getChildWithTagNameIterator("COLUMN"))
                c->deleteAllChildElementsWithTagName("SLOT");
            rig.controller.saveFile("own").replaceWithText(own->toString());
        }
        rig.controller.refreshSaves();
        check(rig.controller.switchSave("own"), "試験の前提：自分のセーブデータへ切り替える");
        check(rig.controller.send(padAt).padFiles[0] == remote + "b.wav" && rig.controller.songs()[0] == "//127.0.0.1/nothere/a.wav", "自分で保存したセーブデータのネットワークの場所は今のまま");
    }
}

// 保存の中身を黙って受け付けない VST（認証切れ・版の違い）でも、窓を開くまでは読み込んだ中身を保存に書く（最終チェック 1 回目の C6）。
// JUCE の setStateInformation は結果を返さないので、本体は受け付けたかどうかを知らない。前は VST が返す初期の中身を書き、
// 2 回保存すると元の設定が戻らなかった。窓を開いた後は今の中身を書く
void testIgnoredState()
{
    std::printf("[中身を受け付けない VST の保存]\n");
    const auto stateIn = [](const juce::File& file, int column) {
        juce::MemoryBlock state;
        if (auto xml = juce::XmlDocument::parse(file))
            for (auto* col : xml->getChildWithTagNameIterator("COLUMN"))
                if (col->getIntAttribute("index", -1) == column)
                    if (auto* slot = col->getChildByName("SLOT"))
                        state.fromBase64Encoding(slot->getStringAttribute("state"));
        return state;
    };
    const auto voice = static_cast<int>(Column::Voice), master = static_cast<int>(Column::Master);
    {
        const auto folder = makeFolder("ignored-state");
        const auto fx = describe("UnlTestFx");
        juce::MemoryBlock original;
        {
            EngineRig rig(folder);
            addWithConfig(rig, Column::Voice, fx, "gain=0.5");
            original = rig.controller.slots(Column::Voice).front()->currentState();
            check(rig.controller.save(), "試験の前提：保存できる");
        }
        check(!original.isEmpty() && stateIn(folder.getChildFile("session.xml"), voice) == original, "試験の前提：保存に VST の中身がある");
        EngineRig rig(folder);
        setEnv("UNL_TEST_IGNORE_STATE", "UnlTestFx");
        rig.controller.load(MixerController::LoadMode::Load);
        setEnv("UNL_TEST_IGNORE_STATE", nullptr);
        const auto slot = rig.controller.slots(Column::Voice).empty() ? nullptr : rig.controller.slots(Column::Voice).front();
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた");
        if (slot == nullptr)
            return;
        check(slot->currentState() != original, "試験の前提：VST は中身を受け付けず、初期の中身を返す");
        // 窓を開かずに別の所を変えて 2 回保存する。控え（session.backup.xml）も 1 つ前のこの保存になる
        rig.engine.params.voiceFader.store(0.3f);
        check(rig.controller.save(), "試験の前提：1 回目の保存");
        rig.engine.params.voiceFader.store(0.2f);
        check(rig.controller.save(), "試験の前提：2 回目の保存");
        check(stateIn(rig.controller.sessionFile(), voice) == original, "窓を開いていない VST は読み込んだ中身を保存に書く");
        check(stateIn(rig.controller.backupFile(), voice) == original, "1 つ前の保存にも元の中身が残る");
        // 窓を開いても何も変えなければ、読み込んだ中身のまま（再検査の後戻り 1）
        slot->windowOpened();
        slot->windowClosed();
        rig.engine.params.voiceFader.store(0.1f);
        check(rig.controller.save(), "試験の前提：3 回目の保存");
        check(stateIn(rig.controller.sessionFile(), voice) == original, "窓を開いても中身を変えなければ、読み込んだ中身を書く");
        // 中身が変われば今の中身を書く（窓で変えた分を残す）
        const auto changed = stateWith(rig.host, fx, "gain=0.25");
        slot->instance()->setStateInformation(changed.getData(), static_cast<int>(changed.getSize()));
        rig.engine.params.voiceFader.store(0.05f);
        check(rig.controller.save(), "試験の前提：4 回目の保存");
        check(slot->currentState() != original && stateIn(rig.controller.sessionFile(), voice) == slot->currentState(), "中身が変われば今の中身を書く");
    }
    {
        // 窓を開かずに外から変わった中身も保存に残す（再検査の後戻り 1）。
        // 同じ VST の別のインスタンスの窓や、iZotope の Visual Mixer・Relay から中身を変える VST がある
        const auto folder = makeFolder("changed-without-window");
        const auto fx = describe("UnlTestFx");
        {
            EngineRig rig(folder);
            addWithConfig(rig, Column::Voice, fx, "gain=0.5");
            check(rig.controller.save(), "試験の前提：保存できる");
        }
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Load);
        const auto slot = rig.controller.slots(Column::Voice).empty() ? nullptr : rig.controller.slots(Column::Voice).front();
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた（中身を受け付ける）");
        if (slot == nullptr)
            return;
        const auto before = slot->currentState();
        const auto changed = stateWith(rig.host, fx, "gain=0.125");
        slot->instance()->setStateInformation(changed.getData(), static_cast<int>(changed.getSize()));
        const auto now = slot->currentState();
        check(now != before, "試験の前提：窓を開かずに中身が変わった");
        check(rig.controller.save(), "試験の前提：窓を開かずに変えてから保存する");
        check(stateIn(rig.controller.sessionFile(), voice) == now, "窓を開かずに変わった中身も保存に残す");
    }
    {
        // サイドチェインの入力を有効にするための読み込み直し（setSlotKey）でも、窓を開いていなければ読み込んだ中身を引き継ぐ
        const auto folder = makeFolder("ignored-state-side");
        const auto sideOff = describe("UnlTestSideOff");
        juce::MemoryBlock original;
        {
            EngineRig rig(folder);
            addWithConfig(rig, Column::Master, sideOff, "gain=0.5");
            original = rig.controller.slots(Column::Master).front()->currentState();
            check(rig.controller.save(), "試験の前提：保存できる");
        }
        EngineRig rig(folder);
        setEnv("UNL_TEST_IGNORE_STATE", "UnlTestSideOff");
        rig.controller.load(MixerController::LoadMode::Load);
        rig.start();
        juce::String error;
        const bool reloaded = rig.controller.setSlotKey(Column::Master, 0, KeyVoicePost, error);
        setEnv("UNL_TEST_IGNORE_STATE", nullptr);
        rig.settle();
        check(reloaded && rig.controller.slots(Column::Master).front()->sideActive(), "試験の前提：読み込み直して入力が有効になる", error.toStdString());
        check(rig.controller.save(), "試験の前提：保存できる");
        check(stateIn(rig.controller.sessionFile(), master) == original, "読み込み直した後も、窓を開いていなければ読み込んだ中身を書く");
    }
    {
        // 行だけで見る。JUCE の VST3 の包みを通さずに、中身を受け付けない部品を直接渡す
        class IgnoringStatePlugin final : public juce::AudioPluginInstance {
        public:
            const juce::String getName() const override { return "IgnoringState"; }
            void prepareToPlay(double, int) override {}
            void releaseResources() override {}
            void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
            double getTailLengthSeconds() const override { return 0.0; }
            bool acceptsMidi() const override { return false; }
            bool producesMidi() const override { return false; }
            juce::AudioProcessorEditor* createEditor() override { return nullptr; }
            bool hasEditor() const override { return false; }
            int getNumPrograms() override { return 1; }
            int getCurrentProgram() override { return 0; }
            void setCurrentProgram(int) override {}
            const juce::String getProgramName(int) override { return {}; }
            void changeProgramName(int, const juce::String&) override {}
            void getStateInformation(juce::MemoryBlock& out) override { out.replaceAll(value.toRawUTF8(), value.getNumBytesAsUTF8()); }
            void setStateInformation(const void*, int) override {}   // 受け付けない。JUCE は結果を返さない
            void fillInPluginDescription(juce::PluginDescription& d) const override { d.name = "IgnoringState"; }
            bool isBusesLayoutSupported(const BusesLayout&) const override { return true; }
            juce::String value{"defaults"};   // 窓などで人が変えた中身の代わり
        };
        const juce::MemoryBlock saved("saved settings", 14);
        VstSlot slot;
        juce::String error;
        slot.pendingState = saved;
        auto plugin = std::make_unique<IgnoringStatePlugin>();
        auto* raw = plugin.get();
        check(slot.attach(std::move(plugin), 48000.0, 256, error), "試験の前提：読み込めた（中身を受け付けない部品）", error.toStdString());
        check(slot.currentState() != saved && slot.savedState() == saved && slot.savedState(slot.currentState()) == saved, "中身が読み込んだ直後のままの行は、保存に読み込んだ中身を書く");
        slot.windowOpened();
        slot.windowClosed();
        check(slot.savedState() == saved, "窓を開いても中身を変えなければ、読み込んだ中身を書く（行だけで見る）");
        raw->value = "changed by hand";
        check(slot.savedState() == slot.currentState() && slot.savedState(slot.currentState()) == slot.currentState(), "中身が変われば今の中身を書く（行だけで見る）");
        VstSlot added;
        check(added.attach(std::make_unique<IgnoringStatePlugin>(), 48000.0, 256, error) && added.savedState() == added.currentState(), "足したばかりの行（読み込んだ中身がない）は今の中身を書く");
    }
}

// 「未読み込み」の行を読み込むのは変更ではない（0.30 の検査）
void testLoadRowKeepsMark()
{
    std::printf("[未読み込みの行]\n");
    const auto folder = makeFolder("load-row");
    {
        EngineRig rig(folder);
        juce::String error;
        rig.controller.addPlugin(Column::Voice, describe("UnlTestFx"), error);
        check(rig.controller.saveAs("rows"), "試験の前提：保存できる");
        rig.controller.setAudioRunning(false);
        check(rig.controller.save(), "試験の前提：自動保存できる");
    }
    {
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Safe);
        rig.start();
        const auto run = [&](double seconds) {
            rig.settle();
            rig.runBlocks(static_cast<int>(seconds * kRate / kBlock));
        };
        run(MixerController::kVstSettleSeconds + 0.5);
        rig.controller.refreshSaves();
        check(!rig.controller.isSaveModified(), "安全な起動の直後は「＊」なし");
        juce::String error;
        check(rig.controller.loadSlot(Column::Voice, 0, error), "行を読み込める", error.toStdString());
        run(0.5);
        rig.controller.refreshSaves();
        check(!rig.controller.isSaveModified(), "行を読み込んでも「＊」を付けない");
    }
}

// VST を読み込んでいる間に行が消えても、別の行を上書きしない（最終チェック 1 回目の B1）。
// 読み込みの中で VST が持ち主なしの窓を出すと、その間もミキサーの × を押せる。探す係（findMovedPlugin）は
// 読み込みの中で呼ばれるので、そこで行を消せば同じ形になる
void testRemoveWhileLoading()
{
    std::printf("[読み込み中に行を消す]\n");
    const auto folder = makeFolder("remove-while-loading");
    const auto real = describe("UnlTestFx");
    const auto byp = describe("UnlTestByp");
    auto moved = real;
    moved.fileOrIdentifier = folder.getChildFile("no-such-folder").getChildFile("UnlTestFx.vst3").getFullPathName();
    EngineRig rig(folder);
    juce::String error;
    rig.controller.addPlugin(Column::Voice, moved, error);   // 探す係がまだないので「読めなかった」行
    rig.controller.addPlugin(Column::Voice, byp, error);
    check(rig.controller.slots(Column::Voice).size() == 2, "試験の前提：2 行");
    bool removed = false;
    rig.controller.findMovedPlugin = [&](const juce::PluginDescription& wanted, juce::PluginDescription& found) {
        if (!removed) {
            removed = true;
            rig.controller.removeSlot(Column::Voice, 0);   // 読み込んでいる行そのものの ×
        }
        found = real;
        return wanted.name == real.name;
    };
    rig.controller.loadSlot(Column::Voice, 0, error);
    const auto& v = rig.controller.slots(Column::Voice);
    check(removed && v.size() == 1 && v[0]->description.name == byp.name, "消した行は戻らず、押していない隣の VST が残る",
          v.empty() ? std::string("空") : v[0]->description.name.toStdString());
    rig.start();
    rig.runBlocks(20);
    check(true, "そのあとも音が流れる");
}

void testThrowingPlugins()
{
    std::printf("[例外を投げる VST]\n");
    const auto fx = describe("UnlTestFx");
    {
        EngineRig rig(makeFolder("throw-prepare"));
        setEnv("UNL_TEST_THROW_ON_PREPARE", "UnlTestFx");
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        setEnv("UNL_TEST_THROW_ON_PREPARE", nullptr);
        check(slot != nullptr && slot->status == VstSlot::Status::LoadFailed && error.isNotEmpty(), "準備で例外を投げる VST は、読めなかったことにする（落ちない）", error.toStdString());
        rig.start();
        rig.runBlocks(20);
        check(true, "そのあとも音が流れる");
    }
    {
        EngineRig rig(makeFolder("throw-process"));
        setEnv("UNL_TEST_THROW_ON_PROCESS", "UnlTestFx");
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        rig.start();
        rig.runBlocks(20);
        setEnv("UNL_TEST_THROW_ON_PROCESS", nullptr);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた");
        check(slot != nullptr && slot->threwInAudio.load() && slot->isolated.load(), "音の処理で例外を投げる VST は止める（落ちない）");
        if (slot != nullptr) {
            // 止めたままバッファを大きくしても、本体の入れ物は今の大きさになる。前は前の大きさのままで、入れ物の外へ書いた（v0.34 の検査 3 回目）
            const int big = kBlock * 4;
            slot->reconfigure(kRate, big);
            check(slot->isolated.load() && slot->bufferFramesForTest() >= big, "止めた VST も入れ物は今のバッファの大きさ", std::to_string(slot->bufferFramesForTest()));
            std::vector<float> left(static_cast<size_t>(big), 0.25f), right(static_cast<size_t>(big), 0.25f);
            float* io[2] = {left.data(), right.data()};
            slot->process(io, big);
            check(left[static_cast<size_t>(big - 1)] == 0.25f, "大きいブロックでも素通しで処理できる");
            // 「再開」は VST だけを準備し直して、入れ物はそのまま
            slot->resume();
            check(!slot->isolated.load() && slot->bufferFramesForTest() >= big, "「再開」で戻り、入れ物は作り直さない");
            for (int b = 0; b < 3; ++b)
                slot->process(io, big);
            check(!slot->isolated.load(), "再開の後も大きいブロックで動く（投げなくなった VST）", std::string("threw ") + (slot->threwInAudio.load() ? "1" : "0") + " bad " + std::to_string(slot->badBlocks.load()));
        }
    }
    {
        // 中身を出すときに投げても、保存を止めない（0.30 の検査）
        const auto folder = makeFolder("throw-state");
        EngineRig rig(folder);
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた");
        const auto good = slot != nullptr ? slot->currentState() : juce::MemoryBlock();
        setEnv("UNL_TEST_THROW_ON_STATE", "UnlTestFx");
        bool saved = false;
        try {
            saved = rig.controller.save();
        } catch (...) {
        }
        const auto thrown = slot != nullptr ? slot->currentState() : juce::MemoryBlock();
        setEnv("UNL_TEST_THROW_ON_STATE", nullptr);
        check(saved && folder.getChildFile("session.xml").existsAsFile(), "中身を出すときに例外を投げる VST があっても保存できる");
        check(!good.isEmpty() && thrown == good, "投げたときは最後に読めた中身を使う（0.31・A10）", std::to_string(thrown.getSize()));
    }
    {
        // 読み込んだ直後から空を返す VST（体験版など）でも、読み込んだ中身を消さない（0.31 の検査）。
        // JUCE で作った VST3 は包みの中身が残るので、空を返す部品を直接渡す
        class EmptyStatePlugin final : public juce::AudioPluginInstance {
        public:
            const juce::String getName() const override { return "EmptyState"; }
            void prepareToPlay(double, int) override {}
            void releaseResources() override {}
            void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
            double getTailLengthSeconds() const override { return 0.0; }
            bool acceptsMidi() const override { return false; }
            bool producesMidi() const override { return false; }
            juce::AudioProcessorEditor* createEditor() override { return nullptr; }
            bool hasEditor() const override { return false; }
            int getNumPrograms() override { return 1; }
            int getCurrentProgram() override { return 0; }
            void setCurrentProgram(int) override {}
            const juce::String getProgramName(int) override { return {}; }
            void changeProgramName(int, const juce::String&) override {}
            void getStateInformation(juce::MemoryBlock& out) override { out.reset(); }
            void setStateInformation(const void*, int) override {}
            void fillInPluginDescription(juce::PluginDescription& d) const override { d.name = "EmptyState"; }
            bool isBusesLayoutSupported(const BusesLayout&) const override { return true; }
        };
        {
            // JUCE の VST3 の包みの形で空のもの
            juce::XmlElement none("VST3PluginState");
            juce::MemoryBlock empty;
            juce::AudioProcessor::copyXmlToBinary(none, empty);
            check(VstSlot::isEmptyVst3State(empty), "子のない包みは空");
            none.createNewChildElement("IComponent")->addTextElement("0.");
            juce::MemoryBlock zero;
            juce::AudioProcessor::copyXmlToBinary(none, zero);
            check(VstSlot::isEmptyVst3State(zero), "0 バイトの子だけの包みも空");
            none.getChildByName("IComponent")->deleteAllTextElements();
            none.getChildByName("IComponent")->addTextElement("4.AAAA");
            juce::MemoryBlock real;
            juce::AudioProcessor::copyXmlToBinary(none, real);
            check(!VstSlot::isEmptyVst3State(real), "中身のある包みは空ではない");
        }
        const juce::MemoryBlock saved("saved settings", 14);
        juce::AudioPluginInstance* leaked = nullptr;
        {
            VstSlot slot;
            juce::String error;
            auto plugin = std::make_unique<EmptyStatePlugin>();
            leaked = plugin.get();
            slot.pendingState = saved;
            check(slot.attach(std::move(plugin), 48000.0, 256, error), "試験の前提：読み込めた（空を返す VST）", error.toStdString());
            check(slot.currentState() == saved, "空を返す VST でも読み込んだ中身を残す");
            // 投げた VST は閉じずに手放す。手放した後に VST が知らせてきても消えた行へ書かない（0.31 の検査）
            slot.threwInAudio.store(true);
        }
        leaked->updateHostDisplay();
        check(true, "手放した VST の知らせで落ちない");
    }
    {
        // 入出力の形を決める所で C++ の例外を投げる VST は、片付けずに手放して読めなかったことにする（最終チェック 1 回目の C2）。
        // 前は形を決める所が受け止めの外にあって、例外が attach の外へ出て、投げた直後の実体をその場で片付けた
        class ThrowingLayoutPlugin final : public juce::AudioPluginInstance {
        public:
            explicit ThrowingLayoutPlugin(int& destroyed)
                : juce::AudioPluginInstance(BusesProperties().withInput("In", juce::AudioChannelSet::mono(), true).withOutput("Out", juce::AudioChannelSet::mono(), true)), destroyed_(destroyed) {}
            ~ThrowingLayoutPlugin() override { ++destroyed_; }
            const juce::String getName() const override { return "ThrowingLayout"; }
            void prepareToPlay(double, int) override {}
            void releaseResources() override {}
            void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
            double getTailLengthSeconds() const override { return 0.0; }
            bool acceptsMidi() const override { return false; }
            bool producesMidi() const override { return false; }
            juce::AudioProcessorEditor* createEditor() override { return nullptr; }
            bool hasEditor() const override { return false; }
            int getNumPrograms() override { return 1; }
            int getCurrentProgram() override { return 0; }
            void setCurrentProgram(int) override {}
            const juce::String getProgramName(int) override { return {}; }
            void changeProgramName(int, const juce::String&) override {}
            void getStateInformation(juce::MemoryBlock&) override {}
            void setStateInformation(const void*, int) override {}
            void fillInPluginDescription(juce::PluginDescription& d) const override { d.name = "ThrowingLayout"; }
            // 主のバスがモノなので、ステレオを頼むと JUCE がここを呼ぶ（VST3 なら setBusArrangements）
            bool isBusesLayoutSupported(const BusesLayout&) const override { throw 1; }

        private:
            int& destroyed_;
        };
        int destroyed = 0;
        VstSlot slot;
        juce::String error;
        bool escaped = false, ok = true;
        try {
            ok = slot.attach(std::make_unique<ThrowingLayoutPlugin>(destroyed), 48000.0, 256, error);
        } catch (...) {
            escaped = true;
        }
        check(!escaped && !ok && slot.status == VstSlot::Status::LoadFailed && error.isNotEmpty(), "形を決める所で投げる VST は読めなかったことにする（例外を attach の外へ出さない）", error.toStdString());
        check(destroyed == 0, "投げた VST は片付けずに手放す（2.24）", std::to_string(destroyed));
    }
    {
        // レートやバッファを変えるときに投げても落ちない。その VST だけ止めて「再開」できる（0.31・A5）
        EngineRig rig(makeFolder("throw-reconfigure"));
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた");
        setEnv("UNL_TEST_THROW_ON_PREPARE", "UnlTestFx");
        bool threw = false;
        try {
            slot->reconfigure(96000.0, kBlock);
        } catch (...) {
            threw = true;
        }
        setEnv("UNL_TEST_THROW_ON_PREPARE", nullptr);
        check(!threw && slot->isolated.load(), "準備で投げる VST は止める（例外を外へ出さない）");
        slot->resume();
        check(!slot->isolated.load(), "「再開」で戻る");
        slot->reconfigure(kRate, kBlock);
        check(!slot->isolated.load(), "投げなければ止めない");
        // 大きいブロックへ変えるときに投げても、音の処理の入れ物は先に大きくなっている。止めた VST は素通し
        const int big = kBlock * 4;
        setEnv("UNL_TEST_THROW_ON_PREPARE", "UnlTestFx");
        slot->reconfigure(kRate, big);
        setEnv("UNL_TEST_THROW_ON_PREPARE", nullptr);
        std::vector<float> left(static_cast<size_t>(big), 0.25f), right(static_cast<size_t>(big), 0.25f);
        float* io[2] = {left.data(), right.data()};
        slot->process(io, big);
        check(slot->isolated.load() && left[static_cast<size_t>(big - 1)] == 0.25f, "大きいブロックへの準備で投げても処理できて、音は素通し");
        // 「再開」でその大きさの準備をやり直す
        slot->resume();
        check(!slot->isolated.load(), "「再開」は今の大きさで準備し直す");
        for (int b = 0; b < 3; ++b)
            slot->process(io, big);
        check(!slot->isolated.load() && slot->threwInAudio.load() == false, "再開の後も大きいブロックで動く");
    }
}

// 本体の VstWindow で、窓を表示する途中と閉じる途中に例外を投げる VST を開く（2.24。Clarity Vx V17 の報告）
void testThrowingWindows()
{
    std::printf("[窓で例外を投げる VST]\n");
    const auto fx = describe("UnlTestFx");
    VstWindow::offscreenForTest() = true;
    const auto isGeneric = [](VstWindow& w) { return dynamic_cast<FallbackEditor*>(w.getContentComponent()) != nullptr; };
    {
        EngineRig rig(makeFolder("throw-attach"));
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた", error.toStdString());
        if (slot != nullptr && slot->status == VstSlot::Status::Loaded) {
            setEnv("UNL_TEST_THROW_ON_ATTACH", "UnlTestFx");
            {
                VstWindow window(slot, [] {});
                juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
                check(window.threwWhileShowing() && isGeneric(window) && window.isVisible() && window.getPeer() != nullptr, "窓を表示する途中で例外を投げる VST は、つまみだけの窓で開く（落ちない）");
            }
            setEnv("UNL_TEST_THROW_ON_ATTACH", nullptr);
            check(true, "その窓を閉じられる");
            rig.start();
            rig.runBlocks(20);
            check(true, "そのあとも音が流れる");
        }
    }
    {
        EngineRig rig(makeFolder("throw-remove"));
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        if (slot != nullptr && slot->status == VstSlot::Status::Loaded) {
            setEnv("UNL_TEST_THROW_ON_REMOVE", "UnlTestFx");
            {
                VstWindow window(slot, [] {});
                juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
                check(!window.threwWhileShowing() && !isGeneric(window) && window.getContentComponent() != nullptr, "試験の前提：VST の画面で開けた");
            }
            check(true, "閉じる途中で例外を投げる VST でも落ちない");
            {
                VstWindow again(slot, [] {});
                juce::MessageManager::getInstance()->runDispatchLoopUntil(200);
                check(again.getContentComponent() != nullptr, "同じ VST の窓をもう一度開ける");
            }
            setEnv("UNL_TEST_THROW_ON_REMOVE", nullptr);
            rig.start();
            rig.runBlocks(20);
            check(true, "そのあとも音が流れる");
        } else {
            check(false, "試験の前提：読み込めた", error.toStdString());
        }
    }
    // 代わりの窓の知らせ（仕様書 2.58）。exe の場所に英数字以外があるときだけ、移す案内を出す
    {
        check(pathHasNonAscii(juce::String::fromUTF8("D:\\日本語\\Unleashing.exe")) && pathHasNonAscii(juce::String::fromUTF8("D:\\a♪b\\Unleashing.exe")), "日本語と記号を見分ける");
        check(!pathHasNonAscii("D:\\with space (x86)\\Unleashing.exe"), "空白とかっこは英数字の場所と同じ");
        EngineRig rig(makeFolder("fallback-notice"));
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
        if (slot != nullptr && slot->status == VstSlot::Status::Loaded) {
            setEnv("UNL_TEST_THROW_ON_ATTACH", "UnlTestFx");
            VstWindow::folderCaseForTest() = 1;
            {
                VstWindow window(slot, [] {});
                juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
                check(window.noticeShown().contains("C:\\Unleashing"), "日本語の場所なら移す案内を出す", window.noticeShown().toStdString());
                check(window.getHeight() > 100, "窓に知らせとつまみが入る");
            }
            VstWindow::folderCaseForTest() = 0;
            {
                VstWindow window(slot, [] {});
                juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
                check(!window.noticeShown().contains("C:\\Unleashing") && window.noticeShown().isNotEmpty(), "英数字の場所なら移す案内を出さない", window.noticeShown().toStdString());
            }
            VstWindow::folderCaseForTest() = -1;
            setEnv("UNL_TEST_THROW_ON_ATTACH", nullptr);
        } else {
            check(false, "試験の前提：読み込めた", error.toStdString());
        }
    }
    VstWindow::offscreenForTest() = false;
}

// 窓を開いている間だけ再生中と伝える（仕様書 2.59）。Ozone と VEA の解析は再生中でないと始まらない
void testRollingWhileWindowOpen()
{
    std::puts("[窓を開いている間だけ再生中と伝える VST]");
    const auto fx = describe("UnlTestFx");
    VstWindow::offscreenForTest() = true;
    EngineRig rig(makeFolder("rolling"));
    juce::String error;
    auto slot = rig.controller.addPlugin(Column::Voice, fx, error);
    check(slot != nullptr && slot->status == VstSlot::Status::Loaded, "試験の前提：読み込めた", error.toStdString());
    if (slot != nullptr && slot->status == VstSlot::Status::Loaded) {
        const auto position = [&] { return *slot->playHeadForTest().getPosition(); };
        const auto stoppedAtZero = [&] {
            const auto p = position();
            return !p.getIsPlaying() && *p.getTimeInSamples() == 0 && *p.getTimeInSeconds() == 0.0 && *p.getPpqPosition() == 0.0 && *p.getPpqPositionOfLastBarStart() == 0.0 && *p.getBpm() == 120.0;
        };
        check(stoppedAtZero(), "ふだんは止まった形で位置 0（前と同じ値）");
        std::vector<float> left(kBlock, 0.1f), right(kBlock, 0.1f);
        float* io[2] = {left.data(), right.data()};
        const auto process = [&](int blocks) {
            for (int b = 0; b < blocks; ++b)
                slot->process(io, kBlock);
        };
        // 名前の違う VST は窓を開いても止まった形のまま
        process(10);
        {
            VstWindow window(slot, [] {});
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            process(10);
            check(stoppedAtZero(), "ほかのメーカーの VST は窓を開いても止まった形のまま");
        }
        slot->description.manufacturerName = "iZotope";
        {
            VstWindow window(slot, [] {});
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            check(position().getIsPlaying(), "iZotope の VST は窓を開くと再生中と伝える");
            const auto start = *position().getTimeInSamples();
            process(10);
            const auto after = position();
            check(*after.getTimeInSamples() == start + 10 * kBlock, "処理した分だけ位置が進む", std::to_string(*after.getTimeInSamples()));
            check(std::abs(*after.getTimeInSeconds() - static_cast<double>(*after.getTimeInSamples()) / kRate) < 1e-9, "秒も合う");
            check(*after.getPpqPosition() > 0.0, "拍の位置も進む");
        }
        check(stoppedAtZero(), "窓を閉じると止まった形で位置 0 へ戻る");
        process(2);
        check(stoppedAtZero(), "閉じた後に音が流れても位置 0 のまま");
        {
            VstWindow window(slot, [] {});
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            check(*position().getTimeInSamples() == 0, "開き直すと 0 から動く");
        }
        slot->description.manufacturerName = {};
    }
    VstWindow::offscreenForTest() = false;
}

void testEngine()
{
    std::printf("[音の処理と組み合わせる]\n");
    const auto fx = describe("UnlTestFx");

    {
        EngineRig rig(makeFolder("align1"));
        addWithConfig(rig, Column::Voice, fx, "latency=480");
        rig.start();
        rig.runBlocks(60);
        int v = 0, o = 0;
        findImpulses(rig, v, o);
        // マスターで見るので、リミッターの遅延のぶん後ろに出る（仕様書 5.8）。
        // 声の内蔵リミッターは最初から ON（仕様書 2.97）で、その遅れ（中身はマスターと同じ）も V に入って PC の音も同じだけ遅れる（5.12）
        const int limiter = rig.engine.limiter().latencySamples();
        check(rig.engine.params.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.load(), "試験の前提：声の内蔵リミッターは最初から ON");
        check(std::abs(v - o) <= 1 && v == 480 + limiter + limiter, "声の VST の遅延に合わせてPC の音を遅らせる", "声 " + std::to_string(v) + " PC の音 " + std::to_string(o));
    }
    {
        EngineRig rig(makeFolder("align2"));
        addWithConfig(rig, Column::Oke, fx, "latency=480");
        rig.engine.params.monitorOn[OkePre].store(true);
        rig.engine.params.monitorOn[OkePost].store(false);
        rig.start();
        rig.runBlocks(60);
        int v = 0, o = 0;
        findImpulses(rig, v, o);
        check(std::abs(v - o) <= 1 && o == 480 + rig.engine.limiter().latencySamples(), "PC の音の VST の遅延に合わせて声を遅らせる（④を聞くとき）", "声 " + std::to_string(v) + " PC の音 " + std::to_string(o));
    }
    {
        EngineRig rig(makeFolder("toggle"));
        rig.voiceLimiterOff();
        addWithConfig(rig, Column::Voice, fx, "latency=480");
        rig.start();
        rig.runBlocks(60);
        const auto before = rig.engine.latencyInfo();
        rig.controller.setSlotOn(Column::Voice, 0, false);
        rig.runBlocks(60);
        const auto after = rig.engine.latencyInfo();
        check(before.v == 480 && after.v == 480 && !rig.controller.isBusy(), "OFF は並びを入れ替えず、遅延も変えない");
    }
    {
        EngineRig rig(makeFolder("swap"));
        rig.voiceLimiterOff();
        rig.start();
        rig.runBlocks(20);
        addWithConfig(rig, Column::Voice, fx, "latency=240;gain=0.5");
        check(rig.settle(), "動かしたまま VST を足せる");
        rig.runBlocks(60);
        check(rig.engine.latencyInfo().v == 240, "足した VST の遅延が反映される", std::to_string(rig.engine.latencyInfo().v));

        std::weak_ptr<VstSlot> weak = rig.controller.slots(Column::Voice)[0];
        rig.controller.removeSlot(Column::Voice, 0);
        check(!weak.expired(), "外した直後はまだ破棄しない（音のスレッドが使っているかもしれない）");
        check(rig.settle(), "動かしたまま VST を外せる");
        rig.runBlocks(2);
        check(weak.expired(), "音のスレッドが手放してから破棄する");
        rig.runBlocks(60);
        check(rig.engine.latencyInfo().v == 0, "外すと遅延も戻る");
    }
    {
        EngineRig rig(makeFolder("order"));
        addWithConfig(rig, Column::Master, fx, "clip=0.25;gain=1");
        addWithConfig(rig, Column::Master, fx, "gain=0.5");
        rig.start();
        Io mic(kBlock);
        auto level = [&] {
            float peak = 0.0f;
            for (int b = 0; b < 30; ++b) {
                std::fill(mic.l.begin(), mic.l.end(), 0.5f);
                std::fill(mic.r.begin(), mic.r.end(), 0.5f);
                std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
                std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
                rig.block(mic.l.data(), mic.r.data());
                rig.controller.pump(rig.time);
                if (!rig.controller.isBusy() && b > 20)
                    peak = rig.engine.tap(MasterOut)[0][100];
            }
            return peak;
        };
        const float clipFirst = level();
        rig.controller.moveSlot(Column::Master, 0, 1);
        rig.settle();
        const float gainFirst = level();
        check(std::abs(clipFirst - 0.125f) < 1e-4f && std::abs(gainFirst - 0.25f) < 1e-4f, "順番を入れ替えると処理の順番が変わる", num(clipFirst) + " → " + num(gainFirst));
    }
    {
        EngineRig rig(makeFolder("reverb"));
        addWithConfig(rig, Column::Aux, fx, "gain=1");
        rig.start();
        Io mic(kBlock);
        auto ret = [&] {
            for (int b = 0; b < 30; ++b) {
                std::fill(mic.l.begin(), mic.l.end(), 0.5f);
                std::fill(mic.r.begin(), mic.r.end(), 0.5f);
                std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
                std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
                rig.block(mic.l.data(), mic.r.data());
            }
            return rig.engine.tap(ReverbReturn)[0][100];
        };
        const float on = ret();
        rig.controller.setSlotOn(Column::Aux, 0, false);
        // 切った直後の段差を見る。一度に切るとクリックになる
        float previous = rig.engine.tap(ReverbReturn)[0][kBlock - 1];
        double worstStep = 0.0;
        for (int b = 0; b < 4; ++b) {
            std::fill(mic.l.begin(), mic.l.end(), 0.5f);
            std::fill(mic.r.begin(), mic.r.end(), 0.5f);
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            rig.block(mic.l.data(), mic.r.data());
            const float* t = rig.engine.tap(ReverbReturn)[0];
            for (int i = 0; i < kBlock; ++i) {
                worstStep = std::max(worstStep, static_cast<double>(std::abs(t[i] - previous)));
                previous = t[i];
            }
        }
        check(worstStep < 0.01, "リバーブの VST を切っても戻りにクリックが出ない", "最大の段差 " + num(worstStep, "%.4f") + "（戻りの音量 " + num(on) + "）");
        const float off = ret();
        check(std::abs(on - 0.5f * rig.engine.params.send.load()) < 1e-4f && off == 0.0f, "リバーブの VST が全部 OFF なら戻りは無音", num(on) + " → " + num(off));
    }

    // 画面のスレッドと音のスレッドを同時に動かす
    {
        EngineRig rig(makeFolder("stress"));
        const auto byp = describe("UnlTestByp");
        const auto mono = describe("UnlTestMono");
        addWithConfig(rig, Column::Voice, fx, "gain=1");
        rig.start();
        std::atomic<bool> stop{false};
        std::atomic<long long> blocks{0};
        std::atomic<long long> broken{0};
        std::thread audio([&] {
            Io mic(kBlock);
            std::mt19937 rng(1);
            std::uniform_real_distribution<float> dist(-0.2f, 0.2f);
            double t = 1.0;
            while (!stop.load()) {
                for (int i = 0; i < kBlock; ++i) {
                    mic.l[static_cast<size_t>(i)] = dist(rng);
                    mic.r[static_cast<size_t>(i)] = mic.l[static_cast<size_t>(i)];
                    rig.engine.okeInputBuffer()[0][i] = dist(rng);
                    rig.engine.okeInputBuffer()[1][i] = dist(rng);
                }
                rig.engine.processWithOke(mic.l.data(), mic.r.data(), rig.l.l.data(), rig.l.r.data(), kBlock, t);
                t += kBlock / kRate;
                if (!isFiniteBlock(rig.engine.tap(MasterOut), kBlock))
                    ++broken;
                ++blocks;
                Sleep(1);
            }
        });
        std::mt19937 rng(2);
        int ops = 0;
        const double t0 = nowSeconds();
        while (nowSeconds() - t0 < 8.0) {
            const auto col = static_cast<Column>(rng() % 4);
            const int count = static_cast<int>(rig.controller.slots(col).size());
            switch (rng() % 5) {
            case 0:
            case 1: {
                if (count < 6) {
                    juce::String error;
                    const auto& d = (rng() % 3 == 0) ? fx : ((rng() % 2 == 0) ? byp : mono);
                    rig.controller.addPlugin(col, d, error);
                }
                break;
            }
            case 2:
                if (count > 0)
                    rig.controller.removeSlot(col, static_cast<int>(rng() % static_cast<unsigned>(count)));
                break;
            case 3:
                if (count > 1)
                    rig.controller.moveSlot(col, static_cast<int>(rng() % static_cast<unsigned>(count)), static_cast<int>(rng() % static_cast<unsigned>(count)));
                break;
            default:
                if (count > 0)
                    rig.controller.setSlotOn(col, static_cast<int>(rng() % static_cast<unsigned>(count)), rng() % 2 == 0);
                break;
            }
            ++ops;
            rig.controller.pump(nowSeconds());
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
            rig.controller.pump(nowSeconds());
        }
        for (int w = 0; w < 2000 && rig.controller.isBusy(); ++w) {
            rig.controller.pump(nowSeconds());
            Sleep(1);
        }
        const bool settled = !rig.controller.isBusy();
        stop = true;
        audio.join();
        rig.controller.setAudioRunning(false);
        check(settled && broken.load() == 0 && rig.engine.badBlockCount() == 0, "動かしたまま足す・外す・並べ替える・ON/OFF を繰り返す",
              std::to_string(ops) + " 回の操作、" + std::to_string(blocks.load()) + " ブロック");
    }
}

// --- 4. 保存と復旧 --------------------------------------------------------------
int crashLoadChild(const juce::File& folder)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    EngineRig rig(folder);
    rig.controller.marker().markRunning();
    rig.controller.load(MixerController::LoadMode::Load);
    rig.controller.marker().markCleanExit();
    return 0;
}

// セーブデータ（仕様書 11.1）
// 音を流すだけで中身が動く VST（仕様書 11.1）。配信ではノイズを追うモードを使うのが普通
void testSelfChanging()
{
    std::printf("[自分で動く VST]\n");
    const auto move = describe("UnlTestMove");
    const auto fx = describe("UnlTestFx");
    const auto findParam = [](VstSlot& slot, const char* name) -> juce::AudioProcessorParameter* {
        for (auto* p : slot.instance()->getParameters())
            if (p->getName(32) == name)
                return p;
        return nullptr;
    };

    const auto folder = makeFolder("self-changing");
    EngineRig rig(folder);
    auto& c = rig.controller;
    int saves = 0;
    const auto run = [&](double seconds) {
        const int blocks = static_cast<int>(seconds * kRate / kBlock);
        for (int b = 0; b < blocks; ++b) {
            const bool wasDirty = c.isDirty();
            rig.runBlocks(1);
            saves += wasDirty && !c.isDirty() ? 1 : 0;
            if (b % 20 == 0)
                juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        }
    };

    addWithConfig(rig, Column::Voice, move, "adaptive=1");
    addWithConfig(rig, Column::Voice, move, "meter=1");
    addWithConfig(rig, Column::Voice, fx, "gain=1");
    rig.start();
    rig.settle();
    run(MixerController::kVstSettleSeconds + 0.5);
    check(c.saveAs("adaptive") && !c.isSaveModified(), "保存できる");
    run(2.0);
    auto adaptive = c.slots(Column::Voice)[0];
    auto meter = c.slots(Column::Voice)[1];
    auto plain = c.slots(Column::Voice)[2];

    const auto before = adaptive->currentState();
    saves = 0;
    run(30.0);
    check(before != adaptive->currentState(), "試験の前提：音を流すと中身が動く");
    check(findParam(*adaptive, "Threshold") != nullptr && findParam(*meter, "Meter") != nullptr, "試験の前提：つまみが見える");
    check(saves == 0, "窓を閉じたままなら自動保存しない", std::to_string(saves) + " 回");
    c.refreshSaves();
    check(!c.isSaveModified(), "触らなければ保存の直後も後も ＊ が付かない");
    check(adaptive->selfChanging(), "自分で動く VST だと分かる");
    check(!meter->selfChanging() && !plain->selfChanging(), "中身が動かない VST は別に扱う");

    // 窓を開いただけ
    adaptive->windowOpened();
    saves = 0;
    run(35.0);
    check(saves >= 1 && saves <= 4, "窓を開いて知らせが続いても毎秒は保存しない", std::to_string(saves) + " 回");
    c.refreshSaves();
    check(!c.isSaveModified(), "窓を開いただけでは ＊ が付かない");

    // 窓で変えた
    auto* reduction = findParam(*adaptive, "Reduction");
    const float was = reduction->getValue();
    reduction->setValueNotifyingHost(0.25f);
    run(1.0);
    c.refreshSaves();
    check(c.isSaveModified(), "窓でつまみを変えると ＊ が付く");
    reduction->setValueNotifyingHost(was);
    run(1.0);
    c.refreshSaves();
    check(!c.isSaveModified(), "元の値に戻すと ＊ が消える");
    reduction->setValueNotifyingHost(0.75f);
    run(1.0);
    adaptive->windowClosed();
    run(5.0);
    c.refreshSaves();
    check(c.isSaveModified(), "窓を閉じても変更は残って ＊ も残る");
    check(c.saveCurrent() && !c.isSaveModified(), "上書きすると ＊ が消える");

    // 窓を開いたまま保存しても、自分で動く分で ＊ が付かない
    adaptive->windowOpened();
    check(c.saveCurrent(), "窓を開いたまま保存できる");
    run(5.0);
    c.refreshSaves();
    check(!c.isSaveModified(), "窓を開いたまま保存しても ＊ が付かない");
    adaptive->windowClosed();

    // メーターの知らせだけなら ＊ は付かない
    meter->windowOpened();
    run(25.0);
    c.refreshSaves();
    check(!c.isSaveModified(), "メーターが動くだけでは ＊ が付かない");
    meter->windowClosed();

    // 普通の VST は中身の全部で比べる
    plain->windowOpened();
    {
        const auto other = stateWith(rig.host, fx, "gain=0.75");
        plain->instance()->setStateInformation(other.getData(), static_cast<int>(other.getSize()));
    }
    c.refreshSaves();
    check(c.isSaveModified(), "つまみのない変更も普通の VST なら ＊ が付く");
    plain->windowClosed();
    check(c.saveCurrent() && !c.isSaveModified(), "もう一度上書きできる");

    // 並べ替えて戻す・外して同じものを足す
    c.moveSlot(Column::Voice, 0, 1);
    rig.settle();
    c.refreshSaves();
    check(c.isSaveModified(), "並べ替えると ＊ が付く");
    c.moveSlot(Column::Voice, 0, 1);
    rig.settle();
    c.refreshSaves();
    check(!c.isSaveModified(), "並びを戻すと ＊ が消える");
    c.removeSlot(Column::Voice, 2);
    rig.settle();
    addWithConfig(rig, Column::Voice, fx, "gain=0.5");
    rig.settle();
    c.refreshSaves();
    check(c.isSaveModified(), "外して同じ VST を足すと ＊ が付く");

    // 切り替えて戻しても自分で動く分は ＊ にならない。つまみの値も戻る
    check(c.switchSave("adaptive"), "切り替えられる");
    rig.settle();
    run(MixerController::kVstSettleSeconds + 0.5);
    c.refreshSaves();
    check(!c.isSaveModified(), "切り替えた後も ＊ が付かない");
    run(20.0);
    c.refreshSaves();
    check(!c.isSaveModified(), "音を流し続けても ＊ が付かない");
    auto* restored = findParam(*c.slots(Column::Voice)[0], "Reduction");
    check(restored != nullptr && std::abs(restored->getValue() - 0.75f) < 1.0e-3f, "窓で変えて上書きしたつまみが戻る");

    check(c.save(), "自動保存できる");
    c.setAudioRunning(false);

    // メーターだけが動く VST は、窓を開いていても同じものを書き直さない
    {
        const auto meterFolder = makeFolder("meter-only");
        EngineRig meterRig(meterFolder);
        auto& mc = meterRig.controller;
        addWithConfig(meterRig, Column::Master, move, "meter=1");
        meterRig.start();
        meterRig.settle();
        const auto advance = [&](double seconds) {
            const int blocks = static_cast<int>(seconds * kRate / kBlock);
            for (int b = 0; b < blocks; ++b) {
                meterRig.runBlocks(1);
                if (b % 20 == 0)
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
            }
        };
        advance(MixerController::kVstSettleSeconds + 2.0);
        mc.slots(Column::Master)[0]->windowOpened();
        advance(2.0);
        check(mc.save(), "メーターだけの VST で保存できる");
        const auto stamp = mc.sessionFile().getLastModificationTime();
        const auto backupStamp = mc.backupFile().getLastModificationTime();
        juce::Thread::sleep(20);
        advance(25.0);
        check(mc.sessionFile().getLastModificationTime() == stamp, "中身が同じなら書き直さない");
        check(mc.backupFile().getLastModificationTime() == backupStamp, "1 つ前の保存も残る");
        mc.slots(Column::Master)[0]->windowClosed();
        mc.setAudioRunning(false);
    }
}

void testSaves()
{
    std::printf("[セーブデータ]\n");
    const auto fx = describe("UnlTestFx");
    const auto byp = describe("UnlTestByp");
    const auto folder = makeFolder("saves");
    const auto utaName = juce::String::fromUTF8("歌枠");
    const auto zatsuName = juce::String::fromUTF8("雑談");

    juce::MemoryBlock stateA;
    {
        EngineRig rig(folder);
        auto& c = rig.controller;
        auto& params = rig.engine.params;
        // 読み込みの後の基準が決まるまで音を進める（kVstSettleSeconds）
        const auto settleBaseline = [&] { rig.runBlocks(static_cast<int>((MixerController::kVstSettleSeconds + 0.2) * kRate / kBlock)); };

        c.load(MixerController::LoadMode::Load);   // 本体と同じく、起動で読み込む（まだ何もない）
        check(c.currentSave().isEmpty() && c.saveNames().isEmpty() && !c.isSaveModified(), "最初は何も開いていない");

        // 歌枠：声に 1 本、マスターに 1 本
        addWithConfig(rig, Column::Voice, byp, "gain=0.5");
        addWithConfig(rig, Column::Master, fx, "gain=0.25");
        params.voiceFader.store(0.5f);
        params.send.store(0.125f);
        params.monitorOn[OkePre].store(true);
        params.monitorGain[OkePre].store(0.25f);
        params.eqOn.store(true);
        rig.start();
        rig.settle();
        check(c.saveAs(utaName) && c.saveFile(utaName).existsAsFile(), "名前を付けて保存できる");
        check(c.currentSave() == utaName && !c.isSaveModified(), "保存したものを開いた形になる");
        stateA = c.slots(Column::Master)[0]->currentState();

        // 雑談：並びも音量も違う
        c.removeSlot(Column::Voice, 0);
        rig.settle();
        addWithConfig(rig, Column::Oke, fx, "gain=1;latency=48");
        rig.settle();
        params.voiceFader.store(1.0f);
        params.send.store(0.5f);
        params.monitorOn[OkePre].store(false);
        params.monitorGain[OkePre].store(1.0f);
        params.eqOn.store(false);
        check(c.isSaveModified(), "変えると ＊ が付く");
        check(c.saveAs(zatsuName) && !c.isSaveModified() && c.currentSave() == zatsuName, "別の名前で保存できる");
        check(c.saveNames().size() == 2, "一覧に 2 つ出る", c.saveNames().joinIntoString(" ").toStdString());

        // 切り替えないものを動かしておく
        params.voiceMute.store(true);
        params.okeMute.store(true);
        params.headphones.store(0.125f);
        params.measuredK.store(77);

        check(c.switchSave(utaName), "切り替えられる");
        const bool settled = rig.settle();
        check(settled && c.currentSave() == utaName, "全部のトラックの入れ替えが終わる");
        check(c.slots(Column::Voice).size() == 1 && c.slots(Column::Oke).empty() && c.slots(Column::Master).size() == 1, "VST の並びが戻る");
        check(c.slots(Column::Voice)[0]->description.name == "UnlTestByp" && c.slots(Column::Voice)[0]->isProcessing(), "読み込まれて動いている");
        check(c.slots(Column::Master)[0]->currentState() == stateA, "VST の中身が戻る");
        check(std::abs(params.voiceFader.load() - 0.5f) < 1e-6f && std::abs(params.send.load() - 0.125f) < 1e-6f, "音量が戻る");
        check(params.monitorOn[OkePre].load() && std::abs(params.monitorGain[OkePre].load() - 0.25f) < 1e-6f && params.eqOn.load(), "モニターと内蔵 EQ が戻る");
        check(params.voiceMute.load() && params.okeMute.load(), "ミュートはこの係だけでは変えない（全ミュートを知っている画面の側が入れる・仕様書 2.128）");
        {
            const auto m = c.takeSwitchMutes();
            check(m.has_value() && !m->voice[0] && !m->oke && !c.takeSwitchMutes().has_value(), "切り替えた先のミュートを一度だけ受け取れる（仕様書 2.128）");
        }
        check(std::abs(params.headphones.load() - 0.125f) < 1e-6f, "ヘッドホン全体の音量は切り替えで変わらない");
        check(params.measuredK.load() == 77, "遅延の測定値は切り替えで変わらない");
        check(!c.isSaveModified(), "切り替えた直後は ＊ が付かない");
        settleBaseline();
        c.refreshSaves();
        check(!c.isSaveModified(), "落ち着いた後も ＊ が付かない");

        // 「＊」の決まり
        params.voiceMute.store(false);
        params.okeMute.store(false);
        params.headphones.store(0.5f);
        check(!c.isSaveModified(), "切り替えないものを変えても ＊ は付かない");
        params.voiceFader.store(0.75f);
        check(c.isSaveModified(), "音量を変えると ＊ が付く");
        params.voiceFader.store(0.5f);
        check(!c.isSaveModified(), "元の値に戻すと ＊ が消える");
        c.setSlotOn(Column::Voice, 0, false);
        c.refreshSaves();
        check(c.isSaveModified(), "VST の ON/OFF を変えると ＊ が付く");
        c.setSlotOn(Column::Voice, 0, true);
        c.refreshSaves();
        check(!c.isSaveModified(), "ON/OFF を戻すと ＊ が消える");
        c.slots(Column::Master)[0]->windowOpened();
        {
            const auto other = stateWith(rig.host, fx, "gain=0.75");
            c.slots(Column::Master)[0]->instance()->setStateInformation(other.getData(), static_cast<int>(other.getSize()));
        }
        c.refreshSaves();
        check(c.isSaveModified(), "VST の中身を変えると ＊ が付く");
        c.slots(Column::Master)[0]->windowClosed();
        c.refreshSaves();
        check(c.isSaveModified(), "窓を閉じても ＊ は残る");
        rig.settle();
        check(c.saveCurrent() && !c.isSaveModified(), "上書きすると ＊ が消える");
        stateA = c.slots(Column::Master)[0]->currentState();

        // 上書きが効いている
        c.switchSave(zatsuName);
        rig.settle();
        check(c.slots(Column::Voice).empty() && c.slots(Column::Oke).size() == 1 && c.slots(Column::Oke)[0]->latencySamples() == 48, "もう一方へ切り替えられる");
        c.switchSave(utaName);
        rig.settle();
        check(c.slots(Column::Master)[0]->currentState() == stateA, "上書きした中身で戻る");
        settleBaseline();
        check(c.save(), "自動保存できる");
        rig.controller.setAudioRunning(false);
    }

    // 閉じて開く
    {
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Load);
        check(rig.controller.currentSave() == utaName && !rig.controller.isSaveModified(), "開いていたものを覚えている");
        rig.engine.params.voiceFader.store(0.25f);
        check(rig.controller.save(), "変更のあるまま自動保存する");
    }
    {
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Load);
        check(rig.controller.currentSave() == utaName && rig.controller.isSaveModified() && std::abs(rig.engine.params.voiceFader.load() - 0.25f) < 1e-6f, "閉じて開いても今の状態と ＊ が残る");

        // 名前の変更と削除
        const auto newName = juce::String::fromUTF8("本番");
        check(rig.controller.renameSave(newName) && rig.controller.currentSave() == newName && rig.controller.saveFile(newName).existsAsFile() && !rig.controller.saveFile(utaName).existsAsFile(), "名前を変えられる");
        check(rig.controller.saveNames().contains(newName) && !rig.controller.saveNames().contains(utaName), "一覧の名前も変わる");
        const auto rows = rig.controller.slots(Column::Voice).size();
        check(rig.controller.deleteSave() && rig.controller.currentSave().isEmpty() && !rig.controller.saveFile(newName).existsAsFile(), "削除できる");
        check(rig.controller.isSaveModified() && rig.controller.slots(Column::Voice).size() == rows, "削除しても今の音は変わらず ＊ が付く");
    }

    // 消えたセーブデータを開いていた
    {
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Safe);
        rig.controller.saveAs(utaName);
        rig.controller.save();
        rig.controller.saveFile(utaName).deleteFile();
        EngineRig rig2(folder);
        rig2.controller.load(MixerController::LoadMode::Safe);
        check(rig2.controller.currentSave().isEmpty() && rig2.controller.isSaveModified(), "消えていたら「名前なし ＊」で開く");
    }

    // 読めない・VST がない
    {
        const auto f = makeFolder("saves-broken");
        EngineRig rig(f);
        auto& c = rig.controller;
        addWithConfig(rig, Column::Voice, byp, "gain=1");
        rig.start();
        rig.settle();
        const auto good = juce::String::fromUTF8("元");
        c.saveAs(good);

        c.saveFile("broken").replaceWithText("<broken");
        check(!c.switchSave("broken") && !c.switchSave("nothing"), "読めなければ失敗を返す");
        check(c.currentSave() == good && c.slots(Column::Voice).size() == 1 && c.slots(Column::Voice)[0]->isProcessing(), "読めなければ今の音のまま");

        auto xml = juce::XmlDocument::parse(c.saveFile(good));
        bool edited = false;
        if (xml != nullptr)
            for (auto* col : xml->getChildWithTagNameIterator("COLUMN"))
                for (auto* slot : col->getChildWithTagNameIterator("SLOT"))
                    if (auto* d = slot->getFirstChildElement()) {
                        d->setAttribute("file", "Z:\\missing\\Missing.vst3");
                        edited = true;
                    }
        check(edited && xml->writeTo(c.saveFile("missing")), "試験の前提：VST がないセーブデータ");
        check(c.switchSave("missing") && rig.settle(), "VST がなくても切り替えられて止まらない");
        check(c.slots(Column::Voice).size() == 1 && c.slots(Column::Voice)[0]->status == VstSlot::Status::LoadFailed, "その行を「読み込めませんでした」にする", c.slots(Column::Voice)[0]->failReason.toStdString());
        rig.runBlocks(100);
        check(rig.engine.badBlockCount() == 0, "音は止まらない");
        check(c.switchSave(good) && rig.settle() && c.slots(Column::Voice)[0]->isProcessing(), "元へ戻せる");
        rig.controller.setAudioRunning(false);
    }

    // 音の切れ（仕様書 6.3）
    {
        const auto f = makeFolder("saves-cut");
        EngineRig rig(f);
        auto& c = rig.controller;
        addWithConfig(rig, Column::Voice, byp, "gain=1");
        rig.start();
        rig.settle();
        c.saveAs("a");
        c.removeSlot(Column::Voice, 0);
        rig.settle();
        addWithConfig(rig, Column::Master, byp, "gain=1");
        rig.settle();
        c.saveAs("b");

        Io mic(kBlock);
        std::fill(mic.l.begin(), mic.l.end(), 0.25f);
        std::fill(mic.r.begin(), mic.r.end(), 0.25f);
        int silent = 0, longest = 0;
        const auto run = [&](int blocks) {
            for (int b = 0; b < blocks; ++b) {
                std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
                std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
                rig.block(mic.l.data(), mic.r.data());
                const float* m = rig.engine.tap(MasterOut)[0];
                for (int i = 0; i < kBlock; ++i) {
                    silent = std::abs(m[i]) < 1e-3f ? silent + 1 : 0;
                    longest = std::max(longest, silent);
                }
                c.pump(rig.time);
            }
        };
        run(100);
        longest = 0;
        check(c.switchSave("a"), "声を流したまま切り替える");
        run(200);
        const double ms = longest * 1000.0 / kRate;
        const float* m = rig.engine.tap(MasterOut)[0];
        check(ms > 0.0 && ms < 60.0, "音の切れが 6.3 の時間に収まる", juce::String(ms, 1).toStdString() + " ms");
        check(std::abs(m[kBlock - 1] - 0.25f) < 0.01f, "切り替えの後は音が戻る", num(m[kBlock - 1]));
        rig.controller.setAudioRunning(false);
    }
}

// v0.15 の作り直し：サイドチェイン・センド・左右別・古い保存の読み替え
void testRedesign()
{
    std::printf("[サイドチェイン（仕様書 9.5）]\n");
    const auto fx = describe("UnlTestFx");
    const auto side = describe("UnlTestSide");
    const auto sideOff = describe("UnlTestSideOff");
    Io mic(kBlock);
    const auto runMic = [&](EngineRig& rig, float value, int blocks) {
        std::fill(mic.l.begin(), mic.l.end(), value);
        std::fill(mic.r.begin(), mic.r.end(), value);
        for (int b = 0; b < blocks; ++b) {
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            rig.block(mic.l.data(), mic.r.data());
            rig.controller.pump(rig.time);
        }
    };
    const auto master = [](EngineRig& rig) { return rig.engine.tap(MasterOut)[0][kBlock - 1]; };
    {
        const auto folder = makeFolder("sidechain");
        {
            EngineRig rig(folder);
            addWithConfig(rig, Column::Master, side, "key=1");
            addWithConfig(rig, Column::Master, sideOff, "key=1");
            addWithConfig(rig, Column::Voice, fx, "gain=1");
            auto& p = rig.engine.params;
            p.sendAmount[0][0].store(0.0f);
            const auto on = rig.controller.slots(Column::Master)[0];
            const auto off = rig.controller.slots(Column::Master)[1];
            check(!rig.controller.slots(Column::Voice)[0]->hasSideInput(), "入力のない VST には欄を出さない");
            check(on->hasSideInput() && on->sideActive(), "入力が最初から有効な VST");
            check(off->hasSideInput() && !off->sideActive(), "入力が最初は無効の VST");
            check(!rig.controller.slotKeyNeedsReload(Column::Master, 0, KeyVoicePost), "有効な VST は読み込み直さない");
            check(rig.controller.slotKeyNeedsReload(Column::Master, 1, KeyVoicePost), "無効の VST は読み込み直す");
            check(!rig.controller.slotKeyNeedsReload(Column::Master, 1, KeyNone), "「なし」では読み込み直さない");

            rig.start();
            runMic(rig, 0.25f, 40);
            check(std::abs(master(rig) - 0.25f) < 1e-5f, "「なし」のときはコンプが反応しない（無音を渡す）", num(master(rig)));

            juce::String error;
            check(rig.controller.setSlotKey(Column::Master, 0, KeyVoicePost, error), "有効な VST に音を選べる");
            check(!rig.controller.isBusy(), "有効な VST は切れない");
            runMic(rig, 0.25f, 4);
            check(std::abs(master(rig) - 0.5f) < 1e-5f, "選んだ音が VST の入力に届く", num(master(rig)));

            const auto stateBefore = off->currentState();
            check(rig.controller.setSlotKey(Column::Master, 1, KeyVoicePost, error), "無効の VST も有効にできる", error.toStdString());
            const auto reloaded = rig.controller.slots(Column::Master)[1];
            check(reloaded.get() != off.get() && reloaded->sideActive(), "読み込み直して入力が有効になる");
            check(reloaded->currentState() == stateBefore, "読み込み直しても中身は同じ");
            check(rig.controller.isBusy(), "読み込み直すと 6.3 の手順で入れ替える");
            runMic(rig, 0.25f, 2);
            int cutBlocks = 0;
            while (rig.controller.isBusy() && cutBlocks < 4000) {
                runMic(rig, 0.25f, 1);
                ++cutBlocks;
            }
            check(cutBlocks * kBlock < kRate * 0.2, "切れる時間が 6.3 に収まる", std::to_string(cutBlocks * kBlock * 1000 / static_cast<int>(kRate)) + " ms");
            runMic(rig, 0.25f, 40);
            check(std::abs(master(rig) - 0.75f) < 1e-5f, "有効にした VST にも音が届く", num(master(rig)));

            check(rig.controller.setSlotKey(Column::Master, 1, KeyNone, error) && !rig.controller.isBusy(), "「なし」へ戻しても切れない");
            runMic(rig, 0.25f, 4);
            check(std::abs(master(rig) - 0.5f) < 1e-5f, "「なし」へ戻すと無音を渡す", num(master(rig)));
            check(rig.controller.slots(Column::Master)[1]->sideActive(), "入力は有効のまま");

            check(rig.controller.setSlotKey(Column::Master, 1, KeyOke, error), "PC の音も選べる");
            rig.controller.addSend();   // 最初はセンドがないので、選ぶ先を足す
            rig.controller.setSlotKey(Column::Master, 0, KeySend1, error);
            rig.controller.setAudioRunning(false);
            check(rig.controller.save(), "保存できる");
        }
        {
            EngineRig rig(folder);
            const auto report = rig.controller.load(MixerController::LoadMode::Load);
            check(report.ok && report.loaded == 3, "読み戻せる", std::to_string(report.loaded));
            const auto second = rig.controller.slots(Column::Master)[1];
            check(second->keySource.load() == KeyOke && second->sideActive(), "選んだ音と、有効にした入力が戻る");
            check(rig.controller.slots(Column::Master)[0]->keySource.load() == KeySend1, "センドの選択も戻る");
            // センドを外すと、それを選んでいた行は「なし」に戻る
            rig.controller.removeSend(0);
            check(rig.controller.slots(Column::Master)[0]->keySource.load() == KeyNone, "センドを外すと「なし」に戻る");
        }
        {
            // 入力のない VST に音を選ぼうとしても壊れない
            EngineRig rig(makeFolder("sidechain2"));
            addWithConfig(rig, Column::Voice, fx, "gain=1");
            juce::String error;
            check(!rig.controller.setSlotKey(Column::Voice, 0, KeyOke, error) && error.isNotEmpty(), "入力のない VST には選べない", error.toStdString());
            check(rig.controller.slots(Column::Voice)[0]->keySource.load() == KeyNone, "今の VST のまま続ける");
        }
        {
            // 無いトラックを聞かせる行は、読むときに「なし」にする（仕様書 2.146 の 15）。前の版や手で直したセーブデータに残っていると、
            // 後で同じ番号にトラックを足したときに、選んでいない音を VST に聞かせた
            const auto folder = makeFolder("sidechain3");
            {
                EngineRig rig(folder);
                addWithConfig(rig, Column::Master, side, "key=1");
                rig.start();
                rig.controller.addSend();
                juce::String error;
                check(rig.controller.setSlotKey(Column::Master, 0, KeySend1, error), "2.146 の 15 試験の前提：センドを聞かせる", error.toStdString());
                rig.controller.setAudioRunning(false);
                check(rig.controller.save(), "2.146 の 15 試験の前提：保存できる");
            }
            // セーブデータからトラックだけを消す（前の版や手で直したファイルの形）
            const auto file = folder.getChildFile("session.xml");
            auto xml = juce::parseXML(file);
            if (xml != nullptr)
                if (auto* sends = xml->getChildByName("SENDS"))
                    sends->deleteAllChildElementsWithTagName("SEND");
            check(xml != nullptr && xml->writeTo(file), "2.146 の 15 試験の前提：トラックのないファイル");
            {
                EngineRig rig(folder);
                const auto report = rig.controller.load(MixerController::LoadMode::Load);
                check(report.ok && !rig.controller.slots(Column::Master).empty(), "2.146 の 15 試験の前提：読める");
                if (!rig.controller.slots(Column::Master).empty()) {
                    const auto slot = rig.controller.slots(Column::Master)[0];
                    check(slot->keySource.load() == KeyNone, "2.146 の 15 無いトラックを聞かせる行は、読むときに「なし」になる", std::to_string(slot->keySource.load()));
                    rig.controller.addSend();
                    check(rig.controller.slots(Column::Master)[0]->keySource.load() == KeyNone, "2.146 の 15 後でトラックを足しても、選んでいない VST に聞かせない",
                          std::to_string(rig.controller.slots(Column::Master)[0]->keySource.load()));
                    // 足すときに外す直しそのものを見る（最終チェック 1 回目の H4）。無い 2 本目を直に指してから 2 本目を足す
                    rig.controller.slots(Column::Master)[0]->keySource.store(KeySend1 + 1);
                    rig.controller.addSend();
                    check(rig.controller.slots(Column::Master)[0]->keySource.load() == KeyNone, "2.146 の 15 トラックを足すときに、その番号を指していた行を外す",
                          std::to_string(rig.controller.slots(Column::Master)[0]->keySource.load()));
                }
            }
        }
    }

    std::printf("[センド（仕様書 5.6）]\n");
    {
        // 列の並びと、内蔵リバーブ・内蔵リミッターの ON/OFF は保存に残る（2026-11-06 ゆるいこ）
        const auto folder = makeFolder("order");
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            const int a = c.addSlot(SlotSend);
            const int b = c.addSlot(SlotPad);
            const int d = c.addSlot(SlotInput);
            check(c.slotOrder() == std::vector<int>({a, b, d}), "足した順に並ぶ");
            c.moveSlotColumn(d, 0);
            check(c.slotOrder() == std::vector<int>({d, a, b}), "好きな位置へ動かせる");
            c.moveSlotColumn(a, 99);
            check(c.slotOrder() == std::vector<int>({d, b, a}), "端を超えても端に収まる");
            auto& fx = p.stripFx[static_cast<size_t>(stripFxOfSlot(d))];
            fx.reverbOn.store(true);
            fx.reverbAmount.store(0.3f);
            fx.limiterOn.store(true);
            c.setAudioRunning(false);
            check(c.save(), "保存できる");
        }
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            check(c.load(MixerController::LoadMode::Load).ok, "読める");
            check(c.slotOrder() == std::vector<int>({2, 1, 0}), "並びが保存から戻る");
            const auto& fx = p.stripFx[static_cast<size_t>(stripFxOfSlot(2))];
            // 別の入力の内蔵リバーブは 2.142 でなくしたので、ON で保存しても OFF で読む。強さと内蔵リミッターは戻る
            check(!fx.reverbOn.load() && fx.limiterOn.load() && fx.reverbAmount.load() == 0.3f, "内蔵リミッターも戻る。別の入力の内蔵リバーブは OFF で読む（2.142）");
            check(!p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.load() && !p.stripFx[static_cast<size_t>(stripFxOfSlot(1))].limiterOn.load(), "ほかの足したトラックは OFF のまま");
            check(p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.load(), "声の内蔵リミッターは最初の ON のまま戻る（仕様書 2.97）");
        }
    }
    {
        // 仕様書レビューで直したところ：R36 ミュート・R37 機材の番号・R35 壊れた値
        const auto folder = makeFolder("review");
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            p.voiceMutes[0].store(true);
            c.setVoiceSplit(true);
            check(p.voiceMutes[1].load(), "ミュート中に左右別にすると右もミュートのまま");
            p.voiceMutes[0].store(false);
            c.setVoiceSplit(false);
            check(p.voiceMutes[0].load() && !p.voiceMutes[1].load(), "右だけミュートで「1 つ」に戻すとミュートのまま");
            p.voiceMutes[0].store(false);

            const int input = c.addSlot(SlotInput);
            c.setSlotInputAsio(input, 3, true, "Device A");
            check(MixerController::slotInputFits(c.send(input), "Device A"), "選んだ機材なら番号を使う");
            check(!MixerController::slotInputFits(c.send(input), "Device B"), "別の機材では番号を使わない");
            c.setAudioRunning(false);
            check(c.save(), "保存できる");
        }
        const auto file = folder.getChildFile("session.xml");
        auto xml = juce::XmlDocument::parse(file);
        check(xml != nullptr, "試験の前提：自動保存を読める");
        if (xml != nullptr) {
            auto* params = xml->getChildByName("PARAMS");
            params->setAttribute("voiceFader", 1e30);
            params->setAttribute("masterFader", -5.0);
            params->setAttribute("panL", 50.0);
            params->setAttribute("fxHighPass0", 99999.0);
            params->setAttribute("fxReverb0", 7.0);
            file.replaceWithText(xml->toString());
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            check(c.load(MixerController::LoadMode::Load).ok, "壊れた値が混ざっていても読める");
            check(p.voiceFader.load() == 2.0f, "大きすぎる音量は +6 dB に収める", std::to_string(p.voiceFader.load()));
            check(p.masterFader.load() == 0.0f, "負の音量は 0 に収める");
            check(p.pan[0].load() == 1.0f, "パンを範囲に収める");
            check(p.stripFx[0].highPassHz.load() == 150.0f && p.stripFx[0].reverbAmount.load() == 1.0f, "つまみの値を範囲に収める");
            const auto list = c.send(0);
            check(list.exists && list.kind == SlotInput && list.asioDriver == "Device A" && list.asioChannel == 3 && list.asioStereo, "入力のトラックの機材も保存から戻る");
        }
    }
    {
        // 足したセンドは VST を挿すだけで音が出る（2026-11-06 ゆるいこの報告：エコーを入れても出なくなっていた）
        const float minus12 = 0.25118864f;
        {
            EngineRig rig(makeFolder("send-defaults"));
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            const int pad = c.addSlot(SlotPad);
            const int input = c.addSlot(SlotInput);
            const int send = c.addSlot(SlotSend);
            const auto sendIndex = static_cast<size_t>(send);
            const auto point = sendReturnPoint(send);
            check(p.sendAmount[0][sendIndex].load() == minus12, "足したセンドへ声から −12 dB で送る");
            check(p.sendAmount[1][sendIndex].load() == 0.0f, "左右別でなければ右は使わない");
            check(p.monitorOn[point].load(), "足したセンドのモニターの行は点灯");
            check(p.sendAmount[0][static_cast<size_t>(pad)].load() == 0.0f && p.sendAmount[0][static_cast<size_t>(input)].load() == 0.0f, "ポン出しと入力のトラックへは声を送らない");
            addWithConfig(rig, sendColumn(send), fx, "gain=1");
            p.monitorOn[VoicePre].store(false);
            p.monitorOn[VoicePost].store(false);
            rig.start();
            runMic(rig, 0.25f, 40);
            const float wet = 0.25f * minus12;
            check(std::abs(rig.engine.tap(point)[0][kBlock - 1] - wet) < 1e-5f, "VST を挿すだけでセンドから音が出る", num(rig.engine.tap(point)[0][kBlock - 1]));
            check(std::abs(master(rig) - (0.25f + wet)) < 1e-5f, "マスターへ出る", num(master(rig)));
            check(std::abs(rig.l.l[kBlock - 1] - wet * p.headphones.load()) < 1e-5f, "ヘッドホンへ出る", num(rig.l.l[kBlock - 1]));
            c.removeSend(send);
            check(p.sendAmount[0][sendIndex].load() == 0.0f && !p.monitorOn[point].load(), "外すと送らず、行も消える");
        }
        {
            EngineRig rig(makeFolder("send-defaults-split"));
            auto& c = rig.controller;
            c.setVoiceSplit(true);
            const auto sendIndex = static_cast<size_t>(c.addSlot(SlotSend));
            check(rig.engine.params.sendAmount[0][sendIndex].load() == minus12 && rig.engine.params.sendAmount[1][sendIndex].load() == minus12, "左右別なら左右とも −12 dB で送る");
        }
        {
            // センドの送る元（仕様書 2.28）。ボタンで ON にした列にだけ行が出て、OFF の元からは送らない
            const auto folder = makeFolder("send-sources");
            int input = -1, send = -1, windows = -1;
            {
                EngineRig rig(folder);
                auto& c = rig.controller;
                auto& p = rig.engine.params;
                input = c.addSlot(SlotInput);
                windows = c.addSlot(SlotInput);
                send = c.addSlot(SlotSend);
                const auto k = static_cast<size_t>(send);
                const auto i = static_cast<size_t>(input);
                check(c.send(send).fromVoice && !c.send(send).fromSlot[i], "足したセンドは声だけが送る元");
                check(p.inputSendAmount[i][k].load() == 0.0f, "入力のトラックからは送らない");
                c.setSendSource(send, input, true);
                check(c.send(send).fromSlot[i] && p.inputSendAmount[i][k].load() == minus12, "入力を ON にすると −12 dB で送る");
                p.inputSendAmount[i][k].store(0.5f);
                c.setSendSource(send, input, false);
                check(!c.send(send).fromSlot[i] && p.inputSendAmount[i][k].load() == 0.0f, "OFF にすると送らない");
                c.setSendSource(send, input, true);
                check(p.inputSendAmount[i][k].load() == 0.5f, "ON に戻すと前の量から始める", num(p.inputSendAmount[i][k].load()));
                c.setSendSource(send, -1, false);
                check(!c.send(send).fromVoice && p.sendAmount[0][k].load() == 0.0f, "声を OFF にすると声から送らない");
                c.setSendSource(send, -1, true);
                check(c.send(send).fromVoice && p.sendAmount[0][k].load() == minus12, "声を ON に戻すと前の量（−12 dB）から");
                c.setSendSource(send, -1, false);
                c.setSendSource(send, send, true);
                c.setSendSource(send, 5, true);
                check(!c.send(send).fromSlot[static_cast<size_t>(send)] && !c.send(send).fromSlot[5], "センド自身やないトラックは送る元にできない");
                // 列のミュートと内蔵リバーブのキーもセーブデータに残る（仕様書 2.30）
                c.setSlotKey(input, 0, MOD_CONTROL | MOD_ALT, 'J');
                c.setSlotKey(input, 1, MOD_CONTROL, VK_F5);
                c.setSlotKey(send, 0, MOD_ALT, VK_F6);
                c.setAudioRunning(false);
                check(c.save(), "保存できる");
            }
            {
                EngineRig rig(folder);
                auto& c = rig.controller;
                auto& p = rig.engine.params;
                check(c.load(MixerController::LoadMode::Load).ok, "読める");
                const auto k = static_cast<size_t>(send);
                const auto i = static_cast<size_t>(input);
                check(!c.send(send).fromVoice && c.send(send).fromSlot[i] && p.inputSendAmount[i][k].load() == 0.5f, "送る元と量が保存から戻る");
                check(p.sendAmount[0][k].load() == 0.0f, "OFF の声からは送らないまま");
                c.setSendSource(send, -1, true);
                check(p.sendAmount[0][k].load() == minus12, "OFF の間に覚えた量も保存から戻る", num(p.sendAmount[0][k].load()));
                check(c.send(input).muteKey.key == 'J' && c.send(input).muteKey.modifiers == (MOD_CONTROL | MOD_ALT), "入力のトラックのミュートのキーが戻る");
                check(c.send(input).reverbKey.key == VK_F5 && c.send(send).muteKey.key == VK_F6, "内蔵リバーブのキーとセンドのミュートのキーが戻る");
                c.removeSend(input);
                check(!c.send(send).fromSlot[i], "入力のトラックを外すと、そのボタンも消える");
            }
            {
                // 0.28 までのセーブデータには送る元がない。送る量が −∞ 以外の元を ON として読む
                auto xml = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
                check(xml != nullptr, "試験の前提：保存を読める");
                if (xml != nullptr) {
                    if (auto* list = xml->getChildByName("SENDS"))
                        for (auto* x : list->getChildWithTagNameIterator("SEND")) {
                            x->removeAttribute("fromVoice");
                            x->removeAttribute("fromSlots");
                        }
                    auto* params = xml->getChildByName("PARAMS");
                    params->setAttribute(send == 0 ? "send" : "sendL" + juce::String(send), 0.3);
                    params->setAttribute("inSend" + juce::String(input) + "_" + juce::String(send), 0.0);
                    params->setAttribute("inSend" + juce::String(windows) + "_" + juce::String(send), 0.2);
                    folder.getChildFile("session.xml").replaceWithText(xml->toString());
                    EngineRig rig(folder);
                    auto& c = rig.controller;
                    check(c.load(MixerController::LoadMode::Load).ok, "0.28 の形も読める");
                    check(c.send(send).fromVoice && !c.send(send).fromSlot[static_cast<size_t>(input)], "送る量のある声は ON、−∞ の入力は OFF で読む");
                    check(c.send(send).fromSlot[static_cast<size_t>(windows)], "送る量のある入力のトラックは ON で読む");
                }
            }
        }
    }
    {
        // 列の名前は種類ごとに数える（2026-11-05 ゆるいこの報告：ポン出しの後のセンドが「センド 2」になっていた）
        EngineRig rig(makeFolder("slot-names"));
        auto& c = rig.controller;
        const auto ja = [](const char* text) { return juce::String::fromUTF8(text); };
        const int pad = c.addSlot(SlotPad);
        const int first = c.addSend();
        check(c.send(pad).name == ja("効果音 1"), "最初の効果音は「効果音 1」（2.88）", c.send(pad).name.toStdString());
        check(c.send(first).name == ja("センド 1"), "ポン出しの後の最初のセンドは「センド 1」", c.send(first).name.toStdString());
        const int input = c.addSlot(SlotInput);
        check(c.send(input).name == ja("別の入力 1"), "最初の入力は「別の入力 1」（仕様書 2.80）", c.send(input).name.toStdString());
        const int second = c.addSend();
        check(c.send(second).name == ja("センド 2"), "2 本目のセンドは「センド 2」", c.send(second).name.toStdString());
        c.removeSend(first);
        const int again = c.addSend();
        check(c.send(again).name == ja("センド 1"), "外した番号を次に使う", c.send(again).name.toStdString());
        c.renameSend(again, ja("リバーブ"));
        c.removeSend(second);
        const int third = c.addSend();
        check(c.send(third).name == ja("センド 1"), "名前を変えたトラックの番号は空いている", c.send(third).name.toStdString());
    }
    {
        // 同じ位置へ落としただけなら ＊ は付かない
        EngineRig rig(makeFolder("move-same"));
        auto& c = rig.controller;
        const int a = c.addSlot(SlotSend);
        c.addSlot(SlotPad);
        const int d = c.addSlot(SlotInput);
        c.removeSend(a);
        check(c.saveAs("x"), "試験の前提：保存できる");
        rig.settle();
        c.moveSlotColumn(d, 1);
        c.refreshSaves();
        check(!c.isSaveModified(), "同じ位置へ落としても ＊ は付かない");
        c.moveSlotColumn(d, 0);
        c.refreshSaves();
        check(c.isSaveModified(), "動かせば ＊ が付く");
    }
    {
        // 前の版の最初の名前は読むときに読み替える。自分で付けた名前は変えない（2026-11-06 ゆるいこ）
        const auto folder = makeFolder("old-send-names");
        const auto ja = [](const char* text) { return juce::String::fromUTF8(text); };
        EngineRig rig(folder);
        auto& c = rig.controller;
        c.addSend();
        c.addSend();
        c.addSend();
        c.renameSend(1, ja("ディレイ"));
        c.renameSend(2, ja("エコー用"));
        check(c.saveAs("old"), "試験の前提：保存できる");
        check(c.saveAs("other"), "試験の前提：別の名前で保存できる");
        const auto file = folder.getChildFile("saves").getChildFile("old.xml");
        auto xml = juce::XmlDocument::parse(file);
        check(xml != nullptr, "試験の前提：保存を読める");
        if (xml != nullptr) {
            if (auto* sends = xml->getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND"))
                    if (s->getIntAttribute("index") == 0)
                        s->setAttribute("name", ja("エコー 1"));
            xml->removeAttribute("bgmNamed");   // v0.29 までの形
            file.replaceWithText(xml->toString());
            check(c.switchSave("old"), "前のバージョンの名前の保存を開ける");
            rig.settle();
            check(c.send(0).name == ja("センド 1"), "前のバージョンの「エコー 1」は「センド 1」と読む", c.send(0).name.toStdString());
            check(c.send(1).name == ja("ディレイ") && c.send(2).name == ja("エコー用"), "自分で付けた名前は変えない", c.send(2).name.toStdString());
            check(!c.isSaveModified(), "読み替えただけでは ＊ が付かない");
        }
    }
    {
        const auto folder = makeFolder("sends");
        juce::String reverbName, delayName;
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            check(!c.send(0).exists && !c.send(1).exists, "新しく使い始める人はセンド 0 本");
            check(c.addSend() == 0 && c.send(0).exists, "1 本目を足せる");
            check(c.addSend() == 1 && c.addSend() == 2 && c.addSend() == 3 && c.addSend() == 4 && c.addSend() == 5, "6 本まで足せる");
            check(c.addSend() == -1, "7 本目は足せない");
            c.removeSend(5);
            c.removeSend(4);
            c.removeSend(3);
            c.removeSend(2);
            check(c.addSend() == 2 && c.addSend() == 3, "外した置き場を使い直せる");
            c.removeSend(1);
            check(!c.send(1).exists && c.addSend() == 1, "外した置き場を次に使う");
            c.renameSend(1, juce::String::fromUTF8("ディレイ"));
            delayName = c.send(1).name;
            reverbName = c.send(0).name;
            check(delayName == juce::String::fromUTF8("ディレイ"), "名前を変えられる");

            addWithConfig(rig, sendColumn(1), fx, "gain=0.5");
            p.sendAmount[0][0].store(0.0f);
            p.sendAmount[0][1].store(1.0f);
            p.sendReturn[1].store(0.5f);
            p.monitorOn[sendReturnPoint(1)].store(true);
            p.monitorGain[sendReturnPoint(1)].store(0.25f);
            rig.start();
            runMic(rig, 0.25f, 40);
            check(std::abs(rig.engine.tap(sendReturnPoint(1))[0][kBlock - 1] - 0.125f) < 1e-5f, "声から送った音が VST を通って戻る");
            check(std::abs(master(rig) - (0.25f + 0.0625f)) < 1e-5f, "戻す量を掛けてマスターへ", num(master(rig)));

            // 6 本目まで保存に入る（v0.24）
            check(c.addSend() == 4 && c.addSend() == 5, "5 本目と 6 本目を足す");
            c.renameSend(5, "six");
            addWithConfig(rig, sendColumn(5), fx, "gain=0.5");
            p.sendAmount[0][5].store(0.5f);
            p.monitorGain[sendReturnPoint(5)].store(0.5f);
            rig.settle();

            check(c.saveAs("a") && !c.isSaveModified(), "保存できる");
            rig.settle();
            c.renameSend(1, "x");
            c.refreshSaves();
            check(c.isSaveModified(), "名前を変えると ＊ が付く");
            c.renameSend(1, delayName);
            c.refreshSaves();
            check(!c.isSaveModified(), "元に戻すと消える");
            c.removeSend(3);
            rig.settle();
            c.refreshSaves();
            check(c.isSaveModified(), "本数を変えると ＊ が付く");
            c.addSend();
            check(c.saveCurrent(), "上書きできる");
            c.setFolded(MixerController::foldIdOfSend(1), true);
            c.refreshSaves();
            check(!c.isSaveModified(), "畳んでも ＊ は付かない");
            rig.controller.setAudioRunning(false);
            check(c.save(), "自動保存できる");
        }
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            c.load(MixerController::LoadMode::Load);
            check(c.send(0).exists && c.send(1).exists && c.send(1).name == delayName, "センドと名前が戻る");
            check(std::abs(p.sendAmount[0][1].load() - 1.0f) < 1e-6f && std::abs(p.sendReturn[1].load() - 0.5f) < 1e-6f, "送る量と戻す量が戻る");
            check(p.monitorOn[sendReturnPoint(1)].load() && std::abs(p.monitorGain[sendReturnPoint(1)].load() - 0.25f) < 1e-6f, "モニターのボタンと音量が戻る");
            check(c.slots(sendColumn(1)).size() == 1, "センドの VST が戻る");
            check(c.isFolded(MixerController::foldIdOfSend(1)), "畳んだ状態が戻る");
            check(c.send(5).exists && c.send(5).name == "six" && c.slots(sendColumn(5)).size() == 1, "6 本目と VST が戻る");
            check(std::abs(p.sendAmount[0][5].load() - 0.5f) < 1e-6f && p.monitorOn[sendReturnPoint(5)].load() && std::abs(p.monitorGain[sendReturnPoint(5)].load() - 0.5f) < 1e-6f, "6 本目の送る量とモニターが戻る");
            rig.start();

            // 別のセーブデータへ切り替えると、本数も切り替わる
            c.removeSend(1);
            c.removeSend(2);
            check(c.saveAs("b"), "別の形で保存できる");
            rig.settle();
            check(c.switchSave("a"), "切り替えられる");
            rig.settle();
            check(c.send(1).exists && c.slots(sendColumn(1)).size() == 1 && c.send(1).name == delayName, "切り替えるとセンドも戻る");
            check(c.switchSave("b"), "戻せる");
            rig.settle();
            check(!c.send(1).exists && c.slots(sendColumn(1)).empty(), "切り替えるとセンドが消える");
            rig.controller.setAudioRunning(false);
        }
    }

    std::printf("[声の左右別（仕様書 5.5）]\n");
    {
        const auto folder = makeFolder("split");
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            auto& p = rig.engine.params;
            p.sendAmount[0][0].store(0.0f);
            addWithConfig(rig, Column::Voice, fx, "gain=0.5");
            rig.start();
            runMic(rig, 0.25f, 40);
            check(c.saveAs("one") && !c.isSaveModified(), "保存できる");
            c.setVoiceSplit(true);
            check(c.isSaveModified(), "切り替えると ＊ が付く");
            rig.settle();
            check(c.slots(Column::Voice).size() == 1 && c.slots(Column::VoiceRight).empty(), "今の VST は左へ引き継いで、右は空");
            check(p.voiceFaders[1].load() == 1.0f && p.pan[0].load() == -1.0f && p.pan[1].load() == 1.0f, "右は 0 dB で、パンは両端");
            addWithConfig(rig, Column::VoiceRight, fx, "gain=0.25");
            rig.settle();

            Io left(kBlock), right(kBlock);
            std::fill(left.l.begin(), left.l.end(), 0.4f);
            std::fill(right.l.begin(), right.l.end(), 0.8f);
            for (int b = 0; b < 60; ++b) {
                std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
                std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
                rig.block(left.l.data(), right.l.data());
                c.pump(rig.time);
            }
            const auto* const* m = rig.engine.tap(MasterOut);
            check(std::abs(m[0][kBlock - 1] - 0.2f) < 1e-5f && std::abs(m[1][kBlock - 1] - 0.2f) < 1e-5f, "左と右で別々の VST を通る", num(m[0][kBlock - 1]) + " / " + num(m[1][kBlock - 1]));
            p.pan[1].store(0.25f);
            check(c.saveAs("two"), "左右別で保存できる");
            rig.settle();
            check(c.switchSave("one"), "「1 つ」へ切り替えられる");
            rig.settle();
            check(!p.voiceSplit.load() && c.slots(Column::VoiceRight).empty(), "切り替えると「1 つ」に戻る");
            check(c.switchSave("two"), "左右別へ切り替えられる");
            rig.settle();
            check(p.voiceSplit.load() && c.slots(Column::VoiceRight).size() == 1 && std::abs(p.pan[1].load() - 0.25f) < 1e-6f, "右の VST とパンが戻る");
            rig.controller.setAudioRunning(false);
            check(c.save(), "自動保存できる");
        }
        {
            EngineRig rig(folder);
            auto& c = rig.controller;
            c.load(MixerController::LoadMode::Load);
            check(rig.engine.params.voiceSplit.load() && c.slots(Column::VoiceRight).size() == 1, "閉じて開いても左右別のまま");
            rig.start();
            c.setVoiceSplit(false);
            rig.settle();
            check(!rig.engine.params.voiceSplit.load() && c.slots(Column::VoiceRight).empty(), "「1 つ」へ戻すと右の VST は外れる");
            rig.controller.setAudioRunning(false);
        }
    }

    std::printf("[古い保存の読み替え（仕様書 11 章）]\n");
    {
        const auto folder = makeFolder("oldsave");
        // v0.14 までの形を作る
        {
            EngineRig rig(folder);
            addWithConfig(rig, Column::Voice, fx, "gain=0.5");
            addWithConfig(rig, Column::Aux, fx, "gain=0.25");
            addWithConfig(rig, Column::Oke, fx, "gain=1;latency=48");
            addWithConfig(rig, Column::Master, fx, "gain=1");
            rig.engine.params.send.store(0.125f);
            rig.engine.params.auxReturn.store(0.5f);
            rig.engine.params.monitorOn[ReverbReturn].store(false);
            rig.controller.save();
        }
        auto xml = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
        xml->setAttribute("version", 1);
        xml->removeChildElement(xml->getChildByName("SENDS"), true);
        xml->removeChildElement(xml->getChildByName("FOLDED"), true);
        auto* params = xml->getChildByName("PARAMS");
        for (const char* name : {"voiceFaderR", "split", "panL", "panR", "return1", "return2", "return3", "sendL1", "sendL2", "sendL3", "sendR0", "sendR1", "sendR2", "sendR3"})
            params->removeAttribute(name);
        for (int i = SendReturn2; i < kMonitorPointCount; ++i) {
            params->removeAttribute("monitorOn" + juce::String(i));
            params->removeAttribute("monitorGain" + juce::String(i));
        }
        for (auto* col : xml->getChildWithTagNameIterator("COLUMN"))
            for (auto* slot : col->getChildWithTagNameIterator("SLOT"))
                slot->removeAttribute("key");
        const auto oldText = xml->toString();
        folder.getChildFile("session.xml").replaceWithText(oldText);
        juce::File(folder.getChildFile("session.backup.xml")).deleteFile();

        EngineRig rig(folder);
        auto& c = rig.controller;
        auto& p = rig.engine.params;
        const auto report = c.load(MixerController::LoadMode::Load);
        check(report.ok && report.loaded == 4, "古い形を読める", std::to_string(report.loaded));
        check(c.send(0).exists && c.send(0).name == juce::String::fromUTF8("リバーブ") && !c.send(1).exists, "リバーブのトラックは「リバーブ」という名前のセンドになる");
        check(c.slots(Column::Voice).size() == 1 && c.slots(Column::Aux).size() == 1 && c.slots(Column::Oke).size() == 1 && c.slots(Column::Master).size() == 1, "VST は同じトラックに戻る");
        check(c.slots(Column::Oke)[0]->latencySamples() == 48, "VST の中身が戻る");
        check(std::abs(p.send.load() - 0.125f) < 1e-6f && std::abs(p.auxReturn.load() - 0.5f) < 1e-6f, "送る量と戻す量が戻る");
        check(!p.voiceSplit.load() && p.sendAmount[1][0].load() == 0.0f && !p.monitorOn[SendReturn2].load(), "新しい項目は初期値になる");
        const auto copy = folder.getChildFile("session.v1.bak");
        check(copy.existsAsFile() && copy.loadFileAsString() == oldText, "読み替える前のファイルを消さずに残す");
        check(c.save(), "新しい形で保存できる");
        auto saved = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
        check(saved->getIntAttribute("version") == MixerController::kSessionVersion && saved->getChildByName("SENDS") != nullptr, "次の保存から新しい形になる");
        check(copy.loadFileAsString() == oldText, "写しは上書きしない");
    }
}

void testSession()
{
    std::printf("[保存と復旧]\n");
    const auto fx = describe("UnlTestFx");
    const auto byp = describe("UnlTestByp");
    const auto mono = describe("UnlTestMono");

    const auto folder = makeFolder("session");
    juce::MemoryBlock savedState;
    {
        EngineRig rig(folder);
        addWithConfig(rig, Column::Voice, byp, "gain=0.5");
        addWithConfig(rig, Column::Voice, fx, "gain=0.25;latency=48");
        addWithConfig(rig, Column::Master, mono, "gain=1");
        rig.controller.slots(Column::Voice)[1]->on.store(false);
        rig.engine.params.voiceFader.store(0.5f);
        rig.engine.params.voiceMute.store(true);
        rig.engine.params.okeMute.store(true);
        rig.engine.params.monitorOn[OkePre].store(true);
        rig.engine.params.monitorGain[OkePre].store(0.25f);
        savedState = rig.controller.slots(Column::Voice)[1]->currentState();
        check(rig.controller.save() && rig.controller.sessionFile().existsAsFile(), "保存できる");
    }
    {
        EngineRig rig(folder);
        const auto report = rig.controller.load(MixerController::LoadMode::Load);
        check(report.ok && report.loaded == 3 && !report.usedBackup, "同じ VST を読み戻す", std::to_string(report.loaded));
        check(rig.controller.slots(Column::Voice).size() == 2 && rig.controller.slots(Column::Master).size() == 1, "トラックごとの並びが戻る");
        check(rig.controller.slots(Column::Voice)[0]->description.name == "UnlTestByp" && rig.controller.slots(Column::Voice)[1]->description.name == "UnlTestFx", "順番が戻る");
        check(rig.controller.slots(Column::Voice)[0]->on.load() && !rig.controller.slots(Column::Voice)[1]->on.load(), "ON/OFF が戻る");
        const auto state = rig.controller.slots(Column::Voice)[1]->currentState();
        check(state == savedState, "VST の中身が戻る", std::to_string(state.getSize()) + " バイト");
        check(rig.controller.slots(Column::Voice)[1]->latencySamples() == 48, "中身で決まる遅延も戻る");
        check(std::abs(rig.engine.params.voiceFader.load() - 0.5f) < 1e-6f && rig.engine.params.monitorOn[OkePre].load() && std::abs(rig.engine.params.monitorGain[OkePre].load() - 0.25f) < 1e-6f, "音量とボタンが戻る");
        // v0.28 からミュートも前の状態で開く（仕様書 2.17）
        check(rig.engine.params.voiceMute.load() && rig.engine.params.okeMute.load(), "配信ミュートも前の状態で開く");
    }

    // 読めないときは 1 つ前へ戻る
    {
        EngineRig rig(folder);
        rig.controller.load(MixerController::LoadMode::Safe);
        // 開いただけで何も変えなければ書かない（0.30 の検査）。少し変えて保存する。変えた分は 1 つ前には入らない
        check(rig.controller.save() && !rig.controller.backupFile().existsAsFile(), "何も変えなければ 1 つ前の保存を作らない");
        rig.engine.params.voiceFader.store(0.51f);
        check(rig.controller.save() && rig.controller.backupFile().existsAsFile(), "1 つ前の保存を残す");
        rig.controller.sessionFile().replaceWithText("<broken");
        EngineRig rig2(folder);
        const auto report = rig2.controller.load(MixerController::LoadMode::Load);
        check(report.ok && report.usedBackup && report.loaded == 3, "読めないときは 1 つ前に戻す");
        rig2.controller.save();
    }

    // 変更の 1 秒後に保存する
    {
        const auto f = makeFolder("debounce");
        EngineRig rig(f);
        rig.controller.pump(10.0);
        rig.controller.markDirty();
        rig.controller.pump(10.5);
        const bool notYet = !rig.controller.sessionFile().existsAsFile();
        rig.controller.pump(11.0);
        check(notYet && rig.controller.sessionFile().existsAsFile() && !rig.controller.isDirty(), "変更の 1 秒後に保存する");
    }
    {
        const auto f = makeFolder("vst-change");
        EngineRig rig(f);
        addWithConfig(rig, Column::Voice, byp, "gain=1");
        rig.controller.pump(20.0);
        rig.controller.pump(21.1);
        const auto stamp = rig.controller.sessionFile().getLastModificationTime();
        check(!rig.controller.isDirty(), "最初の保存が済む");
        auto& slot = *rig.controller.slots(Column::Voice)[0];
        if (auto* p = slot.instance()->getBypassParameter())
            p->setValueNotifyingHost(1.0f);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        rig.controller.pump(25.0);
        check(!rig.controller.isDirty(), "窓を閉じている VST の知らせでは保存しない");
        slot.windowOpened();
        if (auto* p = slot.instance()->getBypassParameter())
            p->setValueNotifyingHost(0.0f);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        rig.controller.pump(30.0);
        check(rig.controller.isDirty(), "窓を開いた VST の中で変わったら保存の予定を立てる", juce::String(stamp.toMilliseconds()).toStdString());
        slot.windowClosed();
    }

    // 読み込みで落ちる VST（仕様書 9.4）
    {
        juce::StringArray args;
        args.add(thisExe().getFullPathName());
        args.add("--crash-load-child");
        args.add(folder.getFullPathName());
        setEnv("UNL_TEST_CRASH_ON_LOAD", "UnlTestFx");
        juce::ChildProcess child;
        const bool started = child.start(args, 0);
        const bool finished = started && child.waitForProcessToFinish(30000);
        const auto code = finished ? child.getExitCode() : 0u;
        setEnv("UNL_TEST_CRASH_ON_LOAD", nullptr);
        check(finished && code != 0, "読み込みで落ちる VST で本体が落ちる（試験の前提）", juce::String::toHexString(static_cast<juce::int64>(code)).toStdString());

        CrashMarker marker(folder);
        const auto last = marker.inspectLastRun();
        check(last.wasUnclean, "次の起動で「前回は正常に終了しませんでした」が分かる");
        check(last.loadingPlugin == "UnlTestFx", "読み込み中に落ちた VST の名前が分かる", last.loadingPlugin.toStdString());

        EngineRig rig(folder);
        rig.controller.marker().markRunning();
        const auto report = rig.controller.load(MixerController::LoadMode::Safe);
        check(report.ok && report.notLoaded == 3 && report.loaded == 0, "VST を読み込まずに開ける");
        const auto& voice = rig.controller.slots(Column::Voice);
        check(voice[0]->status == VstSlot::Status::NotLoaded && voice[0]->description.name == "UnlTestByp", "行には名前が残り「未読み込み」になる");
        check(voice[1]->pendingState == savedState, "読み込まなくても保存した中身を覚えている");

        // 保存では声をミュートしていて、v0.28 からはそのまま開く（仕様書 2.17）。音が流れるかを見るので外す
        rig.engine.params.voiceMute.store(false);
        rig.voiceLimiterOff();   // 下で VST の遅延だけを数で比べる
        rig.start();
        Io mic(kBlock);
        for (int b = 0; b < 60; ++b) {
            std::fill(mic.l.begin(), mic.l.end(), 0.5f);
            std::fill(mic.r.begin(), mic.r.end(), 0.5f);
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            rig.block(mic.l.data(), mic.r.data());
        }
        check(std::abs(rig.engine.tap(MasterOut)[0][100] - 0.25f) < 1e-4f, "音はその VST を飛ばして流れる", num(rig.engine.tap(MasterOut)[0][100]));

        rig.controller.save();
        EngineRig check2(folder);
        check2.controller.load(MixerController::LoadMode::Safe);
        check(check2.controller.slots(Column::Voice)[1]->pendingState == savedState, "読み込まないまま保存しても中身は消えない");

        juce::String error;
        const bool one = rig.controller.loadSlot(Column::Voice, 0, error);
        rig.settle();
        check(one && rig.controller.slots(Column::Voice)[0]->status == VstSlot::Status::Loaded && rig.controller.slots(Column::Voice)[1]->status == VstSlot::Status::NotLoaded, "1 本ずつ読み込める");
        const bool two = rig.controller.loadSlot(Column::Voice, 1, error);
        rig.settle();
        rig.runBlocks(60);
        check(two && rig.controller.slots(Column::Voice)[1]->currentState() == savedState, "読み込むと保存した中身が戻る");
        check(rig.engine.latencyInfo().v == 48, "読み込むと遅延も反映される", std::to_string(rig.engine.latencyInfo().v));

        rig.controller.marker().markCleanExit();
        check(!CrashMarker(folder).inspectLastRun().wasUnclean, "正常に終われば次は何も出さない");
    }

    // 読み込めない VST（ファイルがない）
    {
        const auto f = makeFolder("missing");
        EngineRig rig(f);
        auto gone = fx;
        gone.fileOrIdentifier = "C:\\no\\such\\plugin.vst3";
        juce::String error;
        auto slot = rig.controller.addPlugin(Column::Voice, gone, error);
        check(slot->status == VstSlot::Status::LoadFailed && slot->failReason.isNotEmpty(), "読み込めない VST は行に理由を出して本体は続く", slot->failReason.toStdString());
        rig.start();
        rig.runBlocks(10);
        check(rig.engine.badBlockCount() == 0, "読み込めない行があっても音は流れる");
    }
}

// --- 5. 固まった VST -------------------------------------------------------------
int hangChild()
{
    EngineRig rig(makeFolder("hang"));
    const auto d = describe("UnlTestFx");
    addWithConfig(rig, Column::Voice, d, "hangAfter=100");
    auto shared = std::make_unique<SharedAudio>();
    rig.start();
    MixerEngine::Config cfg;
    cfg.sampleRate = kRate;
    cfg.maxBlock = kBlock;
    rig.engine.prepare(cfg, shared.get());

    std::thread audio([&] {
        Io mic(kBlock);
        for (;;) {
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            rig.engine.processWithOke(mic.l.data(), mic.r.data(), rig.l.l.data(), rig.l.r.data(), kBlock, nowSeconds());
            Sleep(5);
        }
    });

    AudioWatchdog dog;
    dog.setRunning(true, nowSeconds());
    uint64_t last = rig.engine.blockCounter();
    double lastMove = nowSeconds();
    double stalledAfter = -1.0;
    for (int i = 0; i < 1000 && stalledAfter < 0.0; ++i) {
        const auto count = rig.engine.blockCounter();
        const double now = nowSeconds();
        if (count != last) {
            last = count;
            lastMove = now;
        }
        if (dog.poll(count, now))
            stalledAfter = now - lastMove;
        Sleep(30);   // 画面の更新と同じくらいの間隔
    }
    const auto beat1 = shared->header.writerBeat.load();
    Sleep(300);
    const auto beat2 = shared->header.writerBeat.load();
    std::printf("STALLED ms=%.0f blocks=%llu name=%s beatFrozen=%d\n", stalledAfter * 1000.0, static_cast<unsigned long long>(last),
                MixerController::stalledPluginName().toRawUTF8(), beat1 == beat2 ? 1 : 0);
    std::fflush(stdout);
    // 固まったスレッドは止められないので、プロセスごと終わる（本体の再起動の案内と同じ）
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

void testHang()
{
    std::printf("[固まった VST]\n");
    juce::StringArray args;
    args.add(thisExe().getFullPathName());
    args.add("--hang-child");
    juce::ChildProcess child;
    const bool started = child.start(args, juce::ChildProcess::wantStdOut);
    const auto text = started ? child.readAllProcessOutput() : juce::String();
    child.waitForProcessToFinish(5000);
    const auto line = text.fromFirstOccurrenceOf("STALLED", false, false);
    const double ms = line.fromFirstOccurrenceOf("ms=", false, false).upToFirstOccurrenceOf(" ", false, false).getDoubleValue();
    const auto name = line.fromFirstOccurrenceOf("name=", false, false).upToFirstOccurrenceOf(" ", false, false);
    check(line.isNotEmpty() && ms > 0.0 && ms <= 500.0, "500 ms 以内に止まったと分かる", std::to_string(static_cast<int>(ms)) + " ms");
    check(name == "UnlTestFx", "固まった VST の名前が分かる", name.toStdString());
    check(line.contains("beatFrozen=1"), "OBS への合図が止まる（OBS 側は 8.1 のとおり無音になる）");
}

// --- 6. 見張りの単体 -------------------------------------------------------------
void testWatchdog()
{
    std::printf("[見張り]\n");
    AudioWatchdog dog;
    check(!dog.poll(1, 0.0), "止めている間は見張らない");
    dog.setRunning(true, 0.0);
    bool anyStall = false;
    uint64_t counter = 0;
    for (int i = 0; i < 200; ++i)
        anyStall = dog.poll(++counter, i * 0.01) || anyStall;
    check(!anyStall, "進んでいる間は何も出さない");
    check(!dog.poll(counter, 2.2), "進まなくなってすぐは出さない");
    check(dog.poll(counter, 2.0 + AudioWatchdog::kStallSeconds + 0.01), "進まなければ止まったと分かる");
    check(!dog.poll(counter + 1, 3.0), "また進めば消える");
}

// --- 7. 本物の VST の互換 --------------------------------------------------------
struct VoiceSignal {
    explicit VoiceSignal(double rate, unsigned seed = 7) : rate_(rate), rng_(seed) {}
    void fill(float* l, float* r, int n)
    {
        std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
        for (int i = 0; i < n; ++i) {
            const double t = static_cast<double>(pos_++) / rate_;
            const double env = 0.5 + 0.5 * std::sin(2.0 * kPi * 3.0 * t);
            const double tone = 0.12 * std::sin(2.0 * kPi * 220.0 * t) + 0.06 * std::sin(2.0 * kPi * 660.0 * t) + 0.03 * std::sin(2.0 * kPi * 3300.0 * t);
            const float v = static_cast<float>(env * env * (tone + 0.04 * noise(rng_))) + 0.0005f * noise(rng_);
            l[i] = v;
            r[i] = v;
        }
    }
    double rate_;
    long long pos_ = 0;
    std::mt19937 rng_;
};

// 遅延を測るための音。周期を持たないので、相関の山が 1 つに決まる
struct NoiseBursts {
    explicit NoiseBursts(double rate, unsigned seed = 21) : rate_(rate), rng_(seed) {}
    void fill(float* l, float* r, int n)
    {
        std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
        for (int i = 0; i < n; ++i) {
            const double t = static_cast<double>(pos_++) / rate_;
            const double env = 0.5 + 0.5 * std::sin(2.0 * kPi * 3.0 * t);
            const float v = static_cast<float>(0.25 * env * env) * noise(rng_);
            l[i] = v;
            r[i] = v;
        }
    }
    double rate_;
    long long pos_ = 0;
    std::mt19937 rng_;
};

int measureLatency(const std::vector<float>& in, const std::vector<float>& out, int maxLag)
{
    const size_t start = in.size() / 2;
    const size_t length = std::min<size_t>(48000, in.size() - start - static_cast<size_t>(maxLag));
    double best = -1.0;
    int bestLag = -1;
    for (int lag = 0; lag <= maxLag; ++lag) {
        double acc = 0.0;
        for (size_t i = 0; i < length; i += 2)
            acc += static_cast<double>(in[start + i]) * out[start + i + static_cast<size_t>(lag)];
        if (acc > best) {
            best = acc;
            bestLag = lag;
        }
    }
    return bestLag;
}

juce::var compatOne(const juce::String& path)
{
    auto* root = new juce::DynamicObject();
    juce::var result(root);
    root->setProperty("path", path);

    const auto scan = PluginCatalog::scanInChildProcess(thisExe(), path, 30000);
    root->setProperty("scanFailure", scan.failure);
    if (scan.plugins.empty())
        return result;
    const auto d = scan.plugins.front();
    root->setProperty("name", d.name);
    root->setProperty("vendor", d.manufacturerName);
    root->setProperty("version", d.version);

    PluginHost host;
    auto make = [&](double rate, int block, const juce::MemoryBlock* state = nullptr) {
        auto s = std::make_shared<VstSlot>();
        s->description = d;
        if (state != nullptr)
            s->pendingState = *state;
        juce::String error;
        auto inst = host.create(d, rate, block, error);
        s->attach(std::move(inst), rate, block, error);
        return s;
    };

    // 読み込みの時間
    {
        juce::Array<juce::var> times;
        for (int i = 0; i < 5; ++i) {
            const double t0 = nowSeconds();
            auto s = make(kRate, kBlock);
            times.add((nowSeconds() - t0) * 1000.0);
            if (s->status != VstSlot::Status::Loaded) {
                root->setProperty("loadFailure", s->failReason);
                return result;
            }
            root->setProperty("mono", s->isMonoOnly());
            root->setProperty("channels", s->totalChannels());
            root->setProperty("parameters", s->instance()->getParameters().size());
            root->setProperty("hasEditor", s->instance()->hasEditor());
        }
        root->setProperty("loadMs", times);
    }

    // 画面を作れるか（窓には出さない）
    {
        auto s = make(kRate, kBlock);
        const double t0 = nowSeconds();
        std::unique_ptr<juce::AudioProcessorEditor> editor(s->instance()->createEditorIfNeeded());
        root->setProperty("editorCreated", editor != nullptr);
        if (editor != nullptr) {
            root->setProperty("editorWidth", editor->getWidth());
            root->setProperty("editorHeight", editor->getHeight());
        }
        editor.reset();
        root->setProperty("editorMs", (nowSeconds() - t0) * 1000.0);
    }

    // レートとバッファごとの動き
    juce::Array<juce::var> matrix;
    bool allFinite = true;
    bool allAudible = true;
    for (const double rate : {44100.0, 48000.0, 96000.0})
        for (const int block : {64, 128, 256, 512, 1024, 2048}) {
            auto s = make(rate, block);
            VoiceSignal sig(rate);
            Io io(block);
            const int blocks = static_cast<int>(rate * 3.0) / block;
            double total = 0.0;
            double worst = 0.0;
            double acc = 0.0;
            long long count = 0;
            bool finite = true;
            for (int b = 0; b < blocks; ++b) {
                sig.fill(io.p[0], io.p[1], block);
                const auto t0 = std::chrono::steady_clock::now();
                s->process(io.p, block);
                const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
                // 最初の数ブロックは準備の分があるので、時間の統計から除く
                if (b >= 10) {
                    total += us;
                    worst = std::max(worst, us);
                }
                finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), block);
                for (int i = 0; i < block; ++i)
                    acc += static_cast<double>(io.l[static_cast<size_t>(i)]) * io.l[static_cast<size_t>(i)];
                count += block;
            }
            const double blockUs = block * 1e6 / rate;
            auto* m = new juce::DynamicObject();
            m->setProperty("rate", rate);
            m->setProperty("block", block);
            m->setProperty("latency", s->latencySamples());
            m->setProperty("cpuPct", total / std::max(1, blocks - 10) / blockUs * 100.0);
            m->setProperty("worstPct", worst / blockUs * 100.0);
            m->setProperty("finite", finite);
            m->setProperty("isolated", s->isolated.load());
            m->setProperty("rmsDb", 10.0 * std::log10(acc / static_cast<double>(count) + 1e-20));
            matrix.add(juce::var(m));
            allFinite = allFinite && finite && !s->isolated.load();
            allAudible = allAudible && acc > 1e-6;
        }
    root->setProperty("matrix", matrix);
    root->setProperty("allFinite", allFinite);
    root->setProperty("allAudible", allAudible);

    // 遅延が本当に申告どおりか、ON と OFF で測る
    {
        auto s = make(kRate, kBlock);
        const int seconds = 4;
        const int total = static_cast<int>(kRate) * seconds / kBlock * kBlock;
        for (const bool on : {true, false}) {
            std::vector<float> in, out;
            in.reserve(static_cast<size_t>(total));
            out.reserve(static_cast<size_t>(total));
            NoiseBursts sig(kRate);
            Io io(kBlock);
            s->on.store(on);
            for (int b = 0; b < total / kBlock; ++b) {
                sig.fill(io.p[0], io.p[1], kBlock);
                in.insert(in.end(), io.l.begin(), io.l.end());
                s->process(io.p, kBlock);
                out.insert(out.end(), io.l.begin(), io.l.end());
            }
            const int reported = s->latencySamples();
            const int measured = measureLatency(in, out, std::max(reported * 2, 4096));
            root->setProperty(on ? "latencyReported" : "latencyReportedOff", reported);
            root->setProperty(on ? "latencyMeasuredOn" : "latencyMeasuredOff", measured);
            // 元の音との差。OFF は同じになるはず。ON は VST が本当に動いていれば差が出る
            double diff = 0.0;
            double ref = 0.0;
            for (size_t i = in.size() / 2; i + static_cast<size_t>(reported) < out.size(); ++i) {
                const double delta = out[i + static_cast<size_t>(reported)] - in[i];
                diff += delta * delta;
                ref += static_cast<double>(in[i]) * in[i];
            }
            root->setProperty(on ? "onNullDb" : "offNullDb", 10.0 * std::log10((diff + 1e-30) / (ref + 1e-30)));
        }
    }

    // ON/OFF のクリック（仕様書 13 章）。
    // 切り替えのない区間の段差を基準にして、切り替えで段差がどれだけ増えるかを見る
    {
        auto s = make(kRate, kBlock);
        int phase = 0;
        auto largestStep = [&](int blocks, float& previous, bool toggleFirst) {
            if (toggleFirst)
                s->on.store(!s->on.load());
            const auto out = runSine(*s, blocks, 0.25f, phase);
            double worst = 0.0;
            for (const float v : out) {
                worst = std::max(worst, static_cast<double>(std::abs(v - previous)));
                previous = v;
            }
            return worst;
        };
        float previous = 0.0f;
        largestStep(100, previous, false);
        double steady = largestStep(40, previous, false);   // ON のまま
        s->on.store(false);
        largestStep(40, previous, false);
        steady = std::max(steady, largestStep(40, previous, false));   // OFF のまま
        s->on.store(true);
        largestStep(40, previous, false);
        double worstToggle = 0.0;
        for (int t = 0; t < 20; ++t)
            worstToggle = std::max(worstToggle, largestStep(30, previous, true));
        root->setProperty("clickRatio", worstToggle / std::max(steady, 1e-9));
    }

    // ON/OFF を繰り返して壊れないか
    {
        auto s = make(kRate, kBlock);
        VoiceSignal sig(kRate);
        Io io(kBlock);
        bool finite = true;
        for (int b = 0; b < 1500; ++b) {
            if (b % 18 == 0)
                s->on.store(!s->on.load());
            sig.fill(io.p[0], io.p[1], kBlock);
            s->process(io.p, kBlock);
            finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
        }
        root->setProperty("toggleFinite", finite && !s->isolated.load());
    }

    // 中身の保存と読み戻し。つまみを動かしてから確かめる
    {
        auto a = make(kRate, kBlock);
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> dist(0.1f, 0.9f);
        auto* bypass = a->instance()->getBypassParameter();
        for (auto* p : a->instance()->getParameters())
            if (p != bypass)
                p->setValueNotifyingHost(dist(rng));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);

        // つまみの値は処理の呼び出しで VST へ届く。実際の使い方と同じように音を通してから取り出す
        auto settle = [](VstSlot& s) {
            VoiceSignal sig(kRate);
            Io io(kBlock);
            for (int blockIndex = 0; blockIndex < 40; ++blockIndex) {
                sig.fill(io.p[0], io.p[1], kBlock);
                s.process(io.p, kBlock);
            }
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        };
        settle(*a);
        const auto state = a->currentState();
        auto b = make(kRate, kBlock, &state);
        auto c = make(kRate, kBlock, &state);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        const auto again = b->currentState();
        settle(*b);
        // 段のあるつまみは VST が値を丸めるので、数値ではなく表示の文字で比べる
        int textMismatches = 0;
        const auto pa = a->instance()->getParameters();
        const auto pb = b->instance()->getParameters();
        for (int i = 0; i < std::min(pa.size(), pb.size()); ++i)
            if (pa[i]->getText(pa[i]->getValue(), 64) != pb[i]->getText(pb[i]->getValue(), 64))
                ++textMismatches;
        root->setProperty("stateBytes", static_cast<int>(state.getSize()));
        root->setProperty("stateSameBytes", state == again);
        root->setProperty("stateParamTextMismatches", textMismatches);
        root->setProperty("stateParamsMatch", pa.size() == pb.size() && textMismatches == 0);

        // 元の VST と読み戻した VST に同じ音を通し続けると、同じ音になるか
        {
            VoiceSignal sa(kRate, 31), sb(kRate, 31);
            Io ioa(kBlock), iob(kBlock);
            double diffAb = 0.0;
            double refAb = 0.0;
            for (int blockIndex = 0; blockIndex < 1200; ++blockIndex) {
                sa.fill(ioa.p[0], ioa.p[1], kBlock);
                sb.fill(iob.p[0], iob.p[1], kBlock);
                a->process(ioa.p, kBlock);
                b->process(iob.p, kBlock);
                if (blockIndex >= 1000)
                    for (int i = 0; i < kBlock; ++i) {
                        const double delta = ioa.l[static_cast<size_t>(i)] - iob.l[static_cast<size_t>(i)];
                        diffAb += delta * delta;
                        refAb += static_cast<double>(ioa.l[static_cast<size_t>(i)]) * ioa.l[static_cast<size_t>(i)];
                    }
            }
            root->setProperty("stateVsOriginalDiffDb", 10.0 * std::log10((diffAb + 1e-30) / (refAb + 1e-30)));
        }

        // 既定の中身と区別できているか（保存が中身を持っていることの確かめ）
        auto fresh = make(kRate, kBlock);
        root->setProperty("stateDiffersFromDefault", !(state == fresh->currentState()));

        // 同じ中身から作った 2 本は同じ音を出すか
        auto d1 = make(kRate, kBlock, &state);
        auto d2 = make(kRate, kBlock, &state);
        VoiceSignal s1(kRate), s2(kRate);
        Io io1(kBlock), io2(kBlock);
        double diff = 0.0;
        double ref = 0.0;
        for (int blockIndex = 0; blockIndex < 400; ++blockIndex) {
            s1.fill(io1.p[0], io1.p[1], kBlock);
            s2.fill(io2.p[0], io2.p[1], kBlock);
            d1->process(io1.p, kBlock);
            d2->process(io2.p, kBlock);
            if (blockIndex >= 40)
                for (int i = 0; i < kBlock; ++i) {
                    const double delta = io1.l[static_cast<size_t>(i)] - io2.l[static_cast<size_t>(i)];
                    diff += delta * delta;
                    ref += static_cast<double>(io1.l[static_cast<size_t>(i)]) * io1.l[static_cast<size_t>(i)];
                }
        }
        root->setProperty("stateOutputDiffDb", 10.0 * std::log10((diff + 1e-30) / (ref + 1e-30)));
        juce::ignoreUnused(c);
    }

    root->setProperty("ok", true);
    return result;
}

juce::var compatChain(const juce::StringArray& paths)
{
    // 本番に近い並び：最後の 1 本をマスター、残りを声に挿す
    auto* root = new juce::DynamicObject();
    juce::var result(root);
    const auto folder = makeFolder("compat-chain");
    constexpr int block = 128;
    EngineRig rig(folder, kRate, block);
    juce::Array<juce::var> names;
    std::vector<juce::PluginDescription> descs;
    for (int i = 0; i < paths.size(); ++i) {
        const auto e = PluginCatalog::scanInChildProcess(thisExe(), paths[i], 30000);
        if (e.plugins.empty()) {
            root->setProperty("failure", "調べられません: " + paths[i]);
            return result;
        }
        descs.push_back(e.plugins.front());
        names.add(e.plugins.front().name);
        juce::String error;
        rig.controller.addPlugin(i + 1 == paths.size() ? Column::Master : Column::Voice, e.plugins.front(), error);
        if (error.isNotEmpty()) {
            root->setProperty("failure", error);
            return result;
        }
    }
    root->setProperty("names", names);
    rig.start();

    VoiceSignal voice(kRate, 3), oke(kRate, 4);
    Io mic(block);
    double total = 0.0;
    double worst = 0.0;
    const int blocks = static_cast<int>(kRate) * 20 / block;
    bool finite = true;
    for (int b = 0; b < blocks; ++b) {
        voice.fill(mic.p[0], mic.p[1], block);
        oke.fill(rig.engine.okeInputBuffer()[0], rig.engine.okeInputBuffer()[1], block);
        const auto t0 = std::chrono::steady_clock::now();
        rig.engine.processWithOke(mic.l.data(), mic.r.data(), rig.l.l.data(), rig.l.r.data(), block, rig.time);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        rig.time += block / kRate;
        if (b >= 100) {
            total += us;
            worst = std::max(worst, us);
        }
        finite = finite && isFiniteBlock(rig.engine.tap(MasterOut), block);
    }
    const double blockUs = block * 1e6 / kRate;
    const auto info = rig.engine.latencyInfo();
    root->setProperty("cpuPct", total / (blocks - 100) / blockUs * 100.0);
    root->setProperty("worstPct", worst / blockUs * 100.0);
    root->setProperty("finite", finite);
    root->setProperty("badBlocks", static_cast<int>(rig.engine.badBlockCount()));
    root->setProperty("voiceLatency", info.v);
    root->setProperty("masterLatency", info.m);
    root->setProperty("okeDelay", info.d);

    // 動かしたままの足し引きと並べ替え
    rig.controller.moveSlot(Column::Voice, 0, std::max(0, static_cast<int>(rig.controller.slots(Column::Voice).size()) - 1));
    const bool moved = rig.settle();
    juce::String error;
    rig.controller.addPlugin(Column::Oke, descs.front(), error);
    const bool added = rig.settle();
    rig.controller.removeSlot(Column::Oke, 0);
    const bool removed = rig.settle();
    rig.runBlocks(50);
    root->setProperty("liveEdits", moved && added && removed && error.isEmpty());

    // 保存して読み戻す
    const bool saved = rig.controller.save();
    rig.controller.setAudioRunning(false);
    EngineRig restored(folder, kRate, block);
    const auto report = restored.controller.load(MixerController::LoadMode::Load);
    root->setProperty("saveLoad", saved && report.ok && report.failed == 0 && report.loaded == paths.size());
    root->setProperty("sessionBytes", static_cast<int>(rig.controller.sessionFile().getSize()));
    root->setProperty("ok", true);
    return result;
}

// --- 8. 他社 VST をまとめて調べる ---------------------------------------------------
// 試験の子プロセスは窓を出さない。見える窓が出たら VST 自身の窓（認証など）なので、
// 何も押さずにプロセスごと閉じる。

// 調べる順番の目安を残しながら、1 本ぶんの互換を調べる。
// 段階ごとに stage ファイルを書くので、落ちても固まってもどこまで進んだか分かる
wchar_t g_crashFile[MAX_PATH] = {};

// 落ちた場所のモジュールを残す。本体か JUCE の中か、VST の中かを見分けるため
LONG WINAPI reportCrash(EXCEPTION_POINTERS* info)
{
    const void* address = info->ExceptionRecord->ExceptionAddress;
    HMODULE module = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    size_t offset = 0;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module)) {
        GetModuleFileNameW(module, name, MAX_PATH);
        offset = static_cast<size_t>(static_cast<const char*>(address) - reinterpret_cast<const char*>(module));
    }
    if (FILE* f = _wfopen(g_crashFile, L"w")) {
        fwprintf(f, L"code=%08X module=%s offset=0x%zx", static_cast<unsigned>(info->ExceptionRecord->ExceptionCode), name, offset);
        if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
            fwprintf(f, L" access=%llu target=0x%llx", static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[0]), static_cast<unsigned long long>(info->ExceptionRecord->ExceptionInformation[1]));
        fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int compatLite(const juce::File& descFile, const juce::File& outFile)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    const auto crashPath = outFile.getFullPathName() + ".crash";
    wcsncpy_s(g_crashFile, crashPath.toWideCharPointer(), _TRUNCATE);
    SetUnhandledExceptionFilter(reportCrash);
    const auto stageFile = outFile.getSiblingFile(outFile.getFileName() + ".stage");
    auto stage = [&](const char* name) { stageFile.replaceWithText(name); };

    juce::PluginDescription d;
    auto xml = juce::XmlDocument::parse(descFile);
    if (xml == nullptr || !d.loadFromXml(*xml))
        return 6;

    auto* root = new juce::DynamicObject();
    juce::var result(root);
    auto flush = [&] { outFile.replaceWithText(juce::JSON::toString(result)); };

    PluginHost host;
    auto make = [&](double rate, int block, const juce::MemoryBlock* state = nullptr) {
        auto s = std::make_shared<VstSlot>();
        s->description = d;
        if (state != nullptr)
            s->pendingState = *state;
        juce::String error;
        auto inst = host.create(d, rate, block, error);
        s->attach(std::move(inst), rate, block, error);
        return s;
    };

    stage("load");
    const double t0 = nowSeconds();
    auto s = make(kRate, kBlock);
    root->setProperty("loadMs", (nowSeconds() - t0) * 1000.0);
    if (s->status != VstSlot::Status::Loaded) {
        root->setProperty("loadFailure", s->failReason);
        flush();
        return 0;
    }
    root->setProperty("mono", s->isMonoOnly());
    root->setProperty("channels", s->totalChannels());
    root->setProperty("parameters", s->instance()->getParameters().size());
    flush();

    stage("process-on");
    {
        const int total = static_cast<int>(kRate) * 4 / kBlock;
        std::vector<float> in, out;
        NoiseBursts sig(kRate);
        Io io(kBlock);
        double sum = 0.0;
        double worst = 0.0;
        bool finite = true;
        for (int b = 0; b < total; ++b) {
            sig.fill(io.p[0], io.p[1], kBlock);
            in.insert(in.end(), io.l.begin(), io.l.end());
            const auto start = std::chrono::steady_clock::now();
            s->process(io.p, kBlock);
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            if (b >= 10) {
                sum += us;
                worst = std::max(worst, us);
            }
            finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
            out.insert(out.end(), io.l.begin(), io.l.end());
        }
        const double blockUs = kBlock * 1e6 / kRate;
        const int reported = s->latencySamples();
        root->setProperty("cpuPct", sum / (total - 10) / blockUs * 100.0);
        root->setProperty("worstPct", worst / blockUs * 100.0);
        root->setProperty("finiteOn", finite);
        root->setProperty("isolatedOn", s->isolated.load());
        root->setProperty("badBlocksOn", static_cast<int>(s->badBlocks.load()));
        root->setProperty("rmsOutDb", 20.0 * std::log10(rmsOf(out, out.size() / 2) + 1e-12));
        root->setProperty("latencyReported", reported);
        root->setProperty("latencyMeasuredOn", measureLatency(in, out, std::max(reported * 2, 4096)));
    }
    flush();

    // サイドチェイン（仕様書 9.5）。入力のある VST だけ、有効にして音を渡す
    stage("side");
    root->setProperty("sideBus", s->hasSideInput());
    root->setProperty("sideDefaultOn", s->sideActive());
    if (s->hasSideInput()) {
        auto keyEngine = std::make_unique<MixerEngine>();
        keyEngine->params.startupFade.store(false);
        MixerEngine::Config cfg;
        cfg.sampleRate = kRate;
        cfg.maxBlock = kBlock;
        keyEngine->prepare(cfg);
        auto keyed = std::make_shared<VstSlot>();
        keyed->description = d;
        keyed->keyFrom = keyEngine.get();
        keyed->keySource.store(KeyVoicePre);
        juce::String error;
        auto inst = host.create(d, kRate, kBlock, error);
        keyed->attach(std::move(inst), kRate, kBlock, error);
        root->setProperty("sideEnabled", keyed->status == VstSlot::Status::Loaded && keyed->sideActive());
        root->setProperty("sideChannels", keyed->totalChannels());
        if (keyed->status == VstSlot::Status::Loaded) {
            const auto run = [&](float keyLevel) {
                const int total = static_cast<int>(kRate) * 2 / kBlock;
                NoiseBursts sig(kRate, 33);
                Io io(kBlock), keyIo(kBlock), out(kBlock);
                double acc = 0.0;
                long long count = 0;
                bool finite = true;
                for (int b = 0; b < total; ++b) {
                    sig.fill(keyIo.p[0], keyIo.p[1], kBlock);
                    for (int i = 0; i < kBlock; ++i) {
                        keyIo.l[static_cast<size_t>(i)] *= keyLevel;
                        keyIo.r[static_cast<size_t>(i)] *= keyLevel;
                        const float tone = 0.1f * static_cast<float>(std::sin(2.0 * kPi * kTone * (b * kBlock + i) / kRate));
                        io.l[static_cast<size_t>(i)] = tone;
                        io.r[static_cast<size_t>(i)] = tone;
                    }
                    std::fill_n(keyEngine->okeInputBuffer()[0], kBlock, 0.0f);
                    std::fill_n(keyEngine->okeInputBuffer()[1], kBlock, 0.0f);
                    keyEngine->processWithOke(keyIo.p[0], keyIo.p[1], out.p[0], out.p[1], kBlock, 1.0 + b * kBlock / kRate);
                    keyed->process(io.p, kBlock);
                    finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
                    if (b > total / 2)
                        for (int i = 0; i < kBlock; ++i) {
                            acc += static_cast<double>(io.l[static_cast<size_t>(i)]) * io.l[static_cast<size_t>(i)];
                            ++count;
                        }
                }
                root->setProperty("sideFinite", finite);
                return 10.0 * std::log10(acc / static_cast<double>(std::max<long long>(count, 1)) + 1e-12);
            };
            const double quiet = run(0.0f);
            const double loud = run(1.0f);
            root->setProperty("sideRmsSilentDb", quiet);
            root->setProperty("sideRmsKeyedDb", loud);
            root->setProperty("sideIsolated", keyed->isolated.load());
        }
    }
    flush();

    stage("process-off");
    {
        s->on.store(false);
        const int total = static_cast<int>(kRate) * 4 / kBlock;
        std::vector<float> in, out;
        NoiseBursts sig(kRate, 22);
        Io io(kBlock);
        bool finite = true;
        for (int b = 0; b < total; ++b) {
            sig.fill(io.p[0], io.p[1], kBlock);
            in.insert(in.end(), io.l.begin(), io.l.end());
            s->process(io.p, kBlock);
            finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), kBlock);
            out.insert(out.end(), io.l.begin(), io.l.end());
        }
        const int reported = s->latencySamples();
        root->setProperty("finiteOff", finite);
        root->setProperty("latencyReportedOff", reported);
        const int measured = measureLatency(in, out, std::max(reported * 2, 4096));
        root->setProperty("latencyMeasuredOff", measured);
        double diff = 0.0;
        double ref = 0.0;
        for (size_t i = in.size() / 2; i + static_cast<size_t>(reported) < out.size(); ++i) {
            const double delta = out[i + static_cast<size_t>(reported)] - in[i];
            diff += delta * delta;
            ref += static_cast<double>(in[i]) * in[i];
        }
        root->setProperty("offNullDb", 10.0 * std::log10((diff + 1e-30) / (ref + 1e-30)));
        s->on.store(true);
    }
    flush();

    stage("toggle");
    {
        int phase = 0;
        float previous = 0.0f;
        auto largestStep = [&](int blocks, bool toggleFirst) {
            if (toggleFirst)
                s->on.store(!s->on.load());
            const auto out = runSine(*s, blocks, 0.25f, phase);
            double worst = 0.0;
            for (const float v : out) {
                worst = std::max(worst, static_cast<double>(std::abs(v - previous)));
                previous = v;
            }
            return worst;
        };
        largestStep(100, false);
        double steady = largestStep(40, false);
        s->on.store(false);
        largestStep(40, false);
        steady = std::max(steady, largestStep(40, false));
        s->on.store(true);
        largestStep(40, false);
        double worstToggle = 0.0;
        for (int t = 0; t < 12; ++t)
            worstToggle = std::max(worstToggle, largestStep(30, true));
        s->on.store(true);
        root->setProperty("clickRatio", worstToggle / std::max(steady, 1e-9));
    }
    flush();

    stage("reconfigure");
    {
        bool finite = true;
        juce::Array<juce::var> latencies;
        const std::pair<double, int> formats[] = {{44100.0, 64}, {44100.0, 2048}, {96000.0, 128}, {96000.0, 2048}, {48000.0, 256}};
        for (const auto& [rate, block] : formats) {
            s->reconfigure(rate, block);
            VoiceSignal sig(rate);
            Io io(block);
            const int blocks = std::max(4, static_cast<int>(rate * 0.5) / block);
            for (int b = 0; b < blocks; ++b) {
                sig.fill(io.p[0], io.p[1], block);
                s->process(io.p, block);
                finite = finite && isFiniteBlock(const_cast<const float* const*>(io.p), block);
            }
            latencies.add(s->latencySamples());
        }
        root->setProperty("finiteFormats", finite && !s->isolated.load());
        root->setProperty("latencyByFormat", latencies);
    }
    flush();

    stage("state");
    {
        std::mt19937 rng(11);
        std::uniform_real_distribution<float> dist(0.1f, 0.9f);
        auto* bypass = s->instance()->getBypassParameter();
        const auto params = s->instance()->getParameters();
        for (int i = 0; i < std::min(params.size(), 32); ++i)
            if (params[i] != bypass && params[i]->isAutomatable())
                params[i]->setValueNotifyingHost(dist(rng));
        juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
        {
            // つまみの値を自分の時間で反映する VST があるので、本番に近い時間を空けてから取り出す
            VoiceSignal sig(kRate);
            Io io(kBlock);
            for (int round = 0; round < 10; ++round) {
                for (int b = 0; b < 40; ++b) {
                    sig.fill(io.p[0], io.p[1], kBlock);
                    s->process(io.p, kBlock);
                }
                juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            }
        }
        const auto state = s->currentState();
        auto restored = make(kRate, kBlock, &state);
        root->setProperty("stateLoaded", restored->status == VstSlot::Status::Loaded);
        if (restored->status == VstSlot::Status::Loaded) {
            // 準備の前に中身を戻しても効かない VST があるかを調べるための切り替え
            char again2[8] = {};
            GetEnvironmentVariableA("UNL_STATE_AFTER_PREPARE", again2, sizeof again2);
            if (again2[0] == '1')
                restored->instance()->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            const auto again = restored->currentState();
            {
                VoiceSignal sig(kRate);
                Io io(kBlock);
                for (int b = 0; b < 40; ++b) {
                    sig.fill(io.p[0], io.p[1], kBlock);
                    restored->process(io.p, kBlock);
                }
            }
            int mismatches = 0;
            const auto pb = restored->instance()->getParameters();
            for (int i = 0; i < std::min(params.size(), pb.size()); ++i)
                if (params[i] != bypass && params[i]->getText(params[i]->getValue(), 64) != pb[i]->getText(pb[i]->getValue(), 64))
                    ++mismatches;
            root->setProperty("stateBytes", static_cast<int>(state.getSize()));
            root->setProperty("stateSameBytes", state == again);
            root->setProperty("stateParamMismatches", mismatches);

            // 元の VST と読み戻した VST に同じ音を通して、音が揃うかを見る
            VoiceSignal sa(kRate, 31), sb(kRate, 31);
            Io ioa(kBlock), iob(kBlock);
            double diff = 0.0;
            double ref = 0.0;
            for (int b = 0; b < 500; ++b) {
                sa.fill(ioa.p[0], ioa.p[1], kBlock);
                sb.fill(iob.p[0], iob.p[1], kBlock);
                s->process(ioa.p, kBlock);
                restored->process(iob.p, kBlock);
                if (b >= 300)
                    for (int i = 0; i < kBlock; ++i) {
                        const double delta = ioa.l[static_cast<size_t>(i)] - iob.l[static_cast<size_t>(i)];
                        diff += delta * delta;
                        ref += static_cast<double>(ioa.l[static_cast<size_t>(i)]) * ioa.l[static_cast<size_t>(i)];
                    }
            }
            root->setProperty("stateVsOriginalDiffDb", 10.0 * std::log10((diff + 1e-30) / (ref + 1e-30)));
            root->setProperty("stateRmsOriginalDb", 10.0 * std::log10(ref / (200.0 * kBlock) + 1e-30));

            // 比べるための基準。同じ中身を戻した 2 本でも、音を通した長さが違うだけで音が揃わない VST がある
            // （揺れ・乱数・解析の途中など）。読み戻しで失われたものがなくても出る差の大きさをここで測る
            auto longRun = make(kRate, kBlock, &state);
            auto fresh = make(kRate, kBlock, &state);
            if (longRun->status == VstSlot::Status::Loaded && fresh->status == VstSlot::Status::Loaded) {
                VoiceSignal warm(kRate, 7);
                Io ioWarm(kBlock);
                for (int b = 0; b < 1000; ++b) {
                    warm.fill(ioWarm.p[0], ioWarm.p[1], kBlock);
                    longRun->process(ioWarm.p, kBlock);
                }
                VoiceSignal sc(kRate, 31), sd(kRate, 31);
                Io ioc(kBlock), iod(kBlock);
                double controlDiff = 0.0;
                double controlRef = 0.0;
                double freshAcc = 0.0;
                for (int b = 0; b < 500; ++b) {
                    sc.fill(ioc.p[0], ioc.p[1], kBlock);
                    sd.fill(iod.p[0], iod.p[1], kBlock);
                    longRun->process(ioc.p, kBlock);
                    fresh->process(iod.p, kBlock);
                    if (b >= 300)
                        for (int i = 0; i < kBlock; ++i) {
                            const double delta = ioc.l[static_cast<size_t>(i)] - iod.l[static_cast<size_t>(i)];
                            controlDiff += delta * delta;
                            controlRef += static_cast<double>(ioc.l[static_cast<size_t>(i)]) * ioc.l[static_cast<size_t>(i)];
                            freshAcc += static_cast<double>(iod.l[static_cast<size_t>(i)]) * iod.l[static_cast<size_t>(i)];
                        }
                }
                root->setProperty("stateControlDiffDb", 10.0 * std::log10((controlDiff + 1e-30) / (controlRef + 1e-30)));
                root->setProperty("stateRmsFreshDb", 10.0 * std::log10(freshAcc / (200.0 * kBlock) + 1e-30));
            }
        }
    }
    flush();

    // 窓に出さずに作るだけの試し方なので、最後に回す。窓に出す確認は段階 4
    stage("editor");
    root->setProperty("hasEditor", s->instance()->hasEditor());
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor(s->instance()->createEditorIfNeeded());
        root->setProperty("editorCreated", editor != nullptr);
    }
    flush();

    root->setProperty("ok", true);
    flush();
    stage("exit");
    return 0;
}

// 保存されたファイルの VST を読み込んで、誰も触らないのに中身が変わるかを測る（仕様書 11.1 の「＊」のため）
int stateDrift(const juce::File& saveXml, const juce::String& nameFilter)
{
    auto xml = juce::XmlDocument::parse(saveXml);
    if (xml == nullptr) {
        std::printf("読めません %s\n", saveXml.getFullPathName().toRawUTF8());
        return 2;
    }
    struct Counter : juce::AudioProcessorListener {
        std::atomic<int> params{0}, changes{0}, nonParam{0}, paramInfo{0}, program{0}, latency{0}, lastIndex{-1};
        void audioProcessorParameterChanged(juce::AudioProcessor*, int i, float) override
        {
            ++params;
            lastIndex = i;
        }
        void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails& d) override
        {
            ++changes;
            nonParam += d.nonParameterStateChanged ? 1 : 0;
            paramInfo += d.parameterInfoChanged ? 1 : 0;
            program += d.programChanged ? 1 : 0;
            latency += d.latencyChanged ? 1 : 0;
        }
        void reset()
        {
            params = changes = nonParam = paramInfo = program = latency = 0;
            lastIndex = -1;
        }
    };

    PluginHost host;
    for (auto* col : xml->getChildWithTagNameIterator("COLUMN")) {
        for (auto* slotXml : col->getChildWithTagNameIterator("SLOT")) {
            juce::PluginDescription d;
            if (auto* e = slotXml->getFirstChildElement())
                d.loadFromXml(*e);
            if (nameFilter.isNotEmpty() && !d.name.containsIgnoreCase(nameFilter))
                continue;
            auto s = std::make_shared<VstSlot>();
            s->description = d;
            s->pendingState.fromBase64Encoding(slotXml->getStringAttribute("state"));
            juce::String error;
            auto inst = host.create(d, kRate, kBlock, error);
            s->attach(std::move(inst), kRate, kBlock, error);
            std::printf("\n=== %s  loaded %s %s\n", d.name.toRawUTF8(), s->status == VstSlot::Status::Loaded ? "yes" : "no", error.toRawUTF8());
            std::fflush(stdout);
            if (s->status != VstSlot::Status::Loaded)
                continue;

            auto* instance = s->instance();
            Counter counter;
            instance->addListener(&counter);
            const auto params = instance->getParameters();
            juce::AudioProcessorParameter* adaptive = nullptr;
            for (auto* p : params)
                if (adaptive == nullptr && p->getName(64).containsIgnoreCase("adaptive"))
                    adaptive = p;
            if (adaptive != nullptr) {
                std::printf("parameters %d\n", params.size());
                for (int i = 0; i < std::min(params.size(), 40); ++i)
                    std::printf("  %2d %-32s %s automatable %d meta %d\n", i, params[i]->getName(32).toRawUTF8(), params[i]->getText(params[i]->getValue(), 32).toRawUTF8(), params[i]->isAutomatable() ? 1 : 0, params[i]->isMetaParameter() ? 1 : 0);
            }

            const auto pump = [](int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); };
            const auto readParams = [&] {
                std::vector<float> v;
                for (auto* p : params)
                    v.push_back(p->getValue());
                return v;
            };
            VoiceSignal signal(kRate);
            Io io(kBlock);
            const auto audio = [&](double seconds) {
                const int blocks = static_cast<int>(seconds * kRate / kBlock);
                for (int b = 0; b < blocks; ++b) {
                    signal.fill(io.p[0], io.p[1], kBlock);
                    s->process(io.p, kBlock);
                    if (b % 20 == 0)
                        pump(1);
                }
            };
            const auto phase = [&](const char* label) {
                const double t0 = nowSeconds();
                const auto a = s->currentState();
                const double readMs = (nowSeconds() - t0) * 1000.0;
                pump(200);
                const auto b = s->currentState();
                const auto paramsBefore = readParams();
                counter.reset();
                audio(3.0);
                const auto c = s->currentState();
                audio(3.0);
                pump(100);
                const auto e = s->currentState();
                const auto paramsAfter = readParams();
                juce::String moved;
                int movedCount = 0;
                for (size_t i = 0; i < paramsAfter.size(); ++i)
                    if (paramsBefore[i] != paramsAfter[i]) {
                        ++movedCount;
                        if (movedCount <= 5)
                            moved << params[static_cast<int>(i)]->getName(24) << " ";
                    }
                std::printf("[%s] %d bytes, read %.1f ms\n", label, static_cast<int>(a.getSize()), readMs);
                std::printf("  no audio 200 ms: %s\n", a == b ? "same" : "CHANGED");
                std::printf("  after 3 s audio: %s, after 3 s more: %s\n", b == c ? "same" : "CHANGED", c == e ? "same" : "CHANGED");
                std::printf("  parameters moved: %d %s\n", movedCount, moved.toRawUTF8());
                std::printf("  notices: param %d, changed %d (nonParam %d, paramInfo %d, program %d, latency %d)\n", counter.params.load(), counter.changes.load(), counter.nonParam.load(), counter.paramInfo.load(), counter.program.load(), counter.latency.load());
                std::fflush(stdout);
            };

            phase("as saved");
            if (adaptive != nullptr) {
                const float was = adaptive->getValue();
                std::printf("adaptive parameter \"%s\" = %s\n", adaptive->getName(64).toRawUTF8(), adaptive->getText(was, 32).toRawUTF8());
                adaptive->setValueNotifyingHost(was > 0.5f ? 0.0f : 1.0f);
                audio(0.5);
                pump(100);
                std::printf("flipped to %s\n", adaptive->getText(adaptive->getValue(), 32).toRawUTF8());
                phase("flipped");
                adaptive->setValueNotifyingHost(was);
                audio(0.5);
                pump(100);
                std::printf("back to %s\n", adaptive->getText(adaptive->getValue(), 32).toRawUTF8());
                phase("back");
            }
            instance->removeListener(&counter);
        }
    }
    return 0;
}

// 本物のセーブデータを本物の流れで読み込んで、音を流した後の「＊」と自動保存の回数を見る（仕様書 11.1）
int realSave(const juce::File& saveXml, double seconds)
{
    const auto folder = makeFolder("real-save");
    saveXml.copyFileTo(folder.getChildFile("session.xml"));
    EngineRig rig(folder);
    auto& c = rig.controller;
    const auto report = c.load(MixerController::LoadMode::Load);
    std::printf("loaded %d, failed %d\n", report.loaded, report.failed);
    rig.start();
    rig.settle();

    VoiceSignal signal(kRate);
    Io mic(kBlock);
    int saves = 0;
    const auto run = [&](double duration) {
        const int blocks = static_cast<int>(duration * kRate / kBlock);
        for (int b = 0; b < blocks; ++b) {
            signal.fill(mic.p[0], mic.p[1], kBlock);
            std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
            std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
            rig.block(mic.l.data(), mic.r.data());
            const bool wasDirty = c.isDirty();
            c.pump(rig.time);
            saves += wasDirty && !c.isDirty() ? 1 : 0;
            if (b % 20 == 0)
                juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        }
    };

    run(MixerController::kVstSettleSeconds + 1.0);
    c.saveAs("check");
    run(2.0);   // 保存の直後の自動保存を済ませる
    c.refreshSaves();
    std::printf("right after saving: modified %s\n", c.isSaveModified() ? "YES" : "no");
    saves = 0;
    run(seconds);
    std::printf("after %.0f s of audio: autosaves %d\n", seconds, saves);
    c.refreshSaves();
    std::printf("after %.0f s of audio: modified %s\n", seconds, c.isSaveModified() ? "YES" : "no");

    // VST の窓を順に開いて、触らずに閉じる。窓は出さない（開いた扱いにするだけ）
    for (const auto col : {Column::Voice, Column::Oke, Column::Aux, Column::Master})
        for (const auto& slot : c.slots(col)) {
            saves = 0;
            slot->windowOpened();
            run(20.0);
            c.refreshSaves();
            const bool whileOpen = c.isSaveModified();
            slot->windowClosed();
            run(2.0);
            c.refreshSaves();
            std::printf("%-28s window open 20 s: modified %s, autosaves %d; closed: modified %s; moves by itself %s\n", slot->description.name.toRawUTF8(), whileOpen ? "YES" : "no", saves, c.isSaveModified() ? "YES" : "no", slot->selfChanging() ? "yes" : "no");
        }

    // 自分で動く VST でも、窓で変えたつまみは分かる
    for (const auto& slot : c.slots(Column::Voice)) {
        if (!slot->selfChanging())
            continue;
        slot->windowOpened();
        juce::AudioProcessorParameter* reduction = nullptr;
        for (auto* p : slot->instance()->getParameters())
            if (p->getName(32).containsIgnoreCase("Reduction"))
                reduction = p;
        if (reduction != nullptr) {
            const float was = reduction->getValue();
            reduction->setValueNotifyingHost(was > 0.5f ? was - 0.25f : was + 0.25f);
            run(2.0);
            c.refreshSaves();
            std::printf("%s: Reduction changed in its window: modified %s\n", slot->description.name.toRawUTF8(), c.isSaveModified() ? "YES" : "no");
            reduction->setValueNotifyingHost(was);
            run(2.0);
            c.refreshSaves();
            std::printf("%s: Reduction put back: modified %s\n", slot->description.name.toRawUTF8(), c.isSaveModified() ? "YES" : "no");
        }
        slot->windowClosed();
    }

    const double t0 = nowSeconds();
    const bool saved = c.save();
    std::printf("one autosave takes %.1f ms (saved %s)\n", (nowSeconds() - t0) * 1000.0, saved ? "yes" : "no");
    c.setAudioRunning(false);
    return 0;
}

int runThirdParty(const juce::File& folder, const juce::File& outFile, int workers, const juce::String& skipList)
{
    juce::StringArray skipNames;
    skipNames.addTokens(skipList, ";", "");
    skipNames.removeEmptyStrings();
    const auto exe = thisExe();
    const auto work = outFile.getSiblingFile(outFile.getFileNameWithoutExtension() + "-work");
    work.deleteRecursively();
    work.createDirectory();
    outFile.deleteFile();
    std::mutex fileLock;
    auto record = [&](const juce::var& v) {
        std::lock_guard<std::mutex> lock(fileLock);
        outFile.appendText(juce::JSON::toString(v, true) + "\n", false, false, "\n");
    };

    // 自作の 4 本は別に確かめた
    auto isOwn = [](const juce::String& path) {
        const auto name = juce::File(path).getFileNameWithoutExtension();
        return name == "StreamExpander" || name == "StreamDeEsser" || name == "StreamDenoiser" || name == "Awakening";
    };

    PluginHost host;
    juce::StringArray files;
    for (const auto& f : host.findPluginFiles(folder)) {
        bool skip = isOwn(f);
        for (const auto& name : skipNames)
            skip = skip || juce::File(f).getFileName().containsIgnoreCase(name);
        if (!skip)
            files.add(f);
    }
    std::printf("ファイル %d 個を調べます\n", files.size());
    std::fflush(stdout);

    std::mutex titleLock;
    std::map<juce::String, juce::StringArray> scanWindows;
    PluginCatalog catalog;
    catalog.childWatcher = [&](const juce::String& path, juce::uint32 pid) {
        const auto tree = processTree(pid);
        const auto titles = visibleWindows(tree);
        if (titles.isEmpty())
            return false;
        killTree(tree, pid);
        std::lock_guard<std::mutex> lock(titleLock);
        scanWindows[path] = titles;
        return true;
    };
    // 調べた結果を残して、同じファイルを何度も読まないようにする
    const auto cache = exe.getParentDirectory().getChildFile("catalog.xml");
    catalog.load(cache);
    const double scanStart = nowSeconds();
    catalog.rescan(exe, files, workers, PluginCatalog::kDefaultTimeoutMs, [&](const PluginCatalog::Entry& e, int done, int total) {
        std::lock_guard<std::mutex> lock(titleLock);
        std::printf("[調べる %d/%d] %s %s\n", done, total, juce::File(e.path).getFileName().toRawUTF8(), e.failure.toRawUTF8());
        std::fflush(stdout);
    });
    catalog.save(cache);
    const auto scanned = catalog.entries();
    std::printf("調べ終わり %.0f 秒\n", nowSeconds() - scanStart);
    std::fflush(stdout);

    // 名前を指定したときは、その VST だけを動かす
    char onlyBuffer[2048] = {};
    GetEnvironmentVariableA("UNL_ONLY_NAMES", onlyBuffer, sizeof onlyBuffer);
    juce::StringArray onlyNames;
    onlyNames.addTokens(juce::String::fromUTF8(onlyBuffer), ";", "");
    onlyNames.removeEmptyStrings();

    // 調べた結果を残す
    for (const auto& e : scanned) {
        auto* o = new juce::DynamicObject();
        o->setProperty("kind", "scan");
        o->setProperty("path", e.path);
        o->setProperty("failure", e.failure);
        o->setProperty("instrumentOnly", e.instrumentOnly);
        o->setProperty("effects", static_cast<int>(e.plugins.size()));
        if (const auto it = scanWindows.find(e.path); it != scanWindows.end())
            o->setProperty("windows", it->second.joinIntoString(" | "));
        record(juce::var(o));
    }

    // エフェクトのファイルごとに、最初の 1 本を動かす
    std::vector<PluginCatalog::Entry> targets;
    for (const auto& e : scanned)
        if (!e.plugins.empty() && (onlyNames.isEmpty() || onlyNames.contains(e.plugins.front().name)))
            targets.push_back(e);
    std::atomic<int> next{0};
    std::atomic<int> done{0};
    auto worker = [&] {
        for (;;) {
            const int i = next.fetch_add(1);
            if (i >= static_cast<int>(targets.size()))
                return;
            const auto& e = targets[static_cast<size_t>(i)];
            const auto& d = e.plugins.front();
            const auto descFile = work.getChildFile("desc" + juce::String(i) + ".xml");
            const auto jsonFile = work.getChildFile("out" + juce::String(i) + ".json");
            const auto stageFile = jsonFile.getSiblingFile(jsonFile.getFileName() + ".stage");
            d.createXml()->writeTo(descFile);

            juce::StringArray args;
            args.add(exe.getFullPathName());
            args.add("--compat-lite");
            args.add(descFile.getFullPathName());
            args.add(jsonFile.getFullPathName());
            ChildRunner child;
            juce::String outcome = "ok";
            juce::StringArray windows;
            const double start = nowSeconds();
            if (!child.start(args)) {
                outcome = "start-failed";
            } else {
                const double deadline = start + 180.0;
                bool finished = false;
                while (!finished) {
                    finished = child.waitFor(100);
                    if (finished)
                        break;
                    const auto pid = child.pid();
                    const auto tree = processTree(pid);
                    windows = visibleWindows(tree);
                    if (windows.size() > 0) {
                        killTree(tree, pid);
                        child.kill();
                        outcome = "window-closed";
                        break;
                    }
                    if (nowSeconds() > deadline) {
                        killTree(tree, pid);
                        child.kill();
                        outcome = "timeout";
                        break;
                    }
                }
                if (outcome == "ok" && child.exitCode() != 0)
                    outcome = "crash:" + juce::String::toHexString(static_cast<juce::int64>(child.exitCode()));
            }

            juce::var parsed = jsonFile.existsAsFile() ? juce::JSON::parse(jsonFile) : juce::var();
            auto* o = parsed.getDynamicObject();
            juce::var holder = parsed;
            if (o == nullptr) {
                o = new juce::DynamicObject();
                holder = juce::var(o);
            }
            o->setProperty("kind", "compat");
            o->setProperty("path", e.path);
            o->setProperty("name", d.name);
            o->setProperty("vendor", d.manufacturerName);
            o->setProperty("effectsInFile", static_cast<int>(e.plugins.size()));
            o->setProperty("outcome", outcome);
            o->setProperty("stage", stageFile.existsAsFile() ? stageFile.loadFileAsString() : juce::String());
            if (const juce::File crashFile(jsonFile.getFullPathName() + ".crash"); crashFile.existsAsFile())
                o->setProperty("crashInfo", crashFile.loadFileAsString());
            o->setProperty("seconds", nowSeconds() - start);
            if (windows.size() > 0)
                o->setProperty("windows", windows.joinIntoString(" | "));
            record(holder);

            const int finishedCount = done.fetch_add(1) + 1;
            {
                std::lock_guard<std::mutex> lock(titleLock);
                std::printf("[動かす %d/%d] %s %s\n", finishedCount, static_cast<int>(targets.size()), d.name.toRawUTF8(), outcome.toRawUTF8());
                std::fflush(stdout);
            }
        }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < workers; ++t)
        threads.emplace_back(worker);
    for (auto& t : threads)
        t.join();
    work.deleteRecursively();
    std::printf("終わり\n");
    return 0;
}

int runCompat(const juce::StringArray& paths, const juce::File& outFile)
{
    juce::Array<juce::var> results;
    int bad = 0;
    for (const auto& path : paths) {
        // 落ちても他の VST を調べられるように、1 本ずつ別のプロセスで動かす
        const auto temp = juce::File::createTempFile(".json");
        juce::StringArray args;
        args.add(thisExe().getFullPathName());
        args.add("--compat-one");
        args.add(path);
        args.add(temp.getFullPathName());
        juce::ChildProcess child;
        std::printf("調べています: %s\n", path.toRawUTF8());
        std::fflush(stdout);
        const double t0 = nowSeconds();
        const bool started = child.start(args, 0);
        const bool finished = started && child.waitForProcessToFinish(600000);
        if (!finished) {
            child.kill();
            std::printf("  FAIL 時間切れ\n");
            ++bad;
            continue;
        }
        const auto code = child.getExitCode();
        auto parsed = juce::JSON::parse(temp);
        temp.deleteFile();
        if (code != 0 || !parsed.isObject()) {
            std::printf("  FAIL 落ちました（%s）\n", juce::String::toHexString(static_cast<juce::int64>(code)).toRawUTF8());
            ++bad;
            auto* o = new juce::DynamicObject();
            o->setProperty("path", path);
            o->setProperty("crash", juce::String::toHexString(static_cast<juce::int64>(code)));
            results.add(juce::var(o));
            continue;
        }
        std::printf("  %s %.1f s\n", parsed["ok"] ? "ok  " : "FAIL", nowSeconds() - t0);
        if (!parsed["ok"])
            ++bad;
        results.add(parsed);
    }
    auto* root = new juce::DynamicObject();
    root->setProperty("plugins", results);
    root->setProperty("chain", paths.size() > 1 ? compatChain(paths) : juce::var());
    outFile.replaceWithText(juce::JSON::toString(juce::var(root)));
    return bad;
}

} // namespace

// 本物の VST をセンドへ挿すだけで、声が消えた後の余韻がどこへ出るかを測る。
// "old" を付けると前の版の最初の値（送る量 −∞・モニターの行は消灯）で測る
int sendEcho(const juce::File& file, bool oldDefaults)
{
    EngineRig rig(makeFolder("send-echo"));
    auto& c = rig.controller;
    auto& p = rig.engine.params;
    const int send = c.addSlot(SlotSend);
    const auto point = sendReturnPoint(send);
    if (oldDefaults) {
        p.sendAmount[0][static_cast<size_t>(send)].store(0.0f);
        p.monitorOn[point].store(false);
    }
    juce::OwnedArray<juce::PluginDescription> found;
    rig.host.vst3Format()->findAllTypesForFile(found, file.getFullPathName());
    if (found.isEmpty()) {
        std::printf("not a VST3: %s\n", file.getFullPathName().toRawUTF8());
        return 2;
    }
    juce::String error;
    if (c.addPlugin(sendColumn(send), *found[0], error) == nullptr) {
        std::printf("could not load: %s\n", error.toRawUTF8());
        return 3;
    }
    p.monitorOn[VoicePre].store(false);
    p.monitorOn[VoicePost].store(false);
    rig.start();

    juce::Random random(1);
    Io mic(kBlock);
    float returnPeak = 0.0f, masterPeak = 0.0f, phonesPeak = 0.0f;
    const auto peak = [](const float* x) {
        float m = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            m = std::max(m, std::abs(x[i]));
        return m;
    };
    const int burst = static_cast<int>(0.5 * kRate / kBlock);
    const int tail = static_cast<int>(2.0 * kRate / kBlock);
    for (int b = 0; b < burst + tail; ++b) {
        const float level = b < burst ? 0.1f : 0.0f;
        for (int i = 0; i < kBlock; ++i) {
            mic.l[static_cast<size_t>(i)] = level * (random.nextFloat() * 2.0f - 1.0f);
            mic.r[static_cast<size_t>(i)] = mic.l[static_cast<size_t>(i)];
        }
        std::fill_n(rig.engine.okeInputBuffer()[0], kBlock, 0.0f);
        std::fill_n(rig.engine.okeInputBuffer()[1], kBlock, 0.0f);
        rig.block(mic.l.data(), mic.r.data());
        c.pump(rig.time);
        if (b >= burst + 5) {
            returnPeak = std::max(returnPeak, peak(rig.engine.tap(point)[0]));
            masterPeak = std::max(masterPeak, peak(rig.engine.tap(MasterOut)[0]));
            phonesPeak = std::max(phonesPeak, peak(rig.l.l.data()));
        }
    }
    std::printf("%s (%s): send %.1f dB, master %.1f dB, phones %.1f dB\n", found[0]->name.toRawUTF8(), oldDefaults ? "old defaults" : "new defaults",
                juce::Decibels::gainToDecibels(returnPeak, -200.0f), juce::Decibels::gainToDecibels(masterPeak, -200.0f), juce::Decibels::gainToDecibels(phonesPeak, -200.0f));
    c.setAudioRunning(false);
    return 0;
}

// 1 本の VST を読み込んで、本体の VstWindow と同じ形で窓を開く（受け取った人の「窓を開くと落ちる」を確かめるとき用）。
// どこまで進んだかをその都度書き出すので、落ちても最後の行で場所が分かる
int openWindowCheck(const juce::String& path, const juce::String& nameFilter, bool offscreen, int holdMs)
{
    auto step = [](const juce::String& what) {
        std::printf("  [%s]\n", what.toRawUTF8());
        std::fflush(stdout);
    };
    PluginHost host;
    auto* format = PluginHost::isVst2Path(path) ? host.vst2Format() : host.vst3Format();
    juce::OwnedArray<juce::PluginDescription> found;
    step("scan " + path);
    format->findAllTypesForFile(found, path);
    const juce::PluginDescription* pick = nullptr;
    for (auto* d : found)
        if (d->name.equalsIgnoreCase(nameFilter) || (pick == nullptr && d->name.containsIgnoreCase(nameFilter)))
            pick = d;
    if (pick == nullptr) {
        std::printf("「%s」が見つかりません（%d 本）\n", nameFilter.toRawUTF8(), found.size());
        return 2;
    }
    step("create " + pick->name + " (" + pick->manufacturerName + " " + pick->version + ")");
    juce::String error;
    auto inst = host.create(*pick, 48000.0, 512, error);
    if (inst == nullptr) {
        std::printf("作れません: %s\n", error.toRawUTF8());
        return 3;
    }
    step("prepare");
    inst->prepareToPlay(48000.0, 512);
    step("hasEditor " + juce::String(inst->hasEditor() ? "yes" : "no"));
    struct Window final : juce::DocumentWindow {
        Window() : juce::DocumentWindow("open-window check", juce::Colours::white, juce::DocumentWindow::closeButton) { setUsingNativeTitleBar(true); }
        void closeButtonPressed() override {}
        float getDesktopScaleFactor() const override { return 1.0f; }
    } window;
    step("createEditor");
    juce::AudioProcessorEditor* editor = inst->createEditorIfNeeded();
    step(juce::String("editor ") + (editor != nullptr ? juce::String(editor->getWidth()) + "x" + juce::String(editor->getHeight()) : "none"));
    if (editor == nullptr)
        editor = new juce::GenericAudioProcessorEditor(*inst);
    step("setContentOwned");
    window.setContentOwned(editor, true);
    window.setResizable(editor->isResizable(), false);
    window.centreWithSize(window.getWidth(), window.getHeight());
    if (offscreen)
        window.setTopLeftPosition(-20000, -20000);
    step("setVisible");
    window.setVisible(true);
    step("message loop " + juce::String(holdMs) + " ms");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(holdMs);
    step("close");
    window.clearContentComponent();
    inst->releaseResources();
    inst.reset();
    std::printf("落ちずに開けて閉じられました\n");
    return 0;
}

// Ozone と VEA の解析が、本体から何を渡すと進むかを調べる（仕様書 2.59）。本物の画面を出して音を流したまま待つ。
// mode は stopped（今までの本体と同じ）・playing（再生中だけ）・moving（位置だけ進める）・both（両方）。画面の操作は人か別のスクリプトが行う
int assistantCheck(const juce::String& path, const juce::String& nameFilter, const juce::String& mode, int holdSeconds, const juce::File& wav)
{
    struct Head final : juce::AudioPlayHead {
        bool playing = false, moving = false;
        std::atomic<juce::int64> samples{0};
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            const juce::int64 s = moving ? samples.load(std::memory_order_relaxed) : juce::int64{0};
            const double seconds = static_cast<double>(s) / 48000.0;
            const double ppq = seconds * 2.0;
            info.setBpm(120.0);
            info.setTimeSignature(TimeSignature{});
            info.setTimeInSamples(s);
            info.setTimeInSeconds(seconds);
            info.setPpqPosition(ppq);
            info.setPpqPositionOfLastBarStart(std::floor(ppq / 4.0) * 4.0);
            info.setIsPlaying(playing);
            return info;
        }
    } head;
    head.playing = mode == "playing" || mode == "both";
    head.moving = mode == "moving" || mode == "both";

    PluginHost host;
    juce::OwnedArray<juce::PluginDescription> found;
    host.vst3Format()->findAllTypesForFile(found, path);
    const juce::PluginDescription* pick = nullptr;
    for (auto* d : found)
        if (d->name.equalsIgnoreCase(nameFilter) || (pick == nullptr && d->name.containsIgnoreCase(nameFilter)))
            pick = d;
    if (pick == nullptr) {
        std::printf("not found: %s\n", nameFilter.toRawUTF8());
        return 2;
    }
    juce::String error;
    constexpr double rate = 48000.0;
    constexpr int block = 256;
    auto inst = host.create(*pick, rate, block, error);
    if (inst == nullptr) {
        std::printf("cannot create: %s\n", error.toRawUTF8());
        return 3;
    }
    inst->setPlayHead(&head);
    inst->prepareToPlay(rate, block);

    // 流す音。WAV があれば繰り返し、なければ拍のある雑音と和音
    juce::AudioBuffer<float> loop;
    if (wav.existsAsFile()) {
        juce::WavAudioFormat format;
        if (std::unique_ptr<juce::AudioFormatReader> reader{format.createReaderFor(wav.createInputStream().release(), true)}) {
            loop.setSize(2, static_cast<int>(reader->lengthInSamples));
            reader->read(&loop, 0, loop.getNumSamples(), 0, true, true);
            std::printf("loop %s %.1f s at %.0f Hz\n", wav.getFileName().toRawUTF8(), loop.getNumSamples() / reader->sampleRate, reader->sampleRate);
        }
    }
    if (loop.getNumSamples() == 0) {
        loop.setSize(2, static_cast<int>(rate * 8.0));
        juce::Random random(7);
        float pink = 0.0f;
        for (int i = 0; i < loop.getNumSamples(); ++i) {
            const double t = i / rate;
            const double beat = std::fmod(t, 0.5) / 0.5;
            const float env = static_cast<float>(0.35 + 0.65 * std::exp(-5.0 * beat));
            pink = 0.97f * pink + 0.03f * (random.nextFloat() * 2.0f - 1.0f);
            const float chord = static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 110.0 * t) + 0.6 * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t) + 0.4 * std::sin(2.0 * juce::MathConstants<double>::pi * 554.4 * t));
            const float v = env * (0.18f * chord + 1.2f * pink);
            loop.setSample(0, i, v);
            loop.setSample(1, i, v);
        }
    }

    struct Feeder final : juce::Thread {
        Feeder(juce::AudioProcessor& p, Head& h, const juce::AudioBuffer<float>& l) : juce::Thread("feeder"), plugin(p), head(h), source(l) {}
        void run() override
        {
            const int total = juce::jmax(plugin.getTotalNumInputChannels(), plugin.getTotalNumOutputChannels(), 2);
            juce::AudioBuffer<float> buffer(total, block);
            juce::MidiBuffer midi;
            int at = 0;
            const auto blockTicks = juce::Time::secondsToHighResolutionTicks(block / rate);
            auto next = juce::Time::getHighResolutionTicks();
            while (!threadShouldExit()) {
                buffer.clear();
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < block; ++i)
                        buffer.setSample(c, i, source.getSample(c, (at + i) % source.getNumSamples()));
                at = (at + block) % source.getNumSamples();
                plugin.processBlock(buffer, midi);
                head.samples.fetch_add(block, std::memory_order_relaxed);
                blocks.fetch_add(1, std::memory_order_relaxed);
                outPeak.store(juce::jmax(outPeak.load(std::memory_order_relaxed), buffer.getMagnitude(0, 0, block)), std::memory_order_relaxed);
                next += blockTicks;
                while (juce::Time::getHighResolutionTicks() < next) {
                    if (threadShouldExit())
                        return;
                    juce::Thread::yield();
                }
            }
        }
        juce::AudioProcessor& plugin;
        Head& head;
        const juce::AudioBuffer<float>& source;
        std::atomic<long long> blocks{0};
        std::atomic<float> outPeak{0.0f};
    } feeder(*inst, head, loop);
    feeder.startThread(juce::Thread::Priority::highest);

    struct Window final : juce::DocumentWindow {
        Window() : juce::DocumentWindow("assistant check", juce::Colours::white, juce::DocumentWindow::closeButton) { setUsingNativeTitleBar(true); }
        void closeButtonPressed() override {}
        float getDesktopScaleFactor() const override { return 1.0f; }
    } window;
    juce::AudioProcessorEditor* editor = inst->createEditorIfNeeded();
    if (editor == nullptr) {
        std::printf("no editor\n");
        feeder.stopThread(2000);
        return 4;
    }
    window.setContentOwned(editor, true);
    window.setResizable(editor->isResizable(), false);
    window.centreWithSize(window.getWidth(), window.getHeight());
    window.setVisible(true);
    window.toFront(true);
    std::printf("mode %s window %dx%d plugin %s\n", mode.toRawUTF8(), window.getWidth(), window.getHeight(), pick->name.toRawUTF8());
    std::fflush(stdout);
    for (int s = 0; s < holdSeconds; s += 5) {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5000);
        std::printf("t=%d blocks=%lld peak=%.1f dB\n", s + 5, feeder.blocks.load(), juce::Decibels::gainToDecibels(feeder.outPeak.exchange(0.0f)));
        std::fflush(stdout);
    }
    feeder.stopThread(2000);
    window.clearContentComponent();
    // 解析の結果を残す。--assistant-null で音の比べに使う
    if (const auto keep = juce::File::getCurrentWorkingDirectory().getChildFile(juce::File::createLegalFileName(pick->name) + "-" + mode + ".state"); true) {
        juce::MemoryBlock state;
        inst->getStateInformation(state);
        keep.replaceWithData(state.getData(), state.getSize());
        std::printf("state %s %d bytes\n", keep.getFullPathName().toRawUTF8(), static_cast<int>(state.getSize()));
    }
    inst->releaseResources();
    inst.reset();
    return 0;
}

// 本体と同じ部品（VstSlot と VstWindow）で iZotope の VST の窓を開いて音を流す（仕様書 2.59）。画面の操作は人か別のスクリプトが行う
int assistantReal(const juce::String& path, const juce::String& nameFilter, int holdSeconds, bool offscreen, bool otherMaker)
{
    PluginHost host;
    juce::OwnedArray<juce::PluginDescription> found;
    host.vst3Format()->findAllTypesForFile(found, path);
    const juce::PluginDescription* pick = nullptr;
    for (auto* d : found)
        if (d->name.equalsIgnoreCase(nameFilter) || (pick == nullptr && d->name.containsIgnoreCase(nameFilter)))
            pick = d;
    if (pick == nullptr)
        return 2;
    constexpr double rate = 48000.0;
    constexpr int block = 256;
    auto slot = std::make_shared<VstSlot>();
    slot->description = *pick;
    juce::String error;
    auto inst = host.create(*pick, rate, block, error);
    if (!slot->attach(std::move(inst), rate, block, error)) {
        std::printf("cannot load: %s\n", error.toRawUTF8());
        return 3;
    }
    // 比べるために、同じ VST をほかのメーカーの名前で開ける
    if (otherMaker)
        slot->description.manufacturerName = "Other";
    std::printf("rolls while the window is open: %d\n", slot->rollsWhileWindowOpen() ? 1 : 0);
    const auto readParameters = [&] {
        std::vector<float> values;
        for (auto* p : slot->instance()->getParameters())
            values.push_back(p->getValue());
        return values;
    };
    const auto parametersBefore = readParameters();
    VstWindow::offscreenForTest() = offscreen;
    struct Feeder final : juce::Thread {
        explicit Feeder(VstSlot& s) : juce::Thread("feeder"), slot(s) {}
        void run() override
        {
            std::vector<float> left(block), right(block);
            float* io[2] = {left.data(), right.data()};
            juce::Random random(7);
            float pink = 0.0f;
            long long at = 0;
            const auto blockTicks = juce::Time::secondsToHighResolutionTicks(block / rate);
            auto next = juce::Time::getHighResolutionTicks();
            while (!threadShouldExit()) {
                for (int i = 0; i < block; ++i, ++at) {
                    const double t = static_cast<double>(at) / rate;
                    const float env = static_cast<float>(0.35 + 0.65 * std::exp(-5.0 * (std::fmod(t, 0.5) / 0.5)));
                    pink = 0.97f * pink + 0.03f * (random.nextFloat() * 2.0f - 1.0f);
                    left[static_cast<size_t>(i)] = right[static_cast<size_t>(i)] = env * (0.18f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 110.0 * t)) + 1.2f * pink);
                }
                slot.process(io, block);
                next += blockTicks;
                while (juce::Time::getHighResolutionTicks() < next) {
                    if (threadShouldExit())
                        return;
                    juce::Thread::yield();
                }
            }
        }
        VstSlot& slot;
    } feeder(*slot);
    feeder.startThread(juce::Thread::Priority::highest);
    {
        VstWindow window(slot, [] {});
        window.setName("assistant check");
        if (!offscreen)
            window.toFront(true);
        std::printf("window %dx%d notice [%s] threw %d\n", window.getWidth(), window.getHeight(), window.noticeShown().toRawUTF8(), window.threwWhileShowing() ? 1 : 0);
        std::fflush(stdout);
        juce::MessageManager::getInstance()->runDispatchLoopUntil(holdSeconds * 1000);
        const auto during = *slot->playHeadForTest().getPosition();
        std::printf("while open: playing %d position %lld\n", during.getIsPlaying() ? 1 : 0, static_cast<long long>(*during.getTimeInSamples()));
    }
    const auto after = *slot->playHeadForTest().getPosition();
    std::printf("after closing: playing %d position %lld\n", after.getIsPlaying() ? 1 : 0, static_cast<long long>(*after.getTimeInSamples()));
    feeder.stopThread(2000);
    const auto parametersAfter = readParameters();
    int moved = 0;
    for (size_t i = 0; i < std::min(parametersBefore.size(), parametersAfter.size()); ++i)
        moved += parametersBefore[i] != parametersAfter[i] ? 1 : 0;
    std::printf("parameters moved by the analysis: %d of %d\n", moved, static_cast<int>(parametersAfter.size()));
    std::fflush(stdout);
    return 0;
}

// 再生中と伝えると音が変わるかを測る（仕様書 2.59）。同じ中身の VST を 3 つ作って同じ音を通す。
// A はずっと止まった形。B も同じ形で、A との差が VST 自身の揺れ。C は途中の 4〜8 秒だけ再生中と伝える
int assistantNull(const juce::String& path, const juce::String& nameFilter, const juce::File& stateFile)
{
    struct Head final : juce::AudioPlayHead {
        std::atomic<bool> playing{false};
        juce::int64 samples = 0;
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo info;
            const juce::int64 s = playing.load() ? samples : juce::int64{0};
            const double seconds = static_cast<double>(s) / 48000.0;
            info.setBpm(120.0);
            info.setTimeSignature(TimeSignature{});
            info.setTimeInSamples(s);
            info.setTimeInSeconds(seconds);
            info.setPpqPosition(seconds * 2.0);
            info.setPpqPositionOfLastBarStart(std::floor(seconds * 0.5) * 4.0);
            info.setIsPlaying(playing.load());
            return info;
        }
    };
    PluginHost host;
    juce::OwnedArray<juce::PluginDescription> found;
    host.vst3Format()->findAllTypesForFile(found, path);
    const juce::PluginDescription* pick = nullptr;
    for (auto* d : found)
        if (d->name.equalsIgnoreCase(nameFilter) || (pick == nullptr && d->name.containsIgnoreCase(nameFilter)))
            pick = d;
    if (pick == nullptr)
        return 2;
    constexpr double rate = 48000.0;
    constexpr int block = 256;
    juce::MemoryBlock state;
    if (stateFile.existsAsFile())
        stateFile.loadFileAsData(state);
    Head heads[3];
    std::unique_ptr<juce::AudioPluginInstance> plugins[3];
    for (int i = 0; i < 3; ++i) {
        juce::String error;
        plugins[i] = host.create(*pick, rate, block, error);
        if (plugins[i] == nullptr) {
            std::printf("cannot create: %s\n", error.toRawUTF8());
            return 3;
        }
        plugins[i]->setPlayHead(&heads[i]);
        if (state.getSize() > 0)
            plugins[i]->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        plugins[i]->prepareToPlay(rate, block);
    }
    std::printf("%s latency %d state %d bytes\n", pick->name.toRawUTF8(), plugins[0]->getLatencySamples(), static_cast<int>(state.getSize()));
    // VST の裏の作業が終わるのを待つ
    juce::MessageManager::getInstance()->runDispatchLoopUntil(2000);
    const int total = juce::jmax(plugins[0]->getTotalNumInputChannels(), plugins[0]->getTotalNumOutputChannels(), 2);
    juce::AudioBuffer<float> buffers[3];
    for (auto& b : buffers)
        b.setSize(total, block);
    juce::MidiBuffer midi;
    juce::Random random(7);
    float pink = 0.0f;
    long long at = 0;
    constexpr int seconds = 12;
    double diffB[seconds] = {}, diffC[seconds] = {}, level[seconds] = {};
    for (int b = 0; b < static_cast<int>(seconds * rate) / block; ++b) {
        const double second = at / rate;
        heads[2].playing.store(second >= 4.0 && second < 8.0);
        if (second >= 4.0 && second < 8.0)
            heads[2].samples += block;
        else
            heads[2].samples = 0;
        for (auto& buffer : buffers)
            buffer.clear();
        for (int i = 0; i < block; ++i) {
            const double t = (at + i) / rate;
            const float env = static_cast<float>(0.35 + 0.65 * std::exp(-5.0 * (std::fmod(t, 0.5) / 0.5)));
            pink = 0.97f * pink + 0.03f * (random.nextFloat() * 2.0f - 1.0f);
            const float v = env * (0.18f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 110.0 * t) + 0.6 * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t)) + 1.2f * pink);
            for (auto& buffer : buffers) {
                buffer.setSample(0, i, v);
                buffer.setSample(1, i, v);
            }
        }
        for (int i = 0; i < 3; ++i)
            plugins[i]->processBlock(buffers[i], midi);
        const int s = juce::jmin(seconds - 1, static_cast<int>(second));
        for (int i = 0; i < block; ++i) {
            level[s] = juce::jmax(level[s], static_cast<double>(std::abs(buffers[0].getSample(0, i))));
            diffB[s] = juce::jmax(diffB[s], static_cast<double>(std::abs(buffers[0].getSample(0, i) - buffers[1].getSample(0, i))));
            diffC[s] = juce::jmax(diffC[s], static_cast<double>(std::abs(buffers[0].getSample(0, i) - buffers[2].getSample(0, i))));
        }
        at += block;
        // 裏の作業が動くように、1 秒に 1 回だけ画面のスレッドを回す
        if (at % (static_cast<long long>(rate / block) * block) == 0)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
    }
    const auto db = [](double v) { return v > 0.0 ? 20.0 * std::log10(v) : -999.0; };
    for (int s = 0; s < seconds; ++s)
        std::printf("%2d s  peak %7.1f dB  same form %7.1f dB  told playing %7.1f dB%s\n", s, db(level[s]), db(diffB[s]), db(diffC[s]), s >= 4 && s < 8 ? "  (playing)" : "");
    for (auto& p : plugins) {
        p->releaseResources();
        p.reset();
    }
    return 0;
}

// SYNCROOM の VST3 で本体が落ちる報告（2026-11-11）を調べるとき用。どこまで進んだかをその都度書き出すので、
// 落ちても最後の行で場所が分かる。mode が "app" なら本体と同じ VstSlot の形、"raw" なら VST の既定のバスのまま
// 全部の通り道に入れ物を渡す
int processSteps(const juce::String& path, const juce::String& mode, double rate, int block)
{
    auto step = [](const juce::String& what) {
        std::printf("  [%s]\n", what.toRawUTF8());
        std::fflush(stdout);
    };
    auto describeBuses = [](juce::AudioPluginInstance& p) {
        for (const bool in : {true, false})
            for (int b = 0; b < p.getBusCount(in); ++b)
                std::printf("    %s bus %d: %d channels, enabled %d\n", in ? "in" : "out", b, p.getChannelCountOfBus(in, b), p.getBus(in, b)->isEnabled() ? 1 : 0);
        std::fflush(stdout);
    };
    PluginHost host;
    juce::OwnedArray<juce::PluginDescription> found;
    (PluginHost::isVst2Path(path) ? host.vst2Format() : host.vst3Format())->findAllTypesForFile(found, path);
    if (found.isEmpty()) {
        std::printf("not a plugin: %s\n", path.toRawUTF8());
        return 2;
    }
    const auto d = *found[0];
    step("create " + d.name + " " + d.pluginFormatName + " " + d.version);
    juce::String error;
    auto inst = host.create(d, rate, block, error);
    if (inst == nullptr) {
        std::printf("could not create: %s\n", error.toRawUTF8());
        return 3;
    }
    const int blocks = static_cast<int>(rate * 3.0) / block;
    VoiceSignal sig(rate);
    if (mode == "app") {
        auto slot = std::make_shared<VstSlot>();
        slot->description = d;
        step("attach (app layout)");
        if (!slot->attach(std::move(inst), rate, block, error)) {
            std::printf("attach failed: %s\n", error.toRawUTF8());
            return 4;
        }
        describeBuses(*slot->instance());
        std::printf("    totalChannels %d\n", slot->totalChannels());
        Io io(block);
        for (int b = 0; b < blocks; ++b) {
            if (b < 3 || b % 100 == 0)
                step("process " + juce::String(b));
            sig.fill(io.p[0], io.p[1], block);
            slot->process(io.p, block);
        }
        step("release");
        slot.reset();
        step("done");
        return 0;
    }
    describeBuses(*inst);
    const int total = std::max(inst->getTotalNumInputChannels(), inst->getTotalNumOutputChannels());
    step("prepare " + juce::String(total) + " channels");
    inst->setRateAndBufferSizeDetails(rate, block);
    inst->prepareToPlay(rate, block);
    juce::AudioBuffer<float> buffer(total, block);
    juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b) {
        if (b < 3 || b % 100 == 0)
            step("process " + juce::String(b));
        buffer.clear();
        sig.fill(buffer.getWritePointer(0), buffer.getWritePointer(1), block);
        inst->processBlock(buffer, midi);
    }
    step("release");
    inst->releaseResources();
    inst.reset();
    step("done");
    return 0;
}

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    juce::ScopedJuceInitialiser_GUI gui;
    // 保存はその場で書く。保存の直後にファイルを読む前からの試験のため（裏で書く形は test_app の saveWriter2124・仕様書 2.124）
    SaveWriter::writeInPlaceForTests.store(true);
    // 日本語のパスを壊さないように、ワイド文字のまま受け取る
    juce::StringArray args;
    int wideCount = 0;
    if (auto** wide = CommandLineToArgvW(GetCommandLineW(), &wideCount)) {
        for (int i = 1; i < wideCount; ++i)
            args.add(juce::String(wide[i]));
        LocalFree(wide);
    }

    if (args[0] == "--scan-one") {
        PluginHost host;
        return host.runScanChild(args[1], juce::File(args[2]));
    }
    if (args[0] == "--crash-load-child")
        return crashLoadChild(juce::File(args[1]));
    if (args[0] == "--hang-child")
        return hangChild();
    if (args[0] == "--compat-one") {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        const auto result = compatOne(args[1]);
        return juce::File(args[2]).replaceWithText(juce::JSON::toString(result)) ? 0 : 5;
    }
    if (args[0] == "--compat-lite")
        return compatLite(juce::File(args[1]), juce::File(args[2]));
    if (args[0] == "--buses") {
        // 入出力の形が合わない VST を調べるとき用
        PluginHost host;
        auto* format = PluginHost::isVst2Path(args[1]) ? host.vst2Format() : host.vst3Format();
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile(found, args[1]);
        for (auto* d : found) {
            juce::String error;
            auto inst = host.create(*d, 48000.0, 512, error);
            std::printf("%s: %s\n", d->name.toRawUTF8(), error.toRawUTF8());
            if (inst == nullptr)
                continue;
            for (const bool in : {true, false})
                for (int b = 0; b < inst->getBusCount(in); ++b)
                    std::printf("  %s bus %d: %s, %d channels, enabled %d\n", in ? "in" : "out", b, inst->getBus(in, b)->getCurrentLayout().getDescription().toRawUTF8(), inst->getChannelCountOfBus(in, b), inst->getBus(in, b)->isEnabled() ? 1 : 0);
        }
        return 0;
    }
    if (args[0] == "--process-steps")
        return processSteps(args[1], args[2], args[3].getDoubleValue(), args[4].getIntValue());
    if (args[0] == "--open-window")
        return openWindowCheck(args[1], args[2], args.contains("--offscreen"), 4000);
    if (args[0] == "--assistant-check")
        return assistantCheck(args[1], args[2], args[3], args[4].getIntValue(), juce::File(args[5]));
    if (args[0] == "--assistant-null")
        return assistantNull(args[1], args[2], juce::File(args[3]));
    if (args[0] == "--assistant-real")
        return assistantReal(args[1], args[2], args[3].getIntValue(), args.contains("--offscreen"), args.contains("--other-maker"));
    if (args[0] == "--state-drift")
        return stateDrift(juce::File(args[1]), args[2]);
    if (args[0] == "--send-echo")
        return sendEcho(juce::File(args[1]), args[2] == "old");
    if (args[0] == "--real-save")
        return realSave(juce::File(args[1]), args[2].getDoubleValue());
    if (args[0] == "--third-party")
        return runThirdParty(juce::File(args[1]), juce::File(args[2]), args[3].getIntValue() > 0 ? args[3].getIntValue() : 4, args[4]);
    if (args[0] == "--compat") {
        juce::StringArray paths;
        for (int i = 2; i < args.size(); ++i)
            paths.add(args[i]);
        return runCompat(paths, juce::File(args[1]));
    }

    PluginHost host;
    testWatchdog();
    testScan();
    testLegacy(host);
    testSlot(host);
    testEngine();
    testThrowingPlugins();
    testLoadRowKeepsMark();
    testRemoveWhileLoading();
    testMovedPlugin();
    testBackupUnknownPlugin();
    testBackupNetworkPaths();
    testIgnoredState();
    testThrowingWindows();
    testRollingWhileWindowOpen();
    testSession();
    testSaves();
    testRedesign();
    testSelfChanging();
    testHang();
    std::printf("\n合格 %d / 不合格 %d\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
