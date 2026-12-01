// 「Windows のマイクとして送る」（仕様書 8.5）の書く側。音のスレッドが別の出力の音を受け取り、
// 録音デバイスのレートへ変換して共有メモリへ書く。部品（APO）は Windows の音のサービスの中でこれを読み、録音デバイスの音と入れ替える。
// 共有メモリは本人とシステムだけが書けて、音のサービス（LOCAL SERVICE）は読むだけにする（8.5 の安全の決まり）
#pragma once

#include <JuceHeader.h>

#include <sddl.h>

#include <atomic>
#include <cmath>
#include <vector>

#include "../micrelay/MicRelayShared.h"

namespace unleashing {

// 決まった比でレートを変える。帯域を守る窓付き sinc で、下げるときは折り返さないように帯域を狭める
class FixedResampler {
public:
    static constexpr int kZeroCrossings = 16;
    static constexpr int kPhases = 512;

    // 画面のスレッドから。maxBlock は 1 回に入れる最大のフレーム数
    void prepare(double inRate, double outRate, int maxBlock)
    {
        ratio_ = inRate / outRate;
        through_ = std::abs(ratio_ - 1.0) < 1e-9;
        const double cutoff = std::min(1.0, outRate / inRate) * (through_ ? 1.0 : 0.92);
        half_ = static_cast<int>(std::ceil(kZeroCrossings / cutoff));
        table_.assign(static_cast<size_t>(half_ * kPhases + 2), 0.0f);
        for (size_t j = 0; j < table_.size(); ++j) {
            const double x = static_cast<double>(j) / kPhases;
            const double t = x * cutoff;
            const double sinc = t == 0.0 ? 1.0 : std::sin(juce::MathConstants<double>::pi * t) / (juce::MathConstants<double>::pi * t);
            const double w = x >= half_ ? 0.0 : 0.42 + 0.5 * std::cos(juce::MathConstants<double>::pi * x / half_) + 0.08 * std::cos(2.0 * juce::MathConstants<double>::pi * x / half_);
            table_[j] = static_cast<float>(cutoff * sinc * w);
        }
        const size_t capacity = static_cast<size_t>(maxBlock + 4 * half_ + 8);
        historyL_.assign(capacity, 0.0f);
        historyR_.assign(capacity, 0.0f);
        filled_ = static_cast<size_t>(half_);   // 最初は無音を半分ぶん持つ
        position_ = static_cast<double>(half_);
    }

    double ratio() const { return ratio_; }

    // 音のスレッドから。n フレームを入れて、出た分を sink(left, right) へ 1 フレームずつ渡す
    template <typename Sink>
    void process(const float* left, const float* right, int n, Sink&& sink)
    {
        if (through_) {
            for (int i = 0; i < n; ++i)
                sink(left[i], right[i]);
            return;
        }
        if (filled_ + static_cast<size_t>(n) > historyL_.size())
            n = static_cast<int>(historyL_.size() - filled_);   // 準備より大きなブロックは来ない作り。来たら残りを捨てる
        std::copy_n(left, n, historyL_.begin() + static_cast<long long>(filled_));
        std::copy_n(right, n, historyR_.begin() + static_cast<long long>(filled_));
        filled_ += static_cast<size_t>(n);
        while (position_ + half_ < static_cast<double>(filled_)) {
            const int base = static_cast<int>(std::floor(position_));
            const double frac = position_ - base;
            float l = 0.0f, r = 0.0f;
            for (int k = -half_ + 1; k <= half_; ++k) {
                const double d = std::abs(frac - k) * kPhases;
                const auto j = static_cast<size_t>(d);
                if (j + 1 >= table_.size())
                    continue;
                const float f = static_cast<float>(d - static_cast<double>(j));
                const float h = table_[j] + (table_[j + 1] - table_[j]) * f;
                const auto at = static_cast<size_t>(base + k);
                l += historyL_[at] * h;
                r += historyR_[at] * h;
            }
            sink(l, r);
            position_ += ratio_;
        }
        // 使い終わった古い分を詰める
        const int keepFrom = static_cast<int>(std::floor(position_)) - half_;
        if (keepFrom > 0) {
            const auto shift = static_cast<size_t>(keepFrom);
            std::move(historyL_.begin() + static_cast<long long>(shift), historyL_.begin() + static_cast<long long>(filled_), historyL_.begin());
            std::move(historyR_.begin() + static_cast<long long>(shift), historyR_.begin() + static_cast<long long>(filled_), historyR_.begin());
            filled_ -= shift;
            position_ -= static_cast<double>(shift);
        }
    }

private:
    double ratio_ = 1.0;
    bool through_ = true;
    int half_ = 16;
    std::vector<float> table_;
    std::vector<float> historyL_, historyR_;
    size_t filled_ = 0;
    double position_ = 0.0;
};

class MicRelayWriter {
public:
    ~MicRelayWriter() { close(); }

