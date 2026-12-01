// PC の音の受け口（仕様書 7.2）。WASAPI のスレッドが push し、音のスレッドが pull する。
// バッファの目標は最初は多めに取り、実際の揺れを見て詰める。尽きたら増やす。
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

#include "VariableResampler.h"

namespace unleashing {

class PcInput {
public:
    struct Stats {
        long long underruns = 0;
        long long overflows = 0;
        double targetMs = 0.0;
        double fillMs = 0.0;
        double correctionPpm = 0.0;
        double maxGapMs = 0.0;
        double floorMs = 0.0;
        double holdMs = 0.0;    // 6.7：Windows の時刻から読むまでの時間。時刻が先を指す機材では負にもなる
        bool holdSet = false;   // 6.7：上の値が決まった
        bool stamped = false;   // 6.7：Windows の時刻で揃えている
    };

    static VariableResampler::Config resamplerConfig(double inputRate, double outputRate)
    {
        VariableResampler::Config c;
        c.channels = 2;
        // レートを下げるときは比の分だけ長くする。64 のままだと遷移帯が広く、192 kHz から 48 kHz で折り返しが −23 dB 残った（2026-11-08 の検査 2-8）
        c.taps = 64 * std::max(1, static_cast<int>(std::ceil(inputRate / outputRate - 1e-9)));
        c.phases = 512;
        // レートを下げるときは、折り返しを防ぐために帯域を狭める
        c.cutoff = 0.93 * std::min(1.0, outputRate / inputRate);
        c.kaiserBeta = 11.0;
        c.capacity = 1 << 16;
        return c;
    }

    void prepare(double inputRate, double outputRate, int blockSize)
    {
        inputRate_ = inputRate;
        outputRate_ = outputRate;
        block_ = blockSize;
        auto config = resamplerConfig(inputRate, outputRate);
        // 1 ブロックで読む量より十分大きくする
        const int perBlock = static_cast<int>(std::ceil(blockSize * inputRate / outputRate)) + config.taps + 16;
        while (config.capacity < perBlock * 2)
            config.capacity *= 2;
        resampler_.prepare(config);
        // ブロックが長いと、ふだんの残量が捨てる線に届く（192 kHz の再生先と 16384 サンプルで線 683 ms に Bp 683 ms。止まると無音のままになった。0.31 の検査）
        ringSize_ = kRing;
        while (static_cast<double>(ringSize_) / 2.0 < 3.0 * (blockSize * inputRate / outputRate + startTargetFill() + inputRate * stampExtra_))
            ringSize_ *= 2;
        ring_[0].assign(ringSize_, 0.0f);
        ring_[1].assign(ringSize_, 0.0f);
        transfer_[0].assign(kChunk, 0.0f);
        transfer_[1].assign(kChunk, 0.0f);
        write_.store(0);
        read_ = 0;
        lastPush_.store(-1.0);
        underruns_.store(0);
        overflows_.store(0);
        streamStarting_.store(true);
        state_ = State::Idle;
        suspectUnderrun_ = false;
        suspectLastPush_ = -1.0;
        // 目標は入力のサンプル数で持つ
        targetFill_ = startTargetFill();
        minFill_ = 1e30;
        windowElapsed_ = 0.0;
        underrunFloor_ = 0.0;
        maxGapSeconds_.store(0.0);
        smoothFill_ = targetFill_;
        integral_ = 0.0;
        settledIntegral_ = 0.0;
        correction_ = 0.0;
        fillNow_.store(0.0);
        targetNow_.store(targetFill_);
        stampLag_ = 0.0;
        stampCount_ = 0;
        stampJumps_ = 0;
        stampBad_ = 0;
        stampRestart_ = true;
        stampLagNow_.store(0.0);
        stampOk_.store(false);
        stampFresh_.store(false);
        holdSeconds_ = 0.0;
        holdDecided_ = false;
        holdNow_.store(0.0);
        holdSet_.store(false);
        holdProvisional_ = false;
        holdDecidedAt_ = 0.0;
        holdLostSeconds_ = 0.0;
        keptBottom_ = 0.0;
        smoothLate_ = 0.0;
        wasStamped_ = false;
        lastPullAt_ = -1.0;
    }

    // 機材が動き出す直前に呼ぶ。止まっていた間に溜まった音は、動き出した最初のブロックで目標の量まで捨てる。音切れではない
    // resetTarget：目標も最初の値へ戻す。マイクは機材がなくなった間の音切れで目標が増えたままになる（0.31・A3）
    void markStreamStart(bool resetTarget = false)
    {
        if (resetTarget)
            targetResetWanted_.store(true, std::memory_order_relaxed);
        streamStarting_.store(true, std::memory_order_release);
    }

    // 目標の最初の値（ms）。prepare の前に呼ぶ。アプリ毎の選択は同じ間隔で届くので少なくて足りる（仕様書 2.55）
    void setStartTargetMs(double ms) { startTargetMs_ = ms; }
    // 「何も鳴っていない」とみなす間隔。prepare の前に呼ぶ。ASIO のブロックが 60 ms より長い別の出力では、
    // 届く間隔が 60 ms を超えて毎回「止まった」扱いになって、数えられない音切れが続いた（4096 サンプルで 1 分に 133 ms。0.31 の検査）
    void setIdleSeconds(double seconds) { idleSeconds_ = seconds; }
    // 最初に読み始めるまで余分に溜める量。マイクは遅れを増やさないように 0 にする
    void setStampExtraSeconds(double seconds) { stampExtra_ = seconds; }
    // 時刻が届く前の Bp の見込み（ms）。負なら残量から見積もる。
    // アプリ毎の選択は本物の値が残量の見積もりと大きく違うので、最初の音で声の遅れが 60 ms 動いた（0.31 の検査）
    void setNoStampEstimateMs(double ms) { noStampEstimateMs_.store(ms, std::memory_order_relaxed); }

