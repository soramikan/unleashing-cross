#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "../shared/unleashing_shared.h"
#include "VariableResampler.h"

namespace unleashing {

class ObsSender {
public:
    // shared は呼ぶ側が用意する。wake は書くたびに呼ぶ（Windows のイベントを立てる）
    void prepare(SharedAudio* shared, double sampleRate, int blockSize, double ticksPerSecond, void (*wake)(void*), void* wakeArg)
    {
        shared_ = shared;
        rate_ = sampleRate;
        ticksPerSecond_ = ticksPerSecond;
        wake_ = wake;
        wakeArg_ = wakeArg;
        VariableResampler::Config c;
        c.channels = 2;
        c.taps = 64;
        c.phases = 512;
        c.cutoff = 0.93;
        c.kaiserBeta = 11.0;
        c.capacity = 1 << 16;
        resampler_.prepare(c);
        const size_t tmp = static_cast<size_t>(blockSize) * 2 + 64;
        out_[0].assign(tmp, 0.0f);
        out_[1].assign(tmp, 0.0f);
        started_ = false;
        written_ = 0;
        error_ = 0.0;
        integral_ = 0.0;
        correction_ = 0.0;
        // 共有メモリの長さは 192 kHz までを見込んでいる。超えるレートでも外へ書かない
        ring_ = juce_ring_limit(static_cast<uint32_t>(sampleRate) * kRingSeconds);
        if (shared_) {
            SharedHeader& h = shared_->header;
            if (h.magic != kSharedMagic || h.version != kSharedVersion) {
                h.magic = kSharedMagic;
                h.version = kSharedVersion;
            }
            beginAnchorUpdate(h);
            h.sampleRate.store(static_cast<uint32_t>(sampleRate), std::memory_order_relaxed);
            h.ringFrames.store(ring_, std::memory_order_relaxed);
            // 古い音を読ませないように、世代を進めてから書き始める
            h.generation.fetch_add(1, std::memory_order_acq_rel);
            baseFrame_ = h.writeFrame.load(std::memory_order_acquire);
        }
    }

    // このリサンプラー自身の遅れ（サンプル数）
    double groupDelay() const { return resampler_.groupDelay(); }

    double correctionPpm() const { return correction_ * 1e6; }

    // PC の時計との差（秒）。正なら本体の音の方が進んでいる
    double clockErrorSeconds() const { return error_; }

    void setXMicros(uint32_t micros)
    {
        if (shared_)
            shared_->header.xMicros.store(micros, std::memory_order_relaxed);
    }

