// 段階 1 と 2 の実機確認：音の処理の中心を、本物の ASIO と WASAPI ループバックで動かす。
// マイクは使わず（無音か作った音を入れる）、ヘッドホンの出力は指定した ASIO の番号へ出す。
//
//   engine_runner --driver "ASIO Fireface USB" --endpoint "ADAT (3+4)" --out 10 --seconds 300
//
// 再生先へ −40 dBFS のクリックを 1 秒ごとに流し、受け取ってから ASIO の出力へ書くまでの時間を測る。
//
// 段階 2 で足したもの（VST は調べてから読み込む。パスは ; で区切る）：
//   --voice-vst "a.vst3;b.vst3" --master-vst "c.vst3"   列に VST を挿す
//   --signal                                            マイクの代わりに作った声のような音を入れる
//   --live-edits                                        動かしたまま ON/OFF・並べ替え・足し引きを繰り返す
//
// 段階 3 で足したもの（本物の OBS と手拍子で確かめるとき）：
//   --mic <番号>                                        ASIO の入力をマイクとして使う（Babyface は Analog 1〜4 が 0〜3）
//   --no-pc-click                                       再生先へクリックを流さない
#include <JuceHeader.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <random>

#include "../../src/app/MixerController.h"
#include "../../src/app/PluginHost.h"
#include "../../src/app/SharedMapping.h"
#include "../../src/app/VstChain.h"
#include "../../src/core/AudioWatchdog.h"
#include "../../src/core/MixerEngine.h"

using Microsoft::WRL::ComPtr;
using namespace unleashing;

namespace {

double g_ticksPerSecond = 1.0;

int64_t qpcNow()
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
double nowSeconds() { return static_cast<double>(qpcNow()) / g_ticksPerSecond; }

std::string narrow(const wchar_t* w)
{
    if (!w)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

ComPtr<IMMDevice> findEndpoint(const std::string& part)
{
    ComPtr<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    ComPtr<IMMDeviceCollection> col;
    en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col);
    UINT count = 0;
    col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> d;
        col->Item(i, &d);
        ComPtr<IPropertyStore> props;
        if (FAILED(d->OpenPropertyStore(STGM_READ, &props)))
            continue;
        PROPVARIANT v;
        PropVariantInit(&v);
        std::string name;
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
            name = narrow(v.pwszVal);
        PropVariantClear(&v);
        if (name.find(part) != std::string::npos)
            return d;
    }
    return {};
}

struct CaptureStats {
    std::atomic<long long> packets{0};
    std::atomic<long long> silent{0};
    std::atomic<long> error{0};
    std::atomic<int> rate{0};
    std::atomic<double> clickArrival{0.0};
    std::atomic<bool> ready{false};
};

void captureThread(IMMDevice* device, PcInput* pc, std::atomic<bool>* stop, CaptureStats* st, double outputRate, int block)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    WAVEFORMATEX* fmt = nullptr;
    if (SUCCEEDED(hr))
        hr = client->GetMixFormat(&fmt);
    if (SUCCEEDED(hr))
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, fmt, nullptr);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (SUCCEEDED(hr))
        hr = client->SetEventHandle(ev);
    ComPtr<IAudioCaptureClient> cap;
    if (SUCCEEDED(hr))
        hr = client->GetService(IID_PPV_ARGS(&cap));
    if (SUCCEEDED(hr)) {
        pc->prepare(static_cast<double>(fmt->nSamplesPerSec), outputRate, block);
        st->rate.store(static_cast<int>(fmt->nSamplesPerSec));
        st->ready.store(true);
        hr = client->Start();
    }
    if (FAILED(hr)) {
        st->error.store(hr);
        CoTaskMemFree(fmt);
        CloseHandle(ev);
        CoUninitialize();
        return;
    }
    const int ch = fmt->nChannels;
    std::vector<float> l(8192), r(8192);
    while (!stop->load()) {
        WaitForSingleObject(ev, 50);
        UINT32 next = 0;
        hr = cap->GetNextPacketSize(&next);
        while (SUCCEEDED(hr) && next > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            hr = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
            if (FAILED(hr))
                break;
            const double now = nowSeconds();
            st->packets += 1;
            const auto count = std::min<UINT32>(frames, 8192);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                st->silent += 1;
                std::fill_n(l.begin(), count, 0.0f);
                std::fill_n(r.begin(), count, 0.0f);
            } else {
                const auto* f = reinterpret_cast<const float*>(data);
                for (UINT32 i = 0; i < count; ++i) {
                    l[i] = f[static_cast<size_t>(i) * ch];
                    r[i] = f[static_cast<size_t>(i) * ch + 1];
                    if (std::abs(l[i]) > 0.005f)
                        st->clickArrival.store(now);
                }
            }
            pc->push(l.data(), r.data(), static_cast<int>(count), now);
            cap->ReleaseBuffer(frames);
            hr = cap->GetNextPacketSize(&next);
        }
        if (FAILED(hr)) {
            st->error.store(hr);
            break;
        }
    }
    client->Stop();
    CoTaskMemFree(fmt);
    CloseHandle(ev);
    CoUninitialize();
}

