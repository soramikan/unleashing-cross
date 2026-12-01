// 段階 3 の試験：本物の音の中心（MixerEngine と ObsSender）→ 共有メモリ → プラグイン → OBS の本体（libobs）を通して、
// 最終ミックスに現れた音の位置と大きさを確かめる。OBS の画面もゆるいこの設定も使わず、音声機器も開かない。
//
// 使い方：test_obs <試験の名前> <プラグインの DLL> <プラグインの data> [引数...]
// OBS の本体が終了の処理で止まることがあるので、1 つの試験を 1 つのプロセスで動かして、測定の後はそのまま抜ける。
#include <obs.h>
#include <util/base.h>
#include <util/platform.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/SharedMapping.h"
#include "../../src/core/MixerEngine.h"

using namespace unleashing;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr const char* kSourceId = "unleashing_mixer_source";
constexpr double kMaxOffsetMs = 2.0;       // マイクに入った時刻からのずれの許容
constexpr double kLowBufferSlackMs = 25.0; // 固定のバッファでは OBS の区切り（21.3 ms）の分は待たされる

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("  %s %s %s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.c_str());
    std::fflush(stdout);
    (ok ? g_pass : g_fail) += 1;
}

std::string fmt(const char* format, ...)
{
    char buffer[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    return buffer;
}

double g_ticks = 1.0;
double g_obsMinusQpcNs = 0.0;

double qpcSeconds()
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return static_cast<double>(v.QuadPart) / g_ticks;
}

double secondsToObsNs(double seconds)
{
    return seconds * 1.0e9 + g_obsMinusQpcNs;
}

// ASIO のコールバックの代わりなので正確に待つ。窓のないプロセスでは Windows の短い待ちが 15.6 ms 単位になることが
// あり（他のアプリの状態で変わる）、Sleep に任せると試験の時計そのものが揺れて、本体の不具合のように見える
void waitUntil(double seconds)
{
    for (;;) {
        const double remain = seconds - qpcSeconds();
        if (remain <= 0.0)
            return;
        if (remain > 0.020)
            Sleep(1);
        else
            YieldProcessor();
    }
}

// 遅延の分かっている VST の代わり
class FixedDelay final : public AudioChain {
public:
    explicit FixedDelay(int samples) : latency_(samples)
    {
        buffer_[0].assign(static_cast<size_t>(samples) + 1, 0.0f);
        buffer_[1].assign(static_cast<size_t>(samples) + 1, 0.0f);
    }
    void process(float* const* io, int n) override
    {
        const size_t size = buffer_[0].size();
        for (int c = 0; c < 2; ++c) {
            size_t pos = pos_;
            for (int i = 0; i < n; ++i) {
                buffer_[c][pos] = io[c][i];
                pos = (pos + 1) % size;
                io[c][i] = buffer_[c][pos];
            }
        }
        pos_ = (pos_ + static_cast<size_t>(n)) % size;
    }
    int latencySamples() const override { return latency_; }
    bool hasActiveProcessing() const override { return true; }

private:
    int latency_;
    std::vector<float> buffer_[2];
    size_t pos_ = 0;
};

// ASIO のコールバックの代わりに、本物の音の中心を実時間で回す
class Writer {
public:
    struct Options {
        double rate = 48000.0;
        int block = 256;
        int li = 279;
        int lo = 296;
        int v = 0;
        int m = 0;
        double ppm = 0.0;
        bool tone = false;   // 1 kHz −20 dBFS。false なら 0.25 秒ごとのクリック
        bool quietTone = false;   // クリックの下に −40 dBFS の音を入れる（OBS のメーターで途切れを見るため）
    };

    ~Writer() { stop(); }

    bool start(SharedMapping& shared, const Options& options)
    {
        options_ = options;
        voiceChain_ = options.v > 0 ? std::make_unique<FixedDelay>(options.v) : nullptr;
        masterChain_ = options.m > 0 ? std::make_unique<FixedDelay>(options.m) : nullptr;
        engine_ = std::make_unique<MixerEngine>();
        engine_->params.startupFade.store(false);
        engine_->setChainBeforeStart(Column::Voice, voiceChain_.get());
        engine_->setChainBeforeStart(Column::Master, masterChain_.get());
        MixerEngine::Config cfg;
        cfg.sampleRate = options.rate;
        cfg.maxBlock = options.block;
        cfg.inputLatency = options.li;
        cfg.outputLatency = options.lo;
        cfg.ticksPerSecond = g_ticks;
        engine_->prepare(cfg, shared.audio(), SharedMapping::wake, shared.wakeArg());
        stopFlag_.store(false);
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop()
    {
        stopFlag_.store(true);
        if (thread_.joinable())
            thread_.join();
    }

    void stallFor(double seconds) { stallSeconds_.store(seconds); }

    std::vector<double> clicksNs()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return clicks_;
    }

    MixerEngine& engine() { return *engine_; }

