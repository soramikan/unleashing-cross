// PC の音の取得（仕様書 7 章）。Windows の再生先を WASAPI ループバックで受け取る専用のスレッド。
// 再生先は ID で覚えて、勝手に別の再生先へ移らない。消えたら 1 秒ごとにつなぎ直す（7.4）。
// WASAPI で動かすときは、録音デバイス（マイク）を受け取る形と、Unleashing 自身の音を除いて受け取る形にもなる（仕様書 2.36）。
#pragma once

#include <JuceHeader.h>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <audioclientactivationparams.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../core/PcAppBus.h"
#include "../core/PcInput.h"

namespace unleashing {

class PcCapture {
public:
    struct Endpoint {
        juce::String id;
        juce::String name;
    };

    enum class Status { NotSelected, Connected, Missing, InUse };

    PcCapture() = default;
    ~PcCapture() { stop(); }
    PcCapture(const PcCapture&) = delete;
    PcCapture& operator=(const PcCapture&) = delete;

    // flow は eRender（再生デバイス）か eCapture（録音デバイス）
    static std::vector<Endpoint> listEndpoints(EDataFlow flow = eRender)
    {
        using Microsoft::WRL::ComPtr;
        std::vector<Endpoint> out;
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IMMDeviceEnumerator> enumerator;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
                ComPtr<IMMDeviceCollection> collection;
                if (SUCCEEDED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &collection))) {
                    UINT count = 0;
                    collection->GetCount(&count);
                    for (UINT i = 0; i < count; ++i) {
                        ComPtr<IMMDevice> device;
                        if (FAILED(collection->Item(i, &device)))
                            continue;
                        Endpoint e;
                        LPWSTR id = nullptr;
                        if (SUCCEEDED(device->GetId(&id))) {
                            e.id = juce::String(id);
                            CoTaskMemFree(id);
                        }
                        ComPtr<IPropertyStore> props;
                        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
                            PROPVARIANT value;
                            PropVariantInit(&value);
                            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
                                e.name = juce::String(value.pwszVal);
                            PropVariantClear(&value);
                        }
                        if (e.id.isNotEmpty())
                            out.push_back(e);
                    }
                }
            }
        }
        if (SUCCEEDED(init))
            CoUninitialize();
        return out;
    }

    // 今の Windows の既定の再生先（eCapture なら録音デバイス）の ID。選ぶ欄を開くときに読む。定期的には読まない
    static juce::String currentDefaultEndpoint(EDataFlow flow = eRender)
    {
        const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const auto id = defaultEndpointId(flow);
        if (SUCCEEDED(init))
            CoUninitialize();
        return id;
    }

    // 録音デバイスを受け取る形（仕様書 2.36）。start の前に呼ぶ。ID が空なら Windows の既定の録音デバイス
    void setRecording(bool recording) { recording_.store(recording); }

    // 受け取るかどうか。止めている間は何もつながない（WASAPI で動かしていないときのマイク）
    void setActive(bool active)
    {
        if (active == active_.load())
            return;
        active_.store(active);
        restart_.store(true);
    }

    // デスクトップ音声を直接のとき、既定の再生先の代わりに「Unleashing 以外の全部の音」を受け取る（仕様書 2.36）。
    // WASAPI で動かすと、ヘッドホンの音も Windows の再生先に出るので、そのまま受け取るとループする
    void setExcludeSelf(bool exclude)
    {
        if (exclude == excludeSelf_.load())
            return;
        excludeSelf_.store(exclude);
        // 使っていない設定を変えただけで受け取り直さない。絞らずに PC の音が切れた（0.31 の検査）。
        // アプリ毎の選択の間も使わない。受け取り直すとアプリの音が 1 つずつ戻ってくる間、配信の PC の音が欠けた（2 回目の検査 2）
        if (direct_.load() && !recording_.load() && !(appsOnly_.load() && !appsPaused_.load()))
            restart_.store(true);
    }

    bool excludingSelf() const { return excluding_.load(); }
    bool excludeSelfWanted() const { return excludeSelf_.load(); }   // 頼んだ形（今受け取っている形は excludingSelf）

    // アプリ毎の選択（仕様書 2.55）。デスクトップ音声を直接のときに、選んだアプリの音だけを受け取る
    void setAppsOnly(bool only)
    {
        if (only == appsOnly_.load())
            return;
        appsOnly_.store(only);
        if (direct_.load() && !recording_.load())
            restart_.store(true);
    }

    // 「ずれを測る」の間だけ全部の音へ戻す。自分で流すテスト音を受け取るため
    void setAppsPaused(bool paused)
    {
        if (paused == appsPaused_.load())
            return;
        appsPaused_.store(paused);
        if (appsOnly_.load())
            restart_.store(true);
    }

    void setAppTargets(std::vector<AppStreamTarget> targets)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            appTargets_ = std::move(targets);
        }
        appTargetsChanged_.store(true);
    }

    // 受け取り先を替えるのをこの時間だけ待つ。先に列を絞る時間。同時に替えると、絞り終わる前に音が切れて段差が出た（0.31 の検査）
    void holdRestart(double seconds) { holdRestartUntil_.store(qpcSeconds() + seconds); }

    // 全部の音を時刻が届く前の Bp の見込み（ms）。前に読めた値
    void setAllAudioEstimateMs(double ms) { allAudioEstimateMs_.store(ms); }

    // 今アプリの音を受け取っている本数。全部の音のときは −1
    int appStreamCount() const { return appStreams_.load(); }
    // 受け口の値が全部の音の受け取りのものか。切り替えの途中はまだアプリの流れの値が残っている
    bool statsAreAllAudio() const { return statsAreAllAudio_.load(); }
    long long appLateCount() const { return appLate_.load(); }
    long long appRefreshCount() const { return appRefreshes_.load(); }
    double endpointClockPpm() const { return endpointPpm_.load(); }
    void setRefreshForTest(double seconds) { refreshForTest_.store(seconds); }

    void start(PcInput& input)
    {
        input_ = &input;
        stop_.store(false);
        thread_ = std::thread([this] { run(); });
    }

    void stop()
    {
        stop_.store(true);
        if (thread_.joinable())
            thread_.join();
    }

    // 画面のスレッドから
    void setEndpoint(const juce::String& id)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // 同じ先なら受け取り直さない。列を足しただけで別の列の音が切れないように（仕様書 4.1）
        if (id == endpoint_)
            return;
        endpoint_ = id;
        noEndpoint_.store(id.isEmpty());
        if (recording_.load() || !direct_.load())
            restart_.store(true);
    }

    // デスクトップ音声を直接（仕様書 7.5）。選んだ再生先の代わりに Windows の既定の再生先を受け取る
    void setDirect(bool direct)
    {
        direct_.store(direct);
        restart_.store(true);
    }

    // 「別の再生先から取る」でも Windows の時刻で読む（仕様書 2.129）。変わったときだけ受け取り直す
    void setHoldStamps(bool hold)
    {
        if (holdStamps_.exchange(hold) != hold)
            restart_.store(true);
    }

    // 今受け取っている再生先の名前（既定の再生先のときに画面と記録で使う）
    juce::String connectedName() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return connectedName_;
    }

    juce::String endpoint() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return endpoint_;
    }

    // 今受け取っている再生先の ID。別の出力がここへ戻ってループしないように使う（仕様書 8.4）
    juce::String connectedId() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return connectedId_;
    }

    // ASIO のレートやバッファが変わったとき。音のスレッドが読む前に PcInput を準備し直す
    void setOutputFormat(double rate, int block)
    {
        // 同じ形式なら取得をやり直さない。やり直すと Windows 側の音の流れも開き直すことになる
        if (rate == outputRate_.load() && block == outputBlock_.load())
            return;
        // 番号を先に進める。準備の途中の prepareInput が、ここで下ろした ready_ を上書きしないように見分ける（検査・2026-11-12）
        formatSerial_.fetch_add(1, std::memory_order_seq_cst);
        ready_.store(false, std::memory_order_seq_cst);
        statsAreAllAudio_.store(false);
        outputRate_.store(rate);
        outputBlock_.store(block);
        restart_.store(true);
    }

    Status status() const { return status_.load(); }

    // 最後に音が鳴ってからの秒数
    double secondsSinceSound() const
    {
        const double last = lastSound_.load();
        return last < 0.0 ? 1e9 : qpcSeconds() - last;
    }

    // 音の中心と同じ時計（OBS へ渡す時刻にも使う）
    static double qpcSeconds()
    {
        static const double ticks = [] {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            return static_cast<double>(f.QuadPart);
        }();
        LARGE_INTEGER v;
        QueryPerformanceCounter(&v);
        return static_cast<double>(v.QuadPart) / ticks;
    }

    // --- 音のスレッド ---------------------------------------------------------
    // true を返したら PcInput を読んでよい。読み終えたら endPull を呼ぶ
    bool beginPull()
    {
        inUse_.store(true, std::memory_order_seq_cst);
        if (ready_.load(std::memory_order_seq_cst))
            return true;
        inUse_.store(false, std::memory_order_seq_cst);
        return false;
    }

    void endPull() { inUse_.store(false, std::memory_order_seq_cst); }

