// VST スロットと VST の並び（仕様書 9 章）。MixerEngine の AudioChain の実装。
// 読み込み・準備・破棄は画面のスレッドで行い、音のスレッドでは process だけを呼ぶ。
#pragma once

#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

#include "../core/MixerEngine.h"
#include "AppFiles.h"
#include "HangWatch.h"
#include "Lang.h"   // 画面に出す字（仕様書 2.145）。test_vst はこの見出しを直に読むので、ここでも読む

namespace unleashing {

// 本体には拍の情報がない。VST には止まっている 120 BPM・4/4 として答える。
// iZotope の解析（Ozone の Master Assistant・VEA）は再生中でないと始まらないので、その VST の窓を開いている間だけ
// 「再生中」と進む位置を伝える（仕様書 2.59）。止まっている間の値は前と 1 つも変わらない。
// 音のスレッドから呼ばれるので、メモリを確保しない
class HostPlayHead final : public juce::AudioPlayHead {
public:
    juce::Optional<PositionInfo> getPosition() const override
    {
        const bool rolling = rolling_.load(std::memory_order_relaxed);
        const juce::int64 samples = rolling ? samples_.load(std::memory_order_relaxed) : juce::int64{0};
        const double seconds = static_cast<double>(samples) / rate_.load(std::memory_order_relaxed);
        const double ppq = seconds * kBeatsPerSecond;
        PositionInfo info;
        info.setBpm(120.0);
        info.setTimeSignature(TimeSignature{});
        info.setTimeInSamples(samples);
        info.setTimeInSeconds(seconds);
        info.setPpqPosition(ppq);
        info.setPpqPositionOfLastBarStart(std::floor(ppq / 4.0) * 4.0);
        info.setIsPlaying(rolling);
        return info;
    }

    void setRolling(bool rolling) { rolling_.store(rolling, std::memory_order_relaxed); }   // 画面のスレッドから
    void setRate(double rate) { rate_.store(rate > 0.0 ? rate : 48000.0, std::memory_order_relaxed); }

    // 音のスレッドから。1 ブロック処理した後に呼ぶ。止まったら次に動くときは 0 から
    void advance(int n)
    {
        samples_.store(rolling_.load(std::memory_order_relaxed) ? samples_.load(std::memory_order_relaxed) + n : juce::int64{0}, std::memory_order_relaxed);
    }

private:
    static constexpr double kBeatsPerSecond = 2.0;   // 120 BPM
    std::atomic<bool> rolling_{false};
    std::atomic<juce::int64> samples_{0};
    std::atomic<double> rate_{48000.0};
};

class VstSlot final : private juce::AudioProcessorListener {
public:
    enum class Status { NotLoaded, Loaded, LoadFailed };

    static constexpr int kBadBlocksToIsolate = 20;
    static constexpr double kOnOffFadeMs = 10.0;

    juce::PluginDescription description;
    juce::MemoryBlock pendingState;   // 読み込む前に戻す中身
    juce::String failReason;
    Status status = Status::NotLoaded;
    std::atomic<bool> on{true};
    std::atomic<bool> isolated{false};     // 音の異常で止めた
    std::atomic<bool> threwInAudio{false}; // 音の処理の中で例外を投げたので止めた（2.24）
    std::atomic<bool> rateBlocked{false};  // このレートでは使えない（仕様書 9.3）
    std::atomic<long long> badBlocks{0};
    std::atomic<int> keySource{KeyNone};   // サイドチェインに渡す音（仕様書 9.5）
    const MixerEngine* keyFrom = nullptr;  // サイドチェインの音を読む先。読み込む前に決める

    // 今どの VST の処理の中にいるか。固まったときに名前を出すために使う（仕様書 4.2）
    static std::atomic<const VstSlot*>& currentlyProcessing()
    {
        static std::atomic<const VstSlot*> current{nullptr};
        return current;
    }

    // 1 ブロックの中で一番時間を使った VST（仕様書 2.85）。音のスレッドだけが書いて読む。行の番号（rowId）と QPC の刻み
    struct Slowest {
        juce::uint32 row = 0;
        juce::int64 ticks = 0;
    };
    static Slowest& slowestInBlock()
    {
        static Slowest slowest;
        return slowest;
    }

    VstSlot() = default;

    // 閉じずに手放す。残った VST が自分のスレッドから知らせてくるので、先に聞くのをやめる。
    // 聞いたままだと消えたこの行へ書き込んで落ちる（0.31 の検査）
    void forgetInstance()
    {
        try {
            instance_->removeListener(this);
        } catch (...) {
        }
        juce::ignoreUnused(instance_.release());
    }

