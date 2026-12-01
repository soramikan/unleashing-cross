// 録音機の受け渡し（仕様書 2.49）。音のスレッドが配信に流す音を入れて、書き込み専用のスレッドが取り出す。
// 音のスレッドの側はメモリを確保せず、ロックも取らず、待たず、ファイルにも触らない。録っていない間は 1 回の読み込みで戻る。
// 箱があふれたら、その分を捨てて数えるだけで、配信の音には何も起きない。
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

namespace unleashing {

class TapeRing {
public:
    static constexpr int kCapacity = 1 << 19;   // 48 kHz で約 11 秒・192 kHz でも 2.7 秒

    TapeRing() : left_(static_cast<size_t>(kCapacity), 0.0f), right_(static_cast<size_t>(kCapacity), 0.0f) {}

    std::atomic<bool> enabled{false};

    // --- 音のスレッドの側 -------------------------------------------------------------

    void push(const float* left, const float* right, int n)
    {
        if (!enabled.load(std::memory_order_relaxed))
            return;
        const long long write = write_.load(std::memory_order_relaxed);
        const long long used = write - read_.load(std::memory_order_acquire);
        if (kCapacity - used < n) {
            dropped_.fetch_add(n, std::memory_order_relaxed);
            return;
        }
        const auto at = static_cast<size_t>(write & (kCapacity - 1));
        const size_t first = std::min(static_cast<size_t>(n), static_cast<size_t>(kCapacity) - at);
        std::copy_n(left, first, left_.data() + at);
        std::copy_n(right, first, right_.data() + at);
        std::copy_n(left + first, static_cast<size_t>(n) - first, left_.data());
        std::copy_n(right + first, static_cast<size_t>(n) - first, right_.data());
        write_.store(write + n, std::memory_order_release);
    }

    // --- 書き込みの側 -----------------------------------------------------------------

    int available() const { return static_cast<int>(write_.load(std::memory_order_acquire) - read_.load(std::memory_order_relaxed)); }

    // 最大 maxFrames を取り出す。取り出した数を返す
    int pop(float* left, float* right, int maxFrames)
    {
        const long long read = read_.load(std::memory_order_relaxed);
        const int frames = std::min(maxFrames, static_cast<int>(write_.load(std::memory_order_acquire) - read));
        if (frames <= 0)
            return 0;
        const auto at = static_cast<size_t>(read & (kCapacity - 1));
        const size_t first = std::min(static_cast<size_t>(frames), static_cast<size_t>(kCapacity) - at);
        std::copy_n(left_.data() + at, first, left);
        std::copy_n(right_.data() + at, first, right);
        std::copy_n(left_.data(), static_cast<size_t>(frames) - first, left + first);
        std::copy_n(right_.data(), static_cast<size_t>(frames) - first, right + first);
        read_.store(read + frames, std::memory_order_release);
        return frames;
    }

    // 残っている音を捨てる。enabled を切ってから、書き込みの側で呼ぶ
    void discardPending() { read_.store(write_.load(std::memory_order_acquire), std::memory_order_release); }

    // 捨てた長さの合計（サンプル）
    long long dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::vector<float> left_, right_;
    std::atomic<long long> write_{0};
    std::atomic<long long> read_{0};
    std::atomic<long long> dropped_{0};
};

} // namespace unleashing
