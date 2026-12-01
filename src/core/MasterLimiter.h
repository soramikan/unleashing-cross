// マスターの一番後ろのリミッター（仕様書 5.8）。OBS へ渡す音を −1.0 dBTP に収める。つまみはなく、ON/OFF だけ。
// process の中ではメモリを確保せず、ロックも取らない。
//
// 流れ：サンプルの間のピークを読む → 必要な音量を求める → 少し先まで見て最小を取る → すぐ下げて、ゆっくり戻す
//       → 2 段の箱で滑らかにする → 遅らせた音に掛ける。左右は同じ音量にする。
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "Common.h"

namespace unleashing {

class MasterLimiter {
public:
    static constexpr double kCeilingDb = -1.0;
    static constexpr double kMarginDb = 0.1;           // 読みの誤差のぶん。実測で決めた（仕様書 5.8）
    static constexpr double kReleaseSeconds = 0.3;     // 戻るときの時定数（dB で 1/e になる時間）
    static constexpr double kSwitchMs = 10.0;          // ON/OFF をつなぐ時間

    // 音のスレッドが止まっている間に呼ぶ。同じレートなら表を作り直さない
    void prepare(double sampleRate)
    {
        if (sampleRate != preparedRate_) {
            preparedRate_ = sampleRate;
            design(sampleRate);
        }
        reset();
    }

    int latencySamples() const { return latency_; }

    // 中身を捨てる。メモリは確保しない
    void clear() { reset(); }

    // 今の音量の下げ幅。試験で使う。1 なら何もしていない
    float currentGain() const { return gain_; }

    // on は OFF でも遅延を変えない。切り替えで音が切れないように
    void process(float* const* io, int n, bool on)
    {
        mix_.setTarget(on ? 1.0f : 0.0f);
        for (int i = 0; i < n; ++i) {
            const float l = io[0][i];
            const float r = io[1][i];
            const auto mirror = position_ + static_cast<size_t>(historySize_);
            historyL_[position_] = l;
            historyL_[mirror] = l;
            historyR_[position_] = r;
            historyR_[mirror] = r;

            gain_ = nextGain(l, r, mirror);

            const float m = mix_.next();
            const float g = m == 1.0f ? gain_ : 1.0f + (gain_ - 1.0f) * m;
            float outL = historyL_[mirror - static_cast<size_t>(latency_)] * g;
            float outR = historyR_[mirror - static_cast<size_t>(latency_)] * g;
            if (m == 1.0f) {
                // ここへ来るのは読みの誤差で超えた分だけ。サンプルの値は決して上限を超えない
                outL = std::clamp(outL, -ceiling_, ceiling_);
                outR = std::clamp(outR, -ceiling_, ceiling_);
            }
            io[0][i] = outL;
            io[1][i] = outR;
            if (++position_ == static_cast<size_t>(historySize_))
                position_ = 0;
        }
    }

private:
    static constexpr int kMaxPhases = 8;
    static constexpr double kBand = 0.95;              // 読みの精度を保つ帯域。1 がナイキスト周波数
    static constexpr double kRegularize = 1.0e-3;

