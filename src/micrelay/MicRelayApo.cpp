// Unleashing のマイクの中継（製品版）。Windows の録音デバイスに付ける APO。
// Unleashing が共有メモリへ声を書いている間は、マイクの音をその声に差し替える。書いていなければマイクの音をそのまま通す。
// audiodg.exe（LOCAL SERVICE・セッション 0）の中で動くので、落ちると PC の音が止まる。
// 音の処理（APOProcess）ではメモリを確保せず、待たず、記録も書かない（仕様書 8.5 と 12 章）。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <audioenginebaseapo.h>
#include <audiomediatype.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <shlobj.h>
#include <winternl.h>
#include <wtsapi32.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>

#include "../shared/committed_view.h"
#include "MicRelayApoInternal.h"
#include "MicRelayShared.h"

namespace {

std::atomic<long> g_objects{0};
std::atomic<long> g_locks{0};
HMODULE g_module = nullptr;

// 記録の置き場（ProgramData の下）。つなぐ係が LOCAL SERVICE に書けるようにして作る
std::mutex g_logMutex;
wchar_t g_logPath[MAX_PATH] = {};
std::atomic<bool> g_logReady{false};
constexpr unsigned long long kLogCap = 256 * 1024;   // これを超えたら 1 つ前へ回す

const wchar_t* logPath()
{
    if (g_logReady.load(std::memory_order_acquire))
        return g_logPath;
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logReady.load(std::memory_order_relaxed)) {
        PWSTR base = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &base))) {
            swprintf_s(g_logPath, L"%s\\%s\\apo.log", base, micrelay::kLogSubfolder);
            CoTaskMemFree(base);
        }
        g_logReady.store(true, std::memory_order_release);
    }
    return g_logPath;
}

