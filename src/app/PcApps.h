// PC の音の「アプリ毎の選択」（仕様書 2.55）の Windows 側。どのアプリが動いているかを読む係。
// 読むのに時間がかかることがある（機材ごとにセッションを聞く）ので、画面のスレッドでも音のスレッドでもなく専用のスレッドで読む。
// 全部の音を入れていて小窓も閉じている間は何も読まない。
#pragma once

#include <JuceHeader.h>
#include <juce_gui_basics/detail/juce_WindowingHelpers.h>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

#include "../core/PcAppBus.h"

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "version.lib")

namespace unleashing {

class PcAppsWatcher {
public:
    struct Row {
        std::wstring key;      // 小文字のファイル名
        juce::String name;     // 説明（例：Google Chrome）。なければファイル名
        juce::Image icon;
        float peak = 0.0f;     // 今鳴っている大きさ
        bool hasSession = false;
        std::wstring insideKey;   // 別の選んだアプリの流れに入っている。そのアプリの鍵。入っていなければ空（仕様書 2.56）
        bool familyOfColumn = false;   // アプリのトラックのアプリと親子なので PC の音に入らない（仕様書 2.122）
    };

    static constexpr size_t kMaxTargets = 32;

    ~PcAppsWatcher() { stop(); }

    // 受け取るプロセスが変わったら呼ばれる（このスレッドから）
    std::function<void(std::vector<AppStreamTarget>)> onTargets;

    void start()
    {
        stop_.store(false);
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_.store(true);
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

    // 画面のスレッドから
    void setPanelOpen(bool open)
    {
        panelOpen_.store(open);
        wake();
    }

    // 受け取りたいアプリの鍵。active が false の間は受け取るプロセスを探さない。
    // volumes は鍵ごとの配信の音量の置き場（仕様書 2.56）。指す先は本体が終わるまで消えない。
    // columns はアプリのトラックのアプリの鍵。その親子のプロセスは受け取らない（仕様書 2.122）
    void setWanted(bool active, std::vector<std::wstring> wanted, std::vector<const std::atomic<float>*> volumes = {}, std::vector<std::wstring> columns = {})
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // 選ばない・アプリを替えたときは、前のアプリの二重の知らせを残さない。次の見張りで調べ直す（v1.00 の検査 2026-11-19）
            if (!active || wanted != wanted_)
                playingOnWatched_.store(false);
            active_ = active;
            allExcept_ = false;
            excluded_.clear();
            columns_ = std::move(columns);
            wanted_ = std::move(wanted);
            wantedVolumes_ = std::move(volumes);
            wantedChanged_ = true;
        }
        wake();
    }

    // 全部の音の形でアプリの列があるとき（仕様書 2.114）。音を出したことのあるアプリ（とシステム音）を全部受け取り、excluded の鍵だけ外す。
    // Windows の「1 つだけ外す」取り方は Unleashing 自身を外すのに使っているので、アプリの列のアプリを外すにはこの形にする
    void setWantedAllExcept(bool active, std::vector<std::wstring> excluded)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_ = active;
            allExcept_ = true;
            columns_ = excluded;   // 外すのはアプリのトラックのアプリ。その親子も受け取らない（仕様書 2.122）
            excluded_ = std::move(excluded);
            wanted_.clear();
            wantedVolumes_.clear();
            wantedChanged_ = true;
        }
        wake();
    }

    // アプリの列の二重の知らせ（仕様書 2.114）。この再生先（ID）で、受け取りたいアプリが今鳴っているかを 2 秒ごとに見る。空なら見ない
    void setWatchDevice(const juce::String& id)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            watchDevice_ = id.toWideCharPointer();
            if (watchDevice_.empty())
                playingOnWatched_.store(false);
        }
        wake();
    }
    bool playingOnWatchedDevice() const { return playingOnWatched_.load(); }

    std::vector<Row> rows() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return rows_;
    }

    float systemPeak() const { return systemPeak_.load(std::memory_order_relaxed); }

    // 全部のプロセスの一覧を読んだ回数（試験で読む・最終チェック 1 回目の F10）
    static std::atomic<int>& processListReads()
    {
        static std::atomic<int> count{0};
        return count;
    }

