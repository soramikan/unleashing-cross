// Unleashing のマイクの中継（製品版）を確かめる道具。管理者は要らない。本物のレジストリも本物の音のデバイスも触らない。
//   micrelay-test [DLL のパス]
// 部品を自分の中で動かす試験・壊したデータを流す試験・権限の確認・係の exe の指紋と引数の確認・
// 部品の置き方と外して消すの片付け（試験用のフォルダーと試験用のハイブの中だけ）をまとめて行う。
// 「全部合格」か「不合格 N」を出して、失敗があれば 0 でない値を返す。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <ks.h>
#include <ksmedia.h>
#include <sddl.h>

#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "MicRelayApoInternal.h"
#include "MicRelayInstall.h"
#include "MicRelayShared.h"

#pragma comment(lib, "advapi32.lib")

namespace {

constexpr double kPi = 3.14159265358979323846;
int failures = 0;

void expect(bool ok, const wchar_t* what, double value = 0.0)
{
    std::wprintf(L"  %ls %ls (%.3f)\n", ok ? L"ok  " : L"FAIL", what, value);
    std::fflush(stdout);
    if (!ok)
        ++failures;
}

// --- 測り方（試作と同じ）----------------------------------------------------

double toneDb(const std::vector<float>& x, double rate, double hz)
{
    if (x.empty())
        return -200.0;
    const double w = 2.0 * kPi * hz / rate;
    const double coeff = 2.0 * std::cos(w);
    double s1 = 0.0, s2 = 0.0;
    for (float v : x) {
        const double s = v + coeff * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    const double amplitude = 2.0 * std::sqrt(std::max(0.0, power)) / static_cast<double>(x.size());
    return 20.0 * std::log10(std::max(amplitude, 1e-10));
}

double rmsDb(const std::vector<float>& x)
{
    double sum = 0.0;
    for (float v : x)
        sum += static_cast<double>(v) * v;
    return 10.0 * std::log10(std::max(sum / std::max<size_t>(x.size(), 1), 1e-20));
}

// --- 今使っている人（自分）の SID ------------------------------------------

std::vector<BYTE> currentUserSid()
{
    std::vector<BYTE> sid;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return sid;
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<BYTE> buffer(len);
    if (GetTokenInformation(token, TokenUser, buffer.data(), len, &len)) {
        auto* user = reinterpret_cast<TOKEN_USER*>(buffer.data());
        const DWORD size = GetLengthSid(user->User.Sid);
        sid.resize(size);
        CopySid(size, sid.data(), user->User.Sid);
    }
    CloseHandle(token);
    return sid;
}

std::wstring userSidString()
{
    const auto sid = currentUserSid();
    if (sid.empty())
        return L"";
    LPWSTR text = nullptr;
    std::wstring result;
    if (ConvertSidToStringSidW(const_cast<PSID>(reinterpret_cast<const void*>(sid.data())), &text)) {
        result = text;
        LocalFree(text);
    }
    return result;
}

// 本体が作るつもりの DACL。本人は全部・SYSTEM は全部・LOCAL SERVICE は読み（MicRelayShared.h の説明と同じ）
std::wstring intendedSddl() { return L"D:(A;;FA;;;" + userSidString() + L")(A;;FA;;;SY)(A;;GR;;;LS)"; }

// --- 共有メモリを作る（本体の代わり）---------------------------------------

struct Section {
    HANDLE mapping = nullptr;
    void* view = nullptr;
    size_t size = 0;

    bool create(const wchar_t* name, size_t bytes, const std::wstring& sddl)
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, FALSE};
        if (!sddl.empty() && ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
            sa.lpSecurityDescriptor = sd;
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, sd != nullptr ? &sa : nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(bytes), name);
        const DWORD error = GetLastError();
        if (sd != nullptr)
            LocalFree(sd);
        if (mapping == nullptr)
            return false;
        // ほかの誰か（本物の Unleashing）が作ったものには書かない
        if (error == ERROR_ALREADY_EXISTS) {
            CloseHandle(mapping);
            mapping = nullptr;
            return false;
        }
        view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
        size = bytes;
        return view != nullptr;
    }

    micrelay::Shared* shared() { return static_cast<micrelay::Shared*>(view); }

    void close()
    {
        if (view != nullptr)
            UnmapViewOfFile(view);
        if (mapping != nullptr)
            CloseHandle(mapping);
        view = nullptr;
        mapping = nullptr;
    }

    ~Section() { close(); }
};

std::wstring mappingName() { return std::wstring(L"Local\\") + micrelay::kMappingName; }

// 共有メモリへ秒数だけ、時計に合わせて音を書く（本体の代わり）
struct Writer {
    Section section;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::atomic<bool> paused{false};

    void pause(bool on) { paused.store(on); }

    bool start(double hz, uint32_t rate)
    {
        if (!section.create(mappingName().c_str(), sizeof(micrelay::Shared), intendedSddl()))
            return false;
        auto* s = section.shared();
        s->version = micrelay::kVersion;
        s->sampleRate = rate;
        s->channels = micrelay::kChannels;
        s->writePos.store(0);
        s->beatMs.store(GetTickCount64());
        s->active.store(0);
        s->magic = micrelay::kMagic;
        thread = std::thread([this, hz, rate] { run(hz, rate); });
        return true;
    }

