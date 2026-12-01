// 画面のスレッドが止まったとき、止まっている間に「何をしていたか」と「どの DLL の中か」を app.log に残す。
// 止まったまま閉じられたり落ちたりしても、どの VST のどの場面だったかを後から読めるようにする（仕様書 9.4）
#pragma once

#include <JuceHeader.h>

#include <atomic>
#include <mutex>
#include <thread>

#include "AppFiles.h"

namespace unleashing {

#if JUCE_WINDOWS

// 止まっているスレッドの呼び出し履歴をたどる。読むのは別のスレッドの止まった後の値なので、
// 途中で壊れた値に当たっても落ちないように SEH で守る。C++ の後片付けが要る物はここに置かない
inline int walkStoppedStack(CONTEXT context, DWORD64* out, int max)
{
    int count = 0;
    __try {
        while (count < max && context.Rip != 0) {
            out[count++] = context.Rip;
            DWORD64 imageBase = 0;
            auto* entry = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
            if (entry == nullptr) {
                // 末端の関数。戻り先はスタックの一番上にある
                context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
                context.Rsp += 8;
            } else {
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, entry, &context, &handlerData, &establisher, nullptr);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

class HangWatch {
public:
    static constexpr double kFirstReportSeconds = 5.0;
    static constexpr double kSecondReportSeconds = 30.0;

    static HangWatch& instance()
    {
        static HangWatch watch;
        return watch;
    }

    ~HangWatch() { stop(); }

    // 画面のスレッドから呼ぶ。このスレッドを見張る
    void start()
    {
        if (thread_.joinable())
            return;
        HANDLE handle = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0))
            return;
        screen_ = handle;
        beat();
        quit_.store(false);
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        quit_.store(true);
        if (thread_.joinable())
            thread_.join();
        if (screen_ != nullptr) {
            CloseHandle(screen_);
            screen_ = nullptr;
        }
    }

    // 耐久試験で止まりの原因を調べるときだけ使う。止まっている間この間隔で呼び出し履歴を残す
    void sampleForTest(double everySeconds) { sampleEvery_.store(everySeconds, std::memory_order_relaxed); }

    // 画面のスレッドが動いている印。定期の処理から呼ぶ
    void beat() { lastBeat_.store(juce::Time::getMillisecondCounterHiRes() / 1000.0, std::memory_order_relaxed); }

    // 画面のスレッドがこれから何をするか。VST を呼ぶ前に書いておくと、止まったときにどれか分かる
    class Doing {
    public:
        explicit Doing(const juce::String& what)
        {
            auto& w = HangWatch::instance();
            std::lock_guard<std::mutex> lock(w.mutex_);
            previous_ = w.doing_;
            w.doing_ = what;
        }
        ~Doing()
        {
            auto& w = HangWatch::instance();
            std::lock_guard<std::mutex> lock(w.mutex_);
            w.doing_ = previous_;
        }
        Doing(const Doing&) = delete;
        Doing& operator=(const Doing&) = delete;

    private:
        juce::String previous_;
    };

    juce::String doing()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return doing_;
    }

private:
    HangWatch() = default;

    void run()
    {
        double stallOf = -1.0;
        int reports = 0;
        while (!quit_.load()) {
            Sleep(250);
            const double beatAt = lastBeat_.load(std::memory_order_relaxed);
            const double waited = juce::Time::getMillisecondCounterHiRes() / 1000.0 - beatAt;
            if (beatAt != stallOf) {
                stallOf = beatAt;
                reports = 0;
            }
            const double every = sampleEvery_.load(std::memory_order_relaxed);
            const double due = every > 0.0 ? every * (reports + 1) : reports == 0 ? kFirstReportSeconds : reports == 1 ? kSecondReportSeconds : -1.0;
            if (due < 0.0 || waited < due)
                continue;
            ++reports;
            report(waited);
        }
    }

    void report(double waited)
    {
        // 先に何をしていたかを書く。DLL の名前を調べる途中で止まっても、これは残る
        const auto what = doing();
        AppLog::instance().write("screen thread busy for " + juce::String(juce::roundToInt(waited)) + " s so far" + (what.isNotEmpty() ? " while " + what : juce::String()));
        DWORD64 frames[32] = {};
        int count = 0;
        if (SuspendThread(screen_) != static_cast<DWORD>(-1)) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_FULL;
            const bool got = GetThreadContext(screen_, &context) != FALSE;
            ResumeThread(screen_);   // 止めている間は何も確保しない。たどるのは戻した後
            if (got)
                count = walkStoppedStack(context, frames, 32);
        }
        juce::String text("  frames:");
        for (int i = 0; i < count; ++i) {
            HMODULE module = nullptr;
            wchar_t path[MAX_PATH] = L"?";
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(frames[i]), &module))
                GetModuleFileNameW(module, path, MAX_PATH);
            const auto offset = module != nullptr ? frames[i] - reinterpret_cast<DWORD64>(module) : frames[i];
            text << " " << juce::File(juce::String(path)).getFileName() << "+0x" << juce::String::toHexString(static_cast<juce::int64>(offset));
        }
        AppLog::instance().write(text);
    }

    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<double> lastBeat_{0.0};
    std::atomic<double> sampleEvery_{0.0};
    HANDLE screen_ = nullptr;
    std::mutex mutex_;
    juce::String doing_;
};

#else
class HangWatch {
public:
    struct Doing { explicit Doing(const juce::String&) {} };
};
#endif

} // namespace unleashing
