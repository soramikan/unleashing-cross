// BGM と効果音の大きさを揃える（仕様書 2.65）。ファイルごとに全体の LUFS（BS.1770 のゲートつき）と一番大きいサンプルを測って、
// −14 LUFS に揃える倍率を出す。上げるのは一番大きいサンプルが −1 dBFS を超えない所まで。下げるのは何 dB でも。
// 測った値は設定のフォルダの loudness.xml にファイルごとに残す（場所・バイト数・更新日時で見分ける）。次の起動では測り直さない。
#pragma once

#include <JuceHeader.h>
#include "Lang.h"

#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>

#include "../core/LoudnessMeter.h"
#include "AppFiles.h"
#include "BgmReader.h"

namespace unleashing {

struct LoudnessResult {
    bool ok = false;        // 測れた。壊れたファイルや無音のファイルは false で、掛けずにそのまま流す
    double lufs = LoudnessMeter::kNoValue;
    double peak = 0.0;      // 一番大きいサンプル（1 が 0 dBFS）
    bool partial = false;   // 測り終える前の値（仕様書 2.65 の「測り終える前に流すとき」）
    bool readFailed = false;   // 開けない・途中で読めなくなった。無音とは違うので覚えない（読めるようになったら測り直す。仕様書 2.76）

    static constexpr double kTargetLufs = -14.0;
    static constexpr double kPeakCeilingDb = -1.0;

    // 揃えるための dB。測れなかったら 0
    double gainDb() const
    {
        if (!ok || !(lufs > LoudnessMeter::kNoValue + 1.0))
            return 0.0;
        double db = kTargetLufs - lufs;
        if (db > 0.0) {
            const double peakDb = peak > 1.0e-9 ? 20.0 * std::log10(peak) : -180.0;
            db = juce::jmax(0.0, juce::jmin(db, kPeakCeilingDb - peakDb));
        }
        return db;
    }
    float gain() const { return static_cast<float>(std::pow(10.0, gainDb() / 20.0)); }

