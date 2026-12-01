// ミキサーの音の処理の中心（仕様書 5 章と 6 章）。ASIO のコールバックの中で process を呼ぶ。
// prepare の後はメモリを確保せず、ロックも取らない。VST は AudioChain の裏に隠してある。
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

#include "BgmPlayer.h"
#include "TapeRing.h"
#include "BuiltInEq.h"
#include <memory>

#include "ChannelStrip.h"
#include "VoiceReverb.h"
#include "Common.h"
#include "LoudnessMeter.h"
#include "AutoGain.h"
#include "MasterLimiter.h"
#include "ObsSender.h"
#include "PadPlayer.h"
#include "PcInput.h"
#include "StereoDelay.h"

namespace unleashing {

// VST の並びの間に挟む内蔵の処理（仕様書 5.9・2.19 の内蔵フィルタ）。遅延 0 のものだけ
class ChainInsert {
public:
    virtual ~ChainInsert() = default;
    virtual void run(float* const* stereo, int n) = 0;
};

// VST の並び。段階 2 で JUCE の VST3 を使う実装を作る
class AudioChain {
public:
    virtual ~AudioChain() = default;
    virtual void process(float* const* stereo, int n) = 0;
    virtual int latencySamples() const = 0;
    // ON の VST が 1 本でもあるか。センドが空なら無音にするために使う
    virtual bool hasActiveProcessing() const = 0;
    // VST が 1 本もない並びか。使っていないセンドの計算を飛ばすために使う
    virtual bool isEmpty() const { return false; }
    // 内蔵フィルタの上にある VST の本数（v0.28）。0 なら VST の前で、並びの外で掛ける
    virtual int insertAt() const { return 0; }
    // insertAt() 本の VST の後で insert を掛ける。insert がなければ process と同じ
    virtual void processWith(float* const* stereo, int n, ChainInsert* insert)
    {
        process(stereo, n);
        if (insert != nullptr)
            insert->run(stereo, n);
    }
};

constexpr int kVoiceStrips = 2;   // 声の列（「1 つ」は 1 本、「左右別」は 2 本。仕様書 5.5）
constexpr int kMaxSends = 6;      // 「＋ 追加」で足せる列（仕様書 5.6・5.10）。v0.24 で 4 本から 6 本へ

// 足した列の種類（仕様書 5.10）。値は保存のファイルに入る
enum SlotKind { SlotSend = 0, SlotInput = 1, SlotPad = 2, SlotJukebox = 3, SlotOutput = 4, SlotApp = 5 };   // SlotApp はアプリの列（仕様書 2.114）
// 出力の列（仕様書 2.57）は 2.80 でやめた。前の保存に残っていても、エンジンには入力の列として渡す
constexpr int engineSlotKind(int kind) { return kind == SlotOutput ? SlotInput : kind; }
constexpr int kStripFxCount = kVoiceStrips + kMaxSends;
constexpr int stripFxOfVoice(int strip) { return strip; }
constexpr int stripFxOfSlot(int slot) { return kVoiceStrips + slot; }

// 番号は保存のファイルに入る。0〜3 は v0.14 までと同じにして、古い保存をそのまま読めるようにする。
// Voice は「1 つ」の声か左右別の左、VoiceRight は左右別の右。Aux は 1 本目のセンド。5 本目と 6 本目は v0.24 で後ろに足した
enum class Column { Voice = 0, Aux = 1, Oke = 2, Master = 3, VoiceRight = 4, Send2 = 5, Send3 = 6, Send4 = 7, Send5 = 8, Send6 = 9 };
constexpr int kColumnCount = 10;
static_assert(kColumnCount == 4 + kMaxSends, "足した列ごとに VST の列が 1 つ要る");

constexpr Column voiceColumn(int strip) { return strip == 0 ? Column::Voice : Column::VoiceRight; }
constexpr Column sendColumn(int send) { return send == 0 ? Column::Aux : static_cast<Column>(static_cast<int>(Column::Send2) + send - 1); }

// 仕様書の①〜⑦。③はセンドの本数ぶんある。番号は保存のファイルに入る。5 本目と 6 本目は v0.24 で BGM の後ろに足した
enum MonitorPoint { VoicePre = 0, VoicePost, ReverbReturn, OkePre, OkePost, MasterOut, SendReturn2, SendReturn3, SendReturn4, BgmOut, SendReturn5, SendReturn6, kMonitorPointCount };

constexpr MonitorPoint sendReturnPoint(int send)
{
    return send == 0 ? ReverbReturn : send <= 3 ? static_cast<MonitorPoint>(static_cast<int>(SendReturn2) + send - 1) : static_cast<MonitorPoint>(static_cast<int>(SendReturn5) + send - 4);
}
static_assert(sendReturnPoint(3) == SendReturn4 && sendReturnPoint(4) == SendReturn5 && sendReturnPoint(kMaxSends - 1) == kMonitorPointCount - 1, "足した列ごとにモニターの行が 1 つ要る");

// サイドチェインに渡せる音（仕様書 9.5）。値は保存のファイルに入る
enum KeySource { KeyNone = -1, KeyVoicePre = 0, KeyVoicePost, KeyRightPre, KeyRightPost, KeyOke, KeySend1, KeySend2, KeySend3, KeySend4, KeySend5, KeySend6 };
static_assert(KeySend6 - KeySend1 + 1 == kMaxSends, "足した列ごとにサイドチェインの音が 1 つ要る");

// ミュートのボタンの状態。保存に残して、次の起動で戻す（仕様書 11 章・v0.28）
struct MuteState {
    std::array<bool, kVoiceStrips> voice{};
    std::array<bool, kVoiceStrips> voiceOther{};   // 配信以外の側（仕様書 2.115）
    bool oke = false;
    std::array<bool, kMaxSends> sends{};
    bool bgm = false;
    bool master = false;   // 配信の音のミュート（仕様書 2.98）
    bool operator==(const MuteState&) const = default;
};

class MixerEngine {
public:
    struct Config {
        double sampleRate = 48000.0;
        int maxBlock = 2048;
        int inputLatency = 0;
        int outputLatency = 0;
        double ticksPerSecond = 1e7;
    };

    // 画面のスレッドから変えてよい値。音量は倍率
    struct Params {
        Params()
        {
            for (auto& f : voiceFaders)
                f.store(1.0f);
            for (auto& r : sendReturn)
                r.store(1.0f);
            for (auto& strip : sendAmount)
                for (auto& s : strip)
                    s.store(0.0f);
            sendAmount[0][0].store(0.25118864f);   // −12 dB
            pan[0].store(-1.0f);
            pan[1].store(1.0f);
        }

        std::array<std::atomic<float>, kVoiceStrips> voiceFaders{};
        std::array<std::atomic<bool>, kVoiceStrips> voiceMutes{};        // 配信の側（OBS へ渡す音と録音）のミュート
        std::array<std::atomic<bool>, kVoiceStrips> voiceMutesOther{};   // 配信以外の側（OBS 以外の出力の「声だけ」）のミュート（仕様書 2.115）
        std::array<std::array<std::atomic<float>, kMaxSends>, kVoiceStrips> sendAmount{};
        std::array<std::atomic<float>, kMaxSends> sendReturn{};
        std::array<std::atomic<bool>, kMaxSends> sendMutes{};   // 配信からもヘッドホンからも消す（仕様書 5.6）
        std::array<std::atomic<float>, kVoiceStrips> pan{};   // −1 が左端、+1 が右端

        // 1 本目の名前。「1 つ」の声はこれだけを使う
        std::atomic<float>& voiceFader = voiceFaders[0];
        std::atomic<bool>& voiceMute = voiceMutes[0];
        std::atomic<float>& send = sendAmount[0][0];
        std::atomic<float>& auxReturn = sendReturn[0];

        std::atomic<float> okeFader{1.0f};
        std::atomic<float> masterFader{1.0f};
        std::atomic<float> headphones{0.50118721f};  // −6 dB
        std::array<std::atomic<float>, kMonitorPointCount> monitorGain{};
        std::array<std::atomic<bool>, kMonitorPointCount> monitorOn{};
        std::atomic<bool> okeMute{false};
        std::atomic<bool> masterMute{false};   // 配信の音のミュート（仕様書 2.98）。休憩では変えない
        std::atomic<bool> eqOn{true};
        std::atomic<int> measuredK{0};        // 測定で得た補正量（サンプル）
        std::atomic<bool> kOutputOnly{false}; // K は全部出力の側の分。WASAPI はマイクの遅れを Windows の時刻で読むので（0.31 の検査）
        std::atomic<bool> phonesHeard{true};  // ヘッドホンへ音を出しているか。「なし」と WASAPI では false（仕様書 2.80）。BGM と効果音を揃える位置に使う（2.82）
        std::atomic<bool> startupFade{true};
        std::atomic<bool> measuring{false};   // 測定中は配信とモニターの音を切る（仕様書 6.6）
        std::atomic<bool> voiceSplit{false};  // 声を左右別にする（仕様書 5.5）
        std::atomic<bool> okeDirect{false};   // デスクトップ音声を直接流す（仕様書 7.5）
        std::atomic<int> directLatency{480};  // 6.7 の X（サンプル）。測った値があればそれから求めた量（2.22）
        std::atomic<int> pcTrim{0};           // 微調整 N（サンプル）。どちらの流し方にも足す（2.22）
        std::atomic<int> pcAppsDrift{0};      // アプリ毎の選択で、選んだアプリの音が見込みより遅れている分（サンプル・仕様書 2.83）。直接のときだけ使う
        // アプリの列（仕様書 2.114）。PC の音の流し方に関係なく、6.7 の「直接」の式で揃える
        std::atomic<int> appDirectLatency{480};                 // 「直接」の X（サンプル）。測った値があればそれから求めた量
        std::array<std::atomic<int>, kMaxSends> appDrift{};     // 列ごとの 2.83 の遅れ（サンプル）

        // BGM（仕様書 5.7）
        std::atomic<float> bgmGain{0.25118864f};   // −12 dB
        std::atomic<bool> bgmAuto{false};          // PC の音の配信ミュートで自動で流す
        std::atomic<int> bgmTransport{BgmPlayer::Stopped};
        std::atomic<bool> bgmOneLoop{false};       // 1 曲ループ。false なら上から順に
    std::atomic<float> bgmFadeIn{0.0f};        // フェードインの秒数。0 は今までの 0.3 秒（仕様書 2.104）
    std::atomic<float> bgmFadeOut{0.0f};       // フェードアウトの秒数。0 は今までの 0.3 秒
    std::atomic<bool> bgmCrossfade{false};     // 曲を替えるときに前の曲と新しい曲を重ねる
        std::atomic<bool> bgmEqOn{false};          // ジュークボックスの内蔵 EQ。足すときに ON にする
        std::atomic<bool> bgmMute{false};          // 配信だけから消す。ヘッドホンのモニターの行には残る（仕様書 2.116）
        std::atomic<bool> onBreak{false};          // 休憩中（仕様書 2.46）。休憩の PC の音のミュートでは BGM を自動で流さない
        std::atomic<int> tapeTransport{BgmPlayer::Paused};   // 録音機の再生（仕様書 2.49）。Playing か Paused
        std::atomic<bool> matchLoudness{true};     // BGM と効果音の大きさを揃える（仕様書 2.65）。効果音は次に鳴らす音から
        std::atomic<int> muteChime{0};
        // 配信前の音合わせ（仕様書 2.66）。soundCheckRun を 1 増やすと測り直す。soundCheckOn の間だけ測る
        std::atomic<bool> soundCheckOn{false};
        std::atomic<int> soundCheckRun{0};             // ミュート中に声が入ったときの知らせの音（仕様書 2.64）。画面が 1 つ増やすと 1 回鳴らす

        std::atomic<bool> limiterOn{true};         // マスターのリミッター（仕様書 5.8）
        std::atomic<bool> loudnessReset{false};    // LUFS の全体を測り直す（仕様書 2.42）。音のスレッドが戻す
        // 音量の自動調整（仕様書 2.113）。セーブデータごと。最初は OFF
        std::atomic<bool> autoGainOn{false};
        std::atomic<float> autoGainTarget{static_cast<float>(AutoGain::kTargetDefault)};
        std::atomic<float> autoGainMeasured{static_cast<float>(LoudnessMeter::kNoValue)};   // 最初の音量の測定の結果
        std::atomic<int> autoGainRestart{0};       // 増やすと最初の量へ移り直す。autoGainMeasured を書いた後で増やす
        std::atomic<bool> autoGainMeasureOn{false};
        std::atomic<int> autoGainMeasureRun{0};    // 増やすと測り直す

        std::atomic<bool> extraActive{false};      // OBS と同時に別の出力へも出す（仕様書 8.4）
        std::atomic<bool> extraVoiceOnly{false};   // 別の出力へ送る音を声だけにする

        // 足した列（仕様書 5.10）
        std::array<std::atomic<int>, kMaxSends> slotKind{};
        std::array<std::atomic<int>, kMaxSends> slotSourceSerial{};   // 入力の列の受け取り先の番号。増えたら絞ってから替える（0.31・D12）
        // 別の入力の受け取り先が Windows の入力デバイスか（仕様書 2.142）。slotSourceSerial を進める前に書く。音のスレッドは番号を替えるときに一緒に読む
        std::array<std::atomic<bool>, kMaxSends> slotWindows{};
        // Windows の入力デバイスを替えている間は受け口の出口を閉じる（画面が書く。2026-11-21 の検査）
        std::array<std::atomic<bool>, kMaxSends> slotWindowsHold{};
        // 別の入力のずれ調整（サンプル・仕様書 2.142）。＋はこの列を遅らせる。− はほかの音を遅らせて、この列を早める
        std::array<std::atomic<int>, kMaxSends> slotTrim{};
        std::array<std::atomic<bool>, kMaxSends> slotEqOn{};          // ポン出しの内蔵 EQ
        // 出力する場所（仕様書 2.62）。kDestDevice なら配信に流さず、出力デバイスへ出す音（slotDeviceOutput）へ回す。
        // kDestNone は出力デバイスを替える間だけ。前の出力デバイスで絞り終えるまで、配信にも新しい出力デバイスにも出さない
        std::array<std::atomic<int>, kMaxSends> slotDest{};   // ポン出しの列
        std::atomic<int> bgmDest{0};                           // ジュークボックス
        std::array<std::array<std::atomic<float>, kMaxSends>, kMaxSends> inputSendAmount{};   // 入力の列からセンドへ送る量
        std::array<StripParams, kStripFxCount> stripFx;   // チャンネルストリップ（仕様書 5.9）

        // 今のミュートのボタンの状態（保存に残す形・仕様書 11 章）。休憩中の扱いは画面の側（MixerModel::mutesToKeep）が持つ。
        // 前は同じ集め方を MixerController と MixerModel の 2 か所に書いていた（最終チェック 1 回目の F7）
        MuteState mutes() const
        {
            MuteState m;
            for (size_t i = 0; i < m.voice.size(); ++i) {
                m.voice[i] = voiceMutes[i].load();
                m.voiceOther[i] = voiceMutesOther[i].load();
            }
            m.oke = okeMute.load();
            for (size_t i = 0; i < m.sends.size(); ++i)
                m.sends[i] = sendMutes[i].load();
            m.bgm = bgmMute.load();
            m.master = masterMute.load();   // 配信の音のミュート（仕様書 2.98）
            return m;
        }
    };

    struct LatencyInfo {
        int li = 0, lo = 0, k = 0, v = 0, e = 0, m = 0, t = 0, d = 0, w = 0, bp = 0;
        int s = 0;       // センドの VST の遅延の一番大きいもの。声の側に足す（仕様書 2.81）
        int b = 0;       // 配信に流す BGM と効果音に足している遅延（仕様書 2.82）
        int extra = 0;   // li のうち、受け口が音切れで増やした分（0.31・B6）
        int kInput = 0;  // k のうちマイクの側の分
        double xMs = 0.0;
        double xOverCapMs = 0.0;
    };

    static constexpr double kXCapMs = 200.0;
    static constexpr double kDebounceSeconds = 0.100;
    static constexpr double kDelayCrossfadeMs = 20.0;
    static constexpr double kColumnFadeOutMs = 10.0;
    // 出力する場所（仕様書 2.62）
    static constexpr int kDestStream = 0;
    static constexpr int kDestDevice = 1;
    static constexpr int kDestNone = 2;
    static constexpr double kSendOpenWaitMs = 12.0;   // VST の ON/OFF のつなぎ（10 ms）より少し長く
    static constexpr double kColumnFadeInMs = 30.0;
    static constexpr double kMaxDelaySeconds = 2.0;

    MixerEngine()
    {
        for (auto& in : appIn_)
            in = std::make_unique<PcInput>();
        for (auto& in : winIn_)
            in = std::make_unique<PcInput>();
        for (auto& g : params.monitorGain)
            g.store(1.0f);
        for (auto& o : params.monitorOn)
            o.store(false);
        // 初期モニターは 1＋3＋5（仕様書 2.2）。BGM も最初から聞こえる（5.7）
        params.monitorOn[VoicePre].store(true);
        params.monitorOn[ReverbReturn].store(true);
        params.monitorOn[OkePost].store(true);
        params.monitorOn[BgmOut].store(true);
    }

