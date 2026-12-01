// ステレオの遅延線（仕様書 6.3）。いつも過去の音を持っているので、値を変えても無音にならない。
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace unleashing {

class StereoDelay {
public:
    // maxDelay までの遅延を持てるようにする
    void prepare(int maxDelay, int crossfadeSamples)
    {
        size_t size = 1;
        while (size < static_cast<size_t>(maxDelay) + 16)
            size <<= 1;
        buffer_[0].assign(size, 0.0f);
        buffer_[1].assign(size, 0.0f);
        mask_ = size - 1;
        maxDelay_ = maxDelay;
        crossfade_ = std::max(1, crossfadeSamples);
        write_ = 0;
        written_ = 0;
        clearedAt_ = 0;
        guard_ = false;   // 確保したばかりの中身は 0
        delay_ = previous_ = 0;
        fadeRemain_ = 0;
        pending_ = -1;
    }

    // 残っている音を捨てる。列を使い回すときに古い音を鳴らさない。確保はしない。
    // 前は全部を 0 で埋めていて、192 kHz では 1 回で 4 MB になり、1 ブロックで何度も呼ばれると音切れのおそれがあった（検査・2026-11-12）。
    // 今はここより前に書いた音を「0 として読む」印だけを付ける。読む値は埋めたときと同じ
    void clear()
    {
        clearedAt_ = written_;
        guard_ = true;
    }

    // 今の遅延。クロスフェードの途中で次を頼まれていれば、その値
    int delay() const { return pending_ >= 0 ? pending_ : delay_; }
    int maxDelay() const { return maxDelay_; }
    // 遅延線の中で、まだ出ていない音が一番長く残る量（クロスフェード中は長い方）
    int longest() const { return std::max({delay_, fadeRemain_ > 0 ? previous_ : 0, pending_}); }
    bool crossfading() const { return fadeRemain_ > 0 || pending_ >= 0; }

    // 過去の音から新しい位置へ、クロスフェードで移る。クロスフェードの途中なら、終わってから次へ移る。
    // 途中で始め直すと、混ぜていた片方を急に捨てて段差が出た（2026-11-08 の検査 2-3）
    void setDelay(int samples)
    {
        samples = std::clamp(samples, 0, maxDelay_);
        if (fadeRemain_ > 0) {
            pending_ = samples == delay_ ? -1 : samples;
            return;
        }
        pending_ = -1;
        if (samples == delay_)
            return;
        previous_ = delay_;
        delay_ = samples;
        fadeRemain_ = crossfade_;
    }

    // その列が無音の間に、一度に変える
    void setDelayNow(int samples)
    {
        delay_ = previous_ = std::clamp(samples, 0, maxDelay_);
        fadeRemain_ = 0;
        pending_ = -1;
    }

    void process(float* const* io, int n)
    {
        float* a = buffer_[0].data();
        float* b = buffer_[1].data();
        if (delay_ == 0 && fadeRemain_ == 0) {
            // 遅延 0 でも履歴は書いておく。後で増やしたときに過去の音を読めるようにする
            for (int i = 0; i < n; ++i) {
                a[write_] = io[0][i];
                b[write_] = io[1][i];
                write_ = (write_ + 1) & mask_;
            }
            advance(n);
            return;
        }
        for (int i = 0; i < n; ++i) {
            a[write_] = io[0][i];
            b[write_] = io[1][i];
            const size_t rd = (write_ - static_cast<size_t>(delay_)) & mask_;
            float l = a[rd];
            float r = b[rd];
            // 捨てた印より前に書いた音は 0 として読む（clear）
            const int64_t now = written_ + i;
            if (guard_ && now - delay_ < clearedAt_)
                l = r = 0.0f;
            if (fadeRemain_ > 0) {
                const size_t rp = (write_ - static_cast<size_t>(previous_)) & mask_;
                float pl = a[rp];
                float pr = b[rp];
                if (guard_ && now - previous_ < clearedAt_)
                    pl = pr = 0.0f;
                const float mix = 1.0f - static_cast<float>(fadeRemain_) / static_cast<float>(crossfade_);
                l = pl * (1.0f - mix) + l * mix;
                r = pr * (1.0f - mix) + r * mix;
                if (--fadeRemain_ == 0 && pending_ >= 0) {
                    // 待っていた次の値へ移る
                    previous_ = delay_;
                    delay_ = pending_;
                    pending_ = -1;
                    fadeRemain_ = crossfade_;
                }
            }
            io[0][i] = l;
            io[1][i] = r;
            write_ = (write_ + 1) & mask_;
        }
        advance(n);
    }

private:
    // 書いた数を進める。捨てた印より前の音が全部書き換わったら、印を見なくてよい
    void advance(int n)
    {
        written_ += n;
        if (guard_ && written_ - clearedAt_ > static_cast<int64_t>(mask_))
            guard_ = false;
    }

    std::vector<float> buffer_[2];
    size_t mask_ = 0;
    size_t write_ = 0;
    int64_t written_ = 0;     // これまでに書いた数
    int64_t clearedAt_ = 0;   // clear したときの written_。これより前に書いた音は 0 として読む
    bool guard_ = false;      // 印より前の音がまだ残っている
    int maxDelay_ = 0;
    int crossfade_ = 1;
    int delay_ = 0;
    int previous_ = 0;
    int fadeRemain_ = 0;
    int pending_ = -1;   // クロスフェードの後で移る値。なければ −1
};

} // namespace unleashing
