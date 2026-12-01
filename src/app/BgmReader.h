// ジュークボックスの曲を読む（仕様書 5.7）。音のスレッドではファイルを読まないので、専用のスレッドで少しずつ読んで BgmPlayer へ入れる。
// 曲の一覧と順番もここが持つ。次の曲は今の曲の続きとして入れるので、レートが同じなら継ぎ目で 1 サンプルもずれない。
#pragma once

#include <JuceHeader.h>

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

#include "../core/BgmPlayer.h"
#include "../core/Common.h"
#include "../core/VariableResampler.h"
#if JUCE_WINDOWS
#include "MediaFoundationFormat.h"
#endif

namespace unleashing {

class BgmReader final : private juce::Thread {
public:
    // 曲と効果音のファイルのレートとして受けるもの。外は「読めない」。JUCE の WAV の読み手は頭の値をそのまま使うので、
    // 壊れた頭の 1 Hz や 40 億 Hz では変換の入れ物が何 GB にもなるか、表の大きさの計算が溢れて BGM の係が止まった（最終チェック 1 回目の C7・A1・D4）。
    // 下限は 4000 Hz。昔の 5.5 kHz の効果音などは読む（8000 Hz にしたら読めなくなった・再検査の後戻り 3）。192 kHz へ変えても、
    // 1 回に作る長さ（kChunk × 48 ＝約 20 万）が BgmPlayer の入れ物（2 の 19 乗）に入る。もっと低いと入れ物に入らず流れない
    static constexpr double kMinFileRate = 4000.0;
    static constexpr double kMaxFileRate = 768000.0;
    static bool rateUsable(double rate) { return rate >= kMinFileRate && rate <= kMaxFileRate; }

    enum class Status { Empty, Loading, Ready, Missing, Unreadable, NoSystemDecoder };   // NoSystemDecoder：この Windows では m4a と aac を読めない（2.41）
    using Songs = std::array<juce::String, kJukeboxSongs>;

    static void registerFormats(juce::AudioFormatManager& formats)
    {
        formats.registerFormat(new juce::WavAudioFormat(), true);
        formats.registerFormat(new juce::AiffAudioFormat(), false);
        formats.registerFormat(new juce::FlacAudioFormat(), false);
        formats.registerFormat(new juce::OggVorbisAudioFormat(), false);
        formats.registerFormat(new juce::OpusAudioFormat(), false);
        // m4a と aac（仕様書 2.41）。mp3 もこちらで先に読む（2.76）。開くときは登録した順に試すので、JUCE の mp3 より先に置く
#if JUCE_WINDOWS
        formats.registerFormat(new MediaFoundationAudioFormat(), false);
#elif JUCE_MAC
        formats.registerFormat(new juce::CoreAudioFormat(), false);
#endif
        formats.registerFormat(new juce::MP3AudioFormat(), false);   // Windows で読めない mp3（N エディションなど）
    }

    // Windows に読む部品がなくて読めないファイルか（N エディションで Media Feature Pack がない）
    static bool needsMissingDecoder(const juce::File& file)
    {
#if JUCE_WINDOWS
        return MediaFoundationAudioFormat::handles(file) && !MediaFoundationAudioFormat::available();
#else
        juce::ignoreUnused(file);
        return false;
#endif
    }

    // 曲ごとの大きさを揃える倍率（仕様書 2.65）。waitSeconds だけ測り終えるのを待ってよい。分からなければ 1 を返す
    using GainSource = std::function<float(const juce::String& path, double waitSeconds)>;

    // oneLoop が true の間は今の曲を繰り返す。なければ一覧を順に流す。matchOn が true の間は gains の倍率を掛ける
    explicit BgmReader(BgmPlayer& player, const std::atomic<bool>* oneLoop = nullptr, GainSource gains = {}, const std::atomic<bool>* matchOn = nullptr)
        : juce::Thread("Unleashing BGM"), player_(player), oneLoop_(oneLoop), gains_(std::move(gains)), matchOn_(matchOn)
    {
        registerFormats(formats_);
        for (auto& s : songStatus_)
            s.store(Status::Empty);
        startThread();
    }

    ~BgmReader() override { stopThread(5000); }

    // 1 曲だけの一覧にして頭から用意する。空で外す。読むのはスレッドの側なので、すぐ戻る
    void load(const juce::String& path)
    {
        Songs songs;
        songs[0] = path;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            pendingSongs_ = songs;
            songsWanted_ = true;
            forceReopen_ = true;
        }
        status_.store(path.isEmpty() ? Status::Empty : Status::Loading);
        player_.loading.store(true);
        notify();
    }