    ~VstSlot() override
    {
        if (instance_) {
            // JUCE のデストラクタの中で VST が投げると受け止められず、本体ごと終わる（仕様書 2.24・0.31・A5）。
            // 一度投げた VST は閉じずに手放す（読み込みのときと同じ。小さな漏れで済ませる）
            if (threwOutsideAudio_ || threwInAudio.load()) {
                AppLog::instance().write("plugin threw earlier, leaving it open: " + description.name);
                forgetInstance();
                return;
            }
            try {
                // 閉じる前に片付けを呼ぶ。ここで投げる VST も手放す
                instance_->releaseResources();
            } catch (...) {
                AppLog::instance().write("plugin threw while releasing: " + description.name);
                forgetInstance();
                return;
            }
            try {
                instance_->removeListener(this);
                // 閉じるのに時間が掛かる VST、閉じたまま戻らない VST が記録から分かるようにする
                const auto name = instance_->getName();
                AppLog::instance().write("closing plugin " + name);
                HangWatch::Doing doing("closing plugin " + name);
                const double started = juce::Time::getMillisecondCounterHiRes();
                instance_.reset();
                const double ms = juce::Time::getMillisecondCounterHiRes() - started;
                if (ms >= 200.0)
                    AppLog::instance().write("closed plugin " + name + " in " + juce::String(ms, 0) + " ms");
            } catch (...) {
                AppLog::instance().write("plugin threw while closing: " + description.name);
            }
        }
    }
    VstSlot(const VstSlot&) = delete;
    VstSlot& operator=(const VstSlot&) = delete;

    bool isMonoOnly() const { return monoOnly_; }
    int totalChannels() const { return totalChannels_; }

    // サイドチェインの入力を持つ VST か（仕様書 9.5）
    bool hasSideInput() const { return instance_ != nullptr && instance_->getBusCount(true) > 1; }
    // その入力が今有効か。有効でない VST に音を渡すには、読み込み直しが要る
    bool sideActive() const { return sideChannels_ > 0; }
    juce::AudioPluginInstance* instance() const { return instance_.get(); }

    // VST の窓を開いている間に中で何かが変わったか。読むと元に戻る。保存の合図に使う
    bool takeChanged() { return changed_.exchange(false, std::memory_order_relaxed); }

    // --- 「＊」のための比べ方（仕様書 11.1）。画面のスレッドから -------------------------
    // 人が VST の中身を変えられるのは VST の窓だけ。窓を開いていない間の変化は VST が自分で動いた分とする
    // （ノイズを追い続けるモード・メーターの値など）。音を流すだけで中身が変わる VST は普通にある
    void windowOpened()
    {
        noteClosedChange(fingerprint());
        touched_ = true;
        windowOpen_.store(true, std::memory_order_relaxed);
        // 解析が再生中でないと始まらない VST（仕様書 2.59）。Ozone 11 と VEA で伝えても音が 1 ビットも変わらないことを確かめた
        if (rollsWhileWindowOpen())
            playHead_.setRolling(true);
    }

    void windowClosed()
    {
        playHead_.setRolling(false);
        windowOpen_.store(false, std::memory_order_relaxed);
        lastClosed_ = fingerprint();
    }

    // 窓を開いている間だけ再生中と伝える VST。ほかの VST は再生中で動きや音が変わることがあるので、いつも止まった形のまま
    bool rollsWhileWindowOpen() const { return description.manufacturerName.containsIgnoreCase("iZotope"); }
    const juce::AudioPlayHead& playHeadForTest() const { return playHead_; }

    // 行の見分け。同じ VST を並べ替えたことも分かるように、1 行ごとに違う番号を持つ
    juce::uint32 rowId = nextRowId();
    static juce::uint32 nextRowId()
    {
        static std::atomic<juce::uint32> next{0};
        return ++next;
    }

    bool hasBaseline() const { return hasBaseline_; }

    void takeBaseline()
    {
        baseline_ = lastClosed_ = fingerprint();
        hasBaseline_ = true;
        touched_ = windowOpen_.load(std::memory_order_relaxed);
    }

    // known：保存のために今読んだ中身。あればもう一度読まない（重い VST は中身を出すのに数十 ms かかる・最適化 2026-11-12）
    bool differsFromBaseline(const juce::MemoryBlock* known = nullptr)
    {
        if (!hasBaseline_)
            return true;   // 基準の後に足した VST
        const auto now = fingerprint(known);
        noteClosedChange(now);
        if (!touched_)
            return false;
        if (!selfChanging_)
            return now.state != baseline_.state;
        // 自分で動く VST は中身の全部を比べられない。自分で動かないつまみだけを比べる
        const auto n = std::min({now.params.size(), baseline_.params.size(), selfMovingCount_});
        for (size_t i = 0; i < n; ++i)
            if (!selfMoving_[i].load(std::memory_order_relaxed) && now.params[i] != baseline_.params[i])
                return true;
        return false;
    }