// 再生先を止めないために鳴らし続ける。1 秒ごとに −40 dBFS のクリックを入れる
void renderThread(IMMDevice* device, std::atomic<bool>* stop, bool clicks)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    WAVEFORMATEX* fmt = nullptr;
    if (SUCCEEDED(hr))
        hr = client->GetMixFormat(&fmt);
    if (SUCCEEDED(hr))
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, fmt, nullptr);
    ComPtr<IAudioRenderClient> render;
    if (SUCCEEDED(hr))
        hr = client->GetService(IID_PPV_ARGS(&render));
    UINT32 size = 0;
    if (SUCCEEDED(hr))
        hr = client->GetBufferSize(&size);
    if (SUCCEEDED(hr))
        hr = client->Start();
    if (FAILED(hr)) {
        CoTaskMemFree(fmt);
        CoUninitialize();
        return;
    }
    unsigned long long counter = 1;
    while (!stop->load()) {
        UINT32 pad = 0;
        if (FAILED(client->GetCurrentPadding(&pad)))
            break;
        const UINT32 want = size - pad;
        if (want > 0) {
            BYTE* data = nullptr;
            if (FAILED(render->GetBuffer(want, &data)))
                break;
            auto* f = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < want; ++i) {
                const float v = clicks && (counter % fmt->nSamplesPerSec) == 0 ? 0.01f : 0.0f;
                ++counter;
                for (int c = 0; c < fmt->nChannels; ++c)
                    *f++ = v;
            }
            render->ReleaseBuffer(want, 0);
        }
        Sleep(10);
    }
    client->Stop();
    CoTaskMemFree(fmt);
    CoUninitialize();
}

class Callback final : public juce::AudioIODeviceCallback {
public:
    MixerEngine* engine = nullptr;
    CaptureStats* capture = nullptr;
    bool useMic = false;
    int outCh = 10;
    double sampleRate = 48000.0;
    std::vector<float> silence, outL, outR;
    std::vector<float> micLoop, mic;
    size_t micPos = 0;