private:

    // Windows の既定の再生先が変わったら知らせを受ける。定期的に読むと画面が固まることがあったので、知らせを待つ
    class DefaultWatcher final : public IMMNotificationClient {
    public:
        explicit DefaultWatcher(PcCapture& owner) : owner_(owner) {}
        ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(count_.fetch_add(1) + 1); }
        ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(count_.fetch_sub(1) - 1); }   // run の中の変数なので消さない
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
        {
            if (id == __uuidof(IUnknown) || id == __uuidof(IMMNotificationClient)) {
                *out = this;
                AddRef();
                return S_OK;
            }
            *out = nullptr;
            return E_NOINTERFACE;
        }
        HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
        {
            if (role != eConsole)
                return S_OK;
            // 知らせの中では鍵を待たない（Windows の決まり）。選んだ先がないかは印で見る（最終チェック 1 回目の B5）
            const bool follows = owner_.recording_.load() ? flow == eCapture && owner_.noEndpoint_.load() : flow == eRender && owner_.direct_.load();
            if (follows)
                owner_.restart_.store(true);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

    private:
        PcCapture& owner_;
        std::atomic<long> count_{1};
    };

    void run()
    {
        using Microsoft::WRL::ComPtr;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD task = 0;
        HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        DefaultWatcher watcher(*this);
        ComPtr<IMMDeviceEnumerator> notifier;
        const bool watching = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&notifier))) && SUCCEEDED(notifier->RegisterEndpointNotificationCallback(&watcher));
        while (!stop_.load()) {
            // 読む前に下ろす。下ろさないと下の sleepFor がすぐ戻って、コア 1 つを使い切る
            restart_.store(false);
            excluding_.store(false);
            if (!active_.load()) {
                status_.store(Status::NotSelected);
                sleepFor(200);
                continue;
            }
            const bool recording = recording_.load();
            const bool followDefault = recording ? endpoint().isEmpty() : direct_.load();
            const juce::String id = followDefault ? defaultEndpointId(recording ? eCapture : eRender) : endpoint();
            if (id.isEmpty() || outputRate_.load() <= 0.0) {
                status_.store(followDefault && outputRate_.load() > 0.0 ? Status::Missing : Status::NotSelected);
                sleepFor(followDefault ? 1000 : 200);
                continue;
            }
            if (!recording && direct_.load() && appsOnly_.load() && !appsPaused_.load())
                captureStreams(id, false);
            else if (!recording && direct_.load() && excludeSelf_.load())
                captureStreams(id, true);
            else
                capture(id);
            if (!stop_.load() && !restart_.load())
                sleepFor(1000);   // つなぎ直す間隔（仕様書 7.4）
        }
        if (watching)
            notifier->UnregisterEndpointNotificationCallback(&watcher);
        notifier.Reset();
        if (mm != nullptr)
            AvRevertMmThreadCharacteristics(mm);
        CoUninitialize();
    }

    static juce::String defaultEndpointId(EDataFlow flow = eRender)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        LPWSTR id = nullptr;
        juce::String out;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) && SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device)) && SUCCEEDED(device->GetId(&id))) {
            out = juce::String(id);
            CoTaskMemFree(id);
        }
        return out;
    }

    static juce::String friendlyName(IMMDevice* device)
    {
        using Microsoft::WRL::ComPtr;
        juce::String name;
        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
                name = juce::String(value.pwszVal);
            PropVariantClear(&value);
        }
        return name;
    }

    void sleepFor(int milliseconds)
    {
        for (int waited = 0; waited < milliseconds && !stop_.load() && !restart_.load(); waited += 20)
            Sleep(20);
    }

    // 音のスレッドが読んでいない間に準備する。VST の中で固まっていても PcInput は読まれていないので待てる
    bool prepareInput(double inputRate, double startTargetMs = 40.0, double noStampEstimateMs = -1.0)
    {
        ready_.store(false, std::memory_order_seq_cst);
        for (int i = 0; i < 200 && inUse_.load(std::memory_order_seq_cst); ++i)
            Sleep(1);
        if (inUse_.load(std::memory_order_seq_cst))
            return false;
        const auto serial = formatSerial_.load(std::memory_order_seq_cst);
        const double rate = outputRate_.load();
        const int block = outputBlock_.load();
        // ブロックが長いと、読むたびに溜まっている分を超えて足りなくなる。60 ms より長いと「止まった」と間違えて数えもしなかった（0.31 の検査）
        const double blockSeconds = block / rate;
        input_->setIdleSeconds(std::max(0.060, blockSeconds * 2.5));
        input_->setStartTargetMs(std::max(startTargetMs, blockSeconds * 1000.0 + 25.0));
        input_->setNoStampEstimateMs(noStampEstimateMs);
        // マイクは残量ではなく時刻で読む。残量は受け取りとブロックの刻みの関係で動いて、声の遅れが 10 ms 揺れた（0.31 の検査）
        input_->setStampExtraSeconds(recording_.load() ? 0.0 : 0.010);
        input_->prepare(inputRate, rate, block);
        // 「別の再生先から取る」でも Windows の時刻で読む（仕様書 2.129）。PC の音を Windows から直接聞く人を 6.7 の式で揃えるため
        input_->setHoldTarget(direct_.load() || recording_.load() || holdStamps_.load());
        ready_.store(true, std::memory_order_seq_cst);
        // 準備の間に ASIO のレートやバッファが変わった。古い形のまま読ませない。受け取りはやり直しになる
        if (formatSerial_.load(std::memory_order_seq_cst) != serial || rate != outputRate_.load() || block != outputBlock_.load()) {
            ready_.store(false, std::memory_order_seq_cst);
            return false;
        }
        return true;
    }

    void capture(const juce::String& id)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        DWORD state = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)) || FAILED(device->GetState(&state)) || state != DEVICE_STATE_ACTIVE) {
            status_.store(Status::Missing);
            return;
        }
        ComPtr<IAudioClient> client;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
            status_.store(Status::Missing);
            return;
        }
        WAVEFORMATEX* format = nullptr;
        if (FAILED(client->GetMixFormat(&format))) {
            status_.store(Status::Missing);
            return;
        }
        // 録音デバイスはそのまま、再生先はループバックで受け取る
        DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | (recording_.load() ? 0u : static_cast<DWORD>(AUDCLNT_STREAMFLAGS_LOOPBACK));
        // 下は 32 bit float として読む。ふつうはそうだが、違う形式を float のつもりで読むと雑音になるので Windows に変換してもらう（0.31・D4）
        WAVEFORMATEX asFloat{};
        const bool convert = !isFloat32(*format);
        if (convert) {
            asFloat.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            asFloat.nChannels = format->nChannels;
            asFloat.nSamplesPerSec = format->nSamplesPerSec;
            asFloat.wBitsPerSample = 32;
            asFloat.nBlockAlign = static_cast<WORD>(format->nChannels * 4);
            asFloat.nAvgBytesPerSec = asFloat.nSamplesPerSec * asFloat.nBlockAlign;
            streamFlags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        }
        // バッファを広く取る。遅れは増えない。0 だと 22 ms しかなく、受け取りのスレッドが少し止まると音が欠けた（0.31 の検査）
        HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, kAppBufferHns, 0, convert ? &asFloat : format, nullptr);
        if (FAILED(init)) {
            // 断られたら Windows に任せる形でもう一度。一度失敗した相手は使えないので取り直す
            ComPtr<IAudioClient> again;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &again))) {
                client = again;
                init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 0, 0, convert ? &asFloat : format, nullptr);
            }
        }
        if (FAILED(init)) {
            status_.store(init == AUDCLNT_E_DEVICE_IN_USE ? Status::InUse : Status::Missing);
            CoTaskMemFree(format);
            return;
        }
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ComPtr<IAudioCaptureClient> captureClient;
        const int channels = format->nChannels;
        const double inputRate = static_cast<double>(format->nSamplesPerSec);
        CoTaskMemFree(format);
        if (FAILED(client->SetEventHandle(event)) || FAILED(client->GetService(IID_PPV_ARGS(&captureClient))) || !prepareInput(inputRate, 40.0, direct_.load() || holdStamps_.load() ? allAudioEstimateMs_.load() : -1.0) || FAILED(client->Start())) {
            status_.store(Status::Missing);
            CloseHandle(event);
            return;
        }
        statsAreAllAudio_.store(true);
        status_.store(Status::Connected);
        {
            // 名前は鍵の外で先に読む（captureStreams と同じ形）。鍵を持ったまま Windows に聞くと、既定の変更の知らせと互いを待つおそれがある。
            // 待つと、画面の時計が毎回読む connectedId も待って画面が固まる（最終チェック 1 回目の B5）
            const auto name = friendlyName(device.Get());
            std::lock_guard<std::mutex> lock(mutex_);
            connectedName_ = name;
            connectedId_ = id;
        }
        pump(client.Get(), captureClient.Get(), event, channels);
    }

    // ActivateAudioInterfaceAsync の終わりを受け取る。どのスレッドから呼ばれてもよい形（IAgileObject）にする
    class ActivateHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
    public:
        ActivateHandler() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
        ~ActivateHandler() { CloseHandle(done_); }
        ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(count_.fetch_add(1) + 1); }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const long left = count_.fetch_sub(1) - 1;
            if (left == 0)
                delete this;
            return static_cast<ULONG>(left);
        }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
        {
            if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
                *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            } else if (id == __uuidof(IAgileObject)) {
                *out = static_cast<IAgileObject*>(this);
            } else {
                *out = nullptr;
                return E_NOINTERFACE;
            }
            AddRef();
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override
        {
            HRESULT hr = E_FAIL;
            Microsoft::WRL::ComPtr<IUnknown> unknown;
            if (SUCCEEDED(operation->GetActivateResult(&hr, &unknown)) && SUCCEEDED(hr))
                hr = unknown.As(&client);
            result = hr;
            SetEvent(done_);
            return S_OK;
        }
        bool wait(DWORD milliseconds) const { return WaitForSingleObject(done_, milliseconds) == WAIT_OBJECT_0; }

        HRESULT result = E_FAIL;
        Microsoft::WRL::ComPtr<IAudioClient> client;

    private:
        HANDLE done_;
        std::atomic<long> count_{1};
    };

    bool restartDue() const { return restart_.load() && qpcSeconds() >= holdRestartUntil_.load(); }

    // プロセスループバックの音を開く。Windows 10 2004 から使える
    static Microsoft::WRL::ComPtr<IAudioClient> activateProcessLoopback(PROCESS_LOOPBACK_MODE mode, DWORD pid)
    {
        using Microsoft::WRL::ComPtr;
        using Activate = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
        static const auto activate = [] {
            HMODULE module = LoadLibraryW(L"mmdevapi.dll");
            return module != nullptr ? reinterpret_cast<Activate>(GetProcAddress(module, "ActivateAudioInterfaceAsync")) : nullptr;
        }();
        if (activate == nullptr)
            return nullptr;
        AUDIOCLIENT_ACTIVATION_PARAMS params{};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.ProcessLoopbackMode = mode;
        params.ProcessLoopbackParams.TargetProcessId = pid;
        PROPVARIANT value{};
        value.vt = VT_BLOB;
        value.blob.cbSize = sizeof(params);
        value.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
        auto* handler = new ActivateHandler();
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        const HRESULT started = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &value, handler, &operation);
        const bool finished = SUCCEEDED(started) && handler->wait(5000);
        ComPtr<IAudioClient> client = finished && SUCCEEDED(handler->result) ? handler->client : nullptr;
        handler->Release();
        return client;
    }

    // プロセスループバックの 1 本（仕様書 2.36・2.55）
    struct AppStream {
        unsigned long pid = 0;
        Microsoft::WRL::ComPtr<IAudioClient> client;
        Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
        HANDLE event = nullptr;
        PcAppBus::Stream bus;
        const std::atomic<float>* volume = nullptr;   // 配信の音量（仕様書 2.56）。nullptr は 1 倍
        AppStream* replacing = nullptr;   // 張り替えの相手
        double openedAt = 0.0;
        double lastLoudAt = 0.0;
        double closeBy = 0.0;
        double refreshNotBefore = 0.0;    // 張り替えに失敗した後はしばらく試さない

        ~AppStream()
        {
            if (client != nullptr)
                client->Stop();
            if (event != nullptr)
                CloseHandle(event);
        }
    };

    std::unique_ptr<AppStream> openAppStream(unsigned long pid, bool exclude, double rate, double now)
    {
        auto s = std::make_unique<AppStream>();
        s->pid = pid;
        s->openedAt = now;
        s->lastLoudAt = now;
        s->client = activateProcessLoopback(exclude ? PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE : PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE, pid);
        if (s->client == nullptr)
            return nullptr;
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = 2;
        format.nSamplesPerSec = static_cast<DWORD>(rate);
        format.wBitsPerSample = 32;
        format.nBlockAlign = 8;
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        if (FAILED(s->client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, kAppBufferHns, 0, &format, nullptr)))
            return nullptr;
        s->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (FAILED(s->client->SetEventHandle(s->event)) || FAILED(s->client->GetService(IID_PPV_ARGS(&s->capture))) || FAILED(s->client->Start()))
            return nullptr;
        return s;
    }

    // 張り替えの期限。機材の時計が PC の時計より速いと遅れが溜まり、遅いと音が足りなくなる。
    // PC の音を読む速さの直しが機材と PC の時計の差そのものなので、10 ms 分の時間を求める（33 ppm で 300 秒）
    // Windows の既定の再生先の時計も見る。ASIO の機材と別の機材で鳴っているときは、ASIO の時計だけでは足りない
    double appRefreshLimit() const
    {
        if (refreshForTest_.load() > 0.0)
            return refreshForTest_.load();
        const auto stats = input_->stats();
        const double ppm = std::max(stats.stamped ? std::abs(stats.correctionPpm) : 0.0, std::abs(endpointPpm_.load(std::memory_order_relaxed)));
        if (ppm < 1.0)
            return kAppRefreshMaxSeconds;
        return std::clamp(kAppRefreshLag / (ppm * 1e-6), kAppRefreshMinSeconds, kAppRefreshMaxSeconds);
    }

    // 既定の再生先の時計を読む係。音は使わない。何も鳴っていないと止まるので、鳴っている間の値だけを使う
    struct EndpointClock {
        Microsoft::WRL::ComPtr<IAudioClient> client;
        Microsoft::WRL::ComPtr<IAudioCaptureClient> capture;
        Microsoft::WRL::ComPtr<IAudioClock> clock;
        UINT64 frequency = 0;
        // 1 回の値は ±10 ms 揺れるので 10 秒ごとの平均どうしを比べる（2 分で ±3 ppm 以内）
        double sumSeconds = 0.0, sumFrames = 0.0;
        int samples = 0;
        double firstSeconds = -1.0, firstFrames = 0.0;
        UINT64 lastPosition = 0;
        double nextReadAt = 0.0;
        bool started = false;

        ~EndpointClock()
        {
            if (client != nullptr && started)
                client->Stop();
        }
    };

    void openEndpointClock(EndpointClock& c, const juce::String& id)
    {
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        WAVEFORMATEX* format = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || FAILED(enumerator->GetDevice(id.toWideCharPointer(), &device)) ||
            FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &c.client)) || FAILED(c.client->GetMixFormat(&format)))
            return;
        const HRESULT init = c.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, format, nullptr);
        CoTaskMemFree(format);
        if (FAILED(init) || FAILED(c.client->GetService(IID_PPV_ARGS(&c.clock))) || FAILED(c.client->GetService(IID_PPV_ARGS(&c.capture))) || FAILED(c.clock->GetFrequency(&c.frequency)) || c.frequency == 0 || FAILED(c.client->Start())) {
            c.clock.Reset();
            return;
        }
        c.started = true;
    }

    void readEndpointClock(EndpointClock& c, double now)
    {
        if (c.clock == nullptr)
            return;
        // 受け取った音は使わないので捨てる。溜めるとあふれて時計も止まる
        UINT32 next = 0;
        while (SUCCEEDED(c.capture->GetNextPacketSize(&next)) && next > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(c.capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr)))
                break;
            c.capture->ReleaseBuffer(frames);
        }
        if (now < c.nextReadAt)
            return;
        // 受け取りのスレッドが止まると、バッファに入らなかった分だけ位置が足りなくなる。その前の値と比べない
        if (c.nextReadAt > 0.0 && now - c.nextReadAt > 0.1) {
            c.samples = 0;
            c.sumSeconds = c.sumFrames = 0.0;
            c.firstSeconds = -1.0;
        }
        c.nextReadAt = now + kEndpointClockReadSeconds;
        UINT64 position = 0, qpc = 0;
        if (FAILED(c.clock->GetPosition(&position, &qpc)) || qpc == 0)
            return;
        // 何も鳴っていないと止まる。止まっていた間を含めない。短くても比べ直す。0.5 秒の無音で +33 ppm が −493 ppm になった（0.31 の検査）
        if (position == c.lastPosition) {
            c.samples = 0;
            c.sumSeconds = c.sumFrames = 0.0;
            c.firstSeconds = -1.0;
            return;
        }
        c.lastPosition = position;
        c.sumSeconds += static_cast<double>(qpc) / 1e7;
        c.sumFrames += static_cast<double>(position) / static_cast<double>(c.frequency);
        if (++c.samples < kEndpointClockWindow)
            return;
        const double seconds = c.sumSeconds / c.samples;
        const double frames = c.sumFrames / c.samples;
        c.samples = 0;
        c.sumSeconds = c.sumFrames = 0.0;
        if (c.firstSeconds < 0.0) {
            c.firstSeconds = seconds;
            c.firstFrames = frames;
            return;
        }
        const double span = seconds - c.firstSeconds;
        if (span < 120.0)
            return;
        const double ppm = ((frames - c.firstFrames) / span - 1.0) * 1e6;
        if (std::abs(ppm) < 1000.0)
            endpointPpm_.store(ppm, std::memory_order_relaxed);
        // 古い値を引きずらない
        if (span > 1800.0) {
            c.firstSeconds = seconds;
            c.firstFrames = frames;
        }
    }

    // プロセスループバックの音を別々に受け取って、1 本に混ぜて PcInput へ渡す（仕様書 2.36・2.55）。
    // exclude：Unleashing（このプロセスと子）以外の全部の音を受け取る。それ以外は選んだアプリの音だけ。
    // Windows の中の待ち行列は機材の時計の差で長くなっていくので（5 分で 10 ms。15 分の実測）、ときどき張り替えて短くする。
    // リサンプラーは増えない
    void captureStreams(const juce::String& defaultId, bool exclude)
    {
        using Microsoft::WRL::ComPtr;
        statsAreAllAudio_.store(false);
        const double rate = outputRate_.load();
        const double blockMs = 1000.0 * outputBlock_.load() / rate;
        // 時刻が届く前の Bp の見込みは、測定の値（256 サンプルで 60〜68 ms）から
        if (!prepareInput(rate, kAppStartTargetMs + blockMs, 60.0 + blockMs)) {
            status_.store(Status::Missing);
            return;
        }
        status_.store(Status::Connected);
        excluding_.store(exclude);
        {
            // 名前は既定の再生先のものを出す（ふだんの「直接」と同じ見え方）
            ComPtr<IMMDeviceEnumerator> enumerator;
            ComPtr<IMMDevice> device;
            const bool found = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) && SUCCEEDED(enumerator->GetDevice(defaultId.toWideCharPointer(), &device));
            const auto name = found ? friendlyName(device.Get()) : juce::String();
            std::lock_guard<std::mutex> lock(mutex_);
            connectedName_ = name;
            connectedId_ = defaultId;
        }
        PcAppBus bus;
        bus.prepare(rate);
        EndpointClock endpointClock;
        endpointPpm_.store(0.0, std::memory_order_relaxed);
        openEndpointClock(endpointClock, defaultId);
        std::vector<std::unique_ptr<AppStream>> streams;
        std::vector<float> left(kAppChunk), right(kAppChunk);
        std::vector<HANDLE> events;
        std::vector<AppStreamTarget> targets;
        long long base = -1;
        HRESULT failed = S_OK;
        double lastPass = -1.0;
        std::map<unsigned long, double> retryOpenAt;   // 開けなかった相手と次に試す時刻
        double emptySince = -1.0;
        bool arrivedLate = false;
        const float silentBelow = 0.0001f;   // −80 dBFS
        stallAt_ = -1.0;
        appTargetsChanged_.store(true);
        while (!stop_.load() && !restartDue() && SUCCEEDED(failed)) {
            const double passStart = qpcSeconds();
            readEndpointClock(endpointClock, passStart);
            if (appTargetsChanged_.exchange(false)) {
                targets.clear();
                if (exclude) {
                    targets.emplace_back(GetCurrentProcessId());
                } else {
                    std::lock_guard<std::mutex> lock(mutex_);
                    targets = appTargets_;
                }
                for (auto& s : streams) {
                    const auto target = std::find_if(targets.begin(), targets.end(), [&](const AppStreamTarget& t) { return t.pid == s->pid; });
                    if (target == targets.end()) {
                        bus.close(s->bus);
                        s->closeBy = passStart + kAppCloseSeconds;
                    } else {
                        s->volume = target->volume;
                    }
                }
                retryOpenAt.clear();
            }
            // 開いていない先を 1 回に 1 本だけ開く。開く間は音を渡せないので、まとめて開くと PC の音が切れる（1 本 4 ms）。
            // 開けなければその相手だけ 1 秒ごとに試す。Windows の音声サービスを入れ直している間など（試さないと無音のままになった）。
            // 開けない相手で止まらない。止まると後ろのアプリの音まで入らなかった（0.31 の検査）
            for (const auto& target : targets) {
                const auto pid = target.pid;
                if (std::any_of(streams.begin(), streams.end(), [&](const std::unique_ptr<AppStream>& s) { return s->pid == pid && !s->bus.closing; }))
                    continue;
                if (const auto retry = retryOpenAt.find(pid); retry != retryOpenAt.end() && passStart < retry->second)
                    continue;
                if (auto opened = openAppStream(pid, exclude, rate, passStart)) {
                    opened->volume = target.volume;
                    streams.push_back(std::move(opened));
                    retryOpenAt.erase(pid);
                } else {
                    retryOpenAt[pid] = passStart + 1.0;
                }
                break;
            }
            // 1 本も受け取れないときは画面で分かるようにする
            status_.store(!targets.empty() && streams.empty() && !retryOpenAt.empty() ? Status::Missing : Status::Connected);
            // 張り替え。音が止まっている間なら聞こえない。止まらなければ期限で張り替える。これも 1 回に 1 本
            {
                const double limit = appRefreshLimit();
                // PC が止まると待ち行列の長さが変わる（0.8 秒の止まりで 100 ms 遅れたままになった）。
                // 時刻は PC の時計で進むだけなので、遅れそのものは読めない。止まりを見つけて張り替える
                if ((lastPass >= 0.0 && passStart - lastPass > kAppStallSeconds) || arrivedLate)
                    stallAt_ = passStart;
                arrivedLate = false;
                for (size_t i = 0; i < streams.size(); ++i) {
                    auto& s = *streams[i];
                    if (s.bus.closing || s.replacing != nullptr)
                        continue;
                    if (std::any_of(streams.begin(), streams.end(), [&](const std::unique_ptr<AppStream>& o) { return o->replacing == &s; }))
                        continue;
                    const double age = passStart - s.openedAt;
                    const bool quiet = age >= std::min(kAppRefreshQuietSeconds, limit) && passStart - s.lastLoudAt >= kAppQuietSeconds;
                    if (passStart < s.refreshNotBefore)
                        continue;
                    // 止まりより前に開いた流れを張り替える。重いときに続けて張り替えないように、開いて 5 秒より後だけ
                    if (!((s.openedAt < stallAt_ && age >= kAppStallRefreshSeconds) || age >= limit || quiet))
                        continue;
                    if (auto fresh = openAppStream(s.pid, exclude, rate, passStart)) {
                        fresh->replacing = &s;
                        fresh->volume = s.volume;   // 同じ置き場を読む。張り替えの間も足し算はスライダーの値のまま
                        fresh->bus.waitForCrossfade = true;
                        streams.push_back(std::move(fresh));
                        appRefreshes_.fetch_add(1);
                    } else {
                        // 開けなければ、前の流れのまま後で試す。開いた時刻は変えない。変えると止まりを忘れた（0.31 の検査）
                        s.refreshNotBefore = passStart + kAppStallRefreshSeconds;
                    }
                    break;
                }
            }
            for (const auto& s : streams)
                if (bus.closed(s->bus))
                    for (auto& other : streams)
                        if (other->replacing == s.get())
                            other->replacing = nullptr;
            streams.erase(std::remove_if(streams.begin(), streams.end(), [&](const std::unique_ptr<AppStream>& s) { return bus.closed(s->bus); }), streams.end());
            // 流れを開いた時間は止まりに数えない。開くのに 40 ms かかると 5 秒ごとに張り替え続けた（0.31 の検査）
            lastPass = qpcSeconds();
            appStreams_.store(static_cast<int>(std::count_if(streams.begin(), streams.end(), [](const std::unique_ptr<AppStream>& s) { return !s->bus.closing && !s->bus.waitForCrossfade; })));
            if (streams.empty()) {
                // 残りを出し切ってから空にする。先に捨てると絞りの途中の音量で切れて段差になった（0.31 の検査）
                if (emptySince < 0.0)
                    emptySince = qpcSeconds();
                const double now = qpcSeconds();
                for (;;) {
                    const long long at = bus.outPosition();
                    double stamp = 0.0;
                    const int n = bus.take(left.data(), right.data(), kAppChunk, now, stamp);
                    if (n <= 0)
                        break;
                    if (base < 0)
                        base = at;
                    input_->push(left.data(), right.data(), n, now, stamp + kAppStampLeadSeconds, at - base);
                    if (n < kAppChunk)
                        break;
                }
                if (now - emptySince > PcAppBus::kMarginSeconds * 2.0)
                    bus.reset();
                Sleep(5);
                continue;
            }
            emptySince = -1.0;
            events.clear();
            for (const auto& s : streams)
                events.push_back(s->event);
            WaitForMultipleObjects(static_cast<DWORD>(std::min<size_t>(events.size(), MAXIMUM_WAIT_OBJECTS)), events.data(), FALSE, 20);
            for (auto& s : streams) {
                UINT32 next = 0;
                HRESULT hr = s->capture->GetNextPacketSize(&next);
                while (SUCCEEDED(hr) && next > 0) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    UINT64 position = 0, stampTicks = 0;
                    hr = s->capture->GetBuffer(&data, &frames, &flags, &position, &stampTicks);
                    if (FAILED(hr))
                        break;
                    const double now = qpcSeconds();
                    // ふだんは時刻の 10 ms 後に届く。ずっと遅れて届いたら Windows の中で止まった
                    if (stampTicks != 0 && now - static_cast<double>(stampTicks) / 1e7 > kAppLateArrivalSeconds)
                        arrivedLate = true;
                    // 全部の音の受け取りと同じ。途切れの印が付いたかたまりの時刻は使わない
                    const double stamp = (flags & (AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR | AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) != 0 ? -1.0 : static_cast<double>(stampTicks) / 1e7;
                    const auto* audio = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 ? nullptr : reinterpret_cast<const float*>(data);
                    const bool loud = audio != nullptr && std::any_of(audio, audio + static_cast<size_t>(frames) * 2, [=](float v) { return std::abs(v) > silentBelow; });
                    if (loud)
                        s->lastLoudAt = now;
                    // 新しい流れの音が届いてから前の流れを絞る。無音のかたまりで絞ると、鳴っている音に穴が空く。
                    // 前の流れも止まっているか、しばらく待っても届かなければそのまま移る
                    if (s->replacing != nullptr && s->bus.waitForCrossfade && (loud || now - s->replacing->lastLoudAt >= kAppQuietSeconds || now - s->openedAt >= kAppCrossfadeWaitSeconds)) {
                        bus.crossfade(s->bus, s->replacing->bus, stamp, now, static_cast<int>(frames));
                        s->replacing->closeBy = now + kAppCloseSeconds;
                    }
                    bus.add(s->bus, audio, static_cast<int>(frames), stamp, now, s->volume != nullptr ? s->volume->load(std::memory_order_relaxed) : 1.0f);
                    s->capture->ReleaseBuffer(frames);
                    hr = s->capture->GetNextPacketSize(&next);
                }
                if (FAILED(hr))
                    failed = hr;
                // 閉じる流れのかたまりが来なくても閉じる
                if (s->bus.closing && s->closeBy > 0.0 && qpcSeconds() > s->closeBy)
                    s->bus.next = -1;
                // 張り替えの新しい流れが何も届けない。諦めて前の流れを続ける
                if (s->replacing != nullptr && s->bus.waitForCrossfade && !s->bus.closing && qpcSeconds() - s->openedAt > kAppFreshGiveUpSeconds) {
                    s->replacing->refreshNotBefore = qpcSeconds() + kAppStallRefreshSeconds;
                    s->replacing = nullptr;
                    s->bus.closing = true;
                    s->bus.next = -1;
                }
            }
            const double now = qpcSeconds();
            for (;;) {
                const long long at = bus.outPosition();
                double stamp = 0.0;
                const int n = bus.take(left.data(), right.data(), kAppChunk, now, stamp);
                if (n <= 0)
                    break;
                if (base < 0)
                    base = at;
                // 再生位置は混ぜた後の位置。時刻との関係はいつも同じ
                input_->push(left.data(), right.data(), n, now, stamp + kAppStampLeadSeconds, at - base);
                if (std::any_of(left.begin(), left.begin() + n, [](float v) { return v != 0.0f; }))
                    lastSound_.store(now);
                if (n < kAppChunk)
                    break;
            }
            appLate_.store(bus.lateCount());
        }
        appStreams_.store(-1);
        streams.clear();
        if (FAILED(failed))
            status_.store(failed == AUDCLNT_E_DEVICE_IN_USE ? Status::InUse : Status::Missing);
    }

    // 受け取ったパケットを PcInput へ渡す。止める・やり直す・機材が消えるまで続ける
    UINT64 pushedFrames = 0;   // pump の間に渡した数
    void pump(IAudioClient* client, IAudioCaptureClient* captureClient, HANDLE event, int channels)
    {
        pushedFrames = 0;
        std::vector<float> left(8192), right(8192);
        HRESULT hr = S_OK;
        double lastPacketAt = qpcSeconds();
        bool anyPacket = false;
        while (!stop_.load() && !restartDue() && SUCCEEDED(hr)) {
            WaitForSingleObject(event, 50);
            UINT32 next = 0;
            hr = captureClient->GetNextPacketSize(&next);
            // 録音デバイスは無音でも届き続ける。届かないのは止まっている。つながったままの顔で声が消えないように開き直す（0.31 の検査）
            // 最初のパケットだけは長く待つ。動き出しの遅い機材（Bluetooth のマイクなど）を諦めて開き直すと、いつまでもつながらない
            if (SUCCEEDED(hr) && next > 0) {
                lastPacketAt = qpcSeconds();
                anyPacket = true;
            } else if (SUCCEEDED(hr) && recording_.load(std::memory_order_relaxed) && qpcSeconds() - lastPacketAt > (anyPacket ? kRecordingSilentSeconds : kRecordingFirstPacketSeconds)) {
                hr = AUDCLNT_E_DEVICE_INVALIDATED;
                break;
            }
            while (SUCCEEDED(hr) && next > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                UINT64 stampTicks = 0, streamPosition = 0;
                hr = captureClient->GetBuffer(&data, &frames, &flags, &streamPosition, &stampTicks);
                if (FAILED(hr))
                    break;
                const double now = qpcSeconds();
                // 6.7。Windows が音に付けた時刻（100 ns 単位で qpcSeconds と同じ時計）。
                // 途切れの印が付いたパケットの時刻は 10 ms ほど外れることがあるので使わない
                const double stamp = (flags & (AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR | AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY)) != 0 ? -1.0 : static_cast<double>(stampTicks) / 1e7;
                const auto count = std::min<UINT32>(frames, 8192);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    std::fill_n(left.begin(), count, 0.0f);
                    std::fill_n(right.begin(), count, 0.0f);
                } else {
                    fold(reinterpret_cast<const float*>(data), channels, count, left.data(), right.data(), !recording_.load(std::memory_order_relaxed));
                    // VB-CABLE は何も流れていなくても印のない全部 0 のパケットが届く。音が来ているかは中身で見る（0.31 の検査）
                    if (std::any_of(left.begin(), left.begin() + count, [](float v) { return v != 0.0f; }) || std::any_of(right.begin(), right.begin() + count, [](float v) { return v != 0.0f; }))
                        lastSound_.store(now);
                }
                // 再生位置が 0 のまま返ると時刻の揃えが崩れる。受け取った数で代わりにする（0.31・D5）
                if (streamPosition == 0 && pushedFrames > 0)
                    streamPosition = pushedFrames;
                pushedFrames += count;
                input_->push(left.data(), right.data(), static_cast<int>(count), now, stamp, static_cast<long long>(streamPosition));
                captureClient->ReleaseBuffer(frames);
                hr = captureClient->GetNextPacketSize(&next);
            }
        }
        client->Stop();
        CloseHandle(event);
        if (FAILED(hr))
            status_.store(hr == AUDCLNT_E_DEVICE_IN_USE ? Status::InUse : Status::Missing);
    }

