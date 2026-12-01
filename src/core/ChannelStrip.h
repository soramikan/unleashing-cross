// 入力の列の簡易チャンネルストリップ（仕様書 5.9）。ハイパス → エキスパンダー → ディエッサー → 光学式コンプ → ゲイン。
// どれも遅延 0。音のスレッドから呼ぶ。prepare の後はメモリを確保せず、ロックも取らない。
// エキスパンダーとディエッサーは Stream Expander と Stream De-Esser と同じ計算で、固定の値だけを決めて使う。
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

#include "Common.h"
#include "strip/DeEsserCore.h"
#include "strip/ExpanderCore.h"

namespace unleashing {

// 内蔵リバーブの強さの初期値（仕様書 2.97・2026-11-15 ゆるいこ「内蔵リバーブの強さの初期値を60に」）。
// 初めて起動したとき・列を足したとき・前の版の保存に値がないときに使う。ON/OFF の最初は OFF なので、入れるまで音は変わらない。
// 下の StripParams の 0 は音の部品だけの試験のためのもので、本体では MixerController がこの値に置き換える
constexpr float kReverbStartAmount = 0.6f;

// 画面のスレッドから変えてよい値
struct StripParams {
    std::atomic<bool> on{false};
    std::atomic<float> highPassHz{80.0f};           // 0〜150 Hz。0 で通さない
    std::atomic<float> expanderRatio{2.1f};         // 1〜20。1 で何もしない
    std::atomic<float> compReduction{0.0f};         // ピークリダクション 0〜100。0 で何もしない
    std::atomic<float> compGainDb{0.0f};            // ゲイン 0〜30 dB
    std::atomic<float> deEssThresholdDb{-20.0f};    // −60〜0 dB。下げるほど強く効く
    // 部分ごとの「使う」（仕様書 5.9・v0.25）。外した部分だけ素通しにする。上の ON/OFF が全体のスイッチ
    std::atomic<bool> highPassOn{true};
    std::atomic<bool> expanderOn{true};
    std::atomic<bool> compOn{true};
    std::atomic<bool> gainOn{true};
    std::atomic<bool> deEssOn{true};
    // 内蔵リバーブ（仕様書 5.11）。上の ON/OFF とは別に効く
    std::atomic<float> reverbAmount{0.0f};          // バーの位置 0〜1。0 で出ない
    std::atomic<float> reverbSeconds{1.5f};         // 長さ 0.5〜3 秒
    std::atomic<bool> reverbOn{true};               // 内蔵リバーブの ON/OFF。列を足すときは OFF にする
    std::atomic<bool> limiterOn{false};             // 列の内蔵リミッター（仕様書 5.12）
};

// 18 dB/オクターブのハイパス（1 次と Q 1 の 2 次の組み合わせ。バターワース 3 次）
class HighPass18 {
public:
    void prepare(double fs)
    {
        fs_ = fs;
        smoothCoef_ = 0.02 * fs;
        // レートが変わったら作り直す。残すと前のレートの係数のままで、80 Hz が 96 kHz で 160 Hz になった（0.31・A6）
        active_ = false;
        reset();
    }

    void reset()
    {
        for (auto& s : state_)
            s = {};
        current_ = -1.0;
        twinState_ = true;
    }

    void setTwinAllowedForTest(bool allowed) { twinAllowed_ = allowed; }