    // 行に触れたときのヒント（仕様書 2.65）
    juce::String hint() const
    {
        if (!ok)
            return lang::tr("大きさを測れませんでした（そのまま流します）");
        const auto signedText = [](double v, const char* unit) {
            const double r = std::round(v * 10.0) / 10.0;
            const juce::String sign = r < 0.0 ? juce::String::fromUTF8("−") : (r > 0.0 ? juce::String("+") : juce::String::fromUTF8("±"));
            return sign + juce::String(std::abs(r), 1) + " " + juce::String::fromUTF8(unit);
        };
        const auto lufsText = (lufs < 0.0 ? juce::String::fromUTF8("−") : juce::String()) + juce::String(std::abs(std::round(lufs * 10.0) / 10.0), 1) + " LUFS";
        return lufsText + juce::String::fromUTF8(" → ") + signedText(gainDb(), "dB") + lang::tr(" で流します");
    }
};

// 全体の値が出るまで無音を足す。全体の値は 400 ms の区切り（レート×0.1 を丸めた 4 つ分）が 1 つ要る。
// 足す量は前の版の 0.4 秒の式と同じにして、区切りに届かないレート（11.025 kHz など）だけ足りない分を足す（v0.34 の検査 3 回目）
inline void padToFirstGate(LoudnessMeter& meter, double sampleRate)
{
    const double minSeconds = 0.4;
    int pad = 0;
    if (meter.elapsedSeconds() < minSeconds)
        pad = static_cast<int>(std::ceil((minSeconds - meter.elapsedSeconds()) * sampleRate)) + 1;
    const auto processed = static_cast<int64_t>(std::llround(meter.elapsedSeconds() * sampleRate));
    const auto needed = 4 * meter.hopSamples();
    if (processed < needed)
        pad = std::max(pad, static_cast<int>(needed - processed) + 1);
    if (pad <= 0)
        return;
    juce::AudioBuffer<float> silence(2, pad);
    silence.clear();
    meter.process(silence.getReadPointer(0), silence.getReadPointer(1), pad);
}

// 測る。frames までで止める。読めなければ ok が false
inline LoudnessResult measureLoudness(juce::AudioFormatReader& reader, juce::int64 maxFrames, const std::atomic<bool>* cancel = nullptr, std::function<void(const LoudnessResult&)> progress = {})
{
    LoudnessResult result;
    if (reader.sampleRate <= 0.0 || reader.lengthInSamples <= 0) {
        result.readFailed = true;
        return result;
    }
    LoudnessMeter meter;
    meter.prepare(reader.sampleRate);
    // 長さは読みながら延びたり縮んだりする（目次のない可変ビットレートの mp3・仕様書 2.76）。毎回見直す（2 回目の検査 4）
    const auto total = [&] { return juce::jmin(reader.lengthInSamples, maxFrames); };
    constexpr int kChunk = 32768;
    juce::AudioBuffer<float> buffer(2, kChunk);
    double peak = 0.0;
    juce::int64 position = 0;
    double lastProgress = 0.0;
    while (position < total()) {
        if (cancel != nullptr && cancel->load())
            return {};
        int frames = static_cast<int>(juce::jmin<juce::int64>(kChunk, total() - position));
        if (!reader.read(&buffer, 0, frames, position, true, true)) {
            LoudnessResult failed;
            failed.readFailed = true;
            return failed;
        }
        // 読んでいる間に終わりが分かって縮んだら、その先の無音は測らない
        frames = static_cast<int>(juce::jlimit<juce::int64>(0, frames, total() - position));
        if (frames <= 0)
            break;
        keepFinite(buffer.getWritePointer(0), frames);
        keepFinite(buffer.getWritePointer(1), frames);
        peak = juce::jmax(peak, static_cast<double>(buffer.getMagnitude(0, frames)));
        meter.process(buffer.getReadPointer(0), buffer.getReadPointer(1), frames);
        position += frames;
        if (progress && meter.elapsedSeconds() - lastProgress >= 5.0) {
            lastProgress = meter.elapsedSeconds();
            LoudnessResult part;
            part.ok = meter.integratedLufs() > LoudnessMeter::kNoValue + 1.0;
            part.lufs = meter.integratedLufs();
            part.peak = peak;
            part.partial = true;
            progress(part);
        }
    }
    // 0.4 秒より短い音は全体が出ないので、無音を足して測る（効果音）
    padToFirstGate(meter, reader.sampleRate);
    result.lufs = meter.integratedLufs();
    result.peak = peak;
    result.ok = result.lufs > LoudnessMeter::kNoValue + 1.0;
    return result;
}

// メモリにある音を測る（効果音）。0.4 秒より短い音は無音を足して測る
inline LoudnessResult measureBuffer(const juce::AudioBuffer<float>& buffer, int frames, double sampleRate)
{
    LoudnessResult result;
    if (sampleRate <= 0.0 || frames <= 0 || buffer.getNumChannels() < 2)
        return result;
    LoudnessMeter meter;
    meter.prepare(sampleRate);
    meter.process(buffer.getReadPointer(0), buffer.getReadPointer(1), frames);
    padToFirstGate(meter, sampleRate);
    result.lufs = meter.integratedLufs();
    result.peak = buffer.getMagnitude(0, frames);
    result.ok = result.lufs > LoudnessMeter::kNoValue + 1.0;
    return result;
}

// 測った値を覚えておく。画面・読み込み・測るスレッドのどこから呼んでもよい
class LoudnessCache {
public:
    explicit LoudnessCache(juce::File file) : file_(std::move(file)) { read(); }

    std::optional<LoudnessResult> find(const juce::File& f) const
    {
        // ファイルの情報は鍵の外で読む。遅いドライブで、読み込みと測るスレッドまで待たせた（v0.34 の検査 2 回目）
        const auto size = f.getSize();
        const auto time = f.getLastModificationTime().toMilliseconds();
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(f.getFullPathName());
        if (it == entries_.end() || it->second.size != size || it->second.time != time)
            return std::nullopt;
        return it->second.result;
    }

    void store(const juce::File& f, const LoudnessResult& r)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            entries_[f.getFullPathName()] = {f.getSize(), f.getLastModificationTime().toMilliseconds(), r};
        }
        write();
    }

    juce::File file() const { return file_; }

