// アプリ毎の選択の揺れを測る（仕様書 2.83）。
// 選んだアプリの音（app）と、既定の再生デバイスの全部の音（ref）を、音のスレッドが同じ時刻の並びで書く。
// 画面のスレッドが 2 秒ごとに「app が ref よりどれだけ遅れているか」を相互相関（GCC-PHAT）で求める。
// アプリの音は全部の音の一部なので、ほかのアプリが鳴っていても山は出る。
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

#include "Fft.h"

namespace unleashing {

class AppsLagMeter {
public:
    static constexpr double kTargetRate = 4000.0;      // 測るときの速さ。0.25 ms の刻みで見られれば足りる
    static constexpr double kRingSeconds = 3.0;
    static constexpr double kWindowSeconds = 1.5;      // 1 回に比べる長さ
    static constexpr double kSearchSeconds = 0.150;    // 見込みから前後に探す幅
    static constexpr double kMinScore = 8.0;           // 山が周りの平均の何倍あれば使うか（6.6 と同じ見方）
    // これより小さい音では測らない（−100 dBFS）。4 kHz に落とすと高い音の分が消えるので、−60 dBFS の雑音でも −85 dBFS ほどになる。
    // 小さくても同じ音が両方に入っていれば山は出る。山の鋭さ（kMinScore）で見分ける（2.83 の実測）
    static constexpr double kMinRms = 1e-5;

    struct Result {
        bool ok = false;
        double lagSeconds = 0.0;   // app が ref より遅れている時間
        double score = 0.0;
    };

    // 音が止まっている間に呼ぶ
    void prepare(double sampleRate)
    {
        factor_ = std::max(1, static_cast<int>(std::lround(sampleRate / kTargetRate)));
        rate_ = sampleRate / factor_;
        size_ = static_cast<size_t>(kRingSeconds * rate_) + 1;
        app_.assign(size_, 0.0f);
        ref_.assign(size_, 0.0f);
        written_.store(0);
        accApp_ = accRef_ = 0.0;
        count_ = 0;
        clearWanted_.store(false);
        // 測るときの入れ物と窓の表。前は測るたびに約 0.6 MB を確保して、窓の cos も毎回求めていた（最終チェック 1 回目の F9）
        len_ = static_cast<size_t>(kWindowSeconds * rate_);
        n_ = 1;
        while (n_ < 2 * len_)
            n_ <<= 1;
        a_.assign(len_, 0.0);
        r_.assign(len_, 0.0);
        window_.resize(len_);
        // 窓を端で丸めて、切り口の音を拾わないようにする
        for (size_t i = 0; i < len_; ++i)
            window_[i] = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (static_cast<double>(i) + 0.5) / static_cast<double>(len_));
        fa_.assign(n_, {});
        fr_.assign(n_, {});
    }

    // どのスレッドからでも。次に音のスレッドが書くときに捨てる（つなぎ直したときなど）
    void clear() { clearWanted_.store(true); }

    double rate() const { return rate_; }

    // 音のスレッド。メモリは確保しない
    void push(const float* appL, const float* appR, const float* refL, const float* refR, int n)
    {
        if (size_ == 0)
            return;
        if (clearWanted_.exchange(false)) {
            written_.store(0, std::memory_order_release);
            accApp_ = accRef_ = 0.0;
            count_ = 0;
        }
        uint64_t w = written_.load(std::memory_order_relaxed);
        for (int i = 0; i < n; ++i) {
            accApp_ += static_cast<double>(appL[i]) + appR[i];
            accRef_ += static_cast<double>(refL[i]) + refR[i];
            if (++count_ < factor_)
                continue;
            const double scale = 0.5 / factor_;
            const float a = static_cast<float>(accApp_ * scale);
            const float r = static_cast<float>(accRef_ * scale);
            app_[static_cast<size_t>(w % size_)] = std::isfinite(a) ? a : 0.0f;
            ref_[static_cast<size_t>(w % size_)] = std::isfinite(r) ? r : 0.0f;
            ++w;
            accApp_ = accRef_ = 0.0;
            count_ = 0;
        }
        written_.store(w, std::memory_order_release);
    }