    // デスクトップ音声を直接流すときはバッファを詰めない（仕様書 6.7）。耳で聞く経路に入らないので詰めても得がなく、
    // 値が動かない方が揃えやすい。音切れしたときに増やすのは同じ。
    // このときは残量ではなく、Windows が音に付けた時刻を基準に読む位置を保つ。残量は受け取りの間隔で
    // 10 ms 単位に跳ねるが、時刻は機材の時計に乗っていて動かない
    void setHoldTarget(bool hold) { holdTarget_.store(hold, std::memory_order_relaxed); }
    // 目標を詰めない。詰めると受け取りの遅れが時間で変わるので、遅れの見込みを固定して揃えるマイクで使う（2026-11-08 の検査 D4）
    void setKeepTarget(bool keep) { keepTarget_.store(keep, std::memory_order_relaxed); }

    // 6.7 の Bp（出力のレートのサンプル数）。Windows の時刻から本体が読むまでの時間。
    // 時刻を読めない機材では、残量から同じ意味の値を見積もる
    // 音のスレッドから。溜まっている音を捨てて読み始めからやり直す。受け取り先を替えたときに前の音を鳴らさない（0.31）
    void discardBuffered()
    {
        read_ = write_.load(std::memory_order_acquire);
        resampler_.reset();
        state_ = State::Idle;
        suspectUnderrun_ = false;
        smoothFill_ = targetFill_;
        minFill_ = 1e30;
        windowElapsed_ = 0.0;
        backlogMin_ = 1e30;
        backlogElapsed_ = 0.0;
    }

    // 音のスレッドから。読み始めていて、前のブロックで足りていた（読み始める前と、足りなくなって待っている間は false）
    bool readingNow() const { return state_ == State::Running; }

    // 音のスレッドから。今の目標（秒）
    double targetSeconds() const { return inputRate_ > 0.0 ? targetFill_ / inputRate_ : 0.0; }

    int bufferedOutputSamples() const
    {
        const double target = targetNow_.load(std::memory_order_relaxed);
        const int byFill = static_cast<int>(target * outputRate_ / inputRate_ + 0.5) + block_;
        if (!holdTarget_.load(std::memory_order_relaxed))
            return byFill;
        if (stampOk_.load(std::memory_order_relaxed) && holdSet_.load(std::memory_order_relaxed))
            return static_cast<int>(std::lround(holdNow_.load(std::memory_order_relaxed) * outputRate_));
        const double estimate = noStampEstimateMs_.load(std::memory_order_relaxed);
        if (estimate >= 0.0)
            return static_cast<int>(std::lround(estimate * 0.001 * outputRate_));
        return byFill - static_cast<int>(kNoStampLeadSeconds * outputRate_ + 0.5);
    }

    // 音のスレッドから。今のブロックの先頭のサンプルが、Windows の時刻からどれだけ後に読まれたか（秒）。時刻で揃えていなければ負。
    // 「ずれを測る」が使う。読み始めの直後は Bp の値がまだ決まっていないので、実際に読んでいる位置を見る
    double readAgeSeconds() const { return stampOk_.load(std::memory_order_relaxed) && holdTarget_.load(std::memory_order_relaxed) ? lateNow_.load(std::memory_order_relaxed) : -1.0; }

    // 音のスレッドから。時刻で読めているときの Bp（秒）。読めていなければ負
    double holdSecondsNow() const { return stampOk_.load(std::memory_order_relaxed) && holdTarget_.load(std::memory_order_relaxed) && holdSet_.load(std::memory_order_relaxed) ? holdNow_.load(std::memory_order_relaxed) : -1.0; }

    // WASAPI のスレッドから呼ぶ。stampSeconds と streamPosition はパケットの先頭のサンプルに Windows が付けた
    // 時刻と再生位置（なければ負の値）。再生位置は止まっている間も進むので、再開しても時刻との関係が変わらない
    void push(const float* left, const float* right, int frames, double nowSeconds, double stampSeconds = -1.0, long long streamPosition = -1)
    {
        uint64_t w = write_.load(std::memory_order_relaxed);
        if (holdTarget_.load(std::memory_order_relaxed))
            updateStamp(stampSeconds, streamPosition, w, frames, nowSeconds);
        for (int i = 0; i < frames; ++i) {
            const size_t pos = static_cast<size_t>(w & (ringSize_ - 1));
            ring_[0][pos] = left[i];
            ring_[1][pos] = right[i];
            ++w;
        }
        write_.store(w, std::memory_order_release);
        const double previous = lastPush_.load(std::memory_order_relaxed);
        if (previous >= 0.0) {
            const double gap = nowSeconds - previous;
            // 再生が止まっていた間の空きは数えない
            if (gap < idleSeconds_ && gap > maxGapSeconds_.load(std::memory_order_relaxed))
                maxGapSeconds_.store(gap, std::memory_order_relaxed);
        }
        lastPush_.store(nowSeconds, std::memory_order_release);
    }