    bool selfChanging() const { return selfChanging_; }

    // 画面のスレッドから。出来上がった実体を受け取って準備する
    bool attach(std::unique_ptr<juce::AudioPluginInstance> inst, double sampleRate, int maxBlock, juce::String& error)
    {
        if (!inst) {
            if (error.isEmpty())
                error = lang::tr("読み込めませんでした");
            status = Status::LoadFailed;
            failReason = error;
            return false;
        }
        // 入出力の形を決める所で C++ の例外を投げた VST も、準備の途中で投げたときと同じく実体を手放して読めなかったことにする。
        // 前はここが受け止めの外で、例外が attach の外へ出て、投げた直後の実体をその場で片付けた（最終チェック 1 回目の C2）
        bool layoutOk = false;
        try {
            layoutOk = configureLayout(*inst);
        } catch (...) {
            juce::ignoreUnused(inst.release());
            error = lang::tr("VST が準備の途中でエラーを出したので、読み込みをやめました");
            status = Status::LoadFailed;
            failReason = error;
            return false;
        }
        // 多すぎるチャンネルを戻すのを断る VST は、配列の外を触らないように読まない（0.31・D6）
        if (!layoutOk || totalChannels_ > kMaxChannels) {
            error = lang::tr("入出力の形が合いません");
            status = Status::LoadFailed;
            failReason = error;
            return false;
        }
        instance_ = std::move(inst);
        // VST が準備の途中で C++ の例外を投げたら、その VST だけ読めなかったことにする（2.24）。
        // 壊れた実体の後片付けで落ちることがあるので、実体は手放さずに置いておく（小さな漏れで済ませる）
        try {
            instance_->setPlayHead(&playHead_);
            // 中身を戻してから準備する。中身で遅延が変わる VST があるので、準備の後の値を信じる
            if (pendingState.getSize() > 0)
                instance_->setStateInformation(pendingState.getData(), static_cast<int>(pendingState.getSize()));
            prepareInstance(sampleRate, maxBlock);
        } catch (...) {
            juce::ignoreUnused(instance_.release());
            error = lang::tr("VST が準備の途中でエラーを出したので、読み込みをやめました");
            status = Status::LoadFailed;
            failReason = error;
            return false;
        }
        selfMovingCount_ = static_cast<size_t>(instance_->getParameters().size());
        selfMoving_ = std::make_unique<std::atomic<bool>[]>(selfMovingCount_);
        // 「未読み込み」の行を後から読み込んだときも、それ自体は変更ではない
        lastClosed_ = fingerprint();
        if (hasBaseline_)
            baseline_ = lastClosed_;
        // 読み込んだ中身を戻した直後の中身。保存のときにこれから変わっていなければ、読み込んだ中身を書く（savedState）
        stateAtLoad_ = pendingState.isEmpty() ? juce::MemoryBlock() : lastClosed_.state;
        instance_->addListener(this);
        status = Status::Loaded;
        failReason.clear();
        updateRateBlock(sampleRate);
        return true;
    }

    // 画面のスレッドから。レートやバッファが変わったとき。音は止まっている前提（仕様書 3.1）
    void reconfigure(double sampleRate, int maxBlock)
    {
        bool threw = false;
        preparedRate_ = sampleRate;
        preparedBlock_ = maxBlock;
        // 本体の入れ物はどの道でも先に今の大きさにする。音のスレッドは止めた行にも毎ブロック素通しの音を書くので、
        // 前の大きさのままだと、バッファを大きくしたときに入れ物の外へ書いた（v0.34 の検査 3 回目）
        if (instance_)
            prepareBuffers(sampleRate, maxBlock);
        // 音の処理の中で投げて止めた VST（「再開」をまだ押していない）は触らない。片付けで落ちることがある実体なので、
        // 前はここで準備し直して止めたのを解き、音の処理でまた呼んでいた（検査・2026-11-12）。「再開」で今のレートで準備し直す
        if (threwInAudio.load() && isolated.load(std::memory_order_acquire)) {
            needsPrepare_ = true;
            consecutiveBad_ = 0;
            updateRateBlock(sampleRate);
            return;
        }
        if (instance_) {
            // レートやバッファを変えたときに投げると、機材が動き出す前に例外が出て無音のままになった（仕様書 2.24・0.31・A5）。
            // その VST だけ止める。行に「再開」が出る
            try {
                instance_->releaseResources();
                prepareVst(sampleRate, maxBlock);
                dryDelay_.setDelayNow(latencySamples());
                onMix_ = on.load() ? 1.0f : 0.0f;
                lastClosed_ = fingerprint();   // 準備で中身が変わる VST がある。自分で動いた分に数えない
            } catch (...) {
                threw = true;
                threwOutsideAudio_ = true;
                AppLog::instance().write("plugin threw while preparing: " + description.name);
            }
        }
        needsPrepare_ = threw;
        isolated.store(threw);
        consecutiveBad_ = 0;
        updateRateBlock(sampleRate);
    }