    void design(double fs)
    {
        // 48 kHz で 0.5 ms。遅延の長さは実測で決めた（仕様書 5.8）
        taps_ = fs < 46000.0 ? 32 : 36;
        phases_ = fs <= 50000.0 ? 8 : fs <= 100000.0 ? 4 : 2;
        const int center = taps_ / 2;
        window_ = std::max(7, static_cast<int>(std::lround(0.000145 * fs)));
        latency_ = center + window_ - 1;
        boxA_ = (window_ + 1) / 2;
        boxB_ = window_ + 1 - boxA_;
        target_ = static_cast<float>(std::pow(10.0, (kCeilingDb - kMarginDb) / 20.0));
        ceiling_ = static_cast<float>(std::pow(10.0, kCeilingDb / 20.0));
        releaseCoef_ = static_cast<float>(std::exp(-1.0 / (kReleaseSeconds * fs)));
        // 小さい音ならピークを読むまでもない。読みの増え方の上限で決める
        double largest = 0.0;

        // 各位相の補間フィルターを最小二乗で作る。帯域の中で理想の遅れに一番近い形
        const double band = kBand * 3.14159265358979323846;
        const auto n = static_cast<size_t>(taps_);
        std::vector<double> matrix(n * n);
        for (int a = 0; a < taps_; ++a)
            for (int b = 0; b < taps_; ++b)
                matrix[static_cast<size_t>(a) * n + static_cast<size_t>(b)] = (a == b ? band + kRegularize : std::sin(band * (a - b)) / (a - b));
        coef_.assign(n * kMaxPhases, 0.0f);
        for (int p = 0; p < phases_; ++p) {
            std::vector<double> m = matrix;
            std::vector<double> x(n);
            for (int a = 0; a < taps_; ++a) {
                const double t = a - center + static_cast<double>(p) / phases_;
                x[static_cast<size_t>(a)] = std::abs(t) < 1e-12 ? band : std::sin(band * t) / t;
            }
            solve(m, x);
            double sum = 0.0;
            for (int a = 0; a < taps_; ++a) {
                // 古い順に並べて使うので、逆に入れる
                const auto column = static_cast<size_t>(taps_ - 1 - a);
                coef_[column * kMaxPhases + static_cast<size_t>(p)] = static_cast<float>(x[static_cast<size_t>(a)]);
                sum += std::abs(x[static_cast<size_t>(a)]);
            }
            largest = std::max(largest, sum);
        }
        quietBelow_ = static_cast<float>(static_cast<double>(target_) / largest);

        historySize_ = std::max(taps_, latency_ + 1) + 1;
        historyL_.assign(static_cast<size_t>(historySize_) * 2, 0.0f);
        historyR_.assign(static_cast<size_t>(historySize_) * 2, 0.0f);
        needed_.assign(static_cast<size_t>(window_), 1.0f);
        ringA_.assign(static_cast<size_t>(boxA_), 1.0f);
        ringB_.assign(static_cast<size_t>(boxB_), 1.0f);
        mix_.prepare(fs, kSwitchMs);
    }

    // 部分軸選択のガウスの消去法。x に答えが入る
    static void solve(std::vector<double>& m, std::vector<double>& x)
    {
        const auto n = x.size();
        for (size_t c = 0; c < n; ++c) {
            size_t best = c;
            for (size_t r = c + 1; r < n; ++r)
                if (std::abs(m[r * n + c]) > std::abs(m[best * n + c]))
                    best = r;
            if (best != c) {
                for (size_t k = 0; k < n; ++k)
                    std::swap(m[c * n + k], m[best * n + k]);
                std::swap(x[c], x[best]);
            }
            for (size_t r = c + 1; r < n; ++r) {
                const double f = m[r * n + c] / m[c * n + c];
                for (size_t k = c; k < n; ++k)
                    m[r * n + k] -= f * m[c * n + k];
                x[r] -= f * x[c];
            }
        }
        for (size_t c = n; c-- > 0;) {
            for (size_t k = c + 1; k < n; ++k)
                x[c] -= m[c * n + k] * x[k];
            x[c] /= m[c * n + c];
        }
    }

    void reset()
    {
        std::fill(historyL_.begin(), historyL_.end(), 0.0f);
        std::fill(historyR_.begin(), historyR_.end(), 0.0f);
        std::fill(needed_.begin(), needed_.end(), 1.0f);
        std::fill(ringA_.begin(), ringA_.end(), 1.0f);
        std::fill(ringB_.begin(), ringB_.end(), 1.0f);
        position_ = 0;
        neededAt_ = 0;
        atA_ = 0;
        atB_ = 0;
        envelope_ = 1.0f;
        gain_ = 1.0f;
        loudFor_ = 0;
        holdNeeded_ = 0;
        holdBoxes_ = 0;
        mix_.reset(1.0f);
    }