    std::atomic<long long> blocks{0};
    std::atomic<double> maxProcessMs{0.0};
    std::atomic<double> sumProcessMs{0.0};
    std::atomic<double> maxGapMs{0.0};
    std::atomic<long long> overruns{0};
    std::atomic<long long> clicks{0};
    std::atomic<double> clickSum{0.0};
    std::atomic<double> clickMin{1e9};
    std::atomic<double> clickMax{0.0};
    std::atomic<double> clickRecent{0.0};
    double lastStart = 0.0;
    double blockMs = 0.0;
    bool high = false;

    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n, const juce::AudioIODeviceCallbackContext&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const double t = nowSeconds();
        if (lastStart > 0.0)
            maxGapMs.store(std::max(maxGapMs.load(), (t - lastStart) * 1000.0));
        lastStart = t;
        for (int c = 0; c < numOut; ++c)
            if (out[c])
                std::fill_n(out[c], n, 0.0f);
        if (capture->ready.load()) {
            const float* micData = silence.data();
            if (!micLoop.empty()) {
                for (int i = 0; i < n; ++i) {
                    mic[static_cast<size_t>(i)] = micLoop[micPos];
                    micPos = (micPos + 1) % micLoop.size();
                }
                micData = mic.data();
            }
            if (useMic && numIn > 0 && in[0])
                micData = in[0];
            engine->process(micData, micData, outL.data(), outR.data(), n, t);
            if (outCh + 1 < numOut && out[outCh] && out[outCh + 1]) {
                std::copy_n(outL.data(), n, out[outCh]);
                std::copy_n(outR.data(), n, out[outCh + 1]);
            }
            // クリックが出力へ書かれた時刻を測る
            const float* tapData = engine->tap(OkePost)[0];
            for (int i = 0; i < n; ++i) {
                const bool over = std::abs(tapData[i]) > 0.004f;
                if (over && !high) {
                    const double d = (t + i / sampleRate - capture->clickArrival.load()) * 1000.0;
                    if (d > 0.0 && d < 500.0) {
                        clicks += 1;
                        clickSum.store(clickSum.load() + d);
                        clickMin.store(std::min(clickMin.load(), d));
                        clickMax.store(std::max(clickMax.load(), d));
                        clickRecent.store(d);
                    }
                }
                high = over;
            }
        }
        const double used = (nowSeconds() - t) * 1000.0;
        maxProcessMs.store(std::max(maxProcessMs.load(), used));
        sumProcessMs.store(sumProcessMs.load() + used);
        if (used > blockMs)
            overruns += 1;
        blocks += 1;
    }
    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}
};

std::string argValue(int argc, char** argv, const char* key, const char* fallback = "")
{
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == key)
            return argv[i + 1];
    return fallback;
}

bool hasFlag(int argc, char** argv, const char* key)
{
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == key)
            return true;
    return false;
}

