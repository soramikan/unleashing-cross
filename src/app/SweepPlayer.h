// 「ずれを測る」（仕様書 6.7・2.22）で、Windows の再生先へテスト音を 1 回だけ流す。
// 歌う人が聞くのと同じ道（Windows の再生先 → 機材 → ヘッドホン）を通すため、PC の音の受け取りと同じ再生デバイスへ出す
#pragma once

#include <JuceHeader.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

namespace unleashing {

class SweepPlayer {
public:
    enum class Status { Idle, Playing, Done, Failed };

    ~SweepPlayer() { stop(); }

    // 画面のスレッドから。leadSeconds の無音のあとに makeSweep(機材のレート) の音を流し、少し無音を足して止まる
    void play(const juce::String& endpointId, double leadSeconds, std::function<std::vector<float>(double)> makeSweep)
    {
        stop();
        stop_.store(false);
        status_.store(Status::Playing);
        thread_ = std::thread([this, endpointId, leadSeconds, makeSweep = std::move(makeSweep)] { run(endpointId, leadSeconds, makeSweep); });
    }

    void stop()
    {
        stop_.store(true);
        if (thread_.joinable())
            thread_.join();
    }

    Status status() const { return status_.load(); }

private:
    void run(const juce::String& id, double leadSeconds, const std::function<std::vector<float>(double)>& makeSweep)
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        status_.store(render(id, leadSeconds, makeSweep) ? Status::Done : Status::Failed);
        CoUninitialize();
    }

    bool render(const juce::String& id, double leadSeconds, const std::function<std::vector<float>(double)>& makeSweep)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> client;
        if (id.isEmpty() || FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)) || FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)))
            return false;
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix)))
            return false;
        const auto rate = mix->nSamplesPerSec;
        CoTaskMemFree(mix);
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = 2;
        format.nSamplesPerSec = rate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = 8;
        format.nAvgBytesPerSec = rate * 8;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr)))
            return false;
        UINT32 total = 0;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ComPtr<IAudioRenderClient> renderClient;
        if (event == nullptr || FAILED(client->GetBufferSize(&total)) || FAILED(client->SetEventHandle(event)) || FAILED(client->GetService(IID_PPV_ARGS(&renderClient)))) {
            if (event != nullptr)
                CloseHandle(event);
            return false;
        }
        const auto sweep = makeSweep(static_cast<double>(rate));
        const size_t lead = static_cast<size_t>(leadSeconds * rate);
        const size_t end = lead + sweep.size() + static_cast<size_t>(0.2 * rate);
        size_t position = 0;
        BYTE* data = nullptr;
        if (SUCCEEDED(renderClient->GetBuffer(total, &data)))
            renderClient->ReleaseBuffer(total, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(client->Start())) {
            CloseHandle(event);
            return false;
        }
        bool ok = true;
        while (!stop_.load() && position < end) {
            WaitForSingleObject(event, 200);
            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) {
                ok = false;
                break;
            }
            const UINT32 frames = total - padding;
            if (frames == 0)
                continue;
            if (FAILED(renderClient->GetBuffer(frames, &data))) {
                ok = false;
                break;
            }
            auto* out = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < frames; ++i, ++position) {
                const float v = position >= lead && position - lead < sweep.size() ? sweep[position - lead] : 0.0f;
                out[static_cast<size_t>(i) * 2] = v;
                out[static_cast<size_t>(i) * 2 + 1] = v;
            }
            renderClient->ReleaseBuffer(frames, 0);
        }
        client->Stop();
        CloseHandle(event);
        return ok && position >= end;
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<Status> status_{Status::Idle};
};

} // namespace unleashing