private:
    void wake()
    {
        { std::lock_guard<std::mutex> lock(mutex_); wakeWanted_ = true; }
        wake_.notify_all();
    }

    static double seconds() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }

    static std::wstring lower(std::wstring s)
    {
        CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
        return s;
    }

    // 動いているプロセスの一覧。係（PC の音とアプリのトラックごと）が幾つあっても、同じ頃の一覧は 1 回だけ読んで配る（最終チェック 1 回目の F10）。
    // 前は係ごとに 2 秒おきに全部のプロセスを読んでいた（アプリのトラックが 6 本なら 2 秒に 7 回）。
    // fresh なら必ず読み直す（受け取りたいアプリを選び直したとき）。ほかは kSharedListSeconds より新しい一覧を使い回す
    static std::shared_ptr<const std::vector<AppProcess>> sharedProcesses(bool fresh)
    {
        struct Shared {
            std::mutex mutex;
            std::shared_ptr<const std::vector<AppProcess>> list;
            double readAt = 0.0;
        };
        static Shared shared;
        std::lock_guard<std::mutex> lock(shared.mutex);
        const double now = seconds();
        if (fresh || shared.list == nullptr || now - shared.readAt >= kSharedListSeconds) {
            shared.list = std::make_shared<const std::vector<AppProcess>>(readProcesses());
            shared.readAt = now;
        }
        return shared.list;
    }

    // 受け取るプロセスを次に見る時刻。どの係も同じ 2 秒の刻みにそろえて、一覧を 1 回だけ読めるようにする（F10）
    static double nextTargetsTime(double now) { return (std::floor(now / kTargetsIntervalSeconds) + 1.0) * kTargetsIntervalSeconds; }

    static std::vector<AppProcess> readProcesses()
    {
        processListReads().fetch_add(1, std::memory_order_relaxed);
        std::vector<AppProcess> out;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return out;
        PROCESSENTRY32W e{};
        e.dwSize = sizeof(e);
        if (Process32FirstW(snap, &e)) {
            do {
                AppProcess p;
                p.pid = e.th32ProcessID;
                p.parent = e.th32ParentProcessID;
                DWORD session = 0;
                p.session = ProcessIdToSessionId(e.th32ProcessID, &session) ? session : 0xffffffffUL;
                p.exe = lower(e.szExeFile);
                if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
                    FILETIME created{}, exited{}, kernel{}, user{};
                    if (GetProcessTimes(h, &created, &exited, &kernel, &user))
                        p.created = (static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
                    CloseHandle(h);
                }
                out.push_back(std::move(p));
            } while (Process32NextW(snap, &e));
        }
        CloseHandle(snap);
        return out;
    }

    static juce::String imagePath(DWORD pid)
    {
        juce::String path;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            wchar_t buffer[1024];
            DWORD size = 1024;
            if (QueryFullProcessImageNameW(h, 0, buffer, &size))
                path = juce::String(buffer);
            CloseHandle(h);
        }
        return path;
    }

    // ファイルの説明（タスクマネージャーに出る名前）。なければ .exe を除いたファイル名
    static juce::String describe(const juce::String& path, const std::wstring& key)
    {
        juce::String fallback(key.c_str());
        fallback = fallback.upToLastOccurrenceOf(".", false, false);
        if (path.isEmpty())
            return fallback;
        DWORD ignored = 0;
        const DWORD size = GetFileVersionInfoSizeW(path.toWideCharPointer(), &ignored);
        if (size == 0)
            return juce::File(path).getFileNameWithoutExtension();
        std::vector<BYTE> data(size);
        if (!GetFileVersionInfoW(path.toWideCharPointer(), 0, size, data.data()))
            return juce::File(path).getFileNameWithoutExtension();
        struct Translation {
            WORD language, codepage;
        };
        Translation* list = nullptr;
        UINT bytes = 0;
        if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&list), &bytes) && bytes >= sizeof(Translation)) {
            wchar_t query[64];
            swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\FileDescription", list[0].language, list[0].codepage);
            wchar_t* text = nullptr;
            UINT length = 0;
            if (VerQueryValueW(data.data(), query, reinterpret_cast<void**>(&text), &length) && length > 1) {
                const auto described = juce::String(text).trim();
                if (described.isNotEmpty())
                    return described;
            }
        }
        return juce::File(path).getFileNameWithoutExtension();
    }

    // タスクバーに出る形の窓を持つプロセス
    static std::unordered_set<DWORD> processesWithWindows()
    {
        std::unordered_set<DWORD> out;
        EnumWindows(
            [](HWND h, LPARAM param) -> BOOL {
                auto& set = *reinterpret_cast<std::unordered_set<DWORD>*>(param);
                if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) != nullptr)
                    return TRUE;
                if ((GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0)
                    return TRUE;
                DWORD cloaked = 0;
                if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0)
                    return TRUE;
                wchar_t title[8];
                if (GetWindowTextW(h, title, 8) == 0)
                    return TRUE;
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                set.insert(pid);
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&out));
        return out;
    }

    struct SessionMeter {
        std::wstring key;   // 空はシステム音
        Microsoft::WRL::ComPtr<IAudioMeterInformation> meter;
    };

    // WebView2 はアプリの中の部品なので、親のアプリの音として扱う。名前とアイコンも親から読む
    static const AppProcess* appOwnerOf(unsigned long pid, const std::unordered_map<unsigned long, const AppProcess*>& byPid)
    {
        const auto found = byPid.find(pid);
        if (found == byPid.end())
            return nullptr;
        const auto* p = found->second;
        if (p->exe != L"msedgewebview2.exe")
            return p;
        for (int depth = 0; depth < 16; ++depth) {
            const auto parent = byPid.find(p->parent);
            if (parent == byPid.end() || !isRealParent(*p, *parent->second))
                break;
            p = parent->second;
            if (p->exe != L"msedgewebview2.exe")
                return p;
        }
        return found->second;
    }

    // 音のセッションを持つアプリの鍵（仕様書 2.114）。device が空なら全部の再生先。activeOnly なら今鳴っているセッションだけ。
    // 名前の読み方は readList と同じ（WebView2 は親のアプリ・隠すプロセスと自分の親子は除く）
    static std::unordered_set<std::wstring> sessionKeys(const std::vector<AppProcess>& processes, const std::wstring& device, bool activeOnly)
    {
        using Microsoft::WRL::ComPtr;
        std::unordered_set<std::wstring> keys;
        std::unordered_map<unsigned long, const AppProcess*> byPid;
        for (const auto& p : processes)
            byPid[p.pid] = &p;
        const auto self = GetCurrentProcessId();
        DWORD ownSession = 0;
        ProcessIdToSessionId(self, &ownSession);
        const auto related = relatedToSelf(processes, self);
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDeviceCollection> devices;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)))
            return keys;
        UINT deviceCount = 0;
        devices->GetCount(&deviceCount);
        for (UINT d = 0; d < deviceCount; ++d) {
            ComPtr<IMMDevice> item;
            if (FAILED(devices->Item(d, &item)))
                continue;
            if (!device.empty()) {
                LPWSTR id = nullptr;
                bool same = false;
                if (SUCCEEDED(item->GetId(&id))) {
                    same = device == id;
                    CoTaskMemFree(id);
                }
                if (!same)
                    continue;
            }
            ComPtr<IAudioSessionManager2> manager;
            ComPtr<IAudioSessionEnumerator> sessions;
            if (FAILED(item->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) || FAILED(manager->GetSessionEnumerator(&sessions)))
                continue;
            int count = 0;
            sessions->GetCount(&count);
            for (int i = 0; i < count; ++i) {
                ComPtr<IAudioSessionControl> control;
                ComPtr<IAudioSessionControl2> control2;
                if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&control2)))
                    continue;
                AudioSessionState state = AudioSessionStateExpired;
                control->GetState(&state);
                if (state == AudioSessionStateExpired || (activeOnly && state != AudioSessionStateActive))
                    continue;
                if (control2->IsSystemSoundsSession() == S_OK)
                    continue;
                DWORD pid = 0;
                if (FAILED(control2->GetProcessId(&pid)) || pid == 0 || related.count(pid) != 0)
                    continue;
                const auto proc = byPid.find(pid);
                if (proc == byPid.end() || proc->second->session != ownSession)
                    continue;
                const auto* owner = appOwnerOf(pid, byPid);
                if (owner == nullptr || isHiddenAppProcess(owner->exe) || related.count(owner->pid) != 0)
                    continue;
                keys.insert(owner->exe);
            }
        }
        return keys;
    }

    void readList(const std::vector<AppProcess>& processes, const std::vector<std::wstring>& wanted, const std::vector<std::wstring>& columns)
    {
        using Microsoft::WRL::ComPtr;
        std::unordered_map<unsigned long, const AppProcess*> byPid;
        for (const auto& p : processes)
            byPid[p.pid] = &p;
        const auto self = GetCurrentProcessId();
        DWORD ownSession = 0;
        ProcessIdToSessionId(self, &ownSession);
        const auto related = relatedToSelf(processes, self);
        std::unordered_map<size_t, size_t> insideOf;
        chooseAppTargets(processes, self, ownSession, wanted, kMaxTargets, &insideOf, &columns);
        const auto family = familyOfColumns(processes, self, ownSession, columns);

        std::map<std::wstring, unsigned long> found;       // 鍵 → 名前を読むプロセス
        std::unordered_set<std::wstring> withSession;
        std::vector<SessionMeter> meters;

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDeviceCollection> devices;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) && SUCCEEDED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices))) {
            UINT deviceCount = 0;
            devices->GetCount(&deviceCount);
            for (UINT d = 0; d < deviceCount; ++d) {
                ComPtr<IMMDevice> device;
                ComPtr<IAudioSessionManager2> manager;
                ComPtr<IAudioSessionEnumerator> sessions;
                if (FAILED(devices->Item(d, &device)) || FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)) || FAILED(manager->GetSessionEnumerator(&sessions)))
                    continue;
                int count = 0;
                sessions->GetCount(&count);
                for (int i = 0; i < count; ++i) {
                    ComPtr<IAudioSessionControl> control;
                    ComPtr<IAudioSessionControl2> control2;
                    if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&control2)))
                        continue;
                    AudioSessionState state = AudioSessionStateExpired;
                    control->GetState(&state);
                    if (state == AudioSessionStateExpired)
                        continue;
                    SessionMeter m;
                    if (FAILED(control.As(&m.meter)))
                        m.meter.Reset();
                    if (control2->IsSystemSoundsSession() == S_OK) {
                        if (m.meter != nullptr)
                            meters.push_back(std::move(m));
                        continue;
                    }
                    DWORD pid = 0;
                    if (FAILED(control2->GetProcessId(&pid)) || pid == 0 || related.count(pid) != 0)
                        continue;
                    const auto proc = byPid.find(pid);
                    if (proc == byPid.end() || proc->second->session != ownSession)
                        continue;
                    const auto* owner = appOwnerOf(pid, byPid);
                    if (owner == nullptr || isHiddenAppProcess(owner->exe) || related.count(owner->pid) != 0)
                        continue;
                    found.try_emplace(owner->exe, owner->pid);
                    withSession.insert(owner->exe);
                    m.key = owner->exe;
                    if (m.meter != nullptr)
                        meters.push_back(std::move(m));
                }
            }
        }
        for (const DWORD pid : processesWithWindows()) {
            const auto proc = byPid.find(pid);
            if (proc == byPid.end() || related.count(pid) != 0 || proc->second->session != ownSession || isHiddenAppProcess(proc->second->exe))
                continue;
            // WebView2 の窓の持ち主が隠す相手（explorer など）や自分のこともある。音の分岐と同じように見る（0.31 の検査）
            if (const auto* owner = appOwnerOf(pid, byPid); owner != nullptr && !isHiddenAppProcess(owner->exe) && related.count(owner->pid) == 0)
                found.try_emplace(owner->exe, owner->pid);
        }
        // 窓も音もなくても、選んであるアプリが動いていれば行を出す
        for (const auto& w : wanted)
            for (const auto& p : processes)
                if (p.exe == w && p.session == ownSession && related.count(p.pid) == 0)
                    found.try_emplace(w, p.pid);

        std::vector<Row> rows;
        rows.reserve(found.size());
        for (const auto& [key, pid] : found) {
            Row row;
            row.key = key;
            row.hasSession = withSession.count(key) != 0;
            auto cached = cache_.find(key);
            if (cached == cache_.end()) {
                const auto path = imagePath(pid);
                Cached entry;
                entry.name = describe(path, key);
                if (path.isNotEmpty())
                    entry.icon = juce::detail::WindowingHelpers::createIconForFile(juce::File(path));
                cached = cache_.emplace(key, std::move(entry)).first;
            }
            row.name = cached->second.name;
            row.icon = cached->second.icon;
            for (const auto& [wantedIndex, ownerIndex] : insideOf)
                if (wanted[wantedIndex] == key)
                    row.insideKey = wanted[ownerIndex];
            // 動いているこのアプリのプロセスが全部アプリのトラックの親子なら、PC の音には入らない（仕様書 2.122）
            if (!family.empty() && std::find(columns.begin(), columns.end(), key) == columns.end()) {
                bool any = false, allFamily = true;
                for (const auto& p : processes)
                    if (p.exe == key && p.session == ownSession && related.count(p.pid) == 0) {
                        any = true;
                        allFamily = allFamily && family.count(p.pid) != 0;
                    }
                row.familyOfColumn = any && allFamily;
            }
            rows.push_back(std::move(row));
        }
        meters_ = std::move(meters);
        std::lock_guard<std::mutex> lock(mutex_);
        const auto old = std::move(rows_);
        rows_ = std::move(rows);
        for (auto& r : rows_)
            for (const auto& o : old)
                if (o.key == r.key)
                    r.peak = o.peak;
    }

    void readMeters()
    {
        std::map<std::wstring, float> peaks;
        float system = 0.0f;
        for (const auto& m : meters_) {
            float value = 0.0f;
            if (FAILED(m.meter->GetPeakValue(&value)))
                continue;
            if (m.key.empty())
                system = std::max(system, value);
            else
                peaks[m.key] = std::max(peaks[m.key], value);
        }
        systemPeak_.store(system, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& r : rows_) {
            const auto found = peaks.find(r.key);
            r.peak = found != peaks.end() ? found->second : 0.0f;
        }
    }

    void run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const auto self = GetCurrentProcessId();
        DWORD ownSession = 0;
        ProcessIdToSessionId(self, &ownSession);
        double nextTargets = 0.0, nextList = 0.0;
        std::vector<AppStreamTarget> sent;
        bool sentAny = false;
        while (!stop_.load()) {
            const bool panel = panelOpen_.load();
            bool active = false;
            bool changed = false;
            std::vector<std::wstring> wanted;
            std::vector<const std::atomic<float>*> volumes;
            bool allExcept = false;
            std::vector<std::wstring> excluded;
            std::vector<std::wstring> columns;
            std::wstring watchDevice;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                active = active_;
                wanted = wanted_;
                volumes = wantedVolumes_;
                changed = wantedChanged_;
                wantedChanged_ = false;
                allExcept = allExcept_;
                excluded = excluded_;
                columns = columns_;
                watchDevice = watchDevice_;
            }
            const double now = seconds();
            // 開き直した受け取り側へ必ず届ける
            if (changed) {
                nextTargets = 0.0;
                sentAny = false;
            }
            const bool targetsDue = active && now >= nextTargets;
            const bool listDue = panel && now >= nextList;
            if (targetsDue || listDue) {
                const auto shared = sharedProcesses(changed);
                const auto& processes = *shared;
                if (targetsDue) {
                    nextTargets = nextTargetsTime(now);
                    if (allExcept) {
                        // 音のセッションを持つアプリを全部（仕様書 2.114）。外す鍵とシステム音の行の鍵の扱いは 2.55 と同じ
                        wanted.clear();
                        volumes.clear();
                        wanted.push_back(systemSoundKey());
                        for (const auto& key : sessionKeys(processes, {}, false))
                            if (std::find(excluded.begin(), excluded.end(), key) == excluded.end())
                                wanted.push_back(key);
                    }
                    if (!watchDevice.empty()) {
                        const auto keys = sessionKeys(processes, watchDevice, true);
                        const bool playing = std::any_of(wanted.begin(), wanted.end(), [&](const std::wstring& k) { return keys.count(k) != 0; });
                        // 数えている間に選び直し・選ばない・見る再生先の替えがあったら書かない。
                        // 書くと、選ばないにした後に前のアプリの知らせが残った（v1.00 の検査 2026-11-19 の 2 回目）
                        std::lock_guard<std::mutex> lock(mutex_);
                        if (!wantedChanged_ && active_ && watchDevice_ == watchDevice)
                            playingOnWatched_.store(playing);
                    }
                    std::vector<AppStreamTarget> targets;
                    for (const auto& t : chooseAppTargets(processes, self, ownSession, wanted, kMaxTargets, nullptr, &columns))
                        targets.emplace_back(t.pid, t.key < volumes.size() ? volumes[t.key] : nullptr);
                    if (!(sentAny && targets == sent) && onTargets) {
                        onTargets(targets);
                        sent = targets;
                        sentAny = true;
                    }
                }
                if (listDue) {
                    nextList = now + kListIntervalSeconds;
                    readList(processes, wanted, columns);
                }
            }
            if (!active)
                sentAny = false;
            if (panel) {
                readMeters();
            } else if (!meters_.empty()) {
                meters_.clear();   // 閉じたら機材を掴まない
                nextList = 0.0;
            }
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(panel ? 66 : active ? 500 : 2000), [this] { return wakeWanted_ || stop_.load(); });
            wakeWanted_ = false;
        }
        meters_.clear();
        CoUninitialize();
    }

    struct Cached {
        juce::String name;
        juce::Image icon;
    };

    static constexpr double kTargetsIntervalSeconds = 2.0;
    static constexpr double kListIntervalSeconds = 1.0;
    // 係どうしで一覧を使い回す長さ。係は 2 秒の刻みから 0.5 秒（見張りの間隔）までに来るので、その間の一覧を 1 つにする（F10）
    static constexpr double kSharedListSeconds = 0.75;

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> panelOpen_{false};
    std::atomic<float> systemPeak_{0.0f};
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool wakeWanted_ = false;
    bool active_ = false;
    bool wantedChanged_ = false;
    std::vector<std::wstring> wanted_;
    std::vector<const std::atomic<float>*> wantedVolumes_;
    bool allExcept_ = false;                 // 仕様書 2.114
    std::vector<std::wstring> excluded_;
    std::vector<std::wstring> columns_;   // アプリのトラックのアプリの鍵（仕様書 2.122）
    std::wstring watchDevice_;
    std::atomic<bool> playingOnWatched_{false};
    std::vector<Row> rows_;
    // このスレッドだけが触る
    std::map<std::wstring, Cached> cache_;
    std::vector<SessionMeter> meters_;
};

} // namespace unleashing
