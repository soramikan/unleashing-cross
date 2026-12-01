// 操作込みの耐久試験（仕様書 13 章・15.1）。本物の本体を、人の代わりに画面の部品を押しながら動かし続ける。
// 実際のマウスは動かさず、部品へ直接イベントを渡す。VST の窓は画面の外に開く。
// 音はヘッドホンへ出さず、OBS へも渡さない。保存は専用のフォルダーだけを使う。
//   test_soak --seconds 3600 --data <フォルダー> [--asio] [--seed 1] [--vst "名前;名前"]
//   --asio を付けると本物の機材を開く。付けなければ機材の代わりの部品で動かす
//   --show は本物の窓を出して描かせる。--mouse は本物のマウスとキーで窓を触る（人が PC を使っていないときだけ）
//   --real-rate は本物の機材のサンプルレートも変える。終わるときに 48 kHz へ戻す
//   --ops "add send;add vst;vst window" はその操作だけを繰り返す。--format VST3 は VST3 だけを使う
#include "../work_temp.h"
#include <JuceHeader.h>

#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/AppCore.h"
#include "../../src/app/ui/MainComponent.h"

#include <psapi.h>     // windows.h の後に読む
#include <shellapi.h>
#include <dbghelp.h>
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "dbghelp.lib")

using namespace unleashing;
using namespace unleashing::ui;

namespace {

// --ops で選んだ操作だけを繰り返す。空なら全部
juce::StringArray g_onlyOps;
// --format で選んだ形式。名前で探すと先に並ぶ旧形式を選ぶので、そのときは行を直接選ぶ
juce::String g_onlyFormat;

// 止まったスレッドの呼び出し履歴を記録へ残す。どの DLL の中で止まったかを見るため
juce::String stackOf(HANDLE thread)
{
    HANDLE process = GetCurrentProcess();
    static const bool symbolsReady = [process] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        return SymInitialize(process, nullptr, TRUE) != FALSE;
    }();
    juce::ignoreUnused(symbolsReady);
    DWORD64 addresses[48] = {};
    int count = 0;
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        CONTEXT context{};
        context.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(thread, &context)) {
            STACKFRAME64 frame{};
            frame.AddrPC.Offset = context.Rip;
            frame.AddrPC.Mode = AddrModeFlat;
            frame.AddrFrame.Offset = context.Rbp;
            frame.AddrFrame.Mode = AddrModeFlat;
            frame.AddrStack.Offset = context.Rsp;
            frame.AddrStack.Mode = AddrModeFlat;
            while (count < 48 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && frame.AddrPC.Offset != 0)
                addresses[count++] = frame.AddrPC.Offset;
        }
        ResumeThread(thread);
    }
    juce::String text;
    for (int i = 0; i < count; ++i) {
        char module[MAX_PATH] = "?";
        HMODULE handle = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(addresses[i]), &handle))
            GetModuleFileNameA(handle, module, MAX_PATH);
        char buffer[sizeof(SYMBOL_INFO) + 256] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD64 displacement = 0;
        const bool named = SymFromAddr(process, addresses[i], &displacement, symbol) != FALSE;
        text << "  " << juce::File(juce::String(module)).getFileName() << " " << (named ? juce::String(symbol->Name) : juce::String::toHexString(static_cast<juce::int64>(addresses[i]))) << "\n";
    }
    return text;
}

// このプロセスが出している Windows の窓（VST の説明や認証・ファイルを選ぶ窓）を閉じる。中のボタンは押さない
int closeOwnDialogs()
{
    struct Found {
        std::vector<HWND> list;
    } found;
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        wchar_t name[16] = {};
        GetClassNameW(hwnd, name, 16);
        if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && wcscmp(name, L"#32770") == 0)
            reinterpret_cast<Found*>(data)->list.push_back(hwnd);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    for (auto* hwnd : found.list)
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return static_cast<int>(found.list.size());
}

class FakeDevice;
FakeDevice* g_fakeDevice = nullptr;   // 画面のスレッドだけが触る

// 機材の代わり。実時間で音のコールバックを呼ぶ
class FakeDevice final : public juce::AudioIODevice {
public:
    FakeDevice(double rate, int block) : juce::AudioIODevice("Fake", "Fake"), rate_(rate), block_(block) { g_fakeDevice = this; }
    ~FakeDevice() override
    {
        close();
        if (g_fakeDevice == this)
            g_fakeDevice = nullptr;
    }

    // ASIO 設定でバッファやレートを変えたときと同じ流れ。止めて、新しい値で、同じ相手へつなぎ直す
    void restartWith(double rate, int block)
    {
        auto* callback = callback_;
        stop();
        rate_ = rate;
        block_ = block;
        if (callback != nullptr)
            start(callback);
    }

    // 機材が止まったときと同じ。コールバックを呼ばなくなる
    void stallFor(int ms) { stallUntil_.store(PcCapture::qpcSeconds() + ms / 1000.0); }


    juce::StringArray getOutputChannelNames() override { return {"Out 1", "Out 2", "Out 3", "Out 4"}; }
    juce::StringArray getInputChannelNames() override { return {"In 1", "In 2", "In 3", "In 4"}; }
    juce::Array<double> getAvailableSampleRates() override { return {44100.0, 48000.0, 96000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {64, 128, 256, 512}; }
    int getDefaultBufferSize() override { return block_; }
    juce::String open(const juce::BigInteger&, const juce::BigInteger&, double rate, int block) override
    {
        rate_ = rate;
        block_ = block;
        open_ = true;
        return {};
    }
    void close() override
    {
        stop();
        open_ = false;
    }
    bool isOpen() override { return open_; }
    void start(juce::AudioIODeviceCallback* callback) override
    {
        stop();
        callback_ = callback;
        callback_->audioDeviceAboutToStart(this);
        running_.store(true);
        thread_ = std::thread([this] { run(); });
    }
    void stop() override
    {
        if (running_.exchange(false)) {
            thread_.join();
            if (callback_ != nullptr)
                callback_->audioDeviceStopped();
        }
        callback_ = nullptr;
    }
    bool isPlaying() override { return running_.load(); }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return block_; }
    double getCurrentSampleRate() override { return rate_; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return 15; }
    juce::BigInteger getActiveInputChannels() const override { return 15; }
    int getOutputLatencyInSamples() override { return 128; }
    int getInputLatencyInSamples() override { return 128; }

private:
    void run()
    {
        // 代わりの機材では、間に合わなかった回数は当てにしない。ほかのアプリの邪魔をしないことを優先する
        std::vector<std::vector<float>> in(4, std::vector<float>(static_cast<size_t>(block_), 0.0f)), out(4, std::vector<float>(static_cast<size_t>(block_), 0.0f));
        const float* inPtr[4] = {in[0].data(), in[1].data(), in[2].data(), in[3].data()};
        float* outPtr[4] = {out[0].data(), out[1].data(), out[2].data(), out[3].data()};
        juce::AudioIODeviceCallbackContext context{};
        const double step = block_ / rate_;
        double next = PcCapture::qpcSeconds();
        while (running_.load()) {
            if (PcCapture::qpcSeconds() < stallUntil_.load()) {
                Sleep(5);
                next = PcCapture::qpcSeconds();
                continue;
            }
            callback_->audioDeviceIOCallbackWithContext(inPtr, 4, outPtr, 4, block_, context);
            next += step;
            const double wait = next - PcCapture::qpcSeconds();
            if (wait > 0.002)
                Sleep(static_cast<DWORD>(wait * 1000.0));
            else if (wait < -1.0)
                next = PcCapture::qpcSeconds();
        }
    }

    double rate_;
    int block_;
    bool open_ = false;
    std::atomic<bool> running_{false};
    std::atomic<double> stallUntil_{0.0};
    std::thread thread_;
    juce::AudioIODeviceCallback* callback_ = nullptr;
};

template <class T>
void findAll(juce::Component& c, std::vector<T*>& out)
{
    for (auto* child : c.getChildren()) {
        if (!child->isVisible())
            continue;
        if (auto* found = dynamic_cast<T*>(child))
            out.push_back(found);
        findAll(*child, out);
    }
}

juce::MouseEvent mouse(juce::Component& c, juce::Point<int> at, juce::Point<int> down, bool dragged = false)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at.toFloat(), {}, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, down.toFloat(), now, 1, dragged);
}

void click(juce::Component& c, juce::Point<int> at)
{
    c.mouseDown(mouse(c, at, at));
    c.mouseUp(mouse(c, at, at));
}

void run(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

std::atomic<const char*> g_currentOp{"start"};
std::atomic<double> g_opStartedAt{0.0};
wchar_t g_crashFile[MAX_PATH] = {};

LONG WINAPI reportCrash(EXCEPTION_POINTERS* info)
{
    const void* address = info->ExceptionRecord->ExceptionAddress;
    HMODULE module = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module))
        GetModuleFileNameW(module, name, MAX_PATH);
    // 落ちた場所の呼び出しの道筋も残す（モジュール＋位置）。地図付きで作り直せば関数と行が分かる
    DWORD64 frames[32] = {};
    const int count = walkStoppedStack(*info->ContextRecord, frames, 32);
    if (FILE* f = _wfopen(g_crashFile, L"w")) {
        fprintf(f, "crash during %s\n", g_currentOp.load());
        fwprintf(f, L"code=%08X module=%s offset=0x%llX\n", static_cast<unsigned>(info->ExceptionRecord->ExceptionCode), name,
                 static_cast<unsigned long long>(reinterpret_cast<DWORD64>(address) - reinterpret_cast<DWORD64>(module)));
        fprintf(f, "thread %lu\nframes:", GetCurrentThreadId());
        for (int i = 0; i < count; ++i) {
            HMODULE m = nullptr;
            wchar_t path[MAX_PATH] = L"?";
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(frames[i]), &m))
                GetModuleFileNameW(m, path, MAX_PATH);
            const wchar_t* shortName = wcsrchr(path, L'\\');
            fwprintf(f, L" %s+0x%llX", shortName != nullptr ? shortName + 1 : path, static_cast<unsigned long long>(m != nullptr ? frames[i] - reinterpret_cast<DWORD64>(m) : frames[i]));
        }
        fprintf(f, "\n");
        fclose(f);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// 画面のスレッドが止まった長さを測る。カクつきの目安