public:
    // 5.1ch などは L と R に畳む（仕様書 7.2）。並びは FL FR FC LFE BL BR SL SR。
    // 録音デバイス（マイク）は畳まずに 1 本目と 2 本目を使う。畳むと USB ミキサーの 3〜8 本目の音まで混ざった（2026-11-08 の検査 2-1）
    static void fold(const float* f, int channels, UINT32 frames, float* left, float* right, bool speakers = true)
    {
        constexpr float k = 0.70710678f;
        for (UINT32 i = 0; i < frames; ++i) {
            const float* frame = f + static_cast<size_t>(i) * channels;
            if (channels == 1) {
                left[i] = right[i] = frame[0];
                continue;
            }
            float l = frame[0];
            float r = frame[1];
            if (speakers && channels >= 6) {
                l += k * frame[2] + k * frame[4];
                r += k * frame[2] + k * frame[5];
            } else if (speakers && channels == 5) {
                // 5.0：L R C Ls Rs。前は中央と後ろが消えていた（0.31・C15）
                l += k * frame[2] + k * frame[3];
                r += k * frame[2] + k * frame[4];
            } else if (speakers && channels == 4) {
                // 4.0：L R Ls Rs
                l += k * frame[2];
                r += k * frame[3];
            } else if (speakers && channels == 3) {
                // 3.0：L R C
                l += k * frame[2];
                r += k * frame[2];
            }
            if (speakers && channels >= 8) {
                l += k * frame[6];
                r += k * frame[7];
            }
            left[i] = l;
            right[i] = r;
        }
    }

