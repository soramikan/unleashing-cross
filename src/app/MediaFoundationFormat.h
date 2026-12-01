// m4a と aac を Windows の Media Foundation で読む（仕様書 2.41）。JUCE には Windows で AAC を読む部品がない。
// Media Foundation のない Windows（N エディションで Media Feature Pack なし）でも起動できるように、DLL は使うときに読み込む。
// ジュークボックスもポン出しも頭から順に読むので、順に読むのを速くして、途中から読むときだけ位置を合わせ直す。
#pragma once

#include <JuceHeader.h>

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#pragma comment(lib, "mfuuid.lib")   // GUID だけの静的なライブラリ。DLL には結びつかない

namespace unleashing {

class MediaFoundationApi final {
public:
    using CreateMediaType = HRESULT(WINAPI*)(IMFMediaType**);
    using CreateSourceReaderFromURL = HRESULT(WINAPI*)(LPCWSTR, IMFAttributes*, IMFSourceReader**);

    static const MediaFoundationApi& get()
    {
        static const MediaFoundationApi api;
        return api;
    }

    bool ok() const { return ok_; }

    CreateMediaType createMediaType = nullptr;
    CreateSourceReaderFromURL createSourceReaderFromURL = nullptr;

private:
    MediaFoundationApi()
    {
        // BGM とポン出しのスレッドは COM を初期化しない。どのスレッドから使っても MTA に入るようにする（Windows 8 以降）
        if (HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            using Increment = HRESULT(WINAPI*)(void**);
            if (auto increment = reinterpret_cast<Increment>(GetProcAddress(combase, "CoIncrementMTAUsage"))) {
                void* cookie = nullptr;
                increment(&cookie);   // プロセスが終わるまで戻さない
            }
        }
        HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE readwrite = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (plat == nullptr || readwrite == nullptr)
            return;
        using Startup = HRESULT(WINAPI*)(ULONG, DWORD);
        const auto startup = reinterpret_cast<Startup>(GetProcAddress(plat, "MFStartup"));
        createMediaType = reinterpret_cast<CreateMediaType>(GetProcAddress(plat, "MFCreateMediaType"));
        createSourceReaderFromURL = reinterpret_cast<CreateSourceReaderFromURL>(GetProcAddress(readwrite, "MFCreateSourceReaderFromURL"));
        // MFShutdown は呼ばない。読む部品はプロセスの最後まで使える
        ok_ = startup != nullptr && createMediaType != nullptr && createSourceReaderFromURL != nullptr && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE));
    }

    bool ok_ = false;
};

