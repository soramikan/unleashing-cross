// 画面が見る本体の窓口。本物は AppCore、画面だけを確かめるときは DemoModel が受け持つ。
#pragma once

#include <JuceHeader.h>

#include <array>
#include <vector>

#include "../../core/MixerEngine.h"
#include "KeyChord.h"
#include "SkinFile.h"

namespace unleashing::ui {

struct SlotView {
    enum class State { Normal, Off, Failed, NotLoaded, Isolated, RateBlocked };

    juce::String name;
    juce::String message;   // 赤い行に出す言葉
    State state = State::Normal;
    bool mono = false;
    bool hasSide = false;   // サイドチェインの入力がある VST（仕様書 9.5）
    juce::String keyText;   // 選んでいる音の名前
    // VST の遅延は持たない。画面に出さないのに、変わると行を全部作り直していた（最終チェック 1 回目の F5）。遅延は詳しい情報に出す

    bool operator==(const SlotView& o) const
    {
        return name == o.name && message == o.message && state == o.state && mono == o.mono && hasSide == o.hasSide && keyText == o.keyText;
    }
    bool operator!=(const SlotView& o) const { return !(*this == o); }
};

struct MeterPeaks {
    std::array<float, kVoiceStrips> voiceIn{}, voice{}, voiceRight{};   // voice は左、voiceRight は右（仕様書 2.87）
    std::array<float, kMaxSends> sendL{}, sendR{}, slotIn{};
    float okeL = 0.0f, okeR = 0.0f, masterL = 0.0f, masterR = 0.0f, bgmL = 0.0f, bgmR = 0.0f;
};

struct TopInfo {
    juce::String driver;
    bool obsConnected = false;
    juce::String problem;   // 上の帯に出す理由（仕様書 10.6）
    juce::String notice;    // 上の帯に出す知らせ。異常ではないもの（VST を調べているなど）
    juce::String format;    // 今のサンプルレートとバッファ（2.23・2026-11-07 ゆるいこ）。開いていなければ空
    bool wasapi = false;    // WASAPI で動かしている（仕様書 2.36）
};

// 配信に流す音の LUFS（仕様書 2.42）。−900 より小さければ値がない
struct LoudnessView {
    float momentary = -999.0f;
    float shortTerm = -999.0f;
    float integrated = -999.0f;
    double seconds = 0.0;   // 測り始めてからの時間
};

// 配信前の音合わせ（仕様書 2.66）。値がなければ −999
struct SoundCheckView {
    bool valid = false;            // 今の頼みの値。始めた直後は前の値なので false
    double seconds = 0.0;          // 測った時間
    double voicedSeconds = 0.0;    // 声が入っていた時間
    float streamIntegrated = -999.0f, streamShort = -999.0f;   // 配信に流れる音
    float voiceIntegrated = -999.0f, voiceShort = -999.0f;     // 声の列（マスターの前）
    float otherIntegrated = -999.0f;                           // ほかの音（マスターの前）
    float preIntegrated = -999.0f, preShort = -999.0f;         // マスターの前の全部
};

// 音量の自動調整（仕様書 2.113）。ON/OFF・目標・測った結果は params() にあって、セーブデータに残る
struct AutoGainView {
    float db = 0.0f;           // 今掛けている量
    bool guarding = false;     // 内蔵リミッターが強く掛かり続けているので上げていない
};
// 最初の音量の測定。値がなければ −999
struct AutoGainMeasureView {
    bool valid = false;        // 今の頼みの値。始めた直後は前の値なので false
    double seconds = 0.0;      // 測った時間
    float integrated = -999.0f, shortTerm = -999.0f;   // 掛ける前の音（配信の音の VST の後）
};

// 録音機（仕様書 2.49）。テープは 1 本だけ。編集はしない
struct RecorderView {
    enum State { Empty, Stopped, Recording, Playing };
    int state = Empty;
    double position = 0.0;   // 秒
    double length = 0.0;     // 秒。録音中は録った長さ
    bool saved = false;      // 今のテープを保存した
    bool gap = false;        // 書き込みが追いつかずに欠けた所がある
    juce::String problem;    // 録れない理由（ディスクがいっぱいなど）
    bool saving = false;     // 選んだ場所へ写している途中
    double saveProgress = 0.0;
};

// 設定の「詳しい情報」の 1 行（仕様書 10.7）
struct DetailLine {
    juce::String label;
    juce::String value;
};

struct ScanProgress {
    bool running = false;
    int done = 0;
    int total = 0;
    int excluded = 0;
    juce::String note;   // 中に VST がたくさん入ったファイルを調べている間の言葉（仕様書 2.31）
};

// 一覧から外した VST の 1 行（仕様書 2.31）
struct ExcludedPlugin {
    juce::String path;
    juce::String file;     // ファイルの名前
    juce::String reason;
};

// 1 本だけ調べ直している様子（仕様書 2.31）
struct SingleScan {
    bool running = false;
    juce::String file;
    double seconds = 0.0;
    int count = 0;          // 中の VST の数。分からなければ 0
    juce::String result;    // 終わった後の言葉。空なら何も出さない
    bool failed = false;
};

// PC の音の「アプリ毎の選択」の 1 行（仕様書 2.55）
struct PcAppView {
    juce::String key;      // アプリのファイル名（小文字）。システム音は kPcAppSystemKey
    juce::String name;     // 画面に出す名前
    juce::Image icon;      // なければ名前の頭文字を描く
    bool on = false;       // チェック
    bool running = true;   // false は起動していないけれど、セーブデータに覚えてあるアプリ
    bool system = false;   // Windows の通知音など
    float peak = 0.0f;     // Windows で今鳴っている大きさ（チェックに関係なく見える）
    std::atomic<float>* volume = nullptr;   // 配信の音量の倍率（仕様書 2.56）。行が消えても指す先は消えない
    juce::String insideOf; // 別の選んだアプリの流れに入っているときの、そのアプリの名前。この行のスライダーは効かない
    bool familyOfColumn = false;   // アプリのトラックのアプリと親子なので PC の音に入らない（仕様書 2.122）。この行のスライダーは効かない
};
inline const juce::String kPcAppSystemKey = "*system";

// アプリの列（仕様書 2.114）
struct AppColumnView {
    juce::String key;        // 選んだアプリの鍵（小文字のファイル名）。空なら選んでいない
    juce::String name;       // 選んだアプリの名前
    bool running = false;    // 受け取れている（起動している）
    bool doubled = false;    // 「別の再生先から取る」で、そのアプリが PC の音の再生先へも出している
    juce::String doubledOn;  // そのときの再生先の名前
};

// 「ホットキー」のタブの 1 行（仕様書 2.30）
struct HotkeyRow {
    int id = 0;             // 下の kHotkey…。足した列は 100 + 置き場（ミュート）と 200 + 置き場（内蔵リバーブ）と 300 + 置き場（モニター）
    juce::String label;
    juce::String key;       // 空ならキーなし
    juce::String problem;   // キーを受け取れない理由。なければ空
    juce::String linked;    // 同じキーや重なる組の行（仕様書 2.101 の鎖のマーク）。なければ空
};
inline constexpr int kHotkeyVoiceMute = 0;         // マイクのミュート（両方）
inline constexpr int kHotkeyOkeMute = 1;
inline constexpr int kHotkeyVoiceReverb = 2;
inline constexpr int kHotkeyVoiceMuteStream = 3;   // マイクのミュート（配信だけ）（仕様書 2.115）
inline constexpr int kHotkeyVoiceMuteOther = 4;    // マイクのミュート（配信以外）（仕様書 2.115）

// --- マイクのミュートの 3 つのボタン（仕様書 2.115）----------------------------------------
// 覚えるのは 2 つ：配信の側（voiceMutes）と配信以外の側（voiceMutesOther）。上の「ミュート」は 2 つをまとめて動かす
enum class VoiceMuteSide { Both, Stream, Other };

// 「配信だけ」と「配信以外」を分けて使えるか。OBS 以外の出力が「声だけ」のときだけ。
// 「配信の音」を送っているときは OBS 以外の出力が配信の音そのものなので、声を片方からだけ消せない。出力がないときも分けない
inline bool voiceMuteSplitUsable(const MixerEngine::Params& p)
{
    return p.extraActive.load(std::memory_order_relaxed) && p.extraVoiceOnly.load(std::memory_order_relaxed);
}

struct VoiceMuteState {
    bool both = false;     // 声がどこへも出ていない（上の「ミュート」が赤い）
    bool stream = false;   // 配信の側
    bool other = false;    // 配信以外の側
    bool usable = false;   // 下の 2 つを押せる
};

inline VoiceMuteState voiceMuteState(const MixerEngine::Params& p, int strip)
{
    const auto i = static_cast<size_t>(strip);
    VoiceMuteState v;
    v.usable = voiceMuteSplitUsable(p);
    v.stream = p.voiceMutes[i].load(std::memory_order_relaxed);
    v.other = p.voiceMutesOther[i].load(std::memory_order_relaxed);
    // 分けて使えないときは、配信の側のミュートで OBS 以外の出力からも消える（配信の音を送っている）か、出力がない
    v.both = v.usable ? v.stream && v.other : v.stream;
    return v;
}

// 1 本の列のボタンを押した。上は両方 ON でなければ両方 ON、両方 ON なら両方 OFF。下はその側だけ
inline void pressVoiceMute(MixerEngine::Params& p, int strip, VoiceMuteSide side)
{
    const auto i = static_cast<size_t>(strip);
    const auto v = voiceMuteState(p, strip);
    if (side == VoiceMuteSide::Both) {
        const bool on = !v.both;
        p.voiceMutes[i].store(on, std::memory_order_relaxed);
        p.voiceMutesOther[i].store(on, std::memory_order_relaxed);
    } else if (v.usable) {
        auto& flag = side == VoiceMuteSide::Stream ? p.voiceMutes[i] : p.voiceMutesOther[i];
        flag.store(!flag.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
}

// キーから。左右別なら両方の列を揃える。片方でも鳴っていれば両方をミュートする（仕様書 5.5）。
// 下の 2 つのキーは分けて使えないときは効かない（false を返す）。atomic だけを触るのでキーのスレッドから呼べる
inline bool pressVoiceMuteAll(MixerEngine::Params& p, VoiceMuteSide side)
{
    const bool split = p.voiceSplit.load(std::memory_order_relaxed);
    const int strips = split ? 2 : 1;
    if (side != VoiceMuteSide::Both && !voiceMuteSplitUsable(p))
        return false;
    bool anyOff = false;
    for (int s = 0; s < strips; ++s) {
        const auto v = voiceMuteState(p, s);
        anyOff = anyOff || !(side == VoiceMuteSide::Both ? v.both : side == VoiceMuteSide::Stream ? v.stream : v.other);
    }
    for (int s = 0; s < kVoiceStrips; ++s) {
        const bool value = s < strips && anyOff;   // 「1 つ」の間の右は OFF のまま（前と同じ）
        if (side != VoiceMuteSide::Other)
            p.voiceMutes[static_cast<size_t>(s)].store(value, std::memory_order_relaxed);
        if (side != VoiceMuteSide::Stream)
            p.voiceMutesOther[static_cast<size_t>(s)].store(value, std::memory_order_relaxed);
    }
    return true;
}
inline constexpr int kHotkeySlotMute = 100;
inline constexpr int kHotkeySlotReverb = 200;
inline constexpr int kHotkeyMonitorFixed = 10;   // モニターの最初からある行（仕様書 2.52）。10 + MonitorPoint
inline constexpr int kHotkeySlotMonitor = 300;   // モニターの足した列の行
inline constexpr int kHotkeyBgm = 400;           // ジュークボックスのキー（仕様書 2.63）。400 + kBgmKeyPlay など

struct SettingsChoice {
    juce::StringArray items;
    int selected = -1;
    // 見出し。その番号の項目の前に区切りの線と見出しを出す（仕様書 2.142 の「Windows の入力デバイス」）。なければ空
    struct Section {
        int before = 0;
        juce::String title;
    };
    std::vector<Section> sections;
};

// 設定のバックアップ（仕様書 2.70）
struct BackupInfo {
    bool ok = false;        // Unleashing の設定のファイルか
    juce::String name;      // 中のセーブデータの名前。なければ空
    juce::String version;   // 作った Unleashing の版
    bool newer = false;     // 今の版より新しい版で作った
};

// セーブデータ（仕様書 11.1）
struct SaveInfo {
    juce::StringArray names;
    juce::String current;    // 開いているもの。なければ空
    bool modified = false;   // 保存していない変更がある
};

// 今あるセンド（仕様書 5.6）。index は置き場の番号
struct SendInfo {
    int index = 0;
    juce::String name;
    int kind = SlotSend;   // センド・入力・ポン出し（仕様書 5.10）
    // センドの送る元（仕様書 2.28）。ON の列にだけ「センドへ送る」の行が出る
    bool fromVoice = true;
    std::array<bool, kMaxSends> fromSlot{};

    bool operator==(const SendInfo& o) const
    {
        return index == o.index && name == o.name && kind == o.kind && fromVoice == o.fromVoice && fromSlot == o.fromSlot;
    }
};

// ジュークボックスの 1 行（仕様書 5.7）
struct SongView {
    juce::String path;      // 空なら曲が入っていない
    juce::String problem;   // 行に出す言葉。なければ空
    bool current = false;   // 今の曲
    bool playing = false;   // 今の曲で、流れている
    juce::String hint;      // 大きさを揃える倍率の説明（仕様書 2.65）。行に触れたときに出す
    juce::String note;      // 行に出す一言（「大きさを測っています」）。異常ではないので黒字
};

// ポン出しの 1 行（仕様書 5.10）
struct PadView {
    juce::String path;      // 空なら音が入っていない
    juce::String problem;   // 行に出す言葉。なければ空
    bool playing = false;
    juce::String key;       // 行に割り当てたキーの名前。なければ空
    juce::String hint;      // 大きさを揃える倍率の説明（仕様書 2.65）
    juce::String linked;    // 同じキーや重なる組の行（仕様書 2.101 の鎖のマーク）。なければ空
};

// 畳む列の番号（仕様書 10.1）。本体と同じ並び。PC の音と配信の音は色の番号と同じ（仕様書 2.98）
constexpr int foldIdOfVoice(int strip) { return strip; }
constexpr int foldIdOfSend(int send) { return kVoiceStrips + send; }
constexpr int kOkeFoldId = kVoiceStrips + kMaxSends;
constexpr int kMasterFoldId = kOkeFoldId + 1;
constexpr int kFoldIdCount = kMasterFoldId + 1;

// 列の色（仕様書 2.40）。声と足した列は畳む列と同じ番号。PC の音はその次。配信の音はその次（2.91）。モニターはその次（2.98）
constexpr int kOkeColourId = kVoiceStrips + kMaxSends;
constexpr int kMasterColourId = kOkeColourId + 1;
constexpr int kMonitorColourId = kMasterColourId + 1;
constexpr int kColourIdCount = kMonitorColourId + 1;
// 本体と同じく、この番号のままセーブデータに残る。変えるときは前のファイルの読み替えを足す（仕様書 2.146）
static_assert(kOkeFoldId == 8 && kMasterFoldId == 9, "畳む列の番号が本体の保存（f8・f9）とずれる");
static_assert(kOkeColourId == 8 && kMasterColourId == 9 && kMonitorColourId == 10, "色の番号が本体の保存とずれる");
constexpr int kTrackColourCount = 12;   // −1 は色なし

// 半透明化の窓の濃さ（仕様書 2.108）
inline constexpr float kTranslucentAlpha = 0.7f;

class MixerModel {
public:
    virtual ~MixerModel() = default;

    virtual juce::String audioBackend() const { return {}; }

    virtual MixerEngine::Params& params() = 0;
    virtual MeterPeaks readMeters() = 0;
    virtual TopInfo topInfo() = 0;
    virtual void changed() = 0;   // 音量やボタンが変わった。1 秒後に保存する

    // ASIO
    virtual juce::StringArray drivers() = 0;
    virtual void selectDriver(const juce::String& name) = 0;
    virtual void showAsioPanel() = 0;
    // 声の入力やヘッドホンの欄を開く直前に呼ぶ。WASAPI のときに Windows の機材の一覧を読み直す（仕様書 2.36）
    virtual void refreshDeviceLists() {}

    // 声の入力と「1 つ／左右別」（仕様書 5.5・10.2）。strip は左右別のときの列
    virtual SettingsChoice voiceInputs(int strip) = 0;
    // 欄に出す、選んでいる 1 つだけの形（items は 0 か 1 個）。画面は 1 秒に何度も読むので、一覧を全部作らない口を分けた（最終チェック 1 回目の F4）
    virtual SettingsChoice voiceInputChosen(int strip) { return onlyChosen(voiceInputs(strip)); }
    static SettingsChoice onlyChosen(const SettingsChoice& c)
    {
        SettingsChoice one;
        if (juce::isPositiveAndBelow(c.selected, c.items.size())) {
            one.items.add(c.items[c.selected]);
            one.selected = 0;
        }
        return one;
    }
    virtual void selectVoiceInput(int strip, int index) = 0;
    virtual bool voiceHasTwoInputs() = 0;   // 入力が 2 本で「1 つ／左右別」を選べる
    virtual bool voiceSplit() = 0;
    virtual void setVoiceSplit(bool split) = 0;

    // PC の音の流し方と再生先（仕様書 7.1・7.5）
    virtual bool supportsPcAudio() const { return true; }
    virtual bool okeDirect() = 0;
    virtual void setOkeDirect(bool direct) = 0;
    virtual SettingsChoice okeInputs() = 0;
    virtual void selectOkeInput(int index) = 0;
    virtual void refreshOkeInputs() = 0;   // 選ぶ欄を開く直前に呼ぶ
    virtual juce::String okeStatus() = 0;   // 取り込みの異常がなければ空

    // PC の音の「アプリ毎の選択」（仕様書 2.55）。デスクトップ音声を直接のときだけ効く
    virtual bool pcAppsOnly() { return false; }                 // true なら選んだ音だけ。false なら全部の音
    virtual void setPcAppsOnly(bool only) { (void)only; }
    virtual std::vector<PcAppView> pcApps() { return {}; }      // 小窓を開いている間に呼ぶ
    virtual void setPcAppOn(const juce::String& key, bool on) { (void)key; (void)on; }
    virtual void openVolumeMixer() {}                            // Windows の音量ミキサーを開く。自分に聞こえる音も配信の音も変わる
    virtual void pcAppVolumeMoved(const juce::String& key) { (void)key; }   // 小窓のスライダーを動かした（仕様書 2.56）。保存は少し待ってから
    virtual void setPcAppsPanelOpen(bool open) { (void)open; }
    // アプリの列（仕様書 2.114）。アプリを選ぶ小窓は pcApps() の一覧を使う（開いている間は setPcAppsPanelOpen(true)）
    virtual AppColumnView appColumn(int slot) { (void)slot; return {}; }
    virtual void setAppColumnApp(int slot, const juce::String& key, const juce::String& name) { (void)slot; (void)key; (void)name; }

    // センド（仕様書 5.6）
    virtual std::vector<SendInfo> sends() = 0;
    virtual void addSlot(int kind) = 0;
    virtual void moveSlotColumn(int slot, int position) = 0;   // 画面の並びを変える。音の経路は変わらない
    void addSend() { addSlot(SlotSend); }
    virtual void removeSend(int index) = 0;
    virtual void renameSend(int index, const juce::String& name) = 0;
    // センドの送る元を選ぶ（仕様書 2.28）。source が -1 なら声、0 以上なら入力の列の置き場
    virtual void setSendSource(int send, int source, bool on) { (void)send; (void)source; (void)on; }

    // 入力の列が受け取る音（仕様書 5.10）。items の先頭は「なし」
    virtual SettingsChoice slotInputs(int slot) = 0;
    virtual SettingsChoice slotInputChosen(int slot) { return onlyChosen(slotInputs(slot)); }   // 欄に出す 1 つだけ（最終チェック 1 回目の F4）
    virtual void selectSlotInput(int slot, int index) = 0;
    // 別の入力の Windows の入力デバイスを受け取れないときの理由（仕様書 2.142）。なければ空
    virtual juce::String slotInputProblem(int slot) { (void)slot; return {}; }
    // 別の入力のずれ調整（仕様書 2.142）。−300〜＋300 ms
    virtual int slotTrimMs(int slot) { (void)slot; return 0; }
    virtual void setSlotTrimMs(int slot, int ms) { (void)slot; (void)ms; }

    // 出力する場所（仕様書 2.62）。ポン出しとジュークボックスの列。最初の項目は「配信に流れる音」
    virtual SettingsChoice slotTargets(int slot) { (void)slot; return {}; }
    virtual void selectSlotTarget(int slot, int index) { (void)slot; (void)index; }
    virtual juce::String slotTargetName(int slot) { (void)slot; return {}; }      // 空なら配信に流れる音
    virtual juce::String slotTargetProblem(int slot) { (void)slot; return {}; }   // 出せないときの理由。なければ空

    // ポン出し（仕様書 5.10）
    virtual PadView padView(int slot, int pad) = 0;
    // 列の行（1 秒に 30 回読む）と小窓の名前の色に使う。鎖のマークの相手（linked）は作らなくてよい。
    // 作るには全部のキーの名前を作り直すので、キーの入った行が多いと画面のスレッドの無駄になっていた（v1.00 の最適化）
    virtual PadView padRowView(int slot, int pad) { return padView(slot, pad); }
    virtual void setPadFile(int slot, int pad, const juce::String& path) = 0;   // 空で外す
    virtual void togglePad(int slot, int pad) = 0;   // 鳴っていれば止める。鳴っていなければ頭から鳴らす
    virtual juce::String setPadKey(int slot, int pad, unsigned key) = 0;   // key は詰めた Code（仕様書 2.101）。受け付けないときは理由を返す
    virtual void clearPadKey(int slot, int pad) = 0;
    // 再生中に同じ行を押したとき（仕様書 2.126）。false は再生停止・true は重ねて再生。セーブデータに残す
    virtual bool padOverlap(int slot) = 0;
    virtual void setPadOverlap(int slot, bool overlap) = 0;
    virtual juce::String padKeyProblem(int slot, int pad) = 0;   // キーを受け取れない理由。なければ空
    virtual void pauseHotkeys(bool paused) = 0;   // キーを押してもらっている間はホットキーを効かせない
    // 最前面化（仕様書 2.105）。窓をほかの窓より前に出したままにする。設定に残す
    virtual bool alwaysOnTop() { return false; }
    virtual void setAlwaysOnTop(bool on) { (void)on; }
    // 半透明化（仕様書 2.108）。窓ごと透かす。設定に残す
    virtual bool translucent() { return false; }
    virtual void setTranslucent(bool on) { (void)on; }
    // 画面の言語（仕様書 2.145）。0 日本語・1 英語・2 韓国語。選び直しは次の起動から
    virtual int languageChoice() { return static_cast<int>(lang::current()); }
    virtual void setLanguageChoice(int choice) { (void)choice; }
    // キーを入れる（仕様書 2.101）。組みたいキーを全部押してから離すと keyCapture の phase が Done になる
    virtual void beginKeyCapture() {}
    virtual KeyCaptureView keyCapture() { return {}; }
    virtual void endKeyCapture() {}

    // マスターの別の出力（仕様書 8.4）。items の先頭は「なし」
    virtual bool canSelectExtraOutput() { return true; }
    virtual SettingsChoice extraOutputs() = 0;              // 選ぶ欄を開く直前に呼ぶ
    virtual void selectExtraOutput(int index) = 0;
    // 送る音（仕様書 8.4・2.71）。「声と入力の列」は前の版の「声だけ」と同じ
    enum class ExtraSend { Master, Voice };   // 「声と入力の列」は 2.86 でやめた
    virtual ExtraSend extraSend() = 0;
    virtual void setExtraSend(ExtraSend send) = 0;
    virtual juce::String extraOutputName() = 0;             // 空なら「なし」
    virtual juce::String extraOutputProblem() = 0;          // 箱に出す言葉。なければ空

    // Windows のマイクとして送る（仕様書 8.5）。別の出力の 1 つとして選ぶ。つなぐ・外すは管理者の許可が要る
    struct MicChoice {
        juce::StringArray names;   // 録音デバイスの名前
        juce::Array<int> rates;    // 共有モードのレート。読めなければ 0
        int selected = -1;         // 今送っている録音デバイス
        int attached = -1;         // 部品が付いている録音デバイス
        bool broken = false;       // 付けたはずなのに外れている（Windows が拡張機能を切ったなど）
    };
    virtual MicChoice micOutputs() { return {}; }   // 選ぶ欄を開く直前に呼ぶ
    // つなぐ（付いていなければ付ける）。終わったら画面のスレッドで done を呼ぶ。失敗の理由が空なら成功
    virtual void connectMic(int index, std::function<void(juce::String)> done) { done({}); }
    virtual void detachMic(std::function<void(juce::String)> done) { done({}); }   // 部品を外す
    virtual void repairMic(std::function<void(juce::String)> done) { done({}); }   // つなぎ直す
    // つなぐ・外す・つなぎ直すが済んだけれど伝えることがあれば返して消す。done の後に画面が読む（最終チェック 1 回目の E3）
    virtual juce::String takeMicNotice() { return {}; }

    // BGM（仕様書 5.7・10.10）
    // ジュークボックス（仕様書 5.7）
    virtual SongView songView(int row) = 0;
    virtual void setSong(int row, const juce::String& path) = 0;   // 空で外す
    virtual void jumpToSong(int row) = 0;                          // その曲へ飛んで流す
    virtual void nextSong() = 0;
    virtual void previousSong() = 0;

    // 流している曲の名前。流していなければ空（仕様書 10.11）

    // 休憩（仕様書 10.11・2.46）。全部の列（声・入力の列・センド・ポン出し・BGM・出力の列・PC の音）をまとめてミュートして、
    // もう一度で押す前の状態へ戻す。v0.29 まではポン出しと BGM を変えなかった
    bool onBreak() const { return onBreak_; }

    void setBreak(bool on)
    {
        if (on == onBreak_)
            return;
        onBreak_ = on;
        auto& p = params();
        if (on) {
            // BGM の「PC の音ミュートで再生」を、休憩の PC の音のミュートで動かさない（2.46）。ミュートより先に知らせる
            p.onBreak.store(true);
            breakSplit_ = voiceSplit();
            for (size_t i = 0; i < breakVoice_.size(); ++i) {
                breakVoice_[i] = p.voiceMutes[i].load();
                breakVoiceOther_[i] = p.voiceMutesOther[i].load();   // 仕様書 2.115
            }
            breakOke_ = p.okeMute.load();
            breakForced_.fill(false);
            breakRelease_.fill(0);
            breakBgmForced_ = false;
            breakBgmSeen_ = false;
            p.voiceMutes[0].store(true);
            p.voiceMutesOther[0].store(true);   // 全ミュートは両方（仕様書 2.115）
            if (breakSplit_) {
                p.voiceMutes[1].store(true);
                p.voiceMutesOther[1].store(true);
            }
            p.okeMute.store(true);
            keepBreakOnSlots();
        } else {
            const auto back = mutesAfterBreak();
            for (size_t i = 0; i < back.voice.size(); ++i) {
                p.voiceMutes[i].store(back.voice[i]);
                p.voiceMutesOther[i].store(back.voiceOther[i]);
            }
            for (size_t i = 0; i < breakForced_.size(); ++i) {
                if (breakForced_[i])
                    p.sendMutes[i].store(back.sends[i]);
                breakForced_[i] = false;
            }
            if (breakBgmForced_)
                p.bgmMute.store(back.bgm);
            breakBgmForced_ = false;
            p.okeMute.store(back.oke);
            // ミュートを戻した後で知らせる。音のスレッドは戻したミュートを「休憩の続き」として受け取る
            p.onBreak.store(false);
        }
    }

    // 保存に残すミュート。休憩中は、休憩を戻したときの状態を残す。起動したときは休憩ではないため（仕様書 10.11・11 章）
    MuteState mutesToKeep()
    {
        if (onBreak_)
            return mutesAfterBreak();
        return params().mutes();   // 集め方は MixerController と同じ 1 つ（最終チェック 1 回目の F7）
    }

    // 休憩中に列を足したりセーブデータを切り替えたりしても、配信へ音を出さない。画面を更新するたびに呼ぶ
    void keepBreakOnSlots()
    {
        if (!onBreak_)
            return;
        auto& p = params();
        std::array<bool, kMaxSends> exists{}, wanted{};
        bool bgmWanted = false;
        for (const auto& s : sends()) {
            exists[static_cast<size_t>(s.index)] = true;
            // BGM の列は列のミュートではなく BGM のミュートを使う（仕様書 5.7）
            // アプリの列も止める（仕様書 2.114）。前は入っていなくて、全ミュートの間もアプリの音が配信に流れた（v1.00 の検査 2026-11-19）
            wanted[static_cast<size_t>(s.index)] = s.kind == SlotInput || s.kind == SlotSend || s.kind == SlotPad || s.kind == SlotOutput || s.kind == SlotApp;
            bgmWanted = bgmWanted || s.kind == SlotJukebox;
        }
        for (size_t i = 0; i < wanted.size(); ++i) {
            if (wanted[i] && !breakForced_[i]) {
                breakSlots_[i] = p.sendMutes[i].load();
                breakForced_[i] = true;
                p.sendMutes[i].store(true);
            } else if (wanted[i] && breakRelease_[i] != 0) {
                // 外した列の絞りの待ちの間に同じ置き場へ足した。足すとミュートが解けるので掛け直す（0.31）
                breakSlots_[i] = false;
                p.sendMutes[i].store(true);
            } else if (!wanted[i] && breakForced_[i]) {
                // BGM に変わった列や外した列は、列のミュートを使わない。外した列の音が絞り終わるまでは解かない（0.31・B1）
                if (exists[i]) {
                    p.sendMutes[i].store(breakSlots_[i]);
                    breakForced_[i] = false;
                } else if (breakRelease_[i] == 0) {
                    breakRelease_[i] = juce::Time::getMillisecondCounter() + 500;
                } else if (juce::Time::getMillisecondCounter() >= breakRelease_[i]) {
                    p.sendMutes[i].store(false);
                    breakForced_[i] = false;
                    breakRelease_[i] = 0;
                }
                continue;
            }
            breakRelease_[i] = 0;
        }
        if (bgmWanted && !breakBgmForced_) {
            breakBgm_ = p.bgmMute.load();
            breakBgmForced_ = true;
            p.bgmMute.store(true);
        } else if (bgmWanted && !breakBgmSeen_) {
            // 外した BGM をまた足した。外したときにミュートが解けているので掛け直す
            p.bgmMute.store(true);
        }
        // BGM の列がなくなってもミュートは休憩を戻すまで解かない。止めるときの 0.3 秒の絞りが配信へ漏れて、休憩の前のミュートも失った（0.30 の検査）
        breakBgmSeen_ = bgmWanted;
    }

    // セーブデータを切り替えたときのミュート（仕様書 2.128）。切り替えた先のセーブデータのミュートにする。
    // 全ミュートの間は外さずに、全ミュートを戻したときの状態に入れる。配信の音のミュートは全ミュートでは変えないのでそのまま入れる
    void applySwitchedMutes(const MuteState& m, const std::array<bool, kMaxSends>& slotExists)
    {
        auto& p = params();
        const bool split = voiceSplit();
        std::array<bool, kVoiceStrips> voice{}, other{};
        for (size_t i = 0; i < voice.size(); ++i) {
            const bool shown = i == 0 || split;   // 「1 つ」の間の右は OFF のまま
            voice[i] = shown && m.voice[i];
            other[i] = shown && m.voiceOther[i];
        }
        if (!onBreak_) {
            for (size_t i = 0; i < voice.size(); ++i) {
                p.voiceMutes[i].store(voice[i]);
                p.voiceMutesOther[i].store(other[i]);
            }
            p.okeMute.store(m.oke);
            for (size_t i = 0; i < m.sends.size(); ++i)
                if (slotExists[i])
                    p.sendMutes[i].store(m.sends[i]);
            p.bgmMute.store(m.bgm);
        } else {
            breakSplit_ = split;
            breakVoice_ = voice;
            breakVoiceOther_ = other;
            breakOke_ = m.oke;
            for (size_t i = 0; i < m.sends.size(); ++i) {
                if (!slotExists[i])
                    continue;
                if (breakForced_[i])
                    breakSlots_[i] = m.sends[i];
                else
                    p.sendMutes[i].store(m.sends[i]);
            }
            if (breakBgmForced_)
                breakBgm_ = m.bgm;
            else
                p.bgmMute.store(m.bgm);
        }
        p.masterMute.store(m.master);
    }

    // セーブデータを切り替える前に呼ぶ。切り替えで増える入力の列は次の画面の更新を待たずに音が来るので、全部の置き場を先に絞る（0.30 の検査）
    void keepBreakBeforeSwitch()
    {
        if (!onBreak_)
            return;
        auto& p = params();
        for (size_t i = 0; i < breakForced_.size(); ++i) {
            if (!breakForced_[i]) {
                breakSlots_[i] = p.sendMutes[i].load();
                breakForced_[i] = true;
                p.sendMutes[i].store(true);
            }
        }
    }

    // 1 つ目は row へ、残りはそれより下の空いている行へ入れる。入らない分は捨てる
    void addSongs(int row, const juce::StringArray& files)
    {
        for (const auto& file : files) {
            if (!juce::isPositiveAndBelow(row, kJukeboxSongs))
                return;
            setSong(row, file);
            ++row;
            while (juce::isPositiveAndBelow(row, kJukeboxSongs) && songView(row).path.isNotEmpty())
                ++row;
        }
    }

    virtual void setBgmTransport(int transport) = 0;        // BgmPlayer::Transport

    // 列を畳む（仕様書 10.1）
    virtual bool isFolded(int foldId) = 0;
    virtual void setFolded(int foldId, bool folded) = 0;

    // VST の行
    virtual std::vector<SlotView> slots(Column col) = 0;
    virtual void toggleSlot(Column col, int index) = 0;
    virtual void removeSlot(Column col, int index) = 0;
    virtual void moveSlot(Column col, int from, int to) = 0;
    virtual void openSlot(Column col, int index) = 0;     // 窓を開く。未読み込みなら読み込む
    virtual void resumeSlot(Column col, int index) = 0;   // 「再開」

    // 内蔵フィルタの行（仕様書 2.19）。VST の欄の中で何行目か。内蔵フィルタのない列は −1
    virtual int filterRow(Column) { return -1; }
    // VST と内蔵フィルタを合わせた行の番号で並べ替える。内蔵フィルタのない列では moveSlot と同じ
    virtual void moveRow(Column col, int from, int to) { moveSlot(col, from, to); }

    // サイドチェイン（仕様書 9.5）
    virtual SettingsChoice slotKeys(Column col, int index) = 0;
    virtual bool slotKeyNeedsReload(Column col, int index, int choice) = 0;   // 列が短く切れて、読み込みに時間が掛かる
    virtual juce::String selectSlotKey(Column col, int index, int choice) = 0;   // 失敗したら理由を返す

    // VST の一覧
    virtual std::vector<juce::PluginDescription> plugins() = 0;
    virtual ScanProgress scanProgress() = 0;
    virtual void addPlugin(Column col, const juce::PluginDescription& description) = 0;

    // 設定（仕様書 10.7）
    virtual juce::StringArray vstFolders() = 0;
    virtual void addVstFolder(const juce::File& folder) = 0;
    virtual bool canRemoveVstFolder(int) { return true; }
    virtual void removeVstFolder(int index) = 0;
    virtual void rescan() = 0;
    virtual juce::StringArray excludedPlugins() = 0;
    virtual SettingsChoice sampleRates() = 0;
    virtual void selectSampleRate(int index) = 0;
    virtual SettingsChoice headphoneOutputs() = 0;
    // 選ぶ欄を開くときに呼ぶ。selectHeadphoneOutput の番号はこのときの並び（1 回目の検査 A3）
    virtual SettingsChoice headphoneMenu() { return headphoneOutputs(); }
    virtual void selectHeadphoneOutput(int index) = 0;
    // ヘッドホンの出力に「なし」を選んでいる（仕様書 2.77）
    virtual bool phonesNone() { return false; }
    virtual juce::String hotkeyText() = 0;
    // 「ホットキー」のタブ（仕様書 2.30）
    virtual std::vector<HotkeyRow> hotkeyRows() { return {}; }
    virtual std::vector<HotkeyRow> bgmKeyRows() { return {}; }   // ジュークボックスのキー（仕様書 2.63）。入れるのは setHotkeyFor
    virtual juce::String setHotkeyFor(int id, unsigned key) { (void)id; (void)key; return {}; }   // key は詰めた Code（仕様書 2.101）。受け付けないときは理由を返す
    virtual void clearHotkeyFor(int id) { (void)id; }
    // 「VST」のタブ（仕様書 2.31）
    virtual std::vector<ExcludedPlugin> excludedList() { return {}; }
    virtual void rescanOne(const juce::String& path) { (void)path; }
    virtual void cancelRescanOne() {}
    virtual SingleScan singleScan() { return {}; }
    // × でタスクトレイにしまう（仕様書 2.37）と Windows の起動時に開く（2.38）
    virtual bool trayOnClose() { return false; }
    virtual void setTrayOnClose(bool on) { (void)on; }
    virtual bool startWithWindows() { return false; }
    virtual juce::String setStartWithWindows(bool on) { (void)on; return {}; }   // できなかったときは理由
    virtual juce::String startupNote() { return {}; }                            // タスクマネージャーで無効など

    // スキン（仕様書 2.50）。skinTable() の番号。覚えるのは本体、色を替えるのは画面の側
    virtual int skin() { return skinIndexOf("classic"); }
    virtual void setSkin(int index) { (void)index; }
    // スキンを読み込む・外す（仕様書 2.69）。読んだスキンは組み込みの後に並ぶ。同じ名前があれば exists で返すので、聞いてから overwrite で呼び直す
    virtual SkinImport importSkin(const juce::File& file, bool overwrite) { (void)file; (void)overwrite; return {ja("読み込めませんでした"), {}, false, -1, {}}; }
    virtual bool removeSkin(int index) { (void)index; return false; }   // 読み込んだスキンだけ。使っていたらデフォルトに戻す

    // 列の色（仕様書 2.40）。−1 は色なし
    virtual int trackColour(int id) { (void)id; return -1; }
    // 配信に流す音のフェーダーのロック（仕様書 2.92）。セーブデータに残る
    virtual bool masterLocked() { return true; }   // 最初はロック
    virtual void setMasterLocked(bool locked) { (void)locked; }
    virtual void setTrackColour(int id, int colour) { (void)id; (void)colour; }

    // 配信に流す音の LUFS（仕様書 2.42）
    virtual LoudnessView loudness() { return {}; }
    virtual void resetLoudness() {}

    // 配信前の音合わせ（仕様書 2.66）。測っている間も音は普通に流れる。LUFS の行は測り直さない
    virtual void startSoundCheck() {}
    virtual void stopSoundCheck() {}
    virtual SoundCheckView soundCheck() { return {}; }

    // 音量の自動調整（仕様書 2.113）
    virtual AutoGainView autoGain() { return {}; }
    virtual void startAutoGainMeasure() {}
    virtual void stopAutoGainMeasure() {}
    virtual AutoGainMeasureView autoGainMeasure() { return {}; }
    // 最初の音量を測り終えた。結果を覚えて、ON なら最初の量へ移り直す。測った値を書いてから番号を増やす
    virtual void setAutoGainMeasured(double lufs)
    {
        auto& p = params();
        p.autoGainMeasured.store(static_cast<float>(lufs));
        p.autoGainRestart.fetch_add(1, std::memory_order_release);
        changed();
    }

    // 録音機（仕様書 2.49）。配信に流す音を録って、ヘッドホンだけで聞き直す
    virtual RecorderView recorder() { return {}; }
    virtual void recorderRecord() {}                                  // 新しく録り始める。前のテープは消える
    virtual void recorderStop() {}                                    // 録音も再生も止める。位置はそのまま
    virtual void recorderDiscard() {}                                 // 今の録音を捨てる。保存したファイルは消えない
    virtual void recorderPlay() {}                                    // 再生と停止を切り替える
    virtual void recorderSeek(double seconds) { (void)seconds; }      // 今の位置から動かす。負で戻す
    virtual juce::String recorderSave(const juce::File& file) { (void)file; return {}; }   // できなかったら理由
    virtual juce::String recordingFolder() { return {}; }             // 一時ファイルの置き場
    virtual void setRecordingFolder(const juce::File& folder) { (void)folder; }   // 空の File で最初の場所へ戻す
    // 録音の保存先（仕様書 2.67）。保存の窓はここで開く。空の File で最初の場所（ミュージック）へ戻す
    virtual juce::String recordingSaveFolder() { return {}; }
    virtual void setRecordingSaveFolder(const juce::File& folder) { (void)folder; }
    virtual void openRecordingSaveFolder() {}   // エクスプローラーで開く。最後に保存した録音がそこにあれば選んだ形で

    // ミュート中に声が入ったときの知らせ（仕様書 2.64）。上の帯の札はいつも出す
    virtual bool muteAlertFlash() { return true; }   // タスクバーの点滅（トレイではアイコンに印）
    virtual void setMuteAlertFlash(bool on) { (void)on; }
    virtual bool muteAlertChime() { return true; }   // ヘッドホンだけの知らせの音
    virtual void setMuteAlertChime(bool on) { (void)on; }
    virtual void playMuteChime() {}                  // 知らせの音を 1 回鳴らす
    virtual void muteAlertChanged(bool alerting) { (void)alerting; }   // 記録に残す

    // BGM と効果音の大きさを揃える（仕様書 2.65）
    virtual bool matchLoudness() { return true; }
    virtual void setMatchLoudness(bool on) { (void)on; }

    virtual double displayScale() = 0;
    virtual void setDisplayScale(double scale) = 0;

    // 詳しい情報（仕様書 10.7）
    virtual std::vector<DetailLine> details() = 0;
    virtual double directTrimMs() = 0;              // 6.7 の微調整 N
    virtual void setDirectTrimMs(double ms) = 0;

    // 遅延の測定（仕様書 6.6）
    virtual void startMeasure() = 0;
    virtual void cancelMeasure() = 0;
    virtual bool isMeasuring() = 0;
    virtual juce::String measureResult() = 0;
    virtual bool lastMeasureOk() { return false; }   // 最後の測定で値を使えたか（仕様書 2.95）
    // 今は測れない理由。測れるなら空（仕様書 2.95）。【測定する】を押す前に画面へ出す
    // 「なし」でも測れる。PC の音を Windows から直接聞く形になり、Windows の再生先へ流して測る（仕様書 2.129）
    virtual juce::String measureBlockedReason() { return {}; }
    // 今の組み合わせで測ったか（仕様書 2.95）。基本設定の「機材の遅延」の行に出す
    virtual juce::String measureStatus() { return {}; }

    // 初回の小窓（仕様書 2.95）。出すか。最後の【OK】で markSetupSeen
    virtual bool needsSetup() { return false; }
    virtual void markSetupSeen() {}
    // 「デスクトップ音声を直接」のときにオケが聞こえる、Windows の既定の再生デバイスの名前
    virtual juce::String defaultOutputName() { return {}; }

    // セーブデータ（仕様書 11.1）
    virtual SaveInfo saves() = 0;
    virtual void refreshSaves() = 0;                      // 選ぶ欄を開く直前に呼ぶ
    virtual bool saveCurrent() = 0;                       // 開いているものへ上書きする
    virtual bool saveAs(const juce::String& name) = 0;    // 名前を付けて保存して、それを開く
    virtual bool renameSave(const juce::String& name) = 0;   // 開いているものの名前を変える
    virtual bool deleteSave() = 0;                        // 開いているものを削除する。今の音は変わらない
    virtual bool switchSave(const juce::String& name) = 0;   // 別のものへ切り替える
    virtual juce::String takeSwitchNotice() { return {}; }   // 切り替えで伝えることがあれば 1 回だけ返す
    // 設定をバックアップ・読み込む（仕様書 2.70）。読み込みはセーブデータとして入れてから、いつもの切り替えで開く
    virtual bool backupSettings(const juce::File& file) { (void)file; return false; }
    virtual BackupInfo readBackup(const juce::File& file) { (void)file; return {}; }
    virtual bool installBackup(const juce::File& file, const juce::String& name) { (void)file; (void)name; return false; }

private:
    // 休憩を今戻したときのミュート。休憩でミュートしていないものは今のまま
    MuteState mutesAfterBreak()
    {
        auto& p = params();
        MuteState m;
        // 休憩中に「1 つ／左右別」を変えていたら、切り替えと同じ決まりで読み替える。勝手に音を出さない（仕様書 5.5）
        const bool splitNow = voiceSplit();
        // 配信の側と配信以外の側（仕様書 2.115）に同じ決まりを当てる
        const auto readBack = [&](const std::array<bool, kVoiceStrips>& before, std::array<bool, kVoiceStrips>& out) {
            if (splitNow == breakSplit_) {
                out = before;
            } else if (splitNow) {
                out[0] = before[0];
                out[1] = before[0];
            } else {
                out[0] = before[0] || before[1];
                out[1] = false;
            }
        };
        readBack(breakVoice_, m.voice);
        readBack(breakVoiceOther_, m.voiceOther);
        for (size_t i = 0; i < m.sends.size(); ++i)
            m.sends[i] = breakForced_[i] ? breakSlots_[i] : p.sendMutes[i].load();
        m.oke = breakOke_;
        m.bgm = breakBgmForced_ ? breakBgm_ : p.bgmMute.load();
        m.master = p.masterMute.load();   // 休憩では変えない（仕様書 2.98）
        return m;
    }

    bool onBreak_ = false;
    bool breakBgm_ = false;
    bool breakBgmForced_ = false;   // 休憩で BGM をミュートした
    bool breakBgmSeen_ = false;   // 前の画面の更新で BGM の列があったか
    std::array<juce::uint32, kMaxSends> breakRelease_{};   // 外した列のミュートを解く時刻
    std::array<bool, kVoiceStrips> breakVoice_{};
    std::array<bool, kVoiceStrips> breakVoiceOther_{};   // 仕様書 2.115
    std::array<bool, kMaxSends> breakSlots_{};
    std::array<bool, kMaxSends> breakForced_{};   // 休憩でミュートした列
    bool breakSplit_ = false;
    bool breakOke_ = false;
};

} // namespace unleashing::ui