private:
    struct Entry {
        juce::int64 size = 0;
        juce::int64 time = 0;
        LoudnessResult result;
    };

    // 覚え方の版。2 から読めなかったファイルを覚えない（0.33・仕様書 2.76）
    static constexpr int kVersion = 2;

    void read()
    {
        auto xml = juce::XmlDocument::parse(file_);
        if (xml == nullptr || !xml->hasTagName("UNLEASHING_LOUDNESS"))
            return;
        // 0.32 までは読めなかったファイルも「測れなかった」と覚えていた。JUCE で読めなかった mp3 は 0.33 で読めるので、測り直す
        const bool oldFile = xml->getIntAttribute("version", 1) < kVersion;
        for (const auto* e : xml->getChildWithTagNameIterator("F")) {
            Entry entry;
            entry.size = e->getStringAttribute("size").getLargeIntValue();
            entry.time = e->getStringAttribute("time").getLargeIntValue();
            entry.result.ok = e->getBoolAttribute("ok", false);
            entry.result.lufs = e->getDoubleAttribute("lufs", LoudnessMeter::kNoValue);
            entry.result.peak = e->getDoubleAttribute("peak", 0.0);
            if (!std::isfinite(entry.result.lufs) || !std::isfinite(entry.result.peak))
                continue;
            if (oldFile && !entry.result.ok)
                continue;
            entries_[e->getStringAttribute("path")] = entry;
        }
    }

    void write()
    {
        // 写しは短く鍵を掛けて取る。ファイルがあるかを見る間（ネットワークのドライブだと長い）は画面の find を待たせない（検査・2026-11-12）
        std::vector<std::pair<juce::String, Entry>> copy;
        uint64_t generation = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            copy.assign(entries_.begin(), entries_.end());
            generation = ++generation_;
        }
        juce::XmlElement xml("UNLEASHING_LOUDNESS");
        xml.setAttribute("version", kVersion);
        for (const auto& [path, e] : copy) {
            // 消えたファイルの分は残さない。覚える数が増え続けないように
            if (!juce::File(path).existsAsFile())
                continue;
            // 読めなかったファイルは次の起動まで持ち越さない（仕様書 2.76）
            if (e.result.readFailed)
                continue;
            auto* child = xml.createNewChildElement("F");
            child->setAttribute("path", path);
            child->setAttribute("size", juce::String(e.size));
            child->setAttribute("time", juce::String(e.time));
            child->setAttribute("ok", e.result.ok);
            child->setAttribute("lufs", e.result.lufs);
            child->setAttribute("peak", e.result.peak);
        }
        const std::lock_guard<std::mutex> lock(writeMutex_);
        // 2 つのスレッドが続けて測ると、古い写しが後から書かれて新しい値が抜けた。新しい写しを書いた後は古い写しを書かない
        if (generation < written_)
            return;
        written_ = generation;
        // 置き換える形で移す。moveFileTo は先に元を消すので、その間に落ちると全部の覚えが消えた。
        // JUCE の置き換えは AppData が振り向けられた起動で必ず失敗するので、AppFiles.h の書き方にする（v0.34 の検査 1 回目）
        writeTextAtomically(file_, xml.toString());
        file_.getSiblingFile(file_.getFileName() + ".part").deleteFile();   // 前の版が残した一時ファイル
    }

    juce::File file_;
    mutable std::mutex mutex_;
    std::mutex writeMutex_;
    std::map<juce::String, Entry> entries_;
    uint64_t generation_ = 0;   // mutex_ の中で増やす
    uint64_t written_ = 0;      // writeMutex_ の中で使う
};

// BGM の曲を裏で測る（仕様書 2.65）。低い優先度で 1 曲ずつ。長い曲は頭から 10 分まで
class LoudnessScanner final : private juce::Thread {
public:
    static constexpr double kLongestSeconds = 600.0;

    explicit LoudnessScanner(LoudnessCache& cache) : juce::Thread("Unleashing loudness"), cache_(cache)
    {
        BgmReader::registerFormats(formats_);
        startThread(juce::Thread::Priority::low);
    }