    static bool isEmptyVst3State(const juce::MemoryBlock& state)
    {
        if (state.getSize() > 256)
            return false;
        const auto xml = juce::AudioProcessor::getXmlFromBinary(state.getData(), static_cast<int>(state.getSize()));
        if (xml == nullptr || !xml->hasTagName("VST3PluginState"))
            return false;
        // 成功と言いながら 0 バイトのときは、JUCE は「0.」とだけ書いた子を作る。これも空（0.31 の検査）
        for (const auto* child : xml->getChildIterator())
            if (!child->getAllSubText().trim().equalsIgnoreCase("0."))
                return false;
        return true;
    }

    // 画面のスレッドから。今の中身を取り出す。読み込んでいない行は覚えている中身を返す
    juce::MemoryBlock currentState() const
    {
        if (!instance_)
            return pendingState;
        HangWatch::Doing doing("reading the state of " + description.name);
        juce::MemoryBlock out;
        // VST が例外を投げると保存が丸ごと止まり、閉じるときの片付けも飛んだ。最後に読めた中身で保存を続ける。
        // 読み込んだときの中身へ戻すと、その回の変更が消えた（0.31・A10）
        try {
            instance_->getStateInformation(out);
            // 今まで中身を出していた VST が急に空を返したら、最後に読めた中身を残す。
            // VST3 は取り出しに失敗しても、中身のない入れ物を返す（JUCE の形）ので、それも空として見る
            if (out.isEmpty() || isEmptyVst3State(out)) {
                if (!lastReadState_.isEmpty())
                    return lastReadState_;
                // 読み込んだ直後から空を返す VST（体験版など）。読み込んだ中身を残さないと次の保存で消えた（0.31 の検査）
                if (!pendingState.isEmpty())
                    return pendingState;
            }
            lastReadState_ = out;
        } catch (...) {
            threwOutsideAudio_ = true;
            AppLog::instance().write("plugin threw while reading its state: " + description.name);
            return !lastReadState_.isEmpty() ? lastReadState_ : pendingState;
        }
        return out;
    }

    // 画面のスレッドから。保存に書く中身（最終チェック 1 回目の C6）。今の中身が、読み込んだ中身を戻した直後の中身から変わっていなければ、
    // 読み込んだ中身をそのまま書く。中身を黙って受け付けない VST（認証切れ・版の違い）は初期の中身を返すので、それを書くと元の設定が消えた
    // （JUCE の setStateInformation は受け付けたかどうかを返さない）。変わっていれば今の中身。窓を開いたかでは決めない：
    // 同じ VST の別のインスタンスの窓や iZotope の Visual Mixer・Relay から、窓を開かずに中身を変える VST がある（再検査の後戻り 1）。
    // current は今読んだ中身。保存と「＊」の比べで 2 回読まないように渡す
    juce::MemoryBlock savedState(const juce::MemoryBlock& current) const
    {
        return !pendingState.isEmpty() && !stateAtLoad_.isEmpty() && current == stateAtLoad_ ? pendingState : current;
    }
    juce::MemoryBlock savedState() const { return savedState(currentState()); }

    // 画面のスレッドから。「再開」のボタン。VST を初期化して戻す。
    // isolated の間は音のスレッドがこの VST を呼ばないので、ここで触ってよい
    void resume()
    {
        if (!isolated.load(std::memory_order_acquire))
            return;
        if (instance_) {
            // 止めた VST はまた投げることがある。止めたままにする（0.31・A5）。準備に失敗していたらここで準備し直す。
            // しないと、受け付けていないレートとブロックで音の処理を呼んでしまう
            try {
                if (needsPrepare_) {
                    // VST だけを準備し直す。入れ物は reconfigure で今の大きさになっていて、音のスレッドが使っている。
                    // 前はここで作り直していて、使っている途中の入れ物を手放した。素通しからは音のスレッドがいつもどおりつなぐ（v0.34 の検査 3 回目）
                    // 準備を先に呼ぶ。先にブロックの大きさを渡すと、JUCE の VST3 は「動いている形と同じ」と見て準備を飛ばし、
                    // 大きくしたバッファで VST が前の大きさのまま呼ばれた（前の版から。v0.34 の検査 3 回目の試験で分かった）
                    instance_->prepareToPlay(preparedRate_, preparedBlock_);
                    instance_->setRateAndBufferSizeDetails(preparedRate_, preparedBlock_);
                    needsPrepare_ = false;
                } else {
                    instance_->reset();
                }
            } catch (...) {
                threwOutsideAudio_ = true;
                AppLog::instance().write("plugin threw while resuming: " + description.name);
                return;
            }
        }
        consecutiveBad_ = 0;
        isolated.store(false, std::memory_order_release);
    }