    Params params;

    void prepare(const Config& cfg, SharedAudio* shared = nullptr, void (*wake)(void*) = nullptr, void* wakeArg = nullptr)
    {
        cfg_ = cfg;
        const double sr = cfg.sampleRate;
        const int block = cfg.maxBlock;
        oke_.prepare(block);
        voiceMix_.prepare(block);
        voiceOnly_.prepare(block);
        otherStrip_.prepare(block);
        wetOther_.prepare(block);
        wet_.prepare(block);
        master_.prepare(block);
        monitor_.prepare(block);
        plays_.prepare(block);
        bgmBus_.prepare(block);
        tapeBus_.prepare(block);
        extra_.prepare(block);
        extraVoice_.prepare(block);
        startFadeBuf_.prepare(block);
        checkVoiceBuf_.prepare(block);
        checkOtherBuf_.prepare(block);
        for (auto& t : taps_)
            t.prepare(block);
        for (int s = 0; s < kVoiceStrips; ++s) {
            strip_[idx(s)].prepare(block);
            stripPre_[idx(s)].prepare(block);
            stripPost_[idx(s)].prepare(block);
            panGain_[idx(s)].prepare(block);
        }
        for (auto& b : sendBus_)
            b.prepare(block);
        for (auto& b : slotIn_)
            b.prepare(block);
        for (auto& b : deviceOut_)
            b.prepare(block);
        bgmDevice_.prepare(block);
        for (auto& fx : *stripsFx_)
            fx.prepare(sr, block);
        for (auto& r : *reverbs_)
            r.prepare(sr);
        for (auto& g : gWinGate_) {
            g.prepare(sr, 10.0);
            g.reset(0.0f);   // 開き直したら受け口が読み始めてから開く
        }
        windowsFed_.fill(false);
        for (auto& l : *stripLimiters_)
            l.prepare(sr, block);
        for (auto& b : reverbWet_)
            b.prepare(block);
        for (auto& pads : pads_)
            pads.prepare(sr);

        const int maxDelay = static_cast<int>(sr * kMaxDelaySeconds);
        const int fade = static_cast<int>(sr * kDelayCrossfadeMs / 1000.0);
        delayOke_.prepare(maxDelay, fade);
        delayWet_.prepare(maxDelay, fade);
        delayWetOther_.prepare(maxDelay, fade);
        for (auto& d : delayVoice_)
            d.prepare(maxDelay, fade);
        for (auto& d : delayVoiceOther_)
            d.prepare(maxDelay, fade);
        for (auto& d : padReturnOther_)
            d.prepare(maxDelay, fade);
        for (auto& d : delaySlot_)
            d.prepare(maxDelay, fade);
        for (auto& d : padVoice_)
            d.prepare(maxDelay, fade);
        for (auto& d : padSlot_)
            d.prepare(maxDelay, fade);
        for (auto& d : padReturn_)
            d.prepare(maxDelay, fade);
        delayPlays_.prepare(maxDelay, fade);
        splitFading_ = false;
        inputExtra_ = 0;
        splitRightIn_ = nullptr;

        eq_.prepare(sr);
        eq_.setOnNow(params.eqOn.load());

        auto initGain = [&](GainRamp& g, float value, double ms) {
            g.prepare(sr, ms);
            g.reset(value);
        };
        split_ = params.voiceSplit.load();
        initGain(gRightOut_, 1.0f, kColumnFadeOutMs);
        initGain(gJoinL_, 1.0f, kColumnFadeOutMs);
        initGain(gJoinR_, 1.0f, kColumnFadeOutMs);
        for (int s = 0; s < kVoiceStrips; ++s) {
            initGain(gVoice_[idx(s)], params.voiceFaders[idx(s)].load(), 10.0);
            initGain(gVoiceMute_[idx(s)], params.voiceMutes[idx(s)].load() ? 0.0f : 1.0f, 5.0);
            initGain(gVoiceMuteOther_[idx(s)], params.voiceMutesOther[idx(s)].load() ? 0.0f : 1.0f, 5.0);
            const float p = params.pan[idx(s)].load();
            initGain(gPanL_[idx(s)], panLeft(p), 10.0);
            initGain(gPanR_[idx(s)], panRight(p), 10.0);
            for (int i = 0; i < kMaxSends; ++i)
                initGain(gSendAmount_[idx(s)][idx(i)], params.sendAmount[idx(s)][idx(i)].load(), 10.0);
        }
        for (int i = 0; i < kMaxSends; ++i) {
            initGain(gReturn_[idx(i)], params.sendReturn[idx(i)].load(), 10.0);
            AudioChain* chain = column(sendColumn(i)).chain.load(std::memory_order_acquire);
            initGain(gActive_[idx(i)], chain && chain->hasActiveProcessing() ? 1.0f : 0.0f, 5.0);
            sendWasActive_[idx(i)] = chain && chain->hasActiveProcessing();
            sendOpenWait_[idx(i)] = 0;
            returnDrained_[idx(i)] = 0;
            takeSource(i, params.slotSourceSerial[idx(i)].load());
            initGain(gGate_[idx(i)], returnBlocked(i) ? 0.0f : 1.0f, 5.0);
            initGain(gGateOther_[idx(i)], returnBlocked(i, true) ? 0.0f : 1.0f, 5.0);
            initGain(gSendMute_[idx(i)], params.sendMutes[idx(i)].load() ? 0.0f : 1.0f, 5.0);
            initGain(gSlotFade_[idx(i)], 1.0f, kColumnFadeOutMs);
            initGain(gSlotSource_[idx(i)], 1.0f, kColumnFadeOutMs);
            initGain(gSlotFadeOut_[idx(i)], 1.0f, kColumnFadeOutMs);
            kindNow_[idx(i)] = params.slotKind[idx(i)].load();
            for (int k = 0; k < kMaxSends; ++k)
                initGain(gInputSend_[idx(i)][idx(k)], params.inputSendAmount[idx(i)][idx(k)].load(), 10.0);
            const int dest = params.slotDest[idx(i)].load();
            initGain(gPadToMaster_[idx(i)], dest == kDestStream ? 1.0f : 0.0f, kColumnFadeOutMs);
            initGain(gPadToDevice_[idx(i)], dest == kDestDevice ? 1.0f : 0.0f, kColumnFadeOutMs);
        }
        initGain(gBgm_, params.bgmGain.load(), 10.0);
        initGain(gBgmMute_, params.bgmMute.load() ? 0.0f : 1.0f, 5.0);
        initGain(gBgmToMaster_, params.bgmDest.load() == kDestStream ? 1.0f : 0.0f, kColumnFadeOutMs);
        initGain(gBgmToDevice_, params.bgmDest.load() == kDestDevice ? 1.0f : 0.0f, kColumnFadeOutMs);
        bgmEq_.prepare(sr);
        bgmEq_.setOnNow(params.bgmEqOn.load());
        for (int i = 0; i < kMaxSends; ++i) {
            padEq_[idx(i)].prepare(sr);
            padEq_[idx(i)].setOnNow(params.slotEqOn[idx(i)].load());
        }
        bgm_.prepare(sr);
        tapePlay_.prepare(sr);
        limiter_.prepare(sr);
        extraLimiter_.prepare(sr);
        autoGain_->prepare(sr);   // 足している量は開き直しても残す（仕様書 2.113）
        const bool voiceOnly = params.extraVoiceOnly.load();
        initGain(gExtraOut_, params.extraActive.load() ? 1.0f : 0.0f, kExtraSwitchMs);
        initGain(gExtraMaster_, voiceOnly ? 0.0f : 1.0f, kExtraSwitchMs);
        initGain(gExtraVoice_, voiceOnly ? 1.0f : 0.0f, kExtraSwitchMs);
        // 休憩中に開き直しても、休憩の前の値を覚えたままにする（休憩のミュートを「前の値」にすると、戻したときに曲が止まった）
        lastBreak_ = params.onBreak.load();
        if (!lastBreak_) {
            lastOkeMute_ = params.okeMute.load();
            lastBgmAuto_ = params.bgmAuto.load();
        }
        initGain(gOke_, params.okeFader.load(), 10.0);
        initGain(gMaster_, params.masterFader.load(), 10.0);
        initGain(gPhones_, params.headphones.load(), 10.0);
        initGain(gBreakPhones_, params.onBreak.load() ? 0.0f : 1.0f, 5.0);
        initGain(gOkeMute_, params.okeMute.load() ? 0.0f : 1.0f, 5.0);
        initGain(gMasterMute_, params.masterMute.load() ? 0.0f : 1.0f, 5.0);
        for (int i = 0; i < kMonitorPointCount; ++i)
            initGain(gMonitor_[idx(i)], monitorTarget(i), 10.0);

        initGain(gStart_, params.startupFade.load() ? 0.0f : 1.0f, 200.0);
        gStart_.setTarget(1.0f);
        initGain(gMeasure_, params.measuring.load() ? 0.0f : 1.0f, kMeasureCutMs);
        wasMeasuring_ = params.measuring.load();

        for (auto& c : columns_) {
            c.state = ColumnState::Normal;
            c.remain = 0;
            c.fade.prepare(sr, kColumnFadeOutMs);
            c.fade.reset(1.0f);
            c.usedLatency = c.chain.load(std::memory_order_acquire) ? c.chain.load(std::memory_order_acquire)->latencySamples() : 0;
            c.latencyChangedFor = 0.0;
        }

        sender_.prepare(shared, sr, block, cfg.ticksPerSecond, wake, wakeArg);
        loudness_.prepare(sr);   // 全体の値は開き直しても残す（仕様書 2.42）
        for (auto& m : check_)
            m.prepare(sr);   // 音合わせ（2.66）は開き直したら測り直す
        checkVoiced_ = 0.0;
        checkSeen_ = -1;
        appliedA_ = computeA();
        pendingA_ = appliedA_;
        pendingFor_ = 0.0;
        applyDelays(appliedA_, true);
        publishLatency();
    }

    double sampleRate() const { return cfg_.sampleRate; }

    // 配信に流す音の LUFS（仕様書 2.42）。値がなければ LoudnessMeter::kNoValue
    struct Loudness {
        float momentary = static_cast<float>(LoudnessMeter::kNoValue);
        float shortTerm = static_cast<float>(LoudnessMeter::kNoValue);
        float integrated = static_cast<float>(LoudnessMeter::kNoValue);
        double seconds = 0.0;
    };
    Loudness loudness() const
    {
        return {loudMomentary_.load(std::memory_order_relaxed), loudShort_.load(std::memory_order_relaxed), loudIntegrated_.load(std::memory_order_relaxed), loudSeconds_.load(std::memory_order_relaxed)};
    }

    // 配信前の音合わせ（仕様書 2.66）。配信に流れる音・声・ほかの音・マスターの前の 4 つ。値がなければ LoudnessMeter::kNoValue
    enum CheckPoint { CheckStream = 0, CheckVoice = 1, CheckOther = 2, CheckPre = 3, kCheckPoints = 4 };
    struct SoundCheck {
        std::array<float, kCheckPoints> integrated{};
        std::array<float, kCheckPoints> shortTerm{};
        double seconds = 0.0;          // 測った時間
        double voicedSeconds = 0.0;    // 声が入っていた時間（瞬間の値が −50 LUFS より大きい間）
        int run = -1;                  // どの頼みの値か。soundCheckRun と同じになるまでは前の値
    };
    SoundCheck soundCheck() const
    {
        SoundCheck c;
        // 番号を先に読む。値を先に読むと、新しい番号と前の回の値の組になることがあった（v0.34 の検査 1 回目）
        c.run = checkRunOut_.load(std::memory_order_acquire);
        for (size_t i = 0; i < c.integrated.size(); ++i) {
            c.integrated[i] = checkIntegrated_[i].load(std::memory_order_relaxed);
            c.shortTerm[i] = checkShort_[i].load(std::memory_order_relaxed);
        }
        c.seconds = checkSeconds_.load(std::memory_order_relaxed);
        c.voicedSeconds = checkVoicedOut_.load(std::memory_order_relaxed);
        return c;
    }
    static constexpr double kCheckVoiceGate = -50.0;

    // 音量の自動調整（仕様書 2.113）。今の量と、最初の音量の測定の値
    struct AutoGainState {
        float db = 0.0f;             // 今掛けている量
        bool guarding = false;       // 内蔵リミッターが強く掛かり続けているので上げていない
        float measureIntegrated = static_cast<float>(LoudnessMeter::kNoValue);
        float measureShort = static_cast<float>(LoudnessMeter::kNoValue);
        double measureSeconds = 0.0;
        int measureRun = -1;         // どの頼みの値か。autoGainMeasureRun と同じになるまでは前の値
    };
    AutoGainState autoGainState() const
    {
        AutoGainState a;
        a.measureRun = autoRunOut_.load(std::memory_order_acquire);   // 番号を先に読む（音量テストと同じ）
        a.measureIntegrated = autoIntegrated_.load(std::memory_order_relaxed);
        a.measureShort = autoShort_.load(std::memory_order_relaxed);
        a.measureSeconds = autoSeconds_.load(std::memory_order_relaxed);
        a.db = autoDb_.load(std::memory_order_relaxed);
        a.guarding = autoGuard_.load(std::memory_order_relaxed);
        return a;
    }
    const AutoGain& autoGainForTest() const { return *autoGain_; }

    PcInput& pcInput() { return pcInput_; }
    PcInput& appInput(int slot) { return *appIn_[idx(slot)]; }   // アプリの列の受け口（仕様書 2.114）
    PcInput& windowsInput(int slot) { return *winIn_[idx(slot)]; }   // 別の入力の Windows の入力デバイスの受け口（仕様書 2.142）
    bool slotWindowsNow(int slot) const { return windowsNow_[idx(slot)]; }   // 音のスレッドから。今の受け取り先が Windows の入力デバイスか
    // 本体のコールバックから。このブロックで Windows の入力デバイスの受け口を読めて、受け口が音を読んでいたか（PcInput::readingNow）。
    // false のブロックは出口を閉じる（2026-11-21 の検査）
    void setWindowsFed(int slot, bool fed) { windowsFed_[idx(slot)] = fed; }
    float windowsGateForTest(int slot) const { return gWinGate_[idx(slot)].current(); }
    ObsSender& obsSender() { return sender_; }
    BgmPlayer& bgm() { return bgm_; }
    // 録音機（仕様書 2.49）
    TapeRing& tapeRing() { return tapeRing_; }
    BgmPlayer& tapePlayer() { return tapePlay_; }
    bool splitNow() const { return split_; }   // 音のスレッドから。今の「1 つ／左右別」
    int slotSourceNow(int i) const { return slotSerialNow_[idx(i)]; }   // 音のスレッドから。入力の列の受け取り先の番号。この番号が変わったら新しい先へ替える
    // 音のスレッドから。左右別のときの右の声の入力。切り替えは処理の中で決まるので、前もって渡す（0.31・B4）
    void setSplitRightInput(const float* right) { splitRightIn_ = right; }
    void setExternalAppBufferSamples(int slot, int samples) { externalAppBufferSamples_[idx(slot)] = samples; }
    // 音のスレッドから。受け口が音切れで増やした分の入力の遅れ（0.31・B6）
    void setInputLatencyExtra(int samples) { inputExtra_ = samples; }
    int inputLatencyNow() const { return cfg_.inputLatency + inputExtra_; }
    // ヘッドホンは ASIO の出力だけになった（仕様書 2.80）。Windows の再生デバイスへ出すときの足し分（2.73）はなくなった
    int outputLatencyNow() const { return cfg_.outputLatency; }
    // 揃えるのに要る遅れが遅延線の長さ（2 秒）を超えた。超えた分は揃わない（仕様書 6.3）
    bool delayOverLimit() const { return delayOverLimit_.load(std::memory_order_relaxed); }
    // 声の側（声・入力の列・センドの戻り・配信の BGM と効果音）が小さいまま続いている時間（秒）。
    // 2.83 の直しで W が動くときは、声の切れ目で直す（検査・2026-11-12）
    double voiceQuietSeconds() const { return voiceQuiet_.load(std::memory_order_relaxed); }
    static constexpr float kVoiceQuietLevel = 0.0056f;   // −45 dBFS。部屋の雑音より上、声より下
    // K のうちマイクの側の分（6.2）。分からないので半分とみなす。WASAPI はマイクの遅れを読めているので 0
    int kInputSide() const { return params.kOutputOnly.load(std::memory_order_relaxed) ? 0 : params.measuredK.load(std::memory_order_relaxed) / 2; }
    bool isSplitForTest() const { return split_; }
    bool measureCutDone() const { return gMeasure_.isSilent(); }   // 音のスレッドから。測定や終わりの絞りが終わった
    PadPlayer& pads(int slot) { return pads_[idx(slot)]; }
    const ChannelStrip& stripFx(int index) const { return (*stripsFx_)[idx(index)]; }
    const VoiceReverb& reverb(int index) const { return (*reverbs_)[idx(index)]; }   // 声の列だけ（stripFxOfVoice）
    int reverbCount() const { return static_cast<int>(reverbs_->size()); }
    bool returnBlockedForTest(int send) const { return returnBlocked(send); }

