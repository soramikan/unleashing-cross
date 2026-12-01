// 「デスクトップ音声を直接」の揃い方を実機で測る（仕様書 13 章・16 章の #8）。
// Windows の再生先へクリックを流し、機材の中で折り返した音を ASIO の入力で受ける。
// 折り返した音は「機材から出た音に合わせて歌った声」の代わりになる。これと WASAPI ループバックのPC の音が
// 本体の中で揃うかを、Windows が音に付ける時刻だけで確かめる。音はヘッドホンへ出さない。
//
//   direct_check --driver "ASIO Fireface USB" --endpoint "ADAT (7+8)" --in 10 --seconds 150
//                [--x-ms 10] [--pause 60] [--log 記録ファイル]
//
// Babyface は ADAT 1〜8 の入力が 4〜11。TotalMix の Loopback をその出力でオンにしておく。
#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/PcCapture.h"
#include "../../src/core/MixerEngine.h"

using Microsoft::WRL::ComPtr;
using namespace unleashing;

namespace {

ComPtr<IMMDevice> findEndpoint(const juce::String& part, juce::String& id)
{
    for (const auto& e : PcCapture::listEndpoints())
        if (e.name.contains(part)) {
            id = e.id;
            ComPtr<IMMDeviceEnumerator> en;
            ComPtr<IMMDevice> d;
            CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
            en->GetDevice(id.toWideCharPointer(), &d);
            return d;
        }
    return {};
}

// --log を付けたときの記録。後で Python で読む
struct RawLog {
    struct Packet { double arrival; UINT32 frames; DWORD flags; UINT64 devicePos; UINT64 qpcPos; };
    struct Render { double time; UINT64 mixed; UINT64 position; };
    struct Asio { double time; long long position; };
    std::vector<Packet> packets;
    std::vector<Render> renders;
    std::vector<Asio> asio;
    std::atomic<size_t> asioCount{0};
    UINT64 clockHz = 0;
    double rate = 48000.0;
};

// 本体の受け取りとは別に、同じ再生先のループバックをもう 1 本開いて届き方をそのまま記録する
void packetLogger(IMMDevice* device, std::atomic<bool>* stop, RawLog* log)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    WAVEFORMATEX* fmt = nullptr;
    if (SUCCEEDED(hr))
        hr = client->GetMixFormat(&fmt);
    if (SUCCEEDED(hr))
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, fmt, nullptr);
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (SUCCEEDED(hr))
        hr = client->SetEventHandle(event);
    ComPtr<IAudioCaptureClient> capture;
    if (SUCCEEDED(hr))
        hr = client->GetService(IID_PPV_ARGS(&capture));
    if (SUCCEEDED(hr))
        hr = client->Start();
    if (FAILED(hr)) {
        std::printf("記録用のループバックを開けません 0x%08lX\n", static_cast<unsigned long>(hr));
    } else {
        while (!stop->load()) {
            WaitForSingleObject(event, 50);
            UINT32 next = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&next)) && next > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 devicePos = 0, qpcPos = 0;
                if (FAILED(capture->GetBuffer(&data, &frames, &flags, &devicePos, &qpcPos)))
                    break;
                if (log->packets.size() < log->packets.capacity())
                    log->packets.push_back({PcCapture::qpcSeconds(), frames, flags, devicePos, qpcPos});
                capture->ReleaseBuffer(frames);
            }
        }
        client->Stop();
    }
    CloseHandle(event);
    CoTaskMemFree(fmt);
    if (mm != nullptr)
        AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