    int latencySamples() const { return instance_ ? instance_->getLatencySamples() : 0; }
    int bufferFramesForTest() const { return dry_.frames(); }   // 試験で使う。本体の入れ物の大きさ

    bool isProcessing() const
    {
        return instance_ != nullptr && on.load(std::memory_order_relaxed) && !isStopped();
    }

    // SYNCROOM の VST か。レートの制限に使う（仕様書 9.3）
    bool isSyncroom() const { return description.name.containsIgnoreCase("syncroom"); }

    // 音のスレッドから
    void process(float* const* io, int n)
    {
        // 読み込んでいない行は飛ばす（仕様書 9.4）
        if (!instance_)
            return;

        // OFF のときも遅延を残すために、いつも遅れた元の音を作っておく
        std::copy_n(io[0], n, dry_.data()[0]);
        std::copy_n(io[1], n, dry_.data()[1]);
        const int latency = latencySamples();
        // 動いている間に VST が遅延を変えたら、素通しも 10 ms でつないで移る。OFF の行と止めた行では素通しがそのまま列の音なので、
        // 一度に替えると段差で飛んだ（v0.34 の検査 3 回目）
        if (dryDelay_.delay() != latency)
            dryDelay_.setDelay(latency);
        dryDelay_.process(dry_.data(), n);

        if (isStopped()) {
            // 止めた VST は呼ばない。戻すときは素通しからつなぐ
            onMix_ = 0.0f;
            copyDry(io, n);
            return;
        }

        // ON/OFF はいつも本体でつなぐ（仕様書 9.1）。VST 自身の bypass には触らない。
        // OFF の間も呼び続けるのは、戻したときに古い音を出さないため。壊れていないかも見ておく
        runInstance(io, n);
        finishBlock(io, n);

        const float target = on.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
        if (target == 1.0f && onMix_ == 1.0f)
            return;
        if (target == 0.0f && onMix_ == 0.0f)
            copyDry(io, n);
        else
            blendWithDry(io, n, target);
    }

private:
    // JUCE の AudioBuffer がメモリを確保せずに持てる範囲（32 本未満）に収める。
    // 前は 16 で、出力が 10 組（20 本）の SYNCROOM の VST3 1.1.2 は余りの 9 組を切って読んでいた。SYNCROOM は切った出力にも
    // 書き込むので、最初の処理で落ちた（2026-11-11 受け取った人の報告。この PC でも再現）。全部つないだままなら落ちない
    static constexpr int kMaxChannels = 31;

    bool isStopped() const
    {
        return isolated.load(std::memory_order_acquire) || rateBlocked.load(std::memory_order_acquire);
    }

