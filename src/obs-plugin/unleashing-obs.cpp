// OBS 専用プラグイン。本体が共有メモリへ書いたマスターの音を、OBS の音声ソースとして渡す（仕様書 8 章）。
// OBS 32.2.2 のヘッダーで作る。OBS は新しい libobs で作ったプラグインを読まないので、
// 古い方に揃えておけば 32.2.2 でも 33 系でも読み込める。
// Copyright (C) 2026 Yuruico Vaisravana
// This program is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 2 of the
// License, or (at your option) any later version.
#include <obs-module.h>
#include <util/platform.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <avrt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

#include "../shared/committed_view.h"
#include "../shared/unleashing_shared.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("unleashing-obs", "en-US")
OBS_MODULE_AUTHOR("Yuruico Vaisravana")

MODULE_EXPORT const char* obs_module_name(void)
{
    return "Unleashing";
}

MODULE_EXPORT const char* obs_module_description(void)
{
    return "Receives the master audio of Unleashing - Extra Stream Mixer -";
}

namespace {

using namespace unleashing;

constexpr const char* kPluginVersion = "1.00";   // 本体と同じ版（仕様書の版）
constexpr int kWakeTimeoutMs = 20;
constexpr int64_t kBeatTimeoutMs = 200;
constexpr int64_t kBeatTimeoutMaxMs = 1500;
constexpr double kXResyncNs = 15.0e6;   // 映像との差がこれより変わったら置き直す
constexpr uint32_t kMaxChunkFrames = 1024;
constexpr uint32_t kMaxBufferMarginMs = 30;   // OBS の音声バッファの上限から残す余裕

// OBS は音が足りないと音を捨てずに時刻だけ 1 区切り（21.3 ms）進めるので、以後ずっとその分ずれる（obs-audio.c の discard_audio）。
// バッファは先頭の音の時刻に合わせて増え、一度増えると減らない。そこで最初の音の前にこれだけ無音を付けて
// バッファを「X＋余裕」にする。本物の音は書けたらすぐ渡す。余裕は区切りの半端の分を引いて 20 ms 以上になる
constexpr double kPrerollNs = 42.0e6;

// この OBS の中で、どの X までバッファを作らせたか。OBS を閉じるまで減らないので、ソースごとには持たない
std::atomic<double> g_prerolledXNs{-1.0};

// OBS の時刻の決まり（libobs の obs-source.c）。音が飛んだ後は、どちらにも当たらない形で渡す
constexpr double kObsSmoothingNs = 70.0e6;    // 前の音の終わりからこれ未満の差は、時刻を無視して続きにされる
constexpr double kMinJumpNs = 75.0e6;
constexpr double kMaxJumpNs = 1900.0e6;       // 2 秒を超えて離れると、時刻を捨てて届いた時刻に置かれる

struct Source {
    obs_source_t* obs = nullptr;
    std::thread thread;
    std::atomic<bool> running{false};
    // 映っていないソースの音は OBS に渡さない。映ったら activate で最新の位置から始める
    std::atomic<bool> active{false};
    std::atomic<bool> resyncRequested{true};
};

int64_t qpcNow()
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}

int64_t qpcFrequency()
{
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return v.QuadPart;
}

// 本体が書いた基準点を、書き換えの途中でない形で読む
bool readAnchor(const SharedHeader& h, uint64_t& frame, int64_t& qpc)
{
    for (int i = 0; i < 8; ++i) {
        const uint32_t a = h.anchorSeq.load(std::memory_order_acquire);
        if (a & 1u)
            continue;
        frame = h.anchorFrame.load(std::memory_order_relaxed);
        qpc = h.anchorQpc.load(std::memory_order_relaxed);
        if (h.anchorSeq.load(std::memory_order_acquire) == a)
            return a != 0;
    }
    return false;
}

// 低遅延の音声バッファでは、古い時刻の音を OBS が捨て続けて無音になる（段階 0 で確認）。
// そこで OBS の設定から、時刻をどこまで戻してよいかを決める
uint32_t xCapMicros()
{
    obs_audio_info2 info = {};
    if (!obs_get_audio_info2(&info))
        return 0;
    if (info.fixed_buffering || info.max_buffering_ms <= kMaxBufferMarginMs)
        return 0;
    return (info.max_buffering_ms - kMaxBufferMarginMs) * 1000u;
}