    void process(float* const* io, int n, double wantedHz)
    {
        if (current_ < 0.0)
            current_ = wantedHz;
        // 回している間も音が飛ばないように、ブロックごとに少しずつ動かす
        current_ += (wantedHz - current_) * std::min(1.0, static_cast<double>(n) / smoothCoef_);
        if (std::abs(current_ - wantedHz) < 0.01)
            current_ = wantedHz;
        if (current_ < 1.0) {
            active_ = false;
            return;
        }
        if (!active_ || current_ != designed_)
            design(current_);
        // モノのマイクは左右が同じ。状態も同じ間は左だけ計算して写す。音は 1 ビットも変わらない（0.31）
        const bool twin = twinState_ && twinAllowed_ && std::memcmp(io[0], io[1], static_cast<size_t>(n) * sizeof(float)) == 0;
        if (twinState_ && !twin) {
            state_[1] = state_[0];
            twinState_ = false;
        }
        for (int c = 0; c < (twin ? 1 : 2); ++c) {
            auto& s = state_[static_cast<size_t>(c)];
            float* x = io[c];
            for (int i = 0; i < n; ++i) {
                const double in = x[i];
                const double a = b1_ * (in - s.x1) - a1_ * s.y1;
                s.x1 = in;
                s.y1 = a;
                const double out = b0_ * a + s.z1;
                s.z1 = b1b_ * a - a1b_ * out + s.z2;
                s.z2 = b0_ * a - a2b_ * out;
                x[i] = static_cast<float>(out);
            }
        }
        if (twin)
            std::copy_n(io[0], n, io[1]);
    }

private:
    bool twinState_ = true;
    bool twinAllowed_ = true;

    struct Channel {
        double x1 = 0.0, y1 = 0.0, z1 = 0.0, z2 = 0.0;
    };

    void design(double hz)
    {
        designed_ = hz;
        active_ = true;
        const double top = std::min(hz, 0.45 * fs_);
        const double k = std::tan(3.14159265358979323846 * top / fs_);
        // 1 次
        const double one = 1.0 / (1.0 + k);
        b1_ = one;
        a1_ = (k - 1.0) * one;
        // Q 1 の 2 次
        const double q = 1.0;
        const double norm = 1.0 / (1.0 + k / q + k * k);
        b0_ = norm;
        b1b_ = -2.0 * norm;
        a1b_ = 2.0 * (k * k - 1.0) * norm;
        a2b_ = (1.0 - k / q + k * k) * norm;
    }

    double fs_ = 48000.0;
    double smoothCoef_ = 960.0;
    double current_ = -1.0;
    double designed_ = -1.0;
    bool active_ = false;
    double b1_ = 1.0, a1_ = 0.0, b0_ = 1.0, b1b_ = 0.0, a1b_ = 0.0, a2b_ = 0.0;
    Channel state_[2];
};

// 光学式のコンプ。つまみはピークリダクションとゲインだけ。比は 3:1 くらいで固定で、膝はなだらかにする。
// 戻り方が音の長さで変わるのが光学式の特徴で、短い音はすぐ戻り、長く掛かったあとは半分だけ速く戻って残りはゆっくり戻る
class OpticalComp {
public:
    static constexpr double kRatio = 3.0;
    static constexpr double kKneeDb = 6.0;
    static constexpr double kAttackMs = 10.0;
    static constexpr double kFastReleaseMs = 60.0;
    static constexpr double kMemoryUpSeconds = 1.5;
    static constexpr double kMemoryDownSeconds = 3.0;
    static constexpr double kDbPerReduction = 0.6;   // ピークリダクション 100 でしきい値 −60 dBFS

    void prepare(double fs)
    {
        const auto coef = [fs](double seconds) { return 1.0 - std::exp(-1.0 / (seconds * fs)); };
        peakUp_ = coef(0.0005);
        peakDown_ = coef(0.020);
        attack_ = coef(kAttackMs * 0.001);
        fastRelease_ = coef(kFastReleaseMs * 0.001);
        memoryUp_ = coef(kMemoryUpSeconds);
        memoryDown_ = coef(kMemoryDownSeconds);
        makeUp_.prepare(fs, 10.0);
        reduceMix_.prepare(fs, 10.0);
        reset();
    }

    void reset()
    {
        peak_ = 0.0;
        fast_ = 0.0;
        memory_ = 0.0;
        reductionDb_ = 0.0;
        makeUp_.reset(lastMakeUp_);
        reduceMix_.reset(lastReduce_ ? 1.0f : 0.0f);
    }

