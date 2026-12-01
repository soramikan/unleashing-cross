// 本体の側の共有メモリの入れ物（仕様書 8.1）。プラグインが開いたままなら、本体を起動し直しても同じメモリに戻る。
#pragma once

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "../shared/committed_view.h"
#include "../shared/unleashing_shared.h"

namespace unleashing {

class SharedMapping {
public:
    SharedMapping() = default;
    SharedMapping(const SharedMapping&) = delete;
    SharedMapping& operator=(const SharedMapping&) = delete;
    ~SharedMapping() { close(); }

    bool open()
    {
        close();
        SetLastError(ERROR_SUCCESS);
        const HANDLE writer = CreateMutexW(nullptr, FALSE, L"Local\\UnleashingMixerAudioWriter_v1");
        const auto result = GetLastError();
        if (writer == nullptr)
            return false;
        if (result == ERROR_ALREADY_EXISTS) {
            CloseHandle(writer);
            return false;
        }
        writer_ = writer;
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(sizeof(SharedAudio)), kMappingName);
        if (!map_) {
            close();
            return false;
        }
        audio_ = static_cast<SharedAudio*>(MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedAudio)));
        // ほかのプログラムが同じ名前を予約だけ（SEC_RESERVE）で先に作っていると、書いた所で本体ごと落ちる。そのときは OBS へ送らない（最終チェック 1 回目の D1）
        if (audio_ != nullptr && !unleashing_shared::viewIsCommitted(audio_, sizeof(SharedAudio))) {
            close();
            return false;
        }
        wake_ = CreateEventW(nullptr, FALSE, FALSE, kEventName);
        if (audio_ == nullptr || wake_ == nullptr) {
            close();
            return false;
        }
        return true;
    }

    void close()
    {
        if (audio_)
            UnmapViewOfFile(audio_);
        if (map_)
            CloseHandle(map_);
        if (wake_)
            CloseHandle(wake_);
        if (writer_)
            CloseHandle(writer_);
        audio_ = nullptr;
        map_ = nullptr;
        wake_ = nullptr;
        writer_ = nullptr;
    }

    SharedAudio* audio() const { return audio_; }
    void* wakeArg() const { return wake_; }

    // 音のスレッドから呼ぶ。プラグインを起こす
    static void wake(void* arg) { SetEvent(static_cast<HANDLE>(arg)); }

private:
    HANDLE map_ = nullptr;
    HANDLE wake_ = nullptr;
    HANDLE writer_ = nullptr;
    SharedAudio* audio_ = nullptr;
};

} // namespace unleashing