class ScreenStalls final : private juce::Timer {
public:
    ScreenStalls()
    {
        last_ = PcCapture::qpcSeconds();
        startTimerHz(60);
    }

    void take(juce::String& text)
    {
        text << ja("画面の止まり：0.1 秒以上 ") << over100_ << ja(" 回 / 0.5 秒以上 ") << over500_ << ja(" 回 / 2 秒以上 ") << over2000_ << ja(" 回 / 一番長い ") << juce::roundToInt(worst_ * 1000.0) << " ms\n";
        for (const auto& [name, ms] : worstByOp_)
            if (ms >= 200.0)
                text << "  " << name << " " << juce::roundToInt(ms) << " ms\n";
    }

private:
    void timerCallback() override
    {
        const double now = PcCapture::qpcSeconds();
        const double gap = now - last_;
        last_ = now;
        const juce::String op(g_currentOp.load());
        if (gap >= 0.1)
            ++over100_;
        if (gap >= 0.5)
            ++over500_;
        if (gap >= 2.0)
            ++over2000_;
        worst_ = std::max(worst_, gap);
        auto& w = worstByOp_[op];
        w = std::max(w, gap * 1000.0);
    }

    double last_ = 0.0;
    double worst_ = 0.0;
    long long over100_ = 0, over500_ = 0, over2000_ = 0;
    std::map<juce::String, double> worstByOp_;
};

// 本物のマウスとキー。押す先が自分の窓のときだけ押す。ほかのアプリには絶対に触らない
class RealInput {
public:
    explicit RealInput(juce::Component& window) : window_(window) {}

    static juce::Point<int> toPhysical(juce::Point<int> logical)
    {
        return juce::Desktop::getInstance().getDisplays().logicalToPhysical(logical);
    }

    bool canPress(juce::Point<int> physical) const
    {
        const POINT pt{physical.x, physical.y};
        HWND hit = WindowFromPoint(pt);
        return hit != nullptr && GetAncestor(hit, GA_ROOT) == static_cast<HWND>(window_.getWindowHandle());
    }

    static bool foregroundIsOurs()
    {
        HWND front = GetForegroundWindow();
        if (front == nullptr)
            return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(front, &pid);
        wchar_t name[32] = {};
        GetClassNameW(front, name, 32);
        return pid == GetCurrentProcessId() && wcsncmp(name, L"JUCE_", 5) == 0;
    }

    void moveTo(juce::Point<int> physical) const { SetCursorPos(physical.x, physical.y); }

    static void buttons(DWORD flags, DWORD data = 0)
    {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = flags;
        in.mi.mouseData = data;
        SendInput(1, &in, sizeof in);
    }

    // キーは自分の窓が前にあるときだけ送る
    static bool key(WORD vk)
    {
        if (!foregroundIsOurs())
            return false;
        INPUT in[2] = {};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = vk;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof in[0]);
        return true;
    }

    // 組み合わせのキー。自分の窓が前にあるときだけ送る
    static bool combo(const std::vector<WORD>& keys)
    {
        if (!foregroundIsOurs())
            return false;
        std::vector<INPUT> in(keys.size() * 2);
        for (size_t i = 0; i < keys.size(); ++i) {
            auto& down = in[i];
            auto& up = in[in.size() - 1 - i];
            down.type = up.type = INPUT_KEYBOARD;
            down.ki.wVk = up.ki.wVk = keys[i];
            up.ki.dwFlags = KEYEVENTF_KEYUP;
        }
        SendInput(static_cast<UINT>(in.size()), in.data(), sizeof in[0]);
        return true;
    }

private:
    juce::Component& window_;
};

class Soak {
public:
    Soak(AppCore& core, MainComponent& main, const juce::File& logFile, unsigned seed, bool fake, std::vector<juce::PluginDescription> pool, bool realRate = false)
        : core_(core), main_(main), log_(logFile), rng_(seed), fake_(fake), realRate_(realRate), input_(main), pool_(std::move(pool))
    {
        log_.deleteFile();
    }

    bool runFor(double seconds)
    {
        const double started = PcCapture::qpcSeconds();
        double nextReport = started;
        while (PcCapture::qpcSeconds() - started < seconds) {
            const double now = PcCapture::qpcSeconds();
            if (now >= nextReport) {
                report(now - started);
                nextReport += 60.0;
            }
            doOne();
            run(60);   // 画面は 1/30 秒ごとに追いつく
            check();
            run(pick(0, 340));
        }
        report(PcCapture::qpcSeconds() - started);
        return failures_ == 0;
    }

    // 本物のマウスとキーで窓を触り続ける（--mouse）
    void runMouseFor(double seconds)
    {
        const double started = PcCapture::qpcSeconds();
        double nextReport = started;
        startOutput_ = core_.headphoneOutputs().selected;
        while (PcCapture::qpcSeconds() - started < seconds) {
            const double now = PcCapture::qpcSeconds();
            if (now >= nextReport) {
                report(now - started);
                nextReport += 60.0;
            }
            g_opStartedAt.store(now);
            const long long overrunsBefore = core_.health().overruns;
            if (total_ % 300 == 60 && main_.overlay() == nullptr)
                padKeySelfTest();
            mouseStep();
            ++counts_[g_currentOp.load()];
            ++total_;
            run(pick(40, 220));
            overrunsByOp_[g_currentOp.load()] += core_.health().overruns - overrunsBefore;
            tidyUpAfterMouse();
            check();
        }
        report(PcCapture::qpcSeconds() - started);
        // 残った窓やメニューを閉じてから終わる
        juce::PopupMenu::dismissAllActiveMenus();
        closeNativeDialogs();
        run(200);
        write(ja("マウスで押さなかった回数 ") + juce::String(skipped_) + ja(" / 閉じた Windows の窓 ") + juce::String(nativeDialogs_));
    }

    void restoreRate()
    {
        if (!realRate_)
            return;
        const auto rates = core_.sampleRates();
        const int at = rates.items.indexOf("48 kHz");
        if (at >= 0)
            core_.selectSampleRate(at);
        else
            fail("48 kHz is not in the list");
        run(1000);
        write("rate back to " + core_.sampleRates().items[core_.sampleRates().selected]);
    }

    void finish()
    {
        juce::String text;
        text << "\n" << ja("操作の回数（その操作の間に間に合わなかった回数）") << "\n";
        for (const auto& [name, count] : counts_)
            text << "  " << name << " " << count << " (" << overrunsByOp_[name] << ")\n";
        const auto h = core_.health();
        text << ja("合計 ") << total_ << ja(" 回 / 異常 ") << failures_ << ja(" / 間に合わなかった ") << h.overruns << ja(" / PC の音の尽き ") << h.pcUnderruns << ja(" / あふれ ") << h.pcOverflows << ja(" / BGM の読み遅れ ") << h.bgmUnderruns << ja(" / 止まりの表示 ") << stallSeen_ << ja(" 回") << "\n";
        stalls_.take(text);
        write(text);
    }

    int failures() const { return failures_; }

private:
    using Op = std::function<void()>;

    int pick(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng_); }
    template <class T>
    T* any(std::vector<T*>& list) { return list.empty() ? nullptr : list[static_cast<size_t>(pick(0, static_cast<int>(list.size()) - 1))]; }

public:
    void setSongs(const juce::StringArray& songs) { songs_ = songs; }

