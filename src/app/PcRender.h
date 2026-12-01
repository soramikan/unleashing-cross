// マスターの別の出力のうち、Windows の再生デバイスへ出す部分（仕様書 8.4）。
// 音のスレッドが入れて、専用のスレッドが再生デバイスの時計で取り出す。受け取り（PcCapture）の逆向きで、
// レートと時計の差は同じ PcInput が吸収する。この部分が止まっても配信とヘッドホンの音は止まらない。
#pragma once

#include <JuceHeader.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "PcCapture.h"

namespace unleashing {

class PcRender {
public:
    enum class Status { Off, Connected, Missing, InUse };

    PcRender() = default;
    ~PcRender() { stop(); }
    PcRender(const PcRender&) = delete;
    PcRender& operator=(const PcRender&) = delete;

    void start()
    {
        stop_.store(false);
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        stop_.store(true);
        if (thread_.joinable())
            thread_.join();
    }

    // 画面のスレッドから。空で止める
    void setEndpoint(const juce::String& id)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (endpoint_ == id)
                return;
            endpoint_ = id;
        }
        ready_.store(false, std::memory_order_seq_cst);
        restart_.store(true);
    }

    // ASIO のレートとブロックが変わったとき。ブロックごとに届くので、受け口の待ちはその長さに合わせる
    void setInputFormat(double rate, int block)
    {
        if (rate == inputRate_.load() && block == inputBlock_.load())
            return;
        ready_.store(false, std::memory_order_seq_cst);
        inputRate_.store(rate);
        inputBlock_.store(block);
        restart_.store(true);
    }

    Status status() const { return status_.load(); }

    long long dropouts() const
    {
        const auto s = input_.stats();
        return s.underruns + s.overflows;
    }

    double deviceRate() const { return deviceRate_.load(); }

    // 音のスレッドから。つながっていなければ捨てる
    void push(const float* left, const float* right, int n, double now)
    {
        inUse_.store(true, std::memory_order_seq_cst);
        if (ready_.load(std::memory_order_seq_cst))
            input_.push(left, right, n, now);
        inUse_.store(false, std::memory_order_seq_cst);
    }

    // 最初に溜める量（ms）
    static double startTargetMs(double blockSeconds) { return std::max(40.0, blockSeconds * 1000.0 + 25.0); }

private:
    juce::String endpoint() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return endpoint_;
    }

    void run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task = 0;
        HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        while (!stop_.load()) {
            // 読む前に下ろす。読んだ後だと、その間に変わった出力先を見逃す（0.31・C19）
            restart_.store(false);
            const juce::String id = endpoint();
            if (id.isEmpty() || inputRate_.load() <= 0.0) {
                ready_.store(false, std::memory_order_seq_cst);
                status_.store(Status::Off);
                sleepFor(200);
                continue;
            }
            render(id);
            ready_.store(false, std::memory_order_seq_cst);
            if (!stop_.load() && !restart_.load())
                sleepFor(1000);   // つなぎ直す間隔。受け取りと同じ（仕様書 7.4）
        }
        if (mm != nullptr)
            AvRevertMmThreadCharacteristics(mm);
        CoUninitialize();
    }

    void sleepFor(int milliseconds)
    {
        for (int waited = 0; waited < milliseconds && !stop_.load() && !restart_.load(); waited += 20)
            Sleep(20);
    }

    // 音のスレッドが入れていない間に準備する
    bool prepareInput(double deviceRate, int period)
    {
        ready_.store(false, std::memory_order_seq_cst);
        for (int i = 0; i < 200 && inUse_.load(std::memory_order_seq_cst); ++i)
            Sleep(1);
        if (inUse_.load(std::memory_order_seq_cst))
            return false;
        const double interval = inputBlock_.load() / inputRate_.load();
        input_.setIdleSeconds(std::max(0.060, interval * 2.5));
        input_.setStartTargetMs(startTargetMs(interval));
        input_.prepare(inputRate_.load(), deviceRate, period);
        input_.setHoldTarget(false);
        ready_.store(true, std::memory_order_seq_cst);
        return true;
    }

    void render(const juce::String& id)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        DWORD state = 0;
        ComPtr<IAudioClient> client;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)) || FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE ||
            FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            status_.store(Status::Missing);
            return;
        }
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix))) {
            status_.store(Status::Missing);
            return;
        }
        const auto rate = mix->nSamplesPerSec;
        CoTaskMemFree(mix);

        // 浮動小数点のステレオで渡す。機材の形式と違うときは Windows が変換する
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = 2;
        format.nSamplesPerSec = rate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = 8;
        format.nAvgBytesPerSec = rate * 8;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        const HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &format, nullptr);
        if (FAILED(init)) {
            status_.store(init == AUDCLNT_E_DEVICE_IN_USE ? Status::InUse : Status::Missing);
            return;
        }
        UINT32 total = 0;
        REFERENCE_TIME period = 100000;
        client->GetDevicePeriod(&period, nullptr);
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ComPtr<IAudioRenderClient> renderClient;
        const int periodFrames = static_cast<int>(static_cast<double>(period) * rate / 1.0e7 + 0.5);
        if (FAILED(client->GetBufferSize(&total)) || FAILED(client->SetEventHandle(event)) || FAILED(client->GetService(IID_PPV_ARGS(&renderClient))) || !prepareInput(static_cast<double>(rate), periodFrames)) {
            status_.store(Status::Missing);
            CloseHandle(event);
            return;
        }
        // 最初は無音で埋める。開始の直後に足りないと Windows がプツッと鳴らすことがある
        BYTE* data = nullptr;
        if (SUCCEEDED(renderClient->GetBuffer(total, &data)))
            renderClient->ReleaseBuffer(total, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(client->Start())) {
            status_.store(Status::Missing);
            CloseHandle(event);
            return;
        }
        status_.store(Status::Connected);
        deviceRate_.store(static_cast<double>(rate));

        std::vector<float> left(total), right(total);
        HRESULT hr = S_OK;
        while (!stop_.load() && !restart_.load() && SUCCEEDED(hr)) {
            WaitForSingleObject(event, 200);
            UINT32 padding = 0;
            hr = client->GetCurrentPadding(&padding);
            if (FAILED(hr))
                break;
            const UINT32 frames = total - padding;
            if (frames == 0)
                continue;
            hr = renderClient->GetBuffer(frames, &data);
            if (FAILED(hr))
                break;
            input_.pull(left.data(), right.data(), static_cast<int>(frames), PcCapture::qpcSeconds());
            auto* out = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < frames; ++i) {
                out[static_cast<size_t>(i) * 2] = left[i];
                out[static_cast<size_t>(i) * 2 + 1] = right[i];
            }
            hr = renderClient->ReleaseBuffer(frames, 0);
        }
        client->Stop();
        CloseHandle(event);
        if (FAILED(hr))
            status_.store(hr == AUDCLNT_E_DEVICE_IN_USE ? Status::InUse : Status::Missing);
    }

    PcInput input_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> restart_{false};
    std::atomic<bool> ready_{false};
    std::atomic<bool> inUse_{false};
    std::atomic<int> inputBlock_{256};
    std::atomic<double> inputRate_{48000.0};   // ASIO を開く前からつないで、見つからなければ先に知らせる
    std::atomic<double> deviceRate_{0.0};
    std::atomic<Status> status_{Status::Off};
    mutable std::mutex mutex_;
    juce::String endpoint_;
};

} // namespace unleashing