    void run(double hz, uint32_t rate)
    {
        auto* s = section.shared();
        LARGE_INTEGER freq, begin, now;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&begin);
        uint64_t written = 0;
        double phase = 0.0;
        const double step = 2.0 * kPi * hz / static_cast<double>(rate);
        s->active.store(1);
        while (!stop.load()) {
            QueryPerformanceCounter(&now);
            // 止まっている間は書かない。戻ったらその分は飛ばす（本物の書く側も止まった間の音はない）
            if (paused.load()) {
                skipped_ = now.QuadPart;
                Sleep(1);
                continue;
            }
            if (skipped_ != 0) {
                const double gap = static_cast<double>(now.QuadPart - begin.QuadPart) / static_cast<double>(freq.QuadPart);
                written = std::max(written, static_cast<uint64_t>(gap * rate));
                skipped_ = 0;
            }
            const double elapsed = static_cast<double>(now.QuadPart - begin.QuadPart) / static_cast<double>(freq.QuadPart);
            const uint64_t want = static_cast<uint64_t>(elapsed * rate) + rate / 100;   // 10 ms 先まで
            while (written < want) {
                const float v = static_cast<float>(0.25 * std::sin(phase));   // −12 dBFS
                phase += step;
                if (phase > 2.0 * kPi)
                    phase -= 2.0 * kPi;
                float* frame = s->data + (written & (micrelay::kCapacity - 1)) * micrelay::kChannels;
                frame[0] = v;
                frame[1] = v;
                ++written;
            }
            s->writePos.store(written, std::memory_order_release);
            s->beatMs.store(GetTickCount64(), std::memory_order_relaxed);
            Sleep(5);
        }
        s->active.store(0);
    }

    void finish()
    {
        stop.store(true);
        if (thread.joinable())
            thread.join();
    }

    ~Writer() { finish(); }

    void close()
    {
        finish();
        section.close();
    }

    long long skipped_ = 0;
};

// --- 形を伝える道具 ---------------------------------------------------------

class MediaType final : public IAudioMediaType {
public:
    MediaType(float rate, DWORD channels)
    {
        format_.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format_.Format.nChannels = static_cast<WORD>(channels);
        format_.Format.nSamplesPerSec = static_cast<DWORD>(rate);
        format_.Format.wBitsPerSample = 32;
        format_.Format.nBlockAlign = static_cast<WORD>(4 * channels);
        format_.Format.nAvgBytesPerSec = format_.Format.nSamplesPerSec * format_.Format.nBlockAlign;
        format_.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format_.Samples.wValidBitsPerSample = 32;
        format_.dwChannelMask = channels == 1 ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
        format_.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioMediaType)) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override { return --refs_; }   // 試験の中で寿命を持つ
    STDMETHODIMP IsCompressedFormat(BOOL* compressed) override
    {
        *compressed = FALSE;
        return S_OK;
    }
    STDMETHODIMP IsEqual(IAudioMediaType* other, DWORD* flags) override
    {
        *flags = 0;
        const WAVEFORMATEX* f = other->GetAudioFormat();
        if (f->nChannels == format_.Format.nChannels && f->nSamplesPerSec == format_.Format.nSamplesPerSec && f->wBitsPerSample == 32)
            *flags = AUDIOMEDIATYPE_EQUAL_FORMAT_TYPES | AUDIOMEDIATYPE_EQUAL_FORMAT_DATA | AUDIOMEDIATYPE_EQUAL_FORMAT_USER_DATA;
        return S_OK;
    }
    const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() override { return &format_.Format; }
    STDMETHODIMP GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT* u) override
    {
        u->guidFormatType = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        u->dwSamplesPerFrame = format_.Format.nChannels;
        u->dwBytesPerSampleContainer = 4;
        u->dwValidBitsPerSample = 32;
        u->fFramesPerSecond = static_cast<float>(format_.Format.nSamplesPerSec);
        u->dwChannelMask = format_.dwChannelMask;
        return S_OK;
    }

private:
    WAVEFORMATEXTENSIBLE format_ = {};
    ULONG refs_ = 1;
};

// 部品を 1 つ作って、処理の準備までする入れ物
struct Instance {
    IAudioProcessingObject* apo = nullptr;
    IAudioProcessingObjectConfiguration* config = nullptr;
    IAudioProcessingObjectRT* rt = nullptr;
    MediaType* type = nullptr;
    std::vector<float> buffer;
    APO_CONNECTION_PROPERTY inProp{}, outProp{};
    APO_CONNECTION_PROPERTY* inP[1]{};
    APO_CONNECTION_PROPERTY* outP[1]{};
    DWORD channels = 2;
    UINT32 frames = 480;

    bool build(IClassFactory* factory, DWORD ch)
    {
        channels = ch;
        if (FAILED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&apo))))
            return false;
        APOInitSystemEffects2 init = {};
        init.APOInit.cbSize = sizeof(init);
        init.APOInit.clsid = micrelay::kApoClsid;
        init.AudioProcessingMode = AUDIO_SIGNALPROCESSINGMODE_DEFAULT;
        if (FAILED(apo->Initialize(sizeof(init), reinterpret_cast<BYTE*>(&init))))
            return false;
        type = new MediaType(48000.0f, ch);
        buffer.assign(frames * ch, 0.0f);
        APO_CONNECTION_DESCRIPTOR inDesc = {APO_CONNECTION_BUFFER_TYPE_EXTERNAL, reinterpret_cast<UINT_PTR>(buffer.data()), frames, type, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
        APO_CONNECTION_DESCRIPTOR outDesc = inDesc;
        APO_CONNECTION_DESCRIPTOR* ins[] = {&inDesc};
        APO_CONNECTION_DESCRIPTOR* outs[] = {&outDesc};
        apo->QueryInterface(IID_PPV_ARGS(&config));
        apo->QueryInterface(IID_PPV_ARGS(&rt));
        if (config == nullptr || rt == nullptr || FAILED(config->LockForProcess(1, ins, 1, outs)))
            return false;
        inProp = {reinterpret_cast<UINT_PTR>(buffer.data()), frames, BUFFER_VALID, APO_CONNECTION_PROPERTY_SIGNATURE};
        outProp = inProp;
        inP[0] = &inProp;
        outP[0] = &outProp;
        return true;
    }

    // マイクの代わりの 300 Hz を入れて 1 ブロック回し、出てきた左の列を集める
    void block(std::vector<float>& heard, double& micPhase)
    {
        for (UINT32 i = 0; i < frames; ++i) {
            const float v = static_cast<float>(0.2 * std::sin(micPhase));
            micPhase += 2.0 * kPi * 300.0 / 48000.0;
            for (DWORD c = 0; c < channels; ++c)
                buffer[i * channels + c] = v;
        }
        inProp.u32ValidFrameCount = frames;
        inProp.u32BufferFlags = BUFFER_VALID;
        rt->APOProcess(1, inP, 1, outP);
        for (UINT32 i = 0; i < outProp.u32ValidFrameCount; ++i)
            heard.push_back(buffer[i * channels]);
    }

    ~Instance()
    {
        if (config != nullptr) {
            config->UnlockForProcess();
            config->Release();
        }
        if (rt != nullptr)
            rt->Release();
        if (apo != nullptr)
            apo->Release();
        if (type != nullptr)
            type->Release();
    }
};