// 0.5 秒ごとに短いクリックを流す
void renderThread(IMMDevice* device, std::atomic<bool>* stop, std::atomic<long>* error, RawLog* log, std::atomic<bool>* pause)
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
        error->store(hr);
        CoTaskMemFree(fmt);
        CoUninitialize();
        return;
    }
    const unsigned long long period = fmt->nSamplesPerSec / 2;
    unsigned long long counter = 1;
    ComPtr<IAudioClock> clock;
    client->GetService(IID_PPV_ARGS(&clock));
    if (log != nullptr && clock)
        clock->GetFrequency(&log->clockHz);
    UINT64 written = 0;
    int logTick = 0;
    bool paused = false;
    while (!stop->load()) {
        // 再生が止まって、また始まるときを真似る
        if (pause->load() != paused) {
            paused = !paused;
            if (paused)
                client->Stop();
            else
                client->Start();
        }
        if (paused) {
            Sleep(10);
            continue;
        }
        UINT32 pad = 0;
        if (FAILED(client->GetCurrentPadding(&pad)))
            break;
        if (log != nullptr && clock && ++logTick % 10 == 0 && log->renders.size() < log->renders.capacity()) {
            UINT64 position = 0, qpc = 0;
            if (SUCCEEDED(clock->GetPosition(&position, &qpc)))
                log->renders.push_back({PcCapture::qpcSeconds(), written - pad, position});
        }
        const UINT32 want = size - pad;
        if (want > 0) {
            BYTE* data = nullptr;
            if (FAILED(render->GetBuffer(want, &data)))
                break;
            auto* f = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < want; ++i) {
                const float v = counter % period == 0 ? 0.03f : 0.0f;   // −30 dBFS。もし聞こえても小さい
                ++counter;
                for (int c = 0; c < fmt->nChannels; ++c)
                    *f++ = v;
            }
            render->ReleaseBuffer(want, 0);
            written += want;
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
    PcCapture* capture = nullptr;
    int input = 10;
    std::vector<float> outL, outR, silence;
    RawLog* log = nullptr;

    // クリックの位置。音のスレッドが書き、最後に読む
    static constexpr size_t kMax = 4096;
    std::vector<long long> voiceAt = std::vector<long long>(kMax, -1), okeAt = std::vector<long long>(kMax, -1);
    std::atomic<size_t> voiceCount{0}, okeCount{0};
    long long position = 0;
    long long voiceHold = 0, okeHold = 0;
    std::atomic<float> voicePeak{0.0f}, okePeak{0.0f};

    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n, const juce::AudioIODeviceCallbackContext&) override
    {
        juce::ScopedNoDenormals noDenormals;
        for (int c = 0; c < numOut; ++c)
            if (out[c])
                std::fill_n(out[c], n, 0.0f);
        const double t = PcCapture::qpcSeconds();
        if (log != nullptr) {
            const size_t c = log->asioCount.load(std::memory_order_relaxed);
            if (c < log->asio.size()) {
                log->asio[c] = {t, position};
                log->asioCount.store(c + 1, std::memory_order_release);
            }
        }
        const float* mic = juce::isPositiveAndBelow(input, numIn) && in[input] != nullptr ? in[input] : silence.data();
        float* const* oke = engine->okeInputBuffer();
        if (capture->beginPull()) {
            engine->pcInput().pull(oke[0], oke[1], n, t);
            capture->endPull();
        } else {
            std::fill_n(oke[0], n, 0.0f);
            std::fill_n(oke[1], n, 0.0f);
        }
        engine->processWithOke(mic, mic, outL.data(), outR.data(), n, t);
        scan(engine->voiceBus()[0], voiceAt, voiceCount, voiceHold, voicePeak, n);
        scan(engine->okeBus()[0], okeAt, okeCount, okeHold, okePeak, n);
        position += n;
    }

    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
    void audioDeviceStopped() override {}

private:
    void scan(const float* data, std::vector<long long>& at, std::atomic<size_t>& count, long long& hold, std::atomic<float>& peak, int n)
    {
        for (int i = 0; i < n; ++i) {
            const float v = std::abs(data[i]);
            if (v > peak.load(std::memory_order_relaxed))
                peak.store(v, std::memory_order_relaxed);
            const long long now = position + i;
            if (v > 0.01f && now >= hold) {
                const size_t c = count.load(std::memory_order_relaxed);
                if (c < at.size()) {
                    at[c] = now;
                    count.store(c + 1, std::memory_order_relaxed);
                }
                hold = now + 4800;   // 0.1 秒は次のクリックとして数えない
            }
        }
    }
};