    void runInstance(float* const* io, int n)
    {
        float* channels[kMaxChannels] = {};
        const int total = totalChannels_;
        if (monoOnly_) {
            for (int i = 0; i < n; ++i)
                mono_[static_cast<size_t>(i)] = 0.5f * (io[0][i] + io[1][i]);
            channels[0] = mono_.data();
        } else {
            channels[0] = io[0];
            channels[1] = io[1];
        }
        for (int c = monoOnly_ ? 1 : 2; c < total; ++c) {
            channels[c] = extra_[static_cast<size_t>(c)].data();
            std::fill_n(channels[c], n, 0.0f);
        }
        // サイドチェイン（仕様書 9.5）。「なし」のときは無音のまま
        if (sideChannels_ > 0 && keyFrom != nullptr) {
            if (const float* const* key = keyFrom->keyBuffer(keySource.load(std::memory_order_relaxed))) {
                float* left = channels[sideStart_];
                if (sideChannels_ == 1) {
                    for (int i = 0; i < n; ++i)
                        left[i] = 0.5f * (key[0][i] + key[1][i]);
                } else {
                    std::copy_n(key[0], n, left);
                    std::copy_n(key[1], n, channels[sideStart_ + 1]);
                }
            }
        }

        juce::AudioBuffer<float> buffer(channels, total, n);
        midi_.clear();
        auto& current = currentlyProcessing();
        current.store(this, std::memory_order_relaxed);
        const auto started = juce::Time::getHighResolutionTicks();
        // VST が C++ の例外を投げても本体ごと落ちないように受け止めて、その VST を止める（2.24。Clarity Vx V17 の報告）
        try {
            instance_->processBlock(buffer, midi_);
            // 処理が長かった回に、どの VST が時間を使ったかを残す（仕様書 2.85）
            const auto spent = juce::Time::getHighResolutionTicks() - started;
            auto& slowest = slowestInBlock();
            if (spent > slowest.ticks) {
                slowest.ticks = spent;
                slowest.row = rowId;
            }
        } catch (...) {
            current.store(nullptr, std::memory_order_relaxed);
            for (int c = 0; c < 2; ++c)
                std::fill_n(io[c], n, 0.0f);
            threwInAudio.store(true, std::memory_order_relaxed);
            isolated.store(true, std::memory_order_release);
            return;
        }
        current.store(nullptr, std::memory_order_relaxed);
        playHead_.advance(n);

        if (monoOnly_) {
            std::copy_n(mono_.data(), n, io[0]);
            std::copy_n(mono_.data(), n, io[1]);
        }
    }

    // 壊れた音は外へ出さない。続いたら VST の処理を止める（仕様書 5.4）
    void finishBlock(float* const* io, int n)
    {
        if (isFiniteBlock(io, n)) {
            consecutiveBad_ = 0;
            return;
        }
        std::fill_n(io[0], n, 0.0f);
        std::fill_n(io[1], n, 0.0f);
        badBlocks.fetch_add(1, std::memory_order_relaxed);
        if (++consecutiveBad_ >= kBadBlocksToIsolate)
            isolated.store(true, std::memory_order_release);
    }

    void copyDry(float* const* io, int n)
    {
        std::copy_n(dry_.data()[0], n, io[0]);
        std::copy_n(dry_.data()[1], n, io[1]);
    }

    // ON/OFF を、クリックが出ないように VST の出力と遅れた元の音でつなぐ
    void blendWithDry(float* const* io, int n, float target)
    {
        const float* const* dry = dry_.data();
        for (int i = 0; i < n; ++i) {
            if (onMix_ < target)
                onMix_ = std::min(target, onMix_ + onStep_);
            else if (onMix_ > target)
                onMix_ = std::max(target, onMix_ - onStep_);
            io[0][i] = io[0][i] * onMix_ + dry[0][i] * (1.0f - onMix_);
            io[1][i] = io[1][i] * onMix_ + dry[1][i] * (1.0f - onMix_);
        }
    }

    void updateRateBlock(double sampleRate)
    {
        const bool allowed = !isSyncroom() || sampleRate == 44100.0 || sampleRate == 48000.0;
        rateBlocked.store(!allowed, std::memory_order_release);
        if (!allowed)
            failReason = lang::tr("このレートでは使えません");
        else if (status == Status::Loaded)
            failReason.clear();
    }

    bool configureLayout(juce::AudioPluginInstance& inst)
    {
        using Layout = juce::AudioProcessor::BusesLayout;
        auto build = [&](juce::AudioChannelSet set, bool keepOthers) {
            auto l = inst.getBusesLayout();
            for (int b = 0; b < l.inputBuses.size(); ++b)
                if (b == 0)
                    l.inputBuses.getReference(b) = set;
                else if (!keepOthers)
                    l.inputBuses.getReference(b) = juce::AudioChannelSet::disabled();
            for (int b = 0; b < l.outputBuses.size(); ++b)
                if (b == 0)
                    l.outputBuses.getReference(b) = set;
                else if (!keepOthers)
                    l.outputBuses.getReference(b) = juce::AudioChannelSet::disabled();
            return l;
        };
        if (inst.getBusCount(true) < 1 || inst.getBusCount(false) < 1)
            return false;

        // 旧形式は左右を別々の通り道として報告するものが多く、形も変えられない。通り道ではなく本数で見て、最初の 2 本を左右に使う（仕様書 9.2）
        if (inst.getPluginDescription().pluginFormatName == "VST") {
            const int inputs = inst.getTotalNumInputChannels();
            const int outputs = inst.getTotalNumOutputChannels();
            if (inputs >= 2 && outputs >= 2 && std::max(inputs, outputs) <= kMaxChannels) {
                monoOnly_ = false;
                totalChannels_ = std::max(inputs, outputs);
                sideChannels_ = 0;
                sideStart_ = 0;
                if (inst.getChannelCountOfBus(true, 0) == 2)
                    enableSideInput(inst);
                return true;
            }
        }

        // ステレオを優先する。サイドチェインなどの余分なバスは VST の既定のままにして無音を渡す。
        // 切ったバスの空のポインターを読んで落ちる VST が実際にあった（f0lock）。多すぎるときだけ切る
        for (const bool mono : {false, true}) {
            const auto set = mono ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
            for (const bool keepOthers : {true, false}) {
                const Layout layout = build(set, keepOthers);
                if (!inst.setBusesLayout(layout))
                    continue;
                const int total = std::max(inst.getTotalNumInputChannels(), inst.getTotalNumOutputChannels());
                if (total >= (mono ? 1 : 2) && total <= kMaxChannels) {
                    monoOnly_ = mono;
                    totalChannels_ = total;
                    enableSideInput(inst);
                    return true;
                }
            }
        }
        return false;
    }

