// 内蔵 EQ（仕様書 5.3）。PC の音・BGM・効果音・アプリのトラックで同じものを使う（声には付けない・5.9）。
// 1500 Hz・−5 dB・Q 0.6 のピーキングに固定で、切り替えは ON/OFF だけ。
#pragma once

#include <cmath>

namespace unleashing {

class BuiltInEq {
public:
    static constexpr double kFrequency = 1500.0;
    static constexpr double kGainDb = -5.0;
    static constexpr double kQ = 0.6;

    void prepare(double sampleRate)
    {
        constexpr double pi = 3.14159265358979323846;
        const double a = std::pow(10.0, kGainDb / 40.0);
        const double w0 = 2.0 * pi * kFrequency / sampleRate;
        const double alpha = std::sin(w0) / (2.0 * kQ);
        const double c = std::cos(w0);
        const double a0 = 1.0 + alpha / a;
        b0_ = (1.0 + alpha * a) / a0;
        b1_ = (-2.0 * c) / a0;
        b2_ = (1.0 - alpha * a) / a0;
        a1_ = (-2.0 * c) / a0;
        a2_ = (1.0 - alpha / a) / a0;
        fadeStep_ = 1.0f / static_cast<float>(sampleRate * 0.010);
        for (auto& s : state_)
            s[0] = s[1] = 0.0;
    }

    // 最初の状態を決める。切り替えのつなぎをしない
    void setOnNow(bool on)
    {
        on_ = on;
        mix_ = on ? 1.0f : 0.0f;
    }

    void setOn(bool on) { on_ = on; }
    bool isOn() const { return on_; }

    void process(float* const* io, int n)
    {
        for (int c = 0; c < 2; ++c) {
            double z1 = state_[c][0];
            double z2 = state_[c][1];
            float mix = mix_;
            for (int i = 0; i < n; ++i) {
                const double x = io[c][i];
                const double y = b0_ * x + z1;
                z1 = b1_ * x - a1_ * y + z2;
                z2 = b2_ * x - a2_ * y;
                if (on_)
                    mix = std::min(1.0f, mix + fadeStep_);
                else
                    mix = std::max(0.0f, mix - fadeStep_);
                // OFF のときは入力をそのまま返す（ビット単位で同じ）
                if (mix == 0.0f)
                    continue;
                io[c][i] = mix == 1.0f ? static_cast<float>(y) : io[c][i] + mix * (static_cast<float>(y) - io[c][i]);
            }
            // 小さすぎる値が計算を遅くしないようにする
            state_[c][0] = std::abs(z1) < 1e-30 ? 0.0 : z1;
            state_[c][1] = std::abs(z2) < 1e-30 ? 0.0 : z2;
            if (c == 1)
                mix_ = mix;
        }
    }

private:
    double b0_ = 1.0, b1_ = 0.0, b2_ = 0.0, a1_ = 0.0, a2_ = 0.0;
    double state_[2][2] = {{0.0, 0.0}, {0.0, 0.0}};
    float mix_ = 0.0f;
    float fadeStep_ = 0.001f;
    bool on_ = false;
};

} // namespace unleashing
