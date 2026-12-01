// 音量の自動調整（仕様書 2.113）。配信の音の VST の後・「音量」のフェーダーの前で掛ける。
// 掛ける前の音を BS.1770 の形で測って、目標ラウドネスとの差だけ音量を上げ下げする。音色は変えない。
// 目標より小さければ上げ、大きければ下げる（仕様書 2.118。2026-11-18 ゆるいこ「目標ラウドネスを保つ感じに音量を上下させる」）。
// 先読みしないので遅延は 0。OFF で 0 dB に戻った後は何も掛けない（音は 1 ビットも変わらない）。
// 音のスレッドで動かす。メモリを確保しない
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "LoudnessMeter.h"

namespace unleashing {

class AutoGain {
public:
    static constexpr double kRangeDb = 12.0;          // 上げる幅の上限
    static constexpr double kMinDb = -12.0;           // 下げる幅の上限（仕様書 2.118）
    static constexpr double kGateLufs = -50.0;        // これより小さい 0.4 秒は無音として数えない（音量テストの声と同じ）
    // 目標よりこれ以上小さい 0.4 秒も数えない（仕様書 2.144）。上げられるのは +12 dB までなので、上げきっても目標に 8 LU 届かない音は
    // 合わせる相手ではない。休憩を押さずに黙っている間の部屋のノイズ（ファン・空調）を +12 dB まで持ち上げていた
    static constexpr double kBelowTargetLu = 20.0;
    static constexpr int kWindowBlocks = 200;         // 100 ms ごとの 0.4 秒の値を、音が出ている所だけ 20 秒ぶん
    static constexpr int kWarmBlocks = 50;            // 5 秒ぶんたまるまでは最初の量のまま
    static constexpr double kUpDbPerSecond = 0.25;
    static constexpr double kDownDbPerSecond = 0.5;   // 下げる速さ（大きすぎる方を早めに直す）
    static constexpr double kMoveSeconds = 1.0;       // ON・測り終え・セーブデータ・目標の変更・内蔵リミッターの OFF
    static constexpr double kOffSeconds = 0.5;        // OFF で 0 dB へ戻す
    static constexpr double kGuardDb = 3.0;           // 内蔵リミッターの下げ幅の平均がこれより大きい間は上げない
    static constexpr double kGuardSeconds = 3.0;      // その平均の時間
    static constexpr double kMeasureSeconds = 10.0;   // 最初の音量の測定
    static constexpr double kTargetMin = -30.0;
    static constexpr double kTargetMax = -10.0;
    static constexpr double kTargetDefault = -18.0;

    struct Control {
        bool on = false;
        double target = kTargetDefault;
        double measured = LoudnessMeter::kNoValue;   // 最初の音量の測定の結果（LUFS）
        int restart = 0;                             // 増えたら最初の量へ移り直す（セーブデータを読んだ・測り終えた）
        bool hold = false;                           // 休憩・配信の音のミュート・機材の遅延の測定
        bool limiterOn = true;
        float limiterGain = 1.0f;                    // 内蔵リミッターの今の倍率（前のブロックの終わり）
        bool measuring = false;
        int measureRun = 0;                          // 増えたら測り直す
    };

    static double clampTarget(double t) { return std::isfinite(t) ? std::clamp(t, kTargetMin, kTargetMax) : kTargetDefault; }
    // 20 秒の窓に入れる 0.4 秒の値の下限（これを超えたら数える）。−50 LUFS と目標 − 20 LU の大きいほう（仕様書 2.144）
    static double countFrom(double target) { return std::max(kGateLufs, clampTarget(target) - kBelowTargetLu); }
    static bool hasMeasured(double measured) { return std::isfinite(measured) && measured > kGateLufs; }

    // 動かせる幅。内蔵リミッターが OFF の間は音量を変えない（0 dB のまま）
    static double clampDb(double db, bool limiterOn) { return limiterOn ? std::clamp(db, kMinDb, kRangeDb) : 0.0; }