// 記録は音の処理の外のスレッドでだけ呼ぶ（読み込み・ロック・開閉の節目）
void logLine(const char* format, ...)
{
    const wchar_t* path = logPath();
    if (path[0] == 0)
        return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &info)) {
        const unsigned long long size = (static_cast<unsigned long long>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        if (size >= kLogCap) {
            wchar_t older[MAX_PATH];
            swprintf_s(older, L"%s.1", path);
            MoveFileExW(path, older, MOVEFILE_REPLACE_EXISTING);
        }
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") != 0 || f == nullptr)
        return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(f, "%02d:%02d:%02d.%03d [%lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
    va_list args;
    va_start(args, format);
    std::vfprintf(f, format, args);
    va_end(args);
    std::fputc('\n', f);
    std::fclose(f);
}

// SDK の土台（CBaseAudioProcessingObject）は ATL を要るので使わず、必要な分だけ自分で持つ
constexpr APO_FLAG kFlags = static_cast<APO_FLAG>(APO_FLAG_INPLACE | APO_FLAG_SAMPLESPERFRAME_MUST_MATCH | APO_FLAG_FRAMESPERSECOND_MUST_MATCH | APO_FLAG_BITSPERSAMPLE_MUST_MATCH);

// 受け付けるのは 32 ビット float の圧縮していない音だけ
bool isFloatFormat(IAudioMediaType* type)
{
    if (type == nullptr)
        return false;
    BOOL compressed = TRUE;
    if (FAILED(type->IsCompressedFormat(&compressed)) || compressed)
        return false;
    UNCOMPRESSEDAUDIOFORMAT u = {};
    if (FAILED(type->GetUncompressedAudioFormat(&u)))
        return false;
    return u.guidFormatType == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && u.dwBytesPerSampleContainer == 4 && u.dwSamplesPerFrame > 0 && u.fFramesPerSecond > 0.0f;
}

// 1 つの値を安全にする。数でない・無限・大きすぎる（±kSampleLimit を超える）なら 0 にする（仕様書 8.5）
inline float sanitize(float x)
{
    if (!std::isfinite(x) || x > micrelay::kSampleLimit || x < -micrelay::kSampleLimit)
        return 0.0f;
    return x;
}

// 出来上がりも範囲に収める。補間で少し出ても ±kSampleLimit の外には出さない
inline float clampOut(float x)
{
    if (!std::isfinite(x))
        return 0.0f;
    if (x > micrelay::kSampleLimit)
        return micrelay::kSampleLimit;
    if (x < -micrelay::kSampleLimit)
        return -micrelay::kSampleLimit;
    return x;
}

// 4 点のキャッチマル・ロム（直線の補間より滑らか。レートの比は 1.0 のまわり ±0.2 % がふつう）
inline float catmull(float a0, float a1, float a2, float a3, float t)
{
    return a1 + 0.5f * t * ((a2 - a0) + t * ((2.0f * a0 - 5.0f * a1 + 4.0f * a2 - a3) + t * (3.0f * (a1 - a2) + a3 - a0)));
}

// 「この形なら受ける」と返すときの float の形
class FloatType final : public IAudioMediaType {
public:
    FloatType(float rate, DWORD channels, DWORD mask)
    {
        format_.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format_.Format.nChannels = static_cast<WORD>(channels);
        format_.Format.nSamplesPerSec = static_cast<DWORD>(rate);
        format_.Format.wBitsPerSample = 32;
        format_.Format.nBlockAlign = static_cast<WORD>(4 * channels);
        format_.Format.nAvgBytesPerSec = format_.Format.nSamplesPerSec * format_.Format.nBlockAlign;
        format_.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format_.Samples.wValidBitsPerSample = 32;
        format_.dwChannelMask = mask;
        format_.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioMediaType)) {
            *ppv = static_cast<IAudioMediaType*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(++refs_); }
    STDMETHODIMP_(ULONG) Release() override
    {
        const long left = --refs_;
        if (left == 0)
            delete this;
        return static_cast<ULONG>(left);
    }
    STDMETHODIMP IsCompressedFormat(BOOL* compressed) override
    {
        if (compressed == nullptr)
            return E_POINTER;
        *compressed = FALSE;
        return S_OK;
    }
    STDMETHODIMP IsEqual(IAudioMediaType* other, DWORD* flags) override
    {
        if (other == nullptr || flags == nullptr)
            return E_POINTER;
        *flags = 0;
        const WAVEFORMATEX* f = other->GetAudioFormat();
        if (f != nullptr && f->nChannels == format_.Format.nChannels && f->nSamplesPerSec == format_.Format.nSamplesPerSec && f->wBitsPerSample == 32)
            *flags = AUDIOMEDIATYPE_EQUAL_FORMAT_TYPES | AUDIOMEDIATYPE_EQUAL_FORMAT_DATA | AUDIOMEDIATYPE_EQUAL_FORMAT_USER_DATA;
        return S_OK;
    }
    const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() override { return &format_.Format; }
    STDMETHODIMP GetUncompressedAudioFormat(UNCOMPRESSEDAUDIOFORMAT* u) override
    {
        if (u == nullptr)
            return E_POINTER;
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
    std::atomic<long> refs_{1};
};

class MicRelayApo final : public IAudioProcessingObject, public IAudioProcessingObjectRT, public IAudioProcessingObjectConfiguration, public IAudioSystemEffects2 {
public:
    // Windows の音のサービスは APO を自分の入れ物に包んで（COM の集約）作る。outer があればそれに数え方を任せる
    // slot は登録した置き場（0 LFX・1 GFX・2 SFX・3 MFX・4 EFX）。記録でどの置き場の部品かを見分ける（仕様書 2.33）
    MicRelayApo(IUnknown* outer, int slot) : inner_(*this), outer_(outer != nullptr ? outer : &inner_), slot_(slot)
    {
        ++g_objects;
        logLine("created %s (wrapped=%d)", slotName(), outer != nullptr ? 1 : 0);
    }
    ~MicRelayApo()
    {
        stopOpener();
        closeShared();
        freeSessionUser();
        --g_objects;
    }

    IUnknown* inner() { return &inner_; }

    // --- IUnknown ---。包まれているときは包む側へ回す
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override { return outer_->QueryInterface(riid, ppv); }
    STDMETHODIMP_(ULONG) AddRef() override { return outer_->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return outer_->Release(); }

private:
    class Inner final : public IUnknown {
    public:
        explicit Inner(MicRelayApo& owner) : owner_(owner) {}
        STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override { return owner_.innerQuery(riid, ppv); }
        STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(++owner_.refs_); }
        STDMETHODIMP_(ULONG) Release() override
        {
            const long left = --owner_.refs_;
            if (left == 0)
                delete &owner_;
            return static_cast<ULONG>(left);
        }

    private:
        MicRelayApo& owner_;
    };

    // 本当の QueryInterface。IUnknown を頼まれたら自分だけの入口を返す。ほかの入口の数え方は包む側へ回る
    HRESULT innerQuery(REFIID riid, void** ppv)
    {
        if (ppv == nullptr)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == __uuidof(IUnknown)) {
            *ppv = &inner_;
            inner_.AddRef();
            return S_OK;
        }
        if (riid == __uuidof(IAudioProcessingObject))
            *ppv = static_cast<IAudioProcessingObject*>(this);
        else if (riid == __uuidof(IAudioProcessingObjectRT))
            *ppv = static_cast<IAudioProcessingObjectRT*>(this);
        else if (riid == __uuidof(IAudioProcessingObjectConfiguration))
            *ppv = static_cast<IAudioProcessingObjectConfiguration*>(this);
        else if (riid == __uuidof(IAudioSystemEffects) || riid == __uuidof(IAudioSystemEffects2))
            *ppv = static_cast<IAudioSystemEffects2*>(this);
        else {
            wchar_t i[64] = {};
            StringFromGUID2(riid, i, 64);
            logLine("QueryInterface %ls -> no", i);
            return E_NOINTERFACE;
        }
        static_cast<IUnknown*>(*ppv)->AddRef();
        return S_OK;
    }

    Inner inner_;
    IUnknown* outer_;   // 数えない（包む側がこちらを持っている）

public:
    // --- IAudioProcessingObject ---
    STDMETHODIMP Initialize(UINT32 cbDataSize, BYTE* pbyData) override
    {
        if (cbDataSize > 0 && pbyData == nullptr)
            return E_INVALIDARG;
        if (cbDataSize >= sizeof(APOInitSystemEffects2) && reinterpret_cast<APOInitBaseStruct*>(pbyData)->cbSize == sizeof(APOInitSystemEffects2)) {
            const auto* init = reinterpret_cast<APOInitSystemEffects2*>(pbyData);
            wchar_t mode[64] = {};
            StringFromGUID2(init->AudioProcessingMode, mode, 64);
            logLine("%s Initialize (effects2) discovery=%d mode=%ls", slotName(), init->InitializeForDiscoveryOnly ? 1 : 0, mode);
        } else {
            logLine("%s Initialize size=%u", slotName(), cbDataSize);
        }
        initialized_ = true;
        return S_OK;
    }

    STDMETHODIMP Reset() override
    {
        readPos_ = -1.0;
        return S_OK;
    }

    STDMETHODIMP GetLatency(HNSTIME* pTime) override
    {
        if (pTime == nullptr)
            return E_POINTER;
        *pTime = 0;   // 差し替えの遅れは書く側で持つ。APO 自身は遅らせない
        return S_OK;
    }

    STDMETHODIMP GetRegistrationProperties(APO_REG_PROPERTIES** ppRegProps) override
    {
        if (ppRegProps == nullptr)
            return E_POINTER;
        auto* p = static_cast<APO_REG_PROPERTIES*>(CoTaskMemAlloc(sizeof(APO_REG_PROPERTIES)));
        if (p == nullptr)
            return E_OUTOFMEMORY;
        ZeroMemory(p, sizeof(*p));
        p->clsid = micrelay::kApoClsids[slot_];
        p->Flags = kFlags;
        wcscpy_s(p->szFriendlyName, micrelay::kApoFriendlyName);
        wcscpy_s(p->szCopyrightInfo, L"Copyright (C) 2026 Yuruico Vaisravana");
        p->u32MajorVersion = 1;
        p->u32MinorVersion = 0;
        p->u32MinInputConnections = 1;
        p->u32MaxInputConnections = 1;
        p->u32MinOutputConnections = 1;
        p->u32MaxOutputConnections = 1;
        p->u32MaxInstances = 0xFFFFFFFF;
        p->u32NumAPOInterfaces = 1;
        p->iidAPOInterfaceList[0] = __uuidof(IAudioProcessingObject);
        *ppRegProps = p;
        return S_OK;
    }

    STDMETHODIMP IsInputFormatSupported(IAudioMediaType* pOppositeFormat, IAudioMediaType* pRequestedInputFormat, IAudioMediaType** ppSupportedInputFormat) override
    {
        return checkFormat(pOppositeFormat, pRequestedInputFormat, ppSupportedInputFormat);
    }

    STDMETHODIMP IsOutputFormatSupported(IAudioMediaType* pOppositeFormat, IAudioMediaType* pRequestedOutputFormat, IAudioMediaType** ppSupportedOutputFormat) override
    {
        return checkFormat(pOppositeFormat, pRequestedOutputFormat, ppSupportedOutputFormat);
    }

    STDMETHODIMP GetInputChannelCount(UINT32* pu32ChannelCount) override
    {
        if (pu32ChannelCount == nullptr)
            return E_POINTER;
        *pu32ChannelCount = channels_;
        return S_OK;
    }

    STDMETHODIMP_(UINT32) CalcInputFrames(UINT32 u32OutputFrameCount) override { return u32OutputFrameCount; }
    STDMETHODIMP_(UINT32) CalcOutputFrames(UINT32 u32InputFrameCount) override { return u32InputFrameCount; }

    // --- IAudioSystemEffects2 ---。画面に出す効果はない
    STDMETHODIMP GetEffectsList(LPGUID* ppEffectsIds, UINT* pcEffects, HANDLE) override
    {
        if (ppEffectsIds == nullptr || pcEffects == nullptr)
            return E_POINTER;
        *ppEffectsIds = nullptr;
        *pcEffects = 0;
        return S_OK;
    }

    // --- IAudioProcessingObjectConfiguration ---
    STDMETHODIMP LockForProcess(UINT32 u32NumInputConnections, APO_CONNECTION_DESCRIPTOR** ppInputConnections, UINT32 u32NumOutputConnections,
                                APO_CONNECTION_DESCRIPTOR** ppOutputConnections) override
    {
        if (!initialized_)
            return APOERR_NOT_INITIALIZED;
        if (locked_)
            return APOERR_APO_LOCKED;
        if (u32NumInputConnections != 1 || u32NumOutputConnections != 1 || ppInputConnections == nullptr || ppOutputConnections == nullptr || ppInputConnections[0] == nullptr ||
            ppOutputConnections[0] == nullptr) {
            logLine("%s LockForProcess: connections %u/%u", slotName(), u32NumInputConnections, u32NumOutputConnections);
            return APOERR_NUM_CONNECTIONS_INVALID;
        }
        if (!isFloatFormat(ppInputConnections[0]->pFormat) || !isFloatFormat(ppOutputConnections[0]->pFormat)) {
            logLine("%s LockForProcess: format not float", slotName());
            return APOERR_FORMAT_NOT_SUPPORTED;
        }
        UNCOMPRESSEDAUDIOFORMAT format = {};
        ppInputConnections[0]->pFormat->GetUncompressedAudioFormat(&format);
        channels_ = format.dwSamplesPerFrame > 0 ? format.dwSamplesPerFrame : 1;
        rate_ = format.fFramesPerSecond > 0.0f ? format.fFramesPerSecond : 48000.0f;
        floatOk_ = format.guidFormatType == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && format.dwBytesPerSampleContainer == 4;
        readPos_ = -1.0;
        substitutedBlocks_.store(0);
        passedBlocks_.store(0);
        logLine("%s LockForProcess rate=%.0f channels=%u float=%d", slotName(), rate_, channels_, floatOk_ ? 1 : 0);
        // 開く係のスレッドを作れないと C++ の例外が出る。COM の外へ抜けると Windows の音のプロセスごと落ちるので受け止める。
        // そのときは共有メモリを開かずに、マイクの音をそのまま通す（最終チェック 1 回目の C1）
        try {
            startOpener();
        } catch (...) {
            logLine("%s could not start the opener thread", slotName());
        }
        locked_ = true;
        return S_OK;
    }

    STDMETHODIMP UnlockForProcess() override
    {
        if (!locked_)
            return APOERR_ALREADY_UNLOCKED;
        stopOpener();
        closeShared();
        locked_ = false;
        logLine("%s UnlockForProcess substituted=%llu passed=%llu", slotName(), substitutedBlocks_.load(), passedBlocks_.load());
        return S_OK;
    }

    // --- IAudioProcessingObjectRT ---。ここではメモリを確保せず、待たず、記録も書かない
    STDMETHODIMP_(void) APOProcess(UINT32 u32NumInputConnections, APO_CONNECTION_PROPERTY** ppInputConnections, UINT32 u32NumOutputConnections,
                                   APO_CONNECTION_PROPERTY** ppOutputConnections) override
    {
        if (u32NumInputConnections == 0 || u32NumOutputConnections == 0)
            return;
        auto* in = ppInputConnections[0];
        auto* out = ppOutputConnections[0];
        const UINT32 frames = in->u32ValidFrameCount;
        auto* src = reinterpret_cast<float*>(in->pBuffer);
        auto* dst = reinterpret_cast<float*>(out->pBuffer);
        const UINT32 n = frames * channels_;
        bool replaced = false;
        if (floatOk_) {
            // 使っている間は手放させない。手放す側は数が 0 になるまで待つ（時間の見込みに頼らない）
            rtUsing_.fetch_add(1, std::memory_order_seq_cst);
            if (auto* shared = shared_.load(std::memory_order_seq_cst); shared != nullptr && fillFromShared(*shared, dst, frames))
                replaced = true;
            rtUsing_.fetch_sub(1, std::memory_order_seq_cst);
        }
        if (replaced) {
            ++substitutedBlocks_;
            out->u32BufferFlags = BUFFER_VALID;
        } else {
            ++passedBlocks_;
            if (dst != src) {
                if (in->u32BufferFlags == BUFFER_SILENT)
                    std::memset(dst, 0, n * sizeof(float));
                else
                    std::memcpy(dst, src, n * sizeof(float));
            }
            out->u32BufferFlags = in->u32BufferFlags;
        }
        out->u32ValidFrameCount = frames;
    }

private:
    HRESULT checkFormat(IAudioMediaType* opposite, IAudioMediaType* requested, IAudioMediaType** supported)
    {
        if (requested == nullptr || supported == nullptr)
            return E_POINTER;
        *supported = nullptr;
        UNCOMPRESSEDAUDIOFORMAT u = {};
        BOOL compressed = TRUE;
        const bool readable = SUCCEEDED(requested->IsCompressedFormat(&compressed)) && !compressed && SUCCEEDED(requested->GetUncompressedAudioFormat(&u));
        if (!readable) {
            logLine("%s format: unreadable or compressed -> not supported", slotName());
            return APOERR_FORMAT_NOT_SUPPORTED;
        }
        if (isFloatFormat(requested)) {
            logLine("%s format: %.0f Hz %u ch float -> ok", slotName(), u.fFramesPerSecond, u.dwSamplesPerFrame);
            requested->AddRef();
            *supported = requested;
            return S_OK;
        }
        (void)opposite;
        auto* proposal = new (std::nothrow) FloatType(u.fFramesPerSecond, u.dwSamplesPerFrame, u.dwChannelMask);
        if (proposal == nullptr)
            return E_OUTOFMEMORY;
        *supported = proposal;
        logLine("%s format: %.0f Hz %u ch %u bit -> proposed float instead", slotName(), u.fFramesPerSecond, u.dwSamplesPerFrame, u.dwBytesPerSampleContainer * 8);
        return S_FALSE;
    }

    // 書く側から 30 ms 遅れたところを 4 点の補間で読む。共有メモリの数字は信じない（仕様書 8.5）
    bool fillFromShared(const micrelay::Shared& s, float* dst, UINT32 frames)
    {
        // 形の確認。どれか外れたら元の音を通す
        if (s.magic != micrelay::kMagic || s.version != micrelay::kVersion || s.channels != micrelay::kChannels)
            return false;
        const uint32_t sr = s.sampleRate;
        if (sr < micrelay::kMinRate || sr > micrelay::kMaxRate)
            return false;
        if (s.active.load(std::memory_order_relaxed) == 0)
            return false;
        const uint64_t now = GetTickCount64();
        const uint64_t beat = s.beatMs.load(std::memory_order_relaxed);
        // 書く側のブロックが長いと、ふつうに動いていても鼓動の間が空く。止まったと見て元の音を混ぜない（0.31 の検査）
        const uint64_t blockMs = static_cast<uint64_t>(s.blockFrames.load(std::memory_order_relaxed)) * 1000u / sr;
        if (now > beat + std::max<uint64_t>(micrelay::kStaleMs, blockMs * 2u))
            return false;   // 書く側が止まった

        const double writeRate = static_cast<double>(sr);
        const double ratio = writeRate / static_cast<double>(rate_);
        const double written = static_cast<double>(s.writePos.load(std::memory_order_acquire));
        // 書き手のブロックより遅れて読む。固定の 30 ms だと 2048 サンプルで書く前の所を読んでプチプチ鳴った（0.31・B8）
        const double wanted = std::min(std::max(micrelay::kLagSeconds * writeRate, static_cast<double>(s.blockFrames.load(std::memory_order_relaxed)) + 0.010 * writeRate), static_cast<double>(micrelay::kCapacity) * 0.5);
        if (written < wanted + 4.0)
            return false;   // まだ十分に書かれていない

        // 書いた所を読み切った。書く側が少しの間止まっている（VST が固まる・機材が開き直すなど）。
        // 30 ms 前へ戻すと同じ音を 1 秒に 33 回繰り返して鳴らした（0.31 の検査）。新しい音が来るまで静かにする
        // 書いた位置が同じ間だけ待つ。小さくなったら作り直された共有メモリなので待たない（前の起動の長さだけ無音になった。0.31 の検査）
        if (std::isfinite(readPos_) && readPos_ > written - 3.0 && written == stalledAt_) {
            fadeTail(dst, frames, 0);
            return true;
        }
        // 読み切った後は、選んだ遅れに戻るまで待つ。すぐ読むと余裕のないまま約 60 秒続いて小さなプチッが出やすかった（0.31 の検査）
        if (stalledAt_ >= 0.0 && std::isfinite(readPos_) && written >= stalledAt_ && written - readPos_ < wanted) {
            fadeTail(dst, frames, 0);
            return true;
        }
        stalledAt_ = -1.0;
        // 読む位置の立て直し。有限でない・遅れすぎ・進みすぎなら最新へ戻す（double→整数の変換の前に必ず正す）。
        // 遅れすぎの線は自分で選んだ遅れと 1 ブロックより先に置く。0.25 秒のままだと大きなブロックで毎回戻って同じ音を繰り返した（0.31 の検査）
        const double blockFrames = static_cast<double>(s.blockFrames.load(std::memory_order_relaxed));
        const double tooFar = std::min(std::max(0.25 * writeRate, wanted + blockFrames + 0.010 * writeRate), static_cast<double>(micrelay::kCapacity) - 4096.0);
        if (!std::isfinite(readPos_) || readPos_ < 0.0 || readPos_ > written - 2.0 || readPos_ < written - tooFar) {
            readPos_ = written - wanted;
            lagAvg_ = wanted;
        }
        if (!std::isfinite(readPos_) || readPos_ < 0.0)
            return false;

        // 遅れをならして、30 ms から離れた分だけゆっくり速さを変える（±0.1 %）。時計の差を吸収する
        lagAvg_ += ((written - readPos_) - lagAvg_) * 0.02;
        double drift = lagAvg_ - wanted;
        if (!std::isfinite(drift))
            drift = 0.0;
        double bend = drift / (writeRate * 20.0);
        if (bend > 0.001)
            bend = 0.001;
        else if (bend < -0.001)
            bend = -0.001;
        const double adjusted = ratio * (1.0 + bend);
        const uint64_t mask = micrelay::kCapacity - 1;
        for (UINT32 i = 0; i < frames; ++i) {
            double pos = readPos_;
            if (!std::isfinite(pos) || pos < 0.0) {
                pos = 0.0;
                readPos_ = 0.0;
            }
            // ブロックの途中で書いた所に追いついた。この先の輪には 0.68 秒前の音が残っているので読まない
            if (pos + 3.0 > written) {
                stalledAt_ = written;
                fadeTail(dst, frames, i);
                return true;
            }
            const uint64_t i1 = static_cast<uint64_t>(pos);   // pos は非負かつ有界
            const float frac = static_cast<float>(pos - static_cast<double>(i1));
            // 読む位置は必ず輪の大きさで丸める（仕様書 8.5）
            const float* p0 = s.data + ((i1 - 1) & mask) * micrelay::kChannels;
            const float* p1 = s.data + (i1 & mask) * micrelay::kChannels;
            const float* p2 = s.data + ((i1 + 1) & mask) * micrelay::kChannels;
            const float* p3 = s.data + ((i1 + 2) & mask) * micrelay::kChannels;
            const float l = clampOut(catmull(sanitize(p0[0]), sanitize(p1[0]), sanitize(p2[0]), sanitize(p3[0]), frac));
            const float r = clampOut(catmull(sanitize(p0[1]), sanitize(p1[1]), sanitize(p2[1]), sanitize(p3[1]), frac));
            lastL_ = l;
            lastR_ = r;
            if (channels_ == 1) {
                dst[i] = 0.5f * (l + r);
            } else {
                for (UINT32 c = 0; c < channels_; ++c)
                    dst[i * channels_ + c] = (c % 2 == 0) ? l : r;
            }
            readPos_ += adjusted;
        }
        return true;
    }

    // 最後の音から短く下げて無音にする。段差を出さない
    void fadeTail(float* dst, UINT32 frames, UINT32 from)
    {
        for (UINT32 i = from; i < frames; ++i) {
            lastL_ *= 0.99f;
            lastR_ *= 0.99f;
            if (channels_ == 1) {
                dst[i] = 0.5f * (lastL_ + lastR_);
            } else {
                for (UINT32 c = 0; c < channels_; ++c)
                    dst[i * channels_ + c] = (c % 2 == 0) ? lastL_ : lastR_;
            }
        }
    }

    // 共有メモリを開く係。音の処理の外の小さなスレッドで、0.5 秒ごとに試す。
    // 書く側の鼓動が約 2 秒途切れたら持っている分を手放して、入れ直した Unleashing を拾い直す
    void startOpener()
    {
        stopOpener();
        running_.store(true);
        opener_ = std::thread([this] {
            resolveSessionUser();
            DWORD lastError = 0;
            bool staleLogged = false;
            while (running_.load()) {
                if (shared_.load() == nullptr) {
                    DWORD error = 0;
                    const wchar_t* used = nullptr;
                    micrelay::SecurityCheck why = micrelay::SecurityCheck::kAccept;
                    if (openShared(error, used, why)) {
                        // 書き手が止まっている共有メモリはすぐ手放す。掴み続けると、次に起動したミキサーが作れない。
                        // 毎秒の記録も出さない（0.31・C18）
                        auto* opened = shared_.load();
                        if (opened != nullptr && GetTickCount64() > opened->beatMs.load(std::memory_order_relaxed) + kOpenerStaleMs)
                            retireShared();
                        else
                            logLine("shared memory opened: %ls", used);
                        lastError = 0;
                    } else if (why != micrelay::SecurityCheck::kAccept) {
                        logLine("shared memory rejected (reason %d)", static_cast<int>(why));
                    } else if (error != lastError) {
                        lastError = error;
                        logLine("shared memory not open yet (error %lu)", error);
                    }
                } else if (auto* s = shared_.load()) {
                    const uint64_t beat = s->beatMs.load(std::memory_order_relaxed);
                    if (GetTickCount64() > beat + kOpenerStaleMs) {
                        // 書き手が止まっている間は毎秒ここへ来るので、記録は 1 回にする（0.31・C18）
                        if (!staleLogged) {
                            staleLogged = true;
                            logLine("writer stale, dropping mapping to re-open");
                        }
                        retireShared();
                    } else {
                        staleLogged = false;
                    }
                }
                for (int i = 0; i < 10 && running_.load(); ++i)
                    Sleep(50);
            }
        });
    }

    void stopOpener()
    {
        running_.store(false);
        if (opener_.joinable())
            opener_.join();
    }

    // 今使っている人（コンソールのセッションのユーザー）の SID を 1 回だけ割り出して覚える
    void resolveSessionUser()
    {
        if (sessionUserTried_)
            return;
        sessionUserTried_ = true;
        const DWORD session = WTSGetActiveConsoleSessionId();
        LPWSTR user = nullptr, domain = nullptr;
        DWORD userLen = 0, domainLen = 0;
        if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSUserName, &user, &userLen) || user == nullptr || user[0] == 0) {
            if (user != nullptr)
                WTSFreeMemory(user);
            logLine("session user: not resolved (owner check relaxed, integrity still enforced)");
            return;
        }
        WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session, WTSDomainName, &domain, &domainLen);
        wchar_t account[512];
        swprintf_s(account, L"%s\\%s", domain != nullptr && domain[0] != 0 ? domain : L".", user);
        BYTE sid[SECURITY_MAX_SID_SIZE];
        DWORD sidLen = sizeof(sid);
        wchar_t refDomain[512];
        DWORD refLen = 512;
        SID_NAME_USE use;
        if (LookupAccountNameW(nullptr, account, sid, &sidLen, refDomain, &refLen, &use)) {
            sessionUserSid_ = LocalAlloc(LPTR, sidLen);
            if (sessionUserSid_ != nullptr) {
                CopySid(sidLen, sessionUserSid_, sid);
                sessionUserResolved_ = true;
                logLine("session user resolved: %ls", account);
            }
        } else {
            logLine("session user: lookup failed (owner check relaxed, integrity still enforced)");
        }
        WTSFreeMemory(user);
        if (domain != nullptr)
            WTSFreeMemory(domain);
    }

    void freeSessionUser()
    {
        if (sessionUserSid_ != nullptr) {
            LocalFree(sessionUserSid_);
            sessionUserSid_ = nullptr;
        }
    }

    // Session\<番号>\ → カーネルの名前（\Sessions\<番号>\BaseNamedObjects\...）の順に試す。Global\ は試さない（仕様書 8.5）
    bool openShared(DWORD& error, const wchar_t*& used, micrelay::SecurityCheck& why)
    {
        static thread_local wchar_t names[2][192];
        const DWORD session = WTSGetActiveConsoleSessionId();
        swprintf_s(names[0], L"Session\\%lu\\%s", session, micrelay::kMappingName);
        swprintf_s(names[1], L"\\Sessions\\%lu\\BaseNamedObjects\\%s", session, micrelay::kMappingName);
        for (int i = 0; i < 2; ++i) {
            HANDLE h = (i == 0) ? OpenFileMappingW(FILE_MAP_READ | READ_CONTROL, FALSE, names[i]) : openSection(names[i], error);
            if (h == nullptr) {
                if (i == 0)
                    error = GetLastError();
                continue;
            }
            // 持ち主と完全性を確かめる（仕様書 8.5）。だめなら開かない
            const micrelay::SecurityCheck check = micrelay::verifyMappingSecurity(h, sessionUserSid_, sessionUserResolved_);
            if (check != micrelay::SecurityCheck::kAccept) {
                why = check;
                CloseHandle(h);
                continue;
            }
            // ちょうど sizeof(Shared) だけ読み取りで写す。領域が小さければ写せない = ないものとして扱う（仕様書 8.5）
            void* view = MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(micrelay::Shared));
            if (view == nullptr) {
                error = GetLastError();
                CloseHandle(h);
                continue;
            }
            // 全部が確保済みでなければ使わない。予約だけの領域を読むと、この Windows の音のプロセスごと落ちる（最終チェック 1 回目の D1）
            if (!unleashing_shared::viewIsCommitted(view, sizeof(micrelay::Shared))) {
                error = ERROR_INVALID_DATA;
                UnmapViewOfFile(view);
                CloseHandle(h);
                continue;
            }
            mapping_ = h;
            shared_.store(static_cast<micrelay::Shared*>(view), std::memory_order_release);
            used = names[i];
            return true;
        }
        return false;
    }

    static HANDLE openSection(const wchar_t* path, DWORD& error)
    {
        using OpenSection = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
        static const auto open = reinterpret_cast<OpenSection>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtOpenSection"));
        if (open == nullptr)
            return nullptr;
        UNICODE_STRING name;
        name.Buffer = const_cast<wchar_t*>(path);
        name.Length = static_cast<USHORT>(wcslen(path) * sizeof(wchar_t));
        name.MaximumLength = static_cast<USHORT>(name.Length + sizeof(wchar_t));
        OBJECT_ATTRIBUTES attributes = {sizeof(attributes), nullptr, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr};
        HANDLE h = nullptr;
        const NTSTATUS status = open(&h, SECTION_MAP_READ | READ_CONTROL, &attributes);
        if (status < 0) {
            error = static_cast<DWORD>(status);
            return nullptr;
        }
        return h;
    }

    // 開いている分を手放す。音の処理が触らなくなるのを待ってから外す（RT は印をなくした後は読まない）
    // 音の処理が手元の view を使い終わるまで待つ。先に shared_ を空にしているので、新しく使い始めることはない
    void waitForAudioThread() const
    {
        while (rtUsing_.load(std::memory_order_seq_cst) != 0)
            Sleep(1);
    }

    void retireShared()
    {
        auto* view = shared_.exchange(nullptr, std::memory_order_seq_cst);
        HANDLE h = mapping_;
        mapping_ = nullptr;
        if (view != nullptr) {
            waitForAudioThread();
            UnmapViewOfFile(view);
        }
        if (h != nullptr)
            CloseHandle(h);
    }

    void closeShared()
    {
        if (auto* s = shared_.exchange(nullptr, std::memory_order_seq_cst)) {
            waitForAudioThread();
            UnmapViewOfFile(s);
        }
        if (mapping_ != nullptr) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
        }
    }

    static constexpr uint64_t kOpenerStaleMs = 2000;   // この時間だけ鼓動がなければ、持っている分を手放す
    std::atomic<int> rtUsing_{0};                       // 音の処理が共有メモリを読んでいる最中の数

    std::atomic<long> refs_{1};
    bool initialized_ = false;
    bool locked_ = false;
    UINT32 channels_ = 1;
    float rate_ = 48000.0f;
    bool floatOk_ = false;
    double readPos_ = -1.0;
    double lagAvg_ = 0.0;
    double stalledAt_ = -1.0;   // 読み切ったときの書いた位置。ここから進むまで静かにする
    float lastL_ = 0.0f, lastR_ = 0.0f;
    std::atomic<micrelay::Shared*> shared_{nullptr};
    HANDLE mapping_ = nullptr;
    std::atomic<bool> running_{false};
    std::thread opener_;
    bool sessionUserTried_ = false;
    bool sessionUserResolved_ = false;
    PSID sessionUserSid_ = nullptr;
    std::atomic<unsigned long long> substitutedBlocks_{0}, passedBlocks_{0};
    int slot_ = 0;
    const char* slotName() const { return slot_ >= 0 && slot_ < micrelay::kApoSlotCount ? micrelay::kSlotNames[slot_] : "?"; }
};

