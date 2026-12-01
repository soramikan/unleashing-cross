// Windows 全体のキーを受ける係（仕様書 2.101）。キーボードのフック（WH_KEYBOARD_LL）で全部のキーの押し下げと離しを見る。
// キーは止めずにほかのアプリへそのまま渡す。0.34 までの RegisterHotKey は、登録したキーをほかのアプリへ渡さず、
// 文字のキーだけや X + L + T のような組を入れられなかった
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "ui/KeyChord.h"

namespace unleashing {

class KeyHookService {
public:
    using Callback = std::function<void(int)>;

    static KeyHookService& instance()
    {
        static KeyHookService service;
        return service;
    }

    ~KeyHookService() { shutdown(); }

    // 組の一覧を足す。押されたら cb に一覧の番号を渡す。cb はキーのスレッドで呼ぶので、軽い処理だけにする
    int addGroup(std::vector<ui::KeyChord> chords, Callback cb)
    {
        int id = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            id = nextId_++;
            groups_.push_back({id, std::move(chords), std::move(cb)});
        }
        sync();
        return id;
    }

    // 外した後は、その組の cb は呼ばない（呼んでいる最中なら終わるのを待つ）
    void removeGroup(int id)
    {
        if (id == 0)
            return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            groups_.erase(std::remove_if(groups_.begin(), groups_.end(), [id](const Group& g) { return g.id == id; }), groups_.end());
        }
        { std::lock_guard<std::recursive_mutex> wait(dispatch_); }
        sync();
    }

    // フックがかかっているか。キーを 1 つも入れていない間はかけない
    bool hooked() const { return hooked_.load(); }

    // キーを入れる（2.101）。入れている間もフックをかける
    void beginCapture()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            capture_.begin();
            capturing_ = true;
        }
        sync();
    }
    ui::ChordCapture captureState() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return capture_;
    }
    void endCapture()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!capturing_)
                return;
            capturing_ = false;
            capture_ = {};
        }
        sync();
    }

    // 試験用：かかっているフックの数と組の数
    int bindingCountForTest() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        int n = 0;
        for (const auto& g : groups_)
            n += static_cast<int>(g.chords.size());
        return n;
    }
    int rehooksForTest() const { return rehooks_.load(); }
    void rehookNowForTest() { post(kRehook); }

    // 働き（cb）の中から：その働きを動かしたキーを押した瞬間に押していたキー（仕様書 2.123）。
    // キーのスレッドの cb の中だけで読む。フックを通らずに呼んだときは空
    const std::bitset<256>& heldForCallback() const { return callbackHeld_; }
    // 同じく：その押しの番号（キーを押すたびに 1 つ増える。同じ押しでそろった組は同じ番号）と押したキー。フックを通らないときは 0
    unsigned long long pressForCallback() const { return callbackPress_; }
    unsigned keyForCallback() const { return callbackKey_; }