private:
    void write(const juce::String& text)
    {
        log_.appendText(text + "\n", false, false, "\n");
    }

    void fail(const juce::String& what)
    {
        ++failures_;
        write("FAIL " + what + " (op " + g_currentOp.load() + ")");
    }

    void report(double elapsed)
    {
        const auto h = core_.health();
        PROCESS_MEMORY_COUNTERS_EX mem{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof mem);
        DWORD handles = 0;
        GetProcessHandleCount(GetCurrentProcess(), &handles);
        const auto gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        const auto user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        // 1 コアを 100 % として、前の報告からの負荷
        FILETIME createdAt{}, exitedAt{}, kernel{}, userTime{};
        GetProcessTimes(GetCurrentProcess(), &createdAt, &exitedAt, &kernel, &userTime);
        const auto ticks = [](const FILETIME& t) { return static_cast<double>((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 1e-7; };
        const double cpuNow = ticks(kernel) + ticks(userTime);
        const double cpuPercent = elapsed - lastReportAt_ > 1.0 ? (cpuNow - lastCpu_) / (elapsed - lastReportAt_) * 100.0 : 0.0;
        lastCpu_ = cpuNow;
        lastReportAt_ = elapsed;
        juce::String line;
        line << juce::String(elapsed / 60.0, 1) << " min  ops " << total_ << "  blocks " << h.blocks << "  overruns " << h.overruns << "  pc " << h.pcUnderruns << "/" << h.pcOverflows
             << "  bgm " << h.bgmUnderruns << "  vst " << h.vstCount << "  sends " << static_cast<int>(core_.sends().size()) << "  split " << (core_.voiceSplit() ? 1 : 0) << "  direct " << (core_.okeDirect() ? 1 : 0)
             << "  MB " << juce::String(static_cast<double>(mem.PrivateUsage) / 1048576.0, 0) << "  handles " << static_cast<int>(handles) << "  gdi " << static_cast<int>(gdi) << "  user " << static_cast<int>(user) << "  cpu " << juce::roundToInt(cpuPercent) << "%";
        if (h.wasapi)
            line << "  wasapi mic " << (h.micConnected ? "on" : "off") << " " << h.micUnderruns << "/" << h.micOverflows << " buffer " << juce::String(h.micTargetMs, 1) << " ms  pc excludes self " << (h.excludingSelf ? 1 : 0);
        if (h.problem.isNotEmpty())
            line << "  problem: " << h.problem;
        write(line);
    }

    // 音が止まっていないこと・画面の約束が守られていることを、操作のたびに確かめる
    void check()
    {
        const auto h = core_.health();
        if (h.stalled) {
            ++stallSeen_;
            if (stallSeen_ <= 20)
                write("note: stall shown after " + juce::String(g_currentOp.load()));
        }
        const double now = PcCapture::qpcSeconds();
        if (h.blocks != lastBlocks_) {
            lastBlocks_ = h.blocks;
            lastBlocksAt_ = now;
        } else if (now - lastBlocksAt_ > 20.0 && !silentReported_) {
            silentReported_ = true;
            fail("audio did not advance for 20 s");
        }
        if (static_cast<int>(core_.sends().size()) > kMaxSends)
            fail("too many sends");
        const bool direct = core_.okeDirect();
        if (main_.monitor().button(OkePost).blocked() != direct)
            fail("monitor buttons do not follow the listening mode");
        // PC の音を畳んでいる間は再生先の欄もアプリの選択も隠れる（仕様書 2.98）
        if (main_.master().okeFolded()) {
            if (main_.master().endpoint().isVisible() || main_.master().apps().isVisible())
                fail("folded PC column still shows the endpoint box");
        } else if (main_.master().endpoint().isVisible() == direct) {
            fail("endpoint box does not follow the listening mode");
        }
        if (main_.voiceStrip(1).isVisible() != core_.voiceSplit())
            fail("right strip does not follow the split");
        if (main_.monitor().button(BgmOut).blocked())
            fail("bgm monitor button must never be blocked");
        bool anySong = false;
        for (int row = 0; row < kJukeboxSongs; ++row)
            anySong = anySong || core_.songView(row).path.isNotEmpty();
        if (!anySong && core_.params().bgmTransport.load() != BgmPlayer::Stopped)
            fail("bgm is playing without a song");
    }

    bool waitOverlay(int timeoutMs = 30000)
    {
        for (int t = 0; t < timeoutMs; t += 20) {
            auto* overlay = main_.overlay();
            if (overlay == nullptr)
                return true;
            if (auto* choice = dynamic_cast<ChoicePanel*>(overlay)) {
                // 確認は進む方を選ぶ
                acceptChoice(*choice);
            }
            run(20);
        }
        fail("overlay did not close");
        main_.refreshNow(0.0f);
        return false;
    }

    void acceptChoice(ChoicePanel& choice)
    {
        // 目立つ色のボタン（進む方）を選ぶ。列の × の「はい」は左（仕様書 2.117）
        std::vector<BoxButton*> buttons;
        findAll(choice, buttons);
        if (buttons.empty() || !choice.onChoice)
            return;
        int pickIndex = static_cast<int>(buttons.size()) - 1;
        for (int i = 0; i < static_cast<int>(buttons.size()); ++i)
            if (choice.accented(i))
                pickIndex = i;
        choice.onChoice(pickIndex);
    }

    std::vector<Column> columns()
    {
        std::vector<Column> out{Column::Voice, Column::Oke, Column::Master};
        if (core_.voiceSplit())
            out.push_back(Column::VoiceRight);
        for (const auto& s : core_.sends())
            out.push_back(sendColumn(s.index));
        return out;
    }

    Column anyColumn()
    {
        const auto list = columns();
        return list[static_cast<size_t>(pick(0, static_cast<int>(list.size()) - 1))];
    }

    SlotList* listOf(Column col)
    {
        if (col == Column::Oke)
            return &main_.master().okeSlots();
        if (col == Column::Master)
            return &main_.master().masterSlots();
        if (col == Column::Voice)
            return main_.voiceStrip(0).folded() ? nullptr : &main_.voiceStrip(0).slots();
        if (col == Column::VoiceRight)
            return main_.voiceStrip(1).folded() ? nullptr : &main_.voiceStrip(1).slots();
        for (int i = 0; i < kMaxSends; ++i)
            if (sendColumn(i) == col)
                return main_.sendStrip(i).folded() ? nullptr : &main_.sendStrip(i).slots();
        return nullptr;
    }

    SlotRow* anyRow(Column& col)
    {
        col = anyColumn();
        auto* list = listOf(col);
        if (list == nullptr || list->rowCount() == 0)
            return nullptr;
        list->refresh();
        return list->row(pick(0, list->rowCount() - 1));
    }

    void doOne()
    {
        struct Entry {
            const char* name;
            int weight;
            void (Soak::*op)();
        };
        static const Entry table[] = {
            {"fader", 30, &Soak::opFader},   {"mute", 6, &Soak::opMute},         {"monitor", 8, &Soak::opMonitor},
            {"pan", 5, &Soak::opPan},        {"fold", 5, &Soak::opFold},         {"eq", 2, &Soak::opEq},
            {"add send", 3, &Soak::opAddSend}, {"remove send", 2, &Soak::opRemoveSend}, {"rename send", 1, &Soak::opRename},
            {"add vst", 6, &Soak::opAddVst}, {"remove vst", 4, &Soak::opRemoveVst}, {"toggle vst", 6, &Soak::opToggleVst},
            {"move vst", 3, &Soak::opMoveVst}, {"vst window", 4, &Soak::opWindow}, {"side chain", 4, &Soak::opKey},
            {"split", 3, &Soak::opSplit},    {"input", 2, &Soak::opInput},       {"oke mode", 2, &Soak::opOkeMode}, {"pc apps", 3, &Soak::opPcApps},
            {"endpoint", 1, &Soak::opEndpoint}, {"save", 3, &Soak::opSave},      {"switch save", 3, &Soak::opSwitch},
            {"settings", 2, &Soak::opSettings}, {"measure", 1, &Soak::opMeasure}, {"reopen", 1, &Soak::opReopen},
            {"sample rate", 1, &Soak::opRate}, {"bgm", 6, &Soak::opBgm}, {"extra output", 3, &Soak::opExtra}, {"slot target", 5, &Soak::opSlotTarget},
            {"slot parts", 8, &Soak::opSlotParts}, {"channel strip", 6, &Soak::opStripFx}, {"move column", 3, &Soak::opMoveColumn}, {"break", 3, &Soak::opBreak}, {"recorder", 5, &Soak::opRecorder},
            {"device restart", 2, &Soak::opDeviceRestart}, {"device stall", 1, &Soak::opDeviceStall}, {"look", 2, &Soak::opLook},
            {"auto gain", 3, &Soak::opAutoGain}, {"app column", 4, &Soak::opAppColumn},
        };
        // --ops で操作を絞ったときは、それ以外の重みを 0 にする
        const auto weightOf = [](const Entry& e) { return g_onlyOps.isEmpty() || g_onlyOps.contains(e.name) ? e.weight : 0; };
        int sum = 0;
        for (const auto& e : table)
            sum += weightOf(e);
        int r = pick(0, sum - 1);
        for (const auto& e : table) {
            if (weightOf(e) == 0)
                continue;
            r -= weightOf(e);
            if (r >= 0)
                continue;
            g_currentOp.store(e.name);
            g_opStartedAt.store(PcCapture::qpcSeconds());
            const long long overrunsBefore = core_.health().overruns;
            const double opStarted = PcCapture::qpcSeconds();
            (this->*e.op)();
            // 長く掛かった操作の名前を残す。音の処理の止まりと突き合わせる
            const double opMs = (PcCapture::qpcSeconds() - opStarted) * 1000.0;
            if (opMs >= 300.0)
                AppLog::instance().write("soak op " + juce::String(e.name) + " took " + juce::String(opMs, 0) + " ms");
            ++counts_[e.name];
            ++total_;
            waitOverlay();
            // どの操作の間に音の処理が間に合わなくなるかを残す
            overrunsByOp_[e.name] += core_.health().overruns - overrunsBefore;
            break;
        }
    }

    void opFader()
    {
        std::vector<GainControl*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            c->setDb(pick(0, 19) == 0 ? kMinusInfinityDb : static_cast<float>(pick(-48, 6)));
    }

    void opMute()
    {
        // マイクのミュートは 3 つのどれか（仕様書 2.115）
        std::vector<VoiceMuteButtons*> voices;
        findAll(main_, voices);
        if (!voices.empty() && pick(0, 2) == 0) {
            auto* c = any(voices);
            const int side = pick(0, 2);
            click(*c, side == 0 ? c->bigArea().getCentre() : c->smallArea(side == 2).isEmpty() ? c->bigArea().getCentre() : c->smallArea(side == 2).getCentre());
            return;
        }
        std::vector<MuteButton*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            click(*c, c->getLocalBounds().getCentre());
    }

    void opMonitor()
    {
        std::vector<MonitorButton*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            click(*c, c->getLocalBounds().getCentre());
    }

    void opPan()
    {
        std::vector<PanSlider*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            c->set(static_cast<float>(pick(-100, 100)) / 100.0f);
    }

    void opFold()
    {
        std::vector<FoldButton*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            click(*c, c->getLocalBounds().getCentre());
    }

    void opEq()
    {
        std::vector<SegSwitch*> list;
        findAll(main_, list);
        if (auto* c = any(list))
            click(*c, {pick(0, c->getWidth() - 1), 5});
    }

    // 別の出力（仕様書 8.4）。試験の音を本物の出力へ出さないように、代わりの機材の ASIO の行だけを選ぶ
    void opExtra()
    {
        if (!fake_)
            return;
        auto& box = main_.monitor().extraOutput();
        if (pick(0, 2) == 0) {
            box.choose(pick(0, 1) == 0 ? OutputBox::kSendMaster : OutputBox::kSendVoice);
            return;
        }
        const auto outputs = core_.extraOutputs();
        std::vector<int> allowed{0};
        for (int i = 1; i < outputs.items.size(); ++i)
            if (outputs.items[i].startsWith("ASIO "))
                allowed.push_back(i);
        box.choose(OutputBox::kFirstOutput + allowed[static_cast<size_t>(pick(0, static_cast<int>(allowed.size()) - 1))]);
    }

    // 出力の列（仕様書 2.57）。受け取るだけなので本物の出力へは何も出さない
    // 効果音と BGM の出力する場所（仕様書 2.62）。選び直しで音のスレッドが止まらないか。
    // 本物のスピーカーから音が出ないように、選ぶのは「配信に流れる音」と ASIO の組（試験の機材）だけ
    void opSlotTarget()
    {
        std::vector<std::pair<int, int>> slots;
        for (const auto& s : core_.sends())
            if (s.kind == SlotPad || s.kind == SlotJukebox)
                slots.emplace_back(s.index, s.kind);
        if (slots.empty()) {
            if (main_.addSendButton().isVisible())
                main_.addSlot(pick(0, 1) == 0 ? SlotPad : SlotJukebox);
            return;
        }
        const auto [slot, kind] = slots[static_cast<size_t>(pick(0, static_cast<int>(slots.size()) - 1))];
        const auto choice = core_.slotTargets(slot);
        std::vector<int> safe;
        for (int i = 0; i < choice.items.size(); ++i)
            if (i == 0 || choice.items[i].startsWith("ASIO "))
                safe.push_back(i);
        if (safe.empty())
            return;
        const int index = safe[static_cast<size_t>(pick(0, static_cast<int>(safe.size()) - 1))];
        (kind == SlotPad ? main_.padStrip(slot).target() : main_.jukeboxStrip(slot).target()).box().onSelect(index);
    }

    // ジュークボックス（仕様書 5.7）。ミュートは opMute に入っている
    void opBgm()
    {
        int slot = -1;
        for (const auto& s : core_.sends())
            if (s.kind == SlotJukebox)
                slot = s.index;
        if (slot < 0)
            return;
        auto& strip = main_.jukeboxStrip(slot);
        const int row = pick(0, kJukeboxSongs - 1);
        switch (pick(0, 9)) {
            case 0:
            case 1:
                // 読める曲・レートの違う曲・ない曲を入れ替える
                if (!songs_.isEmpty())
                    core_.setSong(row, songs_[pick(0, songs_.size() - 1)]);
                break;
            case 2:
                if (pick(0, 3) == 0)
                    core_.setSong(row, {});
                break;
            case 3: core_.jumpToSong(row); break;
            case 4:
            case 5: click(strip.play(), strip.play().getLocalBounds().getCentre()); break;
            case 6: click(strip.pause(), strip.pause().getLocalBounds().getCentre()); break;
            case 7: click(pick(0, 1) == 0 ? strip.next() : strip.previous(), strip.next().getLocalBounds().getCentre()); break;
            case 8: {
                // BGM の設定の小窓：流れ方・流すとき・フェード・クロスフェード（仕様書 2.104）
                strip.keys().onClick();
                if (auto* panel = dynamic_cast<BgmKeysPanel*>(main_.overlay())) {
                    switch (pick(0, 4)) {
                        case 0: {
                            auto& c = panel->loopChoice();
                            click(c, {pick(0, c.getWidth() - 1), 5});
                            break;
                        }
                        case 1: {
                            auto& c = panel->whenChoice();
                            click(c, {pick(0, c.getWidth() - 1), 5});
                            break;
                        }
                        case 2: panel->fadeInSlider().setFromX(static_cast<float>(pick(0, panel->fadeInSlider().getWidth()))); break;
                        case 3: panel->fadeOutSlider().setFromX(static_cast<float>(pick(0, panel->fadeOutSlider().getWidth()))); break;
                        default: {
                            auto& sw = panel->crossfadeSwitch();
                            click(sw, {pick(0, sw.getWidth() - 1), 5});
                            break;
                        }
                    }
                    panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                }
                break;
            }
            default: {
                auto& eq = strip.eq().power();
                click(eq, {pick(0, eq.getWidth() - 1), 5});
                break;
            }
        }
    }

    // 足した列の中身（仕様書 5.10）。受け取るだけなので本物の出力へは何も出さない
    void opSlotParts()
    {
        std::vector<int> inputs, pads, sends;
        for (const auto& s : core_.sends())
            if (s.kind != SlotOutput)
                (s.kind == SlotInput ? inputs : s.kind == SlotPad ? pads : sends).push_back(s.index);
        if (!inputs.empty() && pick(0, 1) == 0) {
            const int slot = inputs[static_cast<size_t>(pick(0, static_cast<int>(inputs.size()) - 1))];
            if (!sends.empty() && pick(0, 1) == 0) {
                const int send = sends[static_cast<size_t>(pick(0, static_cast<int>(sends.size()) - 1))];
                if (auto* slider = main_.inputStrip(slot).sendSlider(send))
                    slider->setDb(pick(0, 3) == 0 ? kMinusInfinityDb : static_cast<float>(pick(-48, 0)));
            } else {
                core_.refreshOkeInputs();
                const auto choice = core_.slotInputs(slot);
                if (choice.items.size() > 0)
                    core_.selectSlotInput(slot, pick(0, choice.items.size() - 1));
            }
            return;
        }
        if (pads.empty())
            return;
        const int slot = pads[static_cast<size_t>(pick(0, static_cast<int>(pads.size()) - 1))];
        const int pad = pick(0, PadPlayer::kPads - 1);
        switch (pick(0, 5)) {
            case 0:
                if (!songs_.isEmpty())
                    core_.setPadFile(slot, pad, songs_[pick(0, songs_.size() - 1)]);
                break;
            case 1: core_.setPadFile(slot, pad, {}); break;
            case 2: {
                // キー設定の小窓。キーは本体のフックが受け取るので、本物のキーは押さずに入れ終わった形にする（仕様書 2.101）。
                // ふだんのアプリで使わない F13〜F22 の組だけを使う
                main_.padStrip(slot).keys().onClick();
                if (auto* panel = dynamic_cast<PadKeysPanel*>(main_.overlay())) {
                    auto& button = panel->keyButton(pad);
                    click(button, button.getLocalBounds().getCentre());
                    run(pick(0, 2) * 20);
                    if (pick(0, 3) == 0)
                        panel->captureWatch().finishForTest(0);
                    else
                        panel->captureWatch().finishForTest(ui::packKeys({VK_CONTROL, VK_SHIFT, static_cast<unsigned>(VK_F13 + pick(0, 9))}));
                    if (pick(0, 2) == 0 && panel->clearButton(pad).isVisible())
                        click(panel->clearButton(pad), panel->clearButton(pad).getLocalBounds().getCentre());
                    panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                }
                break;
            }
            default: {
                auto& row = main_.padStrip(slot).row(pad);
                if (row.isVisible() && row.view().path.isNotEmpty())
                    click(row, row.getLocalBounds().getCentre());
                else
                    core_.togglePad(slot, pad);
                break;
            }
        }
    }

    // チャンネルストリップ（仕様書 5.9）
    void opStripFx()
    {
        std::vector<int> strips{stripFxOfVoice(0)};
        if (core_.voiceSplit())
            strips.push_back(stripFxOfVoice(1));
        for (const auto& s : core_.sends())
            if (s.kind == SlotInput)
                strips.push_back(stripFxOfSlot(s.index));
        const int index = strips[static_cast<size_t>(pick(0, static_cast<int>(strips.size()) - 1))];
        auto& fx = core_.params().stripFx[static_cast<size_t>(index)];
        if (pick(0, 2) == 0) {
            // 内蔵リバーブの量（仕様書 5.11）。0 にして計算を止める形も通す
            fx.reverbAmount.store(pick(0, 2) == 0 ? 0.0f : static_cast<float>(pick(1, 100)) * 0.01f);
            fx.reverbOn.store(pick(0, 3) != 0);
            fx.limiterOn.store(pick(0, 2) == 0);
            core_.changed();
            return;
        }
        if (pick(0, 2) == 0) {
            fx.on.store(pick(0, 1) == 1);
            core_.changed();
            return;
        }
        main_.showChannelStrip(index, "strip");
        if (auto* panel = dynamic_cast<ChannelStripPanel*>(main_.overlay())) {
            auto& knob = panel->knob(pick(0, panel->knobCount() - 1));
            // 部分の「使う」も切り替える（v0.25）。鳴らしたまま外して入れ直す形を通す
            if (knob.hasUse() && pick(0, 2) == 0)
                knob.toggleUse();
            else
                knob.setFromText(juce::String(pick(-60, 150)));
            panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        }
    }

    // ASIO 設定でバッファやレートを変えたときの流れ（代わりの機材だけ）
    void opDeviceRestart()
    {
        if (g_fakeDevice == nullptr)
            return;
        static const int blocks[] = {32, 64, 128, 256, 512, 1024, 2048};
        static const double rates[] = {44100.0, 48000.0, 48000.0, 48000.0, 96000.0};
        g_fakeDevice->restartWith(rates[pick(0, 4)], blocks[pick(0, 6)]);
        run(200);
    }

    // 機材が止まっても、止まりを見つけて立ち直る（代わりの機材だけ）
    void opDeviceStall()
    {
        if (g_fakeDevice == nullptr)
            return;
        g_fakeDevice->stallFor(pick(500, 4000));
        run(pick(100, 500));
    }

    // 休憩（仕様書 10.11）
    // v1.00 の見た目（仕様書 2.105・2.106・2.108）。半透明化・最前面化・スキン（プレミアムスキンパックのネオンを含む）
    void opLook()
    {
        switch (pick(0, 2)) {
            case 0: core_.setTranslucent(!core_.translucent()); break;
            case 1: core_.setAlwaysOnTop(!core_.alwaysOnTop()); break;
            default: {
                if (!neonTried_) {
                    neonTried_ = true;
                    const auto neon = juce::File::getCurrentWorkingDirectory().getChildFile("docs").getChildFile("skins").getChildFile(juce::String::fromUTF8("ネオン.unleashing-skinpack"));
                    if (neon.existsAsFile())
                        core_.importSkin(neon, true);
                }
                main_.showSettings();
                run(60);
                if (auto* panel = dynamic_cast<SettingsPanel*>(main_.overlay()))
                    panel->chooseSkin(pick(0, skinCount() - 1));
                run(200);
                if (auto* overlay = main_.overlay())
                    overlay->onClose();
                run(30);
                break;
            }
        }
    }

    // 音量の自動調整（仕様書 2.113）。ON/OFF・目標・最初の音量の測定（途中でやめる・10 秒待つ）
    void opAutoGain()
    {
        main_.showAutoGain();
        run(30);
        auto* panel = main_.autoGainPanel();
        if (panel == nullptr)
            return;
        switch (pick(0, 3)) {
            case 0: click(panel->power(), panel->power().getLocalBounds().getCentre()); break;
            case 1: panel->target().setValue(static_cast<float>(pick(-60, -20)) * 0.5f); break;
            case 2:
                panel->measureButton().onClick();
                if (pick(0, 1) == 0) {
                    run(pick(50, 2000));   // 途中で閉じる
                } else {
                    // 10 秒待つ。見張りは 5 秒で固まったとみなすので、待っている間は動いていると知らせる
                    for (int i = 0; i < 24 && main_.autoGainPanel() == panel && panel->state() == AutoGainPanel::State::Measuring; ++i) {
                        run(500);
                        g_opStartedAt.store(PcCapture::qpcSeconds());
                    }
                    if (main_.autoGainPanel() == panel && panel->state() == AutoGainPanel::State::Measuring && !core_.onBreak())
                        fail("auto gain measure did not finish in 12 s");
                }
                break;
            default: core_.setAutoGainMeasured(-35.0 + pick(0, 250) * 0.1); break;
        }
        run(30);
        if (auto* overlay = main_.overlay())
            overlay->onClose();
        run(20);
    }

    // アプリの列（仕様書 2.114）。足す・アプリを選ぶ・替える・外す・選ぶ小窓。列そのものを外すのは「remove send」
    void opAppColumn()
    {
        int slot = -1;
        for (const auto& s : core_.sends())
            if (s.kind == SlotApp)
                slot = s.index;
        switch (pick(0, 3)) {
            case 0:
                if (slot < 0 && static_cast<int>(core_.sends().size()) < kMaxSends)
                    main_.addSlot(SlotApp);
                break;
            case 1:
                if (slot >= 0)
                    core_.setAppColumnApp(slot, pick(0, 1) == 0 ? "chrome.exe" : "discord.exe", "app");
                break;
            case 2:
                if (slot >= 0)
                    core_.setAppColumnApp(slot, {}, {});
                break;
            default:
                if (slot >= 0) {
                    main_.showAppPicker(slot);
                    run(pick(100, 600));
                    if (auto* overlay = main_.overlay())
                        overlay->onClose();
                }
                break;
        }
        run(50);
    }

    void opBreak()
    {
        auto& button = main_.infoBar().breakButton();
        click(button, button.getLocalBounds().getCentre());
    }

    // 録音機（仕様書 2.49）。録る・止める・再生・送り戻し・保存を順番なしで押す。どの状態でも落ちないこと
    void opRecorder()
    {
        switch (pick(0, 5)) {
            case 0: core_.recorderRecord(); break;
            case 1: core_.recorderStop(); break;
            case 2: core_.recorderPlay(); break;
            case 3: core_.recorderSeek(static_cast<double>(pick(-60, 60))); break;
            case 4: core_.recorderSeek(pick(0, 1) == 0 ? -1.0e6 : 1.0e6); break;
            default: (void) core_.recorderSave(juce::File(core_.recordingFolder()).getChildFile("soak-saved.wav")); break;
        }
    }

    // 足した列の並べ替え（仕様書 10.1）
    void opMoveColumn()
    {
        const auto list = core_.sends();
        if (list.size() >= 2)
            core_.moveSlotColumn(list[static_cast<size_t>(pick(0, static_cast<int>(list.size()) - 1))].index, pick(0, static_cast<int>(list.size()) - 1));
    }

    void opAddSend()
    {
        // センド・入力・ポン出しのどれかを足す（仕様書 5.10）
        if (main_.addSendButton().isVisible())
            main_.addSlot(pick(0, 4));
    }

    void opRemoveSend()
    {
        const auto list = core_.sends();
        if (list.size() > 0) {
            main_.requestRemoveSend(list[static_cast<size_t>(pick(0, static_cast<int>(list.size()) - 1))].index);
            // × は毎回確かめる（仕様書 2.117）。「はい」と「いいえ」を混ぜる
            if (auto* choice = dynamic_cast<ChoicePanel*>(main_.overlay()); choice != nullptr && choice->onChoice)
                choice->onChoice(pick(0, 1) == 0 ? MainComponent::kRemoveYes : MainComponent::kRemoveNo);
        }
    }

    void opRename()
    {
        const auto list = core_.sends();
        if (list.empty())
            return;
        const int index = list[static_cast<size_t>(pick(0, static_cast<int>(list.size()) - 1))].index;
        const auto name = juce::String::fromUTF8("センド") + juce::String(pick(0, 99));
        // ほかのトラックと同じ名前は断られて小窓が開いたままになる（仕様書 2.146 の 17）。そのときは Esc で閉じる
        bool taken = false;
        for (const auto& s : list)
            if (s.index != index && (s.name.equalsIgnoreCase(name) || lang::tr(s.name).equalsIgnoreCase(name)))
                taken = true;
        main_.showSendRename(index);
        auto* panel = dynamic_cast<SaveNamePanel*>(main_.overlay());
        if (panel == nullptr)
            return fail("send rename did not open");
        panel->setNameForTest(name);
        if (!taken)
            return;
        if (panel->message().isEmpty())
            fail("same send name was not refused");
        if (main_.overlay() == panel)
            panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    }

    void opAddVst()
    {
        if (pool_.empty() || core_.health().vstCount >= 12)
            return;
        const auto col = anyColumn();
        const auto& d = pool_[static_cast<size_t>(pick(0, static_cast<int>(pool_.size()) - 1))];
        main_.showPicker(col);
        auto* picker = dynamic_cast<PluginPicker*>(main_.overlay());
        if (picker == nullptr)
            return fail("plugin list did not open");
        if (g_onlyFormat.isNotEmpty() && picker->onChoose) {
            picker->onChoose(d);
            run(100);
            return;
        }
        std::vector<juce::TextEditor*> editors;
        findAll(*picker, editors);
        if (editors.empty())
            return fail("plugin list has no filter");
        editors.front()->setText(d.name, true);
        run(30);
        editors.front()->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        run(100);
    }

    void opRemoveVst()
    {
        Column col{};
        auto* row = anyRow(col);
        if (row == nullptr)
            return;
        click(*row, {row->getWidth() - 10, 12});
        // × は外す前に確かめる（最終チェック 1 回目の G5・仕様書 2.148）。今までと同じ回で外すように「はい」と答える（乱数は使わない）
        auto* ask = dynamic_cast<ChoicePanel*>(main_.overlay());
        if (ask == nullptr || !ask->onChoice)
            return fail("vst remove did not ask");
        ask->onChoice(MainComponent::kRemoveYes);
    }

    void opToggleVst()
    {
        Column col{};
        if (auto* row = anyRow(col))
            click(*row, {10, 12});
    }

    void opMoveVst()
    {
        Column col{};
        auto* row = anyRow(col);
        if (row == nullptr)
            return;
        const int dy = pick(-60, 60);
        row->mouseDown(mouse(*row, {50, 12}, {50, 12}));
        row->mouseDrag(mouse(*row, {50, 12 + dy}, {50, 12}, true));
        row->mouseUp(mouse(*row, {50, 12 + dy}, {50, 12}, true));
    }

    void opWindow()
    {
        Column col{};
        // 開いている窓を閉じるか、新しく開く。開いたままセーブデータを切り替えることもある
        auto& desktop = juce::Desktop::getInstance();
        std::vector<juce::DocumentWindow*> open;
        for (int i = 0; i < desktop.getNumComponents(); ++i)
            if (auto* w = dynamic_cast<VstWindow*>(desktop.getComponent(i)))
                open.push_back(w);
        if (open.size() >= 2 || (!open.empty() && pick(0, 1) == 0)) {
            open.front()->closeButtonPressed();
            run(50);
            return;
        }
        if (auto* row = anyRow(col))
            click(*row, {50, 12});
        run(200);
    }

    void opKey()
    {
        Column col{};
        auto* row = anyRow(col);
        if (row == nullptr || row->keyBox() == nullptr)
            return;
        auto* key = row->keyBox();
        const auto items = key->items();
        if (items.size() > 0)
            key->onSelect(pick(0, items.size() - 1));
        run(100);
    }

    void opSplit()
    {
        if (!core_.voiceHasTwoInputs()) {
            const auto inputs = core_.voiceInputs(0);
            if (inputs.items.size() > 4)
                core_.selectVoiceInput(0, inputs.items.size() - 1);   // 最後はステレオ
            main_.refreshNow(0.0f);
        }
        if (core_.voiceHasTwoInputs())
            main_.requestSplit(!core_.voiceSplit());
        run(50);
    }

    void opInput()
    {
        const int strip = core_.voiceSplit() ? pick(0, 1) : 0;
        const auto inputs = core_.voiceInputs(strip);
        if (inputs.items.size() > 0)
            core_.selectVoiceInput(strip, pick(0, inputs.items.size() - 1));
    }

    void opOkeMode() { main_.master().mode().onSelect(pick(0, 1)); }

    // アプリ毎の選択（仕様書 2.55）。本物の Windows の音を受け取る。入れ替えを続けても音が止まらないこと
    void opPcApps()
    {
        if (!core_.okeDirect())
            main_.master().mode().onSelect(0);
        main_.showPcApps();
        if (auto* panel = dynamic_cast<PcAppsPanel*>(main_.overlay())) {
            panel->refreshForTest();
            const int rows = panel->rowCount();
            const int what = pick(0, 9);
            if (what == 0) {
                panel->clickAll();
            } else if (rows > 0) {
                panel->clickRowCheck(pick(0, rows - 1));
            }
            panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        }
    }

    void opEndpoint()
    {
        core_.refreshOkeInputs();
        const auto inputs = core_.okeInputs();
        if (inputs.items.size() > 0)
            core_.selectOkeInput(pick(0, inputs.items.size() - 1));
    }

    void opSave()
    {
        static const char* const names[] = {"a", "b", "c"};
        const juce::String name(names[pick(0, 2)]);
        if (pick(0, 3) == 0 && core_.saves().current.isNotEmpty())
            main_.pressSave();
        else if (!core_.saveAs(name))
            fail("save failed");
    }

    void opSwitch()
    {
        core_.refreshSaves();
        const auto info = core_.saves();
        if (info.names.isEmpty())
            return;
        const auto name = info.names[pick(0, info.names.size() - 1)];
        if (name == info.current)
            return;
        main_.requestSwitch(name);
        run(100);   // 変更がなければ、窓は少し後に出る
        waitOverlay();
        if (core_.saves().current != name)
            fail("save did not switch to " + name + ", now " + core_.saves().current);
    }

    void opSettings()
    {
        if (pick(0, 1) == 0)
            main_.showSettings();
        else
            main_.showDetails();
        run(120);
        if (auto* overlay = main_.overlay())
            overlay->onClose();
        run(30);
    }

    void opMeasure()
    {
        core_.startMeasure();
        run(pick(100, 300));
        core_.cancelMeasure();
    }

    void opReopen()
    {
        const auto before = core_.topInfo().driver;
        if (before.isNotEmpty() && pick(0, 3) == 0) {
            // 同じ機材を選び直しても、選んだものは消えない。音も止めない
            const auto inputBefore = core_.voiceInputs(0).selected;
            core_.selectDriver(before);
            if (core_.voiceInputs(0).selected != inputBefore)
                fail("choosing the same device changed the input");
            core_.reopenForTest();
            run(500);
        }
    }

    void opRate()
    {
        if (!fake_ && !realRate_)
            return;   // 本物の機材のレートは変えない。ほかのアプリに影響するため
        const auto rates = core_.sampleRates();
        if (rates.items.size() > 0)
            core_.selectSampleRate(pick(0, rates.items.size() - 1));
        run(300);
    }

    // --- 本物のマウス ------------------------------------------------------------------

    // 本物の出力へ音が出る部品と、機材の設定を変える部品は押さない
    bool forbidden(juce::Component* c)
    {
        if (c == nullptr)
            return false;
        if (c == &main_.topBar() || c == &main_.monitor().output() || dynamic_cast<OutputBox*>(c) != nullptr)
            return true;
        // サンプルレートは本物の機材を変える。フォルダを外すと VST が減る
        if (dynamic_cast<SettingsPanel*>(main_.overlay()) != nullptr) {
            if (dynamic_cast<SelectBox*>(c) != nullptr)
                return true;
            if (auto* button = dynamic_cast<BoxButton*>(c))
                if (button->text() == ja("フォルダを外す"))
                    return true;
        }
        return false;
    }

    bool insideForbidden(juce::Component* c)
    {
        for (; c != nullptr; c = c->getParentComponent())
            if (forbidden(c))
                return true;
        return false;
    }

    void collect(juce::Component& parent, std::vector<juce::Component*>& out)
    {
        for (auto* child : parent.getChildren()) {
            if (!child->isShowing() || !child->isEnabled() || forbidden(child))
                continue;
            out.push_back(child);
            collect(*child, out);
        }
    }

    void press(DWORD down, DWORD up, juce::Point<int> physical, int times = 1)
    {
        for (int i = 0; i < times; ++i) {
            // 1 回目で VST の窓が開いたら、2 回目を押さない
            if (!input_.canPress(physical))
                return;
            RealInput::buttons(down);
            run(pick(8, 40));
            RealInput::buttons(up);
            if (i + 1 < times)
                run(40);
        }
    }

    void mouseStep()
    {
        // 開いているメニューはキーで選ぶか閉じる
        if (juce::ModalComponentManager::getInstance()->getNumModalComponents() > 0) {
            g_currentOp.store("mouse menu");
            for (int i = pick(0, 5); i > 0; --i) {
                RealInput::key(VK_DOWN);
                run(30);
            }
            RealInput::key(pick(0, 3) == 0 ? VK_ESCAPE : VK_RETURN);
            return;
        }

        std::vector<juce::Component*> targets;
        if (auto* overlay = main_.overlay()) {
            collect(*overlay, targets);
            if (targets.empty() || pick(0, 7) == 0) {
                g_currentOp.store("mouse close overlay");
                if (!RealInput::key(VK_ESCAPE) || pick(0, 3) == 0)
                    if (overlay->onClose)
                        overlay->onClose();
                return;
            }
        } else {
            if (pick(0, 39) == 0) {
                g_currentOp.store("mouse open settings");
                if (pick(0, 1) == 0)
                    main_.showSettings();
                else
                    main_.showDetails();
                return;
            }
            collect(main_, targets);
        }
        if (targets.empty())
            return;

        auto* target = targets[static_cast<size_t>(pick(0, static_cast<int>(targets.size()) - 1))];
        const auto area = target->getScreenBounds().reduced(1);
        if (area.isEmpty())
            return;
        const juce::Point<int> logical(pick(area.getX(), area.getRight() - 1), pick(area.getY(), area.getBottom() - 1));
        const auto physical = RealInput::toPhysical(logical);
        // 押す先に別の部品が重なっていても、押してよいものだけを押す
        auto* hit = main_.getComponentAt(main_.getLocalPoint(nullptr, logical));
        if (!input_.canPress(physical) || hit == nullptr || insideForbidden(hit)) {
            ++skipped_;
            g_currentOp.store("mouse skipped");
            return;
        }
        input_.moveTo(physical);
        run(pick(5, 30));

        // ホットキーで声のミュートが切り替わる（仕様書 5.2）
        if (main_.overlay() == nullptr && pick(0, 49) == 0) {
            g_currentOp.store("mouse mute key");
            const bool before = core_.params().voiceMutes[0].load();
            if (RealInput::combo({VK_CONTROL, VK_MENU, 'M'})) {
                run(200);
                if (core_.params().voiceMutes[0].load() == before)
                    fail("the mute key did not change the mute");
            }
            return;
        }

        const int action = pick(0, 99);
        if (action < 50) {
            g_currentOp.store("mouse click");
            press(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, physical);
        } else if (action < 62) {
            g_currentOp.store("mouse double click");
            press(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, physical, 2);
        } else if (action < 82) {
            g_currentOp.store("mouse drag");
            const int steps = pick(3, 10);
            const juce::Point<int> by(pick(-180, 180), pick(-90, 90));
            RealInput::buttons(MOUSEEVENTF_LEFTDOWN);
            run(15);
            for (int s = 1; s <= steps; ++s) {
                input_.moveTo(physical + by * s / steps);
                run(pick(6, 25));
            }
            RealInput::buttons(MOUSEEVENTF_LEFTUP);
        } else if (action < 92) {
            g_currentOp.store("mouse wheel");
            RealInput::buttons(MOUSEEVENTF_WHEEL, static_cast<DWORD>((pick(0, 1) == 0 ? 1 : -1) * WHEEL_DELTA * pick(1, 3)));
        } else if (action < 96) {
            g_currentOp.store("mouse right click");
            press(MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, physical);
        } else {
            g_currentOp.store("mouse hover");
            run(700);   // 説明の窓が出るまで待つ
        }

        // 文字を打てる場所なら打つ
        if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr && pick(0, 1) == 0) {
            for (int i = pick(1, 4); i > 0; --i)
                RealInput::key(static_cast<WORD>('0' + pick(0, 9)));
            RealInput::key(pick(0, 1) == 0 ? VK_RETURN : VK_ESCAPE);
        }
    }

    // 本物のキーでポン出しが鳴って止まる（仕様書 5.10）
    void padKeySelfTest()
    {
        g_currentOp.store("mouse pad key");
        int slot = -1;
        for (const auto& s : core_.sends())
            if (s.kind == SlotPad)
                slot = s.index;
        if (slot < 0 && main_.addSendButton().isVisible()) {
            main_.addSlot(SlotPad);
            for (const auto& s : core_.sends())
                if (s.kind == SlotPad)
                    slot = s.index;
        }
        if (slot < 0 || songs_.isEmpty())
            return;
        core_.params().sendMutes[static_cast<size_t>(slot)].store(false);
        core_.setPadFile(slot, 0, songs_[0]);
        for (int t = 0; t < 250 && !core_.padsIdle(); ++t)
            run(20);
        const auto refused = core_.setPadKey(slot, 0, ui::packKeys({VK_CONTROL, VK_SHIFT, VK_F24}));
        run(50);
        if (refused.isNotEmpty() || core_.padKeyProblem(slot, 0).isNotEmpty() || !RealInput::foregroundIsOurs()) {
            write("pad key test skipped: " + refused + core_.padKeyProblem(slot, 0));
            return;
        }
        // 鳴っていれば先に止める
        if (core_.padView(slot, 0).playing) {
            core_.togglePad(slot, 0);
            run(100);
        }
        const std::vector<WORD> keys{VK_CONTROL, VK_SHIFT, VK_F24};
        RealInput::combo(keys);
        run(200);
        if (!core_.padView(slot, 0).playing)
            fail("the pad key did not start the sound");
        RealInput::combo(keys);
        run(200);
        if (core_.padView(slot, 0).playing)
            fail("the pad key did not stop the sound");
        ++padKeyTests_;
        write("pad key test done " + juce::String(padKeyTests_));
        core_.clearPadKey(slot, 0);
    }

public:
    void markFailed() { ++failures_; }

    // 本体と同じ流れでキーを入れて、本物のキーで鳴るかを確かめる（--pad-key-check）。
    // 小窓の行を押して本物のキーを押して離し、入ったキーで、ほかのアプリが前にあっても鳴るか。窓は出さないので前にあるのはほかのアプリ。
    // 0.35 からはキーを本体のフックで受けるので、入れるときも本物のキーを送る（仕様書 2.101）
    bool padKeyCheck(const std::vector<WORD>& combo)
    {
        int slot = -1;
        main_.addSlot(SlotPad);
        for (const auto& s : core_.sends())
            if (s.kind == SlotPad)
                slot = s.index;
        if (slot < 0 || songs_.isEmpty()) {
            write("pad key check: no pad column");
            return false;
        }
        core_.params().sendMutes[static_cast<size_t>(slot)].store(false);
        const int pad = PadPlayer::kPads - 1;
        core_.setPadFile(slot, pad, songs_[0]);
        for (int t = 0; t < 250 && !core_.padsIdle(); ++t)
            run(20);
        main_.padStrip(slot).keys().onClick();
        auto* panel = dynamic_cast<PadKeysPanel*>(main_.overlay());
        if (panel == nullptr) {
            write("pad key check: the key panel did not open");
            return false;
        }
        const auto sendCombo = [&] {
            std::vector<INPUT> in(combo.size() * 2);
            for (size_t i = 0; i < combo.size(); ++i) {
                auto& down = in[i];
                auto& up = in[in.size() - 1 - i];
                down.type = up.type = INPUT_KEYBOARD;
                down.ki.wVk = up.ki.wVk = combo[i];
                up.ki.dwFlags = KEYEVENTF_KEYUP;
            }
            SendInput(static_cast<UINT>(in.size()), in.data(), sizeof in[0]);
        };
        panel->keyButton(pad).onClick();
        run(100);
        sendCombo();
        for (int t = 0; t < 50 && panel->captureWatch().active(); ++t)
            run(20);
        run(200);
        write("pad key check: key " + core_.padView(slot, pad).key + " problem [" + core_.padKeyProblem(slot, pad) + "] note [" + panel->shownNote() + "]");
        bool ok = core_.padView(slot, pad).key.isNotEmpty();
        const auto press1 = [&](const char* what, bool expectPlaying) {
            sendCombo();
            run(300);
            const bool playing = core_.padView(slot, pad).playing;
            write(juce::String("pad key check: ") + what + (playing == expectPlaying ? " ok" : " FAIL") + " (playing " + (playing ? "yes" : "no") + ")");
            ok = ok && playing == expectPlaying;
        };
        press1("panel open, first press plays", true);
        press1("panel open, second press stops", false);
        panel->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
        run(100);
        write(juce::String("pad key check: panel closed ") + (main_.overlay() == nullptr ? "yes" : "no"));
        press1("panel closed, first press plays", true);
        press1("panel closed, second press stops", false);
        core_.clearPadKey(slot, pad);
        return ok;
    }

private:
    void closeNativeDialogs() { nativeDialogs_ += closeOwnDialogs(); }

    void tidyUpAfterMouse()
    {
        closeNativeDialogs();
        // 本物の出力が選ばれたら試験を止める。起きないはずで、起きたら音が出るので続けない
        if (core_.params().extraActive.load() || core_.headphoneOutputs().selected != startOutput_) {
            fail("a real output got chosen");
            write("stopped to keep the outputs silent");
            TerminateProcess(GetCurrentProcess(), 4);
        }
        // VST の窓は開きっぱなしにしない
        auto& desktop = juce::Desktop::getInstance();
        std::vector<juce::DocumentWindow*> open;
        for (int i = 0; i < desktop.getNumComponents(); ++i)
            if (auto* w = dynamic_cast<VstWindow*>(desktop.getComponent(i)))
                open.push_back(w);
        if (!open.empty() && pick(0, 9) == 0) {
            open.front()->closeButtonPressed();
            run(50);
        }
    }

    AppCore& core_;
    MainComponent& main_;
    juce::File log_;
    std::mt19937 rng_;
    bool neonTried_ = false;
    bool fake_;
    bool realRate_;
    RealInput input_;
    ScreenStalls stalls_;
    int startOutput_ = -1;
    long long skipped_ = 0;
    long long nativeDialogs_ = 0;
    int padKeyTests_ = 0;
    double lastCpu_ = 0.0;
    double lastReportAt_ = 0.0;
    std::vector<juce::PluginDescription> pool_;
    juce::StringArray songs_;
    std::map<juce::String, long long> counts_;
    std::map<juce::String, long long> overrunsByOp_;
    long long total_ = 0;
    int failures_ = 0;
    int stallSeen_ = 0;
    long long lastBlocks_ = -1;
    double lastBlocksAt_ = 0.0;
    bool silentReported_ = false;
};

