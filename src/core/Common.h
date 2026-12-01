// 音の処理で共通に使う小さな部品。音のスレッドから呼ぶものはメモリを確保しない。
#pragma once

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <vector>

namespace unleashing {


// 音の入口と出口で使う。NaN と Inf は 0 にして、極端に大きい値は +24 dB で止める（仕様書 5.4）。
// IIR や残響の中身へ入ると、元の音が消えても壊れたままになるため
inline void keepFinite(float* x, int n, float limit = 16.0f)
{
    for (int i = 0; i < n; ++i) {
        const float v = x[i];
        if (!(std::abs(v) <= limit))
            x[i] = std::isfinite(v) ? std::copysign(limit, v) : 0.0f;
    }
}

inline bool isFiniteBlock(const float* const* stereo, int n)
{
    // NaN と無限大は自分との差が NaN になる。差が NaN のものがあったかを 4 個ずつ見る
#if defined(_M_X64) || defined(__x86_64__)
    __m128 seen = _mm_setzero_ps();
    float rest = 0.0f;
    for (int c = 0; c < 2; ++c) {
        const float* x = stereo[c];
        int i = 0;
        for (; i + 4 <= n; i += 4) {
            const __m128 v = _mm_loadu_ps(x + i);
            const __m128 d = _mm_sub_ps(v, v);
            seen = _mm_or_ps(seen, _mm_cmpunord_ps(d, d));
        }
        for (; i < n; ++i)
            rest += x[i] - x[i];
    }
    return rest == 0.0f && _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_castps_si128(seen), _mm_setzero_si128())) == 0xFFFF;
#else
    float acc = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i)
            acc += stereo[c][i] - stereo[c][i];
    return acc == 0.0f;
#endif
}

// 目標へ一定の時間で直線的に動く音量
class GainRamp {
public:
    void prepare(double sampleRate, double ms)
    {
        rampSamples_ = std::max(1, static_cast<int>(sampleRate * ms / 1000.0 + 0.5));
    }

    void setRampMs(double sampleRate, double ms) { prepare(sampleRate, ms); }

    void reset(float value)
    {
        current_ = target_ = value;
        step_ = 0.0f;
        remain_ = 0;
    }

    void setTarget(float value)
    {
        if (value == target_)
            return;
        target_ = value;
        remain_ = rampSamples_;
        step_ = (target_ - current_) / static_cast<float>(rampSamples_);
    }

    float target() const { return target_; }
    float current() const { return current_; }
    bool isSilent() const { return remain_ == 0 && current_ == 0.0f; }

    float next()
    {
        if (remain_ > 0) {
            current_ += step_;
            if (--remain_ == 0)
                current_ = target_;
        }
        return current_;
    }

    void apply(float* const* stereo, int n)
    {
        if (remain_ == 0) {
            if (current_ == 1.0f)
                return;
            const float g = current_;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < n; ++i)
                    stereo[c][i] *= g;
            return;
        }
        for (int i = 0; i < n; ++i) {
            const float g = next();
            stereo[0][i] *= g;
            stereo[1][i] *= g;
        }
    }

    // src に音量を掛けて dst へ足す
    void addTo(const float* const* src, float* const* dst, int n)
    {
        if (isSilent())
            return;
        if (remain_ == 0) {
            // 動いていない間は next() がいつも current_ を返す。同じ掛け算と足し算を、ブロックの中で読み直さない形で回す（最適化・2026-11-12）
            const float g = current_;
            const float* s0 = src[0];
            const float* s1 = src[1];
            float* d0 = dst[0];
            float* d1 = dst[1];
            for (int i = 0; i < n; ++i) {
                d0[i] += s0[i] * g;
                d1[i] += s1[i] * g;
            }
            return;
        }
        for (int i = 0; i < n; ++i) {
            const float g = next();
            dst[0][i] += src[0][i] * g;
            dst[1][i] += src[1][i] * g;
        }
    }

private:
    int rampSamples_ = 1;
    float current_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    int remain_ = 0;
};

// ステレオの作業用バッファ
class StereoBuffer {
public:
    void prepare(int frames)
    {
        l_.assign(static_cast<size_t>(frames), 0.0f);
        r_.assign(static_cast<size_t>(frames), 0.0f);
        ptr_[0] = l_.data();
        ptr_[1] = r_.data();
    }

    float* const* data() { return ptr_; }
    const float* const* data() const { return const_cast<const float* const*>(ptr_); }
    int frames() const { return static_cast<int>(l_.size()); }

    void copyFrom(const float* const* src, int n)
    {
        std::copy_n(src[0], n, ptr_[0]);
        std::copy_n(src[1], n, ptr_[1]);
    }

    void clear(int n)
    {
        std::fill_n(ptr_[0], n, 0.0f);
        std::fill_n(ptr_[1], n, 0.0f);
    }

private:
    std::vector<float> l_, r_;
    float* ptr_[2] = {nullptr, nullptr};
};

// メーターの値。音のスレッドが大きい方を残し、画面が読んで 0 に戻す
class PeakMeter {
public:
    void update(const float* data, int n)
    {
        float p = 0.0f;
        for (int i = 0; i < n; ++i)
            p = std::max(p, std::abs(data[i]));
        float cur = peak_.load(std::memory_order_relaxed);
        if (p > cur)
            peak_.store(p, std::memory_order_relaxed);
    }

    float readAndReset() { return peak_.exchange(0.0f, std::memory_order_relaxed); }

private:
    std::atomic<float> peak_{0.0f};
};

// 入力を替えるときに前の入力から新しい入力へつなぐ（0.31 の検査）。ブロックをまたいでも続く
class InputCrossfade {
public:
    static constexpr double kSeconds = 0.010;

    void start(double sampleRate)
    {
        total_ = std::max(1, static_cast<int>(sampleRate * kSeconds));
        left_ = total_;
    }

    bool running() const { return left_ > 0; }

    // from と to をつないだ音を out へ書く。1 ブロックで同じ位置から使うので、終わりに advance を呼ぶ
    void mix(const float* from, const float* to, float* out, int n) const
    {
        int remaining = left_;
        for (int i = 0; i < n; ++i) {
            const float k = remaining > 0 ? 1.0f - static_cast<float>(remaining) / static_cast<float>(total_) : 1.0f;
            out[i] = from[i] * (1.0f - k) + to[i] * k;
            if (remaining > 0)
                --remaining;
        }
    }

    void advance(int n) { left_ = std::max(0, left_ - n); }

private:
    int total_ = 1;
    int left_ = 0;
};

} // namespace unleashing