    ~LoudnessScanner() override
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            cancel_.store(true);
        }
        signalThreadShouldExit();
        notify();
        changed_.notify_all();
        stopThread(8000);
    }

    // 測り終えた値。「読めなかった」は測り直すので、覚えていない扱いにする（効果音の側と同じ）。
    // 前は起動している間ずっと測り直さず、後で読めるようになっても大きさを揃えなかった（v0.34 の検査 3 回目）
    std::optional<LoudnessResult> measured(const juce::File& f) const
    {
        auto r = cache_.find(f);
        if (r.has_value() && r->readFailed)
            return std::nullopt;
        return r;
    }

    // 測る曲を足す。front なら先に測る（流そうとしている曲）
    void request(const juce::String& path, bool front = false)
    {
        if (path.isEmpty() || measured(juce::File(path)).has_value())
            return;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (path == current_)
                return;
            queue_.erase(std::remove(queue_.begin(), queue_.end(), path), queue_.end());
            if (front)
                queue_.push_front(path);
            else
                queue_.push_back(path);
        }
        notify();
    }

    // 測り終えていれば その値。測っている途中なら途中の値。どちらでもなければ空
    std::optional<LoudnessResult> lookup(const juce::String& path) const
    {
        if (path.isEmpty())
            return std::nullopt;
        if (auto done = cache_.find(juce::File(path)))
            return done;
        const std::lock_guard<std::mutex> lock(mutex_);
        if (path == current_ && partial_.has_value())
            return partial_;
        return std::nullopt;
    }

    // 測り終えるまで最大 seconds 待つ（BGM の読み込みのスレッドから呼ぶ）。間に合わなければ、そこまでの値か空
    std::optional<LoudnessResult> waitFor(const juce::String& path, double seconds)
    {
        request(path, true);
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int>(seconds * 1000.0));
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            lock.unlock();
            const auto done = cache_.find(juce::File(path));
            if (done.has_value() && !done->readFailed)
                return done;
            lock.lock();
            // 測り直しても読めなかったら、待たずにそれを返す（倍率は 1 のまま）
            const bool pending = path == current_ || std::find(queue_.begin(), queue_.end(), path) != queue_.end();
            if (done.has_value() && !pending)
                return done;
            if (cancel_.load() || std::chrono::steady_clock::now() >= until)
                return path == current_ ? partial_ : done;
            changed_.wait_until(lock, juce::jmin(until, std::chrono::steady_clock::now() + std::chrono::milliseconds(100)));
        }
    }

    bool idle() const
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return queue_.empty() && current_.isEmpty();
    }

private:
    void run() override
    {
        while (!threadShouldExit()) {
            juce::String path;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (!queue_.empty()) {
                    path = queue_.front();
                    queue_.pop_front();
                    current_ = path;
                    partial_.reset();
                }
            }
            if (path.isEmpty()) {
                wait(500);
                continue;
            }
            const juce::File file(path);
            if (!measured(file).has_value() && file.existsAsFile()) {
                std::unique_ptr<juce::AudioFormatReader> reader(BgmReader::needsMissingDecoder(file) ? nullptr : formats_.createReaderFor(file));
                LoudnessResult r;
                r.readFailed = reader == nullptr;
                const double started = juce::Time::getMillisecondCounterHiRes();
                if (reader != nullptr)
                    r = measureLoudness(*reader, static_cast<juce::int64>(kLongestSeconds * reader->sampleRate), &cancel_, [this](const LoudnessResult& part) {
                        const std::lock_guard<std::mutex> lock(mutex_);
                        partial_ = part;
                        changed_.notify_all();
                    });
                if (cancel_.load())
                    return;
                cache_.store(file, r);
                AppLog::instance().write("loudness of " + file.getFileName() + ": " + (r.ok ? juce::String(r.lufs, 1) + " LUFS, peak " + juce::String(20.0 * std::log10(juce::jmax(1.0e-9, r.peak)), 1) + " dBFS" : juce::String("not measured")) +
                                         " in " + juce::String((juce::Time::getMillisecondCounterHiRes() - started) / 1000.0, 1) + " s");
            }
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                current_.clear();
                partial_.reset();
            }
            changed_.notify_all();
        }
    }

    LoudnessCache& cache_;
    juce::AudioFormatManager formats_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<juce::String> queue_;
    juce::String current_;
    std::optional<LoudnessResult> partial_;
    std::atomic<bool> cancel_{false};
};

} // namespace unleashing