    // 掛け始めの量（dB）。測っていなければ 0。目標より大きければ下げた量から（−12〜+12）。内蔵リミッターが OFF なら 0
    static double startDb(double target, double measured, bool limiterOn)
    {
        const double db = hasMeasured(measured) ? clampTarget(target) - measured : 0.0;
        return clampDb(db, limiterOn);
    }

    // 開き直しでは足している量を残す。途中の移りは終わらせる
    void prepare(double sampleRate)
    {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        meter_.prepare(sampleRate_);
        hopSeconds_ = static_cast<double>(meter_.hopSamples()) / sampleRate_;
        lastHops_ = meter_.hopCount();
        meterIdle_ = false;
        gain_ = goalLin_;
        remain_ = 0;
        step_ = 0.0;
        moving_ = false;
        guardDb_ = 0.0;
        guard_ = false;
    }

    void process(float* const* io, int n, const Control& c)
    {
        if (n <= 0)
            return;
        const double target = clampTarget(c.target);
        if (c.on != on_) {
            on_ = c.on;
            if (on_) {
                clearWindow();
                moveTo(startDb(target, c.measured, c.limiterOn), kMoveSeconds);
            } else {
                moveTo(0.0, kOffSeconds);
            }
        } else if (on_) {
            if (c.restart != restartSeen_) {
                clearWindow();
                moveTo(startDb(target, c.measured, c.limiterOn), kMoveSeconds);
            } else if (target != target_) {
                moveTo(clampDb(goalDb_ + (target - target_), c.limiterOn), kMoveSeconds);
            }
            if (!c.limiterOn && goalDb_ != 0.0)
                moveTo(0.0, kMoveSeconds);
        }
        target_ = target;
        restartSeen_ = c.restart;

        // 内蔵リミッターの下げ幅の 3 秒の平均
        {
            const double gr = c.limiterGain > 0.0f ? std::clamp(-20.0 * std::log10(static_cast<double>(c.limiterGain)), 0.0, 60.0) : 60.0;
            const double a = 1.0 - std::exp(-static_cast<double>(n) / (sampleRate_ * kGuardSeconds));
            guardDb_ += a * (gr - guardDb_);
            guard_ = c.limiterOn && guardDb_ > kGuardDb;
        }

        const bool needMeter = on_ || c.measuring;
        if (!needMeter && remain_ == 0 && gain_ == 1.0) {
            meterIdle_ = true;
            measuring_ = false;
            return;
        }
        if (needMeter && meterIdle_) {
            // 止めていた間の古いフィルタの値を残さない
            meter_.prepare(sampleRate_);
            lastHops_ = meter_.hopCount();
            meterIdle_ = false;
        }
        if (c.measuring && (!measuring_ || c.measureRun != measureSeen_)) {
            meter_.reset();
            lastHops_ = meter_.hopCount();
            measureSeen_ = c.measureRun;
        }
        measuring_ = c.measuring;

        int pos = 0;
        while (pos < n) {
            int seg = n - pos;
            if (needMeter) {
                seg = static_cast<int>(std::min<int64_t>(seg, meter_.samplesToHop()));
                meter_.process(io[0] + pos, io[1] + pos, seg);   // 掛ける前の音を測る
            }
            apply(io, pos, seg);
            pos += seg;
            if (needMeter && meter_.hopCount() != lastHops_) {
                lastHops_ = meter_.hopCount();
                onHop(c, target);
            }
        }
    }

    double gainDb() const { return gain_ > 0.0 ? 20.0 * std::log10(gain_) : 0.0; }   // 今掛けている量
    double goalDb() const { return goalDb_; }
    bool guarding() const { return guard_; }   // 内蔵リミッターが強く掛かり続けているので上げていない（下げるのはできる）
    bool active() const { return on_ || remain_ > 0 || gain_ != 1.0; }
    // 最初の音量の測定（掛ける前の音）。値がなければ LoudnessMeter::kNoValue
    double measureIntegrated() const { return meter_.integratedLufs(); }
    double measureShortTerm() const { return meter_.shortTermLufs(); }
    double measureSeconds() const { return meter_.elapsedSeconds(); }
    int measureRun() const { return measureSeen_; }
    int windowCountForTest() const { return count_; }

private:
    void clearWindow()
    {
        count_ = 0;
        write_ = 0;
    }