juce::String argValue(const juce::StringArray& args, const char* key, const juce::String& fallback)
{
    const int at = args.indexOf(key);
    return at >= 0 && at + 1 < args.size() ? args[at + 1] : fallback;
}

} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    // ASIO のドライバーは STA でしか作れない（MTA だと No such device になる）
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    juce::ScopedJuceInitialiser_GUI init;
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add(juce::String::fromUTF8(argv[i]));
    const auto driver = argValue(args, "--driver", "ASIO Fireface USB");
    const auto endpointPart = argValue(args, "--endpoint", "ADAT (7+8)");
    const int input = argValue(args, "--in", "10").getIntValue();
    const int seconds = argValue(args, "--seconds", "150").getIntValue();

    juce::String endpointId;
    auto endpoint = findEndpoint(endpointPart, endpointId);
    if (!endpoint) {
        std::printf("再生先が見つかりません: %s\n", endpointPart.toRawUTF8());
        return 1;
    }

    const double beyondStampMs = argValue(args, "--x-ms", "10").getDoubleValue();
    const int pauseEvery = argValue(args, "--pause", "0").getIntValue();

    std::unique_ptr<juce::AudioIODeviceType> asio(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
    asio->scanForDevices();
    std::unique_ptr<juce::AudioIODevice> device(asio->createDevice(driver, driver));
    if (!device) {
        std::printf("ASIO の機材が見つかりません\n");
        return 1;
    }
    juce::BigInteger inputs, outputs;
    inputs.setRange(0, device->getInputChannelNames().size(), true);
    outputs.setRange(0, device->getOutputChannelNames().size(), true);
    const auto error = device->open(inputs, outputs, 48000.0, device->getDefaultBufferSize());
    if (error.isNotEmpty()) {
        std::printf("ASIO を開けません: %s\n", error.toRawUTF8());
        return 1;
    }
    const int block = device->getCurrentBufferSizeSamples();
    const double rate = device->getCurrentSampleRate();
    const int li = device->getInputLatencyInSamples();
    const int lo = device->getOutputLatencyInSamples();
    std::printf("ASIO %.0f Hz / %d サンプル / 入力の遅延 %d / 出力の遅延 %d\n", rate, block, li, lo);

    auto engine = std::make_unique<MixerEngine>();
    auto& p = engine->params;
    p.startupFade.store(false);
    p.eqOn.store(false);
    p.okeDirect.store(true);
    p.directLatency.store(juce::roundToInt(beyondStampMs * rate / 1000.0));
    MixerEngine::Config cfg;
    cfg.sampleRate = rate;
    cfg.maxBlock = block;
    cfg.inputLatency = li;
    cfg.outputLatency = lo;
    engine->prepare(cfg);

    PcCapture capture;
    capture.setOutputFormat(rate, block);
    capture.setEndpoint(endpointId);
    capture.start(engine->pcInput());
    for (int i = 0; i < 400 && capture.status() != PcCapture::Status::Connected; ++i)
        Sleep(5);
    engine->pcInput().setHoldTarget(true);

    Callback cb;
    cb.engine = engine.get();
    cb.capture = &capture;
    cb.input = input;
    cb.outL.assign(static_cast<size_t>(block), 0.0f);
    cb.outR.assign(static_cast<size_t>(block), 0.0f);
    cb.silence.assign(static_cast<size_t>(block), 0.0f);

    const auto logPath = argValue(args, "--log", "");
    RawLog raw;
    if (logPath.isNotEmpty()) {
        raw.rate = rate;
        raw.packets.reserve(static_cast<size_t>(seconds + 30) * 220);
        raw.renders.reserve(static_cast<size_t>(seconds + 30) * 20);
        raw.asio.resize(static_cast<size_t>((seconds + 30) * rate / block));
        cb.log = &raw;
    }
    std::atomic<bool> stop{false};
    std::atomic<long> renderError{0};
    std::atomic<bool> pauseRender{false};
    std::thread render(renderThread, endpoint.Get(), &stop, &renderError, logPath.isNotEmpty() ? &raw : nullptr, &pauseRender);
    std::thread packets;
    if (logPath.isNotEmpty())
        packets = std::thread(packetLogger, endpoint.Get(), &stop, &raw);
    device->start(&cb);

    // クリックは同じ機材の時計で 0.5 秒ごとに鳴るので、最初の位置からの動きを見ればどちらの経路が動いたか分かる
    const auto wander = [&](const std::vector<long long>& at, size_t count) {
        if (count < 2)
            return 0.0;
        const long long period = static_cast<long long>(rate * 0.5 + 0.5);
        long long d = (at[count - 1] - at[0]) % period;
        if (d > period / 2)
            d -= period;
        return static_cast<double>(d) * 1000.0 / rate;
    };
    for (int s = 0; s < seconds; s += 10) {
        // 指定した間隔で 3 秒止める。ずれが戻るかを見る
        if (pauseEvery > 0 && s > 0 && s % pauseEvery == 0) {
            pauseRender.store(true);
            std::printf("--- 再生を 3 秒止める\n");
            Sleep(3000);
            pauseRender.store(false);
        }
        double fillSum = 0.0, ppmSum = 0.0;
        for (int i = 0; i < 100; ++i) {
            Sleep(100);
            const auto now = engine->pcInput().stats();
            fillSum += now.fillMs;
            ppmSum += now.correctionPpm;
        }
        const auto info = engine->latencyInfo();
        const auto pc = engine->pcInput().stats();
        const size_t v = cb.voiceCount.load(), o = cb.okeCount.load();
        double last = 0.0;
        if (v > 0 && o > 0)
            last = static_cast<double>(cb.voiceAt[v - 1] - cb.okeAt[o - 1]) * 1000.0 / rate;
        std::printf("t=%3d 声 %zu 回 / PC の音 %zu 回 / ずれ %+.2f ms / 声の動き %+.2f / PC の音の動き %+.2f / D %d / W %d / Bp %d / 時刻%s %.1f ms / バッファ平均 %.1f ms / 速さ %+.0f ppm / 尽き %lld / あふれ %lld\n", s + 10, v, o, last, wander(cb.voiceAt, v), wander(cb.okeAt, o), info.d, info.w, info.bp, pc.stamped ? "あり" : "なし", pc.holdMs, fillSum / 100.0, ppmSum / 100.0, pc.underruns, pc.overflows);
    }
    device->stop();
    device->close();
    stop.store(true);
    render.join();
    if (packets.joinable())
        packets.join();
    capture.stop();

    if (logPath.isNotEmpty()) {
        std::unique_ptr<FILE, int (*)(FILE*)> file(_wfopen(logPath.toWideCharPointer(), L"w"), fclose);
        if (file) {
            std::fprintf(file.get(), "H,%.0f,%llu\n", rate, static_cast<unsigned long long>(raw.clockHz));
            for (const auto& p : raw.packets)
                std::fprintf(file.get(), "P,%.6f,%u,%lu,%llu,%llu\n", p.arrival, p.frames, static_cast<unsigned long>(p.flags), static_cast<unsigned long long>(p.devicePos), static_cast<unsigned long long>(p.qpcPos));
            for (const auto& r : raw.renders)
                std::fprintf(file.get(), "R,%.6f,%llu,%llu\n", r.time, static_cast<unsigned long long>(r.mixed), static_cast<unsigned long long>(r.position));
            const size_t asioCount = raw.asioCount.load();
            for (size_t i = 0; i < asioCount; i += 16)
                std::fprintf(file.get(), "A,%.6f,%lld\n", raw.asio[i].time, raw.asio[i].position);
            for (size_t i = 0; i < cb.voiceCount.load(); ++i)
                std::fprintf(file.get(), "V,%lld\n", cb.voiceAt[i]);
            for (size_t i = 0; i < cb.okeCount.load(); ++i)
                std::fprintf(file.get(), "O,%lld\n", cb.okeAt[i]);
        }
    }

    // 近いもの同士を組にする。バッファが落ち着く後半だけを見る
    const size_t v = cb.voiceCount.load(), o = cb.okeCount.load();
    std::vector<double> gaps;
    size_t k = 0;
    for (size_t i = 0; i < v; ++i) {
        while (k + 1 < o && std::llabs(cb.okeAt[k + 1] - cb.voiceAt[i]) < std::llabs(cb.okeAt[k] - cb.voiceAt[i]))
            ++k;
        if (o > 0 && std::llabs(cb.okeAt[k] - cb.voiceAt[i]) < static_cast<long long>(rate * 0.2))
            gaps.push_back(static_cast<double>(cb.voiceAt[i] - cb.okeAt[k]) * 1000.0 / rate);
    }
    std::printf("声のピーク %.3f / PC の音のピーク %.3f / 組 %zu / 再生のエラー 0x%08lX\n", cb.voicePeak.load(), cb.okePeak.load(), gaps.size(), static_cast<unsigned long>(renderError.load()));
    if (gaps.size() < 10) {
        std::printf("クリックを十分に受け取れませんでした。TotalMix の Loopback と出力を確かめてください\n");
        return 1;
    }
    const auto stats = [&](size_t from, const char* label) {
        std::vector<double> part(gaps.begin() + static_cast<std::ptrdiff_t>(from), gaps.end());
        std::sort(part.begin(), part.end());
        double sum = 0.0;
        for (const double g : part)
            sum += g;
        std::printf("%s：%zu 個 平均 %+.2f ms・真ん中 %+.2f ms・最小 %+.2f ms・最大 %+.2f ms（＋は声が遅い）\n", label, part.size(), sum / static_cast<double>(part.size()), part[part.size() / 2], part.front(), part.back());
    };
    stats(0, "全部");
    stats(gaps.size() * 2 / 3, "落ち着いた後（最後の 3 分の 1）");
    return 0;
}