class MediaFoundationReader final : public juce::AudioFormatReader {
public:
    // 開けなければ空。開けたら stream は読む部品が持つ（ファイルは Media Foundation が自分で開く）
    static std::unique_ptr<MediaFoundationReader> open(const juce::File& file, juce::InputStream* stream)
    {
        const auto& api = MediaFoundationApi::get();
        if (!api.ok())
            return nullptr;
        Microsoft::WRL::ComPtr<IMFSourceReader> source;
        if (FAILED(api.createSourceReaderFromURL(file.getFullPathName().toWideCharPointer(), nullptr, source.GetAddressOf())))
            return nullptr;
        source->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        if (FAILED(source->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE)))
            return nullptr;
        // 32 bit の実数で受け取る。チャンネルとレートはファイルのまま
        Microsoft::WRL::ComPtr<IMFMediaType> wanted;
        if (FAILED(api.createMediaType(wanted.GetAddressOf())))
            return nullptr;
        wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        if (FAILED(source->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, wanted.Get())))
            return nullptr;
        Microsoft::WRL::ComPtr<IMFMediaType> actual;
        if (FAILED(source->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), actual.GetAddressOf())))
            return nullptr;
        UINT32 channels = 0, rate = 0;
        GUID subtype{};
        actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        actual->GetGUID(MF_MT_SUBTYPE, &subtype);
        if (channels == 0 || channels > 8 || rate == 0 || subtype != MFAudioFormat_Float)
            return nullptr;

        // stream は開けたときだけ渡す。開けなかったときは呼んだ側が stream を片付ける
        std::unique_ptr<MediaFoundationReader> reader(new MediaFoundationReader(std::move(source), static_cast<int>(channels), static_cast<double>(rate)));
        if (!reader->settleFormat() || !reader->findLength())
            return nullptr;
        reader->input = stream;
        // ADTS の aac には目次がなく、Media Foundation の時刻での位置合わせがずれる。頭から数えて合わせる
        reader->countFromStart_ = file.hasFileExtension("aac");
        // mp3 の長さは見積もりのことがある（目次のない可変ビットレート）。読みながら本当の長さに合わせる（仕様書 2.76）。
        // m4a と aac は入れ物の長さが正しいので、0.32 と同じく変えない（2 回目の検査 7）
        reader->adjustLength_ = file.hasFileExtension("mp3");
        return reader;
    }

    bool readSamples(int* const* destChannels, int numDestChannels, int startOffsetInDestBuffer, juce::int64 startSampleInFile, int numSamples) override
    {
        if (startSampleInFile != nextFrame_)
            seek(startSampleInFile);
        int done = 0;
        while (done < numSamples) {
            if (zeros_ > 0) {
                // 位置を合わせたら、欲しい位置より後から始まった。足りない分は無音
                const int take = static_cast<int>(std::min<juce::int64>(zeros_, numSamples - done));
                fill(destChannels, numDestChannels, startOffsetInDestBuffer + done, take, nullptr);
                zeros_ -= take;
                done += take;
                nextFrame_ += take;
                continue;
            }
            if (bufPos_ >= bufFrames_) {
                if (!decode()) {
                    shrinkAtEnd();
                    break;
                }
                growTo(nextFrame_ + bufFrames_);
            }
            const int take = std::min(numSamples - done, bufFrames_ - bufPos_);
            fill(destChannels, numDestChannels, startOffsetInDestBuffer + done, take, buf_.data() + static_cast<size_t>(bufPos_) * static_cast<size_t>(numChannels));
            bufPos_ += take;
            done += take;
            nextFrame_ += take;
        }
        // 見積もりの長さまで読み終えたら、もう 1 塊だけ先を読む。続きがあれば長さが延び、なければ終わりが分かる。
        // 読む側は長さまでしか頼まないので、先を読まないと見積もりの所で止まった（2 回目の検査 1）
        if (adjustLength_ && lengthKnown_ && !ended_ && done == numSamples && zeros_ == 0 && bufPos_ >= bufFrames_ && nextFrame_ >= lengthInSamples) {
            if (decode())
                growTo(nextFrame_ + bufFrames_);
            else
                shrinkAtEnd();
        }
        // 終わりより先は無音（長さが少し違うファイルがある）
        if (done < numSamples) {
            fill(destChannels, numDestChannels, startOffsetInDestBuffer + done, numSamples - done, nullptr);
            nextFrame_ += numSamples - done;
        }
        // 途中で読めなくなった（USB を抜いたなど）ときは、終わりと分けて知らせる。BGM は次の曲へ進む（仕様書 2.76）
        return !failed_;
    }