    // 音のスレッドから呼ぶ。足りない分は無音にする
    void pull(float* left, float* right, int n, double nowSeconds)
    {
        const uint64_t w = write_.load(std::memory_order_acquire);
        uint64_t avail = w - read_;
        const bool streamStart = streamStarting_.exchange(false, std::memory_order_acq_rel);
        const double previousPull = lastPullAt_;
        lastPullAt_ = nowSeconds;
        // 開き直しでなくても、音のスレッドが長く止まったら止まった分を捨てる。残すと 1 秒に 0.5 ms しか戻らず、
        // 200 ms の止まりが約 400 秒残った（0.31・B7）。ふだんの揺れでは捨てない
        const bool starting = streamStart || (previousPull >= 0.0 && nowSeconds - previousPull - static_cast<double>(n) / outputRate_ > kStallDropSeconds);
        if (streamStart && targetResetWanted_.exchange(false, std::memory_order_relaxed)) {
            targetFill_ = startTargetFill();
            underrunFloor_ = 0.0;
            maxGapSeconds_.store(0.0, std::memory_order_relaxed);
            // 時刻で読むマイクは Bp が遅れそのもの。決め直さないと増えたまま戻らない（0.31 の検査）
            if (holdDecided_ && holdTarget_.load(std::memory_order_relaxed)) {
                holdDecided_ = false;
                holdSet_.store(false, std::memory_order_relaxed);
                state_ = State::Idle;
            }
        }
        bool jumped = false;
        if (avail > ringSize_ / 2) {
            // 音のスレッドが長く止まっていた。古い音を捨てる。読み始める量より減らさない。
            // 192 kHz の再生先と 16384 サンプルのブロックで、捨てると読み始められないことを繰り返して無音のままになった（0.31 の検査）
            read_ = w - static_cast<uint64_t>(targetFill_ + inputRate_ * stampExtra_ + 2.0);
            avail = w - read_;
            jumped = true;
        }
        bool dropped = jumped;

        const double last = lastPush_.load(std::memory_order_acquire);
        const bool idle = last < 0.0 || nowSeconds - last > idleSeconds_;

        const double blockSeconds = static_cast<double>(n) / outputRate_;
        const double baseStep = inputRate_ / outputRate_;
        double fill = static_cast<double>(avail) + resampler_.available();

        // 時刻で揃えるとき：このブロックの先頭のサンプルが、付いた時刻からどれだけ後に出るか
        const bool stamped = holdTarget_.load(std::memory_order_relaxed) && stampOk_.load(std::memory_order_acquire);
        const double stampLag = stamped ? stampLagNow_.load(std::memory_order_acquire) : 0.0;
        double late = nowSeconds - (stampLag + (static_cast<double>(read_) - resampler_.available()) / inputRate_);

        // 機材を開き直す間も Windows の音は届き続ける。溜まった分を残すと、その分だけ遅れたままになっていた
        // （0.5 秒止まると 10 分後も 0.24 秒遅れていた。2026-11-08 の検査 1-1）。動き出した最初のブロックで、止まる前と同じ遅れに戻す
        if (starting) {
            if (stamped && holdDecided_) {
                // 時刻で揃えるときは、決めた時刻にぴったり戻す。読み始める前なら、読み始めるところで合わせる
                const double spare = static_cast<double>(avail) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0;
                const double skip = std::min((late - holdSeconds_) * inputRate_, spare);
                if (state_ == State::Running && skip >= 1.0) {
                    const uint64_t whole = static_cast<uint64_t>(skip);
                    read_ += whole;
                    late -= static_cast<double>(whole) / inputRate_;
                    smoothLate_ = late;
                    dropped = true;
                }
            } else {
                // 残量で揃えるときは、止まっていた時間の分だけ捨てる。届く音は 10 ms のかたまりなので、残量の目安まで捨てると
                // 捨てた瞬間の位置で最大 10 ms ずれる。止まる前に音を読んでいなければ（起動の直後）、目標まで捨てる
                double drop = 0.0;
                if (jumped) {
                    // もう目標まで捨てた。止まっていた時間の分をもう一度捨てると足りなくなる（0.30 の検査 D5）
                } else if (previousPull >= 0.0) {
                    const double stopped = nowSeconds - previousPull - blockSeconds;
                    if (stopped > kStartSlackSeconds)
                        drop = stopped * inputRate_;
                } else if (static_cast<double>(avail) > targetFill_ + inputRate_ * kStartSlackSeconds) {
                    drop = static_cast<double>(avail) - targetFill_;
                }
                drop = std::min(drop, static_cast<double>(avail) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0);
                // PC 全体が止まると、溜まるはずの音がまだ届いていない。目標より減らすと音切れになる（0.31）
                if (!streamStart)
                    drop = std::min(drop, fill - targetFill_);
                if (drop >= 1.0) {
                    const uint64_t whole = static_cast<uint64_t>(drop);
                    read_ += whole;
                    // 捨てた分だけ新しい音を読む。引かないと WASAPI の開き直しで閉じていた時間がそのまま Bp に入って、声と映像が 1 秒ずれたままになった（0.31 の検査）
                    late -= static_cast<double>(whole) / inputRate_;
                    dropped = true;
                }
            }
            avail = w - read_;
            fill = static_cast<double>(avail) + resampler_.available();
        }
        // 開き直しでない止まりで音を捨てたら 1 回数える。何も捨てていなければ数えない（0.31）
        if (dropped && !streamStart)
            overflows_.fetch_add(1, std::memory_order_relaxed);

        // 足りなくなった後に次のパケットが間に合ったら、本当の音切れ。来なければ再生が止まっただけ
        if (suspectUnderrun_) {
            if (last != suspectLastPush_) {
                suspectUnderrun_ = false;
                if (last - suspectLastPush_ < idleSeconds_) {
                    underruns_.fetch_add(1, std::memory_order_relaxed);
                    const double before = targetFill_;
                    // 上限より大きく始めた目標（長いブロック）を、音切れで上限まで下げない。下げると Bp が最大 166 ms 縮んで、
                    // 毎ブロック音切れしながら声と PC の音がずれた（16384 サンプルのブロック・検査 2026-11-12）
                    targetFill_ = std::max(before, std::min(targetFill_ + inputRate_ * kRaiseMs / 1000.0, inputRate_ * kMaxTargetMs / 1000.0));
                    // 音切れした大きさへは戻らない
                    underrunFloor_ = targetFill_;
                    if (holdDecided_) {
                        holdSeconds_ += (targetFill_ - before) / inputRate_;
                        holdNow_.store(holdSeconds_, std::memory_order_relaxed);
                    }
                }
            } else if (idle) {
                suspectUnderrun_ = false;
            }
        }

        if (state_ != State::Running) {
            // 時刻で揃えるときは、決まった時間が経ってから読み始める。止まって再開しても同じ位置に戻る
            const bool fresh = stampFresh_.load(std::memory_order_acquire);
            // 残量は受け取りの刻みで上下に 15 ms ほど動くので、基準を決める最初の読み始めは少し多めに溜める
            // 時刻を読めないマイクは読む前の残量が「目標＋1 ブロック」で落ち着く。少なく始めると声が 1 ブロック早いまま 10 秒ほど続いた（0.31 の検査）
            const double firstFill = stamped ? targetFill_ + inputRate_ * stampExtra_ : targetFill_ + (keepTarget_.load(std::memory_order_relaxed) ? static_cast<double>(n) * baseStep : 0.0);
            // 最初の基準も新しい時刻が届いてから決める。古い時刻のままだと無音の長さが Bp に入って、4 秒の無音で音が出なくなった（0.31 の検査）
            const bool due = stamped && holdDecided_ ? fresh && late >= holdSeconds_ && fill >= resampler_.groupDelay() + 2.0 : (!stamped || fresh) && fill >= firstFill;
            if (!idle && due) {
                // 読み始めてよい時刻はブロックごとにしか見ないので、過ぎた分（最大 1 ブロック）だけ読む位置を進める。
                // 進めないと再開のたびに PC の音が遅れて始まり、30 秒ほどかけて戻っていた（2026-11-08 の検査 1-2）
                if (stamped && holdDecided_) {
                    const double spare = static_cast<double>(w - read_) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0;
                    const double skip = std::min((late - holdSeconds_) * inputRate_, spare);
                    if (skip >= 1.0) {
                        const uint64_t whole = static_cast<uint64_t>(skip);
                        read_ += whole;
                        late -= static_cast<double>(whole) / inputRate_;
                        fill = static_cast<double>(w - read_) + resampler_.available();
                    }
                } else if ((stamped || keepTarget_.load(std::memory_order_relaxed)) && fill > firstFill + inputRate_ * kStartSlackSeconds) {
                    // まだ基準を決めていないのに溜まりすぎている。PC 全体が止まって一度に届いた。
                    // そのまま決めると止まりの長さが Bp に入って、開き直すまで残った（0.31 の検査）
                    const double spare = static_cast<double>(w - read_) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0;
                    const double skip = std::min(fill - firstFill, spare);
                    if (skip >= 1.0) {
                        const uint64_t whole = static_cast<uint64_t>(skip);
                        read_ += whole;
                        late -= static_cast<double>(whole) / inputRate_;
                        fill = static_cast<double>(w - read_) + resampler_.available();
                    }
                }
                state_ = State::Running;
                smoothFill_ = fill;
                smoothLate_ = late;
                fastLate_ = late;
                overSeconds_ = 0.0;
                underSeconds_ = 0.0;
                minFill_ = 1e30;
                windowElapsed_ = 0.0;
                backlogMin_ = 1e30;
                backlogElapsed_ = 0.0;
                holdDecidedAt_ = nowSeconds;
            } else {
                std::fill_n(left, n, 0.0f);
                std::fill_n(right, n, 0.0f);
                state_ = idle ? State::Idle : State::Prefill;
                fillNow_.store(fill, std::memory_order_relaxed);
                return;
            }
        }

        if (stamped) {
            // 最初に読み始めた位置を基準にする。読み始めに音が溜まっている量（目標）がそのまま余裕になる
            if (!holdDecided_) {
                holdSeconds_ = late;
                holdDecided_ = true;
                holdNow_.store(holdSeconds_, std::memory_order_relaxed);
                holdSet_.store(true, std::memory_order_relaxed);
                smoothLate_ = late;
                fastLate_ = late;
                overSeconds_ = 0.0;
                underSeconds_ = 0.0;
                underSeconds_ = 0.0;
                holdProvisional_ = true;
                holdDecidedAt_ = nowSeconds;
            } else if (holdProvisional_ && nowSeconds - holdDecidedAt_ >= kHoldSettleSeconds && std::abs(late - holdSeconds_) < kRealignSeconds) {
                // 止まりの直後は決め直さない。止まりの長さが基準に入った（読み始めの 2.5 秒後に 1 秒止まると Bp 990 ms。0.31 の検査）
                // 読み始めの時刻は少ないパケットから求めたので 2 ms ほど外れる。ならし終えた値で決め直す。
                // ならした値にも止まりが残っていることがあるので、基準から離れていたら今の基準のままにする
                if (std::abs(smoothLate_ - holdSeconds_) < kRealignSeconds)
                    holdSeconds_ = smoothLate_;
                holdNow_.store(holdSeconds_, std::memory_order_relaxed);
                holdProvisional_ = false;
            }
            // 音のスレッドが止まっていたなど、普段の揺れでは起きない大きさで外れたときはすぐ戻す
            const double off = late - holdSeconds_;
            if (off <= kRealignSeconds)
                holdLostSeconds_ = 0.0;
            if (off > kRealignSeconds) {
                const double spare = static_cast<double>(w - read_) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0;
                const double skip = std::min(off * inputRate_, spare);
                if (skip >= 1.0) {
                    const uint64_t whole = static_cast<uint64_t>(skip);
                    read_ += whole;
                    late -= static_cast<double>(whole) / inputRate_;
                    smoothLate_ = late;
                    fastLate_ = late;
                    overSeconds_ = 0.0;
                    underSeconds_ = 0.0;
                    if (!dropped)
                        overflows_.fetch_add(1, std::memory_order_relaxed);
                }
                // 飛ばしても基準に届かないまま続く。時刻と位置の関係そのものが動いた。届かない位置を追うと音切れが続くので決め直す（0.31 の検査）
                holdLostSeconds_ = late - holdSeconds_ > kRealignSeconds ? holdLostSeconds_ + blockSeconds : 0.0;
                if (holdLostSeconds_ >= std::max(kHoldLostSeconds, blockSeconds * 4.0)) {
                    holdLostSeconds_ = 0.0;
                    holdDecided_ = false;
                    holdSet_.store(false, std::memory_order_relaxed);
                    targetFill_ = startTargetFill();
                    underrunFloor_ = 0.0;
                    state_ = State::Prefill;
                    std::fill_n(left, n, 0.0f);
                    std::fill_n(right, n, 0.0f);
                    fillNow_.store(fill, std::memory_order_relaxed);
                    return;
                }
            } else if (off < -kRealignSeconds) {
                state_ = State::Prefill;
                std::fill_n(left, n, 0.0f);
                std::fill_n(right, n, 0.0f);
                fillNow_.store(fill, std::memory_order_relaxed);
                return;
            } else if (!holdProvisional_) {
                // 機材がブロックを落とすと、その分だけ PC の音が遅れたままになる。30 ms より短い止まりは速さの直しで戻すしかなく、
                // 20 ms の止まりが戻るまで 45 秒かかって声とずれていた（0.31 の検査）。
                // コールバックが一時的に遅れただけと見分けるために 0.4 秒（4 ブロック以上）続くのを見てから止まった分を飛ばす。5 ms より小さいずれは速さの直しに任せる（10 秒で戻る）
                fastLate_ += (late - fastLate_) * std::min(1.0, blockSeconds / kFastLateSeconds);
                overSeconds_ = fastLate_ - holdSeconds_ > kQuickRealignSeconds ? overSeconds_ + blockSeconds : 0.0;
                underSeconds_ = fastLate_ - holdSeconds_ < -kQuickRealignSeconds ? underSeconds_ + blockSeconds : 0.0;
                // 受け取りの側で音が欠けると読む位置が新しくなりすぎる。欠けた分だけ待って戻す。速さの直しでは 10 ms で 2 分かかった（0.31 の検査）
                if (underSeconds_ >= std::max(kQuickRealignWaitSeconds, blockSeconds * 4.0)) {
                    underSeconds_ = 0.0;
                    state_ = State::Prefill;
                    overflows_.fetch_add(1, std::memory_order_relaxed);
                    std::fill_n(left, n, 0.0f);
                    std::fill_n(right, n, 0.0f);
                    fillNow_.store(fill, std::memory_order_relaxed);
                    return;
                }
                if (overSeconds_ >= std::max(kQuickRealignWaitSeconds, blockSeconds * 4.0)) {
                    const double spare = static_cast<double>(w - read_) - static_cast<double>(n) * baseStep - resampler_.groupDelay() - 2.0;
                    // ならした値は止まりの分に届いていない。続いているのは確かめたので、今の位置から求める
                    const double skip = std::min((late - holdSeconds_) * inputRate_, spare);
                    overSeconds_ = 0.0;
                    underSeconds_ = 0.0;
                    if (skip >= 1.0) {
                        const uint64_t whole = static_cast<uint64_t>(skip);
                        read_ += whole;
                        late -= static_cast<double>(whole) / inputRate_;
                        // ならした値は止まりの前の位置の分を含むので引くと行き過ぎる。今の位置から始める
                        smoothLate_ = late;
                        fastLate_ = late;
                        if (!dropped)
                            overflows_.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            lateNow_.store(smoothLate_, std::memory_order_relaxed);
        }

        // 入力をリサンプラーへ移す
        const double need = static_cast<double>(n) * baseStep * (1.0 + kMaxCorrection) + resampler_.groupDelay() + 2.0;
        while (resampler_.available() < need && read_ < w) {
            const int chunk = static_cast<int>(std::min<uint64_t>(w - read_, kChunk));
            for (int i = 0; i < chunk; ++i) {
                const size_t pos = static_cast<size_t>((read_ + static_cast<uint64_t>(i)) & (ringSize_ - 1));
                transfer_[0][static_cast<size_t>(i)] = ring_[0][pos];
                transfer_[1][static_cast<size_t>(i)] = ring_[1][pos];
            }
            const float* in[2] = {transfer_[0].data(), transfer_[1].data()};
            resampler_.push(in, chunk);
            read_ += static_cast<uint64_t>(chunk);
        }

        float* out[2] = {left, right};
        const int made = resampler_.pull(out, n, baseStep * (1.0 + correction_));
        if (made < n) {
            std::fill(left + made, left + n, 0.0f);
            std::fill(right + made, right + n, 0.0f);
            if (idle) {
                // 何も鳴っていないだけ。音切れとして数えない
                state_ = State::Idle;
            } else {
                // まだ分からない。次のパケットが来るかどうかで決める
                suspectUnderrun_ = true;
                suspectLastPush_ = last;
                state_ = State::Prefill;
            }
            fillNow_.store(static_cast<double>(w - read_) + resampler_.available(), std::memory_order_relaxed);
            targetNow_.store(targetFill_, std::memory_order_relaxed);
            return;
        }

        // 残量を見て、ゆっくり速さを合わせる
        const double fillAfter = static_cast<double>(w - read_) + resampler_.available();
        const double smooth = blockSeconds / kSmoothSeconds;
        smoothFill_ += (fillAfter - smoothFill_) * std::min(1.0, smooth);
        // 時刻がないときの late は意味のない値なので、ならしに入れない。時刻が戻ったら今の値から始める
        // （戻った後に 3 分ほどずれが残っていた。2026-11-08 の検査 2-9）
        if (stamped && !wasStamped_) {
            smoothLate_ = late;
            integral_ = 0.0;
        } else if (stamped) {
            smoothLate_ += (late - smoothLate_) * std::min(1.0, smooth);
        }
        wasStamped_ = stamped;
        const double errorSeconds = stamped ? smoothLate_ - holdSeconds_ : (smoothFill_ - targetFill_) / inputRate_;
        // 速さの直しが上限に当たっている間は積まない。積むと戻った後で行き過ぎて、ずれが反対側へ出た（0.31 の検査）
        const double wanted = errorSeconds * kProportionalGain + integral_;
        if (std::abs(wanted) < kMaxCorrection || (wanted > 0.0) != (errorSeconds > 0.0))
            integral_ = std::clamp(integral_ + errorSeconds * blockSeconds * (stamped ? kStampIntegralGain : kIntegralGain), -kMaxCorrection, kMaxCorrection);
        correction_ = std::clamp(errorSeconds * kProportionalGain + integral_, -kMaxCorrection, kMaxCorrection);

        // 目標の床：一番長く空いた間隔を耐えられる量。音切れした後はその大きさも下回らない
        // 時刻で揃えるときは残量を目標へ寄せないので、実際に音切れしたときだけ増やす
        const double floor = std::max(underrunFloor_, inputRate_ * (maxGapSeconds_.load(std::memory_order_relaxed) - kPacketHalfSeconds + kFloorMarginSeconds) + block_ * baseStep);
        // マイクは目標を動かさない。一度の 50 ms の空きで 40→58 ms に増えて戻らず、声が遅れたままになった（0.31・B6）。
        // 本当に音切れしたときだけ上で増やす
        if (targetFill_ < floor && !stamped && !keepTarget_.load(std::memory_order_relaxed))
            targetFill_ = floor;

        // 受け取りだけが止まった後などに溜まった分は、ゆっくりでは 1 秒に 0.5 ms しか戻らない。
        // 揺れの底がずっと目標より多ければ、その分を捨てる（0.31）。揺れの底で見るので、大きな単位で届く機材でも捨てない
        if (!stamped) {
            backlogMin_ = std::min(backlogMin_, fillAfter);
            backlogElapsed_ += blockSeconds;
            if (backlogElapsed_ >= kBacklogWindowSeconds) {
                // マイクは溜まった分がそのまま声の遅れ。20 ms の止まりが 30 秒後も 5 ms 残ったので早めに捨てる（0.31 の検査）。
                // 落ち着いているときの揺れの底は目標より低いので、その底を基準にしないと捨てた後に揺れの幅の分だけ残る
                const bool keep = keepTarget_.load(std::memory_order_relaxed);
                double excess = std::min(backlogMin_ - targetFill_ - (keep ? keptBottom_ : 0.0), static_cast<double>(w - read_));
                // 平均が本当に目標より多い分しか捨てない。古い底だけで見ると、1 回の遅れの後に捨て続けて声が 20〜30 ms 早いまま戻らなかった（0.31 の検査）
                if (keep)
                    excess = std::min(excess, smoothFill_ - targetFill_);
                if (excess > inputRate_ * (keep ? kKeepBacklogLimitSeconds : kBacklogLimitSeconds)) {
                    read_ += static_cast<uint64_t>(excess);
                    smoothFill_ -= excess;
                    // 溜まっている間に積んだ直しを残すと、捨てた後に目標を 6 ms ほど下回って音切れになることがある
                    integral_ = settledIntegral_;
                    minFill_ = 1e30;
                    windowElapsed_ = 0.0;
                    overflows_.fetch_add(1, std::memory_order_relaxed);
                } else if (std::abs(smoothFill_ - targetFill_) < inputRate_ * 0.005) {
                    settledIntegral_ = integral_;
                    keptBottom_ = std::min(0.0, backlogMin_ - targetFill_);
                }
                backlogMin_ = 1e30;
                backlogElapsed_ = 0.0;
            }
        } else {
            backlogMin_ = 1e30;
            backlogElapsed_ = 0.0;
        }

        // 揺れの底を見て、余裕があれば目標を少しずつ詰める
        minFill_ = std::min(minFill_, fillAfter);
        windowElapsed_ += blockSeconds;
        if (windowElapsed_ >= kWindowSeconds) {
            const double safety = inputRate_ * kSafetyMs / 1000.0 + resampler_.groupDelay() + block_ * baseStep;
            const double spare = minFill_ - safety;
            if (spare > inputRate_ * 0.002 && !holdTarget_.load(std::memory_order_relaxed) && !keepTarget_.load(std::memory_order_relaxed)) {
                const double lower = std::min(spare * 0.5, inputRate_ * kLowerStepMs / 1000.0);
                targetFill_ = std::max(targetFill_ - lower, floor);
            }
            minFill_ = 1e30;
            windowElapsed_ = 0.0;
        }

        floorNow_.store(floor, std::memory_order_relaxed);
        fillNow_.store(fillAfter, std::memory_order_relaxed);
        targetNow_.store(targetFill_, std::memory_order_relaxed);
    }

    Stats stats() const
    {
        Stats s;
        s.underruns = underruns_.load(std::memory_order_relaxed);
        s.overflows = overflows_.load(std::memory_order_relaxed);
        s.targetMs = targetNow_.load(std::memory_order_relaxed) * 1000.0 / inputRate_;
        s.fillMs = fillNow_.load(std::memory_order_relaxed) * 1000.0 / inputRate_;
        s.correctionPpm = correction_ * 1e6;
        s.maxGapMs = maxGapSeconds_.load(std::memory_order_relaxed) * 1000.0;
        s.floorMs = floorNow_.load(std::memory_order_relaxed) * 1000.0 / inputRate_;
        s.stamped = holdTarget_.load(std::memory_order_relaxed) && stampOk_.load(std::memory_order_relaxed);
        s.holdMs = holdNow_.load(std::memory_order_relaxed) * 1000.0;
        s.holdSet = holdSet_.load(std::memory_order_relaxed);
        return s;
    }

private:
    enum class State { Idle, Prefill, Running };

    // 時刻とサンプルの位置の関係をならす。1 パケットごとの時刻は ±3 ms ほど揺れるが、1〜2 秒ならすと ±0.4 ms に収まる
    void updateStamp(double stamp, long long position, uint64_t firstIndex, int frames, double now)
    {
        // 再生が止まると Windows の再生位置も止まるので、再開で時刻との関係が変わる。新しい時刻が来るまで読み始めない
        const double previous = lastPush_.load(std::memory_order_relaxed);
        if (previous < 0.0 || now - previous > idleSeconds_) {
            stampRestart_ = true;
            stampFresh_.store(false, std::memory_order_release);
        }
        if (stamp <= 0.0 || std::abs(stamp - now) > kStampMaxOffsetSeconds) {
            // 読めない時刻が続くドライバーでは残量で揃える
            if (++stampBad_ >= kStampBadLimit)
                stampOk_.store(false, std::memory_order_release);
            return;
        }
        stampBad_ = 0;
        const double index = static_cast<double>(firstIndex);
        const double streamAt = position >= 0 ? static_cast<double>(position) : index;
        const double lag = stamp - streamAt / inputRate_;
        const double diff = lag - stampLag_;
        if (stampCount_ == 0 || (stampRestart_ && position < 0)) {
            stampLag_ = lag;
            stampCount_ = 1;
            stampJumps_ = 0;
        } else if (std::abs(diff) > kStampJumpSeconds) {
            // 1 回だけなら外れ値。再開の直後か、続くなら本当に動いた
            if (!stampRestart_ && ++stampJumps_ < kStampJumpLimit)
                return;
            stampLag_ = lag;
            stampCount_ = 1;
            stampJumps_ = 0;
        } else {
            stampJumps_ = 0;
            stampCount_ = std::min(stampCount_ + 1, 1000000);
            stampLag_ += diff * std::max(1.0 / stampCount_, static_cast<double>(frames) / inputRate_ / kStampSmoothSeconds);
        }
        stampRestart_ = false;
        // 音のスレッドが使うのは、リングの番号 0 に当たる時刻
        stampLagNow_.store(stampLag_ + (streamAt - index) / inputRate_, std::memory_order_release);
        stampFresh_.store(true, std::memory_order_release);
        stampOk_.store(true, std::memory_order_release);
    }

    static constexpr size_t kRing = 1 << 18;   // 輪の一番小さい大きさ
    static constexpr int kChunk = 256;
    static constexpr double kIdleSeconds = 0.060;
    static constexpr double kInitialTargetMs = 40.0;
    static constexpr double kMaxTargetMs = 200.0;
    static constexpr double kRaiseMs = 5.0;
    static constexpr double kLowerStepMs = 1.0;
    static constexpr double kSafetyMs = 1.0;
    static constexpr double kWindowSeconds = 10.0;
    static constexpr double kBacklogWindowSeconds = 2.0;
    static constexpr double kBacklogLimitSeconds = 0.030;
    static constexpr double kKeepBacklogLimitSeconds = 0.008;
    static constexpr double kHoldLostSeconds = 1.0;
    static constexpr double kPacketHalfSeconds = 0.005;   // パケットの間隔の半分。平均の残量は山より低い
    static constexpr double kFloorMarginSeconds = 0.003;
    static constexpr double kSmoothSeconds = 1.0;
    static constexpr double kProportionalGain = 0.05;   // 1 ms のずれで 50 ppm
    static constexpr double kIntegralGain = 0.002;
    static constexpr double kMaxCorrection = 500e-6;
    static constexpr double kStampIntegralGain = 0.0005;    // 時刻は静かなので行き過ぎないように弱くする
    static constexpr double kHoldSettleSeconds = 3.0;
    static constexpr double kStampExtraSeconds = 0.010;
    // 音のスレッドがこれ以上止まったら、止まった分を捨てる。残すと 1 秒に 0.5 ms しか戻らず、99 ms の止まりが 200 秒残った（0.31）。これより短い分は下の溜まりの見張りが捨てる
    static constexpr double kStallDropSeconds = 0.050;
    double startTargetFill() const { return inputRate_ * startTargetMs_ / 1000.0; }
    static constexpr double kStampSmoothSeconds = 2.0;
    static constexpr double kStampMaxOffsetSeconds = 0.5;   // これより外れた時刻は使わない
    static constexpr double kStampJumpSeconds = 0.025;
    static constexpr int kStampJumpLimit = 5;
    static constexpr int kStampBadLimit = 20;
    static constexpr double kRealignSeconds = 0.030;        // 30 ms より外れたら待つか飛ばす
    static constexpr double kFastLateSeconds = 0.050;       // 短い止まりを見つけるときのならし
    static constexpr double kQuickRealignSeconds = 0.005;   // ならした位置がこれより外れて
    static constexpr double kQuickRealignWaitSeconds = 0.400;   // これだけ続いたら飛ばすか待つ
    static constexpr double kStartSlackSeconds = 0.010;     // 動き出したときに、目標よりこれ以上多ければ捨てる
    // 時刻を読めない機材の Bp の見積もり。受け取った時刻は機材が音を出す時刻より先に来ない分を、
    // Babyface Pro の実測（残量 40 ms で声とPC の音がほぼ揃う）に合わせて引く
    static constexpr double kNoStampLeadSeconds = 0.030;

    double inputRate_ = 48000.0;
    double outputRate_ = 48000.0;
    int block_ = 128;
    double startTargetMs_ = kInitialTargetMs;
    double idleSeconds_ = kIdleSeconds;
    double stampExtra_ = kStampExtraSeconds;
    std::atomic<double> noStampEstimateMs_{-1.0};
    std::atomic<double> lateNow_{0.0};
    double fastLate_ = 0.0;
    double overSeconds_ = 0.0;
    double underSeconds_ = 0.0;

    VariableResampler resampler_;
    std::vector<float> ring_[2];
    std::vector<float> transfer_[2];
    std::atomic<uint64_t> write_{0};
    uint64_t read_ = 0;
    std::atomic<double> lastPush_{-1.0};
    std::atomic<long long> underruns_{0};
    std::atomic<long long> overflows_{0};
    std::atomic<bool> streamStarting_{true};
    std::atomic<bool> holdTarget_{false};
    std::atomic<bool> keepTarget_{false};
    std::atomic<bool> targetResetWanted_{false};
    std::atomic<double> fillNow_{0.0};
    std::atomic<double> targetNow_{0.0};
    std::atomic<double> floorNow_{0.0};
    std::atomic<double> maxGapSeconds_{0.0};
    std::atomic<double> stampLagNow_{0.0};
    std::atomic<bool> stampOk_{false};
    std::atomic<bool> stampFresh_{false};
    std::atomic<double> holdNow_{0.0};
    std::atomic<bool> holdSet_{false};

    // WASAPI のスレッドだけが触る
    double stampLag_ = 0.0;
    int stampCount_ = 0;
    int stampJumps_ = 0;
    int stampBad_ = 0;
    bool stampRestart_ = true;

    // 音のスレッドだけが触る
    double holdSeconds_ = 0.0;
    double holdLostSeconds_ = 0.0;
    double keptBottom_ = 0.0;   // 落ち着いているときの揺れの底と目標の差
    size_t ringSize_ = kRing;
    bool holdDecided_ = false;
    double smoothLate_ = 0.0;
    bool holdProvisional_ = false;
    double holdDecidedAt_ = 0.0;
    bool wasStamped_ = false;
    double lastPullAt_ = -1.0;   // 前のブロックを読んだ時刻。開き直しで止まっていた時間を求める

    State state_ = State::Idle;
    bool suspectUnderrun_ = false;
    double suspectLastPush_ = -1.0;
    double targetFill_ = 0.0;
    double minFill_ = 1e30;
    double backlogMin_ = 1e30;
    double settledIntegral_ = 0.0;   // 残量が目標の近くにあったときの速さの直し（時計の差の分）
    double backlogElapsed_ = 0.0;
    double windowElapsed_ = 0.0;
    double underrunFloor_ = 0.0;
    double smoothFill_ = 0.0;
    double integral_ = 0.0;
    double correction_ = 0.0;
};

} // namespace unleashing