    // 入力の列へ入れる音。processWithOke の前に埋める。使っていない列は読まない（仕様書 5.10）
    float* const* slotInputBuffer(int slot) { return slotIn_[idx(slot)].data(); }
    int slotKindNow(int slot) const { return kindNow_[idx(slot)]; }
    bool extraThisBlock() const { return extraThisBlock_; }   // このブロックで別の出力の音を作ったか
    const MasterLimiter& limiter() const { return limiter_; }

    // 別の出力へ送る音（仕様書 8.4）。process の後で、音のスレッドから読む
    const float* const* extraOutput() const { return extra_.data(); }

    // 出力デバイスへ出すポン出しと BGM の音（仕様書 2.62）。process の後で、音のスレッドから読む。
    // ジュークボックスの列は BGM の音。配信へ流している間は無音
    const float* const* slotDeviceOutput(int slot) const { return kindNow_[idx(slot)] == SlotJukebox ? bgmDevice_.data() : deviceOut_[idx(slot)].data(); }

    // 動かす前に VST の並びを決める
    void setChainBeforeStart(Column col, AudioChain* chain)
    {
        auto& c = column(col);
        // 途中で止めた入れ替えが残っていても、ここで捨てる。音は止まっている前提
        c.next.store(nullptr, std::memory_order_release);
        c.retired.store(nullptr, std::memory_order_release);
        c.swapRequested.store(false, std::memory_order_release);
        c.busy.store(false, std::memory_order_release);
        c.chain.store(chain, std::memory_order_release);
    }

    // 動いている間に VST の並びを変える（仕様書 6.3）。その列を絞ってから入れ替える
    void requestChainSwap(Column col, AudioChain* next)
    {
        auto& c = column(col);
        c.next.store(next, std::memory_order_release);
        c.swapRequested.store(true, std::memory_order_release);
    }

    // 入れ替えで外れた並び。音のスレッドが手放したものだけが返るので、画面のスレッドで破棄してよい
    AudioChain* takeRetiredChain(Column col)
    {
        return column(col).retired.exchange(nullptr, std::memory_order_acq_rel);
    }

    bool isSwapInProgress(Column col) const
    {
        const auto& c = column(col);
        return c.swapRequested.load(std::memory_order_acquire) || c.busy.load(std::memory_order_acquire);
    }

    LatencyInfo latencyInfo() const
    {
        LatencyInfo i;
        i.li = infoLi_.load(std::memory_order_relaxed);
        i.extra = infoExtra_.load(std::memory_order_relaxed);
        i.lo = infoLo_.load(std::memory_order_relaxed);
        i.k = infoK_.load(std::memory_order_relaxed);
        i.kInput = kInputSide();
        i.v = infoV_.load(std::memory_order_relaxed);
        i.e = infoE_.load(std::memory_order_relaxed);
        i.m = infoM_.load(std::memory_order_relaxed);
        i.t = infoT_.load(std::memory_order_relaxed);
        i.d = infoD_.load(std::memory_order_relaxed);
        i.w = infoW_.load(std::memory_order_relaxed);
        i.bp = infoBp_.load(std::memory_order_relaxed);
        i.s = infoS_.load(std::memory_order_relaxed);
        i.b = infoB_.load(std::memory_order_relaxed);
        i.xMs = infoX_.load(std::memory_order_relaxed);
        i.xOverCapMs = infoXOver_.load(std::memory_order_relaxed);
        return i;
    }

    long long badBlockCount() const { return badBlockTotal_.load(std::memory_order_relaxed); }

    // 処理を終えたブロックの数。見張りが使う（仕様書 4.2）
    uint64_t blockCounter() const { return blockCounter_.load(std::memory_order_relaxed); }

    // 試験と画面のための見え方。直前のブロックの音
    const float* const* tap(MonitorPoint p) const { return taps_[static_cast<size_t>(p)].data(); }
    const float* const* voiceBus() const { return voiceMix_.data(); }
    const float* const* okeBus() const { return oke_.data(); }

    // サイドチェインに渡す音（仕様書 9.5）。音のスレッドから呼ぶ。
    // 先に処理した列の音は同じブロック、後で処理する列の音は 1 ブロック前のものになる
    const float* const* keyBuffer(int source) const
    {
        switch (source) {
            case KeyVoicePre: return stripPre_[0].data();
            case KeyVoicePost: return stripPost_[0].data();
            case KeyRightPre: return stripPre_[1].data();
            case KeyRightPost: return stripPost_[1].data();
            case KeyOke: return taps_[OkePre].data();
            case KeySend1:
            case KeySend2:
            case KeySend3:
            case KeySend4:
            case KeySend5:
            case KeySend6: return taps_[static_cast<size_t>(sendReturnPoint(source - KeySend1))].data();
            default: return nullptr;
        }
    }

    // meterVoice は左（モノはそのまま）、meterVoiceRight は右。「1 つ」でステレオの入力のときに左右 2 本で出す（仕様書 2.87）
    std::array<PeakMeter, kVoiceStrips> meterVoiceIn, meterVoice, meterVoiceRight;
    std::array<PeakMeter, kMaxSends> meterSendL, meterSendR, meterSlotIn;
    PeakMeter meterBgmL, meterBgmR;
    PeakMeter meterOkeL, meterOkeR, meterMasterL, meterMasterR;

    // ASIO のコールバックから呼ぶ。micL と micR は入力の音（モノなら同じものを渡す）。
    // 左右別のときは micL が左の列、micR が右の列の入力になる
    // 足した列の入口を機材のコールバックで何で埋めるか（仕様書 2.114）。kindNow は音のスレッドの今の種類、wanted は画面が選んだ種類。
    // 種類が替わる間は、絞っている今の種類の音で埋める。入力の列からアプリの列へ（とその逆へ）替わるときに新しい種類の音で埋めると、
    // 絞っている途中の前の列の音が段差で切れた（v1.00 の検査 2026-11-19）
    enum class SlotFeed { None, Input, App };
    static constexpr SlotFeed slotFeed(int kindNow, int wanted)
    {
        if (kindNow == SlotApp)
            return SlotFeed::App;
        if (kindNow == SlotInput)
            return SlotFeed::Input;
        return wanted == SlotApp ? SlotFeed::App : wanted == SlotInput ? SlotFeed::Input : SlotFeed::None;
    }

    void process(const float* micL, const float* micR, float* outL, float* outR, int n, double nowSeconds)
    {
        pcInput_.pull(oke_.data()[0], oke_.data()[1], n, nowSeconds);
        // アプリの列（仕様書 2.114）は列ごとの受け口から読む。試験は processWithOke の前に slotInputBuffer を埋める
        for (int i = 0; i < kMaxSends; ++i) {
            const auto feed = slotFeed(kindNow_[idx(i)], params.slotKind[idx(i)].load(std::memory_order_relaxed));
            if (feed == SlotFeed::App)
                appIn_[idx(i)]->pull(slotIn_[idx(i)].data()[0], slotIn_[idx(i)].data()[1], n, nowSeconds);
            else if (feed == SlotFeed::Input && windowsNow_[idx(i)]) {
                winIn_[idx(i)]->pull(slotIn_[idx(i)].data()[0], slotIn_[idx(i)].data()[1], n, nowSeconds);   // 仕様書 2.142
                windowsFed_[idx(i)] = winIn_[idx(i)]->readingNow();
            }
        }
        processWithOke(micL, micR, outL, outR, n, nowSeconds);
    }

    // PC の音をすでに oke バッファへ入れた形（試験でも使う）
    float* const* okeInputBuffer() { return oke_.data(); }

    void processWithOke(const float* micL, const float* micR, float* outL, float* outR, int n, double nowSeconds)
    {
        const double blockSeconds = static_cast<double>(n) / cfg_.sampleRate;
        updateSendHolds(n);
        readParams();
        updateColumns(blockSeconds, n);
        updateDelays(blockSeconds);
        const int strips = split_ ? 2 : 1;
        const float* right = split_ && splitRightIn_ != nullptr ? splitRightIn_ : micR;
        splitRightIn_ = nullptr;

        // --- 声 ---
        for (int s = 0; s < strips; ++s) {
            auto& bus = strip_[idx(s)];
            const float* a = (s == 0) ? micL : right;
            const float* b = split_ ? a : right;
            std::copy_n(a, n, bus.data()[0]);
            std::copy_n(b, n, bus.data()[1]);
            keepFinite(bus.data()[0], n);
            keepFinite(bus.data()[1], n);
            meterVoiceIn[idx(s)].update(a, n);
            if (b != a)
                meterVoiceIn[idx(s)].update(b, n);
            // 内蔵フィルタは遅延 0。VST の前に置いたときは VST 前のモニターにも効く。間や後なら VST の並びの中で掛ける（仕様書 5.9・2.19）
            StripInsert insert(*this, stripFxOfVoice(s));
            const bool inChain = filterInChain(voiceColumn(s));
            if (!inChain)
                insert.run(bus.data(), n);
            stripPre_[idx(s)].copyFrom(bus.data(), n);
            runColumn(voiceColumn(s), bus, n, inChain ? &insert : nullptr);
            stripPost_[idx(s)].copyFrom(bus.data(), n);
        }
        if (split_) {
            // 右の声のヘッドホンの分も、配信と同じように絞ってから止める。一度に消えていた（0.30 の検査 D11）
            rightMonitorRamp_ = gRightOut_;
            {
                GainRamp pre = gRightOut_, post = gRightOut_;
                pre.apply(stripPre_[1].data(), n);
                post.apply(stripPost_[1].data(), n);
            }
            taps_[VoicePre].clear(n);
            taps_[VoicePost].clear(n);
            for (int s = 0; s < strips; ++s) {
                auto* left = panGain_[idx(s)].data()[0];
                auto* right = panGain_[idx(s)].data()[1];
                for (int i = 0; i < n; ++i) {
                    left[i] = gPanL_[idx(s)].next();
                    right[i] = gPanR_[idx(s)].next();
                }
                addPanned(stripPre_[idx(s)], panGain_[idx(s)], taps_[VoicePre], n);
                addPanned(stripPost_[idx(s)], panGain_[idx(s)], taps_[VoicePost], n);
                float* const* bus = strip_[idx(s)].data();
                for (int i = 0; i < n; ++i) {
                    bus[0][i] *= left[i];
                    bus[1][i] *= right[i];
                }
            }
        } else {
            taps_[VoicePre].copyFrom(stripPre_[0].data(), n);
            taps_[VoicePost].copyFrom(stripPost_[0].data(), n);
            // 「1 つ」へ戻した直後は、左の声のパンの形からつなぐ。VST 前の声は列の絞りの前なので、右の耳に段差が出た（0.31・D11）
            if (gJoinL_.current() != 1.0f || gJoinR_.current() != 1.0f) {
                float* const* pre = taps_[VoicePre].data();
                for (int i = 0; i < n; ++i) {
                    pre[0][i] *= gJoinL_.next();
                    pre[1][i] *= gJoinR_.next();
                }
            }
        }
        for (int s = 0; s < strips; ++s) {
            gVoice_[idx(s)].apply(strip_[idx(s)].data(), n);
            // 列どうしの VST の遅延の差はセンドへ送る前に揃える。後で揃えると、センドの戻り（リバーブなど）が
            // その差だけ声より早く届いた（2026-11-08 の検査 4-3）。全部の列に共通の W は後で掛ける
            padVoice_[idx(s)].process(strip_[idx(s)].data(), n);
        }

        // --- 入力の列（仕様書 5.10）。センドへ送るので先に処理する ---
        updateSlotKinds(n);
        for (int i = 0; i < kMaxSends; ++i) {
            if (kindNow_[idx(i)] != SlotInput)
                continue;
            auto& bus = sendBus_[idx(i)];
            bus.copyFrom(slotIn_[idx(i)].data(), n);
            keepFinite(bus.data()[0], n);
            keepFinite(bus.data()[1], n);
            // Windows の入力デバイス（仕様書 2.142）は、受け口が音を読んでいる間だけ出口を開く。替えている間（画面が閉じる）・
            // 読み始める前・足りなくなった後は閉じて、読み始めたら 10 ms で開く。前は別のデバイスへ替えると前のデバイスの音が
            // 入口の絞りの後に戻ってから段差で切れ、新しいデバイスの音も段差で始まった（2026-11-21 の検査）
            if (windowsNow_[idx(i)]) {
                auto& gate = gWinGate_[idx(i)];
                const bool hold = params.slotWindowsHold[idx(i)].load(std::memory_order_relaxed);
                if (hold && gSlotSource_[idx(i)].target() == 0.0f) {
                    // 替えるときは入口の絞り（番号が変わった）が閉じていく。出口は入口が閉じきったところで一度に閉じる。
                    // 一緒に絞ると 2 つの絞りが重なって、絞り始めの角が強くなった
                    if (gSlotSource_[idx(i)].isSilent())
                        gate.reset(0.0f);
                } else {
                    gate.setTarget(windowsFed_[idx(i)] && !hold ? 1.0f : 0.0f);
                }
                gate.apply(bus.data(), n);
            } else {
                gWinGate_[idx(i)].reset(0.0f);
            }
            windowsFed_[idx(i)] = false;
            meterSlotIn[idx(i)].update(bus.data()[0], n);
            meterSlotIn[idx(i)].update(bus.data()[1], n);
            gSlotSource_[idx(i)].apply(bus.data(), n);
            StripInsert insert(*this, stripFxOfSlot(i));
            const bool inChain = filterInChain(sendColumn(i));
            if (!inChain)
                insert.run(bus.data(), n);
            runColumn(sendColumn(i), bus, n, inChain ? &insert : nullptr);
            // 列を外すときの絞りは、耳へ行く音と配信へ行く音で別に掛ける。配信の音は揃える遅延の後で絞らないと、遅延線に残った音が急に切れる
            auto& inputTap = taps_[static_cast<size_t>(sendReturnPoint(i))];
            inputTap.copyFrom(bus.data(), n);
            gSlotFade_[idx(i)].apply(inputTap.data(), n);
            gReturn_[idx(i)].apply(bus.data(), n);
            padSlot_[idx(i)].process(bus.data(), n);
        }

        // --- センド（声のフェーダーの後から送る）とポン出し ---
        wet_.clear(n);
        wetOther_.clear(n);
        plays_.clear(n);
        for (auto& b : deviceOut_)
            b.clear(n);
        for (int i = 0; i < kMaxSends; ++i) {
            if (kindNow_[idx(i)] == SlotInput || kindNow_[idx(i)] == SlotApp)
                continue;
            const auto point = static_cast<size_t>(sendReturnPoint(i));
            // ジュークボックスの音は下の BGM の経路を通る。モニターの行も BGM の行を使う
            if (kindNow_[idx(i)] == SlotJukebox) {
                taps_[point].clear(n);
                continue;
            }
            if (kindNow_[idx(i)] == SlotPad) {
                auto& bus = sendBus_[idx(i)];
                bus.clear(n);
                pads_[idx(i)].setMatch(params.matchLoudness.load(std::memory_order_relaxed));
                pads_[idx(i)].pull(bus.data()[0], bus.data()[1], n);
                padEq_[idx(i)].process(bus.data(), n);
                gSlotFade_[idx(i)].apply(bus.data(), n);
                gSendMute_[idx(i)].apply(bus.data(), n);
                taps_[point].copyFrom(bus.data(), n);
                gReturn_[idx(i)].apply(bus.data(), n);
                // メーターはほかの列と同じくフェーダーの後。前はフェーダーを動かしてもメーターが動かなかった（2026-11-08 の検査 4-4）
                meterSendL[idx(i)].update(bus.data()[0], n);
                meterSendR[idx(i)].update(bus.data()[1], n);
                // 出力する場所（仕様書 2.62）。出力デバイスを選んでいれば配信には流さない。替えるときは 10 ms で移る
                gPadToDevice_[idx(i)].addTo(bus.data(), deviceOut_[idx(i)].data(), n);
                gPadToMaster_[idx(i)].addTo(bus.data(), plays_.data(), n);   // 配信に流す分は声と揃える（仕様書 2.82）
                continue;
            }
            AudioChain* chain = column(sendColumn(i)).chain.load(std::memory_order_acquire);
            const bool active = chain != nullptr && chain->hasActiveProcessing();
            // 何も挿していないセンドは処理しない。余韻が消えるまでは回す
            if (sendIsIdle(i, chain)) {
                taps_[point].clear(n);
                // 揃えるための遅延線（2.81）に残っている戻りは出しきる。止めたままにすると、次に使ったときに古い音が出た（検査）
                auto& idle = sendBus_[idx(i)];
                idle.clear(n);
                padReturn_[idx(i)].process(idle.data(), n);
                addStereo(idle, wet_, n);
                // 配信以外の側（仕様書 2.115）も同じく出しきる
                otherStrip_.clear(n);
                padReturnOther_[idx(i)].process(otherStrip_.data(), n);
                addStereo(otherStrip_, wetOther_, n);
                continue;
            }
            auto& bus = sendBus_[idx(i)];
            bus.clear(n);
            for (int s = 0; s < strips; ++s)
                gSendAmount_[idx(s)][idx(i)].addTo(strip_[idx(s)].data(), bus.data(), n);
            for (int from = 0; from < kMaxSends; ++from)
                if (kindNow_[idx(from)] == SlotInput)
                    gInputSend_[idx(from)][idx(i)].addTo(sendBus_[idx(from)].data(), bus.data(), n);
            runColumn(sendColumn(i), bus, n);
            // VST がないか全部 OFF なら無音。元の声が二重にならないようにする。
            // 余韻を一度に切るとクリックになるので、短く絞る
            // VST は素の声から 10 ms で移る。その間に開くと素の声が短く聞こえるので、移り終わってから開く（0.31）
            if (active && !sendWasActive_[idx(i)])
                sendOpenWait_[idx(i)] = static_cast<int>(kSendOpenWaitMs * cfg_.sampleRate / 1000.0);
            sendWasActive_[idx(i)] = active;
            gActive_[idx(i)].setTarget(active && sendOpenWait_[idx(i)] <= 0 ? 1.0f : 0.0f);
            sendOpenWait_[idx(i)] = std::max(0, sendOpenWait_[idx(i)] - n);
            gActive_[idx(i)].apply(bus.data(), n);
            // ミュート中も VST は回し続ける。③より前で消すのでヘッドホンからも消える（仕様書 5.6）
            gSlotFade_[idx(i)].apply(bus.data(), n);
            gSendMute_[idx(i)].apply(bus.data(), n);
            taps_[point].copyFrom(bus.data(), n);
            gReturn_[idx(i)].apply(bus.data(), n);
            // メーターは戻す量の後（ほかの列と同じくフェーダーの後）。2026-11-08 の検査 4-4
            meterSendL[idx(i)].update(bus.data()[0], n);
            meterSendR[idx(i)].update(bus.data()[1], n);
            // 配信以外の側（OBS 以外の出力の「声だけ」）の戻り。配信以外のミュートで止める。遅れは配信の側と同じだけ（仕様書 2.115）
            otherStrip_.clear(n);
            gGateOther_[idx(i)].addTo(bus.data(), otherStrip_.data(), n);
            padReturnOther_[idx(i)].process(otherStrip_.data(), n);
            addStereo(otherStrip_, wetOther_, n);
            // ミュートした声が入っているセンドはマスターへ戻さない。ヘッドホンには聞こえたまま（仕様書 5.2）
            gGate_[idx(i)].apply(bus.data(), n);
            // 一番遅いセンドとの差だけ遅らせて、全部の戻りを揃える（仕様書 2.81）。モニターの行（③）はこの前
            padReturn_[idx(i)].process(bus.data(), n);
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < n; ++k)
                    wet_.data()[c][k] += bus.data()[c][k];
        }
        delayWet_.process(wet_.data(), n);
        delayWetOther_.process(wetOther_.data(), n);