// startNs から frames 分の無音を渡す
void outputSilence(obs_source_t* source, const std::vector<float>& silence, uint32_t frames, uint32_t rate, double startNs)
{
    for (uint32_t done = 0; done < frames;) {
        const uint32_t chunk = std::min<uint32_t>(frames - done, kMaxChunkFrames);
        obs_source_audio audio = {};
        audio.data[0] = reinterpret_cast<const uint8_t*>(silence.data());
        audio.data[1] = reinterpret_cast<const uint8_t*>(silence.data());
        audio.frames = chunk;
        audio.speakers = SPEAKERS_STEREO;
        audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
        audio.samples_per_sec = rate;
        audio.timestamp = static_cast<uint64_t>(startNs + done * 1.0e9 / rate);
        obs_source_output_audio(source, &audio);
        done += chunk;
    }
}

void readerLoop(Source* s)
{
    SetThreadDescription(GetCurrentThread(), L"unleashing-reader");
    // 普通の優先度だと、他のアプリが動いている間は 30 ms ほど待たされて（Windows の割り当て時間）、OBS のバッファの余裕を超える。
    // OBS 標準の音声取得と同じ音声用の扱いにする。1 回の仕事は短いので他を止めることはない
    DWORD mmcssIndex = 0;
    const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &mmcssIndex);
    if (!mmcss)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    const int64_t freq = qpcFrequency();

    HANDLE mapping = nullptr;
    HANDLE wake = nullptr;
    SharedAudio* shared = nullptr;

    std::vector<float> left(kMaxChunkFrames), right(kMaxChunkFrames);
    const std::vector<float> silence(kMaxChunkFrames, 0.0f);
    uint64_t readFrame = 0;
    uint64_t seenGeneration = 0;
    uint64_t seenBeat = 0;
    int64_t lastBeatChange = qpcNow();
    int64_t beatTimeoutMs = kBeatTimeoutMs;
    double appliedXNs = -1.0;
    bool writerAlive = false;
    uint32_t loggedCap = UINT32_MAX;
    double expectedNs = 0.0;   // OBS が次の音の時刻として待っている値
    bool jumping = false;      // 音が飛んだ。時刻どおりに置かれる位置まで待つ

    while (s->running.load(std::memory_order_acquire)) {
        if (!shared) {
            mapping = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kMappingName);
            if (mapping)
                shared = static_cast<SharedAudio*>(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(SharedAudio)));
            // 全部が確保済みでない領域（ほかのプログラムが予約だけで先に作った物）は、読むと OBS ごと落ちるので使わない（最終チェック 1 回目の D1）
            if (shared && !unleashing_shared::viewIsCommitted(shared, sizeof(SharedAudio))) {
                UnmapViewOfFile(shared);
                CloseHandle(mapping);
                shared = nullptr;
                mapping = nullptr;
            }
            if (shared && (shared->header.magic != kSharedMagic || shared->header.version != kSharedVersion)) {
                UnmapViewOfFile(shared);
                CloseHandle(mapping);
                shared = nullptr;
                mapping = nullptr;
            }
            if (!shared) {
                if (mapping) {
                    CloseHandle(mapping);
                    mapping = nullptr;
                }
                Sleep(200);
                continue;
            }
            seenGeneration = 0;
            blog(LOG_INFO, "[unleashing-obs] found the mixer");
        }

        // 本体がイベントを作る前に開いた場合に備えて、開けるまで試す
        if (!wake)
            wake = OpenEventW(SYNCHRONIZE, FALSE, kEventName);
        // 無効のソースは合図を待たない。合図は 1 回で 1 つのソースしか起こさないので、別のシーンに 2 つ目のソースがあると、
        // 無効の方が合図を取って、使っている方の読み込みが 1 ブロック遅れることがあった（v1.00 の検査 3 回目）
        if (!s->active.load(std::memory_order_acquire))
            Sleep(kWakeTimeoutMs);
        else if (wake)
            WaitForSingleObject(wake, kWakeTimeoutMs);
        else
            Sleep(5);

        SharedHeader& h = shared->header;
        // ソースが無効（どのシーンにも出ていない）なら配信にこの音は入らないので、ランプを点けない（0.31・C13）
        if (s->active.load(std::memory_order_acquire))
            h.readerBeat.fetch_add(1, std::memory_order_relaxed);

        const uint32_t cap = xCapMicros();
        h.readerXCapMicros.store(cap, std::memory_order_relaxed);
        if (cap != loggedCap) {
            loggedCap = cap;
            blog(LOG_INFO, "[unleashing-obs] video sync limit %u ms", cap / 1000u);
        }

        // 本体の動作の合図が止まったら何も渡さない。OBS 側では無音になる
        const uint64_t beat = h.writerBeat.load(std::memory_order_acquire);
        const int64_t now = qpcNow();
        if (beat != seenBeat) {
            // 合図の間隔の 3 倍まで待つ。341 ms のブロックでは 200 ms で毎回止まったと見て、音を 1 度も渡せなかった（0.31 の検査）
            beatTimeoutMs = std::clamp<int64_t>((now - lastBeatChange) * 1000 / freq * 3, kBeatTimeoutMs, kBeatTimeoutMaxMs);
            seenBeat = beat;
            lastBeatChange = now;
            if (!writerAlive) {
                writerAlive = true;
                s->resyncRequested.store(true, std::memory_order_release);
                blog(LOG_INFO, "[unleashing-obs] the mixer is running");
            }
        } else if ((now - lastBeatChange) * 1000 / freq > beatTimeoutMs) {
            if (writerAlive) {
                writerAlive = false;
                blog(LOG_INFO, "[unleashing-obs] the mixer stopped sending audio");
            }
            continue;
        }

        const uint64_t generation = h.generation.load(std::memory_order_acquire);
        const uint32_t rate = h.sampleRate.load(std::memory_order_acquire);
        const uint32_t ring = h.ringFrames.load(std::memory_order_acquire);
        // 範囲外の値を信じて共有メモリの外を読まない（仕様書 8.1）
        if (generation == 0 || rate == 0 || ring == 0 || rate > kMaxSampleRate || ring > kRingFrames)
            continue;

        const uint64_t write = h.writeFrame.load(std::memory_order_acquire);

        const bool isActive = s->active.load(std::memory_order_acquire);
        const bool requested = s->resyncRequested.exchange(false, std::memory_order_acq_rel);
        const bool newGeneration = generation != seenGeneration;
        const bool overrun = write < readFrame || write - readFrame > ring - rate / 10;
        if (!isActive) {
            // 無効の間は読み捨てて、次に有効になったら最新の位置から始める
            seenGeneration = generation;
            readFrame = write;
            s->resyncRequested.store(true, std::memory_order_release);
            continue;
        }
        if (requested || newGeneration || overrun) {
            // 最新の位置へ移る。巻き戻すと一度渡した音をもう一度流してしまう
            // 本体が止まっていた分や出し直しの分は、読む側が遅れたのではないので数えない
            if (overrun && !requested && !newGeneration)
                h.readerOverruns.fetch_add(1, std::memory_order_relaxed);
            if (newGeneration)
                blog(LOG_INFO, "[unleashing-obs] audio generation %llu, %u Hz", static_cast<unsigned long long>(generation), rate);
            seenGeneration = generation;
            readFrame = write;
            jumping = true;
            appliedXNs = -1.0;   // 今の X で置き直すので、次に読んだ X を基準にする（0.31 の検査）
            continue;
        }

        uint64_t anchorFrame = 0;
        int64_t anchorQpc = 0;
        if (!readAnchor(h, anchorFrame, anchorQpc))
            continue;

        const double xNs = 1000.0 * std::min(h.xMicros.load(std::memory_order_relaxed), cap);
        // 映像との差が変わった（VST を足した・PC の音の取り方を替えたなど）。70 ms 未満の変化は OBS が時刻を無視するので、
        // そのままだと声が映像とずれたままになる（0.31 の検査）。一度間を空けて新しい時刻に置き直す
        if (appliedXNs < 0.0 || std::abs(xNs - appliedXNs) > kXResyncNs) {
            if (appliedXNs >= 0.0)
                jumping = true;
            appliedXNs = xNs;
        }

        // 映像と揃える時刻の差を毎回求める。os_gettime_ns と QPC の基準の違いを吸収する
        const uint64_t nowNs = os_gettime_ns();
        const int64_t nowQpc = qpcNow();

        const uint64_t available = write;

        while (readFrame < available && s->running.load(std::memory_order_relaxed)) {
            const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(available - readFrame, kMaxChunkFrames));
            for (uint32_t i = 0; i < frames; ++i) {
                const uint32_t pos = static_cast<uint32_t>((readFrame + i) % ring);
                left[i] = shared->samples[0][pos];
                right[i] = shared->samples[1][pos];
            }

            // 読んでいる間に上書きされていないか確かめる
            const uint64_t after = h.writeFrame.load(std::memory_order_acquire);
            if (after - readFrame > ring - rate / 20) {
                h.readerOverruns.fetch_add(1, std::memory_order_relaxed);
                s->resyncRequested.store(true, std::memory_order_release);
                break;
            }

            const double frameQpc = static_cast<double>(anchorQpc) +
                (static_cast<double>(readFrame) - static_cast<double>(anchorFrame)) * static_cast<double>(freq) / rate;
            const double deltaNs = (frameQpc - static_cast<double>(nowQpc)) * 1.0e9 / static_cast<double>(freq);
            const double stampNs = static_cast<double>(nowNs) + deltaNs - xNs;
            const double durationNs = frames * 1.0e9 / rate;

            obs_source_audio audio = {};
            audio.data[0] = reinterpret_cast<const uint8_t*>(left.data());
            audio.data[1] = reinterpret_cast<const uint8_t*>(right.data());
            audio.frames = frames;
            audio.speakers = SPEAKERS_STEREO;
            audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
            audio.samples_per_sec = rate;
            audio.timestamp = static_cast<uint64_t>(stampNs);

            // 固定のバッファでは古い時刻の音が消えるので付けない（cap が 0）
            const bool preroll = jumping && cap > 0 && xNs > g_prerolledXNs.load(std::memory_order_relaxed) + 1.0e6;
            const uint32_t prerollFrames = preroll ? static_cast<uint32_t>(std::min(kPrerollNs, 1000.0 * cap - xNs) * rate / 1.0e9) : 0u;
            const double firstNs = stampNs - prerollFrames * 1.0e9 / rate;

            if (jumping && expectedNs > 0.0) {
                const double gapNs = firstNs - expectedNs;
                if (gapNs > kMaxJumpNs) {
                    // 離れすぎ。短い無音を 1 度渡して OBS の基準を今の時刻に戻す。OBS はこれを届いた時刻に置く
                    std::fill_n(left.begin(), frames, 0.0f);
                    std::fill_n(right.begin(), frames, 0.0f);
                    obs_source_output_audio(s->obs, &audio);
                    expectedNs = static_cast<double>(os_gettime_ns()) + durationNs;
                    readFrame += frames;
                    continue;
                }
                if (gapNs < kMinJumpNs) {
                    // 近すぎると OBS が時刻を無視して、ずれたまま続きにしてしまう。少しだけ捨てて間を空ける
                    readFrame += frames;
                    continue;
                }
            }
            jumping = false;

            if (prerollFrames > 0) {
                outputSilence(s->obs, silence, prerollFrames, rate, firstNs);
                expectedNs = stampNs;
                g_prerolledXNs.store(xNs, std::memory_order_relaxed);
            }

            obs_source_output_audio(s->obs, &audio);
            expectedNs = (expectedNs > 0.0 && std::abs(stampNs - expectedNs) < kObsSmoothingNs ? expectedNs : stampNs) + durationNs;
            readFrame += frames;
        }
    }

    if (wake)
        CloseHandle(wake);
    if (shared)
        UnmapViewOfFile(shared);
    if (mapping)
        CloseHandle(mapping);
    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
}