// 時計に合わせて n ブロック回す（Sleep(10) が伸びないように QPC で待つ）
void pumpTimed(Instance& inst, int blocks, std::vector<float>& heard, double& micPhase)
{
    LARGE_INTEGER freq, begin, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&begin);
    for (int i = 0; i < blocks; ++i) {
        const LONGLONG due = begin.QuadPart + freq.QuadPart * i / 100;
        do {
            QueryPerformanceCounter(&now);
            if (now.QuadPart < due)
                Sleep(0);
        } while (now.QuadPart < due);
        inst.block(heard, micPhase);
    }
}

// --- 部品を自分の中で動かす試験 --------------------------------------------

int host(const std::wstring& dllPath)
{
    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr) {
        std::wprintf(L"DLL を読めません（エラー %lu）: %ls\n", GetLastError(), dllPath.c_str());
        return 2;
    }
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    using CanUnload = HRESULT(STDAPICALLTYPE*)();
    auto getClassObject = reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    auto canUnload = reinterpret_cast<CanUnload>(GetProcAddress(module, "DllCanUnloadNow"));
    IClassFactory* factory = nullptr;
    expect(getClassObject != nullptr && SUCCEEDED(getClassObject(micrelay::kApoClsid, IID_PPV_ARGS(&factory))), L"クラスを取れる");
    if (factory == nullptr)
        return 3;
    // 置き場ごとの番号でも同じ部品を作れる。知らない番号は断る（仕様書 2.33）
    for (int i = 1; i < micrelay::kApoSlotCount; ++i) {
        IClassFactory* other = nullptr;
        IUnknown* made = nullptr;
        const bool ok = SUCCEEDED(getClassObject(micrelay::kApoClsids[i], IID_PPV_ARGS(&other))) && other != nullptr &&
                        SUCCEEDED(other->CreateInstance(nullptr, __uuidof(IAudioProcessingObject), reinterpret_cast<void**>(&made))) && made != nullptr;
        if (made != nullptr)
            made->Release();
        if (other != nullptr)
            other->Release();
        expect(ok, i == 1 ? L"GFX の番号で作れる" : i == 2 ? L"SFX の番号で作れる" : i == 3 ? L"MFX の番号で作れる" : L"EFX の番号で作れる");
    }
    {
        IClassFactory* unknown = nullptr;
        const GUID stranger = {0x12345678, 0x1234, 0x1234, {1, 2, 3, 4, 5, 6, 7, 8}};
        expect(getClassObject(stranger, IID_PPV_ARGS(&unknown)) == CLASS_E_CLASSNOTAVAILABLE && unknown == nullptr, L"知らない番号は断る");
    }

    for (const DWORD channels : {1u, 2u}) {
        std::wprintf(L"%lu ch\n", channels);
        {
            // 書く側がいなければマイクの音をそのまま通す
            Instance inst;
            expect(inst.build(factory, channels), L"処理の準備ができる");
            if (inst.rt != nullptr) {
                double micPhase = 0.0;
                std::vector<float> plain;
                for (int i = 0; i < 100; ++i)
                    inst.block(plain, micPhase);
                expect(std::abs(toneDb(plain, 48000.0, 300.0) - 20.0 * std::log10(0.2)) < 0.5 && toneDb(plain, 48000.0, 700.0) < -60.0, L"書く側がいなければ素通し",
                       toneDb(plain, 48000.0, 300.0));
            }
        }
        {
            // 書いている間は Unleashing の音に差し替わる。止まれば元へ戻る
            Instance inst;
            expect(inst.build(factory, channels), L"処理の準備ができる（差し替え）");
            if (inst.rt == nullptr)
                continue;
            Writer writer;
            expect(writer.start(700.0, 48000), L"共有メモリへ書き始める");
            Sleep(1200);   // 開く係が 0.5 秒ごとに試すので、少し待つ
            double micPhase = 0.0;
            std::vector<float> replaced;
            pumpTimed(inst, 200, replaced, micPhase);
            std::vector<float> tail(replaced.begin() + 9600, replaced.end());
            std::vector<float> shortTail(tail.begin(), tail.begin() + 2400);
            expect(std::abs(rmsDb(tail) + 15.05) < 0.6 && toneDb(shortTail, 48000.0, 700.0) > -13.0, L"Unleashing の音に差し替わる", rmsDb(tail));
            double biggest = 0.0;
            for (size_t i = 1; i < tail.size(); ++i)
                biggest = std::max(biggest, static_cast<double>(std::abs(tail[i] - tail[i - 1])));
            expect(biggest < 0.03, L"途中で音が飛ばない", biggest);
            expect(toneDb(tail, 48000.0, 300.0) < -50.0, L"マイクの音は混ざらない", toneDb(tail, 48000.0, 300.0));
            {
                // 書く側が 100 ms だけ止まる（VST が固まる・機材を開き直す）。同じ音を繰り返さず静かに待つ。前は 30 ms 前へ戻って 1 秒に 33 回鳴らした（0.31 の検査）
                writer.pause(true);
                Sleep(5);
                std::vector<float> held;
                pumpTimed(inst, 10, held, micPhase);
                writer.pause(false);
                std::vector<float> lastPart(held.begin() + static_cast<std::ptrdiff_t>(held.size() / 2), held.end());
                expect(rmsDb(lastPart) < -60.0, L"書く側が止まっている間は同じ音を繰り返さない", rmsDb(lastPart));
                std::vector<float> resumed;
                pumpTimed(inst, 30, resumed, micPhase);
                std::vector<float> resumedTail(resumed.begin() + 4800, resumed.end());
                expect(std::abs(rmsDb(resumedTail) + 15.05) < 0.8, L"書く側が戻ると音も戻る", rmsDb(resumedTail));
            }
            writer.finish();
            // 鼓動が 300 ms 途切れたら元の音に戻る。Sleep の粗さと試験の機械の忙しさで 0.4 秒では時々ぎりぎりだった
            Sleep(800);
            std::vector<float> after;
            for (int i = 0; i < 40; ++i)
                inst.block(after, micPhase);
            expect(toneDb(after, 48000.0, 300.0) > -16.0, L"書く側が止まったらマイクの音へ戻る", toneDb(after, 48000.0, 300.0));
            {
                // 本体を起動し直す。同じ APO のまま新しい共有メモリから読み直す。前は前の起動の長さだけ無音になった（0.31 の検査）
                writer.close();   // 前の本体が終わった
                Sleep(2600);      // 開く係が前の共有メモリを手放すまで
                std::vector<float> idle;
                pumpTimed(inst, 20, idle, micPhase);
                Writer second;
                expect(second.start(700.0, 48000), L"起動し直した本体が書き始める");
                Sleep(1200);
                std::vector<float> back;
                pumpTimed(inst, 100, back, micPhase);
                std::vector<float> backTail(back.begin() + 4800, back.end());
                expect(std::abs(rmsDb(backTail) + 15.05) < 0.8, L"起動し直すとすぐ音が戻る", rmsDb(backTail));
                second.finish();
                Sleep(800);
            }
        }
    }

    // Windows の音のサービスと同じく、包んで（COM の集約）作る
    {
        std::wprintf(L"包んで作る\n");
        struct Outer final : IUnknown {
            IUnknown* inner = nullptr;
            ULONG refs = 1;
            STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
            {
                if (riid == __uuidof(IUnknown)) {
                    *ppv = this;
                    AddRef();
                    return S_OK;
                }
                return inner != nullptr ? inner->QueryInterface(riid, ppv) : E_NOINTERFACE;
            }
            STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
            STDMETHODIMP_(ULONG) Release() override { return --refs; }
        } outer;
        void* refused = nullptr;
        expect(factory->CreateInstance(&outer, __uuidof(IAudioProcessingObject), &refused) == CLASS_E_NOAGGREGATION, L"包むときに IUnknown 以外を頼まれたら断る");
        IUnknown* inner = nullptr;
        expect(SUCCEEDED(factory->CreateInstance(&outer, __uuidof(IUnknown), reinterpret_cast<void**>(&inner))) && inner != nullptr, L"包んで作れる");
        outer.inner = inner;
        IAudioProcessingObject* apo = nullptr;
        expect(SUCCEEDED(outer.QueryInterface(IID_PPV_ARGS(&apo))) && apo != nullptr, L"包む側から APO の入口を取れる");
        expect(outer.refs == 2, L"入口の数え方は包む側へ回る", outer.refs);
        IUnknown* identity = nullptr;
        apo->QueryInterface(IID_PPV_ARGS(&identity));
        expect(identity == static_cast<IUnknown*>(&outer), L"APO の入口から IUnknown を聞くと包む側が返る");
        if (identity != nullptr)
            identity->Release();
        apo->Release();
        expect(outer.refs == 1, L"包む側の数え方が元に戻る", outer.refs);
        expect(inner->Release() == 0, L"自分だけの入口を離すと消える");
    }

    factory->Release();
    expect(canUnload() == S_OK, L"DLL を外せる状態に戻る");
    FreeLibrary(module);
    return 0;
}