    // このスレッドがブロックの時刻から一番遅れた時間
    double maxLateMs() const { return maxLateMs_.load(); }

private:
    void run()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        const Options o = options_;
        const double effective = o.rate * (1.0 + o.ppm * 1e-6);
        const double period = o.block / effective;
        const int clickEvery = static_cast<int>(o.rate / 4.0);
        std::vector<float> mic(static_cast<size_t>(o.block)), outL(mic), outR(mic);
        double nominal = qpcSeconds() + 0.002;
        unsigned long long index = 0;
        double phase = 0.0;
        const double phaseStep = 2.0 * kPi * 1000.0 / o.rate;
        while (!stopFlag_.load()) {
            waitUntil(nominal);
            maxLateMs_.store(std::max(maxLateMs_.load(), (qpcSeconds() - nominal) * 1000.0));
            const double stall = stallSeconds_.exchange(0.0);
            if (stall > 0.0) {
                nominal += stall;
                waitUntil(nominal);
            }
            for (int i = 0; i < o.block; ++i) {
                float value = 0.0f;
                if (o.tone) {
                    value = static_cast<float>(0.1 * std::sin(phase));
                    phase += phaseStep;
                } else if (index % static_cast<unsigned long long>(clickEvery) == 0 && index > 0) {
                    value = 0.25f;
                    // このサンプルがマイクに入った時刻。これが映像の時刻になる
                    const double micTime = nominal + static_cast<double>(i - o.li) / effective;
                    std::lock_guard<std::mutex> lock(mutex_);
                    clicks_.push_back(secondsToObsNs(micTime));
                }
                if (o.quietTone) {
                    value += static_cast<float>(0.01 * std::sin(phase));
                    phase += phaseStep;
                }
                mic[static_cast<size_t>(i)] = value;
                ++index;
            }
            std::fill_n(engine_->okeInputBuffer()[0], o.block, 0.0f);
            std::fill_n(engine_->okeInputBuffer()[1], o.block, 0.0f);
            engine_->processWithOke(mic.data(), mic.data(), outL.data(), outR.data(), o.block, qpcSeconds());
            nominal += period;
        }
    }

    Options options_;
    std::unique_ptr<FixedDelay> voiceChain_, masterChain_;
    std::unique_ptr<MixerEngine> engine_;
    std::thread thread_;
    std::atomic<bool> stopFlag_{false};
    std::atomic<double> stallSeconds_{0.0};
    std::atomic<double> maxLateMs_{0.0};
    std::mutex mutex_;
    std::vector<double> clicks_;
};

// --- OBS の本体 ---------------------------------------------------------------

std::atomic<int> g_lagWarnings{0};
std::atomic<int> g_maxWarnings{0};
std::atomic<int> g_localeWarnings{0};
std::atomic<int> g_bufferingMs{0};

void logHandler(int level, const char* format, va_list args, void*)
{
    char buffer[1024];
    std::vsnprintf(buffer, sizeof buffer, format, args);
    if (std::strstr(buffer, "is lagging"))
        ++g_lagWarnings;
    if (std::strstr(buffer, "Max audio buffering"))
        ++g_maxWarnings;
    if (std::strstr(buffer, "locale") || std::strstr(buffer, "Failed to find file"))
        ++g_localeWarnings;
    if (const char* found = std::strstr(buffer, "total audio buffering is now "))
        g_bufferingMs.store(std::atoi(found + std::strlen("total audio buffering is now ")));
    if (level <= LOG_WARNING || std::strstr(buffer, "[unleashing-obs]"))
        std::fprintf(stderr, "[obs] %s\n", buffer);
}

struct Mix {
    std::mutex mutex;
    std::vector<float> samples;
    std::vector<uint64_t> tickNs;
    double rate = 48000.0;
};
Mix g_mix;

// 誰が遅れたかを見分ける値。OBS のバッファより「届いていない時間」が長いと、OBS は時刻を 1 区切り進める
std::atomic<double> g_maxTickGapMs{0.0};      // OBS の区切りの間隔の最大
std::atomic<double> g_maxUncoveredMs{0.0};    // 届いた音の時刻の終わりから、今までの時間の最大
std::atomic<uint64_t> g_uncoveredFromNs{0};   // これより後だけを数える（始めの準備を除く）

void mixCallback(void*, size_t, audio_data* data)
{
    static uint64_t last = 0;
    const uint64_t now = os_gettime_ns();
    // バッファを増やす間は区切りが止まるので、始めの準備は数えない
    if (g_uncoveredFromNs.load() != 0 && last > g_uncoveredFromNs.load())
        g_maxTickGapMs.store(std::max(g_maxTickGapMs.load(), static_cast<double>(now - last) * 1e-6));
    last = now;
    std::lock_guard<std::mutex> lock(g_mix.mutex);
    const auto* left = reinterpret_cast<const float*>(data->data[0]);
    g_mix.samples.insert(g_mix.samples.end(), left, left + data->frames);
    g_mix.tickNs.push_back(data->timestamp);
}

