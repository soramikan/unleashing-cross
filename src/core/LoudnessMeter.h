// 配信に流す音の LUFS（仕様書 2.42）。ITU-R BS.1770-4 の K 特性とゲート。Awakening の LoudnessMeter と同じ計算。
// 音のスレッドで動かす。メモリを確保しない。全体の値は 0.1 LU 刻みのヒストグラムで持つので、長く測っても大きくならない。
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace unleashing {

class LoudnessMeter {
public:
    static constexpr double kNoValue = -999.0;

    // レートに合わせて K 特性を作り直す。全体の値は残す（機材を開き直しても測り続ける）。短期と瞬間は測り直す
    void prepare(double sampleRate) noexcept
    {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
        hop_ = static_cast<int64_t>(std::llround(sampleRate_ * 0.1));
        if (hop_ < 1)
            hop_ = 1;

        // どのレートでも K 特性を作る。48 kHz では BS.1770 の表の値になる
        constexpr double kPi = 3.14159265358979323846;
        const double coefRate = sampleRate_ < 8000.0 ? 8000.0 : sampleRate_;
        {
            const double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
            const double k = std::tan(kPi * f0 / coefRate);
            const double vh = std::pow(10.0, g / 20.0);
            const double vb = std::pow(vh, 0.4996667741545416);
            const double a0 = 1.0 + k / q + k * k;
            pre_.b0 = (vh + vb * k / q + k * k) / a0;
            pre_.b1 = 2.0 * (k * k - vh) / a0;
            pre_.b2 = (vh - vb * k / q + k * k) / a0;
            pre_.a1 = 2.0 * (k * k - 1.0) / a0;
            pre_.a2 = (1.0 - k / q + k * k) / a0;
        }
        {
            const double f0 = 38.13547087602444, q = 0.5003270373238773;
            const double k = std::tan(kPi * f0 / coefRate);
            const double a0 = 1.0 + k / q + k * k;
            rlb_.b0 = 1.0;
            rlb_.b1 = -2.0;
            rlb_.b2 = 1.0;
            rlb_.a1 = 2.0 * (k * k - 1.0) / a0;
            rlb_.a2 = (1.0 - k / q + k * k) / a0;
        }
        for (auto& c : channel_)
            c = ChannelState{};
        subs_.fill(0.0);
        subWrite_ = 0;
        subCount_ = 0;
        hopEnergy_ = 0.0;
        hopPos_ = 0;
        shortTerm_ = kNoValue;
        momentary_ = kNoValue;
    }

    // 全体を測り直す。フィルタはそのまま動かすので、測り直しで揺れない
    void reset() noexcept
    {
        subs_.fill(0.0);
        subWrite_ = 0;
        subCount_ = 0;
        hopEnergy_ = 0.0;
        hopPos_ = 0;
        elapsed_ = 0.0;
        histCount_.fill(0);
        histEnergy_.fill(0.0);
        integrated_ = kNoValue;
        shortTerm_ = kNoValue;
        momentary_ = kNoValue;
    }

    void process(const float* left, const float* right, int numSamples) noexcept
    {
        for (int i = 0; i < numSamples; ++i) {
            double inL = static_cast<double>(left[i]);
            double inR = static_cast<double>(right[i]);
            // 壊れた値はフィルタに残り続けるので 0 にする。NaN と Inf もここで落ちる
            if (!(std::fabs(inL) <= kInputLimit) || !(std::fabs(inR) <= kInputLimit))
                inL = inR = 0.0;
            const double l = filter(channel_[0], inL);
            const double r = filter(channel_[1], inR);
            hopEnergy_ += l * l + r * r;
            if (++hopPos_ >= hop_)
                endHop();
        }
        // 測った時間は秒で持つ。サンプル数で持つと、レートを変えて開き直したときに半分や倍になった（2026-11-08 の検査 3-1）
        elapsed_ += static_cast<double>(numSamples) / sampleRate_;
    }

    double integratedLufs() const noexcept { return integrated_; }
    double shortTermLufs() const noexcept { return shortTerm_; }
    double momentaryLufs() const noexcept { return momentary_; }
    double elapsedSeconds() const noexcept { return elapsed_; }
    int64_t hopSamples() const noexcept { return hop_; }   // 100 ms の区切りのサンプル数（レート×0.1 を丸めた値）
    // 音量の自動調整（仕様書 2.113）が 100 ms ごとの瞬間の値を読むのに使う。値の計算は変えない
    int64_t samplesToHop() const noexcept { return hop_ - hopPos_; }   // 次の区切りまでのサンプル数（1 以上）
    uint64_t hopCount() const noexcept { return hops_; }               // 区切りを過ぎた回数

    // 試験用
    double preB1() const noexcept { return pre_.b1; }
    double preA1() const noexcept { return pre_.a1; }
    double rlbA1() const noexcept { return rlb_.a1; }

private:
    struct Biquad {
        double b0{1}, b1{0}, b2{0}, a1{0}, a2{0};
    };
    struct Stage {
        double z1{0}, z2{0};
    };
    struct ChannelState {
        Stage pre;
        Stage rlb;
    };

    static double run(const Biquad& f, Stage& s, double x) noexcept
    {
        const double y = f.b0 * x + s.z1;
        s.z1 = f.b1 * x - f.a1 * y + s.z2;
        s.z2 = f.b2 * x - f.a2 * y;
        return y;
    }

    double filter(ChannelState& c, double x) const noexcept { return run(rlb_, c.rlb, run(pre_, c.pre, x)); }

    static double toLufs(double meanEnergy) noexcept { return -0.691 + 10.0 * std::log10(meanEnergy > 1e-30 ? meanEnergy : 1e-30); }

    double windowMean(int count) const noexcept
    {
        double sum = 0.0;
        for (int i = 1; i <= count; ++i)
            sum += subs_[static_cast<size_t>((subWrite_ - i + kShortSubs) % kShortSubs)];
        return sum / (static_cast<double>(count) * static_cast<double>(hop_));
    }

    void endHop() noexcept
    {
        subs_[static_cast<size_t>(subWrite_)] = hopEnergy_;
        subWrite_ = (subWrite_ + 1) % kShortSubs;
        if (subCount_ < kShortSubs)
            ++subCount_;
        hopEnergy_ = 0.0;
        hopPos_ = 0;
        ++hops_;

        if (subCount_ >= kShortSubs) {
            const double st = toLufs(windowMean(kShortSubs));
            shortTerm_ = st > kAbsoluteGate ? st : kNoValue;
        }
        if (subCount_ >= kBlockSubs) {
            const double energy = windowMean(kBlockSubs);
            const double m = toLufs(energy);
            momentary_ = m > kAbsoluteGate ? m : kNoValue;
            addBlock(energy);
        }
    }

    void addBlock(double energy) noexcept
    {
        const double lufs = toLufs(energy);
        if (lufs <= kAbsoluteGate)
            return;
        int bin = static_cast<int>((lufs - kAbsoluteGate) / kBinWidth);
        if (bin >= kBins)
            bin = kBins - 1;
        ++histCount_[static_cast<size_t>(bin)];
        histEnergy_[static_cast<size_t>(bin)] += energy;

        double sum = 0.0;
        uint64_t count = 0;
        for (int i = 0; i < kBins; ++i) {
            sum += histEnergy_[static_cast<size_t>(i)];
            count += histCount_[static_cast<size_t>(i)];
        }
        const double threshold = toLufs(sum / static_cast<double>(count)) - 10.0;
        int first = static_cast<int>(std::ceil((threshold - kAbsoluteGate) / kBinWidth - 0.5));
        if (first < 0)
            first = 0;
        sum = 0.0;
        count = 0;
        for (int i = first; i < kBins; ++i) {
            sum += histEnergy_[static_cast<size_t>(i)];
            count += histCount_[static_cast<size_t>(i)];
        }
        integrated_ = count > 0 ? toLufs(sum / static_cast<double>(count)) : kNoValue;
    }

    static constexpr int kBlockSubs = 4;    // 400 ms
    static constexpr int kShortSubs = 30;   // 3 s
    static constexpr int kBins = 800;       // −70 〜 +10 LUFS
    static constexpr double kBinWidth = 0.1;
    static constexpr double kAbsoluteGate = -70.0;
    static constexpr double kInputLimit = 1000.0;   // +60 dBFS

    double sampleRate_{48000.0};
    int64_t hop_{4800};
    Biquad pre_, rlb_;
    std::array<ChannelState, 2> channel_{};
    std::array<double, kShortSubs> subs_{};
    int subWrite_{0};
    int subCount_{0};
    double hopEnergy_{0.0};
    int64_t hopPos_{0};
    uint64_t hops_{0};
    double elapsed_{0.0};
    std::array<uint64_t, kBins> histCount_{};
    std::array<double, kBins> histEnergy_{};
    double integrated_{kNoValue};
    double shortTerm_{kNoValue};
    double momentary_{kNoValue};
};

} // namespace unleashing