// --- 壊したデータを流す試験 --------------------------------------------------

uint64_t rngState = 0x1234567890abcdefULL;
uint64_t rng()
{
    rngState ^= rngState << 13;
    rngState ^= rngState >> 7;
    rngState ^= rngState << 17;
    return rngState;
}

float garbageSample(int kind)
{
    switch (kind % 8) {
    case 0: {
        uint32_t bits = 0x7FC00000u;   // NaN
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 1: {
        uint32_t bits = 0x7F800000u;   // +Inf
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 2: {
        uint32_t bits = 0xFF800000u;   // -Inf
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 3: return 1e30f;
    case 4: return -1e30f;
    case 5: {
        uint32_t bits = static_cast<uint32_t>(rng());   // 何でもありのビット列
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
    case 6: return 100.0f;
    default: return static_cast<float>(0.25 * std::sin(static_cast<double>(rng() % 1000)));
    }
}

int fuzz(const std::wstring& dllPath)
{
    std::wprintf(L"壊したデータを流す\n");
    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr)
        return 2;
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    auto getClassObject = reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    if (getClassObject == nullptr || FAILED(getClassObject(micrelay::kApoClsid, IID_PPV_ARGS(&factory))) || factory == nullptr)
        return 3;

    // 部品と共有メモリは、DLL を外す前に必ず手放す（外した後に部品へ触ると落ちる）
    {
        // まず正しい共有メモリを作って部品に開かせる。そのあと中身を壊す
        Section section;
        expect(section.create(mappingName().c_str(), sizeof(micrelay::Shared), intendedSddl()), L"壊す前の共有メモリを作れる");
        auto* s = section.shared();
        s->version = micrelay::kVersion;
        s->sampleRate = 48000;
        s->channels = micrelay::kChannels;
        s->writePos.store(10000);
        s->beatMs.store(GetTickCount64());
        s->active.store(1);
        s->magic = micrelay::kMagic;
        for (uint32_t i = 0; i < micrelay::kCapacity * micrelay::kChannels; ++i)
            s->data[i] = 0.0f;

        Instance inst;
        expect(inst.build(factory, 2), L"処理の準備ができる（壊す試験）");
        if (inst.rt != nullptr) {
            Sleep(1200);   // 開く係が開くのを待つ
            bool allFinite = true;
            double micPhase = 0.0;
            const uint32_t kSamples = micrelay::kCapacity * micrelay::kChannels;
            for (int b = 0; b < 4000; ++b) {
                // 見出しを壊す
                const int pick = static_cast<int>(rng() % 10);
                s->magic = (pick == 0) ? static_cast<uint32_t>(rng()) : micrelay::kMagic;
                s->version = (pick == 1) ? static_cast<uint32_t>(rng()) : micrelay::kVersion;
                s->channels = (pick == 2) ? static_cast<uint32_t>(rng() % 9) : micrelay::kChannels;
                switch (pick) {
                case 3: s->sampleRate = 0; break;
                case 4: s->sampleRate = static_cast<uint32_t>(rng()); break;
                case 5: s->sampleRate = 7999; break;
                case 6: s->sampleRate = 384001; break;
                default: s->sampleRate = 48000; break;
                }
                // 1 回に書くフレーム数も壊す。部品はここから止まりの判定と遅れを作る（最終チェック 1 回目の D9。前は 0 のままだった）
                switch (static_cast<int>(rng() % 6)) {
                case 0: s->blockFrames.store(0xFFFFFFFFu); break;
                case 1: s->blockFrames.store(static_cast<uint32_t>(rng())); break;
                case 2: s->blockFrames.store(1); break;
                case 3: s->blockFrames.store(micrelay::kCapacity * 4); break;
                default: s->blockFrames.store(480); break;
                }
                // 書き込み位置はとんでもない値も入れる（2^64 近く・遠い過去・遠い未来）
                const int posPick = static_cast<int>(rng() % 5);
                if (posPick == 0)
                    s->writePos.store(rng());
                else if (posPick == 1)
                    s->writePos.store(0xFFFFFFFFFFFFFF00ULL + (rng() % 256));
                else if (posPick == 2)
                    s->writePos.store(10000 + (rng() % 100000));
                else if (posPick == 3)
                    s->writePos.store(rng() % 4);
                else
                    s->writePos.store(s->writePos.load() + 480);
                // 鼓動と動作中の印も揺らす
                const int beatPick = static_cast<int>(rng() % 4);
                s->beatMs.store(beatPick == 0 ? GetTickCount64() : beatPick == 1 ? 0 : beatPick == 2 ? rng() : GetTickCount64() - 5000);
                s->active.store(static_cast<uint32_t>(rng() % 3));
                // 音も壊す（NaN・無限・1e30 など）
                const int kind = static_cast<int>(rng());
                for (uint32_t i = 0; i < kSamples; i += 1 + static_cast<uint32_t>(rng() % 37))
                    s->data[i] = garbageSample(kind + static_cast<int>(i));

                std::vector<float> heard;
                inst.block(heard, micPhase);
                for (float v : heard)
                    if (!std::isfinite(v) || v > micrelay::kSampleLimit || v < -micrelay::kSampleLimit) {
                        allFinite = false;
                        break;
                    }
                if (!allFinite)
                    break;
            }
            expect(allFinite, L"壊したデータでも出力は有限で ±kSampleLimit に収まる");
        }
    }
    factory->Release();
    FreeLibrary(module);
    return 0;
}

// 小さすぎる領域は使わない（素通しのまま）
int tooSmall(const std::wstring& dllPath)
{
    std::wprintf(L"小さすぎる領域\n");
    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr)
        return 2;
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    auto getClassObject = reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    if (getClassObject == nullptr || FAILED(getClassObject(micrelay::kApoClsid, IID_PPV_ARGS(&factory))) || factory == nullptr)
        return 3;
    // 部品と共有メモリは、DLL を外す前に必ず手放す
    {
        Section section;
        expect(section.create(mappingName().c_str(), 64, intendedSddl()), L"小さい領域を作れる");
        Instance inst;
        expect(inst.build(factory, 2), L"処理の準備ができる（小さい領域）");
        if (inst.rt != nullptr) {
            Sleep(1200);
            double micPhase = 0.0;
            std::vector<float> heard;
            for (int i = 0; i < 100; ++i)
                inst.block(heard, micPhase);
            expect(std::abs(toneDb(heard, 48000.0, 300.0) - 20.0 * std::log10(0.2)) < 0.5, L"小さい領域は使わず素通しのまま", toneDb(heard, 48000.0, 300.0));
        }
    }
    factory->Release();
    FreeLibrary(module);
    return 0;
}

// --- 権限の確認（持ち主と完全性）-------------------------------------------

int security()
{
    std::wprintf(L"権限の確認\n");
    const auto sidBytes = currentUserSid();
    PSID me = sidBytes.empty() ? nullptr : const_cast<PSID>(reinterpret_cast<const void*>(sidBytes.data()));
    const bool resolved = me != nullptr;
    {
        // 本体が作るつもりの DACL なら通る（持ち主は自分・完全性は中）
        Section good;
        expect(good.create(nullptr, sizeof(micrelay::Shared), intendedSddl()), L"本体の DACL の領域を作れる");
        if (good.mapping != nullptr)
            expect(micrelay::verifyMappingSecurity(good.mapping, me, resolved) == micrelay::SecurityCheck::kAccept, L"本体の DACL なら受け付ける");
    }
    {
        // 完全性が低い領域は弾く
        Section low;
        const std::wstring sddl = intendedSddl() + L"S:(ML;;NW;;;LW)";
        expect(low.create(nullptr, sizeof(micrelay::Shared), sddl), L"完全性の低い領域を作れる");
        if (low.mapping != nullptr)
            expect(micrelay::verifyMappingSecurity(low.mapping, me, resolved) == micrelay::SecurityCheck::kRejectIntegrity, L"完全性が低ければ弾く");
    }
    return 0;
}

// --- 係の exe の指紋と引数の確認 --------------------------------------------

std::wstring exeFolder()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s = path;
    return s.substr(0, s.find_last_of(L'\\'));
}

bool runSetup(const std::wstring& exe, const std::wstring& args, DWORD& exitCode)
{
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> line(cmd.begin(), cmd.end());
    line.push_back(0);
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// --- 予約だけ（SEC_RESERVE）の領域（最終チェック 1 回目の D1）---------------------
// 同じ利用者のほかのプログラムが、同じ名前を予約だけの形で先に作る。写せても確保していないページを読むと落ちるので、
// 部品は開かずに素通しにする。直す前の部品はこのプロセスごと落ちるので、子のプロセスで回す

int reservedChild(const std::wstring& dllPath, bool commitHead)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    HMODULE module = LoadLibraryW(dllPath.c_str());
    if (module == nullptr)
        return 2;
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    auto getClassObject = reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    IClassFactory* factory = nullptr;
    if (getClassObject == nullptr || FAILED(getClassObject(micrelay::kApoClsid, IID_PPV_ARGS(&factory))) || factory == nullptr)
        return 3;
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorW(intendedSddl().c_str(), SDDL_REVISION_1, &sd, nullptr);
        SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
        HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE | SEC_RESERVE, 0, static_cast<DWORD>(sizeof(micrelay::Shared)), mappingName().c_str());
        const DWORD err = GetLastError();
        LocalFree(sd);
        if (mapping == nullptr || err == ERROR_ALREADY_EXISTS)
            return 4;
        void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(micrelay::Shared));
        auto* s = static_cast<micrelay::Shared*>(view);
        if (s == nullptr)
            return 5;
        // head：頭の 1 ページだけを確保して、見出しと鼓動を正しく書く。音の処理が輪の 2 ページ目から先を読んだ所で落ちる形
        if (commitHead && VirtualAlloc(view, 4096, MEM_COMMIT, PAGE_READWRITE) != nullptr) {
            s->version = micrelay::kVersion;
            s->sampleRate = 48000;
            s->channels = micrelay::kChannels;
            s->writePos.store(100000);
            s->beatMs.store(GetTickCount64());
            s->active.store(1);
            s->magic = micrelay::kMagic;
        }
        {
            Instance inst;
            expect(inst.build(factory, 2), L"処理の準備ができる（予約だけの領域）");
            if (inst.rt != nullptr) {
                double micPhase = 0.0;
                std::vector<float> heard;
                for (int i = 0; i < 150; ++i) {   // 約 1.5 秒。開く係が開いて音の処理が読むまで
                    if (commitHead) {
                        s->beatMs.store(GetTickCount64());
                        s->writePos.store(s->writePos.load() + 480);
                    }
                    inst.block(heard, micPhase);
                    Sleep(10);
                }
                std::vector<float> tail(heard.end() - 4800, heard.end());
                expect(std::abs(toneDb(tail, 48000.0, 300.0) - 20.0 * std::log10(0.2)) < 0.5, L"予約だけの領域は使わず素通しのまま", toneDb(tail, 48000.0, 300.0));
            }
        }
        UnmapViewOfFile(view);
        CloseHandle(mapping);
    }
    factory->Release();
    FreeLibrary(module);
    return failures == 0 ? 0 : 1;
}

