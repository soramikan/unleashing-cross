// 音の処理の見張り（仕様書 4.2）。画面のスレッドから定期的に呼ぶ。
#pragma once

#include <cstdint>

namespace unleashing {

class AudioWatchdog {
public:
    // 13 章の「500 ms 以内に表示が出る」を満たすように、画面の更新の分だけ手前に置く
    static constexpr double kStallSeconds = 0.45;

    // 1 ブロックの長さ（秒）。長いブロック（低いレートで 16384 サンプルなど）は 1 回で 0.45 秒を超えるので、
    // ブロックの 1.5 倍までは止まったと見ない。前は毎ブロック「止まっています」が出て、開き直しを繰り返した（検査・2026-11-12）
    void setBlockSeconds(double seconds) { blockSeconds_ = seconds > 0.0 ? seconds : 0.0; }
    double stallSeconds() const { return blockSeconds_ * 1.5 > kStallSeconds ? blockSeconds_ * 1.5 : kStallSeconds; }

    // 音を動かし始めたときと止めたときに呼ぶ。止めている間は見張らない
    void setRunning(bool running, double nowSeconds)
    {
        running_ = running;
        seen_ = false;
        stalled_ = false;
        lastChange_ = nowSeconds;
    }

    // ブロックの通し番号を渡す。止まっていれば true を返す
    bool poll(uint64_t counter, double nowSeconds)
    {
        if (!running_)
            return false;
        if (!seen_ || counter != last_) {
            seen_ = true;
            last_ = counter;
            lastChange_ = nowSeconds;
            stalled_ = false;
            return false;
        }
        if (nowSeconds - lastChange_ >= stallSeconds())
            stalled_ = true;
        return stalled_;
    }

private:
    bool running_ = false;
    bool seen_ = false;
    bool stalled_ = false;
    uint64_t last_ = 0;
    double lastChange_ = 0.0;
    double blockSeconds_ = 0.0;
};

} // namespace unleashing