private:
    static bool isFloat32(const WAVEFORMATEX& f)
    {
        if (f.wBitsPerSample != 32)
            return false;
        if (f.wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
            return true;
        if (f.wFormatTag != WAVE_FORMAT_EXTENSIBLE || f.cbSize < 22)
            return false;
        // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
        static const GUID ieeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
        return IsEqualGUID(reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(f).SubFormat, ieeeFloat) != 0;
    }

    PcInput* input_ = nullptr;
    std::thread thread_;
    std::atomic<bool> recording_{false};
    std::atomic<bool> active_{true};
    std::atomic<bool> excludeSelf_{false};
    std::atomic<bool> excluding_{false};
    std::atomic<bool> appsOnly_{false};
    std::atomic<bool> appsPaused_{false};
    std::atomic<bool> appTargetsChanged_{false};
    std::atomic<int> appStreams_{-1};
    std::atomic<long long> appLate_{0};
    std::atomic<long long> appRefreshes_{0};
    std::atomic<double> refreshForTest_{0.0};
    std::atomic<double> holdRestartUntil_{0.0};
    std::atomic<double> allAudioEstimateMs_{-1.0};
    std::atomic<bool> statsAreAllAudio_{false};
    std::atomic<double> endpointPpm_{0.0};
    std::vector<AppStreamTarget> appTargets_;   // mutex_ で守る
    static constexpr int kAppChunk = 8192;
    static constexpr REFERENCE_TIME kAppBufferHns = 1000000;   // 100 ms。受け取りのスレッドが少し止まっても欠けない
    static constexpr double kAppStartTargetMs = 20.0;          // 10 ms ごとに同じ間隔で届くので、ブロック ＋ これで足りる
    // 開いた直後の時刻は全部の音の受け取りの時刻より平均 2.6 ms 後（2026-11-09 の 20 分と 11 分の実測。開くたびに ±5 ms）。
    // 張り替えまでに 0〜10 ms 遅れるので、音が止まる隙の多い形（+1 ms）と鳴り続ける形（+5 ms）の間を取って引く
    static constexpr double kAppStampLeadSeconds = -0.005;
    static constexpr double kAppRefreshLag = 0.010;            // 張り替えるまでに溜めてよい遅れ
    static constexpr double kAppRefreshMinSeconds = 60.0;
    static constexpr double kAppRefreshMaxSeconds = 300.0;
    static constexpr double kAppRefreshQuietSeconds = 60.0;    // 音が止まっていればこの間隔で張り替える
    static constexpr double kAppQuietSeconds = 0.3;            // これだけ音がなければ止まっているとみなす
    static constexpr double kRecordingSilentSeconds = 2.0;
    static constexpr double kRecordingFirstPacketSeconds = 10.0;
    static constexpr double kAppStallSeconds = 0.05;           // 受け取りのスレッドがこれだけ止まったらすぐ張り替える
    static constexpr double kAppLateArrivalSeconds = 0.06;     // かたまりが時刻よりこれだけ遅れて届いても同じ
    static constexpr double kAppStallRefreshSeconds = 5.0;
    static constexpr double kAppCloseSeconds = 0.1;
    static constexpr double kAppCrossfadeWaitSeconds = 0.2;    // 張り替えの新しい流れの音をこれだけ待つ
    static constexpr double kAppFreshGiveUpSeconds = 1.0;
    static constexpr double kEndpointClockReadSeconds = 0.1;
    static constexpr int kEndpointClockWindow = 100;
    double stallAt_ = -1.0;                                     // 最後の止まりの時刻。受け取りのスレッドだけが触る
    std::atomic<bool> stop_{false};
    std::atomic<bool> restart_{false};
    std::atomic<uint32_t> formatSerial_{0};   // setOutputFormat のたびに増える
    std::atomic<bool> ready_{false};
    std::atomic<bool> inUse_{false};
    std::atomic<double> outputRate_{0.0};
    std::atomic<int> outputBlock_{256};
    std::atomic<Status> status_{Status::NotSelected};
    std::atomic<double> lastSound_{-1.0};
    std::atomic<bool> direct_{false};
    std::atomic<bool> holdStamps_{false};   // 仕様書 2.129
    mutable std::mutex mutex_;
    juce::String endpoint_;
    std::atomic<bool> noEndpoint_{true};   // endpoint_ が空か。既定の変更の知らせが鍵を待たずに読む（最終チェック 1 回目の B5）
    juce::String connectedName_;
    juce::String connectedId_;
};

} // namespace unleashing