int reservedChecks()
{
    std::wprintf(L"予約だけの領域\n");
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    for (const wchar_t* mode : {L"none", L"head"}) {
        DWORD code = 999;
        const bool ran = runSetup(self, std::wstring(L"--reserved-child ") + mode, code);
        expect(ran && code == 0, mode[0] == L'n' ? L"確保なしの予約だけの領域で落ちない" : L"頭だけ確保した予約だけの領域で落ちない", static_cast<double>(code));
    }
    return 0;
}

int setupChecks()
{
    std::wprintf(L"係の exe\n");
    const std::wstring exe = exeFolder() + L"\\micrelay-setup-check.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        expect(false, L"試験用の係の exe が見つかる");
        return 2;
    }
    DWORD code = 999;
    bool ran = runSetup(exe, L"--self-check", code);
    expect(ran && code == micrelay::ExitCode::kOk, L"埋め込んだ DLL の指紋が合う（--self-check）", code);
    code = 999;
    ran = runSetup(exe, L"attach", code);
    expect(ran && code == micrelay::ExitCode::kBadArguments, L"引数の足りない命令を断る", code);
    code = 999;
    ran = runSetup(exe, L"nonsense", code);
    expect(ran && code == micrelay::ExitCode::kBadArguments, L"知らない命令を断る", code);
    return 0;
}