juce::String argValue(const juce::StringArray& args, const char* key, const juce::String& fallback = {})
{
    const int at = args.indexOf(key);
    return at >= 0 && at + 1 < args.size() ? args[at + 1] : fallback;
}

} // namespace

// 親を explorer にして起動する（test_app と同じ）。自分の子にすると「自分の親子」として除かれる
bool launchToneUnderShell(const juce::String& exe, double hz, double amp, double seconds, PROCESS_INFORMATION& pi)
{
    DWORD shellPid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shellPid);
    HANDLE shell = shellPid != 0 ? OpenProcess(PROCESS_CREATE_PROCESS, FALSE, shellPid) : nullptr;
    if (shell == nullptr)
        return false;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> list(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    bool ok = InitializeProcThreadAttributeList(attributes, 1, 0, &size) != 0 && UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &shell, sizeof(shell), nullptr, nullptr) != 0;
    if (ok) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = attributes;
        juce::String line = "\"" + exe + "\" --pc-app-tone " + juce::String(hz) + " " + juce::String(amp) + " " + juce::String(seconds);
        juce::MemoryBlock text(static_cast<size_t>(line.length() + 1) * sizeof(wchar_t));
        line.copyToUTF16(static_cast<juce::CharPointer_UTF16::CharType*>(text.getData()), text.getSize());
        ok = CreateProcessW(nullptr, static_cast<wchar_t*>(text.getData()), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &si.StartupInfo, &pi) != 0;
        DeleteProcThreadAttributeList(attributes);
    }
    CloseHandle(shell);
    return ok;
}