bool startObs(double rate, bool low, const std::string& plugin, const std::string& dataDir)
{
    base_set_log_handler(logHandler, nullptr);
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    const std::string cfg = std::string(tmp) + "unleashing-test-obs";
    CreateDirectoryA(cfg.c_str(), nullptr);
    if (!obs_startup("en-US", cfg.c_str(), nullptr))
        return false;

    obs_audio_info2 ai = {};
    ai.samples_per_sec = static_cast<uint32_t>(rate);
    ai.speakers = SPEAKERS_STEREO;
    ai.max_buffering_ms = low ? 20 : 0;
    ai.fixed_buffering = low;
    if (!obs_reset_audio2(&ai))
        return false;

    // ミックスの経路は映像のビューに属するので、小さな映像も動かす（画面には何も出ない）
    obs_add_data_path("C:/Program Files/obs-studio/data/libobs/");
    obs_video_info vi = {};
    vi.graphics_module = "C:/Program Files/obs-studio/bin/64bit/libobs-d3d11.dll";
    vi.fps_num = 30;
    vi.fps_den = 1;
    vi.base_width = 64;
    vi.base_height = 64;
    vi.output_width = 64;
    vi.output_height = 64;
    vi.output_format = VIDEO_FORMAT_NV12;
    vi.adapter = 0;
    vi.gpu_conversion = true;
    vi.colorspace = VIDEO_CS_709;
    vi.range = VIDEO_RANGE_PARTIAL;
    vi.scale_type = OBS_SCALE_BILINEAR;
    if (obs_reset_video(&vi) != OBS_VIDEO_SUCCESS)
        return false;

    obs_module_t* module = nullptr;
    if (obs_open_module(&module, plugin.c_str(), dataDir.c_str()) != MODULE_SUCCESS || !obs_init_module(module))
        return false;

    g_mix.rate = rate;
    g_mix.samples.reserve(static_cast<size_t>(rate * 90.0));
    audio_output_connect(obs_get_audio(), 0, nullptr, mixCallback, nullptr);
    return true;
}

void rawCapture(void*, obs_source_t*, const audio_data* data, bool);

obs_source_t* addSource(uint32_t channel)
{
    obs_source_t* source = obs_source_create(kSourceId, "u", nullptr, nullptr);
    if (source) {
        if (channel == 0)
            obs_source_add_audio_capture_callback(source, rawCapture, nullptr);
        obs_set_output_source(channel, source);
    }
    return source;
}

[[noreturn]] void finish()
{
    std::printf("RESULT %d %d\n", g_pass, g_fail);
    std::fflush(stdout);
    std::fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 0);
    for (;;)
        Sleep(1000);
}

// --- 解析 ---------------------------------------------------------------------

struct Peak {
    double ns;
    float value;
};

std::vector<Peak> findPeaks(float threshold)
{
    std::lock_guard<std::mutex> lock(g_mix.mutex);
    std::vector<Peak> peaks;
    const double frameNs = 1.0e9 / g_mix.rate;
    const size_t frames = AUDIO_OUTPUT_FRAMES;
    for (size_t tick = 0; tick < g_mix.tickNs.size(); ++tick)
        for (size_t i = 0; i < frames; ++i) {
            const float v = std::abs(g_mix.samples[tick * frames + i]);
            if (v < threshold)
                continue;
            const double ns = static_cast<double>(g_mix.tickNs[tick]) + static_cast<double>(i) * frameNs;
            if (!peaks.empty() && ns - peaks.back().ns < 5.0e6) {
                if (v > peaks.back().value)
                    peaks.back() = {ns, v};
            } else {
                peaks.push_back({ns, v});
            }
        }
    return peaks;
}

struct Timing {
    int clicks = 0;
    int matched = 0;
    int strays = 0;
    double meanMs = 0.0;
    double minMs = 0.0;
    double maxMs = 0.0;
    double peak = 0.0;
};

// プラグインが OBS へ渡した時点の音。ミックスとの差で、ずれが本体の側か OBS の中かを見分ける
std::mutex g_rawMutex;
std::vector<Peak> g_rawPeaks;

void rawCapture(void*, obs_source_t*, const audio_data* data, bool)
{
    const auto* left = reinterpret_cast<const float*>(data->data[0]);
    const double frameNs = 1.0e9 / g_mix.rate;
    static double coveredNs = 0.0;
    const double now = static_cast<double>(os_gettime_ns());
    if (coveredNs > 0.0 && now > static_cast<double>(g_uncoveredFromNs.load()) && g_uncoveredFromNs.load() != 0)
        g_maxUncoveredMs.store(std::max(g_maxUncoveredMs.load(), (now - coveredNs) * 1e-6));
    coveredNs = static_cast<double>(data->timestamp) + data->frames * frameNs;
    std::lock_guard<std::mutex> lock(g_rawMutex);
    for (uint32_t i = 0; i < data->frames; ++i) {
        const float v = std::abs(left[i]);
        if (v < 0.05f)
            continue;
        const double ns = static_cast<double>(data->timestamp) + i * frameNs;
        if (!g_rawPeaks.empty() && ns - g_rawPeaks.back().ns < 5.0e6) {
            if (v > g_rawPeaks.back().value)
                g_rawPeaks.back() = {ns, v};
        } else {
            g_rawPeaks.push_back({ns, v});
        }
    }
}

std::vector<Peak> rawPeaks()
{
    std::lock_guard<std::mutex> lock(g_rawMutex);
    return g_rawPeaks;
}

// クリックが本来の時刻のどこに現れたか。fromNs から toNs の間に入れたクリックだけを見る
Timing measureTiming(const std::vector<double>& clicks, const std::vector<Peak>& peaks, double fromNs, double toNs)
{
    Timing t;
    double sum = 0.0;
    t.minMs = 1e9;
    t.maxMs = -1e9;
    for (const double c : clicks) {
        if (c < fromNs || c > toNs)
            continue;
        ++t.clicks;
        double best = 1e30;
        float value = 0.0f;
        for (const Peak& p : peaks)
            if (std::abs(p.ns - c) < std::abs(best)) {
                best = p.ns - c;
                value = p.value;
            }
        if (std::abs(best) > 100.0e6)
            continue;
        ++t.matched;
        const double ms = best * 1e-6;
        sum += ms;
        t.minMs = std::min(t.minMs, ms);
        t.maxMs = std::max(t.maxMs, ms);
        t.peak += value;
    }
    if (t.matched > 0) {
        t.meanMs = sum / t.matched;
        t.peak /= t.matched;
    }
    // どのクリックとも合わない音があれば、古い音が流れたか位置が飛んだ
    for (const Peak& p : peaks) {
        if (p.ns < fromNs || p.ns > toNs)
            continue;
        double best = 1e30;
        for (const double c : clicks)
            best = std::min(best, std::abs(p.ns - c - t.meanMs * 1e6));
        if (best > 5.0e6)
            ++t.strays;
    }
    return t;
}

