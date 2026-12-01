// 最適化の前後で音がビット単位で同じかを確かめる道具。古いソースと新しいソースの両方で作って、出力を比べる。
// 声・センド 2 本・入力の列 2 本・ポン出し・ジュークボックス・PC の音・別の出力・音合わせ・左右別・直接・測定などを
// 決まった順に動かして、全部の出力と遅れの値を FNV でまとめる。
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "core/MixerEngine.h"

using namespace unleashing;

namespace {

class DelayChain final : public AudioChain {
public:
    explicit DelayChain(int latency, float gain = 1.0f) : latency_(latency), gain_(gain)
    {
        buf_[0].assign(1 << 18, 0.0f);
        buf_[1].assign(1 << 18, 0.0f);
    }
    void process(float* const* io, int n) override
    {
        for (int c = 0; c < 2; ++c) {
            size_t w = write_;
            for (int i = 0; i < n; ++i) {
                buf_[c][w & (buf_[c].size() - 1)] = io[c][i];
                io[c][i] = buf_[c][(w - static_cast<size_t>(latency_)) & (buf_[c].size() - 1)] * gain_;
                ++w;
            }
        }
        write_ += static_cast<size_t>(n);
    }
    int latencySamples() const override { return latency_; }
    bool hasActiveProcessing() const override { return true; }
    int latency_;

private:
    float gain_;
    std::vector<float> buf_[2];
    size_t write_ = 0;
};

struct Hasher {
    uint64_t h = 14695981039346656037ull;
    void floats(const float* x, int n)
    {
        for (int i = 0; i < n; ++i) {
            const float v = x[i] + 0.0f;
            uint32_t bits;
            std::memcpy(&bits, &v, 4);
            h = (h ^ bits) * 1099511628211ull;
        }
    }
    void value(long long v) { h = (h ^ static_cast<uint64_t>(v)) * 1099511628211ull; }
    void real(double v)
    {
        uint64_t bits;
        std::memcpy(&bits, &v, 8);
        h = (h ^ bits) * 1099511628211ull;
    }
};

double g_used = 0.0;

uint64_t run(double rate, int block, double seconds, bool verbose)
{
    auto shared = std::make_unique<SharedAudio>();
    auto engine = std::make_unique<MixerEngine>();
    auto& p = engine->params;
    auto& voice = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
    voice.on.store(true);
    voice.compReduction.store(40.0f);
    voice.compGainDb.store(6.0f);
    voice.deEssThresholdDb.store(-30.0f);
    voice.reverbAmount.store(0.3f);
    voice.reverbOn.store(true);
    voice.limiterOn.store(true);
    auto& right = p.stripFx[static_cast<size_t>(stripFxOfVoice(1))];
    right.on.store(true);
    right.compReduction.store(20.0f);
    right.reverbAmount.store(0.5f);
    right.reverbOn.store(true);
    p.sendAmount[0][0].store(0.5f);
    p.sendAmount[0][4].store(0.3f);
    p.sendAmount[1][0].store(0.4f);
    p.slotKind[0].store(SlotSend);
    p.slotKind[1].store(SlotInput);
    p.slotKind[2].store(SlotPad);
    p.slotKind[3].store(SlotJukebox);
    p.slotKind[4].store(SlotSend);
    p.slotKind[5].store(SlotInput);
    p.sendReturn[1].store(0.5f);
    p.sendReturn[5].store(0.7f);
    p.inputSendAmount[1][0].store(0.25f);
    p.inputSendAmount[5][4].store(0.5f);
    auto& in1 = p.stripFx[static_cast<size_t>(stripFxOfSlot(1))];
    in1.on.store(true);
    in1.limiterOn.store(true);
    in1.reverbOn.store(true);
    in1.reverbAmount.store(0.2f);
    p.slotEqOn[2].store(true);
    p.bgmEqOn.store(true);
    p.monitorOn[VoicePre].store(true);
    p.monitorOn[SendReturn2].store(true);
    p.monitorOn[SendReturn3].store(true);
    p.monitorOn[BgmOut].store(true);
    p.monitorOn[SendReturn5].store(true);
    p.measuredK.store(96);
    p.pcTrim.store(40);
    DelayChain send(64), send5(300), swapIn(150), voiceChain(32), okeChain(16);
    engine->setChainBeforeStart(Column::Aux, &send);
    engine->setChainBeforeStart(Column::Send5, &send5);
    engine->setChainBeforeStart(Column::Voice, &voiceChain);
    engine->setChainBeforeStart(Column::Oke, &okeChain);

    MixerEngine::Config c;
    c.sampleRate = rate;
    c.maxBlock = block;
    c.inputLatency = 200;
    c.outputLatency = 180;
    engine->prepare(c, shared.get());
    engine->pcInput().prepare(44100.0, rate, block);
    engine->appInput(5).prepare(48000.0, rate, block);   // アプリの列（2.114）
    auto& app5 = p.stripFx[static_cast<size_t>(stripFxOfSlot(5))];
    app5.limiterOn.store(true);

    PadSound pad;
    const int padLen = static_cast<int>(rate * 0.4);
    pad.left.resize(static_cast<size_t>(padLen));
    pad.right.resize(static_cast<size_t>(padLen));
    for (int i = 0; i < padLen; ++i) {
        pad.left[static_cast<size_t>(i)] = 0.3f * std::sin(static_cast<float>(i) * 0.07f);
        pad.right[static_cast<size_t>(i)] = 0.25f * std::sin(static_cast<float>(i) * 0.05f);
    }
    pad.matchGain = 0.8f;
    engine->pads(2).setSound(0, &pad);
    engine->pads(2).setSound(PadPlayer::kPads - 1, &pad);

    auto& bgm = engine->bgm();
    bgm.hasAudio.store(true);
    long long bgmPos = 0;
    std::vector<float> bl(4096), br(4096);
    const auto feedBgm = [&] {
        if (bgm.takeRewind()) {
            bgmPos = 0;
            bgm.flush();
            bgm.finishRewind();
        }
        while (bgm.freeFrames() > 8192) {
            for (int i = 0; i < 4096; ++i, ++bgmPos) {
                bl[static_cast<size_t>(i)] = 0.2f * std::sin(static_cast<float>(bgmPos % 200000) * 0.011f);
                br[static_cast<size_t>(i)] = 0.2f * std::sin(static_cast<float>(bgmPos % 200000) * 0.013f);
            }
            bgm.push(bl.data(), br.data(), 4096);
        }
    };

    const size_t nb = static_cast<size_t>(block);
    std::vector<float> ml(nb), mr(nb), ol(nb), orr(nb), pl(480), pr(480);
    unsigned noise = 12345u;
    long long position = 0;
    Hasher hash;
    const long long blocks = static_cast<long long>(seconds * rate / block);
    double t = 0.0, nextPacket = 0.0, appPacket = 0.0;
    const auto at = [&](double fraction) { return static_cast<long long>(fraction * static_cast<double>(blocks)); };
    bool swapped = false;
    for (long long b = 0; b < blocks; ++b) {
        // 決まった順に設定を動かす
        if (b == at(0.03)) p.bgmTransport.store(BgmPlayer::Playing);
        if (b == at(0.05)) engine->pads(2).trigger(0);
        if (b == at(0.07)) p.voiceSplit.store(true);
        if (b == at(0.09)) p.slotDest[2].store(MixerEngine::kDestDevice);
        if (b == at(0.10)) engine->pads(2).trigger(0);
        if (b == at(0.12)) p.voiceMutes[0].store(true);
        if (b == at(0.14)) p.voiceMutes[0].store(false);
        if (b == at(0.15)) p.slotDest[2].store(MixerEngine::kDestStream);
        if (b == at(0.16)) p.extraActive.store(true);
        if (b == at(0.18)) p.extraVoiceOnly.store(true);
        if (b == at(0.20)) engine->pads(2).trigger(PadPlayer::kPads - 1);
        if (b == at(0.22)) p.phonesHeard.store(false);
        if (b == at(0.24)) p.sendMutes[1].store(true);
        if (b == at(0.26)) p.sendMutes[1].store(false);
        if (b == at(0.27)) p.bgmDest.store(MixerEngine::kDestDevice);
        if (b == at(0.29)) p.bgmDest.store(MixerEngine::kDestStream);
        if (b == at(0.30)) p.voiceSplit.store(false);
        if (b == at(0.32)) { p.soundCheckOn.store(true); p.soundCheckRun.fetch_add(1); }
        if (b == at(0.34)) p.measuring.store(true);
        if (b == at(0.35)) p.measuring.store(false);
        if (b == at(0.36)) { p.okeDirect.store(true); p.directLatency.store(700); }
        if (b == at(0.38)) p.pcAppsDrift.store(30);
        if (b == at(0.40)) { engine->requestChainSwap(Column::Aux, &swapIn); swapped = true; }
        if (b == at(0.42)) p.muteChime.fetch_add(1);
        if (b == at(0.44)) p.okeDirect.store(false);
        if (b == at(0.45)) p.phonesHeard.store(true);
        if (b == at(0.46)) { p.bgmAuto.store(true); p.okeMute.store(true); }
        if (b == at(0.48)) p.okeMute.store(false);
        if (b == at(0.50)) p.slotKind[5].store(SlotSend);
        if (b == at(0.52)) p.limiterOn.store(false);
        if (b == at(0.53)) p.limiterOn.store(true);
        if (b == at(0.54)) p.extraVoiceOnly.store(false);
        if (b == at(0.55)) p.slotKind[5].store(SlotInput);
        if (b == at(0.56)) { p.soundCheckRun.fetch_add(1); p.loudnessReset.store(true); }
        if (b == at(0.58)) p.slotKind[1].store(SlotPad);
        if (b == at(0.60)) send5.latency_ = 500;
        if (b == at(0.62)) p.slotKind[1].store(SlotInput);
        if (b == at(0.64)) p.measuredK.store(40);
        if (b == at(0.66)) p.bgmTransport.store(BgmPlayer::Paused);
        if (b == at(0.68)) p.voiceSplit.store(true);
        if (b == at(0.69)) p.voiceMutes[1].store(true);
        if (b == at(0.70)) p.bgmTransport.store(BgmPlayer::Playing);
        if (b == at(0.72)) p.voiceSplit.store(false);
        if (b == at(0.73)) p.voiceMutes[1].store(false);
        if (b == at(0.74)) p.sendAmount[0][0].store(0.0f);
        if (b == at(0.76)) p.sendAmount[0][0].store(0.6f);
        if (b == at(0.78)) p.slotSourceSerial[5].fetch_add(1);
        if (b == at(0.80)) p.bgmTransport.store(BgmPlayer::Stopped);
        if (b == at(0.82)) p.bgmTransport.store(BgmPlayer::Playing);
        if (b == at(0.84)) p.extraActive.store(false);
        if (b == at(0.86)) p.soundCheckOn.store(false);
        if (b == at(0.88)) { p.matchLoudness.store(false); engine->pads(2).trigger(0); }
        if (b == at(0.90)) engine->pads(2).stop(0);
        if (b == at(0.92)) p.slotKind[4].store(SlotPad);
        if (b == at(0.95)) p.slotKind[4].store(SlotSend);
        // 2.113〜2.118：自動調整（測った値・ON・目標・測定・OFF）・配信以外のミュート・アプリの列
        if (b == at(0.105)) { p.autoGainMeasured.store(-30.0f); p.autoGainRestart.fetch_add(1); }
        if (b == at(0.11)) p.autoGainOn.store(true);
        if (b == at(0.19)) p.voiceMutesOther[0].store(true);
        if (b == at(0.205)) p.voiceMutesOther[0].store(false);
        if (b == at(0.215)) p.voiceMutes[0].store(true);
        if (b == at(0.225)) p.voiceMutes[0].store(false);
        if (b == at(0.30)) p.autoGainTarget.store(-14.0f);
        if (b == at(0.44)) p.autoGainTarget.store(-24.0f);
        if (b == at(0.59)) { p.autoGainMeasureOn.store(true); p.autoGainMeasureRun.fetch_add(1); }
        if (b == at(0.65)) p.autoGainMeasureOn.store(false);
        if (b == at(0.79)) { p.slotKind[5].store(SlotApp); p.slotEqOn[5].store(true); }
        if (b == at(0.83)) p.sendMutes[5].store(true);
        if (b == at(0.85)) p.sendMutes[5].store(false);
        if (b == at(0.87)) p.autoGainOn.store(false);
        if (b == at(0.93)) p.autoGainOn.store(true);
        // v1.00 の部分（2.98・2.104・2.46）
        if (b == at(0.17)) p.masterMute.store(true);
        if (b == at(0.19)) p.masterMute.store(false);
        if (b == at(0.21)) p.eqOn.store(false);
        if (b == at(0.23)) p.eqOn.store(true);
        if (b == at(0.25)) { p.bgmFadeIn.store(2.0f); p.bgmFadeOut.store(1.5f); p.bgmCrossfade.store(true); }
        if (b == at(0.28)) { bgm.flush(); bgmPos = 77777; }
        if (b == at(0.31)) p.slotEqOn[2].store(false);
        if (b == at(0.33)) { bgm.flush(); bgmPos = 33333; }
        if (b == at(0.37)) p.slotEqOn[2].store(true);
        if (b == at(0.39)) p.bgmMute.store(true);
        if (b == at(0.41)) p.bgmMute.store(false);
        if (b == at(0.43)) p.onBreak.store(true);
        if (b == at(0.47)) p.onBreak.store(false);
        if (b == at(0.49)) { p.bgmCrossfade.store(false); bgm.flush(); bgmPos = 5555; }
        if (b == at(0.57)) { p.bgmFadeIn.store(0.0f); p.bgmFadeOut.store(0.0f); }
        if (b == at(0.61)) { p.okeMute.store(true); p.masterMute.store(true); }
        if (b == at(0.63)) { p.okeMute.store(false); p.masterMute.store(false); }
        if (b == at(0.67)) p.bgmEqOn.store(false);
        if (b == at(0.71)) p.bgmEqOn.store(true);
        if (b == at(0.75)) engine->pads(2).toggle(PadPlayer::kPads - 1);
        if (b == at(0.77)) engine->pads(2).toggle(PadPlayer::kPads - 1);
        if (swapped && engine->takeRetiredChain(Column::Aux) != nullptr)
            swapped = false;
        feedBgm();

        for (size_t i = 0; i < nb; ++i, ++position) {
            noise = noise * 1664525u + 1013904223u;
            const float n = 0.02f * (static_cast<float>(noise >> 8) / 8388608.0f - 1.0f);
            const float burst = (position / static_cast<long long>(rate * 0.3)) % 2 == 0 ? 0.3f : 0.002f;
            const float s = burst * std::sin(static_cast<float>(position % 100000) * 0.05f) + n;
            ml[i] = s;
            mr[i] = (position / static_cast<long long>(rate)) % 3 == 0 ? s : s * 0.5f + n;
        }
        while (appPacket <= t) {
            if (b >= at(0.78)) {
                for (int i = 0; i < 480; ++i)
                    pl[static_cast<size_t>(i)] = pr[static_cast<size_t>(i)] = 0.15f * std::sin(static_cast<float>((static_cast<long long>(appPacket * 100.0 + 0.5) * 480 + i) % 90000) * 0.021f);
                engine->appInput(5).push(pl.data(), pr.data(), 480, appPacket);
            }
            appPacket += 0.010;
        }
        while (nextPacket <= t) {
            for (int i = 0; i < 441; ++i)
                pl[static_cast<size_t>(i)] = pr[static_cast<size_t>(i)] = 0.2f * std::sin(static_cast<float>((static_cast<long long>(nextPacket * 100.0 + 0.5) * 441 + i) % 100000) * 0.03f);
            engine->pcInput().push(pl.data(), pr.data(), 441, nextPacket);
            nextPacket += 0.010;
        }
        for (const int slot : {1, 5}) {
            if (slot == 5 && (engine->slotKindNow(5) == SlotApp || (engine->slotKindNow(5) != SlotInput && p.slotKind[5].load() == SlotApp)))
                continue;   // アプリの列は受け口から読む
            float* const* in = engine->slotInputBuffer(slot);
            for (size_t i = 0; i < nb; ++i) {
                in[0][i] = slot == 1 ? 0.5f * ml[i] : 0.1f * std::sin(static_cast<float>((position - block + static_cast<long long>(i)) % 50000) * 0.02f);
                in[1][i] = slot == 1 ? 0.4f * mr[i] : in[0][i] * 0.9f;
            }
        }
        engine->setSplitRightInput(mr.data());
        const auto started = std::chrono::steady_clock::now();
        engine->process(ml.data(), mr.data(), ol.data(), orr.data(), block, t);
        g_used += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        hash.floats(ol.data(), block);
        hash.floats(orr.data(), block);
        hash.floats(engine->tap(MasterOut)[0], block);
        hash.floats(engine->tap(MasterOut)[1], block);
        if (engine->extraThisBlock()) {
            hash.floats(engine->extraOutput()[0], block);
            hash.floats(engine->extraOutput()[1], block);
        }
        hash.floats(engine->tap(sendReturnPoint(5))[0], block);
        if (verbose && (b == at(0.2) || b == at(0.5) || b == at(0.8) || b == at(0.84) || b == at(0.9) || b == at(0.99))) {
            float peak = 0.0f;
            for (int i = 0; i < block; ++i) peak = std::max(peak, std::abs(engine->tap(sendReturnPoint(5))[0][i]));
            std::printf("    at %.2f: autoGain %.3f dB guard %d  app tap peak %.4f\n", static_cast<double>(b) / static_cast<double>(blocks), engine->autoGainState().db, engine->autoGainState().guarding ? 1 : 0, peak);
        }   // アプリの列のモニターの行
        for (const int slot : {2, 3}) {
            hash.floats(engine->slotDeviceOutput(slot)[0], block);
            hash.floats(engine->slotDeviceOutput(slot)[1], block);
        }
        if (b % 50 == 0) {
            const auto info = engine->latencyInfo();
            for (const int v : {info.li, info.lo, info.k, info.v, info.e, info.m, info.t, info.d, info.w, info.bp, info.s, info.b, info.extra, info.kInput})
                hash.value(v);
            hash.real(info.xMs);
            hash.real(info.xOverCapMs);
            const auto loud = engine->loudness();
            hash.real(loud.momentary);
            hash.real(loud.integrated);
            const auto check = engine->soundCheck();
            for (size_t i = 0; i < check.integrated.size(); ++i)
                hash.real(check.integrated[i]);
            hash.real(check.voicedSeconds);
            hash.value(engine->delayOverLimit() ? 1 : 0);
            const auto ag = engine->autoGainState();
            hash.real(ag.db);
            hash.value(ag.guarding ? 1 : 0);
            hash.real(ag.measureIntegrated);
            for (int i = 0; i < kMaxSends; ++i)
                hash.value(engine->slotKindNow(i));
        }
        t += static_cast<double>(block) / rate;
    }
    hash.floats(shared->samples[0], static_cast<int>(sizeof(shared->samples[0]) / sizeof(float)));
    hash.floats(shared->samples[1], static_cast<int>(sizeof(shared->samples[1]) / sizeof(float)));
    if (verbose) {
        const auto info = engine->latencyInfo();
        std::printf("    v=%d s=%d b=%d w=%d d=%d x=%.2f\n", info.v, info.s, info.b, info.w, info.d, info.xMs);
    }
    engine->setChainBeforeStart(Column::Aux, nullptr);
    engine->setChainBeforeStart(Column::Send5, nullptr);
    engine->setChainBeforeStart(Column::Voice, nullptr);
    engine->setChainBeforeStart(Column::Oke, nullptr);
    return hash.h;
}

} // namespace

int main(int argc, char** argv)
{
    const bool verbose = argc > 1 && std::string(argv[1]) == "-v";
    const bool timing = argc > 1 && std::string(argv[1]) == "-t";
    struct Case { double rate; int block; };
    for (const Case k : {Case{44100.0, 128}, Case{48000.0, 128}, Case{48000.0, 480}, Case{96000.0, 256}, Case{192000.0, 512}}) {
        g_used = 0.0;
        const uint64_t h = run(k.rate, k.block, 30.0, verbose);
        std::printf("%6.0f Hz %4d  %016llx", k.rate, k.block, static_cast<unsigned long long>(h));
        if (timing)
            std::printf("  %.3f %%", g_used / 30.0 * 100.0);
        std::printf("\n");
    }
    return 0;
}