    // 1 サンプル進めて、今の音に掛ける音量を返す
    float nextGain(float l, float r, size_t mirror)
    {
        // 小さい音が続いている間は、読まなくても上限に届かない
        const float loudest = std::max(std::abs(l), std::abs(r));
        if (loudest >= quietBelow_ || !(loudest == loudest))
            loudFor_ = taps_;

        float need = 1.0f;
        if (loudFor_ > 0) {
            --loudFor_;
            const float* oldestL = &historyL_[mirror - static_cast<size_t>(taps_ - 1)];
            const float* oldestR = &historyR_[mirror - static_cast<size_t>(taps_ - 1)];
            const float peak = std::max(readPeak(oldestL), readPeak(oldestR));
            // 壊れた音は VST の列で止まっているので、ここへは来ない。念のため 0 にしない
            if (peak > target_)
                need = std::max(target_ / peak, kLowestGain);
        }

        // 窓の中の最小
        needed_[neededAt_] = need;
        if (++neededAt_ == static_cast<size_t>(window_))
            neededAt_ = 0;
        if (need < 1.0f)
            holdNeeded_ = window_;
        float least = 1.0f;
        if (holdNeeded_ > 0) {
            --holdNeeded_;
            for (const float v : needed_)
                least = std::min(least, v);
        }

        // すぐ下げて、ゆっくり戻す
        if (least < envelope_) {
            envelope_ = least;
        } else if (envelope_ < 1.0f) {
            const float back = std::exp(releaseCoef_ * std::log(envelope_));
            // 1.0 の近くでは 1 回の戻りが float の刻みより小さくなって、0.9996 で止まる（0.31・C14）。止まったら戻し切る
            envelope_ = back > 0.99999f || back <= envelope_ ? std::min(1.0f, least) : std::min(back, least);
        }
        if (envelope_ < 1.0f)
            holdBoxes_ = boxA_ + boxB_ + 2;
        if (holdBoxes_ == 0)
            return 1.0f;
        --holdBoxes_;

        // 2 段の箱。長さの合計が窓と同じなので、ピークが来るまでに下がりきる
        ringA_[atA_] = envelope_;
        if (++atA_ == static_cast<size_t>(boxA_))
            atA_ = 0;
        float sum = 0.0f;
        for (const float v : ringA_)
            sum += v;
        ringB_[atB_] = sum / static_cast<float>(boxA_);
        if (++atB_ == static_cast<size_t>(boxB_))
            atB_ = 0;
        sum = 0.0f;
        for (const float v : ringB_)
            sum += v;
        return sum / static_cast<float>(boxB_);
    }

    // サンプルの間まで含めたピーク。位相ごとの和を同時に進めるので、最適化で速くなる
    float readPeak(const float* oldest) const
    {
        alignas(16) std::array<float, kMaxPhases> sum{};
        const float* c = coef_.data();
        const int phases = phases_;
#if defined(_M_X64) || defined(__x86_64__)
        // 8 つの位相を 4 つずつ 2 本で同時に足す。位相ごとの掛け算と足し算の順は 1 つずつのときと同じなので、
        // 値は 1 ビットも変わらない。使わない位相の係数は 0 なので和も 0 のまま（最適化・2026-11-12）
        static_assert(kMaxPhases == 8, "2 本の SSE で 8 位相");
        __m128 lo = _mm_setzero_ps(), hi = _mm_setzero_ps();
        for (int t = 0; t < taps_; ++t, c += kMaxPhases) {
            const __m128 x = _mm_set1_ps(oldest[t]);
            lo = _mm_add_ps(lo, _mm_mul_ps(_mm_loadu_ps(c), x));
            hi = _mm_add_ps(hi, _mm_mul_ps(_mm_loadu_ps(c + 4), x));
        }
        _mm_store_ps(sum.data(), lo);
        _mm_store_ps(sum.data() + 4, hi);
#else
        for (int t = 0; t < taps_; ++t, c += kMaxPhases) {
            const float x = oldest[t];
            for (int p = 0; p < phases; ++p)
                sum[static_cast<size_t>(p)] += c[p] * x;
        }
#endif
        float peak = 0.0f;
        for (int p = 0; p < phases; ++p)
            peak = std::max(peak, std::abs(sum[static_cast<size_t>(p)]));
        return peak;
    }

