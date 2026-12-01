// Stream Expander - sliding-window RMS detector (spec 6.2, v0.8)
// Window = the last N samples including the current one. Zero latency (causal).
// A running sum of squares is kept in double; it is recomputed exactly once per window
// so rounding drift can never accumulate.
#pragma once

#include <cmath>
#include <cstdint>

namespace se {

class SlidingRms
{
public:
    static constexpr int kMaxWindow = 3841; // 384 kHz * 10 ms (+1)
    static constexpr int kCapacity = 4096;
    static constexpr uint32_t kMask = kCapacity - 1;

    SlidingRms() noexcept { setWindow(1); reset(); }

    void setWindow(int n) noexcept
    {
        if (n < 1) n = 1;
        if (n > kMaxWindow) n = kMaxWindow;
        window_ = n;
        reset();
    }

    int window() const noexcept { return window_; }

    void reset() noexcept
    {
        for (int i = 0; i < kCapacity; ++i) sq_[i] = 0.0;
        pos_ = 0;
        sum_ = 0.0;
        sinceRecompute_ = 0;
        current_ = 0.0;
    }

    // push |x| (non-negative, finite); returns the RMS of the last `window` values
    double push(double s) noexcept
    {
        const double sq = s * s;
        // the slot being overwritten holds the value that leaves the window
        const uint32_t writeIdx = pos_ & kMask;
        const uint32_t oldIdx = (pos_ + kCapacity - static_cast<uint32_t>(window_)) & kMask;
        sum_ += sq - sq_[oldIdx];
        sq_[writeIdx] = sq;
        ++pos_;
        if (++sinceRecompute_ >= window_)
        {
            // exact recompute of the window sum
            double acc = 0.0;
            for (int i = 0; i < window_; ++i)
                acc += sq_[(pos_ + kCapacity - 1 - static_cast<uint32_t>(i)) & kMask];
            sum_ = acc;
            sinceRecompute_ = 0;
        }
        if (sum_ < 0.0) sum_ = 0.0;
        current_ = std::sqrt(sum_ / static_cast<double>(window_));
        return current_;
    }

    double current() const noexcept { return current_; }

private:
    double sq_[kCapacity] {};
    uint32_t pos_ {0};
    double sum_ {0.0};
    int sinceRecompute_ {0};
    int window_ {1};
    double current_ {0.0};
};

} // namespace se
