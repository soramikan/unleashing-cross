// 部品ごとの時間を測る（48 kHz・128 サンプル・30 秒ぶん）。1 コアに対する割合で出す
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "core/MixerEngine.h"

using namespace unleashing;

namespace {
constexpr double kRate = 48000.0;
constexpr int kBlock = 128;
constexpr double kSeconds = 30.0;
const int kBlocks = static_cast<int>(kSeconds * kRate / kBlock);

struct Signal {
    std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
    float* io[2] = {l.data(), r.data()};
    unsigned noise = 1u;
    long long pos = 0;
    void next(bool twin, float level)
    {
        for (int i = 0; i < kBlock; ++i, ++pos) {
            noise = noise * 1664525u + 1013904223u;
            const float n = 0.02f * (static_cast<float>(noise >> 8) / 8388608.0f - 1.0f);
            const float burst = (pos / static_cast<long long>(kRate * 0.3)) % 2 == 0 ? level : 0.002f;
            const float s = burst * std::sin(static_cast<float>(pos % 100000) * 0.05f) + n;
            l[static_cast<size_t>(i)] = s;
            r[static_cast<size_t>(i)] = twin ? s : 0.5f * s + n;
        }
    }
};

template <typename F>
void time(const char* name, F&& body)
{
    Signal sig;
    double used = 0.0;
    float sink = 0.0f;
    for (int b = 0; b < kBlocks; ++b) {
        sig.next(false, 0.3f);
        const auto start = std::chrono::steady_clock::now();
        body(sig);
        used += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        sink += sig.l[0];
    }
    std::printf("%-34s %7.3f %%  (%g)\n", name, used / kSeconds * 100.0, static_cast<double>(sink) * 0.0);
}
} // namespace

int main()
{
    {
        auto strip = std::make_unique<ChannelStrip>();
        StripParams p;
        p.on.store(true);
        p.compReduction.store(40.0f);
        p.compGainDb.store(6.0f);
        p.deEssThresholdDb.store(-30.0f);
        strip->prepare(kRate, kBlock);
        time("ChannelStrip stereo", [&](Signal& s) { strip->process(s.io, kBlock, p); });
        auto twin = std::make_unique<ChannelStrip>();
        twin->prepare(kRate, kBlock);
        time("ChannelStrip mono", [&](Signal& s) { std::copy_n(s.l.data(), kBlock, s.r.data()); twin->process(s.io, kBlock, p); });
    }
    {
        auto rev = std::make_unique<VoiceReverb>();
        rev->prepare(kRate);
        std::vector<float> wl(kBlock), wr(kBlock);
        time("VoiceReverb", [&](Signal& s) { rev->process(s.l.data(), s.r.data(), wl.data(), wr.data(), kBlock, 1.5f, 0.09f); });
    }
    {
        auto lim = std::make_unique<MasterLimiter>();
        lim->prepare(kRate);
        time("MasterLimiter (loud x3)", [&](Signal& s) { for (int i = 0; i < kBlock; ++i) { s.l[static_cast<size_t>(i)] *= 3.0f; s.r[static_cast<size_t>(i)] *= 3.0f; } lim->process(s.io, kBlock, true); });
        auto quiet = std::make_unique<MasterLimiter>();
        quiet->prepare(kRate);
        time("MasterLimiter (quiet)", [&](Signal& s) { quiet->process(s.io, kBlock, true); });
        auto strip = std::make_unique<StripLimiter>();
        strip->prepare(kRate, kBlock);
        time("StripLimiter", [&](Signal& s) { strip->process(s.io, kBlock, true); });
    }
    {
        auto loud = std::make_unique<LoudnessMeter>();
        loud->prepare(kRate);
        time("LoudnessMeter", [&](Signal& s) { loud->process(s.l.data(), s.r.data(), kBlock); });
    }
    {
        auto eq = std::make_unique<BuiltInEq>();
        eq->prepare(kRate);
        eq->setOnNow(true);
        time("BuiltInEq", [&](Signal& s) { eq->process(s.io, kBlock); });
    }
    {
        auto d = std::make_unique<StereoDelay>();
        d->prepare(static_cast<int>(kRate * 2), 960);
        d->setDelayNow(4800);
        time("StereoDelay x10", [&](Signal& s) { for (int k = 0; k < 10; ++k) d->process(s.io, kBlock); });
    }
    {
        auto in = std::make_unique<PcInput>();
        in->prepare(44100.0, kRate, kBlock);
        std::vector<float> pl(441, 0.1f), pr(441, 0.1f);
        double t = 0.0, next = 0.0;
        time("PcInput 44.1k->48k", [&](Signal& s) {
            while (next <= t) { in->push(pl.data(), pr.data(), 441, next); next += 0.010; }
            in->pull(s.l.data(), s.r.data(), kBlock, t);
            t += kBlock / kRate;
        });
    }
    {
        auto shared = std::make_unique<SharedAudio>();
        auto sender = std::make_unique<ObsSender>();
        sender->prepare(shared.get(), kRate, kBlock, 1e7, nullptr, nullptr);
        double t = 0.0;
        time("ObsSender", [&](Signal& s) { sender->process(s.l.data(), s.r.data(), kBlock, t); t += kBlock / kRate; });
    }
    {
        std::array<PeakMeter, 16> meters;
        time("PeakMeter x16", [&](Signal& s) { for (auto& m : meters) m.update(s.l.data(), kBlock); });
        time("keepFinite x20", [&](Signal& s) { for (int k = 0; k < 20; ++k) keepFinite(s.l.data(), kBlock); });
    }
    {
        auto de = std::make_unique<sd::DeEsserCore>();
        sd::PlainParams d;
        d.thresholdDb = -30.0;
        d.rangeDb = -12.0;
        de->setParams(d);
        de->prepare(kRate);
        time("DeEsserCore stereo", [&](Signal& s) { de->process(s.l.data(), static_cast<const float*>(s.r.data()), s.l.data(), s.r.data(), kBlock); });
        auto ex = std::make_unique<se::ExpanderCore>();
        se::PlainParams e;
        e.thresholdDb = -50.0;
        e.ratio = 2.1;
        e.attackMs = 1.0;
        e.releaseMs = 100.0;
        ex->setParams(e);
        ex->prepare(kRate);
        time("ExpanderCore stereo", [&](Signal& s) { ex->process(s.l.data(), static_cast<const float*>(s.r.data()), s.l.data(), s.r.data(), kBlock); });
        OpticalComp comp;
        comp.prepare(kRate);
        time("OpticalComp", [&](Signal& s) { comp.process(s.io, kBlock, 40.0f, 6.0f); });
        HighPass18 hp;
        hp.prepare(kRate);
        time("HighPass18 stereo", [&](Signal& s) { hp.process(s.io, kBlock, 80.0); });
    }
    return 0;
}
