// 音の処理の試験（仕様書 13 章）。機材を使わず、VST の代わりに遅延の分かっている部品を使う。
#include "work_temp.h"
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "../src/core/DirectMeasure.h"
#include "../src/core/DropoutWarning.h"
#include "../src/core/LatencyMeasure.h"
#include "../src/core/AppsLag.h"
#include "../src/core/AudioWatchdog.h"
#include "../src/core/MixerEngine.h"
#include "../src/core/PcAppBus.h"

using namespace unleashing;

// --- メモリ確保の数え上げ -------------------------------------------------
static std::atomic<long long> g_allocations{0};
static std::atomic<bool> g_countAllocations{false};

void* operator new(std::size_t size)
{
    if (g_countAllocations.load(std::memory_order_relaxed))
        g_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

constexpr double kPi = 3.14159265358979323846;

int g_failed = 0;
int g_passed = 0;

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    if (ok) {
        ++g_passed;
        std::printf("  ok   %s %s\n", name.c_str(), detail.c_str());
    } else {
        ++g_failed;
        std::printf("  FAIL %s %s\n", name.c_str(), detail.c_str());
    }
}

std::string fmt(const char* f, double a)
{
    char b[128];
    std::snprintf(b, sizeof b, f, a);
    return b;
}

std::string fmt(const char* f, double a, double c)
{
    char b[128];
    std::snprintf(b, sizeof b, f, a, c);
    return b;
}

// 遅延の分かっているテスト用の部品
class DelayChain final : public AudioChain {
public:
    DelayChain(int latency, float gain = 1.0f, bool active = true) : latency_(latency), gain_(gain), active_(active)
    {
        buf_[0].assign(1 << 18, 0.0f);
        buf_[1].assign(1 << 18, 0.0f);
    }
    void process(float* const* io, int n) override
    {
        const int lat = processingLatency_;
        for (int c = 0; c < 2; ++c) {
            size_t w = write_;
            for (int i = 0; i < n; ++i) {
                buf_[c][w & (buf_[c].size() - 1)] = io[c][i];
                io[c][i] = buf_[c][(w - static_cast<size_t>(lat)) & (buf_[c].size() - 1)] * gain_;
                ++w;
            }
        }
        write_ += static_cast<size_t>(n);
    }
    int latencySamples() const override { return latency_.load(); }
    bool hasActiveProcessing() const override { return active_.load(); }
    void setReportedLatency(int l)
    {
        latency_.store(l);
        processingLatency_ = l;
    }
    void setActive(bool a) { active_.store(a); }

private:
    std::atomic<int> latency_;
    int processingLatency_ = latency_.load();
    float gain_;
    std::atomic<bool> active_;
    std::vector<float> buf_[2];
    size_t write_ = 0;
};

// 大きさで動く VST の代わり。±0.1 で切る（仕様書 2.98 の EQ の順を見る）
class ClipChain final : public AudioChain {
public:
    void process(float* const* io, int n) override
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
                io[c][i] = std::clamp(io[c][i], -0.1f, 0.1f);
    }
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return true; }
};

class NanChain final : public AudioChain {
public:
    void process(float* const* io, int n) override
    {
        for (int i = 0; i < n; ++i)
            io[0][i] = std::nanf("");
    }
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return true; }
};

struct Rig {
    std::unique_ptr<MixerEngine> engine = std::make_unique<MixerEngine>();
    std::vector<float> mic, outL, outR;
    int n = 128;
    double now = 0.0;
    double sr = 48000.0;

    void prepare(double sampleRate, int block, int li, int lo, SharedAudio* shared = nullptr)
    {
        sr = sampleRate;
        n = block;
        MixerEngine::Config c;
        c.sampleRate = sampleRate;
        c.maxBlock = block;
        c.inputLatency = li;
        c.outputLatency = lo;
        engine->prepare(c, shared);
        engine->pcInput().prepare(sampleRate, sampleRate, block);
        mic.assign(static_cast<size_t>(block), 0.0f);
        outL.assign(static_cast<size_t>(block), 0.0f);
        outR.assign(static_cast<size_t>(block), 0.0f);
    }

    // mic と oke を渡して 1 ブロック進める
    void step(const float* m, const float* oke)
    {
        float* const* o = engine->okeInputBuffer();
        if (oke) {
            std::copy_n(oke, n, o[0]);
            std::copy_n(oke, n, o[1]);
        } else {
            std::fill_n(o[0], n, 0.0f);
            std::fill_n(o[1], n, 0.0f);
        }
        const float* mm = m ? m : mic.data();
        engine->processWithOke(mm, mm, outL.data(), outR.data(), n, now);
        now += static_cast<double>(n) / sr;
    }

    void settle(double seconds)
    {
        const int blocks = static_cast<int>(seconds * sr / n) + 1;
        for (int i = 0; i < blocks; ++i)
            step(nullptr, nullptr);
    }
};

double rms(const std::vector<float>& v, size_t from)
{
    double s = 0.0;
    for (size_t i = from; i < v.size(); ++i)
        s += static_cast<double>(v[i]) * v[i];
    return std::sqrt(s / static_cast<double>(v.size() - from));
}

// LUFS（仕様書 2.42）。EBU Tech 3341 の形の信号（ステレオの 1 kHz の正弦波・±0.1 LU）
struct LoudSeg {
    double db;
    double seconds;
};

void feedLoud(LoudnessMeter& m, double fs, const std::vector<LoudSeg>& segs, int blockSize = 512)
{
    double phase = 0.0;
    const double inc = 2.0 * kPi * 1000.0 / fs;
    std::vector<float> l(static_cast<size_t>(blockSize)), r(static_cast<size_t>(blockSize));
    for (const auto& s : segs) {
        const double a = s.db <= -200.0 ? 0.0 : std::pow(10.0, s.db / 20.0);
        auto left = static_cast<long long>(s.seconds * fs);
        while (left > 0) {
            const int n = static_cast<int>(left < blockSize ? left : blockSize);
            for (int i = 0; i < n; ++i) {
                l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(a * std::sin(phase));
                phase += inc;
            }
            m.process(l.data(), r.data(), n);
            left -= n;
        }
    }
}

double integratedOf(double fs, const std::vector<LoudSeg>& segs)
{
    LoudnessMeter m;
    m.prepare(fs);
    feedLoud(m, fs, segs);
    return m.integratedLufs();
}

void testLoudness()
{
    std::puts("LUFS（仕様書 2.42）");
    {
        LoudnessMeter m;
        m.prepare(48000.0);
        check(std::abs(m.preB1() - -2.69169618940638) < 1e-8 && std::abs(m.preA1() - -1.69065929318241) < 1e-8 && std::abs(m.rlbA1() - -1.99004745483398) < 1e-8, "48 kHz の K 特性が BS.1770 の表と同じ");
    }
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        const double a = integratedOf(fs, {{-23.0, 20.0}});
        const double b = integratedOf(fs, {{-33.0, 20.0}});
        check(std::abs(a + 23.0) < 0.1 && std::abs(b + 33.0) < 0.1, "−23 dBFS と −33 dBFS の正弦波が −23 と −33 LUFS", fmt("%.0f Hz", fs) + fmt(" %.2f / %.2f", a, b));
    }
    {
        const double c3 = integratedOf(48000.0, {{-36.0, 10.0}, {-23.0, 60.0}, {-36.0, 10.0}});
        check(std::abs(c3 + 23.0) < 0.1, "相対ゲートで小さい部分を数えない（Tech 3341 の 3）", fmt("%.2f", c3));
        const double c4 = integratedOf(48000.0, {{-72.0, 10.0}, {-36.0, 10.0}, {-23.0, 60.0}, {-36.0, 10.0}, {-72.0, 10.0}});
        check(std::abs(c4 + 23.0) < 0.1, "絶対ゲートでほぼ無音を数えない（Tech 3341 の 4）", fmt("%.2f", c4));
        const double rest = integratedOf(48000.0, {{-23.0, 20.0}, {-300.0, 60.0}, {-23.0, 20.0}});
        check(std::abs(rest + 23.0) < 0.1, "休憩の無音で全体が下がらない", fmt("%.2f", rest));
    }
    {
        LoudnessMeter m;
        m.prepare(48000.0);
        feedLoud(m, 48000.0, {{-300.0, 5.0}});
        check(m.integratedLufs() <= LoudnessMeter::kNoValue && m.shortTermLufs() <= LoudnessMeter::kNoValue && m.momentaryLufs() <= LoudnessMeter::kNoValue, "無音では値がない");
        check(std::abs(m.elapsedSeconds() - 5.0) < 1e-9, "測り始めてからの時間", fmt("%.3f s", m.elapsedSeconds()));
    }
    {
        LoudnessMeter m;
        m.prepare(48000.0);
        feedLoud(m, 48000.0, {{-23.0, 2.5}});
        const bool notYet = m.shortTermLufs() <= LoudnessMeter::kNoValue;
        const double momentary = m.momentaryLufs();
        feedLoud(m, 48000.0, {{-23.0, 1.0}});
        const double st = m.shortTermLufs();
        feedLoud(m, 48000.0, {{-13.0, 3.5}});
        const double st2 = m.shortTermLufs();
        check(notYet && std::abs(st + 23.0) < 0.1 && std::abs(st2 + 13.0) < 0.1, "短期は 3 秒で出て、すぐに追いつく", fmt("%.2f / %.2f", st, st2));
        check(std::abs(momentary + 23.0) < 0.1, "瞬間（0.4 秒）", fmt("%.2f", momentary));
    }
    {
        LoudnessMeter m;
        m.prepare(48000.0);
        feedLoud(m, 48000.0, {{-20.0, 1800.0}}, 4096);
        const double before = m.integratedLufs();
        feedLoud(m, 48000.0, {{-17.0, 60.0}}, 4096);
        check(std::abs(m.integratedLufs() - before - 0.14) < 0.03, "30 分の後の 1 分の +3 LU では全体が 0.14 LU ほどしか動かない", fmt("%.3f", m.integratedLufs() - before));
    }
    {
        LoudnessMeter m;
        m.prepare(48000.0);
        feedLoud(m, 48000.0, {{-13.0, 10.0}});
        m.reset();
        const bool cleared = m.integratedLufs() <= LoudnessMeter::kNoValue && m.shortTermLufs() <= LoudnessMeter::kNoValue && m.elapsedSeconds() == 0.0;
        feedLoud(m, 48000.0, {{-30.0, 10.0}});
        check(cleared && std::abs(m.integratedLufs() + 30.0) < 0.15, "測り直すと前の音を数えない", fmt("%.2f", m.integratedLufs()));
        // 開き直し（prepare）では全体を残す
        const double kept = m.integratedLufs();
        m.prepare(44100.0);
        check(std::abs(m.integratedLufs() - kept) < 1e-9 && m.shortTermLufs() <= LoudnessMeter::kNoValue, "機材を開き直しても全体は残り、短期は測り直す");
        feedLoud(m, 44100.0, {{-30.0, 10.0}});
        check(std::abs(m.integratedLufs() + 30.0) < 0.15, "レートが変わっても測り続けられる", fmt("%.2f", m.integratedLufs()));
    }
    {
        LoudnessMeter a, b;
        a.prepare(48000.0);
        b.prepare(48000.0);
        feedLoud(a, 48000.0, {{-23.0, 10.0}}, 37);
        feedLoud(b, 48000.0, {{-23.0, 10.0}}, 4096);
        check(std::abs(a.integratedLufs() - b.integratedLufs()) < 1e-6, "ブロックの大きさで値が変わらない");
    }
    {
        constexpr double inf = std::numeric_limits<double>::infinity();
        int bad = 0;
        for (double v : {std::numeric_limits<double>::quiet_NaN(), inf, -inf, 1e4, 1e30})
            for (int zeros : {0, 4799}) {
                LoudnessMeter m;
                m.prepare(48000.0);
                std::vector<float> z(static_cast<size_t>(zeros) + 1, 0.0f);
                z.back() = static_cast<float>(v);
                m.process(z.data(), z.data(), zeros + 1);
                feedLoud(m, 48000.0, {{-23.0, 5.0}});
                if (std::abs(m.shortTermLufs() + 23.0) > 0.1 || std::abs(m.integratedLufs() + 23.0) > 0.1)
                    ++bad;
            }
        check(bad == 0, "壊れた値が 1 つ来ても跡が残らない", std::to_string(bad));
    }

    // 本体の中で、OBS へ渡す音を測る
    {
        Rig r;
        r.engine->params.eqOn.store(false);
        r.engine->params.limiterOn.store(false);
        r.prepare(48000.0, 256, 200, 200);
        const double amp = std::pow(10.0, -23.0 / 20.0);
        std::vector<float> m(256);
        double phase = 0.0;
        const auto run = [&](double seconds, double gain) {
            const int blocks = static_cast<int>(seconds * 48000.0 / 256.0);
            for (int b = 0; b < blocks; ++b) {
                for (auto& v : m) {
                    v = static_cast<float>(gain * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / 48000.0;
                }
                r.step(m.data(), nullptr);
            }
        };
        run(20.0, amp);
        const auto a = r.engine->loudness();
        check(std::abs(a.integrated + 23.0f) < 0.2f && std::abs(a.shortTerm + 23.0f) < 0.1f, "配信に流す音の −23 dBFS が −23 LUFS", fmt("%.2f / %.2f", a.integrated, a.shortTerm));
        check(std::abs(a.seconds - 20.0) < 0.1, "本体で測り始めてからの時間", fmt("%.2f s", a.seconds));
        r.engine->params.masterFader.store(0.5f);
        run(5.0, amp);
        const auto half = r.engine->loudness();
        check(std::abs(half.shortTerm - (-23.0f + 20.0f * std::log10(0.5f))) < 0.2f, "配信に流す音の音量の後で測る", fmt("%.2f", half.shortTerm));
        r.engine->params.masterFader.store(1.0f);
        r.engine->params.loudnessReset.store(true);
        run(0.1, amp);
        check(!r.engine->params.loudnessReset.load() && r.engine->loudness().seconds < 0.2, "測り直しを音のスレッドが受け取る", fmt("%.2f s", r.engine->loudness().seconds));
        run(10.0, amp * std::pow(10.0, -10.0 / 20.0));
        check(std::abs(r.engine->loudness().integrated + 33.0f) < 0.2f, "測り直した後は新しい音だけ", fmt("%.2f", r.engine->loudness().integrated));
    }
}

// ---------------------------------------------------------------------------
void testPassThrough()
{
    std::puts("素通し");
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        for (int block : {64, 128, 256, 1024}) {
            // リミッターの遅延のぶんだけ遅れて、ほかは 1 ビットも変わらない（仕様書 5.8）
            for (const bool limiterOn : {false, true}) {
                Rig r;
                r.engine->params.eqOn.store(false);
                r.engine->params.limiterOn.store(limiterOn);
                r.prepare(sr, block, 200, 200);
                r.settle(0.3);
                const int delay = r.engine->limiter().latencySamples();
                std::mt19937 rng(1234);
                // ON のときは読むまでもなく上限に届かない大きさにする
                const float level = limiterOn ? 0.3f : 0.95f;
                std::uniform_real_distribution<float> d(-level, level);
                std::vector<float> m(static_cast<size_t>(block));
                std::vector<float> sent(static_cast<size_t>(delay), 0.0f);
                long long diff = 0;
                long long at = 0;
                for (int b = 0; b < 200; ++b) {
                    for (auto& v : m) {
                        v = d(rng);
                        sent.push_back(v);
                    }
                    r.step(m.data(), nullptr);
                    const float* const* t = r.engine->tap(MasterOut);
                    for (int i = 0; i < block; ++i, ++at)
                        if (t[0][i] != sent[static_cast<size_t>(at)] || t[1][i] != sent[static_cast<size_t>(at)])
                            ++diff;
                }
                check(diff == 0, std::string("⑥ がマイクとビット単位で一致（リミッター ") + (limiterOn ? "ON）" : "OFF）"), fmt("%.0f Hz", sr) + " block " + std::to_string(block) + " 差 " + std::to_string(diff));
            }
        }
    }
}

// 歌う人を真似る。聞こえたPC の音に合わせて、そのまま声を出す
void testDelayFormula()
{
    std::puts("遅延の式");
    std::mt19937 rng(42);
    int bad = 0, cases = 0;
    std::string worst;
    for (int it = 0; it < 240; ++it) {
        const double sr = (it % 3 == 0) ? 44100.0 : (it % 3 == 1) ? 48000.0 : 96000.0;
        const int block = 64 << (it % 4);
        const int li = block + static_cast<int>(rng() % 300);
        const int lo = block + static_cast<int>(rng() % 300);
        const int k = static_cast<int>(rng() % 60) - 30;
        const int v = (it % 5 == 0) ? 0 : static_cast<int>(rng() % 2000);
        const int e = (it % 7 == 0) ? 0 : static_cast<int>(rng() % 3000);
        const int m = static_cast<int>(rng() % 500);
        const bool listenPre = (it % 2) == 0;

        DelayChain chainV(v), chainE(e), chainM(m);
        Rig r;
        r.engine->params.eqOn.store(false);
        r.engine->params.limiterOn.store(false);   // 声とPC の音が重なって 2 倍になるのを見るので止める
        r.engine->params.measuredK.store(k);
        r.engine->params.monitorOn[OkePre].store(listenPre);
        r.engine->params.monitorOn[OkePost].store(!listenPre);
        r.engine->setChainBeforeStart(Column::Voice, &chainV);
        r.engine->setChainBeforeStart(Column::Oke, &chainE);
        r.engine->setChainBeforeStart(Column::Master, &chainM);
        r.prepare(sr, block, li, lo);

        const int roundTrip = li + lo + k;
        const int total = 24000;
        std::vector<float> heard(static_cast<size_t>(total + block * 2), 0.0f);
        std::vector<float> m1(static_cast<size_t>(block)), o1(static_cast<size_t>(block));
        long long voiceAt = -1, okeAt = -1, masterAt = -1;
        float masterPeak = 0.0f;
        const int clickAt = 4800;
        for (int pos = 0; pos + block <= total; pos += block) {
            for (int i = 0; i < block; ++i) {
                const int t = pos + i;
                o1[static_cast<size_t>(i)] = t == clickAt ? 1.0f : 0.0f;
                m1[static_cast<size_t>(i)] = t >= roundTrip ? heard[static_cast<size_t>(t - roundTrip)] : 0.0f;
            }
            r.step(m1.data(), o1.data());
            const float* const* listen = r.engine->tap(listenPre ? OkePre : OkePost);
            const float* const* vb = r.engine->voiceBus();
            const float* const* ob = r.engine->okeBus();
            const float* const* mb = r.engine->tap(MasterOut);
            for (int i = 0; i < block; ++i) {
                heard[static_cast<size_t>(pos + i)] = listen[0][i];
                if (vb[0][i] > 0.5f && voiceAt < 0)
                    voiceAt = pos + i;
                if (ob[0][i] > 0.5f && okeAt < 0)
                    okeAt = pos + i;
                if (mb[0][i] > masterPeak) {
                    masterPeak = mb[0][i];
                    masterAt = pos + i;
                }
            }
        }
        ++cases;
        const long long gap = voiceAt - okeAt;
        // 声とPC の音が同じ位置で重なり、マスターでは 2 倍になる
        const bool ok = voiceAt >= 0 && okeAt >= 0 && std::llabs(gap) <= 1 && masterPeak > 1.9f && masterAt == okeAt + m + r.engine->limiter().latencySamples();
        if (!ok) {
            ++bad;
            if (worst.empty())
                worst = "li=" + std::to_string(li) + " lo=" + std::to_string(lo) + " k=" + std::to_string(k) + " v=" + std::to_string(v) + " e=" + std::to_string(e) + " voice=" + std::to_string(voiceAt) + " oke=" + std::to_string(okeAt) + " masterPeak=" + std::to_string(masterPeak);
        }
    }
    check(bad == 0, "声とPC の音が ±1 サンプルで揃う", std::to_string(cases) + " 通り " + worst);

    // 表の例：Li＋Lo＋K＝480（10 ms）、V＝240（5 ms）、E＝960（20 ms）
    {
        DelayChain chainV(240), chainE(960);
        Rig r;
        r.engine->params.eqOn.store(false);
        r.engine->params.monitorOn[OkePre].store(true);
        r.engine->params.monitorOn[OkePost].store(false);
        r.engine->setChainBeforeStart(Column::Voice, &chainV);
        r.engine->setChainBeforeStart(Column::Oke, &chainE);
        r.prepare(48000.0, 128, 240, 240);
        auto i4 = r.engine->latencyInfo();
        check(i4.d == 0 && i4.w == 240, "仕様書の例 ④（D 0・W 5 ms）", "D " + std::to_string(i4.d) + " W " + std::to_string(i4.w));
        r.engine->params.monitorOn[OkePre].store(false);
        r.engine->params.monitorOn[OkePost].store(true);
        r.settle(0.3);
        auto i5 = r.engine->latencyInfo();
        check(i5.d == 720 && i5.w == 0, "仕様書の例 ⑤（D 15 ms・W 0）", "D " + std::to_string(i5.d) + " W " + std::to_string(i5.w));
    }

    // 音量が 0 の④は聞こえていない扱い
    {
        DelayChain chainE(960);
        Rig r;
        r.engine->params.monitorOn[OkePre].store(true);
        r.engine->params.monitorGain[OkePre].store(0.0f);
        r.engine->params.monitorOn[OkePost].store(true);
        r.engine->setChainBeforeStart(Column::Oke, &chainE);
        r.prepare(48000.0, 128, 240, 240);
        auto i = r.engine->latencyInfo();
        check(i.t == 960 && i.d == 480, "音量 −∞ の④は聞こえていない扱い", "T " + std::to_string(i.t) + " D " + std::to_string(i.d));
    }
}

void testEq()
{
    std::puts("内蔵 EQ");
    for (double sr : {44100.0, 48000.0, 96000.0}) {
        BuiltInEq eq;
        eq.prepare(sr);
        eq.setOnNow(true);
        auto gainAt = [&](double f) {
            BuiltInEq e = eq;
            const int total = static_cast<int>(sr);
            std::vector<float> l(static_cast<size_t>(total)), r(static_cast<size_t>(total)), in(static_cast<size_t>(total));
            for (int i = 0; i < total; ++i)
                in[static_cast<size_t>(i)] = l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(2.0 * kPi * f * i / sr));
            float* io[2] = {l.data(), r.data()};
            e.process(io, total);
            return 20.0 * std::log10(rms(l, static_cast<size_t>(total / 2)) / rms(in, static_cast<size_t>(total / 2)));
        };
        const double g = gainAt(1500.0);
        check(std::abs(g + 5.0) <= 0.05, "1.5 kHz で −5.0 ±0.05 dB", fmt("%.0f Hz:", sr) + fmt(" %.3f dB", g));
        const double lo = gainAt(50.0);
        const double hi = gainAt(16000.0);
        check(std::abs(lo) < 0.5 && std::abs(hi) < 0.8, "離れた周波数はほぼ変えない", fmt("50 Hz %.2f dB", lo) + fmt(" / 16 kHz %.2f dB", hi));
    }
    // OFF はビット単位で素通し
    BuiltInEq eq;
    eq.prepare(48000.0);
    eq.setOnNow(false);
    std::vector<float> l(4096), r(4096), o(4096);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> d(-1.0f, 1.0f);
    for (size_t i = 0; i < 4096; ++i)
        o[i] = l[i] = r[i] = d(rng);
    float* io[2] = {l.data(), r.data()};
    eq.process(io, 4096);
    check(l == o && r == o, "OFF はビット単位で素通し");
}

void testMonitors()
{
    std::puts("モニター");
    Rig r;
    DelayChain chainV(0, 0.5f), chainE(0, 2.0f), chainA(0, 0.25f), chainM(0, 0.5f);
    r.engine->params.eqOn.store(false);
    r.engine->params.headphones.store(1.0f);
    r.engine->params.send.store(1.0f);
    r.engine->setChainBeforeStart(Column::Voice, &chainV);
    r.engine->setChainBeforeStart(Column::Oke, &chainE);
    r.engine->setChainBeforeStart(Column::Aux, &chainA);
    r.engine->setChainBeforeStart(Column::Master, &chainM);
    r.prepare(48000.0, 128, 200, 200);
    for (auto& o : r.engine->params.monitorOn)
        o.store(false);

    std::vector<float> m(128), ok(128);
    double pm = 0.0, po = 0.0;
    auto feed = [&]() {
        for (int i = 0; i < 128; ++i) {
            m[static_cast<size_t>(i)] = static_cast<float>(0.4 * std::sin(pm));
            ok[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(po));
            pm += 2.0 * kPi * 1000.0 / 48000.0;
            po += 2.0 * kPi * 3000.0 / 48000.0;
        }
        r.step(m.data(), ok.data());
    };
    for (int i = 0; i < 40; ++i)
        feed();

    struct Expect {
        MonitorPoint p;
        const char* name;
    };
    for (Expect e : {Expect{VoicePre, "①"}, Expect{VoicePost, "②"}, Expect{ReverbReturn, "③"}, Expect{OkePre, "④"}, Expect{OkePost, "⑤"}, Expect{MasterOut, "⑥"}}) {
        for (auto& o : r.engine->params.monitorOn)
            o.store(false);
        r.engine->params.monitorOn[e.p].store(true);
        for (int i = 0; i < 40; ++i)
            feed();
        double diff = 0.0;
        const float* const* t = r.engine->tap(e.p);
        for (int i = 0; i < 128; ++i)
            diff = std::max(diff, static_cast<double>(std::abs(r.outL[static_cast<size_t>(i)] - t[0][i])));
        check(diff < 1e-5, std::string(e.name) + " だけを点灯するとその音だけが聞こえる", fmt("差 %.1e", diff));
    }

    // レベルで経路を確かめる
    for (auto& o : r.engine->params.monitorOn)
        o.store(false);
    for (int i = 0; i < 40; ++i)
        feed();
    auto peak = [&](MonitorPoint p) {
        float v = 0.0f;
        for (int b = 0; b < 40; ++b) {
            feed();
            for (int i = 0; i < 128; ++i)
                v = std::max(v, std::abs(r.engine->tap(p)[0][i]));
        }
        return static_cast<double>(v);
    };
    check(std::abs(peak(VoicePre) - 0.4) < 0.01, "① は VST 前の声");
    check(std::abs(peak(VoicePost) - 0.2) < 0.01, "② は VST 後の声");
    check(std::abs(peak(ReverbReturn) - 0.05) < 0.01, "③ は VST 後の声をリバーブへ送った戻りだけ");
    check(std::abs(peak(OkePre) - 0.2) < 0.01, "④ は VST 前のPC の音");
    check(std::abs(peak(OkePost) - 0.4) < 0.01, "⑤ は VST 後のPC の音");

    // 全部消すと無音
    double silent = 0.0;
    for (int b = 0; b < 20; ++b) {
        feed();
        for (float v : r.outL)
            silent = std::max(silent, static_cast<double>(std::abs(v)));
    }
    check(silent == 0.0, "全部消灯で無音");
}

void testMuteAndAux()
{
    std::puts("配信ミュートとリバーブトラック");
    {
        Rig r;
        DelayChain chainA(0, 0.5f);
        r.engine->params.eqOn.store(false);
        r.engine->params.send.store(1.0f);
        r.engine->setChainBeforeStart(Column::Aux, &chainA);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f), ok(128, 0.125f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        const float withVoice = r.engine->tap(MasterOut)[0][0];
        check(std::abs(withVoice - (0.25f + 0.125f + 0.125f)) < 1e-4, "マスターは声＋戻り＋PC の音", fmt("%.4f", withVoice));

        r.engine->params.voiceMute.store(true);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        const float muted = r.engine->tap(MasterOut)[0][0];
        check(std::abs(muted - 0.125f) < 1e-6, "声のミュートで声と戻りがマスターから消える", fmt("%.4f", muted));
        check(r.engine->tap(VoicePre)[0][0] == 0.25f && r.engine->tap(VoicePost)[0][0] == 0.25f, "声のミュートでも①②は聞こえたまま");
        check(std::abs(r.engine->tap(ReverbReturn)[0][0] - 0.125f) < 1e-6, "声のミュートでも③は聞こえたまま");

        r.engine->params.voiceMute.store(false);
        r.engine->params.okeMute.store(true);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.375f) < 1e-5, "PC の音のミュートでPC の音がマスターから消える");
        check(r.engine->tap(OkePre)[0][0] == 0.125f && r.engine->tap(OkePost)[0][0] == 0.125f, "PC の音のミュートでも④⑤は聞こえたまま");

        r.engine->params.okeMute.store(false);
        r.engine->params.voiceFader.store(0.0f);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        check(r.engine->tap(ReverbReturn)[0][0] == 0.0f, "声のフェーダーを下げるとリバーブも下がる（センドはフェーダーの後）");
    }
    {
        Rig r;
        r.engine->params.send.store(1.0f);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->tap(ReverbReturn)[0][0] == 0.0f, "リバーブトラックが空なら無音");
    }
    {
        Rig r;
        DelayChain off(0, 1.0f, false);
        r.engine->params.send.store(1.0f);
        r.engine->setChainBeforeStart(Column::Aux, &off);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->tap(ReverbReturn)[0][0] == 0.0f, "リバーブトラックが全部 OFF なら無音");
        off.setActive(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->tap(ReverbReturn)[0][0] == 0.25f, "ON にすると戻りが出る");
    }
}

double maxStep(const std::vector<float>& v, size_t from)
{
    double m = 0.0;
    for (size_t i = from + 1; i < v.size(); ++i)
        m = std::max(m, static_cast<double>(std::abs(v[i] - v[i - 1])));
    return m;
}

void testNoClicks()
{
    std::puts("切り替えのクリック");
    const double natural = 2.0 * kPi * 1000.0 / 48000.0 * 0.5;
    auto run = [&](const char* name, auto action, double allowed) {
        Rig r;
        DelayChain chainE(480);
        r.engine->setChainBeforeStart(Column::Oke, &chainE);
        r.engine->params.eqOn.store(false);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128), ok(128), recorded;
        double phase = 0.0;
        const int total = 60;
        for (int b = 0; b < total * 3; ++b) {
            for (int i = 0; i < 128; ++i) {
                ok[static_cast<size_t>(i)] = m[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                phase += 2.0 * kPi * 1000.0 / 48000.0;
            }
            if (b == total)
                action(*r.engine);
            r.step(m.data(), ok.data());
            if (b >= total - 4)
                recorded.insert(recorded.end(), r.engine->okeBus()[0], r.engine->okeBus()[0] + 128);
        }
        const double ms = maxStep(recorded, 0);
        check(ms <= natural * allowed, name, fmt("最大の段差 %.4f", ms) + fmt(" / 普段 %.4f", natural));
    };
    run("④⑤の切り替え", [](MixerEngine& e) { e.params.monitorOn[OkePre].store(true); e.params.monitorOn[OkePost].store(false); }, 1.3);
    run("内蔵 EQ の ON", [](MixerEngine& e) { e.params.eqOn.store(true); }, 1.3);
    run("PC の音のミュート", [](MixerEngine& e) { e.params.okeMute.store(true); }, 1.3);
    run("PC の音のフェーダー −12 dB", [](MixerEngine& e) { e.params.okeFader.store(0.25f); }, 1.3);
}

void testChainSwap()
{
    std::puts("VST の抜き差し");
    for (int latency : {0, 480, 2400}) {
        Rig r;
        auto* next = new DelayChain(latency);
        r.engine->params.eqOn.store(false);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.5f);
        for (int i = 0; i < 80; ++i)
            r.step(m.data(), nullptr);
        r.engine->requestChainSwap(Column::Voice, next);
        int silentFrames = 0, total = 0;
        bool finite = true;
        for (int i = 0; i < 400; ++i) {
            r.step(m.data(), nullptr);
            const float* t = r.engine->tap(VoicePost)[0];
            for (int k = 0; k < 128; ++k) {
                if (t[k] < 0.01f)
                    ++silentFrames;
                finite = finite && std::isfinite(t[k]);
            }
            total += 128;
        }
        const double cutMs = silentFrames * 1000.0 / 48000.0;
        // 仕様書 6.3：約 50 ms＋VST の遅延
        const double limit = 50.0 + latency * 1000.0 / 48000.0;
        check(cutMs <= limit && finite, "声の VST を足したときの切れ", "遅延 " + std::to_string(latency) + fmt(" で %.1f ms", cutMs) + fmt("（上限 %.1f ms）", limit));
        check(r.engine->tap(VoicePost)[0][0] == 0.5f, "入れ替えの後は元の音量に戻る");
        auto info = r.engine->latencyInfo();
        check(info.v == latency, "遅延の計算に反映される", "V " + std::to_string(info.v));
        check(info.d == 400 + latency, "揃える遅延が増える", "D " + std::to_string(info.d));
        check(!r.engine->isSwapInProgress(Column::Voice), "入れ替えが終わる");
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
        delete next;
    }

    // 外した並びは音のスレッドが手放してから返る
    {
        Rig r;
        DelayChain first(0), second(0);
        r.engine->setChainBeforeStart(Column::Master, &first);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.5f);
        r.engine->requestChainSwap(Column::Master, &second);
        check(r.engine->takeRetiredChain(Column::Master) == nullptr, "入れ替えの途中では返らない");
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->takeRetiredChain(Column::Master) == &first, "入れ替えの後に古い並びが返る");
        check(r.engine->takeRetiredChain(Column::Master) == nullptr, "2 回は返らない");
    }

    // VST 自身の遅延の変化
    {
        Rig r;
        DelayChain chain(0);
        r.engine->setChainBeforeStart(Column::Oke, &chain);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.5f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), m.data());
        chain.setReportedLatency(960);
        for (int i = 0; i < 200; ++i)
            r.step(m.data(), m.data());
        auto info = r.engine->latencyInfo();
        check(info.e == 960, "VST 自身の遅延の変化を反映する", "E " + std::to_string(info.e) + " D " + std::to_string(info.d));
    }
}

void testBadAudio()
{
    std::puts("壊れた音");
    Rig r;
    NanChain nan;
    r.engine->setChainBeforeStart(Column::Voice, &nan);
    r.prepare(48000.0, 128, 200, 200);
    std::vector<float> m(128, 0.5f);
    bool finite = true;
    for (int i = 0; i < 200; ++i) {
        r.step(m.data(), nullptr);
        for (int k = 0; k < 128; ++k) {
            finite = finite && std::isfinite(r.engine->tap(MasterOut)[0][k]) && std::isfinite(r.engine->tap(VoicePost)[0][k]) && std::isfinite(r.outL[static_cast<size_t>(k)]);
        }
    }
    check(finite, "NaN が外へ出ない");
    check(r.engine->badBlockCount() > 0, "異常を数える", std::to_string(r.engine->badBlockCount()));
}

// 2026-11-08 の検査で見つけた PC の音の受け口の不具合
// 音の中に自分のサンプルの番号（4800 で割った余り）を入れて、出てきた時刻との差から遅れを測る
struct StampRig {
    PcInput in;
    int block;
    std::vector<float> l = std::vector<float>(480), r = std::vector<float>(480), ol, orr;
    double now = 1000.0;
    long long packet = 0;
    bool playing = true;
    bool stamps = true;
    bool holdPackets = false;   // 受け取りのスレッドも止まっている。届いていないパケットは後でまとめて届く
    int badStamps = 0;   // この数だけ時刻のないパケットを送る

    StampRig(int blockSize, bool hold) : block(blockSize), ol(static_cast<size_t>(blockSize)), orr(static_cast<size_t>(blockSize))
    {
        in.setHoldTarget(hold);
        in.prepare(48000.0, 48000.0, blockSize);
        packet = static_cast<long long>(now / 0.01) + 1;
    }

    double latency() const
    {
        std::vector<double> lat;
        for (int i = 0; i < block; ++i) {
            const double v = ol[static_cast<size_t>(i)];
            if (v < 0.05 || v > 0.95)
                continue;
            const double outTime = now + static_cast<double>(i) / 48000.0;
            double idx = std::floor(outTime * 48000.0);
            idx -= std::fmod(idx, 4800.0) - v * 4800.0;
            if (idx > outTime * 48000.0)
                idx -= 4800.0;
            lat.push_back(outTime - idx / 48000.0);
        }
        if (lat.empty())
            return -1.0;
        std::nth_element(lat.begin(), lat.begin() + static_cast<long>(lat.size() / 2), lat.end());
        return lat[lat.size() / 2];
    }

    // pulling が false の間は機材が止まっている（Windows は送り続ける）
    void run(double seconds, bool pulling = true, std::vector<double>* trace = nullptr)
    {
        const double end = now + seconds;
        while (now < end) {
            while (!holdPackets && static_cast<double>(packet) * 0.01 + 0.010 <= now) {
                if (playing) {
                    const long long first = packet * 480;
                    for (int i = 0; i < 480; ++i)
                        l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(std::fmod(static_cast<double>(first + i), 4800.0) / 4800.0);
                    const bool good = stamps && badStamps == 0;
                    if (badStamps > 0)
                        --badStamps;
                    in.push(l.data(), r.data(), 480, static_cast<double>(packet) * 0.01 + 0.010, good ? static_cast<double>(packet) * 0.01 : -1.0, good ? first : -1);
                }
                ++packet;
            }
            if (pulling) {
                in.pull(ol.data(), orr.data(), block, now);
                if (trace != nullptr)
                    trace->push_back(latency());
            }
            now += static_cast<double>(block) / 48000.0;
        }
    }

    double average(double seconds)
    {
        std::vector<double> trace;
        run(seconds, true, &trace);
        double sum = 0.0;
        int count = 0;
        for (double v : trace)
            if (v > 0.0) {
                sum += v;
                ++count;
            }
        return count > 0 ? sum / count : -1.0;
    }
};

// 2026-11-08 の検査で見つけたミキサーの中心の不具合
float biggestStep(const float* x, int n, float& prev)
{
    float worst = 0.0f;
    for (int i = 0; i < n; ++i) {
        worst = std::max(worst, std::abs(x[i] - prev));
        prev = x[i];
    }
    return worst;
}

void testAuditEngine()
{
    std::puts("ミキサーの中心の直し（2026-11-08 の検査）");
    // 1-3：その列の揃えの遅延が変わる VST の抜き差しでもプチッと鳴らない
    for (const bool direct : {false, true}) {
        for (const int latency : {1024, 0}) {
            Rig r;
            r.engine->params.eqOn.store(false);
            r.engine->params.limiterOn.store(false);
            r.engine->params.okeDirect.store(direct);
            r.prepare(48000.0, 256, 200, 200);
            auto* chain = new DelayChain(latency);
            std::vector<float> m(256);
            double phase = 0.0;
            float prev = 0.0f, worst = 0.0f;
            int silent = 0, wBefore = 0;
            for (int b = 0; b < 1400; ++b) {
                for (auto& v : m) {
                    v = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / 48000.0;
                }
                if (b == 400) {
                    wBefore = r.engine->latencyInfo().w;
                    r.engine->requestChainSwap(Column::Voice, chain);
                }
                if (b == 900)
                    r.engine->requestChainSwap(Column::Voice, nullptr);   // 外すとき
                r.step(m.data(), nullptr);
                const float step = biggestStep(r.engine->tap(MasterOut)[0], 256, prev);
                if (b > 200)
                    worst = std::max(worst, step);
                if (b >= 400 && b < 500)
                    for (int k = 0; k < 256; ++k)
                        silent += std::abs(r.engine->tap(VoicePost)[0][k]) < 0.01f ? 1 : 0;
            }
            const double cutMs = silent * 1000.0 / 48000.0;
            // 切れる長さ：絞る 10 ms＋遅延線の音が出きるまで（その列の揃えの遅延）＋VST の遅延＋立ち上げ 30 ms（仕様書 6.3）
            const double drainMs = wBefore * 1000.0 / 48000.0;
            check(worst < 0.1f && cutMs < 60.0 + drainMs + latency * 1000.0 / 48000.0, "VST の抜き差しで揃えの遅延が変わってもプチッと鳴らない",
                  std::string(direct ? "直接" : "別の再生先") + "・遅延 " + std::to_string(latency) + fmt("：段差 %.3f", worst) + fmt("（ふだん 0.065）・切れ %.1f ms", cutMs));
            r.engine->setChainBeforeStart(Column::Voice, nullptr);
            (void) r.engine->takeRetiredChain(Column::Voice);
            delete chain;
        }
    }

    // 2-3：遅延のクロスフェードの途中でもう一度変えても段差が出ない
    {
        float worstAll = 0.0f;
        for (int restart = 51; restart <= 64; ++restart) {
            StereoDelay d;
            d.prepare(4800, 960);
            std::vector<float> a(64), b(64);
            float* io[2] = {a.data(), b.data()};
            double phase = 0.0;
            float prev = 0.0f;
            for (int blk = 0; blk < 200; ++blk) {
                for (int i = 0; i < 64; ++i) {
                    a[static_cast<size_t>(i)] = b[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * 440.0 / 48000.0;
                }
                if (blk == 50)
                    d.setDelay(480);
                if (blk == restart)
                    d.setDelay(960);
                d.process(io, 64);
                const float s = biggestStep(a.data(), 64, prev);
                if (blk > 10)
                    worstAll = std::max(worstAll, s);
            }
            check(d.delay() == 960 && d.longest() == 960, "クロスフェードの後で次の値へ移る");
        }
        check(worstAll < 0.05f, "遅延のクロスフェードの途中で次の値を頼んでも段差が出ない", fmt("%.3f（正弦波の 1 サンプルの差は最大 0.029）", worstAll));
    }

    // 2-5：左右別から「1 つ」に戻しても、右の声と残響が途中で切れない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        DelayChain left(1024);
        r.engine->setChainBeforeStart(Column::Voice, &left);
        r.prepare(48000.0, 256, 200, 200);
        p.stripFx[stripFxOfVoice(1)].reverbOn.store(true);
        p.stripFx[stripFxOfVoice(1)].reverbAmount.store(1.0f);
        std::vector<float> m(256);
        double phase = 0.0;
        float prev = 0.0f, worst = 0.0f;
        for (int b = 0; b < 800; ++b) {
            for (auto& v : m) {
                v = static_cast<float>(0.3 * std::sin(phase));
                phase += 2.0 * kPi * 500.0 / 48000.0;
            }
            if (b == 400)
                p.voiceSplit.store(false);
            r.step(m.data(), nullptr);
            const float s = std::max(biggestStep(r.engine->tap(MasterOut)[1], 256, prev), 0.0f);
            if (b > 300)
                worst = std::max(worst, s);
        }
        check(worst < 0.1f, "「1 つ」に戻すとき右の声と残響を絞ってから止める", fmt("段差 %.3f", worst));
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
    }

    // 4-3：左右別でも、センドの戻りが声と同じ時刻に届く
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.voiceFaders[1].store(0.0f);   // 右の声は出さない
        p.sendAmount[0][0].store(1.0f);
        p.sendAmount[1][0].store(0.0f);
        DelayChain right(1024), send(0, 0.5f);
        r.engine->setChainBeforeStart(Column::VoiceRight, &right);
        r.engine->setChainBeforeStart(sendColumn(0), &send);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256, 0.0f);
        for (int b = 0; b < 200; ++b)
            r.step(m.data(), nullptr);
        m[10] = 0.5f;
        std::vector<int> hits;
        long long at = 0;
        for (int b = 0; b < 40; ++b) {
            r.step(m.data(), nullptr);
            m[10] = 0.0f;
            const float* out = r.engine->tap(MasterOut)[0];
            for (int k = 0; k < 256; ++k, ++at)
                if (std::abs(out[k]) > 0.05f)
                    hits.push_back(static_cast<int>(at));
        }
        check(hits.size() == 1, "左右別でセンドの戻りが声と同じサンプルに届く", hits.size() >= 2 ? "差 " + std::to_string(hits[1] - hits[0]) + " サンプル" : std::to_string(hits.size()) + " か所");
        r.engine->setChainBeforeStart(Column::VoiceRight, nullptr);
        r.engine->setChainBeforeStart(sendColumn(0), nullptr);
    }

    // 4-4：ポン出しとセンドのメーターも、ほかの列と同じくフェーダーの後
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[2].store(SlotPad);
        p.slotEqOn[2].store(false);
        p.sendReturn[2].store(0.5f);
        r.prepare(48000.0, 128, 200, 200);
        PadSound sound;
        sound.left.assign(48000, 0.4f);
        sound.right = sound.left;
        r.engine->pads(2).setSound(0, &sound);
        for (int i = 0; i < 40; ++i)
            r.step(nullptr, nullptr);
        r.engine->pads(2).trigger(0);
        for (int i = 0; i < 100; ++i)
            r.step(nullptr, nullptr);
        (void) r.engine->meterSendL[2].readAndReset();
        r.step(nullptr, nullptr);
        const float meter = r.engine->meterSendL[2].readAndReset();
        check(std::abs(meter - 0.2f) < 0.01f, "ポン出しのメーターはフェーダーの後の大きさ", fmt("0.4 の音でフェーダー −6 dB のとき %.3f", meter));
        r.engine->pads(2).setSound(0, nullptr);
        r.step(nullptr, nullptr);
    }

    // 2-7：別の出力を入れ直しても、声だけのリミッターに前の音が残らない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.extraActive.store(true);
        p.extraVoiceOnly.store(true);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> loud(128, 0.95f), quiet(128, 0.0f);
        for (int b = 0; b < 400; ++b)
            r.step(loud.data(), nullptr);
        p.extraActive.store(false);
        for (int b = 0; b < 400; ++b)
            r.step(quiet.data(), nullptr);
        p.extraActive.store(true);
        float stale = 0.0f;
        for (int b = 0; b < 3; ++b) {
            r.step(quiet.data(), nullptr);
            for (int k = 0; k < 128; ++k)
                stale = std::max(stale, std::abs(r.engine->extraOutput()[0][k]));
        }
        check(stale < 0.001f, "別の出力を入れ直したときに前の音が出ない", fmt("%.4f", stale));
    }
}

void testAuditPcInput()
{
    std::puts("PC の音の受け口の直し（2026-11-08 の検査）");
    // 1-1：別の再生先から取るとき、機材が止まっていた間に溜まった音を捨てる
    for (double gap : {0.2, 0.5, 1.0, 2.0}) {
        StampRig r(256, false);
        r.run(30.0);
        const double before = r.average(2.0);
        r.run(gap, false);
        r.in.markStreamStart();
        r.run(0.2);
        const double after = r.average(1.0);
        check(std::abs(after - before) < 0.003 && r.in.stats().overflows == 0 && r.in.stats().underruns == 0, "機材を開き直しても PC の音が止まる前と同じ遅れに戻る", fmt("止まった %.1f 秒", gap) + fmt("：前 %.1f ms", before * 1000.0) + fmt(" 後 %.1f ms", after * 1000.0));
    }
    {
        // 開き直しでなければ捨てない（ふだんの揺れで音を捨てない）
        StampRig r(256, false);
        r.run(30.0);
        const double before = r.average(2.0);
        r.run(0.03, false);   // 音のスレッドが少し遅れただけ
        r.run(0.2);
        check(r.average(1.0) - before > 0.015 && r.in.stats().overflows == 0, "動き出しでないときは音を捨てない（今までどおり速さで詰める）");
    }
    // 1-2：時刻で揃えるとき、再開の直後から元の遅れで鳴る
    for (int block : {256, 1024}) {
        StampRig r(block, true);
        r.run(40.0);
        const double base = r.average(2.0);
        double worst = 0.0;
        for (int round = 0; round < 8; ++round) {
            r.playing = false;
            r.run(3.0);
            r.playing = true;
            std::vector<double> after;
            r.run(0.5, true, &after);
            for (double v : after)
                if (v > 0.0) {
                    worst = std::max(worst, std::abs(v - base));
                    break;
                }
            r.run(16.5);
        }
        check(worst < 0.001, "直接：PC の再生を止めて再開した直後の遅れが変わらない", "ブロック " + std::to_string(block) + fmt("：一番ずれて %.2f ms", worst * 1000.0));
    }
    {
        // 時刻で揃えるときも、機材の開き直しで溜まった分は時刻に合わせ直す
        StampRig r(256, true);
        r.run(40.0);
        const double base = r.average(2.0);
        r.run(0.5, false);
        r.in.markStreamStart();
        r.run(0.3);
        check(std::abs(r.average(1.0) - base) < 0.001, "直接：機材を開き直しても遅れが戻る", fmt("%.2f ms", (r.average(1.0) - base) * 1000.0));
    }
    // 2-9：時刻が 20 回以上読めなかった後に戻っても、ずれが残らない
    {
        StampRig r(256, true);
        r.run(40.0);
        const double base = r.average(2.0);
        r.badStamps = 40;
        r.run(1.0);
        r.run(5.0);
        const double after = r.average(10.0);
        check(std::abs(after - base) < 0.001 && std::abs(r.in.stats().correctionPpm) < 100.0, "時刻が続けて読めなかった後に戻ってもずれが残らない", fmt("%.2f ms", (after - base) * 1000.0) + fmt(" 補正 %.0f ppm", r.in.stats().correctionPpm));
    }
    // 2-8：レートを下げるときは折り返しを防ぐ
    for (const auto& [in, out] : std::initializer_list<std::pair<double, double>>{{192000.0, 48000.0}, {192000.0, 44100.0}, {96000.0, 48000.0}}) {
        const auto measure = [&](double hz) {
            VariableResampler rs;
            rs.prepare(PcInput::resamplerConfig(in, out));
            std::vector<float> x(4096), y(4096);
            const float* src[2] = {x.data(), x.data()};
            float* dst[2] = {y.data(), y.data()};
            double phase = 0.0, sum = 0.0;
            long long count = 0;
            for (int b = 0; b < 200; ++b) {
                for (auto& v : x) {
                    v = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * hz / in;
                }
                rs.push(src, 4096);
                const int made = rs.pull(dst, static_cast<int>(4096 * out / in) - 4, in / out);
                if (b > 20)
                    for (int i = 0; i < made; ++i) {
                        sum += static_cast<double>(y[static_cast<size_t>(i)]) * y[static_cast<size_t>(i)];
                        ++count;
                    }
            }
            return 20.0 * std::log10(std::sqrt(sum / std::max<long long>(1, count)) / (0.5 / std::sqrt(2.0)) + 1e-12);
        };
        const double pass = measure(18000.0);
        const double alias = measure(out * 0.5 + 3000.0);
        check(pass > -0.5 && alias < -80.0, "PC の音のレートを下げても 18 kHz を通して折り返さない", fmt("%.0f", in / 1000.0) + fmt(" → %.1f kHz", out / 1000.0) + fmt("：18 kHz %.2f dB", pass) + fmt(" 折り返し %.1f dB", alias));
    }
}

void testPcInput()
{
    std::puts("PC の音のバッファ");
    // Babyface Pro の実測に合わせた届き方：10 ms ごと、約 5 % は 20 ms 空いて次に 2 つまとめて届く
    auto simulate = [](double seconds, double asioPpm, double wasapiPpm, int block, double extraGapChance, PcInput::Stats& out, double& maxJump, double startMeasureAt) {
        PcInput pc;
        const double sr = 48000.0;
        pc.prepare(sr, sr, block);
        std::mt19937 rng(99);
        std::uniform_real_distribution<double> uni(0.0, 1.0);
        const double packetPeriod = 0.010 / (1.0 + wasapiPpm * 1e-6);
        const double blockPeriod = block / sr / (1.0 + asioPpm * 1e-6);
        std::vector<float> l(480), r(480), ol(static_cast<size_t>(block)), orr(static_cast<size_t>(block));
        double nextPacket = 0.0, nextBlock = 0.0;
        double phase = 0.0;
        const double inc = 2.0 * kPi * 1000.0 / sr;
        double pendingDelay = 0.0;
        float last = 0.0f;
        maxJump = 0.0;
        double t = 0.0;
        while (t < seconds) {
            if (nextPacket + pendingDelay <= nextBlock) {
                t = nextPacket + pendingDelay;
                const int packets = 1;
                for (int p = 0; p < packets; ++p) {
                    for (int i = 0; i < 480; ++i) {
                        l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                        phase += inc;
                    }
                    pc.push(l.data(), r.data(), 480, t);
                }
                nextPacket += packetPeriod;
                // 遅れて届いた後の次のパケットは、すぐ来る
                pendingDelay = uni(rng) < 0.05 ? packetPeriod : 0.0;
                if (extraGapChance > 0.0 && uni(rng) < extraGapChance)
                    pendingDelay = 0.040;
            } else {
                t = nextBlock;
                pc.pull(ol.data(), orr.data(), block, t);
                if (t > startMeasureAt) {
                    for (int i = 0; i < block; ++i) {
                        maxJump = std::max(maxJump, static_cast<double>(std::abs(ol[static_cast<size_t>(i)] - last)));
                        last = ol[static_cast<size_t>(i)];
                    }
                } else {
                    last = ol[static_cast<size_t>(block - 1)];
                }
                nextBlock += blockPeriod;
            }
        }
        out = pc.stats();
    };

    const double natural = 2.0 * kPi * 1000.0 / 48000.0 * 0.5;
    for (int block : {128, 256}) {
        PcInput::Stats s;
        double jump = 0.0;
        simulate(300.0, 32.0, 29.0, block, 0.0, s, jump, 2.0);
        check(s.underruns == 0, "Babyface の届き方で音切れなし", "block " + std::to_string(block) + " 音切れ " + std::to_string(s.underruns));
        check(s.targetMs < 35.0, "バッファの目標が詰まる", fmt("目標 %.1f ms", s.targetMs) + fmt(" 残量 %.1f ms", s.fillMs) + fmt(" 補正 %.1f ppm", s.correctionPpm));
        check(s.targetMs >= s.floorMs - 0.01, "目標は床を下回らない", fmt("床 %.1f ms", s.floorMs) + fmt(" 最長の間隔 %.1f ms", s.maxGapMs));
        check(jump <= natural * 1.05, "音が滑らか", fmt("最大の段差 %.4f", jump) + fmt(" / 普段 %.4f", natural));
    }
    // 別の時計（HDMI やオンボードを想定）
    {
        PcInput::Stats s;
        double jump = 0.0;
        simulate(300.0, 32.0, -120.0, 256, 0.0, s, jump, 2.0);
        check(s.underruns == 0 && std::abs(s.correctionPpm) < 300.0, "時計が 152 ppm 違っても音切れなし", fmt("補正 %.1f ppm", s.correctionPpm) + fmt(" 残量 %.1f ms", s.fillMs));
    }
    // 大きな揺れが来たら増やして、音切れが止まる
    {
        PcInput::Stats s;
        double jump = 0.0;
        simulate(300.0, 32.0, 29.0, 256, 0.001, s, jump, 2.0);
        check(s.underruns <= 3, "大きな揺れでは目標を増やして落ち着く", "音切れ " + std::to_string(s.underruns) + fmt(" 目標 %.1f ms", s.targetMs) + fmt(" 床 %.1f ms", s.floorMs));
    }
    // 何も鳴っていない間は音切れとして数えない
    {
        PcInput pc;
        pc.prepare(48000.0, 48000.0, 128);
        std::vector<float> l(480, 0.1f), r(480, 0.1f), ol(128), orr(128);
        double t = 0.0;
        const double block = 128.0 / 48000.0;
        double nextPacket = 0.0;
        for (double end = 0.0; t < 2.0; t += block) {
            (void) end;
            while (nextPacket <= t) {
                pc.push(l.data(), r.data(), 480, nextPacket);
                nextPacket += 0.010;
            }
            pc.pull(ol.data(), orr.data(), 128, t);
        }
        for (; t < 4.0; t += block)
            pc.pull(ol.data(), orr.data(), 128, t);
        const auto s1 = pc.stats();
        check(s1.underruns == 0 && ol[0] == 0.0f, "再生が止まっても音切れと数えない", "音切れ " + std::to_string(s1.underruns));
        nextPacket = t;
        for (; t < 5.0; t += block) {
            while (nextPacket <= t) {
                pc.push(l.data(), r.data(), 480, nextPacket);
                nextPacket += 0.010;
            }
            pc.pull(ol.data(), orr.data(), 128, t);
        }
        check(pc.stats().underruns == 0 && std::abs(ol[0] - 0.1f) < 0.01f, "再生が戻ると音も戻る", fmt("%.3f", ol[0]));
    }
    // バッファがあふれた回数（仕様書 10.5）
    {
        PcInput pc;
        pc.prepare(48000.0, 48000.0, 128);
        std::vector<float> l(480, 0.1f), r(480, 0.1f), ol(128), orr(128);
        double t = 0.0;
        double nextPacket = 0.0;
        const double block = 128.0 / 48000.0;
        const auto play = [&](double seconds) {
            for (const double end = t + seconds; t < end; t += block) {
                while (nextPacket <= t) {
                    pc.push(l.data(), r.data(), 480, nextPacket);
                    nextPacket += 0.010;
                }
                pc.pull(ol.data(), orr.data(), 128, t);
            }
        };
        const auto stopPulling = [&](double seconds) {
            for (const double end = t + seconds; t < end; t += 0.010) {
                pc.push(l.data(), r.data(), 480, t);
            }
            nextPacket = t;
        };
        play(1.0);
        check(pc.stats().overflows == 0, "普段はあふれない");

        // 音のスレッドが 3 秒止まる
        stopPulling(3.0);
        play(1.0);
        check(pc.stats().overflows == 1, "音のスレッドが止まってあふれたら 1 回数える", std::to_string(pc.stats().overflows));
        check(std::abs(ol[0] - 0.1f) < 0.01f, "あふれた後も音が戻る", fmt("%.3f", ol[0]));

        // ASIO を閉じていた間に溜まった分は音切れではない
        stopPulling(3.0);
        pc.markStreamStart();
        play(1.0);
        check(pc.stats().overflows == 1, "ASIO が止まっていた分は数えない", std::to_string(pc.stats().overflows));

        // 動き出した後は、また数える
        stopPulling(3.0);
        play(1.0);
        check(pc.stats().overflows == 2, "動き出した後のあふれは数える", std::to_string(pc.stats().overflows));
    }
    // レートの違い
    for (double inRate : {44100.0, 96000.0}) {
        PcInput pc;
        pc.prepare(inRate, 48000.0, 256);
        const int packet = static_cast<int>(inRate * 0.010);
        std::vector<float> l(static_cast<size_t>(packet)), r(static_cast<size_t>(packet)), ol(256), orr(256), rec;
        double phase = 0.0, t = 0.0, nextPacket = 0.0;
        for (; t < 60.0; t += 256.0 / 48000.0) {
            while (nextPacket <= t) {
                for (int i = 0; i < packet; ++i) {
                    l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / inRate;
                }
                pc.push(l.data(), r.data(), packet, nextPacket);
                nextPacket += 0.010;
            }
            pc.pull(ol.data(), orr.data(), 256, t);
            if (t > 50.0)
                rec.insert(rec.end(), ol.begin(), ol.end());
        }
        const double level = rms(rec, 0) * std::sqrt(2.0);
        check(std::abs(level - 0.5) < 0.01 && pc.stats().underruns == 0, "レートが違っても動く", fmt("入力 %.0f Hz", inRate) + fmt(" 音量 %.3f", level));
    }
    // レートを下げるときの折り返し
    {
        auto levelAt = [](double freq) {
            VariableResampler vr;
            vr.prepare(PcInput::resamplerConfig(48000.0, 44100.0));
            const int total = 96000;
            std::vector<float> in(1024), out(2048), rec;
            const float* ip[2] = {in.data(), in.data()};
            std::vector<float> out2(2048);
            float* op[2] = {out.data(), out2.data()};
            double phase = 0.0;
            for (int done = 0; done < total; done += 1024) {
                for (auto& v : in) {
                    v = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * freq / 48000.0;
                }
                vr.push(ip, 1024);
                const int made = vr.pull(op, 2048, 48000.0 / 44100.0);
                rec.insert(rec.end(), out.begin(), out.begin() + made);
            }
            return 20.0 * std::log10(rms(rec, 2000) * std::sqrt(2.0) / 0.5);
        };
        const double pass = levelAt(15000.0);
        const double stop = levelAt(23500.0);
        check(std::abs(pass) < 0.1, "レートを下げても 15 kHz は通る", fmt("%.3f dB", pass));
        check(stop < -80.0, "折り返す 23.5 kHz は消える", fmt("%.1f dB", stop));
    }
}

void testObsSender()
{
    std::puts("OBS へ渡す部分");
    auto shared = std::make_unique<SharedAudio>();
    ObsSender sender;
    const double sr = 48000.0;
    const int block = 256;
    const double ppm = 32.0;
    sender.prepare(shared.get(), sr, block, 1e7, nullptr, nullptr);
    check(shared->header.generation.load() == 1 && shared->header.magic == kSharedMagic, "共有メモリを準備する");

    std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
    double phase = 0.0;
    const double inc = 2.0 * kPi * 1000.0 / sr;
    const double period = block / sr / (1.0 + ppm * 1e-6);
    double t = 100.0;
    const double seconds = 1200.0;
    const long long blocks = static_cast<long long>(seconds / period);
    double maxErr = 0.0;
    for (long long b = 0; b < blocks; ++b) {
        for (int i = 0; i < block; ++i) {
            l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
            phase += inc;
        }
        sender.process(l.data(), r.data(), block, t);
        t += period;
        if (t > 100.0 + 120.0)
            maxErr = std::max(maxErr, std::abs(sender.clockErrorSeconds()));
    }
    check(maxErr < 0.005, "OBS へ渡す音の遅れが ±5 ms に収まる（+32 ppm・20 分）", fmt("最大 %.3f ms", maxErr * 1000.0));
    check(std::abs(sender.correctionPpm() - ppm) < 3.0, "時計の差を吸収している", fmt("補正 %.1f ppm", sender.correctionPpm()));

    // 書いた数と PC の時計が合っている
    const double written = static_cast<double>(shared->header.writeFrame.load()) / sr;
    const double elapsed = t - 100.0;
    check(std::abs(written - elapsed) < 0.010, "書いた量が PC の時計と合う", fmt("差 %.2f ms", (written - elapsed) * 1000.0));

    // 共有メモリの音がきれいか（最後の 1 秒）
    const uint32_t ring = shared->header.ringFrames.load();
    const uint64_t w = shared->header.writeFrame.load();
    constexpr uint32_t kWindow = 8192;
    std::vector<float> rec(kWindow);
    for (uint32_t i = 0; i < kWindow; ++i)
        rec[i] = shared->samples[0][(w - kWindow + i) % ring];
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    const double f = 1000.0 / sr * (1.0 + sender.correctionPpm() * 1e-6);
    double bestDb = 1e9;
    for (double tryPpm = -3.0; tryPpm <= 3.0; tryPpm += 0.25) {
        ss = cc = sc = ys = yc = 0;
        const double fr = f * (1.0 + tryPpm * 1e-6);
        for (uint32_t i = 0; i < kWindow; ++i) {
            const double a = 2.0 * kPi * fr * i;
            const double s = std::sin(a), c = std::cos(a);
            ss += s * s;
            cc += c * c;
            sc += s * c;
            ys += rec[i] * s;
            yc += rec[i] * c;
        }
        const double det = ss * cc - sc * sc;
        const double A = (ys * cc - yc * sc) / det, B = (yc * ss - ys * sc) / det;
        double res = 0, sig = 0;
        for (uint32_t i = 0; i < kWindow; ++i) {
            const double a = 2.0 * kPi * fr * i;
            const double fit = A * std::sin(a) + B * std::cos(a);
            res += (rec[i] - fit) * (rec[i] - fit);
            sig += fit * fit;
        }
        bestDb = std::min(bestDb, 10.0 * std::log10(res / sig));
    }
    check(bestDb < -100.0, "1 kHz の歪みと雑音が −100 dB 以下", fmt("%.1f dB", bestDb));

    // 音の処理が止まって戻ったとき
    {
        const auto readAnchorSeconds = [&] { return static_cast<double>(shared->header.anchorQpc.load()) / 1e7; };
        const auto step = [&](double at) { sender.process(l.data(), r.data(), block, at); };
        const uint64_t genBefore = shared->header.generation.load();

        // 小さな止まりは数え直さない。音が 0.1 秒欠けるより速さの補正で戻す方がいい（人が気づくのは 45 ms から）
        t += 0.030;
        step(t);
        t += period;
        check(shared->header.generation.load() == genBefore, "30 ms 止まっただけなら数え直さない");
        double overshoot = 0.0;
        for (int b = 0; b < 100000; ++b, t += period) {
            step(t);
            overshoot = std::max(overshoot, sender.clockErrorSeconds());
        }
        check(overshoot < 0.005, "追いついた後の行き過ぎが ±5 ms に収まる", fmt("%.3f ms", overshoot * 1000.0));
        check(std::abs(sender.clockErrorSeconds()) < 0.001 && std::abs(sender.correctionPpm() - ppm) < 5.0, "30 ms の止まりから速さの補正で元に戻る", fmt("%.3f ms", sender.clockErrorSeconds() * 1000.0) + "・" + fmt("%.1f ppm", sender.correctionPpm()));

        // 一時的に遅れてすぐ追いつくだけ（WASAPI の受け渡し）なら数え直さない
        {
            const uint64_t before = shared->header.generation.load();
            t += 0.060;
            step(t);
            t -= 0.060;   // 次の回まで詰まって届く
            t += period;
            for (int b = 0; b < 200; ++b, t += period)
                step(t);
            check(shared->header.generation.load() == before, "60 ms 遅れてすぐ追いつくなら数え直さない");
        }
        // 45 ms を超えて続いたら数え直す。79 ms の止まりが戻るまで 158 秒かかって、声が映像より早いままだった
        {
            const uint64_t before = shared->header.generation.load();
            t += 0.060;
            step(t);
            t += period;
            check(shared->header.generation.load() == before, "60 ms の止まりはすぐには数え直さない");
            for (int b = 0; b < static_cast<int>(0.25 / period); ++b, t += period)
                step(t);
            check(shared->header.generation.load() == before + 1, "60 ms の止まりが続けば数え直す", std::to_string(shared->header.generation.load() - before));
            for (int b = 0; b < 2000; ++b, t += period)
                step(t);
            check(shared->header.generation.load() == before + 1, "数え直した後は 1 回で落ち着く");
        }

        // 80 ms を超えたら今の時刻から数え直して、読む側に古い音を捨てさせる
        const uint64_t framesBefore = shared->header.writeFrame.load();
        t += 1.0;
        const double resumedAt = t;
        step(t);
        t += period;
        check(shared->header.generation.load() == genBefore + 2, "1 秒止まって戻ると世代が進む");
        check(std::abs(readAnchorSeconds() - resumedAt) < 1e-6, "時刻の基準を戻った時刻にする", fmt("差 %.6f ms", (readAnchorSeconds() - resumedAt) * 1000.0));
        check(shared->header.anchorFrame.load() == framesBefore, "時刻の基準は戻った位置の番号を指す");
        check(shared->header.writeFrame.load() >= framesBefore, "止まって戻っても通し番号は巻き戻らない");
        for (int b = 0; b < 2000; ++b, t += period)
            step(t);
        check(std::abs(sender.clockErrorSeconds()) < 0.001, "数え直した後も PC の時計に合う", fmt("%.3f ms", sender.clockErrorSeconds() * 1000.0));
        check(std::abs(sender.correctionPpm() - ppm) < 5.0, "数え直しても時計の差の補正を失わない", fmt("%.1f ppm", sender.correctionPpm()));
    }

    // 前の本体が時刻の基準を書きかけで落ちても、読める形に戻す
    {
        auto broken = std::make_unique<SharedAudio>();
        broken->header.anchorSeq.store(7);
        ObsSender next;
        next.prepare(broken.get(), sr, block, 1e7, nullptr, nullptr);
        next.process(l.data(), r.data(), block, 5.0);
        check((broken->header.anchorSeq.load() & 1u) == 0u, "書きかけの印が残っていても読める形に戻す", std::to_string(broken->header.anchorSeq.load()));
    }

    // 作り直すと世代が進み、読む側が古い音を捨てられる
    const uint64_t writeBefore = shared->header.writeFrame.load();
    sender.prepare(shared.get(), 44100.0, block, 1e7, nullptr, nullptr);
    check(shared->header.generation.load() == 4 && shared->header.sampleRate.load() == 44100u, "作り直すと世代が進む");
    check(shared->header.writeFrame.load() == writeBefore, "通し番号は巻き戻らない");
}

void testX()
{
    std::puts("映像と揃える X");
    auto shared = std::make_unique<SharedAudio>();
    DelayChain v(480), m(240);
    Rig r;
    r.engine->setChainBeforeStart(Column::Voice, &v);
    r.engine->setChainBeforeStart(Column::Master, &m);
    r.prepare(48000.0, 128, 300, 300, shared.get());
    r.settle(0.05);
    const auto i = r.engine->latencyInfo();
    const double expected = (300.0 + 480.0 + 0.0 + 240.0 + r.engine->limiter().latencySamples() + r.engine->obsSender().groupDelay()) * 1000.0 / 48000.0;
    check(std::abs(i.xMs - expected) < 0.01, "X は Li＋V＋W＋M＋リミッター＋リサンプルの遅れ", fmt("%.3f ms", i.xMs));
    check(std::abs(shared->header.xMicros.load() / 1000.0 - expected) < 0.01, "共有メモリへ渡す");

    DelayChain big(48000);
    Rig r2;
    r2.engine->setChainBeforeStart(Column::Master, &big);
    r2.prepare(48000.0, 128, 300, 300, shared.get());
    r2.settle(0.05);
    const auto i2 = r2.engine->latencyInfo();
    check(i2.xMs == MixerEngine::kXCapMs && i2.xOverCapMs > 700.0, "X は 200 ms で止め、超えた分を知らせる", fmt("超過 %.1f ms", i2.xOverCapMs));
}

void testMeasure()
{
    std::puts("遅延の測定（仕様書 6.6）");
    constexpr int block = 256;
    const auto runLoop = [&](int delaySamples, float gain, float noiseLevel) {
        LatencyMeasure m;
        m.prepare(48000.0);
        m.start();
        std::vector<float> l(block), r(block), in(block);
        unsigned seed = 1;
        // 出力が delaySamples だけ遅れてマイクへ戻る機材を真似る。1 ブロック前の出力までしか戻らない
        std::vector<float> history(48000 * 3, 0.0f);
        size_t written = 0;
        for (int b = 0; b < 400 && !m.finished(); ++b) {
            for (int i = 0; i < block; ++i) {
                seed = seed * 1664525u + 1013904223u;
                const float noise = (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f) * noiseLevel;
                const size_t at = written + static_cast<size_t>(i);
                const float back = at >= static_cast<size_t>(delaySamples) ? history[at - static_cast<size_t>(delaySamples)] : 0.0f;
                in[static_cast<size_t>(i)] = back * gain + noise;
                l[static_cast<size_t>(i)] = 0.0f;
                r[static_cast<size_t>(i)] = 0.0f;
            }
            m.process(in.data(), l.data(), r.data(), block);
            for (int i = 0; i < block; ++i)
                history[written + static_cast<size_t>(i)] = l[static_cast<size_t>(i)];
            written += block;
        }
        check(m.finished(), "スイープと録音が終わる");
        return m.analyze();
    };
    const auto clean = runLoop(575, 0.5f, 0.0f);
    check(clean.ok && clean.samples == 575, "折り返しの遅延を 1 サンプルまで測れる", std::to_string(clean.samples));
    const auto noisy = runLoop(1200, 0.02f, 0.002f);
    check(noisy.ok && noisy.samples == 1200, "小さく戻っても雑音の中から測れる", std::to_string(noisy.samples) + " 倍率 " + fmt("%.1f", noisy.score));
    const auto none = runLoop(575, 0.0f, 0.01f);
    check(!none.ok, "戻ってこなければ「測れませんでした」", fmt("倍率 %.1f", none.score));

    // 切る経路
    auto shared = std::make_unique<SharedAudio>();
    Rig r;
    r.engine->params.startupFade.store(false);
    r.prepare(48000.0, 128, 300, 300, shared.get());
    std::vector<float> mic(128, 0.5f);
    r.step(mic.data(), nullptr);
    for (int b = 0; b < 40; ++b)
        r.step(mic.data(), nullptr);
    check(std::abs(r.outL[100]) > 0.01f, "測定の前はヘッドホンに音がある", fmt("%.3f", r.outL[100]));
    r.engine->params.measuring.store(true);
    for (int b = 0; b < 4; ++b)   // 128 サンプル 4 回で 10.7 ms
        r.step(mic.data(), nullptr);
    check(r.outL[100] == 0.0f, "10 ms でヘッドホンの音が切れる", fmt("%.6f", r.outL[100]));
    const uint32_t ring = shared->header.ringFrames.load();
    const uint64_t w = shared->header.writeFrame.load();
    r.step(mic.data(), nullptr);
    double streamed = 0.0;
    const uint64_t w2 = shared->header.writeFrame.load();
    for (uint64_t f = w; f < w2; ++f)
        streamed = std::max(streamed, static_cast<double>(std::abs(shared->samples[0][f % ring])));
    r.step(mic.data(), nullptr);
    check(streamed < 1e-3, "OBS へも音が届かない（リサンプラーの尾を除く）", fmt("%.6f", streamed));
    r.engine->params.measuring.store(false);
    double firstStep = 0.0;
    float previous = r.outL[127];
    r.step(mic.data(), nullptr);
    for (int i = 0; i < 128; ++i) {
        firstStep = std::max(firstStep, static_cast<double>(std::abs(r.outL[static_cast<size_t>(i)] - previous)));
        previous = r.outL[static_cast<size_t>(i)];
    }
    check(firstStep < 0.02, "戻すときはなめらかに立ち上がる", fmt("%.5f", firstStep));
    for (int b = 0; b < 16; ++b)
        r.step(mic.data(), nullptr);
    check(std::abs(r.outL[100]) > 0.01f, "30 ms で元に戻る", fmt("%.3f", r.outL[100]));
}

// 休憩でヘッドホンも全部消す（仕様書 2.97・2026-11-15 ゆるいこ）。配信に流す音には掛けない。戻すと押す前と同じに鳴る
void testBreakPhones()
{
    std::puts("休憩でヘッドホンも消す（仕様書 2.97）");
    auto shared = std::make_unique<SharedAudio>();
    Rig r;
    auto& p = r.engine->params;
    p.startupFade.store(false);
    r.prepare(48000.0, 128, 300, 300, shared.get());
    std::vector<float> mic(128, 0.5f);
    for (int b = 0; b < 60; ++b)
        r.step(mic.data(), nullptr);
    const float before = r.outL[100];
    check(std::abs(before) > 0.01f, "休憩の前はヘッドホンに声がある", fmt("%.3f", before));

    // 列のミュートは画面が別に掛ける。ここでは onBreak だけを変えて、ヘッドホンだけが消えるのを見る
    p.onBreak.store(true);
    double firstStep = 0.0;
    float previous = r.outL[127];
    r.step(mic.data(), nullptr);
    for (int i = 0; i < 128; ++i) {
        firstStep = std::max(firstStep, static_cast<double>(std::abs(r.outL[static_cast<size_t>(i)] - previous)));
        previous = r.outL[static_cast<size_t>(i)];
    }
    check(firstStep < 0.02, "なめらかに絞る", fmt("%.5f", firstStep));
    r.step(mic.data(), nullptr);   // 5 ms は 240 サンプル
    r.step(mic.data(), nullptr);
    float peak = 0.0f;
    for (int i = 0; i < 128; ++i)
        peak = std::max({peak, std::abs(r.outL[static_cast<size_t>(i)]), std::abs(r.outR[static_cast<size_t>(i)])});
    check(peak == 0.0f, "5 ms でヘッドホンが無音になる", fmt("%.6f", peak));
    const uint32_t ring = shared->header.ringFrames.load();
    const uint64_t w = shared->header.writeFrame.load();
    r.step(mic.data(), nullptr);
    const uint64_t w2 = shared->header.writeFrame.load();
    double streamed = 0.0;
    for (uint64_t f = w; f < w2; ++f)
        streamed = std::max(streamed, static_cast<double>(std::abs(shared->samples[0][f % ring])));
    check(w2 > w && streamed > 0.01, "配信に流す音には掛けない", fmt("%.4f", streamed));

    // 知らせの音もヘッドホンに出さない。0.24 秒で鳴り終わるまで見る
    p.muteChime.fetch_add(1);
    float chime = 0.0f;
    for (int b = 0; b < 100; ++b) {
        r.step(mic.data(), nullptr);
        for (int i = 0; i < 128; ++i)
            chime = std::max(chime, std::abs(r.outL[static_cast<size_t>(i)]));
    }
    check(chime == 0.0f, "休憩中は知らせの音もヘッドホンに出ない", fmt("%.6f", chime));

    p.onBreak.store(false);
    firstStep = 0.0;
    previous = r.outL[127];
    r.step(mic.data(), nullptr);
    for (int i = 0; i < 128; ++i) {
        firstStep = std::max(firstStep, static_cast<double>(std::abs(r.outL[static_cast<size_t>(i)] - previous)));
        previous = r.outL[static_cast<size_t>(i)];
    }
    check(firstStep < 0.02, "戻すときもなめらかに立ち上がる", fmt("%.5f", firstStep));
    for (int b = 0; b < 4; ++b)
        r.step(mic.data(), nullptr);
    check(std::abs(r.outL[100] - before) < 1e-6f, "休憩を戻すと押す前と同じ大きさで鳴る", fmt("%.6f", r.outL[100]) + fmt(" / %.6f", before));

    // 休憩中に開き直しても、ヘッドホンは無音から始まる
    p.onBreak.store(true);
    r.prepare(48000.0, 128, 300, 300, shared.get());
    r.step(mic.data(), nullptr);
    peak = 0.0f;
    for (int i = 0; i < 128; ++i)
        peak = std::max(peak, std::abs(r.outL[static_cast<size_t>(i)]));
    check(peak == 0.0f, "休憩中に開き直してもヘッドホンは鳴らない", fmt("%.6f", peak));
    p.onBreak.store(false);
}


// 内蔵 EQ は VST の後・配信の音のミュート（仕様書 2.98・2026-11-15 ゆるいこ）
void testV035Engine()
{
    std::puts("内蔵 EQ の順と配信の音のミュート（仕様書 2.98）");
    {
        // 1500 Hz の 0.5 を ±0.1 で切る VST に入れる。EQ が後なら切った後で −5 dB 下がる。前なら切られて 0.1 のまま
        const auto postPeak = [](bool eqOn) {
            Rig r;
            ClipChain clip;
            r.engine->setChainBeforeStart(Column::Oke, &clip);
            r.engine->params.eqOn.store(eqOn);
            r.engine->params.startupFade.store(false);
            r.prepare(48000.0, 128, 200, 200);
            std::vector<float> ok(128);
            double phase = 0.0;
            float peak = 0.0f;
            for (int b = 0; b < 120; ++b) {
                for (int i = 0; i < 128; ++i) {
                    ok[static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * 1500.0 / 48000.0;
                }
                r.step(nullptr, ok.data());
                if (b >= 80)
                    for (int i = 0; i < 128; ++i)
                        peak = std::max(peak, std::abs(r.engine->tap(OkePost)[0][static_cast<size_t>(i)]));
            }
            return peak;
        };
        const float off = postPeak(false), on = postPeak(true);
        check(off > 0.095f && off <= 0.1001f, "試験の前提：EQ を切ると ⑤ は切った 0.1", fmt("%.4f", off));
        // EQ が前なら 0.28 に下がった音が切られて 0.1 ちょうど。後なら切った音の形が EQ で変わって 0.1 から離れる
        check(on < 0.098f && on > 0.03f, "内蔵 EQ は VST の後に掛かる（⑤ が切った 0.1 から下がる）", fmt("%.4f", on));
    }
    {
        auto shared = std::make_unique<SharedAudio>();
        Rig r;
        auto& p = r.engine->params;
        p.startupFade.store(false);
        p.monitorOn[VoicePre].store(true);
        r.prepare(48000.0, 128, 300, 300, shared.get());
        std::vector<float> mic(128, 0.5f);
        for (int b = 0; b < 60; ++b)
            r.step(mic.data(), nullptr);
        const float masterBefore = r.engine->tap(MasterOut)[0][100];
        const float phonesBefore = r.outL[100];
        check(std::abs(masterBefore) > 0.01f && std::abs(phonesBefore) > 0.01f, "試験の前提：配信の音とヘッドホンに声がある", fmt("%.3f", masterBefore));
        const auto streamPeak = [&] {
            const uint32_t ring = shared->header.ringFrames.load();
            const uint64_t w = shared->header.writeFrame.load();
            r.step(mic.data(), nullptr);
            const uint64_t w2 = shared->header.writeFrame.load();
            double peak = 0.0;
            for (uint64_t f = w; f < w2; ++f)
                peak = std::max(peak, static_cast<double>(std::abs(shared->samples[0][f % ring])));
            return peak;
        };
        p.masterMute.store(true);
        double firstStep = 0.0;
        float previous = r.engine->tap(MasterOut)[0][127];
        r.step(mic.data(), nullptr);
        for (int i = 0; i < 128; ++i) {
            const float v = r.engine->tap(MasterOut)[0][static_cast<size_t>(i)];
            firstStep = std::max(firstStep, static_cast<double>(std::abs(v - previous)));
            previous = v;
        }
        check(firstStep < 0.02, "なめらかに絞る（5 ms）", fmt("%.5f", firstStep));
        r.step(mic.data(), nullptr);
        r.step(mic.data(), nullptr);
        float tapPeak = 0.0f;
        for (int i = 0; i < 128; ++i)
            tapPeak = std::max(tapPeak, std::abs(r.engine->tap(MasterOut)[0][static_cast<size_t>(i)]));
        check(tapPeak == 0.0f, "ミュートすると ⑥ が無音", fmt("%.6f", tapPeak));
        check(streamPeak() == 0.0, "OBS へ渡す音も無音");
        check(std::abs(r.outL[100] - phonesBefore) < 1e-6f, "ヘッドホンの①は変わらない", fmt("%.4f", r.outL[100]));
        // 別の出力：配信の音は消え、声だけは残る
        p.extraActive.store(true);
        p.extraVoiceOnly.store(false);
        for (int b = 0; b < 20; ++b)
            r.step(mic.data(), nullptr);
        check(std::abs(r.engine->extraOutput()[0][100]) < 1e-6f, "別の出力の「配信の音」も無音", fmt("%.6f", r.engine->extraOutput()[0][100]));
        p.extraVoiceOnly.store(true);
        for (int b = 0; b < 20; ++b)
            r.step(mic.data(), nullptr);
        check(std::abs(r.engine->extraOutput()[0][100]) > 0.01f, "別の出力の「声だけ」は消えない", fmt("%.4f", r.engine->extraOutput()[0][100]));
        p.extraActive.store(false);
        for (int b = 0; b < 4; ++b)
            r.step(mic.data(), nullptr);
        p.masterMute.store(false);
        for (int b = 0; b < 6; ++b)
            r.step(mic.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100] - masterBefore) < 1e-6f && streamPeak() > 0.01, "戻すと押す前と同じ大きさで配信に出る", fmt("%.6f", r.engine->tap(MasterOut)[0][100]));
        // 開き直しても、ミュートのままなら無音から始まる
        p.masterMute.store(true);
        r.prepare(48000.0, 128, 300, 300, shared.get());
        r.step(mic.data(), nullptr);
        tapPeak = 0.0f;
        for (int i = 0; i < 128; ++i)
            tapPeak = std::max(tapPeak, std::abs(r.engine->tap(MasterOut)[0][static_cast<size_t>(i)]));
        check(tapPeak == 0.0f, "ミュートのまま開き直しても配信へ出ない", fmt("%.6f", tapPeak));
        p.masterMute.store(false);
    }
}

// 仕様書 13 章の「長時間」。--long [時間] で動かす。既定は 1 時間ぶん（2026-11-04 ゆるいこ判断）。機材なしで速く回す
void testLong(double hours)
{
    std::printf("長時間（%.1f 時間ぶん）\n", hours);
    auto shared = std::make_unique<SharedAudio>();
    DelayChain voice(48), master(12);
    Rig r;
    r.engine->setChainBeforeStart(Column::Voice, &voice);
    r.engine->setChainBeforeStart(Column::Master, &master);
    r.prepare(48000.0, 256, 279, 296, shared.get());
    auto& p = r.engine->params;
    p.startupFade.store(false);
    r.engine->pcInput().prepare(48000.0, 48000.0, 256);

    constexpr double asioPpm = 32.0;   // Babyface Pro の実測
    constexpr double pcPpm = 28.9;
    const double period = 256.0 / 48000.0 / (1.0 + asioPpm * 1e-6);
    const double packetPeriod = 480.0 / 48000.0 / (1.0 + pcPpm * 1e-6);
    const long long blocks = static_cast<long long>(hours * 3600.0 / period);
    std::vector<float> mic(256), ol(256), orr(256), pl(480), pr(480);
    double t = 1000.0;
    double nextPacket = t;
    double micPhase = 0.0;
    double okePhase = 0.0;
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> noise(-0.05f, 0.05f);
    double maxClockError = 0.0;
    bool finite = true;
    long long nonFiniteBlocks = 0;
    long long block = 0;
    uint64_t lastWrite = shared->header.writeFrame.load();
    bool writeBackwards = false;
    const auto started = std::chrono::steady_clock::now();
    for (; block < blocks; ++block) {
        while (nextPacket <= t) {
            for (int i = 0; i < 480; ++i) {
                pl[static_cast<size_t>(i)] = pr[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(okePhase));
                okePhase += 2.0 * kPi * 330.0 / 48000.0;
            }
            okePhase = std::fmod(okePhase, 2.0 * kPi);
            r.engine->pcInput().push(pl.data(), pr.data(), 480, nextPacket);
            nextPacket += packetPeriod;
        }
        for (int i = 0; i < 256; ++i) {
            mic[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(micPhase)) + noise(rng);
            micPhase += 2.0 * kPi * 220.0 / 48000.0;
        }
        micPhase = std::fmod(micPhase, 2.0 * kPi);
        // 時々つまみを動かす
        if (block % 200000 == 0) {
            p.voiceFader.store(block % 400000 == 0 ? 0.7f : 1.0f);
            p.monitorOn[OkePre].store(block % 800000 == 0);
        }
        r.engine->process(mic.data(), mic.data(), ol.data(), orr.data(), 256, t);
        t += period;

        const float* out[2] = {ol.data(), orr.data()};
        if (!isFiniteBlock(out, 256)) {
            finite = false;
            ++nonFiniteBlocks;
        }
        if (block > 100000)
            maxClockError = std::max(maxClockError, std::abs(r.engine->obsSender().clockErrorSeconds()));
        const uint64_t w = shared->header.writeFrame.load(std::memory_order_relaxed);
        writeBackwards = writeBackwards || w < lastWrite;
        lastWrite = w;
    }
    const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("  %lld ブロックを %.0f 秒で回した\n", block, used);
    check(finite, "値が有限のまま", std::to_string(nonFiniteBlocks) + " ブロック");
    check(maxClockError < 0.005, "OBS へ渡す音の遅れが ±5 ms に収まる", fmt("最大 %.3f ms", maxClockError * 1000.0));
    check(!writeBackwards, "通し番号は巻き戻らない");
    check(r.engine->badBlockCount() == 0, "壊れた音が出ない", std::to_string(r.engine->badBlockCount()));
    const auto stats = r.engine->pcInput().stats();
    check(stats.underruns == 0, "PC の音が尽きない", std::to_string(stats.underruns) + " 回");
    check(stats.fillMs < 200.0, "PC の音のバッファが膨らまない", fmt("%.1f ms", stats.fillMs));
    const double expectedFrames = (t - 1000.0) * 48000.0;
    check(std::abs(static_cast<double>(lastWrite) - expectedFrames) < 48000.0 * 0.01, "書いた量が PC の時計と合う（最後まで）", fmt("差 %.2f ms",(static_cast<double>(lastWrite) - expectedFrames) / 48.0));
}

// 入力を使わず、決まった音を出す（センドの余韻の代わり）
class ConstChain final : public AudioChain {
public:
    explicit ConstChain(float value) : value_(value) {}
    void process(float* const* io, int n) override
    {
        std::fill_n(io[0], n, value_);
        std::fill_n(io[1], n, value_);
    }
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return true; }

private:
    float value_;
};

void testSends()
{
    std::puts("センド（仕様書 5.6）");
    {
        // 5 本目と 6 本目（v0.24）。番号は BGM の後ろに足したが、音は 1〜4 本目と同じ道を通る
        Rig r;
        DelayChain s5(0, 0.5f), s6(0, 0.25f);
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][4].store(1.0f);
        p.sendAmount[0][5].store(1.0f);
        r.engine->setChainBeforeStart(sendColumn(4), &s5);
        r.engine->setChainBeforeStart(sendColumn(5), &s6);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f), ok(128, 0.125f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        check(sendColumn(4) == Column::Send5 && sendColumn(5) == Column::Send6 && sendReturnPoint(4) == SendReturn5 && sendReturnPoint(5) == SendReturn6, "5 本目と 6 本目の番号");
        check(std::abs(r.engine->tap(sendReturnPoint(4))[0][0] - 0.125f) < 1e-6f, "5 本目の戻り");
        check(std::abs(r.engine->tap(sendReturnPoint(5))[0][0] - 0.0625f) < 1e-6f, "6 本目の戻り");
        check(r.engine->tap(BgmOut)[0][0] == 0.0f, "BGM の行には入らない");
        check(r.engine->keyBuffer(KeySend6) == r.engine->tap(sendReturnPoint(5)), "6 本目の戻りをサイドチェインに使える");
        const float all = r.engine->tap(MasterOut)[0][0];
        check(std::abs(all - (0.25f + 0.125f + 0.0625f + 0.125f)) < 1e-5f, "マスターに 5 本目と 6 本目の戻りも入る", fmt("%.4f", all));
        p.sendMutes[5].store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.engine->tap(MasterOut)[0][0] - (all - 0.0625f)) < 1e-5f, "6 本目のミュートが効く");
    }
    {
        Rig r;
        DelayChain s1(0, 0.5f), s2(0, 0.25f), s4(0, 1.0f);
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][0].store(1.0f);
        p.sendAmount[0][1].store(1.0f);
        p.sendAmount[0][3].store(0.5f);
        r.engine->setChainBeforeStart(sendColumn(0), &s1);
        r.engine->setChainBeforeStart(sendColumn(1), &s2);
        r.engine->setChainBeforeStart(sendColumn(3), &s4);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f), ok(128, 0.125f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.engine->tap(sendReturnPoint(0))[0][0] - 0.125f) < 1e-6f, "1 本目の戻り");
        check(std::abs(r.engine->tap(sendReturnPoint(1))[0][0] - 0.0625f) < 1e-6f, "2 本目の戻り");
        check(r.engine->tap(sendReturnPoint(2))[0][0] == 0.0f, "何も挿していないセンドは無音");
        check(std::abs(r.engine->tap(sendReturnPoint(3))[0][0] - 0.125f) < 1e-6f, "4 本目の戻り（間が空いていてもよい）");
        const float all = r.engine->tap(MasterOut)[0][0];
        check(std::abs(all - (0.25f + 0.125f + 0.0625f + 0.125f + 0.125f)) < 1e-5f, "マスターは声＋全部の戻り＋PC の音", fmt("%.4f", all));

        p.sendReturn[1].store(0.0f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.engine->tap(MasterOut)[0][0] - (all - 0.0625f)) < 1e-5f, "戻す量を下げるとそのセンドだけ消える");
        check(std::abs(r.engine->tap(sendReturnPoint(1))[0][0] - 0.0625f) < 1e-6f, "戻す量の前の音はモニターで聞ける");

        p.sendAmount[0][3].store(0.0f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(r.engine->tap(sendReturnPoint(3))[0][0] == 0.0f, "送る量を −∞ にすると届かない");

        // モニターの選択
        for (auto& o : p.monitorOn)
            o.store(false);
        p.headphones.store(1.0f);
        p.monitorOn[sendReturnPoint(0)].store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.outL[0] - 0.125f) < 1e-5f, "戻りをモニターで選べる", fmt("%.4f", r.outL[0]));
    }
    {
        // ミュートした声が入っているセンドは戻さない。入っていないセンドは止めない（仕様書 5.2）
        Rig r;
        ConstChain fed(0.1f), notFed(0.05f);
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][0].store(1.0f);
        p.sendAmount[0][1].store(0.0f);
        r.engine->setChainBeforeStart(sendColumn(0), &fed);
        r.engine->setChainBeforeStart(sendColumn(1), &notFed);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.40f) < 1e-5f, "ミュートの前は全部聞こえる", fmt("%.4f", r.engine->tap(MasterOut)[0][0]));
        p.voiceMute.store(true);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.05f) < 1e-6f, "ミュートした声が入っているセンドだけ止まる", fmt("%.4f", r.engine->tap(MasterOut)[0][0]));
        check(std::abs(r.engine->tap(sendReturnPoint(0))[0][0] - 0.1f) < 1e-6f, "止めたセンドもヘッドホンには聞こえる");
    }
    {
        // 動いている間にセンドの VST を外しても、他の音は切れない
        Rig r;
        DelayChain s1(0, 0.5f);
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][1].store(1.0f);
        r.engine->setChainBeforeStart(sendColumn(1), &s1);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        r.engine->requestChainSwap(sendColumn(1), nullptr);
        float lowest = 1.0f;
        for (int i = 0; i < 100; ++i) {
            r.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k)
                lowest = std::min(lowest, r.engine->tap(MasterOut)[0][k]);
        }
        check(lowest >= 0.2499f, "センドを外しても声は切れない", fmt("最小 %.4f", lowest));
        check(r.engine->takeRetiredChain(sendColumn(1)) == &s1, "外した並びが返る");
        check(r.engine->tap(sendReturnPoint(1))[0][0] == 0.0f, "外した後は無音");
    }
}

// --- センドのミュート（仕様書 5.6）--------------------------------------------------
void testSendMute()
{
    std::puts("センドのミュート（仕様書 5.6）");
    Rig r;
    ConstChain echo(0.1f), other(0.05f);
    auto& p = r.engine->params;
    p.eqOn.store(false);
    p.sendAmount[0][0].store(1.0f);
    p.sendAmount[0][1].store(1.0f);
    p.headphones.store(1.0f);
    for (auto& o : p.monitorOn)
        o.store(false);
    p.monitorOn[sendReturnPoint(0)].store(true);
    r.engine->setChainBeforeStart(sendColumn(0), &echo);
    r.engine->setChainBeforeStart(sendColumn(1), &other);
    r.prepare(48000.0, 128, 200, 200);
    std::vector<float> m(128, 0.25f);
    for (int i = 0; i < 100; ++i)
        r.step(m.data(), nullptr);
    check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.40f) < 1e-5f, "ミュートの前は全部が配信へ出る", fmt("%.4f", r.engine->tap(MasterOut)[0][0]));
    check(std::abs(r.outL[0] - 0.1f) < 1e-5f, "ミュートの前はヘッドホンで聞こえる", fmt("%.4f", r.outL[0]));

    // 切り替えでクリックが出ない：1 サンプルの変化が 5 ms の傾きを超えない
    p.sendMutes[0].store(true);
    float biggestStep = 0.0f;
    float last = r.engine->tap(MasterOut)[0][127];
    for (int i = 0; i < 4; ++i) {
        r.step(m.data(), nullptr);
        for (int k = 0; k < 128; ++k) {
            const float now = r.engine->tap(MasterOut)[0][k];
            biggestStep = std::max(biggestStep, std::abs(now - last));
            last = now;
        }
    }
    check(biggestStep < 0.1f / 240.0f * 1.5f, "ミュートでクリックが出ない", fmt("%.6f", biggestStep));
    for (int i = 0; i < 20; ++i)
        r.step(m.data(), nullptr);
    check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.30f) < 1e-5f, "ミュートすると配信から消える。ほかのセンドと声は残る", fmt("%.4f", r.engine->tap(MasterOut)[0][0]));
    check(r.engine->tap(sendReturnPoint(0))[0][0] == 0.0f, "③にも届かない");
    check(r.outL[0] == 0.0f, "ヘッドホンからも消える", fmt("%.4f", r.outL[0]));
    check(std::abs(r.engine->tap(sendReturnPoint(1))[0][0] - 0.05f) < 1e-6f, "ほかのセンドの③はそのまま");

    p.sendMutes[0].store(false);
    for (int i = 0; i < 20; ++i)
        r.step(m.data(), nullptr);
    check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.40f) < 1e-5f && std::abs(r.outL[0] - 0.1f) < 1e-5f, "解除すると戻る");

    // ミュートした声は、センドのミュートとは別に効く
    p.sendMutes[1].store(true);
    p.voiceMute.store(true);
    for (int i = 0; i < 20; ++i)
        r.step(m.data(), nullptr);
    check(std::abs(r.engine->tap(MasterOut)[0][0]) < 1e-6f, "声とセンドの両方をミュートすると配信は無音");
}

// --- BGM（仕様書 5.7）---------------------------------------------------------------

// 読み込みのスレッドの代わり。番号の入った音を入れるので、順番と欠けを 1 サンプルずつ確かめられる
class BgmFeeder {
public:
    explicit BgmFeeder(BgmPlayer& player) : player_(player) { player_.hasAudio.store(true); }

    void fill(int frames)
    {
        std::vector<float> a(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i)
            a[static_cast<size_t>(i)] = value(next_++);
        player_.push(a.data(), a.data(), frames);
    }

    // 頼まれていれば頭へ戻す
    bool serviceRewind()
    {
        if (!player_.takeRewind())
            return false;
        next_ = 0;
        player_.flush();
        player_.finishRewind();
        return true;
    }

    static float value(long long i) { return static_cast<float>(i % 60000 + 1) / 100000.0f; }

private:
    BgmPlayer& player_;
    long long next_ = 0;
};

void testBgm()
{
    std::puts("BGM（仕様書 5.7）");
    const auto prepare = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.bgmGain.store(1.0f);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[BgmOut].store(true);
        p.monitorOn[OkePre].store(true);   // PC の音をモニターで聞く形（6.2 の式）のまま経路だけを見る。消すと 6.7 の式になる（仕様書 2.129）
        r.prepare(48000.0, 128, 0, 0);   // BGM と効果音を声と揃える遅れ（2.82）を 0 にして、経路だけを見る
    };
    const auto steps = [](Rig& r, double seconds) {
        const int blocks = static_cast<int>(seconds * 48000.0 / 128.0) + 1;
        for (int i = 0; i < blocks; ++i)
            r.step(nullptr, nullptr);
    };
    {
        // 曲がなければ何も変わらない
        Rig r;
        prepare(r);
        r.engine->params.bgmTransport.store(BgmPlayer::Playing);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f && std::abs(r.engine->tap(MasterOut)[0][0] - 0.25f) < 1e-6f, "曲がなければ無音で、声はそのまま");
        check(r.engine->bgm().underruns() == 0, "曲がなければ読み遅れを数えない");
    }
    {
        // 欠けず順番どおりに届く
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000 * 4);
        steps(r, 0.5);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f, "▶ を押すまで音を出さない");
        p.bgmTransport.store(BgmPlayer::Playing);
        long long index = 0;
        int wrong = 0;
        float peakAtFadeEnd = 0.0f;
        for (int b = 0; b < 1000; ++b) {
            r.step(nullptr, nullptr);
            for (int k = 0; k < 128; ++k, ++index) {
                const float got = r.engine->tap(BgmOut)[0][k];
                const float full = BgmFeeder::value(index);
                if (index >= 14400) {
                    if (std::abs(got - full) > 1e-6f)
                        ++wrong;
                } else if (got > full * 1.0001f) {
                    ++wrong;
                }
                peakAtFadeEnd = index == 14399 ? got / full : peakAtFadeEnd;
            }
        }
        check(wrong == 0, "0.3 秒で立ち上がってから、順番どおり欠けずに届く", std::to_string(wrong) + " か所");
        check(std::abs(peakAtFadeEnd - 1.0f) < 0.001f, "立ち上がりが 0.3 秒で終わる", fmt("%.4f", peakAtFadeEnd));
        const int limiterDelay = r.engine->limiter().latencySamples();
        check(std::abs(r.engine->tap(MasterOut)[0][limiterDelay] - BgmFeeder::value(index - 128)) < 1e-5f, "マスターへ届く", fmt("%.5f", r.engine->tap(MasterOut)[0][limiterDelay]));
        check(std::abs(r.outL[0] - BgmFeeder::value(index - 128)) < 1e-5f, "⑦でヘッドホンへ届く", fmt("%.5f", r.outL[0]));

        // 音量バーは配信とヘッドホンの両方に効く
        p.bgmGain.store(0.5f);
        steps(r, 0.05);
        check(std::abs(r.engine->tap(MasterOut)[0][limiterDelay] / r.engine->tap(BgmOut)[0][0] - 1.0f) < 1e-3f, "音量バーの後の音がマスターへ届く");
        const float half = r.engine->tap(BgmOut)[0][127];
        p.bgmGain.store(1.0f);
        steps(r, 0.05);
        check(half < r.engine->tap(BgmOut)[0][127] * 0.6f, "音量バーでヘッドホンの音も変わる", fmt("%.5f", half));

        // 行の音量はヘッドホンだけ
        p.monitorGain[BgmOut].store(0.5f);
        steps(r, 0.05);
        check(std::abs(r.outL[127] / r.engine->tap(BgmOut)[0][127] - 0.5f) < 1e-3f, "モニターの行の音量はヘッドホンだけに効く");
        p.monitorGain[BgmOut].store(1.0f);
        steps(r, 0.05);

        // 直接流すときも⑦は押せる
        p.okeDirect.store(true);
        steps(r, 0.05);
        check(r.outL[127] > 0.0f, "デスクトップ音声を直接でも⑦は聞こえる");
        p.okeDirect.store(false);

        // 一時停止：止まって続きから
        p.bgmTransport.store(BgmPlayer::Paused);
        steps(r, 0.5);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f && r.engine->tap(MasterOut)[0][0] == 0.0f, "⏸ で 0.3 秒のうちに消える");
        const auto outBefore = r.engine->bgm().buffered();
        steps(r, 0.5);
        check(r.engine->bgm().buffered() == outBefore, "一時停止の間は位置が進まない");
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.5);
        const float a = r.engine->tap(BgmOut)[0][126];
        const float b = r.engine->tap(BgmOut)[0][127];
        check(std::abs((b - a) - 0.00001f) < 2e-6f, "▶ で続きから流れる", fmt("%.7f", b - a));
        check(bgm.underruns() == 0, "音が足りているうちは読み遅れがない");

        // 停止：頭へ戻す
        p.bgmTransport.store(BgmPlayer::Stopped);
        steps(r, 0.5);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f, "■ で消える");
        check(feeder.serviceRewind(), "止まり終えると頭へ戻す頼みが来る");
        feeder.fill(48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        r.step(nullptr, nullptr);
        const float first = r.engine->tap(BgmOut)[0][0];
        const float expected = BgmFeeder::value(0) * static_cast<float>(1.0 / 14400.0);
        check(std::abs(first - expected) < 1e-7f, "次の ▶ は頭から", fmt("%.8f", first));
    }
    {
        // 頭へ戻す前に ▶ を押しても、古い位置からは流さない
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.4);
        p.bgmTransport.store(BgmPlayer::Stopped);
        steps(r, 0.5);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.05);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f, "頭へ戻るまで鳴らさない");
        check(feeder.serviceRewind(), "頭へ戻す頼みが残っている");
        feeder.fill(48000);
        steps(r, 0.02);
        check(r.engine->tap(BgmOut)[0][0] > 0.0f, "戻ったら鳴る");
    }
    {
        // 曲の入れ替え：鳴っている音を絞ってから新しい音へ飛ぶ
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        std::vector<float> oldSong(48000, 0.5f), newSong(48000, -0.5f);
        bgm.push(oldSong.data(), oldSong.data(), 48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.5);
        bgm.flush();
        bgm.push(newSong.data(), newSong.data(), 48000);
        float biggestStep = 0.0f;
        float last = r.engine->tap(BgmOut)[0][127];
        float lowest = 1.0f;
        for (int i = 0; i < 300; ++i) {
            r.step(nullptr, nullptr);
            for (int k = 0; k < 128; ++k) {
                const float now = r.engine->tap(BgmOut)[0][k];
                biggestStep = std::max(biggestStep, std::abs(now - last));
                lowest = std::min(lowest, now);
                last = now;
            }
        }
        check(biggestStep < 0.5f / 14400.0f * 2.0f, "曲を入れ替えてもクリックが出ない", fmt("%.6f", biggestStep));
        check(std::abs(lowest + 0.5f) < 1e-3f, "新しい曲が鳴る", fmt("%.4f", lowest));
    }
    {
        // 音が尽きたまま止めても、頭へ戻せる。ファイルが読めなくなったときの形
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 1.2);
        check(bgm.buffered() == 0, "試験の前提：音が尽きている");
        p.bgmTransport.store(BgmPlayer::Stopped);
        steps(r, 0.05);
        check(feeder.serviceRewind(), "尽きたまま ■ を押しても頭へ戻す頼みが来る");
        feeder.fill(48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.05);
        check(r.engine->tap(BgmOut)[0][0] > 0.0f, "尽きた後でも次の ▶ で流れる");

        // 尽きたまま曲を入れ替えても新しい音へ飛ぶ
        steps(r, 1.2);
        std::vector<float> newSong(48000, -0.5f);
        bgm.flush();
        bgm.push(newSong.data(), newSong.data(), 48000);
        steps(r, 0.5);
        check(r.engine->tap(BgmOut)[0][0] < 0.0f, "尽きたまま曲を入れ替えても新しい曲が鳴る");
    }
    {
        // 読み込み中は古い音を新しく鳴らさない
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000);
        bgm.loading.store(true);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.1);
        check(r.engine->tap(BgmOut)[0][0] == 0.0f, "曲の入れ替えの途中は鳴らさない");
        bgm.loading.store(false);
        steps(r, 0.1);
        check(r.engine->tap(BgmOut)[0][0] > 0.0f, "入れ替えが終わると鳴る");
    }
    {
        // 読むのが間に合わないときは、その間だけ無音で、ほかの音は止まらない
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        std::vector<float> m(128, 0.25f);
        p.bgmTransport.store(BgmPlayer::Playing);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), nullptr);
        check(bgm.underruns() == 0, "流し始めの待ちは読み遅れに数えない");
        feeder.fill(2000);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(bgm.underruns() > 0, "途中で尽きると数える", std::to_string(bgm.underruns()));
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.25f) < 1e-6f, "尽きてもほかの音は止まらない");
    }
    {
        // 自動モード
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000 * 8);
        std::vector<float> ok(128, 0.125f);
        p.bgmAuto.store(true);
        for (int i = 0; i < 40; ++i)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "ミュートしていなければ流れない");
        p.okeMute.store(true);
        for (int i = 0; i < 160; ++i)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "PC の音のミュートで流れ始める");
        const int limiterDelay = r.engine->limiter().latencySamples();
        check(r.engine->tap(BgmOut)[0][0] > 0.0f && r.engine->tap(MasterOut)[0][limiterDelay] == r.engine->tap(BgmOut)[0][0], "PC の音は消えて BGM だけが配信へ出る", fmt("%.5f", r.engine->tap(MasterOut)[0][limiterDelay]));
        p.okeMute.store(false);
        for (int i = 0; i < 160; ++i)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Paused, "解除すると一時停止する");
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.125f) < 1e-6f, "解除するとPC の音だけになる", fmt("%.5f", r.engine->tap(MasterOut)[0][0]));
        const int kept = bgm.buffered();
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing && bgm.buffered() < kept + 1 && bgm.buffered() >= kept - 128, "もう一度ミュートすると続きから流れる");

        // 間で押したボタンを優先する
        p.bgmTransport.store(BgmPlayer::Paused);
        for (int i = 0; i < 160; ++i)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Paused, "ミュート中でも ⏸ が効く");
        p.okeMute.store(false);
        r.step(nullptr, ok.data());
        p.bgmTransport.store(BgmPlayer::Stopped);
        for (int i = 0; i < 160; ++i)
            r.step(nullptr, ok.data());
        feeder.serviceRewind();
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "■ の後でもミュートで流れる");
        p.bgmTransport.store(BgmPlayer::Stopped);
        for (int i = 0; i < 160; ++i)
            r.step(nullptr, ok.data());
        feeder.serviceRewind();
        p.okeMute.store(false);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "止めた後の解除では一時停止にしない");

        // 自動を ON にしたときにミュート中ならすぐ流す
        p.bgmAuto.store(false);
        r.step(nullptr, ok.data());
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "自動が OFF ならミュートしても流れない");
        p.bgmAuto.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "自動を ON にしたときにミュート中なら流し始める");

        // 休憩（仕様書 2.46）は全部をミュートする。休憩が変える PC の音のミュートでは流しも止めもしない
        p.okeMute.store(false);
        r.step(nullptr, ok.data());
        p.bgmTransport.store(BgmPlayer::Paused);
        r.step(nullptr, ok.data());
        p.onBreak.store(true);
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Paused, "休憩の PC の音のミュートでは流さない");
        p.okeMute.store(false);
        p.onBreak.store(false);
        r.step(nullptr, ok.data());
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Paused, "休憩を戻しても変えない");
        p.bgmTransport.store(BgmPlayer::Playing);
        r.step(nullptr, ok.data());
        p.onBreak.store(true);
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        p.okeMute.store(false);
        p.onBreak.store(false);
        r.step(nullptr, ok.data());
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "休憩の前から流していた曲は、休憩を戻しても止めない");
        p.bgmTransport.store(BgmPlayer::Paused);
        r.step(nullptr, ok.data());
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "休憩の後は PC の音のミュートでまた流れる");

        // 曲がなければ自動でも ▶ の状態にしない
        Rig empty;
        prepare(empty);
        empty.engine->params.bgmAuto.store(true);
        empty.step(nullptr, nullptr);
        empty.engine->params.okeMute.store(true);
        empty.step(nullptr, nullptr);
        check(empty.engine->params.bgmTransport.load() == BgmPlayer::Stopped, "曲がなければ自動でも流れた状態にしない");
    }
    {
        // 開き直しで、用意した音も位置も失わない
        Rig r;
        prepare(r);
        auto& p = r.engine->params;
        auto& bgm = r.engine->bgm();
        BgmFeeder feeder(bgm);
        feeder.fill(48000);
        p.bgmTransport.store(BgmPlayer::Playing);
        steps(r, 0.4);
        const int kept = bgm.buffered();
        r.prepare(48000.0, 256, 200, 200);
        check(bgm.buffered() == kept, "開き直しても用意した音が残る");
        p.okeMute.store(true);
        r.step(nullptr, nullptr);
        check(p.bgmTransport.load() == BgmPlayer::Playing, "開き直しで状態が変わらない");
    }
}

// --- マスターのリミッター（仕様書 5.8）-----------------------------------------------

// 16 倍に補間して True Peak を測る。リミッターの中の読みとは別の、長いフィルターを使う
double truePeakDb(const std::vector<float>& x, size_t from, size_t to)
{
    constexpr int kFactor = 16;
    constexpr int kHalf = 64;
    static const std::vector<double> table = [] {
        std::vector<double> t(static_cast<size_t>(kFactor * kHalf * 2 + 1));
        for (int i = -kFactor * kHalf; i <= kFactor * kHalf; ++i) {
            const double u = static_cast<double>(i) / kFactor;
            const double w = 0.5 + 0.5 * std::cos(kPi * u / kHalf);
            t[static_cast<size_t>(i + kFactor * kHalf)] = (i == 0 ? 1.0 : std::sin(kPi * u) / (kPi * u)) * w * w;
        }
        return t;
    }();
    double best = 0.0;
    for (size_t n = std::max<size_t>(from, kHalf); n + kHalf + 1 < std::min(to, x.size()); ++n) {
        // 近くが明らかに小さければ飛ばす。速くするため
        float local = 0.0f;
        for (int k = -3; k <= 4; ++k)
            local = std::max(local, std::abs(x[static_cast<size_t>(static_cast<long long>(n) + k)]));
        if (local < 0.5f)
            continue;
        for (int p = 0; p < kFactor; ++p) {
            double sum = 0.0;
            for (int k = -kHalf + 1; k <= kHalf; ++k)
                sum += static_cast<double>(x[static_cast<size_t>(static_cast<long long>(n) + k)]) * table[static_cast<size_t>((k * kFactor - p) + kFactor * kHalf)];
            best = std::max(best, std::abs(sum));
        }
    }
    return best > 0.0 ? 20.0 * std::log10(best) : -200.0;
}

// 音を通して、右の出力を返す。左も同じ音なので右だけ見る
std::vector<float> runLimiter(MasterLimiter& limiter, const std::vector<float>& in, int block = 128, bool on = true)
{
    std::vector<float> l = in, r = in;
    float* io[2] = {nullptr, nullptr};
    for (size_t at = 0; at < in.size(); at += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), in.size() - at));
        io[0] = l.data() + at;
        io[1] = r.data() + at;
        limiter.process(io, n, on);
    }
    return r;
}

void testLimiter()
{
    std::puts("マスターのリミッター（仕様書 5.8）");
    const double ceiling = MasterLimiter::kCeilingDb + 0.005;
    constexpr double fs = 48000.0;
    const auto makeSine = [](double hz, double level, double seconds = 1.0, double rate = 48000.0) {
        std::vector<float> v(static_cast<size_t>(seconds * rate));
        for (size_t i = 0; i < v.size(); ++i)
            v[i] = static_cast<float>(level * std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate + 0.3));
        return v;
    };
    // 帯域を絞った雑音。音楽の代わり
    const auto makeNoise = [](double band, double level, double seconds = 1.0, double rate = 48000.0) {
        std::mt19937 rng(7);
        std::normal_distribution<double> dist;
        const int half = 128;
        std::vector<double> kernel(static_cast<size_t>(half * 2 + 1));
        for (int i = -half; i <= half; ++i) {
            const double w = 0.5 + 0.5 * std::cos(kPi * i / half);
            kernel[static_cast<size_t>(i + half)] = (i == 0 ? band : std::sin(kPi * band * i) / (kPi * i)) * w;
        }
        const auto total = static_cast<size_t>(seconds * rate);
        std::vector<double> white(total + kernel.size());
        for (auto& w : white)
            w = dist(rng);
        std::vector<float> v(total);
        double peak = 0.0;
        std::vector<double> y(total);
        for (size_t i = 0; i < total; ++i) {
            double s = 0.0;
            for (size_t k = 0; k < kernel.size(); ++k)
                s += white[i + k] * kernel[k];
            y[i] = s;
            peak = std::max(peak, std::abs(s));
        }
        for (size_t i = 0; i < total; ++i)
            v[i] = static_cast<float>(y[i] / peak * level);
        return v;
    };

    {
        MasterLimiter limiter;
        limiter.prepare(fs);
        check(limiter.latencySamples() == 24, "48 kHz で遅延は 24 サンプル（0.5 ms）", std::to_string(limiter.latencySamples()));

        // 上限より小さい音には何もしない
        auto quiet = makeNoise(0.8, 0.6);
        const auto out = runLimiter(limiter, quiet);
        int wrong = 0;
        for (size_t i = static_cast<size_t>(limiter.latencySamples()); i < out.size(); ++i)
            if (out[i] != quiet[i - static_cast<size_t>(limiter.latencySamples())])
                ++wrong;
        check(wrong == 0, "小さい音は 1 ビットも変えない（−4.4 dBFS の雑音）", std::to_string(wrong) + " か所");
    }
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        MasterLimiter limiter;
        limiter.prepare(rate);
        const double ms = limiter.latencySamples() * 1000.0 / rate;
        check(ms <= 0.5, fmt("%.0f Hz で遅延が 0.5 ms 以下", rate), fmt("%.3f ms", ms));
        // 遅延の報告が本当の遅れと合う。上限より小さいインパルスで確かめる
        std::vector<float> impulse(2048, 0.0f);
        impulse[100] = 0.5f;
        const auto out = runLimiter(limiter, impulse);
        check(std::abs(out[100 + static_cast<size_t>(limiter.latencySamples())] - 0.5f) < 1e-6f, fmt("%.0f Hz で報告した遅延の位置に音が出る", rate));
    }
    {
        // 上限を超えないこと。音楽に近い信号と、強く入れた信号
        struct Case {
            const char* name;
            std::vector<float> signal;
            double limitDb;
        };
        std::vector<Case> cases;
        for (const double hz : {100.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 20000.0})
            cases.push_back({nullptr, makeSine(hz, 3.5), ceiling});
        cases.push_back({"12 kHz までの雑音 +6 dB", makeNoise(0.5, 2.0), ceiling});
        cases.push_back({"16 kHz までの雑音 +6 dB", makeNoise(0.667, 2.0), ceiling});
        cases.push_back({"20 kHz までの雑音 +12 dB", makeNoise(0.833, 4.0), ceiling});
        cases.push_back({"サンプルの間にピークが来るサイン波", makeSine(12000.0, 2.0), ceiling});
        // 音楽ではない信号の限界（仕様書 5.8）
        auto clipped = makeNoise(0.667, 4.0);
        for (auto& v : clipped)
            v = std::clamp(v, -1.0f, 1.0f) * 1.8f;
        cases.push_back({"12 dB 潰した雑音 +5 dB", clipped, -0.8});
        cases.push_back({"全帯域の雑音 +12 dB", makeNoise(1.0, 4.0), -0.3});
        std::vector<float> square(48000);
        for (size_t i = 0; i < square.size(); ++i)
            square[i] = (i / 4) % 2 == 0 ? 1.26f : -1.26f;
        cases.push_back({"6 kHz の矩形波 +3 dB", square, -0.15});
        int hz = 0;
        const double hzList[] = {100.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 20000.0};
        for (const auto& c : cases) {
            MasterLimiter limiter;
            limiter.prepare(fs);
            const auto out = runLimiter(limiter, c.signal);
            const double tp = truePeakDb(out, 2000, out.size());
            const std::string name = c.name != nullptr ? std::string(c.name) : fmt("%.0f Hz のサイン波 +11 dB", hzList[hz++]);
            check(tp <= c.limitDb, name + fmt(" で %.1f dBTP を超えない", std::round(c.limitDb * 10.0) / 10.0), fmt("%.3f dB", tp));
        }
    }
    for (const double rate : {44100.0, 96000.0}) {
        MasterLimiter limiter;
        limiter.prepare(rate);
        const auto out = runLimiter(limiter, makeNoise(0.5, 3.0, 1.0, rate));
        const double tp = truePeakDb(out, 2000, out.size());
        check(tp <= ceiling, fmt("%.0f Hz でも −1.0 dBTP を超えない", rate), fmt("%.3f dB", tp));
    }
    {
        // どんなに強い音でも、サンプルの値は上限を超えない
        MasterLimiter limiter;
        limiter.prepare(fs);
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> dist(-40.0f, 40.0f);
        std::vector<float> wild(48000);
        for (auto& v : wild)
            v = dist(rng);
        const auto out = runLimiter(limiter, wild);
        float peak = 0.0f;
        for (const float v : out)
            peak = std::max(peak, std::abs(v));
        check(peak <= 0.8914f, "+32 dB の雑音でもサンプルの値は上限を超えない", fmt("%.4f", peak));
    }
    {
        // リリースは 300 ms（dB で 1/e）
        MasterLimiter limiter;
        limiter.prepare(fs);
        auto burst = makeSine(1000.0, 3.0, 0.5);
        burst.resize(burst.size() + 48000 * 3, 0.0f);
        std::vector<float> l = burst, r = burst;
        float* io[2];
        double atEnd = 0.0, after = 0.0;
        for (size_t at = 0; at + 64 <= burst.size(); at += 64) {
            io[0] = l.data() + at;
            io[1] = r.data() + at;
            limiter.process(io, 64, true);
            if (at + 64 == 24000)
                atEnd = 20.0 * std::log10(limiter.currentGain());
            if (at + 64 == 24000 + 14400)
                after = 20.0 * std::log10(limiter.currentGain());
        }
        check(atEnd < -10.0, "強い音の間は音量を下げる", fmt("%.2f dB", atEnd));
        check(std::abs(after / atEnd - std::exp(-1.0)) < 0.03, "0.3 秒で下げ幅が 1/e に戻る", fmt("%.3f", after / atEnd));
        check(limiter.currentGain() > 0.9995f, "3 秒で戻りきる", fmt("%.5f", limiter.currentGain()));
    }
    {
        // 長く伸ばす音で音量が揺れない。歌に合わせる（仕様書 5.8）
        MasterLimiter limiter;
        limiter.prepare(fs);
        const auto note = makeSine(220.0, 2.0, 3.0);
        const auto out = runLimiter(limiter, note);
        float lowest = 1.0f, highest = 0.0f;
        for (size_t start = 48000; start + 480 < out.size(); start += 480) {
            float p = 0.0f;
            for (size_t i = start; i < start + 480; ++i)
                p = std::max(p, std::abs(out[i]));
            lowest = std::min(lowest, p);
            highest = std::max(highest, p);
        }
        check(20.0 * std::log10(highest / lowest) < 0.02, "伸ばす音で大きさが揺れない", fmt("%.4f dB", 20.0 * std::log10(highest / lowest)));
    }
    {
        // ON/OFF：遅延は変わらず、クリックが出ない
        MasterLimiter limiter;
        limiter.prepare(fs);
        const auto signal = makeSine(1000.0, 2.0, 1.0);
        std::vector<float> l = signal, r = signal;
        float* io[2];
        float biggest = 0.0f;
        for (size_t at = 0; at + 64 <= signal.size(); at += 64) {
            io[0] = l.data() + at;
            io[1] = r.data() + at;
            limiter.process(io, 64, at < 24000);
        }
        for (size_t i = 12000; i + 1 < signal.size(); ++i)
            biggest = std::max(biggest, std::abs(l[i + 1] - l[i]));
        // 1 kHz の 2.0 の傾きは 1 サンプルで最大 0.262。切り替えがあってもそれを超えない
        check(biggest < 0.27f, "ON から OFF でクリックが出ない", fmt("%.4f", biggest));
        const auto d = static_cast<size_t>(limiter.latencySamples());
        check(std::abs(l[40000] - signal[40000 - d]) < 1e-5f, "OFF は同じ遅延で元の音のまま", fmt("%.6f", l[40000] - signal[40000 - d]));
    }
    {
        // 経路：マスターの一番後ろ。OFF にすると超える
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.okeFader.store(1.0f);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[MasterOut].store(true);
        r.prepare(48000.0, 128, 200, 200);
        check(p.limiterOn.load(), "最初は ON");
        std::vector<float> loud(128, 2.0f);
        for (int i = 0; i < 100; ++i)
            r.step(loud.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100]) < 0.8914f, "声を上げてもマスターは上限で止まる", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        check(std::abs(r.outL[100]) < 0.8914f, "⑥ でも上限の後の音が聞こえる", fmt("%.4f", r.outL[100]));
        p.limiterOn.store(false);
        for (int i = 0; i < 40; ++i)
            r.step(loud.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 2.0f) < 1e-5f, "OFF にすると何もしない", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        p.limiterOn.store(true);
        p.masterFader.store(0.5f);
        for (int i = 0; i < 100; ++i)
            r.step(loud.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100]) < 0.8914f, "マスターのフェーダーの後で掛かる");
        check(std::abs(r.engine->latencyInfo().xMs - (200.0 + r.engine->limiter().latencySamples()) * 1000.0 / 48000.0) < 3.0, "映像と揃える時間にリミッターの遅延が入る", fmt("%.3f ms", r.engine->latencyInfo().xMs));
    }
    {
        // OBS へ渡す音でも上限を守る。時計を合わせるリサンプルの後で測る
        auto shared = std::make_unique<SharedAudio>();
        Rig r;
        r.engine->params.eqOn.store(false);
        r.prepare(48000.0, 256, 200, 200, shared.get());
        const auto song = makeNoise(0.667, 2.5, 3.0);
        for (size_t at = 0; at + 256 <= song.size(); at += 256)
            r.step(song.data() + at, nullptr);
        const uint32_t ring = shared->header.ringFrames.load();
        const uint64_t w = shared->header.writeFrame.load();
        const uint32_t count = 48000;
        std::vector<float> rec(count);
        for (uint32_t i = 0; i < count; ++i)
            rec[i] = shared->samples[0][(w - count + i) % ring];
        const double tp = truePeakDb(rec, 0, rec.size());
        check(tp <= ceiling, "OBS へ渡す音でも −1.0 dBTP を超えない", fmt("%.3f dB", tp));
    }
}

// --- マイクのミュートを 3 つに分ける（仕様書 2.115）-------------------------------------
// 配信の側と配信以外の側（OBS 以外の出力の「声だけ」）を別々に絞る。センドの戻りも側ごと。遅れは同じ
void testVoiceMuteSides()
{
    std::puts("マイクのミュートを 3 つに分ける（仕様書 2.115）");
    // 声とセンドの戻り（0.1 の定数を足すセンド）。声 0.25・戻り 0.1
    const auto make = [](Rig& r, ConstChain& echo) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.extraActive.store(true);
        p.extraVoiceOnly.store(true);
        p.sendAmount[0][0].store(1.0f);
        r.engine->setChainBeforeStart(sendColumn(0), &echo);
        r.prepare(48000.0, 128, 200, 200);
    };
    const auto peaks = [](Rig& r, const std::vector<float>& m, int blocks) {
        std::pair<float, float> most{0.0f, 0.0f};   // 配信・声だけの出力
        for (int i = 0; i < blocks; ++i) {
            r.step(m.data(), nullptr);
            for (int k = 0; k < r.n; ++k) {
                most.first = std::max(most.first, std::abs(r.engine->tap(MasterOut)[0][k]));
                most.second = std::max(most.second, std::abs(r.engine->extraOutput()[0][k]));
            }
        }
        return most;
    };
    {
        Rig r;
        ConstChain echo(0.1f);
        make(r, echo);
        auto& p = r.engine->params;
        std::vector<float> m(128, 0.25f);
        peaks(r, m, 100);
        auto both = peaks(r, m, 10);
        check(std::abs(both.first - 0.35f) < 1e-4f && std::abs(both.second - 0.35f) < 1e-4f, "ミュートなし：配信にも声だけの出力にも声と戻りが届く", fmt("%.4f", both.first) + fmt(" / %.4f", both.second));
        p.voiceMutes[0].store(true);
        peaks(r, m, 60);
        auto stream = peaks(r, m, 10);
        check(stream.first < 1e-5f && std::abs(stream.second - 0.35f) < 1e-4f, "配信だけ：配信から声と戻りが消えて、声だけの出力には届く", fmt("%.4f", stream.first) + fmt(" / %.4f", stream.second));
        p.voiceMutes[0].store(false);
        p.voiceMutesOther[0].store(true);
        peaks(r, m, 60);
        auto other = peaks(r, m, 10);
        check(std::abs(other.first - 0.35f) < 1e-4f && other.second < 1e-5f, "配信以外：声だけの出力から声と戻りが消えて、配信には届く", fmt("%.4f", other.first) + fmt(" / %.4f", other.second));
        p.voiceMutes[0].store(true);
        peaks(r, m, 60);
        auto none = peaks(r, m, 10);
        check(none.first < 1e-5f && none.second < 1e-5f, "両方：どちらにも届かない", fmt("%.4f", none.first) + fmt(" / %.4f", none.second));
        // ヘッドホンはどれでも聞こえたまま
        p.monitorOn[VoicePost].store(true);
        peaks(r, m, 20);
        float phones = 0.0f;
        for (int k = 0; k < r.n; ++k)
            phones = std::max(phones, std::abs(r.outL[static_cast<size_t>(k)]));
        check(phones > 0.05f, "両方のミュートでもヘッドホンには聞こえる", fmt("%.4f", phones));
    }
    {
        // 片方の側のミュートは、もう片方の出力を 1 ビットも変えない（遅れも音も同じ）。
        // ミュートなしの声だけの出力が前の版と同じことは、音のハッシュ（5 通り）で確かめた（2026-11-18）
        Rig a, s, o;
        ConstChain ea(0.1f), es(0.1f), eo(0.1f);
        make(a, ea);
        make(s, es);
        make(o, eo);
        s.engine->params.voiceMutes[0].store(true);        // 配信だけ
        o.engine->params.voiceMutesOther[0].store(true);   // 配信以外
        std::vector<float> m(128, 0.0f);
        double phase = 0.0;
        bool extraSame = true, streamSame = true;
        for (int b = 0; b < 400; ++b) {
            for (auto& v : m) {
                v = static_cast<float>(0.3 * std::sin(phase));
                phase += 2.0 * kPi * 997.0 / 48000.0;
            }
            a.step(m.data(), nullptr);
            s.step(m.data(), nullptr);
            o.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k) {
                extraSame = extraSame && a.engine->extraOutput()[0][k] == s.engine->extraOutput()[0][k] && a.engine->extraOutput()[1][k] == s.engine->extraOutput()[1][k];
                streamSame = streamSame && a.engine->tap(MasterOut)[0][k] == o.engine->tap(MasterOut)[0][k] && a.engine->tap(MasterOut)[1][k] == o.engine->tap(MasterOut)[1][k];
            }
        }
        check(extraSame, "配信だけのミュートは声だけの出力を 1 ビットも変えない");
        check(streamSame, "配信以外のミュートは配信の音を 1 ビットも変えない");
    }
    {
        // 配信以外のミュートも揃える遅延の前で効く。ミュートの間に喋った声が、解いた後に声だけの出力へ出ない（配信の側と同じ）
        Rig r;
        ConstChain echo(0.0f);
        make(r, echo);
        auto& p = r.engine->params;
        p.sendAmount[0][0].store(0.0f);
        std::vector<float> quiet(128, 0.0f), talk(128, 0.25f);
        peaks(r, quiet, 100);
        p.voiceMutesOther[0].store(true);
        peaks(r, quiet, 10);
        peaks(r, talk, 20);    // ミュートの間に喋る
        p.voiceMutesOther[0].store(false);
        const auto after = peaks(r, quiet, 80);
        check(after.second < 1e-5f, "配信以外のミュートの間の声は、解いた後も声だけの出力に出ない", fmt("%.5f", after.second));
        check(after.first > 0.2f, "配信には遅れて届く（遅延がある形で試している）", fmt("%.4f", after.first));
    }
}

// --- 別の出力（仕様書 8.4）-----------------------------------------------------------
void testExtraOutput()
{
    std::puts("別の出力（仕様書 8.4）");
    const auto make = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.extraActive.store(true);
        p.okeFader.store(1.0f);
        r.prepare(48000.0, 128, 200, 200);
    };
    {
        // マスターを送る
        Rig r;
        make(r);
        std::vector<float> m(128, 0.25f), ok(128, 0.125f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        const float* const* out = r.engine->extraOutput();
        check(std::abs(out[0][100] - 0.375f) < 1e-5f && std::abs(out[1][100] - 0.375f) < 1e-5f, "マスターを選ぶと声とPC の音が届く", fmt("%.4f", out[0][100]));
        check(out[0][100] == r.engine->tap(MasterOut)[0][100], "OBS と同じリミッターの後の音");

        // 声だけに切り替える。クリックが出ない
        auto& p = r.engine->params;
        p.extraVoiceOnly.store(true);
        float biggest = 0.0f, last = out[0][127];
        for (int i = 0; i < 8; ++i) {
            r.step(m.data(), ok.data());
            for (int k = 0; k < 128; ++k) {
                biggest = std::max(biggest, std::abs(out[0][k] - last));
                last = out[0][k];
            }
        }
        check(biggest < 0.125f / 480.0f * 1.5f, "送る音を切り替えてもクリックが出ない", fmt("%.6f", biggest));
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(out[0][100] - 0.25f) < 1e-5f, "声だけを選ぶとPC の音が入らない", fmt("%.4f", out[0][100]));
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.375f) < 1e-5f, "OBS の音は変わらない");

        // 声のミュート（仕様書 2.115）。両方のミュートは声だけの出力にも効く。配信だけのミュートは効かない
        p.voiceMute.store(true);
        p.voiceMutesOther[0].store(true);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(out[0][100]) < 1e-6f, "マイクの両方のミュートは声だけの出力にも効く");
        p.voiceMutesOther[0].store(false);
        for (int i = 0; i < 20; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(out[0][100] - 0.25f) < 1e-5f && std::abs(r.engine->tap(MasterOut)[0][100] - 0.125f) < 1e-5f, "配信だけのミュートは声だけの出力に効かない（配信からは消える）",
              fmt("%.4f", out[0][100]) + fmt(" / %.4f", r.engine->tap(MasterOut)[0][100]));
        p.voiceMute.store(false);

        // 声だけでも上限を守る
        std::vector<float> loud(128, 3.0f);
        for (int i = 0; i < 100; ++i)
            r.step(loud.data(), ok.data());
        check(std::abs(out[0][100]) < 0.8914f, "声だけでもリミッターが効く", fmt("%.4f", out[0][100]));

        // 測定の間は切る
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        p.measuring.store(true);
        for (int i = 0; i < 10; ++i)
            r.step(m.data(), ok.data());
        check(out[0][100] == 0.0f, "遅延の測定の間は別の出力も切る", fmt("%.4f", out[0][100]));
    }
    {
        // 音のある声とセンドが声だけの出力へ届く
        Rig r;
        ConstChain echo(0.1f);
        r.engine->params.sendAmount[0][0].store(1.0f);
        r.engine->setChainBeforeStart(sendColumn(0), &echo);
        r.engine->params.extraVoiceOnly.store(true);
        make(r);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        check(std::abs(r.engine->extraOutput()[0][100] - 0.35f) < 1e-5f, "声だけにはセンドの戻りも入る", fmt("%.4f", r.engine->extraOutput()[0][100]));
    }
    testVoiceMuteSides();
    {
        // 受け取りの部品を逆向きに使う形。ASIO の時計で入れて、再生デバイスの時計で取り出す（+32 ppm・44.1 kHz の機材）
        PcInput ring;
        ring.prepare(48000.0, 44100.0, 441);
        std::vector<float> in(256), left(441), right(441);
        double phase = 0.0;
        const double asioPeriod = 256.0 / 48000.0 / (1.0 + 32e-6);
        double nextPush = 0.0, nextPull = 0.05;
        long long pulled = 0;
        double peak = 0.0;
        for (int step = 0; step < 200000 && nextPull < 60.0; ++step) {
            if (nextPush <= nextPull) {
                for (auto& v : in) {
                    v = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / 48000.0;
                }
                ring.push(in.data(), in.data(), 256, nextPush);
                nextPush += asioPeriod;
            } else {
                ring.pull(left.data(), right.data(), 441, nextPull);
                nextPull += 0.010;
                pulled += 441;
                if (nextPull > 5.0)
                    for (const float v : left)
                        peak = std::max(peak, static_cast<double>(std::abs(v)));
            }
        }
        const auto stats = ring.stats();
        check(stats.underruns == 0 && stats.overflows == 0, "時計もレートも違う再生デバイスへ 60 秒途切れず渡せる", std::to_string(stats.underruns) + " / " + std::to_string(stats.overflows));
        check(std::abs(peak - 0.5) < 0.01, "大きさが変わらない", fmt("%.4f", peak));
        check(stats.fillMs < 45.0, "ためる音が増え続けない", fmt("%.1f ms", stats.fillMs));
    }
}

// --- チャンネルストリップ（仕様書 5.9）--------------------------------------------------

// 中の部分の音の大きさ（dB）
double levelDb(const std::vector<float>& v, size_t from)
{
    const double r = rms(v, from);
    return r > 0.0 ? 20.0 * std::log10(r) : -200.0;
}

std::vector<float> sineWave(double hz, double level, double seconds, double rate)
{
    std::vector<float> v(static_cast<size_t>(seconds * rate));
    for (size_t i = 0; i < v.size(); ++i)
        v[i] = static_cast<float>(level * std::sin(2.0 * kPi * hz * static_cast<double>(i) / rate));
    return v;
}

std::vector<float> runStrip(ChannelStrip& strip, const StripParams& p, const std::vector<float>& in, int block = 128)
{
    std::vector<float> l = in, r = in;
    float* io[2];
    for (size_t at = 0; at < in.size(); at += static_cast<size_t>(block)) {
        const int n = static_cast<int>(std::min<size_t>(static_cast<size_t>(block), in.size() - at));
        io[0] = l.data() + at;
        io[1] = r.data() + at;
        strip.process(io, n, p);
    }
    return l;
}

void setNeutral(StripParams& p)
{
    p.on.store(true);
    p.highPassHz.store(0.0f);
    p.expanderRatio.store(1.0f);
    p.compReduction.store(0.0f);
    p.compGainDb.store(0.0f);
    p.deEssThresholdDb.store(0.0f);
}

// 録音機（仕様書 2.49）。音のスレッドの側
void testTape()
{
    std::puts("録音機の音のスレッドの側（仕様書 2.49）");
    {
        TapeRing ring;
        std::vector<float> l(128, 0.25f), r(128, -0.25f), a(256), b(256);
        ring.push(l.data(), r.data(), 128);
        check(ring.available() == 0 && ring.dropped() == 0, "録っていない間は何も入らない");
        ring.enabled.store(true);
        ring.push(l.data(), r.data(), 128);
        const int got = ring.pop(a.data(), b.data(), 256);
        check(got == 128 && a[0] == 0.25f && b[127] == -0.25f && ring.available() == 0, "入れたとおりに取り出せる");

        // 箱の端をまたいでも順番がずれない
        std::vector<float> x(4096), y(4096), ox(4096), oy(4096);
        long long written = 0, read = 0;
        bool same = true;
        for (int round = 0; round < 400; ++round) {
            for (int i = 0; i < 4096; ++i) {
                x[static_cast<size_t>(i)] = static_cast<float>((written + i) % 8191);
                y[static_cast<size_t>(i)] = -x[static_cast<size_t>(i)];
            }
            ring.push(x.data(), y.data(), 4096);
            written += 4096;
            const int n = ring.pop(ox.data(), oy.data(), 4096);
            for (int i = 0; i < n; ++i)
                same = same && ox[static_cast<size_t>(i)] == static_cast<float>((read + i) % 8191) && oy[static_cast<size_t>(i)] == -ox[static_cast<size_t>(i)];
            read += n;
        }
        check(same && read == written && written > TapeRing::kCapacity, "箱の端をまたいでも順番がずれない", std::to_string(written));

        // あふれたら捨てて数える。止まらない
        std::vector<float> big(TapeRing::kCapacity - 100, 0.5f);
        ring.push(big.data(), big.data(), static_cast<int>(big.size()));
        ring.push(l.data(), r.data(), 128);
        check(ring.dropped() == 128 && ring.available() == static_cast<int>(big.size()), "あふれた分は捨てて数える", std::to_string(ring.dropped()));
        ring.discardPending();
        check(ring.available() == 0, "残りを捨てられる");
    }
    {
        Rig r;
        r.prepare(48000.0, 128, 200, 200);
        auto& p = r.engine->params;
        std::vector<float> ok(128, 0.125f);
        p.monitorOn[static_cast<size_t>(OkePre)].store(false);
        p.monitorOn[static_cast<size_t>(OkePost)].store(false);
        for (int i = 0; i < 200; ++i)
            r.step(nullptr, ok.data());
        auto& ring = r.engine->tapeRing();
        check(ring.available() == 0, "録っていなければ箱は動かない");
        ring.enabled.store(true);
        r.step(nullptr, ok.data());
        std::vector<float> a(256), b(256);
        const int got = ring.pop(a.data(), b.data(), 256);
        const auto* master = r.engine->tap(MasterOut);
        check(got == 128 && a[100] == master[0][100] && b[100] == master[1][100] && std::abs(a[100]) > 0.01f, "配信に流す音をそのまま録る", std::to_string(got) + fmt(" %.4f", a[100]));
        ring.enabled.store(false);
        const float before = r.outL[100];
        const float masterBefore = master[0][100];

        // 再生はヘッドホンだけに足す
        auto& player = r.engine->tapePlayer();
        std::vector<float> tape(48000, 0.5f);
        player.flush();
        player.push(tape.data(), tape.data(), 48000);
        player.hasAudio.store(true);
        r.step(nullptr, ok.data());
        check(std::abs(r.outL[100] - before) < 1e-6f, "止めている間は足さない");
        p.tapeTransport.store(BgmPlayer::Playing);
        for (int i = 0; i < 10; ++i)
            r.step(nullptr, ok.data());
        // ヘッドホン全体は最初 −6 dB
        const float expected = before + 0.5f * 0.50118721f;
        check(std::abs(r.outL[100] - expected) < 1e-4f, "再生するとヘッドホンに足す。音量はヘッドホン全体", fmt("%.4f", r.outL[100]) + fmt(" / %.4f", expected));
        check(std::abs(r.engine->tap(MasterOut)[0][100] - masterBefore) < 1e-6f, "配信に流す音には入らない", fmt("%.5f", r.engine->tap(MasterOut)[0][100]));
        p.tapeTransport.store(BgmPlayer::Paused);
        for (int i = 0; i < 10; ++i)
            r.step(nullptr, ok.data());
        check(std::abs(r.outL[100] - before) < 1e-6f, "止めるとヘッドホンから消える", fmt("%.4f", r.outL[100]));
        const long long at = player.readPosition();
        r.step(nullptr, ok.data());
        check(player.readPosition() == at && !player.needsPull(BgmPlayer::Paused), "止めている間は位置が進まず、手間も掛からない");
    }
}

// 0.30 の検査（2026-11-08）
void testAudit030()
{
    std::puts("0.30 の検査（2026-11-08）");
    const auto sine = [](std::vector<float>& m, double& phase, double level) {
        for (auto& v : m) {
            v = static_cast<float>(level * std::sin(phase));
            phase += 2.0 * kPi * 1000.0 / 48000.0;
        }
    };
    const auto peakOf = [](const float* const* tap, int n) {
        float peak = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < n; ++k)
                peak = std::max(peak, std::abs(tap[c][k]));
        return peak;
    };

    // D3：左右別 → 1 つ → すぐ左右別で、右の声が配信で無音のままにならない
    for (const int blocksBeforeBack : {1, 3, 8}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.voiceMutes[0].store(true);   // 配信で聞こえるのは右だけ
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256);
        double phase = 0.0;
        const auto run = [&](int blocks) {
            float peak = 0.0f;
            for (int b = 0; b < blocks; ++b) {
                sine(m, phase, 0.25);
                r.step(m.data(), nullptr);
                peak = std::max(peak, peakOf(r.engine->tap(MasterOut), 256));
            }
            return peak;
        };
        const float before = run(200);
        p.voiceSplit.store(false);
        run(blocksBeforeBack);
        p.voiceSplit.store(true);
        run(200);
        const float after = run(50);
        check(before > 0.05f && std::abs(after - before) < 0.01f, "1 つへ戻す途中で左右別へ戻しても、右の声が配信から消えない", std::to_string(blocksBeforeBack) + fmt(" ブロック：前 %.3f", before) + fmt(" 後 %.3f", after));
    }

    // D9：右をミュートしたまま 1 つへ戻すとき、右の声が配信へ漏れない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.voiceMutes[0].store(true);
        p.voiceMutes[1].store(true);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256);
        double phase = 0.0;
        for (int b = 0; b < 200; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
        }
        // setVoiceSplit(false) と同じ順
        p.voiceSplit.store(false);
        p.voiceMutes[1].store(false);
        float leak = 0.0f;
        for (int b = 0; b < 100; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
            leak = std::max(leak, peakOf(r.engine->tap(MasterOut), 256));
        }
        check(leak < 0.001f, "右をミュートしたまま 1 つへ戻しても配信へ漏れない", fmt("%.4f", leak));
    }

    // D10：右の列のリミッターに前の声を残さない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.voiceMutes[0].store(true);
        p.stripFx[static_cast<size_t>(stripFxOfVoice(1))].limiterOn.store(true);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256);
        double phase = 0.0;
        for (int b = 0; b < 200; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
        }
        // 声を入れたまま 1 つへ戻す。右の列はそこで止まるので、先読みの分に声が残る
        p.voiceSplit.store(false);
        for (int b = 0; b < 100; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
        }
        std::fill(m.begin(), m.end(), 0.0f);
        p.voiceSplit.store(true);
        float stale = 0.0f;
        for (int b = 0; b < 100; ++b) {
            r.step(m.data(), nullptr);
            stale = std::max(stale, peakOf(r.engine->tap(MasterOut), 256));
        }
        check(stale < 0.001f, "左右別へ戻したとき、右のトラックのリミッターに前の声が残らない", fmt("%.4f", stale));
    }

    // D6：入力の列を外して同じ置き場へ足し直しても、前の音を鳴らさない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotInput);
        DelayChain voice(1024);
        r.engine->setChainBeforeStart(Column::Voice, &voice);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256, 0.0f);
        const auto feed = [&](float v) {
            std::fill_n(r.engine->slotInputBuffer(0)[0], 256, v);
            std::fill_n(r.engine->slotInputBuffer(0)[1], 256, v);
        };
        for (int b = 0; b < 200; ++b) {
            feed(0.25f);
            r.step(m.data(), nullptr);
        }
        p.slotKind[0].store(SlotSend);
        for (int b = 0; b < 100; ++b) {
            feed(0.25f);
            r.step(m.data(), nullptr);
        }
        p.slotKind[0].store(SlotInput);
        float stale = 0.0f;
        for (int b = 0; b < 100; ++b) {
            feed(0.0f);
            r.step(m.data(), nullptr);
            stale = std::max(stale, peakOf(r.engine->tap(MasterOut), 256));
        }
        check(stale < 0.001f, "入力のトラックを足し直しても前の音を鳴らさない", fmt("%.4f", stale));
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
        (void) r.engine->takeRetiredChain(Column::Voice);
    }

    // D7：直接のとき、内蔵リバーブの残響が VST の抜き差しで切れたり飛んだりしない
    for (const int latency : {1024, 0}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.okeDirect.store(true);
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        fx.reverbOn.store(true);
        fx.reverbAmount.store(1.0f);
        fx.reverbSeconds.store(3.0f);
        r.prepare(48000.0, 256, 200, 200);
        auto* chain = new DelayChain(latency);
        std::vector<float> m(256);
        double phase = 0.0;
        float prev = 0.0f, worst = 0.0f, normal = 0.0f;
        for (int b = 0; b < 1400; ++b) {
            sine(m, phase, 0.5);
            if (b == 400)
                r.engine->requestChainSwap(Column::Voice, chain);
            if (b == 900)
                r.engine->requestChainSwap(Column::Voice, nullptr);
            r.step(m.data(), nullptr);
            const float step = biggestStep(r.engine->tap(MasterOut)[0], 256, prev);
            if (b > 200 && b < 400)
                normal = std::max(normal, step);
            if (b >= 400)
                worst = std::max(worst, step);
        }
        check(worst < normal * 1.5f + 0.02f, "直接のとき、VST の抜き差しで内蔵リバーブの残響に段差が出ない", std::to_string(latency) + fmt("：段差 %.3f", worst) + fmt("（ふだん %.3f）", normal));
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
        (void) r.engine->takeRetiredChain(Column::Voice);
        delete chain;
    }

    // D5：長く止まったときに捨てすぎない
    for (const double gap : {3.0, 5.0}) {
        StampRig r(256, false);
        r.run(30.0);
        const double before = r.average(2.0);
        r.run(gap, false);
        r.in.markStreamStart();
        r.run(0.2);
        const double after = r.average(1.0);
        check(std::abs(after - before) < 0.012 && r.in.stats().underruns == 0, "長く止まっても PC の音を捨てすぎない", fmt("止まった %.1f 秒", gap) + fmt("：前 %.1f ms", before * 1000.0) + fmt(" 後 %.1f ms", after * 1000.0) + " 音切れ " + std::to_string(r.in.stats().underruns));
    }

    // D15：大きなバッファで動き始めに音切れを数えない
    for (const int block : {1024, 2048}) {
        StampRig r(block, false);
        r.run(3.0);
        check(r.in.stats().underruns == 0, "大きなバッファの動き始めに音切れを数えない", std::to_string(block) + "：" + std::to_string(r.in.stats().underruns));
    }

    // D4：マイクの受け口は目標を動かさない形にできる。時間で揃え直さないので、途中で声と PC の音がずれない
    {
        StampRig r(480, false);
        r.in.setKeepTarget(true);
        r.run(10.0);
        const double early = r.in.stats().targetMs;
        r.run(120.0);
        check(std::abs(r.in.stats().targetMs - early) < 0.01, "マイクの受け口の遅れは時間で変わらない", fmt("%.1f ms", early) + fmt(" → %.1f ms", r.in.stats().targetMs));
        StampRig free(480, false);
        free.run(130.0);
        check(free.in.stats().targetMs < early - 1.0, "PC の音の受け口は今までどおり詰める", fmt("%.1f ms", free.in.stats().targetMs));
    }

    // 休憩（検査の 5・6）：機材を開き直しても、自動を入れても、休憩の前と比べて動く
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        r.prepare(48000.0, 128, 200, 200);
        r.engine->bgm().hasAudio.store(true);
        std::vector<float> ok(128, 0.0f);
        p.bgmAuto.store(true);
        p.bgmTransport.store(BgmPlayer::Playing);
        r.step(nullptr, ok.data());
        p.onBreak.store(true);
        p.okeMute.store(true);
        r.step(nullptr, ok.data());
        // 休憩中に機材を開き直す
        r.prepare(48000.0, 128, 200, 200);
        r.step(nullptr, ok.data());
        p.okeMute.store(false);
        p.onBreak.store(false);
        for (int b = 0; b < 5; ++b)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "休憩中に機材を開き直しても、戻したときに曲を止めない");

        // PC の音をミュートしたまま休憩に入って、休憩中に自動を入れた。戻したら流れる
        p.bgmAuto.store(false);
        p.bgmTransport.store(BgmPlayer::Stopped);
        p.okeMute.store(true);
        for (int b = 0; b < 3; ++b)
            r.step(nullptr, ok.data());
        p.onBreak.store(true);
        r.step(nullptr, ok.data());
        p.bgmAuto.store(true);
        r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "休憩中は流さない");
        p.onBreak.store(false);
        for (int b = 0; b < 3; ++b)
            r.step(nullptr, ok.data());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "休憩中に入れた自動は、戻したときに効く");
    }
}

// 0.31 の修正
// アプリ毎の選択（仕様書 2.55）
void testPcApps()
{
    std::puts("アプリ毎の選択");
    constexpr double rate = 48000.0;
    constexpr int packet = 480;
    constexpr double packetSeconds = packet / rate;
    // 実測と同じ形：10 ms ごとに、時刻がちょうど 10 ms 進むかたまり
    const auto constantPacket = [](float value) { return std::vector<float>(packet * 2, value); };
    const auto drain = [](PcAppBus& bus, double now, std::vector<float>& left, std::vector<float>& right) {
        std::vector<float> l(8192), r(8192);
        double stamp = 0.0;
        for (;;) {
            const int n = bus.take(l.data(), r.data(), 8192, now, stamp);
            if (n <= 0)
                break;
            left.insert(left.end(), l.begin(), l.begin() + n);
            right.insert(right.end(), r.begin(), r.begin() + n);
        }
    };

    // 2 本の流れは足し算になる。位相がずれていても隙間も重なりもない
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream a, b;
        const auto one = constantPacket(0.25f);
        std::vector<float> left, right;
        const double t0 = 1000.0;
        const double phaseB = 0.00137;   // 流れごとに違う
        for (int i = 0; i < 200; ++i) {
            const double stampA = t0 + i * packetSeconds;
            const double stampB = t0 + phaseB + i * packetSeconds;
            bus.add(a, one.data(), packet, stampA, stampA + 0.0101);
            bus.add(b, one.data(), packet, stampB, stampB + 0.0101);
            drain(bus, stampB + 0.0101, left, right);
        }
        bool flat = !left.empty();
        const size_t settle = static_cast<size_t>(rate * 0.04);
        for (size_t i = settle; i < left.size(); ++i)
            flat = flat && std::abs(left[i] - 0.5f) < 1e-6f && std::abs(right[i] - 0.5f) < 1e-6f;
        check(flat, "2 本の流れが足されて隙間がない", fmt("%.0f サンプル", static_cast<double>(left.size())));
        check(bus.lateCount() == 0, "ふつうの間隔では遅れて捨てない");
    }

    // 時刻の丸めの 1 サンプルでは隙間を作らない。44.1 kHz は 10 ms がちょうど 441 サンプル
    {
        PcAppBus bus;
        bus.prepare(44100.0);
        PcAppBus::Stream s;
        std::vector<float> data(441 * 2, 0.5f), left, right;
        const double t0 = 777.123456;
        for (int i = 0; i < 300; ++i) {
            const double jitter = (i % 3 == 0 ? 1.0 : -1.0) / 44100.0;   // 1 サンプル前後に揺らす
            bus.add(s, data.data(), 441, t0 + i * 0.01 + jitter, t0 + i * 0.01 + 0.0101);
            drain(bus, t0 + i * 0.01 + 0.0101, left, right);
        }
        bool flat = left.size() > 1000;
        for (size_t i = static_cast<size_t>(44100.0 * 0.04); i < left.size(); ++i)
            flat = flat && std::abs(left[i] - 0.5f) < 1e-6f;
        check(flat, "時刻の丸めで隙間ができない", fmt("%.0f サンプル", static_cast<double>(left.size())));
    }

    // 開いた直後と閉じるときは段差を出さない
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream s;
        const auto one = constantPacket(1.0f);
        std::vector<float> left, right;
        const double t0 = 2000.0;
        int i = 0;
        const auto run = [&](int count) {
            for (int k = 0; k < count; ++k, ++i) {
                const double stamp = t0 + i * packetSeconds;
                bus.add(s, one.data(), packet, stamp, stamp + 0.0101);
                drain(bus, stamp + 0.0101, left, right);
            }
        };
        run(10);
        check(!left.empty() && std::abs(left.back() - 1.0f) < 1e-6f, "立ち上げた後は 1 倍");
        bus.close(s);
        check(!bus.closed(s), "閉じ始めてすぐは閉じ終わらない");
        run(3);
        check(bus.closed(s), "30 ms で閉じ終わる");
        // 閉じ終わった後に残りを出し切る。先に捨てると途中の音量で切れて段差になった（0.31 の検査）
        drain(bus, t0 + i * packetSeconds + 0.1, left, right);
        float biggest = std::abs(left.empty() ? 1.0f : left[0]);
        float last = left.empty() ? 1.0f : left[0];
        for (const float v : left) {
            biggest = std::max(biggest, std::abs(v - last));
            last = v;
        }
        check(biggest < 0.001f, "開く・閉じるで段差が出ない", fmt("最大の段差 %.5f", biggest));
        check(!left.empty() && std::abs(left.back()) < 1e-6f, "閉じた後は無音");
    }

    // 張り替え。同じ音なら足し算はどの位置でもちょうど 1。届き方の差が 0・5・10 ms でも同じ（前は 1.33 倍になった）
    for (const double offsetMs : {0.0, 2.5, 5.0, 7.5, 10.0}) {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream oldStream, fresh;
        const auto one = constantPacket(0.5f);
        std::vector<float> left, right;
        const double t0 = 3000.0;
        const double offset = offsetMs / 1000.0;
        bool started = false;
        for (int i = 0; i < 40; ++i) {
            const double stampOld = t0 + i * packetSeconds;
            bus.add(oldStream, one.data(), packet, stampOld, stampOld + 0.0101);
            if (i >= 20) {
                const double stampNew = t0 + offset + i * packetSeconds;
                if (!started) {
                    fresh.waitForCrossfade = true;
                    bus.crossfade(fresh, oldStream, stampNew, stampNew + 0.0101, packet);
                    started = true;
                }
                bus.add(fresh, one.data(), packet, stampNew, stampNew + 0.0101);
            }
            drain(bus, stampOld + 0.0101 + offset, left, right);
        }
        float low = 1.0f, high = 0.0f;
        for (size_t i = static_cast<size_t>(rate * 0.04); i + 100 < left.size(); ++i) {
            low = std::min(low, left[i]);
            high = std::max(high, left[i]);
        }
        check(high < 0.5005f && low > 0.4995f, "張り替えの音量がちょうど 1 倍（届き方の差 " + fmt("%.1f ms）", offsetMs), fmt("最小 %.4f", low) + fmt(" 最大 %.4f", high));
        check(bus.closed(oldStream), "前の流れは閉じ終わる");
    }

    // 遅れたかたまりは間に合う分だけ足す。遠い先の時刻でも壊れない。読めない時刻は続きへ置く
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream a, b;
        const auto one = constantPacket(0.5f);
        std::vector<float> left, right;
        double t = 3000.0;
        bus.add(a, one.data(), packet, t, t + 0.0101);
        drain(bus, t + 0.05, left, right);
        const long long before = bus.lateCount();
        bus.add(b, one.data(), packet, t, t + 0.05);
        check(bus.lateCount() == before + 1, "遅れて捨てたかたまりを数える");
        const size_t size = left.size();
        bus.add(a, one.data(), packet, t + 3600.0, t + 0.055);    // 今の時刻から 0.5 秒より外れた時刻は読めないものとして続きへ置く
        drain(bus, t + 0.06, left, right);
        check(bus.jumpCount() == 0 && left.size() >= size, "外れた時刻は使わない");
        bus.add(a, one.data(), packet, 3700.0, 3700.0);           // 本当に時間が飛んだ
        drain(bus, 3700.1, left, right);
        check(bus.jumpCount() >= 1, "時間が飛んだらやり直す");
        bool finite = true;
        for (const float v : left)
            finite = finite && std::isfinite(v) && std::abs(v) <= 0.5001f;
        check(finite, "時間が飛んでも音が壊れない");
    }

    // 別の出力の受け口：ASIO のブロックが 60 ms より長くても「止まった」と間違えない（前は 4096 サンプルで 1 分に 133 ms 欠けて数えなかった）
    {
        constexpr int block = 4096;
        PcInput input;
        input.setIdleSeconds(std::max(0.060, block / rate * 2.5));
        input.setStartTargetMs(std::max(40.0, block / rate * 1000.0 + 25.0));
        input.prepare(rate, rate, 480);
        std::vector<float> in(block, 0.25f), l(480), r(480);
        double now = 100.0, nextPush = 100.0, nextPull = 100.0;
        long long missing = 0, total = 0;
        bool started = false;
        while (now < 160.0) {
            if (nextPush <= nextPull) {
                now = nextPush;
                input.push(in.data(), in.data(), block, now);
                nextPush += block / (rate * (1.0 + 33e-6));
            } else {
                now = nextPull;
                input.pull(l.data(), r.data(), 480, now);
                nextPull += 480.0 / rate;
                for (const float v : l) {
                    started = started || v > 0.2f;
                    if (started) {
                        ++total;
                        missing += std::abs(v) < 0.001f ? 1 : 0;
                    }
                }
            }
        }
        check(total > 2000000 && missing == 0, "長いブロックの別の出力で音が欠けない", fmt("欠け %.0f サンプル", static_cast<double>(missing)));
    }

    // 受け取るプロセスの決め方
    {
        const unsigned long session = 1;
        const auto proc = [&](unsigned long pid, unsigned long parent, const wchar_t* exe, unsigned long s = 1) {
            AppProcess p;
            p.pid = pid;
            p.parent = parent;
            p.session = s;
            p.exe = exe;
            return p;
        };
        const std::vector<AppProcess> all = {
            proc(10, 1, L"explorer.exe"),
            proc(20, 10, L"unleashing.exe"),
            proc(21, 20, L"unleashing.exe"),            // VST を調べる子
            proc(30, 10, L"chrome.exe"),
            proc(31, 30, L"chrome.exe"),                // 音を出す子
            proc(32, 30, L"chrome.exe"),
            proc(40, 10, L"discord.exe"),
            proc(41, 10, L"discord.exe"),               // 2 つ目の起動
            proc(50, 10, L"steam.exe"),
            proc(51, 50, L"game.exe"),                  // Steam から起動したゲーム
            proc(60, 5, L"taskhostw.exe"),
            proc(61, 5, L"shellexperiencehost.exe"),
            proc(62, 5, L"taskhostw.exe", 0),           // 別のセッション
            proc(70, 10, L"chrome.exe", 2),             // 別のユーザー
        };
        const auto pids = [&](const std::vector<std::wstring>& keys) {
            std::vector<unsigned long> out;
            for (const auto& t : chooseAppTargets(all, 20, session, keys, 32))
                out.push_back(t.pid);
            std::sort(out.begin(), out.end());
            return out;
        };
        using L = std::vector<unsigned long>;
        check(pids({L"chrome.exe"}) == L{30}, "Chrome は親だけを開く（子の音は親の流れに入る）");
        check(pids({L"discord.exe"}) == L{40, 41}, "2 つ起動していれば 2 本");
        check(pids({systemSoundKey()}) == L{60, 61}, "システム音は 2 つのプロセス。別のセッションは開かない");
        check(pids({L"game.exe"}) == L{51}, "ゲームだけを選べる");
        check(pids({L"steam.exe", L"game.exe"}) == L{50}, "親と子を両方選んでも 2 回足さない");
        check(pids({L"explorer.exe"}).empty(), "自分の親は選べない（ループする）");
        check(pids({L"unleashing.exe"}).empty(), "自分は選べない");
        check(pids({L"notrunning.exe"}).empty(), "起動していないアプリは開かない");
        check(chooseAppTargets(all, 20, session, {L"discord.exe"}, 1).size() == 1, "本数の上限を守る");
        check(isHiddenAppProcess(L"explorer.exe") && isHiddenAppProcess(L"svchost.exe") && !isHiddenAppProcess(L"chrome.exe"), "Windows の部品は一覧に出さない");
        // 親が循環していても止まる（プロセスの番号は使い回される）
        std::vector<AppProcess> looped = {proc(100, 101, L"a.exe"), proc(101, 100, L"b.exe")};
        check(chooseAppTargets(looped, 20, session, {L"a.exe"}, 8).size() == 1, "親が循環していても止まる");
        // 親の番号が使い回されて、選んだ別のアプリの番号になった
        std::vector<AppProcess> reused = {proc(200, 1, L"new.exe"), proc(201, 200, L"old.exe")};
        reused[0].created = 900;
        reused[1].created = 100;   // 「親」より先に作られた
        check(chooseAppTargets(reused, 20, session, {L"new.exe", L"old.exe"}, 8).size() == 2, "親の番号が使い回されても別のアプリとして開く");
    }

    // 混ぜた音を PcInput へ入れる形。PC の時計の流れを機材の時計で読んでも音切れしない
    {
        PcInput input;
        input.setStartTargetMs(25.0);
        input.prepare(rate, rate, 128);
        input.setHoldTarget(true);
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream s;
        std::vector<float> packetData(packet * 2);
        std::vector<float> l(8192), r(8192), outL(128), outR(128);
        const double deviceRate = rate * (1.0 + 32e-6);   // 機材は PC より 32 ppm 速い（Babyface Pro の実測）
        double phase = 0.0;
        const double t0 = 5000.0;
        double nextPacket = t0;
        long long base = -1;
        const double seconds = 120.0;
        double time = t0;
        for (long long block = 0; time < t0 + seconds; ++block) {
            time = t0 + block * 128.0 / deviceRate;
            while (nextPacket + 0.0101 <= time) {
                for (int i = 0; i < packet; ++i) {
                    const auto v = static_cast<float>(0.25 * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / rate;
                    packetData[static_cast<size_t>(i) * 2] = v;
                    packetData[static_cast<size_t>(i) * 2 + 1] = v;
                }
                bus.add(s, packetData.data(), packet, nextPacket, nextPacket + 0.0101);
                const long long at = bus.outPosition();
                double stamp = 0.0;
                const int n = bus.take(l.data(), r.data(), 8192, nextPacket + 0.0101, stamp);
                if (n > 0) {
                    if (base < 0)
                        base = at;
                    input.push(l.data(), r.data(), n, nextPacket + 0.0101, stamp, at - base);
                }
                nextPacket += packetSeconds;
            }
            input.pull(outL.data(), outR.data(), 128, time);
        }
        const auto stats = input.stats();
        check(stats.stamped && stats.holdSet, "時刻で揃えている");
        check(stats.underruns == 0 && stats.overflows == 0, "2 分で音切れもあふれもない", fmt("音切れ %.0f", static_cast<double>(stats.underruns)));
        check(std::abs(stats.correctionPpm + 32.0) < 10.0, "速さの直しが機材の時計の差に合う", fmt("%.1f ppm", stats.correctionPpm));
        check(stats.holdMs > 0.0 && stats.holdMs < 80.0, "読むまでの時間が大きくなりすぎない", fmt("%.1f ms", stats.holdMs));
    }
}

// 0.31 の再検査で直したもの
class EmptyChain final : public AudioChain {
public:
    void process(float* const*, int) override {}
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return false; }
    bool isEmpty() const override { return true; }
};

// 0.31 の検査の 4 回目
void testAudit031Round4()
{
    std::puts("0.31 の再検査（4 回目）");
    constexpr double rate = 48000.0;
    constexpr double pi = 3.14159265358979;

    // 時刻で読む受け口の試験の土台。10 ms ごとに届いて、ブロックごとに読む
    struct Feed {
        PcInput input;
        double inputRate, outputRate;
        int block, packet;
        double t = 100.0, nextPacket = 100.0, stampShift = 0.0;
        long long position = 0;
        long long loud = 0, quiet = 0;
        std::vector<float> a, l, r;
        Feed(double inRate, double outRate, int b, double startMs, bool hold = true, double extra = 0.010, bool stamps = true)
            : inputRate(inRate), outputRate(outRate), block(b), packet(static_cast<int>(inRate * 0.01)), useStamps(stamps)
        {
            a.assign(static_cast<size_t>(packet), 0.2f);
            l.assign(static_cast<size_t>(block), 0.0f);
            r.assign(static_cast<size_t>(block), 0.0f);
            const double blockSeconds = block / outRate;
            input.setIdleSeconds(std::max(0.060, blockSeconds * 2.5));
            input.setStartTargetMs(std::max(startMs, blockSeconds * 1000.0 + 25.0));
            input.setStampExtraSeconds(extra);
            input.prepare(inRate, outRate, block);
            input.setHoldTarget(hold);
        }
        bool useStamps;
        void pushDue()
        {
            while (nextPacket <= t) {
                input.push(a.data(), a.data(), packet, nextPacket, useStamps ? nextPacket - 0.010 + stampShift : -1.0, useStamps ? position : -1);
                position += packet;
                nextPacket += 0.010;
            }
        }
        void run(double seconds, bool count = false)
        {
            const double end = t + seconds;
            while (t < end) {
                pushDue();
                input.pull(l.data(), r.data(), block, t);
                if (count) {
                    if (std::abs(l[static_cast<size_t>(block / 2)]) > 0.05f)
                        ++loud;
                    else
                        ++quiet;
                }
                t += block / outputRate;
            }
        }
    };

    // WASAPI の開き直しで受け取りは止まらない。閉じていた時間が Bp に入らない（前は 1 秒で Bp 1074 ms）
    for (const double closedMs : {100.0, 300.0, 1000.0, 2000.0}) {
        Feed f(rate, rate, 480, 40.0);
        f.run(6.0);
        const double before = f.input.stats().holdMs;
        const double resume = f.t + closedMs * 0.001;
        while (f.t < resume) {
            f.pushDue();
            f.t += 0.005;
        }
        f.input.markStreamStart(true);
        f.run(5.0);
        const auto s = f.input.stats();
        check(s.holdSet && std::abs(s.holdMs - before) < 15.0, "開き直しで閉じていた時間が Bp に入らない（" + fmt("%.0f ms）", closedMs), fmt("%.1f", before) + " → " + fmt("%.1f ms", s.holdMs));
    }

    // 読み始めて 3 秒の決め直しが止まりの値を拾わない（前は 1 秒の止まりで Bp 990 ms）
    {
        Feed f(rate, rate, 256, 40.0);
        f.run(2.5);
        const double before = f.input.stats().holdMs;
        const double stalledTo = f.t + 1.0;
        f.t = stalledTo;
        // PC 全体が止まった。戻ったときは受け取りより先に読む
        f.input.pull(f.l.data(), f.r.data(), f.block, f.t);
        f.t += f.block / rate;
        f.run(6.0);
        const auto s = f.input.stats();
        check(s.holdSet && std::abs(s.holdMs - before) < 15.0, "止まりが 3 秒目をまたいでも Bp に入らない", fmt("%.1f", before) + " → " + fmt("%.1f ms", s.holdMs));
    }

    // 最初の音の直後に止まって一度に届いても Bp に入らない
    {
        Feed f(rate, rate, 256, 40.0);
        f.input.pull(f.l.data(), f.r.data(), f.block, f.t);
        const double arrive = f.t + 0.4;
        while (f.nextPacket < arrive) {
            f.input.push(f.a.data(), f.a.data(), f.packet, arrive, f.nextPacket - 0.010, f.position);
            f.position += f.packet;
            f.nextPacket += 0.010;
        }
        f.t = arrive;
        f.run(1.0);
        const auto s = f.input.stats();
        check(s.holdSet && s.holdMs < 90.0, "一度に届いても基準に入らない", fmt("%.1f ms", s.holdMs));
    }

    // 時刻と位置の関係が大きく動いて戻らない。届かない位置を追って音切れを続けない
    for (const double shift : {-0.3, 0.3}) {
        Feed f(rate, rate, 256, 40.0);
        f.run(5.0);
        f.stampShift = shift;
        f.run(5.0);
        const auto before = f.input.stats();
        f.loud = f.quiet = 0;
        f.run(10.0, true);
        const auto after = f.input.stats();
        check(after.underruns == before.underruns && f.quiet == 0, "時刻が " + fmt("%+.0f ms 動いても音切れが続かない", shift * 1000.0), std::to_string(after.underruns - before.underruns) + " 回・無音 " + std::to_string(f.quiet) + " ブロック");
    }

    // 192 kHz の再生先と 16384 サンプル。止まった後に戻る。前は機材を開き直すまで無音のままだった
    for (const double stoppedSeconds : {0.5, 3.5}) {
        Feed f(192000.0, 48000.0, 16384, 40.0);
        f.run(8.0);
        const double resume = f.t + stoppedSeconds;
        while (f.t < resume) {
            f.pushDue();
            f.t += 0.005;
        }
        f.run(3.0);
        f.loud = f.quiet = 0;
        f.run(5.0, true);
        check(f.quiet == 0 && f.loud > 5, "192 kHz と 16384 サンプルで " + fmt("%.1f 秒止まっても戻る", stoppedSeconds), std::to_string(f.quiet) + " ブロックが無音");
    }
    {
        // ふだんの大きさでは輪も捨てる線も変わらない
        Feed f(rate, rate, 256, 40.0);
        f.run(4.0);
        const auto before = f.input.stats();
        const double resume = f.t + 2.0;
        while (f.t < resume) {
            f.pushDue();
            f.t += 0.005;
        }
        f.run(3.0);
        const auto after = f.input.stats();
        check(after.holdSet && std::abs(after.holdMs - before.holdMs) < 3.0, "ふだんのブロックは止まった後も同じ位置へ戻る", fmt("%.1f ms", after.holdMs - before.holdMs));
    }

    // 時刻を読めないマイク。読み始めは 1 ブロック多く溜めて、短い止まりの溜まりは早めに捨てる
    {
        Feed f(rate, rate, 256, 40.0, true, 0.0, false);
        f.input.setKeepTarget(true);
        const auto meanFill = [&] {
            double sum = 0.0;
            for (int i = 0; i < 200; ++i) {
                f.run(0.005);
                sum += f.input.stats().fillMs;
            }
            return sum / 200.0;
        };
        f.run(8.0);
        const double settled = meanFill();
        f.t += 0.020;
        f.run(5.0);
        const double after = meanFill();
        check(std::abs(after - settled) < 3.0, "時刻を読めないマイクの 20 ms の止まりは 5 秒で戻る", fmt("%+.1f ms", after - settled));
    }

    const auto setUp = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.startupFade.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx) {
            fx.reverbOn.store(false);
            fx.limiterOn.store(false);
        }
    };

    // 右の列が立ち上げの途中で左右別になっても右の声が消えない（セーブデータの切り替え）
    for (const int block : {256, 1024})
        for (const int latency : {960, 1440, 2304, 3360}) {
            Rig r;
            setUp(r);
            auto& p = r.engine->params;
            r.prepare(rate, block, 300, 300);
            std::vector<float> left(static_cast<size_t>(block)), right(static_cast<size_t>(block));
            double phase = 0.0;
            const auto run = [&](double seconds, double* energy) {
                long long count = 0;
                double sum = 0.0;
                for (int b = 0; b < static_cast<int>(seconds * rate / block); ++b) {
                    for (int i = 0; i < block; ++i) {
                        left[static_cast<size_t>(i)] = 0.0f;
                        right[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(phase));
                        phase += 2.0 * pi * 330.0 / rate;
                    }
                    r.engine->setSplitRightInput(right.data());
                    float* const* o = r.engine->okeInputBuffer();
                    std::fill_n(o[0], block, 0.0f);
                    std::fill_n(o[1], block, 0.0f);
                    r.engine->processWithOke(left.data(), left.data(), r.outL.data(), r.outR.data(), block, r.now);
                    r.now += block / rate;
                    const float* t = r.engine->tap(MasterOut)[1];
                    for (int i = 0; i < block; ++i, ++count)
                        sum += t[i] * t[i];
                }
                if (energy != nullptr)
                    *energy = std::sqrt(sum / std::max<long long>(count, 1));
            };
            run(0.5, nullptr);
            p.voiceFaders[1].store(1.0f);
            p.pan[0].store(-1.0f);
            p.pan[1].store(1.0f);
            EmptyChain leftChain;
            DelayChain rightChain(latency);
            p.voiceSplit.store(true);
            r.engine->requestChainSwap(Column::Voice, &leftChain);
            r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
            run(1.5, nullptr);
            double level = 0.0;
            run(1.0, &level);
            check(level > 0.13, "右の VST が " + std::to_string(latency) + " でも右の声が配信に出る（" + std::to_string(block) + "）", fmt("%.3f", level));
        }

    // 入力の列の受け取り先を別の ASIO の入力へ替える。列の VST の中の前の音が戻らない
    for (const bool limiter : {false, true})
        for (const int columnLatency : {240, 960, 4800}) {
            constexpr int block = 256;
            Rig r;
            setUp(r);
            auto& p = r.engine->params;
            p.okeDirect.store(true);
            p.directLatency.store(480);
            p.slotKind[0].store(SlotInput);
            p.sendReturn[0].store(1.0f);
            p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(limiter);
            r.prepare(rate, block, 300, 300);
            DelayChain chain(columnLatency);
            r.engine->requestChainSwap(sendColumn(0), &chain);
            std::vector<float> silence(block, 0.0f);
            double phase = 0.0;
            bool newSource = false;
            std::vector<float> stream;
            const auto run = [&](double seconds, bool keep) {
                for (int q = 0; q < static_cast<int>(seconds * rate / block); ++q) {
                    float* const* in = r.engine->slotInputBuffer(0);
                    if (r.engine->slotSourceNow(0) != 0)
                        newSource = true;
                    for (int i = 0; i < block; ++i) {
                        const float v = newSource ? 0.0f : static_cast<float>(0.25 * std::sin(phase));
                        phase += 2.0 * pi * 200.0 / rate;
                        in[0][i] = in[1][i] = v;
                    }
                    float* const* o = r.engine->okeInputBuffer();
                    std::fill_n(o[0], block, 0.0f);
                    std::fill_n(o[1], block, 0.0f);
                    r.engine->processWithOke(silence.data(), silence.data(), r.outL.data(), r.outR.data(), block, r.now);
                    r.now += block / rate;
                    if (keep) {
                        const float* t = r.engine->tap(MasterOut)[0];
                        stream.insert(stream.end(), t, t + block);
                    }
                }
            };
            run(1.0, false);
            p.slotSourceSerial[0].fetch_add(1);
            run(0.3, true);
            size_t quietAt = stream.size();
            for (size_t i = 0; i + 96 < stream.size(); ++i) {
                bool all = true;
                for (size_t k = i; k < i + 96 && all; ++k)
                    all = std::abs(stream[k]) < 0.0025f;
                if (all) {
                    quietAt = i;
                    break;
                }
            }
            float after = 0.0f;
            for (size_t i = quietAt; i < stream.size(); ++i)
                after = std::max(after, std::abs(stream[i]));
            check(quietAt < stream.size() && after < 0.0025f, "受け取り先を替えても前の音が戻らない（トラックの VST " + std::to_string(columnLatency) + "・リミッター " + std::to_string(static_cast<int>(limiter)) + "）", fmt("%.4f", after));
        }

    // 別の出力を声だけで入れる。空の履歴の分で段差を作らない
    for (const double testRate : {48000.0, 96000.0, 192000.0}) {
        constexpr int block = 256;
        Rig r;
        setUp(r);
        auto& p = r.engine->params;
        p.extraVoiceOnly.store(true);
        r.prepare(testRate, block, 300, 300);
        std::vector<float> m(block);
        double phase = 0.0;
        float last = 0.0f, biggest = 0.0f;
        bool seen = false;
        for (int q = 0; q < static_cast<int>(0.8 * testRate / block); ++q) {
            if (q == static_cast<int>(0.5 * testRate / block)) {
                p.extraActive.store(true);
                phase = pi * 0.5;   // 声の頂点で入れる
            }
            for (int i = 0; i < block; ++i) {
                m[static_cast<size_t>(i)] = static_cast<float>(0.25 * std::sin(phase));
                phase += 2.0 * pi * 100.0 / testRate;
            }
            r.step(m.data(), nullptr);
            if (r.engine->extraThisBlock()) {
                const float* x = r.engine->extraOutput()[0];
                for (int i = 0; i < block; ++i) {
                    if (seen)
                        biggest = std::max(biggest, std::abs(x[i] - last));
                    last = x[i];
                    seen = true;
                }
            }
        }
        check(biggest < 0.004f, "別の出力を声だけで入れても段差が出ない（" + fmt("%.0f Hz）", testRate), fmt("%.4f", biggest));
    }

    // 1 つから左右別へ。右の耳で左右の足し算が 1 を超えない
    for (const int block : {64, 256, 1024, 2048}) {
        Rig r;
        setUp(r);
        auto& p = r.engine->params;
        p.monitorOn[VoicePre].store(true);
        p.headphones.store(1.0f);
        r.prepare(rate, block, 300, 300);
        std::vector<float> m(static_cast<size_t>(block));
        double phase = 0.0;
        float top = 0.0f;
        const auto run = [&](double seconds, bool keep) {
            for (int q = 0; q < static_cast<int>(seconds * rate / block); ++q) {
                for (int i = 0; i < block; ++i) {
                    m[static_cast<size_t>(i)] = static_cast<float>(0.25 * std::sin(phase));
                    phase += 2.0 * pi * 200.0 / rate;
                }
                r.engine->setSplitRightInput(m.data());
                float* const* o = r.engine->okeInputBuffer();
                std::fill_n(o[0], block, 0.0f);
                std::fill_n(o[1], block, 0.0f);
                r.engine->processWithOke(m.data(), m.data(), r.outL.data(), r.outR.data(), block, r.now);
                r.now += block / rate;
                if (keep)
                    for (int i = 0; i < block; ++i)
                        top = std::max(top, std::abs(r.outR[static_cast<size_t>(i)]));
            }
        };
        run(0.5, false);
        p.voiceFaders[1].store(1.0f);
        p.pan[0].store(-1.0f);
        p.pan[1].store(1.0f);
        p.voiceSplit.store(true);
        EmptyChain rightChain;
        r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
        run(0.5, true);
        check(top < 0.252f, "左右別にするときに右の耳が大きくならない（" + std::to_string(block) + "）", fmt("%.2f dB", 20.0 * std::log10(top / 0.25)));
    }

    // 声が大きく遅れているときに入力の列を足す。W より前に音が出ない
    for (const int block : {128, 256, 480}) {
        constexpr double wMs = 50.0;
        Rig r;
        setUp(r);
        auto& p = r.engine->params;
        p.pcTrim.store(-static_cast<int>(wMs * 48.0));
        r.prepare(rate, block, 0, 0);
        constexpr int slot = 2;
        std::vector<float> silence(static_cast<size_t>(block), 0.0f);
        long long sample = 0, addedAt = -1;
        double peakBeforeW = 0.0;
        const auto step = [&](bool feed) {
            float* const* o = r.engine->okeInputBuffer();
            std::fill_n(o[0], block, 0.0f);
            std::fill_n(o[1], block, 0.0f);
            float* const* in = r.engine->slotInputBuffer(slot);
            std::fill_n(in[0], block, feed ? 0.5f : 0.0f);
            std::fill_n(in[1], block, feed ? 0.5f : 0.0f);
            r.engine->processWithOke(silence.data(), silence.data(), r.outL.data(), r.outR.data(), block, r.now);
            r.now += block / rate;
            const float* t = r.engine->tap(MasterOut)[0];
            for (int i = 0; i < block; ++i, ++sample)
                if (addedAt >= 0 && static_cast<double>(sample - addedAt) / 48.0 < wMs)
                    peakBeforeW = std::max(peakBeforeW, static_cast<double>(std::abs(t[i])) / 0.5);
        };
        for (int i = 0; i < static_cast<int>(0.5 * rate / block); ++i)
            step(false);
        p.slotKind[slot].store(SlotInput);
        p.sendReturn[slot].store(1.0f);
        addedAt = sample;
        for (int i = 0; i < static_cast<int>(0.3 * rate / block); ++i)
            step(true);
        check(peakBeforeW < 0.002, "入力のトラックを足しても声より早く音が出ない（" + std::to_string(block) + "）", fmt("%.4f", peakBeforeW));
    }
}

// 別の出力の送る音（仕様書 8.4・2.71）。受け取った人の報告：「声だけ」に入力の列の音が乗る
void testExtraSend()
{
    std::puts("別の出力の送る音（配信に流す音・声だけ）");
    constexpr double rate = 48000.0;
    constexpr int block = 256;
    struct Bed {
        Rig r;
        std::vector<float> mic = std::vector<float>(block, 0.0f);
        explicit Bed(bool withSend)
        {
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.startupFade.store(false);
            p.sendAmount[0][0].store(0.0f);
            for (auto& fx : p.stripFx) {
                fx.reverbOn.store(false);
                fx.limiterOn.store(false);
            }
            p.extraActive.store(true);
            p.extraVoiceOnly.store(true);
            r.prepare(rate, block, 300, 300);
            // 0 番：ASIO の入力の列。1 番：音を入れない ASIO の入力の列（前は Windows の再生先の列・2.80 でやめた）。2 番：もう 1 本の ASIO の列（ミュート）
            p.slotKind[0].store(SlotInput);
            p.slotKind[1].store(SlotInput);
            p.slotKind[2].store(SlotInput);
            p.sendMutes[2].store(true);
            for (int i = 0; i < 3; ++i)
                p.sendReturn[static_cast<size_t>(i)].store(1.0f);
            if (withSend) {
                p.slotKind[3].store(SlotSend);
                p.sendReturn[3].store(1.0f);
                p.inputSendAmount[0][3].store(0.5f);
            }
        }
        // 1 ブロック進めて、別の出力の最後のサンプルを返す
        float step(float voice, float asio, float windows, float mutedAsio)
        {
            std::fill(mic.begin(), mic.end(), voice);
            const float values[3] = {asio, windows, mutedAsio};
            for (int s = 0; s < kMaxSends; ++s) {
                float* const* in = r.engine->slotInputBuffer(s);
                const float v = s < 3 ? values[s] : 0.0f;
                std::fill_n(in[0], block, v);
                std::fill_n(in[1], block, v);
            }
            r.step(mic.data(), nullptr);
            return r.engine->extraThisBlock() ? r.engine->extraOutput()[0][block - 1] : 0.0f;
        }
        float settle(float voice, float asio, float windows, float mutedAsio)
        {
            float last = 0.0f;
            for (int b = 0; b < static_cast<int>(0.5 * rate / block); ++b)
                last = step(voice, asio, windows, mutedAsio);
            return last;
        }
    };

    // 報告と同じ形：「声だけ」を選んで、ミュートを外した ASIO の入力の列を鳴らす
    {
        Bed b(false);
        b.settle(0.0f, 0.0f, 0.0f, 0.0f);
        check(std::abs(b.settle(0.0f, 0.25f, 0.0f, 0.0f)) < 1e-6f, "「声だけ」に ASIO の入力のトラックが入らない（報告の形）", fmt("%.4f", b.settle(0.0f, 0.25f, 0.0f, 0.0f)));
        check(std::abs(b.settle(0.25f, 0.0f, 0.0f, 0.0f) - 0.25f) < 1e-5f, "「声だけ」に声は入る");
        b.settle(0.0f, 0.25f, 0.0f, 0.0f);
        check(std::abs(b.r.engine->tap(MasterOut)[0][block - 1] - 0.25f) < 1e-5f, "配信には入力のトラックが今までどおり入る");
    }
    // 「声と入力の列」はやめた（仕様書 2.86）。「声だけ」は声と入力の列が一緒に鳴っても声だけ
    {
        Bed b(false);
        b.settle(0.0f, 0.0f, 0.0f, 0.0f);
        check(std::abs(b.settle(0.1f, 0.25f, 0.0f, 0.25f) - 0.1f) < 1e-5f, "「声だけ」は声と入力のトラックが一緒でも声だけ（2.86）", fmt("%.4f", b.settle(0.1f, 0.25f, 0.0f, 0.25f)));
    }
    // センドの戻りは今までどおりどちらにも入る（仕様書 2.71。センドの中では声と分けられない）
    {
        Bed b(true);
        DelayChain chain(0);
        b.r.engine->requestChainSwap(sendColumn(3), &chain);
        b.settle(0.0f, 0.0f, 0.0f, 0.0f);
        check(std::abs(b.settle(0.0f, 0.25f, 0.0f, 0.0f) - 0.125f) < 1e-4f, "「声だけ」にも入力のトラックから送ったセンドの戻りは入る", fmt("%.4f", b.settle(0.0f, 0.25f, 0.0f, 0.0f)));
    }
    // 選び替えは段差を出さない
    {
        Bed b(false);
        b.settle(0.25f, 0.25f, 0.0f, 0.0f);
        float last = b.step(0.25f, 0.25f, 0.0f, 0.0f);
        float biggest = 0.0f;
        const auto watch = [&](int blocks) {
            for (int q = 0; q < blocks; ++q) {
                b.step(0.25f, 0.25f, 0.0f, 0.0f);
                const float* x = b.r.engine->extraOutput()[0];
                for (int i = 0; i < block; ++i) {
                    biggest = std::max(biggest, std::abs(x[i] - last));
                    last = x[i];
                }
            }
        };
        b.r.engine->params.extraVoiceOnly.store(false);
        watch(20);
        const float both = last;
        b.r.engine->params.extraVoiceOnly.store(true);
        watch(20);
        check(std::abs(both - 0.5f) < 1e-5f && std::abs(last - 0.25f) < 1e-5f, "「配信に流す音」と「声だけ」の選び替えで入力のトラックの分だけ変わる", fmt("%.4f", both) + " → " + fmt("%.4f", last));
        check(biggest < 0.002f, "選び替えに段差がない", fmt("%.4f", biggest));
    }
}

// 0.31 の検査の 5 回目
void testAudit031Round5()
{
    std::puts("0.31 の再検査（5 回目）");
    constexpr double rate = 48000.0;
    constexpr double pi = 3.14159265358979;
    const auto biggestStep = [](const std::vector<float>& s) {
        float m = 0.0f;
        for (size_t i = 1; i < s.size(); ++i)
            m = std::max(m, std::abs(s[i] - s[i - 1]));
        return m;
    };
    const auto setUp = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.startupFade.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx) {
            fx.reverbOn.store(false);
            fx.limiterOn.store(false);
        }
    };

    // 1 つ→左右別。右の VST の最初の音が開いた後に段差で出ない（前は VST 30 ms で波の高さのまま）
    for (const bool bySave : {true, false})
        for (const int block : {128, 256, 1024})
            for (const int latency : {240, 960, 1440, 2400}) {
                Rig r;
                setUp(r);
                auto& p = r.engine->params;
                r.prepare(rate, block, 300, 300);
                std::vector<float> left(static_cast<size_t>(block), 0.0f), right(static_cast<size_t>(block));
                std::vector<float> stream;
                double phase = 0.0;
                const auto run = [&](double seconds, bool keep) {
                    for (int b = 0; b < static_cast<int>(seconds * rate / block); ++b) {
                        for (int i = 0; i < block; ++i) {
                            right[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(phase));
                            phase += 2.0 * pi * 500.0 / rate;
                        }
                        r.engine->setSplitRightInput(right.data());
                        float* const* o = r.engine->okeInputBuffer();
                        std::fill_n(o[0], block, 0.0f);
                        std::fill_n(o[1], block, 0.0f);
                        r.engine->processWithOke(left.data(), left.data(), r.outL.data(), r.outR.data(), block, r.now);
                        r.now += block / rate;
                        if (keep) {
                            const float* t = r.engine->tap(MasterOut)[1];
                            stream.insert(stream.end(), t, t + block);
                        }
                    }
                };
                EmptyChain leftChain;
                DelayChain rightChain(latency);
                if (!bySave)
                    r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
                run(0.5, false);
                p.voiceFaders[1].store(1.0f);
                p.pan[0].store(-1.0f);
                p.pan[1].store(1.0f);
                p.voiceSplit.store(true);
                if (bySave) {
                    r.engine->requestChainSwap(Column::Voice, &leftChain);
                    r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
                }
                run(1.5, true);
                const float step = biggestStep(stream);
                double energy = 0.0;
                const size_t tail = static_cast<size_t>(rate / 5.0);
                for (size_t i = stream.size() - tail; i < stream.size(); ++i)
                    energy += stream[i] * stream[i];
                const double level = std::sqrt(energy / static_cast<double>(tail));
                const std::string name = std::string(bySave ? "セーブデータ" : "ボタン") + "・VST " + std::to_string(latency) + "・" + std::to_string(block);
                check(step < 0.016f, "左右別にするとき右の声が段差で始まらない（" + name + "）", fmt("%.4f", step));
                check(std::abs(level - 0.1414) < 0.002, "左右別にした後の右の声の音量（" + name + "）", fmt("%.4f", level));
            }

    // 入力の列の受け取り先を別の ASIO の入力へ替える。入口で絞ってから替えるのでセンドへの送りが段差で切れない
    for (const int block : {64, 256})
        for (const int voiceLatency : {480, 2400}) {
            Rig r;
            setUp(r);
            auto& p = r.engine->params;
            r.prepare(rate, block, 300, 300);
            p.slotKind[0].store(SlotInput);
            p.slotKind[1].store(SlotSend);
            p.inputSendAmount[0][1].store(0.25118864f);
            p.sendReturn[0].store(1.0f);
            p.sendReturn[1].store(1.0f);
            p.monitorOn[sendReturnPoint(1)].store(true);
            std::vector<float> silence(static_cast<size_t>(block), 0.0f);
            const auto runBlock = [&] {
                float* const* in = r.engine->slotInputBuffer(0);
                std::fill_n(in[0], block, 0.1f);
                std::fill_n(in[1], block, 0.1f);
                float* const* o = r.engine->okeInputBuffer();
                std::fill_n(o[0], block, 0.0f);
                std::fill_n(o[1], block, 0.0f);
                r.engine->processWithOke(silence.data(), silence.data(), r.outL.data(), r.outR.data(), block, r.now);
                r.now += block / rate;
            };
            for (int i = 0; i < 30; ++i)
                runBlock();
            DelayChain voiceChain(voiceLatency), sendChain(0);
            r.engine->requestChainSwap(Column::Voice, &voiceChain);
            r.engine->requestChainSwap(sendColumn(1), &sendChain);
            for (int q = 0; q < static_cast<int>(rate / block); ++q)
                runBlock();
            float last = r.engine->tap(sendReturnPoint(1))[0][block - 1];
            float biggest = 0.0f;
            p.slotSourceSerial[0].fetch_add(1);
            for (int q = 0; q < static_cast<int>(0.2 * rate / block); ++q) {
                runBlock();
                const float* t = r.engine->tap(sendReturnPoint(1))[0];
                for (int i = 0; i < block; ++i) {
                    biggest = std::max(biggest, std::abs(t[i] - last));
                    last = t[i];
                }
            }
            check(biggest < 0.001f, "受け取り先を替えてもセンドへの送りが段差で切れない（声の VST " + std::to_string(voiceLatency) + "・" + std::to_string(block) + "）", fmt("%.5f", biggest));
        }

    // 声だけの別の出力を入れるときに PC の音が漏れない
    for (const bool chosenWhileOff : {true, false}) {
        constexpr int block = 256;
        Rig r;
        setUp(r);
        auto& p = r.engine->params;
        r.prepare(rate, block, 300, 300);
        std::vector<float> silence(block, 0.0f), oke(block, 0.5f);
        const auto run = [&](double seconds) {
            for (int q = 0; q < static_cast<int>(seconds * rate / block); ++q)
                r.step(silence.data(), oke.data());
        };
        p.extraActive.store(true);
        run(0.5);
        p.extraActive.store(false);
        run(0.1);
        if (chosenWhileOff)
            p.extraVoiceOnly.store(true);
        run(0.1);
        p.extraVoiceOnly.store(true);
        p.extraActive.store(true);
        float peak = 0.0f;
        for (int q = 0; q < static_cast<int>(0.1 * rate / block); ++q) {
            r.step(silence.data(), oke.data());
            if (r.engine->extraThisBlock())
                for (int i = 0; i < block; ++i)
                    peak = std::max(peak, std::abs(r.engine->extraOutput()[0][i]));
        }
        check(peak < 0.0005f, std::string("声だけの別の出力に PC の音が漏れない（") + (chosenWhileOff ? "切れている間に選ぶ" : "入れるときに選ぶ") + "）", fmt("%.4f", peak));
    }

    // 時刻を読めないマイク。遅れたパケットのたびに捨てて声が早いままにならない（前は 20 秒に 1 回で平均 15 ms 早かった）
    for (const int block : {256, 480}) {
        PcInput in;
        in.setIdleSeconds(0.060);
        in.setStartTargetMs(std::max(40.0, block / 48.0 + 25.0));
        in.setStampExtraSeconds(0.0);
        in.setKeepTarget(true);
        in.prepare(rate, rate, block);
        in.setHoldTarget(true);
        std::vector<float> a(480, 0.2f), l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
        double t = 100.0, next = 100.0, pending = 0.0;
        long long count = 0;
        const auto step = [&] {
            t += block / rate;
            while (next + pending <= t) {
                in.push(a.data(), a.data(), 480, t, -1.0, -1);
                next += 0.01;
                pending = ++count % 2000 == 0 ? 0.015 : 0.0;
            }
            in.pull(l.data(), r.data(), block, t);
        };
        const auto meanFill = [&] {
            double sum = 0.0;
            int n = 0;
            const double end = t + 1.0;
            while (t < end) {
                step();
                sum += in.stats().fillMs;
                ++n;
            }
            return sum / n;
        };
        while (t < 130.0)
            step();
        const double settled = meanFill();
        const auto before = in.stats();
        while (t < 300.0)
            step();
        const double after = meanFill();
        const auto later = in.stats();
        check(later.overflows == before.overflows, "時刻を読めないマイクは遅れたパケットで音を捨て続けない（" + std::to_string(block) + "）", std::to_string(later.overflows - before.overflows) + " 回");
        check(std::abs(after - settled) < 3.0, "時刻を読めないマイクの残量が動かない（" + std::to_string(block) + "）", fmt("%+.1f ms", after - settled));
    }

    // 短い音の後に無音が続いて、次の音の先頭に途切れの印が付く。古い時刻で基準を決めない（前は無音の長さが Bp に入った）
    for (const double silence : {0.2, 1.0, 4.0}) {
        constexpr int block = 256;
        PcInput in;
        in.setIdleSeconds(0.060);
        in.setStartTargetMs(40.0);
        in.setStampExtraSeconds(0.010);
        in.prepare(rate, rate, block);
        in.setHoldTarget(true);
        std::vector<float> a(480, 0.5f), l(block), r(block);
        double t = 100.0, next = 100.0;
        long long pos = 0;
        int sent = 0, flagged = 0;
        bool second = false;
        const double end = t + silence + 8.0;
        while (t < end) {
            t += block / rate;
            for (;;) {
                if (!second && sent >= 3) {
                    second = true;
                    next += silence;
                    flagged = 1;
                }
                if (next > t)
                    break;
                const double stamp = flagged > 0 ? -1.0 : next + 0.025;
                flagged = std::max(0, flagged - 1);
                in.push(a.data(), a.data(), 480, next, stamp, pos);
                pos += 480;
                next += 0.01;
                ++sent;
            }
            in.pull(l.data(), r.data(), block, t);
        }
        const auto s = in.stats();
        check(s.holdSet && s.holdMs < 60.0 && std::abs(l[0]) > 0.1f, "古い時刻で基準を決めない（無音 " + fmt("%.1f 秒）", silence), fmt("%.1f ms", s.holdMs));
    }

    // 読み始めて 3 秒以内に PC 全体が止まる。ならした値に残った止まりを基準にしない
    {
        int bad = 0, total = 0;
        double worst = 0.0;
        for (const int block : {128, 256, 480})
            for (const double keep : {0.022, 0.050, 0.100})
                for (const double wait : {1.0, 2.0, 2.5, 2.8})
                    for (const double stall : {0.2, 0.5, 1.0, 2.0, 3.7})
                        for (const double lag : {0.0, 0.003, 0.010}) {
                            PcInput in;
                            in.setIdleSeconds(0.060);
                            in.setStartTargetMs(std::max(40.0, block / 48.0 + 25.0));
                            in.setStampExtraSeconds(0.010);
                            in.prepare(rate, rate, block);
                            in.setHoldTarget(true);
                            std::vector<float> a(480, 0.5f), l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
                            double t = 100.0, next = 100.0, capUntil = -1.0;
                            long long pos = 0;
                            const auto step = [&] {
                                t += block / rate;
                                if (capUntil < t)
                                    while (next <= t) {
                                        const double at = std::max(next, capUntil);
                                        if (at - next > keep) {
                                            pos += 480;
                                            next += 0.01;
                                            continue;
                                        }
                                        in.push(a.data(), a.data(), 480, at, next + 0.025, pos);
                                        pos += 480;
                                        next += 0.01;
                                    }
                                in.pull(l.data(), r.data(), block, t);
                            };
                            const double firstEnd = t + wait;
                            while (t < firstEnd)
                                step();
                            t += stall;
                            in.markStreamStart(false);
                            capUntil = t + lag;
                            const double secondEnd = t + 8.0;
                            while (t < secondEnd)
                                step();
                            const auto s = in.stats();
                            const double clean = std::max(40.0, block / 48.0 + 25.0) + 10.0 + 20.0;
                            ++total;
                            if (s.holdMs > clean + 25.0 + 5.0 * static_cast<double>(s.underruns)) {
                                ++bad;
                                worst = std::max(worst, s.holdMs);
                            }
                        }
        check(bad == 0, "読み始めの止まりが基準に残らない（" + std::to_string(total) + " 通り）", std::to_string(bad) + " 通り・一番大きい " + fmt("%.0f ms", worst));
    }

    // 長いブロックでも 45 ms を超えて続く止まりは数え直す。1 ブロック以内の揺れでは数え直さない
    for (const int block : {2048, 4096}) {
        auto shared = std::make_unique<SharedAudio>();
        ObsSender sender;
        sender.prepare(shared.get(), rate, block, 1e7, nullptr, nullptr);
        std::vector<float> l(static_cast<size_t>(block), 0.1f), r(static_cast<size_t>(block), 0.1f);
        const double period = block / rate;
        double t = 100.0;
        std::mt19937 random(11);
        std::uniform_real_distribution<double> wobble(0.0, period);
        for (int b = 0; b < static_cast<int>(120.0 / period); ++b, t += period)
            sender.process(l.data(), r.data(), block, t + wobble(random));
        const uint64_t before = shared->header.generation.load();
        check(before == 1, "1 ブロック以内の揺れでは数え直さない（" + std::to_string(block) + "）", std::to_string(before));
        t += period + 0.079;
        for (int b = 0; b < static_cast<int>(1.0 / period) + 2; ++b, t += period)
            sender.process(l.data(), r.data(), block, t);
        check(shared->header.generation.load() == before + 1, "79 ms の止まりは数え直す（" + std::to_string(block) + "）", std::to_string(shared->header.generation.load() - before));
    }
}

// 0.31 の検査の 3 回目。切り替えの途中で遅延線を動かしたり、列を早く開いたりすると段差が出た
void testAudit031Round3()
{
    std::puts("0.31 の再検査（3 回目）");
    const auto biggestStep = [](const std::vector<float>& s) {
        float m = 0.0f;
        for (size_t i = 1; i < s.size(); ++i)
            m = std::max(m, std::abs(s[i] - s[i - 1]));
        return m;
    };
    constexpr double rate = 48000.0;

    // 「別の再生先から取る」で PC の音をモニターで聞いていないときは、Windows から直接聞いているとみなして 6.7 の式（仕様書 2.129）
    for (const int block : {64, 256}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx) {
            fx.reverbOn.store(false);
            fx.limiterOn.store(false);
        }
        p.okeDirect.store(false);
        p.directLatency.store(480);
        p.phonesHeard.store(true);
        for (const auto point : {OkePre, OkePost, MasterOut}) {
            p.monitorOn[point].store(false);
            p.monitorGain[point].store(1.0f);
        }
        p.monitorOn[OkePre].store(true);   // ④ で聞く
        r.prepare(rate, block, 300, 300);
        std::vector<float> m(static_cast<size_t>(block), 0.0f);
        const auto settle = [&] {
            for (int b = 0; b < static_cast<int>(rate / block); ++b)
                r.step(m.data(), nullptr);
        };
        settle();
        const auto monitor = r.engine->latencyInfo();
        check(!r.engine->pcHeardDirect() && monitor.d == 600 && monitor.w == 0, "モニターで聞く形は 6.2 の式（Li＋Lo）" + std::to_string(block), fmt("%d %d", monitor.d, monitor.w));
        // ④ も⑤も⑥も消すと、Windows から直接聞く形
        p.monitorOn[OkePre].store(false);
        settle();
        auto i = r.engine->latencyInfo();
        int a = 480 + 300 - i.bp;   // X ＋ Li − Bp（K・V・E・N は 0）
        check(r.engine->pcHeardDirect() && (a >= 0 ? i.d == a && i.w == 0 : i.d == 0 && i.w == -a), "モニターで聞いていなければ 6.7 の式（X＋Li−Bp）" + std::to_string(block), std::to_string(i.d) + " " + std::to_string(i.w) + " bp " + std::to_string(i.bp));
        // 音量が −∞ でも聞いていない。配信の音（⑥）で聞いていればモニターの形
        p.monitorOn[OkePost].store(true);
        p.monitorGain[OkePost].store(0.0f);
        settle();
        check(r.engine->pcHeardDirect(), "音量が −∞ のボタンは聞いていないとみなす");
        p.monitorOn[MasterOut].store(true);
        settle();
        check(!r.engine->pcHeardDirect(), "配信の音で聞いていればモニターの形");
        // ヘッドホンの出力がなければ、ボタンが点いていても直接の形
        p.phonesHeard.store(false);
        settle();
        i = r.engine->latencyInfo();
        a = 480 + 300 - i.bp;
        check(r.engine->pcHeardDirect() && (a >= 0 ? i.d == a : i.w == -a), "ヘッドホンの出力がなければ直接の形" + std::to_string(block));
        // デスクトップ音声を直接は、モニターに関係なく 6.7
        p.phonesHeard.store(true);
        p.okeDirect.store(true);
        check(r.engine->pcHeardDirect(), "デスクトップ音声を直接はいつも 6.7");
    }

    // モニターのボタンで形が変わるとき、配信の PC の音に段差が出ない（6.3 のクロスフェード・仕様書 2.129）
    for (const int block : {64, 256}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx) {
            fx.reverbOn.store(false);
            fx.limiterOn.store(false);
        }
        p.okeDirect.store(false);
        p.directLatency.store(480);
        p.phonesHeard.store(true);
        p.monitorOn[OkePre].store(true);
        p.monitorGain[OkePre].store(1.0f);
        r.prepare(rate, block, 300, 300);
        std::vector<float> m(static_cast<size_t>(block), 0.0f);
        // PC の音は 1 kHz の小さな音（段差を見る）
        double phase = 0.0;
        std::vector<float> stream;
        const auto run = [&](int count) {
            for (int b = 0; b < count; ++b) {
                float* const* o = r.engine->okeInputBuffer();
                for (int k = 0; k < block; ++k) {
                    const float v = static_cast<float>(0.1 * std::sin(phase));
                    phase += 2.0 * 3.141592653589793 * 1000.0 / rate;
                    o[0][k] = v;
                    o[1][k] = v;
                }
                r.engine->processWithOke(m.data(), m.data(), r.outL.data(), r.outR.data(), block, r.now);
                r.now += block / rate;
                const float* t = r.engine->tap(MasterOut)[0];
                stream.insert(stream.end(), t, t + block);
            }
        };
        run(static_cast<int>(rate / block));
        stream.clear();
        p.monitorOn[OkePre].store(false);
        run(static_cast<int>(0.5 * rate / block));
        // 1 kHz・0.1 の音の 1 サンプルの差は最大 0.013。クロスフェードで移れば大きな段差は出ない
        const float step = biggestStep(stream);
        check(step < 0.03f, "形が変わっても配信の PC の音に段差が出ない（" + std::to_string(block) + "）", fmt("%.4f", step));
    }

    // 直接のときに声の VST を足す。列を絞っている途中で PC の音の遅延線と声の遅延線を動かさない
    for (const bool limiter : {false, true})
        for (const int block : {64, 256}) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.sendAmount[0][0].store(0.0f);
            p.okeDirect.store(true);
            p.directLatency.store(480);
            p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.store(limiter);
            p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].reverbOn.store(false);
            r.prepare(rate, block, 300, 300);
            std::vector<float> m(static_cast<size_t>(block), 0.25f);
            const int settle = static_cast<int>(rate / block);
            for (int b = 0; b < settle; ++b)
                r.step(m.data(), nullptr);
            DelayChain next(480);
            r.engine->requestChainSwap(Column::Voice, &next);
            std::vector<float> stream;
            for (int b = 0; b < settle / 2; ++b) {
                r.step(m.data(), nullptr);
                const float* t = r.engine->tap(MasterOut)[0];
                stream.insert(stream.end(), t, t + block);
            }
            const float step = biggestStep(stream);
            check(step < 0.006f, "声の VST を足しても段差が出ない（リミッター " + std::to_string(static_cast<int>(limiter)) + "・" + std::to_string(block) + "）", fmt("%.4f", step));
        }

    // 左右別から 1 つへ。右の VST の遅れが消えて全部の遅延線が動く
    for (const int block : {64, 256, 1024}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        p.okeDirect.store(true);
        p.directLatency.store(480);
        for (auto& fx : p.stripFx)
            fx.reverbOn.store(false);
        p.monitorOn[VoicePre].store(true);
        r.prepare(rate, block, 300, 300);
        p.voiceFaders[1].store(1.0f);
        p.pan[0].store(-1.0f);
        p.pan[1].store(1.0f);
        p.voiceSplit.store(true);
        DelayChain rightChain(480);
        r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
        std::vector<float> left(static_cast<size_t>(block), 0.25f), right(static_cast<size_t>(block), 0.0f);
        std::vector<float> stream;
        const auto run = [&](int count, bool keep) {
            for (int b = 0; b < count; ++b) {
                r.engine->setSplitRightInput(right.data());
                float* const* o = r.engine->okeInputBuffer();
                std::fill_n(o[0], block, 0.0f);
                std::fill_n(o[1], block, 0.0f);
                r.engine->processWithOke(left.data(), left.data(), r.outL.data(), r.outR.data(), block, r.now);
                r.now += block / rate;
                if (keep) {
                    const float* t = r.engine->tap(MasterOut)[0];
                    stream.insert(stream.end(), t, t + block);
                }
            }
        };
        run(static_cast<int>(1.5 * rate / block), false);
        p.voiceSplit.store(false);
        p.voiceMutes[1].store(false);
        r.engine->requestChainSwap(Column::VoiceRight, nullptr);
        run(static_cast<int>(0.6 * rate / block), true);
        const float step = biggestStep(stream);
        check(step < 0.02f, "左右別から 1 つへ戻しても段差が出ない（" + std::to_string(block) + "）", fmt("%.4f", step));
    }

    // 1 つから左右別へ。右の列に VST が入る間に素の右の声を流さない
    for (const int leftLatency : {4800, 960, 480}) {
        constexpr int block = 256;
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx)
            fx.reverbOn.store(false);
        r.prepare(rate, block, 300, 300);
        DelayChain leftChain(leftLatency);
        r.engine->requestChainSwap(Column::Voice, &leftChain);
        std::vector<float> left(block, 0.0f), right(block, 0.2f);
        std::vector<float> stream;
        const auto run = [&](int count, bool keep) {
            for (int b = 0; b < count; ++b) {
                r.engine->setSplitRightInput(right.data());
                float* const* o = r.engine->okeInputBuffer();
                std::fill_n(o[0], block, 0.0f);
                std::fill_n(o[1], block, 0.0f);
                r.engine->processWithOke(left.data(), left.data(), r.outL.data(), r.outR.data(), block, r.now);
                r.now += block / rate;
                if (keep) {
                    const float* t = r.engine->tap(MasterOut)[1];
                    stream.insert(stream.end(), t, t + block);
                }
            }
        };
        run(static_cast<int>(rate / block), false);
        p.voiceFaders[1].store(1.0f);
        p.pan[0].store(-1.0f);
        p.pan[1].store(1.0f);
        p.voiceSplit.store(true);
        DelayChain rightChain(480, 0.5f);
        r.engine->requestChainSwap(Column::VoiceRight, &rightChain);
        run(static_cast<int>(0.8 * rate / block), true);
        float peak = 0.0f;
        for (const float v : stream)
            peak = std::max(peak, std::abs(v));
        check(peak < 0.105f, "左右別にするときに素の右の声が出ない（左の VST " + std::to_string(leftLatency) + "）", fmt("%.3f（VST を通すと 0.100）", peak));
        check(std::abs(stream.back() - 0.1f) < 0.002f, "左右別にした後は VST を通った音", fmt("%.3f", stream.back()));
    }

    // 列のリミッターを入れても音量が動かない
    for (const int block : {64, 256}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx)
            fx.reverbOn.store(false);
        r.prepare(rate, block, 300, 300);
        std::vector<float> m(static_cast<size_t>(block), 0.25f);
        for (int b = 0; b < static_cast<int>(0.5 * rate / block); ++b)
            r.step(m.data(), nullptr);
        p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.store(true);
        std::vector<float> stream;
        for (int b = 0; b < static_cast<int>(0.2 * rate / block); ++b) {
            r.step(m.data(), nullptr);
            const float* t = r.engine->tap(MasterOut)[0];
            stream.insert(stream.end(), t, t + block);
        }
        const float step = biggestStep(stream);
        check(step < 0.006f, "声のトラックのリミッターを入れても段差が出ない（" + std::to_string(block) + "）", fmt("%.4f", step));
    }

    // 別の出力の入り切り。絞ってから切って、最後の音まで書く
    {
        constexpr int block = 256;
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        r.prepare(rate, block, 300, 300);
        std::vector<float> m(block, 0.25f);
        for (int b = 0; b < static_cast<int>(0.5 * rate / block); ++b)
            r.step(m.data(), nullptr);
        p.extraActive.store(true);
        std::vector<float> on;
        for (int b = 0; b < 8; ++b) {
            r.step(m.data(), nullptr);
            const float* t = r.engine->extraOutput()[0];
            on.insert(on.end(), t, t + block);
        }
        check(on.front() < 0.002f, "別の出力は小さい音から始まる", fmt("%.4f", on.front()));
        check(biggestStep(on) < 0.003f, "別の出力の立ち上がりに段差がない", fmt("%.4f", biggestStep(on)));
        check(std::abs(on.back() - 0.25f) < 0.001f, "別の出力は同じ音量まで上がる", fmt("%.4f", on.back()));
        p.extraActive.store(false);
        std::vector<float> off;
        int tailBlocks = 0;
        for (int b = 0; b < 8; ++b) {
            r.step(m.data(), nullptr);
            if (!r.engine->extraThisBlock())
                break;
            ++tailBlocks;
            const float* t = r.engine->extraOutput()[0];
            off.insert(off.end(), t, t + block);
        }
        check(tailBlocks >= 1 && tailBlocks <= 4, "別の出力は絞り終わるまで書く", std::to_string(tailBlocks) + " ブロック");
        check(!off.empty() && std::abs(off.back()) < 0.001f && biggestStep(off) < 0.003f, "別の出力の切り際に段差がない", off.empty() ? "なし" : fmt("%.4f", off.back()));
    }

    // 時刻が先にあるマイクの受け口が音切れで目標を増やしても 読む位置で戻る（読めない機材の見込み）
    {
        PcInput input;
        input.setStartTargetMs(40.0);
        input.prepare(rate, rate, 256);
        check(std::abs(input.targetSeconds() - 0.040) < 0.0005, "時刻を読めないマイクの見込みは今の目標", fmt("%.1f ms", input.targetSeconds() * 1000.0));
    }
}

void testAudit031Round()
{
    std::puts("0.31 の再検査");
    constexpr double rate = 48000.0;

    // 時刻で読む受け口。機材がブロックを落として読む位置が遅れても、すぐ戻る。前は 20 ms で 45 秒かかって、戻った後に行き過ぎた
    const auto stallRun = [&](double stallMs, double jitterMs, double& worstAfter, long long& overflows) {
        PcInput input;
        input.setStartTargetMs(25.0);
        input.prepare(rate, rate, 256);
        input.setHoldTarget(true);
        std::vector<float> packetL(480, 0.1f), packetR(480, 0.1f), l(256), r(256);
        const double t0 = 7000.0;
        double nextPacket = t0, nextPull = t0;
        long long written = 0;
        std::mt19937 random(5);
        std::uniform_real_distribution<double> wobble(-jitterMs * 0.001, jitterMs * 0.001);
        bool stalled = false;
        double stalledAt = 0.0;
        worstAfter = 0.0;
        while (nextPull < t0 + 30.0) {
            while (nextPacket + 0.0101 <= nextPull) {
                input.push(packetL.data(), packetR.data(), 480, nextPacket + 0.0101, nextPacket, written);
                written += 480;
                nextPacket += 0.01;
            }
            input.pull(l.data(), r.data(), 256, nextPull + wobble(random));
            nextPull += 256.0 / rate;
            if (!stalled && nextPull > t0 + 10.0 && stallMs > 0.0) {
                stalled = true;
                stalledAt = nextPull;
                nextPull += stallMs * 0.001;   // 機材がブロックを落とした。その間は読まない
            }
            const double age = input.readAgeSeconds();
            const double hold = input.holdSecondsNow();
            if (stalled && age >= 0.0 && hold >= 0.0 && nextPull > stalledAt + 1.3)
                worstAfter = std::max(worstAfter, std::abs(age - hold) * 1000.0);
        }
        overflows = input.stats().overflows;
    };
    for (const double stallMs : {5.33, 10.0, 20.0, 29.0}) {
        double worst = 0.0;
        long long overflows = 0;
        stallRun(stallMs, 0.3, worst, overflows);
        check(worst < 1.5, "短い止まりの後 1.3 秒で声と揃い直す（" + fmt("%.2f ms の止まり）", stallMs), fmt("%.2f ms ずれ", worst));
    }
    {
        double worst = 0.0;
        long long overflows = 0;
        stallRun(0.0, 2.0, worst, overflows);
        check(overflows == 0, "ふだんの揺れ（±2 ms）では音を飛ばさない", fmt("%.0f 回", static_cast<double>(overflows)));
    }

    // 受け取りの側で音が欠ける（再生位置だけ飛ぶ）と読む位置が新しくなりすぎる。欠けた分だけ待って戻す。前は 10 ms で 2 分
    for (const double lostMs : {10.0, 20.0}) {
        PcInput input;
        input.setStartTargetMs(25.0);
        input.prepare(rate, rate, 256);
        input.setHoldTarget(true);
        std::vector<float> a(480, 0.1f), l(256), r(256);
        const double t0 = 7500.0;
        double nextPacket = t0, nextPull = t0;
        long long position = 0;
        const long long lost = static_cast<long long>(lostMs * 48.0);
        bool lostDone = false;
        double worst = 0.0;
        while (nextPull < t0 + 15.0) {
            while (nextPacket + 0.0101 <= nextPull) {
                if (!lostDone && nextPacket > t0 + 8.0) {
                    lostDone = true;
                    position += lost;      // 位置と時刻は進むが音は来ない
                    nextPacket += lostMs * 0.001;
                }
                input.push(a.data(), a.data(), 480, nextPacket + 0.0101, nextPacket, position);
                position += 480;
                nextPacket += 0.01;
            }
            input.pull(l.data(), r.data(), 256, nextPull);
            nextPull += 256.0 / rate;
            const double age = input.readAgeSeconds(), hold = input.holdSecondsNow();
            if (lostDone && nextPull > t0 + 8.0 + 1.5 && age >= 0.0 && hold >= 0.0)
                worst = std::max(worst, std::abs(age - hold) * 1000.0);
        }
        check(lostDone && worst < 1.5, "受け取りの側で欠けても 1.5 秒で揃い直す（" + fmt("%.0f ms）", lostMs), fmt("%.2f ms ずれ", worst));
    }

    // 速さの直しが上限に当たっている間は積まない。残量で揃えるとき、溜まった 20 ms が戻った後に行き過ぎない
    {
        PcInput input;
        input.prepare(rate, rate, 256);
        std::vector<float> a(480, 0.1f), l(256), r(256);
        const double t0 = 8000.0;
        double nextPacket = t0, nextPull = t0, lowest = 1e9, atEnd = 0.0;
        bool pushedExtra = false;
        while (nextPull < t0 + 150.0) {
            while (nextPacket <= nextPull) {
                input.push(a.data(), a.data(), 480, nextPacket);
                nextPacket += 0.01;
            }
            if (!pushedExtra && nextPull > t0 + 15.0) {
                pushedExtra = true;
                std::vector<float> extra(960, 0.1f);
                input.push(extra.data(), extra.data(), 960, nextPull);   // 20 ms 溜まった
            }
            input.pull(l.data(), r.data(), 256, nextPull);
            nextPull += 256.0 / rate;
            const auto s = input.stats();
            if (nextPull > t0 + 20.0)
                lowest = std::min(lowest, s.fillMs - s.targetMs);
            atEnd = s.fillMs - s.targetMs;
        }
        // 届く間隔の分だけ残量は ±5 ms 動くので、その分を除いて見る
        check(lowest > -8.0, "溜まりが戻った後に目標を大きく下回らない", fmt("%.2f ms", lowest));
        check(std::abs(atEnd) < 6.0, "溜まりが戻る", fmt("%.2f ms", atEnd));
    }

    // マイクを時刻で読む。Bp が声の遅れそのもの。読み始めの余分を足さない。開き直すと決め直す
    {
        PcInput input;
        input.setStampExtraSeconds(0.0);
        input.setKeepTarget(true);
        input.prepare(rate, rate, 480);
        input.setHoldTarget(true);
        std::vector<float> a(480, 0.1f), l(480), r(480);
        const double t0 = 9000.0;
        double nextPacket = t0, nextPull = t0 + 0.0003;
        long long written = 0;
        const auto run = [&](double until) {
            while (nextPull < until) {
                while (nextPacket + 0.0101 <= nextPull) {
                    input.push(a.data(), a.data(), 480, nextPacket + 0.0101, nextPacket, written);
                    written += 480;
                    nextPacket += 0.01 / (1.0 + 33e-6);
                }
                input.pull(l.data(), r.data(), 480, nextPull);
                nextPull += 0.01;
            }
        };
        run(t0 + 5.0);
        const double first = input.holdSecondsNow();
        check(first > 0.040 && first < 0.070, "マイクの Bp は 40〜70 ms", fmt("%.1f ms", first * 1000.0));
        double low = 1e9, high = -1e9;
        for (int i = 0; i < 400; ++i) {
            run(nextPull + 1.0);
            const double age = input.readAgeSeconds();
            low = std::min(low, age);
            high = std::max(high, age);
        }
        check((high - low) * 1000.0 < 1.5, "時計が 33 ppm 違っても声の遅れが揺れない（前は 10 ms）", fmt("%.2f ms", (high - low) * 1000.0));
        input.markStreamStart(true);
        run(nextPull + 0.02);
        check(input.holdSecondsNow() < 0.0 || std::abs(input.holdSecondsNow() - first) < 0.03, "開き直すと Bp を決め直す");
    }

    // 時刻が届く前の見込み（アプリ毎の選択）
    {
        PcInput input;
        input.setStartTargetMs(25.33);
        input.setNoStampEstimateMs(60.33);
        input.prepare(rate, rate, 256);
        input.setHoldTarget(true);
        const int estimate = input.bufferedOutputSamples();
        check(std::abs(estimate - static_cast<int>(rate * 0.06033)) <= 1, "時刻が届く前の Bp の見込み", fmt("%.0f サンプル", static_cast<double>(estimate)));
    }

    // パンを振っても残響の大きさは変わらない（前は端で −6 dB）
    {
        const auto tailEnergy = [&](float pan) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.voiceSplit.store(true);
            p.voiceMutes[1].store(true);
            p.pan[0].store(pan);
            auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
            fx.reverbOn.store(true);
            fx.reverbAmount.store(1.0f);
            r.prepare(rate, 256, 0, 0);
            std::vector<float> noise(256), quiet(256, 0.0f);
            std::mt19937 random(3);
            std::uniform_real_distribution<float> sample(-0.1f, 0.1f);
            for (int b = 0; b < 200; ++b) {
                for (auto& v : noise)
                    v = sample(random);
                r.step(noise.data(), nullptr);
            }
            double sum = 0.0;
            for (int b = 0; b < 100; ++b) {
                r.step(quiet.data(), nullptr);
                if (b >= 10)
                    for (int k = 0; k < 256; ++k) {
                        const double a = r.engine->tap(MasterOut)[0][k], c = r.engine->tap(MasterOut)[1][k];
                        sum += a * a + c * c;
                    }
            }
            return sum;
        };
        const double centre = tailEnergy(0.0f), hard = tailEnergy(-1.0f), half = tailEnergy(-0.5f);
        const double hardDb = 10.0 * std::log10(hard / centre), halfDb = 10.0 * std::log10(half / centre);
        check(centre > 0.0 && std::abs(hardDb) < 0.5, "パンを端へ振っても残響の大きさが変わらない", fmt("%.2f dB", hardDb));
        check(std::abs(halfDb) < 0.5, "パンを半分振っても残響の大きさが変わらない", fmt("%.2f dB", halfDb));
    }

    // 1 つの間に声の VST を入れてから左右別にする。止まっていた右の遅延線から素の声が漏れない（前は −15 dB が 20 ms）
    {
        DelayChain chain(4800);
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.pan[0].store(-1.0f);
        p.pan[1].store(1.0f);
        r.prepare(rate, 256, 0, 0);
        std::vector<float> m(256, 0.25f);
        for (int b = 0; b < 100; ++b)
            r.step(m.data(), nullptr);
        r.engine->requestChainSwap(Column::Voice, &chain);
        for (int b = 0; b < 400; ++b)
            r.step(m.data(), nullptr);
        p.voiceSplit.store(true);
        // 切り替えが決まって右が動き出すまでに声の遅れの分かかる。その 100 ms の間、右の耳は無音のまま
        float peak = 0.0f;
        bool sawLeftGone = false;
        int started = -1;
        for (int b = 0; b < 300; ++b) {
            r.step(m.data(), nullptr);
            if (r.engine->isSplitForTest() && started < 0)
                started = b;
            if (started >= 0 && (b - started) * 256 < 4000)
                for (int k = 0; k < 256; ++k)
                    peak = std::max(peak, std::abs(r.engine->tap(MasterOut)[1][k]));
            sawLeftGone = sawLeftGone || started >= 0;
        }
        check(sawLeftGone && peak < 0.01f, "1 つ→左右別で止まっていた右の遅延線から音が漏れない", fmt("%.4f", peak));
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
    }

    // 列のリミッターを入れても音量が動かない（前は入れた瞬間に 5 % の段差）
    {
        StripLimiter limiter;
        limiter.prepare(rate, 256);
        std::vector<float> l(256), r(256);
        float* io[2] = {l.data(), r.data()};
        float last = 0.25f, biggest = 0.0f;
        for (int b = 0; b < 40; ++b) {
            std::fill(l.begin(), l.end(), 0.25f);
            std::fill(r.begin(), r.end(), 0.25f);
            limiter.process(io, 256, b >= 4);
            for (const float v : l) {
                biggest = std::max(biggest, std::abs(v - last));
                last = v;
            }
        }
        check(biggest < 0.002f, "トラックのリミッターを入れても段差が出ない", fmt("%.4f", biggest));
    }

    // 192 kHz の再生先と 16384 サンプルのブロックでも読み始める（前は無音のまま）
    {
        PcInput input;
        input.setStartTargetMs(366.0);
        input.prepare(192000.0, 48000.0, 16384);
        std::vector<float> packet(1920, 0.1f), l(16384), r(16384);
        double nextPacket = 100.0, nextPull = 100.0;
        int loudBlocks = 0;
        for (int b = 0; b < 40; ++b) {
            while (nextPacket < nextPull) {
                input.push(packet.data(), packet.data(), 1920, nextPacket);
                nextPacket += 0.01;
            }
            input.pull(l.data(), r.data(), 16384, nextPull);
            nextPull += 16384.0 / 48000.0;
            loudBlocks += std::abs(l[8000]) > 0.05f ? 1 : 0;
        }
        check(loudBlocks > 30, "192 kHz の再生先と大きなブロックでも音が出る", fmt("%.0f ブロック", static_cast<double>(loudBlocks)));
    }

    // 入力を替えるときのつなぎ
    {
        InputCrossfade fade;
        check(!fade.running(), "最初はつないでいない");
        fade.start(rate);
        std::vector<float> from(256, 1.0f), to(256, 0.0f), out(256);
        float last = 1.0f, biggest = 0.0f;
        int blocks = 0;
        while (fade.running() && blocks < 10) {
            fade.mix(from.data(), to.data(), out.data(), 256);
            fade.advance(256);
            for (const float v : out) {
                biggest = std::max(biggest, std::abs(v - last));
                last = v;
            }
            ++blocks;
        }
        check(blocks == 2 && biggest < 0.01f, "声の入力を替えると 10 ms で段差なくつなぐ", fmt("最大の段差 %.4f", biggest));
        check(std::abs(last) < 1e-5f, "つないだ後は新しい入力だけ");
    }

    // X にも K の半分を入れる。A には入っている
    {
        Rig a, b;
        a.engine->params.measuredK.store(0);
        b.engine->params.measuredK.store(480);
        a.prepare(rate, 128, 300, 300);
        b.prepare(rate, 128, 300, 300);
        a.settle(0.5);
        b.settle(0.5);
        const auto ia = a.engine->latencyInfo();
        const auto ib = b.engine->latencyInfo();
        const double wait = (static_cast<double>(ib.w) - static_cast<double>(ia.w)) * 1000.0 / rate;
        check(std::abs((ib.xMs - ia.xMs) - (5.0 + wait)) < 0.05, "映像の揃えに K の半分が入る", fmt("%.2f ms", ib.xMs - ia.xMs));
    }

    // 2 秒を超える遅れは知らせる
    {
        DelayChain big(48000 * 3);
        Rig r;
        r.engine->setChainBeforeStart(Column::Voice, &big);
        r.prepare(rate, 128, 300, 300);
        r.settle(0.5);
        check(r.engine->delayOverLimit(), "揃えるのに要る遅れが 2 秒を超えたことが分かる");
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
        Rig quiet;
        quiet.prepare(rate, 128, 300, 300);
        quiet.settle(0.5);
        check(!quiet.engine->delayOverLimit(), "ふだんは知らせない");
    }
}

void testFixes031()
{
    std::puts("0.31 の修正");
    const auto sine = [](std::vector<float>& m, double& phase, double level) {
        for (auto& v : m) {
            v = static_cast<float>(level * std::sin(phase));
            phase += 2.0 * kPi * 1000.0 / 48000.0;
        }
    };
    const auto peakOf = [](const float* const* tap, int n) {
        float peak = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < n; ++k)
                peak = std::max(peak, std::abs(tap[c][k]));
        return peak;
    };

    // A6：レートを変えてもハイパスの周波数は同じ
    {
        ChannelStrip strip;
        StripParams p;
        setNeutral(p);
        p.highPassHz.store(80.0f);
        const auto loss = [&](double rate, double hz) {
            strip.prepare(rate, 256);
            const auto tone = sineWave(hz, 0.25, 1.0, rate);
            const auto out = runStrip(strip, p, tone, 256);
            return levelDb(out, tone.size() / 2) - levelDb(tone, tone.size() / 2);
        };
        const double at48 = loss(48000.0, 160.0);
        const double at96 = loss(96000.0, 160.0);
        const double at192 = loss(192000.0, 160.0);
        const double back = loss(48000.0, 80.0);
        check(std::abs(at96 - at48) < 0.1 && std::abs(at192 - at48) < 0.1, "レートを上げてもハイパスの周波数は同じ", fmt("160 Hz：48k %.2f", at48) + fmt(" 96k %.2f", at96) + fmt(" 192k %.2f dB", at192));
        check(std::abs(back + 3.0) < 0.5, "レートを戻しても同じ", fmt("80 Hz %.2f dB", back));
    }

    // C14：リミッターの戻りが途中で止まらない
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        MasterLimiter limiter;
        limiter.prepare(rate);
        std::vector<float> l(256), r(256);
        float* io[2] = {l.data(), r.data()};
        for (int b = 0; b < 200; ++b) {
            std::fill(l.begin(), l.end(), 2.0f);
            std::fill(r.begin(), r.end(), 2.0f);
            limiter.process(io, 256, true);
        }
        const int blocks = static_cast<int>(5.0 * rate / 256.0);
        for (int b = 0; b < blocks; ++b) {
            std::fill(l.begin(), l.end(), 0.01f);
            std::fill(r.begin(), r.end(), 0.01f);
            limiter.process(io, 256, true);
        }
        check(limiter.currentGain() == 1.0f && l[100] == 0.01f, "リミッターは 5 秒で 1.0 まで戻って音を変えなくなる", fmt("%.0f Hz", rate) + fmt("：%.6f", limiter.currentGain()));
    }

    // B7：音のスレッドが止まっても PC の音が遅れたままにならない
    for (const double gap : {0.06, 0.09, 0.15, 0.2, 0.5}) {
        StampRig r(256, false);
        r.run(30.0);
        const double before = r.average(2.0);
        r.run(gap, false);
        r.run(0.2);
        const double after = r.average(1.0);
        check(std::abs(after - before) < 0.012, "音のスレッドが止まった分を捨てて元の遅れに戻る", fmt("止まった %.2f 秒", gap) + fmt("：前 %.1f ms", before * 1000.0) + fmt(" 後 %.1f ms", after * 1000.0));
    }

    // B6：マイクの目標は一度の空きで増えない
    {
        StampRig keep(480, false), free(480, false);
        keep.in.setKeepTarget(true);
        for (auto* r : {&keep, &free}) {
            r->run(5.0);
            r->playing = false;
            r->run(0.05);
            r->playing = true;
            r->run(5.0);
        }
        check(keep.in.stats().targetMs < 46.0, "マイクの受け口の目標は 50 ms の空きで増えたままにならない", fmt("%.1f ms", keep.in.stats().targetMs) + fmt("（詰める形は %.1f ms）", free.in.stats().targetMs));
    }

    // A3 の周辺：開き直しで目標を最初へ戻す
    {
        StampRig r(480, false);
        r.in.setKeepTarget(true);
        r.run(1.0);
        const double first = r.in.stats().targetMs;
        r.playing = false;
        for (int i = 0; i < 6; ++i) {
            r.run(0.05);
            r.playing = true;
            r.run(0.05);
            r.playing = false;
        }
        r.playing = true;
        r.run(0.5);
        r.run(0.2, false);
        r.in.markStreamStart(true);
        r.run(0.5);
        check(std::abs(r.in.stats().targetMs - first) < 0.1, "機材を開き直すとマイクの受け口の目標が最初へ戻る", fmt("%.1f ms", first) + fmt(" → %.1f ms", r.in.stats().targetMs));
    }

    // B3：右をミュートしたまま 1 つへ戻しても、右だけが送っていたセンドの余韻が配信へ出ない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.voiceMutes[0].store(true);
        p.sendAmount[0][0].store(0.0f);
        p.sendAmount[1][0].store(0.5f);
        DelayChain tail(4800);
        r.engine->setChainBeforeStart(Column::Aux, &tail);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256);
        double phase = 0.0;
        float wet = 0.0f;
        for (int b = 0; b < 300; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
            if (b > 200)
                wet = std::max(wet, peakOf(r.engine->tap(MasterOut), 256));
        }
        p.voiceMutes[1].store(true);
        for (int b = 0; b < 400; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
        }
        // setVoiceSplit(false) と同じ順。右の送る量は 0 にしない（本物もそのまま）
        p.voiceMutes[0].store(true);
        p.voiceSplit.store(false);
        p.voiceMutes[1].store(false);
        float leak = 0.0f;
        for (int b = 0; b < 200; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
            leak = std::max(leak, peakOf(r.engine->tap(MasterOut), 256));
        }
        // 声のミュートを解いたら、余韻の見込みが切れた後はセンドが配信へ戻る。前はずっと止まったままだった
        p.voiceMutes[0].store(false);
        for (int b = 0; b < 2000; ++b) {
            sine(m, phase, 0.5);
            r.step(m.data(), nullptr);
        }
        check(!r.engine->returnBlockedForTest(0), "右をミュートしたまま 1 つへ戻したセンドも、余韻が切れたら配信へ戻る");
        check(wet > 0.01f && leak < 0.001f, "右をミュートしたまま 1 つへ戻してもセンドの余韻が配信へ出ない", fmt("前 %.3f", wet) + fmt("・漏れ %.4f", leak));
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
        (void) r.engine->takeRetiredChain(Column::Aux);
    }

    // D11：1 つへ戻すときにヘッドホンの右の音が段差で切れない
    for (const int at : {300, 301, 302, 303}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceSplit.store(true);
        p.headphones.store(1.0f);
        p.monitorOn[VoicePost].store(true);
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(1))];
        fx.reverbOn.store(true);
        fx.reverbAmount.store(1.0f);
        fx.reverbSeconds.store(3.0f);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256);
        double phase = 0.0;
        float prev = 0.0f, normal = 0.0f, worst = 0.0f;
        for (int b = 0; b < 400; ++b) {
            sine(m, phase, 0.25);
            if (b == at)
                p.voiceSplit.store(false);
            r.step(m.data(), nullptr);
            const float step = biggestStep(r.outR.data(), 256, prev);
            if (b > 100 && b < 300)
                normal = std::max(normal, step);
            if (b >= at)
                worst = std::max(worst, step);
        }
        check(worst < normal * 1.5f + 0.02f, "1 つへ戻すときにヘッドホンの右の音が段差で切れない", fmt("段差 %.3f", worst) + fmt("（ふだん %.3f）", normal));
    }

    // 1 つと左右別の切り替えで、ヘッドホンの VST 前の声に段差が出ない（D11 の残り）
    for (const bool toSplit : {false, true})
        for (const int at : {300, 301, 302, 303}) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.voiceSplit.store(!toSplit);
            p.headphones.store(1.0f);
            p.monitorOn[VoicePre].store(true);
            r.prepare(48000.0, 256, 200, 200);
            std::vector<float> m(256);
            double phase = 0.0;
            float prevL = 0.0f, prevR = 0.0f, normal = 0.0f, worst = 0.0f;
            for (int b = 0; b < 400; ++b) {
                sine(m, phase, 0.25);
                if (b == at)
                    p.voiceSplit.store(toSplit);
                r.step(m.data(), nullptr);
                const float step = std::max(biggestStep(r.outL.data(), 256, prevL), biggestStep(r.outR.data(), 256, prevR));
                if (b > 100 && b < 300)
                    normal = std::max(normal, step);
                if (b >= at)
                    worst = std::max(worst, step);
            }
            check(worst < normal * 2.0f + 0.03f, toSplit ? "左右別にしてもヘッドホンの声に段差が出ない" : "1 つへ戻してもヘッドホンの声に段差が出ない", fmt("段差 %.3f", worst) + fmt("（ふだん %.3f）", normal));
        }

    // B4：左右別にする瞬間に右の入力が段差で替わらない（大きなバッファ）
    for (const int block : {128, 512, 2048}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.voiceFaders[1].store(1.0f);
        r.prepare(48000.0, block, 200, 200);
        std::vector<float> left(static_cast<size_t>(block)), other(static_cast<size_t>(block));
        double phase = 0.0, phaseOther = 1.0;
        float prev = 0.0f, worst = 0.0f, normal = 0.0f;
        const int blocks = 48000 * 2 / block;
        for (int b = 0; b < blocks; ++b) {
            sine(left, phase, 0.1);
            sine(other, phaseOther, 0.25);
            if (b == blocks / 2)
                p.voiceSplit.store(true);
            r.engine->setSplitRightInput(other.data());
            float* const* o = r.engine->okeInputBuffer();
            std::fill_n(o[0], block, 0.0f);
            std::fill_n(o[1], block, 0.0f);
            r.engine->processWithOke(left.data(), left.data(), r.outL.data(), r.outR.data(), block, r.now);
            r.now += static_cast<double>(block) / 48000.0;
            const float step = biggestStep(r.engine->tap(MasterOut)[1], block, prev);
            if (b < blocks / 2)
                normal = std::max(normal, step);
            else
                worst = std::max(worst, step);
        }
        check(worst < normal * 2.0f + 0.04f, "左右別にする瞬間に右の入力が段差で替わらない", std::to_string(block) + fmt("：段差 %.3f", worst) + fmt("（ふだん %.3f）", normal));
    }

    // D12：入力の列の受け取り先を替えても配信に段差が出ない。列を外すときも同じ
    // 声の VST の遅延（0 と 960）で列の揃えの遅延が入っても同じ。新しい受け取り先にも音がある形で試す
    for (const int latency : {0, 960})
    for (const int how : {0, 3}) {   // 0 ASIO→別の ASIO / 3 列を外す（Windows の再生先は 2.80 でやめた）
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[1].store(SlotInput);
        p.sendReturn[1].store(1.0f);
        DelayChain voiceChain(latency);
        r.engine->setChainBeforeStart(Column::Voice, &voiceChain);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256, 0.0f), a(256), silentIn(256, 0.0f);
        double phase = 0.0, phaseNew = 0.7;
        float prev = 0.0f, worst = 0.0f, normal = 0.0f;
        int sourceSerial = r.engine->slotSourceNow(1);
        bool oldSource = true;
        for (int b = 0; b < 400; ++b) {
            sine(a, phase, 0.25);
            // AppCore と同じ：番号が変わるまでは前の音を入れ続ける
            if (r.engine->slotSourceNow(1) != sourceSerial) {
                sourceSerial = r.engine->slotSourceNow(1);
                oldSource = false;
            }
            if (!oldSource)
                sine(silentIn, phaseNew, 0.25);
            float* const* in = r.engine->slotInputBuffer(1);
            for (int c = 0; c < 2; ++c)
                std::copy_n(oldSource ? a.data() : silentIn.data(), 256, in[c]);
            if (b == 300) {
                if (how == 3)
                    p.slotKind[1].store(SlotSend);
                p.slotSourceSerial[1].fetch_add(1);
            }
            r.step(m.data(), nullptr);
            const float step = biggestStep(r.engine->tap(MasterOut)[0], 256, prev);
            if (b > 100 && b < 300)
                normal = std::max(normal, step);
            if (b >= 300)
                worst = std::max(worst, step);
        }
        check(!oldSource, "入力のトラックの受け取り先が替わる", std::to_string(how));
        check(worst < normal * 2.0f + 0.02f, "入力のトラックの受け取り先を替えても配信に段差が出ない", std::to_string(latency) + "・" + std::to_string(how) + fmt("：段差 %.3f", worst) + fmt("（ふだん %.3f）", normal));
        r.engine->setChainBeforeStart(Column::Voice, nullptr);
        (void) r.engine->takeRetiredChain(Column::Voice);
    }

    // 受け取りのスレッドも止まったとき：音切れにせず、溜まった分も残さない
    {
        StampRig r(256, false);
        r.run(10.0);
        const double before = r.average(2.0);
        const auto underruns = r.in.stats().underruns;
        r.holdPackets = true;
        r.run(0.2, false);
        r.run(0.003);   // 届く前に読む
        r.holdPackets = false;
        r.run(3.0);
        const double after = r.average(1.0);
        check(r.in.stats().underruns == underruns, "PC 全体が止まっても音切れとして数えない");
        check(std::abs(after - before) < 0.012, "PC 全体が止まって後から届いた音も遅れたままにならない", fmt("前 %.1f ms", before * 1000.0) + fmt("・後 %.1f ms", after * 1000.0));
    }

    // 受け取りのスレッドだけが止まったとき
    {
        StampRig r(256, false);
        r.run(10.0);
        const double before = r.average(2.0);
        r.holdPackets = true;
        r.run(0.2);
        r.holdPackets = false;
        r.run(4.0);
        const double after = r.average(1.0);
        check(std::abs(after - before) < 0.012, "受け取りが止まって後から届いた音も遅れたままにならない", fmt("前 %.1f ms", before * 1000.0) + fmt("・後 %.1f ms", after * 1000.0));
    }

    // 大きな単位で届く機材（100 ms ごと）で、揺れの山を溜まりと見て捨てない
    {
        PcInput in;
        in.prepare(48000.0, 48000.0, 256);
        std::vector<float> l(4800, 0.1f), r2(4800, 0.1f), ol(256), orr(256);
        double now = 1000.0, nextPacket = 1000.0;
        for (int i = 0; i < static_cast<int>(60.0 * 48000.0 / 256.0); ++i) {
            while (nextPacket <= now) {
                in.push(l.data(), r2.data(), 4800, nextPacket, -1);
                nextPacket += 0.1;
            }
            in.pull(ol.data(), orr.data(), 256, now);
            now += 256.0 / 48000.0;
        }
        check(in.stats().overflows == 0, "100 ms ごとに届く機材で音を捨てない", std::to_string(in.stats().overflows));
    }

    // 溜まりを捨てた後に行き過ぎて音切れにしない（目標を詰めた後）
    {
        StampRig r(256, false);
        r.run(300.0);
        const auto underruns = r.in.stats().underruns;
        r.holdPackets = true;
        r.run(0.2);
        r.holdPackets = false;
        r.run(60.0);
        check(r.in.stats().underruns <= underruns + 1, "受け取りが止まった後に何度も音切れしない", std::to_string(r.in.stats().underruns - underruns));
        check(r.in.stats().overflows >= 1, "溜まった分を捨てる", std::to_string(r.in.stats().overflows));
    }

    // 受け取り先を替えたら受け口に残っている音を捨てる
    {
        StampRig r(256, false);
        r.run(2.0);
        const auto beforeBlock = r.ol;
        r.in.discardBuffered();
        r.playing = false;
        r.run(0.03);
        float peak = 0.0f;
        for (const float v : r.ol)
            peak = std::max(peak, std::abs(v));
        check(peak == 0.0f, "捨てた後は前の音が鳴らない", fmt("%.3f", peak));
        r.playing = true;
        r.run(1.0);
        peak = 0.0f;
        for (const float v : r.ol)
            peak = std::max(peak, std::abs(v));
        check(peak > 0.0f, "捨てた後も受け取り続ける");
    }

    // 何も捨てていない止まりは数えない
    {
        StampRig r(256, false);
        r.run(5.0);
        r.playing = false;
        r.run(1.0);
        const auto before = r.in.stats().overflows;
        r.run(0.15, false);
        r.run(0.2);
        check(r.in.stats().overflows == before, "PC の音が鳴っていないときの止まりを、あふれとして数えない", std::to_string(r.in.stats().overflows - before));
    }

    // B6：受け口が音切れで増やした分だけ、PC の音も遅らせて声と揃えたままにする
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        r.prepare(48000.0, 256, 200, 200);
        r.settle(0.5);
        const auto before = r.engine->latencyInfo();
        r.engine->setInputLatencyExtra(480);
        r.settle(1.0);
        const auto after = r.engine->latencyInfo();
        r.engine->setInputLatencyExtra(0);
        r.settle(1.0);
        const auto back = r.engine->latencyInfo();
        check(after.li == before.li + 480 && after.d == before.d + 480 && after.extra == 480, "受け口の増えた分を遅れの見込みに入れて、PC の音も揃える", std::to_string(after.d - before.d));
        check(back.li == before.li && back.d == before.d, "受け口が戻ったら遅れの見込みも戻る");
    }

    // センドの VST を入れたとき、VST が素の声から移り終わるまで戻りを開かない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(1.0f);
        DelayChain pass(0, 1.0f, false);
        r.engine->setChainBeforeStart(Column::Aux, &pass);
        r.prepare(48000.0, 64, 200, 200);
        std::vector<float> m(64);
        double phase = 0.0;
        for (int b = 0; b < 200; ++b) {
            sine(m, phase, 0.25);
            r.step(m.data(), nullptr);
        }
        pass.setActive(true);
        float early = 0.0f, later = 0.0f;
        for (int b = 0; b < 200; ++b) {
            sine(m, phase, 0.25);
            r.step(m.data(), nullptr);
            const float peak = peakOf(r.engine->tap(ReverbReturn), 64);
            if (b * 64 < 480)
                early = std::max(early, peak);
            if (b * 64 > 1800)
                later = std::max(later, peak);
        }
        check(early < 0.0001f, "VST が移り終わるまでセンドの戻りを開かない", fmt("%.4f", early));
        check(later > 0.2f, "移り終わったらセンドの戻りが開く", fmt("%.3f", later));
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
        (void) r.engine->takeRetiredChain(Column::Aux);
    }

    // C16：センドの戻りが声より早くならない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.store(true);
        p.sendAmount[0][0].store(1.0f);
        DelayChain pass(0);
        r.engine->setChainBeforeStart(Column::Aux, &pass);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256, 0.0f);
        int first = -1, last = -1, at = 0;
        for (int b = 0; b < 400; ++b) {
            std::fill(m.begin(), m.end(), 0.0f);
            if (b == 300)
                m[10] = 0.1f;
            r.step(m.data(), nullptr);
            for (int k = 0; k < 256; ++k, ++at)
                if (b >= 300 && std::abs(r.engine->tap(MasterOut)[0][k]) > 0.005f) {
                    if (first < 0)
                        first = at;
                    last = at;
                }
        }
        check(first >= 0 && last - first <= 1, "ストリップのリミッターが ON でもセンドの戻りと声が揃う", std::to_string(last - first) + " サンプル");
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
        (void) r.engine->takeRetiredChain(Column::Aux);
    }

    // C17：センドの最後の VST を外しても、小さいバッファで素の声が鳴らない
    for (const int block : {32, 64, 128}) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(1.0f);
        DelayChain pass(0);
        DelayChain empty(0, 1.0f, false);   // 本体の VstChain は VST がなくても並びがある
        r.engine->setChainBeforeStart(Column::Aux, &pass);
        r.prepare(48000.0, block, 200, 200);
        std::vector<float> m(static_cast<size_t>(block));
        double phase = 0.0;
        const int blocks = 48000 / block;
        bool silent = false;
        float again = 0.0f;
        for (int b = 0; b < blocks; ++b) {
            sine(m, phase, 0.25);
            if (b == blocks / 2)
                r.engine->requestChainSwap(Column::Aux, &empty);
            r.step(m.data(), nullptr);
            if (b > blocks / 2) {
                const float peak = peakOf(r.engine->tap(ReverbReturn), block);
                if (peak < 1e-4f)
                    silent = true;
                else if (silent)
                    again = std::max(again, peak);
            }
        }
        check(silent && again < 0.0005f, "センドの最後の VST を外しても素の声が鳴らない", std::to_string(block) + fmt("：%.4f", again));
        (void) r.engine->takeRetiredChain(Column::Aux);
    }

    // B11：内蔵リバーブの高音の残りがレートで変わらない
    {
        const auto decayAt8k = [](double rate, float seconds) {
            VoiceReverb reverb;
            reverb.prepare(rate);
            const int n = 256;
            std::vector<float> l(static_cast<size_t>(n)), r(static_cast<size_t>(n)), wl(static_cast<size_t>(n)), wr(static_cast<size_t>(n));
            double phase = 0.0;
            const double inc = 2.0 * kPi * 8000.0 / rate;
            const int burst = static_cast<int>(0.2 * rate / n);
            const int quarter = static_cast<int>(0.1 * rate / n);
            std::vector<double> levels;
            for (int b = 0; b < burst + quarter * 10; ++b) {
                for (int i = 0; i < n; ++i) {
                    const float v = b < burst ? static_cast<float>(0.25 * std::sin(phase)) : 0.0f;
                    phase += inc;
                    l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = v;
                }
                std::fill(wl.begin(), wl.end(), 0.0f);
                std::fill(wr.begin(), wr.end(), 0.0f);
                reverb.process(l.data(), r.data(), wl.data(), wr.data(), n, seconds, 1.0f);
                double e = 0.0;
                for (int i = 0; i < n; ++i)
                    e += static_cast<double>(wl[static_cast<size_t>(i)]) * wl[static_cast<size_t>(i)];
                levels.push_back(e);
            }
            const auto level = [&](int from, int to) {
                double e = 0.0;
                for (int i = from; i < to; ++i)
                    e += levels[static_cast<size_t>(i)];
                return 10.0 * std::log10(e + 1e-30);
            };
            const int a = burst + quarter;
            const int d = burst + quarter * 4;
            const double drop = level(a, a + quarter) - level(d, d + quarter);
            return 60.0 * (3.0 * quarter * n / rate) / drop;
        };
        const double t48 = decayAt8k(48000.0, 1.5f);
        const double t96 = decayAt8k(96000.0, 1.5f);
        const double t192 = decayAt8k(192000.0, 1.5f);
        check(std::abs(t96 / t48 - 1.0) < 0.25 && std::abs(t192 / t48 - 1.0) < 0.25, "内蔵リバーブの 8 kHz の残りがレートで変わらない", fmt("48k %.2f 秒", t48) + fmt(" 96k %.2f 秒", t96) + fmt(" 192k %.2f 秒", t192));
    }
}

// 2026-11-08 の検査 2-4・2-11
void testAuditSmall()
{
    std::puts("小さい直し（2026-11-08 の検査）");
    {
        // 2-4：エキスパンダーの比率をちょうど 1 にしても、絞りが一度に戻らない。戻すと新しく始める
        ChannelStrip strip;
        strip.prepare(48000.0, 128);
        StripParams p;
        setNeutral(p);
        p.expanderRatio.store(2.1f);
        constexpr float kLevel = 0.0005f;   // −66 dBFS。エキスパンダーの閾値（−50 dB）より下
        std::vector<float> l(128), r(128);
        float* io[2] = {l.data(), r.data()};
        float prevGain = -1.0f, worstToOne = 0.0f, worstBack = 0.0f, low = 1.0f, firstBack = -1.0f;
        for (int b = 0; b < 1500; ++b) {
            if (b == 600)
                p.expanderRatio.store(1.0f);
            if (b == 1000)
                p.expanderRatio.store(2.1f);
            std::fill(l.begin(), l.end(), kLevel);
            std::fill(r.begin(), r.end(), kLevel);
            strip.process(io, 128, p);
            for (int i = 0; i < 128; ++i) {
                const float g = l[static_cast<size_t>(i)] / kLevel;
                if (b >= 590 && b < 1000 && prevGain >= 0.0f)
                    worstToOne = std::max(worstToOne, std::abs(g - prevGain));
                if (b >= 1000 && prevGain >= 0.0f)
                    worstBack = std::max(worstBack, std::abs(g - prevGain));
                if (b == 1000 && i == 0)
                    firstBack = g;
                if (b > 300 && b < 600)
                    low = std::min(low, g);
                prevGain = g;
            }
        }
        check(low < 0.5f && worstToOne < 0.01f, "エキスパンダーの比率を 1 にすると絞りをなめらかに戻す", fmt("絞り %.3f", low) + fmt("・1 サンプルの変化 最大 %.4f", worstToOne));
        check(firstBack > 0.99f && worstBack < 0.05f, "1 より上へ戻すと前の絞りから急に始めず、いつもの速さで絞る", fmt("戻した直後 %.3f", firstBack) + fmt("・1 サンプルの変化 最大 %.4f", worstBack));
    }
    {
        // 2-11：切り替えを待って絞っている間に古い音が尽きても、新しい曲の頭を先に読まない
        BgmPlayer player;
        player.prepare(48000.0);
        std::vector<float> oldL(48000, 0.5f), newL(48000, -0.7f);
        player.push(oldL.data(), oldL.data(), 48000);
        std::vector<float> ol(256), orr(256);
        for (int i = 0; i < 150; ++i)   // 0.8 秒流す。古い音は 0.2 秒（絞る 0.3 秒より短い）残る
            player.pull(ol.data(), orr.data(), 256, BgmPlayer::Playing);
        player.flush();
        player.push(newL.data(), newL.data(), 48000);
        float firstNew = 0.0f;
        for (int i = 0; i < 200 && firstNew == 0.0f; ++i) {
            player.pull(ol.data(), orr.data(), 256, BgmPlayer::Playing);
            for (float v : ol)
                if (v < -1e-4f) {
                    firstNew = v;
                    break;
                }
        }
        check(firstNew < 0.0f && firstNew > -0.01f, "切り替えでは新しい曲を頭から立ち上げる（先に頭を読まない）", fmt("新しい曲の最初の値 %.4f", firstNew));
    }
    {
        // 3-1：LUFS の測った時間は、レートを変えて開き直しても変わらない
        LoudnessMeter m;
        m.prepare(48000.0);
        std::vector<float> z(4800, 0.0f);
        for (int i = 0; i < 6000; ++i)
            m.process(z.data(), z.data(), 4800);
        m.prepare(96000.0);
        const double after96 = m.elapsedSeconds();
        m.prepare(44100.0);
        check(std::abs(after96 - 600.0) < 1e-6 && std::abs(m.elapsedSeconds() - 600.0) < 1e-6, "LUFS の測った時間はレートを変えて開き直しても変わらない", fmt("%.1f 秒", after96));
    }
    {
        // 3-5：数え直し（開き直し）で、音切れの知らせを延ばさない
        DropoutWarning w;
        w.update(0.0, 1);
        w.update(1.0, 2);
        const bool shown = w.update(2.0, 3);
        w.update(10.0, 0);   // 機材を開き直して数え直した
        check(shown && !w.update(62.5, 0), "数え直しで音切れの知らせを延ばさない（最後の音切れから 60 秒で消える）");
    }
}

// BGM のフェードイン・フェードアウト・クロスフェード（仕様書 2.104）
void testBgmFades()
{
    std::puts("BGM のフェードとクロスフェード（仕様書 2.104）");
    const double fs = 48000.0;
    const int block = 256;
    std::vector<float> l(block), r(block);
    // 何ブロックで 0.99 に上がるか・0 まで下がるか
    const auto run = [&](BgmPlayer& p, int want, int maxBlocks, const std::function<bool(float)>& done) {
        for (int b = 0; b < maxBlocks; ++b) {
            p.pull(l.data(), r.data(), block, want);
            if (done(std::abs(l[static_cast<size_t>(block - 1)])))
                return static_cast<double>((b + 1) * block) / fs;
        }
        return -1.0;
    };
    const auto filled = [&](BgmPlayer& p, float value, int seconds) {
        std::vector<float> x(static_cast<size_t>(fs) * static_cast<size_t>(seconds), value);
        p.push(x.data(), x.data(), static_cast<int>(x.size()));
    };
    {
        // 0 秒は今までどおり 0.3 秒の直線
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(0.0f, 0.0f, false);
        filled(p, 0.5f, 8);
        const double up = run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        const double down = run(p, BgmPlayer::Paused, 400, [](float v) { return v <= 0.0f; });
        check(std::abs(up - 0.3) < 0.01 && std::abs(down - 0.3) < 0.01, "0 秒は今までの 0.3 秒の絞り（ブツ切りにしない）", fmt("上げ %.3f 秒", up) + fmt("・下げ %.3f 秒", down));
    }
    {
        // 2 秒で上げて 4 秒で下げる
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(2.0f, 4.0f, false);
        filled(p, 0.5f, 8);
        const double up = run(p, BgmPlayer::Playing, 2000, [](float v) { return v >= 0.5f * 0.999f; });
        const double down = run(p, BgmPlayer::Paused, 2000, [](float v) { return v <= 0.0f; });
        check(std::abs(up - 2.0) < 0.01 && std::abs(down - 4.0) < 0.01, "フェードインとフェードアウトの秒数で上げ下げする", fmt("上げ %.3f 秒", up) + fmt("・下げ %.3f 秒", down));
        p.setFades(9.0f, -3.0f, false);
        filled(p, 0.5f, 8);
        const double up2 = run(p, BgmPlayer::Playing, 4000, [](float v) { return v >= 0.5f * 0.999f; });
        check(std::abs(up2 - 5.0) < 0.01, "5 秒より長い値は 5 秒に収める", fmt("%.3f 秒", up2));
    }
    {
        // 替えるとき（OFF）：前の曲をフェードアウトで下げてから、新しい曲をフェードインで上げる
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(1.0f, 2.0f, false);
        filled(p, 0.5f, 7);
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        p.flush();
        filled(p, -0.4f, 7);
        double lastOld = -1.0, firstNew = -1.0;
        int bothAtOnce = 0;
        for (int b = 0; b < 1200 && firstNew < 0.0; ++b) {
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
            bool hasOld = false, hasNew = false;
            for (const float v : l) {
                hasOld = hasOld || v > 1e-6f;
                hasNew = hasNew || v < -1e-6f;
            }
            if (hasOld)
                lastOld = static_cast<double>((b + 1) * block) / fs;
            if (hasNew)
                firstNew = static_cast<double>(b * block) / fs;
            bothAtOnce += hasOld && hasNew ? 1 : 0;
        }
        check(std::abs(lastOld - 2.0) < 0.02 && firstNew >= lastOld - 0.01 && bothAtOnce == 0, "OFF なら前の曲を 2 秒で下げ切ってから新しい曲を上げる（重ねない）",
              fmt("前の曲の最後 %.3f 秒", lastOld) + fmt("・新しい曲の始め %.3f 秒", firstNew));
    }
    {
        // クロスフェード：前の曲を下げながら新しい曲を頭から上げて重ねる
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(1.0f, 3.0f, true);
        std::vector<float> oldL(static_cast<size_t>(fs) * 7, 0.0f);
        for (size_t i = 0; i < oldL.size(); ++i)
            oldL[i] = 0.5f;
        p.push(oldL.data(), oldL.data(), static_cast<int>(oldL.size()));
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        // 用意を待つ間（loading）は下げない
        p.loading.store(true);
        p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
        const float held = l[static_cast<size_t>(block - 1)];
        p.flush();
        std::vector<float> newL(static_cast<size_t>(fs) * 7, 0.25f);
        p.push(newL.data(), newL.data(), static_cast<int>(newL.size()));
        p.loading.store(false);
        // 最初のブロック：前の曲 ≒ 0.5、新しい曲 ≒ 0。1 秒後：前の曲 0.5×(2/3)＋新しい曲 0.25×1。3 秒後：新しい曲だけ
        const auto at = [&](double seconds) {
            const int blocks = static_cast<int>(seconds * fs / block);
            float v = 0.0f;
            for (int b = 0; b < blocks; ++b) {
                p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
                v = l[static_cast<size_t>(block - 1)];
            }
            return v;
        };
        const float start = at(256.0 / fs);
        const float oneSecond = at(1.0 - 256.0 / fs);
        const bool crossing = p.crossingForTest();
        const float end = at(2.1);
        check(std::abs(held - 0.5f) < 1e-3f, "クロスフェードのときは、新しい曲の用意を待つ間も前の曲を下げない", fmt("%.3f", held));
        check(std::abs(start - 0.5f) < 0.01f, "替えた瞬間は前の曲のまま（新しい曲は 0 から）", fmt("%.3f", start));
        check(crossing && std::abs(oneSecond - (0.5f * 2.0f / 3.0f + 0.25f)) < 0.01f, "1 秒後は前の曲を 2/3 まで下げて、新しい曲は上がり切って重なる", fmt("%.3f", oneSecond));
        check(!p.crossingForTest() && std::abs(end - 0.25f) < 1e-4f, "3 秒で前の曲が消えて新しい曲だけになる", fmt("%.4f", end));
        check(p.underruns() == 0, "重ねている間に音が切れない");
    }
    {
        // 重ねている途中でまた替えたら、前の曲を短く消してから重ね直す
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(1.0f, 4.0f, true);
        filled(p, 0.5f, 6);
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        p.flush();
        filled(p, 0.25f, 6);
        for (int b = 0; b < 50; ++b)
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
        check(p.crossingForTest(), "試験の前提：重ねている");
        p.flush();
        filled(p, -0.3f, 6);
        double sawThird = -1.0;
        float worstJump = 0.0f, prev = l[static_cast<size_t>(block - 1)];
        for (int b = 0; b < 400 && sawThird < 0.0; ++b) {
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
            for (const float v : l) {
                worstJump = std::max(worstJump, std::abs(v - prev));
                prev = v;
            }
            if (p.crossingForTest() && l[static_cast<size_t>(block - 1)] < 0.24f)
                sawThird = static_cast<double>((b + 1) * block) / fs;
        }
        check(sawThird > 0.0 && sawThird < 0.2, "重ね直しは前の曲を 30 ms で消して、すぐ次の曲へ重ねる", fmt("%.3f 秒", sawThird));
        check(worstJump < 0.02f, "重ね直しで音が跳ねない", fmt("1 サンプルの変化 最大 %.4f", worstJump));
    }
    {
        // 重ねている間に止めたら、両方を下げ切って頭へ戻す頼みを出す
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(0.5f, 1.0f, true);
        filled(p, 0.5f, 6);
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        p.flush();
        filled(p, 0.25f, 6);
        for (int b = 0; b < 20; ++b)
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
        const double quiet = run(p, BgmPlayer::Stopped, 1000, [&](float) { return !p.crossingForTest() && std::abs(l[0]) < 1e-9f && std::abs(l[static_cast<size_t>(block - 1)]) < 1e-9f; });
        p.pull(l.data(), r.data(), block, BgmPlayer::Stopped);
        check(quiet > 0.0 && quiet < 1.05 && p.takeRewind(), "重ねている間に止めると 1 秒で両方が消えて、頭へ戻す頼みを出す", fmt("%.3f 秒", quiet));
    }
    {
        // 新しい曲の大きさを測る間（最大 3 秒）は前の曲を読み足せない。前の曲の残りが 5 秒のフェードアウトより短くなっても、
        // 途中で切らずに残りの長さで下げ切る（v1.00 の検査 1 回目。前は 2.7 秒の残りで 0.46 から 1 サンプルで 0 へ落ちた）
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(0.0f, 5.0f, true);
        filled(p, 0.5f, 6);   // 先読みの 6 秒
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        for (int b = 0; b < static_cast<int>(3.0 * fs / block); ++b)   // 測っている 3 秒は読み足さない
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
        p.flush();
        filled(p, 0.0f, 7);   // 新しい曲は無音にして、前の曲だけを見る
        float worstJump = 0.0f, prev = l[static_cast<size_t>(block - 1)];
        for (int b = 0; b < static_cast<int>(6.0 * fs / block); ++b) {
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
            for (const float v : l) {
                worstJump = std::max(worstJump, std::abs(v - prev));
                prev = v;
            }
        }
        check(worstJump < 0.001f && std::abs(prev) < 1e-6f && !p.crossingForTest(), "前の曲の残りがフェードアウトより短くても、途中で切らずに下げ切る",
              fmt("1 サンプルの変化 最大 %.4f", worstJump) + fmt("・最後 %.6f", prev));
    }
    {
        // クロスフェードなしで替えたときも同じ。印までの残りが 5 秒のフェードアウトより短ければ、残りの長さで下げ切る（v1.00 の検査 1 回目）
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(0.0f, 5.0f, false);
        filled(p, 0.5f, 3);
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        p.flush();
        filled(p, 0.0f, 7);
        float worstJump = 0.0f, prev = l[static_cast<size_t>(block - 1)];
        for (int b = 0; b < static_cast<int>(4.0 * fs / block); ++b) {
            p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
            for (const float v : l) {
                worstJump = std::max(worstJump, std::abs(v - prev));
                prev = v;
            }
        }
        check(worstJump < 0.001f && std::abs(prev) < 1e-6f, "クロスフェードなしで替えて残りが短くても、途中で切らずに下げ切る",
              fmt("1 サンプルの変化 最大 %.4f", worstJump) + fmt("・最後 %.6f", prev));
    }
    {
        // 止まっているときに替えたら、今までどおり（重ねない）
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(1.0f, 1.0f, true);
        filled(p, 0.5f, 3);
        p.flush();
        filled(p, 0.25f, 3);
        p.pull(l.data(), r.data(), block, BgmPlayer::Paused);
        check(!p.crossingForTest(), "止まっているときに替えても重ねない");
    }
    {
        // 前の曲を上書きしない：重ねている間は読み込みの側の空きに前の曲の分を入れない
        BgmPlayer p(BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity);
        p.prepare(fs);
        p.setFades(0.5f, 5.0f, true);
        filled(p, 0.5f, 6);
        run(p, BgmPlayer::Playing, 400, [](float v) { return v >= 0.5f * 0.999f; });
        p.flush();
        const int freeBefore = p.freeFrames();
        filled(p, 0.25f, 1);
        p.pull(l.data(), r.data(), block, BgmPlayer::Playing);
        check(p.crossingForTest() && p.freeFrames() <= freeBefore - static_cast<int>(fs) + 2 * block, "重ねている前の曲の音は空きに数えない（上書きしない）",
              std::to_string(freeBefore) + " -> " + std::to_string(p.freeFrames()));
    }
}

void testChannelStrip()
{
    std::puts("チャンネルストリップ（仕様書 5.9）");
    const double fs = 48000.0;
    {
        // OFF は 1 ビットも変えない
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        check(!p.on.load(), "最初は OFF");
        const auto in = sineWave(440.0, 0.5, 0.5, fs);
        check(runStrip(strip, p, in) == in, "OFF は音を 1 ビットも変えない");
    }
    {
        // OFF の間にゲインを下げて ON に戻しても、前のゲインで膨らまない（v0.34 の検査 1 回目。前は +13 dB ほど膨らんだ）
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        p.compGainDb.store(24.0f);
        const auto in = sineWave(1000.0, 0.01, 0.5, fs);
        runStrip(strip, p, in);
        p.on.store(false);
        runStrip(strip, p, in);
        p.compGainDb.store(0.0f);
        p.on.store(true);
        const auto out = runStrip(strip, p, sineWave(1000.0, 0.01, 0.2, fs));
        float peak = 0.0f;
        for (const float v : out)
            peak = std::max(peak, std::abs(v));
        check(peak < 0.0105f, "OFF の間に下げたゲインで ON に戻しても膨らまない", fmt("%.4f", peak));
        // 上げた形は今までどおり。ON に戻した直後から上げた値
        p.on.store(false);
        runStrip(strip, p, in);
        p.compGainDb.store(12.0f);
        p.on.store(true);
        const auto up = runStrip(strip, p, sineWave(1000.0, 0.01, 0.2, fs));
        float upPeak = 0.0f;
        for (size_t i = up.size() / 2; i < up.size(); ++i)
            upPeak = std::max(upPeak, std::abs(up[i]));
        check(std::abs(upPeak - 0.01f * 3.981f) < 0.001f, "OFF の間に上げたゲインは ON に戻すと効く", fmt("%.4f", upPeak));
    }
    {
        // OFF の間にディエッサーのしきい値を変えて ON に戻しても、前のしきい値から始めない（v0.34 の検査 2 回目）。
        // 新しく作って同じしきい値で始めたものと同じ音になる
        const auto hiss = sineWave(8000.0, 0.3, 0.3, fs);
        ChannelStrip used;
        used.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        runStrip(used, p, hiss);
        p.on.store(false);
        runStrip(used, p, hiss);
        p.deEssThresholdDb.store(-40.0f);
        p.on.store(true);
        const auto back = runStrip(used, p, hiss);
        ChannelStrip fresh;
        fresh.prepare(fs, 256);
        StripParams q;
        setNeutral(q);
        q.deEssThresholdDb.store(-40.0f);
        const auto first = runStrip(fresh, q, hiss);
        check(levelDb(first, first.size() / 2) < levelDb(hiss, hiss.size() / 2) - 3.0, "試験の前提：−40 dB でディエッサーが掛かる", fmt("%.2f dB", levelDb(first, first.size() / 2) - levelDb(hiss, hiss.size() / 2)));
        double biggest = 0.0;
        for (size_t i = 0; i < back.size(); ++i)
            biggest = std::max(biggest, static_cast<double>(std::abs(back[i] - first[i])));
        check(biggest < 0.01, "OFF の間に変えたディエッサーのしきい値は、ON に戻した瞬間から効く", fmt("%.4f", biggest));
    }
    {
        // つまみが全部効かない位置なら、遅延もなくそのまま通る
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        const auto in = sineWave(300.0, 0.25, 1.0, fs);
        const auto out = runStrip(strip, p, in);
        double biggest = 0.0;
        for (size_t i = 2000; i < in.size(); ++i)
            biggest = std::max(biggest, static_cast<double>(std::abs(out[i] - in[i])));
        check(biggest < 1e-6, "つまみが効かない位置なら遅延なくそのまま通る", fmt("%.8f", biggest));
    }
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        // ハイパス：18 dB/オクターブ
        ChannelStrip strip;
        strip.prepare(rate, 256);
        StripParams p;
        setNeutral(p);
        p.highPassHz.store(100.0f);
        const auto measure = [&](double hz) {
            const auto in = sineWave(hz, 0.25, 1.0, rate);
            const auto out = runStrip(strip, p, in);
            return levelDb(out, static_cast<size_t>(0.5 * rate)) - levelDb(in, static_cast<size_t>(0.5 * rate));
        };
        const double at100 = measure(100.0);
        const double at50 = measure(50.0);
        const double at25 = measure(25.0);
        const double at1k = measure(1000.0);
        check(std::abs(at100 + 3.0) < 0.2, fmt("ハイパス %.0f Hz：切る周波数で −3 dB", rate), fmt("%.2f dB", at100));
        check(std::abs((at25 - at50) + 18.0) < 1.0, fmt("ハイパス %.0f Hz：傾きが 18 dB/オクターブ", rate), fmt("%.2f dB", at25 - at50));
        check(std::abs(at1k) < 0.02, fmt("ハイパス %.0f Hz：上の帯域は変わらない", rate), fmt("%.3f dB", at1k));
    }
    {
        // エキスパンダー：−50 dB から下を下げる。Stream Expander と同じ。強さが比
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        p.expanderRatio.store(2.1f);
        const auto quiet = sineWave(1000.0, std::pow(10.0, -57.0 / 20.0) * std::sqrt(2.0), 1.0, fs);
        const double down = levelDb(runStrip(strip, p, quiet), 24000) - levelDb(quiet, 24000);
        check(std::abs(down + 7.7) < 0.3, "エキスパンダー：しきい値の 7 dB 下で 7.7 dB 下がる（比 2.1）", fmt("%.2f dB", down));
        const auto loud = sineWave(1000.0, 0.1, 1.0, fs);
        const double same = levelDb(runStrip(strip, p, loud), 24000) - levelDb(loud, 24000);
        check(std::abs(same) < 0.01, "エキスパンダー：大きい声は下げない", fmt("%.3f dB", same));
        const auto silence = sineWave(1000.0, 0.0001, 1.0, fs);
        const double floorDown = levelDb(runStrip(strip, p, silence), 24000) - levelDb(silence, 24000);
        check(std::abs(floorDown + 24.0) < 0.5, "エキスパンダー：下げるのは 24 dB まで", fmt("%.2f dB", floorDown));
        p.expanderRatio.store(1.0f);
        const double off = levelDb(runStrip(strip, p, quiet), 24000) - levelDb(quiet, 24000);
        check(std::abs(off) < 0.05, "エキスパンダー：強さ 1 なら何もしない", fmt("%.3f dB", off));
    }
    {
        // ディエッサー：s の音だけ下げる。Stream De-Esser と同じ。レンジは −12 dB 固定
        std::mt19937 rng(5);
        std::normal_distribution<double> dist(0.0, 0.1);
        std::vector<float> s(24000);
        double hp1 = 0.0, hp2 = 0.0, last1 = 0.0, last2 = 0.0;
        for (auto& v : s) {
            const double white = dist(rng);
            hp1 = 0.5 * (hp1 + white - last1);
            last1 = white;
            hp2 = 0.5 * (hp2 + hp1 - last2);
            last2 = hp1;
            v = static_cast<float>(hp2 * 3.0);
        }
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        p.deEssThresholdDb.store(-20.0f);
        const double cut = levelDb(runStrip(strip, p, s), 4800) - levelDb(s, 4800);
        check(cut < -2.0 && cut > -13.0, "ディエッサー：s の音を下げる", fmt("%.2f dB", cut));
        const auto vowel = sineWave(300.0, 0.3, 1.0, fs);
        const double vowelCut = levelDb(runStrip(strip, p, vowel), 24000) - levelDb(vowel, 24000);
        check(std::abs(vowelCut) < 0.05, "ディエッサー：母音は下げない", fmt("%.3f dB", vowelCut));
        p.deEssThresholdDb.store(-50.0f);
        const double deep = levelDb(runStrip(strip, p, s), 4800) - levelDb(s, 4800);
        // レンジ −12 dB は全帯域の分。高域だけはさらに下がる形（Stream De-Esser と同じ）なので、高域の雑音では −21 dB まで届く
        check(deep < cut && deep > -22.0, "ディエッサー：しきい値を下げると強く効く。高域でも −21 dB より深くならない", fmt("%.2f dB", deep));
    }
    {
        // 光学式コンプ
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        p.compReduction.store(50.0f);
        const auto tone = sineWave(1000.0, 0.316, 8.0, fs);
        const auto out = runStrip(strip, p, tone);
        const double down = levelDb(out, static_cast<size_t>(6.0 * fs)) - levelDb(tone, static_cast<size_t>(6.0 * fs));
        check(std::abs(down + 13.3) < 1.5, "コンプ：しきい値を 20 dB 超えて約 13 dB 下げる（比 3:1）", fmt("%.2f dB", down));
        p.compGainDb.store(6.0f);
        const double withGain = levelDb(runStrip(strip, p, tone), static_cast<size_t>(6.0 * fs)) - levelDb(tone, static_cast<size_t>(6.0 * fs));
        check(std::abs(withGain - (down + 6.0)) < 0.3, "ゲインで上がる", fmt("%.2f dB", withGain));
        p.compGainDb.store(0.0f);

        // 掛かり始めは急に切らず、約 10 ms で下がる
        ChannelStrip onset;
        onset.prepare(fs, 256);
        const auto first = runStrip(onset, p, sineWave(1000.0, 0.316, 0.2, fs));
        float early = 0.0f, later = 0.0f;
        for (size_t i = 0; i < 96; ++i)
            early = std::max(early, std::abs(first[i]));
        for (size_t i = 9000; i < 9600; ++i)
            later = std::max(later, std::abs(first[i]));
        check(early > later * 1.5f, "コンプ：掛かり始めは少し通す", fmt("%.3f", early) + " / " + fmt("%.3f", later));

        // 戻り方が音の長さで変わる
        const auto recovery = [&](double burstSeconds) {
            ChannelStrip s;
            s.prepare(fs, 256);
            auto in = sineWave(1000.0, 0.316, burstSeconds, fs);
            const auto burstEnd = in.size();
            in.resize(burstEnd + static_cast<size_t>(0.3 * fs), 0.0f);
            std::vector<float> l = in, r = in;
            float* io[2];
            double peak = 0.0, after = 0.0;
            for (size_t at = 0; at + 64 <= in.size(); at += 64) {
                io[0] = l.data() + at;
                io[1] = r.data() + at;
                s.process(io, 64, p);
                if (at + 64 <= burstEnd)
                    peak = s.comp().reductionDb();
                after = s.comp().reductionDb();
            }
            return std::make_pair(peak, after);
        };
        const auto shortBurst = recovery(0.15);
        const auto longBurst = recovery(6.0);
        check(shortBurst.second < 1.0, "コンプ：短い音のあとはすぐ戻る", fmt("%.2f dB", shortBurst.second));
        check(longBurst.second > longBurst.first * 0.25, "コンプ：長く掛かったあとはゆっくり戻る", fmt("%.2f dB", longBurst.second));
        check(longBurst.second < longBurst.first * 0.7, "コンプ：長く掛かったあとも半分は速く戻る", fmt("%.2f / %.2f dB", longBurst.second, longBurst.first));
    }
    {
        // 部分ごとの「使う」（v0.25）。外した部分は、効かない位置にしたのと同じ音になる
        const auto strong = [](StripParams& p) {
            p.on.store(true);
            p.highPassHz.store(120.0f);
            p.expanderRatio.store(4.0f);
            p.compReduction.store(50.0f);
            p.compGainDb.store(6.0f);
            p.deEssThresholdDb.store(-40.0f);
        };
        std::mt19937 rng(9);
        std::normal_distribution<double> dist(0.0, 0.05);
        auto voice = sineWave(180.0, 0.2, 1.0, fs);
        for (size_t i = 0; i < voice.size(); ++i)
            voice[i] += static_cast<float>(dist(rng)) * (i % 9600 < 4800 ? 1.0f : 0.02f);   // 大きい所と小さい所を交互に
        const auto render = [&](const std::function<void(StripParams&)>& setUp) {
            ChannelStrip strip;
            strip.prepare(fs, 256);
            StripParams p;
            strong(p);
            setUp(p);
            return runStrip(strip, p, voice);
        };
        const auto same = [](const std::vector<float>& a, const std::vector<float>& b) {
            double biggest = 0.0;
            for (size_t i = 0; i < a.size(); ++i)
                biggest = std::max(biggest, static_cast<double>(std::abs(a[i] - b[i])));
            return biggest;
        };
        check(render([](StripParams& p) { p.highPassOn.store(false); }) == render([](StripParams& p) { p.highPassHz.store(0.0f); }), "ハイパスを外すと 0 Hz と同じ音（1 ビットも違わない）");
        check(render([](StripParams& p) { p.expanderOn.store(false); }) == render([](StripParams& p) { p.expanderRatio.store(1.0f); }), "エキスパンダーを外すと 1:1 と同じ音");
        check(render([](StripParams& p) { p.compOn.store(false); }) == render([](StripParams& p) { p.compReduction.store(0.0f); }), "コンプレッサーを外すと 0 と同じ音（ゲインは残る）");
        check(render([](StripParams& p) { p.gainOn.store(false); }) == render([](StripParams& p) { p.compGainDb.store(0.0f); }), "ゲインを外すと 0 dB と同じ音（コンプは残る）");
        // ディエッサーは 0 dB でも大きな雑音にわずかに効くので、外したらしきい値で音が変わらないことで確かめる
        const auto deEssOff = render([](StripParams& p) { p.deEssOn.store(false); });
        check(deEssOff == render([](StripParams& p) {
            p.deEssOn.store(false);
            p.deEssThresholdDb.store(-10.0f);
        }), "ディエッサーを外すと、しきい値をどこにしても同じ音（計算しない）");
        const double deEss = same(deEssOff, render([](StripParams& p) { p.deEssThresholdDb.store(0.0f); }));
        check(deEss < 1e-3, "ディエッサーを外すと 0 dB の位置とほぼ同じ音", fmt("%.6f", deEss));
        const auto allOff = render([](StripParams& p) {
            p.highPassOn.store(false);
            p.expanderOn.store(false);
            p.compOn.store(false);
            p.gainOn.store(false);
            p.deEssOn.store(false);
        });
        check(allOff == voice, "5 つ全部外すと音を 1 ビットも変えない");
        check(render([](StripParams&) {}) != voice, "試験の前提：全部使うと音が変わる");
    }
    {
        // 鳴らしながら部分を入れたり外したりしてもクリックが出ない
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        p.on.store(true);
        p.highPassHz.store(150.0f);
        p.expanderRatio.store(4.0f);
        p.compReduction.store(60.0f);
        p.compGainDb.store(12.0f);
        p.deEssThresholdDb.store(-50.0f);
        const auto in = sineWave(220.0, 0.2, 2.0, fs);
        std::vector<float> l = in, r = in;
        float* io[2];
        std::atomic<bool>* parts[] = {&p.highPassOn, &p.expanderOn, &p.compOn, &p.gainOn, &p.deEssOn};
        int toggles = 0;
        for (size_t at = 0; at + 64 <= in.size(); at += 64) {
            if (at > 4800 && (at / 64) % 37 == 0) {
                auto* part = parts[toggles % 5];
                part->store(!part->load());
                ++toggles;
            }
            io[0] = l.data() + at;
            io[1] = r.data() + at;
            strip.process(io, 64, p);
        }
        float biggest = 0.0f;
        for (size_t i = 4801; i + 64 < in.size(); ++i)
            biggest = std::max(biggest, std::abs(l[i] - l[i - 1]));
        // 220 Hz・ゲイン 12 dB の正弦の、隣どうしの差は最大 0.8 × 2π × 220 / 48000 ≒ 0.023
        check(toggles > 30 && biggest < 0.05f, "部分を入れたり外したりしてもクリックが出ない", fmt("%.0f 回・%.4f", static_cast<double>(toggles), static_cast<double>(biggest)));
    }
    {
        // コンプレッサーを外すと、遅い戻り（3 秒）を待たずに 10 ms で下げるのをやめる
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        setNeutral(p);
        p.compReduction.store(50.0f);
        const auto tone = sineWave(1000.0, 0.316, 6.0, fs);
        std::vector<float> l = tone, r = tone;
        float* io[2];
        const size_t switchAt = static_cast<size_t>(5.0 * fs);
        for (size_t at = 0; at + 64 <= tone.size(); at += 64) {
            if (at == switchAt)
                p.compOn.store(false);
            io[0] = l.data() + at;
            io[1] = r.data() + at;
            strip.process(io, 64, p);
        }
        const double before = levelDb(std::vector<float>(l.begin() + static_cast<long>(switchAt - 4800), l.begin() + static_cast<long>(switchAt)), 0) - levelDb(tone, 0);
        const double after = levelDb(std::vector<float>(l.begin() + static_cast<long>(switchAt + 960), l.begin() + static_cast<long>(switchAt + 4800)), 0) - levelDb(tone, 0);
        check(before < -10.0 && std::abs(after) < 0.05, "コンプレッサーを外すと 20 ms 後には元の大きさ", fmt("%.2f → %.3f dB", before, after));
    }
    {
        // ON/OFF でクリックが出ない
        ChannelStrip strip;
        strip.prepare(fs, 256);
        StripParams p;
        p.highPassHz.store(150.0f);
        p.compReduction.store(40.0f);
        p.compGainDb.store(6.0f);
        const auto in = sineWave(220.0, 0.2, 1.0, fs);
        std::vector<float> l = in, r = in;
        float* io[2];
        for (size_t at = 0; at + 64 <= in.size(); at += 64) {
            p.on.store(at >= 12000 && at < 36000);
            io[0] = l.data() + at;
            io[1] = r.data() + at;
            strip.process(io, 64, p);
        }
        float biggest = 0.0f;
        for (size_t i = 1; i + 64 < in.size(); ++i)
            biggest = std::max(biggest, std::abs(l[i] - l[i - 1]));
        check(biggest < 0.08f, "ON/OFF でクリックが出ない", fmt("%.4f", biggest));
    }
    {
        // 音の中心の経路：ゲインが VST 前のモニターと配信へ効く
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        auto& fx = p.stripFx[stripFxOfVoice(0)];
        setNeutral(fx);
        fx.compGainDb.store(6.0f);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.1f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        check(std::abs(r.engine->tap(VoicePre)[0][0] - 0.1995f) < 0.002f, "ストリップは VST 前のモニターにも効く", fmt("%.4f", r.engine->tap(VoicePre)[0][0]));
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.1995f) < 0.002f, "配信にも効く", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        check(r.engine->latencyInfo().v == 0, "遅延は増えない");
    }
}

// 1 段ごとに決まった値を足す VST の代わり。足し算とゲインは順番で結果が変わるので、内蔵フィルタの位置が分かる
class StagedChain final : public AudioChain {
public:
    StagedChain(int stages, float add, int at) : stages_(stages), add_(add), at_(at) {}
    void process(float* const* io, int n) override
    {
        for (int s = 0; s < stages_; ++s)
            addTo(io, n);
    }
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return true; }
    int insertAt() const override { return at_; }
    void processWith(float* const* io, int n, ChainInsert* insert) override
    {
        for (int s = 0; s < stages_; ++s) {
            if (insert != nullptr && s == at_)
                insert->run(io, n);
            addTo(io, n);
        }
        if (insert != nullptr && at_ >= stages_)
            insert->run(io, n);
    }

private:
    void addTo(float* const* io, int n) const
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
                io[c][i] += add_;
    }

    int stages_;
    float add_;
    int at_;
};

// 内蔵フィルタを VST の前・間・後に置く（仕様書 2.19）
void testFilterPosition()
{
    std::puts("\n内蔵フィルタの位置（仕様書 2.19）");
    const float g = std::pow(10.0f, 6.0f / 20.0f);   // ゲイン +6 dB
    // VST の代わりは 2 段で、それぞれ 0.05 を足す。入力は 0.1
    const float expected[3] = {0.1f * g + 0.1f, (0.1f + 0.05f) * g + 0.05f, (0.1f + 0.1f) * g};
    const char* names[3] = {"VST の前", "VST の間", "VST の後"};
    for (int at = 0; at <= 2; ++at) {
        StagedChain chain(2, 0.05f, at);
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        auto& fx = p.stripFx[stripFxOfVoice(0)];
        setNeutral(fx);
        fx.compGainDb.store(6.0f);
        r.engine->setChainBeforeStart(Column::Voice, &chain);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.1f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        const float out = r.engine->tap(MasterOut)[0][100];
        const float pre = r.engine->tap(VoicePre)[0][0];
        const float post = r.engine->tap(VoicePost)[0][0];
        check(std::abs(out - expected[at]) < 0.002f, std::string(names[at]) + "に置くとその順で掛かる", fmt("%.4f（期待 %.4f）", out, expected[at]));
        check(std::abs(pre - (at == 0 ? 0.1f * g : 0.1f)) < 0.002f, std::string(names[at]) + "：VST 前のモニターに効くのは前に置いたときだけ", fmt("%.4f", pre, 0.0));
        check(std::abs(post - expected[at]) < 0.002f, std::string(names[at]) + "：VST 後のモニターは全部の後", fmt("%.4f", post, 0.0));
        check(r.engine->latencyInfo().v == 0, std::string(names[at]) + "：遅延は増えない");
    }
    {
        // 内蔵フィルタが OFF なら、どこに置いても 1 サンプルも変えない
        StagedChain chain(2, 0.05f, 1);
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.stripFx[stripFxOfVoice(0)].on.store(false);
        r.engine->setChainBeforeStart(Column::Voice, &chain);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.1f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100] - (0.1f + 0.05f + 0.05f)) < 1.0e-6f, "OFF なら間に置いても音を変えない", fmt("%.6f", r.engine->tap(MasterOut)[0][100], 0.0));
    }
}

// --- 足した列（仕様書 5.10）--------------------------------------------------------------
// 列の内蔵リミッターと内蔵リバーブの ON/OFF（仕様書 5.11・5.12）
void testStripLimiter()
{
    std::puts("トラックの内蔵リミッター（仕様書 5.12）");
    const auto setup = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        for (auto& strip : p.sendAmount)
            for (auto& s : strip)
                s.store(0.0f);
        r.prepare(48000.0, 128, 200, 200);
    };
    const auto sine = [](int at, float amp) { return amp * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 997.0 * at / 48000.0)); };
    {
        // OFF なら計算せず、遅れもなく、音は 1 サンプルも変わらない
        Rig a, b;
        setup(a);
        setup(b);
        check(a.engine->latencyInfo().v == 0, "OFF なら遅れがない", std::to_string(a.engine->latencyInfo().v));
        std::vector<float> m(128);
        bool same = true;
        for (int i = 0; i < 100; ++i) {
            for (int k = 0; k < 128; ++k)
                m[static_cast<size_t>(k)] = sine(i * 128 + k, 1.5f);
            a.step(m.data(), nullptr);
            b.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k)
                same = same && a.engine->tap(MasterOut)[0][k] == b.engine->tap(MasterOut)[0][k];
        }
        check(same, "OFF の音は変わらない");
    }
    {
        // ON にすると上限で止まる。遅れの分だけ V が増える
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.stripFx[stripFxOfVoice(0)].limiterOn.store(true);
        std::vector<float> m(128);
        const auto block = [&](int i, float amp) {
            for (int k = 0; k < 128; ++k)
                m[static_cast<size_t>(k)] = sine(i * 128 + k, amp);
            r.step(m.data(), nullptr);
        };
        for (int i = 0; i < 40; ++i)
            block(i, 0.1f);
        check(r.engine->latencyInfo().v == r.engine->limiter().latencySamples(), "ON のトラックの分だけ V が増える", std::to_string(r.engine->latencyInfo().v));
        float peak = 0.0f;
        for (int i = 40; i < 400; ++i) {
            block(i, 2.0f);
            if (i > 60)
                for (int k = 0; k < 128; ++k)
                    peak = std::max(peak, std::abs(r.engine->tap(MasterOut)[0][k]));
        }
        check(peak > 0.7f && peak <= 0.8914f, "声のトラックで −1 dB に収まる", fmt("%.4f", peak));
        // ヘッドホンの①には掛からない
        p.monitorOn[VoicePre].store(true);
        for (int i = 400; i < 460; ++i)
            block(i, 0.5f);
        check(std::abs(r.engine->tap(VoicePre)[0][0] - m[0]) < 1e-6f, "モニターの①は通らない");
        // 切ると遅れがなくなって、音の位置も戻る
        p.stripFx[stripFxOfVoice(0)].limiterOn.store(false);
        for (int i = 460; i < 560; ++i)
            block(i, 0.1f);
        check(r.engine->latencyInfo().v == 0, "切ると遅れがなくなる", std::to_string(r.engine->latencyInfo().v));
    }
    {
        // 切り替えで音が跳ねない
        Rig r;
        setup(r);
        auto& fx = r.engine->params.stripFx[stripFxOfVoice(0)];
        std::vector<float> m(128);
        float previous = 0.0f, jump = 0.0f;
        for (int i = 0; i < 600; ++i) {
            if (i == 200)
                fx.limiterOn.store(true);
            if (i == 400)
                fx.limiterOn.store(false);
            for (int k = 0; k < 128; ++k)
                m[static_cast<size_t>(k)] = sine(i * 128 + k, 0.25f);
            r.step(m.data(), nullptr);
            const float* out = r.engine->tap(MasterOut)[0];
            for (int k = 0; k < 128; ++k) {
                if (i > 100)
                    jump = std::max(jump, std::abs(out[k] - previous));
                previous = out[k];
            }
        }
        check(jump < 0.08f, "切り替えで音が跳ねない", fmt("%.4f", jump));
    }
    {
        // ASIO の入力の列も、声と揃ったまま ON/OFF できる
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.slotKind[0].store(SlotInput);
        r.prepare(48000.0, 128, 200, 200);
        p.stripFx[stripFxOfSlot(0)].limiterOn.store(true);
        std::vector<float> m(128, 0.0f);
        const auto clearInput = [&] {
            std::fill_n(r.engine->slotInputBuffer(0)[0], 128, 0.0f);
            std::fill_n(r.engine->slotInputBuffer(0)[1], 128, 0.0f);
        };
        for (int i = 0; i < 100; ++i) {
            clearInput();
            r.step(m.data(), nullptr);
        }
        check(r.engine->latencyInfo().v == r.engine->limiter().latencySamples(), "入力のトラックの分も V に入る", std::to_string(r.engine->latencyInfo().v));
        clearInput();
        m[5] = 0.25f;
        r.engine->slotInputBuffer(0)[0][5] = 0.25f;
        r.engine->slotInputBuffer(0)[1][5] = 0.25f;
        long long pos = 0, at = -1;
        for (int i = 0; i < 20; ++i) {
            r.step(m.data(), nullptr);
            std::fill(m.begin(), m.end(), 0.0f);
            clearInput();
            const float* out = r.engine->tap(MasterOut)[0];
            for (int k = 0; k < 128; ++k, ++pos)
                if (at < 0 && out[k] > 0.4f)
                    at = pos;
        }
        check(at >= 0, "声と入力のトラックが同じ位置で重なる（0.5 が 1 か所に出る）", std::to_string(at));
    }
    {
        // 内蔵リバーブの OFF：バーの値は残して、残響を止める
        Rig r;
        setup(r);
        auto& fx = r.engine->params.stripFx[stripFxOfVoice(0)];
        fx.reverbAmount.store(1.0f);
        fx.reverbOn.store(false);
        std::vector<float> m(128, 0.1f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(!r.engine->reverb(stripFxOfVoice(0)).running(), "OFF なら計算しない");
        fx.reverbOn.store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->reverb(stripFxOfVoice(0)).running(), "ON で計算する");
        // 2.143 から OFF の後も余韻は消えるまで鳴る（長さ 1.5 秒なら 4 秒ほど）。前は 40 ブロックで止まるのを見ていた
        fx.reverbOn.store(false);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        const bool ringing = r.engine->reverb(stripFxOfVoice(0)).running();
        for (int i = 0; i < 375 * 6; ++i)
            r.step(m.data(), nullptr);
        check(ringing && !r.engine->reverb(stripFxOfVoice(0)).running() && fx.reverbAmount.load() == 1.0f, "OFF にすると余韻が消えてから止まって、バーの値は残る（2.143）");
    }
}

// 仕様書レビューで直したところ（2026-11-05）
void testReviewFixes()
{
    std::puts("仕様書レビューで直したところ");
    const auto setup = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        for (auto& strip : p.sendAmount)
            for (auto& s : strip)
                s.store(0.0f);
    };
    const auto peak = [](const float* x, int n) {
        float v = 0.0f;
        for (int i = 0; i < n; ++i)
            v = std::max(v, std::abs(x[i]));
        return v;
    };
    {
        // R01：ASIO の入力の列はセンドへ入る（Windows の再生先の列は 2.80 でやめた）
        DelayChain pass(0);
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.slotKind[1].store(SlotInput);
        p.inputSendAmount[1][0].store(1.0f);
        p.extraActive.store(true);
        p.extraVoiceOnly.store(true);
        r.engine->setChainBeforeStart(sendColumn(0), &pass);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.0f);
        for (int i = 0; i < 200; ++i) {
            std::fill_n(r.engine->slotInputBuffer(1)[0], 128, 0.25f);
            std::fill_n(r.engine->slotInputBuffer(1)[1], 128, 0.25f);
            r.step(m.data(), nullptr);
        }
        for (int i = 0; i < 200; ++i) {
            std::fill_n(r.engine->slotInputBuffer(1)[0], 128, 0.25f);
            std::fill_n(r.engine->slotInputBuffer(1)[1], 128, 0.25f);
            r.step(m.data(), nullptr);
        }
        check(peak(r.engine->tap(sendReturnPoint(0))[0], 128) > 0.2f, "ASIO の入力はセンドへ入る");
    }
    {
        // R02：送る量を下げた直後に配信ミュートしても、センドの余韻を戻さない
        DelayChain tail(4800);
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        r.engine->setChainBeforeStart(sendColumn(0), &tail);
        r.prepare(48000.0, 128, 200, 200);
        p.sendAmount[0][0].store(1.0f);
        std::vector<float> m(128, 0.25f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        std::fill(m.begin(), m.end(), 0.0f);
        p.sendAmount[0][0].store(0.0f);
        r.step(m.data(), nullptr);
        p.voiceMutes[0].store(true);
        for (int i = 0; i < 8; ++i)
            r.step(m.data(), nullptr);
        // 押す前の声は揃える遅延（センドに揃える分・2.81）の分だけ遅れて出きる。センドの余韻は戻さないので、声の 0.25 だけ（余韻が戻ると 0.5）
        check(std::abs(peak(r.engine->tap(MasterOut)[0], 128) - 0.25f) < 0.01f, "送る量を下げた後の余韻も配信ミュートで止まる（押す前の声だけが出きる）", fmt("%.5f", peak(r.engine->tap(MasterOut)[0], 128)));
        for (int i = 0; i < 45; ++i)
            r.step(m.data(), nullptr);
        check(peak(r.engine->tap(MasterOut)[0], 128) == 0.0f, "押す前の声が出きった後は無音", fmt("%.5f", peak(r.engine->tap(MasterOut)[0], 128)));
        p.voiceMutes[0].store(false);
        // 長い時間が経てば、そのセンドはもう関係ない
        for (int i = 0; i < static_cast<int>(11.0 * 48000.0 / 128.0); ++i)
            r.step(m.data(), nullptr);
        p.voiceMutes[0].store(true);
        for (int i = 0; i < 8; ++i)
            r.step(m.data(), nullptr);
        check(r.engine->returnBlockedForTest(0) == false, "10 秒より前に送った音では止めない");
    }
    {
        // R28：どの入口から壊れた値が来ても、ほかの音と OBS へ広げない。残響の中身も壊れない
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.monitorOn[VoicePre].store(true);
        p.slotKind[1].store(SlotInput);
        p.stripFx[stripFxOfVoice(0)].on.store(true);
        p.stripFx[stripFxOfVoice(0)].reverbAmount.store(1.0f);
        p.stripFx[stripFxOfSlot(1)].reverbAmount.store(1.0f);
        r.prepare(48000.0, 128, 200, 200);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        std::vector<float> m(128, 0.1f), oke(128, 0.1f);
        for (int i = 0; i < 50; ++i) {
            std::fill_n(r.engine->slotInputBuffer(1)[0], 128, 0.1f);
            std::fill_n(r.engine->slotInputBuffer(1)[1], 128, 0.1f);
            r.step(m.data(), oke.data());
        }
        bool finite = true;
        float biggest = 0.0f;
        const auto look = [&] {
            const float* const* out = r.engine->tap(MasterOut);
            for (int k = 0; k < 128; ++k) {
                finite = finite && std::isfinite(out[0][k]) && std::isfinite(out[1][k]) && std::isfinite(r.outL[static_cast<size_t>(k)]) && std::isfinite(r.outR[static_cast<size_t>(k)]);
                biggest = std::max(biggest, std::abs(out[0][k]));
            }
        };
        for (int i = 0; i < 50; ++i) {
            m[5] = nan;
            m[6] = inf;
            m[7] = -inf;
            m[8] = 1e30f;
            oke[9] = nan;
            oke[10] = 1e30f;
            std::fill_n(r.engine->slotInputBuffer(1)[0], 128, 0.1f);
            std::fill_n(r.engine->slotInputBuffer(1)[1], 128, 0.1f);
            r.engine->slotInputBuffer(1)[0][11] = nan;
            r.engine->slotInputBuffer(1)[1][12] = inf;
            r.step(m.data(), oke.data());
            look();
        }
        check(finite, "壊れた値を入れても出口は有限のまま");
        check(biggest < 1000.0f, "極端な値も大きく広がらない", fmt("%.1f", biggest));
        std::fill(m.begin(), m.end(), 0.1f);
        std::fill(oke.begin(), oke.end(), 0.1f);
        for (int i = 0; i < 400; ++i) {
            std::fill_n(r.engine->slotInputBuffer(1)[0], 128, 0.1f);
            std::fill_n(r.engine->slotInputBuffer(1)[1], 128, 0.1f);
            r.step(m.data(), oke.data());
            look();
        }
        check(finite && r.engine->reverb(stripFxOfVoice(0)).running(), "壊れた値が止まると普通に戻る。残響の中身も壊れない");
        check(peak(r.engine->tap(MasterOut)[0], 128) > 0.05f, "音が戻っている", fmt("%.3f", peak(r.engine->tap(MasterOut)[0], 128)));
    }
    {
        float x[6] = {0.5f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 100.0f, -100.0f};
        keepFinite(x, 6);
        check(x[0] == 0.5f && x[1] == 0.0f && x[2] == 0.0f && x[3] == 0.0f && x[4] == 16.0f && x[5] == -16.0f, "普通の音は変えない。NaN と Inf は 0。大きすぎる値は +24 dB で止める");
    }
}

// ジュークボックスの経路とポン出しの内蔵 EQ（仕様書 5.7・5.10）
void testJukeboxPath()
{
    std::puts("ジュークボックスの経路（仕様書 5.7）");
    const auto setup = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.headphones.store(1.0f);
        p.bgmGain.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        for (auto& strip : p.sendAmount)
            for (auto& s : strip)
                s.store(0.0f);
        r.prepare(48000.0, 128, 200, 200);
    };
    const auto tone = [](double hz) {
        std::vector<float> x(static_cast<size_t>(BgmPlayer::kCapacity) / 2);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = 0.25f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * hz * static_cast<double>(i) / 48000.0));
        return x;
    };
    const auto rms = [](const float* x, int n) {
        double e = 0.0;
        for (int i = 0; i < n; ++i)
            e += static_cast<double>(x[i]) * x[i];
        return std::sqrt(e / n);
    };
    // 曲を入れて流し、落ち着いたところの大きさを読む
    const auto levelOf = [&](Rig& r, const std::vector<float>& x) {
        auto& bgm = r.engine->bgm();
        bgm.hasAudio.store(true);
        bgm.push(x.data(), x.data(), static_cast<int>(x.size()));
        r.engine->params.bgmTransport.store(BgmPlayer::Playing);
        for (int i = 0; i < 300; ++i)
            r.step(nullptr, nullptr);
        double level = 0.0;
        for (int i = 0; i < 40; ++i) {
            r.step(nullptr, nullptr);
            level += rms(r.engine->tap(BgmOut)[0], 128);
        }
        return level / 40.0;
    };
    {
        // 内蔵 EQ：1500 Hz を −5 dB。PC の音と同じ
        const auto x = tone(1500.0);
        Rig off, on;
        setup(off);
        setup(on);
        on.engine->params.bgmEqOn.store(true);
        const double a = levelOf(off, x);
        const double b = levelOf(on, x);
        check(std::abs(20.0 * std::log10(b / a) + 5.0) < 0.1, "ジュークボックスの内蔵 EQ で 1500 Hz が −5 dB", fmt("%.2f dB", 20.0 * std::log10(b / a)));
        const auto low = tone(100.0);
        Rig off2, on2;
        setup(off2);
        setup(on2);
        on2.engine->params.bgmEqOn.store(true);
        const double c = levelOf(off2, low);
        const double d = levelOf(on2, low);
        check(std::abs(20.0 * std::log10(d / c)) < 0.3, "低い音はほとんど変わらない", fmt("%.2f dB", 20.0 * std::log10(d / c)));
    }
    {
        // ミュートは配信だけから消す。ヘッドホンには聞こえたまま。メーターは配信へ行く音なので止まる（仕様書 2.116）
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.monitorOn[BgmOut].store(true);
        const auto x = tone(440.0);
        const double level = levelOf(r, x);
        check(level > 0.1, "流れている", fmt("%.3f", level));
        check(rms(r.outL.data(), 128) > 0.1, "ヘッドホンで聞こえる");
        check(rms(r.engine->tap(MasterOut)[0], 128) > 0.1, "配信へ出る");
        r.engine->meterBgmL.readAndReset();
        r.step(nullptr, nullptr);
        check(r.engine->meterBgmL.readAndReset() > 0.1f, "メーターへ届く");
        const double phonesBefore = rms(r.outL.data(), 128);
        p.bgmMute.store(true);
        for (int i = 0; i < 20; ++i)
            r.step(nullptr, nullptr);
        r.engine->meterBgmL.readAndReset();
        r.step(nullptr, nullptr);
        check(rms(r.engine->tap(MasterOut)[0], 128) == 0.0 && r.engine->meterBgmL.readAndReset() == 0.0f, "ミュートで配信とメーターから消える");
        check(std::abs(rms(r.outL.data(), 128) - phonesBefore) < 0.02 && rms(r.engine->tap(BgmOut)[0], 128) > 0.1, "ミュートの間もヘッドホンには聞こえる（モニターの BGM の行）",
              fmt("%.3f / %.3f", rms(r.outL.data(), 128), phonesBefore));
        p.monitorOn[MasterOut].store(true);
        p.monitorOn[BgmOut].store(false);
        for (int i = 0; i < 20; ++i)
            r.step(nullptr, nullptr);
        check(rms(r.outL.data(), 128) == 0.0, "モニターの ⑥（配信の音）だけで聞いていれば消える");
        p.monitorOn[BgmOut].store(true);
        p.monitorOn[MasterOut].store(false);
        p.bgmMute.store(false);
        for (int i = 0; i < 20; ++i)
            r.step(nullptr, nullptr);
        check(rms(r.outL.data(), 128) > 0.1 && rms(r.engine->tap(MasterOut)[0], 128) > 0.1, "解除すると配信にも戻る");
    }
    {
        // ジュークボックスの列そのものは音を持たない。「声だけ」の経路には入らない
        Rig r;
        auto& p = r.engine->params;
        p.slotKind[2].store(SlotJukebox);
        p.extraActive.store(true);
        p.extraVoiceOnly.store(true);
        setup(r);
        const auto x = tone(440.0);
        const double level = levelOf(r, x);
        check(level > 0.1, "トラックがあっても BGM の経路で流れる", fmt("%.3f", level));
        check(rms(r.engine->tap(sendReturnPoint(2))[0], 128) == 0.0, "トラックの番号の行には音がない");
        check(rms(r.engine->extraOutput()[0], 128) == 0.0, "「声だけ」には入らない");
    }
    {
        // ポン出しの内蔵 EQ。VST は通らない
        const auto pad = [&](bool eq, bool chain, double hz) {
            DelayChain silent(0, 0.0f);
            Rig r;
            setup(r);
            auto& p = r.engine->params;
            p.slotKind[2].store(SlotPad);
            p.slotEqOn[2].store(eq);
            if (chain)
                r.engine->setChainBeforeStart(sendColumn(2), &silent);
            r.prepare(48000.0, 128, 200, 200);
            PadSound sound;
            const auto x = tone(hz);
            sound.left.assign(x.begin(), x.begin() + 96000);
            sound.right = sound.left;
            r.engine->pads(2).setSound(0, &sound);
            for (int i = 0; i < 40; ++i)
                r.step(nullptr, nullptr);
            r.engine->pads(2).trigger(0);
            for (int i = 0; i < 100; ++i)
                r.step(nullptr, nullptr);
            const double level = rms(r.engine->tap(MasterOut)[0], 128);
            r.engine->pads(2).setSound(0, nullptr);
            r.step(nullptr, nullptr);
            return level;
        };
        const double off = pad(false, false, 1500.0);
        const double on = pad(true, false, 1500.0);
        check(std::abs(20.0 * std::log10(on / off) + 5.0) < 0.1, "ポン出しの内蔵 EQ で 1500 Hz が −5 dB", fmt("%.2f dB", 20.0 * std::log10(on / off)));
        check(std::abs(pad(false, true, 1500.0) - off) < 1e-6, "ポン出しは VST を通らない");
    }
}

// 内蔵リバーブ（仕様書 5.11）
// 残響の帯域ごとの長さ（Schroeder の積分で −5〜−25 dB の傾きから 60 dB を求める）
double reverbDecaySeconds(const std::vector<float>& ir, double f, double fs)
{
    const double w = 2.0 * kPi * f / fs, al = std::sin(w) / (2.0 * 1.4), a0 = 1.0 + al;
    const double b0 = al / a0, b2 = -al / a0, a1 = -2.0 * std::cos(w) / a0, a2 = (1.0 - al) / a0;
    double z1 = 0.0, z2 = 0.0;
    std::vector<double> e(ir.size());
    for (size_t i = 0; i < ir.size(); ++i) {
        const double x = ir[i];
        const double y = b0 * x + z1;
        z1 = -a1 * y + z2;
        z2 = b2 * x - a2 * y;
        e[i] = y * y;
    }
    for (size_t i = e.size() - 1; i-- > 0;)
        e[i] += e[i + 1];
    double t5 = -1.0, t25 = -1.0;
    for (size_t i = 0; i < e.size(); ++i) {
        const double db = 10.0 * std::log10(e[i] / e[0] + 1e-30);
        if (t5 < 0.0 && db <= -5.0)
            t5 = static_cast<double>(i) / fs;
        if (db <= -25.0) {
            t25 = static_cast<double>(i) / fs;
            break;
        }
    }
    return t5 >= 0.0 && t25 >= 0.0 ? (t25 - t5) * 3.0 : -1.0;
}

std::vector<float> reverbImpulse(float seconds)
{
    VoiceReverb rv;
    rv.prepare(48000.0);
    std::vector<float> in(512), out(512), outR(512), ir;
    for (int at = 0; at < 48000 * 6; at += 512) {
        std::fill(in.begin(), in.end(), 0.0f);
        std::fill(out.begin(), out.end(), 0.0f);
        std::fill(outR.begin(), outR.end(), 0.0f);
        if (at == 4608)
            in[0] = 1.0f;
        rv.process(in.data(), in.data(), out.data(), outR.data(), 512, seconds, 1.0f);
        if (at >= 4608)
            ir.insert(ir.end(), out.begin(), out.end());
    }
    return ir;
}

template <typename Setup, typename FxOf>
void testReverbSwitch2143(const Setup& setup, const FxOf& fxOf);

void testReverb()
{
    {
        // 短い長さでも、つまみの長さで鳴る（2026-11-08 の検査 4-1）。承認した 1.5 秒は変えない
        std::string text;
        bool ok = true;
        for (float seconds : {0.5f, 0.7f, 1.0f}) {
            const auto ir = reverbImpulse(seconds);
            for (double f : {500.0, 1000.0, 2000.0}) {
                const double t = reverbDecaySeconds(ir, f, 48000.0);
                ok = ok && t > seconds * 0.85;
                text += fmt(" %.1f 秒", seconds) + fmt("・%.0f Hz", f) + fmt(" %.2f", t);
            }
        }
        check(ok, "内蔵リバーブの短い長さが、つまみより短く暗くならない（500 Hz〜2 kHz がつまみの 85 % 以上）", text);
        const auto ir = reverbImpulse(1.5f);
        const double t500 = reverbDecaySeconds(ir, 500.0, 48000.0), t4k = reverbDecaySeconds(ir, 4000.0, 48000.0);
        check(std::abs(t500 - 1.46) < 0.02 && std::abs(t4k - 1.14) < 0.02, "承認した 1.5 秒の残響は前と同じ", fmt("500 Hz %.2f", t500) + fmt("・4 kHz %.2f 秒", t4k));
    }
    std::puts("内蔵リバーブ（仕様書 5.11）");
    const auto fxOf = [](Rig& r, int fx) -> StripParams& { return r.engine->params.stripFx[static_cast<size_t>(fx)]; };
    const auto setup = [&](Rig& r, double rate = 48000.0) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[OkePre].store(true);   // PC の音をモニターで聞く形（6.2 の式）のまま経路だけを見る。消すと 6.7 の式になる（仕様書 2.129）
        for (auto& strip : p.sendAmount)
            for (auto& s : strip)
                s.store(0.0f);
        r.prepare(rate, 128, 200, 200);
    };
    // 無音の間に立ち上げを終えて、インパルスを入れる
    const auto impulse = [](Rig& r) {
        std::vector<float> m(static_cast<size_t>(r.n), 0.0f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        m[5] = 0.5f;
        r.step(m.data(), nullptr);
    };
    const auto blockRms = [](const float* x, int n) {
        double e = 0.0;
        for (int i = 0; i < n; ++i)
            e += static_cast<double>(x[i]) * x[i];
        return std::sqrt(e / n);
    };
    // 無音を入れ続けて、取り出した音のエネルギーを返す
    const auto runSilence = [&](Rig& r, int blocks, const std::function<const float*()>& out) {
        std::vector<float> m(static_cast<size_t>(r.n), 0.0f);
        double e = 0.0;
        for (int i = 0; i < blocks; ++i) {
            r.step(m.data(), nullptr);
            const double level = blockRms(out(), r.n);
            e += level * level;
        }
        return std::sqrt(e / blocks);
    };
    const auto master = [](Rig& r) { return [&r]() -> const float* { return r.engine->tap(MasterOut)[0]; }; };
    const auto phones = [](Rig& r) { return [&r]() -> const float* { return r.outL.data(); }; };

    {
        // バーが 0 なら計算しない。音も 1 サンプルも変わらない
        Rig a, b;
        setup(a);
        setup(b);
        fxOf(b, stripFxOfVoice(0)).reverbSeconds.store(3.0f);
        std::vector<float> m(128);
        bool same = true;
        for (int i = 0; i < 200; ++i) {
            for (int k = 0; k < 128; ++k)
                m[static_cast<size_t>(k)] = 0.3f * static_cast<float>(std::sin((i * 128 + k) * 0.05));
            a.step(m.data(), nullptr);
            b.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k)
                same = same && a.engine->tap(MasterOut)[0][k] == b.engine->tap(MasterOut)[0][k];
        }
        check(same, "バーが 0 なら音は変わらない");
        check(!b.engine->reverb(stripFxOfVoice(0)).running(), "バーが 0 なら計算しない");
    }
    {
        // 声そのものに掛けない。声の位置も大きさも変わらない。後ろに残響が足される
        Rig plain, wet;
        setup(plain);
        setup(wet);
        fxOf(wet, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        std::vector<float> m(128, 0.0f), dry, mixed;
        for (int i = 0; i < 40; ++i) {
            plain.step(m.data(), nullptr);
            wet.step(m.data(), nullptr);
        }
        m[5] = 0.5f;
        for (int i = 0; i < 60; ++i) {
            plain.step(m.data(), nullptr);
            wet.step(m.data(), nullptr);
            std::fill(m.begin(), m.end(), 0.0f);
            dry.insert(dry.end(), plain.engine->tap(MasterOut)[0], plain.engine->tap(MasterOut)[0] + 128);
            mixed.insert(mixed.end(), wet.engine->tap(MasterOut)[0], wet.engine->tap(MasterOut)[0] + 128);
        }
        check(plain.engine->latencyInfo().xMs == wet.engine->latencyInfo().xMs, "遅延は増えない");
        size_t at = 0;
        while (at < dry.size() && dry[at] < 0.4f)
            ++at;
        check(at < dry.size() && dry[at] == mixed[at], "声の音は同じ位置で同じ大きさ", std::to_string(at));
        double early = 0.0;
        for (size_t i = at + 1; i < at + 960 && i < mixed.size(); ++i)
            early = std::max(early, static_cast<double>(std::abs(mixed[i])));
        check(early == 0.0, "声の後の 20 ms は残響がない", fmt("%.8f", early));
        const double tail = runSilence(wet, 40, master(wet));
        const double tailPlain = runSilence(plain, 40, master(plain));
        check(tail > 1e-4 && tailPlain == 0.0, "声の後ろに残響が足される", fmt("%.6f", tail));
        check(std::isfinite(tail), "数字が壊れない");
    }
    {
        // 長さのとおりに減衰する
        for (const double rate : {44100.0, 48000.0, 96000.0})
            for (const float seconds : {0.8f, 1.5f, 3.0f}) {
                Rig r;
                setup(r, rate);
                auto& fx = fxOf(r, stripFxOfVoice(0));
                fx.reverbAmount.store(1.0f);
                fx.reverbSeconds.store(seconds);
                // 中音のノイズを 1 秒入れて切る
                std::vector<float> m(128);
                unsigned seed = 1;
                for (int i = 0; i < static_cast<int>(rate / 128.0); ++i) {
                    for (auto& v : m) {
                        seed = seed * 1664525u + 1013904223u;
                        v = 0.2f * (static_cast<float>(seed >> 16) / 32768.0f - 1.0f);
                    }
                    r.step(m.data(), nullptr);
                }
                std::vector<double> levels;
                std::fill(m.begin(), m.end(), 0.0f);
                const int blocks = static_cast<int>(rate * (seconds * 0.7) / 128.0);
                for (int i = 0; i < blocks; ++i) {
                    r.step(m.data(), nullptr);
                    levels.push_back(blockRms(r.engine->tap(MasterOut)[0], 128));
                }
                // 全体の傾きを 2 点の平均から読む
                const auto average = [&](size_t from, size_t to) {
                    double e = 0.0;
                    for (size_t i = from; i < to; ++i)
                        e += levels[i] * levels[i];
                    return 10.0 * std::log10(e / static_cast<double>(to - from) + 1e-30);
                };
                const size_t q = levels.size() / 8;
                const double drop = average(q, 2 * q) - average(6 * q, 7 * q);
                const double span = static_cast<double>(5 * q) * 128.0 / rate;
                const double measured = 60.0 * span / drop;
                check(measured > seconds * 0.55 && measured < seconds * 1.15, fmt("%.0f Hz で %.1f 秒の長さ", rate, static_cast<double>(seconds)), fmt("%.2f 秒", measured));
            }
    }
    {
        // フェーダーで残響も下がる
        Rig full, half;
        setup(full);
        setup(half);
        fxOf(full, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        fxOf(half, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        half.engine->params.voiceFaders[0].store(0.5f);
        impulse(full);
        impulse(half);
        const double a = runSilence(full, 40, master(full));
        const double b = runSilence(half, 40, master(half));
        check(std::abs(20.0 * std::log10(b / a) + 6.02) < 0.2, "フェーダーを 6 dB 下げると残響も 6 dB 下がる", fmt("%.2f dB", 20.0 * std::log10(b / a)));
    }
    {
        // バーは 2 乗で音量になる
        Rig full, half;
        setup(full);
        setup(half);
        fxOf(full, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        fxOf(half, stripFxOfVoice(0)).reverbAmount.store(0.5f);
        impulse(full);
        impulse(half);
        const double a = runSilence(full, 40, master(full));
        const double b = runSilence(half, 40, master(half));
        check(std::abs(20.0 * std::log10(b / a) + 12.04) < 0.3, "バー 50 は −12 dB", fmt("%.2f dB", 20.0 * std::log10(b / a)));
    }
    {
        // 配信ミュートで余韻ごと止まる。ヘッドホンには聞こえたまま
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.monitorOn[VoicePre].store(true);
        fxOf(r, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        impulse(r);
        runSilence(r, 10, master(r));
        p.voiceMutes[0].store(true);
        runSilence(r, 10, master(r));
        const double stream = runSilence(r, 10, master(r));
        const double ears = runSilence(r, 10, phones(r));
        check(stream == 0.0, "配信ミュートで余韻ごと止まる", fmt("%.8f", stream));
        check(ears > 1e-4, "ヘッドホンには余韻が残る", fmt("%.6f", ears));
    }
    {
        // ヘッドホンは声の 2 つの行のどちらかが点灯していれば聞こえる
        for (const int lit : {-1, static_cast<int>(VoicePre), static_cast<int>(VoicePost)}) {
            Rig r;
            setup(r);
            if (lit >= 0)
                r.engine->params.monitorOn[static_cast<size_t>(lit)].store(true);
            fxOf(r, stripFxOfVoice(0)).reverbAmount.store(1.0f);
            std::vector<float> m(128, 0.0f);
            for (int i = 0; i < 40; ++i)
                r.step(m.data(), nullptr);
            m[5] = 0.5f;
            r.step(m.data(), nullptr);
            const double ears = runSilence(r, 20, phones(r));
            if (lit < 0)
                check(ears == 0.0, "声の行が消えていれば残響も聞こえない", fmt("%.8f", ears));
            else
                check(ears > 1e-4, lit == VoicePre ? "VST 前の行で残響が聞こえる" : "VST 後の行で残響が聞こえる", fmt("%.6f", ears));
        }
        // 行の音量に合わせて下がる
        Rig a, b;
        setup(a);
        setup(b);
        a.engine->params.monitorOn[VoicePre].store(true);
        b.engine->params.monitorOn[VoicePre].store(true);
        b.engine->params.monitorGain[VoicePre].store(0.5f);
        fxOf(a, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        fxOf(b, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        std::vector<float> m(128, 0.0f);
        for (int i = 0; i < 80; ++i) {
            a.step(m.data(), nullptr);
            b.step(m.data(), nullptr);
        }
        m[5] = 0.5f;
        a.step(m.data(), nullptr);
        b.step(m.data(), nullptr);
        const double x = runSilence(a, 20, phones(a));
        const double y = runSilence(b, 20, phones(b));
        check(std::abs(20.0 * std::log10(y / x) + 6.02) < 0.2, "モニターの行の音量で残響も下がる", fmt("%.2f dB", 20.0 * std::log10(y / x)));
    }
    {
        // VST の遅延があっても、ヘッドホンの残響は揃える遅延を待たない。配信では声との間が変わらない
        DelayChain slow(4800);
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        r.engine->setChainBeforeStart(Column::Voice, &slow);
        r.prepare(48000.0, 128, 200, 200);
        p.monitorOn[VoicePost].store(true);
        fxOf(r, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        std::vector<float> m(128, 0.0f);
        for (int i = 0; i < 80; ++i)
            r.step(m.data(), nullptr);
        m[5] = 0.5f;
        long long pos = 0, voiceAt = -1, wetAt = -1;
        for (int i = 0; i < 400; ++i) {
            r.step(m.data(), nullptr);
            std::fill(m.begin(), m.end(), 0.0f);
            const float* out = r.engine->tap(MasterOut)[0];
            for (int k = 0; k < 128; ++k, ++pos) {
                if (voiceAt < 0 && out[k] > 0.4f)
                    voiceAt = pos;
                else if (voiceAt >= 0 && wetAt < 0 && std::abs(out[k]) > 1e-6f && pos > voiceAt)
                    wetAt = pos;
            }
        }
        check(voiceAt > 0 && wetAt > voiceAt, "配信では残響が声の後に来る", std::to_string(wetAt - voiceAt));
        check(std::abs(static_cast<double>(wetAt - voiceAt) / 48.0 - 23.0) < 2.0, "遅延があっても声から 23 ms 後に残響が来る", fmt("%.1f ms", static_cast<double>(wetAt - voiceAt) / 48.0));
    }
    {
        // センドへは入らない。センドの行には声の音だけが入る
        DelayChain pass(0);
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        r.engine->setChainBeforeStart(sendColumn(0), &pass);
        r.prepare(48000.0, 128, 200, 200);
        p.sendAmount[0][0].store(1.0f);
        fxOf(r, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        std::vector<float> m(128, 0.0f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), nullptr);
        m[5] = 0.5f;
        r.step(m.data(), nullptr);
        const double tap = runSilence(r, 20, [&r]() -> const float* { return r.engine->tap(sendReturnPoint(0))[0]; });
        check(tap == 0.0, "センドへは残響を送らない", fmt("%.8f", tap));
    }
    {
        // 別の入力には内蔵リバーブを掛けない（仕様書 2.142。行を「ずれ調整」に替えた）。値が ON のままでも鳴らない。
        // 前は「入力の列にも付く」を確かめていた
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.slotKind[2].store(SlotInput);
        p.monitorOn[sendReturnPoint(2)].store(true);
        fxOf(r, stripFxOfSlot(2)).reverbAmount.store(1.0f);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.0f);
        const auto clearInput = [&] {
            std::fill_n(r.engine->slotInputBuffer(2)[0], 128, 0.0f);
            std::fill_n(r.engine->slotInputBuffer(2)[1], 128, 0.0f);
        };
        for (int i = 0; i < 60; ++i) {
            clearInput();
            r.step(m.data(), nullptr);
        }
        // 別の入力にインパルスを入れて、配信（MasterOut）とモニターの行（outL）に届いた音を数える。
        // 届いたこと（音の通り道が生きていること）を先に見て、届いた後に何も残らないことを見る。
        // 前は届いたかを見ていなかったので、別の入力の音が配信へ届かなくなっても「残響なし」で通った（最終チェック 1 回目の H3）
        struct Heard {
            double dry = 0.0;    // 届いたインパルスの大きさ（配信）
            double tail = 0.0;   // 届いた後に残った音の一番大きい値（配信）
            double earsDry = 0.0, earsTail = 0.0;   // モニターの行
        };
        const auto impulseThrough = [&] {
            Heard h;
            long long pos = 0, at = -1, earsAt = -1;
            clearInput();
            r.engine->slotInputBuffer(2)[0][5] = 0.5f;
            r.engine->slotInputBuffer(2)[1][5] = 0.5f;
            for (int i = 0; i < 30; ++i) {
                r.step(m.data(), nullptr);
                clearInput();
                const float* out = r.engine->tap(MasterOut)[0];
                for (int k = 0; k < 128; ++k, ++pos) {
                    const double v = std::abs(out[k]), e = std::abs(r.outL[static_cast<size_t>(k)]);
                    if (at < 0 && v > 0.05)
                        at = pos, h.dry = v;
                    else if (at >= 0)
                        h.tail = std::max(h.tail, v);
                    if (earsAt < 0 && e > 0.05)
                        earsAt = pos, h.earsDry = e;
                    else if (earsAt >= 0)
                        h.earsTail = std::max(h.earsTail, e);
                }
            }
            return h;
        };
        // 確かめが通り道を見ている証：トラックをミュートすると配信に、モニターの行を消すとヘッドホンに届かない
        p.sendMutes[2].store(true);
        p.monitorOn[sendReturnPoint(2)].store(false);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        const auto muted = impulseThrough();
        p.sendMutes[2].store(false);
        p.monitorOn[sendReturnPoint(2)].store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(muted.dry == 0.0 && muted.earsDry == 0.0, "試験の前提：別の入力のミュートとモニターの行を消すとインパルスは届かない（数え方が通り道を見ている）",
              fmt("%.6f", muted.dry) + fmt(" / %.6f", muted.earsDry));
        const auto heard = impulseThrough();
        // 別の入力の分の残響は作らない（2026-11-21 の最適化から声の列の 2 つだけ。数は作りで決まっている）
        check(!r.engine->reverb(stripFxOfVoice(0)).running(), "別の入力の音で声の内蔵リバーブが動かない（2.142）");
        check(heard.dry > 0.1 && heard.tail == 0.0, "別の入力の音は配信に届き、届いた後に残響が出ない（2.142）", fmt("%.6f", heard.dry) + fmt(" / 後 %.8f", heard.tail));
        check(heard.earsDry > 0.1 && heard.earsTail == 0.0, "そのトラックのモニターの行にも届き、残響がない（2.142）", fmt("%.6f", heard.earsDry) + fmt(" / 後 %.8f", heard.earsTail));

        // 列の種類を変えて戻しても、古い余韻が鳴らない。戻した後もインパルスは届く
        fxOf(r, stripFxOfSlot(2)).reverbAmount.store(1.0f);
        p.slotKind[2].store(SlotSend);
        double afterKind = 0.0;
        for (int i = 0; i < 20; ++i) {
            r.step(m.data(), nullptr);
            afterKind = std::max(afterKind, blockRms(r.engine->tap(MasterOut)[0], 128));
        }
        p.slotKind[2].store(SlotInput);
        double stale = 0.0;
        for (int i = 0; i < 40; ++i) {
            clearInput();
            r.step(m.data(), nullptr);
            stale = std::max(stale, blockRms(r.engine->tap(MasterOut)[0], 128));
        }
        const auto back = impulseThrough();
        check(afterKind == 0.0 && stale == 0.0, "トラックの種類を変えても、戻しても古い余韻が鳴らない", fmt("%.8f", afterKind) + fmt(" / %.8f", stale));
        check(back.dry > 0.1 && back.tail == 0.0, "戻した後もインパルスは届き、届いた後に残響が出ない", fmt("%.6f", back.dry) + fmt(" / 後 %.8f", back.tail));
    }
    {
        // 左右別は列ごとに別のリバーブ
        Rig r;
        setup(r);
        auto& p = r.engine->params;
        p.voiceSplit.store(true);
        fxOf(r, stripFxOfVoice(1)).reverbAmount.store(1.0f);
        std::vector<float> m(128, 0.0f);
        for (int i = 0; i < 60; ++i)
            r.step(m.data(), nullptr);
        m[5] = 0.5f;
        r.step(m.data(), nullptr);
        check(r.engine->reverb(stripFxOfVoice(1)).running() && !r.engine->reverb(stripFxOfVoice(0)).running(), "左右別で右だけ計算する");
        // 「1 つ」に戻すと右の残響は捨てる
        p.voiceSplit.store(false);
        std::fill(m.begin(), m.end(), 0.0f);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), nullptr);
        check(!r.engine->reverb(stripFxOfVoice(1)).running(), "「1 つ」に戻すと右の残響を捨てる");
    }
    {
        // バーを 0 にすると絞ってから計算を止める。絞るときにクリックが出ない
        Rig r;
        setup(r);
        auto& fx = fxOf(r, stripFxOfVoice(0));
        fx.reverbAmount.store(1.0f);
        std::vector<float> m(128);
        for (int i = 0; i < 200; ++i) {
            for (int k = 0; k < 128; ++k)
                m[static_cast<size_t>(k)] = 0.3f * static_cast<float>(std::sin((i * 128 + k) * 0.05));
            r.step(m.data(), nullptr);
        }
        check(r.engine->reverb(stripFxOfVoice(0)).running(), "バーがあれば計算する");
        fx.reverbAmount.store(0.0f);
        std::fill(m.begin(), m.end(), 0.0f);
        float previous = r.engine->tap(MasterOut)[0][127];
        float jump = 0.0f;
        for (int i = 0; i < 10; ++i) {
            r.step(m.data(), nullptr);
            const float* out = r.engine->tap(MasterOut)[0];
            for (int k = 0; k < 128; ++k) {
                if (i > 0)
                    jump = std::max(jump, std::abs(out[k] - previous));
                previous = out[k];
            }
        }
        check(jump < 0.05f, "絞るときに音が跳ねない", fmt("%.4f", jump));
        check(!r.engine->reverb(stripFxOfVoice(0)).running(), "絞り切ると計算を止める");
        check(blockRms(r.engine->tap(MasterOut)[0], 128) == 0.0, "止めると無音");
    }
    {
        // 大きい音を入れ続けても発散しない。長さを回しても壊れない
        Rig r;
        setup(r);
        auto& fx = fxOf(r, stripFxOfVoice(0));
        fx.reverbAmount.store(1.0f);
        fx.reverbSeconds.store(3.0f);
        std::vector<float> m(128);
        unsigned seed = 7;
        float peak = 0.0f;
        bool finite = true;
        for (int i = 0; i < 3000; ++i) {
            for (auto& v : m) {
                seed = seed * 1664525u + 1013904223u;
                v = static_cast<float>(seed >> 16) / 32768.0f - 1.0f;
            }
            fx.reverbSeconds.store(0.5f + 2.5f * static_cast<float>(i % 300) / 300.0f);
            r.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k) {
                const float v = r.engine->tap(MasterOut)[0][k];
                finite = finite && std::isfinite(v);
                peak = std::max(peak, std::abs(v));
            }
        }
        check(finite, "全開のノイズでも数字が壊れない");
        check(peak < 8.0f, "全開のノイズでも発散しない", fmt("%.2f", peak));
    }
    testReverbSwitch2143(setup, fxOf);
}

// 内蔵リバーブの切り替え（仕様書 2.143）。4 kHz より上だけを取り出して、プツッという音を見る。
// 220 Hz の声とその残響には 4 kHz より上がほぼない（RBJ の 2 次の高域通過を 2 回・48 kHz）
std::vector<double> highsAbove4k(const std::vector<float>& x)
{
    const double w = 2.0 * kPi * 4000.0 / 48000.0, alpha = std::sin(w) / (2.0 * 0.7071067811865476), c = std::cos(w);
    const double a0 = 1.0 + alpha;
    const double b0 = (1.0 + c) / 2.0 / a0, b1 = -(1.0 + c) / a0, b2 = b0, a1 = -2.0 * c / a0, a2 = (1.0 - alpha) / a0;
    std::vector<double> y(x.begin(), x.end());
    for (int pass = 0; pass < 2; ++pass) {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        for (auto& v : y) {
            const double in = v;
            const double out = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = in;
            y2 = y1;
            y1 = out;
            v = out;
        }
    }
    return y;
}

double peakBetween(const std::vector<double>& y, size_t from, size_t to)
{
    double p = 0.0;
    for (size_t i = from; i < to && i < y.size(); ++i)
        p = std::max(p, std::abs(y[i]));
    return p;
}

uint64_t hashFloats(const std::vector<float>& x, uint64_t hash = 14695981039346656037ull)
{
    for (const float v : x) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof bits);
        hash = (hash ^ bits) * 1099511628211ull;
    }
    return hash;
}

template <typename Setup, typename FxOf>
void testReverbSwitch2143(const Setup& setup, const FxOf& fxOf)
{
    std::puts("内蔵リバーブの切り替え（仕様書 2.143）");
    const auto sine220 = [](std::vector<float>& m, long long& pos) {
        for (auto& v : m)
            v = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(pos++) / 48000.0));
    };
    const auto db = [](double x) { return 20.0 * std::log10(std::max(x, 1e-30) / 0.3); };   // 声（0.3）から何 dB
    const auto blockRms = [](const float* x, int n) {
        double e = 0.0;
        for (int i = 0; i < n; ++i)
            e += static_cast<double>(x[i]) * x[i];
        return std::sqrt(e / n);
    };
    {
        // 声の途中で ON にしても、段差の残響がプツッと鳴らない（3-7）
        Rig r;
        setup(r);
        auto& fx = fxOf(r, stripFxOfVoice(0));
        fx.reverbAmount.store(1.0f);
        fx.reverbOn.store(false);
        std::vector<float> m(128), all;
        long long pos = 0;
        for (int i = 0; i < 700; ++i) {
            if (i == 100)
                fx.reverbOn.store(true);
            sine220(m, pos);
            r.step(m.data(), nullptr);
            all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
        }
        const auto h = highsAbove4k(all);
        const double before = peakBetween(h, 50 * 128, 100 * 128), atOn = peakBetween(h, 100 * 128, 250 * 128), steady = peakBetween(h, 550 * 128, 700 * 128);
        std::printf("    4 kHz より上：ON の前 %.1f dB・ON の後 %.1f dB・鳴り続けている間 %.1f dB（声から）\n", db(before), db(atOn), db(steady));
        check(db(atOn) < -60.0, "声の途中で ON にしても 4 kHz より上が声から −60 dB より小さい（3-7）", fmt("%.1f dB", db(atOn)));
    }
    {
        // OFF にしても余韻は ON のままと同じに消えていく。消えきったら止まって無音（3-8）
        Rig r, stay;
        setup(r);
        setup(stay);
        for (auto* x : {&r, &stay})
            fxOf(*x, stripFxOfVoice(0)).reverbAmount.store(0.6f);
        std::vector<float> m(128);
        unsigned seed = 3;
        for (int i = 0; i < 190; ++i) {
            for (auto& v : m) {
                seed = seed * 1664525u + 1013904223u;
                v = 0.2f * (static_cast<float>(seed >> 16) / 32768.0f - 1.0f);
            }
            r.step(m.data(), nullptr);
            stay.step(m.data(), nullptr);
        }
        fxOf(r, stripFxOfVoice(0)).reverbOn.store(false);
        std::fill(m.begin(), m.end(), 0.0f);
        bool same = true;
        double tail = 0.0;
        int stoppedAt = -1;
        float lastBeforeStop = 1.0f;
        for (int i = 0; i < 375 * 12; ++i) {
            r.step(m.data(), nullptr);
            stay.step(m.data(), nullptr);
            const bool running = r.engine->reverb(stripFxOfVoice(0)).running();
            if (running) {
                for (int k = 0; k < 128; ++k)
                    same = same && r.engine->tap(MasterOut)[0][k] == stay.engine->tap(MasterOut)[0][k];
                lastBeforeStop = std::abs(r.engine->tap(MasterOut)[0][127]);
            } else if (stoppedAt < 0) {
                stoppedAt = i;
            }
            if (i >= 4 && i < 40)
                tail += blockRms(r.engine->tap(MasterOut)[0], 128);
        }
        check(tail > 1e-3, "OFF にした後の 10〜100 ms も余韻が鳴っている（3-8）", fmt("%.5f", tail));
        check(same, "OFF にしても余韻は ON のままと同じ音で消えていく（入れる音が無音なら 1 ビットも同じ）");
        check(stoppedAt > 0 && stoppedAt < 375 * 10, "余韻が消えきったら計算を止める", fmt("%.2f 秒", stoppedAt * 128.0 / 48000.0));
        check(lastBeforeStop < 1e-7f && blockRms(r.engine->tap(MasterOut)[0], 128) == 0.0, "止める前の音は −140 dB より小さく、止めた後は無音", fmt("%.2e", static_cast<double>(lastBeforeStop)));
    }
    {
        // 声が続いている間に OFF：入れる音を 10 ms で止める。プツッと鳴らない。新しい声は残響に入らず、消えきったら声だけになる
        Rig r, dry;
        setup(r);
        setup(dry);
        fxOf(r, stripFxOfVoice(0)).reverbAmount.store(1.0f);
        fxOf(dry, stripFxOfVoice(0)).reverbOn.store(false);
        std::vector<float> m(128), all;
        long long pos = 0;
        for (int i = 0; i < 375; ++i) {
            sine220(m, pos);
            r.step(m.data(), nullptr);
            dry.step(m.data(), nullptr);
            if (i >= 250)
                all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
        }
        fxOf(r, stripFxOfVoice(0)).reverbOn.store(false);
        int stoppedAt = -1;
        bool sameAfter = true;
        for (int i = 0; i < 375 * 8; ++i) {
            sine220(m, pos);
            r.step(m.data(), nullptr);
            dry.step(m.data(), nullptr);
            if (i < 150)
                all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
            if (stoppedAt < 0 && !r.engine->reverb(stripFxOfVoice(0)).running())
                stoppedAt = i;
            if (stoppedAt >= 0 && i > stoppedAt)
                for (int k = 0; k < 128; ++k)
                    sameAfter = sameAfter && r.engine->tap(MasterOut)[0][k] == dry.engine->tap(MasterOut)[0][k];
        }
        const auto h = highsAbove4k(all);
        const double atOff = peakBetween(h, 125 * 128, 275 * 128);
        std::printf("    4 kHz より上：声の途中で OFF の後 %.1f dB（声から）\n", db(atOff));
        check(db(atOff) < -60.0, "声の途中で OFF にしても 4 kHz より上が声から −60 dB より小さい", fmt("%.1f dB", db(atOff)));
        check(stoppedAt > 0 && sameAfter, "余韻が消えきったら止まり、その後は残響なしと 1 ビットも同じ", fmt("%.2f 秒", stoppedAt * 128.0 / 48000.0));
    }
    {
        // 長さを速く回してもプツッと鳴らない（3-14）
        Rig r;
        setup(r);
        auto& fx = fxOf(r, stripFxOfVoice(0));
        fx.reverbAmount.store(1.0f);
        std::vector<float> m(128), all;
        long long pos = 0;
        for (int i = 0; i < 900; ++i) {
            if (i >= 450)
                fx.reverbSeconds.store(i % 2 == 0 ? 0.5f : 3.0f);   // つまみを端から端へ速く回す
            sine220(m, pos);
            r.step(m.data(), nullptr);
            all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
        }
        const auto h = highsAbove4k(all);
        const double steady = peakBetween(h, 300 * 128, 450 * 128), moving = peakBetween(h, 450 * 128, 900 * 128);
        std::printf("    4 kHz より上：長さを止めている間 %.1f dB・速く回している間 %.1f dB（声から）\n", db(steady), db(moving));
        check(db(moving) < -60.0, "長さを速く回しても 4 kHz より上が声から −60 dB より小さい（3-14）", fmt("%.1f dB", db(moving)));
    }
    {
        // 強さを動かすと、どれだけ動かしても 10 ms で移る（前は 1 から 0 までを 10 ms の速さで、少し動かすと短い時間で移っていた）
        VoiceReverb rv;
        rv.prepare(48000.0);
        std::vector<float> in(48, 0.1f), outL(48), outR(48);
        const auto run = [&](int blocks, float amount) {
            for (int i = 0; i < blocks; ++i)
                rv.process(in.data(), in.data(), outL.data(), outR.data(), 48, 1.5f, amount, true, 1.0f);
        };
        run(50, 1.0f);
        run(5, 0.9f);
        const float small = rv.gainForTest();
        run(5, 0.9f);
        const float smallEnd = rv.gainForTest();
        run(5, 0.1f);
        const float big = rv.gainForTest();
        run(5, 0.1f);
        // 10 ms（480 サンプル）で行き先に着く（float の足し算の端数で 1 サンプル遅れることがあるので 1e-4 まで）
        check(std::abs(small - 0.95f) < 0.003f && std::abs(smallEnd - 0.9f) < 1e-4f && std::abs(big - 0.5f) < 0.01f && std::abs(rv.gainForTest() - 0.1f) < 1e-4f,
              "強さを少し動かしても大きく動かしても 10 ms で移る",
              fmt("%.4f → %.4f", small, smallEnd) + fmt("・%.4f → %.4f", big, rv.gainForTest()));
        // OFF の間に ON へ戻すと、入れる音は止まったところから 10 ms で戻る（余韻は続いたまま）
        rv.process(in.data(), in.data(), outL.data(), outR.data(), 48, 1.5f, 0.1f, false, 1.0f);
        rv.process(in.data(), in.data(), outL.data(), outR.data(), 48, 1.5f, 0.1f, true, 1.0f);
        check(rv.running(), "OFF からすぐ ON に戻しても止まらない");
    }
    {
        // 動かしていない間と、最初のブロックから ON の音は前の版と 1 ビットも同じ
        const auto ir = reverbImpulse(1.5f);
        Rig r;
        setup(r);
        auto& fx = fxOf(r, stripFxOfVoice(0));
        fx.reverbAmount.store(0.6f);
        std::vector<float> m(128), all;
        long long pos = 0;
        unsigned seed = 11;
        for (int i = 0; i < 600; ++i) {
            sine220(m, pos);
            for (auto& v : m) {
                seed = seed * 1664525u + 1013904223u;
                v += 0.05f * (static_cast<float>(seed >> 16) / 32768.0f - 1.0f);
            }
            r.step(m.data(), nullptr);
            all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
            all.insert(all.end(), r.engine->tap(MasterOut)[1], r.engine->tap(MasterOut)[1] + 128);
        }
        const uint64_t hi = hashFloats(ir), he = hashFloats(all);
        std::printf("    指紋：インパルス %016llx・本体 %016llx\n", static_cast<unsigned long long>(hi), static_cast<unsigned long long>(he));
        // 値は 2.143 を入れる前の版（2026-11-21 の朝に同じ試験で取った）
        check(hi == 0x4cbf96ab3c129d80ull && he == 0x28f71a79c7f76603ull, "インパルスの残響と、最初から ON の本体の音が前の版と 1 ビットも同じ");
    }
}

void testSlots()
{
    std::puts("足したトラック（仕様書 5.10）");
    const auto fill = [](Rig& r, int slot, float value) {
        std::fill_n(r.engine->slotInputBuffer(slot)[0], r.n, value);
        std::fill_n(r.engine->slotInputBuffer(slot)[1], r.n, value);
    };
    {
        // ASIO の入力の列：マスターへ出て、③で聞けて、「声だけ」の出力には入らない（仕様書 2.71・2.86 で「声と入力の列」はやめた）
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.slotKind[1].store(SlotInput);
        p.sendReturn[1].store(0.5f);
        p.extraActive.store(true);
        p.extraVoiceOnly.store(true);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[sendReturnPoint(1)].store(true);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.1f);
        for (int i = 0; i < 100; ++i) {
            fill(r, 1, 0.2f);
            r.step(m.data(), nullptr);
        }
        check(std::abs(r.engine->tap(MasterOut)[0][100] - (0.1f + 0.1f)) < 1e-5f, "入力のトラックが声と一緒にマスターへ出る。フェーダーが効く", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        check(std::abs(r.engine->tap(sendReturnPoint(1))[0][0] - 0.2f) < 1e-6f, "モニターの行はフェーダーの前の音", fmt("%.4f", r.engine->tap(sendReturnPoint(1))[0][0]));
        check(std::abs(r.outL[0] - 0.2f) < 1e-5f, "ヘッドホンで聞ける");
        check(std::abs(r.engine->extraOutput()[0][100] - 0.1f) < 1e-5f, "ASIO の入力は「声だけ」に入らない", fmt("%.4f", r.engine->extraOutput()[0][100]));

        // 配信ミュート：ヘッドホンには聞こえたまま
        p.sendMutes[1].store(true);
        for (int i = 0; i < 20; ++i) {
            fill(r, 1, 0.2f);
            r.step(m.data(), nullptr);
        }
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.1f) < 1e-5f, "入力のトラックの配信ミュートで配信から消える", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        check(std::abs(r.outL[0] - 0.2f) < 1e-5f, "ヘッドホンには聞こえたまま");
    }
    {
        // 入力の列の VST の遅延を声と揃える
        DelayChain slow(480);
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotInput);
        r.engine->setChainBeforeStart(sendColumn(0), &slow);
        r.prepare(48000.0, 128, 200, 200);
        long long voiceAt = -1, slotAt = -1;
        long long pos = 0;
        check(r.engine->latencyInfo().v == 480, "遅い VST の入力のトラックに合わせて V が増える", std::to_string(r.engine->latencyInfo().v));
        std::vector<float> m(128, 0.0f);
        for (int b = 0; b < 100; ++b) {
            std::fill(m.begin(), m.end(), 0.0f);
            fill(r, 0, 0.0f);
            if (b == 20) {
                m[5] = 0.5f;
                r.engine->slotInputBuffer(0)[0][5] = 0.25f;
                r.engine->slotInputBuffer(0)[1][5] = 0.25f;
            }
            r.step(m.data(), nullptr);
            const float* const* out = r.engine->tap(MasterOut);
            for (int i = 0; i < 128; ++i, ++pos) {
                if (out[0][i] > 0.6f && voiceAt < 0) {
                    voiceAt = pos;
                    slotAt = pos;
                }
            }
        }
        check(voiceAt >= 0, "声と入力のトラックが同じ位置で重なる（0.75 が 1 か所に出る）", std::to_string(voiceAt));
    }
    {
        // 入力の列からセンドへ送る。ミュートするとセンドの戻りも止まる
        Rig r;
        ConstChain echo(0.05f);
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        p.slotKind[1].store(SlotInput);
        p.inputSendAmount[1][0].store(1.0f);
        r.engine->setChainBeforeStart(sendColumn(0), &echo);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> silent(128, 0.0f);
        for (int i = 0; i < 100; ++i) {
            fill(r, 1, 0.2f);
            r.step(silent.data(), nullptr);
        }
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.25f) < 1e-5f, "入力のトラックとセンドの戻りがマスターへ出る", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        p.sendMutes[1].store(true);
        for (int i = 0; i < 20; ++i) {
            fill(r, 1, 0.2f);
            r.step(silent.data(), nullptr);
        }
        check(std::abs(r.engine->tap(MasterOut)[0][100]) < 1e-6f, "入力のトラックをミュートすると、そのセンドの戻りも止まる", fmt("%.5f", r.engine->tap(MasterOut)[0][100]));
    }
    {
        // ポン出し
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.slotKind[2].store(SlotPad);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[sendReturnPoint(2)].store(true);
        p.monitorOn[OkePre].store(true);   // PC の音をモニターで聞く形（6.2 の式）のまま経路だけを見る。消すと 6.7 の式になる（仕様書 2.129）
        r.prepare(48000.0, 128, 0, 0);   // BGM と効果音を声と揃える遅れ（2.82）を 0 にして、経路だけを見る
        r.settle(0.3);
        PadSound one, two;
        one.left.assign(4800, 0.2f);
        one.right.assign(4800, 0.2f);
        two.left.assign(48000, 0.1f);
        two.right.assign(48000, 0.1f);
        auto& pads = r.engine->pads(2);
        pads.setSound(0, &one);
        pads.setSound(1, &two);
        r.step(nullptr, nullptr);
        check(r.engine->tap(MasterOut)[0][100] == 0.0f && !pads.playing(0), "押すまで鳴らない");
        pads.trigger(0);
        r.step(nullptr, nullptr);
        check(pads.playing(0) && std::abs(r.engine->tap(sendReturnPoint(2))[0][0] - 0.2f) < 1e-6f, "押した瞬間に頭から鳴る", fmt("%.4f", r.engine->tap(sendReturnPoint(2))[0][0]));
        pads.trigger(1);
        for (int i = 0; i < 4; ++i)
            r.step(nullptr, nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.3f) < 1e-5f, "ほかの行と重なる", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        check(std::abs(r.outL[100] - 0.3f) < 1e-5f, "ヘッドホンでも聞こえる");
        p.sendReturn[2].store(0.5f);
        for (int i = 0; i < 8; ++i)
            r.step(nullptr, nullptr);
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.15f) < 1e-5f, "音量はトラックのフェーダーで共通", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        p.sendReturn[2].store(1.0f);
        for (int i = 0; i < 40; ++i)
            r.step(nullptr, nullptr);
        check(!pads.playing(0) && pads.playing(1), "短い音は鳴り終わると止まる");
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.1f) < 1e-5f, "長い音は鳴り続ける", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));

        // 鳴っている行を押すと止まる。ほかの行には関係しない。クリックなし
        pads.toggle(0);
        r.step(nullptr, nullptr);
        check(pads.playing(0) && pads.playing(1), "鳴っていない行を押すと鳴る。ほかの行はそのまま");
        pads.toggle(0);
        for (int i = 0; i < 4; ++i)
            r.step(nullptr, nullptr);
        check(!pads.playing(0) && pads.playing(1), "鳴っている行を押すとその行だけ止まる");
        check(std::abs(r.engine->tap(MasterOut)[0][100] - 0.1f) < 1e-5f, "残りの行は同じ音量で鳴り続ける", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));

        // 鳴らし直し：頭から。クリックなし
        float biggest = 0.0f, last = r.engine->tap(sendReturnPoint(2))[0][127];
        pads.trigger(1);
        for (int i = 0; i < 4; ++i) {
            r.step(nullptr, nullptr);
            for (int k = 0; k < 128; ++k) {
                biggest = std::max(biggest, std::abs(r.engine->tap(sendReturnPoint(2))[0][k] - last));
                last = r.engine->tap(sendReturnPoint(2))[0][k];
            }
        }
        check(pads.playing(1), "押し直すと頭から鳴り直す");
        check(biggest < 0.11f, "押し直しで前の音は短く絞る", fmt("%.4f", biggest));

        // もう一度押して止める
        float stepBiggest = 0.0f;
        last = r.engine->tap(sendReturnPoint(2))[0][127];
        pads.toggle(1);
        for (int i = 0; i < 4; ++i) {
            r.step(nullptr, nullptr);
            for (int k = 0; k < 128; ++k) {
                stepBiggest = std::max(stepBiggest, std::abs(r.engine->tap(sendReturnPoint(2))[0][k] - last));
                last = r.engine->tap(sendReturnPoint(2))[0][k];
            }
        }
        check(!pads.playing(1) && r.engine->tap(MasterOut)[0][100] == 0.0f, "もう一度押すと止まる", fmt("%.5f", r.engine->tap(MasterOut)[0][100]));
        check(stepBiggest < 0.01f, "止めるときにクリックが出ない", fmt("%.5f", stepBiggest));

        // 配信にもヘッドホンにもミュートが効く
        pads.trigger(1);
        p.sendMutes[2].store(true);
        for (int i = 0; i < 8; ++i)
            r.step(nullptr, nullptr);
        check(r.engine->tap(MasterOut)[0][100] == 0.0f && r.outL[100] == 0.0f, "ポン出しのミュートは配信からもヘッドホンからも消す");
        p.sendMutes[2].store(false);

        // 音を入れ替えると、その行は止まる
        pads.setSound(1, &one);
        r.step(nullptr, nullptr);
        check(!pads.playing(1), "音を入れ替えると止まる");
        pads.setSound(1, nullptr);
        pads.trigger(1);
        r.step(nullptr, nullptr);
        check(!pads.playing(1), "音のない行を押しても鳴らない");
    }
    {
        // 種類を変えるときは絞ってからつなぐ
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.slotKind[0].store(SlotInput);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> silent(128, 0.0f);
        for (int i = 0; i < 100; ++i) {
            fill(r, 0, 0.3f);
            r.step(silent.data(), nullptr);
        }
        p.slotKind[0].store(SlotSend);
        float biggest = 0.0f, last = r.engine->tap(MasterOut)[0][127];
        for (int i = 0; i < 40; ++i) {
            fill(r, 0, 0.3f);
            r.step(silent.data(), nullptr);
            for (int k = 0; k < 128; ++k) {
                biggest = std::max(biggest, std::abs(r.engine->tap(MasterOut)[0][k] - last));
                last = r.engine->tap(MasterOut)[0][k];
            }
        }
        check(r.engine->slotKindNow(0) == SlotSend && std::abs(last) < 1e-5f, "入力のトラックを外すと音が消える", fmt("%.5f", last));
        check(biggest < 0.3f / 480.0f * 2.0f, "外すときにクリックが出ない", fmt("%.5f", biggest));
    }
    {
        // 音を動かしている間に空きの置き場へ足した列も音が出る。ジュークボックスの置き場も使い回せる
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        r.prepare(48000.0, 128, 200, 200);
        r.settle(0.3);
        std::vector<float> silent(128, 0.0f);
        PadSound sound;
        sound.left.assign(48000, 0.2f);
        sound.right.assign(48000, 0.2f);
        p.slotKind[1].store(SlotPad);
        for (int i = 0; i < 40; ++i)
            r.step(silent.data(), nullptr);
        check(r.engine->slotKindNow(1) == SlotPad, "空きの置き場へ足したポン出しに切り替わる");
        auto& pads = r.engine->pads(1);
        pads.setSound(0, &sound);
        pads.trigger(0);
        for (int i = 0; i < 40; ++i)
            r.step(silent.data(), nullptr);
        check(pads.playing(0) && std::abs(r.engine->tap(MasterOut)[0][100] - 0.2f) < 1e-4f, "足したポン出しが鳴る", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        pads.stop(0);
        p.slotKind[2].store(SlotInput);
        for (int i = 0; i < 40; ++i) {
            fill(r, 2, 0.3f);
            r.step(silent.data(), nullptr);
        }
        check(r.engine->slotKindNow(2) == SlotInput && std::abs(r.engine->tap(MasterOut)[0][100] - 0.3f) < 1e-4f, "足した入力のトラックから音が出る", fmt("%.4f", r.engine->tap(MasterOut)[0][100]));
        p.slotKind[3].store(SlotJukebox);
        for (int i = 0; i < 40; ++i)
            r.step(silent.data(), nullptr);
        check(r.engine->slotKindNow(3) == SlotJukebox, "ジュークボックスに切り替わる");
        p.slotKind[3].store(SlotSend);
        for (int i = 0; i < 40; ++i)
            r.step(silent.data(), nullptr);
        check(r.engine->slotKindNow(3) == SlotSend, "ジュークボックスを外すと置き場が空く");
        p.slotKind[3].store(SlotPad);
        for (int i = 0; i < 40; ++i)
            r.step(silent.data(), nullptr);
        check(r.engine->slotKindNow(3) == SlotPad, "空いた置き場を使い回せる");
    }
}

void testSplit()
{
    std::puts("声の左右別（仕様書 5.5）");
    const auto stepLR = [](Rig& r, const std::vector<float>& left, const std::vector<float>& right) {
        float* const* o = r.engine->okeInputBuffer();
        std::fill_n(o[0], r.n, 0.0f);
        std::fill_n(o[1], r.n, 0.0f);
        r.engine->processWithOke(left.data(), right.data(), r.outL.data(), r.outR.data(), r.n, r.now);
        r.now += static_cast<double>(r.n) / r.sr;
    };
    {
        // 内蔵リミッターを左も右も入れても、左右はずれない（仕様書 5.12）
        Rig r;
        auto& p = r.engine->params;
        p.voiceSplit.store(true);
        p.eqOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        r.prepare(48000.0, 128, 200, 200);
        r.settle(0.3);
        std::vector<float> silent(128, 0.0f), click(128, 0.0f);
        click[10] = 0.5f;
        const auto gap = [&] {
            for (int b = 0; b < 500; ++b)
                stepLR(r, silent, silent);
            int at[2] = {-1, -1};
            float best[2] = {0.0f, 0.0f};
            for (int b = 0; b < 60; ++b) {
                stepLR(r, b == 0 ? click : silent, b == 0 ? click : silent);
                for (int c = 0; c < 2; ++c)
                    for (int k = 0; k < 128; ++k)
                        if (std::abs(r.engine->tap(MasterOut)[c][k]) > best[c]) {
                            best[c] = std::abs(r.engine->tap(MasterOut)[c][k]);
                            at[c] = b * 128 + k;
                        }
            }
            return at[0] - at[1];
        };
        check(gap() == 0, "何も入れなければ左右は揃う");
        p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.store(true);
        check(gap() == 0, "左だけ入れても揃う");
        p.stripFx[static_cast<size_t>(stripFxOfVoice(1))].limiterOn.store(true);
        check(gap() == 0, "右も入れても揃う");
        p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].limiterOn.store(false);
        check(gap() == 0, "左を切っても揃う");
    }
    {
        // VST なしで両端なら、ステレオの入力と 1 サンプルもずれない
        Rig split, one;
        split.engine->params.voiceSplit.store(true);
        split.engine->params.eqOn.store(false);
        one.engine->params.eqOn.store(false);
        split.prepare(48000.0, 128, 200, 200);
        one.prepare(48000.0, 128, 200, 200);
        split.settle(0.3);
        one.settle(0.3);
        std::mt19937 rng(9);
        std::uniform_real_distribution<float> d(-0.9f, 0.9f);
        std::vector<float> l(128), rr(128);
        long long diff = 0;
        for (int b = 0; b < 200; ++b) {
            for (int i = 0; i < 128; ++i) {
                l[static_cast<size_t>(i)] = d(rng);
                rr[static_cast<size_t>(i)] = d(rng);
            }
            stepLR(split, l, rr);
            stepLR(one, l, rr);
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < 128; ++i)
                    if (split.engine->tap(MasterOut)[c][i] != one.engine->tap(MasterOut)[c][i])
                        ++diff;
        }
        check(diff == 0, "両端のパンはステレオの入力とビット単位で一致", "差 " + std::to_string(diff));
    }
    {
        Rig r;
        DelayChain left(0, 0.5f), right(0, 0.25f);
        auto& p = r.engine->params;
        p.voiceSplit.store(true);
        p.eqOn.store(false);
        p.sendAmount[0][0].store(0.0f);
        r.engine->setChainBeforeStart(Column::Voice, &left);
        r.engine->setChainBeforeStart(Column::VoiceRight, &right);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> ml(128, 0.4f), mr(128, 0.8f);
        const auto run = [&](int blocks) {
            for (int i = 0; i < blocks; ++i)
                stepLR(r, ml, mr);
        };
        run(100);
        const auto master = [&](int c) { return r.engine->tap(MasterOut)[c][0]; };
        check(std::abs(master(0) - 0.2f) < 1e-5f && std::abs(master(1) - 0.2f) < 1e-5f, "左と右で別々の VST を通る", fmt("%.3f", master(0)) + fmt(" / %.3f", master(1)));
        check(std::abs(r.engine->tap(VoicePre)[0][0] - 0.4f) < 1e-6f && std::abs(r.engine->tap(VoicePre)[1][0] - 0.8f) < 1e-6f, "VST 前のモニターはパンを掛けて左右を足す");
        check(std::abs(r.engine->tap(VoicePost)[0][0] - 0.2f) < 1e-6f && std::abs(r.engine->tap(VoicePost)[1][0] - 0.2f) < 1e-6f, "VST 後のモニターも同じ");

        p.voiceFaders[1].store(0.5f);
        run(40);
        check(std::abs(master(0) - 0.2f) < 1e-5f && std::abs(master(1) - 0.1f) < 1e-5f, "音量はトラックごと");

        p.pan[1].store(0.0f);
        run(40);
        check(std::abs(master(0) - 0.3f) < 1e-5f && std::abs(master(1) - 0.1f) < 1e-5f, "パンを真ん中にすると左右とも 0 dB", fmt("%.3f", master(0)) + fmt(" / %.3f", master(1)));
        p.pan[1].store(1.0f);
        p.voiceFaders[1].store(1.0f);
        run(40);

        p.voiceMutes[0].store(true);
        run(20);
        check(master(0) == 0.0f && std::abs(master(1) - 0.2f) < 1e-5f, "ミュートはトラックごと");
        check(std::abs(r.engine->tap(VoicePre)[0][0] - 0.4f) < 1e-6f, "ミュートしてもモニターには聞こえる");
        p.voiceMutes[0].store(false);
        run(20);

        // 同じセンドへ左と右を入れていると、片方のミュートで戻り全体が止まる
        ConstChain shared(0.05f);
        r.engine->requestChainSwap(sendColumn(0), &shared);
        p.sendAmount[0][0].store(1.0f);
        p.sendAmount[1][0].store(1.0f);
        run(100);
        check(std::abs(master(1) - 0.25f) < 1e-5f, "センドの戻りが入る", fmt("%.3f", master(1)));
        p.voiceMutes[0].store(true);
        run(20);
        check(std::abs(master(1) - 0.2f) < 1e-5f, "同じセンドに入れた片方のミュートで戻りが止まる", fmt("%.3f", master(1)));
        p.voiceMutes[0].store(false);
        run(20);
        p.sendAmount[0][0].store(0.0f);
        run(4200);   // 余韻の扱いが終わるまで待つ（仕様書 5.2）
        p.voiceMutes[0].store(true);
        run(20);
        check(std::abs(master(1) - 0.25f) < 1e-5f, "入れていない側のミュートでは止まらない", fmt("%.3f", master(1)));
        p.voiceMutes[0].store(false);
    }
    {
        // 左右の VST の遅延が違っても揃う
        Rig r;
        DelayChain left(100), right(350);
        auto& p = r.engine->params;
        p.voiceSplit.store(true);
        p.eqOn.store(false);
        r.engine->setChainBeforeStart(Column::Voice, &left);
        r.engine->setChainBeforeStart(Column::VoiceRight, &right);
        r.prepare(48000.0, 128, 200, 200);
        check(r.engine->latencyInfo().v == 350, "V は大きい方", std::to_string(r.engine->latencyInfo().v));
        std::vector<float> ml(128, 0.0f), mr(128, 0.0f);
        long long atL = -1, atR = -1;
        for (int pos = 0; pos < 12800; pos += 128) {
            std::fill(ml.begin(), ml.end(), 0.0f);
            std::fill(mr.begin(), mr.end(), 0.0f);
            if (pos == 4800 / 128 * 128) {
                ml[10] = 1.0f;
                mr[10] = 1.0f;
            }
            stepLR(r, ml, mr);
            for (int i = 0; i < 128; ++i) {
                if (r.engine->tap(MasterOut)[0][i] > 0.5f && atL < 0)
                    atL = pos + i;
                if (r.engine->tap(MasterOut)[1][i] > 0.5f && atR < 0)
                    atR = pos + i;
            }
        }
        check(atL >= 0 && atL == atR, "左右が 1 サンプルもずれない", std::to_string(atL) + " / " + std::to_string(atR));
    }
    {
        // 動いている間に切り替える。声を絞ってから変わり、クリックが出ない
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> ml(128, 0.5f), mr(128, 0.25f);
        for (int i = 0; i < 100; ++i)
            stepLR(r, ml, mr);
        check(std::abs(r.engine->tap(MasterOut)[1][0] - 0.25f) < 1e-5f, "「1 つ」はステレオのまま");
        p.voiceSplit.store(true);
        float biggestJump = 0.0f, previous = r.engine->tap(MasterOut)[0][127];
        for (int i = 0; i < 100; ++i) {
            stepLR(r, ml, mr);
            for (int k = 0; k < 128; ++k) {
                const float v = r.engine->tap(MasterOut)[0][k];
                biggestJump = std::max(biggestJump, std::abs(v - previous));
                previous = v;
            }
        }
        check(biggestJump < 0.02f, "切り替えでクリックが出ない", fmt("最大の段差 %.4f", biggestJump));
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.5f) < 1e-5f && std::abs(r.engine->tap(MasterOut)[1][0] - 0.25f) < 1e-5f, "切り替えた後は左右のトラックから聞こえる");
        check(!r.engine->isSwapInProgress(Column::Voice), "切り替えが終わる");
        p.voiceSplit.store(false);
        for (int i = 0; i < 100; ++i)
            stepLR(r, ml, mr);
        check(std::abs(r.engine->tap(MasterOut)[0][0] - 0.5f) < 1e-5f && std::abs(r.engine->tap(MasterOut)[1][0] - 0.25f) < 1e-5f, "「1 つ」へ戻せる");
    }
}

// ずれを測る（仕様書 6.7・2.22）。録った音のどこにスイープがあるかを相関で求めて、差を出す
void testDirectMeasure()
{
    std::puts("ずれを測る（仕様書 6.7・2.22）");
    const double rate = 48000.0;
    const auto sweep = DirectMeasure::makeSweep(rate);
    const int total = static_cast<int>(rate * DirectMeasure::kRecordSeconds);
    const auto record = [&](DirectMeasure& m, int pcAt, int micAt, float micGain, float noiseLevel, bool poison) {
        std::mt19937 rng(7);
        std::normal_distribution<float> noise(0.0f, 1.0f);
        std::vector<float> mic(256), pcL(256), pcR(256);
        m.start();
        for (int pos = 0; pos < total; pos += 256) {
            for (int i = 0; i < 256; ++i) {
                const int s = pos + i;
                const float pcv = pcAt >= 0 && s >= pcAt && s - pcAt < static_cast<int>(sweep.size()) ? sweep[static_cast<size_t>(s - pcAt)] : 0.0f;
                const float micv = micAt >= 0 && s >= micAt && s - micAt < static_cast<int>(sweep.size()) ? micGain * sweep[static_cast<size_t>(s - micAt)] : 0.0f;
                pcL[static_cast<size_t>(i)] = pcv + 0.2f * std::sin(0.01f * static_cast<float>(s));   // ほかの PC の音も鳴っている
                pcR[static_cast<size_t>(i)] = pcv;
                mic[static_cast<size_t>(i)] = micv + noiseLevel * noise(rng);
                if (poison && s == 5000)
                    mic[static_cast<size_t>(i)] = std::numeric_limits<float>::quiet_NaN();
            }
            m.process(mic.data(), pcL.data(), pcR.data(), 256);
        }
    };
    DirectMeasure m;
    m.prepare(rate);
    record(m, 1234, 1234 + 4321, 0.05f, 0.01f, false);
    check(m.finished(), "決まった長さを録ったら終わる");
    auto r = m.analyze();
    check(r.pc.ok && r.pc.lag == 1234, "PC の音のスイープの位置", std::to_string(r.pc.lag) + " score " + std::to_string(r.pc.score));
    check(r.mic.ok && r.mic.lag == 1234 + 4321, "マイクのスイープの位置（−26 dB で雑音あり）", std::to_string(r.mic.lag) + " score " + std::to_string(r.mic.score));
    check(r.offset() == 4321, "差が PC の音を遅らせる量になる（90 ms）", std::to_string(r.offset()));
    // 山の鋭さを 1 ビットまで書き出す。FFT を 1 つにまとめた直し（最終チェック 1 回目の F8）の前と後で同じ字になる
    std::printf("    （参考）山の鋭さ %a / %a\n", r.pc.score, r.mic.score);
    m.acknowledge();
    record(m, 2000, -1, 0.0f, 0.01f, false);
    r = m.analyze();
    check(r.pc.ok && !r.mic.ok, "マイクに届かなければ失敗にする", "score " + std::to_string(r.mic.score));
    m.acknowledge();
    record(m, -1, -1, 0.0f, 0.01f, false);
    r = m.analyze();
    check(!r.pc.ok, "PC の音に届かなければ失敗にする", "score " + std::to_string(r.pc.score));
    m.acknowledge();
    record(m, 500, 500 + 9600, 0.05f, 0.01f, true);
    r = m.analyze();
    check(r.ok() && r.offset() == 9600, "数でない値が混ざっても測れる", std::to_string(r.offset()));
}

void testDirect(){
    std::puts("デスクトップ音声を直接（仕様書 6.7・7.5）");
    {
        // 式：A = X + N + Li + K/2 + V − E − Bp。時刻を読めない機材の Bp は 40 ms ＋ 1 ブロック − 30 ms
        const auto infoFor = [](int v, int e, int k) {
            DelayChain chainV(v), chainE(e);
            Rig r;
            r.engine->params.okeDirect.store(true);
            r.engine->params.directLatency.store(278);
            r.engine->params.measuredK.store(k);
            r.engine->setChainBeforeStart(Column::Voice, &chainV);
            r.engine->setChainBeforeStart(Column::Oke, &chainE);
            r.prepare(48000.0, 256, 287, 288);
            r.engine->pcInput().setHoldTarget(true);
            r.settle(0.3);
            return r.engine->latencyInfo();
        };
        auto i = infoFor(0, 0, 0);
        check(i.bp == 1920 + 256 - 1440, "時刻を読めないときの Bp は 40 ms ＋ 1 ブロック − 30 ms", std::to_string(i.bp));
        check(i.d == 0 && i.w == 171, "A が負なら声を遅らせる", "D " + std::to_string(i.d) + " W " + std::to_string(i.w));
        i = infoFor(480, 0, 0);
        check(i.d == 309 && i.w == 0, "声の VST の分だけPC の音を遅らせる", "D " + std::to_string(i.d) + " W " + std::to_string(i.w));
        i = infoFor(480, 100, 0);
        check(i.d == 209, "PC の音の VST の分は引く", "D " + std::to_string(i.d));
        i = infoFor(480, 0, 40);
        check(i.d == 329, "K は半分だけ足す（往復の値なので）", "D " + std::to_string(i.d));
    }
    {
        // 微調整 N はどちらの流し方にも足す（2.22。v0.27 まではデスクトップ音声を直接のときだけ）
        const auto dFor = [](bool direct, int trim) {
            DelayChain chainV(480), chainE(0);
            Rig r;
            r.engine->params.okeDirect.store(direct);
            r.engine->params.directLatency.store(278);
            r.engine->params.pcTrim.store(trim);
            r.engine->setChainBeforeStart(Column::Voice, &chainV);
            r.engine->setChainBeforeStart(Column::Oke, &chainE);
            r.prepare(48000.0, 256, 287, 288);
            r.engine->pcInput().setHoldTarget(true);
            r.settle(0.3);
            return r.engine->latencyInfo();
        };
        check(dFor(true, 96).d == 309 + 96, "デスクトップ音声を直接：微調整の分だけ PC の音を遅らせる", std::to_string(dFor(true, 96).d));
        check(dFor(true, -96).d == 309 - 96, "デスクトップ音声を直接：負の微調整で早める", std::to_string(dFor(true, -96).d));
        const int base = dFor(false, 0).d;
        check(base > 200 && dFor(false, 96).d == base + 96, "別の再生先から取る：微調整も効く", std::to_string(base) + " " + std::to_string(dFor(false, 96).d));
    }
    {
        // 押していたボタンは覚えたまま、二重になる音だけが止まる
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[OkePost].store(true);
        p.monitorOn[VoicePre].store(true);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.25f), ok(128, 0.125f);
        for (int i = 0; i < 100; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.outL[0] - 0.375f) < 1e-5f, "ふだんは声とPC の音が聞こえる", fmt("%.4f", r.outL[0]));
        p.okeDirect.store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.outL[0] - 0.25f) < 1e-5f, "PC の音は本体から聞こえなくなる", fmt("%.4f", r.outL[0]));
        check(p.monitorOn[OkePost].load(), "ボタンの状態は変えない");
        p.monitorOn[MasterOut].store(true);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.outL[0] - 0.25f) < 1e-5f, "マスターも聞こえない");
        check(r.engine->tap(MasterOut)[0][0] > 0.3f, "配信へのPC の音は止まらない", fmt("%.4f", r.engine->tap(MasterOut)[0][0]));
        p.monitorOn[MasterOut].store(false);
        p.okeDirect.store(false);
        for (int i = 0; i < 40; ++i)
            r.step(m.data(), ok.data());
        check(std::abs(r.outL[0] - 0.375f) < 1e-5f, "流し方を戻すと元に戻る", fmt("%.4f", r.outL[0]));
    }
    {
        // 時刻を読めない機材。歌う人を真似る。Windows が混ぜた音が Lw 後に機材から出て、それに合わせて声を出す
        const int block = 256, li = 287;
        const double fs = 48000.0;
        for (const double lwMs : {25.0, 35.8, 60.0}) {
            const double lw = lwMs / 1000.0;
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.okeDirect.store(true);
            p.directLatency.store(static_cast<int>((lw - 0.030) * fs + 0.5));
            r.prepare(fs, block, li, 288);
            r.engine->pcInput().setHoldTarget(true);

            // 1 パケットは 10 ms。混ぜた瞬間に受け取れて、中の位置ごとに鳴る時刻がずれる。
            // パケットの中の平均で Lw になるように、先頭のサンプルは Lw − 5 ms 後に鳴る
            const double headDelay = lw - 0.005;
            // バッファの量はゆっくり目標へ近づく（時定数は約 20 秒）。落ち着いた後で確かめる
            const long long clickSample = static_cast<long long>(fs * 240.0) + 1234;
            const double heardAt = static_cast<double>(clickSample) / fs + headDelay;
            const long long micIndex = static_cast<long long>(heardAt * fs + 0.5) + li;

            std::vector<float> packetL(480), packetR(480), mic(static_cast<size_t>(block)), outL(static_cast<size_t>(block)), outR(static_cast<size_t>(block));
            long long nextPacket = 0;
            long long voiceAt = -1, okeAt = -1;
            for (long long b = 0; b < static_cast<long long>(fs * 245.0) / block; ++b) {
                const double t = static_cast<double>(b * block) / fs;
                while (static_cast<double>(nextPacket) * 480.0 / fs <= t) {
                    std::fill(packetL.begin(), packetL.end(), 0.0f);
                    const long long first = nextPacket * 480;
                    if (clickSample >= first && clickSample < first + 480)
                        packetL[static_cast<size_t>(clickSample - first)] = 1.0f;
                    std::copy(packetL.begin(), packetL.end(), packetR.begin());
                    r.engine->pcInput().push(packetL.data(), packetR.data(), 480, static_cast<double>(nextPacket) * 480.0 / fs);
                    ++nextPacket;
                }
                for (int k = 0; k < block; ++k)
                    mic[static_cast<size_t>(k)] = b * block + k == micIndex ? 1.0f : 0.0f;
                r.engine->process(mic.data(), mic.data(), outL.data(), outR.data(), block, t);
                const float* v = r.engine->voiceBus()[0];
                const float* o = r.engine->okeBus()[0];
                for (int k = 0; k < block; ++k) {
                    if (v[k] > 0.5f && voiceAt < 0)
                        voiceAt = b * block + k;
                    if (o[k] > 0.5f && okeAt < 0)
                        okeAt = b * block + k;
                }
            }
            const double gapMs = static_cast<double>(voiceAt - okeAt) * 1000.0 / fs;
            check(voiceAt >= 0 && okeAt >= 0 && std::abs(gapMs) < 1.0, "時刻を読めなくても、聞こえたPC の音に合わせた声と配信のPC の音が揃う（Lw " + fmt("%.1f ms）", lwMs), fmt("ずれ %.2f ms", gapMs));
        }
    }
    {
        // Windows の時刻で揃える。Babyface Pro で記録した動きを真似る。
        //  ・機材の時計は PC の時計より +32 ppm 速い。音に付く時刻はこの時計に乗っている
        //  ・パケットの届く時刻は PC の 10 ms の刻みに乗るので、残量は 10 ms 単位で跳ねる
        //  ・1 パケットごとの時刻は ±3 ms 揺れる
        struct Sim {
            double asioPpm = 32.6;
            double endpointPpm = 32.6;
            double seconds = 60.0;
            double pauseAt = -1.0;     // 再生が止まる
            double pauseFor = 3.0;
            double stallAt = -1.0;     // 音のスレッドが止まる
            double stallFor = 0.8;
            bool stamps = true;
            bool positions = true;     // Windows の再生位置を渡す
            double stampLead = 0.020;  // 時刻が受け取りより先を指す長さ
        };
        struct Gap {
            double at;
            double ms;
        };
        struct Result {
            std::vector<Gap> gaps;
            PcInput::Stats stats;
            int bp = 0;
        };
        const auto simulate = [](const Sim& s) {
            const int block = 256, li = 279;
            const double fs = 48000.0;
            const double ea = s.asioPpm * 1e-6, ee = s.endpointPpm * 1e-6;
            const double stampLead = s.stampLead, beyondStamp = 0.010;
            static const double noise[8] = {1.1, -0.2, -0.2, -0.8, -0.9, -1.6, -2.6, 2.6};

            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.okeDirect.store(true);
            p.directLatency.store(static_cast<int>(beyondStamp * fs + 0.5));
            r.prepare(fs, block, li, 296);
            r.engine->pcInput().setHoldTarget(true);

            const long long pauseSample = s.pauseAt < 0.0 ? std::numeric_limits<long long>::max() : static_cast<long long>(s.pauseAt * fs);
            const auto deviceTime = [&](long long k) {
                double t = static_cast<double>(k) / fs / (1.0 + ee);
                if (k >= pauseSample)
                    t += s.pauseFor;
                return t;
            };
            const long long clickEvery = 24000;
            const auto clickSample = [&](long long m) { return (m + 1) * clickEvery + 1234; };
            const auto micPosition = [&](long long m) {
                const double heard = deviceTime(clickSample(m)) + stampLead + beyondStamp;
                return static_cast<long long>(std::llround(heard * fs * (1.0 + ea))) + li;
            };
            const auto arrival = [&](long long i) { return std::ceil(deviceTime((i + 1) * 480) / 0.01) * 0.01; };

            std::vector<float> packetL(480), packetR(480), mic(static_cast<size_t>(block)), outL(static_cast<size_t>(block)), outR(static_cast<size_t>(block));
            long long nextPacket = 0, nextMic = 0, nextClick = 0;
            std::vector<long long> voice, oke;
            long long voiceHold = 0, okeHold = 0;
            const long long blocks = static_cast<long long>(s.seconds * fs) / block;
            for (long long b = 0; b < blocks; ++b) {
                const double t = static_cast<double>(b * block) / fs / (1.0 + ea);
                while (arrival(nextPacket) <= t) {
                    std::fill(packetL.begin(), packetL.end(), 0.0f);
                    const long long first = nextPacket * 480;
                    while (clickSample(nextClick) < first)
                        ++nextClick;
                    if (clickSample(nextClick) < first + 480)
                        packetL[static_cast<size_t>(clickSample(nextClick) - first)] = 1.0f;
                    std::copy(packetL.begin(), packetL.end(), packetR.begin());
                    // 再開の直後の 3 パケットには途切れの印が付き、時刻は使えない（PcCapture が負の値で渡す）
                    const bool afterRestart = first >= pauseSample && first < pauseSample + 3 * 480;
                    const double stamp = s.stamps && !afterRestart ? deviceTime(first) + stampLead + noise[nextPacket % 8] / 1000.0 : -1.0;
                    // Windows の再生位置は止まっている間は進まない
                    const long long position = s.positions ? first : -1;
                    r.engine->pcInput().push(packetL.data(), packetR.data(), 480, arrival(nextPacket), stamp, position);
                    ++nextPacket;
                }
                if (s.stallAt >= 0.0 && t >= s.stallAt && t < s.stallAt + s.stallFor)
                    continue;
                for (int k = 0; k < block; ++k) {
                    const long long position = b * block + k;
                    while (micPosition(nextMic) < position)
                        ++nextMic;
                    if (micPosition(nextMic) == position) {
                        mic[static_cast<size_t>(k)] = 1.0f;
                        ++nextMic;
                    } else {
                        mic[static_cast<size_t>(k)] = 0.0f;
                    }
                }
                r.engine->process(mic.data(), mic.data(), outL.data(), outR.data(), block, t);
                const float* v = r.engine->voiceBus()[0];
                const float* o = r.engine->okeBus()[0];
                for (int k = 0; k < block; ++k) {
                    const long long position = b * block + k;
                    if (v[k] > 0.3f && position >= voiceHold) {
                        voice.push_back(position);
                        voiceHold = position + 4800;
                    }
                    if (o[k] > 0.3f && position >= okeHold) {
                        oke.push_back(position);
                        okeHold = position + 4800;
                    }
                }
            }
            Result out;
            size_t j = 0;
            for (const long long at : voice) {
                while (j + 1 < oke.size() && std::llabs(oke[j + 1] - at) < std::llabs(oke[j] - at))
                    ++j;
                if (!oke.empty() && std::llabs(oke[j] - at) < 9600)
                    out.gaps.push_back({static_cast<double>(at) / fs, static_cast<double>(at - oke[j]) * 1000.0 / fs});
            }
            out.stats = r.engine->pcInput().stats();
            out.bp = r.engine->latencyInfo().bp;
            return out;
        };
        const auto range = [](const Result& result, double from, double to) {
            double low = 1e9, high = -1e9;
            int count = 0;
            for (const auto& g : result.gaps)
                if (g.at >= from && g.at < to) {
                    low = std::min(low, g.ms);
                    high = std::max(high, g.ms);
                    ++count;
                }
            return std::make_tuple(low, high, count);
        };

        // 同じ機材。残量は 5 分ごとに 10 ms 跳ねるが、ずれは動かない
        {
            Sim s;
            s.seconds = 420.0;
            const auto result = simulate(s);
            const auto [low, high, count] = range(result, 10.0, s.seconds);
            check(result.stats.stamped, "Windows の時刻を使う");
            check(count > 700 && low > -1.0 && high < 1.0, "残量が跳ねても声とPC の音は 1 ms 以内で揃う", fmt("%.2f〜%.2f ms（", low, high) + std::to_string(count) + " 回）");
            check(result.stats.underruns == 0 && result.stats.overflows == 0, "音は切れない", std::to_string(result.stats.underruns));
            check(std::abs(result.stats.correctionPpm) < 40.0, "同じ機材なら速さをほとんど変えない", fmt("%.0f ppm", result.stats.correctionPpm));
            check(result.bp == static_cast<int>(result.stats.holdMs * 48.0 + 0.5), "Bp は時刻から読むまでの時間", std::to_string(result.bp));
        }
        // 再生が止まって始まっても、同じ位置に戻る
        {
            Sim s;
            s.seconds = 90.0;
            s.pauseAt = 40.0;
            const auto result = simulate(s);
            const auto [lowBefore, highBefore, countBefore] = range(result, 10.0, 40.0);
            const auto [lowAfter, highAfter, countAfter] = range(result, 43.1, 90.0);
            check(countBefore > 50 && lowBefore > -1.0 && highBefore < 1.0, "止まる前は揃っている", fmt("%.2f〜%.2f ms", lowBefore, highBefore));
            check(countAfter > 50 && lowAfter > -3.0 && highAfter < 3.0, "再開した直後から揃っている", fmt("%.2f〜%.2f ms（", lowAfter, highAfter) + std::to_string(countAfter) + " 回）");
            const auto [lowLate, highLate, countLate] = range(result, 70.0, 90.0);
            check(countLate > 20 && lowLate > -1.0 && highLate < 1.0, "しばらくすると 1 ms 以内に戻る", fmt("%.2f〜%.2f ms", lowLate, highLate));
            check(result.stats.underruns == 0, "再生が止まるのは音切れに数えない", std::to_string(result.stats.underruns));

            // 再生位置が渡らないドライバーでも、再開の後に揃う
            s.positions = false;
            const auto noPosition = simulate(s);
            const auto [lowNp, highNp, countNp] = range(noPosition, 70.0, 90.0);
            check(countNp > 20 && lowNp > -1.0 && highNp < 1.0, "再生位置がなくても再開の後に揃う", fmt("%.2f〜%.2f ms", lowNp, highNp));
        }
        // 再生先が別の機材で、時計が違う
        {
            Sim s;
            s.seconds = 240.0;
            s.endpointPpm = 92.6;
            const auto result = simulate(s);
            const auto [low, high, count] = range(result, 120.0, s.seconds);
            check(count > 200 && low > -1.5 && high < 1.5, "時計の違う再生先でも揃う", fmt("%.2f〜%.2f ms", low, high));
            check(std::abs(std::abs(result.stats.correctionPpm) - 60.0) < 25.0, "時計の違いは速さで埋める", fmt("%.0f ppm", result.stats.correctionPpm));
        }
        // 音のスレッドが止まっても、古い音を流し続けない
        {
            Sim s;
            s.seconds = 60.0;
            s.stallAt = 30.0;
            const auto result = simulate(s);
            const auto [low, high, count] = range(result, 32.0, 60.0);
            check(count > 40 && low > -3.0 && high < 3.0, "音のスレッドが 0.8 秒止まっても 2 秒以内に揃う", fmt("%.2f〜%.2f ms", low, high));
            check(result.stats.overflows >= 1, "飛ばした分は音切れに数える", std::to_string(result.stats.overflows));
        }
        // 時刻が受け取りよりずっと先を指す機材。読む時刻が付いた時刻より前になっても揃う
        {
            Sim s;
            s.seconds = 60.0;
            s.stampLead = 0.090;
            s.pauseAt = 30.0;
            const auto result = simulate(s);
            const auto [low, high, count] = range(result, 10.0, 30.0);
            const auto [lowAfter, highAfter, countAfter] = range(result, 45.0, 60.0);
            check(result.stats.holdSet && result.stats.holdMs < 0.0, "時刻から読むまでの時間は負にもなる", fmt("%.1f ms", result.stats.holdMs));
            check(count > 30 && low > -1.0 && high < 1.0, "負でも声とPC の音は揃う", fmt("%.2f〜%.2f ms", low, high));
            check(countAfter > 20 && lowAfter > -1.5 && highAfter < 1.5, "負でも再開の後に揃う", fmt("%.2f〜%.2f ms", lowAfter, highAfter));
        }
        // 時刻を読めないドライバー
        {
            Sim s;
            s.seconds = 30.0;
            s.stamps = false;
            const auto result = simulate(s);
            check(!result.stats.stamped && !result.gaps.empty(), "時刻がなければ残量で揃える", std::to_string(result.gaps.size()) + " 回");
        }
    }
}

void testDropoutWarning()
{
    std::puts("音切れの知らせ（仕様書 10.5）");
    DropoutWarning w;
    check(!w.update(0.0, 0), "最初は出さない");
    check(!w.update(1.0, 1) && !w.update(2.0, 2), "1 分に 2 回では出さない");
    check(w.update(3.0, 3), "1 分に 3 回で出す");
    check(w.update(30.0, 3), "続けて出す");
    check(w.update(62.0, 3), "最後の音切れから 1 分の間は出す");
    check(!w.update(63.5, 3), "1 分間起きなければ消す");
    DropoutWarning spread;
    bool shown = false;
    for (int i = 0; i < 20; ++i)
        shown = spread.update(i * 40.0, i) || shown;
    check(!shown, "ときどき起きるだけなら出さない");
    DropoutWarning burst;
    check(burst.update(5.0, 1000), "一度に多く起きたら出す");

    // 遅れがたまって追いつけなかった回だけを音切れと数える（仕様書 2.85）
    {
        constexpr double p = 512.0 / 48000.0;
        const auto count = [&](std::initializer_list<double> blocks) {
            LateBlockMeter m;
            int counted = 0;
            for (const double b : blocks)
                counted += m.feed(b * p, p) ? 1 : 0;
            return counted;
        };
        check(count({1.4, 0.3, 0.3}) == 0, "1 回だけ 1.4 倍かかっても、続く短い回で取り返せば数えない");
        check(count({1.6, 0.3}) == 1, "1 回で半ブロックより遅れたら数える");
        check(count({1.4, 0.3, 1.4, 0.3, 1.4, 0.3, 1.4, 0.3}) == 0, "長い回と短い回が交互なら数えない");
        int sustained = 0;
        {
            LateBlockMeter m;
            for (int i = 0; i < 60; ++i)
                sustained += m.feed(1.1 * p, p) ? 1 : 0;
        }
        check(sustained >= 9 && sustained <= 12, "1.1 倍が続くと数える（5 ブロックに 1 回ほど）", std::to_string(sustained));
        check(count({1.3, 1.3}) == 1, "続けて少し長いと数える");
        check(count({0.5, 0.9, 0.99}) == 0, "間に合っていれば数えない");
        LateBlockMeter bad;
        check(!bad.feed(std::nan(""), p) && !bad.feed(1.0, 0.0) && bad.debt() == 0.0, "壊れた値は数えない");
    }
}

void testKeys()
{
    std::puts("サイドチェインに渡す音（仕様書 9.5）");
    // 処理のたびに渡された音を読む部品
    class KeyReader final : public AudioChain {
    public:
        KeyReader(const MixerEngine& engine, int source) : engine_(engine), source_(source) {}
        void process(float* const*, int) override { seen = engine_.keyBuffer(source_)[1][0]; }
        int latencySamples() const override { return 0; }
        bool hasActiveProcessing() const override { return true; }
        float seen = -1.0f;

    private:
        const MixerEngine& engine_;
        int source_;
    };

    Rig r;
    auto& p = r.engine->params;
    p.eqOn.store(false);
    KeyReader voicePost(*r.engine, KeyVoicePost), okeInMaster(*r.engine, KeyOke), sendInVoice(*r.engine, KeySend1), voicePreInMaster(*r.engine, KeyVoicePre);
    (void) voicePost;
    DelayChain send(0, 0.5f);
    p.sendAmount[0][0].store(1.0f);
    r.engine->setChainBeforeStart(sendColumn(0), &send);
    r.engine->setChainBeforeStart(Column::Voice, &sendInVoice);
    r.engine->setChainBeforeStart(Column::Master, &okeInMaster);
    r.prepare(48000.0, 128, 200, 200);
    std::vector<float> m(128, 0.25f), ok(128, 0.125f);
    for (int i = 0; i < 100; ++i)
        r.step(m.data(), ok.data());
    check(okeInMaster.seen == 0.125f, "マスターの VST はPC の音を同じブロックで読める", fmt("%.4f", okeInMaster.seen));

    // 声の VST から後の列を読むと 1 ブロック前の音になる。ループにならない
    const float before = sendInVoice.seen;
    check(std::abs(before - 0.125f) < 1e-5f, "声の VST からセンドの戻りを読める（1 ブロック前）", fmt("%.4f", before));
    check(r.engine->keyBuffer(KeyNone) == nullptr, "「なし」には音がない");
    check(r.engine->keyBuffer(KeyVoicePost)[0][0] == 0.25f, "声（VST 後）を読める");
    check(r.engine->keyBuffer(KeyVoicePre)[0][0] == 0.25f, "声（VST 前）を読める");
    check(r.engine->keyBuffer(KeyRightPre)[0][0] == 0.0f, "「1 つ」の間は右の音がない");
}

// 最適化で音が変わっていないこと（モノのマイクの左だけの計算と、空のセンドの飛ばし）
void testOptimizedSameBits()
{
    std::puts("最適化で音が変わらない");
    // 左右が同じ間、違う間、また同じ間。左だけ計算した版と、全部計算した版がビット単位で同じ
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        ChannelStrip fast, full;
        full.setTwinAllowedForTest(false);
        StripParams p;
        p.on.store(true);
        p.compReduction.store(30.0f);
        p.deEssThresholdDb.store(-40.0f);
        fast.prepare(rate, 256);
        full.prepare(rate, 256);
        std::vector<float> a0(256), a1(256), b0(256), b1(256);
        unsigned noise = 1u;
        long long position = 0;
        bool same = true;
        for (int b = 0; b < 3000 && same; ++b) {
            const bool twin = b < 1000 || b >= 2000;
            for (int i = 0; i < 256; ++i, ++position) {
                noise = noise * 1664525u + 1013904223u;
                const float n = 0.1f * (static_cast<float>(noise >> 8) / 8388608.0f - 1.0f);
                const float s = 0.3f * std::sin(static_cast<float>(position % 100000) * 0.4f) + n;
                a0[static_cast<size_t>(i)] = b0[static_cast<size_t>(i)] = s;
                a1[static_cast<size_t>(i)] = b1[static_cast<size_t>(i)] = twin ? s : 0.5f * s - n;
            }
            float* fastIo[2] = {a0.data(), a1.data()};
            float* fullIo[2] = {b0.data(), b1.data()};
            fast.process(fastIo, 256, p);
            full.process(fullIo, 256, p);
            same = std::memcmp(a0.data(), b0.data(), 256 * sizeof(float)) == 0 && std::memcmp(a1.data(), b1.data(), 256 * sizeof(float)) == 0;
        }
        check(same, "モノのマイクで右を省いても、左右が違う音が来ても、全部計算したときと同じ音", fmt("%.0f Hz", rate));
    }

    // 壊れた音の見張りは前と同じ判定
    {
        std::vector<float> l(37, 0.25f), r(37, -0.25f);
        const float* io[2] = {l.data(), r.data()};
        check(isFiniteBlock(io, 37), "ふつうの音は壊れていない");
        check(isFiniteBlock(io, 0), "空のブロックは壊れていない");
        for (const float bad : {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
            for (const int at : {0, 3, 4, 35, 36}) {
                l[static_cast<size_t>(at)] = bad;
                check(!isFiniteBlock(io, 37), "壊れた音を見つける（左）", std::to_string(at));
                l[static_cast<size_t>(at)] = 0.25f;
                r[static_cast<size_t>(at)] = bad;
                check(!isFiniteBlock(io, 37), "壊れた音を見つける（右）", std::to_string(at));
                r[static_cast<size_t>(at)] = -0.25f;
            }
        l[5] = 1e-40f;   // 非正規化数も壊れていない
        check(isFiniteBlock(io, 37), "とても小さい値は壊れていない");
        // VST が丸めの向きを変えたままでも、ふつうの音を壊れたと見ない（x - x が -0 になる）
        const auto before = std::fegetround();
        std::fesetround(FE_DOWNWARD);
        const bool roundedDown = isFiniteBlock(io, 37);
        std::fesetround(before);
        check(roundedDown, "丸めの向きが変わっていてもふつうの音は壊れていない");
    }

    // 空の並びのセンドは計算を飛ばす。並びを入れ替えると元どおり鳴る。種類も替えられる
    {
        class EmptyChain final : public AudioChain {
        public:
            void process(float* const*, int) override { ++calls; }
            int latencySamples() const override { return 0; }
            bool hasActiveProcessing() const override { return false; }
            bool isEmpty() const override { return true; }
            int calls = 0;
        };
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.sendAmount[0][0].store(1.0f);
        EmptyChain empty;
        DelayChain pass(0);
        r.engine->setChainBeforeStart(Column::Aux, &empty);
        r.prepare(48000.0, 64, 200, 200);
        std::vector<float> m(64);
        double phase = 0.0;
        const auto sineBlock = [&] {
            for (int i = 0; i < 64; ++i) {
                m[static_cast<size_t>(i)] = static_cast<float>(0.25 * std::sin(phase));
                phase += 2.0 * 3.14159265358979323846 * 440.0 / 48000.0;
            }
        };
        for (int b = 0; b < 200; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
        }
        check(empty.calls == 0, "空の並びのセンドは計算しない", std::to_string(empty.calls));
        r.engine->requestChainSwap(Column::Aux, &pass);
        float wet = 0.0f;
        for (int b = 0; b < 2000; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
            if (b > 1000)
                for (int i = 0; i < 64; ++i)
                    wet = std::max(wet, std::abs(r.engine->tap(ReverbReturn)[0][i]));
        }
        check(wet > 0.2f, "空の並びへ VST を入れると鳴る", fmt("%.3f", wet));
        r.engine->requestChainSwap(Column::Aux, &empty);
        for (int b = 0; b < 2000; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
        }
        wet = 0.0f;
        const int callsBefore = empty.calls;
        for (int b = 0; b < 100; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
            for (int i = 0; i < 64; ++i)
                wet = std::max(wet, std::abs(r.engine->tap(ReverbReturn)[0][i]));
        }
        check(wet == 0.0f && empty.calls == callsBefore, "外すと無音で、また計算しなくなる", fmt("%.5f", wet));
        // 空のセンドを別の種類へ替えても待たされない
        p.slotKind[0].store(SlotPad);
        for (int b = 0; b < 3; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
        }
        check(r.engine->slotKindNow(0) == SlotPad, "空のセンドの種類はすぐ替わる");
        p.slotKind[0].store(SlotSend);
        for (int b = 0; b < 400; ++b) {
            sineBlock();
            r.step(m.data(), nullptr);
        }
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
        (void) r.engine->takeRetiredChain(Column::Aux);
    }
}

void testRealtimeSafety()
{
    std::puts("音のスレッドの決まり");
    auto shared = std::make_unique<SharedAudio>();
    DelayChain v(100), a(50), e(200), m(30), right(40), s2(10), s3(20), s4(30);
    DelayChain swapIn(300);
    Rig r;
    r.engine->setChainBeforeStart(Column::Voice, &v);
    r.engine->setChainBeforeStart(Column::Aux, &a);
    r.engine->setChainBeforeStart(Column::Oke, &e);
    r.engine->setChainBeforeStart(Column::Master, &m);
    r.engine->setChainBeforeStart(Column::VoiceRight, &right);
    r.engine->setChainBeforeStart(sendColumn(1), &s2);
    r.engine->setChainBeforeStart(sendColumn(2), &s3);
    r.engine->setChainBeforeStart(sendColumn(3), &s4);
    for (auto& strip : r.engine->params.sendAmount)
        for (auto& amount : strip)
            amount.store(0.5f);
    r.prepare(48000.0, 256, 300, 300, shared.get());
    std::vector<float> ml(256, 0.1f), mr(256, 0.1f), ol(256), orr(256), pl(480, 0.2f), pr(480, 0.2f);
    double t = 0.0, nextPacket = 0.0;
    auto& bgm = r.engine->bgm();
    bgm.hasAudio.store(true);
    std::vector<float> bgmFrames(4096, 0.1f);
    r.engine->params.bgmTransport.store(BgmPlayer::Playing);
    r.engine->params.extraActive.store(true);
    r.engine->params.extraVoiceOnly.store(true);
    // チャンネルストリップと足した列も動かす（仕様書 5.9・5.10）
    r.engine->params.stripFx[0].on.store(true);
    r.engine->params.stripFx[0].compReduction.store(50.0f);
    r.engine->params.stripFx[1].on.store(true);
    PadSound padSound;
    padSound.left.assign(4800, 0.1f);
    padSound.right.assign(4800, 0.1f);
    r.engine->pads(2).setSound(0, &padSound);

    g_allocations.store(0);
    g_countAllocations.store(true);
    for (int b = 0; b < 12000; ++b) {
        // BGM を流したまま。読み込みの側の動きもここで確かめる
        if (bgm.buffered() < 48000 && bgm.freeFrames() >= 4096)
            bgm.push(bgmFrames.data(), bgmFrames.data(), 4096);
        if (b == 500)
            r.engine->params.bgmTransport.store(BgmPlayer::Paused);
        if (b == 600)
            r.engine->params.bgmTransport.store(BgmPlayer::Stopped);
        if (b == 700 && bgm.takeRewind()) {
            bgm.flush();
            bgm.finishRewind();
        }
        if (b == 800)
            r.engine->params.bgmTransport.store(BgmPlayer::Playing);
        if (b == 900)
            r.engine->params.sendMutes[0].store(true);
        if (b == 950)
            r.engine->params.slotKind[1].store(SlotInput);
        if (b == 960)
            r.engine->params.inputSendAmount[1][0].store(0.5f);
        if (b == 970)
            r.engine->params.slotKind[2].store(SlotPad);
        // 音合わせ（2.66）と知らせの音（2.64）も確保とロックなしで動く
        if (b == 1000) {
            r.engine->params.soundCheckRun.fetch_add(1);
            r.engine->params.soundCheckOn.store(true);
        }
        if (b == 1100 || b == 1400)
            r.engine->params.muteChime.fetch_add(1);
        if (b == 3000)
            r.engine->params.soundCheckOn.store(false);
        if (b == 975)
            r.engine->params.slotEqOn[2].store(true);
        if (b == 976)
            r.engine->params.bgmEqOn.store(true);
        if (b == 977)
            r.engine->params.bgmMute.store(true);
        if (b == 978)
            r.engine->params.bgmMute.store(false);
        if (b == 979)
            r.engine->params.stripFx[stripFxOfVoice(0)].limiterOn.store(true);
        if (b == 980)
            r.engine->params.stripFx[stripFxOfVoice(0)].reverbAmount.store(0.5f);
        if (b == 985)
            r.engine->params.stripFx[stripFxOfSlot(1)].reverbAmount.store(0.5f);
        if (b == 1200)
            r.engine->params.stripFx[stripFxOfVoice(0)].reverbSeconds.store(3.0f);
        if (b == 1400)
            r.engine->params.stripFx[stripFxOfVoice(0)].reverbAmount.store(0.0f);
        if (b == 1500)
            r.engine->params.stripFx[stripFxOfVoice(0)].reverbAmount.store(0.25f);
        if (b % 200 == 0)
            r.engine->pads(2).trigger(0);
        if (b == 11000)
            r.engine->params.slotKind[1].store(SlotSend);
        if (b == 5000)
            r.engine->params.voiceSplit.store(true);
        if (b == 6000)
            r.engine->params.pan[0].store(0.0f);
        if (b == 7000)
            r.engine->params.voiceMutes[1].store(true);
        if (b == 8000)
            r.engine->params.okeDirect.store(true);
        if (b == 9000)
            r.engine->params.directLatency.store(2400);
        if (b == 10000)
            r.engine->params.voiceSplit.store(false);
        while (nextPacket <= t) {
            r.engine->pcInput().push(pl.data(), pr.data(), 480, nextPacket);
            nextPacket += 0.010;
        }
        if (b == 1000)
            r.engine->params.eqOn.store(false);
        if (b == 2000) {
            r.engine->params.monitorOn[OkePre].store(true);
            r.engine->params.monitorOn[OkePost].store(false);
        }
        if (b == 3000)
            r.engine->params.voiceMute.store(true);
        if (b == 4000)
            r.engine->requestChainSwap(Column::Voice, &swapIn);
        r.engine->process(ml.data(), mr.data(), ol.data(), orr.data(), 256, t);
        t += 256.0 / 48000.0;
    }
    g_countAllocations.store(false);
    check(g_allocations.load() == 0, "process の中でメモリを確保しない", std::to_string(g_allocations.load()) + " 回");
    (void) r.engine->takeRetiredChain(Column::Voice);
}

void testCpu()
{
    std::puts("負荷");
    auto shared = std::make_unique<SharedAudio>();
    Rig r;
    r.prepare(48000.0, 128, 300, 300, shared.get());
    std::vector<float> ml(128), mr(128), ol(128), orr(128), pl(480), pr(480);
    for (int i = 0; i < 128; ++i)
        ml[static_cast<size_t>(i)] = mr[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(i * 0.05));
    for (int i = 0; i < 480; ++i)
        pl[static_cast<size_t>(i)] = pr[static_cast<size_t>(i)] = static_cast<float>(0.2 * std::sin(i * 0.03));
    const double seconds = 20.0;
    const long long blocks = static_cast<long long>(seconds * 48000.0 / 128.0);
    double t = 0.0, nextPacket = 0.0;
    const auto start = std::chrono::steady_clock::now();
    for (long long b = 0; b < blocks; ++b) {
        while (nextPacket <= t) {
            r.engine->pcInput().push(pl.data(), pr.data(), 480, nextPacket);
            nextPacket += 0.010;
        }
        r.engine->process(ml.data(), mr.data(), ol.data(), orr.data(), 128, t);
        t += 128.0 / 48000.0;
    }
    const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    const double percent = used / seconds * 100.0;
#ifdef __SANITIZE_ADDRESS__
    // AddressSanitizer の版は遅いので、負荷の判定はしない
    std::printf("  skip 負荷の判定（AddressSanitizer のバージョン） %.2f %%\n", percent);
#else
    check(percent <= 2.0, "VST を除いて 1 コアの 2 % 以下（48 kHz・128）", fmt("%.2f %%", percent));
#endif
}

// アプリごとの配信の音量（仕様書 2.56）
void testPcAppVolume()
{
    std::puts("アプリごとの配信の音量（仕様書 2.56）");
    constexpr double rate = 48000.0;
    constexpr int packet = 480;
    constexpr double packetSeconds = packet / rate;
    const std::vector<float> one(packet * 2, 0.25f);
    const auto drain = [](PcAppBus& bus, double now, std::vector<float>& out) {
        std::vector<float> l(8192), r(8192);
        double stamp = 0.0;
        for (;;) {
            const int got = bus.take(l.data(), r.data(), 8192, now, stamp);
            if (got <= 0)
                break;
            out.insert(out.end(), l.begin(), l.begin() + got);
        }
    };
    constexpr double t0 = 1000.0;
    const size_t settle = static_cast<size_t>(rate * 0.04);

    // 引数なしと 1 倍は 1 ビットも同じ
    {
        PcAppBus a, b;
        a.prepare(rate);
        b.prepare(rate);
        PcAppBus::Stream sa, sb;
        std::vector<float> left, right;
        for (int i = 0; i < 100; ++i) {
            const double stamp = t0 + i * packetSeconds;
            a.add(sa, one.data(), packet, stamp, stamp + 0.0101);
            b.add(sb, one.data(), packet, stamp, stamp + 0.0101, 1.0f);
            drain(a, stamp + 0.0101, left);
            drain(b, stamp + 0.0101, right);
        }
        check(!left.empty() && left == right, "0 dB は前と 1 ビットも同じ");
    }
    // −6 dB と −∞。流れごとに別に掛かる
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream a, b;
        std::vector<float> out;
        for (int i = 0; i < 100; ++i) {
            const double stamp = t0 + i * packetSeconds;
            bus.add(a, one.data(), packet, stamp, stamp + 0.0101, 0.5f);
            bus.add(b, one.data(), packet, stamp, stamp + 0.0101, 0.0f);
            drain(bus, stamp + 0.0101, out);
        }
        bool half = out.size() > settle;
        for (size_t i = settle; i < out.size(); ++i)
            half = half && std::abs(out[i] - 0.125f) < 1e-6f;
        check(half, "片方 0.5 倍・もう片方 −∞ で 0.125 になる", fmt("%.5f", out.empty() ? 0.0 : static_cast<double>(out.back())));
    }
    // 動かしても段差なし
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream s;
        std::vector<float> out;
        for (int i = 0; i < 100; ++i) {
            const double stamp = t0 + i * packetSeconds;
            const float volume = i < 50 ? 1.0f : 0.25f;
            bus.add(s, one.data(), packet, stamp, stamp + 0.0101, volume);
            drain(bus, stamp + 0.0101, out);
        }
        float biggest = 0.0f;
        for (size_t i = settle + 1; i < out.size(); ++i)
            biggest = std::max(biggest, std::abs(out[i] - out[i - 1]));
        check(biggest < 0.25f * 0.75f / 480.0f * 1.5f, "音量を動かすと 1 かたまりで移り、段差が出ない", fmt("%.6f", biggest));
        check(std::abs(out.back() - 0.0625f) < 1e-6f, "動かした後は新しい音量のまま");
    }
    // 最初のかたまりは今の値から始める。0 や 1 から動かすと張り替えのたびに揺れる
    {
        PcAppBus::Stream s;
        PcAppBus bus;
        bus.prepare(rate);
        std::vector<float> out;
        for (int i = 0; i < 50; ++i) {
            const double stamp = t0 + i * packetSeconds;
            bus.add(s, one.data(), packet, stamp, stamp + 0.0101, 0.5f);
            drain(bus, stamp + 0.0101, out);
        }
        float biggest = 0.0f;
        for (size_t i = settle; i < out.size(); ++i)
            biggest = std::max(biggest, std::abs(out[i] - 0.125f));
        check(biggest < 1e-6f, "最初のかたまりから今の音量", fmt("%.6f", biggest));
    }
    // 張り替えの間も足し算はスライダーの値のまま
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream oldStream, fresh;
        fresh.waitForCrossfade = true;
        std::vector<float> out;
        bool started = false;
        for (int i = 0; i < 100; ++i) {
            const double stamp = t0 + i * packetSeconds;
            if (i == 50) {
                bus.crossfade(fresh, oldStream, stamp, stamp + 0.0101, packet);
                started = true;
            }
            bus.add(oldStream, one.data(), packet, stamp, stamp + 0.0101, 0.5f);
            if (started)
                bus.add(fresh, one.data(), packet, stamp, stamp + 0.0101, 0.5f);
            drain(bus, stamp + 0.0101, out);
        }
        float biggest = 0.0f;
        for (size_t i = settle; i < out.size(); ++i)
            biggest = std::max(biggest, std::abs(out[i] - 0.125f));
        check(biggest < 1e-5f, "張り替えの間も音量はスライダーの値のまま", fmt("%.6f", biggest));
    }
    // 無音のかたまりの間に動かしても、次の音は新しい値から始まる
    {
        PcAppBus bus;
        bus.prepare(rate);
        PcAppBus::Stream s;
        std::vector<float> out;
        for (int i = 0; i < 100; ++i) {
            const double stamp = t0 + i * packetSeconds;
            const bool silent = i >= 40 && i < 60;
            bus.add(s, silent ? nullptr : one.data(), packet, stamp, stamp + 0.0101, i < 50 ? 1.0f : 0.5f);
            drain(bus, stamp + 0.0101, out);
        }
        float afterSilence = 0.0f;
        const size_t resume = out.size() - static_cast<size_t>(38 * packet);
        for (size_t i = resume; i < out.size(); ++i)
            afterSilence = std::max(afterSilence, std::abs(out[i]));
        check(std::abs(afterSilence - 0.125f) < 1e-6f, "無音の間に動かしても次の音は新しい音量から", fmt("%.5f", static_cast<double>(afterSilence)));
    }
    // 子のアプリが親の流れに入っているのを知らせる
    {
        std::vector<AppProcess> all;
        const auto proc = [](unsigned long pid, unsigned long parent, const wchar_t* exe) {
            AppProcess p;
            p.pid = pid;
            p.parent = parent;
            p.session = 1;
            p.exe = exe;
            return p;
        };
        all.push_back(proc(100, 1, L"steam.exe"));
        all.push_back(proc(200, 100, L"game.exe"));
        all.push_back(proc(300, 1, L"discord.exe"));
        std::unordered_map<size_t, size_t> inside;
        const auto targets = chooseAppTargets(all, 999, 1, {L"steam.exe", L"game.exe", L"discord.exe"}, 32, &inside);
        check(targets.size() == 2, "親と子を両方選ぶと親だけ開く");
        check(inside.size() == 1 && inside.count(1) == 1 && inside.at(1) == 0, "子のアプリは親の流れに入っていると分かる");
        inside.clear();
        chooseAppTargets(all, 999, 1, {L"game.exe", L"discord.exe"}, 32, &inside);
        check(inside.empty(), "親を選んでいなければ入っていない");
    }
    // アプリのトラックのアプリの親子は PC の音で開かない（仕様書 2.122）
    {
        std::vector<AppProcess> all;
        const auto proc = [](unsigned long pid, unsigned long parent, const wchar_t* exe) {
            AppProcess p;
            p.pid = pid;
            p.parent = parent;
            p.session = 1;
            p.exe = exe;
            return p;
        };
        all.push_back(proc(1, 0, L"explorer.exe"));
        all.push_back(proc(100, 1, L"steam.exe"));
        all.push_back(proc(150, 100, L"steamwebhelper.exe"));
        all.push_back(proc(200, 100, L"game.exe"));
        all.push_back(proc(250, 200, L"gamehelper.exe"));
        all.push_back(proc(300, 1, L"discord.exe"));
        all.push_back(proc(400, 1, L"chrome.exe"));
        all.push_back(proc(401, 400, L"chrome.exe"));
        const auto pids = [](const std::vector<AppTarget>& t) {
            std::vector<unsigned long> out;
            for (const auto& x : t)
                out.push_back(x.pid);
            std::sort(out.begin(), out.end());
            return out;
        };
        const std::vector<std::wstring> everyone{L"steam.exe", L"steamwebhelper.exe", L"game.exe", L"gamehelper.exe", L"discord.exe", L"chrome.exe"};
        const auto without = [&](const std::wstring& column) {
            std::vector<std::wstring> keys;
            for (const auto& k : everyone)
                if (k != column)
                    keys.push_back(k);
            return keys;
        };
        // 子（ゲーム）をトラックに：起動役の Steam と、ゲームの子は開かない。Steam のほかの子・ほかのアプリは開く
        const std::vector<std::wstring> gameColumn{L"game.exe"};
        check(pids(chooseAppTargets(all, 999, 1, without(L"game.exe"), 32, nullptr, &gameColumn)) == std::vector<unsigned long>{150, 300, 400}, "子をトラックにすると起動役と子孫を開かない");
        // 親（Steam）をトラックに：ゲームと Steam の中の子は開かない
        const std::vector<std::wstring> steamColumn{L"steam.exe"};
        check(pids(chooseAppTargets(all, 999, 1, without(L"steam.exe"), 32, nullptr, &steamColumn)) == std::vector<unsigned long>{300, 400}, "親をトラックにすると子孫を開かない");
        // 孫をトラックに：親のゲームと起動役の Steam を開かない
        const std::vector<std::wstring> helperColumn{L"gamehelper.exe"};
        check(pids(chooseAppTargets(all, 999, 1, without(L"gamehelper.exe"), 32, nullptr, &helperColumn)) == std::vector<unsigned long>{150, 300, 400}, "孫をトラックにすると祖先を全部開かない");
        // 一覧に出さない explorer は祖先でも、その下のほかのアプリ（Chrome）は開く。同じ名前の子は今までどおり親だけ
        const std::vector<std::wstring> discordColumn{L"discord.exe"};
        check(pids(chooseAppTargets(all, 999, 1, without(L"discord.exe"), 32, nullptr, &discordColumn)) == std::vector<unsigned long>{100, 400}, "explorer の下のほかのアプリは開く（同じ名前の子は親だけ）");
        // トラックがなければ今までと同じ
        const std::vector<std::wstring> none;
        check(pids(chooseAppTargets(all, 999, 1, everyone, 32, nullptr, &none)) == pids(chooseAppTargets(all, 999, 1, everyone, 32)), "トラックがなければ今までと同じ");
        check(pids(chooseAppTargets(all, 999, 1, everyone, 32)) == std::vector<unsigned long>{100, 300, 400}, "トラックがなければ Steam の中のゲームは Steam の流れ");
        // 親子の数え方
        const auto family = familyOfColumns(all, 999, 1, gameColumn);
        check(family.count(200) == 1 && family.count(250) == 1 && family.count(100) == 1 && family.count(1) == 1 && family.count(150) == 0 && family.count(300) == 0, "親子はトラックのアプリ・祖先・子孫だけ");
        // 起動役の同じ名前の子は、起動役を開かないなら開く
        std::vector<AppProcess> sameName = all;
        sameName.push_back(proc(110, 100, L"steam.exe"));
        check(pids(chooseAppTargets(sameName, 999, 1, without(L"game.exe"), 32, nullptr, &gameColumn)) == std::vector<unsigned long>{110, 150, 300, 400}, "起動役を開かないときは同じ名前の子を開く");
        // 自分の親子はトラックの親子に数えない。親が循環していても止まる
        std::vector<AppProcess> looped{proc(10, 11, L"a.exe"), proc(11, 10, L"b.exe"), proc(12, 1, L"c.exe")};
        const std::vector<std::wstring> aColumn{L"a.exe"};
        check(pids(chooseAppTargets(looped, 999, 1, {L"b.exe", L"c.exe"}, 32, nullptr, &aColumn)) == std::vector<unsigned long>{12}, "親が循環していても止まる");
        // 別のセッションのプロセスはトラックのアプリに数えない
        std::vector<AppProcess> otherSession = all;
        for (auto& p : otherSession)
            if (p.exe == L"game.exe")
                p.session = 2;
        check(pids(chooseAppTargets(otherSession, 999, 1, without(L"game.exe"), 32, nullptr, &gameColumn)) == std::vector<unsigned long>{100, 300, 400}, "別のセッションのトラックのアプリは数えない");
    }
}

// 効果音と BGM の出力する場所（仕様書 2.62）。出力デバイスを選ぶと配信へ流さず、出力デバイスへ出す音へ回す
void testSlotDest()
{
    std::puts("効果音と BGM の出力する場所（仕様書 2.62）");
    constexpr int block = 128;
    const auto peakOf = [](const float* const* x) {
        float m = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < block; ++k)
                m = std::max(m, std::abs(x[c][k]));
        return m;
    };
    const auto basic = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.headphones.store(1.0f);
        for (auto& o : p.monitorOn)
            o.store(false);
        p.monitorOn[OkePre].store(true);   // PC の音をモニターで聞く形（6.2 の式）のまま経路だけを見る。消すと 6.7 の式になる（仕様書 2.129）
        for (auto& strip : p.sendAmount)
            for (auto& v : strip)
                v.store(0.0f);
    };
    // ポン出し
    {
        Rig r;
        auto& p = r.engine->params;
        basic(r);
        p.slotKind[2].store(SlotPad);
        p.slotEqOn[2].store(false);
        p.sendReturn[2].store(1.0f);
        p.monitorOn[static_cast<size_t>(sendReturnPoint(2))].store(true);
        p.slotDest[2].store(MixerEngine::kDestDevice);
        r.prepare(48000.0, block, 0, 0);   // BGM と効果音を声と揃える遅れ（2.82）を 0 にして、経路だけを見る
        PadSound sound;
        sound.left.assign(48000 * 4, 0.4f);
        sound.right = sound.left;
        r.engine->pads(2).setSound(0, &sound);
        for (int i = 0; i < 40; ++i)
            r.step(nullptr, nullptr);
        r.engine->pads(2).trigger(0);
        for (int i = 0; i < 40; ++i)
            r.step(nullptr, nullptr);
        check(std::abs(peakOf(r.engine->slotDeviceOutput(2)) - 0.4f) < 0.001f, "出力デバイスを選ぶと出力デバイスへ出す音に入る", fmt("%.3f", peakOf(r.engine->slotDeviceOutput(2))));
        check(peakOf(r.engine->tap(MasterOut)) == 0.0f, "配信には流れない");
        float heard = 0.0f;
        for (int k = 0; k < block; ++k)
            heard = std::max(heard, std::abs(r.outL[static_cast<size_t>(k)]));
        check(std::abs(heard - 0.4f) < 0.01f, "ヘッドホンにはモニターの行で今までどおり聞こえる", fmt("%.3f", heard));
        r.engine->meterSendL[2].readAndReset();
        r.step(nullptr, nullptr);
        check(r.engine->meterSendL[2].readAndReset() > 0.39f, "トラックのメーターも動く");
        check(peakOf(r.engine->slotDeviceOutput(3)) == 0.0f, "ほかの置き場の出力は無音");

        // 配信へ戻す。どちらの出力も 10 ms で移って段差を作らない。足しても大きく欠けない
        p.slotDest[2].store(MixerEngine::kDestStream);
        float worstStep = 0.0f, worstSum = 0.0f;
        float lastDev = r.engine->slotDeviceOutput(2)[0][block - 1], lastMaster = r.engine->tap(MasterOut)[0][block - 1];
        for (int i = 0; i < 10; ++i) {
            r.step(nullptr, nullptr);
            const float* const* dev = r.engine->slotDeviceOutput(2);
            const float* const* master = r.engine->tap(MasterOut);
            for (int k = 0; k < block; ++k) {
                worstStep = std::max({worstStep, std::abs(dev[0][k] - lastDev), std::abs(master[0][k] - lastMaster)});
                worstSum = std::max(worstSum, std::abs(dev[0][k] + master[0][k] - 0.4f));
                lastDev = dev[0][k];
                lastMaster = master[0][k];
            }
        }
        check(worstStep < 0.002f, "配信と出力デバイスの間は段差を作らずに移る", fmt("1 サンプルの差 %.4f", worstStep));
        check(worstSum < 0.05f, "移る間も足して大きく欠けない", fmt("%.4f", worstSum));
        check(peakOf(r.engine->slotDeviceOutput(2)) == 0.0f && std::abs(peakOf(r.engine->tap(MasterOut)) - 0.4f) < 0.001f, "配信に流れる音へ戻ると出力デバイスへは出さない");

        // 出力デバイスを替える間はどちらにも出さない
        p.slotDest[2].store(MixerEngine::kDestNone);
        for (int i = 0; i < 10; ++i)
            r.step(nullptr, nullptr);
        check(peakOf(r.engine->slotDeviceOutput(2)) == 0.0f && peakOf(r.engine->tap(MasterOut)) == 0.0f, "替える間は配信にも出力デバイスにも出さない");
        // ミュートは出力デバイスへ出す音も消す
        p.slotDest[2].store(MixerEngine::kDestDevice);
        p.sendMutes[2].store(true);
        for (int i = 0; i < 10; ++i)
            r.step(nullptr, nullptr);
        check(peakOf(r.engine->slotDeviceOutput(2)) == 0.0f, "ミュートで出力デバイスからも消える");
        p.sendMutes[2].store(false);
        r.engine->pads(2).setSound(0, nullptr);
        r.step(nullptr, nullptr);
    }
    // BGM
    {
        Rig r;
        auto& p = r.engine->params;
        basic(r);
        p.slotKind[3].store(SlotJukebox);
        p.bgmGain.store(1.0f);
        p.bgmEqOn.store(false);
        p.monitorOn[BgmOut].store(true);
        p.bgmDest.store(MixerEngine::kDestDevice);
        r.prepare(48000.0, block, 200, 200);
        std::vector<float> x(static_cast<size_t>(BgmPlayer::kCapacity) / 2, 0.3f);
        auto& bgm = r.engine->bgm();
        bgm.hasAudio.store(true);
        bgm.push(x.data(), x.data(), static_cast<int>(x.size()));
        p.bgmTransport.store(BgmPlayer::Playing);
        for (int i = 0; i < 300; ++i)
            r.step(nullptr, nullptr);
        check(std::abs(peakOf(r.engine->slotDeviceOutput(3)) - 0.3f) < 0.001f, "BGM はジュークボックスの置き場の出力デバイスへ出す音に入る", fmt("%.3f", peakOf(r.engine->slotDeviceOutput(3))));
        check(peakOf(r.engine->tap(MasterOut)) == 0.0f, "BGM も配信には流れない");
        check(peakOf(r.engine->tap(BgmOut)) > 0.29f, "モニターの行には今までどおり届く");
        check(peakOf(r.engine->slotDeviceOutput(2)) == 0.0f, "ほかの置き場の出力は無音");
        p.bgmDest.store(MixerEngine::kDestStream);
        for (int i = 0; i < 10; ++i)
            r.step(nullptr, nullptr);
        check(peakOf(r.engine->slotDeviceOutput(3)) == 0.0f && std::abs(peakOf(r.engine->tap(MasterOut)) - 0.3f) < 0.001f, "BGM を配信に流れる音へ戻せる");
    }
}

// 出力の列（仕様書 2.57）は 2.80 でやめた。前の保存に残っていても入力の列として動く
void testOutputColumn()
{
    std::puts("出力のトラックの名残（仕様書 2.80）");
    constexpr int slot = 2;
    const auto index = static_cast<size_t>(slot);
    constexpr int block = 128;
    std::vector<float> silence(block, 0.0f);

    check(engineSlotKind(SlotOutput) == SlotInput && engineSlotKind(SlotSend) == SlotSend && engineSlotKind(SlotPad) == SlotPad, "前の保存の出力のトラックはエンジンには入力のトラックとして渡す");

    // 入力の列は内蔵 EQ を通らない。保存の値が ON でも音は変わらない
    const auto sinePeak = [&](Rig& rig) {
        float* const* in = rig.engine->slotInputBuffer(slot);
        double phase = 0.0;
        float peak = 0.0f;
        for (int b = 0; b < 400; ++b) {
            for (int i = 0; i < block; ++i) {
                in[0][i] = in[1][i] = 0.25f * static_cast<float>(std::sin(phase));
                phase += 2.0 * 3.14159265358979 * 1500.0 / 48000.0;
            }
            rig.step(silence.data(), silence.data());
            if (b > 200)
                for (int i = 0; i < block; ++i)
                    peak = std::max(peak, std::abs(rig.engine->tap(MasterOut)[0][i]));
        }
        return peak;
    };
    Rig input;
    auto& q = input.engine->params;
    q.eqOn.store(false);
    q.slotKind[index].store(engineSlotKind(SlotOutput));
    q.slotEqOn[index].store(true);
    input.prepare(48000.0, block, 200, 200);
    const float peak = sinePeak(input);
    check(std::abs(peak - 0.25f) < 0.005f, "入力のトラックは内蔵 EQ を通らない", fmt("%.4f", peak));
}

// 最適化で音が変わらないことを確かめる（--hash）。声の部品・センド・入力の列・PC の音・OBS へ送る音を全部通して、音のハッシュと時間を出す
void audioHash()
{
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        const int block = 128;
        auto shared = std::make_unique<SharedAudio>();
        Rig r;
        auto& p = r.engine->params;
        auto& voice = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        voice.on.store(true);
        voice.compReduction.store(40.0f);
        voice.compGainDb.store(6.0f);
        voice.deEssThresholdDb.store(-30.0f);
        voice.reverbAmount.store(0.3f);
        voice.reverbOn.store(true);
        voice.limiterOn.store(true);
        p.sendAmount[0][0].store(0.5f);
        p.slotKind[1].store(SlotInput);
        p.sendReturn[1].store(0.5f);
        p.inputSendAmount[1][0].store(0.25f);
        p.monitorOn[VoicePre].store(true);
        DelayChain send(64);
        r.engine->setChainBeforeStart(Column::Aux, &send);
        r.prepare(rate, block, 300, 300, shared.get());
        r.engine->pcInput().prepare(44100.0, rate, block);
        std::vector<float> ml(static_cast<size_t>(block)), mr(static_cast<size_t>(block)), ol(static_cast<size_t>(block)), orr(static_cast<size_t>(block)), pl(441), pr(441);
        unsigned noise = 12345u;
        long long position = 0;
        uint64_t hash = 14695981039346656037ull;
        const auto mixIn = [&hash](const float* x, int n) {
            for (int i = 0; i < n; ++i) {
                const float v = x[i] + 0.0f;
                uint32_t bits;
                std::memcpy(&bits, &v, 4);
                hash = (hash ^ bits) * 1099511628211ull;
            }
        };
        const long long blocks = static_cast<long long>(20.0 * rate / block);
        double t = 0.0, nextPacket = 0.0;
        double used = 0.0;
        for (long long b = 0; b < blocks; ++b) {
            for (int i = 0; i < block; ++i, ++position) {
                noise = noise * 1664525u + 1013904223u;
                const float n = 0.02f * (static_cast<float>(noise >> 8) / 8388608.0f - 1.0f);
                const float burst = (position / static_cast<long long>(rate * 0.3)) % 2 == 0 ? 0.3f : 0.002f;
                const float s = burst * std::sin(static_cast<float>(position % 100000) * 0.05f) + n;
                ml[static_cast<size_t>(i)] = s;
                // 前半はモノのマイク、後半だけ左右が違う
                mr[static_cast<size_t>(i)] = b < blocks / 2 ? s : s * 0.5f + n;
            }
            // 途中で左右別と 1 つを行き来する
            if (b == blocks * 3 / 4)
                p.voiceSplit.store(true);
            if (b == blocks * 7 / 8)
                p.voiceSplit.store(false);
            while (nextPacket <= t) {
                for (int i = 0; i < 441; ++i)
                    pl[static_cast<size_t>(i)] = pr[static_cast<size_t>(i)] = 0.2f * std::sin(static_cast<float>((static_cast<long long>(nextPacket * 100.0 + 0.5) * 441 + i) % 100000) * 0.03f);
                r.engine->pcInput().push(pl.data(), pr.data(), 441, nextPacket);
                nextPacket += 0.010;
            }
            float* const* in = r.engine->slotInputBuffer(1);
            std::copy_n(ml.data(), block, in[0]);
            std::copy_n(mr.data(), block, in[1]);
            const auto start = std::chrono::steady_clock::now();
            r.engine->process(ml.data(), mr.data(), ol.data(), orr.data(), block, t);
            used += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            mixIn(ol.data(), block);
            mixIn(orr.data(), block);
            mixIn(r.engine->tap(MasterOut)[0], block);
            mixIn(r.engine->tap(MasterOut)[1], block);
            t += static_cast<double>(block) / rate;
        }
        mixIn(shared->samples[0], static_cast<int>(sizeof(shared->samples[0]) / sizeof(float)));
        mixIn(shared->samples[1], static_cast<int>(sizeof(shared->samples[1]) / sizeof(float)));
        std::printf("%6.0f Hz  %016llx  %.3f %%\n", rate, static_cast<unsigned long long>(hash), used / 20.0 * 100.0);
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
    }
}

// 0.32 に入れた v0.33 の案（仕様書 2.64〜2.66）
void testV033Engine()
{
    std::puts("センドの戻りを声と揃える（仕様書 2.81）");
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotSend);
        p.slotKind[1].store(SlotSend);
        p.sendAmount[0][0].store(1.0f);
        p.sendAmount[0][1].store(1.0f);
        DelayChain slow(480, 0.5f), fast(96, 0.5f);
        r.engine->setChainBeforeStart(sendColumn(0), &slow);
        r.engine->setChainBeforeStart(sendColumn(1), &fast);
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> m(256, 0.0f);
        for (int b = 0; b < 200; ++b)
            r.step(m.data(), nullptr);
        m[10] = 0.5f;
        std::vector<int> hits, monitorHits, voiceHits;
        long long at = 0;
        for (int b = 0; b < 40; ++b) {
            r.step(m.data(), nullptr);
            m[10] = 0.0f;
            const float* out = r.engine->tap(MasterOut)[0];
            const float* ret = r.engine->tap(sendReturnPoint(1))[0];
            const float* voice = r.engine->tap(VoicePost)[0];
            for (int k = 0; k < 256; ++k, ++at) {
                if (std::abs(out[k]) > 0.05f)
                    hits.push_back(static_cast<int>(at));
                if (std::abs(ret[k]) > 0.05f)
                    monitorHits.push_back(static_cast<int>(at));
                if (std::abs(voice[k]) > 0.05f)
                    voiceHits.push_back(static_cast<int>(at));
            }
        }
        check(hits.size() == 1, "VST の遅れが違うセンド 2 本の戻りと声が同じサンプルに届く", hits.size() >= 2 ? "差 " + std::to_string(hits[1] - hits[0]) + " サンプル" : std::to_string(hits.size()) + " か所");
        const auto info = r.engine->latencyInfo();
        check(info.s == 480, "声に足すのは一番遅いセンドの遅延", std::to_string(info.s));
        check(monitorHits.size() == 1 && voiceHits.size() == 1 && monitorHits[0] - voiceHits[0] == 96, "ヘッドホンの行（③）は揃える前の音（センドの VST の遅れだけ）",
              monitorHits.empty() || voiceHits.empty() ? std::string("なし") : std::to_string(monitorHits[0] - voiceHits[0]));
        r.engine->setChainBeforeStart(sendColumn(0), nullptr);
        r.engine->setChainBeforeStart(sendColumn(1), nullptr);
    }

    std::puts("配信ミュートは揃える遅延の前で掛ける（2.81 の検査）");
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotSend);
        p.sendAmount[0][0].store(0.0f);   // 戻りは無音。遅れ（S = 480）だけを声に足す
        DelayChain slow(480, 0.0f);
        r.engine->setChainBeforeStart(sendColumn(0), &slow);
        r.prepare(48000.0, 128, 200, 200);
        std::vector<float> m(128, 0.0f);
        for (int b = 0; b < 200; ++b)
            r.step(m.data(), nullptr);
        check(r.engine->latencyInfo().s == 480, "試験の前提：声に 480 サンプル足している", std::to_string(r.engine->latencyInfo().s));
        // 押す 1 ブロック前に「プ」、押して 20 ブロック後に「パ」。押す前の声は配信に出て、押した後の声は出ない
        float before = 0.0f, after = 0.0f;
        for (int b = 0; b < 60; ++b) {
            std::fill(m.begin(), m.end(), 0.0f);
            if (b == 9)
                m[64] = 0.5f;
            if (b == 10)
                p.voiceMute.store(true);
            if (b == 30)
                m[64] = 0.5f;
            r.step(m.data(), nullptr);
            for (int k = 0; k < 128; ++k) {
                const float v = std::abs(r.engine->tap(MasterOut)[0][k]);
                if (b < 25)
                    before = std::max(before, v);
                else
                    after = std::max(after, v);
            }
        }
        check(before > 0.2f, "ミュートを押す直前の声は欠けない", fmt("%.3f", before));
        check(after < 0.01f, "押した後の声は出ない", fmt("%.4f", after));
        r.engine->setChainBeforeStart(sendColumn(0), nullptr);
    }

    std::puts("BGM と効果音を声と揃える（仕様書 2.82）");
    {
        const auto padHit = [](bool heard, int& monitorHit, MixerEngine::LatencyInfo& info) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.phonesHeard.store(heard);
            p.slotKind[2].store(SlotPad);
            p.slotEqOn[2].store(false);
            r.prepare(48000.0, 128, 200, 300);
            PadSound sound;
            sound.left.assign(4800, 0.0f);
            sound.left[0] = 0.5f;
            sound.right = sound.left;
            r.engine->pads(2).setSound(0, &sound);
            // ヘッドホンの出力がないときは 6.7 の式になり、PC の音の読み始めで A が動く。落ち着いてから押す（仕様書 2.129）
            for (int i = 0; i < 400; ++i)
                r.step(nullptr, nullptr);
            r.engine->pads(2).trigger(0);
            int master = -1;
            monitorHit = -1;
            for (int b = 0; b < 40; ++b) {
                r.step(nullptr, nullptr);
                const float* out = r.engine->tap(MasterOut)[0];
                const float* mon = r.engine->tap(sendReturnPoint(2))[0];
                for (int k = 0; k < 128; ++k) {
                    if (master < 0 && std::abs(out[k]) > 0.05f)
                        master = b * 128 + k;
                    if (monitorHit < 0 && std::abs(mon[k]) > 0.05f)
                        monitorHit = b * 128 + k;
                }
            }
            info = r.engine->latencyInfo();
            const int limiterDelay = r.engine->limiter().latencySamples();
            r.engine->pads(2).setSound(0, nullptr);
            r.step(nullptr, nullptr);
            return master - limiterDelay;
        };
        int monitor = -1;
        MixerEngine::LatencyInfo info;
        const int heard = padHit(true, monitor, info);
        const int voice = info.li + info.v + info.s + info.w;   // 声がマイクから配信に届くまで
        check(monitor >= 0 && heard - monitor == info.b && info.b == 300 + voice, "効果音は聞いた位置（Lo 300）から声として届くまで遅れて配信に入る",
              std::to_string(heard - monitor) + " / B " + std::to_string(info.b) + " / 声 " + std::to_string(voice));
        const int monitorHeard = monitor;
        const int notHeard = padHit(false, monitor, info);
        check(monitor == monitorHeard && notHeard - monitor == info.b && info.b == info.li + info.v + info.s + info.w, "ヘッドホンへ出していないときは Lo を入れない（押した位置に揃える）",
              std::to_string(notHeard - monitor) + " / B " + std::to_string(info.b));
        check(monitor >= 0, "ヘッドホンの行（③）は遅らせない");
    }

    std::puts("アプリ毎の選択の揺れを測る（仕様書 2.83）");
    {
        AppsLagMeter meter;
        meter.prepare(48000.0);
        uint32_t seed = 12345;
        const auto noise = [&] {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<float>((seed >> 9) & 0x7fff) / 32768.0f - 0.5f;
        };
        const int delay = 177;   // 3.6875 ms
        std::vector<float> history(48000 * 4, 0.0f);
        std::vector<float> appL(256), refL(256);
        size_t t = 0;
        for (int b = 0; b < 48000 * 3 / 256; ++b) {
            for (int i = 0; i < 256; ++i, ++t) {
                const float app = 0.1f * noise();
                history[t % history.size()] = app;
                // 全部の音 = 選んだアプリの音（delay だけ早い）＋ほかのアプリの音
                const float early = t + delay < history.size() ? 0.0f : 0.0f;
                (void)early;
                appL[static_cast<size_t>(i)] = t >= static_cast<size_t>(delay) ? history[(t - delay) % history.size()] : 0.0f;
                refL[static_cast<size_t>(i)] = app + 0.1f * noise();
            }
            meter.push(appL.data(), appL.data(), refL.data(), refL.data(), 256);
        }
        const auto r0 = meter.measure(0.0);
        check(r0.ok && std::abs(r0.lagSeconds - delay / 48000.0) < 0.0003, "選んだアプリの音が全部の音よりどれだけ遅れているか分かる（ほかの音が同じ大きさで混ざっていても）",
              fmt("%.3f ms", r0.lagSeconds * 1000.0) + fmt(" score %.1f", r0.score));
        const auto r1 = meter.measure(0.050);
        check(r1.ok && std::abs(r1.lagSeconds - delay / 48000.0) < 0.0003, "見込みが 50 ms 外れていても見つかる", fmt("%.3f ms", r1.lagSeconds * 1000.0));
        // 測った値を 1 ビットまで書き出す。入れ物を使い回す直し（最終チェック 1 回目の F9）と FFT を 1 つにまとめた直し（F8）の前と後で同じ字になる
        std::printf("    （参考）測った値 %a / %a・%a / %a\n", r0.lagSeconds, r0.score, r1.lagSeconds, r1.score);
        {
            // 続けて測っても同じ値。前の測りの残りを拾わない（F9）
            const auto again = meter.measure(0.0);
            check(again.ok == r0.ok && again.lagSeconds == r0.lagSeconds && again.score == r0.score, "続けて測っても 1 ビットも同じ値（前の測りの残りを拾わない）",
                  fmt("%a", again.lagSeconds) + fmt(" / %a", again.score));
            // 2 秒ごとに画面のスレッドで測る。前は 1 回ごとに約 0.6 MB の入れ物を 4 つ確保して、窓の cos も毎回求めていた（F9）
            g_allocations.store(0);
            g_countAllocations.store(true);
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 20; ++i)
                (void)meter.measure(0.0);
            const double used = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            g_countAllocations.store(false);
            check(g_allocations.load() == 0, "測るたびにメモリを確保しない（入れ物は prepare で 1 回だけ作る）", std::to_string(g_allocations.load()) + " 回（20 回測って）");
            std::printf("    （参考）1 回の測りの時間 %.3f ms（48 kHz・1.5 秒の窓）\n", used * 1000.0 / 20.0);
        }
        meter.clear();
        std::vector<float> silence(256, 0.0f);
        for (int b = 0; b < 48000 * 2 / 256; ++b)
            meter.push(silence.data(), silence.data(), refL.data(), refL.data(), 256);
        check(!meter.measure(0.0).ok, "選んだアプリが鳴っていないときは測らない");
        // −60 dBFS の雑音を 1 秒に 0.1 秒だけ（実測の道具と同じ形）。4 kHz に落とすと −85 dBFS ほどになっても測れる（2.83 の実測）
        meter.clear();
        size_t q = 0;
        for (int b = 0; b < 48000 * 3 / 256; ++b) {
            for (int i = 0; i < 256; ++i, ++q) {
                const float app = (q % 48000) < 4800 ? 0.002f * noise() : 0.0f;
                history[q % history.size()] = app;
                appL[static_cast<size_t>(i)] = q >= static_cast<size_t>(delay) ? history[(q - delay) % history.size()] : 0.0f;
                refL[static_cast<size_t>(i)] = app;
            }
            meter.push(appL.data(), appL.data(), refL.data(), refL.data(), 256);
        }
        const auto quiet = meter.measure(0.0);
        check(quiet.ok && std::abs(quiet.lagSeconds - delay / 48000.0) < 0.0003, "小さな雑音の短い音でも測れる", fmt("%.3f ms", quiet.lagSeconds * 1000.0) + fmt(" score %.1f", quiet.score));
    }

    std::puts("ミュート中の知らせの音（仕様書 2.64）");
    {
        Rig r;
        r.prepare(48000.0, 128, 200, 200);
        auto& p = r.engine->params;
        r.engine->tapeRing().enabled.store(true);
        r.settle(0.5);
        std::vector<float> ta(4096), tb(4096);
        while (r.engine->tapeRing().pop(ta.data(), tb.data(), 4096) > 0) {
        }
        p.muteChime.fetch_add(1);
        float peak = 0.0f, masterPeak = 0.0f, tapePeak = 0.0f;
        int crossings = 0;
        float last = 0.0f;
        int sample = 0;
        const int toneSamples = static_cast<int>(MixerEngine::kChimeToneSeconds * 48000.0);
        for (int b = 0; b < 100; ++b) {
            r.step(nullptr, nullptr);
            for (int i = 0; i < r.n; ++i, ++sample) {
                peak = std::max(peak, std::abs(r.outL[static_cast<size_t>(i)]));
                masterPeak = std::max(masterPeak, std::abs(r.engine->tap(MasterOut)[0][i]));
                if (sample < toneSamples && ((last < 0.0f) != (r.outL[static_cast<size_t>(i)] < 0.0f)) && std::abs(r.outL[static_cast<size_t>(i)]) > 1e-6f)
                    ++crossings;
                if (std::abs(r.outL[static_cast<size_t>(i)]) > 1e-6f)
                    last = r.outL[static_cast<size_t>(i)];
            }
            const int got = r.engine->tapeRing().pop(ta.data(), tb.data(), 4096);
            for (int i = 0; i < got; ++i)
                tapePeak = std::max(tapePeak, std::abs(ta[static_cast<size_t>(i)]));
        }
        // −20 dBFS × ヘッドホン全体の −6 dB
        check(std::abs(peak - 0.1f * 0.50118721f) < 0.003f, "ヘッドホンに −20 dBFS の音が鳴る。音量はヘッドホン全体に従う", fmt("%.4f", peak));
        check(masterPeak == 0.0f && tapePeak == 0.0f, "配信・録音機には入らない", fmt("%.6f", masterPeak) + fmt(" / %.6f", tapePeak));
        check(crossings > 190 && crossings < 230, "1 音目は 880 Hz", std::to_string(crossings));
        r.step(nullptr, nullptr);
        float after = 0.0f;
        for (int i = 0; i < r.n; ++i)
            after = std::max(after, std::abs(r.outL[static_cast<size_t>(i)]));
        check(after == 0.0f, "2 音（0.24 秒）で止まる", fmt("%.6f", after));
        p.extraActive.store(true);
        p.muteChime.fetch_add(1);
        float extraPeak = 0.0f;
        for (int b = 0; b < 100; ++b) {
            r.step(nullptr, nullptr);
            for (int i = 0; i < r.n; ++i)
                extraPeak = std::max(extraPeak, std::abs(r.engine->extraOutput()[0][i]));
        }
        check(extraPeak == 0.0f, "OBS 以外の出力にも入らない", fmt("%.6f", extraPeak));
    }

    std::puts("配信前の音合わせ（仕様書 2.66）");
    {
        Rig r;
        r.prepare(48000.0, 128, 200, 200);
        auto& p = r.engine->params;
        p.limiterOn.store(false);
        p.eqOn.store(false);   // PC の音の内蔵 EQ は 1 kHz も少し下げる
        std::vector<float> mic(128), oke(128);
        double phase = 0.0, phase2 = 0.0;
        const auto run = [&](double seconds) {
            const int blocks = static_cast<int>(seconds * 48000.0 / 128.0);
            for (int b = 0; b < blocks; ++b) {
                for (int i = 0; i < 128; ++i) {
                    mic[static_cast<size_t>(i)] = static_cast<float>(0.1 * std::sin(phase));
                    oke[static_cast<size_t>(i)] = static_cast<float>(0.02 * std::sin(phase2));
                    phase += 2.0 * 3.14159265358979 * 1000.0 / 48000.0;
                    phase2 += 2.0 * 3.14159265358979 * 1000.0 / 48000.0;
                }
                r.step(mic.data(), oke.data());
            }
        };
        run(1.0);
        const double loudBefore = r.engine->loudness().seconds;
        check(r.engine->soundCheck().run == -1, "始める前は値がない");
        p.soundCheckRun.fetch_add(1);
        p.soundCheckOn.store(true);
        run(10.0);
        const auto c = r.engine->soundCheck();
        const double voice = c.integrated[MixerEngine::CheckVoice];
        const double other = c.integrated[MixerEngine::CheckOther];
        const double pre = c.integrated[MixerEngine::CheckPre];
        const double stream = c.integrated[MixerEngine::CheckStream];
        check(c.run == 1 && std::abs(c.seconds - 10.0) < 0.05, "頼んだ回の 10 秒を測る", fmt("%.2f", c.seconds));
        check(c.voicedSeconds > 9.0, "声が入っていた時間を数える", fmt("%.2f", c.voicedSeconds));
        // 同じ周波数で振幅が 5 倍なので 14.0 dB
        check(std::abs((voice - other) - 13.98) < 0.3, "声とほかの音の差", fmt("%.2f", voice - other));
        check(std::abs(stream - pre) < 0.3, "マスターに何もなければ配信とマスターの前は同じ大きさ", fmt("%.2f", stream - pre));
        check(r.engine->loudness().seconds > loudBefore + 9.9, "LUFS の行の全体は測り直さない", fmt("%.2f", r.engine->loudness().seconds));
        const double voiceInStream = stream + (voice - pre);

        // マスターを −6 dB にすると配信の中の声も下がる。差は変わらない
        p.masterFader.store(0.5f);
        p.soundCheckRun.fetch_add(1);
        run(10.0);
        const auto d = r.engine->soundCheck();
        const double voice2 = d.integrated[MixerEngine::CheckVoice];
        const double inStream2 = d.integrated[MixerEngine::CheckStream] + (voice2 - d.integrated[MixerEngine::CheckPre]);
        check(d.run == 2 && std::abs((voiceInStream - inStream2) - 6.02) < 0.3, "マスターに音量を掛けても配信の中の声が付いてくる", fmt("%.2f", voiceInStream - inStream2));
        check(std::abs((voice2 - d.integrated[MixerEngine::CheckOther]) - (voice - other)) < 0.2, "差はマスターの前で測るので変わらない");

        // 止めたら測らない
        p.soundCheckOn.store(false);
        run(2.0);
        check(std::abs(r.engine->soundCheck().seconds - d.seconds) < 1e-9, "止めている間は進まない");

        // 声をミュートすると声は測れない
        p.masterFader.store(1.0f);
        p.voiceMute.store(true);
        p.soundCheckRun.fetch_add(1);
        p.soundCheckOn.store(true);
        run(10.0);
        check(r.engine->soundCheck().voicedSeconds < 0.5, "ミュートした声は測らない", fmt("%.2f", r.engine->soundCheck().voicedSeconds));
        p.soundCheckOn.store(false);
    }

    std::puts("効果音の大きさを揃える（仕様書 2.65）");
    {
        PadSound sound;
        sound.left.assign(1000, 1.0f);
        sound.right.assign(1000, 1.0f);
        sound.matchGain = 0.25f;
        PadPlayer on, off;
        on.prepare(48000.0);
        off.prepare(48000.0);
        on.setSound(0, &sound);
        off.setSound(0, &sound);
        off.setMatch(false);
        on.trigger(0);
        off.trigger(0);
        std::vector<float> l(64, 0.0f), rr(64, 0.0f), l2(64, 0.0f), r2(64, 0.0f);
        on.pull(l.data(), rr.data(), 64);
        off.pull(l2.data(), r2.data(), 64);
        check(l[10] == 0.25f && l2[10] == 1.0f, "揃えるときは鳴らし始めに倍率を掛ける。切っていれば掛けない", fmt("%.3f", l[10]) + fmt(" / %.3f", l2[10]));
        on.setMatch(false);
        on.pull(l.data(), rr.data(), 64);
        check(l[10] == 0.25f + 0.25f, "鳴っている音は途中で変えない（次に鳴らす音から）", fmt("%.3f", l[10]));
    }
}

} // namespace

// 2026-11-12 の検査（最適化の後）で直したこと
void testAudit20261112()
{
    std::puts("2026-11-12 の検査");
    constexpr double rate = 48000.0;
    const auto quiet = [](Rig& r) {
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.startupFade.store(false);
        p.sendAmount[0][0].store(0.0f);
        for (auto& fx : p.stripFx)
            fx.reverbOn.store(false);
    };

    // PC の音の配信ミュートは揃える遅延 D の前で効く。押す前の音は欠けず、ミュートの間の音は解除の後に出ない
    {
        constexpr int block = 128;
        Rig r;
        quiet(r);
        auto& p = r.engine->params;
        r.prepare(rate, block, 4800, 4800);   // D ＝ Li ＋ Lo ＝ 200 ms
        const int d = r.engine->latencyInfo().d;
        std::vector<float> oke(block);
        std::vector<float> stream;
        const auto run = [&](double seconds, float level) {
            std::fill(oke.begin(), oke.end(), level);
            for (int b = 0; b < static_cast<int>(seconds * rate / block); ++b) {
                r.step(nullptr, oke.data());
                const float* t = r.engine->tap(MasterOut)[0];
                stream.insert(stream.end(), t, t + block);
            }
        };
        run(1.0, 0.3f);
        const size_t pressed = stream.size();
        p.okeMute.store(true);
        run(0.02, 0.3f);
        run(0.96, 0.9f);   // ミュートの間に流れた音
        run(0.02, 0.3f);
        p.okeMute.store(false);
        run(1.0, 0.3f);
        float leak = 0.0f;
        for (const float v : stream)
            leak = std::max(leak, std::abs(v));
        check(d >= 9000, "試験の前提：D が長い", std::to_string(d));
        check(leak < 0.31f, "ミュートの間に流れた音は解除の後も配信に出ない", fmt("%.3f", leak));
        const size_t before = pressed + static_cast<size_t>(d) - 480;   // 押す 10 ms 前に聞いていた音
        check(before < stream.size() && std::abs(stream[before] - 0.3f) < 1e-4f, "押す直前に聞いていた PC の音は配信で欠けない", before < stream.size() ? fmt("%.3f", stream[before]) : std::string());
    }

    // センドの列の種類を替えるときは、揃えるための遅延線（2.81）を出しきってから替える
    {
        constexpr int block = 128;
        Rig r;
        quiet(r);
        auto& p = r.engine->params;
        p.slotKind[0].store(SlotSend);
        p.slotKind[1].store(SlotSend);
        p.sendAmount[0][0].store(1.0f);
        p.sendReturn[0].store(1.0f);
        DelayChain pass(0), slow(4800);
        r.engine->setChainBeforeStart(sendColumn(0), &pass);
        r.engine->setChainBeforeStart(sendColumn(1), &slow);
        r.prepare(rate, block, 0, 0);
        std::vector<float> m(block);
        double phase = 0.0;
        float prev = 0.0f, normal = 0.0f, worst = 0.0f;
        for (int b = 0; b < static_cast<int>(1.5 * rate / block); ++b) {
            if (b == static_cast<int>(0.8 * rate / block))
                p.slotKind[0].store(SlotPad);
            for (int i = 0; i < block; ++i) {
                m[static_cast<size_t>(i)] = static_cast<float>(0.25 * std::sin(phase));
                phase += 2.0 * kPi * 100.0 / rate;
            }
            r.step(m.data(), nullptr);
            const float step = biggestStep(r.engine->tap(MasterOut)[0], block, prev);
            if (b > static_cast<int>(0.3 * rate / block) && b < static_cast<int>(0.8 * rate / block))
                normal = std::max(normal, step);
            else if (b >= static_cast<int>(0.8 * rate / block))
                worst = std::max(worst, step);
        }
        check(r.engine->slotKindNow(0) == SlotPad, "センドの種類が替わる");
        check(worst < normal * 2.0f + 0.01f, "替えるときにセンドの戻りが途中で切れない", fmt("段差 %.4f", worst) + fmt("（ふだん %.4f）", normal));
        r.engine->setChainBeforeStart(sendColumn(0), nullptr);
        r.engine->setChainBeforeStart(sendColumn(1), nullptr);
    }

    // 新しい別の入力は、足した瞬間から声と同じ w ＋ S の位置に置く（2.81）。S の分だけ早く漏れない
    {
        constexpr int block = 128;
        Rig r;
        quiet(r);
        auto& p = r.engine->params;
        p.slotKind[0].store(SlotSend);
        p.slotKind[2].store(SlotSend);   // 何も挿していないセンド。種類はすぐ替わる
        DelayChain slow(960);
        r.engine->setChainBeforeStart(sendColumn(0), &slow);
        r.prepare(rate, block, 0, 0);
        r.settle(0.5);
        const int s = r.engine->latencyInfo().s;
        p.slotKind[2].store(SlotInput);
        p.sendReturn[2].store(1.0f);
        std::vector<float> stream;
        for (int b = 0; b < static_cast<int>(0.2 * rate / block); ++b) {
            float* const* in = r.engine->slotInputBuffer(2);
            std::fill_n(in[0], block, 0.5f);
            std::fill_n(in[1], block, 0.5f);
            r.step(nullptr, nullptr);
            const float* t = r.engine->tap(MasterOut)[0];
            stream.insert(stream.end(), t, t + block);
        }
        float early = 0.0f;
        for (size_t i = 0; i + static_cast<size_t>(block) < static_cast<size_t>(s) && i < stream.size(); ++i)
            early = std::max(early, std::abs(stream[i]));
        check(s == 960, "試験の前提：S がある", std::to_string(s));
        check(early < 0.001f, "足した別の入力が S より早く配信に出ない", fmt("%.4f", early));
        check(!stream.empty() && std::abs(stream.back() - 0.5f) < 0.01f, "その後は配信に出る", stream.empty() ? std::string() : fmt("%.3f", stream.back()));
        r.engine->setChainBeforeStart(sendColumn(0), nullptr);
    }

    // 長いブロックでは、ブロックの 1.5 倍までは「止まった」と見ない
    {
        AudioWatchdog w;
        w.setBlockSeconds(16384.0 / 8000.0);
        w.setRunning(true, 0.0);
        w.poll(1, 0.0);
        check(!w.poll(1, 2.5) && w.poll(1, 3.2), "2 秒のブロックでは 3 秒まで止まったと見ない");
        AudioWatchdog normal;
        normal.setBlockSeconds(128.0 / 48000.0);
        normal.setRunning(true, 0.0);
        normal.poll(1, 0.0);
        check(!normal.poll(1, 0.4) && normal.poll(1, 0.46), "ふだんのブロックでは今までどおり 0.45 秒");
    }

    // 列のリミッターを遅れより短く ON にして OFF へ戻しても、次の ON で前の音が混ざらない
    {
        StripLimiter lim;
        lim.prepare(rate, 512);
        std::vector<float> l(512, 0.9f), rr(512, 0.9f);
        float* io[2] = {l.data(), rr.data()};
        lim.process(io, 16, true);
        for (int b = 0; b < 20; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            lim.process(io, 512, false);
        }
        float stale = 0.0f;
        for (int b = 0; b < 8; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            lim.process(io, 512, true);
            for (const float v : l)
                stale = std::max(stale, std::abs(v));
        }
        check(stale == 0.0f, "短い ON の後に前の音が混ざらない", fmt("%.5f", stale));
    }

    // ポン出しの音を入れ替えたら、同じ番地に新しい音が来ても鳴っていた古い音を続けない
    {
        PadPlayer pads;
        pads.prepare(rate);
        PadSound sound;
        sound.left.assign(48000, 0.5f);
        sound.right.assign(48000, 0.5f);
        pads.setSound(0, &sound);
        pads.trigger(0);
        std::vector<float> l(256, 0.0f), rr(256, 0.0f);
        pads.pull(l.data(), rr.data(), 256);
        const bool sounding = l[255] > 0.4f;
        pads.setSound(0, &sound);   // 消した音の番地に新しい音が来た形
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(rr.begin(), rr.end(), 0.0f);
        pads.pull(l.data(), rr.data(), 256);
        check(sounding && l[0] == 0.0f && !pads.sounding(0), "入れ替えた後は古い音を鳴らさない");
        // 11 行目も鳴って、もう一度押すと止まる（仕様書 2.110）
        const int last = PadPlayer::kPads - 1;
        pads.setSound(last, &sound);
        pads.toggle(last);
        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(rr.begin(), rr.end(), 0.0f);
        pads.pull(l.data(), rr.data(), 256);
        const bool lastSounds = PadPlayer::kPads == 11 && pads.playing(last) && l[255] > 0.4f && rr[255] > 0.4f;
        pads.toggle(last);
        for (int b = 0; b < 4; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            pads.pull(l.data(), rr.data(), 256);
        }
        check(lastSounds && !pads.sounding(last) && l[255] == 0.0f, "11 行目も鳴って、もう一度押すと止まる（仕様書 2.110）");
    }

    // 再生中に同じ行を押したとき：重ねて再生（仕様書 2.126）
    {
        // 1 サンプル目だけ 1.0 の音。鳴らし始めた位置が分かる
        PadSound click;
        click.left.assign(2048, 0.0f);
        click.right.assign(2048, 0.0f);
        click.left[0] = click.right[0] = 1.0f;
        click.left[1000] = click.right[1000] = 0.25f;   // 後ろの印。前の音が続いていれば鳴る
        PadSound tone;
        tone.left.assign(48000, 0.1f);
        tone.right.assign(48000, 0.1f);
        std::vector<float> l(256, 0.0f), rr(256, 0.0f);
        const auto pull = [&](PadPlayer& p) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(rr.begin(), rr.end(), 0.0f);
            p.pull(l.data(), rr.data(), 256);
        };
        // 再生停止（今まで）：鳴っている間に押すと止まる
        {
            PadPlayer pads;
            pads.prepare(rate);
            pads.setSound(0, &tone);
            pads.toggle(0);
            pull(pads);
            pads.toggle(0);
            for (int b = 0; b < 4; ++b)
                pull(pads);
            check(!pads.overlap() && !pads.sounding(0) && l[255] == 0.0f, "再生停止：鳴っている行を押すと止まる（今までどおり）");
        }
        // 重ねて再生：押しても止めずに 2 つ目を重ねる。2 つ分の大きさになる
        {
            PadPlayer pads;
            pads.prepare(rate);
            pads.setOverlap(true);
            pads.setSound(0, &tone);
            pads.toggle(0);
            pull(pads);
            const float one = l[255];
            pads.toggle(0);
            pull(pads);
            const float two = l[255];
            check(pads.overlap() && pads.playing(0) && std::abs(one - 0.1f) < 1e-6f && std::abs(two - 0.2f) < 1e-6f, "重ねて再生：押すと前の音を止めずに重ねる", fmt("%.3f %.3f", static_cast<double>(one), static_cast<double>(two)));
            // stop は重ねた音も全部止める
            pads.stop(0);
            for (int b = 0; b < 4; ++b)
                pull(pads);
            check(!pads.sounding(0) && l[255] == 0.0f, "止めると重ねた音も全部止まる");
        }
        // 9 つ目は一番前に鳴らした音を絞って入れ替える。前の音は最後まで鳴る
        {
            PadPlayer pads;
            pads.prepare(rate);
            pads.setOverlap(true);
            pads.setSound(0, &tone);
            for (int k = 0; k < 9; ++k) {
                pads.toggle(0);
                pull(pads);
            }
            // 8 つ鳴っていて、入れ替えた 1 つは絞り終わっている
            for (int b = 0; b < 2; ++b)
                pull(pads);
            check(std::abs(l[255] - 0.8f) < 1e-5f, "1 つの行で同時に鳴るのは 8 つまで", fmt("%.4f", static_cast<double>(l[255])));
        }
        // 前の音は最後まで鳴る（後ろの印も鳴る）
        {
            PadPlayer pads;
            pads.prepare(rate);
            pads.setOverlap(true);
            pads.setSound(0, &click);
            pads.toggle(0);
            pull(pads);
            pads.toggle(0);
            int heads = 0, marks = 0;
            for (int b = 0; b < 6; ++b) {
                pull(pads);
                for (const float v : l) {
                    heads += std::abs(v - 1.0f) < 1e-6f ? 1 : 0;
                    marks += std::abs(v - 0.25f) < 1e-6f ? 1 : 0;
                }
            }
            check(heads == 1 && marks == 2, "重ねた音は頭から鳴り、前の音も最後まで鳴る", fmt("%d %d", heads, marks));
            pads.setOverlap(false);
            check(!pads.overlap(), "再生停止へ戻せる");
        }
    }

    // 測定の録音に壊れた値が 1 つあっても測れる
    {
        LatencyMeasure m;
        m.prepare(rate);
        m.start();
        constexpr int block = 256;
        std::vector<float> l(block), rr(block), in(block);
        std::vector<float> history(48000 * 3, 0.0f);
        size_t written = 0;
        for (int b = 0; b < 400 && !m.finished(); ++b) {
            for (int i = 0; i < block; ++i) {
                const size_t at = written + static_cast<size_t>(i);
                in[static_cast<size_t>(i)] = at >= 575 ? history[at - 575] * 0.5f : 0.0f;
                if (at == 30000)
                    in[static_cast<size_t>(i)] = std::numeric_limits<float>::quiet_NaN();
                l[static_cast<size_t>(i)] = rr[static_cast<size_t>(i)] = 0.0f;
            }
            m.process(in.data(), l.data(), rr.data(), block);
            for (int i = 0; i < block; ++i)
                history[written + static_cast<size_t>(i)] = l[static_cast<size_t>(i)];
            written += block;
        }
        const auto result = m.analyze();
        check(result.ok && result.samples == 575, "壊れた値が混ざっても測れる", std::to_string(result.samples));
    }
}

// 音量の自動調整（仕様書 2.113）
struct AutoRig {
    AutoGain gain;
    AutoGain::Control c;
    LoudnessMeter out;
    double sr = 48000.0;
    int block = 256;
    double phase = 0.0;
    std::vector<float> l, r;

    explicit AutoRig(double rate = 48000.0, int n = 256) : sr(rate), block(n)
    {
        gain.prepare(sr);
        out.prepare(sr);
        l.assign(static_cast<size_t>(n), 0.0f);
        r.assign(static_cast<size_t>(n), 0.0f);
    }
    // db の 1 kHz の正弦波（左右同じ。−200 以下は無音）を seconds 流す。出た音を out で測る
    void run(double db, double seconds)
    {
        const double a = db <= -200.0 ? 0.0 : std::pow(10.0, db / 20.0);
        auto left = static_cast<long long>(std::llround(seconds * sr));
        while (left > 0) {
            const int n = static_cast<int>(std::min<long long>(left, block));
            for (int i = 0; i < n; ++i) {
                l[static_cast<size_t>(i)] = r[static_cast<size_t>(i)] = static_cast<float>(a * std::sin(phase));
                phase += 2.0 * kPi * 1000.0 / sr;
            }
            float* io[2] = {l.data(), r.data()};
            gain.process(io, n, c);
            out.process(l.data(), r.data(), n);
            left -= n;
        }
    }
};

void testAutoGain()
{
    std::printf("\n[音量の自動調整（仕様書 2.113・2.118）]\n");
    {
        AutoRig a;
        a.c.on = false;
        // OFF のままなら音に触らない
        std::vector<float> x(256), y(256);
        for (size_t i = 0; i < x.size(); ++i)
            x[i] = y[i] = static_cast<float>(std::sin(0.01 * static_cast<double>(i)) * 0.3);
        float* io[2] = {x.data(), y.data()};
        a.gain.process(io, 256, a.c);
        bool same = true;
        for (size_t i = 0; i < x.size(); ++i)
            same = same && x[i] == static_cast<float>(std::sin(0.01 * static_cast<double>(i)) * 0.3) && y[i] == x[i];
        check(same && !a.gain.active(), "OFF のままでは音が 1 ビットも変わらない");
    }
    {
        // 小さい音は目標まで上がる。上げるのは 1 秒に 0.25 dB まで
        AutoRig a;
        a.c.on = true;
        a.c.target = -18.0;
        a.run(-28.0, 10.0);
        const double at10 = a.gain.gainDb();
        check(at10 > 1.0 && at10 < 1.6, "5 秒ためてから 1 秒に 0.25 dB で上げる", fmt("%.2f dB", at10));
        a.run(-28.0, 50.0);
        a.out.reset();
        a.run(-28.0, 5.0);
        check(std::abs(a.gain.gainDb() - 10.0) < 0.05 && std::abs(a.out.integratedLufs() + 18.0) < 0.15, "−28 LUFS の音が −18 LUFS になる",
              fmt("%.2f dB / %.2f LUFS", a.gain.gainDb(), a.out.integratedLufs()));
        // 無音の間は止まる
        a.run(-300.0, 30.0);
        check(std::abs(a.gain.gainDb() - 10.0) < 0.05, "無音の間は足す量を変えない", fmt("%.2f dB", a.gain.gainDb()));
        // 休憩・ミュートの間も止まる
        a.c.hold = true;
        a.run(-10.0, 10.0);
        check(std::abs(a.gain.gainDb() - 10.0) < 0.05, "休憩やミュートの間は止まる", fmt("%.2f dB", a.gain.gainDb()));
        a.c.hold = false;
        // 目標を変えたら差の分を 1 秒で動かす
        a.c.target = -20.0;
        a.run(-28.0, 1.05);
        check(std::abs(a.gain.gainDb() - 8.0) < 0.05, "目標を 2 下げると 1 秒で 2 dB 下がる", fmt("%.2f dB", a.gain.gainDb()));
        // OFF にすると 0.5 秒で 0 dB へ戻って、その後は音に触らない
        a.c.on = false;
        a.run(-28.0, 0.55);
        check(a.gain.gainDb() == 0.0 && !a.gain.active(), "OFF で 0.5 秒で 0 dB へ戻る", fmt("%.3f dB", a.gain.gainDb()));
    }
    {
        // 目標より大きい音は目標まで下げる（仕様書 2.118）。下げるのは 1 秒に 0.5 dB まで
        AutoRig a;
        a.c.on = true;
        a.run(-10.0, 10.0);
        const double at10 = a.gain.gainDb();
        check(at10 < -2.0 && at10 > -3.2, "5 秒ためてから 1 秒に 0.5 dB で下げる", fmt("%.2f dB", at10));
        a.run(-10.0, 20.0);
        a.out.reset();
        a.run(-10.0, 5.0);
        check(std::abs(a.gain.gainDb() + 8.0) < 0.05 && std::abs(a.out.integratedLufs() + 18.0) < 0.15 && !a.gain.guarding(), "−10 LUFS の音が −18 LUFS になる",
              fmt("%.2f dB / %.2f LUFS", a.gain.gainDb(), a.out.integratedLufs()));
        // 上げていても、声が大きくなったら 0 dB を越えて目標まで下げる
        AutoRig b;
        b.c.on = true;
        b.c.measured = -26.0;
        b.run(-26.0, 6.0);
        const double up = b.gain.gainDb();
        b.run(-14.0, 8.0);
        const double mid = b.gain.gainDb();
        b.run(-14.0, 24.0);
        check(std::abs(up - 8.0) < 0.05 && mid < 7.0 && mid > 2.0 && std::abs(b.gain.gainDb() + 4.0) < 0.05, "声が大きくなったら目標まで下げる（+8 → −4 dB）",
              fmt("%.2f → %.2f", up, mid) + fmt(" → %.3f dB", b.gain.gainDb()));
    }
    {
        // 幅は ±12 dB（2.144 から目標 − 20 LU より小さい音は数えないので、−32 LUFS で試す）
        AutoRig a;
        a.c.on = true;
        a.run(-32.0, 80.0);
        check(std::abs(a.gain.gainDb() - 12.0) < 1e-6, "上げるのは 12 dB まで", fmt("%.3f dB", a.gain.gainDb()));
        AutoRig b;
        b.c.on = true;
        b.run(-1.0, 40.0);
        check(std::abs(b.gain.gainDb() + 12.0) < 1e-6, "下げるのは 12 dB まで", fmt("%.3f dB", b.gain.gainDb()));
        // −50 LUFS より小さい音は無音として数えない
        AutoRig q;
        q.c.on = true;
        q.run(-55.0, 30.0);
        check(q.gain.gainDb() == 0.0 && q.gain.windowCountForTest() == 0, "−50 LUFS より小さい音では動かない", fmt("%.3f dB", q.gain.gainDb()));
    }
    {
        // 黙っている間の部屋のノイズを持ち上げない（仕様書 2.144）。休憩もミュートも押さずに 60 秒黙り、
        // −45 LUFS のノイズだけが流れる。前は 20 秒で窓がノイズだけになり、+12 dB へ向けて上げていた
        AutoRig a;
        a.c.on = true;
        a.c.target = -18.0;
        a.run(-24.0, 60.0);   // 合わせきるまで
        const double talk = a.gain.gainDb();
        a.run(-45.0, 60.0);
        check(std::abs(a.gain.gainDb() - talk) < 0.05, "黙っている間の −45 LUFS のノイズでは上げない（目標 −18 なら −38 LUFS より小さい音は数えない）",
              fmt("%.2f → %.2f dB", talk, a.gain.gainDb()));
        // 声が戻れば今までどおり合わせる。窓には前の声が残っているので量はそのまま
        a.run(-24.0, 10.0);
        check(std::abs(a.gain.gainDb() - talk) < 0.1, "声が戻っても同じ量のまま", fmt("%.2f → %.2f dB", talk, a.gain.gainDb()));
        // 線は目標 − 20 LU。−50 LUFS より下には下げない
        AutoRig hi;
        hi.c.on = true;
        hi.c.target = -10.0;   // 線は −30 LUFS
        hi.run(-33.0, 30.0);
        AutoRig hi2;
        hi2.c.on = true;
        hi2.c.target = -10.0;
        hi2.run(-28.0, 30.0);
        check(hi.gain.windowCountForTest() == 0 && hi.gain.gainDb() == 0.0 && hi2.gain.windowCountForTest() > 0 && hi2.gain.gainDb() > 1.0,
              "目標 −10 なら −30 LUFS より小さい音は数えない（−33 は数えず −28 は数える）", fmt("%.2f / %.2f dB", hi.gain.gainDb(), hi2.gain.gainDb()));
        AutoRig lo;
        lo.c.on = true;
        lo.c.target = -30.0;   // 線は −50 LUFS のまま（−30 − 20 = −50）
        lo.run(-45.0, 30.0);
        check(lo.gain.windowCountForTest() > 0 && lo.gain.gainDb() > 1.0, "目標 −30 なら −45 LUFS の音も数えて上げる", fmt("%.2f dB", lo.gain.gainDb()));
    }
    {
        // 最初の量：測った結果から 1 秒で移る
        AutoRig a;
        a.c.on = true;
        a.c.measured = -24.0;
        a.run(-24.0, 0.5);
        const double half = a.gain.gainDb();
        a.run(-24.0, 0.55);
        check(half > 2.0 && half < 5.5 && std::abs(a.gain.gainDb() - 6.0) < 1e-6, "測った −24 LUFS から +6 dB で始める（1 秒で移る）", fmt("%.2f → %.3f dB", half, a.gain.gainDb()));
        a.run(-24.0, 20.0);
        check(std::abs(a.gain.gainDb() - 6.0) < 0.05, "測ったとおりの音なら動かない", fmt("%.2f dB", a.gain.gainDb()));
        // セーブデータを読んだ・測り直した
        a.c.measured = -21.0;
        ++a.c.restart;
        a.run(-21.0, 1.05);
        check(std::abs(a.gain.gainDb() - 3.0) < 1e-6, "測り直すと新しい最初の量へ 1 秒で移る", fmt("%.3f dB", a.gain.gainDb()));
        // 測っていなければ 0 dB から
        check(AutoGain::startDb(-18.0, LoudnessMeter::kNoValue, true) == 0.0 && AutoGain::startDb(-18.0, -40.0, true) == 12.0 && AutoGain::startDb(-18.0, -60.0, true) == 0.0 &&
                  AutoGain::startDb(-18.0, -10.0, true) == -8.0 && AutoGain::startDb(-18.0, -2.0, true) == -12.0,
              "最初の量：測っていなければ 0・幅の中・−50 より小さい結果は使わない・目標より大きければ下げた量から");
        // 測った結果が目標より大きければ、下げた量へ 1 秒で移る
        AutoRig d;
        d.c.on = true;
        d.c.measured = -14.0;
        d.run(-14.0, 1.05);
        check(std::abs(d.gain.gainDb() + 4.0) < 1e-6, "測った −14 LUFS から −4 dB で始める", fmt("%.3f dB", d.gain.gainDb()));
        check(AutoGain::clampTarget(-40.0) == -30.0 && AutoGain::clampTarget(0.0) == -10.0 && AutoGain::clampTarget(std::nan("")) == -18.0, "目標は −30〜−10 の中");
    }
    {
        // 内蔵リミッターが OFF の間は音量を変えない。上げ下げしていたら 1 秒で戻す
        AutoRig a;
        a.c.on = true;
        a.c.measured = -24.0;
        a.run(-24.0, 2.0);
        a.c.limiterOn = false;
        a.run(-24.0, 1.05);
        check(std::abs(a.gain.gainDb()) < 1e-9, "内蔵リミッターを OFF にすると 1 秒で 0 dB へ戻る", fmt("%.3f dB", a.gain.gainDb()));
        a.run(-30.0, 30.0);
        check(a.gain.gainDb() <= 1e-9, "内蔵リミッターが OFF の間は上げない", fmt("%.3f dB", a.gain.gainDb()));
        check(AutoGain::startDb(-18.0, -24.0, false) == 0.0 && AutoGain::startDb(-18.0, -10.0, false) == 0.0, "内蔵リミッターが OFF なら最初の量も 0");
        a.run(-6.0, 30.0);
        check(a.gain.gainDb() == 0.0, "内蔵リミッターが OFF の間は大きい音でも下げない（0 dB のまま）", fmt("%.3f dB", a.gain.gainDb()));
        // 下げていたときも 1 秒で戻す
        AutoRig e;
        e.c.on = true;
        e.c.measured = -12.0;   // −6 dB から始める
        e.run(-12.0, 2.0);
        e.c.limiterOn = false;
        e.run(-12.0, 1.05);
        check(std::abs(e.gain.gainDb()) < 1e-9, "下げていても内蔵リミッターを OFF にすると 1 秒で 0 dB へ戻る", fmt("%.3f dB", e.gain.gainDb()));
    }
    {
        // 内蔵リミッターが強く掛かり続けている間は上げない（足した分を戻すのはできる）
        AutoRig a;
        a.c.on = true;
        a.c.measured = -24.0;     // +6 dB から始める
        a.c.limiterGain = 0.5f;   // −6 dB
        a.run(-28.0, 30.0);
        check(a.gain.guarding() && std::abs(a.gain.gainDb() - 6.0) < 1e-6, "内蔵リミッターが平均 3 dB より強く掛かっている間は上げない", fmt("%.3f dB", a.gain.gainDb()));
        a.run(-14.0, 40.0);
        check(std::abs(a.gain.gainDb() + 4.0) < 0.05, "そのときも下げるのはできる（目標の −4 dB まで）", fmt("%.3f dB", a.gain.gainDb()));
        a.c.limiterGain = 0.9f;   // −0.9 dB
        const double low = a.gain.gainDb();
        // 大きい音の 0.4 秒は 20 秒の窓から抜けるまで小さい音を相対ゲートで隠す（BS.1770 と同じ）。抜けてから上がる
        a.run(-28.0, 40.0);
        check(!a.gain.guarding() && a.gain.gainDb() > low + 2.0, "弱くなれば上げ始める", fmt("%.2f → %.2f dB", low, a.gain.gainDb()));
    }
    {
        // 最初の音量の測定（10 秒・掛ける前の音）。OFF の間もできる
        AutoRig a;
        a.c.measuring = true;
        a.c.measureRun = 1;
        a.run(-30.0, 3.0);
        a.c.measureRun = 2;   // 測り直すと前の音を数えない
        a.run(-22.0, 10.0);
        check(a.gain.measureRun() == 2 && std::abs(a.gain.measureIntegrated() + 22.0) < 0.1 && std::abs(a.gain.measureSeconds() - 10.0) < 0.02 && a.gain.gainDb() == 0.0,
              "OFF の間も 10 秒測れる。測り直すと前の音を数えない", fmt("%.2f LUFS / %.2f s", a.gain.measureIntegrated(), a.gain.measureSeconds()));
        // ON で測っている間は動かない
        AutoRig b;
        b.c.on = true;
        b.c.measuring = true;
        b.c.measureRun = 1;
        b.run(-30.0, 20.0);
        check(b.gain.gainDb() == 0.0 && std::abs(b.gain.measureIntegrated() + 30.0) < 0.1, "測っている間は足す量を変えない", fmt("%.3f dB", b.gain.gainDb()));
    }
    {
        // ブロックの大きさとレートで動きが変わらない
        AutoRig a(48000.0, 37), b(48000.0, 4096), c(44100.0, 512), d(192000.0, 2048);
        for (auto* x : {&a, &b, &c, &d}) {
            x->c.on = true;
            x->run(-26.0, 25.0);
        }
        check(std::abs(a.gain.gainDb() - b.gain.gainDb()) < 1e-6, "ブロックの大きさで足す量が変わらない", fmt("%.6f / %.6f dB", a.gain.gainDb(), b.gain.gainDb()));
        check(std::abs(c.gain.gainDb() - a.gain.gainDb()) < 0.06 && std::abs(d.gain.gainDb() - a.gain.gainDb()) < 0.06, "44.1 kHz と 192 kHz でも同じ速さ", fmt("%.3f / %.3f dB", c.gain.gainDb(), d.gain.gainDb()));
    }
    {
        // 開き直しても足している量は残る
        AutoRig a;
        a.c.on = true;
        a.c.measured = -24.0;
        a.run(-24.0, 2.0);
        a.gain.prepare(96000.0);
        check(std::abs(a.gain.gainDb() - 6.0) < 1e-6, "機材を開き直しても足している量は残る", fmt("%.3f dB", a.gain.gainDb()));
    }

    // 本体の中：VST の後・音量の前で掛かって、OBS へ渡す音が目標になる
    {
        Rig r;
        r.engine->params.eqOn.store(false);
        r.engine->params.autoGainOn.store(true);
        r.prepare(48000.0, 256, 200, 200);
        const double amp = std::pow(10.0, -28.0 / 20.0);
        std::vector<float> o(256);
        double phase = 0.0;
        const auto run = [&](double seconds) {
            const int blocks = static_cast<int>(seconds * 48000.0 / 256.0);
            for (int b = 0; b < blocks; ++b) {
                for (auto& v : o) {
                    v = static_cast<float>(amp * std::sin(phase));
                    phase += 2.0 * kPi * 1000.0 / 48000.0;
                }
                r.step(nullptr, o.data());
            }
        };
        run(60.0);
        r.engine->params.loudnessReset.store(true);
        run(5.0);
        const auto st = r.engine->autoGainState();
        check(std::abs(st.db - 10.0f) < 0.1f && std::abs(r.engine->loudness().integrated + 18.0f) < 0.2f, "本体：PC の音の −28 LUFS が OBS へ −18 LUFS で行く",
              fmt("%.2f dB / %.2f LUFS", st.db, r.engine->loudness().integrated));
        r.engine->params.masterFader.store(std::pow(10.0f, -3.0f / 20.0f));
        run(20.0);
        r.engine->params.loudnessReset.store(true);
        run(5.0);
        check(std::abs(r.engine->autoGainState().db - 10.0f) < 0.1f && std::abs(r.engine->loudness().integrated + 21.0f) < 0.2f, "音量を −3 dB にすると 3 小さい（自動は追いかけない）",
              fmt("%.2f dB / %.2f LUFS", r.engine->autoGainState().db, r.engine->loudness().integrated));
        // 配信の音のミュートの間は止める
        r.engine->params.masterMute.store(true);
        const double before = r.engine->autoGainState().db;
        for (int b = 0; b < static_cast<int>(10.0 * 48000.0 / 256.0); ++b) {
            for (auto& v : o)
                v = static_cast<float>(0.3 * std::sin(phase += 2.0 * kPi * 1000.0 / 48000.0));
            r.step(nullptr, o.data());
        }
        check(std::abs(r.engine->autoGainState().db - before) < 1e-4, "配信の音のミュートの間は止める", fmt("%.3f dB", r.engine->autoGainState().db));
        r.engine->params.masterMute.store(false);
        // 測定は掛ける前の音。番号が合うまで前の値
        r.engine->params.autoGainMeasureRun.store(5);
        r.engine->params.autoGainMeasureOn.store(true);
        run(10.0);
        const auto m = r.engine->autoGainState();
        check(m.measureRun == 5 && std::abs(m.measureIntegrated + 28.0f) < 0.15f && m.measureSeconds > 9.9, "本体：最初の音量の測定は掛ける前の音（−28）", fmt("%.2f LUFS / %.2f s", m.measureIntegrated, m.measureSeconds));
        r.engine->params.autoGainMeasureOn.store(false);
        r.engine->params.autoGainMeasured.store(-28.0f);
        r.engine->params.autoGainTarget.store(-16.0f);
        r.engine->params.autoGainRestart.fetch_add(1);
        run(1.2);
        check(std::abs(r.engine->autoGainState().db - 12.0f) < 0.01f, "本体：測り終えて最初の量へ（−16−(−28)=+12）", fmt("%.3f dB", r.engine->autoGainState().db));
    }
    {
        // 本体：OFF なら前と同じ音（ON にして戻した後も）
        Rig a, b;
        for (auto* r : {&a, &b}) {
            r->engine->params.eqOn.store(false);
            r->prepare(48000.0, 128, 200, 200);
        }
        b.engine->params.autoGainOn.store(true);
        b.engine->params.autoGainMeasured.store(-30.0f);   // +12 dB で始める。ON の間は音が違う
        std::vector<float> o(128);
        double phase = 0.0;
        int diff = 0, onDiff = 0;
        for (int blk = 0; blk < 3000; ++blk) {
            if (blk == 400)
                b.engine->params.autoGainOn.store(false);
            for (auto& v : o)
                v = static_cast<float>(0.05 * std::sin(phase += 2.0 * kPi * 440.0 / 48000.0));
            a.step(nullptr, o.data());
            b.step(nullptr, o.data());
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < 128; ++i) {
                    const bool differs = a.engine->tap(MasterOut)[c][i] != b.engine->tap(MasterOut)[c][i];
                    if (blk > 1000)
                        diff += differs ? 1 : 0;
                    else if (blk > 100 && blk < 400)
                        onDiff += differs ? 1 : 0;
                }
        }
        check(onDiff > 0 && diff == 0, "本体：OFF に戻った後は配信の音が 1 ビットも変わらない", std::to_string(onDiff) + " / " + std::to_string(diff));
    }
    {
        // 内蔵リミッターを OFF にした後も、自動調整が上げた分を 0 dB へ戻しきるまでは −1 dBFS を超えない（最終チェック 1 回目の A2・仕様書 2.113）
        Rig r;
        r.engine->params.eqOn.store(false);
        r.engine->params.autoGainOn.store(true);
        r.engine->params.autoGainMeasured.store(-30.0f);   // −18 − (−30) = +12 dB から
        r.prepare(48000.0, 256, 200, 200);
        std::vector<float> o(256);
        double phase = 0.0;
        const int offAt = static_cast<int>(2.0 * 48000.0 / 256.0);   // 上げきった後・5 秒の溜めの前なので自動では動かない
        float peak = 0.0f;
        double amp = 0.3;   // +12 dB で 1.19
        const auto block = [&] {
            for (auto& v : o)
                v = static_cast<float>(amp * std::sin(phase += 2.0 * kPi * 1000.0 / 48000.0));
            r.step(nullptr, o.data());
        };
        for (int b = 0; b < static_cast<int>(3.5 * 48000.0 / 256.0); ++b) {
            if (b == offAt)
                r.engine->params.limiterOn.store(false);
            block();
            if (b > offAt)
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < 256; ++i)
                        peak = std::max(peak, std::abs(r.engine->tap(MasterOut)[c][i]));
        }
        check(peak <= std::pow(10.0f, -1.0f / 20.0f) * 1.001f, "内蔵リミッターを OFF にした後の戻りの間も −1 dBFS を超えない", fmt("%.3f", peak));
        check(std::abs(r.engine->autoGainState().db) < 1e-6f, "試験の前提：自動調整は 0 dB に戻った", fmt("%.4f dB", r.engine->autoGainState().db));
        // 戻しきった後は掛けない（ボタンのとおり OFF）
        amp = 1.2;
        float after = 0.0f;
        for (int b = 0; b < static_cast<int>(0.3 * 48000.0 / 256.0); ++b) {
            block();
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < 256; ++i)
                    after = std::max(after, std::abs(r.engine->tap(MasterOut)[c][i]));
        }
        check(after > 1.1f, "0 dB に戻った後は内蔵リミッターを掛けない（OFF のまま）", fmt("%.3f", after));
    }
}

// アプリの列（仕様書 2.114）
void testAppColumn()
{
    std::printf("\n[アプリのトラック（仕様書 2.114）]\n");
    const auto impulseRun = [](bool limiterOn, bool direct, int appLatency, int& pcAt, int& appAt, bool& both, int extraExternalBuffer = 0) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.okeDirect.store(direct);
        p.directLatency.store(480);
        p.appDirectLatency.store(appLatency);
        p.slotKind[0].store(SlotApp);
        p.slotEqOn[0].store(false);
        p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(limiterOn);
        p.monitorOn[static_cast<size_t>(sendReturnPoint(0))].store(false);
        r.prepare(48000.0, 128, 200, 200);
        r.engine->appInput(0).prepare(48000.0, 48000.0, 128);   // PC の音の受け口と同じ形にする
        if (extraExternalBuffer > 0)
            r.engine->setExternalAppBufferSamples(0, r.engine->appInput(0).bufferedOutputSamples() + extraExternalBuffer);
        r.settle(0.5);   // 列の立ち上げと揃える遅れが落ち着くまで
        std::vector<float> oke(128, 0.0f);
        pcAt = appAt = -1;
        both = false;
        long long t = 0;
        for (int b = 0; b < 200; ++b) {
            std::fill(oke.begin(), oke.end(), 0.0f);
            float* const* in = r.engine->slotInputBuffer(0);
            std::fill_n(in[0], 128, 0.0f);
            std::fill_n(in[1], 128, 0.0f);
            if (b == 10)
                oke[5] = 0.25f;   // PC の音
            if (b == 30)
                in[0][5] = in[1][5] = 0.5f;   // アプリの列（20 ブロック後）
            r.step(nullptr, oke.data());
            for (int i = 0; i < 128; ++i, ++t) {
                const float v = r.engine->tap(MasterOut)[0][i];
                if (std::abs(v - 0.25f) < 0.02f && pcAt < 0)
                    pcAt = static_cast<int>(t);
                if (std::abs(v - 0.5f) < 0.04f && appAt < 0)
                    appAt = static_cast<int>(t);
            }
        }
        both = pcAt >= 0 && appAt >= 0;
    };
    {
        int pcAt = 0, appAt = 0;
        bool both = false;
        impulseRun(false, true, 480, pcAt, appAt, both);
        check(both && appAt - pcAt == 20 * 128, "直接：アプリのトラックは PC の音と同じ位置に揃う", std::to_string(pcAt) + " / " + std::to_string(appAt));
        impulseRun(false, true, 480, pcAt, appAt, both, 200);
        check(both && appAt - pcAt == 20 * 128 - 200, "外から受け取ったアプリ音を実際のバッファ長で揃える",
              std::to_string(pcAt) + " / " + std::to_string(appAt));
        impulseRun(true, true, 480, pcAt, appAt, both);
        check(both && appAt - pcAt == 20 * 128, "内蔵リミッター（0.5 ms）を ON にしても PC の音と揃う", std::to_string(pcAt) + " / " + std::to_string(appAt));
        impulseRun(false, false, 480, pcAt, appAt, both);
        check(both, "別の再生先：アプリのトラックも配信に流れる（「直接」の式で揃える）", std::to_string(pcAt) + " / " + std::to_string(appAt));
    }
    {
        // ミュートは配信だけ。モニターの行は残る。内蔵 EQ と内蔵リミッターが掛かる
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.slotKind[0].store(SlotApp);
        p.slotEqOn[0].store(false);
        const auto point = static_cast<size_t>(sendReturnPoint(0));
        p.monitorOn[point].store(true);
        r.prepare(48000.0, 128, 200, 200);
        double phase = 0.0;
        const auto feed = [&](double amp, double seconds) {
            double master = 0.0, tap = 0.0;
            const int blocks = static_cast<int>(seconds * 48000.0 / 128.0);
            for (int b = 0; b < blocks; ++b) {
                float* const* in = r.engine->slotInputBuffer(0);
                for (int i = 0; i < 128; ++i) {
                    in[0][i] = in[1][i] = static_cast<float>(amp * std::sin(phase));
                    phase += 2.0 * kPi * 440.0 / 48000.0;
                }
                r.step(nullptr, nullptr);
                if (b > blocks / 2)
                    for (int i = 0; i < 128; ++i) {
                        master = std::max(master, static_cast<double>(std::abs(r.engine->tap(MasterOut)[0][i])));
                        tap = std::max(tap, static_cast<double>(std::abs(r.engine->tap(static_cast<MonitorPoint>(point))[0][i])));
                    }
            }
            return std::pair<double, double>(master, tap);
        };
        auto a = feed(0.3, 1.0);
        check(a.first > 0.28 && a.second > 0.28, "アプリのトラックの音が配信とモニターの行に出る", fmt("%.3f / %.3f", a.first, a.second));
        p.sendMutes[0].store(true);
        a = feed(0.3, 1.0);
        check(a.first < 1e-6 && a.second > 0.28, "ミュートは配信だけ（モニターの行には残る）", fmt("%.6f / %.3f", a.first, a.second));
        p.sendMutes[0].store(false);
        p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(true);
        a = feed(1.5, 2.0);
        check(a.first <= std::pow(10.0, -1.0 / 20.0) + 1e-4, "内蔵リミッターで −1.0 dBFS を超えない", fmt("%.4f", a.first));
        p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(false);
        p.slotEqOn[0].store(true);
        Rig q;
        q.engine->params.eqOn.store(false);
        q.engine->params.slotKind[0].store(SlotApp);
        q.engine->params.slotEqOn[0].store(true);
        q.prepare(48000.0, 128, 200, 200);
        double qPhase = 0.0, peak = 0.0;
        for (int b = 0; b < 750; ++b) {
            float* const* in = q.engine->slotInputBuffer(0);
            for (int i = 0; i < 128; ++i) {
                in[0][i] = in[1][i] = static_cast<float>(0.3 * std::sin(qPhase));
                qPhase += 2.0 * kPi * 1500.0 / 48000.0;
            }
            q.step(nullptr, nullptr);
            if (b > 400)
                for (int i = 0; i < 128; ++i)
                    peak = std::max(peak, static_cast<double>(std::abs(q.engine->tap(MasterOut)[0][i])));
        }
        check(peak < 0.29, "内蔵 EQ で 1500 Hz が少し下がる", fmt("%.3f", peak));
    }
    // 入口を何で埋めるか（v1.00 の検査 2026-11-19）。絞っている間は今の種類の音で埋める
    {
        using F = MixerEngine::SlotFeed;
        check(MixerEngine::slotFeed(SlotInput, SlotApp) == F::Input && MixerEngine::slotFeed(SlotApp, SlotInput) == F::App, "入力とアプリの間で替わる間は、絞っている今の種類の音で埋める");
        check(MixerEngine::slotFeed(SlotSend, SlotApp) == F::App && MixerEngine::slotFeed(SlotSend, SlotInput) == F::Input && MixerEngine::slotFeed(SlotApp, SlotApp) == F::App && MixerEngine::slotFeed(SlotInput, SlotInput) == F::Input
                  && MixerEngine::slotFeed(SlotApp, SlotSend) == F::App && MixerEngine::slotFeed(SlotInput, SlotPad) == F::Input && MixerEngine::slotFeed(SlotPad, SlotSend) == F::None && MixerEngine::slotFeed(SlotJukebox, SlotJukebox) == F::None,
              "ほかの組み合わせは前と同じ");
    }
    // 入力のトラックとアプリのトラックの間で種類が替わる（セーブデータの切り替え）。前の種類の音を新しい種類へ持ち越さない・段差を出さない
    {
        const auto switchRun = [](int from, int to, double& stepMax, double& leftover) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.slotKind[0].store(from);
            p.slotEqOn[0].store(false);
            p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(false);
            p.monitorOn[static_cast<size_t>(sendReturnPoint(0))].store(false);
            r.prepare(48000.0, 128, 200, 200);
            // コールバックと同じく slotFeed で埋める。前の種類の音は +0.3・新しい種類の音は −0.2
            const auto fill = [&] {
                float* const* in = r.engine->slotInputBuffer(0);
                const auto feed = MixerEngine::slotFeed(r.engine->slotKindNow(0), p.slotKind[0].load());
                const bool fromFeed = feed == (from == SlotApp ? MixerEngine::SlotFeed::App : MixerEngine::SlotFeed::Input);
                const bool toFeed = feed == (to == SlotApp ? MixerEngine::SlotFeed::App : MixerEngine::SlotFeed::Input);
                const float v = fromFeed ? 0.3f : toFeed ? -0.2f : 0.0f;
                std::fill_n(in[0], 128, v);
                std::fill_n(in[1], 128, v);
            };
            for (int b = 0; b < 400; ++b) {
                fill();
                r.step(nullptr, nullptr);
            }
            p.slotKind[0].store(to);
            stepMax = 0.0;
            leftover = 0.0;
            float last = r.engine->tap(MasterOut)[0][127];
            for (int b = 0; b < 400; ++b) {
                fill();
                const int before = r.engine->slotKindNow(0);
                r.step(nullptr, nullptr);
                for (int i = 0; i < 128; ++i) {
                    const float v = r.engine->tap(MasterOut)[0][i];
                    stepMax = std::max(stepMax, static_cast<double>(std::abs(v - last)));
                    last = v;
                }
                // 種類が替わったブロックの入口に、前の種類の音が残っていないか
                if (before != to && r.engine->slotKindNow(0) == to) {
                    const float* const* in = r.engine->slotInputBuffer(0);
                    for (int i = 0; i < 128; ++i)
                        leftover = std::max(leftover, static_cast<double>(std::abs(in[0][i])));
                }
            }
        };
        double step = 0.0, left = 0.0;
        switchRun(SlotInput, SlotApp, step, left);
        check(step < 0.02 && left == 0.0, "入力のトラック → アプリのトラック：段差なし・前の音を持ち越さない", fmt("%.4f / %.3f", step, left));
        switchRun(SlotApp, SlotInput, step, left);
        check(step < 0.02 && left == 0.0, "アプリのトラック → 入力のトラック：段差なし・前の音を持ち越さない", fmt("%.4f / %.3f", step, left));
    }
    // 空いた置き場にアプリのトラックを足す（v1.00 の検査 2026-11-19 の 2 回目）。コールバックが入口を埋めないと決めた（前の種類が空き）後に
    // 画面が種類を書くと、そのブロックの入口には前に使っていたトラックの古い音が残っている。それを配信に出さない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotInput);
        p.slotEqOn[0].store(false);
        p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(false);
        p.monitorOn[static_cast<size_t>(sendReturnPoint(0))].store(false);
        r.prepare(48000.0, 128, 200, 200);
        const auto fill = [&](float v) {
            float* const* in = r.engine->slotInputBuffer(0);
            std::fill_n(in[0], 128, v);
            std::fill_n(in[1], 128, v);
        };
        for (int b = 0; b < 400; ++b) {
            fill(0.3f);
            r.step(nullptr, nullptr);
        }
        // 入力のトラックを消す。消すと空き（センド）になり、コールバックは入口を埋めない（古い音が残る）
        p.slotKind[0].store(SlotSend);
        for (int b = 0; b < 400; ++b) {
            if (MixerEngine::slotFeed(r.engine->slotKindNow(0), p.slotKind[0].load()) == MixerEngine::SlotFeed::Input)
                fill(0.3f);
            r.step(nullptr, nullptr);
        }
        check(r.engine->slotKindNow(0) == SlotSend && std::abs(r.engine->slotInputBuffer(0)[0][0] - 0.3f) < 1e-6f, "試験の前提：空いた置き場の入口に前の音が残っている");
        // コールバックが「埋めない」と決めた後に、画面がアプリのトラックを足した（同じブロックで種類が替わる）
        p.slotKind[0].store(SlotApp);
        double peak = 0.0;
        for (int b = 0; b < 200; ++b) {
            if (b > 0)
                fill(0.0f);   // 受け取りはまだ用意できていない（コールバックは 0 で埋める）
            r.step(nullptr, nullptr);
            for (int i = 0; i < 128; ++i)
                peak = std::max(peak, static_cast<double>(std::abs(r.engine->tap(MasterOut)[0][i])));
        }
        check(peak < 1e-6, "空いた置き場にアプリのトラックを足しても、前のトラックの古い音を出さない", fmt("%.4f", peak));
    }
    // アプリのトラックの最後の VST を外す（v1.00 の検査 2026-11-19）。開くのを 0.1 秒の上限まで待たない
    {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotApp);
        p.slotEqOn[0].store(false);
        p.stripFx[static_cast<size_t>(stripFxOfSlot(0))].limiterOn.store(false);
        DelayChain active(0), quiet(0, 1.0f, false);
        r.engine->setChainBeforeStart(Column::Aux, &active);
        r.prepare(48000.0, 128, 200, 200);
        const auto feed = [&] {
            float* const* in = r.engine->slotInputBuffer(0);
            std::fill_n(in[0], 128, 0.3f);
            std::fill_n(in[1], 128, 0.3f);
            r.step(nullptr, nullptr);
        };
        for (int b = 0; b < 400; ++b)
            feed();
        r.engine->requestChainSwap(Column::Aux, &quiet);
        int silent = 0, back = -1;
        for (int b = 0; b < 400 && back < 0; ++b) {
            feed();
            float low = 1.0f;
            for (int i = 0; i < 128; ++i)
                low = std::min(low, std::abs(r.engine->tap(MasterOut)[0][i]));
            if (low < 0.01f)
                ++silent;
            else if (silent > 0 && low > 0.29f)
                back = b;
        }
        const double ms = silent * 128.0 / 48.0;
        check(back >= 0 && ms < 60.0, "アプリのトラックの最後の VST を外しても、無音は短い", fmt("%.1f ms", ms));
        r.engine->setChainBeforeStart(Column::Aux, nullptr);
    }
}

// 別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）
void testInputOffset2142()
{
    std::printf("\n[別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）]\n");
    constexpr int kLi = 200;
    // 1 つのパルスが配信の音に出る位置（設定し終えてからのサンプル）。voice なら声へ、そうでなければ別の入力へ at に入れる
    const auto pulseAt = [](bool windows, int trim, bool voice, int at, int* bp) {
        Rig r;
        auto& p = r.engine->params;
        p.eqOn.store(false);
        p.limiterOn.store(false);
        p.slotKind[0].store(SlotInput);
        p.slotWindows[0].store(windows);
        p.slotTrim[0].store(trim);
        p.monitorOn[static_cast<size_t>(sendReturnPoint(0))].store(false);
        r.prepare(48000.0, 128, kLi, 200);
        r.engine->windowsInput(0).prepare(48000.0, 48000.0, 128);
        // 本体のコールバックと同じく、受け口を読めたことを毎ブロック伝える（2026-11-21 の検査から、伝えないブロックは出口を閉じる）
        for (int b = 0; b < static_cast<int>(0.5 * 48000.0 / 128) + 1; ++b) {
            r.engine->setWindowsFed(0, true);
            r.step(nullptr, nullptr);
        }
        if (bp != nullptr)
            *bp = r.engine->windowsInput(0).bufferedOutputSamples();
        std::vector<float> mic(128, 0.0f);
        int found = -1;
        long long t = 0;
        for (int b = 0; b < 400; ++b) {
            r.engine->setWindowsFed(0, true);
            std::fill(mic.begin(), mic.end(), 0.0f);
            float* const* in = r.engine->slotInputBuffer(0);
            std::fill_n(in[0], 128, 0.0f);
            std::fill_n(in[1], 128, 0.0f);
            const int base = b * 128;
            if (at >= base && at < base + 128) {
                if (voice)
                    mic[static_cast<size_t>(at - base)] = 0.5f;
                else
                    in[0][at - base] = in[1][at - base] = 0.5f;
            }
            r.step(mic.data(), nullptr);
            for (int i = 0; i < 128; ++i, ++t)
                if (found < 0 && std::abs(r.engine->tap(MasterOut)[0][i]) > 0.05f)
                    found = static_cast<int>(t);
        }
        return found;
    };
    const int at = 20 * 128 + 5;
    // ASIO の入力：声と同じ位置。ずれ調整の分だけずれる
    {
        const int voice0 = pulseAt(false, 0, true, at, nullptr);
        const int slot0 = pulseAt(false, 0, false, at, nullptr);
        check(voice0 >= 0 && slot0 == voice0, "ASIO の入力：ずれ調整 0 なら声と同じサンプルに届く", std::to_string(voice0) + " / " + std::to_string(slot0));
        const int voicePlus = pulseAt(false, 480, true, at, nullptr);
        const int slotPlus = pulseAt(false, 480, false, at, nullptr);
        check(voicePlus == voice0 && slotPlus - voicePlus == 480, "＋10 ms：別の入力だけ 10 ms 遅れる。声は動かない", std::to_string(voicePlus) + " / " + std::to_string(slotPlus));
        const int voiceMinus = pulseAt(false, -480, true, at, nullptr);
        const int slotMinus = pulseAt(false, -480, false, at, nullptr);
        check(slotMinus - voiceMinus == -480 && voiceMinus - voice0 == 480, "−10 ms：別の入力が 10 ms 早く、ほかの音（声）が 10 ms 遅れる", std::to_string(voiceMinus) + " / " + std::to_string(slotMinus));
    }
    // Windows の入力デバイス：Windows の時刻から読むまで（Bp）と声が届くまで（Li）の差を戻す。
    // 同じ時刻に入った音は、声へは at に、Windows の受け口からは at − Li ＋ Bp に来る
    {
        int bp = 0;
        const int voice0 = pulseAt(true, 0, true, at, &bp);
        const int asioVoice = pulseAt(false, 0, true, at, nullptr);
        const int slot0 = pulseAt(true, 0, false, at - kLi + bp, nullptr);
        check(bp > kLi && voice0 >= 0 && slot0 == voice0, "Windows の入力デバイス：同じ時刻の音が声と同じサンプルに届く",
              std::to_string(bp) + " / " + std::to_string(voice0) + " / " + std::to_string(slot0));
        check(voice0 - asioVoice == bp - kLi, "Windows の入力デバイスの分だけ配信の音全体が遅れる（Bp − Li）", std::to_string(voice0 - asioVoice) + " / " + std::to_string(bp - kLi));
        const int slotPlus = pulseAt(true, 480, false, at - kLi + bp, nullptr);
        const int voicePlus = pulseAt(true, 480, true, at, nullptr);
        // 声を遅らせていた分（Bp − Li）が 10 ms 減る。別の入力はそのままの位置で、ほかの音が 10 ms 早くなる（配信全体の遅れも 10 ms 減る）
        check(slotPlus - voicePlus == 480 && voicePlus == voice0 - 480 && slotPlus == slot0, "Windows の入力デバイスで＋10 ms は別の入力がほかの音より 10 ms 遅れる",
              std::to_string(voicePlus) + " / " + std::to_string(slotPlus));
        const int slotMinus = pulseAt(true, -480, false, at - kLi + bp, nullptr);
        const int voiceMinus = pulseAt(true, -480, true, at, nullptr);
        check(slotMinus - voiceMinus == -480 && voiceMinus - voice0 == 480, "Windows の入力デバイスで −10 ms はほかの音を 10 ms 遅らせる", std::to_string(voiceMinus) + " / " + std::to_string(slotMinus));
    }
    // ヘッドホンには効かない：モニターの行は揃える遅れの前で取る
    {
        const auto monitorAt = [](int trim) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.slotKind[0].store(SlotInput);
            p.slotTrim[0].store(trim);
            for (auto& m : p.monitorOn)
                m.store(false);
            p.monitorOn[static_cast<size_t>(sendReturnPoint(0))].store(true);
            r.prepare(48000.0, 128, kLi, 200);
            r.settle(0.5);
            int found = -1;
            long long t = 0;
            for (int b = 0; b < 100; ++b) {
                float* const* in = r.engine->slotInputBuffer(0);
                std::fill_n(in[0], 128, 0.0f);
                std::fill_n(in[1], 128, 0.0f);
                if (b == 10)
                    in[0][5] = in[1][5] = 0.5f;
                r.step(nullptr, nullptr);
                for (int i = 0; i < 128; ++i, ++t)
                    if (found < 0 && std::abs(r.outL[static_cast<size_t>(i)]) > 0.02f)
                        found = static_cast<int>(t);
            }
            return found;
        };
        const int m0 = monitorAt(0), mPlus = monitorAt(4800), mMinus = monitorAt(-4800);
        check(m0 >= 0 && mPlus == m0 && mMinus == m0, "ヘッドホン（モニターの行）はずれ調整で動かない", std::to_string(m0) + " / " + std::to_string(mPlus) + " / " + std::to_string(mMinus));
    }
}

// 2026-11-21 の検査（2.141〜2.144 の後）で直したところ
void testAudit20261121()
{
    std::puts("2026-11-21 の検査");
    const auto db = [](double x) { return 20.0 * std::log10(std::max(x, 1e-30) / 0.3); };   // 声（0.3）から何 dB
    {
        // A1：内蔵リバーブを OFF にした後も余韻が鳴っている間（2.143）は、残響を通す遅延線を一度に変えない。
        // 前は OFF なら余韻がないとみなしていたので、VST の抜き差しで声の遅れが変わると、鳴っている余韻が段差で飛んだ
        const auto run = [&](bool offFirst) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.okeDirect.store(true);
            auto& fx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
            fx.reverbOn.store(true);
            fx.reverbAmount.store(1.0f);
            fx.reverbSeconds.store(3.0f);
            r.prepare(48000.0, 256, 200, 200);
            auto chain = std::make_unique<DelayChain>(1024);
            std::vector<float> m(256), all;
            long long pos = 0;
            for (int b = 0; b < 800; ++b) {
                for (auto& v : m)
                    v = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 220.0 * static_cast<double>(pos++) / 48000.0));
                if (offFirst && b == 390)
                    fx.reverbOn.store(false);
                if (b == 400)
                    r.engine->requestChainSwap(Column::Voice, chain.get());
                r.step(m.data(), nullptr);
                all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 256);
            }
            const bool ringing = r.engine->reverb(stripFxOfVoice(0)).running();
            r.engine->setChainBeforeStart(Column::Voice, nullptr);
            (void) r.engine->takeRetiredChain(Column::Voice);
            const auto h = highsAbove4k(all);
            return std::make_pair(peakBetween(h, 400 * 256, 800 * 256), ringing);
        };
        const auto [stay, stayRinging] = run(false);
        const auto [off, offRinging] = run(true);
        std::printf("    VST の抜き差しの間の 4 kHz より上：ON のまま %.1f dB・OFF の後の余韻 %.1f dB（声から）\n", db(stay), db(off));
        check(offRinging && db(off) < db(stay) + 6.0, "OFF の後の余韻が鳴っている間に VST を抜き差ししても、余韻が段差で飛ばない（2.143 の後戻り）",
              fmt("%.1f dB", db(off)) + fmt("（ON のまま %.1f dB）", db(stay)));
        (void) stayRinging;
    }
    {
        // D1：別の入力の Windows の入力デバイスを A から B へ替える。本体のコールバック（受け口を読んで、読めたかを伝える）と
        // 受け取りの係（15 ms ＋ 2 ブロックの後につなぎ直して、受け口を準備し直す）と画面（0.27 秒閉じる）の順番をまねる。
        // fixed が false のときは出口を閉じない（直す前と同じ動き）
        const auto run = [&](bool fixed) {
            Rig r;
            auto& p = r.engine->params;
            p.eqOn.store(false);
            p.limiterOn.store(false);
            p.slotKind[0].store(SlotInput);
            p.slotWindows[0].store(true);
            r.prepare(48000.0, 128, 200, 200);
            auto& in = r.engine->windowsInput(0);
            in.prepare(48000.0, 48000.0, 128);
            std::vector<float> l(128), rr(128), all;
            long long pos = 0;
            double hz = 220.0;
            for (int b = 0; b < 700; ++b) {
                if (b == 300) {
                    // 画面が B を選ぶ。番号を進めて、出口を閉じる
                    p.slotSourceSerial[0].fetch_add(1);
                    if (fixed)
                        p.slotWindowsHold[0].store(true);
                }
                if (fixed && b == 300 + 101)
                    p.slotWindowsHold[0].store(false);   // 15 ms ＋ 2 ブロック ＋ 0.25 秒
                const bool preparing = b >= 308 && b < 311;   // 受け取りの係が B へつなぎ直している間は読めない
                if (b == 311) {
                    in.prepare(48000.0, 48000.0, 128);
                    hz = 330.0;
                }
                float* const* buf = r.engine->slotInputBuffer(0);
                bool fed = false;
                if (!preparing) {
                    for (int i = 0; i < 128; ++i, ++pos)
                        l[static_cast<size_t>(i)] = rr[static_cast<size_t>(i)] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(pos) / 48000.0));
                    in.push(l.data(), rr.data(), 128, r.now);
                    in.pull(buf[0], buf[1], 128, r.now);
                    fed = in.readingNow();
                } else {
                    pos += 128;
                    std::fill_n(buf[0], 128, 0.0f);
                    std::fill_n(buf[1], 128, 0.0f);
                }
                r.engine->setWindowsFed(0, fixed ? fed : true);
                r.step(nullptr, nullptr);
                all.insert(all.end(), r.engine->tap(MasterOut)[0], r.engine->tap(MasterOut)[0] + 128);
            }
            const auto h = highsAbove4k(all);
            double level = 0.0;
            for (size_t i = 650 * 128; i < 700 * 128; ++i)
                level = std::max(level, static_cast<double>(std::abs(all[i])));
            size_t worstAt = 0;
            for (size_t i = 300 * 128; i < 700 * 128; ++i)
                if (std::abs(h[i]) > std::abs(h[worstAt]))
                    worstAt = i;
            std::printf("    （%s：一番大きいのはブロック %zu の %zu サンプル目）\n", fixed ? "直した後" : "直す前の動き", worstAt / 128, worstAt % 128);
            return std::make_tuple(peakBetween(h, 200 * 128, 290 * 128), peakBetween(h, 300 * 128, 700 * 128), level);
        };
        const auto [steadyOld, switchOld, levelOld] = run(false);
        const auto [steady, atSwitch, level] = run(true);
        std::printf("    A から B へ替える間の 4 kHz より上：直す前の動き %.1f dB・直した後 %.1f dB（替える前 %.1f dB・声から）\n", db(switchOld), db(atSwitch), db(steady));
        // 残るのは入口の絞り 1 回分の角（ASIO の入力を替えたときと同じ・−60 dB ほど）
        check(db(atSwitch) < -58.0 && level > 0.2, "Windows の入力デバイスを A から B へ替えても、前の音が戻ったり段差で切れたり始まったりしない",
              fmt("%.1f dB", db(atSwitch)) + fmt("（直す前の動き %.1f dB）", db(switchOld)) + fmt("・B の大きさ %.3f", level));
        (void) steadyOld;
        (void) levelOld;
    }
}

int main(int argc, char** argv)
{
    useWorkTemp();
#ifdef _WIN32
    std::system("chcp 65001 > nul");
#endif
    if (argc > 1 && std::string(argv[1]) == "--hash") {
        audioHash();
        return 0;
    }
    if (argc > 2 && std::string(argv[1]) == "--only") {
        // 作っている途中で一部だけ流す（autogain・reverb）
        const std::string what = argv[2];
        if (what == "autogain")
            testAutoGain();
        else if (what == "reverb")
            testReverb();
        else if (what == "audit1121")
            testAudit20261121();
        std::printf("\n合格 %d / 不合格 %d\n", g_passed, g_failed);
        return g_failed == 0 ? 0 : 1;
    }
    if (argc > 1 && std::string(argv[1]) == "--long") {
        testLong(argc > 2 ? std::atof(argv[2]) : 1.0);
        std::printf("\n合格 %d / 不合格 %d\n", g_passed, g_failed);
        return g_failed == 0 ? 0 : 1;
    }
    testPassThrough();
    testDelayFormula();
    testEq();
    testMonitors();
    testMuteAndAux();
    testSends();
    testSendMute();
    testBgm();
    testLimiter();
    testExtraOutput();
    testChannelStrip();
    testFilterPosition();
    testSlots();
    testJukeboxPath();
    testStripLimiter();
    testReviewFixes();
    testReverb();
    testSplit();
    testDirect();
    testDirectMeasure();
    testDropoutWarning();
    testKeys();
    testNoClicks();
    testChainSwap();
    testBadAudio();
    testPcInput();
    testAuditPcInput();
    testAuditEngine();
    testAuditSmall();
    testAudit030();
    testFixes031();
    testPcApps();
    testAudit031Round();
    testAudit031Round3();
    testAudit031Round4();
    testAudit031Round5();
    testExtraSend();
    testPcAppVolume();
    testOutputColumn();
    testSlotDest();
    testOptimizedSameBits();
    testTape();
    testObsSender();
    testX();
    testMeasure();
    testBreakPhones();
    testV035Engine();
    testBgmFades();
    testLoudness();
    testAutoGain();
    testAppColumn();
    testInputOffset2142();
    testAudit20261121();
    testV033Engine();
    testAudit20261112();
    testRealtimeSafety();
    testCpu();
    std::printf("\n合格 %d / 不合格 %d\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
