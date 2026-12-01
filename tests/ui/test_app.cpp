// 本物の本体（AppCore）で、VST を調べて、一覧から足して、保存して切り替えるまでを通す。
// ASIO は開かない。実際のマウスは動かさず、部品へ直接イベントを渡す。VST の見本は引数で渡す（なければ飛ばす）。
#include "../work_temp.h"
#include <JuceHeader.h>

#include <cmath>
#include <cstdio>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "../../src/app/AppCore.h"
#include "../../src/app/ui/MainComponent.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#pragma comment(lib, "mfplat.lib")   // 試験のファイルを作るためだけ。本体は使うときに読み込む
#pragma comment(lib, "mfreadwrite.lib")

using namespace unleashing;
using namespace unleashing::ui;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("  %s %s %s\n", ok ? "ok  " : "FAIL", name.c_str(), detail.c_str());
    std::fflush(stdout);
    (ok ? g_pass : g_fail) += 1;
}

juce::MouseEvent event(juce::Component& c, juce::Point<int> at)
{
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at.toFloat(), {}, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, at.toFloat(), now, 1, false);
}

void click(juce::Component& c)
{
    const auto at = c.getLocalBounds().getCentre();
    c.mouseDown(event(c, at));
    c.mouseUp(event(c, at));
}

void run(int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil(ms); }

bool waitFor(const std::function<bool()>& done, int timeoutMs)
{
    for (int t = 0; t < timeoutMs; t += 50) {
        if (done())
            return true;
        run(50);
    }
    return done();
}

// --- BGM のファイルの読み込み（仕様書 5.7）---------------------------------------

void writeSound(juce::AudioFormat& format, const juce::File& file, double rate, int bits, int frames, int channels, const std::function<float(int channel, int index)>& value, int quality = 0)
{
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(channels).withBitsPerSample(bits).withQualityOptionIndex(quality));
    check(writer != nullptr, "試験の前提：" + file.getFileName().toStdString() + " を作る");
    if (writer == nullptr)
        return;
    juce::AudioBuffer<float> buffer(channels, frames);
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < frames; ++i)
            buffer.setSample(c, i, value(c, i));
    writer->writeFromAudioSampleBuffer(buffer, 0, frames);
}

// Windows の AAC のエンコーダーで m4a か aac（ADTS）を作る（仕様書 2.41 の試験）。128 kbps
bool writeAac(const juce::File& file, double rate, int channels, int frames, const std::function<float(int channel, int index)>& value)
{
    file.deleteFile();
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)))
        return false;
    bool ok = false;
    IMFAttributes* attributes = nullptr;
    IMFSinkWriter* writer = nullptr;
    IMFMediaType* outType = nullptr;
    IMFMediaType* inType = nullptr;
    const bool adts = file.hasFileExtension("aac");
    const UINT32 r = static_cast<UINT32>(rate);
    const UINT32 ch = static_cast<UINT32>(channels);
    if (SUCCEEDED(MFCreateAttributes(&attributes, 1))) {
        attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, adts ? MFTranscodeContainerType_ADTS : MFTranscodeContainerType_MPEG4);
        if (SUCCEEDED(MFCreateSinkWriterFromURL(file.getFullPathName().toWideCharPointer(), nullptr, attributes, &writer))
            && SUCCEEDED(MFCreateMediaType(&outType)) && SUCCEEDED(MFCreateMediaType(&inType))) {
            outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
            outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, r);
            outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
            outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
            inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, r);
            inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, ch);
            inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 2 * ch);
            inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 2 * ch * r);
            DWORD stream = 0;
            if (SUCCEEDED(writer->AddStream(outType, &stream)) && SUCCEEDED(writer->SetInputMediaType(stream, inType, nullptr)) && SUCCEEDED(writer->BeginWriting())) {
                ok = true;
                constexpr int kChunk = 1024;
                for (int from = 0; from < frames && ok; from += kChunk) {
                    const int n = std::min(kChunk, frames - from);
                    IMFMediaBuffer* buffer = nullptr;
                    IMFSample* sample = nullptr;
                    ok = SUCCEEDED(MFCreateMemoryBuffer(static_cast<DWORD>(n * channels * 2), &buffer)) && SUCCEEDED(MFCreateSample(&sample));
                    if (ok) {
                        BYTE* data = nullptr;
                        buffer->Lock(&data, nullptr, nullptr);
                        auto* pcm = reinterpret_cast<int16_t*>(data);
                        for (int i = 0; i < n; ++i)
                            for (int c = 0; c < channels; ++c)
                                pcm[i * channels + c] = static_cast<int16_t>(juce::jlimit(-32767.0f, 32767.0f, value(c, from + i) * 32767.0f));
                        buffer->Unlock();
                        buffer->SetCurrentLength(static_cast<DWORD>(n * channels * 2));
                        sample->AddBuffer(buffer);
                        sample->SetSampleTime(static_cast<LONGLONG>(from * 1.0e7 / rate));
                        sample->SetSampleDuration(static_cast<LONGLONG>(n * 1.0e7 / rate));
                        ok = SUCCEEDED(writer->WriteSample(stream, sample));
                    }
                    if (sample != nullptr)
                        sample->Release();
                    if (buffer != nullptr)
                        buffer->Release();
                }
                ok = SUCCEEDED(writer->Finalize()) && ok;
            }
        }
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{inType, outType, writer, attributes})
        if (u != nullptr)
            u->Release();
    check(ok && file.existsAsFile(), "試験の前提：" + file.getFileName().toStdString() + " を Windows の AAC で作る");
    return ok;
}

// 読み込みの側を待ちながら取り出す。最初に鳴るまでの無音は飛ばすので、結果の 0 番目が曲の頭になる
struct Pulled {
    std::vector<float> left, right;
    bool ok = true;
};

Pulled pullSound(BgmPlayer& player, int frames)
{
    Pulled out;
    out.left.assign(static_cast<size_t>(frames), 0.0f);
    out.right.assign(static_cast<size_t>(frames), 0.0f);
    int got = 0;
    int waited = 0;
    bool started = false;
    while (got < frames) {
        const int n = juce::jmin(256, frames - got);
        if (player.buffered() < n) {
            if (++waited > 5000) {
                out.ok = false;
                return out;
            }
            Sleep(1);
            continue;
        }
        float* l = out.left.data() + got;
        float* r = out.right.data() + got;
        player.pull(l, r, n, BgmPlayer::Playing);
        if (!started) {
            started = l[0] != 0.0f || r[0] != 0.0f;
            if (!started)
                continue;
        }
        got += n;
    }
    return out;
}

bool waitReader(BgmReader& reader, BgmReader::Status want)
{
    for (int i = 0; i < 3000; ++i) {
        if (reader.status() == want)
            return true;
        Sleep(1);
    }
    return false;
}

// 1 kHz の正弦波に合わせて、残りの大きさを dB で返す。frames から先を見る
double residualDb(const std::vector<float>& x, int from, double frequency, double rate)
{
    const double w = 2.0 * juce::MathConstants<double>::pi * frequency / rate;
    double s = 0.0, c = 0.0;
    const int n = static_cast<int>(x.size()) - from;
    for (int i = 0; i < n; ++i) {
        s += x[static_cast<size_t>(from + i)] * std::sin(w * i);
        c += x[static_cast<size_t>(from + i)] * std::cos(w * i);
    }
    s *= 2.0 / n;
    c *= 2.0 / n;
    double signal = 0.0, rest = 0.0;
    for (int i = 0; i < n; ++i) {
        const double fit = s * std::sin(w * i) + c * std::cos(w * i);
        const double v = x[static_cast<size_t>(from + i)];
        signal += fit * fit;
        rest += (v - fit) * (v - fit);
    }
    return 10.0 * std::log10((rest + 1e-30) / (signal + 1e-30));
}

// 欠けず、繰り返しの継ぎ目も 1 サンプルもずれない
void checkExact(juce::AudioFormat& format, const juce::File& folder, const char* name, int bits)
{
    constexpr int kLength = 12345;
    const auto left = [](int i) { return -0.4f + 0.8f * static_cast<float>(i % kLength) / static_cast<float>(kLength); };
    const auto file = folder.getChildFile(juce::String("exact-") + name);
    writeSound(format, file, 48000.0, bits, kLength, 2, [&](int c, int i) { return c == 0 ? left(i) : -0.5f * left(i); });
    BgmPlayer player;
    player.prepare(48000.0);
    BgmReader reader(player);
    reader.setOutputRate(48000.0);
    reader.load(file.getFullPathName());
    check(waitReader(reader, BgmReader::Status::Ready), juce::String(name).toStdString() + " を読める");
    const int fade = 14400;
    const auto got = pullSound(player, fade + kLength * 4);
    // 隣のサンプルとの差は 6.5e-5 なので、1 サンプルでもずれれば見つかる
    const float tolerance = bits > 16 ? 4e-6f : 5e-5f;
    int wrong = 0;
    for (int i = fade; i < static_cast<int>(got.left.size()); ++i)
        if (std::abs(got.left[static_cast<size_t>(i)] - left(i)) > tolerance || std::abs(got.right[static_cast<size_t>(i)] + 0.5f * left(i)) > tolerance)
            ++wrong;
    check(got.ok && wrong == 0, juce::String(name).toStdString() + " の繰り返しが 3 回の継ぎ目で 1 サンプルもずれない", std::to_string(wrong) + " か所");
    check(player.underruns() == 0, juce::String(name).toStdString() + " で読み遅れがない");
}

// レートの違うファイル。1 kHz が 1 kHz のまま、継ぎ目の音もなく届く
void checkRate(juce::AudioFormat& wav, const juce::File& folder, double fileRate, double outRate, double limitDb)
{
    const int frames = juce::roundToInt(fileRate);   // 1 秒ちょうどで 1000 周
    const auto file = folder.getChildFile("rate-" + juce::String(fileRate, 0) + ".wav");
    // float で計算すると位相の誤差で −77 dB になる
    writeSound(wav, file, fileRate, 24, frames, 2, [&](int, int i) { return static_cast<float>(0.5 * std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * i / fileRate)); });
    BgmPlayer player;
    player.prepare(outRate);
    BgmReader reader(player);
    reader.setOutputRate(outRate);
    reader.load(file.getFullPathName());
    const juce::String label = juce::String(fileRate / 1000.0, 1) + " kHz → " + juce::String(outRate / 1000.0, 1) + " kHz";
    check(waitReader(reader, BgmReader::Status::Ready), label.toStdString() + " を読める");
    const int total = juce::roundToInt(outRate * 3.5);
    const auto got = pullSound(player, total);
    const int from = juce::roundToInt(outRate * 0.5);
    const double db = residualDb(got.left, from, 1000.0, outRate);
    check(got.ok && db < limitDb, label.toStdString() + " で 1 kHz が崩れない（継ぎ目を 3 回含む）", std::to_string(db) + " dB");
    double peak = 0.0;
    for (int i = from; i < total; ++i)
        peak = std::max(peak, std::abs(static_cast<double>(got.left[static_cast<size_t>(i)])));
    check(std::abs(peak - 0.5) < 0.005, label.toStdString() + " で大きさが変わらない", std::to_string(peak));
}

// 形式の都合で波形が同じにならないもの。1 kHz の大きさと高さで確かめる
void checkLossy(BgmPlayer& player, BgmReader& reader, const juce::File& file, const char* name)
{
    reader.load(file.getFullPathName());
    check(waitReader(reader, BgmReader::Status::Ready), juce::String(name).toStdString() + " を読める");
    const auto got = pullSound(player, 48000 * 5);
    // 曲は 2 秒。継ぎ目を含まない最初の 0.5〜1.5 秒で大きさと高さを見る
    const int from = 24000;
    const int to = 72000;
    double sum = 0.0;
    int crossings = 0;
    for (int i = from; i < to; ++i) {
        sum += got.left[static_cast<size_t>(i)] * got.left[static_cast<size_t>(i)];
        if (got.left[static_cast<size_t>(i - 1)] < 0.0f && got.left[static_cast<size_t>(i)] >= 0.0f)
            ++crossings;
    }
    const double rms = std::sqrt(sum / (to - from));
    const double hz = crossings / ((to - from) / 48000.0);
    check(got.ok && std::abs(rms - 0.5 / std::sqrt(2.0)) < 0.04, juce::String(name).toStdString() + " の大きさが合う", std::to_string(rms));
    check(std::abs(hz - 1000.0) < 5.0, juce::String(name).toStdString() + " の高さが合う", std::to_string(hz) + " Hz");
    // 繰り返しの継ぎ目の無音の長さ。合否は付けずに記録する（仕様書 5.7）
    int longest = 0, run = 0;
    for (int i = to; i < static_cast<int>(got.left.size()); ++i) {
        run = std::abs(got.left[static_cast<size_t>(i)]) < 0.05f ? run + 1 : 0;
        longest = std::max(longest, run);
    }
    std::printf("  info %s の継ぎ目の無音 %.1f ms\n", name, longest * 1000.0 / 48000.0);
    check(longest < 48000 / 4, juce::String(name).toStdString() + " の繰り返しで長く止まらない", std::to_string(longest * 1000.0 / 48000.0) + " ms");
}

void testBgmFiles()
{
    std::puts("BGM のファイル（仕様書 5.7）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-bgm");
    folder.deleteRecursively();
    folder.createDirectory();
    juce::WavAudioFormat wav;
    juce::AiffAudioFormat aiff;
    juce::FlacAudioFormat flac;
    juce::OggVorbisAudioFormat ogg;
    juce::OpusAudioFormat opus;

    checkExact(wav, folder, "a.wav", 24);
    checkExact(flac, folder, "a.flac", 24);
    checkExact(aiff, folder, "a.aif", 24);
    checkExact(wav, folder, "b.wav", 16);

    checkRate(wav, folder, 44100.0, 48000.0, -90.0);
    checkRate(wav, folder, 96000.0, 48000.0, -90.0);
    checkRate(wav, folder, 48000.0, 44100.0, -90.0);
    checkRate(wav, folder, 44100.0, 96000.0, -90.0);
    checkRate(wav, folder, 192000.0, 44100.0, -90.0);

    {
        // モノは左右へ同じ音
        const auto file = folder.getChildFile("mono.wav");
        writeSound(wav, file, 48000.0, 24, 48000, 1, [](int, int i) { return 0.3f * static_cast<float>(i % 100) / 100.0f + 0.01f; });
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        reader.load(file.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Ready), "モノのファイルを読める");
        const auto got = pullSound(player, 30000);
        check(got.ok && got.left == got.right && got.left[20000] != 0.0f, "モノは左右へ同じ音を出す");
    }
    {
        // 3 チャンネル以上は先頭の 2 本
        const auto file = folder.getChildFile("three.wav");
        writeSound(wav, file, 48000.0, 24, 48000, 3, [](int c, int) { return c == 0 ? 0.1f : c == 1 ? 0.2f : 0.7f; });
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        reader.load(file.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Ready), "3 チャンネルのファイルを読める");
        const auto got = pullSound(player, 30000);
        check(got.ok && std::abs(got.left[20000] - 0.1f) < 1e-4f && std::abs(got.right[20000] - 0.2f) < 1e-4f, "3 チャンネル以上は先頭の 2 本を使う", std::to_string(got.left[20000]) + " / " + std::to_string(got.right[20000]));
    }
    {
        // 頭のレートだけが壊れた WAV。読めない曲にして、BGM の係を止めない（最終チェック 1 回目の C7・A1・D4）。
        // 重い 1e9 Hz は使わず、すぐに表の大きさが溢れる 40 億 Hz と、入れ物が大きくなりすぎる 300 Hz で見る
        const auto patchRate = [](const juce::File& f, juce::uint32 rate) {
            juce::MemoryBlock data;
            f.loadFileAsData(data);
            auto* p = static_cast<char*>(data.getData());
            for (size_t i = 12; i + 16 < data.getSize(); ++i)
                if (std::memcmp(p + i, "fmt ", 4) == 0) {
                    std::memcpy(p + i + 12, &rate, 4);   // fmt の中身の 4 バイト目からがレート
                    break;
                }
            f.replaceWithData(data.getData(), data.getSize());
        };
        const auto bad = folder.getChildFile("bad-rate.wav");
        const auto good = folder.getChildFile("good-after-bad.wav");
        writeSound(wav, good, 48000.0, 16, 48000, 2, [](int, int) { return 0.2f; });
        for (const juce::uint32 rate : {4000000000u, 300u}) {
            writeSound(wav, bad, 48000.0, 16, 4800, 2, [](int, int) { return 0.1f; });
            patchRate(bad, rate);
            BgmPlayer player;
            player.prepare(48000.0);
            BgmReader reader(player);
            reader.setOutputRate(48000.0);
            reader.load(bad.getFullPathName());
            check(waitReader(reader, BgmReader::Status::Unreadable), "とんでもないレートの WAV は読めない曲にする " + std::to_string(rate));
            reader.load(good.getFullPathName());
            const auto got = pullSound(player, 30000);
            check(got.ok && std::abs(got.left[20000] - 0.2f) < 1e-3f, "その後も BGM の係が動いていて次の曲が流れる " + std::to_string(rate));
        }
        // 低いレートの正しい WAV（昔の 5.5 kHz の効果音など）は読む（再検査の後戻り 3）。8 kHz を下限にしたら読めなくなっていた。
        // 一番変換の比が大きい 192 kHz で見る。BGM の係が 1 回に作る長さが入れ物（BgmPlayer::kCapacity）を超えると流れない
        for (const double low : {4000.0, 5512.0, 6000.0}) {
            const auto lowFile = folder.getChildFile("low-rate.wav");
            writeSound(wav, lowFile, low, 16, static_cast<int>(low * 2), 2, [](int, int) { return 0.2f; });
            BgmPlayer player;
            player.prepare(192000.0);
            BgmReader reader(player);
            reader.setOutputRate(192000.0);
            reader.load(lowFile.getFullPathName());
            check(waitReader(reader, BgmReader::Status::Ready), "低いレートの正しい WAV を BGM で読む " + std::to_string(static_cast<int>(low)) + " Hz");
            const auto got = pullSound(player, 200000);
            check(got.ok && std::abs(got.left[150000] - 0.2f) < 1e-2f, "低いレートの WAV が BGM で流れる " + std::to_string(static_cast<int>(low)) + " Hz",
                  got.ok ? std::to_string(got.left[150000]) : std::string("流れない"));
            juce::String problem;
            const auto sound = PadBank::loadForTest(lowFile.getFullPathName(), 192000.0, problem);
            check(sound != nullptr && problem.isEmpty() && sound->left.size() >= static_cast<size_t>(192000 * 2 - 192),
                  "低いレートの WAV を効果音で読む " + std::to_string(static_cast<int>(low)) + " Hz", sound != nullptr ? std::to_string(sound->left.size()) : problem.toStdString());
        }
    }
    {
        // 圧縮の形式
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        const auto sine = [](int, int i) { return 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * static_cast<float>(i) / 48000.0f); };
        const auto oggFile = folder.getChildFile("a.ogg");
        writeSound(ogg, oggFile, 48000.0, 16, 48000 * 2, 2, sine, 7);
        checkLossy(player, reader, oggFile, "Ogg Vorbis");
    }
    {
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        const auto sine = [](int, int i) { return 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * static_cast<float>(i) / 48000.0f); };
        const auto opusFile = folder.getChildFile("a.opus");
        writeSound(opus, opusFile, 48000.0, 16, 48000 * 2, 2, sine, 7);
        checkLossy(player, reader, opusFile, "Opus");
    }
    {
        // m4a と aac は Windows の Media Foundation で読む（仕様書 2.41）
        check(MediaFoundationAudioFormat::available(), "この Windows で m4a と aac を読める");
        const auto sine48 = [](int, int i) { return 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 1000.0f * static_cast<float>(i) / 48000.0f); };
        const auto sine441 = [](int, int i) { return 0.5f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * i / 44100.0)); };
        const auto m4a = folder.getChildFile("a.m4a");
        const auto aac = folder.getChildFile("a.aac");
        const auto mono441 = folder.getChildFile("mono441.m4a");
        writeAac(m4a, 48000.0, 2, 48000 * 2, sine48);
        writeAac(aac, 48000.0, 2, 48000 * 2, sine48);
        writeAac(mono441, 44100.0, 1, 44100 * 2, sine441);
        for (const auto& [file, name] : std::initializer_list<std::pair<juce::File, const char*>>{{m4a, "m4a"}, {aac, "aac（ADTS）"}, {mono441, "m4a（44.1 kHz・モノ）"}}) {
            BgmPlayer player;
            player.prepare(48000.0);
            BgmReader reader(player);
            reader.setOutputRate(48000.0);
            checkLossy(player, reader, file, name);
        }

        // 長さ・チャンネル・レート。途中から読んでも頭から順に読んだのと同じ音
        juce::AudioFormatManager formats;
        BgmReader::registerFormats(formats);
        for (const auto& [file, rate, channels] : std::initializer_list<std::tuple<juce::File, double, int>>{{m4a, 48000.0, 2}, {aac, 48000.0, 2}, {mono441, 44100.0, 1}}) {
            const std::string name = file.getFileName().toStdString();
            std::unique_ptr<juce::AudioFormatReader> whole(formats.createReaderFor(file));
            check(whole != nullptr && whole->getFormatName() == "Media Foundation", name + " は Media Foundation で開く");
            if (whole == nullptr)
                continue;
            const auto expected = static_cast<juce::int64>(rate * 2.0);
            check(whole->sampleRate == rate && static_cast<int>(whole->numChannels) == channels, name + " のレートとチャンネルが合う", std::to_string(whole->sampleRate) + " / " + std::to_string(whole->numChannels));
            check(std::abs(whole->lengthInSamples - expected) <= 2112, name + " の長さが 2 秒に合う", std::to_string(whole->lengthInSamples));
            const int frames = static_cast<int>(whole->lengthInSamples);
            juce::AudioBuffer<float> all(channels, frames);
            check(whole->read(&all, 0, frames, 0, true, channels > 1), name + " を頭から最後まで読める");
            std::unique_ptr<juce::AudioFormatReader> jump(formats.createReaderFor(file));
            float worst = 0.0f;
            for (const juce::int64 at : {juce::int64(30000), juce::int64(5000), juce::int64(61234)}) {
                juce::AudioBuffer<float> part(channels, 2000);
                jump->read(&part, 0, 2000, at, true, channels > 1);
                for (int i = 0; i < 2000; ++i)
                    worst = std::max(worst, std::abs(part.getSample(0, i) - all.getSample(0, static_cast<int>(at) + i)));
            }
            check(worst < 1e-3f, name + " は途中から読んでも同じ位置の音になる（後ろへも前へも）", std::to_string(worst));
        }

        // 読めない m4a
        const auto brokenM4a = folder.getChildFile("broken.m4a");
        brokenM4a.replaceWithText("this is not sound");
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        reader.load(brokenM4a.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Unreadable), "壊れた m4a は「読めない」になる");
        check(isAudioFilePath(m4a.getFullPathName()) && isAudioFilePath(aac.getFullPathName()) && audioFilePattern().contains("*.m4a") && audioFilePattern().contains("*.aac"), "選ぶ窓と落とすときに m4a と aac を受け付ける");
    }
    {
        // MP3 は JUCE で作れないので、外から渡されたときだけ確かめる
        const juce::File mp3(juce::SystemStats::getEnvironmentVariable("UNL_TEST_MP3", {}));
        if (mp3.existsAsFile()) {
            BgmPlayer player;
            player.prepare(48000.0);
            BgmReader reader(player);
            checkLossy(player, reader, mp3, "MP3");
        } else {
            std::puts("  skip MP3（UNL_TEST_MP3 がない）");
        }
    }
    {
        // 止めると頭へ戻る
        constexpr int kLength = 20000;
        const auto left = [](int i) { return 0.1f + 0.5f * static_cast<float>(i % kLength) / static_cast<float>(kLength); };
        const auto file = folder.getChildFile("head.wav");
        writeSound(wav, file, 48000.0, 24, kLength, 2, [&](int, int i) { return left(i); });
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        reader.load(file.getFullPathName());
        waitReader(reader, BgmReader::Status::Ready);
        const auto first = pullSound(player, 30000);
        std::vector<float> l(256), r(256);
        for (int i = 0; i < 80; ++i)
            player.pull(l.data(), r.data(), 256, BgmPlayer::Stopped);
        check(l[255] == 0.0f, "■ で 0.3 秒のうちに消える");
        Sleep(100);
        const auto second = pullSound(player, 30000);
        int wrong = 0;
        for (int i = 14400; i < 30000; ++i)
            if (std::abs(second.left[static_cast<size_t>(i)] - left(i)) > 1e-4f)
                ++wrong;
        check(first.ok && second.ok && wrong == 0, "■ の後の ▶ は頭から流れる", std::to_string(wrong) + " か所");

        // レートが変わると頭から用意し直す
        player.prepare(44100.0);
        reader.setOutputRate(44100.0);
        Sleep(100);
        std::vector<float> ll(256), rr(256);
        for (int i = 0; i < 80; ++i)
            player.pull(ll.data(), rr.data(), 256, BgmPlayer::Stopped);
        Sleep(100);
        const auto third = pullSound(player, 30000);
        check(third.ok && std::abs(third.left[0]) < 0.01f && third.left[29000] > 0.05f, "レートが変わると頭から用意し直して読み続ける", std::to_string(third.left[0]));
    }
    {
        // 読めないもの。ほかのものへ入れ替えられる
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        check(reader.status() == BgmReader::Status::Empty && !player.hasAudio.load(), "最初は曲がない");
        reader.load(folder.getChildFile("none.wav").getFullPathName());
        check(waitReader(reader, BgmReader::Status::Missing), "ないファイルは「見つからない」になる");
        check(!player.hasAudio.load() && !player.loading.load(), "ないファイルでは音がない");
        const auto broken = folder.getChildFile("broken.wav");
        broken.replaceWithText("this is not sound");
        reader.load(broken.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Unreadable), "壊れたファイルは「読めない」になる");
        const auto good = folder.getChildFile("exact-a.wav");
        reader.load(good.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Ready) && player.hasAudio.load(), "その後で読めるファイルへ入れ替えられる");
        reader.load({});
        for (int i = 0; i < 3000 && player.loading.load(); ++i)
            Sleep(1);
        check(reader.status() == BgmReader::Status::Empty && !player.hasAudio.load(), "外せる");
        // 続けて頼むと最後の曲だけが残る
        reader.load(broken.getFullPathName());
        reader.load(folder.getChildFile("none.wav").getFullPathName());
        reader.load(good.getFullPathName());
        check(waitReader(reader, BgmReader::Status::Ready), "続けて頼むと最後の曲になる");
    }
}

// 本物の再生デバイスへ小さな音を出して、Windows の側で受け取って確かめる（仕様書 8.4）。
// 音が出るので、UNL_TEST_RENDER に再生デバイスの名前が入っているときだけ流す。−30 dBFS で数秒だけ
// ジュークボックスの曲の順番（仕様書 5.7）
void testPlaylist()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-playlist");
    folder.deleteRecursively();
    folder.createDirectory();
    juce::WavAudioFormat wav;
    const auto make = [&](const char* name, float level, int frames, double rate = 48000.0) {
        const auto file = folder.getChildFile(name);
        writeSound(wav, file, rate, 32, frames, 2, [level](int, int) { return level; });
        return file.getFullPathName();
    };
    const auto a = make("a.wav", 0.1f, 48000);
    const auto b = make("b.wav", 0.2f, 48000);
    const auto c = make("c.wav", 0.3f, 48000);
    const auto longer = make("long.wav", 0.4f, 48000 * 6);
    const auto other = make("other-rate.wav", 0.25f, 44100, 44100.0);
    const auto broken = folder.getChildFile("broken.wav");
    broken.replaceWithText("this is not sound");
    const auto isAt = [](float value, float want) { return std::abs(value - want) < 0.002f; };
    const auto fmt = [](float value) { return std::to_string(value); };
    const auto waitReady = [](BgmReader& reader) { return waitFor([&] { return reader.status() == BgmReader::Status::Ready; }, 5000); };

    {
        // 上から順に流す。空いている行は飛ばす。最後の次は最初に戻る。継ぎ目は 1 サンプルもずれない
        BgmPlayer player;
        player.prepare(48000.0);
        std::atomic<bool> oneLoop{false};
        BgmReader reader(player, &oneLoop);
        BgmReader::Songs songs;
        songs[0] = a;
        songs[2] = c;
        songs[5] = b;
        reader.setSongs(songs);
        check(waitReady(reader) && player.hasAudio.load(), "一覧を読める");
        check(reader.nowPlaying() == 0, "最初の曲が今の曲になる", std::to_string(reader.nowPlaying()));
        check(reader.songStatus(1) == BgmReader::Status::Empty && reader.songStatus(2) == BgmReader::Status::Ready, "行ごとの状態を読める");
        const auto first = pullSound(player, 48000 + 512);
        check(first.ok && isAt(first.left[47999], 0.1f) && isAt(first.left[48000], 0.3f), "1 曲目の次は空いている行を飛ばして 3 行目の曲", fmt(first.left[47999]) + " / " + fmt(first.left[48000]));
        check(waitFor([&] { return reader.nowPlaying() == 2; }, 1000), "聞こえている曲の行を追える", std::to_string(reader.nowPlaying()));
        const auto second = pullSound(player, 48000);
        check(second.ok && isAt(second.left[47487], 0.3f) && isAt(second.left[47488], 0.2f), "次の曲も継ぎ目なしで続く", fmt(second.left[47487]) + " / " + fmt(second.left[47488]));
        check(waitFor([&] { return reader.nowPlaying() == 5; }, 1000), "3 曲目の行を追える", std::to_string(reader.nowPlaying()));
        const auto third = pullSound(player, 48000);
        check(third.ok && isAt(third.left[47487], 0.2f) && isAt(third.left[47488], 0.1f), "最後の曲の次は最初に戻る", fmt(third.left[47487]) + " / " + fmt(third.left[47488]));
        check(waitFor([&] { return reader.nowPlaying() == 0; }, 1000), "最初の行へ戻る", std::to_string(reader.nowPlaying()));
    }
    {
        // 1 曲ループ
        BgmPlayer player;
        player.prepare(48000.0);
        std::atomic<bool> oneLoop{true};
        BgmReader reader(player, &oneLoop);
        BgmReader::Songs songs;
        songs[0] = a;
        songs[1] = b;
        reader.setSongs(songs);
        check(waitReady(reader), "1 曲ループの一覧を読める");
        const auto out = pullSound(player, 48000 * 3);
        check(out.ok && isAt(out.left[48000], 0.1f) && isAt(out.left[96000], 0.1f) && isAt(out.left[143999], 0.1f), "1 曲ループでは同じ曲を繰り返す", fmt(out.left[96000]));
        check(reader.nowPlaying() == 0, "今の曲のまま");
    }
    {
        // 使えない曲は飛ばす
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        BgmReader::Songs songs;
        songs[0] = a;
        songs[1] = folder.getChildFile("no-such.wav").getFullPathName();
        songs[2] = broken.getFullPathName();
        songs[3] = b;
        reader.setSongs(songs);
        check(waitReady(reader), "使えない曲が混ざっていても読める");
        check(reader.songStatus(1) == BgmReader::Status::Missing, "ない曲は見つからないと分かる");
        check(reader.songStatus(2) == BgmReader::Status::Unreadable, "壊れた曲は読めないと分かる");
        const auto out = pullSound(player, 48000 + 512);
        check(out.ok && isAt(out.left[47999], 0.1f) && isAt(out.left[48000], 0.2f), "使えない曲を飛ばして次へ", fmt(out.left[48000]));
    }
    {
        // レートが違う曲へも進める
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        BgmReader::Songs songs;
        songs[0] = a;
        songs[1] = other;
        reader.setSongs(songs);
        check(waitReady(reader), "レートの違う曲が混ざっていても読める");
        const auto out = pullSound(player, 48000 + 8000);
        check(out.ok && isAt(out.left[47000], 0.1f) && isAt(out.left[50000], 0.25f), "レートの違う曲へ進む", fmt(out.left[50000]));
    }
    {
        // 飛ぶ・次・前。途中の編集では止まらない
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        BgmReader::Songs songs;
        songs[0] = longer;
        songs[1] = a;
        songs[4] = b;
        reader.setSongs(songs);
        check(waitReady(reader), "長い曲の一覧を読める");
        auto out = pullSound(player, 48000);
        check(out.ok && isAt(out.left.back(), 0.4f), "最初の曲が流れる");

        // ほかの行を変えても止まらない
        songs[7] = c;
        reader.setSongs(songs);
        check(waitFor([&] { return reader.songStatus(7) == BgmReader::Status::Ready; }, 3000), "足した曲を読める");
        out = pullSound(player, 24000);
        const float lowest = *std::min_element(out.left.begin(), out.left.end());
        check(out.ok && isAt(lowest, 0.4f), "ほかの行を変えても今の曲は止まらない", fmt(lowest));
        check(reader.nowPlaying() == 0, "今の曲のまま");

        // 飛ぶ
        reader.jumpTo(4);
        check(waitFor([&] { return reader.nowPlaying() == 4 && !player.loading.load(); }, 3000), "飛ぶと今の曲が変わる", std::to_string(reader.nowPlaying()));
        out = pullSound(player, 48000);
        check(out.ok && isAt(out.left.back(), 0.2f), "飛んだ先の曲が流れる", fmt(out.left.back()));

        // 次と前。空いている行は飛ばす。端では回る
        reader.next();
        check(waitFor([&] { return reader.nowPlaying() == 7; }, 3000), "次は下の曲", std::to_string(reader.nowPlaying()));
        reader.next();
        check(waitFor([&] { return reader.nowPlaying() == 0; }, 3000), "一番下の次は一番上", std::to_string(reader.nowPlaying()));
        reader.previous();
        check(waitFor([&] { return reader.nowPlaying() == 7; }, 3000), "一番上の前は一番下", std::to_string(reader.nowPlaying()));
        reader.previous();
        check(waitFor([&] { return reader.nowPlaying() == 4; }, 3000), "前は上の曲", std::to_string(reader.nowPlaying()));
        check(waitFor([&] { return !player.loading.load(); }, 3000), "入れ替えが終わる");

        // 今の曲を外すと次の曲へ
        songs[4] = {};
        reader.setSongs(songs);
        check(waitFor([&] { return reader.nowPlaying() == 7; }, 3000), "今の曲を外すと次の曲へ進む", std::to_string(reader.nowPlaying()));

        // 全部外すと何も流さない
        reader.setSongs({});
        check(waitFor([&] { return reader.status() == BgmReader::Status::Empty && !player.hasAudio.load() && reader.nowPlaying() == -1; }, 3000), "全部外すと何も流さない");
    }
    {
        // ▶ でもう一度探す
        BgmPlayer player;
        player.prepare(48000.0);
        BgmReader reader(player);
        BgmReader::Songs songs;
        const auto later = folder.getChildFile("later.wav");
        songs[0] = later.getFullPathName();
        reader.setSongs(songs);
        check(waitFor([&] { return reader.status() == BgmReader::Status::Missing; }, 3000), "ない曲だけなら見つからない");
        check(reader.nowPlaying() == -1 && !player.hasAudio.load(), "流すものがない");
        writeSound(wav, later, 48000.0, 32, 48000, 2, [](int, int) { return 0.15f; });
        reader.recheck();
        check(waitReady(reader) && reader.nowPlaying() == 0, "もう一度探すと読める");
    }
    folder.deleteRecursively();
}

// ポン出しの音の読み込み（仕様書 5.10）
void testPadFiles()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-pads");
    folder.deleteRecursively();
    folder.createDirectory();
    juce::WavAudioFormat wav;
    MixerEngine engine;
    engine.pads(0).prepare(48000.0);
    engine.pads(0).setMatch(false);   // 読み込んだ音そのものを比べる。大きさを揃えるのは v033Core で確かめる（仕様書 2.65）
    PadBank bank(engine);
    bank.setRate(48000.0);
    const auto waitIdle = [&] { return waitFor([&] { return bank.idle(); }, 8000); };
    const auto playAll = [&](int frames) {
        std::vector<float> l(static_cast<size_t>(frames), 0.0f), r(static_cast<size_t>(frames), 0.0f);
        engine.pads(0).trigger(0);
        engine.pads(0).pull(l.data(), r.data(), frames);
        return std::pair{l, r};
    };

    // レートが同じなら 1 サンプルも変えない
    const auto same = folder.getChildFile("same.wav");
    const auto value = [](int c, int i) { return (c == 0 ? 0.4f : -0.3f) * static_cast<float>(std::sin(i * 0.03)); };
    writeSound(wav, same, 48000.0, 32, 4800, 2, value);
    bank.setFile(0, 0, same.getFullPathName());
    check(waitIdle() && bank.info(0, 0).ready && bank.info(0, 0).problem.isEmpty(), "同じレートの音を読める", bank.info(0, 0).problem.toStdString());
    {
        const auto [l, r] = playAll(5000);
        double worst = 0.0;
        for (int i = 0; i < 4800; ++i) {
            worst = std::max(worst, std::abs(static_cast<double>(l[static_cast<size_t>(i)]) - value(0, i)));
            worst = std::max(worst, std::abs(static_cast<double>(r[static_cast<size_t>(i)]) - value(1, i)));
        }
        check(worst < 2e-6, "同じレートなら頭から同じ音が鳴る", std::to_string(worst));
        check(l[4800] == 0.0f && r[4800] == 0.0f, "終わると無音になる");
    }

    // モノは左右へ
    const auto mono = folder.getChildFile("mono.wav");
    writeSound(wav, mono, 48000.0, 24, 1000, 1, [](int, int i) { return 0.5f * static_cast<float>(std::sin(i * 0.05)); });
    bank.setFile(0, 0, mono.getFullPathName());
    check(waitIdle() && bank.info(0, 0).ready, "モノの音を読める");
    {
        const auto [l, r] = playAll(1000);
        bool equal = true;
        for (int i = 0; i < 1000; ++i)
            equal = equal && l[static_cast<size_t>(i)] == r[static_cast<size_t>(i)];
        check(equal && std::abs(l[100] - 0.5f * static_cast<float>(std::sin(5.0))) < 1e-3f, "モノの音は左右に同じ音で鳴る");
    }

    // レートが違う音は変換しておく。長さと高さが変わらない
    const auto other = folder.getChildFile("r441.wav");
    writeSound(wav, other, 44100.0, 24, 44100, 2, [](int, int i) { return 0.5f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * i / 44100.0)); });
    bank.setFile(0, 0, other.getFullPathName());
    check(waitIdle() && bank.info(0, 0).ready, "レートの違う音を読める");
    {
        const auto [l, r] = playAll(50000);
        int last = 0;
        for (int i = 0; i < 50000; ++i)
            if (std::abs(l[static_cast<size_t>(i)]) > 1e-4f)
                last = i;
        check(std::abs(last - 48000) < 100, "変換しても長さが変わらない", std::to_string(last));
        int crossings = 0;
        float peak = 0.0f;
        for (int i = 10000; i < 34000; ++i) {
            if (l[static_cast<size_t>(i)] < 0.0f && l[static_cast<size_t>(i + 1)] >= 0.0f)
                ++crossings;
            peak = std::max(peak, std::abs(l[static_cast<size_t>(i)]));
        }
        check(crossings >= 499 && crossings <= 501, "変換しても高さが変わらない", std::to_string(crossings));
        check(std::abs(peak - 0.5f) < 0.005f, "変換しても大きさが変わらない", std::to_string(peak));
    }

    // m4a のポン出し（仕様書 2.41）
    const auto padM4a = folder.getChildFile("pad.m4a");
    writeAac(padM4a, 48000.0, 2, 24000, [](int, int i) { return 0.5f * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * i / 48000.0)); });
    bank.setFile(0, 0, padM4a.getFullPathName());
    check(waitIdle() && bank.info(0, 0).ready && bank.info(0, 0).problem.isEmpty(), "m4a のポン出しを読める", bank.info(0, 0).problem.toStdString());
    {
        const auto [l, r] = playAll(30000);
        float peak = 0.0f;
        for (int i = 4000; i < 20000; ++i)
            peak = std::max(peak, std::abs(l[static_cast<size_t>(i)]));
        check(std::abs(peak - 0.5f) < 0.03f, "m4a のポン出しの大きさが合う", std::to_string(peak));
    }

    // 使えないファイル
    const auto longFile = folder.getChildFile("long.wav");
    writeSound(wav, longFile, 8000.0, 16, 8000 * 61, 1, [](int, int) { return 0.0f; });
    bank.setFile(0, 1, longFile.getFullPathName());
    check(waitIdle() && !bank.info(0, 1).ready && bank.info(0, 1).problem == ja("長すぎます（60 秒まで）"), "60 秒を超える音は断る", bank.info(0, 1).problem.toStdString());
    const auto exact = folder.getChildFile("sixty.wav");
    writeSound(wav, exact, 8000.0, 16, 8000 * 60, 1, [](int, int) { return 0.0f; });
    bank.setFile(0, 1, exact.getFullPathName());
    check(waitIdle() && bank.info(0, 1).ready && bank.info(0, 1).problem.isEmpty(), "60 秒ちょうどは読める", bank.info(0, 1).problem.toStdString());
    const auto broken = folder.getChildFile("broken.wav");
    broken.replaceWithText("this is not sound");
    bank.setFile(0, 2, broken.getFullPathName());
    check(waitIdle() && !bank.info(0, 2).ready && bank.info(0, 2).problem == ja("読めませんでした"), "壊れた音は読めないと出る", bank.info(0, 2).problem.toStdString());
    bank.setFile(0, 3, folder.getChildFile("nothing.wav").getFullPathName());
    check(waitIdle() && !bank.info(0, 3).ready && bank.info(0, 3).problem == ja("見つかりません"), "ない音は見つからないと出る", bank.info(0, 3).problem.toStdString());

    // 読んでいる途中で別の音に替えても、後から選んだ音が残る
    bank.setFile(0, 4, longFile.getFullPathName());
    bank.setFile(0, 4, same.getFullPathName());
    check(waitIdle() && bank.info(0, 4).ready && bank.info(0, 4).path == same.getFullPathName() && bank.info(0, 4).problem.isEmpty(), "途中で替えると後の音が残る");

    // 外すと鳴らない。鳴っている途中でも音のスレッドは古い音に触らない
    bank.setFile(0, 0, same.getFullPathName());
    check(waitIdle(), "音を入れ直す");
    {
        std::vector<float> l(64, 0.0f), r(64, 0.0f);
        engine.pads(0).trigger(0);
        engine.pads(0).pull(l.data(), r.data(), 64);
        check(engine.pads(0).playing(0), "鳴っている");
        bank.setFile(0, 0, {});
        std::fill(l.begin(), l.end(), 0.0f);
        engine.pads(0).pull(l.data(), r.data(), 64);
        check(!engine.pads(0).playing(0) && l[0] == 0.0f, "外すとすぐ止まる");
        check(!bank.info(0, 0).ready, "外すと音は残らない");
    }

    // レートが変わると読み直す
    bank.setFile(0, 0, same.getFullPathName());
    check(waitIdle(), "音を入れ直す 2");
    bank.setRate(96000.0);
    check(waitIdle() && bank.info(0, 0).ready, "機材のレートが変わると読み直す");
    {
        engine.pads(0).prepare(96000.0);
        const auto [l, r] = playAll(10000);
        int last = 0;
        for (int i = 0; i < 10000; ++i)
            if (std::abs(l[static_cast<size_t>(i)]) > 1e-4f)
                last = i;
        check(std::abs(last - 9600) < 100, "96 kHz なら 2 倍の長さになる", std::to_string(last));
    }

    // 後始末。手放してから 2 秒で消える
    bank.collect(juce::Time::getMillisecondCounterHiRes() * 0.001 + 10.0);
    check(bank.idle(), "読み込みが残っていない");
    folder.deleteRecursively();
}

void testRenderReal()
{
    const auto wanted = juce::SystemStats::getEnvironmentVariable("UNL_TEST_RENDER", {});
    if (wanted.isEmpty())
        return;
    std::printf("本物の再生デバイスへ出す（%s）\n", wanted.toRawUTF8());
    juce::String id;
    for (const auto& e : PcCapture::listEndpoints())
        if (e.name.containsIgnoreCase(wanted))
            id = e.id;
    check(id.isNotEmpty(), "再生デバイスが見つかる");
    if (id.isEmpty())
        return;
    PcRender render;
    render.start();
    render.setInputFormat(48000.0, 256);
    render.setEndpoint(id);
    PcInput received;
    PcCapture capture;
    capture.setOutputFormat(48000.0, 256);
    capture.start(received);
    capture.setEndpoint(id);
    for (int i = 0; i < 3000 && (render.status() != PcRender::Status::Connected || capture.status() != PcCapture::Status::Connected); ++i)
        Sleep(1);
    check(render.status() == PcRender::Status::Connected && capture.status() == PcCapture::Status::Connected, "つながる");

    constexpr int kBlock = 256;
    constexpr double kLevel = 0.0316;   // −30 dBFS
    const double period = kBlock / 48000.0;
    std::vector<float> out(kBlock), l(kBlock), r(kBlock);
    std::vector<float> rec;
    double phase = 0.0;
    double next = PcCapture::qpcSeconds();
    const double started = next;
    while (PcCapture::qpcSeconds() - started < 12.0) {
        for (auto& v : out) {
            v = static_cast<float>(kLevel * std::sin(phase));
            phase += 2.0 * juce::MathConstants<double>::pi * 1000.0 / 48000.0;
        }
        const double now = PcCapture::qpcSeconds();
        render.push(out.data(), out.data(), kBlock, now);
        if (capture.beginPull()) {
            received.pull(l.data(), r.data(), kBlock, now);
            capture.endPull();
        } else {
            std::fill(l.begin(), l.end(), 0.0f);
        }
        if (now - started > 4.0)
            rec.insert(rec.end(), l.begin(), l.end());
        next += period;
        while (PcCapture::qpcSeconds() < next) {
            if (next - PcCapture::qpcSeconds() > 0.002)
                Sleep(1);
        }
    }
    render.setEndpoint({});
    Sleep(100);
    double sum = 0.0;
    int quiet = 0, longestQuiet = 0;
    for (const float v : rec) {
        sum += static_cast<double>(v) * v;
        quiet = std::abs(v) < 0.002f ? quiet + 1 : 0;
        longestQuiet = std::max(longestQuiet, quiet);
    }
    const double levelDb = 10.0 * std::log10(sum / static_cast<double>(std::max<size_t>(rec.size(), 1)) * 2.0);
    check(std::abs(levelDb + 30.0) < 1.0, "音の大きさが合う（機材へ渡した音を Windows の側で受け取る）", std::to_string(levelDb) + " dB");
    check(longestQuiet < 48, "途切れない", std::to_string(longestQuiet) + " サンプル");
    check(render.dropouts() == 0 && received.stats().underruns == 0, "音切れを数えない", std::to_string(render.dropouts()) + " / " + std::to_string(received.stats().underruns));
    capture.stop();
    render.stop();
}

AddButton* findAdd(juce::Component& c)
{
    for (auto* child : c.getChildren()) {
        if (auto* a = dynamic_cast<AddButton*>(child))
            return a;
        if (auto* a = findAdd(*child))
            return a;
    }
    return nullptr;
}

void flow(const juce::File& sample)
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-app");
    folder.deleteRecursively();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    const auto copied = vstFolder.getChildFile(sample.getFileName());
    check(sample.isDirectory() ? sample.copyDirectoryTo(copied) : sample.copyFileTo(copied), "試験の前提：VST を一時フォルダーへ写す", sample.getFullPathName().toStdString());

    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);   // 試験では本物の旧形式のフォルダを調べない
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    check(writeTextFile(folder.getChildFile("settings.xml"), settings.toString()), "試験の前提：VST のフォルダーを設定する");

    AppCore core(folder, false);   // 開いている本体や OBS の共有メモリに触らない
    core.disableAsio();
    MainComponent main(core);
    main.startUpdates();

    // 起動
    main.runWithBusy(ja("起動しています"), ja("前回の VST を読み込んでいます"), [&core] { core.startUp(false); });
    run(20);
    check(dynamic_cast<BusyPanel*>(main.overlay()) != nullptr, "起動の間は窓を出す");
    check(waitFor([&] { return main.overlay() == nullptr; }, 5000), "起動の窓が閉じる");

    // 調べる
    const double scanStarted = juce::Time::getMillisecondCounterHiRes();
    const bool scanned = waitFor([&] { return !core.scanProgress().running; }, 60000);
    check(scanned, "VST を調べ終わる", std::to_string(static_cast<int>(juce::Time::getMillisecondCounterHiRes() - scanStarted)) + " ms");
    const auto list = core.plugins();
    check(list.size() == 1, "一覧に VST が出る", list.empty() ? std::string("0 本") : list[0].name.toStdString());
    check(core.scanProgress().excluded == 0, "外された VST がない", core.excludedPlugins().joinIntoString(" / ").toStdString());
    if (list.empty())
        return;

    // 足す
    auto* add = findAdd(main.voiceStrip(0));
    check(add != nullptr, "「＋ VST」がある");
    if (add == nullptr)
        return;
    click(*add);
    auto* picker = dynamic_cast<PluginPicker*>(main.overlay());
    check(picker != nullptr && picker->getNumRows() == 1, "押すと一覧が開いて 1 行出る");
    if (picker == nullptr)
        return;
    juce::ListBox* listBox = nullptr;
    for (auto* child : picker->getChildren())
        if (auto* l = dynamic_cast<juce::ListBox*>(child))
            listBox = l;
    auto* row = listBox != nullptr ? listBox->getComponentAt(listBox->getWidth() / 2, 15) : nullptr;
    check(row != nullptr && row != listBox, "行の部品がある");
    if (row == nullptr || row == listBox)
        return;
    click(*row);
    run(20);
    check(dynamic_cast<BusyPanel*>(main.overlay()) != nullptr, "読み込みの間は窓を出す");
    check(waitFor([&] { return main.overlay() == nullptr; }, 30000), "読み込みの窓が閉じる");

    const auto rows = core.slots(Column::Voice);
    check(rows.size() == 1, "声のトラックに VST が増える", std::to_string(rows.size()) + " 行");
    if (rows.empty())
        return;
    check(rows[0].state == SlotView::State::Normal, "読み込めて普通の行になる", rows[0].message.toStdString());
    check(rows[0].name == list[0].name, "選んだ VST が入る", rows[0].name.toStdString());

    // 自動保存
    run(1300);
    const auto session = folder.getChildFile("session.xml").loadFileAsString();
    check(session.contains("<SLOT"), "自動保存に入る");

    // セーブデータ
    check(core.sends().empty(), "新しく使い始める人はセンド 0 本");
    main.addSlot(SlotSend);
    run(50);
    check(core.saveAs("a") && !core.saves().modified, "保存できる");
    core.removeSlot(Column::Voice, 0);
    core.refreshSaves();
    check(core.saves().modified && core.slots(Column::Voice).empty(), "VST を外すと ＊ が付く");
    check(core.saveAs("b"), "別の名前で保存できる");
    main.requestSwitch("a");
    check(waitFor([&] { return core.saves().current == "a" && main.overlay() == nullptr; }, 30000), "切り替えられる");
    check(core.slots(Column::Voice).size() == 1 && core.slots(Column::Voice)[0].state == SlotView::State::Normal, "切り替えると VST が戻る");

    // VST の窓を本物の流れで開いて閉じる。何も変えていないので ＊ は付かない（仕様書 11.1）
    run(static_cast<int>((MixerController::kVstSettleSeconds + 0.5) * 1000.0));
    const auto findVstWindow = [&]() -> juce::DocumentWindow* {
        auto& desktop = juce::Desktop::getInstance();
        for (int i = 0; i < desktop.getNumComponents(); ++i)
            if (auto* w = dynamic_cast<juce::DocumentWindow*>(desktop.getComponent(i)))
                if (w->getName() == list[0].name)
                    return w;
        return nullptr;
    };
    core.openSlot(Column::Voice, 0);
    run(100);
    auto* vstWindow = findVstWindow();
    check(vstWindow != nullptr, "VST の窓が開く");
    core.refreshSaves();
    check(!core.saves().modified, "VST の窓を開いただけでは ＊ が付かない");
    if (vstWindow != nullptr) {
        vstWindow->closeButtonPressed();
        check(waitFor([&] { return findVstWindow() == nullptr; }, 5000), "VST の窓が閉じる");
    }
    core.refreshSaves();
    check(!core.saves().modified, "VST の窓を閉じても ＊ が付かない");

    // 作り直しの部品を本物の流れで通す（仕様書 2.4）
    check(core.sends().size() == 1 && core.sends()[0].index == 0, "足したセンドが 1 本");
    main.addSlot(SlotSend);
    run(50);
    check(core.sends().size() == 2 && main.sendStrip(1).isVisible(), "「＋ 追加」で本物のセンドが増える");
    core.refreshSaves();
    check(core.saves().modified, "センドを足すと ＊ が付く");
    core.renameSend(1, "delay");
    run(700);
    check(main.sendStrip(1).name() == "delay", "名前を変えるとトラックに出る", main.sendStrip(1).name().toStdString());
    core.removeSend(1);
    check(waitFor([&] { return core.sends().size() == 1 && !main.sendStrip(1).isVisible(); }, 3000), "センドを外せる");

    // 足した列を本物の流れで通す（仕様書 5.10）
    {
        auto& p = core.params();
        const auto base = core.saves().current;
        main.addSlot(SlotInput);
        main.addSlot(SlotPad);
        run(700);
        auto list = core.sends();
        check(list.size() == 3 && list[1].kind == SlotInput && list[2].kind == SlotPad, "入力とポン出しを足せる");
        check(main.inputStrip(1).isVisible() && main.padStrip(2).isVisible() && !main.sendStrip(1).isVisible(), "種類に合うトラックが出る");
        check(p.slotKind[1].load() == SlotInput && p.slotKind[2].load() == SlotPad, "音の中心へ種類が届く");
        check(p.monitorOn[static_cast<size_t>(sendReturnPoint(1))].load() && p.monitorOn[static_cast<size_t>(sendReturnPoint(2))].load(), "入力とポン出しは足すとすぐ聞こえる");

        // 別の入力の一覧。「なし」・ASIO の入力・見出しの下に Windows の入力デバイス（仕様書 2.80・2.142）
        core.refreshOkeInputs();
        const auto choice = core.slotInputs(1);
        check(choice.items.size() >= 1 && choice.items[0] == ja("なし") && choice.selected == 0, "最初の入力は「なし」");
        bool rendersListed = false;
        for (const auto& item : choice.items)
            rendersListed = rendersListed || item.contains(ja("再生先")) || item.containsIgnoreCase("CABLE Input");
        check(!rendersListed, "Windows の再生デバイスは並ばない（入力デバイスは 2.142 で戻した）", choice.items.joinIntoString("|").toStdString());
        const int asioEnd = choice.sections.empty() ? choice.items.size() : choice.sections[0].before;
        const bool hasWindowsInput = asioEnd >= 2;   // ASIO の入力
        if (hasWindowsInput) {
            core.selectSlotInput(1, 1);
            run(100);
            check(core.slotInputs(1).selected == 1, "選んだ入力が残る");
            check(p.slotKind[1].load() == SlotInput, "ASIO の入力として音の中心へ届く");
        } else {
            std::puts("  skip 入力の実物（ASIO の入力がない）");
        }

        // ポン出しの音
        juce::WavAudioFormat wav;
        const auto sound = folder.getChildFile("clap.wav");
        writeSound(wav, sound, 48000.0, 24, 4800, 2, [](int, int i) { return 0.25f * static_cast<float>(std::sin(i * 0.1)); });
        const auto missing = folder.getChildFile("no-such-sound.wav");
        core.setPadFile(2, 0, sound.getFullPathName());
        core.setPadFile(2, 1, missing.getFullPathName());
        check(waitFor([&] { return core.padsIdle(); }, 5000), "音を読み終わる");
        check(core.padView(2, 0).path == sound.getFullPathName() && core.padView(2, 0).problem.isEmpty(), "音が入る", core.padView(2, 0).problem.toStdString());
        check(core.padView(2, 1).problem == ja("見つかりません"), "ない音は「見つかりません」と出る", core.padView(2, 1).problem.toStdString());
        main.refreshNow(0.0f);
        check(main.padStrip(2).row(0).shownName() == "clap", "ファイル名が行に出る", main.padStrip(2).row(0).shownName().toStdString());
        // 使えなかった音は、ファイルを戻して選び直すと使える
        writeSound(wav, missing, 48000.0, 24, 4800, 2, [](int, int i) { return 0.25f * static_cast<float>(std::sin(i * 0.1)); });
        core.setPadFile(2, 1, missing.getFullPathName());
        check(waitFor([&] { return core.padsIdle(); }, 5000) && core.padView(2, 1).problem.isEmpty(), "ファイルを戻して選び直すと使える", core.padView(2, 1).problem.toStdString());
        missing.deleteFile();
        core.setPadFile(2, 1, {});
        // 11 行目（仕様書 2.110）
        core.setPadFile(2, PadPlayer::kPads - 1, sound.getFullPathName());
        check(waitFor([&] { return core.padsIdle(); }, 5000) && core.padView(2, PadPlayer::kPads - 1).path == sound.getFullPathName() && core.padView(2, PadPlayer::kPads - 1).problem.isEmpty(),
              "11 行目にも音が入る（仕様書 2.110）", core.padView(2, PadPlayer::kPads - 1).problem.toStdString());

        // ポン出しのキー（仕様書 5.10・2.101）。本物のキーボードのフックで受ける
        {
            const unsigned f23 = ui::packKeys({VK_CONTROL, VK_MENU, VK_F23});
            check(core.setPadKey(2, 0, f23).isEmpty() && core.padView(2, 0).key == "Ctrl + Alt + F23", "組み合わせのキーが入る", core.padView(2, 0).key.toStdString());
            check(core.padKeyProblem(2, 0).isEmpty() && KeyHookService::instance().hooked(), "キーボードのフックで受ける", core.padKeyProblem(2, 0).toStdString());
            check(core.saves().modified, "キーを変えると ＊ が付く");
            check(core.setPadKey(2, 1, f23).isEmpty() && core.padView(2, 1).key == "Ctrl + Alt + F23", "同じキーを 2 つの行へ入れても断らない（仕様書 2.101）", core.padView(2, 1).key.toStdString());
            check(core.padView(2, 0).linked.contains(ja("」の 2")) && core.padView(2, 1).linked.contains(ja("」の 1")), "被っている行は鎖のマークの相手の名前を持つ", core.padView(2, 0).linked.toStdString());
            check(core.setPadKey(2, 1, ui::packKeys({'X', 'L', 'T'})).isEmpty() && core.padView(2, 1).key == "X + L + T" && core.padView(2, 0).linked.isEmpty(),
                  "文字のキーだけの 3 つの組も入る。被りがなくなれば相手もなくなる", core.padView(2, 1).key.toStdString());
            check(core.setPadKey(2, 1, ui::packKeys({VK_NUMPAD7})).isEmpty() && core.padView(2, 1).key == "Num 7", "テンキーはテンキーの名前", core.padView(2, 1).key.toStdString());
            core.setPadKey(2, 1, 1u << 24);
            check(core.padView(2, 1).key == "Num 7", "壊れた値は入れない");
            check(core.setPadKey(2, 2, ui::packKeys({VK_OEM_1})).isEmpty() && core.padView(2, 2).key.isNotEmpty() && !core.padView(2, 2).key.startsWith("Key "), "記号のキーは今のキー配トラックの文字で出す", core.padView(2, 2).key.toStdString());
            core.clearPadKey(2, 2);
            core.clearPadKey(2, 1);
            check(core.padView(2, 1).key.isEmpty() && core.padKeyProblem(2, 1).isEmpty(), "キーを外せる");
            const auto muteName = core.hotkeyText();
            check(core.setPadKey(2, 1, ui::packKeys({VK_CONTROL, VK_MENU, 'M'})).isEmpty() && core.padView(2, 1).linked.contains(ja("「マイクのミュート（両方）」")),
                  "ミュートのキーと同じでも断らず、鎖のマークの相手に出る", core.padView(2, 1).linked.toStdString());
            core.clearPadKey(2, 1);
            check(core.setHotkeyFor(ui::kHotkeyVoiceMute, ui::packKeys({VK_F5})).isEmpty() && core.hotkeyText() == "F5", "ミュートのキーに F キーを選べる", core.hotkeyText().toStdString());
            check(core.setHotkeyFor(ui::kHotkeyVoiceMute, ui::packKeys({'M'})).isEmpty() && core.hotkeyText() == "M", "ミュートのキーも文字だけでよい（仕様書 2.101）", core.hotkeyText().toStdString());
            check(core.setHotkeyFor(ui::kHotkeyVoiceMute, f23).isEmpty() && core.hotkeyText() == "Ctrl + Alt + F23", "ミュートのキーを効果音と同じにしてもよい");
            core.setHotkeyFor(ui::kHotkeyVoiceMute, ui::packKeys({VK_CONTROL, VK_MENU, 'M'}));
            check(core.hotkeyText() == muteName, "ミュートのキーを戻せる", core.hotkeyText().toStdString());
            // マイクのミュートの「配信だけ」のキー（仕様書 2.115）。OBS 以外の出力が「声だけ」でないときは効かないと出す
            {
                core.setHotkeyFor(ui::kHotkeyVoiceMuteStream, ui::packKeys({VK_CONTROL, VK_MENU, VK_F20}));
                ui::HotkeyRow row;
                for (const auto& r : core.hotkeyRows())
                    if (r.id == ui::kHotkeyVoiceMuteStream)
                        row = r;
                check(row.label == ja("マイクのミュート（配信だけ）") && row.key == "Ctrl + Alt + F20", "「配信だけ」のキーを入れられる", row.key.toStdString());
                check(core.params().extraVoiceOnly.load() || row.problem.contains(ja("「声だけ」")), "声だけを送っていないときは効かないと出す", row.problem.toStdString());
                core.clearHotkeyFor(ui::kHotkeyVoiceMuteStream);
            }
            check(core.setPadKey(2, PadPlayer::kPads - 1, ui::packKeys({VK_CONTROL, VK_MENU, VK_F21})).isEmpty() && core.padView(2, PadPlayer::kPads - 1).key == "Ctrl + Alt + F21",
                  "11 行目にもキーが入る（仕様書 2.110）", core.padView(2, PadPlayer::kPads - 1).key.toStdString());
            // 列の行（1 秒に 30 回）は鎖のマークの相手を作らない（v1.00 の最適化）。1 回の時間を比べる
            const auto timeOf = [](auto&& f) {
                const double t0 = juce::Time::getMillisecondCounterHiRes();
                for (int i = 0; i < 2000; ++i)
                    f();
                return (juce::Time::getMillisecondCounterHiRes() - t0) * 1000.0 / 2000.0;
            };
            const double full = timeOf([&core] { juce::ignoreUnused(core.padView(2, 0)); });
            const double row = timeOf([&core] { juce::ignoreUnused(core.padRowView(2, 0)); });
            std::printf("  (key row: padView %.2f us / padRowView %.2f us)\n", full, row);
            const auto a = core.padView(2, 0);
            const auto b = core.padRowView(2, 0);
            check(a.path == b.path && a.key == b.key && a.problem == b.problem && a.hint == b.hint && a.playing == b.playing && b.linked.isEmpty(),
                  "トラックの行の形は鎖のマークの相手だけを作らない（v1.00 の最適化）");
        }

        // チャンネルストリップとセンドへ送る量
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfSlot(1))];
        fx.on.store(true);
        fx.highPassHz.store(120.0f);
        fx.expanderRatio.store(4.0f);
        fx.compReduction.store(35.0f);
        fx.compGainDb.store(6.0f);
        fx.deEssThresholdDb.store(-33.0f);
        fx.reverbAmount.store(0.4f);
        fx.reverbSeconds.store(2.0f);
        fx.expanderOn.store(false);
        fx.gainOn.store(false);
        auto& voiceFx = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        voiceFx.reverbAmount.store(0.3f);
        voiceFx.reverbSeconds.store(0.8f);
        // v0.29 からは送る元にした列からだけ送る（仕様書 2.28）
        core.setSendSource(0, 1, true);
        p.inputSendAmount[1][0].store(0.5f);

        // 保存して読み戻す（仕様書 11.1）
        check(core.saveAs("slots"), "足したトラックを保存できる");
        core.removeSend(2);
        core.removeSend(1);
        run(700);
        check(core.sends().size() == 1 && !fx.on.load() && p.inputSendAmount[1][0].load() == 0.0f, "外すと中身も消える");
        check(fx.reverbAmount.load() == kReverbStartAmount && fx.reverbSeconds.load() == 1.5f, "外すとトラックのリバーブも初期値（強さ 60）に戻る");
        check(fx.expanderOn.load() && fx.gainOn.load(), "外すと部分の「使う」も全部使うに戻る");
        check(voiceFx.reverbAmount.load() == 0.3f, "声のリバーブは残る");
        voiceFx.reverbAmount.store(kReverbStartAmount);
        voiceFx.reverbSeconds.store(1.5f);
        check(p.slotKind[1].load() == SlotSend && p.slotKind[2].load() == SlotSend, "外すと種類も戻る");
        check(core.padView(2, 0).path.isEmpty(), "外すと音も消える");
        check(core.padView(2, 0).key.isEmpty(), "外すとキーも消える");
        // 今のセンドのミュートに、切り替えた先の効果音と同じキーを入れておく。切り替えた直後から効果音のキーが効く（v0.34 の検査 2 回目。前は 15 秒後の試し直しまで効かなかった）
        check(core.setHotkeyFor(ui::kHotkeySlotMute + 0, ui::packKeys({VK_CONTROL, VK_MENU, VK_F23})).isEmpty(), "試験の前提：センドのミュートに効果音と同じキーを入れる");
        core.switchSave("slots");
        check(waitFor([&] { return core.saves().current == "slots" && core.sends().size() == 3; }, 10000), "保存から読み戻せる");
        run(700);
        list = core.sends();
        check(list.size() == 3 && list[1].kind == SlotInput && list[2].kind == SlotPad, "種類が戻る");
        check(p.slotKind[1].load() == SlotInput && p.slotKind[2].load() == SlotPad, "音の中心の種類も戻る");
        check(fx.on.load() && fx.highPassHz.load() == 120.0f && fx.expanderRatio.load() == 4.0f && fx.compReduction.load() == 35.0f && fx.compGainDb.load() == 6.0f && fx.deEssThresholdDb.load() == -33.0f, "チャンネルストリップの値が戻る");
        check(p.inputSendAmount[1][0].load() == 0.5f, "センドへ送る量が戻る", std::to_string(p.inputSendAmount[1][0].load()) + " from " + std::to_string(list.size() > 0 && list[0].fromSlot[1]));
        check(fx.reverbAmount.load() == 0.4f && fx.reverbSeconds.load() == 2.0f, "入力のトラックのリバーブが戻る");
        check(!fx.expanderOn.load() && !fx.gainOn.load() && fx.highPassOn.load() && fx.compOn.load() && fx.deEssOn.load(), "部分の「使う」が戻る");
        check(voiceFx.reverbAmount.load() == 0.3f && voiceFx.reverbSeconds.load() == 0.8f, "声のリバーブが戻る");
        if (hasWindowsInput)
            check(core.slotInputs(1).selected == 1 && p.slotKind[1].load() == SlotInput, "選んだ入力が戻る");
        check(core.padView(2, 0).path == sound.getFullPathName() && waitFor([&] { return core.padsIdle(); }, 5000) && core.padView(2, 0).problem.isEmpty(), "ポン出しの音が戻る");
        check(core.padView(2, 0).key == "Ctrl + Alt + F23" && core.padKeyProblem(2, 0).isEmpty(), "ポン出しのキーも戻って効く", core.padView(2, 0).key.toStdString());
        check(core.padView(2, PadPlayer::kPads - 1).path == sound.getFullPathName() && core.padView(2, PadPlayer::kPads - 1).key == "Ctrl + Alt + F21" && core.padKeyProblem(2, PadPlayer::kPads - 1).isEmpty(),
              "11 行目の音とキーも戻る（仕様書 2.110）", core.padView(2, PadPlayer::kPads - 1).key.toStdString());
        main.refreshNow(0.0f);
        check(main.inputStrip(1).isVisible() && main.padStrip(2).isVisible(), "トラックも戻る");

        // 古い保存はセンドとして読む
        {
            const auto file = core.saves().current;
            juce::ignoreUnused(file);
        }

        core.switchSave(base);
        check(waitFor([&] { return core.saves().current == base && core.sends().size() == 1; }, 10000), "元のセーブデータへ戻せる");
        run(700);
        check(p.slotKind[1].load() == SlotSend && !fx.on.load(), "元の形に戻る");
        check(voiceFx.reverbAmount.load() == kReverbStartAmount, "元のセーブデータのリバーブ（初期値の 60）に戻る", std::to_string(voiceFx.reverbAmount.load()));
    }

    // 既定の再生先を読むだけで、音は出さない
    const bool startedDirect = core.okeDirect();
    core.setOkeDirect(!startedDirect);
    run(50);
    core.setOkeDirect(startedDirect);
    run(50);
    check(core.okeDirect() == startedDirect, "流し方を切り替えられる");
    const auto details = core.details();
    check(details.empty() || details[0].label.isNotEmpty(), "詳しい情報を読める");

    check(core.voiceInputs(0).items.isEmpty(), "機材を開いていなければ入力の一覧は空");
    core.setVoiceSplit(true);
    run(700);
    check(core.voiceSplit() && main.voiceStrip(1).isVisible(), "左右別にできる");
    core.setVoiceSplit(false);
    run(700);
    check(!core.voiceSplit() && !main.voiceStrip(1).isVisible(), "「1 つ」に戻せる");

    // BGM とセンドのミュートを本物の流れで通す（仕様書 5.6・5.7・11.1）
    {
        auto& p = core.params();
        const auto song = folder.getChildFile("song.wav");
        juce::WavAudioFormat wav;
        writeSound(wav, song, 48000.0, 24, 48000, 2, [](int, int i) { return 0.2f * static_cast<float>(i % 100) / 100.0f; });
        core.saveAs("no-bgm");
        check(core.songView(0).path.isEmpty() && p.bgmTransport.load() == BgmPlayer::Stopped, "最初は曲がなく止まっている");
        const int sendsBefore = static_cast<int>(core.sends().size());
        main.addSlot(SlotJukebox);
        run(50);
        check(static_cast<int>(core.sends().size()) == sendsBefore + 1 && core.sends().back().kind == SlotJukebox, "ジュークボックスを足せる");
        const int jukeboxSlot = core.sends().back().index;
        check(p.slotKind[static_cast<size_t>(jukeboxSlot)].load() == SlotJukebox, "音の中心へ種類が届く");
        check(p.bgmEqOn.load() && !p.bgmAuto.load() && !p.bgmOneLoop.load() && std::abs(gainToDb(p.bgmGain.load()) + 12.0f) < 0.01f
                  && p.bgmFadeIn.load() == 2.0f && p.bgmFadeOut.load() == 2.0f && p.bgmCrossfade.load(),
              "最初の値（EQ は ON・常に・順に・−12 dB・フェード 2 秒ずつ・クロスフェード ON・仕様書 2.136）");
        p.bgmAuto.store(true);   // ここから下は今までどおり、PC の音のミュートで自動で流す形で見る
        main.addSlot(SlotJukebox);
        run(50);
        check(static_cast<int>(core.sends().size()) == sendsBefore + 1, "2 本目は足せない");
        core.setSong(0, song.getFullPathName());
        check(waitFor([&] { return core.engineBgmReady(); }, 3000), "曲を選ぶと読める");
        run(100);
        main.refreshNow(0.0f);
        check(main.jukeboxStrip(jukeboxSlot).row(0).shownName() == "song" && core.songView(0).problem.isEmpty(), "曲の行に名前が出る", main.jukeboxStrip(jukeboxSlot).row(0).shownName().toStdString());
        check(core.songView(0).current && !core.songView(0).playing, "止まっていても今の曲が分かる");
        core.refreshSaves();
        check(core.saves().modified, "曲を変えると ＊ が付く");
        check(core.saveAs("bgm-a") && !core.saves().modified, "保存すると ＊ が消える");
        p.bgmGain.store(0.5f);
        core.refreshSaves();
        check(core.saves().modified, "音量を変えると ＊ が付く");
        core.saveCurrent();
        p.bgmAuto.store(false);
        core.refreshSaves();
        check(core.saves().modified, "自動を変えると ＊ が付く");
        p.bgmAuto.store(true);
        p.bgmOneLoop.store(true);
        core.refreshSaves();
        check(core.saves().modified, "流れ方を変えると ＊ が付く");
        p.bgmOneLoop.store(false);
        p.bgmEqOn.store(false);
        core.refreshSaves();
        check(core.saves().modified, "内蔵 EQ を変えると ＊ が付く");
        p.bgmEqOn.store(true);
        core.saveCurrent();
        core.setBgmTransport(BgmPlayer::Playing);
        core.refreshSaves();
        check(p.bgmTransport.load() == BgmPlayer::Playing && !core.saves().modified, "▶ では ＊ が付かない");

        // リミッター（仕様書 5.8）：セーブデータごとに残る
        check(p.limiterOn.load(), "リミッターは最初から ON");
        p.limiterOn.store(false);
        core.refreshSaves();
        check(core.saves().modified, "リミッターを切ると ＊ が付く");
        core.saveAs("no-limiter");
        check(core.switchSave("bgm-a") && p.limiterOn.load(), "ON のセーブデータへ切り替えると ON になる");
        check(core.switchSave("no-limiter") && !p.limiterOn.load(), "OFF のセーブデータへ切り替えると OFF になる");
        check(core.switchSave("bgm-a") && p.limiterOn.load(), "ON に戻る");

        // 音量の自動調整（仕様書 2.113）：セーブデータごとに残る。最初は OFF・−18・まだ測っていない
        check(!p.autoGainOn.load() && p.autoGainTarget.load() == -18.0f && !AutoGain::hasMeasured(p.autoGainMeasured.load()), "音量の自動調整は最初は OFF・−18・まだ測っていない");
        {
            const int restart0 = p.autoGainRestart.load();
            p.autoGainOn.store(true);
            p.autoGainTarget.store(-20.5f);
            core.setAutoGainMeasured(-23.25);
            core.refreshSaves();
            check(core.saves().modified && p.autoGainRestart.load() == restart0 + 1, "自動調整を変えると ＊ が付く・測り終えると最初の量へ移り直す");
            core.saveAs("auto-gain");
            check(core.switchSave("bgm-a") && !p.autoGainOn.load() && p.autoGainTarget.load() == -18.0f && !AutoGain::hasMeasured(p.autoGainMeasured.load()), "OFF のセーブデータへ切り替えると OFF・−18・まだ測っていない");
            const int restart1 = p.autoGainRestart.load();
            check(core.switchSave("auto-gain") && p.autoGainOn.load() && p.autoGainTarget.load() == -20.5f && std::abs(p.autoGainMeasured.load() + 23.25f) < 1e-4f && p.autoGainRestart.load() > restart1,
                  "ON のセーブデータへ切り替えると ON・目標・測った結果が戻って、最初の量へ移り直す");
            check(core.switchSave("bgm-a") && !p.autoGainOn.load(), "OFF に戻る");
        }
        // アプリの列（仕様書 2.114）：選んだアプリはセーブデータに残る
        {
            core.addSlot(SlotApp);
            int appSlot = -1;
            for (int i = 0; i < kMaxSends; ++i)
                if (p.slotKind[static_cast<size_t>(i)].load() == SlotApp)
                    appSlot = i;
            check(appSlot >= 0 && !p.monitorOn[static_cast<size_t>(sendReturnPoint(appSlot))].load() && p.stripFx[static_cast<size_t>(stripFxOfSlot(appSlot))].limiterOn.load(),
                  "アプリのトラックを足せる（モニター OFF・内蔵リミッター ON）");
            if (appSlot >= 0) {
                core.setAppColumnApp(appSlot, "discord.exe", "Discord");
                check(core.appColumn(appSlot).key == "discord.exe" && core.appColumn(appSlot).name == "Discord", "アプリを選べる");
                core.saveAs("app-column");
                check(core.switchSave("bgm-a") && core.appColumn(appSlot).key.isEmpty(), "トラックのないセーブデータへ切り替える");
                check(core.switchSave("app-column") && p.slotKind[static_cast<size_t>(appSlot)].load() == SlotApp && core.appColumn(appSlot).key == "discord.exe" && core.appColumn(appSlot).name == "Discord",
                      "アプリのトラックと選んだアプリがセーブデータに残る");
                // アプリを選び直すと ＊ が付く（v1.00 の検査 2026-11-19。付かないと切り替えで聞かれずに失われた）
                core.refreshSaves();
                check(!core.saves().modified, "試験の前提：読み込んだ直後は ＊ なし");
                core.setAppColumnApp(appSlot, "obs64.exe", "OBS");
                core.refreshSaves();
                check(core.saves().modified, "アプリを選び直すと ＊ が付く");
                core.setAppColumnApp(appSlot, "discord.exe", "Discord");
                // 全ミュート（休憩）でアプリのトラックも配信から消える（仕様書 2.114）
                const auto appMute = static_cast<size_t>(appSlot);
                const bool mutedBefore = p.sendMutes[appMute].load();
                core.setBreak(true);
                check(p.sendMutes[appMute].load(), "全ミュートでアプリのトラックもミュートになる");
                core.setBreak(false);
                check(p.sendMutes[appMute].load() == mutedBefore, "全ミュートを戻すとアプリのトラックも前のミュートに戻る");
                check(core.switchSave("bgm-a"), "戻る");
            }
        }
        core.setBgmTransport(BgmPlayer::Playing);

        // 切り替え：曲が変わると止まる。同じ曲なら流したまま
        p.sendMutes[0].store(true);
        check(core.switchSave("no-bgm"), "曲のないセーブデータへ切り替える");
        check(core.songView(0).path.isEmpty() && p.bgmTransport.load() == BgmPlayer::Stopped && !p.bgmAuto.load(), "曲が外れて止まる。自動も戻る");
        check(p.slotKind[static_cast<size_t>(jukeboxSlot)].load() == SlotSend, "ジュークボックスのトラックも消える");
        check(std::abs(gainToDb(p.bgmGain.load()) + 12.0f) < 0.01f, "音量も戻る");
        check(!p.sendMutes[0].load(), "センドのミュートも切り替えた先のもの（ミュートなしで保存）になる（仕様書 2.128）");
        p.sendMutes[0].store(false);
        check(core.switchSave("bgm-a"), "曲のあるセーブデータへ切り替える");
        check(core.songView(0).path == song.getFullPathName() && p.bgmAuto.load() && std::abs(p.bgmGain.load() - 0.5f) < 1e-5f && p.bgmEqOn.load(), "曲と自動と音量と EQ が戻る");
        check(p.slotKind[static_cast<size_t>(jukeboxSlot)].load() == SlotJukebox, "ジュークボックスのトラックも戻る");
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "切り替えただけでは流れない");
        core.saveAs("bgm-b");
        core.setBgmTransport(BgmPlayer::Playing);
        check(core.switchSave("bgm-a") && p.bgmTransport.load() == BgmPlayer::Playing, "同じ曲なら流したまま");
        core.setBgmTransport(BgmPlayer::Stopped);

        // 自動が ON でPC の音がミュート中に曲が変わったら、新しい曲を流す。
        // ミュートはセーブデータの切り替えで切り替えた先のものになる（仕様書 2.128）ので、切り替えた後にミュートする
        core.switchSave("no-bgm");
        p.okeMute.store(true);
        main.addSlot(SlotJukebox);
        run(50);
        p.bgmAuto.store(true);
        core.setSong(0, song.getFullPathName());
        check(p.bgmTransport.load() == BgmPlayer::Playing, "自動でミュート中なら新しい曲を流す");
        p.okeMute.store(false);
        core.setBgmTransport(BgmPlayer::Stopped);
        p.bgmAuto.store(false);
        core.setSong(0, {});
        core.saveCurrent();

        // 見つからない曲
        const auto later = folder.getChildFile("later.wav");
        core.setSong(0, later.getFullPathName());
        check(waitFor([&] { return core.songView(0).problem == ja("見つかりません"); }, 3000), "ない曲は「見つかりません」と出る", core.songView(0).problem.toStdString());
        run(100);
        writeSound(wav, later, 48000.0, 24, 48000, 2, [](int, int) { return 0.1f; });
        core.setBgmTransport(BgmPlayer::Playing);
        check(waitFor([&] { return core.songView(0).problem.isEmpty() && core.engineBgmReady(); }, 3000), "▶ でもう一度探す");
        // 行の操作
        const auto second = folder.getChildFile("song2.wav");
        writeSound(wav, second, 48000.0, 24, 48000, 2, [](int, int) { return 0.05f; });
        core.addSongs(1, {second.getFullPathName()});
        check(waitFor([&] { return core.songView(1).path == second.getFullPathName(); }, 1000), "何曲でも入る");
        run(100);
        core.jumpToSong(1);
        check(p.bgmTransport.load() == BgmPlayer::Playing && waitFor([&] { return core.songNowPlaying() == 1; }, 3000), "行を押すとその曲へ飛んで流す");
        core.nextSong();
        check(waitFor([&] { return core.songNowPlaying() == 0; }, 3000), "次の曲へ進める");
        core.previousSong();
        check(waitFor([&] { return core.songNowPlaying() == 1; }, 3000), "前の曲へ戻れる");
        core.setSong(1, {});
        core.setBgmTransport(BgmPlayer::Stopped);

        // 休憩（仕様書 10.11）
        check(p.bgmAuto.load() == false, "試験の前提：自動ではない");
        core.addSlot(SlotSend);
        int breakSend = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotSend)
                breakSend = s.index;
        check(breakSend >= 0, "試験の前提：センドがある");
        const auto breakIndex = static_cast<size_t>(juce::jmax(0, breakSend));
        check(std::abs(p.sendAmount[0][breakIndex].load() - 0.25118864f) < 1e-6f && p.monitorOn[static_cast<size_t>(sendReturnPoint(static_cast<int>(breakIndex)))].load(), "足したセンドは声から −12 dB で送ってモニターの行も点灯");
        core.setBreak(true);
        check(p.voiceMutes[0].load() && p.okeMute.load() && p.sendMutes[breakIndex].load() && core.onBreak(), "休憩で声とセンドと PC の音がミュートになる");
        core.setBreak(false);
        check(!p.voiceMutes[0].load() && !p.okeMute.load() && !p.sendMutes[breakIndex].load() && !core.onBreak(), "もう一度で戻る");
        core.removeSend(breakSend);

        // 別の出力（仕様書 8.4）。ASIO を開いていないので無音しか出ない
        {
            auto outputs = core.extraOutputs();
            check(outputs.items.size() >= 1 && outputs.items[0] == ja("なし") && outputs.selected == 0, "最初は「なし」", outputs.items.joinIntoString(" / ").toStdString());
            const auto all = PcCapture::listEndpoints();
            check(p.extraActive.load() == false, "最初は別の出力へ何も送らない");
            if (outputs.items.size() >= 3) {
                // 直接流しているときは、既定の再生先が一覧に出ない
                if (core.okeDirect()) {
                    const auto defaultId = PcCapture::currentDefaultEndpoint();
                    juce::String defaultName;
                    for (const auto& e : all)
                        if (e.id == defaultId)
                            defaultName = e.name;
                    check(defaultName.isNotEmpty() && outputs.items.indexOf(defaultName) < 0, "既定の再生先は一覧に出ない", defaultName.toStdString());
                }
                check(outputs.items.size() <= static_cast<int>(all.size()) + 1, "一覧は再生デバイスの数を超えない");
                const auto target = outputs.items[1];
                core.selectExtraOutput(1);
                check(core.extraOutputName() == target && p.extraActive.load(), "選ぶと名前が出る", target.toStdString());
                check(waitFor([&] { return core.extraConnected(); }, 3000), "選んだ再生デバイスへつながる", core.extraOutputProblem().toStdString());
                outputs = core.extraOutputs();
                check(outputs.selected == 1, "一覧で選ばれている");

                // PC の音の受け取りを同じ再生先にすると、ループになるので止める
                const bool wasDirect = core.okeDirect();
                core.setOkeDirect(false);
                core.refreshOkeInputs();
                const auto okes = core.okeInputs();
                const int same = okes.items.indexOf(target);
                const int keep = okes.selected;
                check(same >= 0, "試験の前提：同じ再生先を選べる");
                if (same >= 0) {
                    core.selectOkeInput(same);
                    check(waitFor([&] { return core.extraOutputProblem() == ja("ループになるので止めました"); }, 2000), "同じ再生先を受け取るとループを止める", core.extraOutputProblem().toStdString());
                    check(!p.extraActive.load(), "止めている間は送らない");
                    run(350);   // 箱は 0.2 秒ごとに読み直す
                    check(main.monitor().extraOutput().shownProblem().isNotEmpty(), "箱に理由が出る");
                    check(core.extraOutputs().items.indexOf(target) < 0, "受け取っている再生先は一覧に出ない");
                    if (keep >= 0)
                        core.selectOkeInput(keep);
                }
                core.setOkeDirect(wasDirect);
                core.extraOutputs();
                core.selectExtraOutput(0);
                check(core.extraOutputName().isEmpty() && !p.extraActive.load(), "「なし」で止まる");
                check(waitFor([&] { return !core.extraConnected(); }, 2000), "再生デバイスを閉じる");

                // 設定に残る
                core.extraOutputs();
                core.selectExtraOutput(1);
                core.setExtraSend(ui::MixerModel::ExtraSend::Voice);
                const auto voiceOnly = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
                check(voiceOnly != nullptr && voiceOnly->getStringAttribute("extraName") == target && voiceOnly->getBoolAttribute("extraVoiceOnly") && core.params().extraVoiceOnly.load(), "声だけが設定に残る（仕様書 2.71）");
                check(voiceOnly != nullptr && !voiceOnly->hasAttribute("extraWithInputs"), "やめた「声と入力のトラック」は書かない（2.86）");
                core.setExtraSend(ui::MixerModel::ExtraSend::Master);
                core.extraOutputs();
                core.selectExtraOutput(0);
            } else {
                std::puts("  skip 別の出力の実物（再生デバイスが足りない）");
            }
        }

        // センドを外すとミュートも消える
        main.addSlot(SlotSend);
        run(50);
        const int addedSend = core.sends().back().index;
        p.sendMutes[static_cast<size_t>(addedSend)].store(true);
        core.removeSend(addedSend);
        check(waitFor([&] { return !p.sendMutes[static_cast<size_t>(addedSend)].load(); }, 3000), "センドを外すとミュートも消える");

        // 次の起動へ持ち越すもの
        p.sendMutes[0].store(true);
        p.okeMute.store(true);
        core.setBgmTransport(BgmPlayer::Playing);
        run(1300);
        {
            const auto session = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
            bool found = false;
            for (auto* send : session->getChildByName("SENDS")->getChildWithTagNameIterator("SEND"))
                for (auto* saved : send->getChildWithTagNameIterator("SONG"))
                    found = found || saved->getStringAttribute("path") == later.getFullPathName();
            check(found, "曲の場所が自動保存に入る");
        }
    }

    core.switchSave("a");
    {
        // 次の起動へ渡す形にしておく（reopen で確かめる）
        auto& p = core.params();
        main.addSlot(SlotJukebox);
        run(50);
        core.setSong(0, folder.getChildFile("later.wav").getFullPathName());
        p.bgmAuto.store(true);   // 足したときは「常に」（仕様書 2.136）。自動が次の起動へ戻るかも reopen で見る
        p.bgmMute.store(true);
        p.sendMutes[0].store(true);
        p.okeMute.store(true);
        core.setBgmTransport(BgmPlayer::Playing);
    }
    core.shutDown();
    check(!folder.getChildFile("running.flag").existsAsFile(), "正常に終わる");
    check(juce::XmlDocument::parse(folder.getChildFile("session.xml"))->getStringAttribute("saveName") == "a", "開いているものを覚えている");
}

// 録音機（仕様書 2.49）。音のスレッドの代わりをここでやる
void tapeMachine()
{
    std::puts("録音機（仕様書 2.49）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-tape");
    folder.deleteRecursively();
    TapeRing ring;
    BgmPlayer player(0.008);
    std::atomic<int> transport{BgmPlayer::Paused};
    player.prepare(48000.0);
    const auto valueL = [](juce::int64 i) { return static_cast<float>(std::sin(static_cast<double>(i) * 0.01) * 0.6); };
    const auto valueR = [](juce::int64 i) { return static_cast<float>(std::cos(static_cast<double>(i) * 0.013) * 0.4); };
    // 音のスレッドの代わり：録る音を入れる
    const auto pushFrames = [&](juce::int64 start, int frames) {
        std::vector<float> l(256), r(256);
        for (int done = 0; done < frames; done += 256) {
            const int n = juce::jmin(256, frames - done);
            for (int i = 0; i < n; ++i) {
                l[static_cast<size_t>(i)] = valueL(start + done + i);
                r[static_cast<size_t>(i)] = valueR(start + done + i);
            }
            ring.push(l.data(), r.data(), n);
        }
    };
    {
        TapeMachine tape(ring, player, transport);
        tape.start(folder);
        check(tape.view().state == TapeMachine::Empty && !tape.hasUnsaved(), "最初は空");
        check(tape.record().isNotEmpty() && tape.view().state == TapeMachine::Empty, "機材が動いていなければ録れない", tape.view().problem.toStdString());
        tape.setDeviceRate(48000.0);
        check(tape.record().isEmpty() && tape.view().state == TapeMachine::Recording && tape.hasUnsaved(), "● で録り始める");
        check(waitFor([&] { return ring.enabled.load(); }, 3000), "録る準備ができる");
        pushFrames(0, 96000);
        check(waitFor([&] { return tape.view().length >= 1.99; }, 5000), "録った長さが増える", std::to_string(tape.view().length));
        tape.stop();
        check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "■ で止まる");
        check(!ring.enabled.load(), "止めたら音のスレッドは何もしない");
        const auto file = tape.tapeFile();
        check(file.existsAsFile() && file.getParentDirectory() == folder, "一時ファイルは決めた場所", file.getFullPathName().toStdString());
        check(std::abs(tape.view().length - 2.0) < 1e-6 && !tape.view().gap && !tape.view().saved, "長さは 2 秒で、欠けていない", std::to_string(tape.view().length));
        {
            // WAV の中身
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(file), true));
            check(reader != nullptr && reader->lengthInSamples == 96000 && reader->sampleRate == 48000.0 && reader->bitsPerSample == 24 && reader->numChannels == 2, "48 kHz・24 bit・ステレオの WAV");
            if (reader != nullptr) {
                juce::AudioBuffer<float> buffer(2, 96000);
                reader->read(&buffer, 0, 96000, 0, true, true);
                double worst = 0.0;
                for (int i = 0; i < 96000; ++i) {
                    worst = juce::jmax(worst, static_cast<double>(std::abs(buffer.getSample(0, i) - valueL(i))));
                    worst = juce::jmax(worst, static_cast<double>(std::abs(buffer.getSample(1, i) - valueR(i))));
                }
                check(worst < 3.0e-7, "入れた音と 24 bit の精度で同じ", std::to_string(worst));
            }
        }

        // 再生
        std::vector<float> l(256), r(256);
        const auto pullFrames = [&](int frames) {
            for (int done = 0; done < frames; done += 256)
                player.pull(l.data(), r.data(), 256, transport.load());
        };
        check(waitFor([&] { return player.buffered() > 0; }, 3000), "再生の用意ができる");
        tape.togglePlay();
        check(tape.view().state == TapeMachine::Playing && transport.load() == BgmPlayer::Playing, "▶ で再生する");
        check(waitFor([&] { return player.buffered() >= 40000; }, 3000), "先読みする");
        pullFrames(25600);
        juce::int64 at = static_cast<juce::int64>(25600 - 256);
        bool same = true;
        for (int i = 0; i < 256; ++i)
            same = same && std::abs(l[static_cast<size_t>(i)] - valueL(at + i)) < 1.0e-6f && std::abs(r[static_cast<size_t>(i)] - valueR(at + i)) < 1.0e-6f;
        check(same, "録った音がそのまま聞こえる", std::to_string(l[0]) + " / " + std::to_string(valueL(at)));
        check(std::abs(tape.view().position - 25600.0 / 48000.0) < 0.001, "位置が進む", std::to_string(tape.view().position));

        // ◀◀ で戻す
        tape.seek(-0.25);
        const double wanted = 25600.0 / 48000.0 - 0.25;
        check(std::abs(tape.view().position - wanted) < 0.001, "押すとすぐ位置が変わる", std::to_string(tape.view().position));
        check(waitFor([&] { pullFrames(256); return std::abs(tape.view().position - wanted) < 0.1 && player.buffered() > 2000; }, 3000), "戻した位置から続ける", std::to_string(tape.view().position));

        // 最後まで聞くと止まる
        const auto startedEnd = juce::Time::getMillisecondCounter();
        while (tape.view().state == TapeMachine::Playing && juce::Time::getMillisecondCounter() - startedEnd < 8000) {
            pullFrames(2560);
            juce::Thread::sleep(1);
        }
        check(tape.view().state == TapeMachine::Stopped && transport.load() == BgmPlayer::Paused, "最後まで聞くと止まる");
        check(tape.view().position >= tape.view().length - 0.02, "位置は最後", std::to_string(tape.view().position));
        tape.togglePlay();
        check(waitFor([&] { pullFrames(256); return tape.view().position < 0.5 && player.buffered() > 0; }, 3000), "最後まで聞いた後の ▶ は頭から", std::to_string(tape.view().position));
        tape.stop();
        check(tape.view().state == TapeMachine::Stopped && transport.load() == BgmPlayer::Paused, "■ で再生も止まる");
        pullFrames(5120);

        // 保存
        check(tape.hasUnsaved(), "保存するまでは聞く");
        const auto bad = juce::File("Z:\\unleashing-no-such-folder\\tape.wav");
        tape.save(bad);
        check(waitFor([&] { return !tape.view().saving; }, 5000) && tape.view().problem.isNotEmpty() && !tape.view().saved, "保存できなければ理由を出す", tape.view().problem.toStdString());
        const auto target = folder.getChildFile("saved.wav");
        tape.save(target);
        check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().saved && tape.view().problem.isEmpty(), "保存できる");
        check(target.getSize() == file.getSize() && !folder.getChildFile("saved.wav.part").exists(), "全部写して途中のファイルを残さない", std::to_string(target.getSize()));
        check(!tape.hasUnsaved(), "保存したら聞かない");
        {
            // 上書きに失敗しても前の保存を消さない。消してから名前を付けると両方なくなった（0.31 の検査）
            const auto before = target.getSize();
            const auto probe = folder.getChildFile("saved.wav.lockprobe");
            juce::ignoreUnused(probe);
            target.appendText("old");
            const auto locked = target.getSize();
            HANDLE lock = CreateFileW(target.getFullPathName().toWideCharPointer(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            check(lock != INVALID_HANDLE_VALUE, "試験の前提：保存先を掴める");
            tape.save(target);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().problem.isNotEmpty(), "置き換えられなければ理由を出す", tape.view().problem.toStdString());
            if (lock != INVALID_HANDLE_VALUE)
                CloseHandle(lock);
            check(target.getSize() == locked && !folder.getChildFile("saved.wav.part").exists(), "前の保存はそのまま残る", std::to_string(before));
            tape.save(target);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().saved && target.getSize() == file.getSize(), "掴まれなくなれば上書きできる");
        }
        {
            // 保存先の空きが足りなければ写さない。前は書けなくなるまで写して、保存先のドライブの空きを 0 にした（最終チェック 1 回目の E6）
            const auto tight = folder.getChildFile("tight.wav");
            const auto tightPart = folder.getChildFile("tight.wav.part");
            const auto lowSpace = ja("空きが足りないので保存できませんでした");
            tape.freeBytesForTest = [&](const juce::File&) { return file.getSize() / 2; };   // テープの半分しか空いていない
            tape.save(tight);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().problem == lowSpace, "空きが足りなければ写さずに理由を出す", tape.view().problem.toStdString());
            check(!tight.exists() && !tightPart.exists(), "空きが足りなければ書き始めない");
            // テープは入っても、余裕（録音と同じ 200 MB）が残らなければ写さない
            tape.freeBytesForTest = [&](const juce::File&) { return file.getSize() + TapeMachine::kMinFreeBytes - 1; };
            tape.save(tight);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().problem == lowSpace && !tight.exists() && !tightPart.exists(), "テープの大きさと余裕より少なければ写さない",
                  tape.view().problem.toStdString());
            // 写している間にほかのアプリが空きを使って、余裕を切ったら止めて書きかけを消す
            std::atomic<int> asked{0};
            tape.freeBytesForTest = [&](const juce::File&) { return asked.fetch_add(1) == 0 ? (juce::int64(1) << 40) : TapeMachine::kMinFreeBytes - 1; };
            tape.save(tight);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().problem == lowSpace && !tight.exists() && !tightPart.exists() && asked.load() >= 2,
                  "写している間に余裕を切ったら止めて書きかけを消す", tape.view().problem.toStdString() + " / " + std::to_string(asked.load()));
            // 空きがあれば今までどおり保存できる
            tape.freeBytesForTest = [&](const juce::File&) { return juce::int64(1) << 40; };
            tape.save(tight);
            check(waitFor([&] { return !tape.view().saving; }, 10000) && tape.view().problem.isEmpty() && tight.getSize() == file.getSize() && !tightPart.exists(), "空きがあれば保存できる");
            tape.freeBytesForTest = nullptr;
            tight.deleteFile();
        }

        // 録っている途中でレートが変わったら止める
        check(tape.record().isEmpty(), "新しく録れる");
        check(waitFor([&] { return ring.enabled.load(); }, 3000), "前のテープを消して録り始める");
        check(tape.view().length < 0.1, "前のテープの長さは消える");
        pushFrames(1000, 48000);
        check(waitFor([&] { return tape.view().length >= 0.99; }, 5000), "2 本目も録れる");
        tape.setDeviceRate(44100.0);
        check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000) && tape.view().problem.isNotEmpty(), "レートが変わったら止めて知らせる", tape.view().problem.toStdString());

        // 違うレートで聞く。長さは同じ時間
        check(waitFor([&] { return player.buffered() > 0; }, 3000), "違うレートでも読める");
        tape.togglePlay();
        juce::int64 heard = 0;
        const auto startedRate = juce::Time::getMillisecondCounter();
        while (tape.view().state == TapeMachine::Playing && juce::Time::getMillisecondCounter() - startedRate < 8000) {
            const int available = juce::jmin(player.buffered(), 2560);
            if (available > 0) {
                std::vector<float> ll(static_cast<size_t>(available)), rr(static_cast<size_t>(available));
                player.pull(ll.data(), rr.data(), available, transport.load());
                heard += available;
            }
            juce::Thread::sleep(1);
        }
        check(std::abs(static_cast<double>(heard) - 44100.0) < 200.0, "1 秒のテープを 44.1 kHz で聞くと 44100 サンプル", std::to_string(heard));

        // あふれたら印を出す。音は止めない
        tape.setDeviceRate(48000.0);
        check(tape.record().isEmpty() && waitFor([&] { return ring.enabled.load(); }, 3000), "もう一度録れる");
        std::vector<float> tooMuch(TapeRing::kCapacity + 16, 0.1f);
        ring.push(tooMuch.data(), tooMuch.data(), static_cast<int>(tooMuch.size()));
        check(waitFor([&] { return tape.view().gap; }, 3000), "あふれたら「一部が欠けています」");
        pushFrames(0, 4800);
        // 途中でも WAV の頭が 5 秒ごとに書き直される。落ちても読める
        pushFrames(4800, 4800);
        juce::Thread::sleep(5400);
        const auto copy = folder.getChildFile("crash-copy").getChildFile("unleashing-tape.wav");
        copy.getParentDirectory().createDirectory();
        tape.tapeFile().copyFileTo(copy);
        tape.stop();
        check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "止まる");
        {
            TapeRing ring2;
            BgmPlayer player2(0.008);
            std::atomic<int> transport2{BgmPlayer::Paused};
            player2.prepare(48000.0);
            TapeMachine again(ring2, player2, transport2);
            again.start(copy.getParentDirectory());
            check(waitFor([&] { return again.view().state == TapeMachine::Stopped; }, 3000) && again.view().length > 0.15, "落ちた後でも読める", std::to_string(again.view().length));
            check(again.hasUnsaved(), "落ちた後のテープは保存していない扱い");
            again.shutDown(true);
            check(!copy.exists(), "消して終われる");
        }
        tape.shutDown(false);
        check(file.existsAsFile(), "保存せずに Windows の終了などで閉じたらテープを残す");
    }
    {
        // 残ったテープを次の起動で読む
        TapeMachine tape(ring, player, transport);
        tape.start(folder);
        check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000) && tape.view().length > 0.0 && tape.hasUnsaved(), "次の起動で残ったテープを読む", std::to_string(tape.view().length));
        tape.shutDown(true);
        check(!folder.getChildFile("unleashing-tape.wav").exists(), "「保存せずに終わる」で消す");
    }
    // 頭と中身がずれたテープ（仕様書 2.49）。書き込みの失敗や PC の電源断で起きる。消さずに、書けた分を読む
    {
        const auto wavFile = folder.getChildFile("repair").getChildFile("unleashing-tape.wav");
        wavFile.getParentDirectory().createDirectory();
        const auto writeWav = [&](int frames) {
            wavFile.deleteFile();
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream>(wavFile);
            auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}.withSampleRate(48000.0).withNumChannels(2).withBitsPerSample(24));
            juce::AudioBuffer<float> buffer(2, frames);
            for (int i = 0; i < frames; ++i) {
                buffer.setSample(0, i, valueL(i));
                buffer.setSample(1, i, valueR(i));
            }
            writer->writeFromAudioSampleBuffer(buffer, 0, frames);
        };
        const auto readFrames = [&]() -> juce::int64 {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(wavFile), true));
            return reader != nullptr ? reader->lengthInSamples : -1;
        };
        const auto cutTo = [&](juce::int64 size) {
            juce::MemoryBlock data;
            wavFile.loadFileAsData(data);
            data.setSize(static_cast<size_t>(size));
            wavFile.replaceWithData(data.getData(), data.getSize());
        };
        const auto openFresh = [&](auto&& body) {
            TapeRing ring2;
            BgmPlayer player2(0.008);
            std::atomic<int> transport2{BgmPlayer::Paused};
            player2.prepare(48000.0);
            TapeMachine again(ring2, player2, transport2);
            again.start(wavFile.getParentDirectory());
            body(again);
            again.shutDown(true);
        };

        writeWav(48000);
        const auto fullSize = wavFile.getSize();
        const auto headerSize = fullSize - 48000 * 6;
        check(readFrames() == 48000 && TapeMachine::repairHeader(wavFile) == 48000 && wavFile.getSize() == fullSize, "正しいテープはそのまま");

        // 頭の方が長い：書き込みの失敗。JUCE はこのままだと 0 サンプルと読む
        cutTo(fullSize - 6 * 1000 - 3);
        check(readFrames() <= 0, "試験の前提：頭より短いファイルは読めない", std::to_string(readFrames()));
        check(TapeMachine::repairHeader(wavFile) == 47000 - 1 && readFrames() == 47000 - 1, "頭をファイルの長さに合わせると読める。切れたフレームは数えない", std::to_string(readFrames()));
        {
            juce::WavAudioFormat wav;
            std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(wavFile), true));
            juce::AudioBuffer<float> buffer(2, 1000);
            reader->read(&buffer, 0, 1000, 40000, true, true);
            double worst = 0.0;
            for (int i = 0; i < 1000; ++i)
                worst = juce::jmax(worst, static_cast<double>(std::abs(buffer.getSample(0, i) - valueL(40000 + i))));
            check(worst < 3.0e-7, "残った分の音は同じ", std::to_string(worst));
        }

        // 次の起動でも消さない
        writeWav(48000);
        cutTo(fullSize - 6 * 1000);
        openFresh([&](TapeMachine& again) {
            check(waitFor([&] { return again.view().state == TapeMachine::Stopped; }, 3000) && std::abs(again.view().length - 47000.0 / 48000.0) < 1e-6, "短くなったテープも次の起動で読む（消さない）", std::to_string(again.view().length));
        });

        // 頭の方が短い：落ちる前の 5 秒に書いた分。全部取り戻す
        writeWav(48000);
        {
            juce::FileOutputStream out(wavFile);
            out.setPosition(headerSize - 4);
            out.writeInt(0);
            out.setPosition(4);
            out.writeInt(static_cast<int>(headerSize - 8));
        }
        openFresh([&](TapeMachine& again) {
            check(waitFor([&] { return again.view().state == TapeMachine::Stopped; }, 3000) && std::abs(again.view().length - 1.0) < 1e-6, "頭に 0 と書いてあるテープも全部読む（5 秒より短い録音も残る）", std::to_string(again.view().length));
        });

        // 音がなければ空
        writeWav(48000);
        cutTo(headerSize);
        check(TapeMachine::repairHeader(wavFile) == 0, "音がなければ 0");
        openFresh([&](TapeMachine& again) {
            juce::Thread::sleep(300);
            check(again.view().state == TapeMachine::Empty && !wavFile.exists(), "音のないテープは片付ける");
        });

        // WAV でなければ何もしない
        wavFile.replaceWithText("not a wav");
        check(TapeMachine::repairHeader(wavFile) == -1 && wavFile.getSize() == 9, "WAV でなければ触らない");

        // 4 GB を超えたテープの形（RF64）。ds64 の長さを直す
        {
            wavFile.deleteFile();
            juce::FileOutputStream out(wavFile);
            const auto name = [](const char* text) { return static_cast<int>(juce::ByteOrder::littleEndianInt(text)); };
            out.writeInt(name("RF64"));
            out.writeInt(-1);
            out.writeInt(name("WAVE"));
            out.writeInt(name("ds64"));
            out.writeInt(28);
            out.writeInt64(9999999999ll);
            out.writeInt64(9999999960ll);   // 実際より長い
            out.writeRepeatedByte(0, 12);
            out.writeInt(name("fmt "));
            out.writeInt(16);
            out.writeShort(1);
            out.writeShort(2);
            out.writeInt(48000);
            out.writeInt(48000 * 6);
            out.writeShort(6);
            out.writeShort(24);
            out.writeInt(name("data"));
            out.writeInt(-1);
            out.writeRepeatedByte(0x11, 6000);
            out.flush();
        }
        check(TapeMachine::repairHeader(wavFile) == 1000, "RF64 のテープのフレーム数を数える");
        {
            juce::FileInputStream in(wavFile);
            in.setPosition(20);
            const auto riff = in.readInt64();
            const auto data = in.readInt64();
            check(data == 6000 && riff == 80 - 8 + 6000, "RF64 のテープは ds64 の長さを直す", std::to_string(data));
        }
        wavFile.deleteFile();
    }
    {
        // 一時ファイルへの保存・録れないときに前のテープを残す・● と ■ を続けて押す・置き場を変えた後で落ちる
        TapeRing ring2;
        BgmPlayer player2(0.008);
        std::atomic<int> transport2{BgmPlayer::Paused};
        player2.prepare(48000.0);
        const auto folderA = folder.getChildFile("place-a");
        const auto folderB = folder.getChildFile("place-b");
        {
            TapeMachine tape(ring2, player2, transport2);
            tape.start(folderA);
            tape.setDeviceRate(48000.0);
            tape.record();
            check(waitFor([&] { return ring2.enabled.load(); }, 3000), "録り始める");
            std::vector<float> one(4800, 0.25f);
            ring2.push(one.data(), one.data(), 4800);
            tape.stop();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "止まる");

            tape.save(tape.tapeFile());
            check(!tape.view().saved && !tape.view().saving && tape.view().problem.isNotEmpty() && tape.hasUnsaved(), "一時ファイルそのものへは保存しない", tape.view().problem.toStdString());

            // 置き場が作れないときは前のテープを消さない
            const auto length = tape.view().length;
            const auto tapeA = tape.tapeFile();
            folder.getChildFile("not-a-folder").replaceWithText("x");
            tape.setFolder(folder.getChildFile("not-a-folder"));
            tape.record();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000) && tape.view().problem.isNotEmpty(), "録れないときは止まった形に戻す", tape.view().problem.toStdString());
            check(tapeA.existsAsFile() && std::abs(tape.view().length - length) < 1e-9 && tape.hasUnsaved(), "録れないときは前のテープを残す", std::to_string(tape.view().length));

            // ● と ■ を間を置かずに押しても、見えない録音が残らない
            tape.setFolder(folderA);
            for (int i = 0; i < 40; ++i) {
                tape.record();
                tape.stop();
                juce::Thread::sleep(i % 4 == 0 ? 3 : 0);
                waitFor([&] { return tape.view().state != TapeMachine::Recording; }, 3000);
            }
            check(tape.view().state != TapeMachine::Recording && !ring2.enabled.load(), "● と ■ を続けて押しても録音が残らない");

            // 新しく録る。置き場を変えて、保存せずに閉じる
            tape.record();
            check(waitFor([&] { return ring2.enabled.load(); }, 3000), "録り直す");
            ring2.push(one.data(), one.data(), 4800);
            tape.stop();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "止まる");
            tape.setFolder(folderB);
            tape.shutDown(false);
        }
        {
            TapeMachine tape(ring2, player2, transport2);
            tape.start(folderB, folderA);
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000) && tape.tapeFile().getParentDirectory() == folderA, "置き場を変えた後で落ちても前の置き場のテープを読む", tape.tapeFile().getFullPathName().toStdString());
            tape.setDeviceRate(48000.0);
            tape.record();
            check(waitFor([&] { return ring2.enabled.load(); }, 3000) && tape.tapeFile().getParentDirectory() == folderB && !folderA.getChildFile("unleashing-tape.wav").exists(), "新しく録ると今の置き場へ移る");
            tape.stop();
            waitFor([&] { return tape.view().state != TapeMachine::Recording; }, 3000);
            tape.shutDown(true);
        }
    }
    {
        // 空きが足りない所や作れない所では録れない
        TapeRing ringBad;
        BgmPlayer playerBad(0.008);
        std::atomic<int> transportBad{BgmPlayer::Paused};
        TapeMachine tape(ringBad, playerBad, transportBad);
        tape.start(juce::File("Z:\\unleashing-no-such-folder"));
        tape.setDeviceRate(48000.0);
        tape.record();
        check(waitFor([&] { return tape.view().state == TapeMachine::Empty; }, 3000) && tape.view().problem.isNotEmpty() && !ringBad.enabled.load(), "作れない場所では録らずに理由を出す", tape.view().problem.toStdString());
    }
    folder.deleteRecursively();
}

// 0.31 の修正
void fixes031()
{
    std::puts("0.31 の修正");
    const auto base = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-031");
    base.deleteRecursively();

    // A1・C7：前回の案内に答えずに Windows が終わっても、セッションを空で上書きしない。理由も残る
    {
        const auto folder = base.getChildFile("crash");
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            core.addSlot(SlotSend);
            core.renameSend(core.sends()[0].index, "keep-me");
            core.shutDown();
        }
        const auto file = folder.getChildFile("session.xml");
        const auto before = file.loadFileAsString();
        check(before.contains("keep-me"), "試験の前提：保存がある");
        {
            CrashMarker marker(folder);
            marker.markRunning();
            marker.markLoading("Crasher");
        }
        {
            AppCore core(folder, false);
            check(core.lastRun().wasUnclean && core.lastRun().loadingPlugin == "Crasher", "試験の前提：前回の案内が出る");
            core.saveForWindowsExit();
            check(file.loadFileAsString() == before, "案内の間に Windows が終わってもセッションを上書きしない");
            check(CrashMarker(folder).inspectLastRun().wasUnclean, "案内の間に Windows が終わっても次の起動でまた案内する");
            core.shutDown();
        }
        const auto next = CrashMarker(folder).inspectLastRun();
        check(next.wasUnclean && next.loadingPlugin == "Crasher", "案内に答えずに閉じたら、次の起動で同じ案内を出す（落ちた VST の名前も残る）", next.loadingPlugin.toStdString());
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(true);
            check(!CrashMarker(folder).inspectLastRun().loadingPlugin.contains("Crasher"), "案内に答えて起動すると前の理由を消す");
            core.saveForWindowsExit();
            check(file.loadFileAsString().contains("keep-me"), "起動の後の Windows の終了では保存する");
            check(!CrashMarker(folder).inspectLastRun().wasUnclean, "起動の後の Windows の終了は正常な終了にする");
            core.shutDown();
        }
    }

    // A2：親を亡くしたプロセスを、番号が重なった子プロセスの子に数えない
    {
        const std::vector<std::pair<DWORD, DWORD>> all{{100, 999}, {200, 100}, {300, 999}, {400, 300}, {500, 111}};
        const std::map<DWORD, ULONGLONG> born{{999, 50}, {100, 60}, {200, 70}, {300, 10}, {400, 20}, {500, 5}};
        const auto startOf = [&](DWORD pid) {
            const auto it = born.find(pid);
            return it != born.end() ? it->second : ULONGLONG(0);
        };
        const auto tree = treeOf(999, all, startOf);
        check(tree.count(100) != 0 && tree.count(200) != 0, "本当の子と孫は数える");
        check(tree.count(300) == 0 && tree.count(400) == 0 && tree.count(500) == 0, "親より先に起動したプロセスは子に数えない（番号の使い回し）");
    }

    // A3：音のスレッドの空回りを見つける
    {
        check(!AppCore::isSpinning(375, 1.0, 48000.0, 128), "ふだんの速さは空回りではない");
        check(!AppCore::isSpinning(500, 1.0, 48000.0, 128), "少し速いくらいは空回りではない");
        check(AppCore::isSpinning(50000, 1.0, 48000.0, 128), "本来の何倍も回ると空回り");
        check(AppCore::isSpinning(340, 1.0, 48000.0, 480), "負荷が重くて 3 倍に届かない空回りも見つける");
        check(AppCore::isStarving(1, 1.0, 48000.0, 480) && !AppCore::isStarving(90, 1.0, 48000.0, 480), "機材が受け取らなくなったのを見つける");
        {
            MixerEngine::LatencyInfo i;
            i.li = 2400 + 240;
            i.extra = 240;
            i.k = 100;
            i.kInput = 50;
            check(AppCore::directLatencyFor(5000, i) == 5000 - 2400 - 50, "直接の測定値から引くのは音切れで増えた分を除いた遅れ");
        }
    }

    // C15：3〜5 ch の再生デバイスを畳む
    {
        const float frame[5] = {0.1f, 0.2f, 0.4f, 0.8f, 0.6f};
        float l = 0.0f, r = 0.0f;
        const float k = 0.70710678f;
        PcCapture::fold(frame, 3, 1, &l, &r, true);
        check(std::abs(l - (0.1f + k * 0.4f)) < 1e-5f && std::abs(r - (0.2f + k * 0.4f)) < 1e-5f, "3.0 の中央を混ぜる");
        PcCapture::fold(frame, 4, 1, &l, &r, true);
        check(std::abs(l - (0.1f + k * 0.4f)) < 1e-5f && std::abs(r - (0.2f + k * 0.8f)) < 1e-5f, "4.0 の後ろを混ぜる");
        PcCapture::fold(frame, 5, 1, &l, &r, true);
        check(std::abs(l - (0.1f + k * 0.4f + k * 0.8f)) < 1e-5f && std::abs(r - (0.2f + k * 0.4f + k * 0.6f)) < 1e-5f, "5.0 の中央と後ろを混ぜる");
        PcCapture::fold(frame, 4, 1, &l, &r, false);
        check(l == 0.1f && r == 0.2f, "録音デバイスは 1 と 2 だけ");
    }

    // A7〜A9・E4：録音機
    {
        const auto folder = base.getChildFile("tape");
        TapeRing ring;
        BgmPlayer player(0.008);
        std::atomic<int> transport{BgmPlayer::Paused};
        player.prepare(48000.0);
        std::vector<float> one(4800, 0.25f);
        const auto recordSome = [&](TapeMachine& tape) {
            tape.record();
            check(waitFor([&] { return ring.enabled.load(); }, 3000), "試験の前提：録り始める");
            ring.push(one.data(), one.data(), 4800);
            tape.stop();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "試験の前提：止まる");
        };
        {
            TapeMachine tape(ring, player, transport);
            tape.start(folder);
            tape.setDeviceRate(48000.0);
            recordSome(tape);
            const auto file = tape.tapeFile();
            // A7：書き込めないフォルダでは前のテープを消さない
            tape.setFolder(juce::File("C:\\Windows"));
            tape.record();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000) && file.existsAsFile() && tape.hasUnsaved() && tape.view().problem.isNotEmpty(), "書き込めないフォルダでは録らずに前のテープを残す", tape.view().problem.toStdString());
            check(tape.tapeFile() == file, "前のテープをそのまま持っている");
            check(std::abs(tape.view().position) < 0.5, "位置は前のまま", std::to_string(tape.view().position));
            tape.setFolder(folder);

            // E4：捨てる
            tape.seek(0.0);
            tape.discard();
            check(tape.view().state == TapeMachine::Empty && !tape.hasUnsaved() && tape.view().length == 0.0, "ゴミ箱で今の録音を捨てる");
            check(waitFor([&] { return !file.existsAsFile(); }, 3000), "一時ファイルも消える");
            check(!transport.load() || transport.load() == BgmPlayer::Paused, "再生を止める");
            recordSome(tape);
            check(tape.view().length > 0.05, "捨てた後も録れる");
            const auto target = folder.getChildFile("kept.wav");
            tape.save(target);
            check(waitFor([&] { return tape.view().saved; }, 5000), "試験の前提：保存できる");
            tape.discard();
            check(waitFor([&] { return !tape.tapeFile().existsAsFile(); }, 3000) && target.existsAsFile(), "捨てても保存したファイルは残る");
            tape.discard();
            check(tape.view().state == TapeMachine::Empty, "空のときに押しても何も起きない");

            // 捨てたテープを消せなかった。人は捨てたので、次の ● が断られても読み直さない（0.31 の検査）
            {
                recordSome(tape);
                const auto stuck = tape.tapeFile();
                HANDLE lock = CreateFileW(stuck.getFullPathName().toWideCharPointer(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                check(lock != INVALID_HANDLE_VALUE, "試験の前提：一時ファイルを掴める");
                tape.discard();
                check(tape.view().state == TapeMachine::Empty, "消せなくても捨てた形になる");
                Sleep(800);
                tape.record();
                check(waitFor([&] { return tape.view().state == TapeMachine::Empty && tape.view().problem.isNotEmpty(); }, 3000), "消せない間の ● は理由を出す", tape.view().problem.toStdString());
                check(tape.view().length == 0.0 && !tape.hasUnsaved(), "捨てたテープは戻らない");
                if (lock != INVALID_HANDLE_VALUE)
                    CloseHandle(lock);
                recordSome(tape);
                check(tape.view().length > 0.05, "消せるようになれば録れる");
                tape.discard();
                check(waitFor([&] { return !tape.tapeFile().existsAsFile(); }, 3000), "試験の前提：消える");
            }

            // 録音中は捨てない
            tape.record();
            check(waitFor([&] { return ring.enabled.load(); }, 3000), "試験の前提：録り始める");
            tape.discard();
            check(tape.view().state == TapeMachine::Recording, "録音中は捨てない");
            ring.push(one.data(), one.data(), 4800);
            tape.stop();
            check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 3000), "試験の前提：止まる");
            tape.shutDown(false);
        }
        // A8：開けないだけのテープを消さない
        {
            const auto file = folder.getChildFile("unleashing-tape.wav");
            check(file.existsAsFile(), "試験の前提：テープが残っている");
            HANDLE locked = CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            check(locked != INVALID_HANDLE_VALUE, "試験の前提：ほかのプログラムが掴む");
            {
                TapeMachine tape(ring, player, transport);
                tape.start(folder);
                juce::Thread::sleep(1000);
                check(tape.view().state == TapeMachine::Empty && tape.view().problem.isNotEmpty(), "開けないテープは空にして理由を出す", tape.view().problem.toStdString());
                CloseHandle(locked);
                check(waitFor([&] { return tape.view().state == TapeMachine::Stopped; }, 5000) && tape.view().length > 0.05, "離されたらそのまま読める");
                tape.shutDown(false);
            }
            check(file.existsAsFile(), "開けなかったテープを消さない");
            // 掴まれたまま次の起動と ●：黙って消さずに名前を変えて残す
            locked = CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ, FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            {
                TapeMachine tape(ring, player, transport);
                tape.start(folder);
                juce::Thread::sleep(1000);
                check(tape.view().state == TapeMachine::Empty, "試験の前提：開けない");
                CloseHandle(locked);
                tape.setDeviceRate(48000.0);
                tape.record();
                check(waitFor([&] { return tape.view().state == TapeMachine::Recording && ring.enabled.load(); }, 3000), "録り始められる");
                tape.stop();
                waitFor([&] { return tape.view().state != TapeMachine::Recording; }, 3000);
                tape.shutDown(true);
            }
            const auto kept = folder.getChildFile("unleashing-tape-kept.wav");
            check(kept.existsAsFile() || !file.existsAsFile(), "開けなかったテープは ● でも黙って消さない（名前を変えて残すか読めたものとして扱う）");
            kept.deleteFile();
        }
    }

    // A9：断られた録音で前の置き場を忘れない
    {
        const auto folder = base.getChildFile("core");
        const auto folderX = base.getChildFile("place-x");
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            core.setTapeRateForTest(48000.0);
            core.setRecordingFolder(folderX);
            core.recorderRecord();
            check(waitFor([&] { return core.engineForTest().tapeRing().enabled.load(); }, 3000), "試験の前提：録り始める");
            check(waitFor([&] { return juce::XmlDocument::parse(folder.getChildFile("settings.xml"))->getStringAttribute("lastTapeFolder") == folderX.getFullPathName(); }, 3000), "本当に録り始めたら置き場を覚える");
            std::vector<float> one(4800, 0.25f);
            core.engineForTest().tapeRing().push(one.data(), one.data(), 4800);
            core.recorderStop();
            check(waitFor([&] { return core.recorder().state == RecorderView::Stopped; }, 3000), "試験の前提：止まる");
            core.setRecordingFolder(juce::File("C:\\Windows"));
            core.recorderRecord();
            check(waitFor([&] { return core.recorder().state == RecorderView::Stopped; }, 3000), "試験の前提：断られる");
            run(300);
            check(juce::XmlDocument::parse(folder.getChildFile("settings.xml"))->getStringAttribute("lastTapeFolder") == folderX.getFullPathName(), "断られた録音で前の置き場を忘れない");
            core.setRecordingFolder(folderX);
            core.shutDown();
        }
        folderX.deleteRecursively();
    }

    // E1：PC の音の再生先と流し方をセーブデータで切り替える
    {
        const auto folder = base.getChildFile("pc");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        core.setOkeDirect(true);
        check(core.saveAs("direct") && !core.saves().modified, "試験の前提：保存できる");
        check(juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("direct.xml"))->getBoolAttribute("pcDirect"), "流し方をセーブデータに書く");
        core.setOkeDirect(false);
        check(core.saves().modified, "流し方を変えると「＊」が付く");
        check(core.saveAs("other"), "試験の前提：保存できる");
        check(core.switchSave("direct") && core.okeDirect(), "切り替えると流し方が「直接」になる");
        check(core.switchSave("other") && !core.okeDirect(), "切り替えると流し方が「別の再生先」になる");
        check(!core.saves().modified, "切り替えただけでは「＊」が付かない");
        check(core.takeSwitchNotice().isEmpty(), "ふだんは知らせない");
        {
            // 手で選ぶと session.xml にも残す
            const auto sessionFile = folder.getChildFile("session.xml");
            run(1600);
            const auto before = sessionFile.loadFileAsString();
            core.setOkeDirect(true);
            check(waitFor([&] { return sessionFile.loadFileAsString() != before; }, 4000), "流し方を手で変えると自動で保存する");
            core.setOkeDirect(false);
            check(core.switchSave("other"), "試験の前提：戻せる");
        }

        // 見つかる再生先へは切り替わる（本物の再生デバイスの一覧を読む。音は出さない）
        {
            const auto choices = core.okeInputs();
            if (choices.items.size() > 0) {
                const auto path = folder.getChildFile("saves").getChildFile("other.xml");
                auto found = juce::XmlDocument::parse(path);
                const auto list = PcCapture::listEndpoints();
                found->setAttribute("pcDirect", false);
                found->setAttribute("pcEndpoint", list.front().id);
                found->setAttribute("pcEndpointName", list.front().name);
                writeTextFile(path, found->toString());
                check(core.switchSave("direct") && core.okeDirect(), "試験の前提：直接に戻る");
                check(core.switchSave("other") && !core.okeDirect(), "セーブデータの再生先へ切り替わる");
                const auto now = core.okeInputs();
                check(juce::isPositiveAndBelow(now.selected, now.items.size()) && now.items[now.selected] == list.front().name, "選んである再生先も替わる", now.selected >= 0 ? now.items[now.selected].toStdString() : std::string("(none)"));
                check(core.takeSwitchNotice().isEmpty(), "見つかるときは知らせない");
                check(!core.saves().modified, "切り替えただけでは「＊」が付かない（再生先）");
            } else {
                std::puts("  skip 再生デバイスがない");
            }
        }

        // 見つからない再生先は今のまま開いて知らせる
        const auto wanted = folder.getChildFile("saves").getChildFile("other.xml");
        auto xml = juce::XmlDocument::parse(wanted);
        xml->setAttribute("pcEndpoint", "{no-such-endpoint}");
        xml->setAttribute("pcEndpointName", "Gone Device");
        writeTextFile(wanted, xml->toString());
        check(core.switchSave("direct"), "試験の前提：切り替えられる");
        check(core.switchSave("other") && core.okeDirect(), "見つからない再生先のセーブデータでは流し方も今のまま");
        const auto notice = core.takeSwitchNotice();
        check(notice.contains("Gone Device"), "見つからない再生先は知らせる", notice.toStdString());
        check(core.takeSwitchNotice().isEmpty(), "知らせは 1 回だけ");
        // 上書きしてもセーブデータの再生先を守る
        check(core.saveCurrent(), "試験の前提：上書きできる");
        check(juce::XmlDocument::parse(wanted)->getStringAttribute("pcEndpoint") == "{no-such-endpoint}", "見つからない間に上書きしても、セーブデータの再生先は消えない");
        check(!core.saves().modified, "見つからないだけでは「＊」が付かない");

        // 前の版の保存は今のまま
        xml = juce::XmlDocument::parse(wanted);
        xml->removeAttribute("pcDirect");
        xml->removeAttribute("pcEndpoint");
        xml->removeAttribute("pcEndpointName");
        writeTextFile(folder.getChildFile("saves").getChildFile("old.xml"), xml->toString());
        core.setOkeDirect(true);
        check(core.switchSave("old") && core.okeDirect(), "前のバージョンの保存では流し方を変えない");
        check(!core.saves().modified, "前のバージョンの保存でも「＊」が付かない");
        // 今と同じ流し方を選び直しても待ちを捨てない（0.31 の検査）
        {
            check(core.switchSave("other"), "試験の前提：待っているセーブデータを開く（選び直し）");
            core.takeSwitchNotice();
            core.setOkeDirect(core.okeDirect());
            check(!core.saves().modified, "同じ流し方を選び直しても「＊」が付かない");
            check(core.saveCurrent() && juce::XmlDocument::parse(wanted)->getStringAttribute("pcEndpoint") == "{no-such-endpoint}", "同じ流し方を選び直しても再生先を守る");
            check(core.switchSave("old"), "試験の前提：戻す（選び直し）");
        }
        // 見つからないときは選ぶアプリも替えない。「今のままにしました」と知らせるので（0.31 の検査）
        {
            auto y = juce::XmlDocument::parse(wanted);
            y->setAttribute("pcAppsOnly", true);
            y->writeTo(folder.getChildFile("saves").getChildFile("other-apps.xml"));
            const bool before = core.pcAppsOnly();
            check(core.switchSave("other-apps") && core.pcAppsOnly() == before, "再生先が見つからないセーブデータでは選ぶアプリも今のまま");
            core.takeSwitchNotice();
            check(core.switchSave("old"), "試験の前提：戻す（選ぶアプリ）");
        }
        // 待っているセーブデータから前の版のセーブデータへ移ると、待ちは終わる。残すと上書きで別のセーブデータの再生先が入った（0.31 の検査）
        const auto oldFile = folder.getChildFile("saves").getChildFile("old.xml");
        check(core.switchSave("other"), "試験の前提：待っているセーブデータへ戻る");
        core.takeSwitchNotice();
        check(core.switchSave("old"), "試験の前提：前のバージョンのセーブデータへ移る");
        check(core.saveCurrent(), "試験の前提：上書きできる（前のバージョン）");
        check(juce::XmlDocument::parse(oldFile)->getStringAttribute("pcEndpoint") != "{no-such-endpoint}", "待っていた再生先を別のセーブデータへ書かない");
        // 待っているセーブデータを開いたまま終わっても、起動し直して上書きしたときに再生先を消さない（0.31 の検査）
        check(core.switchSave("other"), "試験の前提：待っているセーブデータを開く");
        core.takeSwitchNotice();
        core.shutDown();
        {
            AppCore again(folder, false);
            again.disableAsio();
            again.startUp(false);
            check(again.saves().current == "other", "試験の前提：同じセーブデータで開く");
            check(again.saveCurrent(), "試験の前提：起動し直して上書きできる");
            check(juce::XmlDocument::parse(wanted)->getStringAttribute("pcEndpoint") == "{no-such-endpoint}", "起動し直して上書きしても、セーブデータの再生先は消えない");
            again.shutDown();
        }
    }
    // C11：読めないセーブデータでは VST の窓を閉じない（読めるかを先に見る）
    {
        const auto folder = base.getChildFile("bad-save");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        folder.getChildFile("saves").createDirectory();
        folder.getChildFile("saves").getChildFile("bad.xml").replaceWithText("<broken");
        check(!core.switchSave("bad"), "読めないセーブデータには切り替えない");
        core.shutDown();
    }
    base.deleteRecursively();
}

// データの扱いの検査（0.30）
void dataAudit()
{
    std::puts("データの扱い（0.30 の検査）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-data-audit");
    folder.deleteRecursively();
    const auto sessionFile = folder.getChildFile("session.xml");
    const auto backupFile = folder.getChildFile("session.backup.xml");
    const auto settingsFile = folder.getChildFile("settings.xml");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        core.addSlot(SlotSend);
        core.addSlot(SlotJukebox);
        core.renameSend(core.sends()[0].index, "keep-me");
        core.shutDown();
    }
    // 知らない種類の列で落ちない
    {
        auto xml = juce::XmlDocument::parse(sessionFile);
        check(xml != nullptr, "試験の前提：保存がある");
        if (xml != nullptr) {
            auto* sends = xml->getChildByName("SENDS");
            if (sends != nullptr && sends->getFirstChildElement() != nullptr)
                sends->getFirstChildElement()->setAttribute("kind", 99);
            writeTextFile(sessionFile, xml->toString());
        }
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        bool allKnown = !core.sends().empty();
        for (const auto& s : core.sends())
            allKnown = allKnown && (s.kind == SlotSend || s.kind == SlotInput || s.kind == SlotPad || s.kind == SlotJukebox);
        check(allKnown, "知らない種類のトラックはセンドとして読む");
        core.shutDown();
    }
    // 開いただけで何も変えなければ「1 つ前の保存」を潰さない
    {
        run(100);
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            core.shutDown();
        }
        const auto sessionBefore = sessionFile.loadFileAsString();
        const auto marked = sessionBefore + "\n";
        writeTextFile(backupFile, marked);
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(1600);
        core.shutDown();
        check(backupFile.loadFileAsString() == marked, "開いて閉じただけでは「1 つ前の保存」が変わらない");
    }
    // 読めない session.xml で「1 つ前の保存」を潰さない
    {
        const auto good = backupFile.loadFileAsString();
        sessionFile.replaceWithText("<broken");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(!core.sends().empty(), "読めないときは 1 つ前の保存で開く");
        core.changed();
        check(waitFor([&] { return juce::XmlDocument::parse(sessionFile) != nullptr; }, 4000), "次の保存で session.xml が直る");
        check(backupFile.loadFileAsString() == good, "読めなかった session.xml で「1 つ前の保存」を潰さない");
        core.shutDown();
    }
    // 最初のタグの途中で切れた session.xml（JUCE は誤りなしで途中までを読む）も読めないものとして扱う（検査・2026-11-12）
    {
        const auto good = backupFile.loadFileAsString();
        const auto whole = sessionFile.loadFileAsString();
        // 値の引用符の中で切れると JUCE は誤りにする。危ないのは値と値の間（引用符を閉じた直後）で切れた形
        const int at = whole.indexOf("pcDirect=\"");
        const int cut = at > 0 ? whole.indexOf(at + 10, "\"") + 1 : -1;
        check(cut > 0, "試験の前提：最初のタグに値がある");
        sessionFile.replaceWithText(whole.substring(0, cut) + " ");
        check(juce::XmlDocument::parse(sessionFile) != nullptr, "試験の前提：JUCE は切れたファイルも読める");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(!core.sends().empty(), "切れた session.xml は 1 つ前の保存で開く");
        core.changed();
        check(waitFor([&] { return MixerController::readCompleteXml(sessionFile, "UNLEASHING") != nullptr; }, 4000), "次の保存で session.xml が直る");
        check(backupFile.loadFileAsString() == good, "切れた session.xml で「1 つ前の保存」を潰さない");
        core.shutDown();
    }
    // どちらも読めなければ控えを残す
    {
        sessionFile.replaceWithText("<broken");
        backupFile.replaceWithText("<broken");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        core.shutDown();
        check(folder.getChildFile("session.broken.xml").loadFileAsString() == "<broken", "どちらも読めないときは控えを残す");
    }
    // 読めない設定は控えを残す
    {
        settingsFile.replaceWithText("<broken");
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        core.shutDown();
        check(folder.getChildFile("settings.broken.xml").loadFileAsString() == "<broken", "読めない設定は控えを残す");
    }
    // 設定の値の範囲
    {
        auto xml = juce::XmlDocument::parse(settingsFile);
        check(xml != nullptr, "試験の前提：設定がある");
        if (xml != nullptr) {
            xml->setAttribute("scale", 0.0);
            xml->setAttribute("directTrimMs", 99999.0);
            xml->setAttribute("hotkeyModifiers", 255);
            xml->setAttribute("hotkeyKey", 99999);
            writeTextFile(settingsFile, xml->toString());
        }
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.displayScale() == 1.0, "壊れた表示の大きさは 100 %", std::to_string(core.displayScale()));
        check(core.directTrimMs() == 300.0, "微調整は ±300 ms に収める", std::to_string(core.directTrimMs()));
        core.shutDown();
    }
    // 途中で切れた設定は読まずに、1 つ前の保存から開く（検査・2026-11-12）
    {
        auto xml = MixerController::readCompleteXml(settingsFile, "UNLEASHING_SETTINGS");
        check(xml != nullptr, "試験の前提：設定がある");
        juce::String cutText;
        if (xml != nullptr) {
            xml->setAttribute("scale", 1.5);
            const auto good = xml->toString();
            writeTextFile(folder.getChildFile("settings.backup.xml"), good);
            // 切れたファイルには別の値を入れて、値と値の間（引用符を閉じた直後）で切る。引用符の中で切れたものは JUCE も誤りにする。
            // 前の読み方なら 1.25 で開いてしまう
            xml->setAttribute("scale", 1.25);
            const auto other = xml->toString();
            const int at = other.indexOf("scale=\"");
            cutText = other.substring(0, other.indexOf(at + 7, "\"") + 1);
            writeTextFile(settingsFile, cutText);
            check(juce::XmlDocument::parse(settingsFile) != nullptr, "試験の前提：JUCE は切れたファイルも読める");
        }
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            check(core.displayScale() == 1.5, "途中で切れた設定は 1 つ前の保存から開く", std::to_string(core.displayScale()));
            core.shutDown();
        }
        check(folder.getChildFile("settings.broken.xml").loadFileAsString() == cutText, "切れた設定は控えを残す");
        check(MixerController::readCompleteXml(settingsFile, "UNLEASHING_SETTINGS") != nullptr, "次の保存で設定が直る");
        // 変えたものを保存すると、前の設定が 1 つ前の保存になる
        const auto before = settingsFile.loadFileAsString();
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            core.setDisplayScale(1.0);
            core.shutDown();
        }
        check(folder.getChildFile("settings.backup.xml").loadFileAsString() == before, "前の設定が 1 つ前の保存に残る");
        check(AppCore::legalSaveName(juce::String::fromUTF8("歌枠#2 @home; a^b")) == juce::String::fromUTF8("歌枠#2 @home; a^b"), "バックアップの名前の記号は欄と同じ決まりで残す");
        check(AppCore::legalSaveName(juce::String::fromUTF8("a/b:c*?.")) == "abc" && AppCore::legalSaveName("CON").isEmpty(), "使えない文字と名前は除く");
    }
    // 「全部を調べ直す」で前の失敗を読み戻さない。
    // PC に入っている本物の VST には頼らない。前はフォルダーを決めずに本物の VST（約 350 本）を最初から全部調べ直していて、
    // 60 秒の待ちを越えて落ちることがあった。前提の「失敗がある」も本物の VST の失敗で満たしていた（2026-11-15）。
    // 今は試験だけのフォルダーに読めないファイルを 1 つ置き、一覧にはそのファイルの古い失敗「test」を書いておく
    {
        const auto vstFolder = folder.getChildFile("scan-vst");
        vstFolder.createDirectory();
        const auto fake = vstFolder.getChildFile("failed-plugin.vst3");
        fake.replaceWithText("not a plugin");
        auto settingsXml = juce::XmlDocument::parse(settingsFile);
        check(settingsXml != nullptr, "試験の前提：設定がある");
        if (settingsXml != nullptr) {
            settingsXml->setAttribute("vst2FoldersAdded", true);
            if (auto* old = settingsXml->getChildByName("FOLDERS"))
                settingsXml->removeChildElement(old, true);
            settingsXml->createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
            writeTextFile(settingsFile, settingsXml->toString());
        }
        juce::XmlElement catalog("CATALOG");
        catalog.setAttribute("scanner", 99);
        auto* entry = catalog.createNewChildElement("FILE");
        entry->setAttribute("path", fake.getFullPathName());
        // 今の日付を書く。起動のときの調べでは調べ直さないので、古い失敗が一覧に残る
        entry->setAttribute("modified", juce::String(PluginCatalog::changedAt(fake)));
        entry->setAttribute("failure", "test");
        const auto catalogFile = folder.getChildFile("catalog.xml");
        writeTextFile(catalogFile, catalog.toString());
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.vstFolders() == juce::StringArray(vstFolder.getFullPathName()), "試験の前提：調べるのは試験のフォルダーだけ", core.vstFolders().joinIntoString(",").toStdString());
        const bool firstDone = waitFor([&] { return !core.scanProgress().running; }, 60000);
        check(firstDone && core.excludedPlugins().contains("failed-plugin.vst3: test"), "試験の前提：古い失敗が一覧にある", core.excludedPlugins().joinIntoString(",").toStdString());
        core.rescan();
        run(200);
        const bool againDone = waitFor([&] { return !core.scanProgress().running; }, 60000);
        const auto list = core.excludedPlugins().joinIntoString(",");
        // 読めないファイルなので調べ直しても失敗になる。残るのは調べ直した理由で、古い「test」ではない
        check(againDone && list.contains("failed-plugin.vst3") && !list.contains("failed-plugin.vst3: test"), "全部を調べ直すと、前の失敗が読み戻らない（調べ直した結果だけが残る）", list.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// スキンと録音機の設定を残す（仕様書 2.49・2.50）
// モニターのホットキー（仕様書 2.52）
void monitorKeys()
{
    std::puts("モニターのホットキー（仕様書 2.52）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-monitor-keys");
    folder.deleteRecursively();
    const unsigned keyA = ui::packKeys({VK_CONTROL, VK_MENU, VK_F6}), keyB = ui::packKeys({VK_CONTROL, VK_MENU, VK_F7});
    const unsigned keyC = ui::packKeys({VK_CONTROL, VK_MENU, VK_F8}), keyD = ui::packKeys({VK_CONTROL, VK_MENU, VK_F10});
    const int voicePre = kHotkeyMonitorFixed + VoicePre;
    const int voicePost = kHotkeyMonitorFixed + VoicePost;
    const int master = kHotkeyMonitorFixed + MasterOut;
    const auto rowOf = [](AppCore& core, int id) {
        for (const auto& row : core.hotkeyRows())
            if (row.id == id)
                return row;
        return HotkeyRow{-1, {}, {}, {}};
    };
    int send = -1;
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        auto& p = core.params();
        core.setOkeDirect(false);
        bool allFixed = true;
        for (const int point : {VoicePre, VoicePost, OkePre, OkePost, MasterOut})
            allFixed = allFixed && rowOf(core, kHotkeyMonitorFixed + point).id >= 0;
        check(allFixed, "最初からあるモニターの 5 行が並ぶ");

        // 足した列の行
        core.addSlot(SlotSend);
        core.addSlot(SlotJukebox);
        int bgm = -1;
        for (const auto& s : core.sends()) {
            if (s.kind == SlotSend)
                send = s.index;
            if (s.kind == SlotJukebox)
                bgm = s.index;
        }
        check(send >= 0 && bgm >= 0 && rowOf(core, kHotkeySlotMonitor + send).label == ja("モニター：「") + core.sends()[0].name + ja("」"), "足したトラックのモニターの行はトラックの名前で並ぶ", rowOf(core, kHotkeySlotMonitor + send).label.toStdString());

        // キーを入れる。同じキーでも断らない。被っている行は鎖のマークの相手を持つ（仕様書 2.101）
        check(core.setHotkeyFor(voicePre, keyA).isEmpty() && rowOf(core, voicePre).key == "Ctrl + Alt + F6", "キーを入れられる", rowOf(core, voicePre).key.toStdString());
        check(core.setHotkeyFor(voicePost, keyA).isEmpty() && rowOf(core, voicePost).key == "Ctrl + Alt + F6", "同じキーでも入る", rowOf(core, voicePost).key.toStdString());
        check(rowOf(core, voicePre).linked.contains(ja("「モニター：マイク（VST 後）」")) && rowOf(core, voicePost).linked.contains(ja("「モニター：マイク（VST 前）」")),
              "被っている行は互いの名前を持つ", rowOf(core, voicePre).linked.toStdString());
        check(core.setHotkeyFor(kHotkeyOkeMute, ui::packKeys({VK_F6})).isEmpty() && rowOf(core, kHotkeyOkeMute).linked.contains(ja("「モニター：マイク（VST 前）」"))
                  && rowOf(core, voicePre).linked.contains(ja("「PC の音のミュート」")),
              "片方の組がもう片方に入っていても相手に出る（F6 と Ctrl + Alt + F6）", rowOf(core, kHotkeyOkeMute).linked.toStdString());
        core.clearHotkeyFor(voicePost);
        core.clearHotkeyFor(kHotkeyOkeMute);
        check(rowOf(core, voicePre).linked.isEmpty() && rowOf(core, voicePre).problem.isEmpty(), "被りがなくなれば相手もなくなる", rowOf(core, voicePre).linked.toStdString());
        check(core.setHotkeyFor(master, keyB).isEmpty() && core.setHotkeyFor(kHotkeySlotMonitor + send, keyC).isEmpty() && core.setHotkeyFor(kHotkeySlotMonitor + bgm, keyD).isEmpty(), "ほかの行にも入れられる");

        // 押すたびに切り替わる
        const auto flips = [&](int id, MonitorPoint point) {
            const bool before = p.monitorOn[static_cast<size_t>(point)].load();
            core.pressHotkey(id);
            const bool once = p.monitorOn[static_cast<size_t>(point)].load();
            core.pressHotkey(id);
            return once != before && p.monitorOn[static_cast<size_t>(point)].load() == before;
        };
        check(flips(voicePre, VoicePre), "声のモニターの行が切り替わる");
        check(flips(kHotkeyMonitorFixed + OkePost, OkePost), "PC の音のモニターの行が切り替わる");
        check(flips(master, MasterOut), "配信に流す音のモニターの行が切り替わる");
        check(flips(kHotkeySlotMonitor + send, sendReturnPoint(send)), "足したトラックのモニターの行が切り替わる");
        check(flips(kHotkeySlotMonitor + bgm, BgmOut), "BGM のトラックは BGM の行が切り替わる");
        const bool ownBefore = p.monitorOn[static_cast<size_t>(sendReturnPoint(bgm))].load();
        core.pressHotkey(kHotkeySlotMonitor + bgm);
        check(p.monitorOn[static_cast<size_t>(sendReturnPoint(bgm))].load() == ownBefore, "BGM のトラックは置き場の行を動かさない");
        core.pressHotkey(kHotkeySlotMonitor + bgm);

        // セーブデータの「＊」は画面のボタンと同じ
        check(core.saveAs("keys") && !core.saves().modified, "試験の前提：保存できる");
        core.pressHotkey(voicePre);
        check(core.saves().modified, "キーで切り替えると「＊」が付く");
        core.pressHotkey(voicePre);
        check(!core.saves().modified, "元に戻すと「＊」が消える");

        // キーで切り替えたものも自動で保存する（0.30 の検査）
        const auto sessionFile = folder.getChildFile("session.xml");
        run(1600);
        const auto savedBefore = sessionFile.loadFileAsString();
        const bool wasOn = p.monitorOn[static_cast<size_t>(VoicePre)].load();
        core.pressHotkey(voicePre);
        check(waitFor([&] { return sessionFile.loadFileAsString() != savedBefore; }, 4000), "キーで切り替えたモニターも自動で保存する");
        core.pressHotkey(voicePre);
        check(p.monitorOn[static_cast<size_t>(VoicePre)].load() == wasOn && waitFor([&] { return sessionFile.loadFileAsString() == savedBefore; }, 4000), "戻すと保存の中身も戻る");

        // デスクトップ音声を直接流している間は、画面のボタンと同じく押せない
        core.setOkeDirect(true);
        const bool masterBefore = p.monitorOn[static_cast<size_t>(MasterOut)].load();
        core.pressHotkey(master);
        check(p.monitorOn[static_cast<size_t>(MasterOut)].load() == masterBefore, "直接の間は配信に流す音の行は動かない");
        check(rowOf(core, master).problem.isNotEmpty() && rowOf(core, voicePre).problem.isEmpty(), "直接の間は効かないことを行に出す", rowOf(core, master).problem.toStdString());
        check(flips(voicePre, VoicePre), "直接の間も声の行は動く");
        core.setOkeDirect(false);
        check(flips(master, MasterOut), "戻すとまた動く");

        // 足した列のキーはセーブデータに残す。最初からある行は設定に残す
        check(!core.saves().modified, "試験の前提：変更なし");
        core.clearHotkeyFor(voicePre);
        check(!core.saves().modified && rowOf(core, voicePre).key.isEmpty(), "最初からある行のキーでは「＊」が付かない");
        core.setHotkeyFor(voicePre, keyA);
        core.clearHotkeyFor(kHotkeySlotMonitor + bgm);
        // 列の形の変更は選ぶ欄を開く前に見直す（ミュートのキーと同じ）
        check(waitFor([&] { core.refreshSaves(); return core.saves().modified; }, 3000), "足したトラックの行のキーを変えると「＊」が付く");
        core.setHotkeyFor(kHotkeySlotMonitor + bgm, keyD);
        core.saveCurrent();
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(rowOf(core, voicePre).key.isNotEmpty() && rowOf(core, master).key.isNotEmpty(), "最初からある行のキーが次の起動で戻る", rowOf(core, voicePre).key.toStdString());
        check(rowOf(core, kHotkeySlotMonitor + send).key.isNotEmpty(), "足したトラックの行のキーが次の起動で戻る", rowOf(core, kHotkeySlotMonitor + send).key.toStdString());
        core.removeSend(send);
        check(rowOf(core, kHotkeySlotMonitor + send).id < 0, "トラックを外すと行も消える");
        core.addSlot(SlotSend);
        check(rowOf(core, kHotkeySlotMonitor + send).id >= 0 && rowOf(core, kHotkeySlotMonitor + send).key.isEmpty(), "同じ置き場に足しても前のキーは残らない");
        core.shutDown();
    }
    folder.deleteRecursively();
}

void skinAndRecorderSettings()
{
    std::puts("スキンと録音の設定");
    // スキンを持たない前の版の設定は今までの見た目のまま（仕様書 2.60）
    {
        const auto oldFolder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-skin-old");
        oldFolder.deleteRecursively();
        oldFolder.createDirectory();
        writeTextFile(oldFolder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS driver=\"\"/>");
        AppCore core(oldFolder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.skin() == skinIndexOf("classic"), "スキンを持たない前のバージョンの設定はクラシックのまま");
        core.shutDown();
        oldFolder.deleteRecursively();
    }
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-skin");
    folder.deleteRecursively();
    const auto other = folder.getChildFile("elsewhere");
    const int modern = skinIndexOf("modern");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.skin() == skinIndexOf("default"), "新しく入れた人の最初のスキンはデフォルト（仕様書 2.60）");
        core.setSkin(modern);
        core.setSkin(99);
        check(core.skin() == modern, "選んだスキンを覚える。ない番号は無視する");
        check(core.recordingFolder() == folder.getChildFile("recording").getFullPathName(), "録音の一時ファイルは最初は設定のフォルダの中", core.recordingFolder().toStdString());
        core.setRecordingFolder(other);
        check(core.recordingFolder() == other.getFullPathName(), "置き場を変えられる");
        // 音のない録音は残さない
        core.recorderRecord();
        check(core.recorder().state == RecorderView::Empty && core.recorder().problem.isNotEmpty(), "機材が止まっていれば録れない");
        core.setTapeRateForTest(48000.0);
        core.recorderRecord();
        check(core.recorder().state == RecorderView::Recording && core.recorderUnsaved(), "機材が動いていれば録れる");
        juce::Thread::sleep(200);
        core.recorderStop();
        check(waitFor([&] { return core.recorder().state == RecorderView::Empty; }, 3000), "音が来なかった録音は空に戻る");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.skin() == modern && core.recordingFolder() == other.getFullPathName(), "次の起動でも同じ");
        core.setRecordingFolder({});
        check(core.recordingFolder() == folder.getChildFile("recording").getFullPathName(), "最初の場所へ戻せる");
        core.shutDown();
    }
    {
        // 知らない名前や前の版の設定はクラシック
        const auto file = folder.getChildFile("settings.xml");
        auto xml = juce::XmlDocument::parse(file);
        check(xml != nullptr, "試験の前提：設定を読める");
        if (xml != nullptr) {
            xml->setAttribute("skin", "no-such-skin");
            file.replaceWithText(xml->toString());
            AppCore core(folder, false);
            core.disableAsio();
            check(core.skin() == skinIndexOf("classic"), "知らないスキンの名前はクラシックで開く");
            core.startUp(false);
            core.shutDown();
        }
    }
    folder.deleteRecursively();
}

// 0.32 に入れた v0.33 の案（仕様書 2.64〜2.70 のうち本体の側）
void v033Core()
{
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-v033");
    root.deleteRecursively();
    root.createDirectory();
    juce::WavAudioFormat wav;
    const auto sine = [](float amplitude) {
        return [amplitude](int, int i) { return amplitude * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * 1000.0 * i / 48000.0)); };
    };

    std::puts("大きさを揃える（仕様書 2.65）");
    {
        // 倍率の決め方。上げるのは一番大きいサンプルが −1 dBFS を超えない所まで。下げるのは何 dB でも
        LoudnessResult down{true, -6.7, 0.9, false};
        LoudnessResult up{true, -20.0, std::pow(10.0, -3.0 / 20.0), false};
        LoudnessResult hot{true, -16.0, std::pow(10.0, -0.5 / 20.0), false};
        LoudnessResult broken;
        check(std::abs(down.gainDb() + 7.3) < 1e-9, "大きい曲は −14 LUFS まで下げる", std::to_string(down.gainDb()));
        check(std::abs(up.gainDb() - 2.0) < 1e-9, "小さい曲は一番大きいサンプルが −1 dBFS になる所まで上げる", std::to_string(up.gainDb()));
        check(hot.gainDb() == 0.0, "すでに −1 dBFS を超えている小さい曲は下げない");
        check(broken.gainDb() == 0.0 && broken.gain() == 1.0f, "測れなかったらそのまま流す");
        check(down.hint() == juce::String::fromUTF8("−6.7 LUFS → −7.3 dB で流します"), "行のヒントの書き方", down.hint().toStdString());
        check(broken.hint() == juce::String::fromUTF8("大きさを測れませんでした（そのまま流します）"), "測れなかったときのヒント");

        // 測る。大きい曲・小さい曲・短い効果音
        const auto loud = root.getChildFile("loud.wav"), quiet = root.getChildFile("quiet.wav"), fx = root.getChildFile("fx.wav"), silent = root.getChildFile("silent.wav");
        writeSound(wav, loud, 48000.0, 24, 48000 * 12, 2, sine(0.7f));
        writeSound(wav, quiet, 48000.0, 24, 48000 * 12, 2, sine(0.05f));
        writeSound(wav, fx, 48000.0, 24, 4800, 2, sine(0.3f));
        writeSound(wav, silent, 48000.0, 24, 48000 * 2, 2, [](int, int) { return 0.0f; });
        juce::AudioFormatManager formats;
        BgmReader::registerFormats(formats);
        const auto measure = [&](const juce::File& f) {
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(f));
            return reader != nullptr ? measureLoudness(*reader, reader->lengthInSamples) : LoudnessResult{};
        };
        const auto rl = measure(loud), rq = measure(quiet), rf = measure(fx), rs = measure(silent);
        check(rl.ok && std::abs(rl.lufs + rl.gainDb() + 14.0) < 0.01, "大きい曲が −14 に揃う", std::to_string(rl.lufs) + " " + std::to_string(rl.gainDb()));
        check(rq.ok && std::abs(rq.lufs + rq.gainDb() + 14.0) < 0.01 && rq.gainDb() > 10.0, "小さい曲が −14 に揃う", std::to_string(rq.lufs) + " " + std::to_string(rq.gainDb()));
        check(rf.ok && rf.lufs > -40.0, "0.4 秒より短い効果音も測れる", std::to_string(rf.lufs));
        check(!rs.ok && rs.gain() == 1.0f, "無音のファイルは掛けずにそのまま");

        // 覚えておく。書き換えたら測り直す
        const auto cacheFile = root.getChildFile("loudness.xml");
        {
            LoudnessCache cache(cacheFile);
            cache.store(loud, rl);
        }
        {
            LoudnessCache cache(cacheFile);
            const auto found = cache.find(loud);
            check(found.has_value() && std::abs(found->lufs - rl.lufs) < 1e-6, "覚えた値を次の起動で読む");
            writeSound(wav, loud, 48000.0, 24, 48000 * 11, 2, sine(0.6f));
            check(!cache.find(loud).has_value(), "ファイルを書き換えたら覚えた値を使わない");
        }

        // 裏で測る
        {
            LoudnessCache cache(root.getChildFile("scan.xml"));
            LoudnessScanner scanner(cache);
            scanner.request(quiet.getFullPathName());
            check(waitFor([&] { return scanner.idle() && cache.find(quiet).has_value(); }, 10000), "曲を入れたら裏で測る");
            const auto waited = scanner.waitFor(fx.getFullPathName(), 3.0);
            check(waited.has_value() && waited->ok, "流す曲は先に測って、測り終えるまで待つ");
            // 一度「読めなかった」曲も、次に頼まれたら測り直す（v0.34 の検査 3 回目。前は起動している間ずっと測り直さなかった）
            LoudnessResult failed;
            failed.readFailed = true;
            cache.store(loud, failed);
            check(cache.find(loud).has_value() && cache.find(loud)->readFailed, "試験の前提：読めなかったと覚えている");
            const auto again = scanner.waitFor(loud.getFullPathName(), 5.0);
            check(again.has_value() && again->ok && !again->readFailed, "読めなかった曲も測り直す", again.has_value() ? std::to_string(again->lufs) : std::string("none"));
        }
        // 0.4 秒より短い 11.025 kHz の効果音も測れる。400 ms の区切りは 4 × 1103 サンプル要る（v0.34 の検査 3 回目）
        {
            juce::AudioBuffer<float> shortFx(2, 2205);
            for (int i = 0; i < 2205; ++i) {
                const float v = 0.25f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * i / 11025.0));
                shortFx.setSample(0, i, v);
                shortFx.setSample(1, i, v);
            }
            const auto r11 = measureBuffer(shortFx, 2205, 11025.0);
            check(r11.ok, "11.025 kHz の 0.2 秒の効果音も測れる", std::to_string(r11.lufs));
            juce::AudioBuffer<float> shortFx48(2, 9600);
            for (int i = 0; i < 9600; ++i) {
                const float v = 0.25f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 1000.0 * i / 48000.0));
                shortFx48.setSample(0, i, v);
                shortFx48.setSample(1, i, v);
            }
            const auto r48 = measureBuffer(shortFx48, 9600, 48000.0);
            check(r48.ok, "48 kHz の 0.2 秒の効果音は今までどおり測れる", std::to_string(r48.lufs));
        }

        // BGM の読み込みで曲ごとの倍率を掛ける。切ったら倍率を外す
        {
            BgmPlayer player;
            player.prepare(48000.0);
            std::atomic<bool> match{true};
            double waitAsked = -1.0;
            BgmReader reader(player, nullptr, [&](const juce::String&, double wait) { waitAsked = juce::jmax(waitAsked, wait); return 0.5f; }, &match);
            BgmReader::Songs songs;
            songs[0] = quiet.getFullPathName();
            reader.setSongs(songs);
            check(waitFor([&] { return reader.status() == BgmReader::Status::Ready && player.buffered() > 48000; }, 8000), "試験の前提：曲を読む");
            check(std::abs(waitAsked - BgmReader::kWaitForLoudnessSeconds) < 1e-9, "流す前に最大 3 秒待つ", std::to_string(waitAsked));
            std::vector<float> l(24000), r(24000);
            player.pull(l.data(), r.data(), 24000, BgmPlayer::Playing);
            float peak = 0.0f;
            for (size_t i = 12000; i < 24000; ++i)
                peak = std::max(peak, std::abs(l[i]));
            check(std::abs(peak - 0.025f) < 0.002f, "曲の倍率を掛けて流す", std::to_string(peak));
            match.store(false);
            // 先読みの 2 秒が出た後から変わる
            float later = 0.0f;
            for (int round = 0; round < 20 && later < 0.045f; ++round) {
                juce::Thread::sleep(100);
                player.pull(l.data(), r.data(), 24000, BgmPlayer::Playing);
                later = 0.0f;
                for (size_t i = 12000; i < 24000; ++i)
                    later = std::max(later, std::abs(l[i]));
            }
            check(std::abs(later - 0.05f) < 0.003f, "切ると先読みの後から元の大きさに戻る", std::to_string(later));
        }

        // 効果音は読み込むときに測って、鳴らし始めに倍率を掛ける
        {
            LoudnessCache cache(root.getChildFile("pads.xml"));
            MixerEngine engine;
            engine.pads(0).prepare(48000.0);
            PadBank bank(engine, &cache);
            bank.setRate(48000.0);
            bank.setFile(0, 0, fx.getFullPathName());
            check(waitFor([&] { return bank.idle(); }, 8000) && bank.info(0, 0).ready, "試験の前提：効果音を読む");
            check(cache.find(fx).has_value() && bank.info(0, 0).hint.contains("LUFS"), "効果音の値も覚えて、行のヒントに出す", bank.info(0, 0).hint.toStdString());
            std::vector<float> l(4800, 0.0f), r(4800, 0.0f);
            engine.pads(0).trigger(0);
            engine.pads(0).pull(l.data(), r.data(), 4800);
            float peak = 0.0f;
            for (size_t i = 0; i < 4800; ++i)
                peak = std::max(peak, std::abs(l[i]));
            const float expected = 0.3f * cache.find(fx)->gain();
            check(std::abs(peak - expected) < 0.002f, "効果音に倍率を掛けて鳴らす", std::to_string(peak) + " / " + std::to_string(expected));
        }

        // 5 分の曲を最後まで読む時間（3 秒で足りるか）。m4a は Windows の AAC で作る
        {
            const auto longWav = root.getChildFile("five.wav"), longM4a = root.getChildFile("five.m4a");
            writeSound(wav, longWav, 48000.0, 16, 48000 * 300, 2, sine(0.3f));
            const bool made = writeAac(longM4a, 48000.0, 2, 48000 * 300, sine(0.3f));
            for (const auto& f : {longWav, longM4a}) {
                if (!f.existsAsFile())
                    continue;
                const double started = juce::Time::getMillisecondCounterHiRes();
                const auto r = measure(f);
                const double seconds = (juce::Time::getMillisecondCounterHiRes() - started) / 1000.0;
                std::printf("  （5 分の %s を測る時間 %.2f 秒）\n", f.getFileExtension().toRawUTF8(), seconds);
                check(r.ok && seconds < 3.0, "5 分の曲は 3 秒より早く測れる " + f.getFileExtension().toStdString(), std::to_string(seconds));
            }
            check(made, "試験の前提：m4a を作る");
        }
    }

    std::puts("録音の保存先とフォルダーのボタン（仕様書 2.67）・知らせの設定（2.64）");
    const auto folder = root.getChildFile("data");
    const auto saveTo = root.getChildFile("records");
    saveTo.createDirectory();
    const auto music = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.recordingSaveFolder() == music.getFullPathName(), "最初はミュージック", core.recordingSaveFolder().toStdString());
        check(core.muteAlertFlash() && core.muteAlertChime() && core.matchLoudness(), "知らせと大きさを揃えるは最初は ON");
        juce::File opened;
        bool selected = false;
        core.setRevealForTest([&](const juce::File& f, bool select) {
            opened = f;
            selected = select;
        });
        const auto file = saveTo.getChildFile("take.wav");
        core.recorderSave(file);
        check(core.recordingSaveFolder() == saveTo.getFullPathName(), "保存の窓で選んだフォルダーが次の保存先になる");
        core.recorderSave(juce::File(core.recordingFolder()).getChildFile("bad.wav"));
        check(core.recordingSaveFolder() == saveTo.getFullPathName(), "一時ファイルの置き場は保存先にしない");
        file.deleteFile();
        core.openRecordingSaveFolder();
        check(opened == saveTo && !selected, "最後の録音がなければフォルダーを開く", opened.getFullPathName().toStdString());
        file.replaceWithText("x");
        core.openRecordingSaveFolder();
        check(opened == file && selected, "最後の録音があればそれを選んだ形で開く");
        core.setRecordingSaveFolder(root.getChildFile("missing"));
        core.openRecordingSaveFolder();
        check(opened == music && !selected, "保存先がなくなっていたらミュージックを開く");
        core.setRecordingSaveFolder(saveTo);
        core.setMuteAlertFlash(false);
        core.setMuteAlertChime(false);
        core.setMatchLoudness(false);
        check(!core.engineForTest().params.matchLoudness.load(), "大きさを揃えるを切ると音の側にも伝わる");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.recordingSaveFolder() == saveTo.getFullPathName(), "保存先を次の起動でも覚えている");
        check(!core.muteAlertFlash() && !core.muteAlertChime() && !core.matchLoudness() && !core.engineForTest().params.matchLoudness.load(), "知らせと大きさを揃えるの設定も覚えている");
        core.setRecordingSaveFolder({});
        check(core.recordingSaveFolder() == music.getFullPathName(), "最初の場所へ戻せる");
        core.shutDown();
    }

    std::puts("スキンを読み込む（仕様書 2.69）");
    const auto skinFile = root.getChildFile("mint.unleashing-skin");
    skinFile.replaceWithText(juce::String::fromUTF8("{ \"name\": \"ミント\", \"author\": \"試験\", \"base\": \"default\", \"colors\": { \"window\": \"#E3F1EC\", \"accent\": \"#8FD4BE\" } }"));
    int mint = -1;
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        const auto r = core.importSkin(skinFile, false);
        mint = r.index;
        check(r.error.isEmpty() && isImportedSkin(mint) && skinName(mint) == juce::String::fromUTF8("ミント"), "読み込むと組み込みの後に並ぶ", r.error.toStdString());
        check(folder.getChildFile("skins").getNumberOfChildFiles(juce::File::findFiles) == 1, "設定のフォルダの skins に写す");
        check(core.importSkin(skinFile, false).exists, "同じ名前なら上書きしてよいかを聞く");
        core.setSkin(mint);
        core.shutDown();
    }
    skinFile.deleteFile();
    {
        AppCore core(folder, false);
        core.disableAsio();
        check(core.skin() == mint && skinId(core.skin()) == juce::String::fromUTF8("file:ミント"), "元のファイルを消しても次の起動で読んだスキンで開く");
        core.startUp(false);
        check(core.removeSkin(mint) && core.skin() == skinIndexOf("default") && !isImportedSkin(skinIndexOf(juce::String::fromUTF8("file:ミント"))), "外すと使っていたスキンはデフォルトに戻る");
        core.shutDown();
    }
    importedSkins().clear();

    std::puts("スキンパックを読み込む（仕様書 2.105）");
    {
        // 箱の画像だけのパック
        juce::Image plate(juce::Image::ARGB, 24, 24, true);
        {
            juce::Graphics g(plate);
            g.setColour(juce::Colour(0xFFEAF6F1));
            g.fillRoundedRectangle(0.5f, 0.5f, 23.0f, 23.0f, 7.0f);
        }
        juce::MemoryOutputStream png;
        juce::PNGImageFormat().writeImageToStream(plate, png);
        const juce::String json = juce::String::fromUTF8("{ \"name\": \"パック\", \"base\": \"default\", \"images\": { \"box\": { \"file\": \"box.png\", \"slice\": [7, 7, 7, 7] } } }");
        juce::ZipFile::Builder builder;
        builder.addEntry(new juce::MemoryInputStream(png.getMemoryBlock(), true), 9, "box.png", juce::Time::getCurrentTime());
        builder.addEntry(new juce::MemoryInputStream(json.toRawUTF8(), json.getNumBytesAsUTF8(), true), 9, "skin.json", juce::Time::getCurrentTime());
        const auto packFile = root.getChildFile("pack.unleashing-skinpack");
        {
            juce::FileOutputStream out(packFile);
            builder.writeToStream(out, nullptr);
        }
        int packIndex = -1;
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            const auto r = core.importSkin(packFile, false);
            packIndex = r.index;
            check(r.error.isEmpty() && isImportedSkin(packIndex) && folder.getChildFile("skins").getChildFile(juce::String::fromUTF8("パック.unleashing-skinpack")).existsAsFile(),
                  "パックを設定のフォルダの skins に写す", r.error.toStdString());
            core.setSkin(packIndex);
            core.shutDown();
        }
        packFile.deleteFile();
        {
            AppCore core(folder, false);
            core.disableAsio();
            check(core.skin() == packIndex && importedSkinAt(packIndex) != nullptr && importedSkinAt(packIndex)->images.count("box") == 1, "元のファイルを消しても次の起動でパックの画像を読む");
            applySkin(core.skin());
            check(skinPart("box") != nullptr, "当てると画像を使う");
            core.startUp(false);
            check(core.removeSkin(packIndex) && core.skin() == skinIndexOf("default"), "外すとデフォルトに戻る");
            applySkin(core.skin());
            check(skinPart("box") == nullptr, "デフォルトでは画像を使わない");
            core.shutDown();
        }
        importedSkins().clear();
    }

    std::puts("設定をバックアップ・読み込む（仕様書 2.70）");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        auto& fader = core.params().voiceFader;
        fader.store(0.5f);
        check(core.saveAs(juce::String::fromUTF8("雑談")), "試験の前提：セーブデータを作る");
        fader.store(0.25f);   // 保存していない変更（＊）
        const auto backup = root.getChildFile("backup.unleashing");
        check(core.backupSettings(backup) && backup.existsAsFile(), "今の状態をファイルに書く");
        check(core.saves().modified, "バックアップしても開いているセーブデータの「＊」は消えない");
        const auto info = core.readBackup(backup);
        check(info.ok && info.name == juce::String::fromUTF8("雑談") && info.version == kAppVersion && !info.newer, "名前とバージョンを読む", info.name.toStdString() + " " + info.version.toStdString());
        fader.store(0.9f);
        const auto name = juce::String::fromUTF8("雑談 (2)");
        check(core.installBackup(backup, name) && core.saves().names.contains(name), "別の名前のセーブデータとして入れる");
        const bool switched = core.switchSave(name);
        check(switched && std::abs(fader.load() - 0.25f) < 1e-6f, "読み込むとバックアップしたときの状態に戻る。「＊」の変更も入っている", std::to_string(fader.load()));
        // 新しい版で作ったファイル
        auto xml = juce::XmlDocument::parse(backup);
        if (xml != nullptr) {
            xml->setAttribute("backupVersion", "99.0");
            const auto newer = root.getChildFile("newer.unleashing");
            newer.replaceWithText(xml->toString());
            check(core.readBackup(newer).newer, "新しいバージョンで作ったファイルと分かる");
        }
        // 壊れたファイルと設定でないファイル
        const auto broken = root.getChildFile("broken.unleashing");
        broken.replaceWithText("<UNLEASHING version=");
        const auto other = root.getChildFile("other.unleashing");
        other.replaceWithText("<?xml version=\"1.0\"?><SOMETHING/>");
        check(!core.readBackup(broken).ok, "壊れたファイルは断る");
        check(!core.readBackup(other).ok, "設定でないファイルは断る");
        check(!core.installBackup(broken, "x") && !core.saves().names.contains("x"), "壊れたファイルは入れない。何も変えない");
        // 名前のないバックアップ（何も開いていないとき）
        check(core.readBackup(root.getChildFile("none.unleashing")).ok == false, "ないファイルは読めない");
        // ネットワークの場所（\\ で始まる場所）の曲・効果音・VST は、入れるときに外して知らせる（最終チェック 1 回目の D5）。
        // そのまま切り替えると、開きにいくときに Windows がその相手へパスワードの手がかりを送る。切り替えるのは場所が消えたときだけ
        if (auto net = juce::XmlDocument::parse(backup)) {
            const juce::String remotePath("\\\\127.0.0.1\\nothere\\");
            auto* sends = net->getChildByName("SENDS");
            if (sends == nullptr)
                sends = net->createNewChildElement("SENDS");
            // 曲と効果音はどのセンドの下にあっても読む（applySendsAndFolds）。使っていない番号のセンドに置く
            auto* holder = sends->createNewChildElement("SEND");
            holder->setAttribute("index", kMaxSends - 1);
            holder->setAttribute("kind", SlotSend);
            holder->setAttribute("name", "net");
            auto* song = holder->createNewChildElement("SONG");
            song->setAttribute("index", 0);
            song->setAttribute("path", remotePath + "a.wav");
            auto* pad = holder->createNewChildElement("PAD");
            pad->setAttribute("index", 0);
            pad->setAttribute("path", remotePath + "b.wav");
            // v0.20 までの BGM の曲（ジュークボックスの 1 曲目へ移す値）
            if (auto* params = net->getChildByName("PARAMS"))
                params->setAttribute("bgmFile", remotePath + "c.wav");
            juce::XmlElement* voiceColumn = nullptr;
            for (auto* c : net->getChildWithTagNameIterator("COLUMN"))
                if (c->getIntAttribute("index", -1) == 0)
                    voiceColumn = c;
            if (voiceColumn == nullptr) {
                voiceColumn = net->createNewChildElement("COLUMN");
                voiceColumn->setAttribute("index", 0);
            }
            juce::PluginDescription remoteFx;
            remoteFx.name = "RemoteFx";
            remoteFx.pluginFormatName = "VST3";
            remoteFx.fileOrIdentifier = remotePath + "RemoteFx.vst3";
            voiceColumn->createNewChildElement("SLOT")->addChildElement(remoteFx.createXml().release());
            const auto remote = root.getChildFile("remote.unleashing");
            remote.replaceWithText(net->toString());
            const auto netName = juce::String::fromUTF8("ネットワーク");
            check(core.installBackup(remote, netName), "試験の前提：ネットワークの場所のバックアップを入れる");
            const auto saved = folder.getChildFile("saves").getChildFile(netName + ".xml").loadFileAsString();
            const bool clean = saved.isNotEmpty() && !saved.contains("\\\\127.0.0.1");
            check(clean, "入れたセーブデータにネットワークの場所が残らない");
            if (clean) {
                check(core.switchSave(netName), "試験の前提：切り替える");
                const auto note = core.takeSwitchNotice();
                check(note.contains(ja("ネットワークの場所の項目を ") + "4" + ja(" 個外しました")), "外した数を知らせる（曲・効果音・前の版の BGM・VST）", note.toStdString());
                check(note.contains("RemoteFx"), "一覧にない VST の名前も知らせる（最終チェック 1 回目の D2）", note.toStdString());
                check(core.takeSwitchNotice().isEmpty(), "知らせは 1 回だけ");
            }
        }
        core.shutDown();
    }
    root.deleteRecursively();
}

// v0.20 までの保存の BGM の曲は、ジュークボックスの 1 曲目へ移す（仕様書 5.7）
void oldBgmSave()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-old-bgm");
    folder.deleteRecursively();
    folder.createDirectory();
    juce::WavAudioFormat wav;
    const auto song = folder.getChildFile("old-song.wav");
    writeSound(wav, song, 48000.0, 24, 48000, 2, [](int, int) { return 0.1f; });
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        core.addSlot(SlotSend);
        core.params().bgmAuto.store(true);
        core.params().bgmGain.store(0.5f);
        core.shutDown();
    }
    // 前の版の形にする：曲は PARAMS の bgmFile にあって、ジュークボックスの列はない
    const auto file = folder.getChildFile("session.xml");
    auto xml = juce::XmlDocument::parse(file);
    check(xml != nullptr, "試験の前提：自動保存を読める");
    if (xml == nullptr)
        return;
    auto* oldParams = xml->getChildByName("PARAMS");
    oldParams->setAttribute("bgmFile", song.getFullPathName());
    oldParams->removeAttribute("bgmEqOn");
    oldParams->removeAttribute("bgmOneLoop");
    file.replaceWithText(xml->toString());
    {
        AppCore core(folder, false);
        core.disableAsio();
        auto& p = core.params();
        core.startUp(false);
        const auto list = core.sends();
        check(list.size() == 2 && list[1].kind == SlotJukebox, "前の BGM はジュークボックスのトラックになる", std::to_string(list.size()));
        check(core.songView(0).path == song.getFullPathName(), "前の曲が 1 曲目に入る", core.songView(0).path.toStdString());
        check(p.bgmAuto.load() && std::abs(p.bgmGain.load() - 0.5f) < 1e-5f, "自動と音量も引き継ぐ");
        check(p.bgmEqOn.load(), "内蔵 EQ は ON で始まる");
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "勝手に流れない");
        check(waitFor([&] { return core.engineBgmReady(); }, 3000), "前の曲を読める");
        core.shutDown();
    }
    {
        // 一度保存すれば新しい形になる
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.sends().size() == 2 && core.songView(0).path == song.getFullPathName(), "保存し直しても 1 本のまま");
        check(core.sends()[1].name == "BGM", "トラックの名前は「BGM」（仕様書 2.48）", core.sends()[1].name.toStdString());
        core.shutDown();
    }
    // v0.29 までの最初の名前「ジュークボックス」は「BGM」で開く。自分で付けた名前は変えない（仕様書 2.48）
    const auto renameJukebox = [&](const juce::String& name) {
        auto saved = juce::XmlDocument::parse(file);
        if (saved == nullptr)
            return;
        if (auto* sends = saved->getChildByName("SENDS"))
            for (auto* x : sends->getChildWithTagNameIterator("SEND"))
                if (x->getIntAttribute("kind") == SlotJukebox)
                    x->setAttribute("name", name);
        saved->removeAttribute("bgmNamed");   // v0.29 までの形
        file.replaceWithText(saved->toString());
    };
    for (const auto& [before, after] : {std::pair<juce::String, juce::String>{ja("ジュークボックス"), "BGM"}, {ja("休憩の曲"), ja("休憩の曲")}}) {
        renameJukebox(before);
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        const auto list = core.sends();
        check(list.size() == 2 && list[1].name == after, "「" + before.toStdString() + "」は「" + after.toStdString() + "」で開く", list.size() == 2 ? list[1].name.toStdString() : "");
        core.shutDown();
    }
    {
        // v0.30 で自分で「ジュークボックス」と付けたものは変えない
        {
            AppCore core(folder, false);
            core.disableAsio();
            core.startUp(false);
            core.renameSend(core.sends()[1].index, ja("ジュークボックス"));
            core.shutDown();
        }
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.sends()[1].name == ja("ジュークボックス"), "v0.30 で自分で付けた名前は読み替えない", core.sends()[1].name.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 起動すると BGM は止まっていて、ミュートは前の状態に戻る（仕様書 11 章・v0.28）
void reopen()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-app");
    const auto song = folder.getChildFile("later.wav");
    AppCore core(folder, false);
    core.disableAsio();
    auto& p = core.params();
    p.bgmMute.store(false);
    p.okeMute.store(false);
    core.startUp(false);
    check(core.songView(0).path == song.getFullPathName(), "起動すると曲が戻る", core.songView(0).path.toStdString());
    check(core.sends().back().kind == SlotJukebox, "起動するとジュークボックスのトラックも戻る");
    check(p.bgmMute.load(), "起動するとジュークボックスのミュートも戻る");
    check(p.okeMute.load() && p.bgmAuto.load(), "起動すると PC の音のミュートも戻る");
    check(p.bgmTransport.load() == BgmPlayer::Stopped, "PC の音のミュートと自動が戻っても、起動では流れない");
    check(waitFor([&] { return core.engineBgmReady(); }, 3000), "起動すると曲を読める");
    check(core.saves().current == "a" && core.saves().modified, "曲を変えた印も残る");
    core.shutDown();
}

// ミュートを保存に残して、次の起動で前の状態に戻す（仕様書 11 章・v0.28）
// 2026-11-08 の検査 2-1・2-10
void auditDevices()
{
    std::puts("機材と曲の直し（2026-11-08 の検査）");
    // 3-3：サンプルレートの小数
    // 上の帯・設定・OBS 以外の出力の欄のマイクの一覧は同じ作り方（最終チェック 1 回目の F12）
    check(ui::formatSampleRate(44100.0) == "44.1 kHz" && ui::formatSampleRate(48000.0) == "48 kHz" && ui::formatSampleRate(88200.0) == "88.2 kHz" && ui::formatSampleRate(176400.0) == "176.4 kHz" &&
              ui::formatSampleRate(22050.0) == "22.05 kHz",
          "サンプルレートを小数まで出す", ui::formatSampleRate(88200.0).toStdString() + " / " + ui::formatSampleRate(22050.0).toStdString());
    check(ui::formatSampleRate(88200) == "88.2 kHz" && ui::formatSampleRate(22050) == "22.05 kHz" && ui::formatSampleRate(48000) == "48 kHz", "別の出力の欄のサンプルレートも小数まで出す");
    {
        // 機材の一覧の名前を「USB マイクの接続（WASAPI）」に変えた（2026-11-08）。前の名前で保存した設定も WASAPI で開く
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-wasapi-name");
        folder.deleteRecursively();
        folder.createDirectory();
        juce::XmlElement settings("UNLEASHING_SETTINGS");
        settings.setAttribute("driver", juce::String::fromUTF8("Windows の音（WASAPI）"));
        settings.setAttribute("vst2FoldersAdded", true);
        settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", folder.getChildFile("vst").getFullPathName());
        writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
        AppCore core(folder, false);
        core.disableAsio();
        check(core.isWasapi() && core.drivers().contains(ja("USB マイクの接続（WASAPI）")) && !core.drivers().contains(juce::String::fromUTF8("Windows の音（WASAPI）")),
              "機材の一覧は「USB マイクの接続（WASAPI）」・前の名前の設定も読める");
        core.shutDown();
        folder.deleteRecursively();
    }
    {
        // 画面の言語（仕様書 2.145）。英語の画面でも、日本語で残した機材の名前（WASAPI）をそのまま使う。選んだ言語は設定に残る
        namespace L = unleashing::lang;
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-language");
        folder.deleteRecursively();
        folder.createDirectory();
        const auto wasapi = juce::String::fromUTF8("USB マイクの接続（WASAPI）");
        juce::XmlElement settings("UNLEASHING_SETTINGS");
        settings.setAttribute("driver", wasapi);
        settings.setAttribute("vst2FoldersAdded", true);
        settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", folder.getChildFile("vst").getFullPathName());
        writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
        L::setCurrent(L::Lang::En);
        {
            AppCore core(folder, false);
            core.disableAsio();
            check(core.isWasapi() && core.drivers().contains(wasapi), "英語の画面でも、日本語で残した WASAPI の名前で WASAPI のまま開く");
            check(core.languageChoice() == 1, "設定に言語がないときは今の画面の言語");
            core.setLanguageChoice(2);
            core.shutDown();
        }
        auto xml = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
        check(xml != nullptr && xml->getStringAttribute("language") == "ko" && xml->getStringAttribute("driver") == wasapi, "選んだ言語が設定に残り、機材の名前は日本語のまま");
        {
            AppCore core(folder, false);
            core.disableAsio();
            check(core.languageChoice() == 2 && core.isWasapi(), "次に開いても選んだ言語・WASAPI のまま");
            core.shutDown();
        }
        // 次の起動で本当に言語を決める所（Main.cpp の chooseLanguage と同じ関数）に、本体が書いた設定を読ませる（最終チェック 1 回目の H6）。
        // 前はこの関数を試験から呼べず、属性の名前や読む場所が本体とずれても合格のままだった
        {
            const auto args = [](std::initializer_list<const char*> list) {
                juce::StringArray a;
                for (const char* s : list)
                    a.add(juce::String::fromUTF8(s));
                return a;
            };
            const auto path = folder.getFullPathName();
            juce::StringArray withData = args({"--data"});
            withData.add(path);
            check(dataFolderFor(withData) == folder, "--data のフォルダーを本体と同じく読む", dataFolderFor(withData).getFullPathName().toStdString());
            check(L::chooseAtStart(withData, dataFolderFor(withData)) == L::Lang::Ko, "本体が設定に残した言語（韓国語）で次の起動の言語が決まる");
            juce::StringArray snapshot = args({"--snapshot", "x.png"});
            snapshot.addArray(withData);
            check(L::chooseAtStart(snapshot, dataFolderFor(snapshot)) == L::Lang::Ja, "写し（--snapshot）は設定より先に日本語");
            juce::StringArray preview = args({"--skin-preview", "pack.zip", "out"});
            preview.addArray(withData);
            check(L::chooseAtStart(preview, dataFolderFor(preview)) == L::Lang::Ja, "スキンの見た目の書き出し（--skin-preview）も日本語");
            juce::StringArray english = args({"--lang", "en", "--snapshot", "x.png"});
            english.addArray(withData);
            check(L::chooseAtStart(english, dataFolderFor(english)) == L::Lang::En, "--lang は写しと設定より先に効く");
            juce::StringArray unknown = args({"--lang", "xx"});
            unknown.addArray(withData);
            check(L::chooseAtStart(unknown, dataFolderFor(unknown)) == L::Lang::Ko, "読めない --lang は飛ばして設定の言語");
            const auto empty = folder.getChildFile("no-settings");
            empty.createDirectory();
            juce::StringArray none = args({"--data"});
            none.add(empty.getFullPathName());
            check(L::chooseAtStart(none, dataFolderFor(none)) == L::fromWindows(), "設定に言語がなければ Windows の表示言語");
            check(dataFolderFor(args({})) == juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Unleashing"), "--data がなければいつもの場所（読むだけで開かない）");
        }
        L::setCurrent(L::Lang::Ja);
        folder.deleteRecursively();
    }
    {
        // 2-1：録音デバイス（マイク）は畳まない。再生の 7.1ch は畳む
        const float frame[8] = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f};
        float l = 0.0f, r = 0.0f;
        PcCapture::fold(frame, 8, 1, &l, &r, false);
        check(l == 0.1f && r == 0.2f, "8 ch の録音デバイスは 1 本目と 2 本目だけ", std::to_string(l) + " / " + std::to_string(r));
        PcCapture::fold(frame, 8, 1, &l, &r, true);
        const float k = 0.70710678f;
        check(std::abs(l - (0.1f + k * (0.3f + 0.5f + 0.7f))) < 1e-6f && std::abs(r - (0.2f + k * (0.3f + 0.6f + 0.8f))) < 1e-6f, "7.1ch の再生は今までどおり畳む");
    }
    {
        // 2-10：曲の最後の 2 秒でレートが変わっても、今の曲の頭から流す
        const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-audit-bgm");
        folder.deleteRecursively();
        folder.createDirectory();
        juce::WavAudioFormat wav;
        const auto a = folder.getChildFile("a.wav");
        const auto b = folder.getChildFile("b.wav");
        writeSound(wav, a, 48000.0, 32, 48000 * 3, 2, [](int, int) { return 0.3f; });
        writeSound(wav, b, 48000.0, 32, 48000 * 6, 2, [](int, int) { return -0.3f; });
        BgmPlayer player;
        player.prepare(48000.0);
        std::atomic<bool> oneLoop{false};
        BgmReader reader(player, &oneLoop);
        BgmReader::Songs songs;
        songs[0] = a.getFullPathName();
        songs[1] = b.getFullPathName();
        reader.setSongs(songs);
        waitFor([&] { return reader.status() == BgmReader::Status::Ready; }, 5000);
        pullSound(player, 48000 + 24000);   // 1.5 秒。残りは 1.5 秒なので次の曲を先に読んでいる
        Sleep(200);
        check(reader.nowPlaying() == 0, "試験の前提：まだ 1 曲目が聞こえている", std::to_string(reader.nowPlaying()));
        player.prepare(44100.0);
        reader.setOutputRate(44100.0);
        Sleep(200);
        std::vector<float> l(256), r(256);
        for (int i = 0; i < 80; ++i)
            player.pull(l.data(), r.data(), 256, BgmPlayer::Stopped);
        Sleep(200);
        const auto after = pullSound(player, 44100);
        check(after.ok && after.left[20000] > 0.29f && reader.nowPlaying() == 0, "曲の最後の 2 秒でレートが変わっても今の曲の頭から流す", std::to_string(after.left[20000]) + " 行 " + std::to_string(reader.nowPlaying()));
        folder.deleteRecursively();
    }
}

// × でトレイにしまう・Windows の起動時に開く（仕様書 2.37・2.38）。スタートアップのフォルダーは試験用の場所にする
void startupAndTray()
{
    std::puts("× でトレイにしまう・Windows の起動時に開く（仕様書 2.37・2.38）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-startup");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto startupFolder = folder.getChildFile("startup");
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    StartupShortcut s(startupFolder);
    check(!s.exists() && !s.disabledInTaskManager(), "最初はショートカットがない");
    check(s.create(exe) && s.exists() && s.target() == exe, "ショートカットを作ると今の exe を向く", s.target().getFullPathName().toStdString());
    check(s.arguments() == "--startup" && s.file().getFileName() == "Unleashing.lnk", "起動時に開いたと分かる引数を付ける", s.arguments().toStdString());
    const auto other = folder.getChildFile("old").getChildFile("Unleashing.exe");
    other.create();
    check(s.create(other) && s.target() == other, "試験の前提：前のバージョンのフォルダーを向ける");
    check(s.refresh(exe) && s.target() == exe, "別の exe を向いていたら今の exe へ向け直す");
    check(!s.refresh(exe), "同じ exe なら書き直さない");
    {
        // zip の中から直に開いた exe は、エクスプローラーが一時フォルダーへ取り出して動かす。そこへは向け直さない。
        // 一時フォルダーが消えると、次のサインインで何も起動しなかった（最終チェック 1 回目の E9）
        const auto fromZip = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Temp1_Unleashing-1.00.zip").getChildFile("Unleashing-1.00").getChildFile("Unleashing.exe");
        fromZip.create();
        check(!s.refresh(fromZip) && s.target() == exe, "一時フォルダーの exe へは向け直さない", s.target().getFullPathName().toStdString());
        fromZip.getParentDirectory().getParentDirectory().deleteRecursively();
    }
    check(s.remove() && !s.exists(), "外せる");
    check(!s.refresh(exe) && !s.exists(), "ユーザーが消したら勝手に作り直さない");
    check(StartupShortcut().file().getParentDirectory() == StartupShortcut::startupFolder() && StartupShortcut::startupFolder().getFileName() == "Startup", "本物はスタートアップのフォルダー", StartupShortcut::startupFolder().getFullPathName().toStdString());

    // 本体の設定から
    const auto data = folder.getChildFile("data");
    data.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(data.getChildFile("settings.xml"), settings.toString());
    SetEnvironmentVariableW(L"UNL_TEST_STARTUP_FOLDER", startupFolder.getFullPathName().toWideCharPointer());
    {
        AppCore core(data, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        check(!core.trayOnClose() && !core.startWithWindows(), "本体の最初はどちらも切");
        bool told = false;
        core.onTrayChanged = [&](bool on) { told = on; };
        core.setTrayOnClose(true);
        check(core.trayOnClose() && told, "トレイにしまう設定を入にすると本体へ知らせる");
        // 最前面化（仕様書 2.105）
        bool onTop = false;
        core.onAlwaysOnTopChanged = [&](bool on) { onTop = on; };
        check(!core.alwaysOnTop(), "最前面化は最初は切");
        core.setAlwaysOnTop(true);
        check(core.alwaysOnTop() && onTop, "最前面化を入にすると本体へ知らせる");
        // 半透明化（仕様書 2.108）
        bool clear = false;
        core.onTranslucentChanged = [&](bool on) { clear = on; };
        check(!core.translucent(), "半透明化は最初は切");
        core.setTranslucent(true);
        check(core.translucent() && clear, "半透明化を入にすると本体へ知らせる");
        check(core.setStartWithWindows(true).isEmpty() && core.startWithWindows() && s.exists() && s.target() == exe, "設定から入にするとショートカットができる");
        check(!core.trayNoticeShown(), "しまった知らせはまだ出していない");
        core.markTrayNoticeShown();
        core.shutDown();
    }
    {
        AppCore core(data, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        check(core.trayOnClose() && core.trayNoticeShown(), "トレイの設定と知らせを出したことは次の起動でも残る");
        check(core.alwaysOnTop(), "最前面化は次の起動でも残る（仕様書 2.105）");
        check(core.translucent(), "半透明化は次の起動でも残る（仕様書 2.108）");
        core.setTranslucent(false);
        check(!core.translucent(), "半透明化を切に戻せる");
        core.setAlwaysOnTop(false);
        check(!core.alwaysOnTop(), "最前面化を切に戻せる");
        check(core.startWithWindows(), "ショートカットがあれば入");
        check(core.setStartWithWindows(false).isEmpty() && !core.startWithWindows() && !s.exists(), "切にするとショートカットを消す");
        core.hideVstWindows();
        core.showVstWindows();
        check(true, "VST の窓がなくても隠して戻せる");
        core.shutDown();
    }
    SetEnvironmentVariableW(L"UNL_TEST_STARTUP_FOLDER", nullptr);
    folder.deleteRecursively();
}

// 列の色（仕様書 2.40）。セーブデータに残り、「＊」が付き、列を外すと消える
void trackColours()
{
    std::puts("トラックの色（仕様書 2.40）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-colours");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    int send = -1;
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        // 最初から色分けしてある（仕様書 2.147）。マイク 赤・PC の音 黄・配信の音 青・モニター 緑。足したトラックは足した種類の色
        bool others = true;
        for (int id = 0; id < kColourIdCount; ++id)
            if (id != foldIdOfVoice(0) && id != foldIdOfVoice(1) && id != kOkeColourId && id != kMasterColourId && id != kMonitorColourId)
                others = others && core.trackColour(id) == -1;
        check(core.trackColour(foldIdOfVoice(0)) == 0 && core.trackColour(foldIdOfVoice(1)) == 0 && core.trackColour(kOkeColourId) == 2 && core.trackColour(kMasterColourId) == 7
                  && core.trackColour(kMonitorColourId) == 4 && others,
              "2.147 最初はマイク 赤・PC の音 黄・配信の音 青・モニター 緑で、ないトラックは色なし");
        core.addSlot(SlotSend);
        run(50);
        send = core.sends().empty() ? -1 : core.sends().front().index;
        check(send >= 0 && core.trackColour(foldIdOfSend(send)) == 9, "2.147 足したセンドは紫", std::to_string(send >= 0 ? core.trackColour(foldIdOfSend(send)) : -99));
        {
            // 種類ごとの色。BGM 水色・効果音 橙・アプリ 藍・別の入力 桃。外して同じ場所に別の種類を足すと、その種類の色
            std::vector<std::pair<int, int>> kinds{{SlotJukebox, 6}, {SlotPad, 1}, {SlotApp, 8}, {SlotInput, 10}};
            bool all = true;
            std::string seen;
            for (const auto& [kind, colour] : kinds) {
                core.addSlot(kind);
                run(50);
                int at = -1;
                for (const auto& s : core.sends())
                    if (s.index != send)
                        at = s.index;
                const int got = at >= 0 ? core.trackColour(foldIdOfSend(at)) : -99;
                seen += std::to_string(kind) + ":" + std::to_string(got) + " ";
                all = all && got == colour;
                if (at >= 0)
                    core.removeSend(at);
                run(50);
            }
            check(all, "2.147 BGM 水色・効果音 橙・アプリ 藍・別の入力 桃。外して同じ場所に別の種類を足すとその種類の色", seen);
        }
        // 色なしも保存に残す（2.147）。全部を色なしにして保存し、後で切り替えて色なしのままかを見る
        for (int id = 0; id < kColourIdCount; ++id)
            core.setTrackColour(id, -1);
        check(core.saveAs("plain") && !core.saves().modified, "試験の前提：色なしで保存する");
        core.setTrackColour(foldIdOfVoice(0), 7);
        core.setTrackColour(foldIdOfSend(send), 0);
        core.setTrackColour(kOkeColourId, 4);
        core.setTrackColour(kMasterColourId, 9);   // 配信に流す音（仕様書 2.91）
        run(50);
        check(core.trackColour(foldIdOfVoice(0)) == 7 && core.trackColour(foldIdOfSend(send)) == 0 && core.trackColour(kOkeColourId) == 4, "声・センド・PC の音に色を付けられる");
        core.refreshSaves();   // 画面では 1 秒後の自動保存で付く
        check(core.saves().modified, "色を変えるとセーブデータに「＊」が付く");
        core.setTrackColour(foldIdOfVoice(1), 99);
        check(core.trackColour(foldIdOfVoice(1)) == -1, "ない色の番号は「色なし」");
        check(core.trackColour(kMasterColourId) == 9 && core.trackColour(kOkeColourId) == 4, "配信に流す音にも PC の音と別に色を付けられる（2.91）");
        // 配信に流す音のロック（仕様書 2.92）。最初はロック（2026-11-14 ゆるいこ）
        check(core.masterLocked(), "最初はロックしている");
        check(core.saveAs("coloured"), "試験の前提：色を付けて保存する");
        const float masterBefore = core.params().masterFader.load();
        core.setMasterLocked(false);
        core.refreshSaves();
        check(!core.masterLocked() && core.saves().modified, "解除するとセーブデータに「＊」が付く");
        check(core.params().masterFader.load() == masterBefore, "解除しても音量は変わらない");
        check(core.saveAs("coloured"), "試験の前提：解除して保存する");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        check(core.trackColour(foldIdOfVoice(0)) == 7 && core.trackColour(foldIdOfSend(send)) == 0 && core.trackColour(kOkeColourId) == 4 && core.trackColour(kMasterColourId) == 9, "次の起動で色が戻る");
        check(!core.masterLocked(), "次の起動で解除も戻る（2.92）");
        check(core.switchSave("plain") && core.trackColour(foldIdOfVoice(0)) == -1 && core.trackColour(kOkeColourId) == -1 && core.trackColour(kMasterColourId) == -1, "セーブデータを切り替えると色も切り替わる");
        check(core.masterLocked(), "ロックしたセーブデータではロック");
        // 前の版のセーブデータ（masterLocked がない）はロックで開く。「＊」は付かない
        if (auto old = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("coloured.xml"))) {
            if (auto* params = old->getChildByName("PARAMS"))
                params->removeAttribute("masterLocked");
            writeTextFile(folder.getChildFile("saves").getChildFile("old.xml"), old->toString());
        }
        check(core.switchSave("old") && core.masterLocked() && !core.saves().modified, "前のバージョンのセーブデータはロックで開く");
        // 色を書いていない前のバージョンのセーブデータは初期の色で開き、「＊」は付かない（仕様書 2.147）
        if (auto old = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("coloured.xml"))) {
            if (auto* c = old->getChildByName("COLOURS"))
                old->removeChildElement(c, true);
            writeTextFile(folder.getChildFile("saves").getChildFile("oldcolours.xml"), old->toString());
        }
        check(core.switchSave("oldcolours") && core.trackColour(foldIdOfVoice(0)) == 0 && core.trackColour(kOkeColourId) == 2 && core.trackColour(kMasterColourId) == 7
                  && core.trackColour(kMonitorColourId) == 4 && core.trackColour(foldIdOfSend(send)) == 9 && !core.saves().modified,
              "2.147 色を書いていない前のセーブデータは初期の色で開き、「＊」は付かない");
        check(core.switchSave("coloured") && core.trackColour(foldIdOfVoice(0)) == 7 && core.trackColour(kOkeColourId) == 4 && !core.masterLocked(), "色を付けたセーブデータへ戻すと色も解除も戻る");
        // 切り替えの直後（落ち着くまでの約 2 秒）に変えても「＊」が付く（v0.34 の検査 1 回目）
        core.setTrackColour(foldIdOfVoice(0), 2);
        check(core.saves().modified, "切り替えの直後に変えても「＊」が付く");
        core.setTrackColour(foldIdOfVoice(0), 7);
        check(!core.saves().modified, "戻すと「＊」が消える");
        // 落ち着くまでの間に変えて、落ち着いた後で戻しても「＊」が消える（v0.34 の検査 2 回目）
        core.setTrackColour(foldIdOfVoice(0), 2);
        run(3500);
        core.refreshSaves();
        check(core.saves().modified, "落ち着いた後も変更は残る");
        core.setTrackColour(foldIdOfVoice(0), 7);
        core.refreshSaves();
        check(!core.saves().modified, "落ち着いた後で戻すと「＊」が消える");
        core.setMasterLocked(false);
        core.setTrackColour(foldIdOfSend(send), 3);
        core.removeSend(send);
        run(50);
        check(core.trackColour(foldIdOfSend(send)) == -1, "トラックを外すと色も消える");
        core.addSlot(SlotPad);
        run(50);
        const int again = core.sends().empty() ? -1 : core.sends().front().index;
        check(again == send && core.trackColour(foldIdOfSend(again)) == 1, "同じ場所に足したトラックは、足した種類の初期の色（効果音は橙）で始まる（2.147）");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// やめた「声と入力の列」（仕様書 2.86）。前の版の設定は「声だけ」で開く
void oldExtraWithInputs()
{
    std::puts("前のバージョンの「声と入力のトラック」（仕様書 2.86）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-extra-old");
    folder.deleteRecursively();
    folder.createDirectory();
    writeTextFile(folder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS driver=\"\" extraVoiceOnly=\"1\" extraWithInputs=\"1\"/>");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        check(core.extraSend() == ui::MixerModel::ExtraSend::Voice && core.params().extraVoiceOnly.load(), "前のバージョンの「声と入力のトラック」は「声だけ」で開く");
        core.setExtraSend(ui::MixerModel::ExtraSend::Master);
        core.setExtraSend(ui::MixerModel::ExtraSend::Voice);
        core.shutDown();
    }
    const auto saved = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
    check(saved != nullptr && saved->getBoolAttribute("extraVoiceOnly") && !saved->hasAttribute("extraWithInputs"), "保存し直すと「声と入力のトラック」は残らない");
    folder.deleteRecursively();
}

void keepMutes()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-mutes");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    juce::WavAudioFormat wav;
    const auto song = folder.getChildFile("song.wav");
    writeSound(wav, song, 48000.0, 24, 48000, 2, [](int, int) { return 0.1f; });
    const auto session = folder.getChildFile("session.xml");
    auto savedParams = [&] {
        auto xml = juce::XmlDocument::parse(session);
        return xml != nullptr && xml->getChildByName("PARAMS") != nullptr ? std::make_unique<juce::XmlElement>(*xml->getChildByName("PARAMS")) : nullptr;
    };
    auto savedSendMute = [&](int index) {
        auto xml = juce::XmlDocument::parse(session);
        if (xml != nullptr)
            if (auto* sends = xml->getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND"))
                    if (s->getIntAttribute("index", -1) == index)
                        return s->getBoolAttribute("mute", false);
        return false;
    };
    auto start = [&](AppCore& core) {
        core.disableAsio();
        core.startUp(false);
        run(50);
    };

    int send = -1, pad = -1;
    {
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        check(!p.voiceMutes[0].load() && !p.okeMute.load(), "初めての起動はミュートなし");
        core.addSlot(SlotSend);
        core.addSlot(SlotPad);
        core.addSlot(SlotJukebox);
        run(50);
        for (const auto& s : core.sends()) {
            if (s.kind == SlotSend)
                send = s.index;
            if (s.kind == SlotPad)
                pad = s.index;
        }
        check(send >= 0 && pad >= 0, "試験の前提：センドとポン出しを足した");
        core.setSong(0, song.getFullPathName());
        p.bgmAuto.store(true);   // 足したときは「常に」（仕様書 2.136）。この試験は自動で流す形で見る
        check(p.bgmAuto.load(), "試験の前提：ジュークボックスは自動");
        core.saveAs("m");
        run(1300);

        // 画面のボタンを通さずに変えても残す（ホットキーと同じ）
        p.voiceMutes[0].store(true);
        p.okeMute.store(true);
        p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].store(true);
        p.sendMutes[static_cast<size_t>(juce::jmax(0, pad))].store(true);
        p.bgmMute.store(true);
        core.setBgmTransport(BgmPlayer::Stopped);
        run(1500);
        auto x = savedParams();
        check(x != nullptr && x->getBoolAttribute("voiceMute") && x->getBoolAttribute("okeMute") && x->getBoolAttribute("bgmMute"), "押して 1 秒ほどで自動保存に入る");
        check(savedSendMute(send) && savedSendMute(pad), "足したトラックのミュートも自動保存に入る");
        core.refreshSaves();
        check(!core.saves().modified, "ミュートでは ＊ が付かない");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(p.voiceMutes[0].load() && !p.voiceMutes[1].load(), "起動すると声のミュートが戻る");
        check(!p.voiceMutesOther[0].load(), "配信の側だけのミュートは配信の側だけで戻る（仕様書 2.115）");
        check(p.okeMute.load(), "起動すると PC の音のミュートが戻る");
        check(p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].load() && p.sendMutes[static_cast<size_t>(juce::jmax(0, pad))].load(), "起動するとセンドとポン出しのミュートが戻る");
        check(p.bgmMute.load(), "起動するとジュークボックスのミュートが戻る");
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "PC の音のミュートと自動が戻っても BGM は流れない");
        check(!core.onBreak(), "休憩ではない");
        run(300);
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "少し待っても流れない");
        const auto log = folder.getChildFile("app.log").loadFileAsString();
        // 試験は配信の側だけをミュートしている（仕様書 2.115）
        check(log.contains("mutes kept from last time: voice (stream only), oke, send " + juce::String(send + 1)) && log.contains(", bgm"), "持ち越したミュートを記録に書く", log.fromFirstOccurrenceOf("mutes kept", true, false).upToFirstOccurrenceOf("\n", false, false).toStdString());

        // セーブデータを切り替えると、切り替えた先のミュートになる（仕様書 2.128。前は変えなかった）
        core.saveAs("muted");
        p.voiceMutes[0].store(false);
        core.saveAs("open");
        p.voiceMutes[0].store(true);
        check(core.switchSave("open") && !p.voiceMutes[0].load(), "ミュートなしで保存したものへ切り替えるとミュートが外れる");
        check(core.switchSave("muted") && p.voiceMutes[0].load(), "ミュートして保存したものへ切り替えるとミュートになる");
        check(!core.saves().modified, "ミュートが変わっても ＊ は付かない");
        // 全ミュートの間は外さない。戻したときに切り替えた先のミュートになる
        core.setBreak(true);
        check(core.switchSave("open") && p.voiceMutes[0].load() && p.voiceMutesOther[0].load(), "全ミュートの間は切り替えても外れない");
        core.setBreak(false);
        check(!p.voiceMutes[0].load(), "全ミュートを戻すと切り替えた先のミュートになる");

        // 外したものは外したまま開く
        p.okeMute.store(false);
        p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].store(false);
        p.bgmMute.store(false);
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(!p.voiceMutes[0].load() && !p.okeMute.load() && !p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].load() && !p.bgmMute.load(), "外したものは外して開く");
        check(p.sendMutes[static_cast<size_t>(juce::jmax(0, pad))].load(), "ポン出しはミュートのまま");
        // 左右別：右だけのミュート
        core.setVoiceSplit(true);
        run(50);
        p.voiceMutes[1].store(true);
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(core.voiceSplit() && !p.voiceMutes[0].load() && p.voiceMutes[1].load(), "左右別の右だけのミュートが戻る");
        // 休憩中に閉じたら、休憩を戻したときの状態を残す
        core.setBreak(true);
        check(p.voiceMutes[0].load() && p.voiceMutes[1].load() && p.okeMute.load() && p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].load(), "試験の前提：休憩で全部ミュート");
        run(1500);
        auto x = savedParams();
        check(x != nullptr && !x->getBoolAttribute("voiceMute") && x->getBoolAttribute("voiceMuteR") && !x->getBoolAttribute("okeMute") && !savedSendMute(send), "休憩中は押す前の状態を残す");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(!core.onBreak() && !p.voiceMutes[0].load() && p.voiceMutes[1].load() && !p.okeMute.load() && !p.sendMutes[static_cast<size_t>(juce::jmax(0, send))].load(), "休憩中に閉じたら、休憩を戻した状態で開く");
        // 休憩中に「1 つ」へ戻して閉じたら、5.5 の読み替えで残す
        core.setBreak(true);
        core.setVoiceSplit(false);
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(!core.voiceSplit() && p.voiceMutes[0].load() && !p.voiceMutes[1].load(), "休憩中に「1 つ」へ戻したら、片方のミュートは 1 つのミュートになる");
        p.voiceMutes[0].store(true);
        p.okeMute.store(true);
        run(1500);
        core.shutDown();
    }
    // マイクのミュートを 3 つに分ける前（仕様書 2.115 より前）の保存。ミュート ON は両方 ON で開く
    {
        auto xml = juce::XmlDocument::parse(session);
        check(xml != nullptr, "試験の前提：自動保存を読める");
        if (xml != nullptr) {
            auto* x = xml->getChildByName("PARAMS");
            check(x->hasAttribute("voiceMuteOther"), "配信以外の側のミュートも保存に残る");
            x->setAttribute("voiceMute", true);
            x->removeAttribute("voiceMuteOther");
            x->removeAttribute("voiceMuteOtherR");
            session.replaceWithText(xml->toString());
            folder.getChildFile("session.backup.xml").deleteFile();
        }
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(p.voiceMutes[0].load() && p.voiceMutesOther[0].load(), "前のバージョンのミュート ON は両方 ON で開く");
        p.voiceMutes[0].store(false);
        p.voiceMutesOther[0].store(true);
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(!p.voiceMutes[0].load() && p.voiceMutesOther[0].load(), "配信以外の側だけのミュートも起動で戻る");
        p.voiceMutesOther[0].store(false);
        run(1500);
        core.shutDown();
    }
    // v0.27 までの保存にはミュートがない。外して開く
    {
        auto xml = juce::XmlDocument::parse(session);
        check(xml != nullptr, "試験の前提：自動保存を読める");
        if (xml != nullptr) {
            auto* x = xml->getChildByName("PARAMS");
            for (auto* name : {"voiceMute", "voiceMuteR", "voiceMuteOther", "voiceMuteOtherR", "okeMute", "bgmMute"})
                x->removeAttribute(name);
            for (auto* s : xml->getChildByName("SENDS")->getChildWithTagNameIterator("SEND"))
                s->removeAttribute("mute");
            session.replaceWithText(xml->toString());
            folder.getChildFile("session.backup.xml").deleteFile();
        }
        AppCore core(folder, false);
        auto& p = core.params();
        start(core);
        check(!p.voiceMutes[0].load() && !p.okeMute.load() && !p.bgmMute.load() && !p.sendMutes[static_cast<size_t>(juce::jmax(0, pad))].load(), "前のバージョンの保存はミュートを外して開く");
        core.shutDown();
    }
    folder.deleteRecursively();
}


// 配信の音のミュート・PC の音と配信の音を畳む・モニターの色を残す（仕様書 2.98）
// --- キーボードのフック（仕様書 2.101）-------------------------------------------------
// 本物のフックへ F22〜F24 を送る。ふだんのアプリでは何も起きないキー

static void sendKey(WORD key, bool down)
{
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = key;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(INPUT));
}

// 先にかけておく別のフック。Unleashing のフックがキーを止めずに渡すかを見る
struct SpyHook {
    static inline std::atomic<int> f24Downs{0};
    std::thread thread;
    std::atomic<DWORD> id{0};

    static LRESULT CALLBACK proc(int code, WPARAM wParam, LPARAM lParam)
    {
        if (code == HC_ACTION && lParam != 0 && reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam)->vkCode == VK_F24 && (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN))
            f24Downs.fetch_add(1);
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }
    void start()
    {
        thread = std::thread([this] {
            MSG m;
            PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
            HHOOK h = SetWindowsHookExW(WH_KEYBOARD_LL, &SpyHook::proc, GetModuleHandleW(nullptr), 0);
            id.store(GetCurrentThreadId());
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            }
            if (h != nullptr)
                UnhookWindowsHookEx(h);
        });
        while (id.load() == 0)
            Sleep(1);
    }
    void stop()
    {
        while (!PostThreadMessageW(id.load(), WM_QUIT, 0, 0))
            Sleep(1);
        thread.join();
    }
};

void keyHook2101()
{
    std::puts("キーボードのフック（仕様書 2.101）");
    auto& service = KeyHookService::instance();
    std::atomic<int> a{0}, b{0}, c{0}, d{0};
    GlobalHotkeys one, two;
    one.start({{0, ui::packKeys({VK_F22})}, {0, ui::packKeys({VK_F22, VK_F23, VK_F24})}}, [&](int i) { (i == 0 ? a : b).fetch_add(1); });
    two.start({{0, ui::packKeys({VK_F22})}, {0, ui::packKeys({VK_F23})}}, [&](int i) { (i == 0 ? c : d).fetch_add(1); });
    check(service.hooked() && one.registered(0) && one.registered(1) && two.registered(1), "キーを入れるとフックがかかる");
    SpyHook spy;
    SpyHook::f24Downs.store(0);
    spy.start();
    // 別のフックより後にかけ直して、先に知らせを受ける形にする
    const int before = service.rehooksForTest();
    service.rehookNowForTest();
    check(waitFor([&] { return service.rehooksForTest() > before; }, 2000) && service.hooked(), "かけ直せる（新しいフックをかけてから古いものを外す）");

    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    check(waitFor([&] { return a.load() == 1 && c.load() == 1; }, 2000), "F22 で 2 つの一覧の F22 の働きが両方動く（Unleashing の中の被り）", std::to_string(a.load()) + " " + std::to_string(c.load()));
    sendKey(VK_F22, true);
    sendKey(VK_F22, true);
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    run(300);
    check(a.load() == 2 && c.load() == 2, "押し続けても繰り返さない", std::to_string(a.load()));
    sendKey(VK_F22, true);
    sendKey(VK_F23, true);
    sendKey(VK_F24, true);
    sendKey(VK_F24, false);
    sendKey(VK_F23, false);
    sendKey(VK_F22, false);
    check(waitFor([&] { return b.load() == 1 && d.load() == 1; }, 2000) && a.load() == 3 && c.load() == 3,
          "F22 + F23 + F24 で 3 つの組・F23・F22 の働きが全部動く（重なる組）", std::to_string(a.load()) + " " + std::to_string(b.load()) + " " + std::to_string(c.load()) + " " + std::to_string(d.load()));
    check(waitFor([&] { return SpyHook::f24Downs.load() >= 1; }, 2000), "キーは止めずにほかのフックへもそのまま渡す");
    // 順番は問わない
    sendKey(VK_F24, true);
    sendKey(VK_F23, true);
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    sendKey(VK_F23, false);
    sendKey(VK_F24, false);
    check(waitFor([&] { return b.load() == 2; }, 2000), "押す順番は問わない", std::to_string(b.load()));
    one.stop();
    const int aBefore = a.load();
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    check(waitFor([&] { return c.load() == 5; }, 2000) && a.load() == aBefore, "外した一覧の働きは動かない", std::to_string(c.load()));
    two.stop();
    check(service.bindingCountForTest() > 0 || !service.hooked(), "キーがなくなればフックを外す");
    // 入れ方（本物のフックで）
    service.beginCapture();
    check(service.hooked(), "入れている間はフックをかける");
    sendKey(VK_F22, true);
    sendKey(VK_F24, true);
    sendKey(VK_F22, false);
    sendKey(VK_F24, false);
    check(waitFor([&] { return service.captureState().phase == ui::ChordCapture::Done; }, 2000) && ui::chordName(service.captureState().chord) == "F22 + F24",
          "全部押して離すと組が決まる", ui::chordName(service.captureState().chord).toStdString());
    service.endCapture();
    spy.stop();
}

// マイクのミュートの 3 つのキーが重なったら大きい組だけ動く（仕様書 2.123）。本物のフックに F22・F23 を送る
void micMuteKeys2123()
{
    std::puts("マイクのミュートの 3 つのキーの重なり（仕様書 2.123）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-2123");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    AppCore core(folder, false);
    core.disableAsio();
    core.startUp(false);
    run(50);
    auto& p = core.params();
    // 「配信だけ」を分けて使える形（OBS 以外の出力が声だけ）
    p.extraActive.store(true);
    p.extraVoiceOnly.store(true);
    core.storeHotkey(ui::kHotkeyVoiceMute, 0, ui::packKeys({VK_F22}));
    core.storeHotkey(ui::kHotkeyVoiceMuteStream, 0, ui::packKeys({VK_F22, VK_F23}));
    run(100);
    const auto clear = [&] {
        p.voiceMutes[0].store(false);
        p.voiceMutesOther[0].store(false);
    };
    const auto streamOnly = [&] { return p.voiceMutes[0].load() && !p.voiceMutesOther[0].load(); };
    const auto bothOn = [&] { return p.voiceMutes[0].load() && p.voiceMutesOther[0].load(); };
    const auto show = [&] { return std::to_string(p.voiceMutes[0].load()) + " " + std::to_string(p.voiceMutesOther[0].load()); };

    clear();
    sendKey(VK_F22, true);
    check(waitFor(bothOn, 2000), "F22 で「両方」が動く", show());
    sendKey(VK_F23, true);
    sendKey(VK_F23, false);
    sendKey(VK_F22, false);
    check(waitFor(streamOnly, 2000), "F22 を押したまま F23 で「両方」を戻して「配信だけ」だけ", show());
    run(100);
    clear();
    sendKey(VK_F23, true);
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    sendKey(VK_F23, false);
    check(waitFor(streamOnly, 2000), "F23 を先に押して F22 で一緒にそろうと「配信だけ」だけ", show());
    run(100);
    // 離してから押し直せば小さい組も動く
    clear();
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    check(waitFor(bothOn, 2000), "離してから F22 だけなら「両方」", show());
    run(100);
    // 分けて使えないときは「配信だけ」は何もしないので、「両方」が今までどおり動く
    p.extraActive.store(false);
    clear();
    sendKey(VK_F23, true);
    sendKey(VK_F22, true);
    sendKey(VK_F22, false);
    sendKey(VK_F23, false);
    check(waitFor(bothOn, 2000), "分けて使えないときは「両方」が動く", show());
    p.extraActive.store(true);
    // 鎖のマークの言葉
    juce::String linked;
    for (const auto& row : core.hotkeyRows())
        if (row.id == ui::kHotkeyVoiceMute)
            linked = row.linked;
    check(linked.contains(ui::ja("大きい組だけ動きます")) && !linked.contains(ui::ja("一緒に動きます")), "鎖のマークに触れると「大きい組だけ動きます」", linked.toStdString());
    // ほかの働きとの被りは今までどおり一緒に動く
    core.storeHotkey(ui::kHotkeyOkeMute, 0, ui::packKeys({VK_F22, VK_F23}));
    linked = {};
    for (const auto& row : core.hotkeyRows())
        if (row.id == ui::kHotkeyVoiceMute)
            linked = row.linked;
    check(linked.contains(ui::ja("一緒に動きます：「PC の音のミュート」")) && linked.contains(ui::ja("大きい組だけ動きます")), "ほかの働きとの被りは「一緒に動きます」のまま", linked.toStdString());
    core.storeHotkey(ui::kHotkeyOkeMute, 0, 0);
    core.storeHotkey(ui::kHotkeyVoiceMute, 0, 0);
    core.storeHotkey(ui::kHotkeyVoiceMuteStream, 0, 0);
    core.shutDown();
    folder.deleteRecursively();
}

// セーブデータの中で、その値を持つ最初の要素
static const juce::XmlElement* elementWithAttribute(const juce::XmlElement& e, const juce::String& name)
{
    if (e.hasAttribute(name))
        return &e;
    for (const auto* child : e.getChildIterator())
        if (const auto* found = elementWithAttribute(*child, name))
            return found;
    return nullptr;
}

// 前の版のセーブデータを作るために、その値をどこからも消す
static void removeAttributeEverywhere(juce::XmlElement& e, const juce::String& name)
{
    e.removeAttribute(name);
    for (auto* child : e.getChildIterator())
        removeAttributeEverywhere(*child, name);
}

// 効果音の「再生中に同じボタンを押した時」（仕様書 2.126・2.137）。セーブデータに残り、切り替えで変わる
void padOverlap2126()
{
    std::puts("効果音の重ねて再生（仕様書 2.126）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-2126");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        core.addSlot(SlotPad);
        run(50);
        int slot = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotPad)
                slot = s.index;
        check(slot >= 0 && core.padOverlap(slot) && core.engineForTest().pads(slot).overlap(), "足した効果音は重ねて再生で始まる（仕様書 2.137）");
        if (slot < 0)
            return;
        const auto saves = folder.getChildFile("saves");
        core.saveAs("overlap");
        {
            const auto xml = juce::XmlDocument::parse(saves.getChildFile("overlap.xml"));
            const auto* e = xml != nullptr ? elementWithAttribute(*xml, "padOverlap") : nullptr;
            check(e != nullptr && e->getBoolAttribute("padOverlap", false), "重ねて再生の値を書く");
        }
        core.setPadOverlap(slot, false);
        core.refreshSaves();
        check(!core.padOverlap(slot) && !core.engineForTest().pads(slot).overlap() && core.saves().modified, "再生停止にすると音の処理へ渡り、＊ が付く");
        core.saveAs("stop");
        {
            const auto xml = juce::XmlDocument::parse(saves.getChildFile("stop.xml"));
            const auto* e = xml != nullptr ? elementWithAttribute(*xml, "padOverlap") : nullptr;
            check(e != nullptr && !e->getBoolAttribute("padOverlap", true), "再生停止でも値を書く（仕様書 2.137）");
            // 値の入っていない古いセーブデータ（v1.00 までの「再生停止」）は「重ねて再生」で開く
            if (xml != nullptr) {
                removeAttributeEverywhere(*xml, "padOverlap");
                writeTextFile(saves.getChildFile("old.xml"), xml->toString());
            }
        }
        check(core.switchSave("overlap") && core.padOverlap(slot) && core.engineForTest().pads(slot).overlap(), "重ねて再生で保存したものへ切り替えると重ねて再生");
        check(core.switchSave("stop") && !core.padOverlap(slot) && !core.engineForTest().pads(slot).overlap(), "再生停止で保存したものへ切り替えると再生停止");
        check(core.switchSave("old") && core.padOverlap(slot) && core.engineForTest().pads(slot).overlap(), "値の入っていない古いセーブデータは重ねて再生で開く");
        check(core.switchSave("stop"), "試験の前提：再生停止へ戻す");
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        int slot = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotPad)
                slot = s.index;
        check(slot >= 0 && !core.padOverlap(slot) && !core.engineForTest().pads(slot).overlap(), "起動すると再生停止のまま");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// BGM の詳細設定の初期値（仕様書 2.136）と、OBS 以外の出力の送る音の初期値（仕様書 2.139）
void newDefaults2136()
{
    std::puts("BGM の詳細設定と送る音の初期値（仕様書 2.136・2.139）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-2136");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    // extraVoiceOnly を書いていない設定
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        auto& p = core.params();
        check(core.extraSend() == ui::MixerModel::ExtraSend::Voice && p.extraVoiceOnly.load(), "値のない設定は送る音を「声だけ」で開く");
        core.addSlot(SlotJukebox);
        run(50);
        check(!p.bgmAuto.load() && !p.bgmOneLoop.load() && p.bgmFadeIn.load() == 2.0f && p.bgmFadeOut.load() == 2.0f && p.bgmCrossfade.load(),
              "足した BGM は順に・常に・フェード 2 秒ずつ・クロスフェード ON");
        p.bgmAuto.store(true);
        p.bgmFadeIn.store(0.5f);
        p.bgmFadeOut.store(0.0f);
        p.bgmCrossfade.store(false);
        core.saveAs("set");
        const auto saves = folder.getChildFile("saves");
        if (auto xml = juce::XmlDocument::parse(saves.getChildFile("set.xml"))) {
            for (const char* name : {"bgmAuto", "bgmOneLoop", "bgmFadeIn", "bgmFadeOut", "bgmCrossfade"})
                removeAttributeEverywhere(*xml, name);
            writeTextFile(saves.getChildFile("old.xml"), xml->toString());
        }
        check(core.switchSave("old") && !p.bgmAuto.load() && !p.bgmOneLoop.load() && p.bgmFadeIn.load() == 2.0f && p.bgmFadeOut.load() == 2.0f && p.bgmCrossfade.load(),
              "値のない古いセーブデータは新しい初期値で開く", std::to_string(p.bgmFadeIn.load()) + " " + std::to_string(p.bgmFadeOut.load()));
        check(core.switchSave("set") && p.bgmAuto.load() && p.bgmFadeIn.load() == 0.5f && p.bgmFadeOut.load() == 0.0f && !p.bgmCrossfade.load(),
              "値のあるセーブデータは書いてある値で開く");
        // 今使っている人の「配信の音」は次の起動でもそのまま
        core.setExtraSend(ui::MixerModel::ExtraSend::Master);
        run(1500);
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        run(50);
        check(core.extraSend() == ui::MixerModel::ExtraSend::Master && !core.params().extraVoiceOnly.load(), "設定に入っている「配信の音」はそのまま読む");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 保存の係だけ（仕様書 2.124）。遅いディスクのまねでも渡すのはすぐ・同じファイルの古い書き待ちは捨てる・控えには前の中身。
// 関門の 4 回目の ASan の版で「書き終えると一番新しい中身」が 1 回だけ落ちた。理由がわかるように、落ちたら中身と待ちの結果を出す
void saveWriterQueue2124()
{
    SaveWriter::writeInPlaceForTests.store(false);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-2124-queue");
    folder.deleteRecursively();
    folder.createDirectory();
    {
        SaveWriter w;
        w.setDelayForTest(400);
        const auto file = folder.getChildFile("a.xml");
        const auto backup = folder.getChildFile("a.backup.xml");
        writeTextFile(file, "0");
        const double t0 = PcCapture::qpcSeconds();
        w.submit({file, "1", backup, 1});
        w.submit({file, "2", backup, 2});
        w.submit({file, "3", backup, 3});
        const double handed = PcCapture::qpcSeconds() - t0;
        check(handed < 0.05, "書くのが遅くても渡すのはすぐ", std::to_string(handed * 1000.0) + " ms");
        const double f0 = PcCapture::qpcSeconds();
        const bool flushed = w.flush(file, 10000);
        const double waited = PcCapture::qpcSeconds() - f0;
        const auto got = file.loadFileAsString();
        const auto results = w.take();
        {
            std::string why = std::string(flushed ? "待ち終えた " : "待ちが切れた ") + std::to_string(static_cast<int>(waited * 1000.0)) + " ms・中身「" + got.toStdString() +
                              "」・ある " + (file.existsAsFile() ? "1" : "0") + "・大きさ " + std::to_string(file.getSize()) + "・結果";
            for (const auto& r : results)
                why += " " + std::to_string(r.tag) + (r.ok ? "○" : "×");
            if (got != "3") {
                Sleep(300);
                why += "・0.3 秒後の中身「" + file.loadFileAsString().toStdString() + "」";
            }
            check(flushed && got == "3", "書き終えると一番新しい中身", why);
        }
        check(w.replacedForTest() >= 1 && results.size() <= 2 && !results.empty() && results.back().tag == 3 && results.back().ok, "同じファイルの古い書き待ちは捨てて新しい方だけ書く",
              std::to_string(w.replacedForTest()) + " " + std::to_string(results.size()));
        // 係がどこで次を取るかで、書くのは 1→3・2→3・3 だけのどれかになる。控えはどれでも最後に書く前の中身（3 ではない）
        {
            const auto b = backup.loadFileAsString();
            check(b == "0" || b == "1" || b == "2", "控えには置き換える前の中身", b.toStdString());
        }
        // 別のファイルの書き待ちは待たない
        const auto other = folder.getChildFile("b.xml");
        w.setDelayForTest(1500);
        w.submit({file, "4", {}, 4});
        const double t1 = PcCapture::qpcSeconds();
        check(w.flush(other, 10000) && PcCapture::qpcSeconds() - t1 < 0.2, "書き待ちのない別のファイルは待たない");
        check(w.flushAll(10000) && file.loadFileAsString() == "4" && w.idle(), "全部書き終えるまで待てる");
        // 書けないときは結果で知らせる（一時ファイルの場所がフォルダーで塞がっている）
        w.setDelayForTest(0);
        w.take();   // ここまでの結果は捨てる
        const auto blocked = folder.getChildFile("c.xml");
        blocked.getSiblingFile("c.xml.tmp").createDirectory();
        w.submit({blocked, "x", {}, 9});
        w.flushAll(10000);
        const auto failed = w.take();
        check(failed.size() == 1 && !failed[0].ok && failed[0].tag == 9, "書けなかったら結果で知らせる");
        w.stop();
        w.submit({file, "5", {}, 5});
        check(file.loadFileAsString() == "5", "止めた後はその場で書く（終わるときの最後の保存）");
    }
    folder.deleteRecursively();
}

// 保存を画面とは別のスレッドで書く（仕様書 2.124）
void saveWriter2124()
{
    std::puts("保存を画面とは別のスレッドで書く（仕様書 2.124）");
    saveWriterQueue2124();
    SaveWriter::writeInPlaceForTests.store(false);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-2124");
    folder.deleteRecursively();
    folder.createDirectory();
    // 本体：書き込みが 2 秒かかっても画面の時計は止まらない・閉じるときに書き終える
    {
        const auto data = folder.getChildFile("core");
        data.createDirectory();
        const auto vstFolder = data.getChildFile("vst");
        vstFolder.createDirectory();
        juce::XmlElement settings("UNLEASHING_SETTINGS");
        settings.setAttribute("vst2FoldersAdded", true);
        settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
        writeTextFile(data.getChildFile("settings.xml"), settings.toString());
        {
            AppCore core(data, false);
            core.disableAsio();
            core.startUp(false);
            run(300);
            core.saveWriterForTest().flushAll(10000);
            core.saveWriterForTest().setDelayForTest(2000);
            auto& p = core.params();
            p.masterMute.store(true);
            core.storeHotkey(ui::kHotkeyOkeMute, 0, ui::packKeys({VK_F21}));   // 設定も書く
            const double t0 = PcCapture::qpcSeconds();
            run(1600);
            const double took = PcCapture::qpcSeconds() - t0;
            check(took < 1.9, "書き込みが 2 秒かかっても画面の時計は止まらない", std::to_string(took * 1000.0) + " ms");
            check(!core.saveWriterForTest().idle(), "試験の前提：まだ書いている");
            core.shutDown();
            check(core.saveWriterForTest().idle(), "閉じるときに書き待ちを書き終える");
        }
        auto session = juce::XmlDocument::parse(data.getChildFile("session.xml"));
        auto* params = session != nullptr ? session->getChildByName("PARAMS") : nullptr;
        check(params != nullptr && params->getBoolAttribute("masterMute"), "閉じた後の session.xml に最後の変更がある");
        const auto okeKey = [&] {
            auto xml = juce::XmlDocument::parse(data.getChildFile("settings.xml"));
            return xml != nullptr ? xml->getIntAttribute("okeMuteKey") : -1;
        };
        check(okeKey() == static_cast<int>(ui::packKeys({VK_F21})), "閉じた後の settings.xml に最後の変更がある", std::to_string(okeKey()));
        // 書けなかった設定は 5 秒ごとに書き直す
        {
            AppCore core(data, false);
            core.disableAsio();
            core.startUp(false);
            run(300);
            core.saveWriterForTest().flushAll(10000);
            const auto tmp = data.getChildFile("settings.xml.tmp");
            tmp.createDirectory();
            core.storeHotkey(ui::kHotkeyOkeMute, 0, ui::packKeys({VK_F20}));
            run(600);
            check(core.settingsSaveFailedForTest(), "書けなかった設定は失敗として残す");
            tmp.deleteRecursively();
            check(waitFor([&] { return !core.settingsSaveFailedForTest(); }, 8000), "書けるようになったら書き直す");
            core.shutDown();
        }
        check(okeKey() == static_cast<int>(ui::packKeys({VK_F20})), "書き直した設定が残る", std::to_string(okeKey()));
        // session.xml が書けなかった後に中身が前に書けたものへ戻ったら、書けないままでも「保存できません」を消す（検査の指摘）
        {
            AppCore core(data, false);
            core.disableAsio();
            core.startUp(false);
            run(300);
            core.saveWriterForTest().flushAll(10000);
            auto& p = core.params();
            const bool before = p.masterMute.load();
            const auto tmp = data.getChildFile("session.xml.tmp");
            tmp.createDirectory();
            p.masterMute.store(!before);
            check(waitFor([&] { return core.sessionSaveFailingForTest(); }, 5000), "試験の前提：session.xml が書けない");
            p.masterMute.store(before);
            check(waitFor([&] { return !core.sessionSaveFailingForTest(); }, 9000), "中身が前に書けたものへ戻ると「保存できません」が消える");
            tmp.deleteRecursively();
            core.shutDown();
        }
    }
    folder.deleteRecursively();
    SaveWriter::writeInPlaceForTests.store(true);
}

void keep298()
{
    std::puts("配信の音のミュートと畳むと色を残す（仕様書 2.98）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-298");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    const auto session = folder.getChildFile("session.xml");
    auto start = [&](AppCore& core) {
        core.disableAsio();
        core.startUp(false);
        run(50);
    };
    {
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        check(!p.masterMute.load() && !core.isFolded(kOkeFoldId) && !core.isFolded(kMasterFoldId) && core.trackColour(kMonitorColourId) == 4, "初めての起動は配信の音のミュートなし・畳まない・モニターは緑（2.147）");
        p.masterMute.store(true);
        core.setFolded(kOkeFoldId, true);
        core.setFolded(kMasterFoldId, true);
        core.setTrackColour(kMonitorColourId, 6);
        core.setBreak(true);
        check(p.masterMute.load(), "休憩にしても配信の音のミュートはそのまま");
        core.setBreak(false);
        check(p.masterMute.load(), "休憩を戻しても配信の音のミュートはそのまま");
        p.masterMute.store(false);
        core.setBreak(true);
        core.setBreak(false);
        check(!p.masterMute.load(), "外していれば休憩の後も外したまま");
        p.masterMute.store(true);
        run(1500);
        auto xml = juce::XmlDocument::parse(session);
        auto* x = xml != nullptr ? xml->getChildByName("PARAMS") : nullptr;
        check(x != nullptr && x->getBoolAttribute("masterMute"), "押して 1 秒ほどで自動保存に入る");
        core.shutDown();
    }
    {
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        check(p.masterMute.load(), "起動すると配信の音のミュートが戻る");
        check(core.isFolded(kOkeFoldId) && core.isFolded(kMasterFoldId), "起動すると PC の音と配信の音を畳んだまま開く");
        check(core.trackColour(kMonitorColourId) == 6, "起動するとモニターの色が戻る");
        const auto log = folder.getChildFile("app.log").loadFileAsString();
        check(log.contains("mutes kept from last time: master"), "持ち越した配信の音のミュートを記録に書く", log.fromFirstOccurrenceOf("mutes kept", true, false).upToFirstOccurrenceOf("\n", false, false).toStdString());
        core.shutDown();
    }
    {
        // 前の版の保存：配信の音のミュート・PC の音と配信の音の畳む・モニターの色がない
        auto xml = juce::XmlDocument::parse(session);
        check(xml != nullptr, "試験の前提：自動保存を読める");
        if (xml != nullptr) {
            if (auto* x = xml->getChildByName("PARAMS"))
                x->removeAttribute("masterMute");
            if (auto* f = xml->getChildByName("FOLDED")) {
                f->removeAttribute("f" + juce::String(kOkeFoldId));
                f->removeAttribute("f" + juce::String(kMasterFoldId));
            }
            if (auto* c = xml->getChildByName("COLOURS"))
                c->removeAttribute("c" + juce::String(kMonitorColourId));
            writeTextFile(session, xml->toString());
            folder.getChildFile("session.backup.xml").deleteFile();
        }
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        check(!p.masterMute.load() && !core.isFolded(kOkeFoldId) && !core.isFolded(kMasterFoldId) && core.trackColour(kMonitorColourId) == 4, "前のバージョンの保存は配信の音のミュートなし・畳まない・色を書いていないモニターは緑で開く（2.147）");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 内蔵リバーブの強さと声の内蔵リミッターの初期値（仕様書 2.97・2026-11-15 ゆるいこ）。初めての起動・足した列・前の版の保存
void startValues297()
{
    std::puts("内蔵リバーブの強さと声の内蔵リミッターの初期値（仕様書 2.97）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-starts");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    const auto session = folder.getChildFile("session.xml");
    auto start = [&](AppCore& core) {
        core.disableAsio();
        core.startUp(false);
        run(50);
    };
    const auto fxOf = [](MixerEngine::Params& p, int i) -> StripParams& { return p.stripFx[static_cast<size_t>(i)]; };

    {
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        bool fresh = true;
        for (int i = 0; i < kStripFxCount; ++i)
            fresh = fresh && !fxOf(p, i).reverbOn.load() && fxOf(p, i).reverbAmount.load() == kReverbStartAmount;
        check(fresh, "初めての起動は内蔵リバーブが OFF で強さ 60");
        check(fxOf(p, stripFxOfVoice(0)).limiterOn.load() && fxOf(p, stripFxOfVoice(1)).limiterOn.load(), "初めての起動は声の内蔵リミッターが ON（左右別の右も）");
        bool slotsOff = true;
        for (int i = 0; i < kMaxSends; ++i)
            slotsOff = slotsOff && !fxOf(p, stripFxOfSlot(i)).limiterOn.load();
        check(slotsOff, "足すトラックの内蔵リミッターは OFF のまま");
        // 強さを変えた列を外して足し直すと、初期値に戻る
        core.addSlot(SlotInput);
        run(50);
        int input = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotInput)
                input = s.index;
        check(input >= 0, "試験の前提：入力のトラックを足した");
        auto& fx = fxOf(p, stripFxOfSlot(juce::jmax(0, input)));
        check(!fx.reverbOn.load() && fx.reverbAmount.load() == kReverbStartAmount && !fx.limiterOn.load(), "足したトラックは内蔵リバーブが OFF で強さ 60・内蔵リミッターは OFF");
        fx.reverbAmount.store(0.2f);
        core.removeSend(juce::jmax(0, input));
        run(700);
        core.addSlot(SlotInput);
        run(50);
        check(!fx.reverbOn.load() && fx.reverbAmount.load() == kReverbStartAmount, "外して足し直すと強さは 60 に戻る", std::to_string(fx.reverbAmount.load()));
        run(1500);   // 自動保存
        core.shutDown();
    }
    {
        // 前の版の保存：強さ・内蔵リバーブの ON/OFF・内蔵リミッターの値がない
        auto xml = juce::XmlDocument::parse(session);
        auto* x = xml != nullptr ? xml->getChildByName("PARAMS") : nullptr;
        check(x != nullptr && x->getBoolAttribute("fxLimiter0") && x->getDoubleAttribute("fxReverb0") == static_cast<double>(kReverbStartAmount), "試験の前提：初期値が保存に残る");
        if (x != nullptr) {
            for (int i = 0; i < kStripFxCount; ++i) {
                const juce::String n(i);
                x->removeAttribute("fxReverb" + n);
                x->removeAttribute("fxReverbOn" + n);
                x->removeAttribute("fxLimiter" + n);
            }
            writeTextFile(session, xml->toString());
        }
    }
    {
        AppCore core(folder, false);
        start(core);
        auto& p = core.params();
        const auto& voice = fxOf(p, stripFxOfVoice(0));
        check(!voice.reverbOn.load() && voice.reverbAmount.load() == kReverbStartAmount, "前のバージョンの保存に強さがなければ 60 で OFF に読む（開いたときの音は前と同じ）", std::to_string(voice.reverbAmount.load()));
        check(!voice.limiterOn.load(), "前のバージョンの保存に内蔵リミッターがなければ今までどおり OFF で読む");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 内蔵フィルタの位置（仕様書 2.19）。VST は読み込まずに、名前だけの行を並べて確かめる
void filterPosition()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-filter");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    {
        // v0.27 の形の保存：声の列に 3 本。filterAt はない
        juce::XmlElement root("UNLEASHING");
        root.setAttribute("version", 2);
        root.createNewChildElement("PARAMS");
        auto* col = root.createNewChildElement("COLUMN");
        col->setAttribute("index", static_cast<int>(Column::Voice));
        for (const char* name : {"A", "B", "C"}) {
            auto* slot = col->createNewChildElement("SLOT");
            slot->setAttribute("on", true);
            juce::PluginDescription d;
            d.name = name;
            d.pluginFormatName = "VST3";
            d.fileOrIdentifier = vstFolder.getChildFile(juce::String(name) + ".vst3").getFullPathName();
            slot->addChildElement(d.createXml().release());
        }
        writeTextFile(folder.getChildFile("session.xml"), root.toString());
    }
    auto names = [](AppCore& core) {
        juce::StringArray list;
        for (const auto& v : core.slots(Column::Voice))
            list.add(v.name);
        return list.joinIntoString(",");
    };
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(true);   // 読み込まずに行だけ戻す
        check(names(core) == "A,B,C" && core.filterRow(Column::Voice) == 0, "前のバージョンの保存は VST の前で開く", names(core).toStdString());
        check(core.filterRow(Column::Oke) == -1 && core.filterRow(Column::Master) == -1 && core.filterRow(Column::VoiceRight) == 0, "内蔵フィルタがあるのは声のトラックと入力のトラックだけ");
        core.moveRow(Column::Voice, 0, 2);
        check(core.filterRow(Column::Voice) == 2 && names(core) == "A,B,C", "内蔵フィルタを VST の間へ動かせる");
        core.moveRow(Column::Voice, 3, 0);
        check(core.filterRow(Column::Voice) == 3 && names(core) == "C,A,B", "VST を内蔵フィルタの上へ動かすと、内蔵フィルタは下がる", names(core).toStdString());
        core.removeSlot(Column::Voice, 0);
        check(core.filterRow(Column::Voice) == 2 && names(core) == "A,B", "内蔵フィルタより上の VST を外すと、内蔵フィルタは上がる");
        core.moveRow(Column::Voice, 2, 1);
        check(core.filterRow(Column::Voice) == 1 && names(core) == "A,B", "内蔵フィルタを VST の間へ戻せる");
        core.moveRow(Column::Voice, 0, 2);
        check(core.filterRow(Column::Voice) == 0 && names(core) == "B,A", "VST を内蔵フィルタの下へ動かすと、内蔵フィルタは上がる", names(core).toStdString());
        core.moveRow(Column::Voice, 0, 2);
        check(core.filterRow(Column::Voice) == 2 && names(core) == "B,A", "内蔵フィルタを一番下へ動かせる");
        core.moveRow(Column::Voice, 2, 2);
        check(core.filterRow(Column::Voice) == 2, "同じ場所へ落としても変わらない");
        core.moveRow(Column::Voice, 1, 0);
        check(names(core) == "A,B" && core.filterRow(Column::Voice) == 2, "内蔵フィルタの上の VST どうしの並べ替えでは動かない");

        // セーブデータ：変えると ＊、切り替えで戻る
        core.moveRow(Column::Voice, 2, 1);
        core.saveAs("middle");
        core.refreshSaves();
        check(!core.saves().modified, "試験の前提：保存した直後は ＊ がない");
        core.moveRow(Column::Voice, 1, 0);
        core.refreshSaves();
        check(core.saves().modified, "内蔵フィルタを動かすと ＊ が付く");
        core.saveAs("top");
        check(core.switchSave("middle") && core.filterRow(Column::Voice) == 1, "セーブデータの切り替えで位置が戻る");
        check(core.switchSave("top") && core.filterRow(Column::Voice) == 0, "別のセーブデータの位置になる");
        check(core.switchSave("middle") && core.filterRow(Column::Voice) == 1, "もう一度切り替えても戻る");

        // 入力の列には内蔵フィルタがある。センドにはない
        core.addSlot(SlotInput);
        core.addSlot(SlotSend);
        run(50);
        int input = -1, send = -1;
        for (const auto& s : core.sends()) {
            if (s.kind == SlotInput)
                input = s.index;
            if (s.kind == SlotSend)
                send = s.index;
        }
        check(input >= 0 && send >= 0, "試験の前提：入力のトラックとセンドを足した");
        check(core.filterRow(sendColumn(juce::jmax(0, input))) == 0, "足した入力のトラックは VST の前");
        check(core.filterRow(sendColumn(juce::jmax(0, send))) == -1, "センドには内蔵フィルタがない");
        run(1500);
        core.shutDown();
    }
    {
        const auto xml = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
        int saved = -1;
        if (xml != nullptr)
            for (auto* col : xml->getChildWithTagNameIterator("COLUMN"))
                if (col->getIntAttribute("index", -1) == static_cast<int>(Column::Voice))
                    saved = col->getIntAttribute("filterAt", 0);
        check(saved == 1, "位置が自動保存に入る", std::to_string(saved));
    }
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(true);
        check(core.filterRow(Column::Voice) == 1 && names(core) == "A,B", "起動すると位置が戻る", names(core).toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 画面のスレッドが止まったら、止まっている間に記録へ書く。前回の記録も 1 つ残す（仕様書 9.4）
void hangRecord()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-hang");
    folder.deleteRecursively();
    folder.createDirectory();
    folder.getChildFile("app.log").replaceWithText("old run line\n");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(folder.getChildFile("app.prev.log").loadFileAsString().contains("old run line"), "前回の記録を app.prev.log に残す");
        check(folder.getChildFile("app.log").loadFileAsString().startsWith("started at 20"), "記録の最初に日時を書く");
        HangWatch::instance().beat();
        {
            HangWatch::Doing doing("testing a stop");
            Sleep(5800);   // 画面のスレッドをわざと止める
        }
        const auto text = folder.getChildFile("app.log").loadFileAsString();
        check(text.contains("screen thread busy for ") && text.contains(" s so far while testing a stop"), "止まっている間に、何をしていたかを書く", text.toStdString());
        check(text.contains("frames: ") && text.contains("+0x"), "止まった場所の DLL を書く");
        check(text.contains("KERNELBASE.dll") || text.contains("ntdll.dll") || text.contains("test_app.exe"), "止まった場所をたどれる");
        check(HangWatch::instance().doing().isEmpty(), "終わったら何もしていない印に戻る");
        // 動いている間は書かない。VST を調べた行（scanned）は別に増えるので、止まりの行だけを数える
        const auto countBusy = [&] {
            int n = 0;
            for (const auto& line : juce::StringArray::fromLines(folder.getChildFile("app.log").loadFileAsString()))
                if (line.contains("screen thread busy"))
                    ++n;
            return n;
        };
        const int before = countBusy();
        for (int i = 0; i < 70; ++i) {
            HangWatch::instance().beat();
            Sleep(100);
        }
        check(countBusy() == before, "動いている間は書かない");
        core.shutDown();
    }
    {
        // 窓を開いている最中に落ちたら、次の起動の案内でそう伝える
        CrashMarker marker(folder);
        marker.markRunning();
        marker.markOpeningWindow("Some Delay");
        const auto last = marker.inspectLastRun();
        check(last.wasUnclean && last.inWindow && last.loadingPlugin == "Some Delay", "窓を開いている最中の印を読める", last.loadingPlugin.toStdString());
        marker.markLoading("Some Verb");
        const auto loading = marker.inspectLastRun();
        check(!loading.inWindow && loading.loadingPlugin == "Some Verb", "読み込みの印は今までどおり");
        marker.markCleanExit();
        check(!marker.inspectLastRun().wasUnclean, "正常に閉じたら印は消える");
    }
    {
        // ホットキーのスレッドは、動き出す前に止めても必ず止まる
        GlobalHotkeys keys;
        const double started = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 200; ++i) {
            keys.start({{MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F23}}, nullptr);
            keys.stop();
        }
        check(juce::Time::getMillisecondCounterHiRes() - started < 20000.0, "ホットキーの始めと止めを 200 回繰り返しても固まらない");
    }
    folder.deleteRecursively();
}

// --- 機材のサンプルレートに従う（仕様書 3.1・v0.27）------------------------------------

// ドライバーの代わり。レートはドライバーが持っていて、閉じても残る
struct FakeDriver {
    int inputCount = 4;
    double rate = 48000.0;
    double lastOpenRate = 0.0;
    std::array<std::atomic<float>, 4> inputValue{};   // 入力の 1〜4 本目に入れる値
    std::array<std::atomic<float>, 4> outputPeak{};   // 出力の 1〜4 本目に出た一番大きい値。試験が 0 に戻す
    std::array<std::atomic<float>, 4> outputJump{};   // 出力の隣のサンプルとの差の一番大きい値（ブロックの継ぎ目も含む）。試験が 0 に戻す
    std::atomic<int> xruns{-1};                      // ドライバーの音切れの数。−1 は知らせない機材（仕様書 2.85）
    std::atomic<bool> loopPhones{false};              // 出力の 3 本目（ヘッドホンの左）を 1 ブロック遅れて入力の 1 本目へ戻す（測定の試験・2.95）
    juce::StringArray outputNames;                    // 出力の名前（4 本）。空なら Out 1〜4（2.146 の 18 で並びを替える）
    juce::StringArray inputNames;                     // 入力の名前。空なら In 1〜（2.146 の 18 で声の入力の名前を替える・最終チェック 1 回目の H5）
    std::atomic<int> nonFinite{0};                    // 出力に出た NaN と無限大の数（壊したセーブデータの試し）
};

// JUCE の ASIO と同じく、開く前から今のレートを答える機材
class RateDevice final : public juce::AudioIODevice {
public:
    explicit RateDevice(FakeDriver& driver) : juce::AudioIODevice("Rate", "Rate"), driver_(driver) {}
    ~RateDevice() override { close(); }

    // 機材の側でレートを変えたとき。v0.27 の JUCE と同じく、止めてドライバーの今のレートで開き直す
    void changeOnDevice(double rate)
    {
        driver_.rate = rate;
        auto* callback = callback_;
        stop();
        if (callback != nullptr)
            start(callback);
    }

    juce::StringArray getOutputChannelNames() override { return driver_.outputNames.isEmpty() ? juce::StringArray{"Out 1", "Out 2", "Out 3", "Out 4"} : driver_.outputNames; }
    juce::StringArray getInputChannelNames() override
    {
        juce::StringArray names;
        for (int i = 0; i < driver_.inputCount; ++i)
            names.add(i < driver_.inputNames.size() ? driver_.inputNames[i] : "In " + juce::String(i + 1));
        return names;
    }
    juce::Array<double> getAvailableSampleRates() override { return {44100.0, 48000.0, 96000.0, 192000.0, 384000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {256}; }
    int getDefaultBufferSize() override { return 256; }
    juce::String open(const juce::BigInteger&, const juce::BigInteger&, double rate, int) override
    {
        driver_.lastOpenRate = rate;
        driver_.rate = rate;
        open_ = true;
        return {};
    }
    void close() override
    {
        stop();
        open_ = false;
    }
    bool isOpen() override { return open_; }
    void start(juce::AudioIODeviceCallback* callback) override
    {
        stop();
        callback_ = callback;
        callback_->audioDeviceAboutToStart(this);
        running_.store(true);
        thread_ = std::thread([this, step = 256.0 / driver_.rate] { run(step); });
    }
    void stop() override
    {
        if (running_.exchange(false)) {
            thread_.join();
            if (callback_ != nullptr)
                callback_->audioDeviceStopped();
        }
        callback_ = nullptr;
    }
    bool isPlaying() override { return running_.load(); }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 256; }
    double getCurrentSampleRate() override { return driver_.rate; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return 15; }
    juce::BigInteger getActiveInputChannels() const override { return 15; }
    int getOutputLatencyInSamples() override { return 128; }
    int getInputLatencyInSamples() override { return 128; }
    int getXRunCount() const noexcept override { return driver_.xruns.load(); }   // JUCE の ASIO と同じく開き直しでは 0 に戻さない

private:
    void run(double step)
    {
        std::vector<std::vector<float>> in(4, std::vector<float>(256, 0.0f)), out(4, std::vector<float>(256, 0.0f));
        const float* inPtr[4] = {in[0].data(), in[1].data(), in[2].data(), in[3].data()};
        float* outPtr[4] = {out[0].data(), out[1].data(), out[2].data(), out[3].data()};
        juce::AudioIODeviceCallbackContext context{};
        double next = PcCapture::qpcSeconds();
        std::vector<float> lastPhones(256, 0.0f);
        std::array<float, 4> lastOut{};   // 前のブロックの最後のサンプル（継ぎ目の段差を数える）
        while (running_.load()) {
            for (size_t c = 0; c < 4; ++c)
                std::fill(in[c].begin(), in[c].end(), driver_.inputValue[c].load());
            if (driver_.loopPhones.load())
                std::copy(lastPhones.begin(), lastPhones.end(), in[0].begin());
            callback_->audioDeviceIOCallbackWithContext(inPtr, 4, outPtr, 4, 256, context);
            lastPhones = out[2];
            for (size_t c = 0; c < 4; ++c) {
                float peak = 0.0f;
                float jump = 0.0f;
                float prev = lastOut[c];
                int bad = 0;
                for (const float v : out[c]) {
                    peak = std::max(peak, std::abs(v));
                    jump = std::max(jump, std::abs(v - prev));
                    prev = v;
                    bad += std::isfinite(v) ? 0 : 1;
                }
                lastOut[c] = prev;
                if (bad > 0)
                    driver_.nonFinite.fetch_add(bad);
                if (peak > driver_.outputPeak[c].load())
                    driver_.outputPeak[c].store(peak);
                if (jump > driver_.outputJump[c].load())
                    driver_.outputJump[c].store(jump);
            }
            next += step;
            const double wait = next - PcCapture::qpcSeconds();
            if (wait > 0.002)
                Sleep(static_cast<DWORD>(wait * 1000.0));
            else if (wait < -1.0)
                next = PcCapture::qpcSeconds();
        }
    }

    FakeDriver& driver_;
    juce::AudioIODeviceCallback* callback_ = nullptr;
    std::atomic<bool> running_{false};
    std::thread thread_;
    bool open_ = false;
};

// 入力の列の受け取り先は、前の音を絞ってから替わる（0.31・D12）。替えた先が本当に鳴るかを機材の代わりで確かめる
// --- アプリ毎の選択（仕様書 2.55）-----------------------------------------------------

// 試験の音を Windows の既定の再生先へ小さく流す子プロセス。burst は 1 秒に 100 ms だけ鳴らす
int pcAppTone(double hz, double amp, double seconds, bool burst = false)
{
    using Microsoft::WRL::ComPtr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)))
        return 1;
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 2;
    format.nSamplesPerSec = 48000;
    format.wBitsPerSample = 32;
    format.nBlockAlign = 8;
    format.nAvgBytesPerSec = 48000 * 8;
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 500000, 0, &format, nullptr)) || FAILED(client->GetService(IID_PPV_ARGS(&render))))
        return 1;
    UINT32 size = 0;
    client->GetBufferSize(&size);
    client->Start();
    uint32_t noiseSeed = 2024u;
    double phase = 0.0;
    long long written = 0;
    const double start = PcCapture::qpcSeconds();
    while (PcCapture::qpcSeconds() - start < seconds) {
        UINT32 padding = 0;
        client->GetCurrentPadding(&padding);
        const UINT32 room = size - padding;
        BYTE* data = nullptr;
        if (room > 0 && SUCCEEDED(render->GetBuffer(room, &data))) {
            auto* out = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < room; ++i) {
                const bool sounding = !burst || written % 48000 < 4800;
                // hz が 0 なら雑音（仕様書 2.83 の中身で比べる測りに使う）
                noiseSeed = noiseSeed * 1664525u + 1013904223u;
                const double noise = (static_cast<double>((noiseSeed >> 9) & 0x7fff) / 16384.0 - 1.0);
                const auto v = sounding ? static_cast<float>(amp * (hz > 0.0 ? std::sin(phase) : noise)) : 0.0f;
                ++written;
                phase += 2.0 * 3.14159265358979 * hz / 48000.0;
                out[i * 2] = v;
                out[i * 2 + 1] = v;
            }
            render->ReleaseBuffer(room, 0);
        }
        Sleep(5);
    }
    client->Stop();
    return 0;
}

// 自分では音を出さず、子に音を出させる（Chrome と同じ形）
int pcAppParent(double hz, double amp, double seconds)
{
    juce::ChildProcess child;
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    juce::StringArray args{exe, "--pc-app-tone", juce::String(hz), juce::String(amp), juce::String(seconds)};
    if (!child.start(args, 0))
        return 1;
    Sleep(static_cast<DWORD>(seconds * 1000.0));
    return 0;
}

// 親を explorer にして起動する。自分の子にすると「自分を除く形」で除かれる
bool launchUnderShell(const juce::String& exe, double hz, double amp, double seconds, PROCESS_INFORMATION& pi)
{
    DWORD shellPid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shellPid);
    HANDLE shell = shellPid != 0 ? OpenProcess(PROCESS_CREATE_PROCESS, FALSE, shellPid) : nullptr;
    if (shell == nullptr)
        return false;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> list(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    bool ok = InitializeProcThreadAttributeList(attributes, 1, 0, &size) != 0 && UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &shell, sizeof(shell), nullptr, nullptr) != 0;
    if (ok) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = attributes;
        juce::String line = "\"" + exe + "\" --pc-app-tone " + juce::String(hz) + " " + juce::String(amp) + " " + juce::String(seconds);
        juce::MemoryBlock text(static_cast<size_t>(line.length() + 1) * sizeof(wchar_t));
        line.copyToUTF16(static_cast<juce::CharPointer_UTF16::CharType*>(text.getData()), text.getSize());
        ok = CreateProcessW(nullptr, static_cast<wchar_t*>(text.getData()), nullptr, nullptr, FALSE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &si.StartupInfo, &pi) != 0;
        DeleteProcThreadAttributeList(attributes);
    }
    CloseHandle(shell);
    return ok;
}

struct PcAppProbe {
    PcInput input;
    PcCapture capture;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::mutex lock;
    std::vector<float> samples;

    void start()
    {
        capture.setDirect(true);
        capture.setOutputFormat(48000.0, 256);
        capture.start(input);
        thread = std::thread([this] {
            std::vector<float> l(256), r(256);
            double next = PcCapture::qpcSeconds();
            while (!stop.load()) {
                const double now = PcCapture::qpcSeconds();
                if (now < next) {
                    Sleep(1);
                    continue;
                }
                next += 256.0 / 48000.0;
                if (capture.beginPull()) {
                    input.pull(l.data(), r.data(), 256, now);
                    capture.endPull();
                } else {
                    std::fill(l.begin(), l.end(), 0.0f);
                }
                std::lock_guard<std::mutex> guard(lock);
                samples.insert(samples.end(), l.begin(), l.end());
            }
        });
    }

    void finish()
    {
        stop.store(true);
        if (thread.joinable())
            thread.join();
        capture.stop();
    }

    std::vector<float> record(int ms)
    {
        {
            std::lock_guard<std::mutex> guard(lock);
            samples.clear();
        }
        Sleep(static_cast<DWORD>(ms));
        std::lock_guard<std::mutex> guard(lock);
        return samples;
    }
};

// アプリ毎の選択と全部の音を同時に受け取って、声と揃える位置の差を測る（手で流す。仕様書 2.55）。
// 声と揃う位置は「読んだ位置 − Bp」（6.7）なので、その差を見る
int pcAppsLag(double seconds)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION tone{};
    // 雑音の短い音を 1 秒ごとに。中身で比べて揺れを戻す（仕様書 2.83）ので、高さの決まった音では比べられない
    juce::String line = "\"" + exe + "\" --pc-app-tone 0 0.001 " + juce::String(seconds + 20.0) + " burst";
    juce::MemoryBlock text(static_cast<size_t>(line.length() + 1) * sizeof(wchar_t));
    line.copyToUTF16(static_cast<juce::CharPointer_UTF16::CharType*>(text.getData()), text.getSize());
    if (CreateProcessW(nullptr, static_cast<wchar_t*>(text.getData()), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &tone) == 0)
        return 1;
    Sleep(500);
    PcInput inputs[2];
    PcCapture captures[2];
    captures[0].setDirect(true);
    captures[1].setDirect(true);
    captures[1].setAppsOnly(true);
    captures[1].setAppTargets({tone.dwProcessId});
    for (int i = 0; i < 2; ++i) {
        captures[i].setOutputFormat(48000.0, 256);
        captures[i].start(inputs[i]);
    }
    constexpr double threshold = 0.0003;
    std::vector<float> l(256), r(256);
    double next = PcCapture::qpcSeconds();
    const double start = next;
    double lastOnset[2] = {-10.0, -10.0};
    double lastLoud[2] = {-10.0, -10.0};
    double report = start + 10.0;
    std::vector<double> diffs, fixedDiffs;
    double lastCount = 0.0;
    // 本体と同じ形で揺れを測って戻す（仕様書 2.83）。0 が全部の音、1 がアプリの音
    AppsLagMeter meter;
    meter.prepare(48000.0);
    std::vector<float> l0(256), r0(256), l1(256), r1(256);
    double lastMeasure = start, appliedDrift = 0.0, lastDrift = 0.0, pendingDrift = 0.0, pendingSince = -1.0;
    bool haveLast = false;
    int corrections = 0;
    while (PcCapture::qpcSeconds() - start < seconds) {
        const double now = PcCapture::qpcSeconds();
        if (now < next) {
            Sleep(1);
            continue;
        }
        const double blockTime = next;
        next += 256.0 / 48000.0;
        for (int c = 0; c < 2; ++c) {
            if (!captures[c].beginPull()) {
                std::fill(l.begin(), l.end(), 0.0f);
                std::fill(r.begin(), r.end(), 0.0f);
            } else {
                inputs[c].pull(l.data(), r.data(), 256, now);
                captures[c].endPull();
            }
            std::copy(l.begin(), l.end(), (c == 0 ? l0 : l1).begin());
            std::copy(r.begin(), r.end(), (c == 0 ? r0 : r1).begin());
            const double hold = inputs[c].stats().holdMs / 1000.0;
            for (int i = 0; i < 256; ++i) {
                if (std::abs(l[static_cast<size_t>(i)]) > threshold) {
                    const double t = blockTime + i / 48000.0;
                    if (t - lastLoud[c] > 0.5)
                        lastOnset[c] = t - hold;
                    lastLoud[c] = t;
                }
            }
        }
        meter.push(l1.data(), r1.data(), l0.data(), r0.data(), 256);
        // 本体と同じ決まり：2 秒ごとに測り、2 ms を超えるずれが 2 回続いたら直す。音が 0.3 秒途切れたら、なければ 1 秒後に
        if (now - start > 4.0 && now - lastMeasure >= 2.0) {
            lastMeasure = now;
            const double expected = (inputs[1].stats().holdMs - inputs[0].stats().holdMs) / 1000.0;
            const auto m = meter.measure(expected);
            if (m.ok) {
                const double drift = m.lagSeconds - expected;
                if (haveLast && std::abs(drift - lastDrift) <= 0.001 && std::abs(drift - appliedDrift) > 0.002) {
                    if (pendingSince < 0.0)
                        pendingSince = now;
                    pendingDrift = 0.5 * (drift + lastDrift);
                } else if (std::abs(drift - appliedDrift) <= 0.002) {
                    pendingSince = -1.0;
                }
                lastDrift = drift;
                haveLast = true;
            }
        }
        if (pendingSince >= 0.0 && (now - lastLoud[1] >= 0.3 || now - pendingSince >= 1.0)) {
            appliedDrift = pendingDrift;
            pendingSince = -1.0;
            ++corrections;
        }
        // 両方の入り口の音が揃ったら差を取る
        if (lastOnset[0] > 0.0 && lastOnset[1] > 0.0 && std::abs(lastOnset[0] - lastOnset[1]) < 0.4 && lastOnset[1] != lastCount) {
            lastCount = lastOnset[1];
            diffs.push_back((lastOnset[1] - lastOnset[0]) * 1000.0);
            fixedDiffs.push_back((lastOnset[1] - lastOnset[0] - appliedDrift) * 1000.0);
        }
        if (now > report) {
            report += 10.0;
            std::sort(diffs.begin(), diffs.end());
            const auto s0 = inputs[0].stats();
            const auto s1 = inputs[1].stats();
            std::sort(fixedDiffs.begin(), fixedDiffs.end());
            std::printf("%6.0f s  fixed med %7.2f min %7.2f max %7.2f (drift %6.2f ms, fixes %d)\n", now - start, fixedDiffs.empty() ? 0.0 : fixedDiffs[fixedDiffs.size() / 2],
                        fixedDiffs.empty() ? 0.0 : fixedDiffs.front(), fixedDiffs.empty() ? 0.0 : fixedDiffs.back(), appliedDrift * 1000.0, corrections);
            fixedDiffs.clear();
            std::printf("%6.0f s  app-all med %7.2f ms (n=%2d min %7.2f max %7.2f)  Bp all %6.1f app %6.1f  stamped %d %d  ppm all %6.1f app %6.1f  refreshes %3lld late %lld under %lld %lld endpoint %.1f ppm\n", now - start, diffs.empty() ? 0.0 : diffs[diffs.size() / 2], static_cast<int>(diffs.size()),
                        diffs.empty() ? 0.0 : diffs.front(), diffs.empty() ? 0.0 : diffs.back(), s0.holdMs, s1.holdMs, s0.stamped ? 1 : 0, s1.stamped ? 1 : 0, s0.correctionPpm, s1.correctionPpm, captures[1].appRefreshCount(), captures[1].appLateCount(), s0.underruns, s1.underruns, captures[1].endpointClockPpm());
            std::fflush(stdout);
            diffs.clear();
        }
    }
    captures[0].stop();
    captures[1].stop();
    TerminateProcess(tone.hProcess, 0);
    return 0;
}

// WASAPI の出力の本当の遅れを測る（手で流す。仕様書 2.36）。JUCE の WASAPI で出した音が、ループバックの時刻でいつ出たことになっているかを見る
int wasapiLo(const juce::String& deviceName, int block)
{
    using Microsoft::WRL::ComPtr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::unique_ptr<juce::AudioIODeviceType> type(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
    type->scanForDevices();
    juce::String name;
    for (const auto& n : type->getDeviceNames(false))
        if (n.containsIgnoreCase(deviceName))
            name = n;
    if (name.isEmpty()) {
        std::puts("device not found");
        return 1;
    }
    std::unique_ptr<juce::AudioIODevice> device(type->createDevice(name, {}));
    juce::BigInteger outs;
    outs.setRange(0, 2, true);
    const auto error = device->open({}, outs, 48000.0, block);
    if (error.isNotEmpty()) {
        std::printf("open failed: %s\n", error.toRawUTF8());
        return 1;
    }
    // ループバックの受け口
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> list;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list);
    ComPtr<IMMDevice> endpoint;
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> props;
        list->Item(i, &d);
        d->OpenPropertyStore(STGM_READ, &props);
        PROPVARIANT value;
        PropVariantInit(&value);
        props->GetValue(PKEY_Device_FriendlyName, &value);
        if (name.containsIgnoreCase(juce::String(value.pwszVal)) || juce::String(value.pwszVal).containsIgnoreCase(name))
            endpoint = d;
        PropVariantClear(&value);
    }
    if (endpoint == nullptr) {
        std::puts("endpoint not found");
        return 1;
    }
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    WAVEFORMATEX* mix = nullptr;
    endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    client->GetMixFormat(&mix);
    const int channels = mix->nChannels;
    const double captureRate = mix->nSamplesPerSec;
    client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 500000, 0, mix, nullptr);
    client->GetService(IID_PPV_ARGS(&capture));

    struct Callback final : juce::AudioIODeviceCallback {
        std::atomic<long long> written{0};
        std::mutex lock;
        std::vector<std::pair<long long, double>> blockStarts;   // ブロックの先頭のサンプル番号と時刻
        void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* out, int numOut, int n, const juce::AudioIODeviceCallbackContext&) override
        {
            const double now = PcCapture::qpcSeconds();
            long long w = written.load();
            {
                std::lock_guard<std::mutex> guard(lock);
                blockStarts.push_back({w, now});
            }
            for (int i = 0; i < n; ++i, ++w) {
                const float v = w % 24000 < 48 ? 0.002f : 0.0f;   // 0.5 秒ごとに 1 ms の音
                for (int c = 0; c < numOut; ++c)
                    out[c][i] = v;
            }
            written.store(w);
        }
        void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
        void audioDeviceStopped() override {}
    } callback;
    client->Start();
    device->start(&callback);
    std::vector<double> stamps;
    const double start = PcCapture::qpcSeconds();
    long long lastSeen = -100000;
    long long frameIndex = 0;
    while (PcCapture::qpcSeconds() - start < 22.0) {
        Sleep(3);
        UINT32 next = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&next)) && next > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 position = 0, stampTicks = 0;
            if (FAILED(capture->GetBuffer(&data, &frames, &flags, &position, &stampTicks)))
                break;
            const auto* in = reinterpret_cast<const float*>(data);
            for (UINT32 i = 0; i < frames; ++i, ++frameIndex)
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 && std::abs(in[static_cast<size_t>(i) * channels]) > 0.0015f) {
                    if (frameIndex - lastSeen > static_cast<long long>(captureRate * 0.25))
                        stamps.push_back(static_cast<double>(stampTicks) / 1e7 + i / captureRate);
                    lastSeen = frameIndex;
                }
            capture->ReleaseBuffer(frames);
        }
    }
    device->stop();
    client->Stop();
    // n 番目の音は n × 24000 サンプル目。そのサンプルのコールバックの時刻と比べる
    std::vector<double> delays;
    {
        std::lock_guard<std::mutex> guard(callback.lock);
        for (size_t c = 0; c < stamps.size(); ++c) {
            // どの音かは時刻の近さで決める
            double best = 1e9;
            for (long long n = 0; n * 24000 < callback.written.load(); ++n) {
                const long long sample = n * 24000;
                auto it = std::upper_bound(callback.blockStarts.begin(), callback.blockStarts.end(), std::make_pair(sample, 1e30));
                if (it == callback.blockStarts.begin())
                    continue;
                --it;
                const double t = it->second + static_cast<double>(sample - it->first) / 48000.0;
                if (std::abs(stamps[c] - t) < std::abs(best))
                    best = stamps[c] - t;
            }
            if (std::abs(best) < 0.2)
                delays.push_back(best);
        }
    }
    std::sort(delays.begin(), delays.end());
    const int reported = device->getOutputLatencyInSamples();
    std::printf("%s block %d: reported Lo %d samples (%.2f ms), clicks %d, stamp minus block time: median %.2f ms, min %.2f, max %.2f\n", name.toRawUTF8(), device->getCurrentBufferSizeSamples(), reported, reported / 48.0, static_cast<int>(delays.size()),
                delays.empty() ? 0.0 : delays[delays.size() / 2] * 1000.0, delays.empty() ? 0.0 : delays.front() * 1000.0, delays.empty() ? 0.0 : delays.back() * 1000.0);
    device->close();
    return 0;
}

// その周波数の振幅
double pcAppToneLevel(const std::vector<float>& x, double hz, size_t skip = 0)
{
    double re = 0.0, im = 0.0;
    size_t n = 0;
    for (size_t i = skip; i < x.size(); ++i, ++n) {
        const double w = 2.0 * 3.14159265358979 * hz * static_cast<double>(i) / 48000.0;
        re += x[i] * std::cos(w);
        im += x[i] * std::sin(w);
    }
    return n == 0 ? 0.0 : 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(n);
}

void pcAppsReal()
{
    std::puts("アプリ毎の選択（本物の Windows の音）");
    constexpr double kAmp = 0.001;   // −60 dBFS。ほとんど聞こえない
    constexpr double kHzA = 1000.0, kHzB = 1500.0, kHzC = 2250.0;
    constexpr double kChildSeconds = 45.0;
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION a{}, b{}, parent{};
    const auto launch = [&](const char* mode, double hz, PROCESS_INFORMATION& pi) {
        juce::String line = "\"" + exe + "\" " + mode + " " + juce::String(hz) + " " + juce::String(kAmp) + " " + juce::String(kChildSeconds);
        juce::MemoryBlock text(static_cast<size_t>(line.length() + 1) * sizeof(wchar_t));
        line.copyToUTF16(static_cast<juce::CharPointer_UTF16::CharType*>(text.getData()), text.getSize());
        return CreateProcessW(nullptr, static_cast<wchar_t*>(text.getData()), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != 0;
    };
    if (!launch("--pc-app-tone", kHzA, a) || !launch("--pc-app-tone", kHzB, b) || !launch("--pc-app-parent", kHzC, parent)) {
        check(false, "試験の音を出す子プロセスを起動できる");
        return;
    }
    Sleep(800);
    PcAppProbe probe;
    probe.capture.setAppsOnly(true);
    probe.start();
    const auto about = [&](double level, double want) { return std::abs(level - want) < want * 0.2; };
    const auto gone = [&](double level) { return level < kAmp * 0.05; };
    const auto settled = [&](int ms) { return probe.record(ms + 400); };   // 張り替えと絞りの分を飛ばす
    const size_t skip = 400 * 48;
    const auto text = [](double a1, double a2) { return std::to_string(a1) + " / " + std::to_string(a2); };

    // 選んだアプリだけが入る
    probe.capture.setAppTargets({a.dwProcessId});
    Sleep(300);
    auto x = settled(1500);
    double la = pcAppToneLevel(x, kHzA, skip), lb = pcAppToneLevel(x, kHzB, skip);
    if (la < kAmp * 0.05 && lb < kAmp * 0.05 && probe.capture.appStreamCount() != 1) {
        std::puts("  この PC ではアプリごとの音を受け取れないので飛ばします");
        probe.finish();
        TerminateProcess(a.hProcess, 0);
        TerminateProcess(b.hProcess, 0);
        TerminateProcess(parent.hProcess, 0);
        return;
    }
    check(about(la, kAmp), "選んだアプリの音が入る", text(la, kAmp));
    check(gone(lb), "選んでいないアプリの音は入らない", text(lb, kAmp));
    check(probe.capture.appStreamCount() == 1, "1 本だけ受け取っている", std::to_string(probe.capture.appStreamCount()));
    check(probe.input.stats().stamped, "Windows の時刻で揃えている");

    // 2 本で足し算
    probe.capture.setAppTargets({a.dwProcessId, b.dwProcessId});
    Sleep(300);
    x = settled(1500);
    la = pcAppToneLevel(x, kHzA, skip);
    lb = pcAppToneLevel(x, kHzB, skip);
    check(about(la, kAmp) && about(lb, kAmp), "2 本とも入る。どちらの大きさも変わらない", text(la, lb));
    check(probe.capture.appStreamCount() == 2, "2 本受け取っている");

    // 外す
    probe.capture.setAppTargets({b.dwProcessId});
    Sleep(300);
    x = settled(1200);
    la = pcAppToneLevel(x, kHzA, skip);
    lb = pcAppToneLevel(x, kHzB, skip);
    check(gone(la) && about(lb, kAmp), "外したアプリだけ消える", text(la, lb));

    // 子の音も親の流れに入る（Chrome と同じ形）
    probe.capture.setAppTargets({parent.dwProcessId});
    Sleep(300);
    x = settled(1500);
    const double lc = pcAppToneLevel(x, kHzC, skip);
    check(about(lc, kAmp), "親を選ぶと子の音も入る", text(lc, kAmp));

    // 開けない番号（0）。試し続けても止まらず、1 本も受け取れないことが分かる。選び直せば受け取る（0.31 の検査）
    probe.capture.setAppTargets({0UL});
    Sleep(1500);
    check(probe.capture.status() == PcCapture::Status::Missing && probe.capture.appStreamCount() == 0, "開けないときは受け取れないと分かる");
    probe.capture.setAppTargets({a.dwProcessId});
    Sleep(300);
    x = settled(800);
    check(probe.capture.status() == PcCapture::Status::Connected && about(pcAppToneLevel(x, kHzA, skip), kAmp), "開けるものを選び直すと戻る");

    // 終わったプロセスの番号でも止まらない。何も選ばないと流れない
    probe.capture.setAppTargets({0x7fffff0UL});
    Sleep(300);
    x = settled(600);
    check(gone(pcAppToneLevel(x, kHzA, skip)) && gone(pcAppToneLevel(x, kHzC, skip)), "ないプロセスを選んでも無音で止まらない");
    probe.capture.setAppTargets({});
    Sleep(300);
    check(probe.capture.appStreamCount() == 0, "何も選ばないと流れを閉じる", std::to_string(probe.capture.appStreamCount()));

    // 張り替え。音を止めずに受け取り直す
    probe.capture.setAppTargets({a.dwProcessId});
    Sleep(500);
    const long long refreshesBefore = probe.capture.appRefreshCount();
    const auto underrunsBefore = probe.input.stats().underruns;
    probe.capture.setRefreshForTest(1.5);
    x = probe.record(8000);
    probe.capture.setRefreshForTest(0.0);
    const long long refreshes = probe.capture.appRefreshCount() - refreshesBefore;
    check(refreshes >= 3, "期限で張り替える", std::to_string(refreshes));
    check(probe.capture.appStreamCount() == 1, "張り替えの後は 1 本に戻る", std::to_string(probe.capture.appStreamCount()));
    {
        double sum = 0.0;
        for (const float v : x)
            sum += static_cast<double>(v) * static_cast<double>(v);
        const double amplitude = std::sqrt(2.0 * sum / static_cast<double>(juce::jmax<size_t>(1, x.size())));
        check(about(amplitude, kAmp), "張り替えても大きさが変わらない", std::to_string(amplitude));
    }
    check(probe.input.stats().underruns == underrunsBefore, "張り替えで音切れしない");
    {
        // 張り替えで音量が上がらない。前は同じ音が重なる間だけ最大 1.33 倍になった
        double top = 0.0;
        for (const float v : x)
            top = std::max(top, static_cast<double>(std::abs(v)));
        check(top < kAmp * 1.1, "張り替えの間も音量が上がらない", std::to_string(top / kAmp) + " 倍");
    }
    {
        // 張り替えのクロスフェードで同じ音がずれて重なるので、純音では一瞬小さくなる。長さが絞りの分を超えないこと
        constexpr size_t window = 120;   // 2.5 ms
        size_t longest = 0, run = 0;
        for (size_t i = 0; i + window <= x.size(); i += window) {
            double e = 0.0;
            for (size_t k = 0; k < window; ++k)
                e = std::max(e, static_cast<double>(std::abs(x[i + k])));
            run = e < kAmp * 0.2 ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        const double gapMs = static_cast<double>(longest) * 2.5;
        check(gapMs <= 30.0, "音が消える長さは 30 ms の絞りの中", std::to_string(gapMs) + " ms");
    }

    // WASAPI の全部の音（自分を除く形）も同じ受け取り方になった
    PROCESS_INFORMATION other{};
    const bool otherStarted = launchUnderShell(exe, 3000.0, kAmp, 8.0, other);
    probe.capture.setAppsOnly(false);
    probe.capture.setExcludeSelf(true);
    Sleep(800);
    check(probe.capture.excludingSelf(), "自分を除いて受け取る");
    x = settled(1500);
    la = pcAppToneLevel(x, kHzA, skip);
    lb = pcAppToneLevel(x, kHzB, skip);
    check(gone(la) && gone(lb), "自分と子の音は入らない（ループしない）", text(la, lb));
    if (otherStarted) {
        const double lo = pcAppToneLevel(x, 3000.0, skip);
        check(about(lo, kAmp), "ほかのアプリの音は入る", text(lo, kAmp));
        TerminateProcess(other.hProcess, 0);
        CloseHandle(other.hProcess);
        CloseHandle(other.hThread);
    }
    check(probe.input.stats().stamped, "自分を除く形も時刻で揃える");

    probe.finish();
    TerminateProcess(a.hProcess, 0);
    TerminateProcess(b.hProcess, 0);
    TerminateProcess(parent.hProcess, 0);
    CloseHandle(a.hProcess);
    CloseHandle(b.hProcess);
    CloseHandle(parent.hProcess);
    CloseHandle(a.hThread);
    CloseHandle(b.hThread);
    CloseHandle(parent.hThread);
}

// アプリの列（本物の Windows の音・仕様書 2.114）。名前の違う 2 つのアプリに音を出させて、
// 列は選んだアプリだけを受け取り、全部の音の形の PC の音からはそのアプリが外れることを見る
void appColumnReal()
{
    std::puts("アプリのトラック（本物の Windows の音・仕様書 2.114）");
    constexpr double kAmp = 0.001;   // −60 dBFS
    constexpr double kHzA = 1250.0, kHzB = 1750.0;
    const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unl-app-column");
    dir.createDirectory();
    const auto exeA = dir.getChildFile("unl_tone_a.exe");
    const auto exeB = dir.getChildFile("unl_tone_b.exe");
    if (!self.copyFileTo(exeA) || !self.copyFileTo(exeB)) {
        check(false, "試験の音を出すアプリを用意できる");
        return;
    }
    PROCESS_INFORMATION a{}, b{};
    // 自分の子にすると「自分の親子」として除かれるので、explorer の子として起動する
    if (!launchUnderShell(exeA.getFullPathName(), kHzA, kAmp, 40.0, a) || !launchUnderShell(exeB.getFullPathName(), kHzB, kAmp, 40.0, b)) {
        check(false, "試験の音を出すアプリを起動できる");
        return;
    }
    Sleep(1500);   // 音のセッションができるまで
    // アプリの列と同じ形：直接・アプリごと・見張りが鍵からプロセスを探す
    PcAppProbe column;
    column.capture.setAppsOnly(true);
    PcAppsWatcher columnWatcher;
    columnWatcher.onTargets = [&column](std::vector<AppStreamTarget> t) { column.capture.setAppTargets(std::move(t)); };
    columnWatcher.start();
    columnWatcher.setWanted(true, {L"unl_tone_a.exe"});
    column.start();
    // PC の音：全部の音の形でアプリの列のアプリを外す
    PcAppProbe pc;
    pc.capture.setAppsOnly(true);
    PcAppsWatcher pcWatcher;
    pcWatcher.onTargets = [&pc](std::vector<AppStreamTarget> t) { pc.capture.setAppTargets(std::move(t)); };
    pcWatcher.start();
    pcWatcher.setWantedAllExcept(true, {L"unl_tone_a.exe"});
    pc.start();
    Sleep(3500);   // 見張りの間隔（2 秒）と立ち上げ
    const size_t skip = 400 * 48;
    const auto xc = column.record(2000);
    const auto xp = pc.record(2000);
    const double ca = pcAppToneLevel(xc, kHzA, skip), cb = pcAppToneLevel(xc, kHzB, skip);
    const double pa = pcAppToneLevel(xp, kHzA, skip), pb = pcAppToneLevel(xp, kHzB, skip);
    const auto about = [&](double level) { return std::abs(level - kAmp) < kAmp * 0.2; };
    const auto gone = [&](double level) { return level < kAmp * 0.05; };
    const auto text = [](double x, double y) { return std::to_string(x) + " / " + std::to_string(y); };
    check(about(ca) && gone(cb), "アプリのトラックは選んだアプリの音だけを受け取る", text(ca, cb));
    check(gone(pa) && about(pb), "全部の音の形の PC の音から、トラックのアプリだけが外れる", text(pa, pb));
    check(column.input.stats().stamped, "アプリのトラックも Windows の時刻で揃えている");
    // 二重の見張り：見ている再生デバイスで鳴っていれば知らせる
    columnWatcher.setWatchDevice(PcCapture::currentDefaultEndpoint());
    Sleep(2600);
    check(columnWatcher.playingOnWatchedDevice(), "見ている再生デバイスでトラックのアプリが鳴っていると分かる");
    // 「選ばない」にすると知らせも消える（v1.00 の検査 2026-11-19。前の値が残って札が出たままだった）
    columnWatcher.setWanted(false, {});
    check(!columnWatcher.playingOnWatchedDevice(), "選ばないにすると二重の知らせも消える");
    columnWatcher.setWanted(true, {L"unl_tone_a.exe"});
    Sleep(2600);
    check(columnWatcher.playingOnWatchedDevice(), "試験の前提：選び直すとまた分かる");
    columnWatcher.setWatchDevice("{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}");
    Sleep(2600);
    check(!columnWatcher.playingOnWatchedDevice(), "ほかの再生デバイスなら知らせない");
    columnWatcher.setWatchDevice({});
    // 列のアプリを替える
    columnWatcher.setWanted(true, {L"unl_tone_b.exe"});
    Sleep(2800);
    const auto xc2 = column.record(2000);
    check(gone(pcAppToneLevel(xc2, kHzA, skip)) && about(pcAppToneLevel(xc2, kHzB, skip)), "トラックのアプリを替えると新しいアプリの音になる",
          text(pcAppToneLevel(xc2, kHzA, skip), pcAppToneLevel(xc2, kHzB, skip)));
    columnWatcher.stop();
    pcWatcher.stop();
    column.finish();
    pc.finish();
    TerminateProcess(a.hProcess, 0);
    TerminateProcess(b.hProcess, 0);
    WaitForSingleObject(a.hProcess, 3000);
    WaitForSingleObject(b.hProcess, 3000);
    for (auto* h : {a.hProcess, a.hThread, b.hProcess, b.hThread})
        CloseHandle(h);
    exeA.deleteFile();
    exeB.deleteFile();
}

// 本体の窓口と保存
void pcAppsCore()
{
    std::puts("アプリ毎の選択（本体の窓口と保存）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-pcapps");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto entryOf = [](AppCore& core, const juce::String& key) {
        for (const auto& v : core.pcApps())
            if (v.key == key)
                return v;
        return PcAppView{};
    };
    FakeDriver driver;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        check(!core.pcAppsOnly(), "最初は全部の音");
        core.setOkeDirect(true);
        check(core.pcApps()[0].key == kPcAppSystemKey && core.pcApps()[0].system, "一覧の先頭はシステム音");
        core.setPcAppsPanelOpen(true);
        core.setPcAppsOnly(true);
        check(waitFor([&] { return core.okeStatus().contains(ja("選んでいません")); }, 3000), "何も選ばないと知らせる", core.okeStatus().toStdString());
        check(waitFor([&] { return core.pcApps().size() > 1; }, 5000), "動いているアプリが一覧に出る", std::to_string(core.pcApps().size()));
        bool clean = true;
        const auto own = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFileName().toLowerCase();
        for (const auto& v : core.pcApps()) {
            clean = clean && v.key != "explorer.exe" && v.key != "svchost.exe" && v.key != own;
            clean = clean && v.name.isNotEmpty();
        }
        juce::StringArray names;
        for (const auto& v : core.pcApps())
            names.add(v.name + (v.icon.isValid() ? "" : "(no icon)"));
        check(clean, "自分と Windows の部品は一覧に出ない。行には名前がある", names.joinIntoString(", ").toStdString());
        // システム音を選ぶと 1 本以上受け取る（taskhostw など）
        core.setPcAppOn(kPcAppSystemKey, true);
        check(waitFor([&] { return core.pcAppStreamsForTest() >= 1; }, 5000), "システム音を受け取る", std::to_string(core.pcAppStreamsForTest()));
        check(!core.okeStatus().contains(ja("選んでいません")), "選ぶと知らせが消える");
        check(core.saves().modified, "選ぶと ＊ が付く");
        // セーブデータごとに覚える
        core.setPcAppOn("not-running-app.exe", true);
        check(core.saveAs("a") && !core.saves().modified, "保存すると ＊ が消える");
        core.setPcAppOn("not-running-app.exe", false);
        core.setPcAppOn(kPcAppSystemKey, false);
        core.setPcAppsOnly(false);
        check(core.saves().modified, "変えると ＊ が付く");
        check(core.saveAs("b"), "別の形で保存");
        core.switchSave("a");
        check(core.pcAppsOnly(), "セーブデータの選んだ音だけに戻る");
        check(entryOf(core, kPcAppSystemKey).on, "セーブデータのチェックに戻る");
        check(entryOf(core, "not-running-app.exe").on && !entryOf(core, "not-running-app.exe").running, "起動していないアプリも覚えている");
        check(!core.saves().modified, "読み込んだだけでは ＊ が付かない");
        core.switchSave("b");
        check(!core.pcAppsOnly() && !entryOf(core, kPcAppSystemKey).on, "別のセーブデータに切り替わる");
        check(waitFor([&] { return core.pcAppStreamsForTest() == -1; }, 3000), "全部の音に戻ると流れを閉じる", std::to_string(core.pcAppStreamsForTest()));
        core.switchSave("a");
        core.setPcAppsPanelOpen(false);
        // 切り替えた直後の 2 秒に人が動かした行は変更のまま残す（0.31 の検査）
        core.addSlot(SlotInput);
        check(core.saveCurrent() && !core.saves().modified, "試験の前提：トラックを足して保存");
        core.switchSave("b");
        core.switchSave("a");
        check(!core.saves().modified, "試験の前提：切り替えた直後は ＊ がない");
        core.addSlot(SlotInput);
        check(waitFor([&] { return core.saves().modified; }, 5000), "切り替えた直後に動かした分は基準に吸い込まれず ＊ が付く");
        Sleep(2500);
        run(200);
        check(core.saves().modified, "基準を取った後も ＊ が残る");
        core.saveCurrent();
    }
    {
        // 終わって起動し直しても残る。壊れた値でも音を壊さない
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(core.pcAppsOnly() && entryOf(core, kPcAppSystemKey).on, "起動し直しても残る");
        check(entryOf(core, "not-running-app.exe").on, "起動していないアプリのチェックも残る");
    }
    {
        // 前の版のセーブデータには入っていないので今のままにする
        auto session = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("a.xml"));
        check(session != nullptr, "試験の前提：セーブデータを読める");
        if (session != nullptr) {
            session->removeAttribute("pcAppsOnly");
            session->removeChildElement(session->getChildByName("PC_APPS"), true);
            session->writeTo(folder.getChildFile("saves").getChildFile("old.xml"));
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            core.startUp(false);
            core.switchSave("old");
            check(core.pcAppsOnly() && entryOf(core, kPcAppSystemKey).on, "前のバージョンのセーブデータでは今のままにする");
        }
    }
}

// アプリごとの配信の音量（仕様書 2.56）の保存と読み戻し
void pcAppVolumesCore()
{
    std::puts("アプリごとの配信の音量（保存）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-pcvolumes");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto entryOf = [](AppCore& core, const juce::String& key) {
        for (const auto& v : core.pcApps())
            if (v.key == key)
                return v;
        return PcAppView{};
    };
    FakeDriver driver;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.setOkeDirect(true);
        core.setPcAppsOnly(true);
        core.setPcAppOn(kPcAppSystemKey, true);
        check(core.saveAs("a") && !core.saves().modified, "試験の前提：保存した");
        run(300);
        check(!core.saves().modified, "動かしていなければ ＊ が付かない");
        auto system = entryOf(core, kPcAppSystemKey);
        check(system.volume != nullptr && system.volume->load() == 1.0f, "最初は 0 dB");
        system.volume->store(0.5f);
        core.pcAppVolumeMoved(kPcAppSystemKey);
        check(waitFor([&] { return core.saves().modified; }, 2000), "スライダーを動かすと ＊ が付く");
        const auto settings = folder.getChildFile("settings.xml");
        const auto before = settings.getLastModificationTime();
        run(100);
        check(settings.getLastModificationTime() == before, "動かしている間は設定をディスクへ書かない");
        check(waitFor([&] { return settings.getLastModificationTime() != before; }, 3000), "動かし終えて少しすると設定を保存する");
        check(core.saveCurrent() && !core.saves().modified, "保存すると ＊ が消える");
        system.volume->store(1.0f);
        core.pcAppVolumeMoved(kPcAppSystemKey);
        check(core.saveAs("b"), "別の形で保存");
        core.switchSave("a");
        check(entryOf(core, kPcAppSystemKey).volume->load() == 0.5f, "セーブデータごとの音量に戻る");
        run(300);
        check(!core.saves().modified, "読み込んだだけでは ＊ が付かない");
        core.switchSave("b");
        check(entryOf(core, kPcAppSystemKey).volume->load() == 1.0f, "別のセーブデータの音量に替わる");
        core.switchSave("a");
        // チェックを外しても値が残る
        core.setPcAppOn(kPcAppSystemKey, false);
        check(entryOf(core, kPcAppSystemKey).volume->load() == 0.5f, "チェックを外しても値が残る");
        core.setPcAppOn(kPcAppSystemKey, true);
        check(entryOf(core, kPcAppSystemKey).volume->load() == 0.5f, "チェックを入れ直しても値のまま");
        core.saveCurrent();
    }
    {
        // 起動し直しても残る。開いただけでは ＊ が付かない
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(entryOf(core, kPcAppSystemKey).volume->load() == 0.5f, "起動し直しても音量が残る");
        run(300);
        check(!core.saves().modified, "起動しただけでは ＊ が付かない");
    }
    {
        // 前の版のセーブデータは 0 dB。チェックの一覧は変わらないので 0.31 で開いても行は増えない
        auto session = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("a.xml"));
        check(session != nullptr && session->getChildByName("PC_APP_VOLUMES") != nullptr, "試験の前提：音量はチェックの一覧と別に入っている");
        if (session != nullptr) {
            session->removeChildElement(session->getChildByName("PC_APP_VOLUMES"), true);
            session->writeTo(folder.getChildFile("saves").getChildFile("old.xml"));
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            core.startUp(false);
            core.switchSave("old");
            check(entryOf(core, kPcAppSystemKey).volume->load() == 1.0f, "前のバージョンのセーブデータは 0 dB で読む");
            check(entryOf(core, kPcAppSystemKey).on, "前のバージョンのセーブデータのチェックはそのまま");
        }
    }
}

// 出力の列（仕様書 2.57）の本体の窓口と保存。出力デバイスから出ている音を受け取って流す
// 効果音と BGM の出力する場所と、ジュークボックスのキー（仕様書 2.62・2.63）
void slotTargetsCore()
{
    std::puts("効果音と BGM の出力する場所と BGM のキー（本体の窓口と保存）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-targets");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto slotOfKind = [](AppCore& core, int kind) {
        for (const auto& s : core.sends())
            if (s.kind == kind)
                return s.index;
        return -1;
    };
    const auto indexOf = [](const ui::SettingsChoice& c, const juce::String& item) { return c.items.indexOf(item); };
    FakeDriver driver;
    juce::WavAudioFormat wav;
    const auto sound = folder.getChildFile("long.wav");
    writeSound(wav, sound, 48000.0, 24, 48000 * 3, 2, [](int, int i) { return 0.25f * static_cast<float>(std::sin(i * 0.1)); });
    int pad = -1, juke = -1;
    const auto allMods = juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::altModifier | juce::ModifierKeys::shiftModifier;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.selectHeadphoneOutput(1);
        core.addSlot(SlotPad);
        core.addSlot(SlotJukebox);
        pad = slotOfKind(core, SlotPad);
        juke = slotOfKind(core, SlotJukebox);
        check(pad >= 0 && juke >= 0, "試験の前提：効果音と BGM のトラックを足せる");
        if (pad < 0 || juke < 0)
            return;
        // この試験は押すたびに鳴らす・止めるを繰り返す。足したときの「重ねて再生」（2.137）のままだと、止めるつもりの押しで
        // 同じ音が少しずれて重なり、打ち消し合って山が 0.1 を下回ることがあった（2026-11-20）。「再生停止」で確かめる
        core.setPadOverlap(pad, false);
        auto& p = core.engineForTest().params;
        const auto list = core.slotTargets(pad);
        check(list.selected == 0 && list.items[0] == ja("配信に流れる音"), "最初は「配信に流れる音」", list.items.joinIntoString("|").toStdString());
        check(indexOf(list, "ASIO Out 3 + Out 4") > 0, "ASIO の出力の組が並ぶ", list.items.joinIntoString("|").toStdString());
        check(indexOf(list, "ASIO Out 1 + Out 2") < 0, "ヘッドホンの出力は並ばない（上書きしない）");
        check(core.slotTargetName(pad).isEmpty() && core.slotTargetProblem(pad).isEmpty(), "配信に流れる音のときは名前も理由もない");
        check(p.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestStream && p.bgmDest.load() == MixerEngine::kDestStream, "音のスレッドにも配信と渡す");

        // 効果音を ASIO の 3・4 へ出す
        core.setPadFile(pad, 0, sound.getFullPathName());
        check(waitFor([&] { return core.padsIdle(); }, 5000), "試験の前提：音を読み終わる");
        core.selectSlotTarget(pad, indexOf(core.slotTargets(pad), "ASIO Out 3 + Out 4"));
        check(core.slotTargetName(pad) == "ASIO Out 3 + Out 4" && core.slotTargetProblem(pad).isEmpty(), "選んだ出力の名前が出る", core.slotTargetName(pad).toStdString());
        check(p.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestDevice, "音のスレッドに出力デバイスと渡す");
        check(core.saves().modified, "選ぶと ＊ が付く");
        run(200);
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        core.togglePad(pad, 0);
        float master = 0.0f;
        const double start = PcCapture::qpcSeconds();
        while (PcCapture::qpcSeconds() - start < 0.8) {
            run(20);
            master = std::max(master, core.readMeters().masterL);
        }
        check(driver.outputPeak[2].load() > 0.1f && driver.outputPeak[3].load() > 0.1f, "ASIO の 3・4 から効果音が出る（内蔵 EQ の後）", std::to_string(driver.outputPeak[2].load()));
        check(master < 0.01f, "配信に流す音には入らない", std::to_string(master));
        core.togglePad(pad, 0);
        run(200);

        // 配信に流れる音へ戻す
        core.selectSlotTarget(pad, 0);
        check(core.slotTargetName(pad).isEmpty() && p.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestStream, "「配信に流れる音」へ戻せる");
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        core.togglePad(pad, 0);
        master = 0.0f;
        const double again = PcCapture::qpcSeconds();
        while (PcCapture::qpcSeconds() - again < 0.8) {
            run(20);
            master = std::max(master, core.readMeters().masterL);
        }
        check(driver.outputPeak[2].load() < 0.001f, "戻すと ASIO の 3・4 からは出ない", std::to_string(driver.outputPeak[2].load()));
        check(master > 0.1f, "配信に流す音へ戻る", std::to_string(master));
        core.togglePad(pad, 0);

        // BGM は別に選べる
        core.selectSlotTarget(juke, indexOf(core.slotTargets(juke), "ASIO Out 3 + Out 4"));
        check(p.bgmDest.load() == MixerEngine::kDestDevice && p.slotDest[static_cast<size_t>(juke)].load() == MixerEngine::kDestStream, "BGM の出力する場所は BGM の経路へ渡す");
        // ヘッドホンを同じ出力にしたら理由を出す
        core.selectHeadphoneOutput(2);
        check(core.slotTargetProblem(juke) == ja("ヘッドホンと同じ出力です"), "ヘッドホンと同じ出力になったら理由を出す", core.slotTargetProblem(juke).toStdString());
        core.selectHeadphoneOutput(1);
        check(core.slotTargetProblem(juke).isEmpty(), "戻すと理由が消える");

        // BGM のキー
        juce::ignoreUnused(allMods);
        const unsigned f20 = ui::packKeys({VK_CONTROL, VK_SHIFT, VK_F20});
        const unsigned f21 = ui::packKeys({VK_CONTROL, VK_SHIFT, VK_F21});
        check(core.setHotkeyFor(ui::kHotkeyBgm + kBgmKeyPlay, f20).isEmpty(), "BGM の再生にキーを入れられる");
        check(core.setHotkeyFor(ui::kHotkeyBgm + kBgmKeySong + 1, f21).isEmpty(), "曲ごとにキーを入れられる");
        const auto rows = core.bgmKeyRows();
        check(static_cast<int>(rows.size()) == kBgmKeys && rows[kBgmKeyPlay].key == "Ctrl + Shift + F20" && rows[kBgmKeyPlay].problem.isEmpty(), "BGM のキーの行に出てキーを受け取れる",
              rows.empty() ? std::string() : (rows[kBgmKeyPlay].key + " " + rows[kBgmKeyPlay].problem).toStdString());
        bool inSettings = false;
        for (const auto& row : core.hotkeyRows())
            inSettings = inSettings || (row.id >= ui::kHotkeyBgm && row.id < ui::kHotkeyBgm + kBgmKeys);
        check(!inSettings, "設定の「ホットキー」のタブには出さない");
        // 同じキーでも断らない（仕様書 2.101）
        check(core.setPadKey(pad, 3, f20).isEmpty() && core.padView(pad, 3).linked.contains(ja("「BGM の再生」")), "効果音と同じキーでもよい。鎖のマークの相手に BGM の行が出る", core.padView(pad, 3).linked.toStdString());
        check(core.setHotkeyFor(ui::kHotkeyBgm + kBgmKeyNext, f21).isEmpty() && core.bgmKeyRows()[kBgmKeyNext].linked.contains(ja("「BGM の 2 曲目」")), "BGM の中でも同じキーでよい");
        check(core.setHotkeyFor(ui::kHotkeyBgm + kBgmKeyPause, ui::packKeys({'P'})).isEmpty() && core.bgmKeyRows()[kBgmKeyPause].key == "P", "文字のキーだけでもよい");
        core.clearPadKey(pad, 3);
        core.clearHotkeyFor(ui::kHotkeyBgm + kBgmKeyNext);
        core.clearHotkeyFor(ui::kHotkeyBgm + kBgmKeyPause);
        // キーを押したのと同じ動き。曲がなければ流れない
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeyPlay);
        check(p.bgmTransport.load() == BgmPlayer::Stopped, "曲がなければ再生のキーでも流れない");
        core.setSong(0, sound.getFullPathName());
        core.setSong(1, sound.getFullPathName());
        check(waitFor([&] { return core.songView(1).path.isNotEmpty() && core.songView(1).problem.isEmpty(); }, 3000), "試験の前提：曲が入る");
        run(300);
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeySong + 1);
        check(waitFor([&] { return core.songNowPlaying() == 1; }, 3000) && p.bgmTransport.load() == BgmPlayer::Playing, "曲のキーでその曲が流れる", std::to_string(core.songNowPlaying()));
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeyPause);
        check(p.bgmTransport.load() == BgmPlayer::Paused, "一時停止のキーで止まる");
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeyPlay);
        check(p.bgmTransport.load() == BgmPlayer::Playing, "再生のキーでまた流れる");
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeyPrevious);
        check(waitFor([&] { return core.songNowPlaying() == 0; }, 3000), "前の曲のキーで前の曲へ", std::to_string(core.songNowPlaying()));
        core.pressHotkey(ui::kHotkeyBgm + kBgmKeyNext);
        check(waitFor([&] { return core.songNowPlaying() == 1; }, 3000), "次の曲のキーで次の曲へ", std::to_string(core.songNowPlaying()));
        core.setBgmTransport(BgmPlayer::Stopped);
        check(core.saveAs("a"), "セーブデータに保存");
        core.saveCurrent();
    }
    {
        // 起動し直しても残る
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる（2 回目）");
        check(core.slotTargetName(juke) == "ASIO Out 3 + Out 4" && core.engineForTest().params.bgmDest.load() == MixerEngine::kDestDevice, "出力する場所が残る", core.slotTargetName(juke).toStdString());
        check(core.slotTargetName(pad).isEmpty(), "配信に流れる音のままのトラックはそのまま");
        const auto rows = core.bgmKeyRows();
        check(static_cast<int>(rows.size()) == kBgmKeys && rows[kBgmKeyPlay].key == "Ctrl + Shift + F20" && rows[kBgmKeySong + 1].key == "Ctrl + Shift + F21", "BGM のキーが残る");
        run(300);
        check(!core.saves().modified, "起動しただけでは ＊ が付かない");
        // PC の音の受け取りと同じ再生デバイスへ出すと、配信に流さない音が PC の音から配信へ戻る。ループとして止める（v0.34 の検査 1 回目）
        {
            const auto targets = core.slotTargets(pad);
            juce::String windowsName;
            for (int i = 1; i < targets.items.size() && windowsName.isEmpty(); ++i)
                if (!targets.items[i].startsWith("ASIO "))
                    windowsName = targets.items[i];
            const bool wasDirect = core.okeDirect();
            core.setOkeDirect(false);
            core.refreshOkeInputs();
            const auto okes = core.okeInputs();
            const int same = okes.items.indexOf(windowsName);
            const int keep = okes.selected;
            if (windowsName.isNotEmpty() && same >= 0) {
                core.selectSlotTarget(pad, targets.items.indexOf(windowsName));
                core.selectOkeInput(same);
                check(waitFor([&] { return core.slotTargetProblem(pad) == ja("ループになるので止めました"); }, 3000), "効果音の出力する場所が PC の音の受け取りと同じならループとして止める", core.slotTargetProblem(pad).toStdString());
                check(core.engineForTest().params.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestDevice, "止めている間も配信には流さない");
                // 再生デバイスを閉じたことは出力のスレッドが少し後で書く。音はその前から送っていない
                check(waitFor([&] { return !core.slotTargetConnected(pad); }, 3000), "止めると再生デバイスを閉じる");
                check(core.slotTargets(juke).items.indexOf(windowsName) < 0, "PC の音の受け取りに使っている再生デバイスは一覧に出ない");
                core.selectSlotTarget(pad, 0);
                check(core.slotTargetProblem(pad).isEmpty() && core.engineForTest().params.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestStream, "配信に流れる音へ戻すと理由も消える");
                if (keep >= 0)
                    core.selectOkeInput(keep);
            } else {
                std::puts("  skip 効果音の出力する場所のループ（再生デバイスが足りない）");
            }
            core.setOkeDirect(wasDirect);
            run(300);
        }
        // 見つからない再生デバイスは名前を残して理由を出す
        auto session = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("a.xml"));
        if (session != nullptr) {
            if (auto* sends = session->getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND"))
                    if (s->getIntAttribute("kind") == SlotPad) {
                        s->setAttribute("toEndpoint", "{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}");
                        s->setAttribute("toName", "Gone Speakers");
                    }
            session->writeTo(folder.getChildFile("saves").getChildFile("gone.xml"));
            core.switchSave("gone");
            check(core.slotTargetName(pad) == "Gone Speakers", "見つからない再生デバイスも名前を残す", core.slotTargetName(pad).toStdString());
            check(waitFor([&] { return core.slotTargetProblem(pad) == ja("見つかりません"); }, 5000), "見つからないと理由を出す", core.slotTargetProblem(pad).toStdString());
            const auto list = core.slotTargets(pad);
            check(list.selected >= 0 && list.items[list.selected] == "Gone Speakers", "一覧でも選んだまま残る");
            check(core.engineForTest().params.slotDest[static_cast<size_t>(pad)].load() == MixerEngine::kDestDevice, "見つからなくても配信には流さない");
        }
        // BGM の列を外したら、BGM はどこにも出さない。配信へ戻すと絞りの残りが配信へ漏れた（v0.34 の検査 2 回目）
        core.removeSend(juke);
        check(core.engineForTest().params.bgmDest.load() == MixerEngine::kDestNone, "BGM のトラックを外すと BGM はどこにも出さない");
        core.addSlot(SlotJukebox);
        run(100);
        check(core.engineForTest().params.bgmDest.load() == MixerEngine::kDestStream, "もう一度足すと配信に流れる音から始まる");
        core.saveCurrent();
    }
    folder.deleteRecursively();
}

void outputColumnsCore()
{
    // 出力の列と Windows から受け取る入力の列はやめた（仕様書 2.80）。前のセーブデータは別の入力の「なし」として読む
    std::puts("前のセーブデータの出力のトラックと Windows のトラック（仕様書 2.80）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-outputs");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    std::vector<int> slots;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.addSlot(SlotInput);
        core.addSlot(SlotOutput);   // 古い呼び方でも別の入力になる
        run(200);
        for (const auto& s : core.sends())
            if (s.kind == SlotInput)
                slots.push_back(s.index);
        check(slots.size() == 2, "出力を足そうとしても別の入力になる", std::to_string(slots.size()));
        bool names = true;
        for (const auto& s : core.sends())
            if (s.kind == SlotInput)
                names = names && s.name.startsWith(ja("別の入力 "));
        check(names, "名前は「別の入力 1」から");
        check(core.saveAs("a"), "セーブデータに保存");
        core.saveCurrent();
    }
    if (slots.size() != 2)
        return;
    {
        // 0.33 より前の形に書き換える。1 本目を出力の列（種類 4）に、2 本目を Windows の再生先を受け取る入力の列にする
        auto session = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("a.xml"));
        check(session != nullptr, "試験の前提：保存を読める");
        if (session == nullptr)
            return;
        int changed = 0;
        if (auto* sends = session->getChildByName("SENDS"))
            for (auto* s : sends->getChildWithTagNameIterator("SEND")) {
                const int index = s->getIntAttribute("index", -1);
                if (index == slots[0]) {
                    s->setAttribute("kind", SlotOutput);
                    s->setAttribute("name", ja("出力 1"));
                    s->setAttribute("endpoint", "{0.0.0.00000000}.{old-output}");
                    s->setAttribute("endpointName", "ADAT (3+4)");
                    ++changed;
                } else if (index == slots[1]) {
                    s->setAttribute("name", ja("入力 1"));
                    s->setAttribute("endpoint", "{0.0.0.00000000}.{old-input}");
                    s->setAttribute("endpointName", "CABLE Input");
                    s->setAttribute("asioChannel", 0);
                    ++changed;
                }
            }
        check(changed == 2, "試験の前提：前の形に書き換えられる", std::to_string(changed));
        session->writeTo(folder.getChildFile("saves").getChildFile("old.xml"));
    }
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる（2 回目）");
        core.switchSave("old");
        check(waitFor([&] { return core.saves().current == "old"; }, 10000), "前の形のセーブデータを開ける");
        run(300);
        auto& p = core.engineForTest().params;
        int inputs = 0;
        juce::StringArray names;
        for (const auto& s : core.sends()) {
            if (s.kind == SlotInput)
                ++inputs;
            names.add(s.name);
        }
        check(inputs == 2, "出力のトラックと Windows のトラックは別の入力として読む", std::to_string(inputs));
        check(names.contains(ja("出力 1")) && names.contains(ja("入力 1")), "名前は残す", names.joinIntoString("|").toStdString());
        for (const int slot : slots) {
            const auto idx = static_cast<size_t>(slot);
            check(core.slotInputs(slot).selected == 0, "受け取りは「なし」");
            check(p.slotKind[idx].load() == SlotInput, "音のスレッドには ASIO の別の入力として渡す");
        }
        check(core.saveAs("resaved"), "保存し直せる");
        const auto resaved = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("resaved.xml"));
        bool endpoint = false;
        if (resaved != nullptr)
            if (auto* sends = resaved->getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND"))
                    endpoint = endpoint || s->hasAttribute("endpoint") || s->getIntAttribute("kind", 0) == SlotOutput;
        check(resaved != nullptr && !endpoint, "保存し直すと別の入力になって、Windows の受け取り先は残らない");
    }
    {
        // 知らない種類の扱いは今までどおり
        auto session = juce::XmlDocument::parse(folder.getChildFile("saves").getChildFile("a.xml"));
        if (session != nullptr) {
            if (auto* sends = session->getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND"))
                    s->setAttribute("kind", 99);
            session->writeTo(folder.getChildFile("saves").getChildFile("unknown-kind.xml"));
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            core.startUp(false);
            core.switchSave("unknown-kind");
            run(300);
            bool allSends = true;
            for (const auto& s : core.sends())
                allSends = allSends && s.kind == SlotSend;
            check(allSends, "知らない種類はセンドとして読む");
        }
    }
}

// 声の入力はセーブデータで切り替えない。1 つと左右別を行き来してもそれぞれの選び方へ戻す（0.31 の検査）
void voiceInputsAcrossSaves()
{
    std::puts("セーブデータの切り替えと声の入力");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-voiceinputs");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    AppCore core(folder, false);
    core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
    core.startUp(false);
    check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
    core.selectVoiceInput(0, 1);   // モノの 2 本目
    check(core.voiceInputs(0).selected == 1, "試験の前提：モノのマイクを選べる");
    check(core.saveAs("mono"), "試験の前提：1 つのセーブデータ");
    core.setVoiceSplit(true);
    run(700);
    core.selectVoiceInput(1, 3);
    check(core.voiceSplit() && core.voiceInputs(0).selected == 1 && core.voiceInputs(1).selected == 3, "試験の前提：左右別で選べる");
    check(core.saveAs("split"), "試験の前提：左右別のセーブデータ");
    check(core.switchSave("mono"), "試験の前提：1 つへ切り替える");
    run(700);
    check(!core.voiceSplit() && core.voiceInputs(0).selected == 1 && !core.voiceHasTwoInputs(), "切り替えてもモノのマイクのまま（ステレオの組にならない）", std::to_string(core.voiceInputs(0).selected));
    check(core.switchSave("split"), "試験の前提：左右別へ切り替える");
    run(700);
    check(core.voiceSplit() && core.voiceInputs(0).selected == 1 && core.voiceInputs(1).selected == 3, "左右別の右の選択も残る", std::to_string(core.voiceInputs(1).selected));
    // 手で戻す：モノから入った左右別はモノへ戻る
    core.setVoiceSplit(false);
    run(700);
    check(!core.voiceHasTwoInputs() && core.voiceInputs(0).selected == 1, "手で 1 つへ戻すとモノのまま");
    core.shutDown();
    folder.deleteRecursively();
}

// 0.31 の検査の 4 回目。機材を替えた後の声の入力と、設定のファイルを開けないとき
void dataRound4()
{
    std::puts("0.31 の再検査（データ）");
    const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-round4");
    root.deleteRecursively();
    const auto safeSettings = [](const juce::File& folder, int voiceChannel) {
        folder.createDirectory();
        juce::XmlElement s("UNLEASHING_SETTINGS");
        s.setAttribute("driver", "Driver A");
        s.setAttribute("hotkeyKey", 0);
        s.setAttribute("hotkeyModifiers", 0);
        s.setAttribute("okeModeChosen", true);
        s.setAttribute("okeDirect", false);
        s.setAttribute("vst2FoldersAdded", true);
        s.setAttribute("voiceChannel", voiceChannel);
        s.createNewChildElement("FOLDERS");
        writeTextFile(folder.getChildFile("settings.xml"), s.toString());
    };
    const auto voiceChannelOnDisk = [](const juce::File& folder) {
        const auto xml = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
        return xml != nullptr ? xml->getIntAttribute("voiceChannel", -1) : -1;
    };
    const auto hold = [](const juce::File& file) { return CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); };

    // 機材を替えたら、前の機材で覚えた番号へ戻さない。前は声が無音か別の入力になった
    {
        const auto folder = root.getChildFile("driver");
        safeSettings(folder, 0);
        FakeDriver driver;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.selectVoiceInput(0, 3);
        core.saveAs("mono");
        core.setVoiceSplit(true);
        run(700);
        core.selectVoiceInput(0, 2);
        core.selectVoiceInput(1, 3);
        core.saveAs("split");
        core.switchSave("mono");
        run(700);
        driver.inputCount = 2;
        core.selectDriver("Driver B");
        run(500);
        core.selectVoiceInput(0, 0);
        check(core.switchSave("split"), "試験の前提：左右別へ切り替える");
        run(700);
        check(core.voiceInputs(0).selected == 0, "機材を替えた後は前の機材の番号へ戻さない", std::to_string(core.voiceInputs(0).selected));
        check(core.topInfo().problem != ja("声の入力が機材にありません。マイクのトラックで選び直してください"), "声の入力がないと言われない", core.topInfo().problem.toStdString());
        core.shutDown();
    }

    // 再生先を待っているセーブデータを消したら待たない
    {
        const auto folder = root.getChildFile("waiting");
        safeSettings(folder, 0);
        FakeDriver driver;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        run(300);
        core.saveAs("a");
        run(50);
        const auto file = folder.getChildFile("saves").getChildFile("a.xml");
        auto xml = juce::XmlDocument::parse(file);
        check(xml != nullptr, "試験の前提：セーブデータがある");
        xml->setAttribute("pcEndpoint", "{no-such-endpoint}");
        xml->setAttribute("pcEndpointName", "Gone Device");
        writeTextFile(file, xml->toString());
        core.saveAs("b");
        core.switchSave("a");
        run(100);
        check(core.pcSourceWaitingForTest(), "試験の前提：見つからない再生先を待つ");
        core.deleteSave();
        run(100);
        check(!core.pcSourceWaitingForTest(), "セーブデータを消すと再生先を待たない");
        core.shutDown();
    }

    // 起動の間だけ開けなかった設定は、すぐ読める
    {
        const auto folder = root.getChildFile("lockshort");
        safeSettings(folder, 3);
        HANDLE held = hold(folder.getChildFile("settings.xml"));
        check(held != INVALID_HANDLE_VALUE, "試験の前提：別のソフトが設定を開いている");
        std::thread release([held] {
            Sleep(300);
            CloseHandle(held);
        });
        FakeDriver driver;
        {
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            release.join();
            core.startUp(false);
            run(300);
            core.shutDown();
        }
        check(voiceChannelOnDisk(folder) == 3, "少し待てば設定を読める", std::to_string(voiceChannelOnDisk(folder)));
    }

    // ずっと開けない設定は上書きしない。前は全部の設定が初期値になった
    {
        const auto folder = root.getChildFile("locklong");
        safeSettings(folder, 3);
        HANDLE held = hold(folder.getChildFile("settings.xml"));
        FakeDriver driver;
        auto core = std::make_unique<AppCore>(folder, false);
        core->deviceFactoryForTest = [&] { return new RateDevice(driver); };
        CloseHandle(held);
        core->startUp(false);
        run(300);
        check(core->topInfo().problem == ja("設定のファイルを開けなかったので保存を止めています。起動し直してください"), "開けなかったことを知らせる", core->topInfo().problem.toStdString());
        core->shutDown();
        core.reset();
        check(voiceChannelOnDisk(folder) == 3, "開けなかった設定を上書きしない", std::to_string(voiceChannelOnDisk(folder)));
        check(!folder.getChildFile("settings.broken.xml").existsAsFile(), "壊れた扱いにしない");
    }

    // 起動の間に開けなかった session.xml を、古い控えや空で置き換えない
    {
        const auto folder = root.getChildFile("locksession");
        safeSettings(folder, 0);
        FakeDriver driver;
        {
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            core.startUp(false);
            run(300);
            core.addSlot(SlotSend);
            run(1500);
            core.addSlot(SlotSend);
            core.changed();
            run(1500);
            core.shutDown();
        }
        const auto session = folder.getChildFile("session.xml");
        const auto before = session.loadFileAsString();
        check(before.isNotEmpty(), "試験の前提：自動保存がある");
        {
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            HANDLE held = hold(session);
            core.startUp(false);
            CloseHandle(held);
            run(500);
            core.shutDown();
        }
        check(session.loadFileAsString() == before, "開けなかった自動保存を置き換えない");
    }

    // 設定を開けなかった回の自動保存が PC の音の流し方を消さない（前は次の起動で「直接」が別の再生先へ替わった）
    {
        const auto folder = root.getChildFile("lockdirect");
        safeSettings(folder, 0);
        FakeDriver driver;
        const auto directInSession = [&] {
            const auto xml = juce::XmlDocument::parse(folder.getChildFile("session.xml"));
            return xml != nullptr && xml->getBoolAttribute("pcDirect", false);
        };
        {
            AppCore core(folder, false);
            core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
            core.startUp(false);
            run(300);
            core.setOkeDirect(true);
            core.changed();
            run(1500);
            core.shutDown();
        }
        check(directInSession(), "試験の前提：自動保存が直接になっている");
        HANDLE held = hold(folder.getChildFile("settings.xml"));
        auto core = std::make_unique<AppCore>(folder, false);
        core->deviceFactoryForTest = [&] { return new RateDevice(driver); };
        CloseHandle(held);
        core->startUp(false);
        run(300);
        core->changed();
        run(1500);
        check(core->pcSourceWaitingForTest(), "開けなかった回は自動保存の流し方を守る");
        core->shutDown();
        core.reset();
        check(directInSession(), "開けなかった回の自動保存が直接を消さない");
    }

    // ファイルの書き方（同期の有無に関係なく同じ中身。短く書き直せば後ろは残らない。書けなければ失敗を返す）
    {
        const auto folder = root.getChildFile("write");
        folder.createDirectory();
        const auto file = folder.getChildFile("text.txt");
        for (const bool sync : {true, false}) {
            check(writeTextFile(file, juce::String::fromUTF8(u8"長い中身の行です。\nsecond line\n"), sync), "書ける");
            check(writeTextFile(file, juce::String::fromUTF8(u8"短い"), sync), "書き直せる");
            check(file.loadFileAsString() == juce::String::fromUTF8(u8"短い"), "書き直すと前の中身が残らない", file.loadFileAsString().toStdString());
            check(file.getSize() == 6, "BOM を付けない", std::to_string(file.getSize()));
        }
        const auto directory = folder.getChildFile("dir");
        directory.createDirectory();
        check(!writeTextFile(directory, "x"), "書けない先は失敗を返す");
        check(writeTextAtomically(file, "new") && file.loadFileAsString() == "new", "置き換えて書ける");
        // 記録は書いたらすぐ読める。落ちても固まって閉じられても残るように
        const auto logFile = folder.getChildFile("log.txt");
        AppLog::instance().open(logFile);
        AppLog::instance().write(juce::String::fromUTF8(u8"記録の行 1"));
        AppLog::instance().write("line 2");
        const auto logged = logFile.loadFileAsString();
        check(logged.contains(juce::String::fromUTF8(u8"記録の行 1")) && logged.contains("line 2"), "記録は書いたらすぐファイルにある", logged.toStdString());
        AppLog::instance().open(juce::File());
    }

    // 設定の保存に失敗したら試し直す
    {
        const auto folder = root.getChildFile("retry");
        safeSettings(folder, 0);
        FakeDriver driver;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        run(300);
        core.selectHeadphoneOutput(1);
        const auto tmp = folder.getChildFile("settings.xml.tmp");
        tmp.createDirectory();
        core.selectVoiceInput(0, 2);
        run(100);
        check(core.topInfo().problem == ja("設定を保存できません。ディスクの空きを確かめてください"), "保存できないと知らせる", core.topInfo().problem.toStdString());
        tmp.deleteRecursively();
        run(6500);
        check(voiceChannelOnDisk(folder) == 2, "原因がなくなれば試し直して保存する", std::to_string(voiceChannelOnDisk(folder)));
        check(core.topInfo().problem != ja("設定を保存できません。ディスクの空きを確かめてください"), "知らせも消える");
        core.shutDown();
    }
    root.deleteRecursively();
}

void slotSourceMoves()
{
    std::puts("入力のトラックの受け取り先");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-slotsource");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    driver.inputValue[2].store(0.25f);
    driver.inputValue[3].store(0.125f);
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.addSlot(SlotInput);
        const int slot = core.sends()[0].index;
        auto& c = core.controllerForTest();
        auto& engine = core.engineForTest();
        const auto level = [&] {
            engine.meterSlotIn[static_cast<size_t>(slot)].readAndReset();
            Sleep(60);
            return engine.meterSlotIn[static_cast<size_t>(slot)].readAndReset();
        };
        c.setSlotInputAsio(slot, 2, false);
        check(waitFor([&] { return std::abs(level() - 0.25f) < 0.01f; }, 3000), "選んだ入力が入る");
        c.setSlotInputAsio(slot, 3, false);
        check(waitFor([&] { return std::abs(level() - 0.125f) < 0.01f; }, 3000), "別の入力へ替えると替わる", std::to_string(level()));
        c.setSlotInputAsio(slot, -1, false);
        check(waitFor([&] { return level() == 0.0f; }, 3000), "何も選ばなくすると入らなくなる", std::to_string(level()));
        c.setSlotInputAsio(slot, 2, true);
        check(waitFor([&] { return std::abs(level() - 0.25f) < 0.01f; }, 3000), "もう一度選ぶと入る");
        // 設定窓の間に頼まれた開き直しは、窓を閉じた後でする
        {
            const auto choice = core.sampleRates();
            core.runInsidePanelForTest([&] {
                core.selectSampleRate(choice.items.indexOf("96 kHz"));
                check(driver.rate == 48000.0, "設定窓の間は機材を消さない", std::to_string(driver.rate));
            });
            check(driver.rate == 96000.0, "設定窓を閉じたら頼まれた開き直しをする", std::to_string(driver.rate));
            check(waitFor([&] { return std::abs(level() - 0.25f) < 0.01f; }, 3000), "開き直しの後も入力が入る");
        }
        // 開き直しても今の受け取り先のまま
        const auto blocks = core.health().blocks;
        core.reopenForTest();
        check(waitFor([&] { return core.health().blocks > blocks + 20; }, 3000) && waitFor([&] { return std::abs(level() - 0.25f) < 0.01f; }, 3000), "開き直しても同じ入力が入る");
        core.shutDown();
    }
    folder.deleteRecursively();
}

void followDeviceRate()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-rate");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    RateDevice* device = nullptr;
    const auto savedRate = [&folder] {
        const auto xml = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
        return xml != nullptr ? xml->getDoubleAttribute("rate", -1.0) : -1.0;
    };
    const auto shownRate = [](AppCore& core) {
        const auto c = core.sampleRates();
        return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected].toStdString() : std::string("(none)");
    };
    const auto rateText = [](double rate) { return std::to_string(static_cast<int>(rate)); };
    {
        driver.rate = 44100.0;   // 初めての起動。本体の標準は 48 kHz
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return device = new RateDevice(driver); };
        core.startUp(false);
        check(driver.lastOpenRate == 44100.0 && driver.rate == 44100.0, "起動しても機材のレートを変えない", rateText(driver.lastOpenRate));
        check(shownRate(core) == "44.1 kHz", "設定画面は機材のレートを指す", shownRate(core));
        check(savedRate() == 44100.0, "機材のレートを設定に残す", rateText(savedRate()));
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");

        device->changeOnDevice(96000.0);
        check(waitFor([&] { return savedRate() == 96000.0; }, 3000), "動いている間に機材の側で変えたレートに従う", rateText(savedRate()));
        check(driver.rate == 96000.0 && shownRate(core) == "96 kHz", "機材を元のレートへ戻さない", rateText(driver.rate) + " " + shownRate(core));
        const auto blocks = core.health().blocks;
        check(waitFor([&] { return core.health().blocks > blocks + 20; }, 3000), "変わった後も音が流れる");
        check(folder.getChildFile("app.log").loadFileAsString().contains("rate follows the device: 96000 Hz (was 44100 Hz)"), "従ったことを記録に書く");

        const auto choice = core.sampleRates();
        core.selectSampleRate(choice.items.indexOf("48 kHz"));
        check(driver.lastOpenRate == 48000.0 && driver.rate == 48000.0, "設定画面で選ぶと機材のレートが変わる", rateText(driver.rate));
        check(savedRate() == 48000.0 && shownRate(core) == "48 kHz", "選んだレートを残す", rateText(savedRate()));
        core.shutDown();
    }
    {
        driver.rate = 96000.0;   // 閉じている間に機材の側で変えた
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return device = new RateDevice(driver); };
        core.startUp(false);
        check(driver.lastOpenRate == 96000.0 && driver.rate == 96000.0, "閉じている間に変えたレートのまま起動する", rateText(driver.lastOpenRate));
        check(savedRate() == 96000.0, "そのレートを設定に残す", rateText(savedRate()));
        core.shutDown();
    }
    {
        driver.rate = 0.0;   // 機材のレートが読めない
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return device = new RateDevice(driver); };
        core.startUp(false);
        check(driver.lastOpenRate == 96000.0, "機材のレートが読めないときは最後に使ったレートで開く", rateText(driver.lastOpenRate));
        core.shutDown();
    }
    {
        driver.rate = 384000.0;   // 本体が扱える 192 kHz を超える
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return device = new RateDevice(driver); };
        core.startUp(false);
        check(driver.lastOpenRate == 96000.0 && driver.rate == 96000.0, "192 kHz を超えるときは最後に使ったレートで開く", rateText(driver.lastOpenRate));
        check(savedRate() == 96000.0, "そのときは設定を変えない", rateText(savedRate()));
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 開けない機材。失敗するまでの時間を選べる
class FailDevice final : public juce::AudioIODevice {
public:
    FailDevice(int& opens, int failMs) : juce::AudioIODevice("Fail", "Fail"), opens_(opens), failMs_(failMs) {}
    juce::StringArray getOutputChannelNames() override { return {"Out 1", "Out 2"}; }
    juce::StringArray getInputChannelNames() override { return {"In 1", "In 2"}; }
    juce::Array<double> getAvailableSampleRates() override { return {48000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {256}; }
    int getDefaultBufferSize() override { return 256; }
    juce::String open(const juce::BigInteger&, const juce::BigInteger&, double, int) override
    {
        ++opens_;
        Sleep(static_cast<DWORD>(failMs_));
        return "Device didn't start correctly";
    }
    void close() override {}
    bool isOpen() override { return false; }
    void start(juce::AudioIODeviceCallback*) override {}
    void stop() override {}
    bool isPlaying() override { return false; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 256; }
    double getCurrentSampleRate() override { return 48000.0; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return 0; }
    juce::BigInteger getActiveInputChannels() const override { return 0; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }

private:
    int& opens_;
    int failMs_;
};

// 失敗に時間がかかる機材は 2 秒おきに試し直さない。Realtek ASIO で画面が固まった報告（仕様書 3.1・v0.27）
void slowFailingDevice()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-slow-open");
    const auto longestStep = [](int ms) {
        double longest = 0.0;
        const double end = juce::Time::getMillisecondCounterHiRes() + ms;
        while (juce::Time::getMillisecondCounterHiRes() < end) {
            const double started = juce::Time::getMillisecondCounterHiRes();
            run(20);
            longest = std::max(longest, juce::Time::getMillisecondCounterHiRes() - started);
        }
        return longest;
    };
    {
        folder.deleteRecursively();
        folder.createDirectory();
        int opens = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new FailDevice(opens, 1500); };
        core.startUp(false);
        check(opens == 1, "試験の前提：起動で 1 回開こうとする", std::to_string(opens));
        const double longest = longestStep(7000);
        check(opens == 1, "失敗に 1.5 秒かかる機材は自動では試し直さない", std::to_string(opens));
        check(longest < 500.0, "その間、画面は止まらない", std::to_string(static_cast<int>(longest)) + " ms");
        check(core.topInfo().problem == ja("ASIO を開けません。選び直すと試します"), "選び直せば試すと出す", core.topInfo().problem.toStdString());
        check(folder.getChildFile("app.log").loadFileAsString().contains("Device didn't start correctly, not retrying by itself"), "理由を記録に書く");
        core.selectDriver(juce::String());   // 同じ機材を選び直す
        check(opens == 2, "選び直すともう一度試す", std::to_string(opens));
        core.shutDown();
    }
    {
        folder.deleteRecursively();
        folder.createDirectory();
        int opens = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new FailDevice(opens, 0); };
        core.startUp(false);
        longestStep(5000);
        check(opens >= 3, "すぐ失敗する機材は今までどおり試し直す。機材が戻ったら開くため", std::to_string(opens));
        check(core.topInfo().problem == ja("他のアプリが ASIO を使っています"), "そのときの言葉は今までどおり", core.topInfo().problem.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 開けたと言いながら、レートを返さない機材（Realtek ASIO の再現・仕様書 2.21）。レートは外から変えられる
class ZeroRateDevice final : public juce::AudioIODevice {
public:
    ZeroRateDevice(double& rate, int& starts) : juce::AudioIODevice("Zero", "Zero"), rate_(rate), starts_(starts) {}
    ~ZeroRateDevice() override { stop(); }
    juce::StringArray getOutputChannelNames() override { return {"Out 1", "Out 2"}; }
    juce::StringArray getInputChannelNames() override { return {"In 1", "In 2"}; }
    juce::Array<double> getAvailableSampleRates() override { return {48000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {256}; }
    int getDefaultBufferSize() override { return 256; }
    juce::String open(const juce::BigInteger&, const juce::BigInteger&, double, int) override
    {
        open_ = true;
        return {};
    }
    void close() override
    {
        stop();
        open_ = false;
    }
    bool isOpen() override { return open_; }
    void start(juce::AudioIODeviceCallback* callback) override
    {
        stop();
        ++starts_;
        callback_ = callback;
        callback_->audioDeviceAboutToStart(this);
        running_.store(true);
        thread_ = std::thread([this] {
            std::vector<float> in(256, 0.0f), outL(256, 0.0f), outR(256, 0.0f);
            const float* inPtr[2] = {in.data(), in.data()};
            float* outPtr[2] = {outL.data(), outR.data()};
            juce::AudioIODeviceCallbackContext context{};
            while (running_.load()) {
                callback_->audioDeviceIOCallbackWithContext(inPtr, 2, outPtr, 2, 256, context);
                Sleep(5);
            }
        });
    }
    void stop() override
    {
        if (running_.exchange(false)) {
            thread_.join();
            if (callback_ != nullptr)
                callback_->audioDeviceStopped();
        }
        callback_ = nullptr;
    }
    // 機材の側からの開き直しの頼み（JUCE は止めて、同じ相手でもう一度動かす）
    void restart()
    {
        auto* callback = callback_;
        stop();
        if (callback != nullptr)
            start(callback);
    }
    bool isPlaying() override { return running_.load(); }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 256; }
    double getCurrentSampleRate() override { return rate_; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return 3; }
    juce::BigInteger getActiveInputChannels() const override { return 3; }
    int getOutputLatencyInSamples() override { return 303211; }   // Realtek ASIO が 0.27 で返した値
    int getInputLatencyInSamples() override { return 303211; }

private:
    double& rate_;
    int& starts_;
    juce::AudioIODeviceCallback* callback_ = nullptr;
    std::atomic<bool> running_{false};
    std::thread thread_;
    bool open_ = false;
};

// 0 Hz を返す機材で落ちない・最初の機材の選び方・ASIO を開く途中の印（仕様書 2.21）
void unusableRate()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-zero-rate");
    const auto reason = ja("この ASIO はサンプルレートを返しません。別の機材を選んでください");
    {
        folder.deleteRecursively();
        folder.createDirectory();
        double rate = 0.0;
        int starts = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new ZeroRateDevice(rate, starts); };
        core.startUp(false);
        check(starts == 0, "開いたときに 0 Hz を返す機材は動かさない", std::to_string(starts));
        run(3000);
        check(core.topInfo().problem == reason, "別の機材を選ぶように出す", core.topInfo().problem.toStdString());
        check(!core.health().deviceOpen, "機材は閉じている");
        check(starts == 0, "自動では試し直さない", std::to_string(starts));
        check(folder.getChildFile("app.log").loadFileAsString().contains("device returned an unusable format"), "記録に書く");
        core.shutDown();
    }
    {
        folder.deleteRecursively();
        folder.createDirectory();
        double rate = 48000.0;
        int starts = 0;
        ZeroRateDevice* device = nullptr;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return device = new ZeroRateDevice(rate, starts); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：48 kHz なら音が流れる");
        check(core.latencyInfoForTest().li == 0 && core.latencyInfoForTest().lo == 0, "1 秒を超える遅延の報告は 0 に読む",
              std::to_string(core.latencyInfoForTest().li) + " " + std::to_string(core.latencyInfoForTest().lo));
        rate = 0.0;
        device->restart();   // 機材の側から 0 Hz で開き直された（動いていた USB の機材を抜いた）
        check(waitFor([&] { return !core.health().deviceOpen; }, 3000), "動いている間に 0 Hz になったら閉じる");
        // 一度動いた機材なら抜けたとみなす（最終チェック 1 回目の C4・仕様書 2.148）
        check(core.topInfo().problem == ja("機材が見つかりません"), "動いていた機材なら「サンプルレートを返しません」ではなく「機材が見つかりません」と出す", core.topInfo().problem.toStdString());
        const int startsWhileLost = starts;
        run(2600);   // 抜けたままの間も 2 秒おきに試し直す。開けても 0 Hz なら動かさずに閉じる
        check(starts == startsWhileLost && !core.health().deviceOpen && core.topInfo().problem == ja("機材が見つかりません"), "抜けたままの間は動かさず、知らせもそのまま",
              std::to_string(starts) + " " + core.topInfo().problem.toStdString());
        rate = 48000.0;      // 挿し直した。ドライバーがまたレートを返す
        check(waitFor([&] { return core.health().deviceOpen && core.health().blocks > 20; }, 6000), "挿し直すと 2 秒おきの試し直しで開く（仕様書 3.1 の表）", std::to_string(starts));
        check(core.topInfo().problem != ja("機材が見つかりません") && core.topInfo().problem != reason, "開き直した後は機材の知らせを消す", core.topInfo().problem.toStdString());
        check(true, "落ちない");
        core.shutDown();
    }
    {
        // 「ASIO を開かずに開く」（前回 ASIO を開く途中で落ちたとき）
        folder.deleteRecursively();
        folder.createDirectory();
        double rate = 48000.0;
        int starts = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new ZeroRateDevice(rate, starts); };
        core.disableAsio();
        core.startUp(false);
        run(3000);
        check(starts == 0, "ASIO を開かずに開くと、自動でも開かない", std::to_string(starts));
        core.selectDriver(juce::String());
        check(starts == 1, "機材を選ぶと開く", std::to_string(starts));
        core.shutDown();
    }

    check(AppCore::preferredDriver({"ASIO Fireface USB", "MOTU Gen 5", "Realtek ASIO"}) == "ASIO Fireface USB", "最初の機材：先頭が機材のドライバーならそれ");
    check(AppCore::preferredDriver({"ASIO4ALL v2", "Realtek ASIO", "ROLAND Rubix"}) == "ROLAND Rubix", "最初の機材：汎用のドライバーを後回しにする");
    check(AppCore::preferredDriver({"FlexASIO", "Voicemeeter Virtual ASIO", "Yamaha Steinberg USB ASIO"}) == "Yamaha Steinberg USB ASIO", "最初の機材：仮想のドライバーも後回し");
    check(AppCore::preferredDriver({"Realtek ASIO"}) == "Realtek ASIO", "最初の機材：汎用しかなければそれ");
    check(AppCore::preferredDriver({}).isEmpty(), "最初の機材：何もなければ空");
    check(!AppCore::usableFormat(0.0, 1024) && !AppCore::usableFormat(std::nan(""), 256) && !AppCore::usableFormat(48000.0, 0) && AppCore::usableFormat(44100.0, 64), "使えるレートとバッファの見分け");

    {
        folder.deleteRecursively();
        folder.createDirectory();
        CrashMarker writer(folder);
        writer.markRunning();
        writer.markOpeningAsio("Realtek ASIO");
        auto last = CrashMarker(folder).inspectLastRun();
        check(last.wasUnclean && last.openingAsio == "Realtek ASIO" && last.loadingPlugin.isEmpty(), "ASIO を開く途中で終わったことが次の起動で分かる", last.openingAsio.toStdString());
        writer.markLoading("Example VST");
        last = CrashMarker(folder).inspectLastRun();
        check(last.loadingPlugin == "Example VST" && last.openingAsio == "Realtek ASIO", "VST の印とは別に残る（案内は VST を優先する）");
        writer.clearOpeningAsio();
        writer.clearLoading();
        last = CrashMarker(folder).inspectLastRun();
        check(last.openingAsio.isEmpty(), "動き出して落ち着いたら消える");
        writer.markOpeningAsio("Realtek ASIO");
        writer.markCleanExit();
        last = CrashMarker(folder).inspectLastRun();
        check(!last.wasUnclean && last.openingAsio.isEmpty(), "正常に閉じたら残らない");
    }
    folder.deleteRecursively();
}

// 微調整はどちらの流し方でも効き、範囲は ±300 ms（仕様書 2.22）
void trimRange()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-trim");
    folder.deleteRecursively();
    folder.createDirectory();
    {
        double rate = 48000.0;
        int starts = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new ZeroRateDevice(rate, starts); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        check(core.topInfo().format == ja("48 kHz・256 サンプル"), "上の帯に今のサンプルレートとバッファを出す（2.23）", core.topInfo().format.toStdString());
        if (core.okeDirect())
            core.setOkeDirect(false);
        run(300);
        // A は D − W（正なら PC の音を遅らせ、負なら声を遅らせる）。ヘッドホンを選んでいないので 6.7 の式で揃えていて、
        // A が負なら微調整は W の側に出る（仕様書 2.129）。どちらの式でも A が微調整の分だけ動くのを見る
        const auto aOf = [&] { const auto i = core.latencyInfoForTest(); return i.d - i.w; };
        const int before = aOf();
        core.setDirectTrimMs(50.0);
        check(waitFor([&] { return std::abs(aOf() - (before + 2400)) <= 48; }, 3000), "別の再生先から取るときも微調整が効く",
              std::to_string(before) + " -> " + std::to_string(aOf()));
        core.setDirectTrimMs(500.0);
        check(core.directTrimMs() == 300.0, "微調整は +300 ms まで", std::to_string(core.directTrimMs()));
        core.setDirectTrimMs(-500.0);
        check(core.directTrimMs() == -300.0, "微調整は −300 ms まで", std::to_string(core.directTrimMs()));
        check(core.details().size() > 0, "詳しい情報が出せる");
        bool shown = false;
        for (const auto& line : core.details())
            shown = shown || line.label == ja("微調整");
        check(shown, "微調整はどちらの流し方でも詳しい情報に出る");
        // 音切れの数え方（仕様書 2.85）の行
        juce::StringArray labels;
        juce::String driverLine;
        for (const auto& line : core.details()) {
            labels.add(line.label);
            if (line.label == ja("音切れ：ドライバーの知らせ"))
                driverLine = line.value;
        }
        check(labels.contains(ja("音切れ：追いつけなかった")) && labels.contains(ja("音切れ：ドライバーの知らせ")) && labels.contains(ja("処理が長かった回")) && !labels.contains(ja("音切れ：間に合わなかった")),
              "詳しい情報に音切れの 3 つの行が出る", labels.joinIntoString(" / ").toStdString());
        check(driverLine.endsWith(ja(" 回")) || driverLine == ja("知らせない機材です"), "ドライバーの知らせは回数か「知らせない機材です」", driverLine.toStdString());
        core.setDirectTrimMs(0.0);
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 機材が開き直しを頼んだとき（JUCE の ASIO は音切れの数を 0 に戻さない）に、前の音切れをもう一度数えない（v0.34 の検査 1 回目）
void driverXrunsAfterReopen()
{
    std::puts("開き直しでドライバーの音切れを数え直さない（v0.34 の検査 1 回目）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-xruns");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    driver.xruns.store(0);
    {
        RateDevice* made = nullptr;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] {
            made = new RateDevice(driver);
            return made;
        };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        const auto driverLine = [&] {
            for (const auto& line : core.details())
                if (line.label == ja("音切れ：ドライバーの知らせ"))
                    return line.value;
            return juce::String();
        };
        driver.xruns.store(2);
        check(waitFor([&] { return driverLine() == ja("2 回"); }, 3000), "ドライバーの知らせを数える", driverLine().toStdString());
        if (made != nullptr)
            made->changeOnDevice(48000.0);
        run(2500);
        check(core.health().blocks > 20 && driverLine() == ja("2 回"), "開き直しても前の知らせをもう一度数えない", driverLine().toStdString());
        driver.xruns.store(3);
        check(waitFor([&] { return driverLine() == ja("3 回"); }, 3000), "開き直した後の知らせは数える", driverLine().toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 確認用の起動（--data）でマイクの橋を許さないときは、作った直後から共有メモリを開かない（v0.34 の検査 2 回目・3 回目）
void micRelayNotAllowed()
{
    std::puts("確認用の起動はマイクの橋へ書かない（v0.34 の検査 3 回目）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-mic-off");
    folder.deleteRecursively();
    folder.createDirectory();
    writeTextFile(folder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS driver=\"\" micActive=\"1\" micEndpoint=\"{0.0.1.00000000}.{test-mic-off}\"/>");
    {
        AppCore core(folder, false, false);
        check(!core.micWriterForTest().isOpen(), "作った直後に共有メモリを開かない");
        core.disableAsio();
        core.startUp(false);
        run(1500);
        check(!core.micWriterForTest().isOpen(), "起動した後も開かない");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 初回の小窓の印と、機材の遅延の測定（仕様書 2.95）。ヘッドホンの出力を声の入力へ戻す機材で本当に測って、日付と今の状態が残るか
void setupAndMeasure()
{
    std::puts("初回の小窓の印と機材の遅延の測定（仕様書 2.95）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-setup");
    folder.deleteRecursively();
    folder.createDirectory();
    // 前の版の設定（setupVersion がない）
    writeTextFile(folder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS driver=\"Rate\" okeDirect=\"0\"/>");
    FakeDriver driver;
    juce::String measuredStatus;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        check(core.needsSetup(), "前のバージョンの設定でも初回の小窓を出す");
        // ヘッドホンは出力の 3・4、声は入力の 1（モノ）
        const auto phones = core.headphoneMenu();
        int phonesAt = -1;
        for (int i = 0; i < phones.items.size(); ++i)
            if (phones.items[i].contains("Out 3"))
                phonesAt = i;
        const auto voices = core.voiceInputs(0);
        int voiceAt = -1;
        for (int i = 0; i < voices.items.size() && voiceAt < 0; ++i)
            if (voices.items[i].startsWith("In 1"))
                voiceAt = i;
        check(phonesAt >= 0 && voiceAt >= 0, "試験の前提：ヘッドホンと声の入力を選べる", phones.items.joinIntoString(" / ").toStdString() + " | " + voices.items.joinIntoString(" / ").toStdString());
        // ヘッドホンを選ぶ前は測らない。前はテスト音がどこにも出ずに「届きませんでした」を繰り返した（2.95 の検査）
        if (core.okeDirect())
            core.setOkeDirect(false);
        check(core.measureBlockedReason() == ja("ヘッドホンの出力を選んでから測ってください"), "ヘッドホンを選ぶ前は測れない理由を出す", core.measureBlockedReason().toStdString());
        core.startMeasure();
        check(!core.isMeasuring() && core.measureResult().startsWith(ja("ヘッドホンの出力を選んでから")) && !core.lastMeasureOk(), "押しても測らずに理由を出す", core.measureResult().toStdString());
        if (phonesAt >= 0)
            core.selectHeadphoneOutput(phonesAt);
        if (voiceAt >= 0)
            core.selectVoiceInput(0, voiceAt);
        if (core.okeDirect())
            core.setOkeDirect(false);
        run(500);
        check(core.measureStatus() == ja("まだ測っていません（機材の報告で揃えています）"), "測る前は「まだ測っていません」", core.measureStatus().toStdString());
        check(core.measureBlockedReason().isEmpty(), "ヘッドホンを選べば測れる", core.measureBlockedReason().toStdString());
        // 測る
        driver.loopPhones.store(true);
        core.startMeasure();
        check(core.isMeasuring(), "試験の前提：測り始める", core.measureResult().toStdString());
        check(waitFor([&] { return !core.isMeasuring(); }, 20000), "測り終える");
        driver.loopPhones.store(false);
        check(core.lastMeasureOk() && core.measureResult().startsWith(ja("往復")), "ヘッドホンの音が入力へ届けば測れる", core.measureResult().toStdString());
        const auto today = juce::Time::getCurrentTime();
        const auto expected = ja("測った値で揃えています（") + juce::String(today.getMonth() + 1) + "/" + juce::String(today.getDayOfMonth()) + ja("）");
        measuredStatus = core.measureStatus();
        check(measuredStatus == expected, "測ると「測った値で揃えています（月/日）」", measuredStatus.toStdString());
        // 届かないとき
        core.startMeasure();
        check(waitFor([&] { return !core.isMeasuring(); }, 20000), "試験の前提：2 回目を測り終える");
        check(!core.lastMeasureOk() && core.measureResult().contains(ja("もっとマイクに近づけて")), "届かなければ近づける案内を出して何も変えない", core.measureResult().toStdString());
        check(core.measureStatus() == expected, "届かなくても前に測った値はそのまま");
        // 最後の【OK】で見たと残す
        core.markSetupSeen();
        check(!core.needsSetup(), "【OK】の後は出さない");
        core.shutDown();
    }
    const auto saved = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
    check(saved != nullptr && saved->getStringAttribute("setupVersion") == "1.00", "見たバージョンを設定に残す", saved != nullptr ? saved->getStringAttribute("setupVersion").toStdString() : std::string());
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる（2 回目）");
        run(500);
        check(!core.needsSetup(), "次の起動では初回の小窓を出さない");
        check(core.measureStatus() == measuredStatus, "測った日も次の起動に残る", core.measureStatus().toStdString());
        core.shutDown();
    }
    // 前の版の 0.33 で見ていても、0.34 では出す
    if (auto xml = juce::XmlDocument::parse(folder.getChildFile("settings.xml"))) {
        xml->setAttribute("setupVersion", "0.33");
        writeTextFile(folder.getChildFile("settings.xml"), xml->toString());
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(core.needsSetup(), "0.33 で見た印なら 0.34 でもう一度出す");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 計算の段でやめてすぐ測り直しても、画面のスレッドが前の計算を待たない（最終チェック 1 回目の B3・仕様書 2.148）。
// 前の計算が動いている間は「前の測定の計算が終わるまでお待ちください」と出して、次の測定を始めない。
// 192 kHz の計算は 10 秒を超えるので、全体で 30 秒ほどかかる。ミキサーを閉じてから流す
void measureCancelRestart()
{
    std::puts("計算の段でやめてすぐ測り直す（最終チェック 1 回目の B3）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-measure-restart");
    folder.deleteRecursively();
    folder.createDirectory();
    writeTextFile(folder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS driver=\"Rate\" okeDirect=\"0\"/>");
    FakeDriver driver;
    driver.rate = 192000.0;   // 前の計算が 10 秒以上かかるレート
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        // ヘッドホンは出力の 3・4、声は入力の 1（setupAndMeasure と同じ）
        const auto phones = core.headphoneMenu();
        int phonesAt = -1;
        for (int i = 0; i < phones.items.size(); ++i)
            if (phones.items[i].contains("Out 3"))
                phonesAt = i;
        if (phonesAt >= 0)
            core.selectHeadphoneOutput(phonesAt);
        const auto voices = core.voiceInputs(0);
        int voiceAt = -1;
        for (int i = 0; i < voices.items.size() && voiceAt < 0; ++i)
            if (voices.items[i].startsWith("In 1"))
                voiceAt = i;
        if (voiceAt >= 0)
            core.selectVoiceInput(0, voiceAt);
        if (core.okeDirect())
            core.setOkeDirect(false);
        run(500);
        check(core.measureBlockedReason().isEmpty(), "試験の前提：測れる", core.measureBlockedReason().toStdString());
        driver.loopPhones.store(true);
        core.startMeasure();
        // 録り終えると経路を戻して計算の段に入る（測っている間だけ params.measuring が立つ）
        check(waitFor([&] { return core.isMeasuring() && !core.engineForTest().params.measuring.load(); }, 10000), "試験の前提：計算の段に入る");
        core.cancelMeasure();
        core.startMeasure();
        check(!core.isMeasuring() && core.measureResult().startsWith(ja("前の測定の計算が終わるまでお待ちください")), "前の計算の間は次の測定を始めずに「お待ちください」を出す",
              core.measureResult().toStdString());
        double longest = 0.0;
        const double until = juce::Time::getMillisecondCounterHiRes() + 60000.0;
        while (core.isMeasuring() && juce::Time::getMillisecondCounterHiRes() < until) {
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            run(50);
            longest = std::max(longest, juce::Time::getMillisecondCounterHiRes() - t0);
        }
        driver.loopPhones.store(false);
        check(longest < 1000.0, "前の計算を待って画面が止まらない（1 回の戻りが 1 秒未満）", std::to_string(longest) + " ms");
        // ASan の版では 192 kHz の計算が 60 秒を超えた（関門の 3 回目）。待ちは 10 分まで延ばし、待った時間を出す
        const double waitFrom = juce::Time::getMillisecondCounterHiRes();
        const bool freed = waitFor([&] { return core.measureBlockedReason().isEmpty(); }, 600000);
        check(freed, "前の計算が終われば、また測れる",
              core.measureBlockedReason().toStdString() + " " + std::to_string(static_cast<int>((juce::Time::getMillisecondCounterHiRes() - waitFrom) / 1000.0)) + " 秒待った");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// Windows のマイクとして送る（仕様書 8.5）。つなぐ係・録音デバイス・その状態は差し替えて、本体の流れと書く側を確かめる
void micRelay()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-mic");
    folder.deleteRecursively();
    folder.createDirectory();
    std::map<juce::String, micendpoints::State> states{{"A", micendpoints::State::NotAttached}, {"B", micendpoints::State::NotAttached}};
    std::map<juce::String, int> rates{{"A", 48000}, {"B", 16000}};
    juce::StringArray calls;
    int nextCode = micrelay::kOk;
    const auto hook = [&](AppCore& core) {
        core.micListForTest = [&] { return std::vector<MicEndpoint>{{"A", "Analog (1+2)", rates["A"]}, {"B", "Webcam", rates["B"]}}; };
        core.micStateForTest = [&](const juce::String& id) { return states.count(id) ? states[id] : micendpoints::State::Missing; };
        core.micRateForTest = [&](const juce::String& id) { return rates.count(id) ? rates[id] : 0; };
        core.runMicHelperForTest = [&](const juce::String& args) {
            calls.add(args);
            // 本物の係と同じく、付けたら状態が変わる。Windows の音を戻せなかった（6）ときも値は書けている
            if (nextCode == micrelay::kOk || nextCode == micrelay::kAudioRestartFailed) {
                juce::StringArray words;
                words.addTokens(args, " ", "\"");
                if (words[0] == "attach" || words[0] == "repair")
                    states[words[1].unquoted()] = micendpoints::State::Attached;
                if (words[0] == "switch") {
                    states[words[1].unquoted()] = micendpoints::State::NotAttached;
                    states[words[2].unquoted()] = micendpoints::State::Attached;
                }
                if (words[0] == "detach")
                    states[words[1].unquoted()] = micendpoints::State::NotAttached;
            }
            return nextCode;
        };
    };
    const auto connect = [&](AppCore& core, int index) {
        core.micOutputs();
        juce::String result = "(not called)";
        core.connectMic(index, [&](juce::String e) { result = e; });
        waitFor([&] { return result != "(not called)"; }, 3000);
        return result;
    };
    const auto written = [](AppCore& core) {
        const auto* s = core.micWriterForTest().sharedForTest();
        return s != nullptr ? s->writePos.load() : 0ull;
    };
    // 係が Windows の音を戻せなかった（6）ときの知らせ（最終チェック 1 回目の E3）
    const auto restartNotice = ja("Windows の音を入れ直せませんでした。PC の音が出ないときは PC を再起動してください");
    {
        double rate = 48000.0;
        int starts = 0;
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new ZeroRateDevice(rate, starts); };
        hook(core);
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");

        auto choice = core.micOutputs();
        check(choice.names.size() == 2 && choice.rates[1] == 16000 && choice.attached < 0, "録音デバイスとレートを並べる");
        check(connect(core, 0).isEmpty() && calls.size() == 1 && calls[0] == "attach \"A\"", "付いていなければ係で付ける", calls.joinIntoString(" / ").toStdString());
        check(core.extraOutputName().startsWith(ja("マイク：Analog (1+2)")), "箱に「マイク：名前」と出す", core.extraOutputName().toStdString());
        const auto* shared = core.micWriterForTest().sharedForTest();
        check(shared != nullptr && shared->magic == micrelay::kMagic && shared->sampleRate == 48000, "共有メモリを作って、録音デバイスのレートを書く");
        const auto before = written(core);
        run(500);
        const auto after = written(core);
        check(after > before + 18000 && after < before + 30000 && shared->active.load() == 1, "48 kHz なら 0.5 秒で約 24000 フレーム書く", std::to_string(after - before));
        check(core.extraOutputProblem().isEmpty(), "付いていれば箱に問題を出さない", core.extraOutputProblem().toStdString());

        // 別の録音デバイスへ。1 回の許可で外して付ける
        check(connect(core, 1).isEmpty() && calls.size() == 2 && calls[1] == "switch \"A\" \"B\"", "別の録音デバイスへは switch で 1 回", calls.joinIntoString(" / ").toStdString());
        check(shared->sampleRate == 16000, "16 kHz の録音デバイスには 16 kHz で書く");
        const auto b2 = written(core);
        run(600);
        const auto a2 = written(core);
        check(a2 > b2 + 6000 && a2 < b2 + 13000, "16 kHz なら 0.6 秒で約 9600 フレーム", std::to_string(a2 - b2));

        // 別の出力を「なし」にしても外さない。書くのを止めるだけ（仕様書 8.5）
        core.extraOutputs();
        core.selectExtraOutput(0);
        run(200);
        const auto b3 = written(core);
        run(300);
        check(written(core) == b3 && shared->active.load() == 0, "「なし」にすると書くのを止める");
        check(core.micOutputs().attached == 1 && calls.size() == 2, "部品は付けたまま（係を呼ばない）");
        check(connect(core, 1).isEmpty() && calls.size() == 2, "付いている録音デバイスを選び直すときは許可が要らない", std::to_string(calls.size()));

        // Windows が拡張機能を切った
        states["B"] = micendpoints::State::Disabled;
        run(10500);
        check(core.extraOutputProblem() == ja("つながっていません"), "外れたら箱に出す", core.extraOutputProblem().toStdString());
        check(core.micOutputs().broken, "メニューに「つなぎ直す」を出す印");
        juce::String repaired = "(not called)";
        core.repairMic([&](juce::String e) { repaired = e; });
        waitFor([&] { return repaired != "(not called)"; }, 3000);
        check(repaired.isEmpty() && calls[calls.size() - 1] == "repair \"B\"" && core.extraOutputProblem().isEmpty(), "つなぎ直すと戻る", calls.joinIntoString(" / ").toStdString());

        // 許可されなかった
        nextCode = micrelay::kCancelled;
        check(connect(core, 0) == ja("許可されなかったので、何も変えていません"), "許可されなければ何も変えない");
        check(core.micOutputs().attached == 1, "そのときも元のまま");
        check(core.takeMicNotice().isEmpty(), "できなかったときは済んだ後の知らせを残さない");

        // Windows の音を戻せなかった（6）。値は書けているので済んだ扱いのまま、知らせは出す（最終チェック 1 回目の E3）
        nextCode = micrelay::kAudioRestartFailed;
        juce::String restart = "(not called)";
        core.repairMic([&](juce::String e) { restart = e; });
        waitFor([&] { return restart != "(not called)"; }, 3000);
        check(restart.isEmpty() && core.micOutputs().attached == 1, "Windows の音を戻せなくても、つなぎ直しは済んだ扱い", restart.toStdString());
        const auto repairNotice = core.takeMicNotice();
        check(repairNotice == restartNotice && core.takeMicNotice().isEmpty(), "つなぎ直しで Windows の音を戻せなかったら 1 回だけ知らせる", repairNotice.toStdString());
        check(connect(core, 0).isEmpty() && core.micOutputs().attached == 0 && core.takeMicNotice() == restartNotice, "別の録音デバイスへ替えるときも、戻せなければ知らせる",
              calls.joinIntoString(" / ").toStdString());
        nextCode = micrelay::kOk;
        check(connect(core, 1).isEmpty() && core.micOutputs().attached == 1 && core.takeMicNotice().isEmpty(), "戻せたときは知らせない");
        core.shutDown();
    }
    {
        // 次の起動では、許可なしでそのまま送る
        double rate = 48000.0;
        int starts = 0;
        const int callsBefore = calls.size();
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new ZeroRateDevice(rate, starts); };
        hook(core);
        core.startUp(false);
        waitFor([&] { return core.health().blocks > 20; }, 3000);
        const auto b = written(core);
        run(400);
        check(written(core) > b + 3000 && calls.size() == callsBefore, "次の起動でも許可なしで送り続ける");

        juce::String detached = "(not called)";
        core.detachMic([&](juce::String e) { detached = e; });
        waitFor([&] { return detached != "(not called)"; }, 3000);
        check(detached.isEmpty() && calls[calls.size() - 1] == "detach \"B\"" && core.micOutputs().attached < 0, "外す", calls.joinIntoString(" / ").toStdString());
        check(core.extraOutputName().isEmpty() && core.micWriterForTest().sharedForTest()->active.load() == 0, "外すと別の出力は「なし」に戻る");
        check(core.takeMicNotice().isEmpty(), "戻せたときは外しても知らせない");

        // 外すときも、Windows の音を戻せなければ知らせる（最終チェック 1 回目の E3）
        check(connect(core, 1).isEmpty() && core.micOutputs().attached == 1, "試験の前提：もう一度付ける");
        nextCode = micrelay::kAudioRestartFailed;
        juce::String detachedFailed = "(not called)";
        core.detachMic([&](juce::String e) { detachedFailed = e; });
        waitFor([&] { return detachedFailed != "(not called)"; }, 3000);
        nextCode = micrelay::kOk;
        check(detachedFailed.isEmpty() && core.micOutputs().attached < 0 && core.takeMicNotice() == restartNotice, "外すときも、Windows の音を戻せなければ知らせる（外した扱いのまま）",
              detachedFailed.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();

    // レートの変換：48 kHz から 16 kHz。帯域の中は残して、上は折り返さない
    const auto convert = [](double hz, double inRate, double outRate) {
        FixedResampler r;
        r.prepare(inRate, outRate, 512);
        std::vector<float> in(512), out;
        double phase = 0.0;
        for (int b = 0; b < 200; ++b) {
            for (auto& v : in) {
                v = static_cast<float>(0.5 * std::sin(phase));
                phase += 2.0 * juce::MathConstants<double>::pi * hz / inRate;
            }
            r.process(in.data(), in.data(), 512, [&](float l, float) { out.push_back(l); });
        }
        double peak = 0.0;
        for (size_t i = out.size() / 2; i < out.size(); ++i)
            peak = std::max(peak, std::abs(static_cast<double>(out[i])));
        return std::make_pair(static_cast<double>(out.size()), peak);
    };
    const auto [count1k, peak1k] = convert(1000.0, 48000.0, 16000.0);
    check(std::abs(count1k - 200.0 * 512.0 / 3.0) < 64.0, "48→16 kHz：出る数は 3 分の 1", std::to_string(count1k));
    check(std::abs(peak1k - 0.5) < 0.01, "48→16 kHz：1 kHz はそのまま残る", std::to_string(peak1k));
    const auto [count12k, peak12k] = convert(12000.0, 48000.0, 16000.0);
    check(peak12k < 0.005, "48→16 kHz：12 kHz は折り返さずに消える（−40 dB より下）", std::to_string(peak12k));
    const auto [count441, peak441] = convert(1000.0, 44100.0, 48000.0);
    check(std::abs(peak441 - 0.5) < 0.01 && std::abs(count441 - 200.0 * 512.0 * 48000.0 / 44100.0) < 64.0, "44.1→48 kHz も変換できる", std::to_string(peak441));
}

// test_app --try-driver "<ASIO の名前>" [秒]
// 本物の本体の部品で、その ASIO だけを開いて、画面のスレッドが止まらないかを測る。ほかの ASIO には触らない。
// 受け取った人の「押すと固まる」報告を、こちらの PC の同じドライバーで確かめるため
int tryDriver(const juce::String& driver, int seconds)
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-try-driver");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto noVst = folder.getChildFile("novst");
    noVst.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("driver", driver);
    settings.setAttribute("rate", 48000.0);
    settings.setAttribute("vst2FoldersAdded", 1);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", noVst.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());

    const auto timed = [](const char* what, const std::function<void()>& body) {
        const double started = juce::Time::getMillisecondCounterHiRes();
        body();
        std::printf("  %-28s %8.1f ms\n", what, juce::Time::getMillisecondCounterHiRes() - started);
        std::fflush(stdout);
    };
    {
        AppCore core(folder, false);
        timed("startUp", [&] { core.startUp(false); });
        std::printf("  problem: %s\n", core.topInfo().problem.toRawUTF8());
        double longest = 0.0;
        int slow = 0;
        const double end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
        while (juce::Time::getMillisecondCounterHiRes() < end) {
            const double started = juce::Time::getMillisecondCounterHiRes();
            run(20);
            const double spent = juce::Time::getMillisecondCounterHiRes() - started;
            longest = std::max(longest, spent);
            if (spent > 250.0) {
                ++slow;
                std::printf("  screen thread busy %.0f ms\n", spent);
                std::fflush(stdout);
            }
        }
        std::printf("  longest step %.0f ms, slow steps %d in %d s\n", longest, slow, seconds);
        timed("drivers()", [&] { core.drivers(); });
        timed("sampleRates()", [&] { core.sampleRates(); });
        timed("headphoneOutputs()", [&] { core.headphoneOutputs(); });
        std::printf("  problem: %s\n", core.topInfo().problem.toRawUTF8());
        timed("shutDown", [&] { core.shutDown(); });
    }
    std::printf("--- app.log\n%s\n", folder.getChildFile("app.log").loadFileAsString().toRawUTF8());
    return 0;
}

} // namespace

// v0.33 の 2.76：mp3 を Windows の読み手で先に読む。試験の mp3 は ffmpeg で作って tests/ui/data/mp3 に置いた
void v033Mp3Core()
{
    std::puts("短い mp3 や低いレートの mp3（仕様書 2.76）");
    const auto data = juce::File(juce::String::fromUTF8(__FILE__)).getParentDirectory().getChildFile("data").getChildFile("mp3");
    struct Case {
        const char* name;
        double rate;
        int frames;          // 本当の音の長さ
        bool juceFails;      // JUCE の読み手だけでは最後まで読めない形
    };
    const Case cases[] = {
        {"short-22050-cbr.mp3", 22050.0, 2205, true},    // 24 kHz 以下（MPEG-2）
        {"vbr-44100-no-toc.mp3", 44100.0, 13230, true},  // 目次のない可変ビットレート
        {"se-22050-mono.mp3", 22050.0, 3308, true},      // 短いモノの効果音
        {"short-48000-cbr.mp3", 48000.0, 2400, false},   // 前から読めた形
    };
    juce::AudioFormatManager formats;
    BgmReader::registerFormats(formats);
    juce::MP3AudioFormat juceMp3;
    for (const auto& c : cases) {
        const auto file = data.getChildFile(c.name);
        check(file.existsAsFile(), (juce::String::fromUTF8("試験の前提：") + c.name + " がある").toStdString());
        if (!file.existsAsFile())
            continue;
        {
            std::unique_ptr<juce::AudioFormatReader> j(juceMp3.createReaderFor(new juce::FileInputStream(file), true));
            bool juceOk = j != nullptr;
            if (j != nullptr) {
                juce::AudioBuffer<float> all(2, static_cast<int>(j->lengthInSamples));
                juceOk = j->read(&all, 0, static_cast<int>(j->lengthInSamples), 0, true, true);
            }
            check(juceOk == !c.juceFails, (juce::String::fromUTF8("試験の前提：") + c.name + (c.juceFails ? " は JUCE だけでは最後まで読めない" : " は JUCE でも読める")).toStdString());
        }
        std::unique_ptr<juce::AudioFormatReader> r(formats.createReaderFor(file));
        check(r != nullptr && r->getFormatName() == "Media Foundation", (juce::String(c.name) + " を Windows の読み手で開く").toStdString(), r != nullptr ? r->getFormatName().toStdString() : std::string("開けない"));
        if (r == nullptr)
            continue;
        juce::AudioBuffer<float> all(2, static_cast<int>(r->lengthInSamples));
        const bool read = r->read(&all, 0, static_cast<int>(r->lengthInSamples), 0, true, true);
        // 本当の長さにエンコーダーの遅れと最後の枠の余り（と目次の枠）が足される
        check(read && r->sampleRate == c.rate && r->lengthInSamples >= c.frames && r->lengthInSamples <= c.frames + 3500,
              (juce::String(c.name) + " を最後まで読めて、長さが本当の長さに近い").toStdString(), std::to_string(r->lengthInSamples) + " / " + std::to_string(c.frames));
        check(all.getMagnitude(0, static_cast<int>(r->lengthInSamples)) > 0.01f, (juce::String(c.name) + " の音が入っている").toStdString());
        // 長さより後ろに音が残っていない（ポン出しと BGM は長さまでしか読まないので、残っていれば終わりが切れる）
        {
            std::unique_ptr<juce::AudioFormatReader> again(formats.createReaderFor(file));
            const int longer = static_cast<int>(again->lengthInSamples) + 4096;
            juce::AudioBuffer<float> past(2, longer);
            again->read(&past, 0, longer, 0, true, true);
            // 読み終えた後の長さ（本当の終わりに合わせて縮んだり延びたりする）より後ろ
            const int from = static_cast<int>(juce::jmin<juce::int64>(again->lengthInSamples, longer));
            const float after = from < longer ? past.getMagnitude(from, longer - from) : 0.0f;
            check(after < 1.0e-4f, (juce::String(c.name) + juce::String::fromUTF8(" の長さより後ろに音が残っていない（終わりを切らない）")).toStdString(), std::to_string(after));
        }
    }

    // 目次のない可変ビットレートの 5 秒の mp3。Windows の読み手も長さを短く見積もる（約 4.6 秒）。読みながら本当の長さまで延ばす
    {
        const auto file = data.getChildFile("vbr-44100-no-toc-5s.mp3");
        std::unique_ptr<juce::AudioFormatReader> r(formats.createReaderFor(file));
        check(r != nullptr && r->lengthInSamples < 220500, "試験の前提：開いたときの長さは本当より短い", r != nullptr ? std::to_string(r->lengthInSamples) : std::string());
        if (r != nullptr) {
            juce::AudioBuffer<float> part(2, 4096);
            juce::int64 at = 0;
            int lastLoud = -1;
            while (at < r->lengthInSamples && at < 44100 * 10) {
                const int want = static_cast<int>(juce::jmin<juce::int64>(4096, r->lengthInSamples - at));
                r->read(&part, 0, want, at, true, true);
                const int got = static_cast<int>(juce::jlimit<juce::int64>(0, want, r->lengthInSamples - at));
                for (int i = 0; i < got; ++i)
                    if (std::abs(part.getSample(0, i)) > 0.01f)
                        lastLoud = static_cast<int>(at) + i;
                if (got <= 0)
                    break;
                at += got;
            }
            check(r->lengthInSamples >= 220500 && r->lengthInSamples <= 220500 + 2400 && lastLoud > 220500 - 4410, "読みながら本当の長さ（5 秒）まで延びて、最後まで音がある",
                  std::to_string(r->lengthInSamples) + " " + std::to_string(lastLoud));
        }
        // ポン出しも最後まで読む（同じレートと、48 kHz へ変えるとき）
        for (const double rate : {44100.0, 48000.0}) {
            juce::String problem;
            const auto sound = PadBank::loadForTest(file.getFullPathName(), rate, problem);
            const auto want = static_cast<size_t>(5.0 * rate);
            check(sound != nullptr && problem.isEmpty() && sound->left.size() >= want && sound->left.size() <= want + static_cast<size_t>(rate * 0.06),
                  (juce::String::fromUTF8("効果音にしても 5 秒を最後まで読む（") + juce::String(rate, 0) + " Hz）").toStdString(),
                  sound != nullptr ? std::to_string(sound->left.size()) : problem.toStdString());
        }
        // 大きさの測りも最後まで読む
        {
            std::unique_ptr<juce::AudioFormatReader> m(formats.createReaderFor(file));
            const auto opened = m->lengthInSamples;
            const auto measured = measureLoudness(*m, m->lengthInSamples * 2);
            check(measured.ok && m->lengthInSamples > opened, "大きさの測りも見積もりの先まで読む", std::to_string(opened) + " → " + std::to_string(m->lengthInSamples));
        }
    }
    // m4a と aac の長さは 0.32 と同じ（入れ物の長さのまま。2 回目の検査 7）は、2.41 の試験（長さ・継ぎ目）がそのまま見る

    // 前から読めた mp3 は、読み手が替わっても大きさの測りが変わらない
    {
        const auto file = data.getChildFile("short-48000-cbr.mp3");
        std::unique_ptr<juce::AudioFormatReader> j(juceMp3.createReaderFor(new juce::FileInputStream(file), true));
        std::unique_ptr<juce::AudioFormatReader> m(formats.createReaderFor(file));
        if (j != nullptr && m != nullptr) {
            const auto a = measureLoudness(*j, j->lengthInSamples), b = measureLoudness(*m, m->lengthInSamples);
            check(a.ok && b.ok && std::abs(a.lufs - b.lufs) < 0.1 && std::abs(a.peak - b.peak) < 0.01, "読み手が替わっても大きさの測りが変わらない",
                  std::to_string(a.lufs) + " / " + std::to_string(b.lufs));
        }
    }

    // 大きさの覚え方（仕様書 2.76）。0.32 までの「測れなかった」は捨てて測り直す。読めなかったファイルは覚えない
    {
        const auto cacheFolder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-loudness-cache");
        cacheFolder.deleteRecursively();
        cacheFolder.createDirectory();
        const auto song = cacheFolder.getChildFile("song.mp3");
        data.getChildFile("short-22050-cbr.mp3").copyFileTo(song);
        const auto xmlFile = cacheFolder.getChildFile("loudness.xml");
        const auto entry = [&](const juce::String& root, bool ok) {
            return root + "<F path=\"" + song.getFullPathName() + "\" size=\"" + juce::String(song.getSize()) + "\" time=\"" + juce::String(song.getLastModificationTime().toMilliseconds()) +
                   "\" ok=\"" + (ok ? "1" : "0") + "\" lufs=\"-20.0\" peak=\"0.5\"/></UNLEASHING_LOUDNESS>";
        };
        writeTextFile(xmlFile, entry("<UNLEASHING_LOUDNESS>", false));
        check(!LoudnessCache(xmlFile).find(song).has_value(), "0.32 の「測れなかった」は捨てる");
        writeTextFile(xmlFile, entry("<UNLEASHING_LOUDNESS>", true));
        check(LoudnessCache(xmlFile).find(song).has_value(), "0.32 の測れた値はそのまま使う");
        writeTextFile(xmlFile, entry("<UNLEASHING_LOUDNESS version=\"2\">", false));
        check(LoudnessCache(xmlFile).find(song).has_value(), "0.33 の「測れなかった」（無音など）は覚えたまま");
        {
            LoudnessCache cache(xmlFile);
            LoudnessResult failed;
            failed.readFailed = true;
            cache.store(song, failed);
            check(cache.find(song).has_value(), "読めなかった結果も起動の間は覚える（測り直し続けない）");
        }
        check(!LoudnessCache(xmlFile).find(song).has_value(), "読めなかった結果は次の起動まで持ち越さない");
        cacheFolder.deleteRecursively();
    }

    // ポン出しと BGM で使える
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-mp3");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    AppCore core(folder, false);
    core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
    core.startUp(false);
    check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
    core.addSlot(SlotPad);
    core.addSlot(SlotJukebox);
    int pad = -1;
    for (const auto& s : core.sends())
        if (s.kind == SlotPad)
            pad = s.index;
    check(pad >= 0, "試験の前提：効果音のトラックを足せる");
    if (pad < 0)
        return;
    for (int i = 0; i < static_cast<int>(std::size(cases)); ++i)
        core.setPadFile(pad, i, data.getChildFile(cases[i].name).getFullPathName());
    check(waitFor([&] { return core.padsIdle(); }, 10000), "試験の前提：効果音を読み終わる");
    for (int i = 0; i < static_cast<int>(std::size(cases)); ++i)
        check(core.padView(pad, i).problem.isEmpty(), (juce::String::fromUTF8("効果音に ") + cases[i].name + " を入れられる").toStdString(), core.padView(pad, i).problem.toStdString());
    core.setSong(0, data.getChildFile("short-22050-cbr.mp3").getFullPathName());
    core.setSong(1, data.getChildFile("vbr-44100-no-toc.mp3").getFullPathName());
    check(waitFor([&] { return core.songView(0).path.isNotEmpty() && core.songView(1).path.isNotEmpty(); }, 3000), "試験の前提：曲が入る");
    run(300);
    check(core.songView(0).problem.isEmpty() && core.songView(1).problem.isEmpty(), "BGM にも入れられる", (core.songView(0).problem + " / " + core.songView(1).problem).toStdString());
    // 最後まで流して次の曲へ移る。前は最後で「読めない」にして飛ばしていた
    core.jumpToSong(0);
    check(waitFor([&] { return core.songNowPlaying() == 1; }, 4000), "BGM で最後まで流れて次の曲へ移る", std::to_string(core.songNowPlaying()));
    check(waitFor([&] { return core.songNowPlaying() == 0; }, 4000), "2 曲目も最後まで流れて 1 曲目へ戻る", std::to_string(core.songNowPlaying()));
    check(core.songView(0).problem.isEmpty() && core.songView(1).problem.isEmpty(), "流し終えても「読めない」にならない", (core.songView(0).problem + " / " + core.songView(1).problem).toStdString());
    // 長さを短く見積もられる 5 秒の曲も最後まで流す。前は途中（JUCE は約 1.6 秒・Windows の見積もりでは約 4.6 秒）で次の曲へ飛んだ
    // 測り方は PC が重くても狂わないようにする（最終チェックの関門で 4.77 秒と、次の曲の番号の読み損ねで落ちた）。
    // 時刻は ▶ の前に取る。後に取ると、試験のスレッドが待たされた分だけ短く出る。
    // 次の曲は 0.3 秒しかなく、待たされると番号を読み損ねたので 3 秒の曲にする。番号は待つときに見た値で確かめる
    core.setBgmTransport(BgmPlayer::Stopped);
    const auto nextSong = folder.getChildFile("next-3s.wav");
    {
        juce::WavAudioFormat wav;
        writeSound(wav, nextSong, 44100.0, 16, 44100 * 3, 2, [](int, int i) { return 0.2f * std::sin(static_cast<float>(i) * 0.05f); });
    }
    core.setSong(0, data.getChildFile("vbr-44100-no-toc-5s.mp3").getFullPathName());
    core.setSong(1, nextSong.getFullPathName());
    check(waitFor([&] { return core.songView(0).path.endsWith("vbr-44100-no-toc-5s.mp3") && core.songView(1).path == nextSong.getFullPathName(); }, 3000), "試験の前提：5 秒の曲が入る");
    // 大きさを測り終えてから流す。測っている間は流し始めが最大 3 秒遅れる（仕様書 2.65）
    check(waitFor([&] { return core.songView(0).hint.contains("LUFS"); }, 10000), "試験の前提：5 秒の曲の大きさを測り終える", core.songView(0).hint.toStdString());
    run(300);
    const double songStarted = PcCapture::qpcSeconds();
    core.jumpToSong(0);
    check(waitFor([&] { return core.songNowPlaying() == 0; }, 2000), "試験の前提：5 秒の曲が流れ始める");
    int seen = 0;
    waitFor([&] { seen = core.songNowPlaying(); return seen != 0; }, 8000);
    const double songSeconds = PcCapture::qpcSeconds() - songStarted;
    check(songSeconds > 4.8 && songSeconds < 5.8 && seen == 1, "5 秒の曲を最後まで流してから次の曲へ移る", std::to_string(songSeconds) + " / " + std::to_string(seen));
    core.setBgmTransport(BgmPlayer::Stopped);
    core.shutDown();
    folder.deleteRecursively();
}

// v0.33 の 2.73（ヘッドホンに Windows の再生デバイス）と 2.77（ヘッドホンの出力に「なし」）
void v033PhonesCore()
{
    std::puts("ヘッドホンの出力は「なし」と ASIO の組だけ（仕様書 2.77・2.80）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-phones");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    driver.inputValue[0].store(0.25f);   // 声
    const auto silentAsio = [&] {
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        run(300);
        float most = 0.0f;
        for (auto& peak : driver.outputPeak)
            most = std::max(most, peak.load());
        return most;
    };
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.engineForTest().params.monitorOn[VoicePre].store(true);
        core.refreshDeviceLists();
        const auto first = core.headphoneOutputs();
        check(first.items.size() >= 3 && first.items[0] == ja("なし") && first.selected < 0, "いちばん上に「なし」。最初は何も選んでいない", first.items.joinIntoString("|").toStdString());
        check(first.items.indexOf("Out 1 + Out 2") == 1, "その下に ASIO の出力の組", first.items.joinIntoString("|").toStdString());
        bool windows = false;
        for (const auto& e : PcCapture::listEndpoints())
            windows = windows || first.items.contains(e.name);
        check(!windows, "Windows の再生デバイスは並ばない（仕様書 2.80）", first.items.joinIntoString("|").toStdString());
        check(core.topInfo().problem == ja("ヘッドホンの出力を選んでください"), "最初は上の帯で案内する", core.topInfo().problem.toStdString());
        core.selectHeadphoneOutput(1);
        check(silentAsio() > 0.05f, "ASIO の組へ出す（今までどおり）", std::to_string(driver.outputPeak[0].load()));
        {
            // ヘッドホンの組を替えても段差を出さない（最終チェック 1 回目の A3）。声の 0.25 の直流が①で鳴っている
            const auto clearJumps = [&] {
                for (auto& j : driver.outputJump)
                    j.store(0.0f);
            };
            const auto jumps = [&] { return std::to_string(driver.outputJump[0].load()) + " / " + std::to_string(driver.outputJump[2].load()); };
            run(300);
            clearJumps();
            core.selectHeadphoneOutput(core.headphoneMenu().items.indexOf("Out 3 + Out 4"));
            for (auto& peak : driver.outputPeak)
                peak.store(0.0f);
            run(300);
            check(driver.outputPeak[2].load() > 0.05f, "試験の前提：替えた先で鳴る", std::to_string(driver.outputPeak[2].load()));
            check(driver.outputJump[0].load() < 0.02f && driver.outputJump[2].load() < 0.02f, "ヘッドホンの組を替えても前の組と新しい組で段差が出ない（1+2 → 3+4）", jumps());
            clearJumps();
            core.selectHeadphoneOutput(core.headphoneMenu().items.indexOf(ja("なし")));
            run(300);
            check(driver.outputJump[2].load() < 0.02f, "「なし」へ替えても段差が出ない", jumps());
            clearJumps();
            core.selectHeadphoneOutput(core.headphoneMenu().items.indexOf("Out 1 + Out 2"));
            run(300);
            check(driver.outputPeak[0].load() > 0.05f && driver.outputJump[0].load() < 0.02f, "「なし」から組へ替えても段差が出ない", jumps());
        }
        check(core.engineForTest().params.phonesHeard.load(), "ASIO の組では BGM と効果音を聞いた位置に揃える（2.82）");
        const int asioLo = core.engineForTest().latencyInfo().lo;
        core.selectHeadphoneOutput(0);
        check(core.phonesNone() && core.headphoneOutputs().selected == 0, "「なし」を選べる");
        check(silentAsio() < 1e-6f, "「なし」ではヘッドホンへ何も出さない");
        check(!core.engineForTest().params.phonesHeard.load(), "「なし」では聞いた位置がない（2.82）");
        check(core.topInfo().problem != ja("ヘッドホンの出力を選んでください"), "「なし」では上の帯で案内しない", core.topInfo().problem.toStdString());
        core.addSlot(SlotPad);
        int pad = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotPad)
                pad = s.index;
        check(pad >= 0 && core.slotTargets(pad).items.contains("ASIO Out 1 + Out 2"), "「なし」の間は ASIO の 1・2 も効果音の出力する場所に選べる");
        check(core.extraOutputs().items.contains("ASIO Out 1 + Out 2"), "「なし」の間は ASIO の 1・2 も別の出力に選べる", core.extraOutputs().items.joinIntoString("|").toStdString());
        // 「なし」ではヘッドホンの音をマイクで拾う測り（6.6）はできないが、PC の音を Windows から直接聞く形になるので、
        // デスクトップ音声を直接と同じく Windows の再生先へ流して測る（6.7・仕様書 2.129）。音が出るので試験では流さない
        core.setOkeDirect(false);
        run(200);
        check(core.engineForTest().pcHeardDirect() && core.measureBlockedReason().isEmpty(), "「なし」では Windows から直接聞く形で測れる（2.129）", core.measureBlockedReason().toStdString());
        check(core.engineForTest().latencyInfo().lo == asioLo, "「なし」では Lo を変えない");
        core.setOkeDirect(true);

        // 選ぶ番号は欄を開いたときの並び。画面が欄の文字を何度読み直しても変わらない（1 回目の検査 A3）
        {
            const auto menu = core.headphoneMenu();
            const int out34 = menu.items.indexOf("Out 3 + Out 4");
            for (int i = 0; i < 10; ++i)
                (void)core.headphoneOutputs();
            core.selectHeadphoneOutput(out34);
            for (auto& peak : driver.outputPeak)
                peak.store(0.0f);
            run(300);
            check(out34 > 0 && driver.outputPeak[2].load() > 0.05f && driver.outputPeak[0].load() < 1e-6f, "欄を開いたときの並びで選ぶ（ASIO の 3・4）", std::to_string(out34));
            core.selectHeadphoneOutput(0);
        }
        core.shutDown();
    }
    {
        // 0.33 の途中で選べた Windows の再生デバイスの設定は「選んでいない」で開く（仕様書 2.80）
        auto xml = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
        check(xml != nullptr, "試験の前提：設定を読める");
        if (xml != nullptr) {
            xml->setAttribute("phonesNone", false);
            xml->setAttribute("outChannel", -1);
            xml->setAttribute("phonesEndpoint", "{0.0.0.00000000}.{gone-phones}");
            xml->setAttribute("phonesName", "Gone Phones");
            writeTextFile(folder.getChildFile("settings.xml"), xml->toString());
        }
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：開き直せる（2）");
        const auto list = core.headphoneOutputs();
        check(!core.phonesNone() && list.selected < 0 && !list.items.contains("Gone Phones"), "前の Windows の再生デバイスは「選んでいない」で開く", list.items.joinIntoString("|").toStdString());
        check(core.topInfo().problem == ja("ヘッドホンの出力を選んでください"), "上の帯で案内する", core.topInfo().problem.toStdString());
        check(silentAsio() < 1e-6f, "選ぶまでヘッドホンへは何も出さない");
        core.selectHeadphoneOutput(0);
        const auto saved = juce::XmlDocument::parse(folder.getChildFile("settings.xml"));
        check(saved != nullptr && !saved->hasAttribute("phonesEndpoint") && !saved->hasAttribute("phonesName"), "保存し直すと Windows の再生デバイスは残らない");
        check(core.phonesNone(), "試験の前提：「なし」");
        core.shutDown();
    }
    {
        // 「なし」は次の起動でも残る
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：開き直せる（3）");
        check(core.phonesNone() && core.headphoneOutputs().selected == 0 && silentAsio() < 1e-6f, "「なし」は次の起動でも残る");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 読めない mp3 の報告（2026-11-11）を調べるとき用。フォルダーの mp3 を JUCE の mp3 の読み手だけで開いたときと、
// Windows（Media Foundation）で開いたときの長さ・最後まで読めたか・音の頭と終わりを並べる。開くのにかかった時間も出す。
// ファイル名は「秒_レート_形.mp3」で、期待する長さを名前から出す。
// Windows の読み手は途中で読めなくなったときだけ「途中で失敗」になる。終わりより先は無音で埋める。
// 長さは開いたときの見積もりなので（mp3 は読みながら直す）、正しいかは期待する長さと見比べる
static int probeAudio(const juce::File& folder)
{
    juce::ScopedJuceInitialiser_GUI init;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    juce::MP3AudioFormat juceMp3;   // 本体の登録の順（Windows が先）ではなく、JUCE だけで読む
    MediaFoundationAudioFormat mf;
    const auto describe = [&](juce::AudioFormatReader* r) -> juce::String {
        if (r == nullptr)
            return "開けない";
        const int frames = static_cast<int>(juce::jmin<juce::int64>(r->lengthInSamples, 1 << 22));
        juce::AudioBuffer<float> buffer(2, juce::jmax(1, frames));
        const bool all = r->read(&buffer, 0, frames, 0, true, true);
        // 音の頭と終わり（0.01 を超える最初と最後のサンプル）。読み手で頭の位置が変わらないかを見る
        int first = -1, last = -1;
        for (int i = 0; i < frames; ++i)
            if (std::abs(buffer.getSample(0, i)) > 0.01f) {
                if (first < 0)
                    first = i;
                last = i;
            }
        return juce::String(r->sampleRate, 0) + " Hz " + juce::String(r->numChannels) + " ch 長さ " + juce::String(r->lengthInSamples) + (all ? " 読める" : " 途中で失敗") +
               " 頭 " + juce::String(first) + " 終 " + juce::String(last);
    };
    auto files = folder.findChildFiles(juce::File::findFiles, false, "*.mp3");
    files.sort();
    int juceBad = 0, mfBad = 0;
    double slowestOpenMs = 0.0;
    for (const auto& f : files) {
        std::unique_ptr<juce::AudioFormatReader> j(juceMp3.createReaderFor(new juce::FileInputStream(f), true));
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        std::unique_ptr<juce::AudioFormatReader> m(mf.createReaderFor(new juce::FileInputStream(f), true));
        const double openMs = juce::Time::getMillisecondCounterHiRes() - t0;
        slowestOpenMs = std::max(slowestOpenMs, openMs);
        const auto parts = juce::StringArray::fromTokens(f.getFileNameWithoutExtension(), "_", "");
        const juce::String expected = parts.size() >= 2 && parts[0] != "se" ? juce::String(std::llround(parts[0].getDoubleValue() * parts[1].getDoubleValue())) : juce::String("?");
        const auto jt = describe(j.get());
        const auto mt = describe(m.get());
        juceBad += jt.contains("開けない") || jt.contains("失敗") ? 1 : 0;
        mfBad += mt.contains("開けない") || mt.contains("失敗") ? 1 : 0;
        std::printf("%-28s 期待 %6s | JUCE %s | Windows %s（開くのに %.1f ms）\n", f.getFileName().toRawUTF8(), expected.toRawUTF8(), jt.toRawUTF8(), mt.toRawUTF8(), openMs);
    }
    std::printf("Windows で開くのにかかった一番長い時間 %.1f ms\n", slowestOpenMs);
    std::printf("\n%d ファイル：JUCE で読めない %d・Windows で読めない %d\n", files.size(), juceBad, mfBad);
    return 0;
}

// 映像と揃えられない分を上の帯で知らせる（仕様書 2.84）。微調整 N で声を 290 ms 遅らせて、OBS へ渡す時刻を 200 ms の上限より大きくする
void v033VideoLagCore()
{
    std::puts("映像と揃えられない分の知らせ（仕様書 2.84）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-videolag");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.selectHeadphoneOutput(1);
        core.setOkeDirect(false);
        // VST を調べている間は上の帯にその知らせが出ている。終わるのを待つ
        check(waitFor([&] { return !core.scanProgress().running; }, 120000), "試験の前提：VST を調べ終わる");
        run(300);
        const auto lagNotice = [&] { return core.topInfo().notice.contains(ja("映像より")); };
        check(!lagNotice(), "上限より小さい間は知らせない", core.topInfo().notice.toStdString());
        core.setDirectTrimMs(-290.0);
        check(waitFor([&] { return lagNotice(); }, 3000), "200 ms を超えたら上の帯で知らせる", core.topInfo().notice.toStdString());
        const auto notice = core.topInfo().notice;
        check(notice.startsWith(ja("配信の音が映像より ")) && notice.endsWith(ja(" ms 遅れます。VST の遅れを減らしてください")), "言葉", notice.toStdString());
        const auto over = core.engineForTest().latencyInfo().xOverCapMs;
        check(over > 5.0 && notice.contains(juce::String(juce::roundToInt(over))), "超えた分の ms を出す", juce::String(over, 1).toStdString() + " / " + notice.toStdString());
        bool row = false;
        for (const auto& line : core.details())
            row = row || line.label == ja("映像より遅れる分");
        check(row, "詳しい情報にも出す");
        core.setDirectTrimMs(0.0);
        check(waitFor([&] { return !lagNotice(); }, 3000), "戻すと消える", core.topInfo().notice.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// Windows とドライバーが報告する再生デバイスの遅れを読む（2026-11-14・v0.35 の B の下調べ）。音は出さない
int wasapiLatency()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    using Microsoft::WRL::ComPtr;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))))
        return 2;
    ComPtr<IMMDeviceCollection> list;
    en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list);
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        list->Item(i, &dev);
        LPWSTR id = nullptr;
        dev->GetId(&id);
        ComPtr<IPropertyStore> props;
        dev->OpenPropertyStore(STGM_READ, &props);
        PROPVARIANT name;
        PropVariantInit(&name);
        props->GetValue(PKEY_Device_FriendlyName, &name);
        const juce::String friendly(name.vt == VT_LPWSTR ? name.pwszVal : L"?");
        PropVariantClear(&name);
        ComPtr<IAudioClient> client;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf())))) {
            CoTaskMemFree(id);
            continue;
        }
        WAVEFORMATEX* mix = nullptr;
        client->GetMixFormat(&mix);
        REFERENCE_TIME defPeriod = 0, minPeriod = 0;
        client->GetDevicePeriod(&defPeriod, &minPeriod);
        const HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 0, 0, mix, nullptr);
        REFERENCE_TIME latency = 0;
        UINT32 frames = 0;
        if (SUCCEEDED(init)) {
            client->GetStreamLatency(&latency);
            client->GetBufferSize(&frames);
        }
        std::printf("%s\n  id %s\n  既定の周期 %.2f ms  最小 %.2f ms  流れの遅れ（GetStreamLatency）%.2f ms  バッファ %u（%.2f ms）  %u Hz%s\n",
                    friendly.toRawUTF8(), juce::String(id).toRawUTF8(), defPeriod / 10000.0, minPeriod / 10000.0, latency / 10000.0, frames,
                    mix != nullptr ? frames * 1000.0 / mix->nSamplesPerSec : 0.0, mix != nullptr ? static_cast<unsigned>(mix->nSamplesPerSec) : 0u,
                    SUCCEEDED(init) ? "" : "  （開けなかった）");
        if (mix != nullptr)
            CoTaskMemFree(mix);
        CoTaskMemFree(id);
    }
    std::fflush(stdout);
    return 0;
}

// ヘッドホンをつけたまま、マイクへ漏れる音で遅れを測れるかを試す（2026-11-14・初回起動の測定の下調べ）。
// ヘッドホンの ASIO の組へ 1 秒のスイープ（測定と同じ形）を 5 段の大きさで 4 回ずつ流し、声の入力で録って相関で探す
int leakProbe(const juce::String& driver, int outChannel, int inChannel, const juce::String& levelsText, int reps, const juce::File& wavOut)
{
    std::unique_ptr<juce::AudioIODeviceType> type(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
    if (type == nullptr) {
        std::puts("ASIO が使えません");
        return 2;
    }
    type->scanForDevices();
    std::unique_ptr<juce::AudioIODevice> device(type->createDevice(driver, driver));
    if (device == nullptr) {
        std::printf("機材が見つかりません: %s\n", driver.toRawUTF8());
        return 2;
    }
    const double rate = 48000.0;
    juce::BigInteger ins, outs;
    ins.setBit(inChannel);
    outs.setRange(outChannel, 2, true);
    const auto error = device->open(ins, outs, rate, 256);
    if (error.isNotEmpty()) {
        std::printf("開けません: %s\n", error.toRawUTF8());
        return 2;
    }
    const double actualRate = device->getCurrentSampleRate();
    const auto sweep = DirectMeasure::makeSweep(actualRate);   // −24 dBFS
    std::vector<float> levelsDb;
    for (const auto& t : juce::StringArray::fromTokens(levelsText, ",", ""))
        levelsDb.push_back(static_cast<float>(t.getDoubleValue()));
    const int period = static_cast<int>(actualRate * 1.5);
    const int lead = static_cast<int>(actualRate * 1.5);   // 最初の 1.5 秒は無音（部屋の雑音を測る）
    const int total = lead + static_cast<int>(levelsDb.size()) * reps * period + static_cast<int>(actualRate);
    std::vector<float> recorded(static_cast<size_t>(total), 0.0f), played(static_cast<size_t>(total), 0.0f);

    struct Cb final : public juce::AudioIODeviceCallback {
        std::vector<float>& rec;
        std::vector<float>& ply;
        const std::vector<float>& sw;
        const std::vector<float>& lv;
        int reps, period, lead, total;
        std::atomic<int> pos{0};
        Cb(std::vector<float>& r, std::vector<float>& pl, const std::vector<float>& s, const std::vector<float>& l, int rp, int pe, int le, int to)
            : rec(r), ply(pl), sw(s), lv(l), reps(rp), period(pe), lead(le), total(to) {}
        void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n, const juce::AudioIODeviceCallbackContext&) override
        {
            int p = pos.load(std::memory_order_relaxed);
            for (int i = 0; i < n; ++i, ++p) {
                if (p < total && numIn > 0 && in[0] != nullptr)
                    rec[static_cast<size_t>(p)] = in[0][i];
                float v = 0.0f;
                if (p >= lead) {
                    const int k = (p - lead) / period;
                    const int at = (p - lead) % period;
                    if (k < static_cast<int>(lv.size()) * reps && at < static_cast<int>(sw.size())) {
                        const float gain = std::pow(10.0f, (lv[static_cast<size_t>(k / reps)] + 24.0f) / 20.0f);
                        v = sw[static_cast<size_t>(at)] * gain;
                    }
                }
                if (p < total)
                    ply[static_cast<size_t>(p)] = v;
                for (int c = 0; c < numOut; ++c)
                    if (out[c] != nullptr)
                        out[c][i] = v;
            }
            pos.store(p, std::memory_order_relaxed);
        }
        void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
        void audioDeviceStopped() override {}
    } cb(recorded, played, sweep, levelsDb, reps, period, lead, total);

    std::printf("機材 %s  %.0f Hz  %d サンプル  報告の遅れ 入力 %d + 出力 %d サンプル\n", driver.toRawUTF8(), actualRate, device->getCurrentBufferSizeSamples(),
                device->getInputLatencyInSamples(), device->getOutputLatencyInSamples());
    std::printf("流しています（約 %.0f 秒）\n", total / actualRate);
    std::fflush(stdout);
    device->start(&cb);
    while (cb.pos.load() < total)
        juce::Thread::sleep(100);
    device->stop();
    device->close();

    // 部屋の雑音
    double noise = 0.0;
    for (int i = static_cast<int>(actualRate * 0.2); i < lead; ++i)
        noise += static_cast<double>(recorded[static_cast<size_t>(i)]) * recorded[static_cast<size_t>(i)];
    noise = std::sqrt(noise / (lead - actualRate * 0.2));
    std::printf("無音のときのマイク %.1f dBFS（RMS）\n", 20.0 * std::log10(std::max(1e-9, noise)));

    const int window = static_cast<int>(sweep.size()) + static_cast<int>(actualRate * 0.3);   // 遅れは 300 ms まで探す
    for (size_t l = 0; l < levelsDb.size(); ++l) {
        std::vector<float> sum(static_cast<size_t>(window), 0.0f);
        juce::String singles;
        int okCount = 0;
        for (int r = 0; r < reps; ++r) {
            const int start = lead + (static_cast<int>(l) * reps + r) * period;
            std::vector<float> part(recorded.begin() + start, recorded.begin() + start + window);
            for (int i = 0; i < window; ++i)
                sum[static_cast<size_t>(i)] += part[static_cast<size_t>(i)];
            const auto p = DirectMeasure::findSweep(part, sweep, actualRate);
            okCount += p.ok ? 1 : 0;
            if (r < 6)
                singles << juce::String(p.score, 1) << (p.ok ? "" : "x") << "@" << juce::String(p.lag * 1000.0 / actualRate, 2) << "ms ";
        }
        const auto avg = DirectMeasure::findSweep(sum, sweep, actualRate);
        std::printf("%5.0f dBFS  1 回ずつ（最初の 6 回）: %s 見つかった %d/%d  全部を重ねる: 倍率 %.1f%s  遅れ %.2f ms\n", levelsDb[l], singles.toRawUTF8(), okCount, reps, avg.score,
                    avg.ok ? "" : "（届かない）", avg.lag * 1000.0 / actualRate);
        std::fflush(stdout);
    }
    std::puts("倍率は山が周りの平均の何倍か。8 以上なら届いたとみなす（今の測定と同じ）。x は 8 に届かなかった回");
    if (wavOut != juce::File()) {
        // 左がマイク、右が流した音。手元で探し方を比べる
        juce::AudioBuffer<float> both(2, total);
        both.copyFrom(0, 0, recorded.data(), total);
        both.copyFrom(1, 0, played.data(), total);
        wavOut.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream(wavOut.createOutputStream());
        if (auto writer = wav.createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(actualRate).withNumChannels(2).withBitsPerSample(32)
                                                          .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint))) {
            writer->writeFromAudioSampleBuffer(both, 0, total);
            std::printf("録った音: %s\n", wavOut.getFullPathName().toRawUTF8());
        }
    }
    return 0;
}

// --- 最終チェック 1 回目の C の組で足した試験 -------------------------------------------------

// 調べ終わった後の読み直しは、VST を作る間に時計が入れ子で動いても 1 回だけ（最終チェック 1 回目の B2）。
// VST の確かめの窓（更新のお知らせ・認証など）が出ている間は、Windows の待ち合わせの中で時計が何度も動く
void retryMovedOnlyOnce()
{
    std::puts("動かした VST の読み直しは 1 回だけ（最終チェック 1 回目の B2）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-retry-once");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("scan-vst");
    vstFolder.createDirectory();
    const auto target = vstFolder.getChildFile("moved.vst3");
    target.replaceWithText("not a plugin");   // 作ると失敗するが場所はある。読み直した後はもう探さない
    writeTextFile(folder.getChildFile("settings.xml"), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><UNLEASHING_SETTINGS vst2FoldersAdded=\"1\"><FOLDERS><F path=\"" + vstFolder.getFullPathName() + "\"/></FOLDERS></UNLEASHING_SETTINGS>");
    {
        AppCore core(folder, false);
        core.disableAsio();
        core.startUp(false);
        check(waitFor([&] { return !core.scanProgress().running; }, 60000), "試験の前提：起動の調べが終わる");
        run(300);   // 起動の調べの後の読み直しを済ませる
        auto& controller = core.controllerForTest();
        bool armed = false, nested = false;
        int calls = 0;
        controller.findMovedPlugin = [&](const juce::PluginDescription&, juce::PluginDescription& found) {
            if (!armed)
                return false;
            ++calls;
            // 1 回目は retryMovedSlots の条件、2 回目は読み込みの中（VST を作る前）。ここで時計を入れ子で 1 回動かす
            if (calls == 2 && !nested) {
                nested = true;
                core.timerTickForTest();
            }
            found.name = "Moved";
            found.pluginFormatName = "VST3";
            found.fileOrIdentifier = target.getFullPathName();
            return true;
        };
        juce::PluginDescription moved;
        moved.name = "Moved";
        moved.pluginFormatName = "VST3";
        moved.fileOrIdentifier = folder.getChildFile("no-such").getChildFile("moved.vst3").getFullPathName();
        juce::String error;
        controller.addPlugin(Column::Voice, moved, error);   // まだ見つからないので「読めなかった」行
        check(controller.slots(Column::Voice).size() == 1 && controller.slots(Column::Voice)[0]->status == VstSlot::Status::LoadFailed, "試験の前提：読めなかった行");
        armed = true;
        core.rescan();   // 調べ直す。終わると時計が retryMovedSlots を呼ぶ
        check(waitFor([&] { return !core.scanProgress().running && calls >= 2; }, 60000), "試験の前提：調べ直して読み直す", std::to_string(calls));
        run(500);
        check(calls == 2, "読み直しは 1 回だけ（VST を 1 つだけ作る）", std::to_string(calls));
        armed = false;
        controller.findMovedPlugin = nullptr;
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 片付けの後にキーを登録し直さない（最終チェック 1 回目の B4）。
// キーを入れている途中で終わると、小窓が消えるときの KeyCaptureWatch::stop が pauseHotkeys(false) を呼ぶ
void noKeysAfterShutDown()
{
    std::puts("片付けの後にキーを登録し直さない（最終チェック 1 回目の B4）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-keys-after-down");
    folder.deleteRecursively();
    folder.createDirectory();
    {
        AppCore core(folder, false, false);
        core.disableAsio();
        core.startUp(false);
        run(300);
        auto& service = KeyHookService::instance();
        const int running = service.bindingCountForTest();
        core.pauseHotkeys(true);    // キーのボタンを押した（KeyCaptureWatch::start）
        core.shutDown();            // ウィンドウの × で終わる（Main.cpp の shutdown）
        const int afterDown = service.bindingCountForTest();
        core.pauseHotkeys(false);   // 小窓が消えるときの KeyCaptureWatch::stop（Main.cpp の window_.reset()）
        const int afterClose = service.bindingCountForTest();
        check(running > 0, "試験の前提：動いている間はマイクのミュートのキーがある", std::to_string(running));
        check(afterClose == afterDown, "片付けの後はキーを登録し直さない", std::to_string(afterDown) + " -> " + std::to_string(afterClose));
    }
    folder.deleteRecursively();
}

// 欄に出す名前だけを作る口は、一覧の選んでいる項目と同じ字を返す（最終チェック 1 回目の F4）。ニセの ASIO の入力 6 本で見る
template <class Core>
void inputNamesMatchLists()
{
    std::puts("入力の欄の名前だけを作る口（最終チェック 1 回目の F4）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-input-names");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;   // 入力 4 本（ニセの ASIO が音を渡すのも 4 本）
    {
        Core core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 5; }, 3000), "試験の前提：音が流れる");
        core.addSlot(SlotInput);
        int slot = -1;
        for (const auto& s : core.sends())
            if (s.kind == SlotInput)
                slot = s.index;
        const auto chosen = [](const ui::SettingsChoice& c) { return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected] : juce::String("(none)"); };
        const auto chosenOnly = [](const ui::SettingsChoice& c) {
            return c.items.size() == 1 && c.selected == 0 ? c.items[0] : c.items.isEmpty() && c.selected < 0 ? juce::String("(none)") : juce::String("(broken)");
        };
        juce::String bad;
        const auto compare = [&](const char* what) {
            const auto list = chosen(core.slotInputs(slot));
            const auto only = chosenOnly(core.slotInputChosen(slot));
            if (list != only)
                bad << what << " slot: " << list << " / " << only << "  ";
            for (int strip = 0; strip < 2; ++strip) {
                const auto vl = chosen(core.voiceInputs(strip));
                const auto vo = chosenOnly(core.voiceInputChosen(strip));
                if (vl != vo)
                    bad << what << " voice" << strip << ": " << vl << " / " << vo << "  ";
            }
        };
        compare("start");
        // 別の入力：なし・モノ・ステレオ・見つからない Windows の入力デバイス（本物の機材は開かない名前）
        // 選ぶのは ASIO の入力まで。Windows の入力デバイスはこの PC の本物なので選ばない
        const auto list = core.slotInputs(slot);
        const int count = list.sections.empty() ? list.items.size() : list.sections[0].before;
        for (int i = 0; i < count; ++i) {
            core.selectSlotInput(slot, i);
            compare(("slot item " + std::to_string(i)).c_str());
        }
        core.controllerForTest().setSlotInputWindows(slot, "{no-such-device}", "Missing Mic");
        compare("missing windows input");
        core.selectSlotInput(slot, 0);
        // 声：1 つ（モノ・ステレオ）・左右別
        const int voiceCount = core.voiceInputs(0).items.size();
        for (int i = 0; i < voiceCount; ++i) {
            core.selectVoiceInput(0, i);
            compare(("voice item " + std::to_string(i)).c_str());
        }
        core.setVoiceSplit(true);
        for (int i = 0; i < 4; ++i) {
            core.selectVoiceInput(0, i);
            core.selectVoiceInput(1, 3 - i);
            compare(("split item " + std::to_string(i)).c_str());
        }
        core.setVoiceSplit(false);
        // 入力が減った（前に選んだ番号が一覧の外。ニセの機材は名前だけ減らす）
        core.selectVoiceInput(0, 3);
        core.selectSlotInput(slot, 4);
        driver.inputCount = 2;
        compare("fewer inputs");
        driver.inputCount = 4;
        check(slot >= 0 && bad.isEmpty(), "名前だけの口は一覧の選んでいる項目と同じ字（選んでいなければ空）", bad.toStdString());
        core.shutDown();
    }
    folder.deleteRecursively();
}

// --- 最終チェック 1 回目の E の組（試験と重複）で足した試験 -------------------------------------------

// 保存に残すミュートの集め方は 1 つ（最終チェック 1 回目の F7）。ボタンの状態をでたらめに変えて、保存に残す中身がボタンの状態と同じになる
void mutesOneWay()
{
    std::puts("保存に残すミュートの集め方は 1 つ（最終チェック 1 回目の F7）");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-mutes-one-way");
    folder.deleteRecursively();
    folder.createDirectory();
    {
        AppCore core(folder, false);
        core.disableAsio();
        auto& p = core.engineForTest().params;
        std::mt19937 rng(11);
        const auto flip = [&rng] { return (rng() & 1u) != 0; };
        int wrong = 0;
        for (int round = 0; round < 64; ++round) {
            MuteState want;
            for (size_t i = 0; i < want.voice.size(); ++i) {
                want.voice[i] = flip();
                want.voiceOther[i] = flip();
                p.voiceMutes[i].store(want.voice[i]);
                p.voiceMutesOther[i].store(want.voiceOther[i]);
            }
            want.oke = flip();
            p.okeMute.store(want.oke);
            for (size_t i = 0; i < want.sends.size(); ++i) {
                want.sends[i] = flip();
                p.sendMutes[i].store(want.sends[i]);
            }
            want.bgm = flip();
            p.bgmMute.store(want.bgm);
            want.master = flip();
            p.masterMute.store(want.master);
            if (!(core.mutesToKeep() == want) || !(p.mutes() == want))
                ++wrong;
        }
        check(wrong == 0, "でたらめなミュートの組 64 通りで、保存に残す中身がボタンの状態と同じ", std::to_string(wrong) + " 通り違う");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// プロセスの一覧は、係が幾つあっても 2 秒に 1 回ほどだけ読む（最終チェック 1 回目の F10）。
// PC の音の係とアプリのトラック 6 本の係の 7 つで見る。前は係ごとに読んで、2 秒に 7 回読んでいた。受け取るプロセスはどの係も同じ
void processListShared()
{
    std::puts("プロセスの一覧は係ごとに読まない（最終チェック 1 回目の F10）");
    constexpr int kWatchers = 7;
    std::mutex mutex;
    std::array<std::vector<unsigned long>, kWatchers> got;
    std::array<int, kWatchers> sent{};
    std::vector<std::unique_ptr<PcAppsWatcher>> watchers;
    for (int i = 0; i < kWatchers; ++i) {
        auto w = std::make_unique<PcAppsWatcher>();
        w->onTargets = [&mutex, &got, &sent, i](std::vector<AppStreamTarget> targets) {
            std::vector<unsigned long> pids;
            for (const auto& t : targets)
                pids.push_back(t.pid);
            std::sort(pids.begin(), pids.end());
            std::lock_guard<std::mutex> lock(mutex);
            got[static_cast<size_t>(i)] = std::move(pids);
            ++sent[static_cast<size_t>(i)];
        };
        w->setWanted(true, {systemSoundKey(), L"explorer.exe"});
        w->start();
        watchers.push_back(std::move(w));
    }
    run(1500);   // 選んだ直後は係ごとに読み直す（選び直しにすぐ応える）
    const int before = PcAppsWatcher::processListReads().load();
    run(4000);
    const int reads = PcAppsWatcher::processListReads().load() - before;
    for (auto& w : watchers)
        w->stop();
    check(reads <= 4, "係が 7 つあっても、プロセスの一覧は 2 秒に 1 回ほどだけ読む", std::to_string(reads) + " 回（4 秒の間）");
    bool same = true, all = true;
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (int i = 0; i < kWatchers; ++i) {
            same = same && got[static_cast<size_t>(i)] == got[0];
            all = all && sent[static_cast<size_t>(i)] > 0;
        }
    }
    check(all && same && !got[0].empty(), "どの係も同じプロセスを受け取る", std::to_string(got[0].size()) + " 個");
}

// 画面の時計 1 回の重さを測る（--bench-ui）。本物の本体に、トラックを一通り足した形で流す。機材は開かない。
// 最適化の前と後を比べるための道具で、合否は付けない
int benchUi()
{
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-bench-ui");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto vstFolder = folder.getChildFile("vst");
    vstFolder.createDirectory();
    juce::XmlElement settings("UNLEASHING_SETTINGS");
    settings.setAttribute("vst2FoldersAdded", true);
    settings.createNewChildElement("FOLDERS")->createNewChildElement("F")->setAttribute("path", vstFolder.getFullPathName());
    writeTextFile(folder.getChildFile("settings.xml"), settings.toString());
    juce::WavAudioFormat wav;
    juce::StringArray files;
    for (int i = 0; i < 20; ++i) {
        const auto f = folder.getChildFile("sound" + juce::String(i) + ".wav");
        writeSound(wav, f, 48000.0, 16, 4800, 2, [](int, int k) { return 0.1f * static_cast<float>(k % 50) / 50.0f; });
        files.add(f.getFullPathName());
    }
    AppCore core(folder, false);
    core.disableAsio();
    core.startUp(false);
    run(50);
    MainComponent main(core);
    core.addSlot(SlotSend);
    core.addSlot(SlotSend);
    core.addSlot(SlotInput);
    core.addSlot(SlotPad);
    core.addSlot(SlotJukebox);
    core.addSlot(SlotApp);
    run(50);
    int padSlot = -1;
    for (const auto& s : core.sends())
        if (s.kind == SlotPad)
            padSlot = s.index;
    for (int i = 0; i < PadPlayer::kPads && padSlot >= 0; ++i) {
        core.setPadFile(padSlot, i, files[i]);
        core.setPadKey(padSlot, i, ui::packKeys({VK_CONTROL, VK_SHIFT, static_cast<unsigned>(VK_F13 + i % 10)}));
    }
    core.addSongs(0, files);
    run(1500);
    for (int i = 0; i < 30; ++i)
        main.refreshNow(1.0f / 30.0f);
    run(200);
    const auto micros = [](const std::function<void()>& work, int times) {
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < times; ++i)
            work();
        return (juce::Time::getMillisecondCounterHiRes() - t0) * 1000.0 / times;
    };
    std::printf("sends %d\n", static_cast<int>(core.sends().size()));
    for (int round = 0; round < 3; ++round) {
        std::printf("tick (5 fast + 1 slow)  %8.2f us\n", micros([&] { main.tickForTest(); }, 6000));
        std::printf("refreshNow (slow)       %8.2f us\n", micros([&] { main.refreshNow(1.0f / 30.0f); }, 1500));
    }
    std::printf("readMeters              %8.2f us\n", micros([&] { (void)core.readMeters(); }, 20000));
    std::printf("topInfo                 %8.2f us\n", micros([&] { (void)core.topInfo(); }, 20000));
    std::printf("sends                   %8.2f us\n", micros([&] { (void)core.sends(); }, 20000));
    std::printf("saves                   %8.2f us\n", micros([&] { (void)core.saves(); }, 5000));
    std::printf("slots(Voice)            %8.2f us\n", micros([&] { (void)core.slots(Column::Voice); }, 20000));
    std::printf("recorder                %8.2f us\n", micros([&] { (void)core.recorder(); }, 20000));
    std::printf("autoGain                %8.2f us\n", micros([&] { (void)core.autoGain(); }, 20000));
    std::printf("songView x20            %8.2f us\n", micros([&] { for (int r = 0; r < 20; ++r) (void)core.songView(r); }, 5000));
    if (padSlot >= 0) {
        std::printf("padRowView x11          %8.2f us\n", micros([&] { for (int r = 0; r < PadPlayer::kPads; ++r) (void)core.padRowView(padSlot, r); }, 5000));
        std::printf("padView x11             %8.2f us\n", micros([&] { for (int r = 0; r < PadPlayer::kPads; ++r) (void)core.padView(padSlot, r); }, 500));
    }
    for (const auto& s : core.sends())
        if (s.kind == SlotApp) {
            const int slot = s.index;
            std::printf("appColumn               %8.2f us\n", micros([&] { (void)core.appColumn(slot); }, 20000));
        }
    std::printf("keepBreakOnSlots        %8.2f us\n", micros([&] { core.keepBreakOnSlots(); }, 20000));
    std::printf("core timer (10 Hz)      %8.2f us\n", micros([&] { core.timerTickForTest(); }, 3000));
    core.shutDown();
    folder.deleteRecursively();
    return 0;
}

// 安定した ID なしの参照・本体の側（仕様書 2.146）。test_app --ids2146 でこれだけ流せる
void ids2146App()
{
    std::puts("安定した ID なしの参照・本体（仕様書 2.146）");
    // 10 ステレオ ミキサーの各言語の名前
    check(AppCore::comesBackFrom(juce::String::fromUTF8("스테레오 믹스 (Realtek(R) Audio)"), juce::String::fromUTF8("스피커 (Realtek(R) Audio)")),
          "10 韓国語の Windows のステレオ ミキサーもループとして断る");
    check(AppCore::comesBackFrom("Stereomix (Realtek(R) Audio)", "Lautsprecher (Realtek(R) Audio)"), "10 ドイツ語の Windows のステレオ ミキサーも断る");
    check(!AppCore::comesBackFrom(juce::String::fromUTF8("스테레오 믹스 (Realtek(R) Audio)"), "Speakers (USB Audio Device)"), "10 別の機材の出力とは組にしない");
    // 12 Waves の見分け
    PluginHost::Vst3Listing l;
    l.vendor = "Wavesfactory";
    check(!PluginHost::isWaves(l), "12 作者名が Wavesfactory の VST は Waves の殻として扱わない");
    l.vendor = "Waves";
    check(PluginHost::isWaves(l), "12 作者名が Waves の VST は今までどおり Waves");
    l.vendor = "Waves Audio Ltd.";
    check(PluginHost::isWaves(l), "12 作者名が Waves Audio Ltd. の VST も Waves");
    // 11 最初に PC の音を取る再生先に選ぶ VB-CABLE
    const juce::String hifi = "Hi-Fi CABLE Input (VB-Audio Hi-Fi Cable)";
    // 前の見分け方の説明。本体の関数を通らず必ず通るので、確かめには数えない（最終チェック 1 回目の H3）
    std::puts("  （記録）11 前の見分け方（名前の途中に CABLE Input）では、Hi-Fi CABLE も VB-CABLE として選んでいた");
    check(AppCore::isVbCableInput("CABLE Input (VB-Audio Virtual Cable)"), "11 VB-CABLE の CABLE Input を選ぶ");
    check(!AppCore::isVbCableInput(hifi), "11 別の仮想ケーブル（Hi-Fi CABLE）は最初に選ばない");
}

// 安定した ID なしの参照・機材の側（仕様書 2.146）。AppCore を開くので、ミキサーを使っていないときだけ流す。test_app --ids2146-device でこれだけ流せる
void ids2146Device()
{
    std::puts("安定した ID なしの参照・機材（仕様書 2.146）");
    // 18 ヘッドホンの出力は名前でも覚える。同じドライバーのまま出力の並びが替わっても（別の機材・ドライバーの更新）、スピーカーの出力へ出さない
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-ids2146-asio");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    driver.inputValue[0].store(0.25f);   // 声
    driver.outputNames = {"Main L", "Main R", "Phones L", "Phones R"};
    const auto peaks = [&] {
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        run(300);
        return std::array<float, 4>{driver.outputPeak[0].load(), driver.outputPeak[1].load(), driver.outputPeak[2].load(), driver.outputPeak[3].load()};
    };
    const auto start = [&](AppCore& core) {
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        const bool ok = waitFor([&] { return core.health().blocks > 20; }, 3000);
        core.engineForTest().params.monitorOn[VoicePre].store(true);
        core.refreshDeviceLists();
        return ok;
    };
    const auto chosen = [](AppCore& core) {
        const auto c = core.headphoneOutputs();
        return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected] : juce::String();
    };
    const auto text = [](const std::array<float, 4>& p) {
        return std::to_string(p[0]) + " " + std::to_string(p[1]) + " " + std::to_string(p[2]) + " " + std::to_string(p[3]);
    };
    {
        AppCore core(folder, false);
        check(start(core), "18 試験の前提：音が流れる");
        core.selectHeadphoneOutput(core.headphoneOutputs().items.indexOf("Phones L + Phones R"));
        const auto p = peaks();
        check(chosen(core) == "Phones L + Phones R" && p[2] > 0.05f && p[0] < 1e-6f, "18 試験の前提：ヘッドホンに Phones を選ぶと 3・4 本目に出る", chosen(core).toStdString() + " " + text(p));
        core.shutDown();
    }
    {
        // 18 の続き：動いている間に機材の側から開き直された（ドライバーの画面で機材を替えた）。JUCE の中の開き直しで openDevice を通らない（最終チェック 1 回目の C5）
        const auto restartFolder = folder.getSiblingFile(folder.getFileName() + "-restart");
        restartFolder.deleteRecursively();
        restartFolder.createDirectory();
        driver.outputNames = {"Main L", "Main R", "Phones L", "Phones R"};
        RateDevice* device = nullptr;
        AppCore core(restartFolder, false);
        core.deviceFactoryForTest = [&] { return device = new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "18 試験の前提：音が流れる（機材の側からの開き直し）");
        core.engineForTest().params.monitorOn[VoicePre].store(true);
        core.refreshDeviceLists();
        core.selectHeadphoneOutput(core.headphoneOutputs().items.indexOf("Phones L + Phones R"));
        check(peaks()[2] > 0.05f, "18 試験の前提：Phones（3・4 本目）に出る");
        driver.outputNames = {"Phones L", "Phones R", "Main L", "Main R"};
        if (device != nullptr)
            device->changeOnDevice(48000.0);   // JUCE と同じく止めて、同じ番号の端子のまま動かす
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        run(300);
        const std::array<float, 4> first{driver.outputPeak[0].load(), driver.outputPeak[1].load(), driver.outputPeak[2].load(), driver.outputPeak[3].load()};
        check(first[2] < 1e-6f && first[3] < 1e-6f, "18 機材の側から開き直されて並びが替わっても、名前を確かめるまでの間もスピーカー（Main）へ出さない", text(first));
        const auto after = peaks();
        check(chosen(core) == "Phones L + Phones R", "18 機材の側から開き直されても、同じ名前の出力へ移す", chosen(core).toStdString());
        check(after[0] > 0.05f && after[2] < 1e-6f && after[3] < 1e-6f, "18 移した後は Phones（1・2 本目）に出て、Main には出さない", text(after));
        // 別の出力（ASIO）も同じく名前で確かめる
        core.selectExtraOutput(core.extraOutputs().items.indexOf("ASIO Main L + Main R"));
        run(300);
        const auto extraChosen = [&] {
            const auto c = core.extraOutputs();
            return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected] : juce::String();
        };
        check(extraChosen() == "ASIO Main L + Main R", "18 試験の前提：別の出力に Main を選んだ", extraChosen().toStdString());
        driver.outputNames = {"Main L", "Main R", "Phones L", "Phones R"};
        if (device != nullptr)
            device->changeOnDevice(48000.0);
        run(600);
        check(chosen(core) == "Phones L + Phones R" && extraChosen() == "ASIO Main L + Main R", "18 機材の側から開き直されたら、ヘッドホンも別の出力も同じ名前の出力へ移す",
              chosen(core).toStdString() + " / " + extraChosen().toStdString());
        const auto moved = peaks();
        check(moved[2] > 0.05f && core.engineForTest().params.extraActive.load(), "18 確かめた後はヘッドホンも別の出力も出す（ヘッドホンは 3・4 本目）", text(moved));
        core.shutDown();
        restartFolder.deleteRecursively();
    }
    driver.outputNames = {"Phones L", "Phones R", "Main L", "Main R"};   // 同じドライバーで並びが替わった
    {
        AppCore core(folder, false);
        check(start(core), "18 試験の前提：音が流れる（2 回目）");
        const auto p = peaks();
        check(chosen(core) == "Phones L + Phones R", "18 並びが替わっても、ヘッドホンは同じ名前の出力", chosen(core).toStdString());
        check(p[0] > 0.05f && p[2] < 1e-6f && p[3] < 1e-6f, "18 スピーカー（Main）の出力へは出さない", text(p));
        core.shutDown();
    }
    driver.outputNames = {"Out 1", "Out 2", "Out 3", "Out 4"};   // 同じ名前の出力がない
    {
        AppCore core(folder, false);
        check(start(core), "18 試験の前提：音が流れる（3 回目）");
        const auto p = peaks();
        check(chosen(core).isEmpty() && std::max({p[0], p[1], p[2], p[3]}) < 1e-6f, "18 同じ名前の出力がなければ、どこにも出さない", chosen(core).toStdString() + " " + text(p));
        check(core.topInfo().problem == ja("ヘッドホンの出力を選んでください"), "18 上の帯で選び直しを案内する", core.topInfo().problem.toStdString());
        core.shutDown();
    }
    // 18 の続き：OBS 以外の出力と声の入力も、閉じて開き直したときに名前で確かめる。名前のない前の版の設定は、開いたときに今の名前を覚える。
    // 前はヘッドホンの道しか通らず、OBS 以外の出力が前の番号（スピーカーの端子など）へ出続けても気づけなかった（最終チェック 1 回目の H5）
    {
        const auto namesFolder = folder.getSiblingFile(folder.getFileName() + "-names");
        namesFolder.deleteRecursively();
        namesFolder.createDirectory();
        const auto extraChosen = [](AppCore& core) {
            const auto c = core.extraOutputs();
            return juce::isPositiveAndBelow(c.selected, c.items.size()) ? c.items[c.selected] : juce::String();
        };
        const auto saved = [&namesFolder](const char* name) {
            const auto xml = juce::XmlDocument::parse(namesFolder.getChildFile("settings.xml"));
            return xml != nullptr ? xml->getStringAttribute(name, "(none)") : juce::String("(no file)");
        };
        const auto savedNames = [&saved] { return (saved("outChannelName") + " / " + saved("extraAsioChannelName") + " / " + saved("voiceChannelName")).toStdString(); };
        driver.outputNames = {"Main L", "Main R", "Phones L", "Phones R"};
        driver.inputNames = {"Mic A", "Mic B", "Line 3", "Line 4"};
        {
            AppCore core(namesFolder, false);
            check(start(core), "18 試験の前提：音が流れる（OBS 以外の出力と声の入力）");
            core.selectHeadphoneOutput(0);   // なし。出力に出るのは OBS 以外の出力の音だけ
            core.selectVoiceInput(0, 0);     // Mic A（モノ）。声は 1 本目に 0.25
            core.selectExtraOutput(core.extraOutputs().items.indexOf("ASIO Main L + Main R"));
            const auto p = peaks();
            check(extraChosen(core) == "ASIO Main L + Main R" && p[0] > 0.01f && std::max(p[2], p[3]) < 1e-6f, "18 試験の前提：OBS 以外の出力に Main を選ぶと 1・2 本目に声が出る",
                  extraChosen(core).toStdString() + " " + text(p));
            check(waitFor([&] { return saved("extraAsioChannelName") == "Main L" && saved("voiceChannelName") == "Mic A"; }, 2000), "18 試験の前提：選んだ端子の名前を設定に残す", savedNames());
            core.shutDown();
        }
        driver.outputNames = {"Phones L", "Phones R", "Main L", "Main R"};   // 同じドライバーで出力の並びが替わった
        driver.inputNames = {"Line 1", "Mic B", "Line 3", "Line 4"};       // 声の入力の 1 本目の名前が替わった
        {
            AppCore core(namesFolder, false);
            check(start(core), "18 試験の前提：音が流れる（並びと名前が替わった後）");
            const auto p = peaks();
            check(extraChosen(core) == "ASIO Main L + Main R", "18 並びが替わっても、OBS 以外の出力は同じ名前の端子へ移す", extraChosen(core).toStdString());
            check(p[2] > 0.01f && std::max(p[0], p[1]) < 1e-6f, "18 OBS 以外の出力の音は Main（3・4 本目）に出て、前の番号（Phones）へは出さない", text(p));
            const auto voice = core.voiceInputs(0);
            const auto voiceText = juce::isPositiveAndBelow(voice.selected, voice.items.size()) ? voice.items[voice.selected] : juce::String("(none)");
            check(voice.selected == 0 && voiceText == "Line 1" + ja("（モノ）") && p[2] > 0.01f, "18 声の入力は名前が替わっても番号のまま使い、声が届く", voiceText.toStdString());
            const auto log = namesFolder.getChildFile("app.log").loadFileAsString();
            check(log.contains("voice: ASIO input 1 was \"Mic A\" and is now \"Line 1\". Kept the number"), "18 声の入力の名前が替わったことを記録に書く");
            check(saved("voiceChannelName") == "Mic A", "18 選び直すまで声の入力は前の名前で覚えておく（開くたびに記録に書く）", savedNames());
            core.selectHeadphoneOutput(core.headphoneOutputs().items.indexOf("Phones L + Phones R"));
            core.shutDown();
        }
        // 名前のない前の版の設定（2.146 より前に保存した形）
        if (auto xml = juce::XmlDocument::parse(namesFolder.getChildFile("settings.xml"))) {
            xml->removeAttribute("outChannelName");
            xml->removeAttribute("extraAsioChannelName");
            xml->removeAttribute("voiceChannelName");
            xml->writeTo(namesFolder.getChildFile("settings.xml"));
        }
        check(saved("outChannelName") == "(none)" && saved("extraAsioChannelName") == "(none)" && saved("voiceChannelName") == "(none)", "18 試験の前提：名前のない前の版の設定", savedNames());
        {
            AppCore core(namesFolder, false);
            check(start(core), "18 試験の前提：音が流れる（名前のない前の版の設定）");
            check(waitFor([&] { return saved("outChannelName") == "Phones L" && saved("extraAsioChannelName") == "Main L" && saved("voiceChannelName") == "Line 1"; }, 2000),
                  "18 名前のない前の版の設定は、開いたときに今の名前を覚えて設定に書く", savedNames());
            core.shutDown();
        }
        driver.inputNames.clear();
        namesFolder.deleteRecursively();
    }
    folder.deleteRecursively();
}

// 壊したセーブデータを読ませる（最終チェック）。人からもらったセーブデータやバックアップの形。
// AppCore を開くので、ミキサーを使っていないときだけ流す。test_app --fuzz-saves <回数> <種>
// 種類ごとにトラックを足して色を付けたセーブデータを元にして、値をとんでもない値にする・項目を消す・何十倍にも増やす・途中で切る。
// 読ませて音を流し、画面に描いて閉じる。音が流れること・出力が NaN にならないこと・閉じた後のセーブデータが読める形であることを見る。
// 落ちたときに何を読んでいたかが分かるように、回すたびに入力を last-input.xml に写す。ファイルの場所の値は試験のフォルダーの中だけにする
void fuzzSaves(int rounds, unsigned seed)
{
    std::printf("壊したセーブデータを読ませる（%d 回・種 %u）\n", rounds, seed);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-fuzz-saves");
    folder.deleteRecursively();
    folder.createDirectory();
    const auto keep = folder.getParentDirectory().getChildFile("unleashing-test-fuzz-saves-found");
    keep.deleteRecursively();
    FakeDriver driver;
    driver.inputValue[0].store(0.25f);
    const auto start = [&](AppCore& core) {
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        return waitFor([&] { return core.health().blocks > 20; }, 5000);
    };
    {
        AppCore core(folder, false);
        check(start(core), "試験の前提：音が流れる");
        for (const int kind : {SlotSend, SlotInput, SlotPad, SlotJukebox, SlotApp, SlotSend})
            core.addSlot(kind);
        for (int id = 0; id < 11; ++id)
            core.setTrackColour(id, id);
        run(200);
        core.shutDown();
    }
    const auto sessionFile = folder.getChildFile("session.xml");
    const auto backupFile = folder.getChildFile("session.backup.xml");
    const auto baseText = sessionFile.loadFileAsString();
    const auto baseXml = juce::parseXML(baseText);
    check(baseXml != nullptr && baseText.length() > 200, "試験の前提：元のセーブデータがある", std::to_string(baseText.length()));
    if (baseXml == nullptr)
        return;
    std::mt19937 rng(seed);
    const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    static const char* const values[] = {"-1", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "99", "-99", "2147483647", "-2147483648", "4294967296",
                                         "1e308", "-1e308", "1e309", "nan", "inf", "-inf", "1e-320", "", "abc", "true", "false", "0.5", "-0.0", "1.0e40"};
    const juce::StringArray texts{juce::String::repeatedString(juce::String::fromUTF8("あ"), 20000), "../../evil", folder.getChildFile("nofile.wav").getFullPathName(),
                                  "CON", juce::String::fromUTF8("\xef\xbf\xbd\x01\x02"), "{}[]<>&"};
    // 属性の名前の一覧（よその要素の名前を付けてみる）
    juce::StringArray names;
    std::function<void(const juce::XmlElement&)> collectNames = [&](const juce::XmlElement& e) {
        for (int i = 0; i < e.getNumAttributes(); ++i)
            names.addIfNotAlreadyThere(e.getAttributeName(i));
        for (const auto* c : e.getChildIterator())
            collectNames(*c);
    };
    collectNames(*baseXml);
    const auto mutate = [&](juce::XmlElement& root) {
        for (int n = pick(1, 12); n > 0; --n) {
            std::vector<std::pair<juce::XmlElement*, juce::XmlElement*>> all;   // 要素と親
            std::function<void(juce::XmlElement&, juce::XmlElement*)> walk = [&](juce::XmlElement& e, juce::XmlElement* parent) {
                all.emplace_back(&e, parent);
                for (auto* c : e.getChildIterator())
                    walk(*c, &e);
            };
            walk(root, nullptr);
            auto* e = all[static_cast<size_t>(pick(0, static_cast<int>(all.size()) - 1))].first;
            juce::XmlElement* parent = nullptr;
            for (const auto& pair : all)
                if (pair.first == e)
                    parent = pair.second;
            const int op = pick(0, 9);
            if (op <= 5 && e->getNumAttributes() > 0) {
                const auto name = e->getAttributeName(pick(0, e->getNumAttributes() - 1));
                e->setAttribute(name, pick(0, 5) == 0 ? texts[pick(0, texts.size() - 1)] : juce::String(values[pick(0, static_cast<int>(std::size(values)) - 1)]));
            } else if (op == 6 && parent != nullptr) {
                parent->removeChildElement(e, true);
            } else if (op == 7 && parent != nullptr) {
                for (int k = pick(1, 50); k > 0; --k)
                    parent->addChildElement(new juce::XmlElement(*e));
            } else if (op == 8 && e->getNumAttributes() > 0) {
                e->removeAttribute(e->getAttributeName(pick(0, e->getNumAttributes() - 1)));
            } else if (!names.isEmpty()) {
                e->setAttribute(names[pick(0, names.size() - 1)], juce::String(values[pick(0, static_cast<int>(std::size(values)) - 1)]));
            }
        }
    };
    const auto now = [] { return juce::Time::getMillisecondCounterHiRes() / 1000.0; };
    int silent = 0, slow = 0, nonFinite = 0, brokenAfter = 0, loud = 0;
    double worst = 0.0;
    for (int round = 1; round <= rounds; ++round) {
        juce::XmlElement xml(*baseXml);
        mutate(xml);
        auto text = xml.toString();
        if (pick(0, 9) == 0)
            text = text.substring(0, pick(0, text.length()));   // 途中で切れたファイル
        // バックアップは元のまま・壊したもの・なし、のどれか
        const int backup = pick(0, 2);
        const auto place = [&] {
            sessionFile.replaceWithText(text);
            if (backup == 0)
                backupFile.replaceWithText(baseText);
            else if (backup == 1)
                backupFile.replaceWithText(text);
            else
                backupFile.deleteFile();
        };
        place();
        folder.getChildFile("last-input.xml").replaceWithText(text);
        driver.nonFinite.store(0);
        for (auto& peak : driver.outputPeak)
            peak.store(0.0f);
        double t0 = 0.0, opened = 0.0, drawn = 0.0;
        bool flowed = false;
        const auto openAndClose = [&] {
            t0 = now();
            AppCore core(folder, false);
            flowed = start(core);
            opened = now();
            {
                MainComponent main(core);
                main.setSize(1400, 900);
                for (int i = 0; i < 3; ++i)
                    main.refreshNow(0.1f);
                (void) main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
            }
            drawn = now();
            run(150);
            core.shutDown();
            return now() - t0;
        };
        double took = openAndClose();
        // 15 秒を超えた回は、同じ入力でもう一度開く。2 回とも遅いときだけ数える。
        // 関門の 3 回目で 2 回だけ 19〜24 秒かかったが、同じ入力を開き直すと 0.8 秒・同じ種の流し直しでも遅くならなかった（PC 側の一時的な重さ）
        juce::String firstSlow;
        if (took > 15.0) {
            firstSlow = "first " + juce::String(took, 1) + " s (open " + juce::String(opened - t0, 1) + " / screen " + juce::String(drawn - opened, 1) + " / close "
                        + juce::String(t0 + took - drawn, 1) + ")";
            std::printf("  round %d: %s, opening the same input again\n", round, firstSlow.toRawUTF8());
            place();
            took = openAndClose();
        }
        worst = juce::jmax(worst, took);
        float peak = 0.0f;
        for (auto& p : driver.outputPeak)
            peak = juce::jmax(peak, p.load());
        const auto after = juce::parseXML(sessionFile);
        const bool readable = after != nullptr && after->hasTagName(baseXml->getTagName());
        juce::StringArray problems;
        if (!flowed)
            problems.add("silent");
        if (took > 15.0)
            problems.add("slow " + juce::String(took, 1) + " s (open " + juce::String(opened - t0, 1) + " / screen " + juce::String(drawn - opened, 1) + " / close "
                         + juce::String(t0 + took - drawn, 1) + ")");
        else if (took > 5.0) {   // 数えないが、どこに時間を使ったかを出して入力も残す
            std::printf("  round %d: %.1f s (open %.1f / screen %.1f / close %.1f)\n", round, took, opened - t0, drawn - opened, t0 + took - drawn);
            keep.createDirectory();
            folder.getChildFile("last-input.xml").copyFileTo(keep.getChildFile("round-" + juce::String(round) + "-over5s.xml"));
        }
        if (driver.nonFinite.load() > 0)
            problems.add("nan " + juce::String(driver.nonFinite.load()));
        if (peak > 4.0f)
            problems.add("loud " + juce::String(peak, 2));
        if (!readable)
            problems.add("save not readable");
        silent += flowed ? 0 : 1;
        slow += took > 15.0 ? 1 : 0;
        nonFinite += driver.nonFinite.load() > 0 ? 1 : 0;
        loud += peak > 4.0f ? 1 : 0;
        brokenAfter += readable ? 0 : 1;
        if (!problems.isEmpty()) {
            keep.createDirectory();
            folder.getChildFile("last-input.xml").copyFileTo(keep.getChildFile("round-" + juce::String(round) + ".xml"));
            std::printf("  round %d: %s\n", round, problems.joinIntoString(", ").toRawUTF8());
        }
        if (round % 25 == 0)
            std::printf("  %d 回（一番長い 1 回 %.1f 秒）\n", round, worst);
    }
    check(silent == 0, "壊したセーブデータでも音が流れる", std::to_string(silent) + " 回");
    check(nonFinite == 0, "壊したセーブデータでも出力に NaN や無限大を出さない", std::to_string(nonFinite) + " 回");
    check(loud == 0, "壊したセーブデータでも出力が 4 倍（+12 dB）を超えない", std::to_string(loud) + " 回");
    check(slow == 0, "壊したセーブデータでも 1 回 15 秒以内に開いて閉じる", std::to_string(slow) + " 回");
    check(brokenAfter == 0, "閉じた後のセーブデータは読める形", std::to_string(brokenAfter) + " 回");
    if (keep.isDirectory())
        std::printf("  問題が出た入力と 5 秒を超えた入力：%s\n", keep.getFullPathName().toRawUTF8());
    folder.deleteRecursively();
}

// セーブデータに書いてあるトラックの名前は 100 文字までで読む（名前の小窓と同じ上限）。
// 関門の 3 回目の壊したセーブデータの試験で、2 万字の名前だと画面を作るのに 8 秒かかった
void longNamesFromSave()
{
    std::puts("セーブデータのトラックの名前の長さ");
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-long-names");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 5000), "試験の前提：音が流れる");
        core.addSlot(SlotSend);
        core.addSlot(SlotInput);
        run(200);
        core.shutDown();
    }
    const auto sessionFile = folder.getChildFile("session.xml");
    auto xml = juce::parseXML(sessionFile);
    int named = 0;
    const auto longName = juce::String::repeatedString(ja("あ"), 20000);
    if (xml != nullptr)
        if (auto* sends = xml->getChildByName("SENDS"))
            for (auto* x : sends->getChildWithTagNameIterator("SEND")) {
                x->setAttribute("name", longName + juce::String(named));
                ++named;
            }
    check(named >= 2, "試験の前提：トラックが 2 つある", std::to_string(named));
    if (xml != nullptr)
        xml->writeTo(sessionFile);
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 5000), "試験の前提：音が流れる（2 回目）");
        int longest = 0;
        bool kept = true;
        for (const auto& t : core.sends()) {
            longest = std::max(longest, t.name.length());
            kept = kept && t.name == longName.substring(0, 100);
        }
        check(longest <= 100, "セーブデータの名前は 100 文字までで読む", std::to_string(longest));
        check(kept, "頭の 100 文字は残す");
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        {
            MainComponent main(core);
            main.setSize(1400, 900);
            for (int i = 0; i < 3; ++i)
                main.refreshNow(0.1f);
            (void) main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
        }
        const double took = (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0;
        check(took < 3.0, "長い名前を書いたセーブデータでも画面はすぐ出る（3 秒未満）", juce::String(took, 2).toStdString() + " 秒");
        core.shutDown();
    }
    folder.deleteRecursively();
}

// 壊したセーブデータの試験で見つかった入力を、バックアップの 3 通り（元のまま・同じ壊れ方・なし）で開き直し、
// 開く・画面・閉じるの時間を測る（関門の 3 回目で 15 秒を超えた回を調べる）。AppCore を使うので、ミキサーを閉じてから
void fuzzSavesReplay(const juce::File& input, int times)
{
    std::printf("壊したセーブデータを開き直す：%s（バックアップ 3 通りを %d 回ずつ）\n", input.getFileName().toRawUTF8(), times);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-fuzz-replay");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    driver.inputValue[0].store(0.25f);
    const auto start = [&](AppCore& core) {
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        return waitFor([&] { return core.health().blocks > 20; }, 5000);
    };
    {
        AppCore core(folder, false);
        check(start(core), "試験の前提：音が流れる");
        for (const int kind : {SlotSend, SlotInput, SlotPad, SlotJukebox, SlotApp, SlotSend})
            core.addSlot(kind);
        for (int id = 0; id < 11; ++id)
            core.setTrackColour(id, id);
        run(200);
        core.shutDown();
    }
    const auto sessionFile = folder.getChildFile("session.xml");
    const auto backupFile = folder.getChildFile("session.backup.xml");
    const auto baseText = sessionFile.loadFileAsString();
    const auto text = input.loadFileAsString();
    check(text.isNotEmpty(), "試験の前提：入力が読める", input.getFullPathName().toStdString());
    const auto now = [] { return juce::Time::getMillisecondCounterHiRes() / 1000.0; };
    double worst = 0.0;
    static const char* const kinds[] = {"backup = original", "backup = same broken", "no backup"};
    for (int backup = 0; backup < 3; ++backup)
        for (int n = 0; n < times; ++n) {
            sessionFile.replaceWithText(text);
            if (backup == 0)
                backupFile.replaceWithText(baseText);
            else if (backup == 1)
                backupFile.replaceWithText(text);
            else
                backupFile.deleteFile();
            const double t0 = now();
            double opened = 0.0, drawn = 0.0;
            bool flowed = false;
            {
                AppCore core(folder, false);
                flowed = start(core);
                opened = now();
                {
                    MainComponent main(core);
                    main.setSize(1400, 900);
                    for (int i = 0; i < 3; ++i)
                        main.refreshNow(0.1f);
                    (void) main.createComponentSnapshot(main.getLocalBounds(), true, 1.0f);
                }
                drawn = now();
                run(150);
                core.shutDown();
            }
            const double took = now() - t0;
            worst = juce::jmax(worst, took);
            std::printf("  %s #%d: %.1f s (open %.1f / screen %.1f / close %.1f)%s\n", kinds[backup], n + 1, took, opened - t0, drawn - opened, t0 + took - drawn,
                        flowed ? "" : "  silent");
        }
    check(worst <= 15.0, "見つかった入力でも 1 回 15 秒以内に開いて閉じる", juce::String(worst, 1).toStdString() + " 秒");
    folder.deleteRecursively();
}

// 機材がないので飛ばした試験の数。合格の数とは別に数えて最後に出す（最終チェック 1 回目の H7）
int g_skipped = 0;

// 別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）。VB-CABLE の CABLE Input へ音を出して、CABLE Output を別の入力で受け取る。
// 本体のコールバックを通して配信の音に届くかを見る（2026-11-17 のアプリの列の無音の反省）。
// 別の Windows の入力デバイスへ替える試験は、ふだんは仮想の機材（VB-Audio のケーブル）だけを開く。本物の機材を開くと、
// Bluetooth のヘッドセットなら通話の形に替わってほかの音も悪くなる。本物を開くのは realDevice のときだけ（test_app --windows-input-real。
// ミキサーを閉じてから流す組で、記録に【本物の入力デバイスを開く】の印を付ける・最終チェック 1 回目の H7）
void windowsInput2142(bool realDevice = false)
{
    std::puts(realDevice ? "別の入力の Windows の入力デバイスとずれ調整（本体のコールバック・仕様書 2.142）【本物の入力デバイスを開く】"
                         : "別の入力の Windows の入力デバイスとずれ調整（本体のコールバック・仕様書 2.142）");
    // 名前で組を見分ける（2.79 の決まり）
    check(AppCore::comesBackFrom("CABLE Output (VB-Audio Virtual Cable)", "CABLE Input (VB-Audio Virtual Cable)"), "VB-CABLE の組を見分ける");
    check(AppCore::comesBackFrom("Voicemeeter Out B1 (VB-Audio Voicemeeter VAIO)", "Voicemeeter Input (VB-Audio Voicemeeter VAIO)"), "Voicemeeter の組を見分ける");
    check(AppCore::comesBackFrom("Line 1 (Virtual Audio Cable)", "Line 1 (Virtual Audio Cable)") && !AppCore::comesBackFrom("Line 2 (Virtual Audio Cable)", "Line 1 (Virtual Audio Cable)"),
          "Virtual Audio Cable は名前全体で見分ける");
    check(AppCore::comesBackFrom(ja("ステレオ ミキサー (Realtek(R) Audio)"), ja("スピーカー (Realtek(R) Audio)")), "ステレオ ミキサーは同じ機材の出力と組");
    // 2026-11-21 の検査：かっこの中に (R) があっても、最後の閉じかっこと対になる所から読む。前は「R) Audio」になってほかの機材とも組にした
    check(!AppCore::comesBackFrom(ja("ステレオ ミキサー (Realtek(R) Audio)"), ja("スピーカー (2- Realtek(R) Audio)")) &&
              !AppCore::comesBackFrom(ja("ステレオ ミキサー (Realtek(R) Audio)"), "Speakers (Intel(R) Display Audio)"),
          "ステレオ ミキサーは (R) の入った別の機材の出力と組にしない");
    check(!AppCore::comesBackFrom(ja("マイク (Realtek(R) Audio)"), ja("スピーカー (Realtek(R) Audio)")) && !AppCore::comesBackFrom("Analog (1+2) (RME Babyface Pro)", "Analog (1+2) (RME Babyface Pro FS)"),
          "ほかの入力は組にしない");
    juce::String cableIn, cableInName, cableOut, cableOutName;
    for (const auto& e : PcCapture::listEndpoints(eRender))
        if (e.name.startsWithIgnoreCase("CABLE Input")) {
            cableIn = e.id;
            cableInName = e.name;
        }
    for (const auto& e : PcCapture::listEndpoints(eCapture))
        if (e.name.startsWithIgnoreCase("CABLE Output")) {
            cableOut = e.id;
            cableOutName = e.name;
        }
    if (cableIn.isEmpty() || cableOut.isEmpty()) {
        std::puts("  SKIP VB-CABLE がないので本物の音の試験は飛ばします");
        ++g_skipped;
        return;
    }
    // CABLE Input へ −30 dBFS の 1 kHz を出し続ける
    std::atomic<bool> stopTone{false};
    PcRender render;
    render.start();
    render.setInputFormat(48000.0, 256);
    render.setEndpoint(cableIn);
    std::thread tone([&] {
        std::vector<float> out(256);
        double phase = 0.0, next = PcCapture::qpcSeconds();
        while (!stopTone.load()) {
            for (auto& v : out) {
                v = static_cast<float>(0.0316 * std::sin(phase));
                phase += 2.0 * juce::MathConstants<double>::pi * 1000.0 / 48000.0;
            }
            render.push(out.data(), out.data(), 256, PcCapture::qpcSeconds());
            next += 256.0 / 48000.0;
            while (PcCapture::qpcSeconds() < next)
                Sleep(1);
        }
    });
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("unleashing-test-windows-input");
    folder.deleteRecursively();
    folder.createDirectory();
    FakeDriver driver;
    int slot = -1;
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：音が流れる");
        core.setOkeDirect(true);   // PC の音は既定の再生デバイス。CABLE Input を OBS 以外の出力に使えるように
        core.addSlot(SlotInput);
        for (const auto& s : core.sends())
            if (s.kind == SlotInput)
                slot = s.index;
        check(slot >= 0, "試験の前提：別の入力を足せる");
        if (slot < 0)
            return;
        core.refreshOkeInputs();
        auto list = core.slotInputs(slot);
        const int at = list.items.indexOf(cableOutName);
        check(at > 0 && !list.sections.empty() && list.sections[0].title == ja("Windows の入力デバイス") && list.sections[0].before <= at, "Windows の入力デバイスが見出しの下に並ぶ",
              list.items.joinIntoString(" | ").toStdString());
        core.selectSlotInput(slot, at);
        const auto& sent = core.controllerForTest().send(slot);
        check(sent.winInput == cableOut && sent.winInputName == cableOutName && sent.asioChannel < 0, "選ぶと Windows の入力デバイスとして覚える");
        check(core.slotInputs(slot).selected == at, "一覧でも選ばれている");
        check(waitFor([&] { return core.windowsInputConnected(slot); }, 4000), "受け取りがつながる");
        run(1500);
        float master = 0.0f;
        const double start = PcCapture::qpcSeconds();
        while (PcCapture::qpcSeconds() - start < 1.0) {
            run(20);
            master = std::max(master, core.readMeters().masterL);
        }
        check(master > 0.01f, "CABLE Input に出した音が別の入力から配信の音に届く（本体のコールバック）", std::to_string(master));
        check(core.engineForTest().slotWindowsNow(slot) && core.engineForTest().windowsInput(slot).stats().stamped, "音のスレッドは Windows の時刻で読んでいる");
        check(core.slotInputProblem(slot).isEmpty(), "つながっていれば理由は出ない", core.slotInputProblem(slot).toStdString());
        // ずれ調整
        core.setSlotTrimMs(slot, 40);
        check(core.slotTrimMs(slot) == 40 && core.engineForTest().params.slotTrim[static_cast<size_t>(slot)].load() == 1920, "ずれ調整 +40 ms を音のスレッドへサンプルで渡す",
              std::to_string(core.engineForTest().params.slotTrim[static_cast<size_t>(slot)].load()));
        core.setSlotTrimMs(slot, 999);
        check(core.slotTrimMs(slot) == 300, "＋300 ms で止まる");
        core.setSlotTrimMs(slot, -40);
        // ループ：OBS 以外の出力を CABLE Input にすると、CABLE Output は受け取らない
        const auto outs = core.extraOutputs();
        const int cable = outs.items.indexOf(cableInName);
        check(cable > 0, "試験の前提：OBS 以外の出力に CABLE Input を選べる", outs.items.joinIntoString(" | ").toStdString());
        if (cable > 0) {
            core.selectExtraOutput(cable);
            run(300);
            check(core.slotInputProblem(slot) == ja("ループになるので受け取りません"), "ループになるので受け取らないと欄に出る", core.slotInputProblem(slot).toStdString());
            check(waitFor([&] { return !core.windowsInputRunning(slot); }, 3000), "受け取りを止める");
            core.selectExtraOutput(0);
            run(300);
            check(core.slotInputProblem(slot).isEmpty() && waitFor([&] { return core.windowsInputConnected(slot); }, 4000), "出力を外すとまた受け取る");
        }
        // 前のセーブデータで ON にしていた内蔵リバーブは読むと OFF（2.142）
        core.engineForTest().params.stripFx[static_cast<size_t>(stripFxOfSlot(slot))].reverbOn.store(true);
        core.controllerForTest().markDirty();
        check(core.hotkeyRows().size() > 0, "試験の前提：ホットキーの一覧がある");
        bool reverbRow = false;
        for (const auto& row : core.hotkeyRows())
            reverbRow = reverbRow || (row.id >= ui::kHotkeySlotReverb && row.id < ui::kHotkeySlotReverb + kMaxSends);
        check(!reverbRow, "ホットキーの一覧に別の入力の内蔵リバーブがない");
    }
    {
        AppCore core(folder, false);
        core.deviceFactoryForTest = [&] { return new RateDevice(driver); };
        core.startUp(false);
        check(waitFor([&] { return core.health().blocks > 20; }, 3000), "試験の前提：開き直して音が流れる");
        const auto& s = core.controllerForTest().send(slot);
        check(s.exists && s.kind == SlotInput && s.winInput == cableOut && s.winInputName == cableOutName && s.trimMs == -40, "開き直しても Windows の入力デバイスとずれ調整が残る",
              (s.winInputName + " " + juce::String(s.trimMs)).toStdString());
        check(!core.engineForTest().params.stripFx[static_cast<size_t>(stripFxOfSlot(slot))].reverbOn.load(), "別の入力の内蔵リバーブは OFF で読む");
        check(waitFor([&] { return core.windowsInputConnected(slot); }, 4000), "開き直しても受け取る");
        const auto trimNow = [&] { return core.engineForTest().params.slotTrim[static_cast<size_t>(slot)].load(); };
        const auto selectCable = [&] {
            core.refreshOkeInputs();
            core.selectSlotInput(slot, core.slotInputs(slot).items.indexOf(cableOutName));
        };
        const auto gate = [&] { return core.engineForTest().windowsGateForTest(slot); };
        check(trimNow() == -1920 && waitFor([&] { return gate() == 1.0f; }, 3000), "受け取っている間はずれ調整を渡し、受け口の出口も開いている", std::to_string(trimNow()) + " / " + std::to_string(gate()));
        // 2026-11-21 の検査：音を受け取っていない間（「なし」）は、ずれ調整で配信の音全体を遅らせない。値は残る
        core.selectSlotInput(slot, 0);
        check(core.controllerForTest().send(slot).trimMs == -40 && trimNow() == 0, "「なし」の間はずれ調整を音のスレッドへ渡さない（値は残る）", std::to_string(trimNow()));
        selectCable();
        check(trimNow() == -1920 && waitFor([&] { return core.windowsInputConnected(slot) && gate() == 1.0f; }, 4000), "選び直すとまたずれ調整を渡して、受け口が読み始めてから出口を開く",
              std::to_string(trimNow()) + " / " + std::to_string(gate()));
        // 2026-11-21 の検査：別の Windows の入力デバイスへ替えると、新しいデバイスの音が届くまで受け口の出口を閉じる。戻しても同じ。
        // 替える先はふだんは仮想の機材だけ（最終チェック 1 回目の H7）
        const auto isVirtual = [](const juce::String& name) { return name.containsIgnoreCase("VB-Audio") || name.startsWithIgnoreCase("CABLE"); };
        juce::String other;
        for (int i = 0; i < core.slotInputs(slot).items.size() && other.isEmpty(); ++i) {
            const auto name = core.slotInputs(slot).items[i];
            if (i >= core.slotInputs(slot).sections[0].before && name != cableOutName && (realDevice || isVirtual(name)))
                other = name;
        }
        if (other.isEmpty()) {
            std::puts(realDevice ? "  SKIP CABLE Output のほかに Windows の入力デバイスがないので、替える試験は飛ばします"
                                 : "  SKIP CABLE Output のほかに仮想の入力デバイスがないので、替える試験は飛ばします（本物の機材へ替える試験は test_app --windows-input-real）");
            ++g_skipped;
        } else {
            if (realDevice)
                std::printf("  【本物の入力デバイスを開く】%s\n", other.toRawUTF8());
            core.selectSlotInput(slot, core.slotInputs(slot).items.indexOf(other));
            check(waitFor([&] { return gate() == 0.0f; }, 500), "別の Windows の入力デバイスへ替えると受け口の出口を閉じる", other.toStdString());
            run(400);
            selectCable();
            check(waitFor([&] { return gate() == 0.0f; }, 500) && waitFor([&] { return core.windowsInputConnected(slot) && gate() == 1.0f; }, 4000), "CABLE Output へ戻すと、閉じてから受け口が読み始めたところで開く",
                  std::to_string(gate()));
            float master = 0.0f;
            const double start = PcCapture::qpcSeconds();
            while (PcCapture::qpcSeconds() - start < 1.0) {
                run(20);
                master = std::max(master, core.readMeters().masterL);
            }
            check(master > 0.01f, "戻した後も CABLE Input に出した音が配信の音に届く", std::to_string(master));
        }
        // ASIO の入力へ戻すと Windows の受け取りは止まる
        core.selectSlotInput(slot, 1);
        check(core.controllerForTest().send(slot).winInput.isEmpty() && core.controllerForTest().send(slot).asioChannel == 0, "ASIO の入力へ戻せる");
        check(waitFor([&] { return !core.windowsInputRunning(slot); }, 3000), "ASIO へ戻すと Windows の受け取りを止める");
    }
    stopTone.store(true);
    tone.join();
    render.setEndpoint({});
    render.stop();
    folder.deleteRecursively();
}

int main(int argc, char** argv)
{
    useWorkTemp();
    if (argc >= 3 && std::string(argv[1]) == "--probe-audio")
        return probeAudio(juce::File(juce::String::fromUTF8(argv[2])));
    // AppCore は VST を調べるときに自分自身を子プロセスとして起動する
    if (argc >= 4 && std::string(argv[1]) == "--scan-one") {
        juce::ScopedJuceInitialiser_GUI init;
        PluginHost host;
        return host.runScanChild(juce::String::fromUTF8(argv[2]), juce::File(juce::String::fromUTF8(argv[3])));
    }
    SetConsoleOutputCP(CP_UTF8);
    if (argc >= 5 && std::string(argv[1]) == "--pc-app-tone")
        return pcAppTone(std::atof(argv[2]), std::atof(argv[3]), std::atof(argv[4]), argc >= 6);
    if (argc >= 3 && std::string(argv[1]) == "--pc-apps-lag")
        return pcAppsLag(std::atof(argv[2]));
    if (argc >= 4 && std::string(argv[1]) == "--wasapi-lo") {
        juce::ScopedJuceInitialiser_GUI init;
        return wasapiLo(juce::String::fromUTF8(argv[2]), std::atoi(argv[3]));
    }
    if (argc >= 5 && std::string(argv[1]) == "--pc-app-parent")
        return pcAppParent(std::atof(argv[2]), std::atof(argv[3]), std::atof(argv[4]));
    if (argc >= 2 && std::string(argv[1]) == "--wasapi-latency")
        return wasapiLatency();
    if (argc >= 5 && std::string(argv[1]) == "--leak-probe") {
        juce::ScopedJuceInitialiser_GUI init;
        return leakProbe(juce::String::fromUTF8(argv[2]), std::atoi(argv[3]), std::atoi(argv[4]), argc >= 6 ? juce::String::fromUTF8(argv[5]) : juce::String("-48,-42,-36,-30,-24"),
                         argc >= 7 ? std::atoi(argv[6]) : 4, argc >= 8 ? juce::File(juce::String::fromUTF8(argv[7])) : juce::File());
    }
    if (argc >= 3 && std::string(argv[1]) == "--try-driver") {
        juce::ScopedJuceInitialiser_GUI init;
        const int code = tryDriver(juce::String::fromUTF8(argv[2]), argc >= 4 ? std::atoi(argv[3]) : 20);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
        return code;
    }
    juce::ScopedJuceInitialiser_GUI init;
    Look look;
    juce::LookAndFeel::setDefaultLookAndFeel(&look);
    // 保存はその場で書く。保存の直後にファイルを読む前からの試験のため。裏で書く形は saveWriter2124 で確かめる（仕様書 2.124）
    SaveWriter::writeInPlaceForTests.store(true);
    // 再生デバイスごとに受け取れるかを見る。受け取るだけなので音は出ない
    if (argc >= 2 && std::string(argv[1]) == "--capture-status") {
        for (const auto& e : PcCapture::listEndpoints()) {
            PcInput input;
            PcCapture capture;
            capture.setOutputFormat(48000.0, 256);
            capture.setEndpoint(e.id);
            capture.start(input);
            waitFor([&] { return capture.status() != PcCapture::Status::NotSelected; }, 3000);
            run(300);
            std::printf("%d  %s\n", static_cast<int>(capture.status()), e.name.toRawUTF8());
            std::fflush(stdout);
            capture.stop();
        }
        TerminateProcess(GetCurrentProcess(), 0);
    }
    // 0.32 で足した分だけを流す（確かめるとき）
    // データの扱いの試験だけ（VST の一覧の読み戻しを含む）
    if (argc >= 2 && std::string(argv[1]) == "--data-audit") {
        dataAudit();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 初回の小窓と測定だけを流す（確かめるとき・仕様書 2.95）
    if (argc >= 2 && std::string(argv[1]) == "--setup-measure") {
        setupAndMeasure();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--new-032") {
        pcAppVolumesCore();
        outputColumnsCore();
        slotTargetsCore();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // アプリ毎の選択だけを流す（確かめるとき）
    // 0.32 に入れた v0.33 の案だけを流す（確かめるとき）
    if (argc >= 2 && std::string(argv[1]) == "--v033") {
        v033Core();
        v033Mp3Core();
        v033PhonesCore();
        v033VideoLagCore();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--windows-input") {
        windowsInput2142();
        std::printf("\n飛ばした試験 %d（機材がない）\n合格 %d / 不合格 %d\n", g_skipped, g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 本物の Windows の入力デバイスへ替える試験（最終チェック 1 回目の H7）。この PC の本物の機材を開くので、ミキサーを閉じてから流す組だけで流す
    if (argc >= 2 && std::string(argv[1]) == "--windows-input-real") {
        windowsInput2142(true);
        std::printf("\n飛ばした試験 %d（機材がない）\n合格 %d / 不合格 %d\n", g_skipped, g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--app-column-real") {
        appColumnReal();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--ids2146-device") {
        ids2146Device();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 最終チェック 1 回目の B の組（音と機材）で足した試験だけを流す（確かめるとき）
    if (argc >= 2 && std::string(argv[1]) == "--final-1b") {
        v033PhonesCore();
        unusableRate();
        ids2146Device();
        measureCancelRestart();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 最終チェック 1 回目の C の組（画面）で足した試験だけを流す（確かめるとき）。AppCore とホットキーを使うので、ミキサーを閉じてから
    if (argc >= 2 && std::string(argv[1]) == "--final-1c") {
        retryMovedOnlyOnce();
        noKeysAfterShutDown();
        inputNamesMatchLists<AppCore>();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 最終チェック 1 回目の D の組（PC とファイル）で足した試験だけを流す（確かめるとき）。AppCore を使うので、ミキサーを閉じてから
    if (argc >= 2 && std::string(argv[1]) == "--final-1d") {
        tapeMachine();
        startupAndTray();
        micRelay();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 最終チェック 1 回目の E の組（試験と重複）で足した試験だけを流す（確かめるとき）。AppCore を使うので、ミキサーを閉じてから
    if (argc >= 2 && std::string(argv[1]) == "--final-1e") {
        mutesOneWay();
        processListShared();
        auditDevices();
        ids2146App();
        ids2146Device();
        windowsInput2142();
        std::printf("\n飛ばした試験 %d（機材がない）\n合格 %d / 不合格 %d\n", g_skipped, g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 保存の係だけを何度も流す（関門の 4 回目の ASan の版で 1 回落ちた分）。AppCore も機材も使わない
    if (argc >= 3 && std::string(argv[1]) == "--save-writer-loop") {
        const int times = std::max(1, std::atoi(argv[2]));
        int failedRounds = 0;
        for (int i = 0; i < times; ++i) {
            const int before = g_fail;
            saveWriterQueue2124();
            if (g_fail != before) {
                ++failedRounds;
                std::printf("  %d 回目で不合格\n", i + 1);
            }
        }
        std::printf("\n%d 回のうち不合格の回 %d\n合格 %d / 不合格 %d\n", times, failedRounds, g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // セーブデータのトラックの名前の長さだけ。AppCore を使うので、ミキサーを閉じてから
    if (argc >= 2 && std::string(argv[1]) == "--long-names") {
        longNamesFromSave();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 計算の段でやめて測り直す試験だけ（B3）。AppCore を使うので、ミキサーを閉じてから
    if (argc >= 2 && std::string(argv[1]) == "--measure-restart") {
        measureCancelRestart();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 壊したセーブデータの試験で見つかった入力を開き直す（ファイルをいくつでも渡す）
    if (argc >= 3 && std::string(argv[1]) == "--fuzz-saves-replay") {
        for (int i = 2; i < argc; ++i)
            fuzzSavesReplay(juce::File(juce::String(argv[i])), 2);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--fuzz-saves") {
        fuzzSaves(argc >= 3 ? std::atoi(argv[2]) : 200, argc >= 4 ? static_cast<unsigned>(std::atoi(argv[3])) : 1u);
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 曲と効果音のファイルの読み方だけ（AppCore を開かない。再検査の後戻り 3）
    if (argc >= 2 && std::string(argv[1]) == "--bgm-files") {
        testBgmFiles();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--ids2146") {
        ids2146App();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    if (argc >= 2 && std::string(argv[1]) == "--flow") {
        flow(juce::File("C:\\Program Files\\Common Files\\VST3\\StreamExpander.vst3"));
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    // 画面の時計の重さを測る（最適化の前と後を比べるとき）
    if (argc >= 2 && std::string(argv[1]) == "--bench-ui") {
        const int code = benchUi();
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    }
    if (argc >= 2 && std::string(argv[1]) == "--pc-apps-only") {
        pcAppsCore();
        pcAppsReal();
        std::printf("\n合格 %d / 不合格 %d\n", g_pass, g_fail);
        std::fflush(stdout);
        TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);
    }
    ids2146App();
    ids2146Device();
    testBgmFiles();
    testPlaylist();
    testPadFiles();
    testRenderReal();
    hangRecord();
    followDeviceRate();
    slowFailingDevice();
    unusableRate();
    trimRange();
    driverXrunsAfterReopen();
    setupAndMeasure();
    measureCancelRestart();
    longNamesFromSave();
    micRelayNotAllowed();
    micRelay();
    keepMutes();
    startValues297();
    keep298();
    keyHook2101();
    micMuteKeys2123();
    saveWriter2124();
    padOverlap2126();
    newDefaults2136();
    trackColours();
    oldExtraWithInputs();
    startupAndTray();
    auditDevices();
    filterPosition();
    tapeMachine();
    skinAndRecorderSettings();
    v033Core();
    v033Mp3Core();
    v033PhonesCore();
    v033VideoLagCore();
    monitorKeys();
    dataAudit();
    fixes031();
    slotSourceMoves();
    voiceInputsAcrossSaves();
    dataRound4();
    pcAppsCore();
    pcAppVolumesCore();
    outputColumnsCore();
    slotTargetsCore();
    pcAppsReal();
    appColumnReal();
    windowsInput2142();
    retryMovedOnlyOnce();
    noKeysAfterShutDown();
    inputNamesMatchLists<AppCore>();
    mutesOneWay();
    processListShared();
    const juce::File sample(juce::String::fromUTF8(argc >= 2 ? argv[1] : "C:\\Program Files\\Common Files\\VST3\\StreamExpander.vst3"));
    if (sample.exists()) {
        flow(sample);
        reopen();
        oldBgmSave();
    } else
        std::printf("見本の VST がないので飛ばします: %s\n", sample.getFullPathName().toRawUTF8());
    juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    std::printf("\n飛ばした試験 %d（機材がない）\n合格 %d / 不合格 %d\n", g_skipped, g_pass, g_fail);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_fail == 0 ? 0 : 1);   // VST によっては終了で固まる
    return g_fail == 0 ? 0 : 1;
}