    // サイドチェインの音を選んだ行だけ、最初は無効の入力を有効にする。受け付けない VST は無効のまま（仕様書 9.5）
    void enableSideInput(juce::AudioPluginInstance& inst)
    {
        sideChannels_ = 0;
        sideStart_ = 0;
        if (inst.getBusCount(true) < 2)
            return;
        if (keySource.load() != KeyNone && inst.getChannelCountOfBus(true, 1) == 0) {
            for (const auto& set : {juce::AudioChannelSet::stereo(), juce::AudioChannelSet::mono()}) {
                auto layout = inst.getBusesLayout();
                layout.inputBuses.getReference(1) = set;
                if (inst.setBusesLayout(layout) && std::max(inst.getTotalNumInputChannels(), inst.getTotalNumOutputChannels()) <= kMaxChannels)
                    break;
            }
        }
        const int total = std::max(inst.getTotalNumInputChannels(), inst.getTotalNumOutputChannels());
        if (total > kMaxChannels) {
            // 多すぎるなら元に戻す。本体が持てる数を超えない
            auto layout = inst.getBusesLayout();
            layout.inputBuses.getReference(1) = juce::AudioChannelSet::disabled();
            inst.setBusesLayout(layout);
        }
        totalChannels_ = std::max(inst.getTotalNumInputChannels(), inst.getTotalNumOutputChannels());
        const int side = inst.getChannelCountOfBus(true, 1);
        if (side > 0) {
            sideChannels_ = std::min(side, 2);
            sideStart_ = inst.getChannelCountOfBus(true, 0);
        }
    }

    // 本体の入れ物を作る。音が止まっている間だけ呼ぶ（v0.34 の検査 3 回目で分けた）
    void prepareBuffers(double sampleRate, int maxBlock)
    {
        dry_.prepare(maxBlock);
        mono_.assign(static_cast<size_t>(maxBlock), 0.0f);
        extra_.assign(static_cast<size_t>(std::max(totalChannels_, 2)), std::vector<float>(static_cast<size_t>(maxBlock), 0.0f));
        dryDelay_.prepare(static_cast<int>(sampleRate * MixerEngine::kMaxDelaySeconds), std::max(1, static_cast<int>(sampleRate * kDryCrossfadeSeconds)));
        playHead_.setRate(sampleRate);
        midi_.ensureSize(256);
        onStep_ = static_cast<float>(1000.0 / (kOnOffFadeMs * sampleRate));
    }

    // VST に今のレートとブロックを渡す
    void prepareVst(double sampleRate, int maxBlock)
    {
        instance_->setRateAndBufferSizeDetails(sampleRate, maxBlock);
        instance_->prepareToPlay(sampleRate, maxBlock);
    }

    void prepareInstance(double sampleRate, int maxBlock)
    {
        // 入れ物を先に作る。VST が準備で投げても、止めた列の音の処理が入れ物の外へ書かない（0.31）
        prepareBuffers(sampleRate, maxBlock);
        prepareVst(sampleRate, maxBlock);
        dryDelay_.setDelayNow(latencySamples());
        onMix_ = on.load() ? 1.0f : 0.0f;
    }

    // どのスレッドからも呼ばれる。音のスレッドのこともある
    void audioProcessorParameterChanged(juce::AudioProcessor*, int index, float) override
    {
        if (windowOpen_.load(std::memory_order_relaxed))
            changed_.store(true, std::memory_order_relaxed);
        else if (juce::isPositiveAndBelow(index, selfMovingCount_))
            selfMoving_[static_cast<size_t>(index)].store(true, std::memory_order_relaxed);
    }

    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override
    {
        if (windowOpen_.load(std::memory_order_relaxed))
            changed_.store(true, std::memory_order_relaxed);
    }