    static constexpr float kLowestGain = 1.0e-6f;

    double preparedRate_ = 0.0;
    int taps_ = 36;
    int phases_ = 8;
    int window_ = 7;
    int latency_ = 24;
    int boxA_ = 4;
    int boxB_ = 4;
    int historySize_ = 0;
    float target_ = 0.8799f;
    float ceiling_ = 0.8913f;
    float quietBelow_ = 0.0f;
    float releaseCoef_ = 0.99993f;
    std::vector<float> coef_;
    std::vector<float> historyL_, historyR_, needed_, ringA_, ringB_;

    size_t position_ = 0;
    size_t neededAt_ = 0;
    size_t atA_ = 0;
    size_t atB_ = 0;
    float envelope_ = 1.0f;
    float gain_ = 1.0f;
    int loudFor_ = 0;
    int holdNeeded_ = 0;
    int holdBoxes_ = 0;
    GainRamp mix_;
};

// 声と入力の列の一番後ろに掛ける内蔵リミッター（仕様書 5.12）。中身はマスターと同じ。
// マスターと違って OFF の間は計算も遅れもない。だから ON にした列だけ遅れが増えて、その分を揃える。切り替えは 10 ms でつなぐ
class StripLimiter {
public:
    void prepare(double sampleRate, int maxBlock)
    {
        limiter_.prepare(sampleRate);
        for (auto& d : dry_)
            d.assign(static_cast<size_t>(maxBlock), 0.0f);
        step_ = static_cast<float>(1.0 / (0.01 * sampleRate));
        mix_ = 0.0f;
        waitLeft_ = limiter_.latencySamples();
    }

    int latencySamples() const { return limiter_.latencySamples(); }
    void clear()
    {
        limiter_.clear();
        waitLeft_ = limiter_.latencySamples();
    }

    void process(float* const* io, int n, bool on)
    {
        if (!on && mix_ <= 0.0f) {
            // 混ぜ始める前に OFF へ戻した（ON が遅れより短かった）。履歴に入った音と待ちの残りを捨てる。
            // 残すと、次に ON にしたときに前の音が −30 dB ほどで混ざった（検査・2026-11-12）
            if (waitLeft_ != limiter_.latencySamples())
                clear();
            return;
        }
        std::copy_n(io[0], n, dry_[0].data());
        std::copy_n(io[1], n, dry_[1].data());
        limiter_.process(io, n, true);
        for (int i = 0; i < n; ++i) {
            // 空の履歴が出きるまでは混ぜない。先に混ぜると音量が上がってから段差で戻った（5 %。0.31 の検査）
            if (on && waitLeft_ > 0 && mix_ <= 0.0f) {
                --waitLeft_;
                io[0][i] = dry_[0][static_cast<size_t>(i)];
                io[1][i] = dry_[1][static_cast<size_t>(i)];
                continue;
            }
            mix_ = on ? std::min(1.0f, mix_ + step_) : std::max(0.0f, mix_ - step_);
            if (mix_ >= 1.0f)
                continue;
            io[0][i] = dry_[0][static_cast<size_t>(i)] + mix_ * (io[0][i] - dry_[0][static_cast<size_t>(i)]);
            io[1][i] = dry_[1][static_cast<size_t>(i)] + mix_ * (io[1][i] - dry_[1][static_cast<size_t>(i)]);
        }
        // 切り終えたら中身を捨てる。次は無音から始まる
        if (!on && mix_ <= 0.0f)
            clear();
    }

private:
    MasterLimiter limiter_;
    std::array<std::vector<float>, 2> dry_;
    float step_ = 0.0f;
    float mix_ = 0.0f;
    int waitLeft_ = 0;
};

} // namespace unleashing
