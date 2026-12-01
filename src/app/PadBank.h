// ポン出しの音を読み込む部分（仕様書 5.10）。ファイルを丸ごとメモリへ展開して、機材のレートへ変換してから音の中心へ渡す。
// 読むのは別のスレッドで行うので、画面も音も止まらない。入れ替えた古い音は、音のスレッドが手放してから消す。
#pragma once

#include <JuceHeader.h>
#include "Lang.h"

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <new>
#include <vector>

#include "../core/MixerEngine.h"
#include "../core/VariableResampler.h"
#include "BgmReader.h"
#include "LoudnessScan.h"

namespace unleashing {

class PadBank {
public:
    static constexpr double kLongestSeconds = 60.0;

    // 試験用。1 つのファイルを本体と同じ形で読む（仕様書 2.76）
    static std::unique_ptr<PadSound> loadForTest(const juce::String& path, double rate, juce::String& problem)
    {
        juce::String hint;
        return load(path, rate, problem, nullptr, hint);
    }

    struct Info {
        juce::String path;
        juce::String problem;   // 空なら問題なし
        bool ready = false;
        juce::String hint;      // 大きさを揃える倍率の説明（仕様書 2.65）
    };

    explicit PadBank(MixerEngine& engine, LoudnessCache* loudness = nullptr) : engine_(engine), loudness_(loudness) {}

    ~PadBank()
    {
        alive_->store(false);
        pool_.removeAllJobs(true, 8000);
    }

    // 画面のスレッドから呼ぶ
    void setFile(int slot, int pad, const juce::String& path)
    {
        auto& e = entry(slot, pad);
        if (e.path == path)
            return;
        e.path = path;
        e.problem.clear();
        e.hint.clear();
        ++e.generation;
        install(slot, pad, nullptr);
        if (path.isNotEmpty())
            startLoading(slot, pad);
    }

    // 機材のレートが変わったら読み直す
    void setRate(double rate)
    {
        if (rate == rate_ || rate <= 0.0)
            return;
        rate_ = rate;
        for (int s = 0; s < kMaxSends; ++s)
            for (int p = 0; p < PadPlayer::kPads; ++p)
                if (entry(s, p).path.isNotEmpty()) {
                    ++entry(s, p).generation;
                    install(s, p, nullptr);   // 読み直す間に古い音を違う速さで鳴らさない
                    startLoading(s, p);
                }
    }

    // 同じファイルをもう一度読む。使えなかったファイルを戻してから選び直したときに使う
    void reload(int slot, int pad)
    {
        auto& e = entry(slot, pad);
        if (e.path.isEmpty())
            return;
        e.problem.clear();
        ++e.generation;
        install(slot, pad, nullptr);
        startLoading(slot, pad);
    }

    Info info(int slot, int pad) const
    {
        const auto& e = entries_[static_cast<size_t>(slot)][static_cast<size_t>(pad)];
        return {e.path, e.problem, e.sound != nullptr, e.hint};
    }

    // 定期的に呼ぶ。手放された古い音を消す
    void collect(double now)
    {
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [now](const Retired& r) { return now - r.at > kRetireSeconds; }), retired_.end());
    }

    // 読み込みが全部終わったか。試験で使う
    bool idle() const { return pool_.getNumJobs() == 0 && pending_.load() == 0; }