private:
    MediaFoundationReader(Microsoft::WRL::ComPtr<IMFSourceReader> source, int channels, double rate)
        : juce::AudioFormatReader(nullptr, "Media Foundation"), source_(std::move(source))
    {
        sampleRate = rate;
        numChannels = static_cast<unsigned int>(channels);
        bitsPerSample = 32;
        usesFloatingPointData = true;
    }

    // HE-AAC などは読み始めると本当の形式が分かる。最初の塊まで読んでから形式を決める（0.31・D3）
    bool settleFormat()
    {
        settling_ = true;
        const bool decoded = decode();
        settling_ = false;
        return decoded && rewind();
    }

    // 形式が変わったと言われたとき。読み始めなら合わせる。途中で変わる曲は違う高さで流さずに終える
    bool followFormat()
    {
        Microsoft::WRL::ComPtr<IMFMediaType> now;
        if (FAILED(source_->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), now.GetAddressOf())))
            return false;
        UINT32 channels = 0, rate = 0;
        now->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        now->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        if (channels == 0 || channels > 8 || rate == 0)
            return false;
        if (settling_) {
            numChannels = channels;
            sampleRate = static_cast<double>(rate);
            return true;
        }
        return channels == numChannels && static_cast<double>(rate) == sampleRate;
    }

    // 長さはファイルの情報から読む。なければ（ADTS の aac など）一度最後まで読んで数える
    bool findLength()
    {
        PROPVARIANT value;
        PropVariantInit(&value);
        juce::int64 frames = 0;
        if (SUCCEEDED(source_->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &value)) && value.vt == VT_UI8)
            frames = static_cast<juce::int64>(std::llround(static_cast<double>(value.uhVal.QuadPart) * sampleRate / 1.0e7));
        PropVariantClear(&value);
        if (frames <= 0) {
            while (decode())
                frames += bufFrames_;
            if (!rewind())
                return false;
        }
        lengthInSamples = frames;
        lengthKnown_ = frames > 0;
        return frames > 0;
    }

    bool rewind()
    {
        PROPVARIANT position;
        PropVariantInit(&position);
        position.vt = VT_I8;
        position.hVal.QuadPart = 0;
        const HRESULT hr = source_->SetCurrentPosition(GUID_NULL, position);
        PropVariantClear(&position);
        bufFrames_ = bufPos_ = 0;
        zeros_ = 0;
        ended_ = FAILED(hr);
        failed_ = FAILED(hr);
        nextFrame_ = 0;
        bufStart_ = 0;
        return SUCCEEDED(hr);
    }

    // 少し前へ戻って読み進め、欲しいサンプルにぴったり合わせる
    void seek(juce::int64 frame)
    {
        if (countFromStart_) {
            if (frame < nextFrame_ && !rewind())
                return;
            juce::int64 skip = frame - nextFrame_;
            while (skip > 0) {
                if (bufPos_ >= bufFrames_ && !decode())
                    break;
                const int take = static_cast<int>(std::min<juce::int64>(skip, bufFrames_ - bufPos_));
                bufPos_ += take;
                skip -= take;
            }
            nextFrame_ = frame;
            zeros_ = 0;
            return;
        }
        // 今の塊の中なら読み直さない
        if (frame >= bufStart_ && frame < bufStart_ + bufFrames_ && !timestampsUnknown_) {
            bufPos_ = static_cast<int>(frame - bufStart_);
            nextFrame_ = frame;
            zeros_ = 0;
            return;
        }
        const double preroll = 0.2 * sampleRate;
        const juce::int64 from = std::max<juce::int64>(0, frame - static_cast<juce::int64>(preroll));
        PROPVARIANT position;
        PropVariantInit(&position);
        position.vt = VT_I8;
        position.hVal.QuadPart = static_cast<LONGLONG>(std::llround(static_cast<double>(from) * 1.0e7 / sampleRate));
        const HRESULT moved = source_->SetCurrentPosition(GUID_NULL, position);
        PropVariantClear(&position);
        bufFrames_ = bufPos_ = 0;
        zeros_ = 0;
        ended_ = FAILED(moved);
        failed_ = FAILED(moved);
        nextFrame_ = frame;
        bufStart_ = from;   // 前の塊の位置を残さない（2 回目の検査 2）
        while (decode()) {
            if (bufStart_ + bufFrames_ <= frame)
                continue;   // まだ前
            if (bufStart_ > frame) {
                zeros_ = bufStart_ - frame;
                bufPos_ = 0;
            } else {
                bufPos_ = static_cast<int>(frame - bufStart_);
            }
            return;
        }
    }

    // 読めなくなった印を付ける。終わりの近く（0.5 秒以内）なら、最後が欠けたファイル（ダウンロードが途中で切れたものなど）として
    // 今までどおり終わりとみなす。そこまでは流せていたので「読めませんでした」にしない
    void markFailed()
    {
        // 位置合わせの直後は前の塊の値が残っているので、渡した所（nextFrame_）も見る（2 回目の検査 2）
        const juce::int64 reached = std::max(nextFrame_, bufFrames_ > 0 ? bufStart_ + bufFrames_ : juce::int64(0));
        // 0.5 秒より短い音は、長さの 4 分の 1 までを終わりの近くとみなす（2 回目の検査 5）
        const juce::int64 tolerance = std::min<juce::int64>(static_cast<juce::int64>(sampleRate * 0.5), lengthInSamples / 4);
        if (lengthInSamples <= 0 || reached <= 0 || reached < lengthInSamples - tolerance)
            failed_ = true;
    }

    // 長さを延ばす（mp3 だけ・仕様書 2.76）。数えた位置で決める。Media Foundation の時刻は数えた位置より先を指すことがあり、頼れない
    void growTo(juce::int64 end)
    {
        if (adjustLength_ && lengthKnown_ && end > lengthInSamples)
            lengthInSamples = end;
    }

    // 本当の終わりに着いた。見積もりの長さより手前なら縮める。先の無音を曲の一部にしない（mp3 だけ・仕様書 2.76）。
    // 何も読めないまま終わったら、0 まで縮めずに読めないとする。長さ 0 の曲で BGM のスレッドが空回りする（2 回目の検査 2）
    void shrinkAtEnd()
    {
        if (!adjustLength_ || !lengthKnown_ || failed_)
            return;
        if (nextFrame_ <= 0)
            failed_ = true;
        else if (nextFrame_ < lengthInSamples)
            lengthInSamples = nextFrame_;
    }

    // 次の塊を buf_ へ読む。終わりなら false
    bool decode()
    {
        while (!ended_) {
            DWORD stream = 0, flags = 0;
            LONGLONG timestamp = 0;
            Microsoft::WRL::ComPtr<IMFSample> sample;
            if (FAILED(source_->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &stream, &flags, &timestamp, sample.GetAddressOf()))) {
                ended_ = true;
                markFailed();   // 終わりではなく読めなくなった（仕様書 2.76）
                break;
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
                ended_ = true;
            if ((flags & MF_SOURCE_READERF_ERROR) != 0) {
                ended_ = true;
                markFailed();
                break;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0 && !followFormat()) {
                ended_ = true;
                break;
            }
            if (sample == nullptr)
                continue;
            Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
            if (FAILED(sample->ConvertToContiguousBuffer(buffer.GetAddressOf())))
                continue;
            BYTE* data = nullptr;
            DWORD bytes = 0;
            if (FAILED(buffer->Lock(&data, nullptr, &bytes)))
                continue;
            const int frames = static_cast<int>(bytes / (sizeof(float) * numChannels));
            buf_.resize(static_cast<size_t>(frames) * numChannels);
            if (frames > 0)
                std::memcpy(buf_.data(), data, static_cast<size_t>(frames) * numChannels * sizeof(float));
            buffer->Unlock();
            if (frames <= 0)
                continue;
            // 塊の位置は Media Foundation の時刻から決める。時刻がなければ前の続き
            const juce::int64 continued = bufStart_ + bufFrames_;
            LONGLONG stamped = 0;
            if (SUCCEEDED(sample->GetSampleTime(&stamped)))
                bufStart_ = static_cast<juce::int64>(std::llround(static_cast<double>(stamped) * sampleRate / 1.0e7));
            else {
                bufStart_ = continued;
                timestampsUnknown_ = true;
            }
            // 時刻の丸めで 1 サンプルずれても、続きならつなげる
            if (std::abs(bufStart_ - continued) <= 1 && bufFrames_ > 0)
                bufStart_ = continued;
            bufFrames_ = frames;
            bufPos_ = 0;
            return true;
        }
        bufFrames_ = bufPos_ = 0;
        return false;
    }

    // チャンネルを分けて書く。src が空なら無音。ファイルより多いチャンネルは無音
    void fill(int* const* destChannels, int numDestChannels, int offset, int frames, const float* src) const
    {
        const int channels = static_cast<int>(numChannels);
        for (int ch = 0; ch < numDestChannels; ++ch) {
            auto* dest = reinterpret_cast<float*>(destChannels[ch]);
            if (dest == nullptr)
                continue;
            dest += offset;
            if (src == nullptr || ch >= channels) {
                std::fill(dest, dest + frames, 0.0f);
                continue;
            }
            for (int i = 0; i < frames; ++i)
                dest[i] = src[static_cast<size_t>(i) * static_cast<size_t>(channels) + static_cast<size_t>(ch)];
        }
    }

    Microsoft::WRL::ComPtr<IMFSourceReader> source_;
    bool settling_ = false;
    std::vector<float> buf_;
    int bufFrames_ = 0, bufPos_ = 0;
    juce::int64 bufStart_ = 0;    // buf_ の頭のサンプルの位置
    juce::int64 nextFrame_ = 0;   // 次に渡すサンプルの位置
    juce::int64 zeros_ = 0;       // 先に渡す無音の数
    bool ended_ = false;
    bool failed_ = false;   // 途中で読めなくなった。終わりとは違う（仕様書 2.76）
    // lengthInSamples を決めた後か。決めた後は、読みながら本当の長さに合わせて延ばしたり縮めたりする（仕様書 2.76）。
    // 読む側は 1 つのスレッドなので、読み終わるごとに lengthInSamples を見直せばよい
    bool lengthKnown_ = false;
    bool adjustLength_ = false;   // 長さを読みながら合わせる（mp3 だけ）
    bool timestampsUnknown_ = false;
    bool countFromStart_ = false;   // 位置を頭から数えて合わせる（ADTS）
};