    // 「使う」とゲインの今の値から始める。OFF の間に下げたゲインを前の値から 10 ms で寄せると、
    // 入り始めと重なって声が一瞬 +13 dB ほど膨らんだ（v0.34 の検査 1 回目）
    void reset(bool reduce, float gainDb)
    {
        lastReduce_ = reduce;
        lastMakeUp_ = static_cast<float>(std::pow(10.0, static_cast<double>(gainDb) / 20.0));
        reset();
    }

    // 今の下げ幅（dB）。試験で使う
    double reductionDb() const { return reductionDb_; }

    // reduce が false なら下げるのをやめる（ゲインは残る）。下げ幅を 10 ms で 0 へ寄せるので、戻りのリリースを待たずに切れる
    void process(float* const* io, int n, float reduction, float gainDb, bool reduce = true)
    {
        lastMakeUp_ = static_cast<float>(std::pow(10.0, static_cast<double>(gainDb) / 20.0));
        makeUp_.setTarget(lastMakeUp_);
        lastReduce_ = reduce;
        reduceMix_.setTarget(reduce ? 1.0f : 0.0f);
        if (!reduce && reduceMix_.isSilent()) {
            // 切っている間は下げ幅を持ち越さない。入れ直したら 0 から掛かり始める
            peak_ = 0.0;
            fast_ = 0.0;
            memory_ = 0.0;
            reductionDb_ = 0.0;
            reduction = 0.0f;
        }
        const bool working = reduction > 0.0f || fast_ > 0.0 || memory_ > 0.0;
        if (!working && makeUp_.current() == 1.0f && makeUp_.target() == 1.0f) {
            peak_ = 0.0;
            reductionDb_ = 0.0;
            return;   // 何もしないときは音を 1 ビットも変えない
        }
        const double thresholdDb = -kDbPerReduction * static_cast<double>(reduction);
        const double slope = 1.0 - 1.0 / kRatio;
        // ピークがしきい値より膝の半分（3 dB）以上小さい間は下げ幅の目標が 0。対数を計算しなくても同じ値になる。
        // 境目は 1e-9 だけ内側に取るので、計算の誤差で答えが変わることはない（最適化・2026-11-12）
        const double quietPeak = reduction > 0.0f ? std::pow(10.0, (thresholdDb - kKneeDb * 0.5) / 20.0) * (1.0 - 1.0e-9) : 0.0;
        float* l = io[0];
        float* r = io[1];
        for (int i = 0; i < n; ++i) {
            double g = 1.0;
            if (working) {
                const double x = std::max(std::abs(static_cast<double>(l[i])), std::abs(static_cast<double>(r[i])));
                peak_ += (x - peak_) * (x > peak_ ? peakUp_ : peakDown_);
                double target = 0.0;
                if (reduction > 0.0f && peak_ >= quietPeak) {
                    const double over = 20.0 * std::log10(std::max(peak_, 1.0e-6)) - thresholdDb;
                    if (over >= kKneeDb * 0.5)
                        target = over * slope;
                    else if (over > -kKneeDb * 0.5)
                        target = (over + kKneeDb * 0.5) * (over + kKneeDb * 0.5) / (2.0 * kKneeDb) * slope;
                }
                fast_ += (target - fast_) * (target > fast_ ? attack_ : fastRelease_);
                memory_ += (target - memory_) * (target > memory_ ? memoryUp_ : memoryDown_);
                if (fast_ < 1.0e-5)
                    fast_ = 0.0;
                if (memory_ < 1.0e-5)
                    memory_ = 0.0;
                reductionDb_ = 0.5 * fast_ + 0.5 * std::max(fast_, memory_);
                const double applied = reductionDb_ * static_cast<double>(reduceMix_.next());
                if (applied > 0.0)
                    g = std::pow(10.0, -applied / 20.0);
            }
            const double total = g * static_cast<double>(makeUp_.next());
            l[i] = static_cast<float>(static_cast<double>(l[i]) * total);
            r[i] = static_cast<float>(static_cast<double>(r[i]) * total);
        }
    }

private:
    double peakUp_ = 0.0, peakDown_ = 0.0, attack_ = 0.0, fastRelease_ = 0.0, memoryUp_ = 0.0, memoryDown_ = 0.0;
    double peak_ = 0.0, fast_ = 0.0, memory_ = 0.0, reductionDb_ = 0.0;
    float lastMakeUp_ = 1.0f;
    bool lastReduce_ = true;
    GainRamp makeUp_;
    GainRamp reduceMix_;   // 下げ幅に掛ける 0〜1。「使う」を外すと 0 へ
};

class ChannelStrip {
public:
    static constexpr double kExpanderThresholdDb = -50.0;
    static constexpr double kExpanderAttackMs = 1.0;
    static constexpr double kExpanderReleaseMs = 100.0;
    static constexpr double kDeEssRangeDb = -12.0;
    static constexpr double kSwitchMs = 10.0;