class Factory final : public IClassFactory {
public:
    explicit Factory(int slot) : slot_(slot) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (ppv == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override
    {
        static std::atomic<bool> loggedLoad{false};
        if (!loggedLoad.exchange(true)) {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            logLine("DLL loaded into %ls", exe);
        }
        if (ppv == nullptr)
            return E_POINTER;
        *ppv = nullptr;
        // 包まれるときに頼めるのは IUnknown だけ（COM の決まり）
        if (outer != nullptr && riid != __uuidof(IUnknown))
            return CLASS_E_NOAGGREGATION;
        auto* apo = new (std::nothrow) MicRelayApo(outer, slot_);
        if (apo == nullptr)
            return E_OUTOFMEMORY;
        if (outer != nullptr) {
            *ppv = apo->inner();   // 作ったときの 1 つを包む側へ渡す
            return S_OK;
        }
        const HRESULT hr = apo->inner()->QueryInterface(riid, ppv);
        apo->inner()->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override
    {
        if (lock)
            ++g_locks;
        else
            --g_locks;
        return S_OK;
    }

private:
    int slot_;
};

Factory g_factories[micrelay::kApoSlotCount] = {Factory(0), Factory(1), Factory(2), Factory(3), Factory(4)};

}   // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    // ここではファイルに触らない。ローダーのロックの中で触ると audiodg が止まるおそれがある。記録は最初に使われたときに書く（0.31・D7）
    // 静的な C ランタイムはスレッドの通知を使うので DisableThreadLibraryCalls は呼ばない（0.31）
    if (reason == DLL_PROCESS_ATTACH)
        g_module = instance;
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    for (int i = 0; i < micrelay::kApoSlotCount; ++i)
        if (clsid == micrelay::kApoClsids[i])
            return g_factories[i].QueryInterface(riid, ppv);
    return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllCanUnloadNow()
{
    return g_objects.load() == 0 && g_locks.load() == 0 ? S_OK : S_FALSE;
}
