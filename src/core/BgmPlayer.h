// BGM の再生の中心（仕様書 5.7）。読み込み専用のスレッドが音を入れて、音のスレッドが取り出す。
// 音のスレッドの側はメモリを確保せず、ロックも取らず、ファイルも読まない。
//
// 位置は増え続ける 64 ビットの番号で持つ。読み込みの側は flush() で「ここから先が新しい音」という印を付ける。
// 音のスレッドは無音になってからその印へ飛ぶので、鳴っている途中で別の音に変わらない。
// クロスフェード（仕様書 2.104）のときは、鳴っている曲を残したまま印へ移り、前の曲を下げながら新しい曲を重ねる
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace unleashing {

inline constexpr int kJukeboxSongs = 20;   // ジュークボックスに入れられる曲の数（仕様書 5.7）
// ジュークボックスのキー（仕様書 2.63）。0〜3 は再生・一時停止・前の曲・次の曲。4 から曲ごと（1 曲目が 4）
inline constexpr int kBgmKeyPlay = 0;
inline constexpr int kBgmKeyPause = 1;
inline constexpr int kBgmKeyPrevious = 2;
inline constexpr int kBgmKeyNext = 3;
inline constexpr int kBgmKeySong = 4;
inline constexpr int kBgmKeys = kBgmKeySong + kJukeboxSongs;

class BgmPlayer {
public:
    enum Transport { Stopped = 0, Playing = 1, Paused = 2 };

    static constexpr int kCapacity = 1 << 19;      // 192 kHz でも 2 秒以上入る（録音機の再生など）
    static constexpr int kBgmCapacity = 1 << 21;   // BGM。5 秒のフェードアウトの間も前の曲が足りるように（仕様書 2.104）
    static constexpr double kFadeSeconds = 0.3;
    static constexpr double kFastFadeSeconds = 0.03;   // 重ねている途中でまた替えたときに前の曲を消す長さ（仕様書 2.104）
    static constexpr float kMaxFadeSeconds = 5.0f;
    static constexpr float kDefaultFadeSeconds = 2.0f;   // BGM のトラックを足したときのフェードイン・アウト（仕様書 2.136）

    // 録音機の再生は短い切り替えで使う（仕様書 2.49）。capacity は 2 の累乗
    explicit BgmPlayer(double fadeSeconds = kFadeSeconds, int capacity = kCapacity)
        : capacity_(capacity), mask_(static_cast<long long>(capacity) - 1), left_(static_cast<size_t>(capacity), 0.0f), right_(static_cast<size_t>(capacity), 0.0f), fadeSeconds_(fadeSeconds)
    {
    }

    int capacity() const { return capacity_; }

    // --- 音のスレッドの側 -------------------------------------------------------------

    // 音のスレッドが止まっている間に呼ぶ。用意してある音はそのまま残す
    void prepare(double sampleRate)
    {
        rate_ = sampleRate;
        updateSteps();
        fade_ = 0.0;
        crossing_ = false;
        oldGain_ = 0.0;
        tail_.store(read_.load(std::memory_order_relaxed), std::memory_order_release);
    }

    // フェードインとフェードアウトの秒数（0 なら fadeSeconds の絞り）とクロスフェード（仕様書 2.104）。
    // 音のスレッドから毎ブロック呼んでよい。変わったときだけ計算する
    void setFades(float inSeconds, float outSeconds, bool crossfade)
    {
        crossfade_ = crossfade;
        inSeconds = std::clamp(inSeconds, 0.0f, kMaxFadeSeconds);
        outSeconds = std::clamp(outSeconds, 0.0f, kMaxFadeSeconds);
        if (inSeconds == inSeconds_ && outSeconds == outSeconds_)
            return;
        inSeconds_ = inSeconds;
        outSeconds_ = outSeconds;
        updateSteps();
    }

    // 呼ばなくても無音で、何も変わらないときは false。使っていない間の手間をなくす
    bool needsPull(int want) const { return want == Playing || fade_ > 0.0 || crossing_ || flushGen_.load(std::memory_order_acquire) != seenGen_; }

    // want は今の Transport。n サンプルぶんを必ず埋める
    void pull(float* left, float* right, int n, int want)
    {
        // 読む順番が大事。書いた位置を最初に読めば、flush() の後に足された新しい曲の音が見えているときは、その印も必ず見える。
        // 前は書いた位置を後で読んでいて、間で読み込みの側が flush() と push() をすると、前の曲として新しい曲の頭を読んだ（v1.00 の検査 1 回目）。
        // 巻き戻しの完了を印より先に読めば、その印も必ず見える
        const long long written = write_.load(std::memory_order_acquire);
        const uint32_t rewound = rewindDone_.load(std::memory_order_acquire);
        const uint32_t gen = flushGen_.load(std::memory_order_acquire);
        long long read = read_.load(std::memory_order_relaxed);
        bool flushPending = gen != seenGen_;

        // クロスフェード（仕様書 2.104）。鳴っている間に新しい曲が来たら、鳴っている曲を前の曲として残して印へ移る。
        // 重ねている途中でまた来たら、下げている前の曲を短く消してから重ね直す
        if (flushPending && crossfade_ && want == Playing && fade_ > 0.0 && !waitingRewind_) {
            if (!crossing_) {
                oldRead_ = read;
                oldEnd_ = flushPos_.load(std::memory_order_relaxed);
                oldGain_ = fade_;
                crossing_ = true;
                fastOld_ = false;
                read = oldEnd_;
                read_.store(read, std::memory_order_release);
                seenGen_ = gen;
                moved_ = false;
                flushPending = false;
                fade_ = 0.0;
            } else {
                fastOld_ = true;
            }
        }
        if (flushPending && fade_ <= 0.0 && !crossing_) {
            read = flushPos_.load(std::memory_order_relaxed);
            read_.store(read, std::memory_order_release);
            seenGen_ = gen;
            moved_ = false;
            flushPending = false;
        }
        if (waitingRewind_ && rewound == rewindRequested_.load(std::memory_order_relaxed))
            waitingRewind_ = false;

        // クロスフェードのときは、新しい曲の用意を待つ間も鳴っている曲を下げない
        const bool hold = crossfade_ && want == Playing && fade_ > 0.0 && !waitingRewind_;
        const bool sound = want == Playing && !waitingRewind_ && ((!flushPending && !loading.load(std::memory_order_relaxed)) || hold);
        int done = 0;
        if (sound || fade_ > 0.0) {
            // 切り替えを待って絞っている間は、切り替える位置より先（新しい曲の頭）を読まない。
            // 前は古い音が足りないと新しい曲の頭が少し聞こえてから頭へ戻った（2026-11-08 の検査 2-11）
            const long long end = flushPending ? flushPos_.load(std::memory_order_relaxed) : written;
            const long long available = std::max<long long>(0, end - read);
            const int take = static_cast<int>(std::min<long long>(available, n));
            // 絞りの量は double で足す。float だと 5 秒の絞りで 1 サンプルの量が小さく、丸めで長さがずれた（仕様書 2.104）
            double step = sound ? inStep_ : -outStep_;
            // 切り替えを待って絞っている間は、印までの音がもう増えない。残りがフェードアウトより短ければ、残りの長さで下げ切る。
            // 前は音が尽きたところで 1 サンプルで 0 へ落ちた（v1.00 の検査 1 回目）
            if (!sound && flushPending && available > 0)
                step = -std::max(outStep_, fade_ / static_cast<double>(available));
            for (; done < take; ++done) {
                if (step < 0.0 && fade_ <= 0.0)
                    break;
                fade_ = std::clamp(fade_ + step, 0.0, 1.0);
                const auto at = static_cast<size_t>((read + done) & mask_);
                const auto gain = static_cast<float>(fade_);
                left[done] = left_[at] * gain;
                right[done] = right_[at] * gain;
            }
            if (done > 0) {
                read_.store(read + done, std::memory_order_release);
                moved_ = true;
            }
            // 読むのが間に合わなかった。流し始めの待ちと、切り替えを待っている間は数えない
            if (sound && !flushPending && done < n && moved_ && hasAudio.load(std::memory_order_relaxed))
                underruns_.fetch_add(1, std::memory_order_relaxed);
            // 絞っている途中で音が尽きたら、もう無音なので絞り終えたことにする。頭へ戻す頼みと印へ飛ぶのが止まらないように
            if (!sound && done == take && done < n)
                fade_ = 0.0;
        }
        std::fill(left + done, left + n, 0.0f);
        std::fill(right + done, right + n, 0.0f);

        // 重ねている前の曲。フェードアウトの秒数で下げる（重ね直すときは短く）
        if (crossing_) {
            // 前の曲の音はもう増えない。残りがフェードアウトより短ければ、残りの長さで下げ切る。新しい曲の大きさを測る間（最大 3 秒）は
            // 読み足せないので、5 秒のフェードアウトで残りが足りず、途中で 1 サンプルで切れていた（v1.00 の検査 1 回目）
            double step = fastOld_ ? fastStep_ : outStep_;
            if (const long long left = oldEnd_ - oldRead_; left > 0)
                step = std::max(step, oldGain_ / static_cast<double>(left));
            const int m = static_cast<int>(std::min<long long>(std::max<long long>(0, oldEnd_ - oldRead_), n));
            int k = 0;
            for (; k < m; ++k) {
                oldGain_ = std::max(0.0, oldGain_ - step);
                if (oldGain_ <= 0.0)
                    break;
                const auto at = static_cast<size_t>((oldRead_ + k) & mask_);
                const auto gain = static_cast<float>(oldGain_);
                left[k] += left_[at] * gain;
                right[k] += right_[at] * gain;
            }
            oldRead_ += k;
            if (oldGain_ <= 0.0 || oldRead_ >= oldEnd_) {
                crossing_ = false;
                oldGain_ = 0.0;
            }
        }
        // 読み込みの側が上書きしてよいのは、まだ使う一番古い位置より前だけ
        tail_.store(crossing_ ? oldRead_ : read_.load(std::memory_order_relaxed), std::memory_order_release);

        // 止まり終えたら頭へ戻してもらう
        if (want == Stopped && fade_ <= 0.0 && !crossing_ && moved_ && !waitingRewind_ && !flushPending) {
            rewindRequested_.fetch_add(1, std::memory_order_release);
            waitingRewind_ = true;
        }
    }

    // 試験用：重ねている前の曲があるか
    bool crossingForTest() const { return crossing_; }

    // --- 読み込みの側 -----------------------------------------------------------------

    std::atomic<bool> hasAudio{false};   // 読める曲が入っている
    std::atomic<bool> loading{false};    // 曲の入れ替えの途中。古い音を新しく鳴らさない

    // 今の開始点より先に用意できている長さ
    int buffered() const
    {
        const long long write = write_.load(std::memory_order_relaxed);
        const long long from = std::max(read_.load(std::memory_order_acquire), flushPos_.load(std::memory_order_relaxed));
        return static_cast<int>(write - from);
    }

    // 重ねている前の曲の音も上書きしない（仕様書 2.104）
    int freeFrames() const
    {
        return capacity_ - static_cast<int>(write_.load(std::memory_order_relaxed) - tail_.load(std::memory_order_acquire));
    }

    // frames は freeFrames() 以下にする
    void push(const float* left, const float* right, int frames)
    {
        const long long write = write_.load(std::memory_order_relaxed);
        for (int i = 0; i < frames; ++i) {
            const auto at = static_cast<size_t>((write + i) & mask_);
            left_[at] = left[i];
            right_[at] = right[i];
        }
        write_.store(write + frames, std::memory_order_release);
    }

    // ここまでの音を捨てて、次に入れる音から流す
    void flush()
    {
        flushPos_.store(write_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        flushGen_.fetch_add(1, std::memory_order_release);
    }

    // 頭へ戻す頼みがあれば true。曲を頭へ戻して flush() してから finishRewind() を呼ぶ
    bool takeRewind()
    {
        takenRewind_ = rewindRequested_.load(std::memory_order_acquire);
        return takenRewind_ != rewindDone_.load(std::memory_order_relaxed);
    }

    void finishRewind() { rewindDone_.store(takenRewind_, std::memory_order_release); }

    long long underruns() const { return underruns_.load(std::memory_order_relaxed); }

    // 聞こえている曲を追うために使う
    long long readPosition() const { return read_.load(std::memory_order_acquire); }
    long long writePosition() const { return write_.load(std::memory_order_relaxed); }

private:
    void updateSteps()
    {
        const auto step = [this](double seconds) { return 1.0 / (std::max(seconds, 0.001) * rate_); };
        inStep_ = step(inSeconds_ > 0.0f ? static_cast<double>(inSeconds_) : fadeSeconds_);
        outStep_ = step(outSeconds_ > 0.0f ? static_cast<double>(outSeconds_) : fadeSeconds_);
        fastStep_ = step(std::min(kFastFadeSeconds, fadeSeconds_));
    }

    int capacity_;
    long long mask_;
    std::vector<float> left_, right_;
    double fadeSeconds_;

    std::atomic<long long> write_{0};
    std::atomic<long long> read_{0};
    std::atomic<long long> tail_{0};
    std::atomic<long long> flushPos_{0};
    std::atomic<uint32_t> flushGen_{0};
    std::atomic<uint32_t> rewindRequested_{0};
    std::atomic<uint32_t> rewindDone_{0};
    std::atomic<long long> underruns_{0};
    uint32_t takenRewind_ = 0;   // 読み込みの側だけが使う

    // 音のスレッドだけが使う
    double rate_ = 48000.0;
    uint32_t seenGen_ = 0;
    double fade_ = 0.0;
    double inStep_ = 1.0 / 14400.0;
    double outStep_ = 1.0 / 14400.0;
    double fastStep_ = 1.0 / 1440.0;
    float inSeconds_ = 0.0f, outSeconds_ = 0.0f;
    bool crossfade_ = false;
    bool crossing_ = false;        // 前の曲を重ねている
    bool fastOld_ = false;         // 重ね直すので前の曲を短く消す
    long long oldRead_ = 0, oldEnd_ = 0;
    double oldGain_ = 0.0;
    bool moved_ = false;           // 今の開始点から位置が動いた
    bool waitingRewind_ = false;
};

} // namespace unleashing
