// Stream De-Esser - zero-latency full-band de-esser core (spec chapter 6). No SDK dependency.
//
//   C  = detector amount (scales with the input level)
//   K  = 10^(-Threshold/20) * C
//   m  = K / (1 + K)
//   g  = 1 - m * (1 - 10^(Range/20))
//   gw = g^(1 - M)                the part that lowers every band together
//   gs = g^(M * a)                the part that only lowers the highs
//   y  = gw * (x - (1 - gs) * hp(x))    hp: first-order high-pass
//
// While g = 1 the output is exactly the input, so vowels pass untouched. The output for sample n
// depends only on the input up to and including sample n: there is no delay.
#pragma once

#include <cmath>
#include <cstring>
#include <complex>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace sd {

struct PlainParams
{
    double thresholdDb {-20.0};
    double rangeDb {-12.0};
    bool monitor {false};
    bool bypass {false};
};

class DeEsserCore
{
public:
    // Detector constants (spec 6.1 / 6.2). Fixed to the sound approved by ear on 2026-11-04.
    static constexpr double kHighLoHz = 4500.0, kHighHiHz = 14000.0;
    static constexpr double kLowLoHz = 200.0, kLowHiHz = 2500.0;
    static constexpr double kAverageMs = 0.1667;
    static constexpr double kHighAttackMs = 0.4126, kHighReleaseMs = 1.3718;
    static constexpr double kLowAttackMs = 0.6337, kLowReleaseMs = 2.3790;
    static constexpr double kAmountAttackMs = 0.9838, kAmountReleaseMs = 5.0136;
    static constexpr double kRatioStartDb = 4.2286, kRatioWidthDb = 6.6843;
    static constexpr double kAmountDb = 6.3819;
    static constexpr double kRatioEps = 1e-9;
    // Narrow peaks count too (spec 6.2): a sharp s has little energy in total but a high peak
    static constexpr int kPeakBands = 6;
    static constexpr double kPeakBoost = 2.0;
    // Where the effect goes (spec 6.3): the voice's band gets 60 % of g in dB, the very top 180 %.
    // Fixed, there is no knob for it.
    static constexpr double kSplit = 0.4;
    static constexpr double kShelfShare = 3.0;
    static constexpr double kShelfHz = 3463.7;
    static constexpr double kParamSmoothMs = 10.0;
    static constexpr double kSwitchFadeMs = 5.0;
    // After an abrupt stop the gain takes up to 77 ms to come back to -0.01 dB (0 dBFS, Threshold -60, Range -48)
    static constexpr double kTailMs = 100.0;
    static constexpr double kMaxValidInput = 1000.0; // anything beyond +60 dBFS is a broken input
    static constexpr int kMaxAverageSamples = 64;    // 0.1667 ms at 384 kHz

    // The sample rate used for coefficients: broken values fall back to 48 kHz, the rest is clamped
    static double usableRate(double fs) noexcept
    {
        if (!(fs == fs) || fs <= 0.0 || fs > 1e300)
            return 48000.0;
        return fs < 8000.0 ? 8000.0 : (fs > 384000.0 ? 384000.0 : fs);
    }

    void prepare(double sampleRate) noexcept
    {
        const double fs = usableRate(sampleRate);
        fs_ = fs;
        for (Channel& c : channel_)
            c.prepare(fs);
        const double w = std::tan(kPi * (kShelfHz < 0.45 * fs ? kShelfHz : 0.45 * fs) / fs);
        shelfB0_ = 1.0 / (1.0 + w);
        shelfA1_ = (w - 1.0) / (w + 1.0);
        amount_.setTimes(fs, kAmountAttackMs, kAmountReleaseMs);
        amountGain_ = std::pow(10.0, kAmountDb / 20.0);
        paramCoef_ = std::exp(-1.0 / (fs * kParamSmoothMs * 1e-3));
        fadeStep_ = 1.0 / (fs * kSwitchFadeMs * 1e-3);
        reset();
    }

    void setParams(const PlainParams& p) noexcept
    {
        target_ = p;
    }

    // Everything back to a new instance; smoothed values jump to their targets
    void reset() noexcept
    {
        resetDetection();
        thresholdDb_ = target_.thresholdDb;
        rangeDb_ = target_.rangeDb;
        thresholdGain_ = std::pow(10.0, -thresholdDb_ / 20.0);
        floorGain_ = std::pow(10.0, rangeDb_ / 20.0);
        monitorMix_ = target_.monitor ? 1.0 : 0.0;
        bypassMix_ = target_.bypass ? 1.0 : 0.0;
    }

