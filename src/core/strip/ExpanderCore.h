// Stream Expander - DSP core (spec chapter 6). Pure C++, no SDK dependency.
// Stages: detector (SlidingRms, 10 ms window) -> dB -> gain computer -> smoothing (attack/hold/release)
//         -> dB to linear -> bypass crossfade -> apply.
// Zero latency: output sample n depends only on input samples <= n.
#pragma once

#include "SlidingRms.h"

#include <cmath>
#include <cstdint>
#include <limits>

namespace se {

struct PlainParams
{
    double thresholdDb {-50.0};
    double ratio {2.1};
    double attackMs {5.0};
    double releaseMs {100.0};
    double holdMs {0.0};
    double kneeDb {0.0};
    double rangeDb {-24.0};
    bool bypass {false};
};

// Stage 3: gain computer (spec 6.4). Pure function.
inline double computeTargetGainDb(double levelDb, double thresholdDb, double ratio, double kneeDb,
                                  double rangeDb) noexcept
{
    const double d = levelDb - thresholdDb;
    double g;
    if (d >= 0.0)
        g = 0.0;
    else if (kneeDb > 0.0 && d >= -kneeDb)
        g = -(ratio - 1.0) * d * d / (2.0 * kneeDb);
    else
        g = (ratio - 1.0) * (d + kneeDb * 0.5);
    return g > rangeDb ? g : rangeDb;
}

inline double levelToDb(double e) noexcept
{
    return 20.0 * std::log10(e > 1e-6 ? e : 1e-6); // floor -120 dBFS, never log(0)
}

class ExpanderCore
{
public:
    static constexpr double kMinFs = 8000.0;
    static constexpr double kMaxFs = 384000.0;
    static constexpr double kDefaultFs = 48000.0;
    static constexpr int32_t kHoldMaxSamples = 192000; // 500 ms * 384 kHz
    static constexpr double kDetWindowSec = 0.010;
    static constexpr double kBypassRampSec = 0.010;
    static constexpr double kTransitionLn10 = 2.302585092994046; // attack / release cover 90 % in the given time

    ExpanderCore() noexcept { prepare(kDefaultFs); }

    // Sample rate for coefficient computation (spec 7.3): non-finite -> 48k, clamped to [8k, 384k]
    static double clampSampleRate(double fs) noexcept
    {
        if (!(fs == fs) || fs > std::numeric_limits<double>::max() || fs < -std::numeric_limits<double>::max())
            return kDefaultFs;
        if (fs <= 0.0) return kDefaultFs;
        if (fs < kMinFs) return kMinFs;
        if (fs > kMaxFs) return kMaxFs;
        return fs;
    }

    void prepare(double sampleRate) noexcept
    {
        fs_ = clampSampleRate(sampleRate);
        nDet_ = static_cast<int>(std::lround(kDetWindowSec * fs_));
        if (nDet_ < 1) nDet_ = 1;
        detector_.setWindow(nDet_);
        const double rampSamples = std::lround(kBypassRampSec * fs_);
        bypassStep_ = 1.0 / (rampSamples < 1.0 ? 1.0 : rampSamples);
        recompute();
        reset();
    }

    double sampleRate() const noexcept { return fs_; }
    int detectorWindow() const noexcept { return nDet_; }

    void setParams(const PlainParams& p) noexcept
    {
        params_ = p;
        recompute();
    }
    const PlainParams& params() const noexcept { return params_; }

    // spec 6.9: setActive(true) -> everything to initial values (open state)
    void reset() noexcept
    {
        detector_.reset();
        e_ = 0.0;
        ePrev_ = -1.0; // force target recompute
        gT_ = 0.0;
        gS_ = 0.0;
        kPrevG_ = 0.0;
        k_ = 1.0;
        holdLeft_ = 0;
        m_ = mTarget_;
        fMin_ = 1.0;
    }

    // spec 6.9: setProcessing(true) -> only detector window and hold are cleared
    void resetTransport() noexcept
    {
        detector_.reset();
        e_ = 0.0;
        ePrev_ = -1.0;
        holdLeft_ = 0;
    }

    // Process n frames. inR/outR may be nullptr (mono). In-place (in == out) is allowed.
    template <typename T>
    void process(const T* inL, const T* inR, T* outL, T* outR, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const T xl = inL[i];
            const T xr = inR ? inR[i] : T(0);
            const bool lFinite = finiteT(xl);
            const bool rFinite = finiteT(xr);
            double l = lFinite ? std::fabs(static_cast<double>(xl)) : 0.0;
            double r = (inR && rFinite) ? std::fabs(static_cast<double>(xr)) : 0.0;
            const double f = computeFactor(l > r ? l : r);
            if (f == 1.0)
            {
                outL[i] = lFinite ? xl : T(0); // copy path: bit-exact (spec 6.6)
                if (outR) outR[i] = rFinite ? xr : T(0);
            }
            else
            {
                const double yl = lFinite ? static_cast<double>(xl) * f : 0.0;
                outL[i] = static_cast<T>(yl);
                if (outR)
                {
                    const double yr = rFinite ? static_cast<double>(xr) * f : 0.0;
                    outR[i] = static_cast<T>(yr);
                }
            }
        }
    }