std::string describe(const Timing& t)
{
    return fmt("クリック %d/%d・ずれ 平均 %+.2f ms（%+.2f〜%+.2f）・はぐれ %d", t.matched, t.clicks, t.meanMs, t.minMs, t.maxMs, t.strays);
}

double nowNs()
{
    return static_cast<double>(os_gettime_ns());
}

std::vector<float> sliceMix(double fromNs, double toNs)
{
    std::lock_guard<std::mutex> lock(g_mix.mutex);
    std::vector<float> out;
    const size_t frames = AUDIO_OUTPUT_FRAMES;
    for (size_t tick = 0; tick < g_mix.tickNs.size(); ++tick) {
        const double ns = static_cast<double>(g_mix.tickNs[tick]);
        if (ns >= fromNs && ns < toNs)
            out.insert(out.end(), g_mix.samples.begin() + static_cast<std::ptrdiff_t>(tick * frames), g_mix.samples.begin() + static_cast<std::ptrdiff_t>((tick + 1) * frames));
    }
    return out;
}

double rmsDb(const std::vector<float>& v)
{
    double acc = 0.0;
    for (const float x : v)
        acc += static_cast<double>(x) * x;
    return 10.0 * std::log10(acc / std::max<size_t>(v.size(), 1) + 1e-30);
}

// 上向きに 0 を横切る時刻から周波数を求める
double frequencyOf(const std::vector<float>& v, double rate)
{
    double first = -1.0;
    double last = -1.0;
    int count = 0;
    for (size_t i = 1; i < v.size(); ++i)
        if (v[i - 1] < 0.0f && v[i] >= 0.0f) {
            const double at = static_cast<double>(i - 1) + v[i - 1] / static_cast<double>(v[i - 1] - v[i]);
            if (first < 0.0)
                first = at;
            last = at;
            ++count;
        }
    if (count < 2)
        return 0.0;
    return (count - 1) * rate / (last - first);
}

constexpr double kToneDb = -23.01;   // 振幅 0.1 のサイン波の実効値

// --- 試験 ---------------------------------------------------------------------

void timingScenario(int block, int v, int m)
{
    SharedMapping shared;
    check(shared.open(), "共有メモリを開く");
    obs_source_t* source = addSource(0);
    check(source != nullptr, "ソースを作る");
    check(std::string(obs_source_get_display_name(kSourceId)) == "Unleashing", "「ソースを追加」の名前が Unleashing", obs_source_get_display_name(kSourceId));
    check((obs_get_source_output_flags(kSourceId) & OBS_SOURCE_AUDIO) != 0 && (obs_get_source_output_flags(kSourceId) & OBS_SOURCE_VIDEO) == 0, "音声だけのソース");
    check(g_localeWarnings.load() == 0, "ロケールの警告が出ない", std::to_string(g_localeWarnings.load()));

    Writer writer;
    Writer::Options o;
    o.block = block;
    o.li = block + 23;   // ASIO の入力の遅延にはバッファの長さが入る
    o.v = v;
    o.m = m;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(1000);
    g_uncoveredFromNs.store(os_gettime_ns());
    Sleep(6500);
    std::printf("  書く側の遅れの最大 %.1f ms・音が届いていない時間の最大 %.1f ms・OBS の区切りの間隔の最大 %.1f ms\n", writer.maxLateMs(), g_maxUncoveredMs.load(), g_maxTickGapMs.load());
    const auto info = writer.engine().latencyInfo();
    const uint32_t cap = shared.audio()->header.readerXCapMicros.load();
    const uint64_t readerBeat = shared.audio()->header.readerBeat.load();
    const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, nowNs() - 0.6e9);
    check(t.clicks >= 15 && t.matched == t.clicks, "クリックが全部届く", describe(t));
    check(t.strays == 0, "古い音が混ざらない");
    check(t.maxMs - t.minMs < 1.0, "位置が揺れない", fmt("幅 %.3f ms", t.maxMs - t.minMs));
    check(std::abs(t.meanMs) < kMaxOffsetMs, "マイクに入った時刻に置かれる", fmt("X %.2f ms・OBS のバッファ %d ms", info.xMs, g_bufferingMs.load()));
    check(std::abs(t.peak - 0.25) < 0.05, "クリックの大きさが保たれる", fmt("%.3f", t.peak));
    check(g_maxWarnings.load() == 0, "OBS のバッファの上限に当たらない");
    obs_audio_info2 ai = {};
    obs_get_audio_info2(&ai);
    check(cap == (ai.max_buffering_ms - 30) * 1000u, "X の上限をプラグインが本体へ知らせる", fmt("%u ms（OBS の上限 %u ms）", cap / 1000u, ai.max_buffering_ms));
    check(readerBeat > 0, "プラグインの動作の合図が進む", std::to_string(readerBeat));
}