    // 一覧を入れ替える。読んでいる曲がそのまま残っていれば止めない
    void setSongs(const Songs& songs)
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            pendingSongs_ = songs;
            songsWanted_ = true;
        }
        notify();
    }

    // 見つからなかった曲をもう一度探す
    void recheck()
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            recheckWanted_ = true;
        }
        notify();
    }

    // その行の曲を頭から用意する。今の音は絞ってから替わる
    void jumpTo(int row)
    {
        requestMove(row, 0);
    }

    void next() { requestMove(-1, 1); }
    void previous() { requestMove(-1, -1); }

    void setOutputRate(double rate)
    {
        wantedRate_.store(rate);
        notify();
    }

    Status status() const { return status_.load(); }
    Status songStatus(int row) const { return songStatus_[static_cast<size_t>(row)].load(); }

    // 先読みの長さ。BGM はフェードアウトの最大 5 秒より長く読む（仕様書 2.104）。帯の大きさに収まる分だけ効く
    void setAheadSeconds(double seconds) { aheadSeconds_.store(juce::jlimit(0.5, 10.0, seconds)); }

    // 今聞こえている曲の行。先読みしている曲ではない。なければ −1
    int nowPlaying() const { return nowPlaying_.load(); }

    // 流す前に曲の大きさを測り終えるのを待っている（仕様書 2.65。最大 3 秒）
    bool measuringLoudness() const { return measuring_.load(); }
    static constexpr double kWaitForLoudnessSeconds = 3.0;