    void prepare(double sampleRate, int maxBlock)
    {
        dry_.prepare(maxBlock);
        partDry_.prepare(maxBlock);
        highPass_.prepare(sampleRate);
        expander_.prepare(sampleRate);
        deEsser_.prepare(sampleRate);
        comp_.prepare(sampleRate);
        mix_.prepare(sampleRate, kSwitchMs);
        mix_.reset(0.0f);
        for (auto& m : partMix_) {
            m.prepare(sampleRate, kSwitchMs);
            m.reset(1.0f);
        }
        lastRatio_ = -1.0f;
        lastThreshold_ = 1000.0f;
    }

    const OpticalComp& comp() const { return comp_; }

    void setTwinAllowedForTest(bool allowed)
    {
        highPass_.setTwinAllowedForTest(allowed);
        deEsser_.setTwinAllowedForTest(allowed);
    }

    // しばらく音を通さなかった。次に通すときに前の状態から始めない
    void forget() { mix_.reset(0.0f); }

    void process(float* const* io, int n, const StripParams& p)
    {
        const bool on = p.on.load(std::memory_order_relaxed);
        if (on && mix_.isSilent())
            restart(p);
        mix_.setTarget(on ? 1.0f : 0.0f);
        if (!on && mix_.isSilent())
            return;   // OFF は音を 1 ビットも変えず、負荷も増やさない
        const bool fading = mix_.current() != 1.0f || mix_.target() != 1.0f;
        if (fading)
            dry_.copyFrom(io, n);

        const double hz = static_cast<double>(p.highPassHz.load(std::memory_order_relaxed));
        runPart(kHighPass, p.highPassOn.load(std::memory_order_relaxed), io, n, [&] { highPass_.process(io, n, hz); }, [&] { highPass_.reset(); });

        const float ratio = p.expanderRatio.load(std::memory_order_relaxed);
        // 比率 1 にして外している間は前の比率のまま回す。1 を渡すとエキスパンダーが 1 ms で開いてしまい、クロスフェードより速く戻った
        if (ratio != lastRatio_ && ratio > 1.0f) {
            lastRatio_ = ratio;
            se::PlainParams e;
            e.thresholdDb = kExpanderThresholdDb;
            e.ratio = static_cast<double>(ratio);
            e.attackMs = kExpanderAttackMs;
            e.releaseMs = kExpanderReleaseMs;
            expander_.setParams(e);
        }
        // 比率 1 は OFF と同じ。いつものクロスフェードで外して、1 より上へ戻したら新しく始める。
        // 前は 1 にした瞬間に絞りが一度に戻り、戻すと古い状態から始まった（2026-11-08 の検査 2-4）
        runPart(kExpander, p.expanderOn.load(std::memory_order_relaxed) && ratio > 1.0f, io, n, [&] {
            expander_.process(io[0], static_cast<const float*>(io[1]), io[0], io[1], n);
        }, [&] { expander_.reset(); });

        const float threshold = p.deEssThresholdDb.load(std::memory_order_relaxed);
        if (threshold != lastThreshold_) {
            lastThreshold_ = threshold;
            sd::PlainParams d;
            d.thresholdDb = static_cast<double>(threshold);
            d.rangeDb = kDeEssRangeDb;
            deEsser_.setParams(d);
        }
        runPart(kDeEsser, p.deEssOn.load(std::memory_order_relaxed), io, n, [&] { deEsser_.process(io[0], static_cast<const float*>(io[1]), io[0], io[1], n); }, [&] { deEsser_.reset(); });

        // コンプとゲインは同じ部品の中で別々に切る。ゲインを外すと 0 dB へ 10 ms で戻る
        const float gainDb = p.gainOn.load(std::memory_order_relaxed) ? p.compGainDb.load(std::memory_order_relaxed) : 0.0f;
        comp_.process(io, n, p.compReduction.load(std::memory_order_relaxed), gainDb, p.compOn.load(std::memory_order_relaxed));

        if (fading) {
            for (int i = 0; i < n; ++i) {
                const float m = mix_.next();
                io[0][i] = dry_.data()[0][i] + (io[0][i] - dry_.data()[0][i]) * m;
                io[1][i] = dry_.data()[1][i] + (io[1][i] - dry_.data()[1][i]) * m;
            }
        }
    }

private:
    enum Part { kHighPass = 0, kExpander, kDeEsser, kPartCount };