    void resetDetection() noexcept
    {
        for (Channel& c : channel_)
            c.reset();
        for (Shelf& s : shelf_)
            s = Shelf {};
        amount_.value = 0.0;
        twinState_ = true;
    }

    void setTwinAllowedForTest(bool allowed) noexcept { twinAllowed_ = allowed; }

    // inR / outR are null for mono. Input and output may be the same buffer.
    template <typename T>
    void process(const T* inL, const T* inR, T* outL, T* outR, int numSamples) noexcept
    {
        const bool stereo = inR != nullptr;
        // Left and right are identical for a mono mic. While the input and the state are the same on both
        // sides the right side gives the same bits, so only the left is computed
        bool twin = false;
        if (stereo)
        {
            twin = twinState_ && twinAllowed_ && std::memcmp(inL, inR, static_cast<size_t>(numSamples) * sizeof(T)) == 0;
            if (twinState_ && !twin)
            {
                channel_[1] = channel_[0];
                shelf_[1] = shelf_[0];
                twinState_ = false;
            }
        }
        else
        {
            twinState_ = false;
        }
        const bool both = stereo && !twin;
        for (int i = 0; i < numSamples; ++i)
        {
            const double xL = usable(static_cast<double>(inL[i]));
            const double xR = both ? usable(static_cast<double>(inR[i])) : 0.0;

            double raw = channel_[0].tick(xL);
            if (both)
            {
                const double rawR = channel_[1].tick(xR);
                if (rawR > raw)
                    raw = rawR;
            }
            amount_.tick(raw);
            advanceParams();

            const double k = thresholdGain_ * amountGain_ * amount_.value;
            const double m = k / (1.0 + k);
            const double g = 1.0 - m * (1.0 - floorGain_);

            // g = 1 has to give exactly 1 for both: that is what makes the idle path bit-exact
            double wide = 1.0, shelf = 1.0;
            if (g < 1.0)
            {
                const double logG = std::log(g);
                wide = std::exp((1.0 - kSplit) * logG);
                shelf = std::exp(kSplit * kShelfShare * logG);
            }

            // The plug-in's meter (what happens at 8 kHz) is not shown in the mixer, so it is not computed (optimization, 2026-11-12)

            outL[i] = static_cast<T>(mixOutput(xL, shelf_[0].tick(xL, shelfB0_, shelfA1_), wide, shelf));
            if (twin)
            {
                if (outR)
                    outR[i] = outL[i];
            }
            else if (stereo)
            {
                const double out = mixOutput(xR, shelf_[1].tick(xR, shelfB0_, shelfA1_), wide, shelf);
                if (outR)
                    outR[i] = static_cast<T>(out);
            }
        }
    }

private:
    static constexpr double kPi = 3.14159265358979323846;

    static double usable(double x) noexcept
    {
        // written so that NaN also ends up here
        return (x >= -kMaxValidInput && x <= kMaxValidInput) ? x : 0.0;
    }

    // First-order high-pass of the audio path. It only reaches the output while g < 1.
    struct Shelf
    {
        double lastIn {0.0}, lastOut {0.0};

        double tick(double x, double b0, double a1) noexcept
        {
            const double y = b0 * (x - lastIn) - a1 * lastOut;
            lastIn = x;
            lastOut = y;
            return y;
        }
    };

    // Monitor: what is taken away instead of what is left. Bypass: exactly the input.
    double mixOutput(double x, double high, double wide, double shelf) const noexcept
    {
        const double y = wide * (x - (1.0 - shelf) * high);
        const double heard = y + monitorMix_ * (x - 2.0 * y);
        return (1.0 - bypassMix_) * heard + bypassMix_ * x;
    }

    struct Section
    {
        double b0 {1.0}, a1 {0.0}, a2 {0.0}, z1 {0.0}, z2 {0.0};

        double tick(double x) noexcept
        {
            // transposed direct form II with b1 = 0 and b2 = -b0
            const double y = b0 * x + z1;
            z1 = z2 - a1 * y;
            z2 = -b0 * x - a2 * y;
            return y;
        }
    };

    // Butterworth, 2nd order band-pass through the bilinear transform with pre-warping (4 poles)
    struct BandPass
    {
        Section section[2];