const char* getName(void*)
{
    return obs_module_text("Source.Name");
}

void* create(obs_data_t*, obs_source_t* source)
{
    auto* s = new Source();
    s->obs = source;
    s->running.store(true);
    s->thread = std::thread(readerLoop, s);
    return s;
}

void destroy(void* data)
{
    auto* s = static_cast<Source*>(data);
    s->running.store(false);
    if (s->thread.joinable())
        s->thread.join();
    delete s;
}

void activate(void* data)
{
    auto* s = static_cast<Source*>(data);
    s->resyncRequested.store(true, std::memory_order_release);
    s->active.store(true, std::memory_order_release);
}

void deactivate(void* data)
{
    static_cast<Source*>(data)->active.store(false, std::memory_order_release);
}

} // namespace

bool obs_module_load(void)
{
    obs_source_info info = {};
    info.id = "unleashing_mixer_source";
    info.type = OBS_SOURCE_TYPE_INPUT;
    // シーンを複製しても音が二重にならないように、複製では同じソースを指す
    info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
    info.icon_type = OBS_ICON_TYPE_AUDIO_INPUT;
    info.get_name = getName;
    info.create = create;
    info.destroy = destroy;
    info.activate = activate;
    info.deactivate = deactivate;
    obs_register_source(&info);
    blog(LOG_INFO, "[unleashing-obs] version %s loaded", kPluginVersion);
    return true;
}