class MediaFoundationAudioFormat final : public juce::AudioFormat {
public:
    // mp3 も先にこちらで読む（仕様書 2.76）。JUCE の mp3 の読み手は 24 kHz 以下と目次のない可変ビットレートで長さを長く見積もり、
    // 見積もった長さまで読めずに「読めませんでした」になった。こちらで開けなければ、次に登録した JUCE の読み手が読む
    MediaFoundationAudioFormat() : juce::AudioFormat(juce::String("Media Foundation"), juce::StringArray{".m4a", ".aac", ".mp3"}) {}

    // m4a と aac を読める Windows か（N エディションで Media Feature Pack がないと読めない）
    static bool available() { return MediaFoundationApi::get().ok(); }
    // この部品でしか読めない形か。mp3 は JUCE でも読めるので入れない
    static bool handles(const juce::File& file) { return file.hasFileExtension("m4a;aac"); }

    juce::Array<int> getPossibleSampleRates() override { return {}; }
    juce::Array<int> getPossibleBitDepths() override { return {}; }
    bool canDoStereo() override { return true; }
    bool canDoMono() override { return true; }
    bool isCompressed() override { return true; }

    juce::AudioFormatReader* createReaderFor(juce::InputStream* sourceStream, bool deleteStreamIfOpeningFails) override
    {
        std::unique_ptr<MediaFoundationReader> reader;
        if (auto* file = dynamic_cast<juce::FileInputStream*>(sourceStream))
            reader = MediaFoundationReader::open(file->getFile(), sourceStream);
        if (reader != nullptr)
            return reader.release();
        if (deleteStreamIfOpeningFails)
            delete sourceStream;
        return nullptr;
    }

    std::unique_ptr<juce::AudioFormatWriter> createWriterFor(std::unique_ptr<juce::OutputStream>&, const juce::AudioFormatWriterOptions&) override { return nullptr; }
};

} // namespace unleashing