        void design(double fs, double lo, double hi) noexcept
        {
            using C = std::complex<double>;
            const double fs2 = 2.0 * fs;
            const double w1 = fs2 * std::tan(kPi * lo / fs);
            const double w2 = fs2 * std::tan(kPi * hi / fs);
            const double bw = w2 - w1;
            const double half = std::sqrt(0.5);
            const C a = C(-half, half) * (bw * 0.5);
            const C d = std::sqrt(a * a - C(w1 * w2, 0.0));
            const C poles[2] = {a + d, a - d};
            C denom(1.0, 0.0);
            for (const C& p : poles)
                denom *= (fs2 - p) * (fs2 - std::conj(p));
            const double gain = bw * bw * fs2 * fs2 / denom.real();
            for (int i = 0; i < 2; ++i)
            {
                const C z = (fs2 + poles[i]) / (fs2 - poles[i]);
                section[i].a1 = -2.0 * z.real();
                section[i].a2 = std::norm(z);
                section[i].b0 = i == 0 ? gain : 1.0;
            }
            reset();
        }

        void reset() noexcept
        {
            for (Section& s : section)
                s.z1 = s.z2 = 0.0;
        }

        double tick(double x) noexcept { return section[1].tick(section[0].tick(x)); }
    };

    struct Envelope
    {
        double attack {0.0}, release {0.0}, value {0.0};

        void setTimes(double fs, double attackMs, double releaseMs) noexcept
        {
            attack = std::exp(-1.0 / (fs * attackMs * 1e-3));
            release = std::exp(-1.0 / (fs * releaseMs * 1e-3));
        }

        void tick(double v) noexcept { value = (v > value ? attack : release) * (value - v) + v; }
    };

    // Everything that runs per channel, up to the raw detector amount (spec 6.1 / 6.2).
    // The band-passes, moving averages and envelopes of all bands sit side by side (lane 0: the high band,
    // lane 1: the low band, then the narrow peaks) and run two lanes at a time. Each lane does exactly the
    // operations of one band alone, in the same order, so the result is bit-identical (optimization, 2026-11-12).
    // The moving average of the power restarts from a clean total every window so that rounding errors
    // do not build up over hours. All averages have the same length and are reset together.
    static constexpr int kLanes = 2 + kPeakBands;
    static_assert(kLanes % 2 == 0, "two lanes per step");

    struct Channel
    {
        // two sections per band: transposed direct form II with b1 = 0 and b2 = -b0
        alignas(16) double b0[2][kLanes] {}, negB0[2][kLanes] {}, a1[2][kLanes] {}, a2[2][kLanes] {};
        alignas(16) double z1[2][kLanes] {}, z2[2][kLanes] {};
        alignas(16) double attack[kLanes] {}, release[kLanes] {}, env[kLanes] {};
        alignas(16) double sum[kLanes] {}, fresh[kLanes] {};
        alignas(16) double buffer[kMaxAverageSamples][kLanes] {};
        int length {1}, position {0};
        double ratioStart {1.0}, ratioFull {1.0};

        static void designInside(BandPass& band, double fs, double lo, double hi) noexcept
        {
            // only a band that does not fit under the top edge at a low sample rate is moved
            const double top = 0.45 * fs;
            if (hi <= top)
                band.design(fs, lo, hi);
            else
                band.design(fs, lo < 0.5 * top ? lo : 0.5 * top, top);
        }

        void setLane(int lane, const BandPass& band, double fs, double attackMs, double releaseMs) noexcept
        {
            for (int s = 0; s < 2; ++s)
            {
                b0[s][lane] = band.section[s].b0;
                negB0[s][lane] = -band.section[s].b0;
                a1[s][lane] = band.section[s].a1;
                a2[s][lane] = band.section[s].a2;
            }
            Envelope e;
            e.setTimes(fs, attackMs, releaseMs);
            attack[lane] = e.attack;
            release[lane] = e.release;
        }

