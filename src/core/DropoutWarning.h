// 音切れの知らせを出すかを決める（仕様書 10.5）。短い間に続いたときだけ出し、起きなくなったら消す。
#pragma once

#include <algorithm>
#include <vector>

namespace unleashing {

class DropoutWarning {
public:
    static constexpr double kWindowSeconds = 60.0;
    static constexpr int kCountToWarn = 3;

    // 定期的に呼ぶ。count はこれまでの合計の回数。出すなら true を返す
    bool update(double now, long long count)
    {
        if (count < lastCount_) {
            // 数え直し（機材の開き直しなど）。新しい音切れではないので、知らせを延ばさない（2026-11-08 の検査 3-5）
            lastCount_ = count;
        } else if (count != lastCount_) {
            const long long added = std::min<long long>(count - lastCount_, kCountToWarn);
            for (long long i = 0; i < added; ++i)
                recent_.push_back(now);
            lastCount_ = count;
            lastAt_ = now;
        }
        recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](double t) { return now - t > kWindowSeconds; }), recent_.end());
        if (static_cast<int>(recent_.size()) >= kCountToWarn)
            showing_ = true;
        else if (now - lastAt_ > kWindowSeconds)
            showing_ = false;
        return showing_;
    }

    bool showing() const { return showing_; }

private:
    std::vector<double> recent_;
    long long lastCount_ = 0;
    double lastAt_ = -1.0e9;
    bool showing_ = false;
};

// 音の処理の遅れがたまって追いつけなかったかを数える（仕様書 2.85）。音のスレッドから。
// 1 回の処理がブロックより長くても、続く短い回で取り返せれば音は途切れない（多くのドライバーはブロックの外にも余裕を持つ）。
// 遅れの合計（長くかかった分を足して、短く済んだ分を引く。0 より下げない）がブロックの半分を超えたら 1 回と数えて、合計を 0 に戻す
class LateBlockMeter {
public:
    static constexpr double kLimitBlocks = 0.5;

    // used は 1 回の処理にかかった時間、period はブロックの時間（どちらも秒）。数えたら true
    bool feed(double used, double period)
    {
        if (!(period > 0.0) || !(used >= 0.0))
            return false;
        debt_ = std::max(0.0, debt_ + used - period);
        if (debt_ > kLimitBlocks * period) {
            debt_ = 0.0;
            return true;
        }
        return false;
    }

    void reset() { debt_ = 0.0; }
    double debt() const { return debt_; }

private:
    double debt_ = 0.0;
};

} // namespace unleashing
