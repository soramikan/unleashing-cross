// 本体と OBS プラグインの間の共有メモリ（仕様書 8.1）。
// 書くのは本体 1 つだけで、読むのはプラグインのソースごと。読む側は書く側を待たせない。
#pragma once

#include <atomic>
#include <cstdint>

namespace unleashing {

constexpr uint32_t kSharedMagic = 0x554E4C53; // "UNLS"
constexpr uint32_t kSharedVersion = 1;
constexpr uint32_t kMaxSampleRate = 192000;
constexpr uint32_t kRingSeconds = 2;
constexpr uint32_t kRingFrames = kMaxSampleRate * kRingSeconds;

// 同じログインユーザーの中で完結させる
constexpr const wchar_t* kMappingName = L"Local\\UnleashingMixerAudio_v1";
constexpr const wchar_t* kEventName = L"Local\\UnleashingMixerAudioEvent_v1";

struct SharedHeader {
    uint32_t magic;
    uint32_t version;

    std::atomic<uint64_t> generation;   // 本体の起動やレートの変更で進める。0 は未準備
    std::atomic<uint32_t> sampleRate;
    std::atomic<uint32_t> ringFrames;   // このレートで使う長さ（2 秒ぶん）

    std::atomic<uint64_t> writeFrame;   // 通し番号。巻き戻らない

    // Windows は QPC の tick、macOS は CLOCK_UPTIME_RAW のナノ秒
    std::atomic<uint32_t> anchorSeq;    // 奇数の間は書き換え中
    std::atomic<uint64_t> anchorFrame;
    std::atomic<int64_t> anchorQpc;

    // 映像と揃えるために時刻から引く量（仕様書 6.4 の X）。本体が決める
    std::atomic<uint32_t> xMicros;

    std::atomic<uint64_t> writerBeat;   // 音のスレッドが進むたびに増やす
    std::atomic<uint64_t> readerBeat;   // プラグインが動いている間だけ増やす

    // OBS の音声バッファの設定から決まる X の上限。プラグインが書き、本体が画面に出す
    std::atomic<uint32_t> readerXCapMicros;

    // プラグインが読むのに間に合わず、音を飛ばした回数（仕様書 10.5）。ソースが複数なら合計。本体が音切れに足す
    std::atomic<uint32_t> readerOverruns;
};

// 上の readerXCapMicros の後ろの空きに足したので、並びは最初の形のまま。古いプラグインとも音はやり取りできる
static_assert(sizeof(SharedHeader) == 88);

struct SharedAudio {
    SharedHeader header;
    float samples[2][kRingFrames];
};

} // namespace unleashing