// 声のような音を 10 秒ぶん作る。マイクの代わりに繰り返し流す
std::vector<float> makeVoiceLoop(double rate)
{
    const double pi = 3.14159265358979323846;
    std::vector<float> loop(static_cast<size_t>(rate * 10.0));
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    for (size_t i = 0; i < loop.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const double env = 0.5 + 0.5 * std::sin(2.0 * pi * 3.0 * t);
        const double tone = 0.12 * std::sin(2.0 * pi * 220.0 * t) + 0.06 * std::sin(2.0 * pi * 660.0 * t) + 0.03 * std::sin(2.0 * pi * 3300.0 * t);
        loop[i] = static_cast<float>(env * env * (tone + 0.04 * noise(rng))) + 0.0005f * noise(rng);
    }
    return loop;
}

} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_ticksPerSecond = static_cast<double>(f.QuadPart);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    juce::ScopedJuceInitialiser_GUI juceInit;

    // VST を調べる子プロセス（仕様書 9.2）
    if (argc >= 4 && std::string(argv[1]) == "--scan-one") {
        PluginHost scanHost;
        return scanHost.runScanChild(juce::String::fromUTF8(argv[2]), juce::File(juce::String::fromUTF8(argv[3])));
    }

    const std::string driver = argValue(argc, argv, "--driver", "ASIO Fireface USB");
    const std::string endpoint = argValue(argc, argv, "--endpoint", "ADAT (3+4)");
    const int seconds = std::stoi(argValue(argc, argv, "--seconds", "300"));
    const double rate = std::stod(argValue(argc, argv, "--rate", "48000"));
    const int outCh = std::stoi(argValue(argc, argv, "--out", "10"));

    std::unique_ptr<juce::AudioIODeviceType> asio(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
    asio->scanForDevices();
    std::unique_ptr<juce::AudioIODevice> dev(asio->createDevice(juce::String::fromUTF8(driver.c_str()), juce::String::fromUTF8(driver.c_str())));
    if (!dev) {
        std::printf("{\"error\": \"driver not found\"}\n");
        return 1;
    }
    ComPtr<IMMDevice> ep = findEndpoint(endpoint);
    if (!ep) {
        std::printf("{\"error\": \"endpoint not found\"}\n");
        return 1;
    }

    const int micChannel = std::stoi(argValue(argc, argv, "--mic", "-1"));
    juce::BigInteger inputs, outputs;
    if (micChannel >= 0)
        inputs.setBit(micChannel);
    else
        inputs.setRange(0, 2, true);
    outputs.setRange(0, dev->getOutputChannelNames().size(), true);
    const juce::String err = dev->open(inputs, outputs, rate, dev->getDefaultBufferSize());
    if (err.isNotEmpty()) {
        std::printf("{\"error\": \"%s\"}\n", err.toRawUTF8());
        return 1;
    }
    const int block = dev->getCurrentBufferSizeSamples();
    const double sr = dev->getCurrentSampleRate();

    SharedMapping shared;
    if (!shared.open()) {
        std::printf("{\"error\": \"shared memory\"}\n");
        return 1;
    }

    auto engine = std::make_unique<MixerEngine>();
    for (auto& o : engine->params.monitorOn)
        o.store(false);
    engine->params.monitorOn[OkePost].store(true);
    engine->params.headphones.store(1.0f);
    engine->params.eqOn.store(false);
    MixerEngine::Config cfg;
    cfg.sampleRate = sr;
    cfg.maxBlock = block;
    cfg.inputLatency = dev->getInputLatencyInSamples();
    cfg.outputLatency = dev->getOutputLatencyInSamples();
    cfg.ticksPerSecond = g_ticksPerSecond;

    // VST を調べて読み込む。調べるのは別のプロセス
    const auto dataFolder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-runner");
    dataFolder.deleteRecursively();
    PluginHost host;
    MixerController controller(*engine, host, dataFolder);
    controller.setFormat(sr, block);
    controller.marker().markRunning();
    const auto thisExe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    juce::PluginDescription firstPlugin;
    bool anyPlugin = false;
    auto loadList = [&](const char* key, Column col) {
        juce::StringArray list;
        list.addTokens(juce::String::fromUTF8(argValue(argc, argv, key).c_str()), ";", "");
        list.removeEmptyStrings();
        for (const auto& path : list) {
            const auto scanned = PluginCatalog::scanInChildProcess(thisExe, path, PluginCatalog::kDefaultTimeoutMs);
            if (scanned.plugins.empty()) {
                std::printf("VST を調べられません: %s %s\n", path.toRawUTF8(), scanned.failure.toRawUTF8());
                return false;
            }
            juce::String loadError;
            auto slot = controller.addPlugin(col, scanned.plugins.front(), loadError);
            if (slot->status != VstSlot::Status::Loaded) {
                std::printf("VST を読み込めません: %s %s\n", path.toRawUTF8(), loadError.toRawUTF8());
                return false;
            }
            if (!anyPlugin) {
                firstPlugin = scanned.plugins.front();
                anyPlugin = true;
            }
            std::printf("読み込み: %s 遅延 %d\n", slot->description.name.toRawUTF8(), slot->latencySamples());
        }
        return true;
    };
    if (!loadList("--voice-vst", Column::Voice) || !loadList("--aux-vst", Column::Aux) || !loadList("--oke-vst", Column::Oke) || !loadList("--master-vst", Column::Master))
        return 1;
    controller.applyBeforeStart();
    engine->prepare(cfg, shared.audio(), SharedMapping::wake, shared.wakeArg());

    Callback cb;
    cb.engine = engine.get();
    cb.useMic = micChannel >= 0;
    CaptureStats capture;
    cb.capture = &capture;
    cb.outCh = outCh;
    cb.sampleRate = sr;
    cb.blockMs = block * 1000.0 / sr;
    cb.silence.assign(static_cast<size_t>(block), 0.0f);
    cb.outL.assign(static_cast<size_t>(block), 0.0f);
    cb.outR.assign(static_cast<size_t>(block), 0.0f);
    if (hasFlag(argc, argv, "--signal")) {
        cb.micLoop = makeVoiceLoop(sr);
        cb.mic.assign(static_cast<size_t>(block), 0.0f);
    }

    std::atomic<bool> stop{false};
    std::thread render(renderThread, ep.Get(), &stop, !hasFlag(argc, argv, "--no-pc-click"));
    std::thread cap(captureThread, ep.Get(), &engine->pcInput(), &stop, &capture, sr, block);
    while (!capture.ready.load() && capture.error.load() == 0)
        Sleep(5);
    dev->start(&cb);
    controller.setAudioRunning(true);

    // 見張りと、動かしたままの操作は画面のスレッドの代わりにここで回す
    const bool liveEdits = hasFlag(argc, argv, "--live-edits");
    AudioWatchdog watchdog;
    watchdog.setRunning(true, nowSeconds());
    long long stalls = 0;
    bool wasStalled = false;
    long long edits = 0;
    double slowestEditMs = 0.0;
    std::mt19937 editRng(5);
    bool okeHasExtra = false;
    int tick = 0;
    auto pumpFor = [&](int milliseconds) {
        const double end = nowSeconds() + milliseconds / 1000.0;
        while (nowSeconds() < end) {
            juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
            const double now = nowSeconds();
            controller.pump(now);
            const bool stalled = watchdog.poll(engine->blockCounter(), now);
            if (stalled && !wasStalled)
                ++stalls;
            wasStalled = stalled;
        }
    };
    auto doEdit = [&] {
        const double t0 = nowSeconds();
        ++tick;
        const auto& voice = controller.slots(Column::Voice);
        const auto& masterSlots = controller.slots(Column::Master);
        if (tick % 13 == 0 && anyPlugin && !controller.isBusy()) {
            // PC の音の列で足し引きする
            if (okeHasExtra) {
                controller.removeSlot(Column::Oke, 0);
            } else {
                juce::String error;
                controller.addPlugin(Column::Oke, firstPlugin, error);
            }
            okeHasExtra = !okeHasExtra;
        } else if (tick % 7 == 0 && voice.size() > 1 && !controller.isBusy()) {
            const auto count = static_cast<unsigned>(voice.size());
            controller.moveSlot(Column::Voice, static_cast<int>(editRng() % count), static_cast<int>(editRng() % count));
        } else if (!voice.empty()) {
            const int i = static_cast<int>(editRng() % static_cast<unsigned>(voice.size()));
            controller.setSlotOn(Column::Voice, i, !voice[static_cast<size_t>(i)]->on.load());
        } else if (!masterSlots.empty()) {
            controller.setSlotOn(Column::Master, 0, !masterSlots[0]->on.load());
        }
        ++edits;
        slowestEditMs = std::max(slowestEditMs, (nowSeconds() - t0) * 1000.0);
    };

    std::printf("started: block %d, in %d, out %d\n", block, cfg.inputLatency, cfg.outputLatency);
    for (int s = 0; s < seconds; s += 30) {
        const int chunk = std::min(30, seconds - s);
        if (liveEdits) {
            for (int e = 0; e < chunk; ++e) {
                doEdit();
                pumpFor(1000);
            }
        } else {
            pumpFor(chunk * 1000);
        }
        const auto pc = engine->pcInput().stats();
        std::printf("t=%4d underruns=%lld target=%.1fms floor=%.1fms maxGap=%.1fms fill=%.1fms pcPpm=%.1f click=%.1fms obsPpm=%.1f obsErr=%.2fms maxProc=%.3fms overruns=%lld x=%.2fms obsReader=%llu obsCap=%ums\n",
            s + std::min(30, seconds - s), pc.underruns, pc.targetMs, pc.floorMs, pc.maxGapMs, pc.fillMs, pc.correctionPpm, cb.clickRecent.load(),
            engine->obsSender().correctionPpm(), engine->obsSender().clockErrorSeconds() * 1000.0, cb.maxProcessMs.load(), cb.overruns.load(),
            engine->latencyInfo().xMs, static_cast<unsigned long long>(shared.audio()->header.readerBeat.load()), shared.audio()->header.readerXCapMicros.load() / 1000u);
    }

    // 操作の結果を、音を止める前に残す
    std::string slotReport;
    for (int c = 0; c < kColumnCount; ++c)
        for (const auto& s : controller.slots(static_cast<Column>(c))) {
            char line[256];
            std::snprintf(line, sizeof line, "    {\"column\": %d, \"name\": \"%s\", \"latency\": %d, \"on\": %s, \"isolated\": %s, \"badBlocks\": %lld},\n", c,
                          s->description.name.toRawUTF8(), s->latencySamples(), s->on.load() ? "true" : "false", s->isolated.load() ? "true" : "false", s->badBlocks.load());
            slotReport += line;
        }
    const auto latencyNow = engine->latencyInfo();
    const bool saved = controller.save();

    stop = true;
    dev->stop();
    dev->close();
    controller.setAudioRunning(false);
    render.join();
    cap.join();
    controller.marker().markCleanExit();

    std::printf("{\"vst\": {\n  \"slots\": [\n%s  ],\n  \"voiceLatency\": %d, \"masterLatency\": %d, \"okeLatency\": %d, \"edits\": %lld, \"slowestEditMs\": %.1f, \"watchdogStalls\": %lld, \"badBlocks\": %lld, \"saved\": %s\n}}\n",
                slotReport.c_str(), latencyNow.v, latencyNow.m, latencyNow.e, edits, slowestEditMs, stalls, engine->badBlockCount(), saved ? "true" : "false");

    const auto pc = engine->pcInput().stats();
    const long long c = cb.clicks.load();
    std::printf("{\n  \"block\": %d, \"sampleRate\": %.0f, \"inputLatency\": %d, \"outputLatency\": %d,\n", block, sr, cfg.inputLatency, cfg.outputLatency);
    std::printf("  \"pc\": {\"underruns\": %lld, \"targetMs\": %.2f, \"floorMs\": %.2f, \"maxGapMs\": %.2f, \"correctionPpm\": %.1f, \"packets\": %lld, \"silentPackets\": %lld, \"error\": \"0x%08lX\"},\n", pc.underruns, pc.targetMs, pc.floorMs, pc.maxGapMs, pc.correctionPpm, capture.packets.load(), capture.silent.load(), static_cast<unsigned long>(capture.error.load()));
    std::printf("  \"clickArrivalToWriteMs\": {\"count\": %lld, \"mean\": %.2f, \"min\": %.2f, \"max\": %.2f, \"last\": %.2f},\n", c, c ? cb.clickSum.load() / c : 0.0, cb.clickMin.load(), cb.clickMax.load(), cb.clickRecent.load());
    std::printf("  \"obs\": {\"correctionPpm\": %.1f, \"clockErrorMs\": %.3f},\n", engine->obsSender().correctionPpm(), engine->obsSender().clockErrorSeconds() * 1000.0);
    std::printf("  \"process\": {\"meanMs\": %.4f, \"maxMs\": %.3f, \"blockMs\": %.3f, \"overruns\": %lld, \"maxGapMs\": %.2f, \"cpuPercent\": %.3f}\n}\n", cb.sumProcessMs.load() / std::max(1LL, cb.blocks.load()), cb.maxProcessMs.load(), cb.blockMs, cb.overruns.load(), cb.maxGapMs.load(), cb.sumProcessMs.load() / std::max(1LL, cb.blocks.load()) / cb.blockMs * 100.0);
    return 0;
}
