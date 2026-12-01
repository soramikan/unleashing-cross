// VST を調べる子プロセスの見張り。認証などの窓が出たら、窓に触らずプロセスごと閉じる（仕様書 9.2）。
#pragma once

#include <JuceHeader.h>

#include <set>
#include <utility>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <functional>
#include <map>

namespace unleashing {

// プロセスが起動した時刻。読めなければ 0
inline ULONGLONG processStartTime(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr)
        return 0;
    FILETIME created{}, exited{}, kernel{}, user{};
    ULONGLONG time = 0;
    if (GetProcessTimes(h, &created, &exited, &kernel, &user))
        time = (static_cast<ULONGLONG>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    CloseHandle(h);
    return time;
}

// root の子と孫。Windows は親が終わった後も親の番号を残して、その番号を別のプロセスへ使い回す。
// 親より先に起動したものは本当の子ではない。番号だけで見ると Explorer なども子に数えて、強制終了してしまう（0.31・A2）
inline std::set<DWORD> treeOf(DWORD root, const std::vector<std::pair<DWORD, DWORD>>& all, const std::function<ULONGLONG(DWORD)>& startTime)
{
    std::set<DWORD> tree{root};
    std::map<DWORD, ULONGLONG> known;
    const auto bornAt = [&](DWORD pid) {
        const auto it = known.find(pid);
        return it != known.end() ? it->second : known[pid] = startTime(pid);
    };
    bool grew = true;
    while (grew) {
        grew = false;
        for (const auto& [pid, parent] : all) {
            if (tree.count(parent) == 0 || tree.count(pid) != 0)
                continue;
            const auto child = bornAt(pid);
            const auto father = bornAt(parent);
            if (child != 0 && father != 0 && child >= father && tree.insert(pid).second)
                grew = true;
        }
    }
    return tree;
}

inline std::set<DWORD> processTree(DWORD root)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return {root};
    std::vector<std::pair<DWORD, DWORD>> all;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    if (Process32FirstW(snap, &e)) {
        do {
            all.emplace_back(e.th32ProcessID, e.th32ParentProcessID);
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    return treeOf(root, all, processStartTime);
}

struct WindowSearch {
    const std::set<DWORD>* pids;
    juce::StringArray titles;
};

inline BOOL CALLBACK collectWindow(HWND hwnd, LPARAM arg)
{
    auto* search = reinterpret_cast<WindowSearch*>(arg);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (search->pids->count(pid) == 0 || !IsWindowVisible(hwnd))
        return TRUE;
    RECT r{};
    GetWindowRect(hwnd, &r);
    if (r.right - r.left < 50 || r.bottom - r.top < 30)
        return TRUE;
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, 255);
    search->titles.add(juce::String(title));
    return TRUE;
}

inline juce::StringArray visibleWindows(const std::set<DWORD>& pids)
{
    WindowSearch search{&pids, {}};
    EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&search));
    return search.titles;
}

// 親は呼ぶ側が閉じる
inline void killTree(const std::set<DWORD>& pids, DWORD root)
{
    for (const auto pid : pids) {
        if (pid == root)
            continue;
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
    }
}

} // namespace unleashing