// --- 部品の置き方と外して消すの片付け（最終チェック 1 回目の E2 と E7）--------------------
// 係は本物の Program Files と HKLM に書くので、試験では流さない。係と同じ関数（MicRelayInstall.h）を、
// 一時フォルダーの下に作る試験用のフォルダーと、その中のファイルだけのレジストリ（RegLoadAppKey のハイブ）へ向けて試す

std::wstring installTestRoot()
{
    std::wstring base;
    wchar_t work[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"UNLEASHING_WORK_TEMP", work, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        const DWORD attributes = GetFileAttributesW(work);
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            base = work;
    }
    if (base.empty()) {
        wchar_t temp[MAX_PATH + 1] = {};
        const DWORD got = GetTempPathW(MAX_PATH + 1, temp);
        if (got == 0 || got > MAX_PATH)
            return L"";
        base = temp;
    }
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/'))
        base.pop_back();
    if (base.empty())
        return L"";
    return base + L"\\micrelay-install-test-" + std::to_wstring(GetCurrentProcessId());
}

bool fileThere(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool writeBytes(const std::wstring& path, const std::vector<BYTE>& bytes)
{
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) && wrote == bytes.size();
    CloseHandle(file);
    return ok;
}

std::vector<BYTE> readBytes(const std::wstring& path)
{
    std::vector<BYTE> bytes;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return bytes;
    BYTE buffer[65536];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got > 0)
        bytes.insert(bytes.end(), buffer, buffer + got);
    CloseHandle(file);
    return bytes;
}