// アプリの列の音が本体の音の処理（機材のコールバック）を通って列と配信の音に届くか（仕様書 2.114）。
// 2026-11-17 ゆるいこ「アプリが指定しても音出なかった」。前の試験は受け口を直接読んでいて、本体が列の受け口を読んでいないのを見落とした
bool appColumnAudioCheck(AppCore& core, const juce::File& toneExe)
{
    std::puts("アプリのトラックの音（本体の音の処理を通す）");
    std::fflush(stdout);
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-app-column-soak");
    dir.createDirectory();
    const auto exe = dir.getChildFile("unl_col_tone.exe");
    if (!toneExe.existsAsFile() || !toneExe.copyFileTo(exe)) {
        std::printf("FAIL 音を出すアプリを用意できない（%s）\n", toneExe.getFullPathName().toRawUTF8());
        return false;
    }
    PROCESS_INFORMATION pi{};
    if (!launchToneUnderShell(exe.getFullPathName(), 1000.0, 0.01, 60.0, pi)) {
        std::puts("FAIL 音を出すアプリを起動できない");
        return false;
    }
    bool ok = true;
    const auto finishTone = [&] {
        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 3000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        exe.deleteFile();
    };
    run(1500);   // 音のセッションができるまで
    auto& p = core.params();
    core.addSlot(SlotApp);
    int slot = -1;
    for (int i = 0; i < kMaxSends; ++i)
        if (p.slotKind[static_cast<size_t>(i)].load() == SlotApp)
            slot = i;
    if (slot < 0) {
        std::puts("FAIL アプリのトラックを足せない");
        finishTone();
        return false;
    }
    core.setAppColumnApp(slot, "unl_col_tone.exe", "tone");
    // 探す係の間隔（2 秒）と受け取りの立ち上げを待ってから、列の音の大きさを見る
    const auto columnPeak = [&](int ms) {
        float peak = 0.0f;
        for (int t = 0; t < ms; t += 50) {
            run(50);
            const auto m = core.readMeters();
            peak = std::max(peak, m.sendL[static_cast<size_t>(slot)]);
        }
        return peak;
    };
    columnPeak(4500);
    const float on = columnPeak(2000);
    const bool running = core.appColumn(slot).running;
    std::printf("  トラックの音 %.5f（音を出すアプリ 0.01）・受け取り %s\n", on, running ? "あり" : "なし");
    if (!(running && on > 0.004f && on < 0.03f)) {
        std::puts("FAIL 選んだアプリの音がトラックに届かない");
        ok = false;
    } else {
        std::puts("  ok 選んだアプリの音がトラックに届く");
    }
    // 配信だけのミュートで列の音が消える
    p.sendMutes[static_cast<size_t>(slot)].store(true);
    columnPeak(800);
    const float muted = columnPeak(1000);
    p.sendMutes[static_cast<size_t>(slot)].store(false);
    if (muted > 0.0005f) {
        std::printf("FAIL ミュートしてもトラックの音が残る（%.5f）\n", muted);
        ok = false;
    } else {
        std::puts("  ok ミュートでトラックの音が消える");
    }
    // 「選ばない」にすると無音
    core.setAppColumnApp(slot, {}, {});
    columnPeak(1500);
    const float none = columnPeak(1000);
    if (none > 0.0005f) {
        std::printf("FAIL 選ばないにしても音が残る（%.5f）\n", none);
        ok = false;
    } else {
        std::puts("  ok 選ばないにすると無音");
    }
    // 選び直してから列を消す（音のスレッドが読んでいる途中で消しても落ちない）
    core.setAppColumnApp(slot, "unl_col_tone.exe", "tone");
    columnPeak(4500);
    const float again = columnPeak(1000);
    core.removeSend(slot);
    // 絞り終わるまでは受け取りを残す。すぐ外すと、絞っている途中の音が段差で切れた（v1.00 の検査 2026-11-19）
    const bool keptWhileFading = core.appColumnLiveForTest(slot);
    run(500);
    const bool droppedAfter = !core.appColumnLiveForTest(slot);
    if (keptWhileFading && droppedAfter) {
        std::puts("  ok トラックを消しても絞り終わるまでは受け取りを残し、その後に外す");
    } else {
        std::printf("FAIL トラックを消したときの受け取り（直後 %s・0.5 秒後 %s）\n", keptWhileFading ? "あり" : "なし", droppedAfter ? "なし" : "あり");
        ok = false;
    }
    if (again < 0.004f) {
        std::printf("FAIL 選び直すと音が戻らない（%.5f）\n", again);
        ok = false;
    } else {
        std::puts("  ok 選び直すと音が戻り、そのままトラックを消せる");
    }
    finishTone();
    return ok;
}

