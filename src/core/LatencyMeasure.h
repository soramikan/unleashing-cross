// 遅延の測定（仕様書 6.6）。−24 dBFS のスイープを 1 秒流して、マイクの入力との相関から往復の遅延を求める。
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace unleashing {

class LatencyMeasure {
public:
    static constexpr double kSweepSeconds = 1.0;
    static constexpr double kTailSeconds = 0.5;
    static constexpr double kTimeoutSeconds = 5.0;
    static constexpr float kLevel = 0.0630957f;   // −24 dBFS

    struct Result {
        bool ok = false;
        int samples = 0;
        double score = 0.0;
    };

    // 画面のスレッドから。音のスレッドが読んでいない間に呼ぶ
    void prepare(double sampleRate)
    {
        rate_ = sampleRate;
        const size_t sweepLength = static_cast<size_t>(sampleRate * kSweepSeconds);
        sweep_.resize(sweepLength);
        // 200 Hz から 8 kHz までの対数スイープ。両端は 5 ms で絞る
        const double f0 = 200.0;
        const double f1 = std::min(8000.0, sampleRate * 0.4);
        const double k = std::log(f1 / f0);
        const double t = kSweepSeconds;
        const double fadeSamples = sampleRate * 0.005;
        for (size_t i = 0; i < sweepLength; ++i) {
            const double x = static_cast<double>(i) / sampleRate;
            const double phase = 2.0 * 3.14159265358979323846 * f0 * t / k * (std::exp(k * x / t) - 1.0);
            const double edge = std::min(1.0, std::min(static_cast<double>(i), static_cast<double>(sweepLength - 1 - i)) / fadeSamples);
            sweep_[i] = static_cast<float>(std::sin(phase) * edge) * kLevel;
        }
        record_.assign(sweepLength + static_cast<size_t>(sampleRate * kTailSeconds), 0.0f);
        position_ = 0;
        state_.store(State::Idle);
    }

    void start()
    {
        position_ = 0;
        std::fill(record_.begin(), record_.end(), 0.0f);
        state_.store(State::Running, std::memory_order_release);
    }

    void cancel() { state_.store(State::Idle, std::memory_order_release); }

    bool running() const { return state_.load(std::memory_order_acquire) == State::Running; }
    bool finished() const { return state_.load(std::memory_order_acquire) == State::Finished; }
    void acknowledge() { state_.store(State::Idle, std::memory_order_release); }

    // 音のスレッドから。input はマイク、outL・outR はヘッドホンの出力（足し込む）
    void process(const float* input, float* outL, float* outR, int n)
    {
        if (state_.load(std::memory_order_acquire) != State::Running)
            return;
        const size_t total = record_.size();
        for (int i = 0; i < n && position_ < total; ++i, ++position_) {
            // 機材の入力そのままなので、壊れた値は 0 にする。1 つでも残ると相関が NaN になって「測れませんでした」になった（検査・2026-11-12）
            const float v = input != nullptr ? input[i] : 0.0f;
            record_[position_] = std::isfinite(v) ? v : 0.0f;
            if (position_ < sweep_.size()) {
                outL[i] += sweep_[position_];
                outR[i] += sweep_[position_];
            }
        }
        if (position_ >= total)
            state_.store(State::Finished, std::memory_order_release);
    }

    // 画面のスレッドから。finished の後に呼ぶ。相関の山が周りより十分に高いときだけ成功にする
    Result analyze() const
    {
        Result r;
        const size_t sweepLength = sweep_.size();
        if (record_.size() <= sweepLength)
            return r;
        const size_t maxLag = record_.size() - sweepLength;
        std::vector<double> correlation(maxLag, 0.0);
        double recordEnergy = 0.0;
        for (const float v : record_)
            recordEnergy += static_cast<double>(v) * v;
        double sweepEnergy = 0.0;
        for (const float v : sweep_)
            sweepEnergy += static_cast<double>(v) * v;
        if (recordEnergy <= 1e-12 || sweepEnergy <= 1e-12)
            return r;
        double best = 0.0;
        size_t bestLag = 0;
        for (size_t lag = 0; lag < maxLag; ++lag) {
            double acc = 0.0;
            for (size_t i = 0; i < sweepLength; ++i)
                acc += static_cast<double>(sweep_[i]) * record_[lag + i];
            const double magnitude = std::abs(acc);
            correlation[lag] = magnitude;
            if (magnitude > best) {
                best = magnitude;
                bestLag = lag;
            }
        }
        // 山の周りの 2 ms を除いた平均の何倍あるか
        const size_t guard = static_cast<size_t>(rate_ * 0.002);
        double sum = 0.0;
        size_t count = 0;
        for (size_t lag = 0; lag < maxLag; ++lag) {
            if (lag + guard >= bestLag && lag <= bestLag + guard)
                continue;
            sum += correlation[lag];
            ++count;
        }
        const double background = count > 0 ? sum / static_cast<double>(count) : 0.0;
        r.score = background > 0.0 ? best / background : 0.0;
        r.samples = static_cast<int>(bestLag);
        r.ok = r.score >= kMinScore && best > 0.0;
        return r;
    }

private:
    enum class State { Idle, Running, Finished };
    static constexpr double kMinScore = 8.0;

    double rate_ = 48000.0;
    std::vector<float> sweep_;
    std::vector<float> record_;
    size_t position_ = 0;
    std::atomic<State> state_{State::Idle};
};

} // namespace unleashing