        void prepare(double fs) noexcept
        {
            BandPass band;
            designInside(band, fs, kHighLoHz, kHighHiHz);
            setLane(0, band, fs, kHighAttackMs, kHighReleaseMs);
            designInside(band, fs, kLowLoHz, kLowHiHz);
            setLane(1, band, fs, kLowAttackMs, kLowReleaseMs);
            int n = static_cast<int>(std::lround(kAverageMs * 1e-3 * fs));
            n = n < 1 ? 1 : (n > kMaxAverageSamples ? kMaxAverageSamples : n);
            length = n;
            // equal steps on a log scale across the high band
            const double step = std::pow(kHighHiHz / kHighLoHz, 1.0 / kPeakBands);
            double lo = kHighLoHz;
            for (int i = 0; i < kPeakBands; ++i)
            {
                // 細い帯域は上の端（0.45 fs）を超える分だけ削る。全部が上の端の近くなら使わない。
                // 前は高い帯域と同じく 1 オクターブに広げていて、22.05・24 kHz では広い帯域の山が鋭い s と数えられ、約 6 dB 強く掛かった（検査・2026-11-12）
                const double hi = lo * step;
                const double top = 0.45 * fs;
                if (hi <= top)
                    band.design(fs, lo, hi);
                else if (lo < 0.9 * top)
                    band.design(fs, lo, top);
                else
                    band = BandPass {};
                setLane(2 + i, band, fs, kHighAttackMs, kHighReleaseMs);
                if (hi > top && lo >= 0.9 * top)
                    for (int s = 0; s < 2; ++s)
                        b0[s][2 + i] = negB0[s][2 + i] = a1[s][2 + i] = a2[s][2 + i] = 0.0;   // 何も通さない
                lo *= step;
            }
            ratioStart = std::pow(10.0, kRatioStartDb / 20.0);
            ratioFull = std::pow(10.0, (kRatioStartDb + kRatioWidthDb) / 20.0);
            reset();
        }

        void reset() noexcept
        {
            for (int s = 0; s < 2; ++s)
                for (int k = 0; k < kLanes; ++k)
                    z1[s][k] = z2[s][k] = 0.0;
            for (int k = 0; k < kLanes; ++k)
                env[k] = sum[k] = fresh[k] = 0.0;
            for (int i = 0; i < length; ++i)
                for (int k = 0; k < kLanes; ++k)
                    buffer[i][k] = 0.0;
            position = 0;
        }