    // Computes the effective factor f for one detector input s (|L|,|R| max). Public for tests.
    double computeFactor(double s) noexcept
    {
        // stage 1: detector (RMS of the last 10 ms, spec 6.2)
        e_ = detector_.push(s);
        // stage 2+3: target gain (skip log when unchanged or above threshold, spec 6.7)
        if (e_ != ePrev_)
        {
            ePrev_ = e_;
            gT_ = (e_ >= thrLin_) ? 0.0
                                  : computeTargetGainDb(levelToDb(e_), params_.thresholdDb, params_.ratio,
                                                        params_.kneeDb, params_.rangeDb);
        }
        // stage 4: attack / hold / release (spec 6.5)
        const bool above = e_ >= thrLin_;
        if (above) holdLeft_ = hUser_;
        if (gT_ >= gS_)
            gS_ = gT_ + (gS_ - gT_) * aAtt_;
        else if (holdLeft_ > 0)
        {
            // hold: keep gS_
        }
        else
            gS_ = gT_ + (gS_ - gT_) * aRel_;
        if (!above && holdLeft_ > 0) --holdLeft_;
        if (std::fabs(gS_ - gT_) < 1e-6) gS_ = gT_;
        // stage 5: dB -> linear (cached, spec 6.7)
        if (gS_ != kPrevG_)
        {
            kPrevG_ = gS_;
            k_ = (gS_ == 0.0) ? 1.0 : std::pow(10.0, gS_ / 20.0);
        }
        // bypass crossfade (spec 6.6)
        if (m_ != mTarget_)
        {
            if (mTarget_ > m_) { m_ += bypassStep_; if (m_ > 1.0) m_ = 1.0; }
            else { m_ -= bypassStep_; if (m_ < 0.0) m_ = 0.0; }
        }
        double f = 1.0 + m_ * (k_ - 1.0);
        // invariants (spec 6.10) - written so that NaN fails
        if (!(m_ >= 0.0 && m_ <= 1.0) || !(gS_ <= 0.0 && gS_ >= -200.0) ||
            !(e_ >= 0.0 && e_ <= std::numeric_limits<double>::max()) ||
            !(holdLeft_ >= 0 && holdLeft_ <= kHoldMaxSamples) || !(f >= 0.0 && f <= 1.0))
        {
            recover();
            return 0.0;
        }
        if (f < fMin_) fMin_ = f;
        return f;
    }

    // GR meter helpers (spec 7.7)
    void beginBlockMeter() noexcept { fMin_ = 1.0; }
    double blockMinFactor() const noexcept { return fMin_; }

    // Introspection for tests
    double detectorLevel() const noexcept { return e_; }
    double targetGainDb() const noexcept { return gT_; }
    double smoothedGainDb() const noexcept { return gS_; }
    double mix() const noexcept { return m_; }
    int32_t holdLeft() const noexcept { return holdLeft_; }
    int32_t holdSamples() const noexcept { return hUser_; }
    double attackCoeff() const noexcept { return aAtt_; }
    double releaseCoeff() const noexcept { return aRel_; }
    double thresholdLinear() const noexcept { return thrLin_; }
    double bypassStep() const noexcept { return bypassStep_; }

private:
    template <typename T>
    static bool finiteT(T v) noexcept
    {
        return v == v && v <= std::numeric_limits<T>::max() && v >= -std::numeric_limits<T>::max();
    }

    void recompute() noexcept
    {
        thrLin_ = std::pow(10.0, params_.thresholdDb / 20.0);
        const double attSec = params_.attackMs * 0.001;
        const double relSec = params_.releaseMs * 0.001;
        aAtt_ = std::exp(-kTransitionLn10 / (attSec * fs_));
        aRel_ = std::exp(-kTransitionLn10 / (relSec * fs_));
        double h = std::lround(params_.holdMs * 0.001 * fs_);
        if (h < 0) h = 0;
        if (h > kHoldMaxSamples) h = kHoldMaxSamples;
        hUser_ = static_cast<int32_t>(h);
        if (holdLeft_ > hUser_) holdLeft_ = hUser_;
        mTarget_ = params_.bypass ? 0.0 : 1.0;
        ePrev_ = -1.0; // target gain depends on the parameters
        // coefficient sanity (spec 6.10)
        if (!(aAtt_ >= 0.0 && aAtt_ < 1.0)) aAtt_ = 0.0;
        if (!(aRel_ >= 0.0 && aRel_ < 1.0)) aRel_ = 0.0;
        if (!(thrLin_ >= 0.0 && thrLin_ <= 1.0)) thrLin_ = 1.0;
    }

    // spec 6.9: state anomaly -> rebuild coefficients, reset state, fade in from 0
    void recover() noexcept
    {
        recompute();
        reset();
        m_ = 0.0;
        fMin_ = 0.0;
    }

    PlainParams params_ {};
    SlidingRms detector_ {};
    double fs_ {kDefaultFs};
    int nDet_ {480};
    double bypassStep_ {1.0 / 480.0};
    // coefficients
    double thrLin_ {0.0};
    double aAtt_ {0.0};
    double aRel_ {0.0};
    int32_t hUser_ {0};
    double mTarget_ {1.0};
    // state
    double e_ {0.0};
    double ePrev_ {-1.0};
    double gT_ {0.0};
    double gS_ {0.0};
    double kPrevG_ {0.0};
    double k_ {1.0};
    int32_t holdLeft_ {0};
    double m_ {1.0};
    double fMin_ {1.0};
};

} // namespace se