private:
    static constexpr double kRetireSeconds = 2.0;

    struct Entry {
        juce::String path;
        juce::String problem;
        juce::String hint;
        std::unique_ptr<PadSound> sound;
        int generation = 0;
    };
    struct Retired {
        std::unique_ptr<PadSound> sound;
        double at = 0.0;
    };

    Entry& entry(int slot, int pad) { return entries_[static_cast<size_t>(slot)][static_cast<size_t>(pad)]; }

    void install(int slot, int pad, std::unique_ptr<PadSound> sound)
    {
        auto& e = entry(slot, pad);
        // 鳴っている音は短く絞ってから外す。いきなり切るとクリックになる。音のスレッドが動いていなければ長くは待たない
        auto& pads = engine_.pads(slot);
        if (e.sound != nullptr && pads.sounding(pad)) {
            pads.stop(pad);
            for (int t = 0; t < 60 && pads.sounding(pad); ++t)
                juce::Thread::sleep(1);
        }
        pads.setSound(pad, sound.get());
        if (e.sound != nullptr)
            retired_.push_back({std::move(e.sound), juce::Time::getMillisecondCounterHiRes() * 0.001});
        e.sound = std::move(sound);
    }

    void startLoading(int slot, int pad)
    {
        auto& e = entry(slot, pad);
        const auto path = e.path;
        const int generation = e.generation;
        const double rate = rate_;
        auto alive = alive_;
        auto* cache = loudness_;
        pending_.fetch_add(1);
        pool_.addJob([this, alive, slot, pad, path, generation, rate, cache] {
            juce::String problem, hint;
            std::unique_ptr<PadSound> sound;
            // 長い音を何本も入れるとメモリが足りないことがある。本体を落とさずに、その行だけ使えなくする（仕様書 5.10）
            try {
                sound = load(path, rate, problem, cache, hint);
            } catch (const std::bad_alloc&) {
                sound.reset();
                problem = lang::tr("メモリが足りません");
            } catch (const std::exception&) {
                // 壊れたファイルで変換の表の大きさが溢れたときなど。その行だけ使えなくする（最終チェック 1 回目の C7）
                sound.reset();
                problem = lang::tr("読めませんでした");
            }
            auto* raw = sound.release();
            const bool posted = juce::MessageManager::callAsync([this, alive, slot, pad, generation, raw, problem, hint] {
                std::unique_ptr<PadSound> owned(raw);
                if (!alive->load())
                    return;
                pending_.fetch_sub(1);
                auto& target = entry(slot, pad);
                if (target.generation != generation)
                    return;   // 読んでいる間に別の曲を選んだ
                target.problem = problem;
                target.hint = hint;
                install(slot, pad, std::move(owned));
            });
            if (!posted) {
                delete raw;
                pending_.fetch_sub(1);
            }
        });
    }

    static std::unique_ptr<PadSound> load(const juce::String& path, double rate, juce::String& problem, LoudnessCache* cache, juce::String& hint)
    {
        const juce::File file(path);
        if (!file.existsAsFile()) {
            problem = lang::tr("見つかりません");
            return nullptr;
        }
        if (BgmReader::needsMissingDecoder(file)) {
            problem = lang::tr("この Windows では m4a と aac を読めません");
            return nullptr;
        }
        juce::AudioFormatManager formats;
        BgmReader::registerFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        // 頭の壊れたファイルのとんでもないレートは読まない（最終チェック 1 回目の C7。BGM と同じ範囲）
        if (reader == nullptr || reader->lengthInSamples <= 0 || !BgmReader::rateUsable(reader->sampleRate) || reader->numChannels < 1) {
            problem = lang::tr("読めませんでした");
            return nullptr;
        }
        if (static_cast<double>(reader->lengthInSamples) / reader->sampleRate > kLongestSeconds) {
            problem = lang::tr("長すぎます（60 秒まで）");
            return nullptr;
        }
        // 長さが見積もりのファイルがある（目次のない可変ビットレートの mp3）。Windows の読み手は読みながら本当の長さに合わせて
        // 延ばしたり縮めたりするので、長さを見直しながら最後まで読む（仕様書 2.76）
        juce::AudioBuffer<float> buffer(2, static_cast<int>(reader->lengthInSamples));
        int frames = 0;
        {
            constexpr int kPart = 32768;
            juce::AudioBuffer<float> part(2, kPart);
            while (frames < reader->lengthInSamples) {
                const int want = static_cast<int>(juce::jmin<juce::int64>(kPart, reader->lengthInSamples - frames));
                if (!reader->read(&part, 0, want, frames, true, true)) {
                    problem = lang::tr("読めませんでした");
                    return nullptr;
                }
                const int got = static_cast<int>(juce::jlimit<juce::int64>(0, want, reader->lengthInSamples - frames));
                if (got <= 0)
                    break;
                if (static_cast<double>(frames + got) / reader->sampleRate > kLongestSeconds) {
                    problem = lang::tr("長すぎます（60 秒まで）");
                    return nullptr;
                }
                if (frames + got > buffer.getNumSamples())
                    buffer.setSize(2, juce::jmax(frames + got, buffer.getNumSamples() + buffer.getNumSamples() / 4), true, true, true);
                buffer.copyFrom(0, frames, part, 0, 0, got);
                buffer.copyFrom(1, frames, part, 1, 0, got);
                frames += got;
            }
        }
        if (frames <= 0) {
            problem = lang::tr("読めませんでした");
            return nullptr;
        }
        keepFinite(buffer.getWritePointer(0), frames);   // 実数の WAV には壊れた値が入っていることがある（仕様書 5.4）
        keepFinite(buffer.getWritePointer(1), frames);
        auto sound = std::make_unique<PadSound>();
        // 大きさを揃える（仕様書 2.65）。ファイルのレートのまま測る。覚えた値があれば測り直さない
        {
            auto measured = cache != nullptr ? cache->find(file) : std::nullopt;
            // BGM の側で読めなかった結果が残っていても、ここでは全部読めているので測り直す（2 回目の検査 6）
            if (measured.has_value() && measured->readFailed)
                measured.reset();
            if (!measured.has_value()) {
                measured = measureBuffer(buffer, frames, reader->sampleRate);
                if (cache != nullptr)
                    cache->store(file, *measured);
            }
            sound->matchGain = measured->gain();
            hint = measured->hint();
        }
        if (reader->sampleRate == rate) {
            sound->left.assign(buffer.getReadPointer(0), buffer.getReadPointer(0) + frames);
            sound->right.assign(buffer.getReadPointer(1), buffer.getReadPointer(1) + frames);
            return sound;
        }
        // レートが違うファイルは、ここで機材のレートへ変換しておく
        const double step = reader->sampleRate / rate;
        VariableResampler::Config config;
        const int stretch = juce::jmax(1, static_cast<int>(std::ceil(step)));
        config.taps = 64 * stretch;
        config.cutoff = 0.92 / juce::jmax(1.0, step);
        config.channels = 2;
        VariableResampler resampler;
        resampler.prepare(config);
        const int total = static_cast<int>(std::ceil(frames / step));
        sound->left.resize(static_cast<size_t>(total));
        sound->right.resize(static_cast<size_t>(total));
        constexpr int kChunk = 4096;
        std::vector<float> silenceL(static_cast<size_t>(config.taps), 0.0f), silenceR(static_cast<size_t>(config.taps), 0.0f);
        int fed = 0, made = 0;
        const auto pullSome = [&] {
            for (;;) {
                float* out[2] = {sound->left.data() + made, sound->right.data() + made};
                const int got = made < total ? resampler.pull(out, juce::jmin(total - made, kChunk), step) : 0;
                if (got <= 0)
                    return;
                made += got;
            }
        };
        while (fed < frames) {
            const int n = juce::jmin(kChunk, frames - fed);
            const float* const in[2] = {buffer.getReadPointer(0, fed), buffer.getReadPointer(1, fed)};
            resampler.push(in, n);
            fed += n;
            pullSome();
        }
        const float* const tail[2] = {silenceL.data(), silenceR.data()};
        resampler.push(tail, config.taps);
        pullSome();
        sound->left.resize(static_cast<size_t>(made));
        sound->right.resize(static_cast<size_t>(made));
        return sound;
    }

    MixerEngine& engine_;
    LoudnessCache* loudness_ = nullptr;
    double rate_ = 48000.0;
    std::array<std::array<Entry, PadPlayer::kPads>, kMaxSends> entries_;
    std::vector<Retired> retired_;
    std::atomic<int> pending_{0};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    juce::ThreadPool pool_{1};
};

} // namespace unleashing