    // 目標の量へ samples かけて移る。倍率で直線に動かす
    void setGoal(double db, int64_t samples)
    {
        goalDb_ = db;
        goalLin_ = db == 0.0 ? 1.0 : std::pow(10.0, db / 20.0);
        remain_ = std::max<int64_t>(1, samples);
        step_ = (goalLin_ - gain_) / static_cast<double>(remain_);
    }

    void moveTo(double db, double seconds)
    {
        setGoal(db, static_cast<int64_t>(std::llround(seconds * sampleRate_)));
        moving_ = true;
    }

    void apply(float* const* io, int pos, int seg)
    {
        float* l = io[0] + pos;
        float* r = io[1] + pos;
        if (remain_ == 0) {
            if (gain_ == 1.0)
                return;
            const auto g = static_cast<float>(gain_);
            for (int i = 0; i < seg; ++i) {
                l[i] *= g;
                r[i] *= g;
            }
            return;
        }
        for (int i = 0; i < seg; ++i) {
            if (remain_ > 0) {
                gain_ += step_;
                if (--remain_ == 0) {
                    gain_ = goalLin_;
                    moving_ = false;
                }
            }
            const auto g = static_cast<float>(gain_);
            l[i] *= g;
            r[i] *= g;
        }
    }

    // 100 ms ごと。音が出ている 0.4 秒だけを 20 秒ぶん集めて、目標との差へゆっくり寄せる（上げるのは 0.25 dB/秒・下げるのは 0.5 dB/秒）
    void onHop(const Control& c, double target)
    {
        if (!on_ || c.measuring || c.hold)
            return;
        const double m = meter_.momentaryLufs();
        if (!(m > countFrom(target)))
            return;
        window_[static_cast<size_t>(write_)] = std::pow(10.0, (m + 0.691) / 10.0);
        write_ = (write_ + 1) % kWindowBlocks;
        if (count_ < kWindowBlocks)
            ++count_;
        if (moving_ || count_ < kWarmBlocks)
            return;
        double want = clampDb(target - windowLufs(), c.limiterOn);
        if (guard_ && want > goalDb_)
            want = goalDb_;
        const double up = kUpDbPerSecond * hopSeconds_;
        const double down = kDownDbPerSecond * hopSeconds_;
        const double next = goalDb_ + std::clamp(want - goalDb_, -down, up);
        if (next != goalDb_)
            setGoal(next, meter_.hopSamples());
    }

    // BS.1770 の相対ゲート（−10 LU）で平均する
    double windowLufs() const
    {
        double sum = 0.0;
        for (int i = 0; i < count_; ++i)
            sum += window_[static_cast<size_t>(i)];
        const double threshold = sum / static_cast<double>(count_) * 0.1;
        double gated = 0.0;
        int used = 0;
        for (int i = 0; i < count_; ++i)
            if (window_[static_cast<size_t>(i)] >= threshold) {
                gated += window_[static_cast<size_t>(i)];
                ++used;
            }
        return -0.691 + 10.0 * std::log10(std::max(1e-30, gated / static_cast<double>(std::max(1, used))));
    }

    LoudnessMeter meter_;
    double sampleRate_ = 48000.0;
    double hopSeconds_ = 0.1;
    uint64_t lastHops_ = 0;
    bool meterIdle_ = true;
    bool on_ = false;
    bool measuring_ = false;
    int measureSeen_ = -1;
    int restartSeen_ = 0;
    double target_ = kTargetDefault;
    double gain_ = 1.0;
    double goalDb_ = 0.0;
    double goalLin_ = 1.0;
    double step_ = 0.0;
    int64_t remain_ = 0;
    bool moving_ = false;
    double guardDb_ = 0.0;
    bool guard_ = false;
    std::array<double, kWindowBlocks> window_{};
    int write_ = 0;
    int count_ = 0;
};

} // namespace unleashing