bool keyThere(HKEY root, const std::wstring& path)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
        return false;
    RegCloseKey(key);
    return true;
}

// 鍵を作る。valueName があれば値も 1 つ書く
bool makeKey(HKEY root, const std::wstring& path, const wchar_t* valueName)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS s = ERROR_SUCCESS;
    if (valueName != nullptr) {
        const DWORD one = 1;
        s = RegSetValueExW(key, valueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    }
    RegCloseKey(key);
    return s == ERROR_SUCCESS;
}

int installChecks()
{
    std::wprintf(L"部品の置き方と外して消すの片付け\n");
    const std::wstring root = installTestRoot();
    if (root.empty()) {
        expect(false, L"試験用のフォルダーの場所が分かる");
        return 2;
    }
    std::error_code error;
    std::filesystem::remove_all(root, error);
    if (!CreateDirectoryW(root.c_str(), nullptr)) {
        expect(false, L"試験用のフォルダーを作れる", static_cast<double>(GetLastError()));
        return 2;
    }
    const std::wstring pf = root + L"\\pf";   // Program Files の代わり
    const std::wstring parent = pf + L"\\Unleashing";
    const std::wstring folder = parent + L"\\MicRelay";
    const std::wstring dll = folder + L"\\" + micrelay::kDllName;
    const std::wstring partial = dll + L".new";   // 書きかけ
    const auto makeFolders = [&] {
        CreateDirectoryW(pf.c_str(), nullptr);
        CreateDirectoryW(parent.c_str(), nullptr);
        CreateDirectoryW(folder.c_str(), nullptr);
    };
    makeFolders();

    std::vector<BYTE> next(8192);   // 新しい版の部品の代わり
    for (size_t i = 0; i < next.size(); ++i)
        next[i] = static_cast<BYTE>(i * 7 + 3);
    const DWORD nextSize = static_cast<DWORD>(next.size());
    const std::wstring nextHex = micrelay::sha256Hex(next.data(), next.size());
    const std::vector<BYTE> old(4096, 0x90);   // 前の版の部品の代わり

    // E2：部品を置く・入れ替える
    expect(micrelay::installFile(dll, next.data(), nextSize, nextHex) && readBytes(dll) == next && !fileThere(partial), L"部品を新しく置ける");
    {
        // 同じ中身なら書き直さない。書き込みを断る形で開いたままでも通る
        HANDLE hold = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        expect(micrelay::installFile(dll, next.data(), nextSize, nextHex) && readBytes(dll) == next, L"同じ中身なら書き直さない");
        if (hold != INVALID_HANDLE_VALUE)
            CloseHandle(hold);
    }
    writeBytes(dll, old);
    expect(micrelay::installFile(dll, next.data(), nextSize, nextHex) && readBytes(dll) == next && !fileThere(partial), L"前の部品を新しい部品に入れ替える");
    {
        // 書く途中で失敗する（C: の空きが足りないときと同じ）。読めない場所を渡して WriteFile を失敗させる。
        // 前は前の部品をその場で 0 バイトにしてから書いたので、登録が壊れた DLL を指したまま残った
        writeBytes(dll, old);
        const bool placed = micrelay::installFile(dll, reinterpret_cast<const BYTE*>(static_cast<uintptr_t>(16)), 202752, nextHex);
        const auto left = readBytes(dll);
        expect(!placed && left == old, L"書けなかったら前の部品を残す", static_cast<double>(left.size()));
        expect(!fileThere(partial), L"書けなかったら書きかけを残さない");
    }
    {
        // 書いた中身の指紋が合わなければ入れ替えない
        writeBytes(dll, old);
        const bool placed = micrelay::installFile(dll, next.data(), nextSize, std::wstring(64, L'0'));
        const auto left = readBytes(dll);
        expect(!placed && left == old && !fileThere(partial), L"書いた中身の指紋が合わなければ入れ替えない", static_cast<double>(left.size()));
    }
    {
        // 前の部品が使われていて入れ替えられなければ、前の部品を残す
        writeBytes(dll, old);
        HANDLE hold = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool placed = micrelay::installFile(dll, next.data(), nextSize, nextHex);
        if (hold != INVALID_HANDLE_VALUE)
            CloseHandle(hold);
        expect(hold != INVALID_HANDLE_VALUE && !placed && readBytes(dll) == old && !fileThere(partial), L"使われていて入れ替えられなければ前の部品を残す");
    }
    {
        // 前に途中で止まった書きかけが残っていても入れ替えられる
        writeBytes(dll, old);
        writeBytes(partial, std::vector<BYTE>(100, 0x11));
        expect(micrelay::installFile(dll, next.data(), nextSize, nextHex) && readBytes(dll) == next && !fileThere(partial), L"残っていた書きかけがあっても入れ替えられる");
    }
    {
        // 外して消すときは、途中で止まって残った書きかけも消す（残るとフォルダーを消せない）
        writeBytes(partial, std::vector<BYTE>(100, 0x11));
        expect(micrelay::removeInstalledFiles(dll, folder, parent) && !fileThere(dll) && !fileThere(partial) && !fileThere(folder), L"外して消すと DLL と書きかけと置き場のフォルダーが消える");
        DeleteFileW(partial.c_str());
        DeleteFileW(dll.c_str());
        RemoveDirectoryW(folder.c_str());
    }

    // E7：外して消すの片付け（フォルダー）
    makeFolders();
    writeBytes(dll, old);
    expect(micrelay::removeInstalledFiles(dll, folder, parent) && !fileThere(dll) && !fileThere(folder), L"外して消すと DLL と置き場のフォルダーが消える");
    expect(!fileThere(parent) && fileThere(pf), L"外して消すと空になった親のフォルダーも消える");
    {
        makeFolders();
        writeBytes(dll, old);
        const std::wstring other = parent + L"\\other.txt";
        writeBytes(other, {1, 2, 3});
        expect(micrelay::removeInstalledFiles(dll, folder, parent) && !fileThere(folder) && fileThere(other), L"親にほかの物があれば親のフォルダーは残す");
        DeleteFileW(other.c_str());
        RemoveDirectoryW(parent.c_str());
    }
    {
        // DLL が使われていて消せなければ「消せなかった」を返す（係が再起動の後に消す予約をする）。フォルダーはそのまま
        makeFolders();
        writeBytes(dll, old);
        HANDLE hold = CreateFileW(dll.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool gone = micrelay::removeInstalledFiles(dll, folder, parent);
        const bool stays = fileThere(dll) && fileThere(folder) && fileThere(parent);
        if (hold != INVALID_HANDLE_VALUE)
            CloseHandle(hold);
        expect(hold != INVALID_HANDLE_VALUE && !gone && stays, L"DLL が使われていて消せなければ、消せなかったと返す");
        micrelay::removeInstalledFiles(dll, folder, parent);
    }

    // E7：外して消すの片付け（レジストリ）。試験用のフォルダーの中のハイブだけを使う
    {
        const std::wstring hive = root + L"\\state.hiv";
        HKEY hiveRoot = nullptr;
        const LSTATUS loaded = RegLoadAppKeyW(hive.c_str(), &hiveRoot, KEY_ALL_ACCESS, 0, 0);
        expect(loaded == ERROR_SUCCESS, L"試験用のハイブを開ける", static_cast<double>(loaded));
        if (loaded == ERROR_SUCCESS) {
            const std::wstring parentKey = L"SOFTWARE\\Unleashing";
            const std::wstring stateKey = parentKey + L"\\MicRelay";
            const std::wstring backup = stateKey + L"\\Backup\\{00000000-0000-0000-0000-000000000001}";
            makeKey(hiveRoot, backup, L"value");
            micrelay::removeStateKeys(hiveRoot, stateKey, parentKey);
            expect(!keyThere(hiveRoot, stateKey) && keyThere(hiveRoot, L"SOFTWARE"), L"外して消すと控えの鍵が消える");
            expect(!keyThere(hiveRoot, parentKey), L"外して消すと空になった親の鍵も消える");

            makeKey(hiveRoot, backup, L"value");
            makeKey(hiveRoot, parentKey + L"\\Other", nullptr);
            micrelay::removeStateKeys(hiveRoot, stateKey, parentKey);
            expect(!keyThere(hiveRoot, stateKey) && keyThere(hiveRoot, parentKey + L"\\Other"), L"親の鍵にほかの鍵があれば親の鍵は残す");
            RegDeleteTreeW(hiveRoot, parentKey.c_str());

            makeKey(hiveRoot, backup, L"value");
            makeKey(hiveRoot, parentKey, L"note");
            micrelay::removeStateKeys(hiveRoot, stateKey, parentKey);
            expect(!keyThere(hiveRoot, stateKey) && keyThere(hiveRoot, parentKey), L"親の鍵に値があれば親の鍵は残す");
            RegCloseKey(hiveRoot);
        }
    }

    // E7：外して消した後は setup.log に書き足さない。「いいえ」とほかの命令は今までどおり書く
    expect(!micrelay::logsResultOf(L"uninstall", micrelay::ExitCode::kOk) && !micrelay::logsResultOf(L"uninstall", micrelay::ExitCode::kAudioRestartFailed),
           L"外して消した後は setup.log に書き足さない");
    expect(!micrelay::logsResultOf(L"", micrelay::ExitCode::kOk), L"ダブルクリックで外して消した後も書き足さない");
    expect(micrelay::logsResultOf(L"", micrelay::ExitCode::kCancelled) && micrelay::logsResultOf(L"attach", micrelay::ExitCode::kOk),
           L"「いいえ」とほかの命令は今までどおり書く");

    // 片付け。ハイブのファイルは閉じた直後にまだ使われていることがあるので、少し待って試し直す
    for (int i = 0; i < 30 && fileThere(root); ++i) {
        std::filesystem::remove_all(root, error);
        if (fileThere(root))
            Sleep(100);
    }
    if (fileThere(root))
        std::wprintf(L"  （試験用のフォルダーを片付けられませんでした: %ls）\n", root.c_str());
    return 0;
}

}   // namespace