void clockScenario(double ppm)
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    Writer writer;
    Writer::Options o;
    o.ppm = ppm;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(20000);
    const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, nowNs() - 0.6e9);
    check(t.clicks >= 60 && t.matched == t.clicks, fmt("%+.0f ppm でもクリックが全部届く", ppm), describe(t));
    check(t.strays == 0, "古い音が混ざらない");
    check(t.maxMs - t.minMs < 3.0, "時計の差で位置が流れない", fmt("幅 %.3f ms・OBS への時計のずれ %.3f ms", t.maxMs - t.minMs, writer.engine().obsSender().clockErrorSeconds() * 1000.0));
}

// 本体と OBS のレートの組み合わせ。音の高さ・大きさ・位置が変わらないか
void ratesScenario(double mixerRate, double obsRate)
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    {
        Writer writer;
        Writer::Options o;
        o.rate = mixerRate;
        o.tone = true;
        writer.start(shared, o);
        Sleep(1500);
        const double from = nowNs();
        Sleep(3000);
        const auto slice = sliceMix(from, nowNs() - 0.5e9);
        const double db = rmsDb(slice);
        const double hz = frequencyOf(slice, obsRate);
        check(!slice.empty() && std::abs(db - kToneDb) < 0.1, fmt("%.0f Hz → OBS %.0f Hz で音量が変わらない", mixerRate, obsRate), fmt("%.3f dB（基準 %.2f dB）", db, kToneDb));
        check(std::abs(hz - 1000.0) < 0.2, "音の高さが変わらない", fmt("%.3f Hz", hz));
    }
    {
        Writer writer;
        Writer::Options o;
        o.rate = mixerRate;
        writer.start(shared, o);
        const double start = nowNs();
        Sleep(6000);
        const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, nowNs() - 0.6e9);
        check(t.clicks >= 8 && t.matched == t.clicks && t.strays == 0, "クリックが全部届いて古い音が混ざらない", describe(t));
        check(std::abs(t.meanMs) < kMaxOffsetMs && t.maxMs - t.minMs < 1.0, "マイクに入った時刻に置かれる", fmt("幅 %.3f ms", t.maxMs - t.minMs));
    }
}

