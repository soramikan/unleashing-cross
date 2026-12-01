// 列の最後に足す内蔵リバーブ（仕様書 5.11）。声そのものには掛けず、残響だけを足すので遅延は増えない。
// 8 本の遅延線を行列で混ぜ合わせる形。音のスレッドから呼ぶ。prepare の後はメモリを確保せず、ロックも取らない。
// 歌にも話し声にも濁りにくいように、残響へ入れる前に低音と高音を少し削り、高音ほど早く減衰させる。
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace unleashing {

class VoiceReverb {
public:
    static constexpr int kLines = 8;
    static constexpr float kMinSeconds = 0.5f;
    static constexpr float kMaxSeconds = 3.0f;

    // 残響の音を決める値。音を聴いて決める
    struct Voicing {
        double preDelayMs = 20.0;
        double lowCutHz = 200.0;     // 残響へ入れる前の低音を削る（12 dB/オクターブ）
        double highCutHz = 6500.0;   // 残響へ入れる前の高音を削る（6 dB/オクターブ）
        double highDecay = 0.40;     // 高い音の減り方。Jot の式の α（一番高い音の長さ ÷ 低い音の長さ）として使う。式は近似で、
                                     // dampingPole で 2 kHz に合わせ直すので、実際の一番高い音の長さの比はこの値どおりにはならない
                                     // （帯域ごとの長さは仕様書 5.11）
        double modHz = 0.55;         // 金属的な響きを消すためのゆっくりした揺れ
        double modMs = 0.35;
    };

    void prepare(double sampleRate) { prepare(sampleRate, Voicing{}); }

    void prepare(double sampleRate, const Voicing& voicing)
    {
        fs_ = sampleRate;
        voicing_ = voicing;
        const auto samples = [&](double ms) { return std::max(1, static_cast<int>(std::lround(ms * 0.001 * fs_))); };
        preDelay_.assign(static_cast<size_t>(samples(voicing_.preDelayMs)), 0.0f);
        // 互いに割り切れない長さにして、同じ高さの共鳴を避ける
        static constexpr double kLineMs[kLines] = {31.7, 37.3, 41.9, 47.3, 53.3, 59.9, 67.7, 73.3};
        modDepth_ = voicing_.modMs * 0.001 * fs_;
        for (size_t i = 0; i < kLines; ++i) {
            auto& line = lines_[i];
            line.length = samples(kLineMs[i]);
            line.buffer.assign(static_cast<size_t>(line.length) + static_cast<size_t>(std::ceil(modDepth_)) + 2, 0.0f);
            line.seconds = kLineMs[i] * 0.001;
        }
        static constexpr double kDiffuseMs[kDiffusers] = {1.93, 3.27, 5.71, 11.3};
        for (size_t i = 0; i < kDiffusers; ++i)
            diffuse_[i].buffer.assign(static_cast<size_t>(samples(kDiffuseMs[i])), 0.0f);
        lowCoef_ = 1.0 - std::exp(-2.0 * kPi * voicing_.lowCutHz / fs_);
        highCoef_ = 1.0 - std::exp(-2.0 * kPi * voicing_.highCutHz / fs_);
        modStep_ = 2.0 * kPi * voicing_.modHz / fs_;
        baseGainStep_ = static_cast<float>(1.0 / (0.01 * fs_));
        gainStep_ = baseGainStep_;
        feedStep_ = static_cast<float>(1.0 / (kFeedFadeMs * 0.001 * fs_));
        // 入れる音を止めてから、途中のどの遅延にも音が残らなくなるまでの長さ（＋0.1 秒）。OFF の後に止める目安（仕様書 2.143）
        size_t held = preDelay_.size();
        for (const auto& d : diffuse_)
            held += d.buffer.size();
        size_t longest = 0;
        for (const auto& line : lines_)
            longest = std::max(longest, line.buffer.size());
        quietNeeded_ = static_cast<long long>(held + longest) + static_cast<long long>(std::lround(0.1 * fs_));
        // 遅延線の途中から早めの反射を取る。最初の音がプリディレイのすぐ後に届く
        static constexpr double kEarlyMs[kLines] = {3.1, 7.3, 11.3, 13.7, 17.9, 19.7, 23.3, 26.3};
        for (size_t i = 0; i < kLines; ++i)
            earlyAt_[i] = samples(kEarlyMs[i]);
        secondsNow_ = -1.0f;
        reset();
        fresh_ = true;
    }

    void reset()
    {
        std::fill(preDelay_.begin(), preDelay_.end(), 0.0f);
        preDelayAt_ = 0;
        for (auto& line : lines_) {
            std::fill(line.buffer.begin(), line.buffer.end(), 0.0f);
            line.write = 0;
            line.damp = 0.0f;
        }
        for (auto& d : diffuse_) {
            std::fill(d.buffer.begin(), d.buffer.end(), 0.0f);
            d.at = 0;
        }
        low1_ = low2_ = high_ = 0.0;
        gainNow_ = 0.0f;
        feedGain_ = 0.0f;
        quietRun_ = 0;
        if (timeLeft_ > 0) {
            // 長さを移している途中なら行き先へ飛ばす（次に動くときに途中の値が残らないように）
            for (size_t k = 0; k < kLines; ++k) {
                lines_[k].gain = gainTo_[k];
                lines_[k].pole = poleTo_[k];
            }
            outputScale_ = scaleTo_;
            timeLeft_ = 0;
        }
        running_ = false;
    }

    // エンジンがブロックの終わりに全部の残響へ呼ぶ。準備した直後のブロックを過ぎたことを覚える（仕様書 2.143）
    void endBlock() { fresh_ = false; }

    // 今の出口の大きさ（試験用）
    float gainForTest() const { return gainNow_; }

    // 量が 0 のときは計算しない。動かし直すと残響は無音から始まる
    bool running() const { return running_; }

    // 残響の音を outL と outR へ足す。amount は残響の音量（1 で 0 dB）。amount を 0 にすると出口を絞って止める
    void process(const float* inL, const float* inR, float* outL, float* outR, int n, float seconds, float amount, float inputScale = 1.0f)
    {
        process(inL, inR, outL, outR, n, seconds, amount, amount > 0.0f, inputScale);
    }

    // open は新しい音を入れるか（内蔵リバーブの ON/OFF）。OFF（false）にすると入れる音を 10 ms で止めて、鳴っている余韻は
    // 長さのとおりに消えるまで鳴らし、消えきったら止める。止まっていたのが動き出すときは入れる音を 10 ms で上げる（仕様書 2.143）
    void process(const float* inL, const float* inR, float* outL, float* outR, int n, float seconds, float amount, bool open, float inputScale)
    {
        const bool fresh = fresh_;
        fresh_ = false;
        if (!running_ && !(open && amount > 0.0f))
            return;
        if (!running_) {
            // 声の途中でいきなり入れると、その段差が残響の中で回ってプツッと聞こえた（ON の後に 4 kHz より上が声から −40 dB）。
            // 準備した直後のブロック（配信の始まり）は前に音がないので、今までどおりそのまま入れる
            feedGain_ = fresh ? 1.0f : 0.0f;
            gainStep_ = baseGainStep_;
            quietRun_ = 0;
        } else if (amount != amountSeen_) {
            // 強さを動かしたら、どれだけ動かしても 10 ms で移る
            gainStep_ = std::max(1.0e-6f, std::abs(amount - gainNow_)) * baseGainStep_;
        }
        amountSeen_ = amount;
        running_ = true;
        setSeconds(seconds, n);
        const float feedTarget = open ? 1.0f : 0.0f;
        for (int i = 0; i < n; ++i) {
            // 量を動かしても音が飛ばないように絞る
            if (gainNow_ < amount)
                gainNow_ = std::min(amount, gainNow_ + gainStep_);
            else if (gainNow_ > amount)
                gainNow_ = std::max(amount, gainNow_ - gainStep_);
            // 入れる音の ON/OFF（10 ms）
            if (feedGain_ < feedTarget)
                feedGain_ = std::min(feedTarget, feedGain_ + feedStep_);
            else if (feedGain_ > feedTarget)
                feedGain_ = std::max(feedTarget, feedGain_ - feedStep_);
            // 長さを動かしたら、段と段の間をサンプルごとに直線でつなぐ
            if (timeLeft_ > 0) {
                for (size_t k = 0; k < kLines; ++k) {
                    lines_[k].gain += gainInc_[k];
                    lines_[k].pole += poleInc_[k];
                }
                outputScale_ += scaleInc_;
                if (--timeLeft_ == 0) {
                    for (size_t k = 0; k < kLines; ++k) {
                        lines_[k].gain = gainTo_[k];
                        lines_[k].pole = poleTo_[k];
                    }
                    outputScale_ = scaleTo_;
                }
            }

            // 低音と高音を少し削ってから入れる
            double x = 0.5 * (static_cast<double>(inL[i]) + static_cast<double>(inR[i])) * inputScale;
            if (feedGain_ != 1.0f)
                x *= static_cast<double>(feedGain_);
            low1_ += lowCoef_ * (x - low1_);
            x -= low1_;
            low2_ += lowCoef_ * (x - low2_);
            x -= low2_;
            high_ += highCoef_ * (x - high_);
            float feed = static_cast<float>(high_);

            const float delayed = preDelay_[preDelayAt_];
            preDelay_[preDelayAt_] = feed;
            if (++preDelayAt_ == preDelay_.size())
                preDelayAt_ = 0;
            feed = delayed;

            // 破裂音が粒に聞こえないように、入れる前に散らす
            for (auto& d : diffuse_) {
                const float held = d.buffer[d.at];
                const float in = feed + kDiffuseGain * held;
                d.buffer[d.at] = in;
                if (++d.at == d.buffer.size())
                    d.at = 0;
                feed = held - kDiffuseGain * in;
            }

            modPhase_ += modStep_;
            if (modPhase_ >= 2.0 * kPi)
                modPhase_ -= 2.0 * kPi;
            const float modA = static_cast<float>(modDepth_ * (1.0 + std::sin(modPhase_)));
            const float modB = static_cast<float>(modDepth_ * (1.0 + std::cos(modPhase_)));

            float v[kLines];
            for (size_t k = 0; k < kLines; ++k) {
                auto& line = lines_[k];
                float value;
                if (k % 4 == 1 || k % 4 == 2) {
                    // 4 本だけ揺らす。全部を揺らすと音程が揺れて聞こえる
                    const float distance = static_cast<float>(line.length - 1) - (k % 4 == 1 ? modA : modB) * 0.5f;
                    const int whole = static_cast<int>(distance);
                    const float part = distance - static_cast<float>(whole);
                    const float a = line.read(whole);
                    const float b = line.read(whole + 1);
                    value = a + (b - a) * part;
                } else {
                    value = line.read(line.length - 1);
                }
                // 高い音ほど早く減衰する
                line.damp = line.gain * (1.0f - line.pole) * value + line.pole * line.damp;
                v[k] = line.damp;
            }

            // 8 本を混ぜる（直交行列なので、エネルギーは増えも減りもしない）
            float a[kLines];
            for (size_t k = 0; k < kLines; k += 2) {
                a[k] = v[k] + v[k + 1];
                a[k + 1] = v[k] - v[k + 1];
            }
            float b[kLines];
            for (size_t k = 0; k < kLines; k += 4) {
                b[k] = a[k] + a[k + 2];
                b[k + 1] = a[k + 1] + a[k + 3];
                b[k + 2] = a[k] - a[k + 2];
                b[k + 3] = a[k + 1] - a[k + 3];
            }
            for (size_t k = 0; k < 4; ++k) {
                const float sum = (b[k] + b[k + 4]) * kMatrixScale;
                const float diff = (b[k] - b[k + 4]) * kMatrixScale;
                lines_[k].write_(sum + (k % 2 == 0 ? feed : -feed));
                lines_[k + 4].write_(diff + (k % 2 == 0 ? -feed : feed));
            }

            // 左右で違う組み合わせで取り出して広がりを作る
            const float earlyL = early_(0) - early_(2) + early_(4) - early_(6);
            const float earlyR = early_(1) - early_(3) + early_(5) - early_(7);
            const float left = v[0] + v[1] - v[2] + v[3] - v[4] + v[5] + v[6] - v[7] + kEarlyLevel * earlyL;
            const float right = v[0] - v[1] + v[2] + v[3] + v[4] - v[5] + v[6] - v[7] + kEarlyLevel * earlyR;
            outL[i] += left * outputScale_ * gainNow_;
            outR[i] += right * outputScale_ * gainNow_;

            // OFF で入れる音を止めきった後、中身が無音の間を数える
            if (feedGain_ <= 0.0f) {
                float level = std::abs(feed);
                for (size_t k = 0; k < kLines; ++k)
                    level = std::max(level, std::abs(v[k]));
                quietRun_ = level < kQuiet ? quietRun_ + 1 : 0;
            } else {
                quietRun_ = 0;
            }
        }
        // 絞り切ったら計算を止める。OFF の後は余韻が消えきったら止める（仕様書 2.143）
        if (amount <= 0.0f && gainNow_ <= 0.0f)
            reset();
        else if (!open && feedGain_ <= 0.0f && quietRun_ >= quietNeeded_)
            reset();
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    static constexpr size_t kDiffusers = 4;
    static constexpr float kDiffuseGain = 0.6f;
    static constexpr float kMatrixScale = 0.35355339059327373f;   // 1 / √8
    static constexpr float kEarlyLevel = 0.7f;

    struct Line {
        std::vector<float> buffer;
        size_t write = 0;
        int length = 1;
        double seconds = 0.0;
        float gain = 0.0f;
        float pole = 0.0f;
        float damp = 0.0f;

        // distance は 0 が一番新しい
        float read(int distance) const
        {
            const size_t size = buffer.size();
            size_t at = write + size - 1 - static_cast<size_t>(distance);
            if (at >= size)
                at -= size;
            return buffer[at];
        }

        void write_(float value)
        {
            buffer[write] = value;
            if (++write == buffer.size())
                write = 0;
        }
    };

    struct Diffuser {
        std::vector<float> buffer;
        size_t at = 0;
    };

    float early_(size_t line) const { return lines_[line].read(earlyAt_[line]); }

    // process の頭で呼ぶ。行き先は 1 ブロックごとに残りの 25 % ずつ（今までと同じ式）。最初の 1 回はそのまま使い、
    // 2 回目からは、このブロックの n サンプルで直線で移る。段のままだと速く回したときにプツッと鳴った（4 kHz より上が声から −45 dB・仕様書 2.143）
    void setSeconds(float seconds, int n)
    {
        seconds = std::clamp(seconds, kMinSeconds, kMaxSeconds);
        if (seconds == secondsNow_)
            return;
        const bool first = secondsNow_ < 0.0f;
        // 回している間に響きが急に変わらないように少しずつ動かす
        secondsNow_ = first ? seconds : secondsNow_ + (seconds - secondsNow_) * 0.25f;
        if (std::abs(secondsNow_ - seconds) < 0.002f)
            secondsNow_ = seconds;
        const double t = secondsNow_;
        const double alpha = voicing_.highDecay;
        for (size_t k = 0; k < kLines; ++k) {
            // 残響の長さ（60 dB 減衰するまで）と遅延線の長さから、1 周で下げる量を決める
            const double gainDb = -60.0 * lines_[k].seconds / t;
            gainTo_[k] = static_cast<float>(std::pow(10.0, gainDb / 20.0));
            poleTo_[k] = static_cast<float>(dampingPole(std::log(10.0) / 4.0 * (gainDb / 20.0) * (1.0 - 1.0 / (alpha * alpha))));
        }
        // 長さを変えても音量が大きく変わらないように、エネルギーの半分だけ補う
        scaleTo_ = static_cast<float>(kOutputLevel * std::pow(kReferenceSeconds / t, 0.25));
        if (first || n <= 1) {
            for (size_t k = 0; k < kLines; ++k) {
                lines_[k].gain = gainTo_[k];
                lines_[k].pole = poleTo_[k];
            }
            outputScale_ = scaleTo_;
            timeLeft_ = 0;
            return;
        }
        const float steps = static_cast<float>(n);
        for (size_t k = 0; k < kLines; ++k) {
            gainInc_[k] = (gainTo_[k] - lines_[k].gain) / steps;
            poleInc_[k] = (poleTo_[k] - lines_[k].pole) / steps;
        }
        scaleInc_ = (scaleTo_ - outputScale_) / steps;
        timeLeft_ = n;
    }

    // 高音を早く減らす 1 次の低域通過の係数。jot は Jot の式の値で、1 周で下げる量が小さいときの近似。
    // 小さいときは 2 kHz で 1 周に −jot(1 − cos ω) だけ下げる。短い残響では jot が 1 を超え、前は 0.95 で止めていたので、
    // 長い遅延線が約 380 Hz の低域通過になり、つまみより短く暗くなっていた（つまみ 0.5 秒で 1 kHz の残響が 0.32 秒。2026-11-08 の検査 4-1）。
    // 大きいときは 2 kHz での下げ方が近似と同じになる係数を求める。承認した 1.5 秒の音（jot は最大 0.443）を変えないように、
    // 0.45 から 0.9 の間でなめらかに移す
    double dampingPole(double jot) const
    {
        // 承認した音は 48 kHz。ほかのレートでは、同じ周波数で同じだけ下がる係数にする。
        // 係数のままだと高音の残りがレートで変わり、8 kHz の残響が 48 kHz の 0.72 秒に対して 96 kHz で 1.11 秒・192 kHz で 1.37 秒になった（0.31・B11）
        const double at48 = dampingPoleAt48(jot);
        if (fs_ == 48000.0 || at48 <= 0.0)
            return at48;
        const double target = poleLoss(at48, std::cos(2.0 * kPi * kMatchHz / 48000.0));
        return poleForLoss(target, std::cos(2.0 * kPi * kMatchHz / fs_));
    }

    // 2 kHz で 1 周に下げる量（対数）
    static double poleLoss(double p, double c) { return std::log((1.0 - p) / std::sqrt(1.0 - 2.0 * p * c + p * p)); }

    static double poleForLoss(double target, double c)
    {
        double lo = 0.0, hi = 0.9999;
        for (int i = 0; i < 40; ++i) {
            const double mid = 0.5 * (lo + hi);
            if (poleLoss(mid, c) > target)
                lo = mid;
            else
                hi = mid;
        }
        return 0.5 * (lo + hi);
    }

    static double dampingPoleAt48(double jot)
    {
        jot = std::max(jot, 0.0);
        constexpr double kFrom = 0.45, kTo = 0.9;
        if (jot <= kFrom)
            return jot;
        const double c = std::cos(2.0 * kPi * kMatchHz / 48000.0);
        const double matched = poleForLoss(-jot * (1.0 - c), c);
        const double x = std::min((jot - kFrom) / (kTo - kFrom), 1.0);
        const double s = x * x * (3.0 - 2.0 * x);
        return jot + (matched - jot) * s;
    }

    static constexpr double kMatchHz = 2000.0;

    static constexpr double kReferenceSeconds = 1.5;
    static constexpr double kOutputLevel = 0.17;

    double fs_ = 48000.0;
    Voicing voicing_;
    std::vector<float> preDelay_;
    size_t preDelayAt_ = 0;
    std::array<Line, kLines> lines_;
    std::array<Diffuser, kDiffusers> diffuse_;
    std::array<int, kLines> earlyAt_{};
    double low1_ = 0.0, low2_ = 0.0, high_ = 0.0;
    double lowCoef_ = 0.0, highCoef_ = 0.0;
    double modPhase_ = 0.0, modStep_ = 0.0, modDepth_ = 0.0;
    float gainNow_ = 0.0f, gainStep_ = 0.0f, baseGainStep_ = 0.0f;
    float amountSeen_ = -1.0f;
    float secondsNow_ = -1.0f;
    float outputScale_ = 0.0f;
    bool running_ = false;
    // 仕様書 2.143：入れる音の ON/OFF・OFF の後に止める目安・長さの段の間をつなぐ値
    static constexpr double kFeedFadeMs = 10.0;
    static constexpr float kQuiet = 1.0e-8f;   // これより小さい音は無音とみなす（−160 dBFS）
    float feedGain_ = 0.0f, feedStep_ = 0.0f;
    long long quietRun_ = 0, quietNeeded_ = 0;
    bool fresh_ = true;
    int timeLeft_ = 0;
    std::array<float, kLines> gainTo_{}, poleTo_{}, gainInc_{}, poleInc_{};
    float scaleTo_ = 0.0f, scaleInc_ = 0.0f;
};

} // namespace unleashing