    // left と right はマスターの音。nowSeconds はこのブロックの先頭の PC の時計の値
    void process(const float* left, const float* right, int n, double nowSeconds)
    {
        if (!shared_)
            return;
        SharedHeader& h = shared_->header;
        const float* in[2] = {left, right};
        resampler_.push(in, n);

        // 止まった分（秒）。短い止まりは速さの補正で 1 秒に 0.5 ms ずつ戻るので、79 ms は 158 秒かかって、その間は声が映像より早かった。
        // 人が気づく 45 ms を超えて続いたら数え直す。音は「間を空ける」形で 0.1 秒ほど欠ける。
        // すぐ追いつくだけの遅れ（WASAPI の受け渡し）では数え直さないように 0.2 秒続くのを見る（0.31 の検査）
        const double offBy = started_ ? std::abs((static_cast<double>(written_) + startupShortfall_) / rate_ - (nowSeconds - start_)) : 0.0;
        const bool offLong = offBy > std::max(kNoticeSeconds, static_cast<double>(n) / rate_ + 0.005);
        if (!offLong)
            offSince_ = -1.0;
        else if (offSince_ < 0.0)
            offSince_ = nowSeconds;

        if (!started_) {
            started_ = true;
            start_ = nowSeconds;
            // リサンプラーは先読みの分だけ最初の出力が少ない。その分を数えておかないと、
            // 補正が先読みの分を余分に埋めようとして、音の時刻が最初の数十秒で動いてしまう
            startupShortfall_ = resampler_.groupDelay() + 1.0;
            writeAnchor(h, baseFrame_, nowSeconds + resampler_.groupDelay() / rate_);
        } else if (offBy > kReanchorSeconds || (offLong && nowSeconds - offSince_ >= kNoticeWaitSeconds)) {
            offSince_ = -1.0;
            // 音の処理が止まっていた。古い時刻のまま渡すと OBS が音を捨て続けるので、今の時刻から数え直す。
            // 速さの補正では追いつけない。時計の差そのものは変わらないので integral_ は残す
            baseFrame_ += written_;
            written_ = 0;
            startupShortfall_ = 0.0;
            start_ = nowSeconds;
            error_ = 0.0;
            correction_ = integral_;
            writeAnchor(h, baseFrame_, nowSeconds, true);
        }

        float* out[2] = {out_[0].data(), out_[1].data()};
        const int made = resampler_.pull(out, static_cast<int>(out_[0].size()), 1.0 + correction_);
        uint32_t pos = static_cast<uint32_t>((baseFrame_ + written_) % ring_);
        for (int i = 0; i < made; ++i) {
            shared_->samples[0][pos] = out_[0][static_cast<size_t>(i)];
            shared_->samples[1][pos] = out_[1][static_cast<size_t>(i)];
            if (++pos == ring_)
                pos = 0;
        }
        written_ += static_cast<uint64_t>(made);
        h.writeFrame.store(baseFrame_ + written_, std::memory_order_release);
        h.writerBeat.fetch_add(1, std::memory_order_release);
        if (wake_)
            wake_(wakeArg_);

        // 書いた数と PC の時計を比べる。多く書きすぎていれば、入力を速く読んで出力を減らす
        // nowSeconds はこのブロックの先頭の時刻なので、書き終えた位置と比べるにはブロックの長さを足す。
        // 足さないと 1 ブロック分を余分に詰めてしまい、音の時刻がその分だけ早くなる
        const double blockSeconds = static_cast<double>(n) / rate_;
        const double elapsed = nowSeconds - start_ + blockSeconds;
        const double err = (static_cast<double>(written_) + startupShortfall_) / rate_ - elapsed;
        error_ += (err - error_) * std::min(1.0, blockSeconds / kSmoothSeconds);
        // 上限に当たっている間は積まない。止まりから追いつくときに溜まると、追いついた後に行き過ぎる
        if (std::abs(error_ * kProportionalGain + integral_) < kMaxCorrection)
            integral_ = std::clamp(integral_ + error_ * blockSeconds * kIntegralGain, -kMaxCorrection, kMaxCorrection);
        correction_ = std::clamp(error_ * kProportionalGain + integral_, -kMaxCorrection, kMaxCorrection);
    }

private:
    static uint32_t beginAnchorUpdate(SharedHeader& h)
    {
        const uint32_t odd = h.anchorSeq.load(std::memory_order_relaxed) | 1u;
        h.anchorSeq.exchange(odd, std::memory_order_acq_rel);
        return odd;
    }

    void writeAnchor(SharedHeader& h, uint64_t frame, double nowSeconds, bool newGeneration = false)
    {
        const uint32_t odd = beginAnchorUpdate(h);
        h.anchorFrame.store(frame, std::memory_order_relaxed);
        h.anchorQpc.store(static_cast<int64_t>(nowSeconds * ticksPerSecond_), std::memory_order_relaxed);
        if (newGeneration)
            h.generation.fetch_add(1, std::memory_order_acq_rel);
        h.anchorSeq.store(odd == UINT32_MAX ? 2 : odd + 1, std::memory_order_release);
    }

    // OBS は 70 ms 未満の時刻の変化を吸収して、変化を反映しない。数え直しはそれより大きいときだけにする。
    // 小さいずれは速さの補正でゆっくり戻す
    static constexpr double kReanchorSeconds = 0.080;
    static constexpr double kNoticeSeconds = 0.045;       // 音が映像より早いと人が気づく大きさ（ITU-R BT.1359）
    static constexpr double kNoticeWaitSeconds = 0.200;
    static constexpr double kSmoothSeconds = 2.0;
    static constexpr double kProportionalGain = 0.05;   // 1 ms のずれで 50 ppm
    static constexpr double kIntegralGain = 0.002;
    static constexpr double kMaxCorrection = 500e-6;
    static constexpr uint32_t kRingSeconds = 2;
    static constexpr uint32_t juce_ring_limit(uint32_t frames) { return frames < kRingFrames ? frames : kRingFrames; }

    SharedAudio* shared_ = nullptr;
    VariableResampler resampler_;
    std::vector<float> out_[2];
    double rate_ = 48000.0;
    double ticksPerSecond_ = 1e7;
    void (*wake_)(void*) = nullptr;
    void* wakeArg_ = nullptr;
    bool started_ = false;
    double start_ = 0.0;
    uint64_t baseFrame_ = 0;
    uint64_t written_ = 0;
    double startupShortfall_ = 0.0;
    uint32_t ring_ = 96000;
    double error_ = 0.0;
    double integral_ = 0.0;
    double correction_ = 0.0;
    double offSince_ = -1.0;
};

} // namespace unleashing