        // 声とセンドの戻りを 1 本にまとめる
        voiceMix_.clear(n);
        voiceOnly_.clear(n);
        reverbOn_.fill(false);
        GainRamp rightOther = gRightOut_;   // 配信以外の側の右の声にも、同じブロックで同じ絞りを掛ける
        for (int s = 0; s < strips; ++s) {
            auto& bus = strip_[idx(s)];
            // 残響は揃える遅延の前で足す。配信では声と一緒に遅れて、ヘッドホンではその分だけ早く聞こえる（仕様書 5.11）
            // パンの後の音を混ぜて残響へ入れるので、パンを振ると残響が小さくなった（端で −6 dB。0.31 の検査）。振った分を戻す
            runReverb(stripFxOfVoice(s), bus, n, split_ ? 2.0f / std::max(1.0f, gPanL_[idx(s)].current() + gPanR_[idx(s)].current()) : 1.0f);
            runStripLimiter(stripFxOfVoice(s), bus, n);
            // 配信以外の側（OBS 以外の出力の「声だけ」・仕様書 2.115）。配信の側と同じく揃える遅延の前で絞り、同じだけ遅らせる
            otherStrip_.copyFrom(bus.data(), n);
            gVoiceMuteOther_[idx(s)].apply(otherStrip_.data(), n);
            delayVoiceOther_[idx(s)].process(otherStrip_.data(), n);
            if (s == 1)
                rightOther.apply(otherStrip_.data(), n);
            addStereo(otherStrip_, voiceOnly_, n);
            // 配信ミュートは揃える遅延の前で掛ける。後で掛けると、ミュートの間に喋った声が遅延の分（センドに揃える分も入る・2.81）だけ
            // 解除の後に配信へ出て、押す前の声がその分だけ欠けた（検査）
            gVoiceMute_[idx(s)].apply(bus.data(), n);
            delayVoice_[idx(s)].process(bus.data(), n);
            // 「1 つ」へ戻すときは、右の声と残響を絞ってから止める。途中で止めると切れた（2026-11-08 の検査 2-5）
            if (s == 1)
                gRightOut_.apply(bus.data(), n);
            meterVoice[idx(s)].update(bus.data()[0], n);
            meterVoiceRight[idx(s)].update(bus.data()[1], n);
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < n; ++k)
                    voiceMix_.data()[c][k] += bus.data()[c][k];
        }
        // 音合わせの「声」は声の列だけ。センドの戻りと入力の列は入れない（仕様書 2.66）
        const bool checking = params.soundCheckOn.load(std::memory_order_relaxed);
        if (checking)
            checkVoiceBuf_.copyFrom(voiceMix_.data(), n);
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < n; ++k)
                voiceMix_.data()[c][k] += wet_.data()[c][k];
        // 別の出力の「声だけ」は入力の列を入れない（仕様書 2.71）。前は入っていて、機材のループバックを入力の列にすると
        // BGM や通話の相手の声まで Discord へ戻った。「声と入力の列」は 2.86 でやめた。
        // 2.115 からは配信の側と同じ道を、配信以外のミュートで絞ったもの（2 つのミュートが同じなら配信の側と同じ音）
        addStereo(wetOther_, voiceOnly_, n);

        // 入力の列（ASIO の入力だけ・仕様書 2.80）。声と揃えて「声」の側へ（仕様書 5.10）。
        // 配信ミュートはここで掛けるので、③とセンドの中には届いたまま
        for (int i = 0; i < kMaxSends; ++i) {
            if (kindNow_[idx(i)] != SlotInput)
                continue;
            auto& bus = sendBus_[idx(i)];
            // 別の入力には内蔵リバーブを掛けない（仕様書 2.142。行は「ずれ調整」に替えた）。OFF のときは前も何もしていなかったので音は同じ
            runStripLimiter(stripFxOfSlot(i), bus, n);
            gSendMute_[idx(i)].apply(bus.data(), n);   // 声と同じく揃える遅延の前で（検査）
            delaySlot_[idx(i)].process(bus.data(), n);
            gSlotFadeOut_[idx(i)].apply(bus.data(), n);
            meterSendL[idx(i)].update(bus.data()[0], n);
            meterSendR[idx(i)].update(bus.data()[1], n);
            addStereo(bus, voiceMix_, n);
        }

        // 今は使っていない列の残響は捨てる。次に使うときに古い余韻が鳴らないようにする。
        // 内蔵リバーブは声の列だけ（別の入力の分は 2.142 でなくした。2026-11-21 の最適化で作るのもやめた）
        for (int fx = 0; fx < kVoiceStrips; ++fx) {
            auto& reverb = (*reverbs_)[idx(fx)];
            if (!reverbOn_[idx(fx)] && reverb.running())
                reverb.reset();
            reverb.endBlock();   // 準備した直後のブロックを過ぎた（仕様書 2.143）
        }

        // --- PC の音 ---
        keepFinite(oke_.data()[0], n);
        keepFinite(oke_.data()[1], n);
        taps_[OkePre].copyFrom(oke_.data(), n);
        // 内蔵 EQ は VST の後（仕様書 2.98・2026-11-15 ゆるいこ「VSTの後に掛かるようにする」）。遅延は 0 なので揃えは変わらない
        runColumn(Column::Oke, oke_, n);
        eq_.process(oke_.data(), n);
        taps_[OkePost].copyFrom(oke_.data(), n);
        // 配信ミュートは揃える遅延 D の前で掛ける。声と同じく、押した瞬間に聞いていた音から効く。
        // 後で掛けると、2.81 で長くなった D の分だけ押す前の音が欠けて、ミュートの間の音が解除の後に配信へ出た（検査・2026-11-12）
        gOkeMute_.apply(oke_.data(), n);
        delayOke_.process(oke_.data(), n);
        gOke_.apply(oke_.data(), n);
        meterOkeL.update(oke_.data()[0], n);
        meterOkeR.update(oke_.data()[1], n);

        // --- アプリの列（仕様書 2.114）。PC の音と同じく配信の側へ。VST → 内蔵 EQ → 内蔵リミッター → 配信ミュート → 揃える遅れ → 音量 ---
        for (int i = 0; i < kMaxSends; ++i) {
            if (kindNow_[idx(i)] != SlotApp)
                continue;
            auto& bus = sendBus_[idx(i)];
            bus.copyFrom(slotIn_[idx(i)].data(), n);
            keepFinite(bus.data()[0], n);
            keepFinite(bus.data()[1], n);
            runColumn(sendColumn(i), bus, n);
            padEq_[idx(i)].process(bus.data(), n);
            runStripLimiter(stripFxOfSlot(i), bus, n);
            gSlotFade_[idx(i)].apply(bus.data(), n);
            // モニターの行は配信ミュートの前（仕様書 2.114。アプリの音は Windows からも聞こえているので最初は OFF）
            taps_[static_cast<size_t>(sendReturnPoint(i))].copyFrom(bus.data(), n);
            gSendMute_[idx(i)].apply(bus.data(), n);
            padSlot_[idx(i)].process(bus.data(), n);
            gReturn_[idx(i)].apply(bus.data(), n);
            gSlotFadeOut_[idx(i)].apply(bus.data(), n);
            meterSendL[idx(i)].update(bus.data()[0], n);
            meterSendR[idx(i)].update(bus.data()[1], n);
            addStereo(bus, oke_, n);
        }

        // --- BGM（仕様書 5.7）。PC の音の EQ・VST・遅延・ミュートは通らない ---
        updateBgmTransport();
        bgm_.setFades(params.bgmFadeIn.load(std::memory_order_relaxed), params.bgmFadeOut.load(std::memory_order_relaxed), params.bgmCrossfade.load(std::memory_order_relaxed));
        bgm_.pull(bgmBus_.data()[0], bgmBus_.data()[1], n, params.bgmTransport.load(std::memory_order_relaxed));
        bgmEq_.process(bgmBus_.data(), n);
        gBgm_.apply(bgmBus_.data(), n);
        // ミュートは配信だけ（仕様書 2.116）。ヘッドホンのモニターの行はミュートの前で取る。メーターと配信と出力する場所はミュートの後
        taps_[BgmOut].copyFrom(bgmBus_.data(), n);
        gBgmMute_.apply(bgmBus_.data(), n);
        meterBgmL.update(bgmBus_.data()[0], n);
        meterBgmR.update(bgmBus_.data()[1], n);
        // 出力する場所（仕様書 2.62）。モニターの行とメーターはどちらでも同じ音
        bgmDevice_.clear(n);
        gBgmToDevice_.addTo(bgmBus_.data(), bgmDevice_.data(), n);
        gBgmToMaster_.apply(bgmBus_.data(), n);
        // 配信に流す BGM と効果音は、ヘッドホンで聞いた位置に揃うように遅らせる（仕様書 2.82）。ヘッドホンと出力する場所は遅らせない
        addStereo(bgmBus_, plays_, n);
        delayPlays_.process(plays_.data(), n);

        // 声の側が小さいか（仕様書 2.83）。揃える遅延 W を変えると動く音を見る：揃える前の声と、揃えた後の声・入力の列・センドの戻り・BGM と効果音
        {
            float loud = 0.0f;
            for (int s = 0; s < strips; ++s)
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < n; ++i)
                        loud = std::max(loud, std::abs(stripPre_[idx(s)].data()[c][i]));
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < n; ++i)
                    loud = std::max({loud, std::abs(voiceMix_.data()[c][i]), std::abs(plays_.data()[c][i])});
            voiceQuietSamples_ = loud < kVoiceQuietLevel ? voiceQuietSamples_ + n : 0;
            voiceQuiet_.store(static_cast<double>(voiceQuietSamples_) / cfg_.sampleRate, std::memory_order_relaxed);
        }

        // --- マスター ---
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
                master_.data()[c][i] = voiceMix_.data()[c][i] + oke_.data()[c][i] + plays_.data()[c][i];
        // 音合わせのマスターの前と、ほかの音（マスターの前から声を引いた音）（仕様書 2.66）
        if (checking) {
            if (const int run = params.soundCheckRun.load(std::memory_order_relaxed); run != checkSeen_) {
                checkSeen_ = run;
                for (auto& m : check_)
                    m.reset();
                checkVoiced_ = 0.0;
            }
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < n; ++i)
                    checkOtherBuf_.data()[c][i] = master_.data()[c][i] - checkVoiceBuf_.data()[c][i];
            check_[CheckPre].process(master_.data()[0], master_.data()[1], n);
            check_[CheckVoice].process(checkVoiceBuf_.data()[0], checkVoiceBuf_.data()[1], n);
            check_[CheckOther].process(checkOtherBuf_.data()[0], checkOtherBuf_.data()[1], n);
        }
        runColumn(Column::Master, master_, n);
        runAutoGain(n);   // 音量の自動調整は VST の後・音量の前（仕様書 2.113）
        gMaster_.apply(master_.data(), n);
        keepFinite(master_.data()[0], n);
        keepFinite(master_.data()[1], n);
        // 一番後ろ。⑥ もメーターも OBS も、この後の音になる（仕様書 5.8）。
        // OFF にしても、音量の自動調整が上げた分を 0 dB へ戻しきるまでは掛けたままにする。
        // 戻す 1 秒の間、上げた分がリミッターなしで配信へ出ていた（仕様書 2.113・最終チェック 1 回目の A2）
        limiter_.process(master_.data(), n, params.limiterOn.load(std::memory_order_relaxed) || autoGain_->gainDb() > 0.0);
        // 配信の音のミュート（仕様書 2.98）。⑥・メーター・OBS・LUFS・録音機・別の出力の「配信の音」が消える。「声だけ」とヘッドホンの①〜⑤は残る
        gMasterMute_.apply(master_.data(), n);
        taps_[MasterOut].copyFrom(master_.data(), n);
        meterMasterL.update(master_.data()[0], n);
        meterMasterR.update(master_.data()[1], n);

        // --- 起動の立ち上げと、外への出力 ---
        monitor_.clear(n);
        // モニターに行は増やさない。声は「VST 前」か「VST 後」、入力の列はその列の行が点灯していれば残響も聞こえる（仕様書 5.11）
        if (split_)
            rightMonitorRamp_.apply(reverbWet_[idx(stripFxOfVoice(1))].data(), n);
        for (int s = 0; s < strips; ++s)
            if (reverbOn_[idx(stripFxOfVoice(s))])
                for (const int point : {static_cast<int>(VoicePre), static_cast<int>(VoicePost)}) {
                    GainRamp row = gMonitor_[idx(point)];
                    row.addTo(reverbWet_[idx(stripFxOfVoice(s))].data(), monitor_.data(), n);
                }
        for (int p = 0; p < kMonitorPointCount; ++p)
            gMonitor_[static_cast<size_t>(p)].addTo(taps_[static_cast<size_t>(p)].data(), monitor_.data(), n);
        // 録音機の再生（仕様書 2.49）。ヘッドホンだけに足す。配信・別の出力・メーターには入れない
        if (const int tapeWant = params.tapeTransport.load(std::memory_order_relaxed); tapePlay_.needsPull(tapeWant)) {
            tapePlay_.pull(tapeBus_.data()[0], tapeBus_.data()[1], n, tapeWant);
            addStereo(tapeBus_, monitor_, n);
        }
        // ミュート中に声が入ったときの知らせ（仕様書 2.64）。ヘッドホンにだけ足す。音量はヘッドホン全体に従う
        if (const int chime = params.muteChime.load(std::memory_order_relaxed); chime != chimeSeen_) {
            chimeSeen_ = chime;
            chimePos_ = 0;
        }
        if (chimePos_ >= 0)
            addChime(n);
        // 休憩中はヘッドホンを全部消す。モニターのボタンは変えないので、戻すと押す前と同じに鳴る（仕様書 2.97・2026-11-15 ゆるいこ）。
        // 配信に流す音・別の出力・出力の列には掛けない。測定の音はこの後に足すので止まらない
        gBreakPhones_.apply(monitor_.data(), n);
        gPhones_.apply(monitor_.data(), n);
        keepFinite(monitor_.data()[0], n);
        keepFinite(monitor_.data()[1], n);

        // --- 別の出力（仕様書 8.4）。声だけのときもリミッターを通す ---
        // 別の出力の入り切りは短く絞る。一度に入ると段差が出た（0.31 の検査）
        const bool extraWanted = params.extraActive.load(std::memory_order_relaxed);
        gExtraOut_.setTarget(extraWanted ? 1.0f : 0.0f);
        const bool extraOn = extraWanted || !gExtraOut_.isSilent();
        // 入れ直したときに、前の音と前の絞りを残さない（2026-11-08 の検査 2-7）
        if (extraOn && !extraThisBlock_) {
            extraLimiter_.clear();
            // 空の履歴が出きるまで開かない。声だけのときに 5 % の段差で始まった（0.31 の検査）
            extraOpenWait_ = extraLimiter_.latencySamples();
            // 切れている間は進まないので、今の選択に合わせてから始める。前の形から移ると「声だけ」に PC の音が 10 ms 漏れた（0.31 の検査）
            const bool only = params.extraVoiceOnly.load(std::memory_order_relaxed);
            gExtraMaster_.reset(only ? 0.0f : 1.0f);
            gExtraVoice_.reset(only ? 1.0f : 0.0f);
        }
        extraThisBlock_ = extraOn;
        if (extraOn) {
            const bool voiceOnly = params.extraVoiceOnly.load(std::memory_order_relaxed);
            gExtraMaster_.setTarget(voiceOnly ? 0.0f : 1.0f);
            gExtraVoice_.setTarget(voiceOnly ? 1.0f : 0.0f);
            extra_.clear(n);
            gExtraMaster_.addTo(master_.data(), extra_.data(), n);
            // 声とセンドの戻り
            extraVoice_.copyFrom(voiceOnly_.data(), n);
            keepFinite(extraVoice_.data()[0], n);
            keepFinite(extraVoice_.data()[1], n);
            extraLimiter_.process(extraVoice_.data(), n, params.limiterOn.load(std::memory_order_relaxed));
            gExtraVoice_.addTo(extraVoice_.data(), extra_.data(), n);
            for (int i = 0; i < n; ++i) {
                float g = 0.0f;
                if (extraOpenWait_ > 0)
                    --extraOpenWait_;
                else
                    g = gExtraOut_.next();
                extra_.data()[0][i] *= g;
                extra_.data()[1][i] *= g;
            }
        }

        startFadeBuf_.copyFrom(master_.data(), n);
        {
            // 立ち上げは OBS とヘッドホンの両方に同じ形で掛ける
            GainRamp second = gStart_;
            second.apply(monitor_.data(), n);
            if (extraOn) {
                GainRamp third = gStart_;
                third.apply(extra_.data(), n);
            }
            gStart_.apply(startFadeBuf_.data(), n);
        }
        {
            // 測定の前に切る経路（仕様書 6.6）。10 ms で切って 30 ms で戻す。配信とヘッドホンの両方に同じ形で掛ける
            const bool measuring = params.measuring.load(std::memory_order_relaxed);
            if (measuring != wasMeasuring_) {
                wasMeasuring_ = measuring;
                gMeasure_.setRampMs(cfg_.sampleRate, measuring ? kMeasureCutMs : kMeasureRestoreMs);
                gMeasure_.setTarget(measuring ? 0.0f : 1.0f);
            }
            GainRamp second = gMeasure_;
            second.apply(monitor_.data(), n);
            if (extraOn) {
                GainRamp third = gMeasure_;
                third.apply(extra_.data(), n);
            }
            gMeasure_.apply(startFadeBuf_.data(), n);
        }
        std::copy_n(monitor_.data()[0], n, outL);
        std::copy_n(monitor_.data()[1], n, outR);

        publishX();
        // LUFS は OBS へ渡す音そのものを測る（仕様書 2.42）
        if (params.loudnessReset.exchange(false, std::memory_order_acq_rel))
            loudness_.reset();
        loudness_.process(startFadeBuf_.data()[0], startFadeBuf_.data()[1], n);
        loudMomentary_.store(static_cast<float>(loudness_.momentaryLufs()), std::memory_order_relaxed);
        loudShort_.store(static_cast<float>(loudness_.shortTermLufs()), std::memory_order_relaxed);
        loudIntegrated_.store(static_cast<float>(loudness_.integratedLufs()), std::memory_order_relaxed);
        loudSeconds_.store(loudness_.elapsedSeconds(), std::memory_order_relaxed);
        // 音合わせの配信に流れる音は LUFS の行と同じ所。LUFS の行の全体は測り直さない（仕様書 2.66）
        if (checking) {
            check_[CheckStream].process(startFadeBuf_.data()[0], startFadeBuf_.data()[1], n);
            if (check_[CheckVoice].momentaryLufs() > kCheckVoiceGate)
                checkVoiced_ += static_cast<double>(n) / cfg_.sampleRate;
            for (size_t i = 0; i < check_.size(); ++i) {
                checkIntegrated_[i].store(static_cast<float>(check_[i].integratedLufs()), std::memory_order_relaxed);
                checkShort_[i].store(static_cast<float>(check_[i].shortTermLufs()), std::memory_order_relaxed);
            }
            checkSeconds_.store(check_[CheckStream].elapsedSeconds(), std::memory_order_relaxed);
            checkVoicedOut_.store(checkVoiced_, std::memory_order_relaxed);
            checkRunOut_.store(checkSeen_, std::memory_order_release);
        }
        // 録音機は OBS へ渡す音そのものを録る（仕様書 2.49）。録っていなければ何もしない
        tapeRing_.push(startFadeBuf_.data()[0], startFadeBuf_.data()[1], n);
        sender_.process(startFadeBuf_.data()[0], startFadeBuf_.data()[1], n, nowSeconds);
        blockCounter_.fetch_add(1, std::memory_order_relaxed);
    }

    // 知らせの音の形（仕様書 2.64）。試験でも使う
    static constexpr double kChimeToneSeconds = 0.12;
    static constexpr double kChimeLevel = 0.1;   // −20 dBFS
    static constexpr double kChimeEdgeSeconds = 0.012;