    // 測るスレッド（1 つだけ）。expectedLagSeconds は見込み（Bp の差）。その前後 kSearchSeconds だけ探す。
    // 入れ物は prepare で作ったものを使い回すので、メモリは確保しない
    Result measure(double expectedLagSeconds)
    {
        Result result;
        const uint64_t w = written_.load(std::memory_order_acquire);
        const size_t len = len_;
        if (size_ == 0 || w < len || len + static_cast<size_t>(0.5 * rate_) > size_)
            return result;
        auto& a = a_;
        auto& r = r_;
        double ea = 0.0, er = 0.0;
        for (size_t i = 0; i < len; ++i) {
            const uint64_t at = w - len + i;
            a[i] = app_[static_cast<size_t>(at % size_)];
            r[i] = ref_[static_cast<size_t>(at % size_)];
            ea += a[i] * a[i];
            er += r[i] * r[i];
        }
        if (std::sqrt(ea / len) < kMinRms || std::sqrt(er / len) < kMinRms)
            return result;
        // 見込みのずれが大きいときは測らない（窓より長いずれは比べられない）
        const int expected = static_cast<int>(std::lround(expectedLagSeconds * rate_));
        const int search = static_cast<int>(std::lround(kSearchSeconds * rate_));
        if (std::abs(expected) + search >= static_cast<int>(len) / 2)
            return result;
        // 窓を端で丸めて、切り口の音を拾わないようにする（表は prepare で作る）
        for (size_t i = 0; i < len; ++i) {
            const double win = window_[i];
            a[i] *= win;
            r[i] *= win;
        }
        const size_t n = n_;
        auto& fa = fa_;
        auto& fr = fr_;
        for (size_t i = 0; i < len; ++i) {
            fa[i] = a[i];
            fr[i] = r[i];
        }
        // 前の測りの残りを消す（FFT はその場で書き替える）
        std::fill(fa.begin() + static_cast<std::ptrdiff_t>(len), fa.end(), std::complex<double>(0.0, 0.0));
        std::fill(fr.begin() + static_cast<std::ptrdiff_t>(len), fr.end(), std::complex<double>(0.0, 0.0));
        fftInPlace(fa, false);
        fftInPlace(fr, false);
        // PHAT：大きさで割って、どの高さの音も同じ重さにする。曲の音でも山が鋭くなる
        for (size_t i = 0; i < n; ++i) {
            const auto c = fa[i] * std::conj(fr[i]);
            const double m = std::abs(c);
            fa[i] = m > 1e-12 ? c / m : std::complex<double>(0.0, 0.0);
        }
        fftInPlace(fa, true);
        // fa[k]（k ≥ 0）は app が k だけ遅れている形、fa[n − k] は早い形
        const auto value = [&](int lag) {
            const size_t index = lag >= 0 ? static_cast<size_t>(lag) : n - static_cast<size_t>(-lag);
            return fa[index].real();
        };
        const int from = expected - search;
        const int to = expected + search;
        int best = from;
        double bestValue = -1e300;
        for (int lag = from; lag <= to; ++lag)
            if (value(lag) > bestValue) {
                bestValue = value(lag);
                best = lag;
            }
        // 山の周り 2 ms を除いた平均の何倍あるか
        const int guard = std::max(1, static_cast<int>(std::lround(0.002 * rate_)));
        double sum = 0.0;
        int count = 0;
        for (int lag = from; lag <= to; ++lag) {
            if (std::abs(lag - best) <= guard)
                continue;
            sum += std::abs(value(lag));
            ++count;
        }
        const double background = count > 0 ? sum / count : 0.0;
        result.score = background > 0.0 ? bestValue / background : 0.0;
        if (bestValue <= 0.0 || result.score < kMinScore || best == from || best == to)
            return result;
        // 山の両隣で放物線を当てて、刻みより細かく求める
        const double y0 = value(best - 1), y1 = value(best), y2 = value(best + 1);
        const double denom = y0 - 2.0 * y1 + y2;
        const double offset = std::abs(denom) > 1e-12 ? std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5) : 0.0;
        result.lagSeconds = (best + offset) / rate_;
        result.ok = true;
        return result;
    }

private:
    int factor_ = 1;
    double rate_ = kTargetRate;
    size_t size_ = 0;
    std::vector<float> app_, ref_;
    std::atomic<uint64_t> written_{0};
    std::atomic<bool> clearWanted_{false};
    double accApp_ = 0.0, accRef_ = 0.0;
    int count_ = 0;
    // 測るスレッドだけが触る（prepare は音が止まっている間）
    size_t len_ = 0, n_ = 0;
    std::vector<double> a_, r_, window_;
    std::vector<std::complex<double>> fa_, fr_;
};

}   // namespace unleashing