private:
    static constexpr UINT kSync = WM_APP + 41;
    static constexpr UINT kFire = WM_APP + 42;
    static constexpr UINT kRehook = WM_APP + 43;
    static constexpr UINT kRehookMs = 60000;   // 外されたときに備えて 1 分ごとにかけ直す

    struct Group {
        int id = 0;
        std::vector<ui::KeyChord> chords;
        Callback cb;
    };
    struct Binding {
        int group = 0;
        int index = 0;
        std::bitset<256> held;   // 働きを動かしたキーを押した瞬間のキーの状態（仕様書 2.123）
        unsigned long long press = 0;   // その押しの番号
        unsigned key = 0;               // 押したキー
    };

    KeyHookService() = default;

    void ensureThread()
    {
        if (thread_.joinable())
            return;
        quit_.store(false);
        thread_ = std::thread([this] { run(); });
        while (threadId_.load() == 0)
            Sleep(1);
    }

    void post(UINT message)
    {
        std::lock_guard<std::mutex> lock(threadMutex_);
        ensureThread();
        PostThreadMessageW(threadId_.load(), message, 0, 0);
    }

    // 組と入れ方の変更をキーのスレッドへ渡して、フックをかける・外すのを待つ
    void sync()
    {
        if (threadId_.load() == GetCurrentThreadId()) {
            apply();   // キーのスレッドの中（押されたキーの働きから組を変えたとき）は、ここでそのまま行う
            return;
        }
        std::unique_lock<std::mutex> lock(syncMutex_);
        const auto want = ++syncAsked_;
        lock.unlock();
        post(kSync);
        lock.lock();
        syncDone_cv_.wait_for(lock, std::chrono::milliseconds(1000), [&] { return syncDone_ >= want; });
    }

    // キーのスレッドで呼ぶ
    void apply()
    {
        std::vector<ui::KeyChord> chords;
        std::vector<Binding> table;
        bool need = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const auto& g : groups_)
                for (size_t i = 0; i < g.chords.size(); ++i) {
                    chords.push_back(g.chords[i]);
                    table.push_back({g.id, static_cast<int>(i)});
                }
            need = !chords.empty() || capturing_;
        }
        matcher_.setBindings(std::move(chords));
        table_ = std::move(table);
        if (need && hook_ == nullptr)
            hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &KeyHookService::hookProc, GetModuleHandleW(nullptr), 0);
        else if (!need && hook_ != nullptr) {
            UnhookWindowsHookEx(hook_);
            hook_ = nullptr;
            matcher_.clearHeld();
        }
        hooked_.store(hook_ != nullptr);
        {
            std::lock_guard<std::mutex> lock(syncMutex_);
            syncDone_ = syncAsked_;
        }
        syncDone_cv_.notify_all();
    }

    void run()
    {
        MSG message;
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // キューを作ってから番号を知らせる
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        const UINT_PTR timer = SetTimer(nullptr, 0, kRehookMs, nullptr);
        threadId_.store(GetCurrentThreadId());
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (message.message == kSync) {
                apply();
            } else if (message.message == kFire) {
                dispatch();
            } else if (message.message == WM_TIMER || message.message == kRehook) {
                rehook();
            }
        }
        if (timer != 0)
            KillTimer(nullptr, timer);
        if (hook_ != nullptr)
            UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
        hooked_.store(false);
    }

    // かけ直す。新しいフックをかけてから古いものを外すので隙間はない。かけられなかったときもここで試し直す
    void rehook()
    {
        bool need = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            need = !groups_.empty() || capturing_;
        }
        if (!need)
            return;
        if (HHOOK fresh = SetWindowsHookExW(WH_KEYBOARD_LL, &KeyHookService::hookProc, GetModuleHandleW(nullptr), 0); fresh != nullptr) {
            if (hook_ != nullptr)
                UnhookWindowsHookEx(hook_);
            hook_ = fresh;
            rehooks_.fetch_add(1);
        }
        hooked_.store(hook_ != nullptr);
    }

    void dispatch()
    {
        auto fires = std::move(pending_);
        pending_.clear();
        for (const auto& b : fires) {
            std::lock_guard<std::recursive_mutex> running(dispatch_);
            Callback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                for (const auto& g : groups_)
                    if (g.id == b.group)
                        cb = g.cb;
            }
            if (cb) {
                callbackHeld_ = b.held;
                callbackPress_ = b.press;
                callbackKey_ = b.key;
                cb(b.index);
                callbackHeld_.reset();
                callbackPress_ = 0;
                callbackKey_ = 0;
            }
        }
    }

    // NumLock を切ったテンキーは矢印などと同じ番号で来る。拡張の印がないものはテンキーとして扱う（v0.26・2.13 のテンキーと同じキー）
    static unsigned normalise(const KBDLLHOOKSTRUCT& info)
    {
        unsigned k = info.vkCode & 0xFFu;
        if ((info.flags & LLKHF_EXTENDED) == 0) {
            switch (k) {
                case VK_INSERT: k = VK_NUMPAD0; break;
                case VK_END: k = VK_NUMPAD1; break;
                case VK_DOWN: k = VK_NUMPAD2; break;
                case VK_NEXT: k = VK_NUMPAD3; break;
                case VK_LEFT: k = VK_NUMPAD4; break;
                case VK_CLEAR: k = VK_NUMPAD5; break;
                case VK_RIGHT: k = VK_NUMPAD6; break;
                case VK_HOME: k = VK_NUMPAD7; break;
                case VK_UP: k = VK_NUMPAD8; break;
                case VK_PRIOR: k = VK_NUMPAD9; break;
                case VK_DELETE: k = VK_DECIMAL; break;
                default: break;
            }
        }
        return ui::genericKey(k);
    }

    // フックの知らせ。Windows は返事の遅いフックを黙って外すので、組を比べて合図を残すだけにして、すぐ返す。
    // 働きはこの後、同じスレッドの dispatch で動かす
    static LRESULT CALLBACK hookProc(int code, WPARAM wParam, LPARAM lParam)
    {
        if (code == HC_ACTION && lParam != 0)
            instance().onKey(*reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam), wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    void onKey(const KBDLLHOOKSTRUCT& info, bool down)
    {
        const unsigned raw = info.vkCode & 0xFFu;
        if (raw == 0 || raw == 0xFF || raw == VK_PACKET)
            return;
        const unsigned k = normalise(info);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (capturing_) {
                capture_.key(k, down);
                return;   // 入れている間は働きを動かさない
            }
        }
        if (!down) {
            matcher_.release(k);
            return;
        }
        rawOf_[k] = static_cast<unsigned char>(raw);
        ++pressSerial_;
        // 押しているはずのキーがまだ押されているかを Windows に聞く。この知らせの前までのキーの状態が返る
        const auto stillDown = [this](unsigned held) {
            const unsigned physical = rawOf_[held] != 0 ? rawOf_[held] : held;
            return (GetAsyncKeyState(static_cast<int>(physical)) & 0x8000) != 0;
        };
        const auto fired = matcher_.press(k, stillDown);
        if (fired.empty())
            return;
        const bool wake = pending_.empty();
        for (const int i : fired)
            if (juce::isPositiveAndBelow(i, static_cast<int>(table_.size()))) {
                auto b = table_[static_cast<size_t>(i)];
                b.held = matcher_.heldKeys();
                b.press = pressSerial_;
                b.key = k;
                pending_.push_back(b);
            }
        if (wake)
            PostThreadMessageW(GetCurrentThreadId(), kFire, 0, 0);
    }

    void shutdown()
    {
        std::lock_guard<std::mutex> lock(threadMutex_);
        if (!thread_.joinable())
            return;
        while (!PostThreadMessageW(threadId_.load(), WM_QUIT, 0, 0))
            Sleep(1);
        thread_.join();
        threadId_.store(0);
    }

    mutable std::mutex mutex_;   // groups_・capturing_・capture_
    std::recursive_mutex dispatch_;
    std::mutex threadMutex_;
    std::mutex syncMutex_;
    std::condition_variable syncDone_cv_;
    unsigned long long syncAsked_ = 0, syncDone_ = 0;
    std::vector<Group> groups_;
    int nextId_ = 1;
    bool capturing_ = false;
    ui::ChordCapture capture_;
    std::thread thread_;
    std::atomic<DWORD> threadId_{0};
    std::atomic<bool> quit_{false};
    std::atomic<bool> hooked_{false};
    std::atomic<int> rehooks_{0};
    // ここから下はキーのスレッドだけが触る
    HHOOK hook_ = nullptr;
    ui::ChordMatcher matcher_;
    std::vector<Binding> table_;
    std::vector<Binding> pending_;
    std::bitset<256> callbackHeld_;
    unsigned long long callbackPress_ = 0;
    unsigned callbackKey_ = 0;
    unsigned long long pressSerial_ = 0;
    std::array<unsigned char, 256> rawOf_{};
};

// 一組のキーの一覧（0.34 までの GlobalHotkeys と同じ使い方）。start で一覧ごと入れ替え、stop で外す
class GlobalHotkeys {
public:
    struct Key {
        unsigned modifiers = 0;
        unsigned key = 0;
    };

    ~GlobalHotkeys() { stop(); }

    void start(std::vector<Key> keys, std::function<void(int)> onPressed)
    {
        stop();
        count_ = static_cast<int>(keys.size());
        if (keys.empty())
            return;
        std::vector<ui::KeyChord> chords;
        for (const auto& k : keys)
            chords.push_back(ui::chordOf(k.modifiers, k.key));
        id_ = KeyHookService::instance().addGroup(std::move(chords), std::move(onPressed));
    }

    void stop()
    {
        if (id_ != 0)
            KeyHookService::instance().removeGroup(id_);
        id_ = 0;
        count_ = 0;
    }

    // フックがかかっていて、その番号のキーを見ているか
    bool registered(int index = 0) const
    {
        return id_ != 0 && juce::isPositiveAndBelow(index, count_) && KeyHookService::instance().hooked();
    }

private:
    int id_ = 0;
    int count_ = 0;
};

} // namespace unleashing