private:
    // 音量の自動調整（仕様書 2.113）。OFF で 0 dB に戻っていれば音には触らない
    void runAutoGain(int n)
    {
        AutoGain::Control c;
        c.on = params.autoGainOn.load(std::memory_order_relaxed);
        c.restart = params.autoGainRestart.load(std::memory_order_acquire);   // 測った値を書いてから増やすので、先に読む
        c.measured = params.autoGainMeasured.load(std::memory_order_relaxed);
        c.target = params.autoGainTarget.load(std::memory_order_relaxed);
        c.measuring = params.autoGainMeasureOn.load(std::memory_order_relaxed);
        c.measureRun = params.autoGainMeasureRun.load(std::memory_order_relaxed);
        c.hold = params.onBreak.load(std::memory_order_relaxed) || params.masterMute.load(std::memory_order_relaxed) || params.measuring.load(std::memory_order_relaxed);
        c.limiterOn = params.limiterOn.load(std::memory_order_relaxed);
        c.limiterGain = limiter_.currentGain();
        autoGain_->process(master_.data(), n, c);
        autoDb_.store(static_cast<float>(autoGain_->gainDb()), std::memory_order_relaxed);
        autoGuard_.store(autoGain_->guarding(), std::memory_order_relaxed);
        if (c.measuring) {
            autoIntegrated_.store(static_cast<float>(autoGain_->measureIntegrated()), std::memory_order_relaxed);
            autoShort_.store(static_cast<float>(autoGain_->measureShortTerm()), std::memory_order_relaxed);
            autoSeconds_.store(autoGain_->measureSeconds(), std::memory_order_relaxed);
            autoRunOut_.store(autoGain_->measureRun(), std::memory_order_release);
        }
    }

    enum class ColumnState { Normal, FadingOut, Draining, Waiting, FadingIn };

    // 880 Hz と 660 Hz を 0.12 秒ずつ。始めと終わりを丸めてクリックを出さない。待たず、メモリも確保しない
    void addChime(int n)
    {
        const double sr = cfg_.sampleRate > 0.0 ? cfg_.sampleRate : 48000.0;
        const int tone = std::max(1, static_cast<int>(kChimeToneSeconds * sr));
        const int edge = std::max(1, static_cast<int>(kChimeEdgeSeconds * sr));
        constexpr double pi = 3.14159265358979323846;
        for (int i = 0; i < n && chimePos_ >= 0; ++i) {
            const bool second = chimePos_ >= tone;
            const int k = second ? chimePos_ - tone : chimePos_;
            double env = 1.0;
            if (k < edge)
                env = 0.5 - 0.5 * std::cos(pi * k / edge);
            else if (k > tone - edge)
                env = 0.5 - 0.5 * std::cos(pi * (tone - k) / edge);
            const double f = second ? 660.0 : 880.0;
            const auto v = static_cast<float>(kChimeLevel * env * std::sin(2.0 * pi * f * k / sr));
            monitor_.data()[0][i] += v;
            monitor_.data()[1][i] += v;
            if (++chimePos_ >= 2 * tone)
                chimePos_ = -1;
        }
    }
    int chimeSeen_ = 0;
    int chimePos_ = -1;   // 鳴らしている位置。−1 なら鳴らしていない

    struct ColumnData {
        std::atomic<AudioChain*> chain{nullptr};
        std::atomic<AudioChain*> next{nullptr};
        std::atomic<AudioChain*> retired{nullptr};
        std::atomic<bool> swapRequested{false};
        std::atomic<bool> busy{false};
        ColumnState state = ColumnState::Normal;
        int remain = 0;
        GainRamp fade;
        int usedLatency = 0;
        double latencyChangedFor = 0.0;
        bool swapPending = false;
    };

    static constexpr size_t idx(int i) { return static_cast<size_t>(i); }

    ColumnData& column(Column c) { return columns_[static_cast<size_t>(c)]; }
    const ColumnData& column(Column c) const { return columns_[static_cast<size_t>(c)]; }

    // 残響を作って列の音へ足す（仕様書 5.11）。強さが 0 なら計算しない。強さは 2 乗で音量にする（100 が 0 dB・50 が −12 dB）
    void runReverb(int fxIndex, StereoBuffer& bus, int n, float inputScale = 1.0f)
    {
        const auto& p = params.stripFx[idx(fxIndex)];
        // OFF にしても強さはそのまま渡す。入れる音だけを止めて、鳴っている余韻は消えるまで鳴らす（仕様書 2.143）
        const bool on = p.reverbOn.load(std::memory_order_relaxed);
        const float bar = p.reverbAmount.load(std::memory_order_relaxed);
        auto& reverb = (*reverbs_)[idx(fxIndex)];
        if ((!on || bar <= 0.0f) && !reverb.running())
            return;
        // VST が壊れた値を出してから止まるまでの間に、残響の中身を壊さない（仕様書 5.4）
        keepFinite(bus.data()[0], n);
        keepFinite(bus.data()[1], n);
        auto& wet = reverbWet_[idx(fxIndex)];
        wet.clear(n);
        reverb.process(bus.data()[0], bus.data()[1], wet.data()[0], wet.data()[1], n, p.reverbSeconds.load(std::memory_order_relaxed), bar * bar, on, inputScale);
        addStereo(wet, bus, n);
        reverbOn_[idx(fxIndex)] = true;
    }

    // 列の一番後ろ。残響も一緒に抑える（仕様書 5.12）
    void runStripLimiter(int fxIndex, StereoBuffer& bus, int n)
    {
        (*stripLimiters_)[idx(fxIndex)].process(bus.data(), n, params.stripFx[idx(fxIndex)].limiterOn.load(std::memory_order_relaxed));
    }

    // その列の内蔵リミッターの遅れ。ON の間だけ
    int stripLimiterLatency(int fxIndex) const
    {
        return params.stripFx[idx(fxIndex)].limiterOn.load(std::memory_order_relaxed) ? (*stripLimiters_)[idx(fxIndex)].latencySamples() : 0;
    }

    int voiceStripLatency(int s) const { return columnLatency(voiceColumn(s)) + stripLimiterLatency(stripFxOfVoice(s)); }
    int slotStripLatency(int i) const { return columnLatency(sendColumn(i)) + stripLimiterLatency(stripFxOfSlot(i)); }

    // パンは真ん中で左右とも 0 dB、端で反対側が −∞（仕様書 5.5）
    static float panLeft(float p) { return std::min(1.0f, 1.0f - p); }
    static float panRight(float p) { return std::min(1.0f, 1.0f + p); }

    static void addPanned(const StereoBuffer& source, const StereoBuffer& gain, StereoBuffer& dest, int n)
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i)
                dest.data()[c][i] += source.data()[c][i] * gain.data()[c][i];
    }

    // デスクトップ音声を直接流している間は、二重になる音を選べない（仕様書 7.5）。ボタンの状態は変えない
    float monitorTarget(int point) const
    {
        const auto i = idx(point);
        const bool blocked = params.okeDirect.load(std::memory_order_relaxed) && (point == OkePre || point == OkePost || point == MasterOut);
        return params.monitorOn[i].load(std::memory_order_relaxed) && !blocked ? params.monitorGain[i].load(std::memory_order_relaxed) : 0.0f;
    }

    // 送る量を下げても、センドの中には余韻が残っている。しばらくは「入っている」として扱う（仕様書 5.2）
    static constexpr double kSendHoldSeconds = 10.0;

    void updateSendHolds(int n)
    {
        const int hold = static_cast<int>(kSendHoldSeconds * cfg_.sampleRate);
        for (int s = 0; s < kVoiceStrips; ++s)
            for (int k = 0; k < kMaxSends; ++k) {
                auto& left = voiceSendHold_[idx(s)][idx(k)];
                // 「1 つ」の間は右の声は送られない。増やし続けると、右をミュートしたまま戻したセンドが配信へ戻らなくなった（0.31・B3）
                left = (s == 0 || split_) && params.sendAmount[idx(s)][idx(k)].load(std::memory_order_relaxed) > 0.0f ? hold : std::max(0, left - n);
            }
        for (int from = 0; from < kMaxSends; ++from)
            for (int k = 0; k < kMaxSends; ++k) {
                auto& left = inputSendHold_[idx(from)][idx(k)];
                left = kindNow_[idx(from)] == SlotInput && params.inputSendAmount[idx(from)][idx(k)].load(std::memory_order_relaxed) > 0.0f ? hold : std::max(0, left - n);
            }
    }

    // ミュートした声か入力の列が入っているセンドか。other は配信以外の側（仕様書 2.115）
    bool returnBlocked(int send, bool other = false) const
    {
        const auto& mutes = other ? params.voiceMutesOther : params.voiceMutes;
        const auto& ramps = other ? gVoiceMuteOther_ : gVoiceMute_;
        const int strips = split_ ? 2 : 1;
        for (int s = 0; s < strips; ++s) {
            // 「1 つ」へ戻す途中は、画面が解いた右のミュートではなく音のスレッドが持っている形を見る
            const bool muted = s == 1 && !params.voiceSplit.load(std::memory_order_relaxed) ? ramps[1].isSilent() : mutes[idx(s)].load(std::memory_order_relaxed);
            if (muted && (params.sendAmount[idx(s)][idx(send)].load(std::memory_order_relaxed) > 0.0f || voiceSendHold_[idx(s)][idx(send)] > 0))
                return true;
        }
        // 右をミュートしたまま戻したら、そのセンドの余韻が消えるまで止めたままにする。解くと余韻が配信へ出た（0.31・B3）
        if (!split_ && (other ? rightMutedAtJoinOther_ : rightMutedAtJoin_) && voiceSendHold_[1][idx(send)] > 0)
            return true;
        for (int from = 0; from < kMaxSends; ++from)
            if (kindNow_[idx(from)] == SlotInput && params.sendMutes[idx(from)].load(std::memory_order_relaxed) && (params.inputSendAmount[idx(from)][idx(send)].load(std::memory_order_relaxed) > 0.0f || inputSendHold_[idx(from)][idx(send)] > 0))
                return true;
        return false;
    }

    static void addStereo(const StereoBuffer& from, StereoBuffer& to, int n)
    {
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < n; ++k)
                to.data()[c][k] += from.data()[c][k];
    }

    // ジュークボックスの音は別の経路を通る。VST のないセンドは処理を飛ばす。どちらも列の絞りを通らない
    bool slotIsIdle(int i)
    {
        const int kind = kindNow_[idx(i)];
        if (kind == SlotJukebox)
            return true;
        return kind == SlotSend && sendIsIdle(i, column(sendColumn(i)).chain.load(std::memory_order_acquire));
    }

    // 計算を飛ばしてよいセンドか。並びを入れ替えている途中は、列の絞りを進めるために回す
    bool sendIsIdle(int i, const AudioChain* chain) const
    {
        if (!gActive_[idx(i)].isSilent())
            return false;
        if (chain == nullptr)
            return true;
        return chain->isEmpty() && column(sendColumn(i)).state == ColumnState::Normal;
    }

    // 受け取り先の番号を替える。Windows の入力デバイスかどうかも同じときに読む（仕様書 2.142）。
    // 画面は種類を書いてから番号を進めるので、番号を読んだ後に読めば新しい番号の種類になる
    void takeSource(int i, int serial)
    {
        slotSerialNow_[idx(i)] = serial;
        windowsNow_[idx(i)] = params.slotWindows[idx(i)].load(std::memory_order_acquire);
    }

    // 列の種類が変わるときは、絞ってから切り替えて立ち上げる（仕様書 5.10）
    void updateSlotKinds(int n)
    {
        bool moved = false;
        for (int i = 0; i < kMaxSends; ++i) {
            const int wanted = params.slotKind[idx(i)].load(std::memory_order_relaxed);
            auto& fade = gSlotFade_[idx(i)];
            auto& fadeOut = gSlotFadeOut_[idx(i)];
            auto& source = gSlotSource_[idx(i)];
            const int wantedSerial = params.slotSourceSerial[idx(i)].load(std::memory_order_acquire);
            if (wanted == kindNow_[idx(i)]) {
                if (wanted != SlotInput) {
                    // 音を通していないので、受け取り先はすぐ替えてよい
                    takeSource(i, wantedSerial);
                } else if (wantedSerial != slotSerialNow_[idx(i)]) {
                    // 入力の列の受け取り先を替える。列の入口で絞ってから替えて立ち上げる。先に替えると前の音が段差で切れた。
                    // 入口で絞るので、VST・遅延線・リバーブ・センドのどこにも段差が入らない（0.31・D12）
                    source.setTarget(0.0f);
                    if (source.isSilent()) {
                        takeSource(i, wantedSerial);
                        // このブロックには前の音が入っている。次のブロックから新しい音で立ち上げる
                        slotIn_[idx(i)].clear(n);
                    }
                    continue;
                }
                source.setTarget(1.0f);
                fade.setTarget(1.0f);
                fadeOut.setTarget(1.0f);
                returnDrained_[idx(i)] = 0;
                continue;
            }
            fade.setTarget(0.0f);
            fadeOut.setTarget(0.0f);
            source.setTarget(0.0f);   // センドへの送りも一緒に絞る
            // 今は音を通していない列には絞る音がない。絞りは進まないので、待たずに切り替える
            if (slotIsIdle(i))
                fade.reset(0.0f);
            // センドの戻りは、揃えるための遅延線（仕様書 2.81）に残った音を出しきってから替える。
            // 絞りは遅延線の前なので、すぐ替えると残りの戻りが波の途中で切れて段差になった（検査・2026-11-12）
            if (fade.isSilent() && kindNow_[idx(i)] == SlotSend && returnDrained_[idx(i)] < padReturn_[idx(i)].longest()) {
                returnDrained_[idx(i)] += n;
                continue;
            }
            if (fade.isSilent()) {
                returnDrained_[idx(i)] = 0;
                // 次にセンドとして使うときに古い戻りを鳴らさない（センドでない間は遅延線を回さない）
                if (kindNow_[idx(i)] == SlotSend) {
                    padReturn_[idx(i)].clear();
                    padReturnOther_[idx(i)].clear();
                }
                // 遅延線に残った音を、次にこの置き場を使う列へ持ち越さない
                if (kindNow_[idx(i)] == SlotInput || kindNow_[idx(i)] == SlotApp) {
                    padSlot_[idx(i)].clear();
                    delaySlot_[idx(i)].clear();
                }
                const int was = kindNow_[idx(i)];
                kindNow_[idx(i)] = wanted;
                takeSource(i, wantedSerial);
                // 入力の列とアプリの列の間で替わったブロックの入口には、コールバックが前の種類の音を入れている（slotFeed）。
                // 捨てて、次のブロックから新しい音で立ち上げる。前は前の種類の音が新しい列へ 1 ブロック入った（v1.00 の検査 2026-11-19）。
                // アプリの列に入るブロックはいつも捨てる。空いた置き場では、コールバックが「埋めない」と決めた後に画面が種類を書くと、
                // 入口に前に使っていた列の古い音が残っていて、アプリの列には入口の絞り（gSlotSource_）がないので配信へ出た（同じ日の 2 回目）
                const bool discardEntry = ((was == SlotInput || was == SlotApp) && (wanted == SlotInput || wanted == SlotApp)) || wanted == SlotApp;
                if (discardEntry)
                    slotIn_[idx(i)].clear(n);
                // 足した瞬間から声と揃う位置に置く。クロスフェードで移ると W の分だけ早く音が漏れた（W 50 ms で −8.5 dB。0.31 の検査）
                if (alignsWithVoice(i)) {
                    padSlot_[idx(i)].setDelayNow(std::max(voiceLatency() - slotStripLatency(i), 0));
                    // 声と同じ w ＋ S（仕様書 2.81）。S を足していなかったので、足した直後の 20 ms ほど S の分だけ早く漏れた（検査・2026-11-12）
                    delaySlot_[idx(i)].setDelayNow(voiceW(computeA()) + sendAlignLatency() + slotOffset(i));   // ずれ（仕様書 2.142）
                }
                // アプリの列は足した瞬間から PC の音と揃う位置に置く（仕様書 2.114）
                if (wanted == SlotApp)
                    padSlot_[idx(i)].setDelayNow(std::max(appA(i) + voiceW(computeA()), 0));
                source.reset(0.0f);   // 次のブロックから立ち上げる
                fade.setTarget(1.0f);
                fadeOut.reset(0.0f);
                fadeOut.setTarget(1.0f);
                if (discardEntry) {
                    // 入口を捨てたブロックでは立ち上げない。立ち上げを始めると、次のブロックの音が絞りの途中の大きさから入って段差になった
                    fade.reset(0.0f);
                    fadeOut.reset(0.0f);
                }
                moved = true;
            }
        }
        if (moved) {
            appliedA_ = computeA();
            pendingA_ = appliedA_;
            pendingFor_ = 0.0;
            applyDelays(appliedA_, false);
        }
    }

    void readParams()
    {
        for (int s = 0; s < kVoiceStrips; ++s) {
            gVoice_[idx(s)].setTarget(params.voiceFaders[idx(s)].load(std::memory_order_relaxed));
            // 「1 つ」へ戻す間は右のミュートを解かない。画面がすぐ解くので、右の声が絞り切るまでの 10 ms が配信へ漏れた（0.30 の検査 D9）
            const bool muted = params.voiceMutes[idx(s)].load(std::memory_order_relaxed);
            const bool mutedOther = params.voiceMutesOther[idx(s)].load(std::memory_order_relaxed);
            if (!(s == 1 && split_ && !params.voiceSplit.load(std::memory_order_relaxed))) {
                gVoiceMute_[idx(s)].setTarget(muted ? 0.0f : 1.0f);
                gVoiceMuteOther_[idx(s)].setTarget(mutedOther ? 0.0f : 1.0f);   // 仕様書 2.115
            }
            const float p = params.pan[idx(s)].load(std::memory_order_relaxed);
            gPanL_[idx(s)].setTarget(panLeft(p));
            gPanR_[idx(s)].setTarget(panRight(p));
            for (int i = 0; i < kMaxSends; ++i)
                gSendAmount_[idx(s)][idx(i)].setTarget(params.sendAmount[idx(s)][idx(i)].load(std::memory_order_relaxed));
        }
        for (int i = 0; i < kMaxSends; ++i) {
            gReturn_[idx(i)].setTarget(params.sendReturn[idx(i)].load(std::memory_order_relaxed));
            gGate_[idx(i)].setTarget(returnBlocked(i) ? 0.0f : 1.0f);
            gGateOther_[idx(i)].setTarget(returnBlocked(i, true) ? 0.0f : 1.0f);
            gSendMute_[idx(i)].setTarget(params.sendMutes[idx(i)].load(std::memory_order_relaxed) ? 0.0f : 1.0f);
            for (int k = 0; k < kMaxSends; ++k)
                gInputSend_[idx(i)][idx(k)].setTarget(params.inputSendAmount[idx(i)][idx(k)].load(std::memory_order_relaxed));
            const int dest = params.slotDest[idx(i)].load(std::memory_order_relaxed);
            gPadToMaster_[idx(i)].setTarget(dest == kDestStream ? 1.0f : 0.0f);
            gPadToDevice_[idx(i)].setTarget(dest == kDestDevice ? 1.0f : 0.0f);
        }
        gBgm_.setTarget(params.bgmGain.load(std::memory_order_relaxed));
        gBgmMute_.setTarget(params.bgmMute.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
        const int bgmDest = params.bgmDest.load(std::memory_order_relaxed);
        gBgmToMaster_.setTarget(bgmDest == kDestStream ? 1.0f : 0.0f);
        gBgmToDevice_.setTarget(bgmDest == kDestDevice ? 1.0f : 0.0f);
        bgmEq_.setOn(params.bgmEqOn.load(std::memory_order_relaxed));
        for (int i = 0; i < kMaxSends; ++i)
            padEq_[idx(i)].setOn(params.slotEqOn[idx(i)].load(std::memory_order_relaxed));
        gOke_.setTarget(params.okeFader.load(std::memory_order_relaxed));
        gMaster_.setTarget(params.masterFader.load(std::memory_order_relaxed));
        gPhones_.setTarget(params.headphones.load(std::memory_order_relaxed));
        gBreakPhones_.setTarget(params.onBreak.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
        gOkeMute_.setTarget(params.okeMute.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
        gMasterMute_.setTarget(params.masterMute.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
        for (int i = 0; i < kMonitorPointCount; ++i)
            gMonitor_[idx(i)].setTarget(monitorTarget(i));
        eq_.setOn(params.eqOn.load(std::memory_order_relaxed));
    }

    // 自動モード（仕様書 5.7）。押した瞬間にだけ動く。間で ▶ ⏸ ■ を押せばそのとおりになる。
    // ここは音のスレッドなので、VST の読み込みで画面が固まっていても遅れない
    void updateBgmTransport()
    {
        // 休憩（仕様書 2.46）は全部をミュートするので、休憩が変える PC の音のミュートでは流しも止めもしない。
        // 画面は休憩に入るときはミュートより先に、戻るときはミュートを戻した後に onBreak を変える。
        // 休憩が終わった最初のブロックも見送る。休憩の間は覚えている値を変えないので、戻った後は「休憩の前」と比べる。
        // 休憩の間に自動を入れたら、戻ったときにふだんどおり効く（0.30 の検査）
        // ミュートを先に読む。休憩に入るミュートが見えていれば、その前に書いた onBreak も必ず見える
        const bool mute = params.okeMute.load();
        const bool breakNow = params.onBreak.load();
        const bool automatic = params.bgmAuto.load(std::memory_order_relaxed);
        if (breakNow || lastBreak_) {
            lastBreak_ = breakNow;
            return;
        }
        if (automatic) {
            if (mute && (!lastOkeMute_ || !lastBgmAuto_)) {
                if (bgm_.hasAudio.load(std::memory_order_relaxed))
                    params.bgmTransport.store(BgmPlayer::Playing, std::memory_order_relaxed);
            } else if (!mute && lastOkeMute_ && params.bgmTransport.load(std::memory_order_relaxed) == BgmPlayer::Playing) {
                params.bgmTransport.store(BgmPlayer::Paused, std::memory_order_relaxed);
            }
        }
        lastOkeMute_ = mute;
        lastBgmAuto_ = automatic;
    }

    bool audible(MonitorPoint p) const
    {
        const auto i = static_cast<size_t>(p);
        return params.monitorOn[i].load(std::memory_order_relaxed) && params.monitorGain[i].load(std::memory_order_relaxed) > 0.0f;
    }

    int columnLatency(Column col) const { return column(col).usedLatency; }

    // 入力の列（ASIO の入力）は声と同じ扱い（仕様書 5.10・2.80）
    bool alignsWithVoice(int slot) const
    {
        return kindNow_[idx(slot)] == SlotInput;
    }

    // 左右の VST の遅延が違うときは、大きい方に揃える（仕様書 5.5）。ASIO の入力の列も同じ
    int voiceLatency() const
    {
        const int left = voiceStripLatency(0);
        int v = split_ ? std::max(left, voiceStripLatency(1)) : left;
        for (int i = 0; i < kMaxSends; ++i)
            if (alignsWithVoice(i))
                v = std::max(v, slotStripLatency(i));
        return v;
    }

    // センドの VST の遅延の一番大きいもの（仕様書 2.81）。声の側をこれだけ遅らせて、戻りと揃える。VST のないセンドは 0
    int sendAlignLatency() const
    {
        int most = 0;
        for (int i = 0; i < kMaxSends; ++i)
            if (kindNow_[idx(i)] == SlotSend)
                most = std::max(most, columnLatency(sendColumn(i)));
        return most;
    }

    // 6.2 の V'。声と ASIO の入力の列の遅延に、センドに揃える分を足す（仕様書 2.81）
    int alignedVoiceLatency() const { return voiceLatency() + sendAlignLatency(); }

    // 配信に流す BGM と効果音に足す遅延 B（仕様書 2.82）。ヘッドホンで聞いてから声として配信に届くまで。
    // B ＝ Li ＋ Lo ＋ K ＋ N ＋ V' ＋ W。ヘッドホンへ出していない（「なし」・WASAPI）ときは聞いた位置がないので Lo と出力の側の K を 0 とみなす
    int playsDelay(int w) const
    {
        const int k = params.measuredK.load(std::memory_order_relaxed);
        const int kIn = kInputSide();
        const int heard = params.phonesHeard.load(std::memory_order_relaxed) ? outputLatencyNow() + (k - kIn) : 0;
        return std::max(0, inputLatencyNow() + kIn + heard + params.pcTrim.load(std::memory_order_relaxed) + alignedVoiceLatency() + w);
    }

    // アプリの列（仕様書 2.114）の揃える量。6.7 の「直接」の式を、この列の受け口と VST・内蔵リミッターの遅れで計算する
    int appA(int i) const
    {
        const int e = columnLatency(sendColumn(i)) + stripLimiterLatency(stripFxOfSlot(i));
        const int external = externalAppBufferSamples_[idx(i)];
        const int buffered = external >= 0 ? external : appIn_[idx(i)]->bufferedOutputSamples();
        return params.appDirectLatency.load(std::memory_order_relaxed) + params.pcTrim.load(std::memory_order_relaxed) + inputLatencyNow() + kInputSide() + alignedVoiceLatency() - e -
               buffered - params.appDrift[idx(i)].load(std::memory_order_relaxed);
    }

    // 別の入力を声の位置からずらす量（仕様書 2.142）。ずれ調整と、Windows の入力デバイスなら「声が届くまで（Li ＋ K/2）」と
    // 「Windows の時刻から本体が読むまで（Bp）」の差。機材の中の遅れは 0 とみなす。ASIO の入力でずれ調整が 0 なら 0（前と同じ音）
    int slotOffset(int i) const
    {
        int offset = params.slotTrim[idx(i)].load(std::memory_order_relaxed);
        if (windowsNow_[idx(i)])
            offset += inputLatencyNow() + kInputSide() - winIn_[idx(i)]->bufferedOutputSamples();
        return offset;
    }

    // 声の側に足す W。PC の音の A・アプリの列の A・別の入力のずれの一番小さいものが 0 を下回った分（どれもなければ今までどおり −A）。
    // 別の入力は声の位置を 0 とした量なので、ずらしていなければ一番小さいものは変わらない（仕様書 2.142）
    int voiceW(int a) const
    {
        int lowest = a;
        for (int i = 0; i < kMaxSends; ++i) {
            if (kindNow_[idx(i)] == SlotApp)
                lowest = std::min(lowest, appA(i));
            else if (kindNow_[idx(i)] == SlotInput)
                lowest = std::min(lowest, slotOffset(i));
        }
        return std::max(-lowest, 0);
    }

public:
    // PC の音を Unleashing のモニター（ヘッドホン）で聞いているか（仕様書 2.129）。
    // PC の音（そのまま・VST・EQ 後）か配信の音のボタンが聞こえていて、ヘッドホンの出力があるとき
    bool pcHeardThroughMonitor() const
    {
        return params.phonesHeard.load(std::memory_order_relaxed) && (audible(OkePre) || audible(OkePost) || audible(MasterOut));
    }
    // 6.7 の式で揃えるか。デスクトップ音声を直接のときと、「別の再生先から取る」で PC の音をモニターで聞いていないとき。
    // 後者は受け取った再生先から直接聞いているとみなす。前は 6.2 の式のままで、−55 ms ずれた報告があった（仕様書 2.129）
    bool pcHeardDirect() const { return params.okeDirect.load(std::memory_order_relaxed) || !pcHeardThroughMonitor(); }

private:
    // 6.2 の式。デスクトップ音声を直接流すときと、PC の音を Windows から直接聞いているときは 6.7 の式（仕様書 2.129）
    int computeA() const
    {
        const int e = columnLatency(Column::Oke);
        const int v = alignedVoiceLatency();   // センドに揃える分も足す（仕様書 2.81）
        const int k = params.measuredK.load(std::memory_order_relaxed);
        const int kInput = kInputSide();
        const int n = params.pcTrim.load(std::memory_order_relaxed);
        if (pcHeardDirect())
            return params.directLatency.load(std::memory_order_relaxed) + n + inputLatencyNow() + kInput + v - e - pcInput_.bufferedOutputSamples() - params.pcAppsDrift.load(std::memory_order_relaxed);
        const int t = audible(OkePre) ? 0 : e;
        return t + inputLatencyNow() + outputLatencyNow() + k + n + v - e;
    }

    // その列が無音で、遅延線の音も出きった間（Waiting）だけ一度に変える。鳴っている列はクロスフェードで移る。
    // 列を絞るのは遅延線の前なので、絞り終えた直後の遅延線にはまだ音が残っている。そこで一度に変えるとプチッと鳴った（2026-11-08 の検査 1-3）
    void applyDelays(int a, bool allNow)
    {
        appliedKey_ = delayKey();
        bool overLimit = false;
        const auto set = [&](StereoDelay& delay, int value, bool now) {
            overLimit = overLimit || value > delay.maxDelay();
            if (now) {
                // 長くするときは、遅延線の奥に残っている絞る前の音まで読んでしまう。空にしてから変える
                if (value > delay.delay())
                    delay.clear();
                delay.setDelayNow(value);
            } else {
                delay.setDelay(value);
            }
        };
        const auto silent = [&](Column col) { return allNow || column(col).state == ColumnState::Waiting; };
        // 絞っている途中か、遅延線に残った音が出きるのを待っている列には触らない。絞る前の音が戻ったり、クロスフェードが途中で切れて段差になった（最大 50 %。0.31 の検査）。
        // 待ち終わったところで必ずもう一度ここへ来る
        const auto closing = [&](Column col) { return !allNow && (column(col).state == ColumnState::FadingOut || column(col).state == ColumnState::Draining); };
        // 内蔵リバーブの残響は列を絞っても鳴っているので、残響を通す遅延線は一度に変えない。段差が出た（0.30 の検査 D7）。
        // 2.143 から OFF の後も余韻は消えるまで鳴るので、ボタンではなく残響が動いているかで見る。前はボタンを見ていて、
        // OFF の後の余韻が鳴っている間に VST を抜き差しすると余韻が段差で飛んだ（4 kHz より上が声から −13 dB。2026-11-21 の検査）
        const auto tailFree = [&](int fx) { return allNow || !(*reverbs_)[idx(fx)].running(); };
        const int w = voiceW(a);   // アプリの列がなければ max(−a, 0)（仕様書 2.114）
        const int v = voiceLatency();
        const int sAlign = sendAlignLatency();   // 声の側に足す（仕様書 2.81）
        if (!closing(Column::Oke))
            set(delayOke_, std::max(a + w, 0), silent(Column::Oke));
        // 声はストリップのリミッターの分だけ遅れる。センドの取り出しはその前なので、戻りが 0.5 ms 早かった（0.31・C16）
        sendLead_ = std::max(stripLimiterLatency(stripFxOfVoice(0)), split_ ? stripLimiterLatency(stripFxOfVoice(1)) : 0);
        set(delayWet_, w + sendLead_, allNow);
        set(delayWetOther_, w + sendLead_, allNow);   // 配信以外の側も同じだけ（仕様書 2.115）
        // 回っていない遅延線は一度に変える。クロスフェードを始めたまま残すと、動き出したときに素の音が漏れた（1 つ→左右別で −15 dB。0.31 の検査）
        for (int s = 0; s < kVoiceStrips; ++s) {
            const Column col = voiceColumn(s);
            const bool stopped = s == 1 && !split_;
            if (!stopped && closing(col))
                continue;
            set(padVoice_[idx(s)], std::max(v - voiceStripLatency(s), 0), stopped || silent(col));
            set(delayVoice_[idx(s)], w + sAlign, stopped || (silent(col) && tailFree(stripFxOfVoice(s))));
            set(delayVoiceOther_[idx(s)], w + sAlign, stopped || (silent(col) && tailFree(stripFxOfVoice(s))));
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const Column col = sendColumn(i);
            if (kindNow_[idx(i)] == SlotApp) {
                // アプリの列（仕様書 2.114）。PC の音と同じく、揃える遅れ 1 本で声と揃える
                if (!closing(col)) {
                    set(padSlot_[idx(i)], std::max(appA(i) + w, 0), silent(col));
                    set(delaySlot_[idx(i)], 0, true);
                }
                continue;
            }
            const bool aligned = alignsWithVoice(i);
            if (aligned && closing(col))
                continue;
            set(padSlot_[idx(i)], aligned ? std::max(v - slotStripLatency(i), 0) : 0, !aligned || silent(col));
            // ずれ（仕様書 2.142）は W の後に足す。− のずれは W がその分だけ大きいので、足しても 0 を下回らない
            set(delaySlot_[idx(i)], aligned ? w + sAlign + slotOffset(i) : 0, silent(col));   // 別の入力に残響はない（仕様書 2.142）
        }
        // センドの戻りは一番遅いセンドとの差だけ遅らせる（仕様書 2.81）。センドの列が無音の間は一度に変える
        for (int i = 0; i < kMaxSends; ++i) {
            const bool isSend = kindNow_[idx(i)] == SlotSend;
            if (isSend && closing(sendColumn(i)))
                continue;
            set(padReturn_[idx(i)], isSend ? std::max(sAlign - columnLatency(sendColumn(i)), 0) : 0, !isSend || silent(sendColumn(i)));
            set(padReturnOther_[idx(i)], isSend ? std::max(sAlign - columnLatency(sendColumn(i)), 0) : 0, !isSend || silent(sendColumn(i)));
        }
        // 配信に流す BGM と効果音（仕様書 2.82）
        set(delayPlays_, playsDelay(w), allNow);
        delayOverLimit_.store(overLimit, std::memory_order_relaxed);
        publishLatency();
    }

    // 絞り終えた列の遅延線に残っている音が出きるまでのサンプル数
    int drainSamples(Column col) const
    {
        const auto strip = [&](int s) { return padVoice_[idx(s)].longest() + delayVoice_[idx(s)].longest() + stripLimiterLatency(stripFxOfVoice(s)); };
        switch (col) {
        case Column::Voice:
            return split_ ? std::max(strip(0), strip(1)) : strip(0);
        case Column::VoiceRight:
            return strip(1);
        case Column::Oke:
            return delayOke_.longest();
        case Column::Master:
            return 0;
        default: {
            // センドの列の番号は飛んでいる（Aux が 0 本目、Send2 から 2 本目）
            const int slot = col == Column::Aux ? 0 : static_cast<int>(col) - static_cast<int>(Column::Send2) + 1;
            if (slot < 0 || slot >= kMaxSends)
                return 0;
            // センドの戻りは揃えるための遅延線（2.81）を出しきるまで待つ。待たずに VST を替えると残りの音が飛んだ（検査）
            if (kindNow_[idx(slot)] == SlotSend)
                return padReturn_[idx(slot)].longest();
            if (kindNow_[idx(slot)] == SlotApp)
                return padSlot_[idx(slot)].longest() + stripLimiterLatency(stripFxOfSlot(slot));
            if (kindNow_[idx(slot)] != SlotInput)
                return 0;
            return padSlot_[idx(slot)].longest() + delaySlot_[idx(slot)].longest() + stripLimiterLatency(stripFxOfSlot(slot));
        }
        }
    }

    // 列どうしの差に関わる値をまとめた印。A が同じでも、列の内蔵リミッターで差が変わることがある（仕様書 5.12）
    // 変わったかを比べるだけの値。31 を何度も掛けて溢れるので、符号なしで回す（符号付きの溢れは未定義。v1.00 の検査 2 回目。値は前と同じ）
    uint64_t delayKey()
    {
        uint64_t key = static_cast<uint64_t>(static_cast<long long>(voiceLatency()));
        for (int s = 0; s < kVoiceStrips; ++s)
            key = key * 31 + static_cast<uint64_t>(static_cast<long long>(voiceStripLatency(s)));
        for (int i = 0; i < kMaxSends; ++i)
            key = key * 31 + static_cast<uint64_t>(static_cast<long long>(alignsWithVoice(i) ? slotStripLatency(i) + 1 : 0));
        // センドの戻りの揃え（仕様書 2.81）と、BGM と効果音を聞く位置（2.82）
        for (int i = 0; i < kMaxSends; ++i)
            key = key * 31 + static_cast<uint64_t>(static_cast<long long>(kindNow_[idx(i)] == SlotSend ? columnLatency(sendColumn(i)) + 1 : 0));
        key = key * 31 + (params.phonesHeard.load(std::memory_order_relaxed) ? 1u : 0u);
        // アプリの列の揃える量（仕様書 2.114）。アプリの列がなければ何も足さない（前と同じ値）
        for (int i = 0; i < kMaxSends; ++i)
            if (kindNow_[idx(i)] == SlotApp)
                key = key * 31 + static_cast<uint64_t>(static_cast<long long>(appA(i)) + (1LL << 40));
        // 別の入力のずれ（仕様書 2.142）。Windows の入力デバイスでもずれ調整もなければ何も足さない（前と同じ値）
        for (int i = 0; i < kMaxSends; ++i)
            if (kindNow_[idx(i)] == SlotInput && (windowsNow_[idx(i)] || params.slotTrim[idx(i)].load(std::memory_order_relaxed) != 0))
                key = key * 31 + static_cast<uint64_t>(static_cast<long long>(slotOffset(i)) + (1LL << 41));
        return key;
    }

    void updateDelays(double blockSeconds)
    {
        const int a = computeA();
        const uint64_t key = delayKey();
        if (a == appliedA_ && key == appliedKey_) {
            pendingA_ = a;
            pendingKey_ = key;
            pendingFor_ = 0.0;
            return;
        }
        if (a != pendingA_ || key != pendingKey_) {
            pendingA_ = a;
            pendingKey_ = key;
            pendingFor_ = 0.0;
        }
        pendingFor_ += blockSeconds;
        // 短い間に続けて変わったら、最後の値だけを使う
        if (pendingFor_ >= kDebounceSeconds) {
            appliedA_ = a;
            pendingFor_ = 0.0;
            applyDelays(a, false);
        }
    }

    // VST の並びの入れ替えと、VST 自身の遅延の変化を進める
    void updateColumns(double blockSeconds, int n)
    {
        bool latencyMoved = false;
        for (size_t ci = 0; ci < columns_.size(); ++ci) {
            auto& c = columns_[ci];
            AudioChain* chain = c.chain.load(std::memory_order_acquire);
            const int reported = chain ? chain->latencySamples() : 0;
            const bool isVoice = &c == &column(Column::Voice);
            switch (c.state) {
            case ColumnState::Normal:
                if (c.swapRequested.load(std::memory_order_acquire)) {
                    c.swapPending = true;
                    startFadeOut(c);
                } else if (isVoice && params.voiceSplit.load(std::memory_order_relaxed) != split_) {
                    // 「1 つ」と「左右別」は、声を絞ってから切り替える。「1 つ」へ戻すときは右の声も一緒に絞る
                    c.swapPending = false;
                    startFadeOut(c);
                    splitFading_ = true;
                    if (split_)
                        gRightOut_.setTarget(0.0f);
                } else if (reported != c.usedLatency) {
                    // VST 自身の遅延の変化は、落ち着いてから処理する
                    c.latencyChangedFor += blockSeconds;
                    if (c.latencyChangedFor >= kDebounceSeconds) {
                        c.swapPending = false;
                        startFadeOut(c);
                    }
                } else {
                    c.latencyChangedFor = 0.0;
                }
                break;
            case ColumnState::FadingOut:
                if (c.remain <= 0) {
                    // 遅延線に残った音が出きるのを待つ
                    c.state = ColumnState::Draining;
                    c.remain = drainSamples(static_cast<Column>(ci));
                }
                break;
            case ColumnState::Draining:
                if (c.remain <= 0) {
                    if (c.swapPending) {
                        AudioChain* old = chain;
                        AudioChain* next = c.next.exchange(nullptr, std::memory_order_acq_rel);
                        c.chain.store(next, std::memory_order_release);
                        c.retired.store(old, std::memory_order_release);
                        c.swapRequested.store(false, std::memory_order_release);
                        chain = next;
                    }
                    // 右の声を絞り始めたときだけ切り替える。VST の差し替えの途中に来た切り替えは、終わってからもう一度絞って行う
                    if (isVoice && splitFading_) {
                        splitFading_ = false;
                        applySplit(n);
                    }
                    c.usedLatency = chain ? chain->latencySamples() : 0;
                    latencyMoved = true;
                    c.state = ColumnState::Waiting;
                    // VST が報告する遅延がおかしくても、列が長く無音のままにならないようにする
                    c.remain = std::min(c.usedLatency, static_cast<int>(cfg_.sampleRate * kMaxWaitSeconds)) + n;
                }
                break;
            case ColumnState::Waiting:
                // 左右別から 1 つへ戻す途中の右の列は開かない。開くと空になった並びから素の右の声がセンドへ入った（0.31 の検査）
                if (&c == &column(Column::VoiceRight) && split_ && !params.voiceSplit.load(std::memory_order_relaxed))
                    break;
                // 遅延線のクロスフェードとセンドの絞りが終わるまで待つ。重なると短く鳴った（0.31・B12・C17）。回らない線で止まらないように上限を付ける
                if (c.remain <= 0 && (columnReadyToOpen(static_cast<int>(ci)) || c.remain < -static_cast<int>(cfg_.sampleRate * 0.1))) {
                    c.fade.setRampMs(cfg_.sampleRate, kColumnFadeInMs);
                    c.fade.setTarget(1.0f);
                    c.state = ColumnState::FadingIn;
                    c.remain = static_cast<int>(cfg_.sampleRate * kColumnFadeInMs / 1000.0);
                }
                break;
            case ColumnState::FadingIn:
                if (c.remain <= 0) {
                    c.state = ColumnState::Normal;
                    c.busy.store(false, std::memory_order_release);
                }
                break;
            }
            if (c.state != ColumnState::Normal)
                c.remain -= n;
        }
        if (latencyMoved) {
            // 列が無音の間に、遅延線の値を変える
            appliedA_ = computeA();
            pendingA_ = appliedA_;
            pendingFor_ = 0.0;
            applyDelays(appliedA_, false);
        }
    }

    static constexpr double kMaxWaitSeconds = 2.0;

    bool columnReadyToOpen(int ci) const
    {
        const auto col = static_cast<Column>(ci);
        switch (col) {
            case Column::Voice: return !delayVoice_[0].crossfading() && (!split_ || !delayVoice_[1].crossfading());
            case Column::VoiceRight: return !split_ || !delayVoice_[1].crossfading();   // 「1 つ」の間は回っていない
            case Column::Oke:
            case Column::Master: return true;
            default: break;
        }
        // センドの列の番号は飛んでいる（Aux が 0 本目、Send2 から 2 本目）
        const int slot = col == Column::Aux ? 0 : ci - static_cast<int>(Column::Send2) + 1;
        if (slot < 0 || slot >= kMaxSends)
            return true;
        if (kindNow_[idx(slot)] == SlotInput)
            return !delaySlot_[idx(slot)].crossfading();
        // アプリの列はセンドの道を通らないので gActive_ が動かない。見ると最後の VST を外したときに上限の 0.1 秒まで開かなかった（v1.00 の検査 2026-11-19）
        if (kindNow_[idx(slot)] == SlotApp)
            return !padSlot_[idx(slot)].crossfading();
        // 動いている VST がなくなったセンドは、絞りが終わるまで開かない。開くと素の声が短く鳴った（0.31・C17）。
        // 前は VST の並びがあるかで見ていて、本体ではいつも並びがあるので効いていなかった
        AudioChain* chain = column(col).chain.load(std::memory_order_acquire);
        return (chain != nullptr && chain->hasActiveProcessing()) || gActive_[idx(slot)].isSilent();
    }

    // 声が絞られている間に呼ぶ
    void applySplit(int n)
    {
        const bool wanted = params.voiceSplit.load(std::memory_order_relaxed);
        if (wanted == split_) {
            // 絞っている途中で元へ戻した。右の声を戻す。戻さないと配信で無音のままになった（0.30 の検査 D3）
            gRightOut_.setTarget(1.0f);
            return;
        }
        split_ = wanted;
        delayVoice_[1].clear();   // 前に右の列で使っていた音を残さない
        delayVoiceOther_[1].clear();
        auto& right = column(Column::VoiceRight);
        padVoice_[1].clear();
        (*stripLimiters_)[idx(stripFxOfVoice(1))].clear();   // 先読みの分に前の声が残る（0.30 の検査 D10）
        (*stripsFx_)[idx(stripFxOfVoice(1))].forget();       // 前のコンプの記憶を残さない（0.31 の検査）
        rightMutedAtJoin_ = !split_ && gVoiceMute_[1].isSilent();
        rightMutedAtJoinOther_ = !split_ && gVoiceMuteOther_[1].isSilent();
        if (split_) {
            // 1 つの間は進めていないので、今のミュートに合わせ直す。立ち上げの間に短く漏れた（0.31）
            gVoiceMute_[1].reset(params.voiceMutes[1].load(std::memory_order_relaxed) ? 0.0f : 1.0f);
            gVoiceMuteOther_[1].reset(params.voiceMutesOther[1].load(std::memory_order_relaxed) ? 0.0f : 1.0f);
            // 右はここから鳴り始める。無音から立ち上げる
            right.fade.reset(0.0f);
            // 右の列がまだ入れ替えの途中なら、終わったところで開く。先に開くと素の声が流れた後に段差で替わった（0.31 の検査）
            // 動いているなら VST の中が空なので、遅れの分だけ待ってから開く。VST の入れ替えと同じ道で開く。
            // すぐ開くと VST の最初の音が開いた後に段差で出た（右の VST 30 ms で波の高さのまま）。開かないと右の声が配信から消えたままになった（0.31 の検査）
            if (right.state == ColumnState::Normal || right.state == ColumnState::FadingIn || right.state == ColumnState::Waiting) {
                right.state = ColumnState::Waiting;
                right.remain = std::min(right.usedLatency, static_cast<int>(cfg_.sampleRate * kMaxWaitSeconds)) + n;
                right.busy.store(true, std::memory_order_release);
            }
            // VST 前の声は列の絞りの前なので、ここで立ち上げて、左の声はパンの形へつなぐ（0.31・D11）
            gRightOut_.reset(0.0f);
            gRightOut_.setTarget(1.0f);
            gPanL_[0].reset(1.0f);
            gPanR_[0].reset(1.0f);
            // このブロックから gRightOut_ と一緒に動かす。次のブロックからだと右の耳で左右の足し算が最大 +6 dB になった（0.31 の検査）
            gPanL_[0].setTarget(panLeft(params.pan[0].load(std::memory_order_relaxed)));
            gPanR_[0].setTarget(panRight(params.pan[0].load(std::memory_order_relaxed)));
            gJoinL_.reset(1.0f);
            gJoinR_.reset(1.0f);
        } else {
            // 右の音をサイドチェインに残さない
            stripPre_[1].clear(cfg_.maxBlock);
            stripPost_[1].clear(cfg_.maxBlock);
            gJoinL_.reset(gPanL_[0].current());
            gJoinL_.setTarget(1.0f);
            gJoinR_.reset(gPanR_[0].current());
            gJoinR_.setTarget(1.0f);
        }
    }

    void startFadeOut(ColumnData& c)
    {
        c.busy.store(true, std::memory_order_release);
        c.fade.setRampMs(cfg_.sampleRate, kColumnFadeOutMs);
        c.fade.setTarget(0.0f);
        c.state = ColumnState::FadingOut;
        c.remain = static_cast<int>(cfg_.sampleRate * kColumnFadeOutMs / 1000.0);
        c.latencyChangedFor = 0.0;
    }

    // 列の内蔵フィルタ（仕様書 5.9）。VST の並びの間に挟めるように、決まった形で渡す
    class StripInsert final : public ChainInsert {
    public:
        StripInsert(MixerEngine& engine, int fxIndex) : engine_(engine), fx_(fxIndex) {}
        void run(float* const* stereo, int n) override { (*engine_.stripsFx_)[idx(fx_)].process(stereo, n, engine_.params.stripFx[idx(fx_)]); }

    private:
        MixerEngine& engine_;
        int fx_;
    };

    // 内蔵フィルタを VST の並びの中で掛けるか。並びがないか 0 本目なら外で、VST の前に掛ける
    bool filterInChain(Column col) const
    {
        const AudioChain* chain = column(col).chain.load(std::memory_order_acquire);
        return chain != nullptr && chain->insertAt() > 0;
    }

    void runColumn(Column col, StereoBuffer& buf, int n, ChainInsert* insert = nullptr)
    {
        auto& c = column(col);
        AudioChain* chain = c.chain.load(std::memory_order_acquire);
        if (chain) {
            if (insert != nullptr)
                chain->processWith(buf.data(), n, insert);
            else
                chain->process(buf.data(), n);
            if (!isFiniteBlock(buf.data(), n)) {
                // 壊れた音を外へ出さない（VST ごとの隔離は段階 2）
                buf.clear(n);
                badBlockTotal_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        c.fade.apply(buf.data(), n);
    }

    void publishLatency()
    {
        const int e = columnLatency(Column::Oke);
        infoLi_.store(inputLatencyNow(), std::memory_order_relaxed);
        infoExtra_.store(inputExtra_, std::memory_order_relaxed);
        infoLo_.store(outputLatencyNow(), std::memory_order_relaxed);
        infoK_.store(params.measuredK.load(std::memory_order_relaxed), std::memory_order_relaxed);
        infoV_.store(voiceLatency(), std::memory_order_relaxed);
        infoE_.store(e, std::memory_order_relaxed);
        infoM_.store(columnLatency(Column::Master), std::memory_order_relaxed);
        infoT_.store(audible(OkePre) ? 0 : e, std::memory_order_relaxed);
        infoD_.store(delayOke_.delay(), std::memory_order_relaxed);
        infoW_.store(delayWet_.delay() - sendLead_, std::memory_order_relaxed);
        infoBp_.store(pcInput_.bufferedOutputSamples(), std::memory_order_relaxed);
        infoS_.store(sendAlignLatency(), std::memory_order_relaxed);
        infoB_.store(delayPlays_.delay(), std::memory_order_relaxed);
    }

    // 6.4 の X。声がマイクに入った時刻を基準にする
    void publishX()
    {
        // K の半分はマイクの側の遅れ。A には入っているので映像の揃えにも入れる（0.31 の検査）
        const double samples = static_cast<double>(inputLatencyNow() + kInputSide() + alignedVoiceLatency() + delayWet_.delay() - sendLead_ + columnLatency(Column::Master) + limiter_.latencySamples()) + sender_.groupDelay();
        const double xMs = samples * 1000.0 / cfg_.sampleRate;
        // 機材の報告や測定の値によっては負になる。負を符号なしへ入れると上限まで飛んで音が映像より 0.9 秒も先に出た（0.31 の検査）
        const double applied = std::clamp(xMs, 0.0, kXCapMs);
        infoX_.store(applied, std::memory_order_relaxed);
        infoXOver_.store(xMs - applied, std::memory_order_relaxed);
        sender_.setXMicros(static_cast<uint32_t>(applied * 1000.0));
    }

    std::atomic<bool> delayOverLimit_{false};
    long long voiceQuietSamples_ = 0;
    std::atomic<double> voiceQuiet_{0.0};
    Config cfg_;
    std::array<ColumnData, kColumnCount> columns_;
    bool split_ = false;   // 今の「1 つ／左右別」。音のスレッドだけが変える
    static constexpr double kExtraSwitchMs = 10.0;
    StereoBuffer oke_, voiceMix_, wet_, master_, monitor_, startFadeBuf_, bgmBus_, extra_, extraVoice_, tapeBus_;
    StereoBuffer plays_;                               // 配信に流す BGM と効果音（仕様書 2.82）
    std::array<StereoDelay, kMaxSends> padReturn_;     // センドの戻りを一番遅いセンドに揃える（仕様書 2.81）
    StereoDelay delayPlays_;                           // 配信に流す BGM と効果音を声と揃える（仕様書 2.82）
    StereoBuffer checkVoiceBuf_, checkOtherBuf_;   // 音合わせ（仕様書 2.66）
    std::array<LoudnessMeter, kCheckPoints> check_{};
    std::array<std::atomic<float>, kCheckPoints> checkIntegrated_{};
    std::array<std::atomic<float>, kCheckPoints> checkShort_{};
    std::atomic<double> checkSeconds_{0.0};
    std::atomic<double> checkVoicedOut_{0.0};
    std::atomic<int> checkRunOut_{-1};
    double checkVoiced_ = 0.0;
    int checkSeen_ = -1;
    StereoBuffer voiceOnly_;   // 別の出力の「声だけ」（仕様書 2.71）。2.115 からは配信以外のミュートで絞った道
    // 配信以外の側（仕様書 2.115）。配信の側と同じ遅れの線をもう 1 組持つ（揃い方は配信の側と同じ）
    StereoBuffer otherStrip_, wetOther_;
    StereoDelay delayWetOther_;
    std::array<StereoDelay, kVoiceStrips> delayVoiceOther_;
    std::array<StereoDelay, kMaxSends> padReturnOther_;
    std::array<GainRamp, kVoiceStrips> gVoiceMuteOther_;
    std::array<GainRamp, kMaxSends> gGateOther_;
    bool rightMutedAtJoinOther_ = false;
    std::array<StereoBuffer, kVoiceStrips> strip_, stripPre_, stripPost_, panGain_;
    std::array<StereoBuffer, kMaxSends> sendBus_, slotIn_, deviceOut_;
    StereoBuffer bgmDevice_;
    // どちらも大きいので別に取る。試験でエンジンをスタックに置いても溢れないように
    std::unique_ptr<std::array<ChannelStrip, kStripFxCount>> stripsFx_ = std::make_unique<std::array<ChannelStrip, kStripFxCount>>();
    // 内蔵リバーブは声の列だけ（番号は stripFxOfVoice と同じ）。別の入力の分は 2.142 で使わなくなったので作らない（2026-11-21 の最適化）
    std::unique_ptr<std::array<VoiceReverb, kVoiceStrips>> reverbs_ = std::make_unique<std::array<VoiceReverb, kVoiceStrips>>();
    std::unique_ptr<std::array<StripLimiter, kStripFxCount>> stripLimiters_ = std::make_unique<std::array<StripLimiter, kStripFxCount>>();
    std::array<StereoBuffer, kVoiceStrips> reverbWet_;
    std::array<bool, kVoiceStrips> reverbOn_{};
    std::array<std::array<int, kMaxSends>, kVoiceStrips> voiceSendHold_{};
    std::array<std::array<int, kMaxSends>, kMaxSends> inputSendHold_{};
    std::array<PadPlayer, kMaxSends> pads_;
    std::array<int, kMaxSends> kindNow_{};
    std::array<StereoBuffer, kMonitorPointCount> taps_;
    StereoDelay delayOke_, delayWet_;
    std::array<StereoDelay, kVoiceStrips> delayVoice_;   // 全部の列に共通の W
    std::array<StereoDelay, kMaxSends> delaySlot_;
    std::array<StereoDelay, kVoiceStrips> padVoice_;     // 列どうしの VST の遅延の差。センドへ送る前に掛ける
    std::array<StereoDelay, kMaxSends> padSlot_;
    std::array<GainRamp, kMaxSends> gSlotSource_;   // 入力の列の入口の絞り。受け取り先を替えるときに使う
    std::array<int, kMaxSends> slotSerialNow_{};     // 音の処理が今使っている受け取り先の番号。絞り終えてから替える（0.31・D12）
    std::array<bool, kMaxSends> sendWasActive_{};
    std::array<int, kMaxSends> sendOpenWait_{};
    std::array<int, kMaxSends> returnDrained_{};   // 種類を替えるセンドの戻りの遅延線へ無音を通した数（仕様書 2.81）
    const float* splitRightIn_ = nullptr;
    int inputExtra_ = 0;
    GainRamp gJoinL_, gJoinR_;   // 「1 つ」へ戻した直後のヘッドホンの声（D11）
    GainRamp gRightOut_;   // 「1 つ」へ戻すときに右の声と残響を絞る
    BuiltInEq eq_;
    static constexpr double kMeasureCutMs = 10.0;
    static constexpr double kMeasureRestoreMs = 30.0;
    bool wasMeasuring_ = false;
    std::array<GainRamp, kVoiceStrips> gVoice_, gVoiceMute_, gPanL_, gPanR_;
    std::array<std::array<GainRamp, kMaxSends>, kVoiceStrips> gSendAmount_;
    std::array<GainRamp, kMaxSends> gReturn_, gActive_, gGate_, gSendMute_, gSlotFade_, gSlotFadeOut_, gPadToMaster_, gPadToDevice_;
    std::array<std::array<GainRamp, kMaxSends>, kMaxSends> gInputSend_;
    GainRamp gOke_, gMaster_, gPhones_, gBreakPhones_, gOkeMute_, gMasterMute_, gStart_, gMeasure_, gBgm_, gBgmMute_, gExtraMaster_, gExtraVoice_, gExtraOut_, gBgmToMaster_, gBgmToDevice_;
    int extraOpenWait_ = 0;
    BuiltInEq bgmEq_;
    std::array<BuiltInEq, kMaxSends> padEq_;
    std::array<GainRamp, kMonitorPointCount> gMonitor_;
    PcInput pcInput_;
    std::array<int, kMaxSends> externalAppBufferSamples_ = [] {
        std::array<int, kMaxSends> samples;
        samples.fill(-1);
        return samples;
    }();
    std::array<std::unique_ptr<PcInput>, kMaxSends> appIn_;   // アプリの列の受け口（仕様書 2.114）。大きいので外に置く
    // 別の入力の Windows の入力デバイスの受け口（仕様書 2.142）。アプリの列の受け口とは分ける。
    // 同じ置き場でアプリの列から別の入力へ替えると、絞っている間は両方の受け取りが動いているため
    std::array<std::unique_ptr<PcInput>, kMaxSends> winIn_;
    std::array<bool, kMaxSends> windowsNow_{};   // 音のスレッドの今の受け取り先が Windows の入力デバイスか。番号と一緒に替える
    std::array<bool, kMaxSends> windowsFed_{};   // このブロックで受け口を読めたか（音のスレッドだけ）
    std::array<GainRamp, kMaxSends> gWinGate_;   // 受け口の出口の絞り（10 ms・2026-11-21 の検査）
    ObsSender sender_;
    BgmPlayer bgm_{BgmPlayer::kFadeSeconds, BgmPlayer::kBgmCapacity};   // 5 秒のフェードの間も前の曲が足りる帯（仕様書 2.104）
    BgmPlayer tapePlay_{0.008};
    TapeRing tapeRing_;
    bool splitFading_ = false;   // 「1 つ」と「左右別」の切り替えのために声を絞っている
    bool rightMutedAtJoin_ = false;   // 右をミュートしたまま「1 つ」へ戻した
    int sendLead_ = 0;                // センドの戻りに足す遅れ
    GainRamp rightMonitorRamp_;       // ヘッドホンの残響に掛ける右の絞り（ブロックの頭の gRightOut_）
    MasterLimiter limiter_, extraLimiter_;
    std::unique_ptr<AutoGain> autoGain_ = std::make_unique<AutoGain>();   // 測る部品が大きい（約 14 KB）ので、ほかの大きな部品と同じく外に置く
    std::atomic<float> autoDb_{0.0f};
    std::atomic<bool> autoGuard_{false};
    std::atomic<float> autoIntegrated_{static_cast<float>(LoudnessMeter::kNoValue)};
    std::atomic<float> autoShort_{static_cast<float>(LoudnessMeter::kNoValue)};
    std::atomic<double> autoSeconds_{0.0};
    std::atomic<int> autoRunOut_{-1};
    LoudnessMeter loudness_;
    std::atomic<float> loudMomentary_{static_cast<float>(LoudnessMeter::kNoValue)};
    std::atomic<float> loudShort_{static_cast<float>(LoudnessMeter::kNoValue)};
    std::atomic<float> loudIntegrated_{static_cast<float>(LoudnessMeter::kNoValue)};
    std::atomic<double> loudSeconds_{0.0};
    bool lastOkeMute_ = false;
    bool lastBgmAuto_ = false;
    bool lastBreak_ = false;

    int appliedA_ = 0;
    int pendingA_ = 0;
    uint64_t appliedKey_ = 0;
    long long pendingKey_ = 0;
    bool extraThisBlock_ = false;
    double pendingFor_ = 0.0;

    std::atomic<int> infoLi_{0}, infoLo_{0}, infoK_{0}, infoV_{0}, infoE_{0}, infoM_{0}, infoT_{0}, infoD_{0}, infoW_{0}, infoBp_{0}, infoS_{0}, infoB_{0};
    std::atomic<int> infoExtra_{0};
    std::atomic<double> infoX_{0.0}, infoXOver_{0.0};
    std::atomic<long long> badBlockTotal_{0};
    std::atomic<uint64_t> blockCounter_{0};
};

} // namespace unleashing