int wmain(int argc, wchar_t** argv)
{
    _setmode(_fileno(stdout), _O_U8TEXT);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const std::wstring dll = argc >= 2 ? argv[1] : (exeFolder() + L"\\" + micrelay::kDllName);

    // 本物の Unleashing がマイクの橋で書いている間は回さない。試験は同じ名前の共有メモリを使うので、
    // 本物の見出しを壊して、部品が元の音を通すようになる（2026-11-07 に実際に起きた）
    {
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        wchar_t sessionName[128] = {};
        swprintf_s(sessionName, L"Session\\%lu\\%ls", session, micrelay::kMappingName);
        for (const auto& name : {mappingName(), std::wstring(sessionName)}) {
            if (HANDLE live = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str())) {
                CloseHandle(live);
                std::wprintf(L"Unleashing がマイクの橋で使う共有メモリがあります（%ls）。壊さないように、試験はしません。Unleashing を閉じてから回してください\n", name.c_str());
                CoUninitialize();
                return 3;
            }
        }
    }

    if (argc >= 3 && std::wstring(argv[1]) == L"--reserved-child") {
        const int rc = reservedChild(exeFolder() + L"\\" + micrelay::kDllName, std::wstring(argv[2]) == L"head");
        CoUninitialize();
        return rc;
    }
    host(dll);
    security();
    fuzz(dll);
    tooSmall(dll);
    reservedChecks();
    setupChecks();
    installChecks();

    std::wprintf(failures == 0 ? L"全部合格\n" : L"不合格 %d\n", failures);
    CoUninitialize();
    return failures == 0 ? 0 : 1;
}
