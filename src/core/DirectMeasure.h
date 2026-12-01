// デスクトップ音声を直接流すときの「ずれを測る」（仕様書 6.7・2.22）。
// Windows の再生先からテスト音（6.6 と同じスイープ）を流して、本体に PC の音として届く位置と、
// ヘッドホンからマイクに入って届く位置を、それぞれ相関で求める。差が「PC の音を声に合わせるために遅らせる量」になる。
// 機材の報告する遅延や Babyface の 10 ms に頼らないので、どの機材でも揃う
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <vector>

#include "Fft.h"

namespace unleashing {

class DirectMeasure {
public:
    static constexpr double kSweepSeconds = 1.0;
    static constexpr double kLeadSeconds = 0.3;     // 再生を始めてからスイープまでの無音
    static constexpr double kRecordSeconds = 3.0;   // 再生の立ち上がりと両方の遅れが入る長さ
    static constexpr double kTimeoutSeconds = 6.0;
    static constexpr float kLevel = 0.0630957f;     // −24 dBFS
    static constexpr double kMinScore = 8.0;        // 6.6 と同じ。山が周りの平均の 8 倍以上なら届いたとみなす

    struct Peak {
        bool ok = false;
        int lag = 0;
        double score = 0.0;
    };

    struct Result {
        Peak pc;    // PC の音として届いた位置
        Peak mic;   // マイクに入って届いた位置
        bool ok() const { return pc.ok && mic.ok; }
        int offset() const { return mic.lag - pc.lag; }   // 正なら声の方が遅く届く
    };

    // 6.6 と同じ形のスイープ。200 Hz から 8 kHz の対数スイープを 1 秒、両端は 5 ms で絞る
    static std::vector<float> makeSweep(double rate)
    {
        const size_t length = static_cast<size_t>(rate * kSweepSeconds);
        std::vector<float> sweep(length);
        const double f0 = 200.0;
        const double f1 = std::min(8000.0, rate * 0.4);
        const double k = std::log(f1 / f0);
        const double t = kSweepSeconds;
        const double fade = rate * 0.005;
        for (size_t i = 0; i < length; ++i) {
            const double x = static_cast<double>(i) / rate;
            const double phase = 2.0 * 3.14159265358979323846 * f0 * t / k * (std::exp(k * x / t) - 1.0);
            const double edge = std::min(1.0, std::min(static_cast<double>(i), static_cast<double>(length - 1 - i)) / fade);
            sweep[i] = static_cast<float>(std::sin(phase) * edge) * kLevel;
        }
        return sweep;
    }

    // 画面のスレッドから。音のスレッドが読んでいない間に呼ぶ
    void prepare(double rate)
    {
        rate_ = rate;
        sweep_ = makeSweep(rate);
        const size_t length = static_cast<size_t>(rate * kRecordSeconds);
        mic_.assign(length, 0.0f);
        pc_.assign(length, 0.0f);
        position_ = 0;
        state_.store(State::Idle);
    }

    void start()
    {
        position_ = 0;
        std::fill(mic_.begin(), mic_.end(), 0.0f);
        std::fill(pc_.begin(), pc_.end(), 0.0f);
        state_.store(State::Running, std::memory_order_release);
    }

    void cancel() { state_.store(State::Idle, std::memory_order_release); }
    bool running() const { return state_.load(std::memory_order_acquire) == State::Running; }
    bool finished() const { return state_.load(std::memory_order_acquire) == State::Finished; }
    void acknowledge() { state_.store(State::Idle, std::memory_order_release); }

    // 音のスレッドから。mic は生のマイク（なければ nullptr）、pcL・pcR は受け取ったばかりの PC の音
    void process(const float* mic, const float* pcL, const float* pcR, int n)
    {
        if (state_.load(std::memory_order_acquire) != State::Running)
            return;
        const size_t total = mic_.size();
        for (int i = 0; i < n && position_ < total; ++i, ++position_) {
            mic_[position_] = mic != nullptr ? mic[i] : 0.0f;
            pc_[position_] = 0.5f * (pcL[i] + pcR[i]);
        }
        if (position_ >= total)
            state_.store(State::Finished, std::memory_order_release);
    }

    // 画面のスレッドとは別のスレッドから。finished の後に呼ぶ
    Result analyze() const
    {
        Result r;
        r.pc = findSweep(pc_, sweep_, rate_);
        r.mic = findSweep(mic_, sweep_, rate_);
        return r;
    }

    // 録った音のどこにスイープがあるか。相関は FFT で求める（3 秒を総当たりすると数秒かかるため）
    static Peak findSweep(const std::vector<float>& record, const std::vector<float>& sweep, double rate)
    {
        Peak p;
        if (record.size() <= sweep.size() || sweep.empty())
            return p;
        size_t n = 1;
        while (n < record.size() + sweep.size())
            n <<= 1;
        std::vector<std::complex<double>> a(n), b(n);
        double recordEnergy = 0.0;
        for (size_t i = 0; i < record.size(); ++i) {
            const double v = std::isfinite(record[i]) ? record[i] : 0.0;
            a[i] = v;
            recordEnergy += v * v;
        }
        for (size_t i = 0; i < sweep.size(); ++i)
            b[i] = sweep[i];
        if (recordEnergy <= 1e-12)
            return p;
        fftInPlace(a, false);
        fftInPlace(b, false);
        for (size_t i = 0; i < n; ++i)
            a[i] *= std::conj(b[i]);
        fftInPlace(a, true);
        const size_t lags = record.size() - sweep.size() + 1;
        double best = 0.0;
        size_t bestLag = 0;
        for (size_t lag = 0; lag < lags; ++lag) {
            const double m = std::abs(a[lag].real());
            if (m > best) {
                best = m;
                bestLag = lag;
            }
        }
        // 山の周りの 2 ms を除いた平均の何倍あるか（6.6 と同じ見方）
        const size_t guard = static_cast<size_t>(rate * 0.002);
        double sum = 0.0;
        size_t count = 0;
        for (size_t lag = 0; lag < lags; ++lag) {
            if (lag + guard >= bestLag && lag <= bestLag + guard)
                continue;
            sum += std::abs(a[lag].real());
            ++count;
        }
        const double background = count > 0 ? sum / static_cast<double>(count) : 0.0;
        p.score = background > 0.0 ? best / background : 0.0;
        p.lag = static_cast<int>(bestLag);
        p.ok = best > 0.0 && p.score >= kMinScore;
        return p;
    }

private:
    enum class State { Idle, Running, Finished };

    double rate_ = 48000.0;
    std::vector<float> sweep_;
    std::vector<float> mic_;
    std::vector<float> pc_;
    size_t position_ = 0;
    std::atomic<State> state_{State::Idle};
};

} // namespace unleashing