// 音の処理が止まって戻る。VST の中で固まった場合も、OBS から見れば同じ
void stallScenario(double stallSeconds)
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(4000);
    const double stalledAt = nowNs();
    writer.stallFor(stallSeconds);
    Sleep(static_cast<DWORD>(stallSeconds * 1000.0));
    const double resumedAt = nowNs();
    Sleep(6000);

    const auto clicks = writer.clicksNs();
    const auto peaks = findPeaks(0.05f);
    const Timing before = measureTiming(clicks, peaks, start + 2.0e9, stalledAt - 0.1e9);
    const Timing after = measureTiming(clicks, peaks, resumedAt + 2.0e9, nowNs() - 0.6e9);
    const Timing rawAfter = measureTiming(clicks, rawPeaks(), resumedAt + 2.0e9, nowNs() - 0.6e9);
    std::printf("  渡した時点の時刻 %s\n", describe(rawAfter).c_str());
    check(before.matched == before.clicks && before.strays == 0, "止まる前は揃っている", describe(before));
    check(after.clicks >= 10 && after.matched == after.clicks, fmt("%.2f 秒止まって戻るとクリックが届く", stallSeconds), describe(after));
    check(after.strays == 0, "戻った後に古い音が流れない");
    if (stallSeconds >= 0.08) {
        check(std::abs(after.meanMs - before.meanMs) < 3.0, "戻った後も同じ位置に置かれる", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
    } else if (stallSeconds < 0.03) {
        // OBS のバッファの余裕に収まる止まり。音は続きのままで、止まった分だけ早い位置になり、区切りの分はずれない
        check(after.meanMs - before.meanMs < -stallSeconds * 1000.0 + 6.0 && after.meanMs - before.meanMs > -stallSeconds * 1000.0 - 3.0, "余裕に収まる止まりでは OBS の区切りの分ずれない", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
    } else {
        // OBS が吸収する大きさ。速さの補正で少しずつ戻る
        check(after.meanMs - before.meanMs > -(stallSeconds * 1000.0 + 3.0) && after.meanMs - before.meanMs < 3.0, "ずれは止まった時間の分より大きくならない", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
    }
    if (stallSeconds >= 0.5) {
        // 止まっている間に音が出ていない（無音になる）
        int during = 0;
        for (const Peak& p : peaks)
            if (p.ns > stalledAt + 0.3e9 && p.ns < resumedAt - 0.05e9)
                ++during;
        check(during == 0, "止まっている間は無音", std::to_string(during) + " 個");
    }
    check(g_maxWarnings.load() == 0, "OBS のバッファの上限に当たらない", fmt("OBS のバッファ %d ms", g_bufferingMs.load()));
    check(shared.audio()->header.readerOverruns.load() == 0, "本体が止まっただけではあふれと数えない");
}

// 読むのが間に合わなかった回数を本体へ知らせる（仕様書 10.5）。
// 読む側を遅らせることはできないので、書く位置を飛ばして同じ状況を作る
void overflowScenario()
{
    SharedMapping shared;
    shared.open();
    SharedHeader& h = shared.audio()->header;
    const uint32_t rate = 48000;
    const uint32_t ring = rate * kRingSeconds;
    h.magic = kSharedMagic;
    h.version = kSharedVersion;
    h.sampleRate.store(rate);
    h.ringFrames.store(ring);
    h.generation.store(1);
    obs_source_t* source = addSource(0);

    uint64_t frame = 0;
    const auto advance = [&](uint64_t frames) {
        frame += frames;
        const uint32_t seq = h.anchorSeq.load() & ~1u;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        h.anchorSeq.store(seq + 1, std::memory_order_release);
        h.anchorFrame.store(frame, std::memory_order_relaxed);
        h.anchorQpc.store(now.QuadPart, std::memory_order_relaxed);
        h.anchorSeq.store(seq + 2, std::memory_order_release);
        h.writeFrame.store(frame, std::memory_order_release);
        h.writerBeat.fetch_add(1, std::memory_order_release);
        SharedMapping::wake(shared.wakeArg());
    };
    const auto run = [&](double seconds) {
        const double end = qpcSeconds() + seconds;
        while (qpcSeconds() < end) {
            advance(240);
            Sleep(5);
        }
    };
    const auto count = [&] { return std::to_string(h.readerOverruns.load()) + " 回"; };

    run(1.5);
    check(h.readerBeat.load() > 0 && h.readerOverruns.load() == 0, "普段は数えない", count());

    advance(ring);   // 読む側が 2 秒遅れたのと同じ
    run(0.5);
    check(h.readerOverruns.load() == 1, "間に合わず音を飛ばしたら 1 回数える", count());
    run(1.0);
    check(h.readerOverruns.load() == 1, "戻った後は増えない", count());

    Sleep(400);      // 本体が止まる。動作の合図が途切れる
    advance(ring);
    run(0.5);
    check(h.readerOverruns.load() == 1, "本体が止まっていた分は数えない", count());

    obs_set_output_source(0, nullptr);   // 隠す
    run(0.3);
    advance(ring);
    run(0.3);
    obs_set_output_source(0, source);    // 戻す
    run(0.5);
    check(h.readerOverruns.load() == 1, "隠していた分は数えない", count());

    advance(ring);
    run(0.5);
    check(h.readerOverruns.load() == 2, "戻した後のあふれは数える", count());
}

// 本体を閉じて起動し直す。プラグインは待っていて、人の操作なしで戻る
void restartScenario()
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    auto first = std::make_unique<Writer>();
    Writer::Options o;
    first->start(shared, o);
    const double start = nowNs();
    Sleep(4000);
    const uint64_t generation = shared.audio()->header.generation.load();
    const Timing before = measureTiming(first->clicksNs(), findPeaks(0.05f), start + 2.0e9, nowNs() - 0.6e9);
    check(before.matched == before.clicks && before.clicks > 4, "閉じる前は揃っている", describe(before));
    first->stop();
    first.reset();
    shared.close();
    Sleep(1000);

    check(shared.open(), "起動し直して同じ共有メモリを開く");
    check(shared.audio()->header.generation.load() == generation, "プラグインが開いている間は同じメモリのまま");
    Writer second;
    second.start(shared, o);
    const double restarted = nowNs();
    Sleep(5000);
    check(shared.audio()->header.generation.load() == generation + 1, "世代が進む");
    const Timing after = measureTiming(second.clicksNs(), findPeaks(0.05f), restarted + 2.0e9, nowNs() - 0.6e9);
    check(after.clicks >= 8 && after.matched == after.clicks, "起動し直すと音が戻る", describe(after));
    check(after.strays == 0, "古い音が流れない");
    check(std::abs(after.meanMs - before.meanMs) < 3.0, "同じ位置に置かれる", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
}

// 341 ms のブロック（16384 サンプル）で動く本体。合図の間が空いても止まったと見ない。前は音を 1 度も渡せなかった（0.31 の検査）
void largeBlockScenario()
{
    SharedMapping shared;
    check(shared.open(), "共有メモリを開く");
    addSource(0);
    Writer writer;
    Writer::Options o;
    o.block = 16384;
    o.li = o.block + 23;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(9000);
    // 遅れが X の上限（200 ms）を超えるので映像の位置には揃わない。音が全部届くことを見る
    const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, nowNs() - 1.2e9);
    check(t.clicks >= 15 && t.matched + t.strays >= t.clicks, "大きなブロックの本体からも音が届く", describe(t));
}

// 動いたまま映像との差が変わる。OBS は 70 ms 未満の変化を無視するので、置き直さないと声が映像とずれたままになる（0.31 の検査）
void xChangeScenario()
{
    SharedMapping shared;
    check(shared.open(), "共有メモリを開く");
    addSource(0);
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(3500);
    const double changedAt = nowNs();
    const Timing before = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 1.5e9, changedAt - 0.5e9);
    check(before.clicks >= 6 && before.matched == before.clicks, "変える前は揃っている", describe(before));
    // K の半分が X に入るので、X が 25 ms 増える
    writer.engine().params.measuredK.store(2400);
    Sleep(4000);
    const Timing after = measureTiming(writer.clicksNs(), findPeaks(0.05f), changedAt + 1.5e9, nowNs() - 0.6e9);
    check(after.clicks >= 6 && after.matched == after.clicks, "変えた後も全部届く", describe(after));
    // この試験の音は本当には遅れていないので、時刻が 25 ms 早くなれば新しい X が効いている。OBS に無視されるとそのまま
    check(std::abs(after.meanMs - before.meanMs + 25.0) < 3.0, "映像との差が変わると新しい位置に置かれる", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
}

// 動いたまま本体のレートが変わる
void rateChangeScenario()
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    for (const double rate : {48000.0, 44100.0, 96000.0, 48000.0}) {
        Writer writer;
        Writer::Options o;
        o.rate = rate;
        o.tone = true;
        writer.start(shared, o);
        Sleep(1500);
        const double from = nowNs();
        Sleep(2500);
        const auto slice = sliceMix(from, nowNs() - 0.5e9);
        const double db = rmsDb(slice);
        const double hz = frequencyOf(slice, g_mix.rate);
        check(std::abs(db - kToneDb) < 0.1 && std::abs(hz - 1000.0) < 0.2, fmt("%.0f Hz に変えても音の大きさと高さが変わらない", rate), fmt("%.3f dB・%.3f Hz", db, hz));
    }
}