int main()
{
    useWorkTemp();
    juce::StringArray args;
    int wideCount = 0;
    if (auto** wide = CommandLineToArgvW(GetCommandLineW(), &wideCount)) {
        for (int i = 1; i < wideCount; ++i)
            args.add(juce::String(wide[i]));
        LocalFree(wide);
    }
    if (args[0] == "--scan-one") {
        juce::ScopedJuceInitialiser_GUI init;
        PluginHost host;
        return host.runScanChild(args[1], juce::File(args[2]));
    }

    SetConsoleOutputCP(CP_UTF8);
    // 画面の止まりの原因を調べるとき。止まっている間の呼び出し履歴を app.log に残す
    if (const auto* every = std::getenv("UNL_HANG_SAMPLE"))
        HangWatch::instance().sampleForTest(std::atof(every));
    juce::ScopedJuceInitialiser_GUI init;
    Look look;
    juce::LookAndFeel::setDefaultLookAndFeel(&look);

    const double seconds = argValue(args, "--seconds", "600").getDoubleValue();
    const juce::File folder(argValue(args, "--data"));
    const bool asio = args.contains("--asio");
    const bool mouse = args.contains("--mouse");
    const bool show = mouse || args.contains("--show");
    const bool realRate = args.contains("--real-rate");
    const unsigned seed = static_cast<unsigned>(argValue(args, "--seed", "1").getIntValue());
    juce::StringArray allowed;
    allowed.addTokens(argValue(args, "--vst"), ";", "");
    allowed.removeEmptyStrings();
    g_onlyOps.addTokens(argValue(args, "--ops"), ";", "");
    g_onlyOps.removeEmptyStrings();
    g_onlyFormat = argValue(args, "--format");
    const auto onlyFormat = g_onlyFormat;
    if (folder.getFullPathName().isEmpty()) {
        std::puts("--data が要ります");
        return 2;
    }
    folder.createDirectory();

    const auto logFile = folder.getChildFile("soak.log");
    const auto crashPath = folder.getChildFile("soak-crash.txt");
    crashPath.deleteFile();
    wcsncpy_s(g_crashFile, crashPath.getFullPathName().toWideCharPointer(), _TRUNCATE);
    SetUnhandledExceptionFilter(reportCrash);

    // 固まったら記録して止める。VST の中で固まっても試験が止まったままにならないように
    HANDLE screenThread = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &screenThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    std::atomic<bool> done{false};
    std::thread watcher([&] {
        double reportedFor = -1.0;
        while (!done.load()) {
            Sleep(1000);
            const double started = g_opStartedAt.load();
            const double waited = started > 0.0 ? PcCapture::qpcSeconds() - started : 0.0;
            // VST が出した窓で止まっていたら、どの VST かを残して閉じる。押さない
            if (waited > 5.0) {
                juce::String where = stackOf(screenThread);
                if (closeOwnDialogs() > 0)
                    logFile.appendText(juce::String("closed a dialog during ") + g_currentOp.load() + "\n" + where + "\n", false, false, "\n");
            }
            // 20 秒止まったら呼び出し履歴を残す。止まったままなら 90 秒でもう一度
            if ((waited > 20.0 && reportedFor != started) || (waited > 90.0 && waited < 92.0)) {
                reportedFor = started;
                logFile.appendText(juce::String("screen thread stopped for ") + juce::String(waited, 0) + " s during " + g_currentOp.load() + "\n" + stackOf(screenThread) + "\n", false, false, "\n");
            }
            if (waited > 180.0) {
                logFile.appendText(juce::String("FAIL hang during ") + g_currentOp.load() + "\n", false, false, "\n");
                TerminateProcess(GetCurrentProcess(), 3);
            }
        }
    });

    VstWindow::offscreenForTest() = !mouse;
    int failures = 0;
    {
        AppCore core(folder, false);   // OBS へは渡さない
        if (!asio)
            core.deviceFactoryForTest = [] { return new FakeDevice(48000.0, 256); };
        core.setTestSignal(true);
        MainComponent main(core);
        if (show) {
            // 本物の窓で描かせる。今まではどこにも描いていなかった
            main.setMaxWidth(1880);
            main.addToDesktop(juce::ComponentPeer::windowAppearsOnTaskbar);
            main.setTopLeftPosition(10, 10);
            main.setVisible(true);
            main.toFront(true);
        }
        main.startUpdates();
        main.runWithBusy(ja("起動しています"), {}, [&core] { core.startUp(false); });
        run(1000);
        for (int t = 0; t < 120 && main.overlay() != nullptr; ++t)
            run(500);

        // VST を調べ終えるのを待つ
        for (int t = 0; t < 1200 && core.scanProgress().running; ++t)
            run(500);
        std::vector<juce::PluginDescription> pool;
        for (const auto& d : core.plugins())
            if ((allowed.isEmpty() || allowed.contains(d.name, true)) && (onlyFormat.isEmpty() || d.pluginFormatName == onlyFormat))
                pool.push_back(d);
        logFile.deleteFile();
        std::printf("VST %d 本で始めます（ASIO %s）\n", static_cast<int>(pool.size()), asio ? "本物" : "代わり");
        std::fflush(stdout);

        Soak soak(core, main, logFile, seed, !asio, pool, realRate);
        // BGM の曲を作る。短い曲で繰り返しもたくさん通す
        {
            juce::WavAudioFormat wav;
            juce::StringArray songs;
            for (const double rate : {48000.0, 44100.0, 96000.0}) {
                const auto file = folder.getChildFile("bgm-" + juce::String(rate, 0) + ".wav");
                file.deleteFile();
                std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
                auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
                const int frames = juce::roundToInt(rate * 3.0);
                juce::AudioBuffer<float> buffer(2, frames);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < frames; ++i)
                        buffer.setSample(c, i, 0.1f * std::sin(0.02f * static_cast<float>(i)));
                if (writer != nullptr)
                    writer->writeFromAudioSampleBuffer(buffer, 0, frames);
                songs.add(file.getFullPathName());
            }
            songs.add(folder.getChildFile("no-such-song.mp3").getFullPathName());
            soak.setSongs(songs);
        }
        if (args.contains("--app-column-check")) {
            const auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
            const juce::File tone(argValue(args, "--tone-exe", exeDir.getParentDirectory().getParentDirectory().getChildFile("test_app_artefacts").getChildFile("Release").getChildFile("test_app.exe").getFullPathName()));
            if (!appColumnAudioCheck(core, tone))
                soak.markFailed();
        } else if (args.contains("--pad-key-check")) {
            // Ctrl + Alt + 0（ゆるいこが入れたキー）
            if (!soak.padKeyCheck({VK_CONTROL, VK_MENU, '0'}))
                soak.markFailed();
        } else if (args.contains("--numpad-key-check")) {
            // Ctrl + Alt + テンキーの 0。0.34 までは JUCE が小窓へ上の段の「0」として渡してきた（2026-11-06 に再現）。
            // 0.35 からはフックがテンキーのキーの番号のまま受け取る
            if (!soak.padKeyCheck({VK_CONTROL, VK_MENU, VK_NUMPAD0}))
                soak.markFailed();
        } else if (mouse)
            soak.runMouseFor(seconds);
        else
            soak.runFor(seconds);
        soak.restoreRate();
        soak.finish();
        failures = soak.failures();
        g_currentOp.store("shutdown");
        g_opStartedAt.store(PcCapture::qpcSeconds());
        main.stopUpdates();   // 本体と同じ順番で終わる
        core.shutDown();
    }
    logFile.appendText(ja("正常に終わりました / 異常 ") + juce::String(failures) + "\n", false, false, "\n");
    std::printf("異常 %d\n", failures);
    std::fflush(stdout);
    done.store(true);
    watcher.join();
    TerminateProcess(GetCurrentProcess(), failures == 0 ? 0 : 1);   // VST によっては終了で固まる
    return 0;
}