private:
    static constexpr int kChunk = 4096;
    static constexpr double kAheadSeconds = 2.0;
    std::atomic<double> aheadSeconds_{kAheadSeconds};
    static constexpr int kKeepFree = 8192;

    // 次の曲がどの位置から始まるか。聞こえている曲の行を追うために使う
    struct Boundary {
        long long frame = 0;
        int row = -1;
        juce::String path;
    };

    void requestMove(int row, int step)
    {
        player_.loading.store(true);   // 古い音を新しく鳴らさない。読む側が先に終えても残らないように、頼む前に立てる
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            moveRow_ = row;
            moveStep_ = step;
            moveWanted_ = true;
        }
        notify();
    }

    void run() override
    {
        while (!threadShouldExit()) {
            // 例外がこの外へ出ると、JUCE が受け止めて BGM の係が黙って終わり、起動し直すまでどの曲も流れなくなる。
            // 今の曲を手放して続ける（最終チェック 1 回目の C7。レートの範囲の確かめの後ろの二重目の守り）
            try {
                step();
            } catch (const std::exception&) {
                reader_.reset();
                wait(200);
            }
        }
    }

    void step()
    {
        {
            handleRequests();
            if (const double rate = wantedRate_.load(); rate != usedRate_) {
                usedRate_ = rate;
                // 今聞こえている曲の頭から。曲の最後の 2 秒では次の曲を先に読んでいるので、そのままだと次の曲から流れた（2026-11-08 の検査 2-10）
                // 開けないときも今のレートに合わせる。合わせないと次の曲が違う速さで流れる（0.30 の検査 D14）
                if (const int heard = nowPlaying_.load(); reader_ != nullptr && heard >= 0 && heard != current_) {
                    if (!openRow(heard))
                        restart();
                } else if (reader_ != nullptr) {
                    restart();
                }
            }
            if (player_.takeRewind()) {
                // 止めたら、聞こえていた曲の頭へ戻す
                if (const int heard = nowPlaying_.load(); heard >= 0 && heard != current_) {
                    if (!openRow(heard))
                        restart();
                } else {
                    restart();
                }
                player_.finishRewind();
            }
            followBoundaries();
            if (!fill())
                wait(20);
        }
    }

    void handleRequests()
    {
        Songs songs;
        bool haveSongs = false, force = false, recheckNow = false, move = false;
        int moveRow = -1, moveStep = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (songsWanted_) {
                songs = pendingSongs_;
                haveSongs = true;
                force = forceReopen_;
            }
            songsWanted_ = false;
            forceReopen_ = false;
            recheckNow = recheckWanted_;
            recheckWanted_ = false;
            move = moveWanted_;
            moveWanted_ = false;
            moveRow = moveRow_;
            moveStep = moveStep_;
        }
        if (!haveSongs && !recheckNow && !move)
            return;
        if (haveSongs)
            applySongs(songs, force);
        if (recheckNow)
            recheckAll();
        if (move) {
            const int base = nowPlaying_.load();
            const int row = moveStep != 0 ? stepFrom(base, moveStep) : moveRow;
            if (row >= 0)
                moveToUsable(row);
        }
        // 読んでいる間に別の頼みがあれば、次の周で続きをやる
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!songsWanted_ && !moveWanted_) {
            status_.store(overallStatus());
            player_.loading.store(false);
        }
    }

    Status checkFile(const juce::String& path)
    {
        if (path.isEmpty())
            return Status::Empty;
        const juce::File file(path);
        if (!file.existsAsFile())
            return Status::Missing;
        if (needsMissingDecoder(file))
            return Status::NoSystemDecoder;
        std::unique_ptr<juce::AudioFormatReader> probe(formats_.createReaderFor(file));
        return usable(probe.get()) ? Status::Ready : Status::Unreadable;
    }

    static bool usable(const juce::AudioFormatReader* reader)
    {
        return reader != nullptr && reader->lengthInSamples > 0 && rateUsable(reader->sampleRate) && reader->numChannels > 0;
    }

    void applySongs(const Songs& songs, bool force)
    {
        for (size_t i = 0; i < songs.size(); ++i)
            if (force || songs[i] != songs_[i])
                songStatus_[i].store(checkFile(songs[i]));
        songs_ = songs;
        // 聞こえている曲と先読みしている曲がそのまま残っていれば止めない
        const int heard = nowPlaying_.load();
        const bool heardKept = heard >= 0 && songs_[static_cast<size_t>(heard)] == heardPath_;
        const bool readingKept = reader_ != nullptr && current_ >= 0 && songs_[static_cast<size_t>(current_)] == currentPath_;
        if (!force && heardKept && readingKept)
            return;
        // 聞こえている曲を外したらその次へ。先読みの曲だけを外したら、聞こえている曲の次から選び直す
        if (heard >= 0)
            moveToUsable(!force && heardKept ? heard + 1 : heard);
        else
            moveToUsable(current_ >= 0 ? current_ : 0);
    }

    void recheckAll()
    {
        for (size_t i = 0; i < songs_.size(); ++i)
            songStatus_[i].store(checkFile(songs_[i]));
        if (reader_ == nullptr)
            moveToUsable(current_ >= 0 ? current_ : 0);
    }

    // start の行から順に、開ける曲を探して開く。なければ何も流さない
    void moveToUsable(int start)
    {
        for (int i = 0; i < kJukeboxSongs; ++i) {
            const int row = (start + i) % kJukeboxSongs;
            if (songStatus_[static_cast<size_t>(row)].load() == Status::Ready && openRow(row))
                return;
        }
        closeAll();
    }

    void closeAll()
    {
        reader_.reset();
        current_ = -1;
        currentPath_.clear();
        heardPath_.clear();
        nowPlaying_.store(-1);
        boundaries_.clear();
        player_.hasAudio.store(false);
        player_.flush();
    }

    // 頭から用意する。今の音を捨てる
    bool openRow(int row)
    {
        std::unique_ptr<juce::AudioFormatReader> opened = openFile(row);
        if (opened == nullptr)
            return false;
        reader_ = std::move(opened);
        current_ = row;
        currentPath_ = songs_[static_cast<size_t>(row)];
        nowPlaying_.store(row);
        // 測り終えるまで最大 3 秒待つ。間に合わなければ、そこまで測れた分で決める（仕様書 2.65）
        takeSongGain(kWaitForLoudnessSeconds);
        player_.hasAudio.store(true);
        restart();
        return true;
    }

    void takeSongGain(double waitSeconds)
    {
        if (!gains_) {
            songGain_ = 1.0f;
        } else {
            measuring_.store(waitSeconds > 0.0);
            songGain_ = gains_(currentPath_, waitSeconds);
            measuring_.store(false);
            if (!std::isfinite(songGain_) || songGain_ <= 0.0f)
                songGain_ = 1.0f;
        }
        gainJump_ = true;   // 曲の頭から新しい倍率。前の曲から滑らかにしない
    }

    // 読んだ分に倍率を掛ける。切り替え（設定）は 1 回の読みの長さで滑らかにつなぐ。曲の途中で測った値は変えない
    void applySongGain(int frames)
    {
        const float want = matchOn_ != nullptr && matchOn_->load(std::memory_order_relaxed) ? songGain_ : 1.0f;
        if (gainJump_) {
            appliedGain_ = want;
            gainJump_ = false;
        }
        if (appliedGain_ == 1.0f && want == 1.0f)
            return;
        if (appliedGain_ == want) {
            buffer_.applyGain(0, 0, frames, want);
            buffer_.applyGain(1, 0, frames, want);
        } else {
            buffer_.applyGainRamp(0, 0, frames, appliedGain_, want);
            buffer_.applyGainRamp(1, 0, frames, appliedGain_, want);
        }
        appliedGain_ = want;
    }

    std::unique_ptr<juce::AudioFormatReader> openFile(int row)
    {
        const auto idx = static_cast<size_t>(row);
        const juce::File file(songs_[idx]);
        if (!file.existsAsFile()) {
            songStatus_[idx].store(Status::Missing);
            return nullptr;
        }
        std::unique_ptr<juce::AudioFormatReader> opened(formats_.createReaderFor(file));
        if (!usable(opened.get())) {
            songStatus_[idx].store(Status::Unreadable);
            return nullptr;
        }
        return opened;
    }

    // 行を step 方向へ進める。使える曲がなければ −1。base が −1 なら端から探す
    int stepFrom(int base, int step) const
    {
        if (base < 0)
            base = step > 0 ? kJukeboxSongs - 1 : 0;
        for (int i = 1; i <= kJukeboxSongs; ++i) {
            const int row = (base + step * i + kJukeboxSongs * 2) % kJukeboxSongs;
            if (songStatus_[static_cast<size_t>(row)].load() == Status::Ready)
                return row;
        }
        return -1;
    }

    Status overallStatus() const
    {
        if (reader_ != nullptr)
            return Status::Ready;
        for (const auto& s : songStatus_)
            if (const auto now = s.load(); now != Status::Empty)
                return now;
        return Status::Empty;
    }

    void followBoundaries()
    {
        while (!boundaries_.empty() && player_.readPosition() >= boundaries_.front().frame) {
            nowPlaying_.store(boundaries_.front().row);
            heardPath_ = boundaries_.front().path;
            boundaries_.erase(boundaries_.begin());
        }
    }

    // 今の曲の頭から用意し直す
    void restart()
    {
        position_ = 0;
        boundaries_.clear();
        nowPlaying_.store(current_);
        heardPath_ = currentPath_;
        player_.flush();
        prepareConversion();
    }

    void prepareConversion()
    {
        if (reader_ == nullptr)
            return;
        const double fileRate = reader_->sampleRate;
        resampling_ = fileRate != usedRate_;
        step_ = fileRate / usedRate_;
        // 1 回で読む分から作れる長さの上限。これだけ空いていれば必ず入る
        maxOut_ = resampling_ ? static_cast<int>(std::ceil(kChunk / step_)) + 8 : kChunk;
        buffer_.setSize(2, kChunk, false, false, true);
        if (resampling_) {
            // 下げるときは折り返しが出ないように帯域も下げて、その分だけタップを増やす
            VariableResampler::Config config;
            const int stretch = juce::jmax(1, static_cast<int>(std::ceil(step_)));
            config.taps = 64 * stretch;
            config.cutoff = 0.92 / juce::jmax(1.0, step_);
            config.channels = 2;
            resampler_ = std::make_unique<VariableResampler>();
            resampler_->prepare(config);
            made_.setSize(2, maxOut_, false, false, true);
        } else {
            resampler_.reset();
        }
    }

    // 前の曲の最後を変換し終える。変換の途中に残っている分（約 0.7 ms）を捨てずに出す（2026-11-08 の検査 2-11）
    void drainConversion()
    {
        if (!resampling_ || resampler_ == nullptr)
            return;
        const double remaining = resampler_->available();
        if (remaining <= 0.0)
            return;
        // 後ろを読むための無音を足す
        const int pad = juce::jmin(kChunk, static_cast<int>(resampler_->groupDelay()) + 4);
        buffer_.clear(0, pad);
        const float* const in[2] = {buffer_.getReadPointer(0), buffer_.getReadPointer(1)};
        resampler_->push(in, pad);
        float* const out[2] = {made_.getWritePointer(0), made_.getWritePointer(1)};
        const int want = juce::jmin(maxOut_, static_cast<int>(std::floor(remaining / step_)));
        const int made = resampler_->pull(out, want, step_);
        if (made > 0 && player_.freeFrames() >= made)
            player_.push(out[0], out[1], made);
    }

    // 少しだけ読んで入れる。入れる必要がなければ false
    bool fill()
    {
        if (reader_ == nullptr || usedRate_ <= 0.0)
            return false;
        const int target = juce::jmin(juce::roundToInt(aheadSeconds_.load() * usedRate_), player_.capacity() - kKeepFree);
        if (player_.buffered() >= target || player_.freeFrames() < maxOut_)
            return false;
        int frames = static_cast<int>(juce::jmin<juce::int64>(kChunk, reader_->lengthInSamples - position_));
        // 頭から 1 つも読めない曲（長さが 0 になった）は読めない曲として扱う。曲の終わりと頭を繰り返してスレッドが空回りする（2 回目の検査 2）
        if (frames <= 0 && position_ <= 0)
            frames = -1;
        if (frames < 0 || !reader_->read(&buffer_, 0, frames, position_, true, true)) {
            // 読めなくなった（USB を抜いたなど）。次の曲へ進む。ほかの音はそのまま
            songStatus_[static_cast<size_t>(current_)].store(Status::Unreadable);
            reader_.reset();
            player_.hasAudio.store(false);
            moveToUsable(current_ + 1);
            status_.store(overallStatus());
            return false;
        }
        // 長さが見積もりのファイル（目次のない可変ビットレートの mp3）は、読んでいる間に本当の終わりが分かって長さが縮むことがある。
        // その先の無音は入れない（仕様書 2.76）。延びたときは次の周で続きを読む
        const int valid = static_cast<int>(juce::jlimit<juce::int64>(0, frames, reader_->lengthInSamples - position_));
        if (valid < frames)
            frames = valid;
        position_ += frames;
        keepFinite(buffer_.getWritePointer(0), frames);   // 実数の WAV には壊れた値が入っていることがある（仕様書 5.4）
        keepFinite(buffer_.getWritePointer(1), frames);
        applySongGain(frames);
        if (resampling_) {
            const float* const in[2] = {buffer_.getReadPointer(0), buffer_.getReadPointer(1)};
            resampler_->push(in, frames);
            float* const out[2] = {made_.getWritePointer(0), made_.getWritePointer(1)};
            const int made = resampler_->pull(out, maxOut_, step_);
            player_.push(out[0], out[1], made);
        } else {
            player_.push(buffer_.getReadPointer(0), buffer_.getReadPointer(1), frames);
        }
        if (position_ >= reader_->lengthInSamples)
            atEndOfSong();
        return true;
    }

    // 曲の終わり。同じ曲なら頭へ戻すだけなので、同じレートなら継ぎ目は 1 サンプルもずれない
    void atEndOfSong()
    {
        position_ = 0;
        if (oneLoop_ != nullptr && oneLoop_->load(std::memory_order_relaxed))
            return;
        for (int i = 1; i < kJukeboxSongs; ++i) {
            const int row = (current_ + i) % kJukeboxSongs;
            if (songStatus_[static_cast<size_t>(row)].load() != Status::Ready)
                continue;
            auto opened = openFile(row);
            if (opened == nullptr)
                continue;
            const bool sameRate = opened->sampleRate == reader_->sampleRate;
            if (!sameRate)
                drainConversion();
            reader_ = std::move(opened);
            current_ = row;
            currentPath_ = songs_[static_cast<size_t>(row)];
            // 次の曲は先読みの途中なので待たない。裏で測った値がなければ、そこまでの値か 1
            takeSongGain(0.0);
            boundaries_.push_back({player_.writePosition(), row, currentPath_});
            // 同じレートなら変換の途中を引き継ぐ
            if (!sameRate)
                prepareConversion();
            return;
        }
    }

    BgmPlayer& player_;
    const std::atomic<bool>* oneLoop_;
    GainSource gains_;
    const std::atomic<bool>* matchOn_;
    std::atomic<bool> measuring_{false};
    juce::AudioFormatManager formats_;

    std::mutex mutex_;
    Songs pendingSongs_;
    bool songsWanted_ = false;
    bool forceReopen_ = false;
    bool recheckWanted_ = false;
    bool moveWanted_ = false;
    int moveRow_ = -1;
    int moveStep_ = 0;

    std::atomic<Status> status_{Status::Empty};
    std::array<std::atomic<Status>, kJukeboxSongs> songStatus_;
    std::atomic<int> nowPlaying_{-1};
    std::atomic<double> wantedRate_{48000.0};

    // ここから下はスレッドの側だけが使う
    Songs songs_;
    int current_ = -1;
    juce::String currentPath_;
    juce::String heardPath_;
    std::vector<Boundary> boundaries_;
    double usedRate_ = 48000.0;
    std::unique_ptr<juce::AudioFormatReader> reader_;
    std::unique_ptr<VariableResampler> resampler_;
    juce::AudioBuffer<float> buffer_, made_;
    juce::int64 position_ = 0;
    bool resampling_ = false;
    double step_ = 1.0;
    int maxOut_ = kChunk;
    float songGain_ = 1.0f;
    float appliedGain_ = 1.0f;
    bool gainJump_ = true;
};

} // namespace unleashing