// ソースを複数作る・隠す・戻す。互いに影響せず、本体も誰も待たない
void multiScenario()
{
    SharedMapping shared;
    shared.open();
    obs_source_t* a = addSource(0);
    obs_source_t* b = addSource(1);
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(5000);
    const double phase1End = nowNs();
    const Timing both = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, phase1End - 0.6e9);
    check(both.matched == both.clicks && both.clicks > 4 && both.strays == 0, "2 つのソースの音が同じ位置に届く", describe(both));
    check(std::abs(both.peak - 0.5) < 0.1, "2 つ分の大きさになる", fmt("%.3f", both.peak));

    obs_set_output_source(1, nullptr);   // 隠す
    Sleep(3000);
    const double phase2End = nowNs();
    const Timing one = measureTiming(writer.clicksNs(), findPeaks(0.05f), phase1End + 0.6e9, phase2End - 0.6e9);
    check(one.matched == one.clicks && one.clicks > 4 && one.strays == 0, "1 つ隠しても、もう 1 つの音は続く", describe(one));
    check(std::abs(one.peak - 0.25) < 0.05, "1 つ分の大きさになる", fmt("%.3f", one.peak));
    check(std::abs(one.meanMs - both.meanMs) < 1.0, "残ったソースの位置が動かない", fmt("%+.2f → %+.2f ms", both.meanMs, one.meanMs));

    obs_set_output_source(1, b);   // 戻す
    Sleep(4000);
    const Timing back = measureTiming(writer.clicksNs(), findPeaks(0.05f), phase2End + 2.0e9, nowNs() - 0.6e9);
    check(back.matched == back.clicks && back.clicks > 4 && back.strays == 0, "戻すと古い音を流さずに揃う", describe(back));
    check(std::abs(back.peak - 0.5) < 0.1, "戻すと 2 つ分の大きさに戻る", fmt("%.3f", back.peak));
    (void) a;
}

// ソースのないシーンへ長く切り替えてから戻る
void longHideScenario()
{
    SharedMapping shared;
    shared.open();
    obs_source_t* source = addSource(0);
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(4000);
    const double hiddenAt = nowNs();
    const Timing before = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 2.0e9, hiddenAt - 0.6e9);
    check(before.matched == before.clicks && before.clicks > 4, "隠す前は揃っている", describe(before));
    obs_set_output_source(0, nullptr);
    Sleep(25000);
    const double shownAt = nowNs();
    int during = 0;
    for (const Peak& p : findPeaks(0.05f))
        if (p.ns > hiddenAt + 0.2e9 && p.ns < shownAt)
            ++during;
    check(during == 0, "隠している間は音が出ない", std::to_string(during) + " 個");
    obs_set_output_source(0, source);
    Sleep(5000);
    const Timing after = measureTiming(writer.clicksNs(), findPeaks(0.05f), shownAt + 1.0e9, nowNs() - 0.6e9);
    check(after.clicks >= 10 && after.matched == after.clicks && after.strays == 0, "25 秒隠してから戻すと古い音を流さずに届く", describe(after));
    check(std::abs(after.meanMs - before.meanMs) < 2.0, "同じ位置に置かれる", fmt("%+.2f → %+.2f ms", before.meanMs, after.meanMs));
}

// カメラの遅れは OBS の同期オフセットで合わせる（仕様書 6.4）。このソースでも効くか
void syncOffsetScenario()
{
    // OBS は 0 から変えただけでは今の音の並びを動かさない（obs-source.c の last_sync_offset）。
    // 設定を保存して次に起動したときと同じように、音が来る前に入れて確かめる
    SharedMapping shared;
    shared.open();
    obs_source_t* source = addSource(0);
    obs_source_set_sync_offset(source, 90000000);
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(6000);
    const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 3.0e9, nowNs() - 0.6e9);
    check(t.matched == t.clicks && t.clicks > 8 && t.strays == 0, "同期オフセットを入れても音は届く", describe(t));
    check(std::abs(t.meanMs - 90.0) < kMaxOffsetMs, "同期オフセットの分だけ音が遅くなる", fmt("%+.2f ms", t.meanMs));
}