    // 1 つの部分を「使う」に合わせて通す。外したら 10 ms で素通しへ寄せ、寄せ終わったら計算しない。
    // 入れ直すときは、前の音が残らないように中を空にしてから始める
    template <typename Run, typename Reset>
    void runPart(int part, bool use, float* const* io, int n, Run&& run, Reset&& resetPart)
    {
        auto& m = partMix_[static_cast<size_t>(part)];
        if (use && m.isSilent())
            resetPart();
        m.setTarget(use ? 1.0f : 0.0f);
        if (!use && m.isSilent())
            return;
        if (m.current() == 1.0f && m.target() == 1.0f) {
            run();
            return;
        }
        partDry_.copyFrom(io, n);
        run();
        const float* const* dry = partDry_.data();
        for (int i = 0; i < n; ++i) {
            const float k = m.next();
            io[0][i] = dry[0][i] + (io[0][i] - dry[0][i]) * k;
            io[1][i] = dry[1][i] + (io[1][i] - dry[1][i]) * k;
        }
    }

    // OFF の間は動かしていないので、前の音が残らないようにしてから始める。部分の「使う」は今の値から始める
    void restart(const StripParams& p)
    {
        highPass_.reset();
        expander_.reset();
        // ディエッサーのしきい値も今の値から始める。OFF の間に変えると、前のしきい値から 10 ms ほどで寄っていった（v0.34 の検査 2 回目）
        {
            const float threshold = p.deEssThresholdDb.load(std::memory_order_relaxed);
            sd::PlainParams d;
            d.thresholdDb = static_cast<double>(threshold);
            d.rangeDb = kDeEssRangeDb;
            deEsser_.setParams(d);
            lastThreshold_ = threshold;
        }
        deEsser_.reset();
        comp_.reset(p.compOn.load(std::memory_order_relaxed), p.gainOn.load(std::memory_order_relaxed) ? p.compGainDb.load(std::memory_order_relaxed) : 0.0f);
        partMix_[kHighPass].reset(p.highPassOn.load(std::memory_order_relaxed) ? 1.0f : 0.0f);
        partMix_[kExpander].reset(p.expanderOn.load(std::memory_order_relaxed) && p.expanderRatio.load(std::memory_order_relaxed) > 1.0f ? 1.0f : 0.0f);
        partMix_[kDeEsser].reset(p.deEssOn.load(std::memory_order_relaxed) ? 1.0f : 0.0f);
        lastRatio_ = -1.0f;
    }

    StereoBuffer dry_, partDry_;
    std::array<GainRamp, kPartCount> partMix_;
    HighPass18 highPass_;
    se::ExpanderCore expander_;
    sd::DeEsserCore deEsser_;
    OpticalComp comp_;
    GainRamp mix_;
    float lastRatio_ = -1.0f;
    float lastThreshold_ = 1000.0f;
};

} // namespace unleashing