    struct Fingerprint {
        juce::MemoryBlock state;
        std::vector<float> params;
    };

    Fingerprint fingerprint(const juce::MemoryBlock* known = nullptr) const
    {
        Fingerprint f;
        f.state = known != nullptr ? *known : currentState();
        if (instance_) {
            try {
                for (auto* p : instance_->getParameters())
                    f.params.push_back(p->getValue());
            } catch (...) {
                f.params.clear();
            }
        }
        return f;
    }

    // 窓を閉じている間に中身が動いていたら、その VST は自分で動く
    void noteClosedChange(const Fingerprint& now)
    {
        if (windowOpen_.load(std::memory_order_relaxed))
            return;
        if (now.state != lastClosed_.state) {
            selfChanging_ = true;
            const auto n = std::min({now.params.size(), lastClosed_.params.size(), selfMovingCount_});
            for (size_t i = 0; i < n; ++i)
                if (now.params[i] != lastClosed_.params[i])
                    selfMoving_[i].store(true, std::memory_order_relaxed);
        }
        lastClosed_ = now;
    }

    mutable juce::MemoryBlock lastReadState_;   // 最後に読めた中身
    mutable bool threwOutsideAudio_ = false;    // 音の処理の外で一度投げた。閉じない
    bool needsPrepare_ = false;                 // 準備に失敗した。「再開」で準備し直す
    static constexpr double kDryCrossfadeSeconds = 0.01;   // 素通しの遅延を替えるときのつなぎ（v0.34 の検査 3 回目）
    double preparedRate_ = 0.0;
    int preparedBlock_ = 0;
    HostPlayHead playHead_;   // instance_ より先に作り、後に壊す
    std::unique_ptr<juce::AudioPluginInstance> instance_;
    bool monoOnly_ = false;
    int totalChannels_ = 2;
    int sideChannels_ = 0;   // サイドチェインの入力のチャンネル数。0 は無効
    int sideStart_ = 0;      // その先頭のチャンネルの番号
    int consecutiveBad_ = 0;
    float onMix_ = 1.0f;
    float onStep_ = 0.002f;
    std::atomic<bool> changed_{false};
    std::atomic<bool> windowOpen_{false};
    std::unique_ptr<std::atomic<bool>[]> selfMoving_;   // 窓を閉じている間に動いたつまみ
    size_t selfMovingCount_ = 0;
    bool selfChanging_ = false;   // 一度分かったら、この VST を読み込んでいる間は覚えておく
    bool touched_ = false;        // 基準の後に窓を開いた
    juce::MemoryBlock stateAtLoad_;   // 読み込んだ中身を戻した直後の中身。ここから変わるまでは保存に読み込んだ中身を書く（最終チェック 1 回目の C6）
    bool hasBaseline_ = false;
    Fingerprint baseline_;
    Fingerprint lastClosed_;
    StereoBuffer dry_;
    StereoDelay dryDelay_;
    std::vector<float> mono_;
    std::vector<std::vector<float>> extra_;
    juce::MidiBuffer midi_;
};

// 列の中の VST の並び。作った後は中身を変えない。変えるときは新しい並びを作って入れ替える
class VstChain final : public AudioChain {
public:
    // filterAt は内蔵フィルタの上にある VST の本数（仕様書 2.19）。並びと一緒に決めるので、入れ替えの途中でずれない
    explicit VstChain(std::vector<std::shared_ptr<VstSlot>> slots, int filterAt = 0)
        : slots_(std::move(slots)), filterAt_(std::clamp(filterAt, 0, static_cast<int>(slots_.size())))
    {
    }

    void process(float* const* stereo, int n) override
    {
        for (auto& s : slots_)
            s->process(stereo, n);
    }

    int insertAt() const override { return filterAt_; }

    void processWith(float* const* stereo, int n, ChainInsert* insert) override
    {
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (insert != nullptr && static_cast<int>(i) == filterAt_)
                insert->run(stereo, n);
            slots_[i]->process(stereo, n);
        }
        if (insert != nullptr && filterAt_ >= static_cast<int>(slots_.size()))
            insert->run(stereo, n);
    }

    int latencySamples() const override
    {
        int total = 0;
        for (const auto& s : slots_)
            total += s->latencySamples();
        return total;
    }

    bool hasActiveProcessing() const override
    {
        for (const auto& s : slots_)
            if (s->isProcessing())
                return true;
        return false;
    }

    bool isEmpty() const override { return slots_.empty(); }

private:
    std::vector<std::shared_ptr<VstSlot>> slots_;
    int filterAt_ = 0;
};

} // namespace unleashing