// 本体が先に動いている・ソースを作り直す（OBS を起動し直すのと同じ）
void recreateScenario()
{
    SharedMapping shared;
    shared.open();
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    Sleep(1000);
    obs_source_t* source = addSource(0);
    const double created = nowNs();
    Sleep(4500);
    const Timing first = measureTiming(writer.clicksNs(), findPeaks(0.05f), created + 2.5e9, nowNs() - 0.6e9);
    check(first.matched == first.clicks && first.clicks > 4 && first.strays == 0, "本体が先に動いていても届く", describe(first));

    obs_set_output_source(0, nullptr);
    obs_source_release(source);
    Sleep(1000);
    const double released = nowNs();
    source = addSource(0);
    Sleep(4500);
    const Timing second = measureTiming(writer.clicksNs(), findPeaks(0.05f), released + 2.5e9, nowNs() - 0.6e9);
    check(second.matched == second.clicks && second.clicks > 4 && second.strays == 0, "ソースを作り直しても届く", describe(second));
    check(std::abs(second.meanMs - first.meanMs) < 3.0, "同じ位置に置かれる", fmt("%+.2f → %+.2f ms", first.meanMs, second.meanMs));
    (void) source;
}

// 形式の違う本体とはつながない
void versionScenario()
{
    SharedMapping shared;
    shared.open();
    Writer writer;
    Writer::Options o;
    writer.start(shared, o);
    Sleep(300);
    shared.audio()->header.version = kSharedVersion + 1;
    addSource(0);
    const double created = nowNs();
    Sleep(2000);
    const auto wrong = measureTiming(writer.clicksNs(), findPeaks(0.05f), created, nowNs());
    check(wrong.matched == 0, "形式の違う本体の音は読まない", std::to_string(wrong.matched));
    check(shared.audio()->header.readerBeat.load() == 0, "形式が違えば何も書かない");

    shared.audio()->header.version = kSharedVersion;
    const double fixed = nowNs();
    Sleep(4000);
    const auto right = measureTiming(writer.clicksNs(), findPeaks(0.05f), fixed + 2.0e9, nowNs() - 0.6e9);
    check(right.matched == right.clicks && right.clicks > 3, "形式が合えばつながる", describe(right));
}

// OBS の低遅延の音声バッファ（仕様書 6.4）
void lowScenario()
{
    SharedMapping shared;
    shared.open();
    addSource(0);
    Writer writer;
    Writer::Options o;
    o.m = 2400;   // X は約 56 ms になる
    writer.start(shared, o);
    const double start = nowNs();
    Sleep(7000);
    const auto info = writer.engine().latencyInfo();
    const Timing t = measureTiming(writer.clicksNs(), findPeaks(0.05f), start + 2.0e9, nowNs() - 0.6e9);
    check(shared.audio()->header.readerXCapMicros.load() == 0, "固定のバッファでは X の上限が 0 になる");
    check(t.clicks >= 15 && t.matched == t.clicks && t.strays == 0, "音が消えない", describe(t));
    check(t.meanMs > info.xMs - kLowBufferSlackMs && t.meanMs < info.xMs + kLowBufferSlackMs, "補正しない分だけ映像より遅れる", fmt("X %.2f ms", info.xMs));
    check(g_lagWarnings.load() == 0, "OBS が音を捨てない", std::to_string(g_lagWarnings.load()) + " 回");
}

} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 4) {
        std::fprintf(stderr, "usage: test_obs <scenario> <plugin.dll> <data> [args]\n");
        return 2;
    }
    const std::string scenario = argv[1];
    const std::string plugin = argv[2];
    const std::string dataDir = argv[3];
    const auto arg = [&](int index, double fallback) { return argc > 4 + index ? std::atof(argv[4 + index]) : fallback; };

    timeBeginPeriod(1);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_ticks = static_cast<double>(f.QuadPart);
    g_obsMinusQpcNs = static_cast<double>(os_gettime_ns()) - qpcSeconds() * 1.0e9;

    // 本物の OBS の画面で確かめるときの、本体の代わり。OBS の本体は動かさない
    if (scenario == "writer") {
        SharedMapping shared;
        if (!shared.open()) {
            std::printf("共有メモリを開けません\n");
            return 1;
        }
        Writer writer;
        Writer::Options o;
        o.quietTone = true;
        writer.start(shared, o);
        Sleep(static_cast<DWORD>(arg(0, 30.0) * 1000.0));
        writer.stop();
        std::printf("クリック %zu 個を書きました\n", writer.clicksNs().size());
        return 0;
    }

    const bool low = scenario == "low";
    const double obsRate = scenario == "rates" ? arg(1, 48000.0) : 48000.0;
    if (!startObs(obsRate, low, plugin, dataDir)) {
        check(false, "OBS の本体を準備する");
        finish();
    }

    if (scenario == "timing")
        timingScenario(static_cast<int>(arg(0, 256)), static_cast<int>(arg(1, 0)), static_cast<int>(arg(2, 0)));
    else if (scenario == "clock")
        clockScenario(arg(0, 32.0));
    else if (scenario == "rates")
        ratesScenario(arg(0, 48000.0), obsRate);
    else if (scenario == "stall")
        stallScenario(arg(0, 1.0));
    else if (scenario == "overflow")
        overflowScenario();
    else if (scenario == "restart")
        restartScenario();
    else if (scenario == "largeblock")
        largeBlockScenario();
    else if (scenario == "xchange")
        xChangeScenario();
    else if (scenario == "ratechange")
        rateChangeScenario();
    else if (scenario == "multi")
        multiScenario();
    else if (scenario == "longhide")
        longHideScenario();
    else if (scenario == "syncoffset")
        syncOffsetScenario();
    else if (scenario == "recreate")
        recreateScenario();
    else if (scenario == "version")
        versionScenario();
    else if (scenario == "low")
        lowScenario();
    else
        check(false, "知らない試験: " + scenario);
    finish();
}