    // 画面のスレッドから。共有メモリを作る。同じ名前がもうあれば（ほかのアプリが作った）使わない
    bool open()
    {
        if (shared_ != nullptr)
            return true;
        juce::String sddl = "D:P(A;;GA;;;SY)(A;;GR;;;LS)";
        if (const auto user = currentUserSid(); user.isNotEmpty())
            sddl = "D:P(A;;GA;;;" + user + ")(A;;GA;;;SY)(A;;GR;;;LS)";
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.toWideCharPointer(), SDDL_REVISION_1, &sd, nullptr))
            return false;
        SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
        const std::wstring name = std::wstring(L"Local\\") + micrelay::kMappingName;
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(micrelay::Shared), name.c_str());
        const DWORD error = GetLastError();
        LocalFree(sd);
        if (mapping_ == nullptr)
            return false;
        if (error == ERROR_ALREADY_EXISTS) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            alreadyUsed_ = true;
            return false;
        }
        shared_ = static_cast<micrelay::Shared*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(micrelay::Shared)));
        if (shared_ == nullptr) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
            return false;
        }
        shared_->channels = micrelay::kChannels;
        shared_->version = micrelay::kVersion;
        shared_->sampleRate = 48000;
        shared_->active.store(0);
        shared_->writePos.store(0);
        shared_->beatMs.store(0);
        shared_->magic = micrelay::kMagic;
        return true;
    }

    void close()
    {
        ready_.store(false, std::memory_order_seq_cst);
        waitForAudio();
        if (shared_ != nullptr) {
            shared_->active.store(0);
            UnmapViewOfFile(shared_);
            shared_ = nullptr;
        }
        if (mapping_ != nullptr) {
            CloseHandle(mapping_);
            mapping_ = nullptr;
        }
    }

    bool isOpen() const { return shared_ != nullptr; }
    bool nameAlreadyUsed() const { return alreadyUsed_; }

    // 今の形で書いているか。同じなら作り直さない。列を足すたびに作り直すと書かれないブロックが出てプチッと鳴った（0.31 の検査）
    bool writingAs(double inputRate, int deviceRate, int block) const
    {
        return shared_ != nullptr && ready_.load(std::memory_order_seq_cst) && inputRate_ == inputRate && writeRate_ == static_cast<uint32_t>(deviceRate) && block_ == block;
    }

    // 画面のスレッドから。書くレート（録音デバイスのレート）を決めて書き始める。0 なら止める
    void configure(double inputRate, int deviceRate, int maxBlock, int block = 0)
    {
        ready_.store(false, std::memory_order_seq_cst);
        inputRate_ = inputRate;
        block_ = block;
        waitForAudio();
        if (shared_ == nullptr || deviceRate < static_cast<int>(micrelay::kMinRate) || deviceRate > static_cast<int>(micrelay::kMaxRate) || inputRate <= 0.0) {
            if (shared_ != nullptr)
                shared_->active.store(0);
            return;
        }
        resampler_.prepare(inputRate, static_cast<double>(deviceRate), maxBlock);
        writeRate_ = static_cast<uint32_t>(deviceRate);
        shared_->sampleRate = writeRate_;
        shared_->blockFrames.store(static_cast<uint32_t>(std::ceil(block * static_cast<double>(deviceRate) / inputRate)));
        configured_ = true;
        ready_.store(true, std::memory_order_seq_cst);
    }

    // 画面のスレッドから。書くのを止める（部品は元の録音デバイスの音を通す）
    void stop()
    {
        ready_.store(false, std::memory_order_seq_cst);
        waitForAudio();
        if (shared_ != nullptr)
            shared_->active.store(0);
    }

    // 音のスレッドから
    void write(const float* left, const float* right, int n)
    {
        inUse_.store(true, std::memory_order_seq_cst);
        if (ready_.load(std::memory_order_seq_cst) && shared_ != nullptr) {
            auto* s = shared_;
            // 見出しが書き換えられていたら直す。同じ名前を使う別のプログラム（2026-11-07 は部品の試験）が壊すと、
            // 部品は形が違うとみなして元の音を通し続ける。開き直すまで戻らなかった（仕様書 2.33）
            if (s->magic != micrelay::kMagic || s->version != micrelay::kVersion || s->channels != micrelay::kChannels || s->sampleRate != writeRate_) {
                s->channels = micrelay::kChannels;
                s->version = micrelay::kVersion;
                s->sampleRate = writeRate_;
                s->magic = micrelay::kMagic;
                repairs_.fetch_add(1, std::memory_order_relaxed);
            }
            uint64_t pos = s->writePos.load(std::memory_order_relaxed);
            resampler_.process(left, right, n, [&](float l, float r) {
                float* frame = s->data + (pos & (micrelay::kCapacity - 1)) * micrelay::kChannels;
                frame[0] = l;
                frame[1] = r;
                ++pos;
            });
            s->writePos.store(pos, std::memory_order_release);
            s->beatMs.store(GetTickCount64(), std::memory_order_relaxed);
            s->active.store(1, std::memory_order_relaxed);
        }
        inUse_.store(false, std::memory_order_seq_cst);
    }

    // 試験で読む
    const micrelay::Shared* sharedForTest() const { return shared_; }
    micrelay::Shared* sharedForTestWritable() { return shared_; }
    uint32_t headerRepairs() const { return repairs_.load(); }

private:
    void waitForAudio() const
    {
        for (int i = 0; i < 200 && inUse_.load(std::memory_order_seq_cst); ++i)
            Sleep(1);
    }

    static juce::String currentUserSid()
    {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return {};
        juce::String result;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<BYTE> buffer(size);
        if (size > 0 && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
            LPWSTR text = nullptr;
            if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) {
                result = juce::String(text);
                LocalFree(text);
            }
        }
        CloseHandle(token);
        return result;
    }

    HANDLE mapping_ = nullptr;
    micrelay::Shared* shared_ = nullptr;
    FixedResampler resampler_;
    bool configured_ = false;
    bool alreadyUsed_ = false;
    std::atomic<bool> ready_{false};
    std::atomic<bool> inUse_{false};
    double inputRate_ = 0.0;
    int block_ = 0;
    uint32_t writeRate_ = 48000;            // 決めた書くレート。見出しを直すときに使う
    std::atomic<uint32_t> repairs_{0};      // 見出しを直した回数（試験で見る）
};

} // namespace unleashing