        double tick(double x) noexcept
        {
#if defined(_M_X64) || defined(__x86_64__)
            const __m128d vx = _mm_set1_pd(x);
            for (int k = 0; k < kLanes; k += 2)
            {
                // y = b0 * x + z1; z1 = z2 - a1 * y; z2 = -b0 * x - a2 * y
                const __m128d y0 = _mm_add_pd(_mm_mul_pd(_mm_loadu_pd(&b0[0][k]), vx), _mm_loadu_pd(&z1[0][k]));
                _mm_storeu_pd(&z1[0][k], _mm_sub_pd(_mm_loadu_pd(&z2[0][k]), _mm_mul_pd(_mm_loadu_pd(&a1[0][k]), y0)));
                _mm_storeu_pd(&z2[0][k], _mm_sub_pd(_mm_mul_pd(_mm_loadu_pd(&negB0[0][k]), vx), _mm_mul_pd(_mm_loadu_pd(&a2[0][k]), y0)));
                const __m128d y1 = _mm_add_pd(_mm_mul_pd(_mm_loadu_pd(&b0[1][k]), y0), _mm_loadu_pd(&z1[1][k]));
                _mm_storeu_pd(&z1[1][k], _mm_sub_pd(_mm_loadu_pd(&z2[1][k]), _mm_mul_pd(_mm_loadu_pd(&a1[1][k]), y1)));
                _mm_storeu_pd(&z2[1][k], _mm_sub_pd(_mm_mul_pd(_mm_loadu_pd(&negB0[1][k]), y0), _mm_mul_pd(_mm_loadu_pd(&a2[1][k]), y1)));
                // sum += v - buffer[position]; buffer[position] = v; fresh += v
                const __m128d v = _mm_mul_pd(y1, y1);
                _mm_storeu_pd(&sum[k], _mm_add_pd(_mm_loadu_pd(&sum[k]), _mm_sub_pd(v, _mm_loadu_pd(&buffer[position][k]))));
                _mm_storeu_pd(&buffer[position][k], v);
                _mm_storeu_pd(&fresh[k], _mm_add_pd(_mm_loadu_pd(&fresh[k]), v));
            }
#else
            for (int k = 0; k < kLanes; ++k)
            {
                const double y0 = b0[0][k] * x + z1[0][k];
                z1[0][k] = z2[0][k] - a1[0][k] * y0;
                z2[0][k] = negB0[0][k] * x - a2[0][k] * y0;
                const double y1 = b0[1][k] * y0 + z1[1][k];
                z1[1][k] = z2[1][k] - a1[1][k] * y1;
                z2[1][k] = negB0[1][k] * y0 - a2[1][k] * y1;
                const double v = y1 * y1;
                sum[k] += v - buffer[position][k];
                buffer[position][k] = v;
                fresh[k] += v;
            }
#endif
            if (++position == length)
            {
                position = 0;
                for (int k = 0; k < kLanes; ++k)
                {
                    sum[k] = fresh[k];
                    fresh[k] = 0.0;
                }
            }
#if defined(_M_X64) || defined(__x86_64__)
            const __m128d len = _mm_set1_pd(static_cast<double>(length));
            const __m128d zero = _mm_setzero_pd();
            for (int k = 0; k < kLanes; k += 2)
            {
                // the average is never below 0: out > 0 ? out : 0
                __m128d out = _mm_div_pd(_mm_loadu_pd(&sum[k]), len);
                out = _mm_and_pd(_mm_cmpgt_pd(out, zero), out);
                // value = (v > value ? attack : release) * (value - v) + v
                const __m128d e = _mm_loadu_pd(&env[k]);
                const __m128d up = _mm_cmpgt_pd(out, e);
                const __m128d coef = _mm_or_pd(_mm_and_pd(up, _mm_loadu_pd(&attack[k])), _mm_andnot_pd(up, _mm_loadu_pd(&release[k])));
                _mm_storeu_pd(&env[k], _mm_add_pd(_mm_mul_pd(coef, _mm_sub_pd(e, out)), out));
            }
#else
            for (int k = 0; k < kLanes; ++k)
            {
                const double avg = sum[k] / static_cast<double>(length);
                const double out = avg > 0.0 ? avg : 0.0;
                env[k] = (out > env[k] ? attack[k] : release[k]) * (env[k] - out) + out;
            }
#endif
            double peakPower = 0.0;
            for (int i = 0; i < kPeakBands; ++i)
                if (env[2 + i] > peakPower)
                    peakPower = env[2 + i];
            const double total = std::sqrt(env[0]);
            const double boosted = kPeakBoost * std::sqrt(peakPower);
            const double high = boosted > total ? boosted : total;
            const double low = std::sqrt(env[1]);
            // the logarithm is only needed between the two ends of the transition
            const double ratio = (high + kRatioEps) / (low + kRatioEps);
            if (ratio <= ratioStart)
                return 0.0;
            if (ratio >= ratioFull)
                return high;
            const double t = (20.0 * std::log10(ratio) - kRatioStartDb) / kRatioWidthDb;
            const double u = t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t);
            return high * u * u * (3.0 - 2.0 * u);
        }
    };

    void advanceParams() noexcept
    {
        if (thresholdDb_ != target_.thresholdDb)
        {
            thresholdDb_ = approach(thresholdDb_, target_.thresholdDb);
            thresholdGain_ = std::pow(10.0, -thresholdDb_ / 20.0);
        }
        if (rangeDb_ != target_.rangeDb)
        {
            rangeDb_ = approach(rangeDb_, target_.rangeDb);
            floorGain_ = std::pow(10.0, rangeDb_ / 20.0);
        }
        monitorMix_ = fade(monitorMix_, target_.monitor);
        bypassMix_ = fade(bypassMix_, target_.bypass);
    }

    double approach(double current, double target) const noexcept
    {
        const double next = paramCoef_ * (current - target) + target;
        return std::fabs(next - target) < 1e-6 ? target : next;
    }

    double fade(double current, bool on) const noexcept
    {
        if (on)
            return current + fadeStep_ >= 1.0 ? 1.0 : current + fadeStep_;
        return current - fadeStep_ <= 0.0 ? 0.0 : current - fadeStep_;
    }

    Channel channel_[2];
    Shelf shelf_[2];
    bool twinState_ = true;    // channel_[1] and shelf_[1] have not been used since the reset: they would equal channel_[0]
    bool twinAllowed_ = true;
    Envelope amount_;
    PlainParams target_;
    double fs_ {48000.0};
    double shelfB0_ {1.0}, shelfA1_ {0.0};
    double amountGain_ {1.0};
    double paramCoef_ {0.0}, fadeStep_ {1.0};
    double thresholdDb_ {-20.0}, rangeDb_ {-12.0};
    double thresholdGain_ {10.0}, floorGain_ {0.25};
    double monitorMix_ {0.0}, bypassMix_ {0.0};
};

} // namespace sd
