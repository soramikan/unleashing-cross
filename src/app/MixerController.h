// 画面のスレッドの側で、列ごとの VST の並びと保存を管理する（仕様書 9 章と 11 章）。
#pragma once

#include <JuceHeader.h>

#include <algorithm>

#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "../core/MixerEngine.h"
#include "AppFiles.h"
#include "DriverNames.h"
#include "Lang.h"
#include "PluginHost.h"
#include "VstChain.h"
#include "ui/KeyChord.h"

namespace unleashing {

// 前回が正常に終わらなかったかを、印のファイルで調べる（仕様書 9.4）
class CrashMarker {
public:
    explicit CrashMarker(const juce::File& folder)
        : running_(folder.getChildFile("running.flag")), loading_(folder.getChildFile("loading.txt")), asio_(folder.getChildFile("asio.txt"))
    {
    }

    struct LastRun {
        bool wasUnclean = false;
        juce::String loadingPlugin;
        bool inWindow = false;   // 読み込みではなく、その VST の窓を開いている最中だった
        juce::String openingAsio;   // ASIO を開いてから動き出すまでの間だった（仕様書 9.4・2.21）
    };

    // 起動の最初に、markRunning より前に呼ぶ
    LastRun inspectLastRun() const
    {
        LastRun r;
        r.wasUnclean = running_.existsAsFile();
        if (r.wasUnclean && loading_.existsAsFile()) {
            r.loadingPlugin = loading_.loadFileAsString().trim();
            if (r.loadingPlugin.startsWith(kWindowMark)) {
                r.inWindow = true;
                r.loadingPlugin = r.loadingPlugin.substring(juce::String(kWindowMark).length()).trim();
            }
        }
        if (r.wasUnclean && asio_.existsAsFile())
            r.openingAsio = asio_.loadFileAsString().trim();
        return r;
    }

    // keepReason：前回が途中で終わっていて、まだ案内に答えてもらっていない。答える前に落ちても理由が消えないように残す
    void markRunning(bool keepReason = false)
    {
        running_.getParentDirectory().createDirectory();
        writeTextFile(running_, "running", false);
        if (!keepReason)
            clearReason();
    }

    void clearReason()
    {
        loading_.deleteFile();
        asio_.deleteFile();
    }

    void markCleanExit()
    {
        running_.deleteFile();
        loading_.deleteFile();
        asio_.deleteFile();
    }

    // ASIO を開く前に書いて、動き出して落ち着いたら消す。VST の印とは別のファイルにする（同じ間に VST も読むため）
    void markOpeningAsio(const juce::String& driver) { writeTextFile(asio_, driver.isNotEmpty() ? driver : juce::String("ASIO"), false); }
    void clearOpeningAsio() { asio_.deleteFile(); }
    bool openingAsio() const { return asio_.existsAsFile(); }

    void markLoading(const juce::String& name) { writeTextFile(loading_, name, false); }
    void markOpeningWindow(const juce::String& name) { writeTextFile(loading_, kWindowMark + name, false); }
    void clearLoading() { loading_.deleteFile(); }

private:
    static constexpr const char* kWindowMark = "window: ";

    juce::File running_;
    juce::File loading_;
    juce::File asio_;
};

class MixerController {
public:
    static constexpr int kColumns = kColumnCount;
    static constexpr double kSaveDelaySeconds = 1.0;
    static constexpr double kSaveRetrySeconds = 5.0;
    static constexpr double kVstSettleSeconds = 2.0;
    // 窓を開いた VST が知らせ続けても（メーターなど）、毎秒は保存しない。窓を閉じれば保存する
    static constexpr double kVstSaveIntervalSeconds = 10.0;
    static constexpr int kSessionVersion = 2;   // v0.15 でセンドと左右別を足した

    // 畳む列の番号。声の左右の次にセンドが並ぶ。その次が PC の音と配信の音（仕様書 2.98。保存の f8 と f9）
    static constexpr int kSlotFoldCount = kVoiceStrips + kMaxSends;
    static constexpr int kOkeFold = kSlotFoldCount;
    static constexpr int kMasterFold = kSlotFoldCount + 1;
    static constexpr int kFoldCount = kSlotFoldCount + 2;
    static constexpr int foldIdOfVoice(int strip) { return strip; }
    static constexpr int foldIdOfSend(int send) { return kVoiceStrips + send; }
    // 列の色（仕様書 2.40）。声と足した列は畳む列と同じ番号。PC の音はその次。配信の音はその次（2.91）。モニターはその次（2.98）。−1 は色なし
    static constexpr int kColourIds = kSlotFoldCount + 3;
    static constexpr int kOkeColour = kSlotFoldCount;
    // 畳む列と色はこの番号のままセーブデータに残る（f8・f9・c8〜c10）。kMaxSends を変えると前のファイルの PC の音と配信の音の番号がずれるので、
    // 変えるときは前のファイルの読み替えを足してからここを直す（仕様書 2.146）
    static_assert(kOkeFold == 8 && kMasterFold == 9 && kColourIds == 11, "保存の畳む列と色の番号が変わる。前のセーブデータの読み替えが要る");
    static constexpr int kColourChoices = 12;

    // ポン出しのホットキー（仕様書 5.10）。Windows のキーの番号で持つ。key が 0 ならなし
    struct PadKey {
        unsigned modifiers = 0;
        unsigned key = 0;
    };

    struct SendState {
        bool exists = false;
        juce::String name;
        int kind = SlotSend;              // センド・別の入力・ポン出し（仕様書 5.10）・BGM。出力（2.57）は 2.80 でやめた。前の保存は別の入力として読む
        int asioChannel = -1;             // 別の入力：ASIO の入力の 1 本目
        juce::String asioDriver;          // その番号がどの機材のものか。別の機材では番号の意味が違う
        bool asioStereo = false;
        // 別の入力：Windows の入力デバイス（仕様書 2.142）。ID があれば ASIO の入力の代わりにこれを受け取る。名前は見つからないときも出す
        juce::String winInput;
        juce::String winInputName;
        int trimMs = 0;                   // 別の入力のずれ調整（−300〜＋300 ms・仕様書 2.142）
        bool usesWindowsInput() const { return kind == SlotInput && winInput.isNotEmpty(); }
        std::array<juce::String, PadPlayer::kPads> padFiles;   // ポン出しの音
        std::array<PadKey, PadPlayer::kPads> padKeys;          // ポン出しのホットキー。音がなくても残す
        bool padOverlap = false;          // 再生中に同じ行を押したとき：false は再生停止・true は重ねて再生（仕様書 2.126）
        int order = 0;                    // 画面の並び。置き場の番号とは別に持つ
        // センドの送る元（仕様書 2.28）。OFF の元から送る量は 0 にして、ON に戻すときのために覚えておく（0 なら −12 dB で始める）
        bool fromVoice = true;
        std::array<bool, kMaxSends> fromSlot{};
        std::array<float, kVoiceStrips> keepVoice{};
        std::array<float, kMaxSends> keepSlot{};
        // この列のミュートと内蔵リバーブのホットキー（仕様書 2.30）。セーブデータに残す
        PadKey muteKey;
        PadKey reverbKey;
        PadKey monitorKey;   // モニターの行（仕様書 2.52）
        // 出力する場所（仕様書 2.62）。ポン出しとジュークボックスの列。全部空なら配信に流れる音
        juce::String toEndpoint;          // Windows の再生デバイス
        int toAsio = -1;                  // ASIO の出力の 1 本目
        juce::String toDriver;            // その番号がどの機材のものか。別の機材では番号の意味が違う
        juce::String toName;              // 見つからないときも名前を出す
        bool hasTarget() const { return toEndpoint.isNotEmpty() || toAsio >= 0; }
        // ジュークボックスのキー（仕様書 2.63）。kBgmKeyPlay などの番号で持つ
        std::array<PadKey, kBgmKeys> bgmKeys;
        // アプリの列（仕様書 2.114）。選んだアプリの鍵（小文字のファイル名）と、見つからないときも出す名前
        juce::String appKey;
        juce::String appName;
    };

    // センドへ送る量の最初の値（−12 dB）
    static constexpr float kSendStartAmount = 0.25118864f;
    static constexpr float kMaxSendAmount = 2.0f;   // つまみの上限（+6 dB）。壊れたファイルから大きな音を出さない

    MixerController(MixerEngine& engine, PluginHost& host, const juce::File& dataFolder)
        : engine_(engine), host_(host), folder_(dataFolder), marker_(dataFolder)
    {
        folder_.createDirectory();
        // 最初はセンド 0 本。内蔵リバーブと同じ名前のものが 2 つあると迷うため（仕様書 5.11）
        for (auto& s : sends_)
            s = {};
        engine_.params.sendAmount[0][0].store(0.0f);
        for (auto& fx : engine_.params.stripFx) {
            fx.reverbOn.store(false);
            fx.reverbAmount.store(kReverbStartAmount);   // 入れたらすぐ聞こえる強さ（仕様書 2.97）
        }
        // 声の内蔵リミッターは最初から ON（仕様書 2.97・2026-11-15 ゆるいこ「声の内蔵リミッターを初期ONに」）。足した列は OFF のまま
        for (int s = 0; s < kVoiceStrips; ++s)
            engine_.params.stripFx[static_cast<size_t>(stripFxOfVoice(s))].limiterOn.store(true);
        savedParams_ = captureSaveParams();
        refreshSaves();
    }

    // 音を止めてから破棄する
    ~MixerController()
    {
        for (int c = 0; c < kColumns; ++c)
            engine_.setChainBeforeStart(static_cast<Column>(c), nullptr);
    }

    CrashMarker& marker() { return marker_; }

    void setFormat(double sampleRate, int maxBlock)
    {
        sampleRate_ = sampleRate;
        maxBlock_ = maxBlock;
    }

    const std::vector<std::shared_ptr<VstSlot>>& slots(Column col) const { return columns_[index(col)].slots; }

    // --- 並びの操作 ---------------------------------------------------------

    std::shared_ptr<VstSlot> addPlugin(Column col, const juce::PluginDescription& d, juce::String& error, int atIndex = -1)
    {
        auto slot = std::make_shared<VstSlot>();
        slot->description = d;
        loadInto(*slot, error);
        auto& v = columns_[index(col)].slots;
        if (atIndex < 0 || atIndex >= static_cast<int>(v.size()))
            v.push_back(slot);
        else
            v.insert(v.begin() + atIndex, slot);
        rebuild(col);
        return slot;
    }

    void removeSlot(Column col, int i)
    {
        auto& c = columns_[index(col)];
        auto& v = c.slots;
        if (i < 0 || i >= static_cast<int>(v.size()))
            return;
        // 内蔵フィルタより上の VST を外したら、内蔵フィルタも 1 つ上がる（仕様書 2.19）
        if (i < c.filterAt)
            --c.filterAt;
        v.erase(v.begin() + i);
        rebuild(col);
    }

    // --- 内蔵フィルタの位置（仕様書 5.9・2.19）-------------------------------------------

    // 内蔵フィルタがある列か。声の列と入力の列だけ
    bool hasFilter(Column col) const
    {
        if (col == Column::Voice || col == Column::VoiceRight)
            return true;
        for (int i = 0; i < kMaxSends; ++i)
            if (sendColumn(i) == col)
                return sends_[static_cast<size_t>(i)].exists && sends_[static_cast<size_t>(i)].kind == SlotInput;
        return false;
    }

    // 内蔵フィルタの上にある VST の本数。VST の欄では内蔵フィルタの行の番号になる。内蔵フィルタのない列は −1
    int filterAt(Column col) const
    {
        if (!hasFilter(col))
            return -1;
        const auto& c = columns_[index(col)];
        return juce::jlimit(0, static_cast<int>(c.slots.size()), c.filterAt);
    }

    // VST と内蔵フィルタを合わせた行の番号で並べ替える。内蔵フィルタのない列は VST だけの並べ替えと同じ
    void moveRow(Column col, int from, int to)
    {
        const int at = filterAt(col);
        if (at < 0) {
            moveSlot(col, from, to);
            return;
        }
        auto& c = columns_[index(col)];
        const int rows = static_cast<int>(c.slots.size()) + 1;
        if (!juce::isPositiveAndBelow(from, rows) || !juce::isPositiveAndBelow(to, rows) || from == to)
            return;
        // 空のところが内蔵フィルタ
        std::vector<std::shared_ptr<VstSlot>> items(c.slots.begin(), c.slots.end());
        items.insert(items.begin() + at, nullptr);
        auto moved = items[static_cast<size_t>(from)];
        items.erase(items.begin() + from);
        items.insert(items.begin() + to, moved);
        std::vector<std::shared_ptr<VstSlot>> slots;
        int newAt = 0;
        for (auto& s : items) {
            if (s == nullptr)
                newAt = static_cast<int>(slots.size());
            else
                slots.push_back(s);
        }
        c.slots = std::move(slots);
        c.filterAt = newAt;
        rebuild(col);
    }

    void moveSlot(Column col, int from, int to)
    {
        auto& v = columns_[index(col)].slots;
        if (from < 0 || from >= static_cast<int>(v.size()) || to < 0 || to >= static_cast<int>(v.size()) || from == to)
            return;
        auto s = v[static_cast<size_t>(from)];
        v.erase(v.begin() + from);
        v.insert(v.begin() + to, s);
        rebuild(col);
    }

    // ON/OFF は音を切らない（仕様書 4.1）。並びは作り直さない
    void setSlotOn(Column col, int i, bool on)
    {
        auto& v = columns_[index(col)].slots;
        if (i < 0 || i >= static_cast<int>(v.size()))
            return;
        v[static_cast<size_t>(i)]->on.store(on);
        markDirty();
    }

    // 「未読み込み」の行を読み込む（仕様書 9.4）
    bool loadSlot(Column col, int i, juce::String& error)
    {
        auto& v = columns_[index(col)].slots;
        if (i < 0 || i >= static_cast<int>(v.size()))
            return false;
        const auto old = v[static_cast<size_t>(i)];
        // 音のスレッドが読んでいる行を書き換えないように、新しい行を作って差し替える
        auto fresh = std::make_shared<VstSlot>();
        fresh->rowId = old->rowId;   // 同じ行のまま読み込むだけ。「＊」の見分けでは同じ行として数える
        fresh->description = old->description;
        fresh->pendingState = old->pendingState;
        fresh->on.store(old->on.load());
        fresh->keySource.store(old->keySource.load());
        const bool ok = loadInto(*fresh, error);
        // 別の版の VST などで入力がなくなっていたら「なし」にする（起動の読み込みと同じ）
        if (fresh->status == VstSlot::Status::Loaded && !fresh->sideActive())
            fresh->keySource.store(KeyNone);
        // 「未読み込み」の行を読み込むのは変更ではない（0.30 の検査）
        if (old->hasBaseline())
            fresh->takeBaseline();
        // 読み込みの間に VST が持ち主なしの窓を出すと、その間に行を消したり並べ替えたりできる。最初に覚えた番号へ書くと、
        // 押していない隣の VST を上書きするか配列の外へ書くので、もとの行を探し直して入れ替える。消えていたら読んだ VST は捨てる（最終チェック 1 回目の B1）
        auto& now = columns_[index(col)].slots;
        const auto at = std::find(now.begin(), now.end(), old);
        if (at == now.end())
            return false;
        *at = fresh;
        rebuild(col);
        return ok;
    }

    // --- サイドチェイン（仕様書 9.5）--------------------------------------------

    // この音を選ぶのに読み込み直しが要るか。最初は無効の入力を有効にするときだけ
    bool slotKeyNeedsReload(Column col, int i, int source) const
    {
        const auto& v = columns_[index(col)].slots;
        if (i < 0 || i >= static_cast<int>(v.size()))
            return false;
        const auto& s = v[static_cast<size_t>(i)];
        return source != KeyNone && s->status == VstSlot::Status::Loaded && !s->sideActive();
    }

    // 有効にするには VST を読み込み直して、その列を 6.3 のとおり入れ替える。入力を無効へ戻すと落ちる VST があったので、
    // 「なし」へ戻すときは無音を渡すだけにする
    bool setSlotKey(Column col, int i, int source, juce::String& error)
    {
        auto& v = columns_[index(col)].slots;
        if (i < 0 || i >= static_cast<int>(v.size()))
            return false;
        const auto slot = v[static_cast<size_t>(i)];
        if (!slotKeyNeedsReload(col, i, source)) {
            slot->keySource.store(source);
            markDirty();
            return true;
        }
        auto fresh = std::make_shared<VstSlot>();
        fresh->description = slot->description;
        // 窓を開いていなければ読み込んだ中身を引き継ぐ。今の中身を渡すと、中身を受け付けなかった VST の初期の中身が残った（最終チェック 1 回目の C6）
        fresh->pendingState = slot->savedState();
        fresh->on.store(slot->on.load());
        fresh->keySource.store(source);
        const bool ok = loadInto(*fresh, error);
        if (!ok) {
            // 読み込めなければ今の VST のまま続ける
            return false;
        }
        if (!fresh->sideActive()) {
            error = lang::tr("この VST はサイドチェインの入力を有効にできませんでした");
            return false;
        }
        // 読み込みの間に行が消えたり動いたりしても、別の行を上書きしない（最終チェック 1 回目の B1・loadSlot と同じ）
        auto& now = columns_[index(col)].slots;
        const auto at = std::find(now.begin(), now.end(), slot);
        if (at == now.end())
            return false;
        *at = fresh;
        rebuild(col);
        return true;
    }

    // --- センド（仕様書 5.6）-------------------------------------------------------

    const SendState& send(int i) const { return sends_[static_cast<size_t>(i)]; }

    // アプリの列で受け取るアプリ（仕様書 2.114）。鍵が空なら選ばない
    void setSlotApp(int i, const juce::String& key, const juce::String& name)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends))
            return;
        auto& s = sends_[static_cast<size_t>(i)];
        if (!s.exists || s.kind != SlotApp || (s.appKey == key && s.appName == name))
            return;
        s.appKey = key;
        s.appName = name;
        slotsEdited();
    }

    int addSend() { return addSlot(SlotSend); }

    // 今ある列の置き場の番号を、画面の並びの順に返す（仕様書 10.1）
    std::vector<int> slotOrder() const
    {
        std::vector<int> list;
        for (int i = 0; i < kMaxSends; ++i)
            if (sends_[static_cast<size_t>(i)].exists)
                list.push_back(i);
        std::stable_sort(list.begin(), list.end(), [this](int a, int b) { return sends_[static_cast<size_t>(a)].order < sends_[static_cast<size_t>(b)].order; });
        return list;
    }

    // 列を position 番目へ動かす。音の経路は変わらない
    void moveSlotColumn(int slot, int position)
    {
        auto list = slotOrder();
        const auto before = list;
        const auto at = std::find(list.begin(), list.end(), slot);
        if (at == list.end())
            return;
        list.erase(at);
        list.insert(list.begin() + juce::jlimit(0, static_cast<int>(list.size()), position), slot);
        // 同じ位置へ落としただけなら何も変えない。番号の振り直しで ＊ を付けない
        if (list == before)
            return;
        for (size_t i = 0; i < list.size(); ++i)
            sends_[static_cast<size_t>(list[i])].order = static_cast<int>(i) + 1;
        markDirty();
    }

    // 列の中身が変わったときに呼ぶ。音を受け取る先とポン出しの音は本体の側が持つ
    std::function<void()> onSlotsChanged;

    // 足した置き場の番号を返す。いっぱいなら −1（仕様書 5.10）
    int addSlot(int kind)
    {
        if (kind == SlotOutput)
            kind = SlotInput;   // 出力の列はやめた（仕様書 2.80）
        if (kind == SlotJukebox && jukeboxSlot() >= 0)
            return -1;   // 1 本だけ（仕様書 5.7）
        for (int i = 0; i < kMaxSends; ++i) {
            auto& s = sends_[static_cast<size_t>(i)];
            if (s.exists)
                continue;
            s = {};
            s.exists = true;
            s.kind = kind;
            s.padOverlap = kind == SlotPad;   // 効果音は最初は「重ねて再生」（仕様書 2.137）
            s.name = nextSlotName(kind);
            s.order = 1;
            for (int k = 0; k < kMaxSends; ++k)
                if (k != i && sends_[static_cast<size_t>(k)].exists)
                    s.order = juce::jmax(s.order, sends_[static_cast<size_t>(k)].order + 1);
            auto& p = engine_.params;
            p.slotKind[static_cast<size_t>(i)].store(engineSlotKind(kind));
            clearSlotRouting(i);
            // 前にこの番号のトラックを聞かせていた VST の行は「なし」にする。足したトラックの音を、選んでいない VST に聞かせない（仕様書 2.146）
            clearKeysFrom(KeySend1 + i);
            // 足したらすぐ聞こえる形にする。センドは VST を挿せばエコーが出る（仕様書 5.10）
            const float fromVoice = kind == SlotSend ? 0.25118864f : 0.0f;   // −12 dB
            p.sendAmount[0][static_cast<size_t>(i)].store(fromVoice);
            p.sendAmount[1][static_cast<size_t>(i)].store(p.voiceSplit.load() ? fromVoice : 0.0f);
            p.sendReturn[static_cast<size_t>(i)].store(1.0f);
            p.sendMutes[static_cast<size_t>(i)].store(false);
            const auto point = static_cast<size_t>(sendReturnPoint(i));
            p.monitorOn[point].store(true);
            p.monitorGain[point].store(1.0f);
            p.slotEqOn[static_cast<size_t>(i)].store(kind == SlotPad || kind == SlotApp);
            // EQ と VST で大きくなった分を止める。clearSlotRouting が切った後で入れる
            p.stripFx[static_cast<size_t>(stripFxOfSlot(i))].limiterOn.store(false);
            // アプリの列（仕様書 2.114）。内蔵 EQ と内蔵リミッターは最初から ON（ゆるいこ「Discordの音を入れるなら音割れの可能性もある」）。
            // モニターは最初は OFF（アプリの音は Windows からも聞こえていて、二重に聞こえるため）
            if (kind == SlotApp) {
                p.stripFx[static_cast<size_t>(stripFxOfSlot(i))].limiterOn.store(true);
                p.monitorOn[point].store(false);
            }
            if (kind == SlotJukebox) {
                songs_ = {};
                p.bgmGain.store(0.25118864f);   // −12 dB
                // 足したときの BGM の詳細設定（仕様書 2.136）。順に・常に・フェード 2 秒ずつ・クロスフェード ON
                p.bgmAuto.store(false);
                p.bgmOneLoop.store(false);
                p.bgmFadeIn.store(BgmPlayer::kDefaultFadeSeconds);
                p.bgmFadeOut.store(BgmPlayer::kDefaultFadeSeconds);
                p.bgmCrossfade.store(true);
                p.bgmEqOn.store(true);
                p.bgmMute.store(false);
                p.monitorOn[BgmOut].store(true);
                p.monitorGain[BgmOut].store(1.0f);
            }
            folded_[static_cast<size_t>(foldIdOfSend(i))] = false;
            colours_[static_cast<size_t>(foldIdOfSend(i))] = defaultColourOfKind(kind);   // 足した種類の初期の色（仕様書 2.147）
            columns_[index(sendColumn(i))].filterAt = 0;
            markDirty();
            if (onSlotsChanged)
                onSlotsChanged();
            return i;
        }
        return -1;
    }

    void removeSend(int i)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends) || !sends_[static_cast<size_t>(i)].exists)
            return;
        const bool wasJukebox = sends_[static_cast<size_t>(i)].kind == SlotJukebox;
        sends_[static_cast<size_t>(i)] = {};
        colours_[static_cast<size_t>(foldIdOfSend(i))] = -1;
        auto& p = engine_.params;
        p.slotEqOn[static_cast<size_t>(i)].store(false);
        if (wasJukebox) {
            songs_ = {};
            if (onSongsChanged)
                onSongsChanged(false);
        }
        p.slotKind[static_cast<size_t>(i)].store(SlotSend);
        clearSlotRouting(i);
        p.sendAmount[0][static_cast<size_t>(i)].store(0.0f);
        p.sendAmount[1][static_cast<size_t>(i)].store(0.0f);
        // ミュートは音が消えてから解く。先に解くと、絞っている間の音が配信へ漏れる
        clearMutesAt_ = juce::Time::getMillisecondCounterHiRes() + 500.0;
        p.monitorOn[static_cast<size_t>(sendReturnPoint(i))].store(false);
        clearKeysFrom(KeySend1 + i);
        const auto col = sendColumn(i);
        columns_[index(col)].slots.clear();
        columns_[index(col)].filterAt = 0;
        rebuild(col);
        if (onSlotsChanged)
            onSlotsChanged();
    }

    // 保存した機材と今の機材が違えば、同じ番号でも別の音になる。推測で別の入力へ移さず、選び直してもらう（仕様書 5.10）
    // 保存から読む ASIO の番号の上限（v0.34 の検査 2 回目）。1024 本を超える機材はない
    static constexpr int kChannelLimit = 1023;

    static bool slotInputFits(const SendState& s, const juce::String& driver)
    {
        return s.asioDriver.isEmpty() || s.asioDriver == driver;
    }

    // 入力の列が受け取る音（仕様書 5.10）。channel が −1 で何も受け取らない
    void setSlotInputAsio(int i, int channel, bool stereo, const juce::String& driver = {})
    {
        auto& s = sends_[static_cast<size_t>(i)];
        s.asioChannel = channel;
        s.asioDriver = driver;
        s.asioStereo = stereo;
        s.winInput.clear();   // ASIO の入力か「なし」を選んだ（仕様書 2.142）
        s.winInputName.clear();
        slotsEdited();
    }

    // 別の入力で Windows の入力デバイスを受け取る（仕様書 2.142）。ASIO の入力は外す
    void setSlotInputWindows(int i, const juce::String& id, const juce::String& name)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends))
            return;
        auto& s = sends_[static_cast<size_t>(i)];
        s.asioChannel = -1;
        s.asioDriver.clear();
        s.asioStereo = false;
        s.winInput = id;
        s.winInputName = name;
        slotsEdited();
    }

    // 別の入力のずれ調整（仕様書 2.142）。−300〜＋300 ms に収める
    static constexpr int kTrimLimitMs = 300;
    void setSlotTrim(int i, int ms)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends))
            return;
        auto& s = sends_[static_cast<size_t>(i)];
        const int value = juce::jlimit(-kTrimLimitMs, kTrimLimitMs, ms);
        if (!s.exists || s.kind != SlotInput || s.trimMs == value)
            return;
        s.trimMs = value;
        slotsEdited();
    }

    void setPadKey(int i, int pad, unsigned modifiers, unsigned key)
    {
        sends_[static_cast<size_t>(i)].padKeys[static_cast<size_t>(pad)] = {modifiers, key};
        slotsEdited();
    }

    // 再生中に同じ行を押したとき（仕様書 2.126）。false は再生停止・true は重ねて再生
    void setPadOverlap(int i, bool overlap)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends) || !sends_[static_cast<size_t>(i)].exists || sends_[static_cast<size_t>(i)].padOverlap == overlap)
            return;
        sends_[static_cast<size_t>(i)].padOverlap = overlap;
        engine_.pads(i).setOverlap(overlap);
        slotsEdited();
    }

    // 出力する場所（仕様書 2.62）。endpoint も asio もなしで配信に流れる音へ戻す
    void setSlotTarget(int i, const juce::String& endpoint, int asio, const juce::String& driver, const juce::String& name)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends) || !sends_[static_cast<size_t>(i)].exists)
            return;
        auto& s = sends_[static_cast<size_t>(i)];
        s.toEndpoint = asio >= 0 ? juce::String() : endpoint;
        s.toAsio = asio >= 0 ? asio : -1;
        s.toDriver = asio >= 0 ? driver : juce::String();
        s.toName = endpoint.isNotEmpty() || asio >= 0 ? name : juce::String();
        slotsEdited();
    }

    // ジュークボックスのキー（仕様書 2.63）
    void setBgmKey(int k, unsigned modifiers, unsigned key)
    {
        const int i = jukeboxSlot();
        if (i < 0 || !juce::isPositiveAndBelow(k, kBgmKeys))
            return;
        sends_[static_cast<size_t>(i)].bgmKeys[static_cast<size_t>(k)] = {modifiers, key};
        slotsEdited();
    }

    // 列のミュート（which 0）と内蔵リバーブ（which 1）とモニターの行（which 2）のホットキー（仕様書 2.30・2.52）
    void setSlotKey(int i, int which, unsigned modifiers, unsigned key)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends) || !sends_[static_cast<size_t>(i)].exists)
            return;
        auto& s = sends_[static_cast<size_t>(i)];
        (which == 0 ? s.muteKey : which == 1 ? s.reverbKey : s.monitorKey) = {modifiers, key};
        slotsEdited();
    }

    // センドの送る元を選ぶ（仕様書 2.28）。source が -1 なら声、0 以上なら入力の列の置き場
    void setSendSource(int send, int source, bool on)
    {
        if (!juce::isPositiveAndBelow(send, kMaxSends))
            return;
        auto& s = sends_[static_cast<size_t>(send)];
        if (!s.exists || s.kind != SlotSend)
            return;
        auto& p = engine_.params;
        const auto k = static_cast<size_t>(send);
        if (source < 0) {
            if (s.fromVoice == on)
                return;
            s.fromVoice = on;
            for (int v = 0; v < kVoiceStrips; ++v) {
                auto& amount = p.sendAmount[static_cast<size_t>(v)][k];
                auto& keep = s.keepVoice[static_cast<size_t>(v)];
                if (on) {
                    // 右の列は左右別のときだけ使う
                    const bool used = v == 0 || p.voiceSplit.load();
                    amount.store(used ? (keep > 0.0f ? keep : kSendStartAmount) : 0.0f);
                } else {
                    keep = amount.load();
                    amount.store(0.0f);
                }
            }
        } else {
            if (!juce::isPositiveAndBelow(source, kMaxSends) || source == send)
                return;
            const auto i = static_cast<size_t>(source);
            if (!sends_[i].exists || sends_[i].kind != SlotInput || s.fromSlot[i] == on)
                return;
            s.fromSlot[i] = on;
            auto& amount = p.inputSendAmount[i][k];
            if (on) {
                amount.store(s.keepSlot[i] > 0.0f ? s.keepSlot[i] : kSendStartAmount);
            } else {
                s.keepSlot[i] = amount.load();
                amount.store(0.0f);
            }
        }
        slotsEdited();
    }

    void setPadFile(int i, int pad, const juce::String& path)
    {
        sends_[static_cast<size_t>(i)].padFiles[static_cast<size_t>(pad)] = path;
        slotsEdited();
    }

    void renameSend(int i, const juce::String& name)
    {
        if (!juce::isPositiveAndBelow(i, kMaxSends) || !sends_[static_cast<size_t>(i)].exists)
            return;
        sends_[static_cast<size_t>(i)].name = name.substring(0, 100);   // 読み込みと同じ上限
        markDirty();
    }

    // --- 声の「1 つ」と「左右別」（仕様書 5.5）-------------------------------------

    void setVoiceSplit(bool split)
    {
        auto& p = engine_.params;
        if (p.voiceSplit.load() == split)
            return;
        if (split) {
            // 今の VST と音量は左へ引き継ぐ。右は空で 0 dB から始める
            p.voiceFaders[1].store(1.0f);
            // ミュート中に左右別にしても、右の列の音を出さない（仕様書 5.5）
            p.voiceMutes[1].store(p.voiceMutes[0].load());
            p.voiceMutesOther[1].store(p.voiceMutesOther[0].load());   // 配信以外の側も同じ（仕様書 2.115）
            p.pan[0].store(-1.0f);
            p.pan[1].store(1.0f);
            for (auto& amount : p.sendAmount[1])
                amount.store(0.0f);
            folded_[static_cast<size_t>(foldIdOfVoice(1))] = false;
        } else {
            // どちらかをミュートしていたら「1 つ」でもミュートのまま。勝手に音を出さない（仕様書 5.5）
            if (p.voiceMutes[1].load())
                p.voiceMutes[0].store(true);
            if (p.voiceMutesOther[1].load())
                p.voiceMutesOther[0].store(true);   // 配信以外の側も同じ決まり（仕様書 2.115）
            // 先に知らせる。音のスレッドは右の声が止まるまで右のミュートを解かない（0.30 の検査 D9）
            p.voiceSplit.store(false);
            p.voiceMutes[1].store(false);
            p.voiceMutesOther[1].store(false);
            clearKeysFrom(KeyRightPre);
            clearKeysFrom(KeyRightPost);
        }
        columns_[index(Column::VoiceRight)].slots.clear();
        columns_[index(Column::VoiceRight)].filterAt = 0;   // 残すと次の左右別の空の列へ前の位置が保存された（0.31 の検査）
        p.voiceSplit.store(split);
        rebuild(Column::VoiceRight);
    }

    // 列を短く絞ってからつなぎ直す。PC の音の流し方を変えるときに使う（仕様書 7.5）
    void duckColumn(Column col) { rebuild(col); }

    // --- ジュークボックス（仕様書 5.7）-------------------------------------------------

    using Songs = std::array<juce::String, kJukeboxSongs>;

    // 曲の一覧が変わったときに呼ぶ。replaced はセーブデータを読んで入れ替わったとき。音を読むのは本体の側
    std::function<void(bool replaced)> onSongsChanged;

    const Songs& songs() const { return songs_; }

    // ジュークボックスの置き場の番号。なければ −1
    int jukeboxSlot() const
    {
        for (int i = 0; i < kMaxSends; ++i)
            if (sends_[static_cast<size_t>(i)].exists && sends_[static_cast<size_t>(i)].kind == SlotJukebox)
                return i;
        return -1;
    }

    void setSong(int row, const juce::String& path)
    {
        auto& song = songs_[static_cast<size_t>(row)];
        if (path == song)
            return;
        song = path;
        markDirty();
        if (onSongsChanged)
            onSongsChanged(false);
    }

    // --- 畳む（仕様書 10.1）---------------------------------------------------------

    bool isFolded(int id) const { return juce::isPositiveAndBelow(id, kFoldCount) && folded_[static_cast<size_t>(id)]; }

    // --- 列の色（仕様書 2.40）--------------------------------------------------------

    int trackColour(int id) const { return juce::isPositiveAndBelow(id, kColourIds) ? colours_[static_cast<size_t>(id)] : -1; }

    // トラックの色の初期値（仕様書 2.147）。番号は 2.40 の 12 色（0 赤・1 橙・2 黄・4 緑・6 水色・7 青・8 藍・9 紫・10 桃）
    static int defaultColourOfKind(int kind)
    {
        switch (kind) {
        case SlotJukebox: return 6;   // BGM は水色
        case SlotPad: return 1;       // 効果音は橙（お任せ・余った色）
        case SlotApp: return 8;       // アプリは藍（青紫に一番近い）
        case SlotInput:
        case SlotOutput: return 10;   // 別の入力は桃（赤紫に一番近い）
        default: return 9;            // センドは紫（お任せ・余った色）
        }
    }
    int defaultColourOf(int id) const
    {
        if (id == foldIdOfVoice(0) || id == foldIdOfVoice(1))
            return 0;   // マイクは赤（左右別のときは右も）
        if (id == kOkeColour)
            return 2;   // PC の音は黄
        if (id == kOkeColour + 1)
            return 7;   // 配信の音は青
        if (id == kOkeColour + 2)
            return 4;   // モニターは緑
        if (juce::isPositiveAndBelow(id - kVoiceStrips, kMaxSends)) {
            const auto& s = sends_[static_cast<size_t>(id - kVoiceStrips)];
            return s.exists ? defaultColourOfKind(s.kind) : -1;
        }
        return -1;
    }

    void setTrackColour(int id, int colour)
    {
        if (!juce::isPositiveAndBelow(id, kColourIds))
            return;
        colours_[static_cast<size_t>(id)] = juce::isPositiveAndBelow(colour, kColourChoices) ? colour : -1;
        markDirty();   // 名前と同じく、セーブデータに「＊」が付く
    }

    // 配信に流す音のフェーダーのロック（仕様書 2.92）。セーブデータに残り、「＊」が付く
    bool masterLocked() const { return masterLocked_; }
    void setMasterLocked(bool locked)
    {
        masterLocked_ = locked;
        markDirty();
    }

    void setFolded(int id, bool folded)
    {
        if (!juce::isPositiveAndBelow(id, kFoldCount))
            return;
        folded_[static_cast<size_t>(id)] = folded;
        markDirty();   // 残すが「＊」は付けない（仕様書 11.1）
    }

    // --- 音との受け渡し -------------------------------------------------------

    // 音を動かす前に、今の並びを音の処理へ渡す
    void applyBeforeStart()
    {
        for (int c = 0; c < kColumns; ++c) {
            auto& col = columns_[static_cast<size_t>(c)];
            col.rebuildWaiting = false;
            col.owned.clear();
            col.current = std::make_unique<VstChain>(col.slots, std::max(0, filterAt(static_cast<Column>(c))));
            engine_.setChainBeforeStart(static_cast<Column>(c), col.current.get());
        }
    }

    void setAudioRunning(bool running) { audioRunning_ = running; }

    // 定期的に呼ぶ。手放された並びを破棄し、待っていた入れ替えを進め、保存の時刻を見る
    void pump(double nowSeconds)
    {
        now_ = nowSeconds;
        takeSaveResults();
        if (clearMutesAt_ > 0.0 && juce::Time::getMillisecondCounterHiRes() >= clearMutesAt_) {
            clearMutesAt_ = 0.0;
            for (int i = 0; i < kMaxSends; ++i)
                if (!sends_[static_cast<size_t>(i)].exists)
                    engine_.params.sendMutes[static_cast<size_t>(i)].store(false);
            if (jukeboxSlot() < 0)
                engine_.params.bgmMute.store(false);
        }
        if (audioRunning_) {
            for (int c = 0; c < kColumns; ++c) {
                auto& col = columns_[static_cast<size_t>(c)];
                const auto colId = static_cast<Column>(c);
                if (auto* retired = engine_.takeRetiredChain(colId)) {
                    auto it = std::find_if(col.owned.begin(), col.owned.end(), [&](const auto& p) { return p.get() == retired; });
                    if (it != col.owned.end())
                        col.owned.erase(it);
                }
                if (col.rebuildWaiting && !engine_.isSwapInProgress(colId))
                    startSwap(colId);
            }
        }
        // ミュートはボタン・ホットキー・休憩のどこから変わっても残す。「＊」は付けない（仕様書 11 章）
        const auto mutes = currentMutes();
        if (mutes != lastMutes_) {
            lastMutes_ = mutes;
            markDirty();
        }
        for (auto& col : columns_)
            for (auto& s : col.slots)
                vstChanged_ = s->takeChanged() || vstChanged_;
        if (vstChanged_ && nowSeconds - lastVstSaveAt_ >= kVstSaveIntervalSeconds) {
            vstChanged_ = false;
            lastVstSaveAt_ = nowSeconds;
            markDirty();
        }
        // 読み込みの直後は VST が自分で中身を整えることがあるので、落ち着いてから「＊」の基準にする
        if (baselinePending_) {
            if (baselineAt_ < 0.0) {
                baselineAt_ = nowSeconds + kVstSettleSeconds;
            } else if (nowSeconds >= baselineAt_) {
                // 待っている間に人が動かした行は変更のまま残す。VST が自分で動かす中身だけを基準へ吸収する（0.31 の検査）。
                // 形の基準は読み込んだときの値に戻す。前は「＊」を外れないものにしていて、元の形に戻しても消えなかった（v0.34 の検査 2 回目）。
                // 書き直しも頼む。頼まないと「＊」が付かないまま保存されていて、落ちると次の起動で消えた（v0.34 の検査 1 回目）
                const bool changed = structureHash() != structureAtBaseline_;
                takeSlotBaselines();
                savedStructure_ = structureAtBaseline_;
                slotsModified_ = changed;
                baselinePending_ = false;
                if (changed)
                    markDirty();
            }
        }
        if (dirty_ && nowSeconds - dirtySince_ >= kSaveDelaySeconds) {
            // 大きすぎる中身でメモリが足りないときなど。投げると毎回ここで止まり、時計の残りの処理も飛ぶ
            bool saved = false;
            try {
                saved = save();
            } catch (...) {
                AppLog::instance().write("saving threw");
            }
            if (saved) {
                dirty_ = false;   // 書けたかは保存の係の結果で見る（takeSaveResults）
            } else {
                // 少し間をあけて試す。毎秒試すと、失敗するたびに画面が止まる
                AppLog::instance().write("session could not be saved");
                dirtySince_ = nowSeconds + kSaveRetrySeconds;
                saveFailing_ = true;
            }
        }
    }

    bool isBusy() const
    {
        for (int c = 0; c < kColumns; ++c) {
            const auto colId = static_cast<Column>(c);
            if (columns_[static_cast<size_t>(c)].rebuildWaiting || engine_.isSwapInProgress(colId))
                return true;
        }
        return false;
    }

    // レートやバッファが変わったとき（仕様書 3.1）。音は止まっている前提
    void reconfigure(double sampleRate, int maxBlock)
    {
        setFormat(sampleRate, maxBlock);
        for (auto& col : columns_)
            for (auto& s : col.slots)
                s->reconfigure(sampleRate, maxBlock);
    }

    // 音の処理が止まったとき、VST の中で止まっているならその名前を返す（仕様書 4.2）
    static juce::String stalledPluginName()
    {
        const auto* s = VstSlot::currentlyProcessing().load(std::memory_order_relaxed);
        return s != nullptr ? s->description.name : juce::String();
    }

    // 行の番号から VST の名前（仕様書 2.85）。画面のスレッドから。もう外した行なら空
    juce::String pluginNameOfRow(juce::uint32 row) const
    {
        if (row == 0)
            return {};
        for (const auto& col : columns_)
            for (const auto& s : col.slots)
                if (s->rowId == row)
                    return s->description.name;
        return {};
    }

    // --- 保存（仕様書 11 章）------------------------------------------------

    juce::File sessionFile() const { return folder_.getChildFile("session.xml"); }
    juce::File backupFile() const { return folder_.getChildFile("session.backup.xml"); }

    // 保存に残すミュートを返す。休憩を知っている画面の側が渡す。なければ今のミュートを残す
    std::function<MuteState()> mutesToKeep;

    // 音量やボタンが変わったときに画面から呼ぶ。1 秒後に保存する
    void markDirty()
    {
        if (!dirty_) {
            dirty_ = true;
            dirtySince_ = now_;
        }
    }

    bool isDirty() const { return dirty_; }

    bool save()
    {
        // 起動のときに開けなかった session.xml を、読めなかった中身で置き換えない（0.31 の検査）
        if (sessionLocked_)
            return false;
        // VST の中身は 1 回だけ読む。前は保存と「＊」の比べで 2 回読んでいて、重い VST では保存のたびに画面が止まった（最適化・2026-11-12）
        std::vector<juce::MemoryBlock> states;
        auto xml = createSessionXml(&states);
        updateSlotsModified(&states);
        // どのセーブデータを開いているかと「＊」も残す（仕様書 11.1）
        xml->setAttribute("saveName", currentSave_);
        xml->setAttribute("saveModified", isSaveModified());
        const auto text = xml->toString();
        const auto hash = text.hashCode64();
        const auto file = sessionFile();
        // 中身が同じなら書かない。同じものを書くと「1 つ前の保存」も同じになってしまう。書き待ちと同じでも書かない
        if (hash == lastSubmittedHash_ && (writer_.busyWith(file) || file.existsAsFile())) {
            // 書けなかった後に中身が前に書けたものへ戻ったときは、ファイルはもう今の中身なので「保存できません」を消す（検査の指摘）
            if (hash == lastSavedHash_ && !writer_.busyWith(file))
                saveFailing_ = false;
            return true;
        }
        // 書くのは保存の係（仕様書 2.124）。ディスクが詰まっても画面が止まらない。
        // 読めなかった session.xml で「1 つ前の保存」を潰さない（0.30 の検査）。途中で落ちても session.xml か backup のどちらかが残る
        writer_.submit({file, text, sessionReadable_ ? backupFile() : juce::File(), hash});
        lastSubmittedHash_ = hash;
        return true;
    }

    // 保存の係の結果を受け取る（仕様書 2.124）。画面のスレッドの時計から。session.xml 以外は onSaveResult へ渡す
    std::function<void(const SaveWriter::Result&)> onSaveResult;
    void takeSaveResults()
    {
        for (const auto& r : writer_.take()) {
            if (r.file != sessionFile()) {
                if (onSaveResult)
                    onSaveResult(r);
                continue;
            }
            if (r.ok) {
                lastSavedHash_ = r.tag;
                sessionReadable_ = true;
                saveFailing_ = false;
            } else {
                AppLog::instance().write("session could not be saved");
                saveFailing_ = true;
                // 新しい書き待ちがなければ、少し間をあけて書き直す（毎秒試すとディスクを叩き続ける）
                if (!writer_.busyWith(sessionFile())) {
                    lastSubmittedHash_ = lastSavedHash_;
                    dirty_ = true;
                    dirtySince_ = now_ + kSaveRetrySeconds;
                }
            }
        }
    }

    // 書き待ちを全部書き終えるまで待つ（閉じるとき・Windows が終わるとき）。結果も受け取る
    bool flushSaves(int timeoutMs = 10000)
    {
        const bool done = writer_.flushAll(timeoutMs);
        takeSaveResults();
        return done;
    }
    SaveWriter& saveWriter() { return writer_; }
    bool savesIdle() const { return writer_.idle(); }

    // Load は全部読み込む。Safe は読み込まずに行だけ戻す（仕様書 9.4）
    enum class LoadMode { Load, Safe };

    struct LoadReport {
        bool ok = false;
        bool usedBackup = false;
        int loaded = 0;
        int failed = 0;
        int notLoaded = 0;
    };

    LoadReport load(LoadMode mode)
    {
        LoadReport report;
        startBaseline(false);
        // 別のソフトが一瞬開いているだけのことがある。読めないのと壊れているのは別
        sessionLocked_ = !fileCanBeOpened(sessionFile());
        auto xml = readCompleteXml(sessionFile(), "UNLEASHING");
        sessionReadable_ = isValidSession(xml.get());
        if (!sessionReadable_) {
            xml = readCompleteXml(backupFile(), "UNLEASHING");
            report.usedBackup = true;
        } else {
            // 開いただけで何も変えなければ書かない。書くと「1 つ前の保存」が今のものと同じになる（0.30 の検査）
            lastSavedHash_ = sessionFile().loadFileAsString().hashCode64();
            lastSubmittedHash_ = lastSavedHash_;
        }
        if (!isValidSession(xml.get())) {
            // どちらも読めない。このまま始めると次の保存で消えるので控えを残す
            if (sessionFile().existsAsFile() && !sessionLocked_)
                sessionFile().copyFileTo(sessionFile().getSiblingFile("session.broken.xml"));
            return report;
        }
        keepOldCopy(report.usedBackup ? backupFile() : sessionFile(), *xml);
        applyParams(*xml, false);
        applySendsAndFolds(*xml);
        if (onPcSourceAtStart && xml->hasAttribute("pcDirect"))
            onPcSourceAtStart(readPcSource(*xml));
        lastMutes_ = currentMutes();
        if (onSlotsChanged)
            onSlotsChanged();
        if (onSongsChanged)
            onSongsChanged(true);
        for (int c = 0; c < kColumns; ++c)
            columns_[static_cast<size_t>(c)].slots.clear();
        auto lists = readSlots(*xml, mode, report);
        dropVstOfColumnsWithoutVst(lists);
        dropKeysToMissingTracks(lists);
        const auto filterAts = readFilterAts(*xml);
        for (int c = 0; c < kColumns; ++c) {
            columns_[static_cast<size_t>(c)].slots = std::move(lists[static_cast<size_t>(c)]);
            columns_[static_cast<size_t>(c)].filterAt = filterAts[static_cast<size_t>(c)];
        }
        currentSave_ = xml->getStringAttribute("saveName");
        const bool lost = currentSave_.isNotEmpty() && !saveFile(currentSave_).existsAsFile();
        if (lost)
            currentSave_.clear();
        startBaseline(lost || xml->getBoolAttribute("saveModified", false));
        report.ok = true;
        return report;
    }

    // --- セーブデータ（仕様書 11.1）-------------------------------------------------

    juce::File savesFolder() const { return folder_.getChildFile("saves"); }
    juce::File saveFile(const juce::String& name) const { return savesFolder().getChildFile(name + ".xml"); }
    const juce::String& currentSave() const { return currentSave_; }
    const juce::StringArray& saveNames() const { return saveNames_; }

    // 落ち着くのを待っている間（切り替えから約 2 秒）に人が変えた列も変更にする。聞かれずに切り替わって消えた（v0.34 の検査 1 回目）
    bool isSaveModified() const
    {
        return stickyModified_ || slotsModified_ || savedParams_ != captureSaveParams() || (baselinePending_ && structureHash() != structureAtBaseline_);
    }
    bool saveFailing() const { return saveFailing_; }
    bool sessionLocked() const { return sessionLocked_; }

    // 開けるようになるのを少し待つ。ファイルがないなら開けるのと同じ
    static bool fileCanBeOpened(const juce::File& file, int tries = 20)
    {
        for (int i = 0; i < tries; ++i) {
            if (!file.existsAsFile())
                return true;
            juce::FileInputStream in(file);
            if (in.openedOk())
                return true;
            juce::Thread::sleep(100);
        }
        return false;
    }

    // 今すぐ自動保存へ書く。Windows の終了のとき。書き終えるまで待つ
    void saveNow()
    {
        try {
            if (save())
                dirty_ = false;
        } catch (...) {
            AppLog::instance().write("saving threw");
        }
        flushSaves();
    }

    // 一覧を読み直して、VST の中の変更も確かめる。選ぶ欄を開く直前に呼ぶ
    void refreshSaves()
    {
        saveNames_.clear();
        for (const auto& f : savesFolder().findChildFiles(juce::File::findFiles, false, "*.xml"))
            saveNames_.add(f.getFileNameWithoutExtension());
        saveNames_.sort(true);
        updateSlotsModified();
    }

    // PC の音の流し方と再生先（仕様書 2.54）。本体の設定を写して持つ
    struct PcAppSetting {
        juce::String key, name;
        bool operator==(const PcAppSetting&) const = default;
    };
    // アプリごとの配信の音量（仕様書 2.56）。0 dB でない行だけ。0.31 までの保存にはない
    struct PcAppVolume {
        juce::String key;
        float volume = 1.0f;
        bool operator==(const PcAppVolume&) const = default;
    };
    struct PcSource {
        bool direct = false;
        juce::String endpoint, name;
        // アプリ毎の選択（仕様書 2.55）。前の版の保存には入っていないので、そのときは今のままにする
        bool appsKnown = false;
        bool appsOnly = false;
        std::vector<PcAppSetting> apps;
        std::vector<PcAppVolume> volumes;
    };
    void setPcSource(const PcSource& source) { pcSource_ = source; }
    // 起動の最初。読み込む前の基準も今の値にする。しないと案内の後ろに「＊」が出る
    void setFirstPcSource(const PcSource& source)
    {
        pcSource_ = source;
        savedParams_ = captureSaveParams();
    }
    std::function<void(const PcSource&)> onPcSourceLoaded;
    std::function<void()> onPcSourceAbsent;                  // 切り替えた先に入っていない（前の版のセーブデータ）
    std::function<void(const PcSource&)> onPcSourceAtStart;  // 起動の読み込み。流し方は変えないが、見つからなかった再生先を待ち直す
    // 保存したときの場所に VST がないときに一覧から探す（仕様書 2.54）
    std::function<bool(const juce::PluginDescription&, juce::PluginDescription&)> findMovedPlugin;

    // 調べ終わった後に、見つからなくて読めなかった行を読み直す（動かした VST）
    void retryMovedSlots()
    {
        if (!findMovedPlugin)
            return;
        for (int c = 0; c < kColumns; ++c) {
            const auto col = static_cast<Column>(c);
            // 読み込みの間に行が減っても配列の外を読まないように、先に写しの一覧を作り、読む前に番号を探し直す（最終チェック 1 回目の B1）
            const auto copies = columns_[static_cast<size_t>(c)].slots;
            for (const auto& slot : copies) {
                juce::PluginDescription moved;
                if (slot->status == VstSlot::Status::LoadFailed && !PluginHost::sourceExists(slot->description) && findMovedPlugin(slot->description, moved)) {
                    const auto& now = columns_[static_cast<size_t>(c)].slots;
                    const auto at = std::find(now.begin(), now.end(), slot);
                    if (at == now.end())
                        continue;
                    juce::String error;
                    loadSlot(col, static_cast<int>(at - now.begin()), error);
                }
            }
        }
    }

    bool canReadSave(const juce::String& name) const
    {
        const auto xml = readCompleteXml(saveFile(name), "UNLEASHING");
        return isValidSession(xml.get());
    }

    bool saveCurrent() { return currentSave_.isNotEmpty() && writeSave(currentSave_); }
    bool saveAs(const juce::String& name) { return writeSave(name); }

    // 設定をバックアップ（仕様書 2.70）。今の状態（「＊」の変更も）をセーブデータと同じ形で書き、名前・版・日時を足す。
    // 開いているセーブデータの「＊」は消さない（セーブデータへは保存していないので）
    bool writeBackup(const juce::File& file, const juce::String& appVersion)
    {
        auto xml = createSessionXml();
        xml->setAttribute("backupName", currentSave_);
        xml->setAttribute("backupVersion", appVersion);
        xml->setAttribute("backupTime", juce::Time::getCurrentTime().toISO8601(true));
        return writeTextAtomically(file, xml->toString());
    }

    // 最後まで書いてある XML だけを読む。JUCE は途中で切れたファイルも誤りなしに一部だけ読む（最初のタグの途中で切れると、
    // そこまでの値だけの形になり、残りが初期値に戻ったまま次の保存で残った・検査 2026-11-12）。
    // 書いたファイルは必ず閉じた形で終わる。子があれば閉じるタグ、なければ「/>」で終わる
    static std::unique_ptr<juce::XmlElement> readCompleteXml(const juce::File& file, const juce::String& tag)
    {
        if (!file.existsAsFile() || file.getSize() > 256 * 1024 * 1024)
            return nullptr;
        const auto text = file.loadFileAsString();
        juce::XmlDocument document(text);
        auto xml = document.getDocumentElement();
        if (xml == nullptr || document.getLastParseError().isNotEmpty() || !xml->hasTagName(tag))
            return nullptr;
        const auto end = text.trimEnd();
        const bool closed = end.endsWith("</" + tag + ">") || (xml->getNumChildElements() == 0 && end.endsWith("/>"));
        return closed ? std::move(xml) : nullptr;
    }

    // バックアップのファイルを読む。Unleashing の設定でないファイルや壊れたファイルは空
    static std::unique_ptr<juce::XmlElement> readBackupXml(const juce::File& file) { return readCompleteXml(file, "UNLEASHING"); }

    // バックアップを入れたときに伝えること（最終チェック 1 回目の D2・D5）
    struct BackupInstallReport {
        juce::StringArray refusedPlugins;   // この PC の VST の一覧になく、読み込まない VST の名前
        int networkItems = 0;               // 外したネットワークの場所（\\ で始まる場所）の数（最終チェック 1 回目の D5）
    };

    // バックアップをセーブデータとして入れる。同じ名前を上書きしてよいかは呼ぶ側が先に聞く
    bool installBackup(const juce::File& file, const juce::String& name, BackupInstallReport* report = nullptr)
    {
        auto xml = readBackupXml(file);
        if (xml == nullptr || name.isEmpty())
            return false;
        for (const auto* attribute : {"backupName", "backupVersion", "backupTime"})
            xml->removeAttribute(attribute);
        BackupInstallReport result;
        result.networkItems = dropNetworkPaths(*xml);
        checkBackupPlugins(*xml, result.refusedPlugins);
        savesFolder().createDirectory();
        if (!writeTextAtomically(saveFile(name), xml->toString()))
            return false;
        refreshSaves();
        if (report != nullptr)
            *report = result;
        return true;
    }

    // 「C:\…」の形の場所か。\\ で始まる場所（ネットワークや \\?\）と相対の場所は違う（最終チェック 1 回目の D2）。
    // JUCE の File は相対の場所を今のフォルダーから探すので、File を作る前に字で見る
    static bool isLocalAbsolutePath(const juce::String& path)
    {
#if JUCE_WINDOWS
        const auto drive = path[0];
        return path.length() >= 3 && ((drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z')) && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
#else
        return path.startsWithChar('/') && !path.startsWith("//");
#endif
    }

    // \\ か // で始まる場所か（ネットワークの場所と \\?\ の形）
    static bool isNetworkPath(const juce::String& path)
    {
        const auto separator = [](juce::juce_wchar c) { return c == '\\' || c == '/'; };
        return path.length() >= 2 && separator(path[0]) && separator(path[1]);
    }

    // 人からもらったバックアップのネットワークの場所（\\ で始まる場所）を外して、外した数を返す（最終チェック 1 回目の D5）。
    // そのまま切り替えると、曲・効果音・VST を開きにいくときに Windows がその相手へつなぎ、パスワードの手がかり（NTLM）を送った。
    // 曲は行ごと消す。効果音はキーを残して場所だけ消す。VST は場所だけ消す（続けて checkBackupPlugins が一覧から探し直す）
    static int dropNetworkPaths(juce::XmlElement& root)
    {
        int count = 0;
        for (auto* sends : root.getChildWithTagNameIterator("SENDS"))
            for (auto* send : sends->getChildWithTagNameIterator("SEND")) {
                std::vector<juce::XmlElement*> songs;
                for (auto* song : send->getChildWithTagNameIterator("SONG"))
                    if (isNetworkPath(song->getStringAttribute("path")))
                        songs.push_back(song);
                for (auto* song : songs)
                    send->removeChildElement(song, true);
                count += static_cast<int>(songs.size());
                for (auto* pad : send->getChildWithTagNameIterator("PAD"))
                    if (isNetworkPath(pad->getStringAttribute("path"))) {
                        pad->setAttribute("path", juce::String());
                        ++count;
                    }
            }
        // v0.20 までの BGM の曲（読むときにジュークボックスの 1 曲目へ移す）
        for (auto* params : root.getChildWithTagNameIterator("PARAMS"))
            if (isNetworkPath(params->getStringAttribute("bgmFile"))) {
                params->removeAttribute("bgmFile");
                ++count;
            }
        for (auto* colXml : root.getChildWithTagNameIterator("COLUMN"))
            for (auto* slotXml : colXml->getChildWithTagNameIterator("SLOT"))
                if (auto* plugin = slotXml->getFirstChildElement(); plugin != nullptr && plugin->hasTagName("PLUGIN") && isNetworkPath(plugin->getStringAttribute("file"))) {
                    plugin->setAttribute("file", juce::String());
                    ++count;
                }
        return count;
    }

    // 人からもらったバックアップの VST は、この PC で調べた一覧にあるものだけを読む（最終チェック 1 回目の D2）。
    // 書いてある場所をそのまま読むと、相手が書いた DLL がこのプロセスで動いた。一覧にない場所は名前と番号で一覧から探し直して
    // 一覧の場所に替える。それでもない VST は場所を消して「読み込めませんでした」の行にする（後で一覧に載れば retryMovedSlots が読む）。
    // \\ で始まる場所と相対の場所は、一覧と照らす前に消す
    void checkBackupPlugins(juce::XmlElement& root, juce::StringArray& refused) const
    {
        for (auto* colXml : root.getChildWithTagNameIterator("COLUMN"))
            for (auto* slotXml : colXml->getChildWithTagNameIterator("SLOT")) {
                // readSlots と同じく最初の子だけを見る。VST の形でない子は readSlots も読まない（空の行になる）
                auto* plugin = slotXml->getFirstChildElement();
                juce::PluginDescription wanted;
                if (plugin == nullptr || !wanted.loadFromXml(*plugin))
                    continue;
                const bool registeredAudioUnit =
#if JUCE_INTERNAL_HAS_AU
                    wanted.pluginFormatName == "AudioUnit" && PluginHost::isAudioUnitIdentifier(wanted.fileOrIdentifier);
#else
                    false;
#endif
                if (!registeredAudioUnit && !isLocalAbsolutePath(wanted.fileOrIdentifier))
                    wanted.fileOrIdentifier.clear();
                juce::PluginDescription listed;
                if (findMovedPlugin && findMovedPlugin(wanted, listed)) {
                    slotXml->replaceChildElement(plugin, listed.createXml().release());
                    continue;
                }
                plugin->setAttribute("file", juce::String());
                // 名前は知らせに並べる。もらったファイルの字なので、改行を除いて短くする
                const auto shown = wanted.name.removeCharacters("\r\n\t").substring(0, 100).trim();
                if (shown.isNotEmpty())
                    refused.addIfNotAlreadyThere(shown);
            }
    }

    bool renameSave(const juce::String& name)
    {
        if (currentSave_.isEmpty() || !replaceFileWith(saveFile(currentSave_), saveFile(name)))
            return false;
        currentSave_ = name;
        refreshSaves();
        markDirty();
        return true;
    }

    // 開いているものを削除する。今の音は変わらないが、今の状態はどこにも残っていないことになる
    bool deleteSave()
    {
        if (currentSave_.isEmpty() || !saveFile(currentSave_).deleteFile())
            return false;
        currentSave_.clear();
        stickyModified_ = true;
        refreshSaves();
        markDirty();
        return true;
    }

    // 読み込みの間は今の音が鳴り続ける。全部読み終えてから、全部の列を 6.3 の手順で入れ替える
    bool switchSave(const juce::String& name)
    {
        auto xml = readCompleteXml(saveFile(name), "UNLEASHING");
        if (!isValidSession(xml.get()))
            return false;
        keepOldCopy(saveFile(name), *xml);
        LoadReport report;
        auto lists = readSlots(*xml, LoadMode::Load, report);
        applyParams(*xml, true);
        applySendsAndFolds(*xml);
        // 前の版の保存には入っていないので、今のままにする
        if (onPcSourceLoaded && xml->hasAttribute("pcDirect"))
            onPcSourceLoaded(readPcSource(*xml));
        else if (onPcSourceAbsent)
            onPcSourceAbsent();
        if (onSlotsChanged)
            onSlotsChanged();
        if (onSongsChanged)
            onSongsChanged(true);
        dropVstOfColumnsWithoutVst(lists);
        dropKeysToMissingTracks(lists);
        const auto filterAts = readFilterAts(*xml);
        for (int c = 0; c < kColumns; ++c) {
            columns_[static_cast<size_t>(c)].slots = std::move(lists[static_cast<size_t>(c)]);
            columns_[static_cast<size_t>(c)].filterAt = filterAts[static_cast<size_t>(c)];
            rebuild(static_cast<Column>(c));
        }
        currentSave_ = name;
        // ミュートも切り替えた先のものにする（仕様書 2.128）。全ミュートを知っている画面の側が入れる
        switchMutes_ = readMutes(*xml);
        startBaseline(false);
        markDirty();
        return true;
    }

    // 切り替えた先のセーブデータのミュート（仕様書 2.128）。前の版のファイルで値がなければ空。一度だけ受け取る
    std::optional<MuteState> takeSwitchMutes() { return std::exchange(switchMutes_, std::nullopt); }

    static std::optional<MuteState> readMutes(const juce::XmlElement& root)
    {
        const auto* x = root.getChildByName("PARAMS");
        if (x == nullptr || !x->hasAttribute("voiceMute"))
            return std::nullopt;
        MuteState m;
        m.voice[0] = x->getBoolAttribute("voiceMute", false);
        m.voice[1] = x->getBoolAttribute("voiceMuteR", false);
        // 配信以外の側（仕様書 2.115）。前の版の保存にはないので配信の側と同じ
        m.voiceOther[0] = x->getBoolAttribute("voiceMuteOther", m.voice[0]);
        m.voiceOther[1] = x->getBoolAttribute("voiceMuteOtherR", m.voice[1]);
        m.oke = x->getBoolAttribute("okeMute", false);
        m.bgm = x->getBoolAttribute("bgmMute", false);
        m.master = x->getBoolAttribute("masterMute", false);
        if (const auto* sends = root.getChildByName("SENDS"))
            for (const auto* s : sends->getChildWithTagNameIterator("SEND")) {
                const int at = s->getIntAttribute("index", -1);
                if (juce::isPositiveAndBelow(at, kMaxSends))
                    m.sends[static_cast<size_t>(at)] = s->getBoolAttribute("mute", false);
            }
        return m;
    }

private:
    // 本体は休憩の扱いのある mutesToKeep をつなぐ。つながない試験は今の値をそのまま（集め方は Params::mutes の 1 つだけ・最終チェック 1 回目の F7）
    MuteState currentMutes() { return mutesToKeep ? mutesToKeep() : engine_.params.mutes(); }

    // 切り替えるものの値。切り替えないもの（ヘッドホン全体・配信ミュート・測定値）は入れない
    struct SaveParams {
        std::array<float, kVoiceStrips> voice{};
        float oke = 0.0f, master = 0.0f;
        bool masterLocked = true;   // 仕様書 2.92
        std::array<std::array<float, kMaxSends>, kVoiceStrips> amount{};
        std::array<float, kMaxSends> returns{};
        std::array<float, kVoiceStrips> pan{};
        bool split = false;
        bool eqOn = false;
        std::array<bool, kMonitorPointCount> monitorOn{};
        std::array<float, kMonitorPointCount> monitorGain{};
        Songs songs{};
        bool bgmAuto = false;
        float bgmGain = 0.0f;
        bool bgmOneLoop = false;
        float bgmFadeIn = 0.0f, bgmFadeOut = 0.0f;   // 仕様書 2.104
        bool bgmCrossfade = false;
        bool bgmEqOn = false;
        std::array<bool, kMaxSends> slotEq{};
        bool limiterOn = false;
        bool autoGainOn = false;   // 音量の自動調整（仕様書 2.113）
        float autoGainTarget = 0.0f, autoGainMeasured = 0.0f;
        struct Fx {
            bool on = false;
            float highPass = 0.0f, ratio = 0.0f, reduction = 0.0f, gain = 0.0f, deEss = 0.0f, reverb = 0.0f, reverbSeconds = 0.0f;
            bool reverbOn = false, limiterOn = false;
            bool highPassOn = true, expanderOn = true, compOn = true, gainOn = true, deEssOn = true;
            bool operator==(const Fx&) const = default;
        };
        std::array<Fx, kStripFxCount> fx{};
        std::array<std::array<float, kMaxSends>, kMaxSends> inputAmount{};
        // PC の音の流し方と再生先（仕様書 2.54）。直接のときの再生先は使わないので比べない
        bool pcDirect = false;
        juce::String pcEndpoint;
        bool pcAppsOnly = false;
        std::vector<PcAppSetting> pcApps;
        std::vector<PcAppVolume> pcVolumes;
        bool operator==(const SaveParams&) const = default;
    };

    static PcSource readPcSource(const juce::XmlElement& xml)
    {
        PcSource source;
        source.direct = xml.getBoolAttribute("pcDirect");
        source.endpoint = xml.getStringAttribute("pcEndpoint");
        source.name = xml.getStringAttribute("pcEndpointName");
        source.appsKnown = xml.hasAttribute("pcAppsOnly");
        source.appsOnly = xml.getBoolAttribute("pcAppsOnly");
        if (const auto* apps = xml.getChildByName("PC_APPS"))
            for (const auto* app : apps->getChildWithTagNameIterator("APP"))
                if (app->getStringAttribute("key").isNotEmpty())
                    source.apps.push_back({app->getStringAttribute("key"), app->getStringAttribute("name")});
        if (const auto* volumes = xml.getChildByName("PC_APP_VOLUMES"))
            for (const auto* app : volumes->getChildWithTagNameIterator("APP"))
                if (app->getStringAttribute("key").isNotEmpty())
                    source.volumes.push_back({app->getStringAttribute("key"), static_cast<float>(app->getDoubleAttribute("volume", 1.0))});
        return source;
    }

    SaveParams captureSaveParams() const
    {
        const auto& p = engine_.params;
        SaveParams s;
        s.pcDirect = pcSource_.direct;
        s.pcEndpoint = pcSource_.direct ? juce::String() : pcSource_.endpoint;
        s.pcAppsOnly = pcSource_.appsOnly;
        s.pcApps = pcSource_.apps;
        s.pcVolumes = pcSource_.volumes;
        for (size_t i = 0; i < s.voice.size(); ++i) {
            s.voice[i] = p.voiceFaders[i].load();
            s.pan[i] = p.pan[i].load();
            for (size_t k = 0; k < kMaxSends; ++k)
                s.amount[i][k] = p.sendAmount[i][k].load();
        }
        for (size_t k = 0; k < kMaxSends; ++k)
            s.returns[k] = p.sendReturn[k].load();
        s.oke = p.okeFader.load();
        s.master = p.masterFader.load();
        s.masterLocked = masterLocked_;
        s.split = p.voiceSplit.load();
        s.eqOn = p.eqOn.load();
        for (size_t i = 0; i < s.monitorOn.size(); ++i) {
            s.monitorOn[i] = p.monitorOn[i].load();
            s.monitorGain[i] = p.monitorGain[i].load();
        }
        s.songs = songs_;
        s.bgmAuto = p.bgmAuto.load();
        s.bgmGain = p.bgmGain.load();
        s.bgmOneLoop = p.bgmOneLoop.load();
        s.bgmFadeIn = p.bgmFadeIn.load();
        s.bgmFadeOut = p.bgmFadeOut.load();
        s.bgmCrossfade = p.bgmCrossfade.load();
        s.bgmEqOn = p.bgmEqOn.load();
        for (size_t i = 0; i < s.slotEq.size(); ++i)
            s.slotEq[i] = p.slotEqOn[i].load();
        s.limiterOn = p.limiterOn.load();
        s.autoGainOn = p.autoGainOn.load();
        s.autoGainTarget = p.autoGainTarget.load();
        s.autoGainMeasured = p.autoGainMeasured.load();
        for (size_t i = 0; i < s.fx.size(); ++i) {
            const auto& fx = p.stripFx[i];
            s.fx[i] = {fx.on.load(), fx.highPassHz.load(), fx.expanderRatio.load(), fx.compReduction.load(), fx.compGainDb.load(), fx.deEssThresholdDb.load(), fx.reverbAmount.load(), fx.reverbSeconds.load(), fx.reverbOn.load(), fx.limiterOn.load(),
                       fx.highPassOn.load(), fx.expanderOn.load(), fx.compOn.load(), fx.gainOn.load(), fx.deEssOn.load()};
        }
        for (size_t a = 0; a < kMaxSends; ++a)
            for (size_t b = 0; b < kMaxSends; ++b)
                s.inputAmount[a][b] = p.inputSendAmount[a][b].load();
        return s;
    }

    // VST の並びと ON/OFF を 1 つの値にする。同じ VST を 2 本挿す並べ替えも分かるように、名前ではなく 1 本ずつで見る。
    // センドの本数と名前と、サイドチェインの選択も入れる
    double clearMutesAt_ = 0.0;   // 外した列のミュートを解く時刻
    MuteState lastMutes_{};       // 最後に見たミュート。変わったら保存する

    juce::int64 structureHash() const
    {
        juce::String text;
        for (int c = 0; c < kColumns; ++c) {
            const auto& col = columns_[static_cast<size_t>(c)];
            text << "|" << filterAt(static_cast<Column>(c)) << ":";
            for (const auto& s : col.slots)
                text << static_cast<int>(s->rowId) << (s->on.load() ? "+" : "-") << s->keySource.load() << ",";
        }
        for (const auto& s : sends_) {
            text << "|" << (s.exists ? s.name : juce::String("-")) << "/" << s.kind << "/" << s.order << "/" << s.asioChannel << (s.asioStereo ? "s" : "m") << s.asioDriver << "/";
            text << "w" << s.winInput << ":" << s.winInputName << ":" << s.trimMs << "/";   // 仕様書 2.142
            for (const auto& pad : s.padFiles)
                text << "/" << pad;
            for (const auto& key : s.padKeys)
                text << "/" << static_cast<int>(key.modifiers) << "+" << static_cast<int>(key.key);
            text << "/v" << (s.fromVoice ? 1 : 0);
            for (const bool from : s.fromSlot)
                text << (from ? "1" : "0");
            text << "/m" << static_cast<int>(s.muteKey.modifiers) << "+" << static_cast<int>(s.muteKey.key) << "/r" << static_cast<int>(s.reverbKey.modifiers) << "+"
                 << static_cast<int>(s.reverbKey.key) << "/o" << static_cast<int>(s.monitorKey.modifiers) << "+" << static_cast<int>(s.monitorKey.key);
            text << "/t" << s.toEndpoint << ":" << s.toAsio << ":" << s.toDriver << "/a" << s.appKey << ":" << s.appName << "/o" << (s.padOverlap ? 1 : 0) << "/k";   // 選んだアプリ（v1.00 の検査 2026-11-19）・重ねて再生（2.126）
            for (const auto& key : s.bgmKeys)
                text << static_cast<int>(key.modifiers) << "+" << static_cast<int>(key.key) << ",";
        }
        text << "|c";
        for (const int colour : colours_)
            text << colour << ",";
        return text.hashCode64();
    }

    // 種類ごとに数える。ほかの種類の列があっても「センド 1」から始める。外した番号は次に使う
    juce::String nextSlotName(int kind) const
    {
        if (kind == SlotJukebox)
            return "BGM";   // v0.29 までは「ジュークボックス」（仕様書 2.48）
        const auto base = lang::tr(kind == SlotInput ? "別の入力 " : kind == SlotPad ? "効果音 " : kind == SlotApp ? "アプリ " : "センド ");   // 2.80・2.88（前は「ポン出し」）・2.114
        for (int number = 1;; ++number) {
            const auto name = base + juce::String(number);
            const bool used = std::any_of(sends_.begin(), sends_.end(), [&](const SendState& s) { return s.exists && s.name == name; });
            if (!used)
                return name;
        }
    }

    void slotsEdited()
    {
        markDirty();
        if (onSlotsChanged)
            onSlotsChanged();
    }

    // 足した列の音量以外を最初の形に戻す
    void clearSlotRouting(int i)
    {
        auto& p = engine_.params;
        for (int k = 0; k < kMaxSends; ++k) {
            p.inputSendAmount[static_cast<size_t>(i)][static_cast<size_t>(k)].store(0.0f);
            p.inputSendAmount[static_cast<size_t>(k)][static_cast<size_t>(i)].store(0.0f);
            // この置き場から送っていたセンドのボタンも消す（仕様書 2.28）
            sends_[static_cast<size_t>(k)].fromSlot[static_cast<size_t>(i)] = false;
            sends_[static_cast<size_t>(k)].keepSlot[static_cast<size_t>(i)] = 0.0f;
        }
        auto& fx = p.stripFx[static_cast<size_t>(stripFxOfSlot(i))];
        fx.on.store(false);
        fx.highPassHz.store(80.0f);
        fx.expanderRatio.store(2.1f);
        fx.compReduction.store(0.0f);
        fx.compGainDb.store(0.0f);
        fx.deEssThresholdDb.store(-20.0f);
        fx.reverbAmount.store(kReverbStartAmount);   // 仕様書 2.97。OFF なので足しただけでは鳴らない
        fx.reverbSeconds.store(1.5f);
        fx.reverbOn.store(false);
        fx.limiterOn.store(false);
        fx.highPassOn.store(true);
        fx.expanderOn.store(true);
        fx.compOn.store(true);
        fx.gainOn.store(true);
        fx.deEssOn.store(true);
    }

    // v0.14 までの保存にはセンドの欄がない。その人の形を変えないように、当時の最初の形にする
    void resetSends()
    {
        for (auto& s : sends_)
            s = {};
        sends_[0] = {true, juce::String::fromUTF8("リバーブ")};
    }

    // このセンドや右の列を選んでいた VST の行を「なし」に戻す
    void clearKeysFrom(int source)
    {
        for (auto& col : columns_)
            for (auto& s : col.slots)
                if (s->keySource.load() == source)
                    s->keySource.store(KeyNone);
    }

    // v0.14 までの形のファイルは、開くときに写しを残す（仕様書 11 章）。次に保存すると新しい形になるため
    static void keepOldCopy(const juce::File& file, const juce::XmlElement& xml)
    {
        if (xml.getIntAttribute("version", 1) >= kSessionVersion)
            return;
        const auto copy = file.getSiblingFile(file.getFileNameWithoutExtension() + ".v1.bak");
        if (!copy.existsAsFile())
            file.copyFileTo(copy);
    }

    // 前の版で付いた最初の名前「エコー 1」は「センド 1」へ読み替える。自分で付けた名前は変えない（仕様書 2.9・2.26）
    void renameOldDefaultSends(bool fromBeforeBgmName)
    {
        // v0.30 以降で保存したものは、自分で付けた名前なので読み替えない（0.31・C5）
        if (!fromBeforeBgmName)
            return;
        const auto oldBase = juce::String::fromUTF8("エコー ");
        const auto newBase = juce::String::fromUTF8("センド ");
        for (auto& s : sends_) {
            if (!s.exists || s.kind != SlotSend || !s.name.startsWith(oldBase))
                continue;
            const auto number = s.name.substring(oldBase.length());
            if (number.isEmpty() || !number.containsOnly("0123456789"))
                continue;
            const auto wanted = newBase + number;
            const bool used = std::any_of(sends_.begin(), sends_.end(), [&](const SendState& other) { return other.exists && other.name == wanted; });
            if (!used)
                s.name = wanted;
        }
        // v0.29 までの最初の名前「ジュークボックス」は「BGM」へ読み替える（仕様書 2.48）。自分で付けた名前は変えない
        for (auto& s : sends_)
            if (s.exists && s.kind == SlotJukebox && s.name == juce::String::fromUTF8("ジュークボックス"))
                s.name = "BGM";
    }

    // センドの本数と名前、畳んだ状態を読む。v0.14 までの形にはないので、リバーブ 1 本にする
    void applySendsAndFolds(const juce::XmlElement& root)
    {
        resetSends();
        songs_ = {};
        if (auto* list = root.getChildByName("SENDS")) {
            for (auto& s : sends_)
                s = {};
            for (auto* x : list->getChildWithTagNameIterator("SEND")) {
                const int i = x->getIntAttribute("index", -1);
                if (!juce::isPositiveAndBelow(i, kMaxSends))
                    continue;
                auto& s = sends_[static_cast<size_t>(i)];
                s.exists = true;
                // 名前は 100 文字まで（名前の小窓 SaveNamePanel::kMaxNameLength と同じ）。壊れたファイルの 2 万字の名前で、
                // 画面を作るのに 8 秒かかった（関門の 3 回目の壊したセーブデータの試験）
                s.name = x->getStringAttribute("name").substring(0, 100);
                // 知らない種類（新しい版の保存や壊れたファイル）はセンドとして読む。そのまま使うと画面が配列の外を読んで落ちる（0.30 の検査）
                s.kind = x->getIntAttribute("kind", SlotSend);
                if (s.kind != SlotSend && s.kind != SlotInput && s.kind != SlotPad && s.kind != SlotJukebox && s.kind != SlotOutput && s.kind != SlotApp)
                    s.kind = SlotSend;
                if (s.kind == SlotApp) {
                    // 鍵は小文字のファイル名（仕様書 2.114）。区切りや長すぎる値は捨てる
                    const auto key = x->getStringAttribute("appKey").toLowerCase();
                    s.appKey = key.length() <= 260 && !key.containsAnyOf("\\/:*?\"<>|") ? key : juce::String();
                    s.appName = x->getStringAttribute("appName").substring(0, 200);
                }
                // 並びも収める。壊れたファイルの 2147483647 だと、列を足すときの +1 が溢れた（v1.00 の検査 2 回目）
                s.order = juce::jlimit(0, 1 << 20, x->getIntAttribute("order", i + 1));
                // 番号は −1〜1023 に収める。壊れたファイルの 2147483647 だと、使うときの +1 が溢れて配列の外を読んだ（v0.34 の検査 2 回目）
                s.asioChannel = juce::jlimit(-1, kChannelLimit, x->getIntAttribute("asioChannel", -1));
                s.asioStereo = x->getBoolAttribute("asioStereo", false);
                s.asioDriver = x->getStringAttribute("asioDriver");
                // 前の機材の名前（仕様書 2.36）
                if (s.asioDriver == drivernames::oldWasapi())
                    s.asioDriver = drivernames::wasapi();
                // Windows から受け取る列はやめた（仕様書 2.80）。出力の列と、Windows から受け取っていた入力の列は、
                // 別の入力の「なし」として読む。VST・音量・名前は残す
                if (s.kind == SlotOutput || x->getStringAttribute("endpoint").isNotEmpty()) {
                    s.kind = SlotInput;
                    s.asioChannel = -1;
                    s.asioStereo = false;
                    s.asioDriver.clear();
                }
                // 別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）。前のセーブデータは ASIO のままで 0 ms。
                // ID は Windows の入力デバイスの形（{0.0.1. で始まる）だけ受け取る。長すぎる値は捨てる
                if (s.kind == SlotInput) {
                    const auto win = x->getStringAttribute("winInput");
                    if (win.startsWith("{0.0.1.") && win.length() <= 200) {
                        s.winInput = win;
                        s.winInputName = x->getStringAttribute("winInputName").substring(0, 200);
                        s.asioChannel = -1;
                        s.asioStereo = false;
                        s.asioDriver.clear();
                    }
                    s.trimMs = juce::jlimit(-kTrimLimitMs, kTrimLimitMs, x->getIntAttribute("trimMs", 0));
                }
                for (auto* song : x->getChildWithTagNameIterator("SONG")) {
                    const int at = song->getIntAttribute("index", -1);
                    if (juce::isPositiveAndBelow(at, kJukeboxSongs))
                        songs_[static_cast<size_t>(at)] = song->getStringAttribute("path");
                }
                // 再生中に同じ行を押したとき（仕様書 2.126）。値の入っていない保存は「重ねて再生」で開く（仕様書 2.137。
                // v1.00 までは「再生停止」のときに値を書かなかったので、それも「重ねて再生」になる）
                s.padOverlap = s.kind == SlotPad && x->getBoolAttribute("padOverlap", true);
                for (auto* pad : x->getChildWithTagNameIterator("PAD")) {
                    const int at = pad->getIntAttribute("index", -1);
                    if (juce::isPositiveAndBelow(at, PadPlayer::kPads)) {
                        s.padFiles[static_cast<size_t>(at)] = pad->getStringAttribute("path");
                        // 壊れた値でキーを奪わないように、1〜3 つのキーの形だけ受け取る（仕様書 2.101）
                        const int code = pad->getIntAttribute("keyCode", 0);
                        if (ui::validKeyCode(code))
                            s.padKeys[static_cast<size_t>(at)] = {static_cast<unsigned>(pad->getIntAttribute("keyMods", 0)) & 0x7u, static_cast<unsigned>(code)};
                    }
                }
                // 列のミュートと内蔵リバーブのホットキー（仕様書 2.30）
                const auto readKey = [x](const char* mods, const char* code) {
                    const int c = x->getIntAttribute(code, 0);
                    return ui::validKeyCode(c) ? PadKey{static_cast<unsigned>(x->getIntAttribute(mods, 0)) & 0x7u, static_cast<unsigned>(c)} : PadKey{};
                };
                s.muteKey = readKey("muteKeyMods", "muteKeyCode");
                s.reverbKey = readKey("reverbKeyMods", "reverbKeyCode");
                s.monitorKey = readKey("monitorKeyMods", "monitorKeyCode");
                // 出力する場所（仕様書 2.62）。0.32 までの保存にはないので配信に流れる音
                if (s.kind == SlotPad || s.kind == SlotJukebox) {
                    s.toAsio = juce::jlimit(-1, kChannelLimit, x->getIntAttribute("toAsio", -1));
                    s.toEndpoint = s.toAsio >= 0 ? juce::String() : x->getStringAttribute("toEndpoint");
                    s.toDriver = s.toAsio >= 0 ? x->getStringAttribute("toDriver") : juce::String();
                    s.toName = s.hasTarget() ? x->getStringAttribute("toName") : juce::String();
                }
                // ジュークボックスのキー（仕様書 2.63）
                if (s.kind == SlotJukebox)
                    for (auto* k : x->getChildWithTagNameIterator("BGMKEY")) {
                        const int at = k->getIntAttribute("index", -1);
                        const int code = k->getIntAttribute("keyCode", 0);
                        if (juce::isPositiveAndBelow(at, kBgmKeys) && ui::validKeyCode(code))
                            s.bgmKeys[static_cast<size_t>(at)] = {static_cast<unsigned>(k->getIntAttribute("keyMods", 0)) & 0x7u, static_cast<unsigned>(code)};
                    }
                // センドの送る元（仕様書 2.28）。0.28 までの保存にはないので、送る量が −∞ 以外の元を ON として読む
                if (s.kind == SlotSend) {
                    const auto k = static_cast<size_t>(i);
                    auto& p = engine_.params;
                    if (x->hasAttribute("fromVoice")) {
                        s.fromVoice = x->getBoolAttribute("fromVoice", true);
                        juce::StringArray from;
                        from.addTokens(x->getStringAttribute("fromSlots"), ",", "");
                        for (const auto& token : from)
                            if (const int at = token.getIntValue(); token.isNotEmpty() && juce::isPositiveAndBelow(at, kMaxSends))
                                s.fromSlot[static_cast<size_t>(at)] = true;
                        for (int v = 0; v < kVoiceStrips; ++v)
                            s.keepVoice[static_cast<size_t>(v)] = juce::jlimit(0.0f, kMaxSendAmount, static_cast<float>(x->getDoubleAttribute("keepVoice" + juce::String(v), 0.0)));
                        for (int at = 0; at < kMaxSends; ++at)
                            s.keepSlot[static_cast<size_t>(at)] = juce::jlimit(0.0f, kMaxSendAmount, static_cast<float>(x->getDoubleAttribute("keepSlot" + juce::String(at), 0.0)));
                    } else {
                        s.fromVoice = p.sendAmount[0][k].load() > 0.0f || p.sendAmount[1][k].load() > 0.0f;
                        for (int at = 0; at < kMaxSends; ++at)
                            s.fromSlot[static_cast<size_t>(at)] = p.inputSendAmount[static_cast<size_t>(at)][k].load() > 0.0f;
                    }
                }
            }
            // 送る元が入力の列でなくなっていたら外す。OFF の元から送る量は 0 にそろえる（仕様書 2.28）
            for (int k = 0; k < kMaxSends; ++k) {
                auto& s = sends_[static_cast<size_t>(k)];
                if (!s.exists || s.kind != SlotSend)
                    continue;
                auto& p = engine_.params;
                if (!s.fromVoice)
                    for (int v = 0; v < kVoiceStrips; ++v)
                        p.sendAmount[static_cast<size_t>(v)][static_cast<size_t>(k)].store(0.0f);
                for (int at = 0; at < kMaxSends; ++at) {
                    const auto& source = sends_[static_cast<size_t>(at)];
                    if (s.fromSlot[static_cast<size_t>(at)] && !(source.exists && source.kind == SlotInput))
                        s.fromSlot[static_cast<size_t>(at)] = false;
                    if (!s.fromSlot[static_cast<size_t>(at)])
                        p.inputSendAmount[static_cast<size_t>(at)][static_cast<size_t>(k)].store(0.0f);
                }
            }
        }
        renameOldDefaultSends(!root.getBoolAttribute("bgmNamed", false));
        // v0.20 までの BGM の曲は、ジュークボックスの 1 曲目へ移す（仕様書 5.7）
        if (auto* params = root.getChildByName("PARAMS")) {
            const auto oldSong = params->getStringAttribute("bgmFile");
            if (oldSong.isNotEmpty() && jukeboxSlot() < 0) {
                for (auto& s : sends_) {
                    if (s.exists)
                        continue;
                    s = {};
                    s.exists = true;
                    s.kind = SlotJukebox;
                    s.name = nextSlotName(SlotJukebox);
                    for (const auto& other : sends_)
                        if (other.exists)
                            s.order = juce::jmax(s.order, other.order + 1);
                    songs_[0] = oldSong;
                    break;
                }
            }
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = sends_[static_cast<size_t>(i)];
            engine_.params.slotKind[static_cast<size_t>(i)].store(s.exists ? engineSlotKind(s.kind) : SlotSend);
        }
        // ないセンドのミュートを残さない。あるセンドは切り替えで変えない（仕様書 5.6）。
        // 消える列の音が絞り終わるまでは解かない。すぐ解くと −6 dB で 10 ms ほど配信へ漏れた（0.31・B1）
        clearMutesAt_ = juce::Time::getMillisecondCounterHiRes() + 500.0;
        for (auto& f : folded_)
            f = false;
        if (auto* x = root.getChildByName("FOLDED"))
            for (int i = 0; i < kFoldCount; ++i)
                folded_[static_cast<size_t>(i)] = x->getBoolAttribute("f" + juce::String(i), false);
        // 列の色。書いていないトラックは初期の色（仕様書 2.147）。前のバージョンは「色なし」を書かなかったので、
        // 前のバージョンで色なしにしていたトラックも初期の色になる。これからは色なしも −1 で書く
        colours_ = noColours();
        const auto* colourXml = root.getChildByName("COLOURS");
        for (int i = 0; i < kColourIds; ++i) {
            const auto name = "c" + juce::String(i);
            if (colourXml != nullptr && colourXml->hasAttribute(name)) {
                const int value = colourXml->getIntAttribute(name, -1);
                colours_[static_cast<size_t>(i)] = juce::isPositiveAndBelow(value, kColourChoices) ? value : -1;
            } else {
                colours_[static_cast<size_t>(i)] = defaultColourOf(i);
            }
        }
    }

    void takeSlotBaselines()
    {
        savedStructure_ = structureHash();
        for (auto& col : columns_)
            for (auto& s : col.slots)
                s->takeBaseline();
    }

    // states：createSessionXml が同じ順に読んだ VST の中身。数が合わなければ読み直す
    void updateSlotsModified(const std::vector<juce::MemoryBlock>* states = nullptr)
    {
        if (baselinePending_)
            return;
        bool modified = structureHash() != savedStructure_;
        size_t count = 0;
        for (const auto& col : columns_)
            count += col.slots.size();
        const bool known = states != nullptr && states->size() == count;
        size_t at = 0;
        // 全部の VST を見る。窓を閉じている間に自分で動いたかどうかもここで覚える
        for (auto& col : columns_)
            for (auto& s : col.slots) {
                modified = s->differsFromBaseline(known ? &(*states)[at] : nullptr) || modified;
                ++at;
            }
        slotsModified_ = modified;
    }

    // 読み込みの直後の値を基準にする。VST の分は落ち着いてから決める
    void startBaseline(bool sticky)
    {
        stickyModified_ = sticky;
        slotsModified_ = false;
        baselinePending_ = true;
        baselineAt_ = -1.0;
        structureAtBaseline_ = structureHash();
        savedParams_ = captureSaveParams();
    }

    bool writeSave(const juce::String& name)
    {
        savesFolder().createDirectory();
        auto xml = createSessionXml();
        if (!writeTextAtomically(saveFile(name), xml->toString()))
            return false;
        currentSave_ = name;
        stickyModified_ = false;
        slotsModified_ = false;
        baselinePending_ = false;
        takeSlotBaselines();
        savedParams_ = captureSaveParams();
        refreshSaves();
        markDirty();
        return true;
    }

    using SlotLists = std::array<std::vector<std::shared_ptr<VstSlot>>, kColumnCount>;

    // 無いトラックを聞かせる VST の行は「なし」にする（仕様書 2.146）。前の版や手で直したセーブデータで残っていると、
    // 後で同じ番号にトラックを足したときに、選んでいない音を聞かせてしまう。トラックの並び（sends_）を読んだ後に呼ぶ
    void dropKeysToMissingTracks(SlotLists& lists) const
    {
        for (auto& list : lists)
            for (auto& s : list) {
                const int k = s->keySource.load();
                if (k >= KeySend1 && k < KeySend1 + kMaxSends && !sends_[static_cast<size_t>(k - KeySend1)].exists)
                    s->keySource.store(KeyNone);
            }
    }

    // ポン出しとジュークボックスには VST を挿さない。前の版の保存にあっても読まない（仕様書 5.10）
    void dropVstOfColumnsWithoutVst(SlotLists& lists)
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = sends_[static_cast<size_t>(i)];
            if (s.exists && (s.kind == SlotPad || s.kind == SlotJukebox))
                lists[static_cast<size_t>(sendColumn(i))].clear();
        }
    }

    // v0.27 までの保存にはないので 0（VST の前）で読む。本数より大きければ filterAt() で一番下に収める
    static std::array<int, kColumnCount> readFilterAts(const juce::XmlElement& xml)
    {
        std::array<int, kColumnCount> at{};
        for (auto* colXml : xml.getChildWithTagNameIterator("COLUMN")) {
            const int c = colXml->getIntAttribute("index", -1);
            if (juce::isPositiveAndBelow(c, kColumnCount))
                at[static_cast<size_t>(c)] = std::max(0, colXml->getIntAttribute("filterAt", 0));
        }
        return at;
    }

    SlotLists readSlots(const juce::XmlElement& xml, LoadMode mode, LoadReport& report)
    {
        SlotLists lists;
        for (auto* colXml : xml.getChildWithTagNameIterator("COLUMN")) {
            const int c = colXml->getIntAttribute("index", -1);
            if (c < 0 || c >= kColumns)
                continue;
            for (auto* slotXml : colXml->getChildWithTagNameIterator("SLOT")) {
                auto slot = std::make_shared<VstSlot>();
                if (auto* d = slotXml->getFirstChildElement())
                    slot->description.loadFromXml(*d);
                slot->on.store(slotXml->getBoolAttribute("on", true));
                slot->pendingState.fromBase64Encoding(slotXml->getStringAttribute("state"));
                slot->keySource.store(slotXml->getIntAttribute("key", KeyNone));
                if (mode == LoadMode::Load) {
                    juce::String error;
                    if (loadInto(*slot, error))
                        ++report.loaded;
                    else
                        ++report.failed;
                    // 別の版の VST などで入力がなくなっていたら「なし」にする
                    if (slot->status == VstSlot::Status::Loaded && !slot->sideActive())
                        slot->keySource.store(KeyNone);
                } else {
                    ++report.notLoaded;
                }
                lists[static_cast<size_t>(c)].push_back(slot);
            }
        }
        return lists;
    }

    struct ColumnData {
        std::vector<std::shared_ptr<VstSlot>> slots;
        int filterAt = 0;   // 内蔵フィルタの上にある VST の本数（仕様書 2.19）
        std::unique_ptr<VstChain> current;
        std::vector<std::unique_ptr<VstChain>> owned;   // 入れ替えの後、手放されるのを待っている並び
        bool rebuildWaiting = false;
    };

    static size_t index(Column c) { return static_cast<size_t>(c); }

    bool loadInto(VstSlot& slot, juce::String& error)
    {
        // VST を別のフォルダへ動かしたときや、版の更新でファイルの名前が変わったとき（0.31・E2）
        if (findMovedPlugin && !PluginHost::sourceExists(slot.description)) {
            juce::PluginDescription moved;
            if (findMovedPlugin(slot.description, moved)) {
                AppLog::instance().write("plugin moved: " + slot.description.fileOrIdentifier + " -> " + moved.fileOrIdentifier);
                slot.description = moved;
            }
        }
        marker_.markLoading(slot.description.name);
        HangWatch::Doing doing("loading " + slot.description.name);
        slot.keyFrom = &engine_;
        // VST が読み込みの途中で C++ の例外を投げても、本体ごと落ちないように受け止める（2.24）。
        // 受け止めずに落ちると abort（例外コード 0xc0000409）になる。Clarity Vx V17 の報告で疑った
        bool ok = false;
        try {
            auto inst = host_.create(slot.description, sampleRate_, maxBlock_, error);
            ok = slot.attach(std::move(inst), sampleRate_, maxBlock_, error);
        } catch (const std::exception& e) {
            error = lang::tr("VST が読み込みの途中でエラーを出しました");
            AppLog::instance().write("plugin threw while loading " + slot.description.name + ": " + juce::String(e.what()));
            slot.status = VstSlot::Status::LoadFailed;
            slot.failReason = error;
        } catch (...) {
            error = lang::tr("VST が読み込みの途中でエラーを出しました");
            AppLog::instance().write("plugin threw while loading " + slot.description.name);
            slot.status = VstSlot::Status::LoadFailed;
            slot.failReason = error;
        }
        marker_.clearLoading();
        return ok;
    }

    void rebuild(Column col)
    {
        columns_[index(col)].rebuildWaiting = true;
        markDirty();
        pump(now_);
    }

    void startSwap(Column colId)
    {
        auto& c = columns_[index(colId)];
        c.rebuildWaiting = false;
        if (c.current)
            c.owned.push_back(std::move(c.current));
        c.current = std::make_unique<VstChain>(c.slots, std::max(0, filterAt(colId)));
        engine_.requestChainSwap(colId, c.current.get());
    }

    static bool isValidSession(const juce::XmlElement* xml)
    {
        return xml != nullptr && xml->hasTagName("UNLEASHING");
    }

    // readStates があれば、読んだ VST の中身を列と行の順に入れる（updateSlotsModified が使い回す）
    std::unique_ptr<juce::XmlElement> createSessionXml(std::vector<juce::MemoryBlock>* readStates = nullptr)
    {
        auto root = std::make_unique<juce::XmlElement>("UNLEASHING");
        root->setAttribute("version", kSessionVersion);
        root->setAttribute("bgmNamed", true);   // v0.30 から
        // PC の音の流し方と再生先（仕様書 2.54）。起動では読まず（設定に残っている）、セーブデータの切り替えで読む
        root->setAttribute("pcDirect", pcSource_.direct);
        root->setAttribute("pcEndpoint", pcSource_.endpoint);
        root->setAttribute("pcEndpointName", pcSource_.name);
        root->setAttribute("pcAppsOnly", pcSource_.appsOnly);
        auto* pcApps = root->createNewChildElement("PC_APPS");
        for (const auto& a : pcSource_.apps) {
            auto* app = pcApps->createNewChildElement("APP");
            app->setAttribute("key", a.key);
            app->setAttribute("name", a.name);
        }
        auto* pcVolumes = root->createNewChildElement("PC_APP_VOLUMES");
        for (const auto& v : pcSource_.volumes) {
            auto* app = pcVolumes->createNewChildElement("APP");
            app->setAttribute("key", v.key);
            app->setAttribute("volume", static_cast<double>(v.volume));
        }
        auto& p = engine_.params;
        auto* params = root->createNewChildElement("PARAMS");
        // 1 本目は v0.14 までと同じ名前
        params->setAttribute("voiceFader", static_cast<double>(p.voiceFader.load()));
        params->setAttribute("voiceFaderR", static_cast<double>(p.voiceFaders[1].load()));
        params->setAttribute("okeFader", static_cast<double>(p.okeFader.load()));
        params->setAttribute("auxReturn", static_cast<double>(p.auxReturn.load()));
        params->setAttribute("masterFader", static_cast<double>(p.masterFader.load()));
        params->setAttribute("masterLocked", masterLocked_);   // 仕様書 2.92
        params->setAttribute("send", static_cast<double>(p.send.load()));
        for (int i = 0; i < kMaxSends; ++i) {
            if (i > 0) {
                params->setAttribute("return" + juce::String(i), static_cast<double>(p.sendReturn[static_cast<size_t>(i)].load()));
                params->setAttribute("sendL" + juce::String(i), static_cast<double>(p.sendAmount[0][static_cast<size_t>(i)].load()));
            }
            params->setAttribute("sendR" + juce::String(i), static_cast<double>(p.sendAmount[1][static_cast<size_t>(i)].load()));
        }
        params->setAttribute("split", p.voiceSplit.load());
        params->setAttribute("panL", static_cast<double>(p.pan[0].load()));
        params->setAttribute("panR", static_cast<double>(p.pan[1].load()));
        params->setAttribute("headphones", static_cast<double>(p.headphones.load()));
        params->setAttribute("eqOn", p.eqOn.load());
        params->setAttribute("measuredK", p.measuredK.load());
        for (int i = 0; i < kMonitorPointCount; ++i) {
            params->setAttribute("monitorOn" + juce::String(i), p.monitorOn[static_cast<size_t>(i)].load());
            params->setAttribute("monitorGain" + juce::String(i), static_cast<double>(p.monitorGain[static_cast<size_t>(i)].load()));
        }
        params->setAttribute("bgmAuto", p.bgmAuto.load());
        params->setAttribute("bgmOneLoop", p.bgmOneLoop.load());
        params->setAttribute("bgmFadeIn", static_cast<double>(p.bgmFadeIn.load()));
        params->setAttribute("bgmFadeOut", static_cast<double>(p.bgmFadeOut.load()));
        params->setAttribute("bgmCrossfade", p.bgmCrossfade.load());
        params->setAttribute("bgmEqOn", p.bgmEqOn.load());
        for (int i = 0; i < kMaxSends; ++i)
            params->setAttribute("slotEq" + juce::String(i), p.slotEqOn[static_cast<size_t>(i)].load());
        params->setAttribute("bgmGain", static_cast<double>(p.bgmGain.load()));
        params->setAttribute("limiterOn", p.limiterOn.load());
        // 音量の自動調整（仕様書 2.113）。測っていなければ書かない
        params->setAttribute("autoGainOn", p.autoGainOn.load());
        params->setAttribute("autoGainTarget", static_cast<double>(p.autoGainTarget.load()));
        if (AutoGain::hasMeasured(p.autoGainMeasured.load()))
            params->setAttribute("autoGainMeasured", static_cast<double>(p.autoGainMeasured.load()));
        for (int i = 0; i < kStripFxCount; ++i) {
            const auto& fx = p.stripFx[static_cast<size_t>(i)];
            const juce::String n(i);
            params->setAttribute("fxOn" + n, fx.on.load());
            params->setAttribute("fxHighPass" + n, static_cast<double>(fx.highPassHz.load()));
            params->setAttribute("fxRatio" + n, static_cast<double>(fx.expanderRatio.load()));
            params->setAttribute("fxReduction" + n, static_cast<double>(fx.compReduction.load()));
            params->setAttribute("fxGain" + n, static_cast<double>(fx.compGainDb.load()));
            params->setAttribute("fxDeEss" + n, static_cast<double>(fx.deEssThresholdDb.load()));
            params->setAttribute("fxReverb" + n, static_cast<double>(fx.reverbAmount.load()));
            params->setAttribute("fxReverbSeconds" + n, static_cast<double>(fx.reverbSeconds.load()));
            params->setAttribute("fxReverbOn" + n, fx.reverbOn.load());
            params->setAttribute("fxLimiter" + n, fx.limiterOn.load());
            params->setAttribute("fxHighPassOn" + n, fx.highPassOn.load());
            params->setAttribute("fxExpanderOn" + n, fx.expanderOn.load());
            params->setAttribute("fxCompOn" + n, fx.compOn.load());
            params->setAttribute("fxGainOn" + n, fx.gainOn.load());
            params->setAttribute("fxDeEssOn" + n, fx.deEssOn.load());
        }
        for (int a = 0; a < kMaxSends; ++a)
            for (int b = 0; b < kMaxSends; ++b)
                params->setAttribute("inSend" + juce::String(a) + "_" + juce::String(b), static_cast<double>(p.inputSendAmount[static_cast<size_t>(a)][static_cast<size_t>(b)].load()));
        // ミュート（v0.28）。次の起動で戻す。セーブデータを切り替えたときも、切り替えた先のミュートにする（仕様書 2.128）
        const auto mutes = currentMutes();
        params->setAttribute("voiceMute", mutes.voice[0]);
        params->setAttribute("voiceMuteR", p.voiceSplit.load() && mutes.voice[1]);
        // 配信以外の側のミュート（仕様書 2.115）。前の版の保存にはないので、読むときは配信の側と同じにする
        params->setAttribute("voiceMuteOther", mutes.voiceOther[0]);
        params->setAttribute("voiceMuteOtherR", p.voiceSplit.load() && mutes.voiceOther[1]);
        params->setAttribute("okeMute", mutes.oke);
        params->setAttribute("bgmMute", jukeboxSlot() >= 0 && mutes.bgm);
        params->setAttribute("masterMute", mutes.master);   // 配信の音のミュート（仕様書 2.98）
        auto* sends = root->createNewChildElement("SENDS");
        for (int i = 0; i < kMaxSends; ++i) {
            if (!sends_[static_cast<size_t>(i)].exists)
                continue;
            auto* x = sends->createNewChildElement("SEND");
            x->setAttribute("index", i);
            x->setAttribute("name", sends_[static_cast<size_t>(i)].name);
            const auto& slot = sends_[static_cast<size_t>(i)];
            x->setAttribute("kind", slot.kind);
            x->setAttribute("order", slot.order);
            x->setAttribute("asioChannel", slot.asioChannel);
            x->setAttribute("asioStereo", slot.asioStereo);
            x->setAttribute("asioDriver", slot.asioDriver);
            if (slot.kind == SlotApp) {
                x->setAttribute("appKey", slot.appKey);   // 仕様書 2.114
                x->setAttribute("appName", slot.appName);
            }
            // 別の入力の Windows の入力デバイスとずれ調整（仕様書 2.142）。使っていなければ書かない。
            // 名前は 2.80 より前の「endpoint」と分ける（その値は「なし」として読む決まり）
            if (slot.kind == SlotInput && slot.winInput.isNotEmpty()) {
                x->setAttribute("winInput", slot.winInput);
                x->setAttribute("winInputName", slot.winInputName);
            }
            if (slot.kind == SlotInput && slot.trimMs != 0)
                x->setAttribute("trimMs", slot.trimMs);
            x->setAttribute("mute", mutes.sends[static_cast<size_t>(i)]);
            if (slot.muteKey.key != 0) {
                x->setAttribute("muteKeyMods", static_cast<int>(slot.muteKey.modifiers));
                x->setAttribute("muteKeyCode", static_cast<int>(slot.muteKey.key));
            }
            if (slot.reverbKey.key != 0) {
                x->setAttribute("reverbKeyMods", static_cast<int>(slot.reverbKey.modifiers));
                x->setAttribute("reverbKeyCode", static_cast<int>(slot.reverbKey.key));
            }
            if (slot.monitorKey.key != 0) {
                x->setAttribute("monitorKeyMods", static_cast<int>(slot.monitorKey.modifiers));
                x->setAttribute("monitorKeyCode", static_cast<int>(slot.monitorKey.key));
            }
            // 出力する場所（仕様書 2.62）。配信に流れる音なら書かない
            if (slot.hasTarget()) {
                if (slot.toAsio >= 0) {
                    x->setAttribute("toAsio", slot.toAsio);
                    x->setAttribute("toDriver", slot.toDriver);
                } else {
                    x->setAttribute("toEndpoint", slot.toEndpoint);
                }
                x->setAttribute("toName", slot.toName);
            }
            if (slot.kind == SlotJukebox)
                for (int k = 0; k < kBgmKeys; ++k) {
                    const auto& key = slot.bgmKeys[static_cast<size_t>(k)];
                    if (key.key == 0)
                        continue;
                    auto* keyXml = x->createNewChildElement("BGMKEY");
                    keyXml->setAttribute("index", k);
                    keyXml->setAttribute("keyMods", static_cast<int>(key.modifiers));
                    keyXml->setAttribute("keyCode", static_cast<int>(key.key));
                }
            if (slot.kind == SlotSend) {
                x->setAttribute("fromVoice", slot.fromVoice);
                juce::StringArray from;
                for (int at = 0; at < kMaxSends; ++at)
                    if (slot.fromSlot[static_cast<size_t>(at)])
                        from.add(juce::String(at));
                x->setAttribute("fromSlots", from.joinIntoString(","));
                for (int v = 0; v < kVoiceStrips; ++v)
                    if (!slot.fromVoice && slot.keepVoice[static_cast<size_t>(v)] > 0.0f)
                        x->setAttribute("keepVoice" + juce::String(v), static_cast<double>(slot.keepVoice[static_cast<size_t>(v)]));
                for (int at = 0; at < kMaxSends; ++at)
                    if (!slot.fromSlot[static_cast<size_t>(at)] && slot.keepSlot[static_cast<size_t>(at)] > 0.0f)
                        x->setAttribute("keepSlot" + juce::String(at), static_cast<double>(slot.keepSlot[static_cast<size_t>(at)]));
            }
            if (slot.kind == SlotJukebox)
                for (int row = 0; row < kJukeboxSongs; ++row)
                    if (songs_[static_cast<size_t>(row)].isNotEmpty()) {
                        auto* songXml = x->createNewChildElement("SONG");
                        songXml->setAttribute("index", row);
                        songXml->setAttribute("path", songs_[static_cast<size_t>(row)]);
                    }
            if (slot.kind == SlotPad)
                x->setAttribute("padOverlap", slot.padOverlap);   // 再生停止でも重ねて再生でも必ず書く（仕様書 2.137）
            for (int pad = 0; pad < PadPlayer::kPads; ++pad) {
                const auto& key = slot.padKeys[static_cast<size_t>(pad)];
                if (slot.padFiles[static_cast<size_t>(pad)].isEmpty() && key.key == 0)
                    continue;
                auto* padXml = x->createNewChildElement("PAD");
                padXml->setAttribute("index", pad);
                padXml->setAttribute("path", slot.padFiles[static_cast<size_t>(pad)]);
                if (key.key != 0) {
                    padXml->setAttribute("keyMods", static_cast<int>(key.modifiers));
                    padXml->setAttribute("keyCode", static_cast<int>(key.key));
                }
            }
        }
        auto* folds = root->createNewChildElement("FOLDED");
        for (int i = 0; i < kFoldCount; ++i)
            folds->setAttribute("f" + juce::String(i), folded_[static_cast<size_t>(i)]);
        // 色なしも −1 で書く。書かないと、次に読むときに初期の色になる（仕様書 2.147）。v は 2.147 からの形の印（読むときは見ない）
        auto* colours = root->createNewChildElement("COLOURS");
        colours->setAttribute("v", 2);
        for (int i = 0; i < kColourIds; ++i)
            colours->setAttribute("c" + juce::String(i), colours_[static_cast<size_t>(i)]);
        for (int c = 0; c < kColumns; ++c) {
            auto* colXml = root->createNewChildElement("COLUMN");
            colXml->setAttribute("index", c);
            // 内蔵フィルタの上にある VST の本数（v0.28・仕様書 2.19）。ない列は書かない
            if (const int at = filterAt(static_cast<Column>(c)); at > 0)
                colXml->setAttribute("filterAt", at);
            for (auto& s : columns_[static_cast<size_t>(c)].slots) {
                auto* slotXml = colXml->createNewChildElement("SLOT");
                slotXml->setAttribute("on", s->on.load());
                slotXml->setAttribute("key", s->keySource.load());
                auto state = s->currentState();
                // 窓を開いていない行は読み込んだ中身を書く（最終チェック 1 回目の C6）。「＊」の比べには今の中身を渡す
                slotXml->setAttribute("state", s->savedState(state).toBase64Encoding());
                if (readStates != nullptr)
                    readStates->push_back(std::move(state));
                slotXml->addChildElement(s->description.createXml().release());
            }
        }
        return root;
    }

    // 読んだ値を範囲に収める。読めても壊れた値で大きな音を出さない（仕様書 11 章）
    static void keepInRange(std::atomic<float>& value, float low, float high, float fallback)
    {
        const float v = value.load();
        value.store(std::isfinite(v) ? juce::jlimit(low, high, v) : fallback);
    }

    void clampLoadedValues()
    {
        auto& p = engine_.params;
        constexpr float kMaxGain = 2.0f;   // +6 dB
        for (auto& g : p.voiceFaders)
            keepInRange(g, 0.0f, kMaxGain, 1.0f);
        for (auto& g : p.sendReturn)
            keepInRange(g, 0.0f, kMaxGain, 1.0f);
        for (auto& g : p.monitorGain)
            keepInRange(g, 0.0f, kMaxGain, 1.0f);
        for (auto& row : p.sendAmount)
            for (auto& g : row)
                keepInRange(g, 0.0f, kMaxGain, 0.0f);
        for (auto& row : p.inputSendAmount)
            for (auto& g : row)
                keepInRange(g, 0.0f, kMaxGain, 0.0f);
        keepInRange(p.okeFader, 0.0f, kMaxGain, 1.0f);
        keepInRange(p.masterFader, 0.0f, kMaxGain, 1.0f);
        keepInRange(p.headphones, 0.0f, kMaxGain, 0.50118721f);
        keepInRange(p.bgmGain, 0.0f, kMaxGain, 0.25118864f);
        keepInRange(p.pan[0], -1.0f, 1.0f, -1.0f);
        keepInRange(p.pan[1], -1.0f, 1.0f, 1.0f);
        for (auto& fx : p.stripFx) {
            keepInRange(fx.highPassHz, 0.0f, 150.0f, 80.0f);
            keepInRange(fx.expanderRatio, 1.0f, 20.0f, 2.1f);
            keepInRange(fx.compReduction, 0.0f, 100.0f, 0.0f);
            keepInRange(fx.compGainDb, 0.0f, 30.0f, 0.0f);
            keepInRange(fx.deEssThresholdDb, -60.0f, 0.0f, -20.0f);
            keepInRange(fx.reverbAmount, 0.0f, 1.0f, 0.0f);
            keepInRange(fx.reverbSeconds, VoiceReverb::kMinSeconds, VoiceReverb::kMaxSeconds, 1.5f);
        }
    }

    // 切り替えのときは、ヘッドホン全体の音量・遅延の測定値・配信ミュートに触らない（仕様書 11.1）
    void applyParams(const juce::XmlElement& root, bool switching)
    {
        auto* x = root.getChildByName("PARAMS");
        if (!x)
            return;
        auto& p = engine_.params;
        // 数でない値（壊れたファイル）は既定の値にする。範囲は最後の clampLoadedValues で収める（v0.34 の検査 3 回目）
        auto get = [&](const char* name, float fallback) {
            const auto v = static_cast<float>(x->getDoubleAttribute(name, fallback));
            return std::isfinite(v) ? v : fallback;
        };
        p.voiceFader.store(get("voiceFader", 1.0f));
        p.voiceFaders[1].store(get("voiceFaderR", 1.0f));
        p.okeFader.store(get("okeFader", 1.0f));
        p.auxReturn.store(get("auxReturn", 1.0f));
        p.masterFader.store(get("masterFader", 1.0f));
        // 最初はロック。前の版のセーブデータもロックで開く（仕様書 2.92・2026-11-14 ゆるいこ「配信に流す音は最初はロック状態がいい！」）
        masterLocked_ = x->getBoolAttribute("masterLocked", true);
        p.send.store(get("send", 0.25118864f));
        for (int i = 0; i < kMaxSends; ++i) {
            const auto k = static_cast<size_t>(i);
            if (i > 0) {
                p.sendReturn[k].store(static_cast<float>(x->getDoubleAttribute("return" + juce::String(i), 1.0)));
                p.sendAmount[0][k].store(static_cast<float>(x->getDoubleAttribute("sendL" + juce::String(i), 0.0)));
            }
            p.sendAmount[1][k].store(static_cast<float>(x->getDoubleAttribute("sendR" + juce::String(i), 0.0)));
        }
        const bool split = x->getBoolAttribute("split", false);
        const bool wasSplit = p.voiceSplit.load();
        p.voiceSplit.store(split);
        p.pan[0].store(get("panL", -1.0f));
        p.pan[1].store(get("panR", 1.0f));
        p.eqOn.store(x->getBoolAttribute("eqOn", true));
        if (!switching) {
            p.headphones.store(get("headphones", 0.50118721f));
            p.measuredK.store(x->getIntAttribute("measuredK", 0));
            // 起動ではミュートを前の状態に戻す（v0.28・仕様書 11 章）。v0.27 までの保存にはないので外して開く。
            // ないセンドのミュートは applySendsAndFolds で外す
            p.voiceMute.store(x->getBoolAttribute("voiceMute", false));
            p.voiceMutes[1].store(split && x->getBoolAttribute("voiceMuteR", false));
            // 配信以外の側（仕様書 2.115）。前の版の保存にはないので配信の側と同じ（前のミュート ON は両方 ON）
            p.voiceMutesOther[0].store(x->getBoolAttribute("voiceMuteOther", p.voiceMutes[0].load()));
            p.voiceMutesOther[1].store(split && x->getBoolAttribute("voiceMuteOtherR", p.voiceMutes[1].load()));
            p.okeMute.store(x->getBoolAttribute("okeMute", false));
            p.masterMute.store(x->getBoolAttribute("masterMute", false));   // 前の版の保存にはないので OFF（仕様書 2.98）
            for (auto& m : p.sendMutes)
                m.store(false);
            if (auto* sends = root.getChildByName("SENDS"))
                for (auto* s : sends->getChildWithTagNameIterator("SEND")) {
                    const int at = s->getIntAttribute("index", -1);
                    if (juce::isPositiveAndBelow(at, kMaxSends))
                        p.sendMutes[static_cast<size_t>(at)].store(s->getBoolAttribute("mute", false));
                }
        } else if (!split) {
            // どちらかをミュートしていたら「1 つ」でもミュートのまま。見えない列のミュートは残さない（仕様書 11.1）
            if (p.voiceMutes[1].load())
                p.voiceMutes[0].store(true);
            p.voiceMutes[1].store(false);
            if (p.voiceMutesOther[1].load())
                p.voiceMutesOther[0].store(true);
            p.voiceMutesOther[1].store(false);
        } else if (!wasSplit) {
            p.voiceMutes[1].store(p.voiceMutes[0].load());
            p.voiceMutesOther[1].store(p.voiceMutesOther[0].load());
        }
        for (int i = 0; i < kMonitorPointCount; ++i) {
            // v0.15 までの保存にない行：足したセンドは消えていて、BGM は聞こえる（仕様書 5.7）
            const bool missingValue = i == BgmOut ? true : i >= SendReturn2 ? false : p.monitorOn[static_cast<size_t>(i)].load();
            p.monitorOn[static_cast<size_t>(i)].store(x->getBoolAttribute("monitorOn" + juce::String(i), missingValue));
            p.monitorGain[static_cast<size_t>(i)].store(static_cast<float>(x->getDoubleAttribute("monitorGain" + juce::String(i), 1.0)));
        }
        p.bgmAuto.store(x->getBoolAttribute("bgmAuto", false));
        p.bgmGain.store(get("bgmGain", 0.25118864f));
        p.bgmOneLoop.store(x->getBoolAttribute("bgmOneLoop", false));
        // フェードとクロスフェード（仕様書 2.104）。0〜5 秒に収める。値が書いていない古い保存は、
        // 足したときと同じ 2 秒・2 秒・ON で開く（仕様書 2.136。v1.00 までは 0 秒・0 秒・OFF で開いていた）
        const auto fadeOf = [&x](const char* name) {
            const double v = x->getDoubleAttribute(name, static_cast<double>(BgmPlayer::kDefaultFadeSeconds));
            return std::isfinite(v) ? juce::jlimit(0.0f, BgmPlayer::kMaxFadeSeconds, static_cast<float>(v)) : BgmPlayer::kDefaultFadeSeconds;
        };
        p.bgmFadeIn.store(fadeOf("bgmFadeIn"));
        p.bgmFadeOut.store(fadeOf("bgmFadeOut"));
        p.bgmCrossfade.store(x->getBoolAttribute("bgmCrossfade", true));
        // v0.20 までの保存にない値は、足したときと同じ ON にする（仕様書 5.7）
        p.bgmEqOn.store(x->getBoolAttribute("bgmEqOn", true));
        for (int i = 0; i < kMaxSends; ++i)
            p.slotEqOn[static_cast<size_t>(i)].store(x->getBoolAttribute("slotEq" + juce::String(i), true));
        if (!switching)
            p.bgmMute.store(x->getBoolAttribute("bgmMute", false));
        p.limiterOn.store(x->getBoolAttribute("limiterOn", true));   // 前の版の保存は ON で開く（仕様書 5.8）
        // 音量の自動調整（仕様書 2.113）。前の版のセーブデータは OFF・−18・まだ測っていない。壊れた値は使わない
        p.autoGainOn.store(x->getBoolAttribute("autoGainOn", false));
        p.autoGainTarget.store(static_cast<float>(AutoGain::clampTarget(x->getDoubleAttribute("autoGainTarget", AutoGain::kTargetDefault))));
        {
            const double measured = x->getDoubleAttribute("autoGainMeasured", LoudnessMeter::kNoValue);
            p.autoGainMeasured.store(static_cast<float>(AutoGain::hasMeasured(measured) && measured < 10.0 ? measured : LoudnessMeter::kNoValue));
        }
        p.autoGainRestart.fetch_add(1, std::memory_order_release);   // ON なら読んだセーブデータの最初の量へ移り直す
        for (int i = 0; i < kStripFxCount; ++i) {
            auto& fx = p.stripFx[static_cast<size_t>(i)];
            const juce::String n(i);
            fx.on.store(x->getBoolAttribute("fxOn" + n, false));
            fx.highPassHz.store(static_cast<float>(x->getDoubleAttribute("fxHighPass" + n, 80.0)));
            fx.expanderRatio.store(static_cast<float>(x->getDoubleAttribute("fxRatio" + n, 2.1)));
            fx.compReduction.store(static_cast<float>(x->getDoubleAttribute("fxReduction" + n, 0.0)));
            fx.compGainDb.store(static_cast<float>(x->getDoubleAttribute("fxGain" + n, 0.0)));
            fx.deEssThresholdDb.store(static_cast<float>(x->getDoubleAttribute("fxDeEss" + n, -20.0)));
            // 強さのない前の版の保存は初期値の 60 で OFF に読む。前は 0 で OFF だったので開いたときの音は同じ（仕様書 2.97）
            const bool hasReverb = x->hasAttribute("fxReverb" + n);
            fx.reverbAmount.store(hasReverb ? static_cast<float>(x->getDoubleAttribute("fxReverb" + n, 0.0)) : kReverbStartAmount);
            fx.reverbSeconds.store(static_cast<float>(x->getDoubleAttribute("fxReverbSeconds" + n, 1.5)));
            // ON/OFF のない前の版の保存は、バーを上げていれば ON で読む
            fx.reverbOn.store(x->getBoolAttribute("fxReverbOn" + n, hasReverb && fx.reverbAmount.load() > 0.0f));
            // 値のない前の版の保存は今までどおり OFF で読む。声の最初の ON（仕様書 2.97）は初めて起動したときだけ。開いたときの音を変えない
            fx.limiterOn.store(x->getBoolAttribute("fxLimiter" + n, false));
            // v0.24 までの保存にはない。全部「使う」で読むので音は変わらない（仕様書 5.9）
            fx.highPassOn.store(x->getBoolAttribute("fxHighPassOn" + n, true));
            fx.expanderOn.store(x->getBoolAttribute("fxExpanderOn" + n, true));
            fx.compOn.store(x->getBoolAttribute("fxCompOn" + n, true));
            fx.gainOn.store(x->getBoolAttribute("fxGainOn" + n, true));
            fx.deEssOn.store(x->getBoolAttribute("fxDeEssOn" + n, true));
        }
        // 足した列の内蔵リバーブは使わない。内蔵リバーブがあったのは別の入力だけで、2.142 で「ずれ調整」に替えた。
        // 前のセーブデータで ON にしていても OFF で読む（その人は音が変わる。仕様書 2.142）
        for (int i = 0; i < kMaxSends; ++i)
            p.stripFx[static_cast<size_t>(stripFxOfSlot(i))].reverbOn.store(false);
        for (int a = 0; a < kMaxSends; ++a)
            for (int b = 0; b < kMaxSends; ++b)
                p.inputSendAmount[static_cast<size_t>(a)][static_cast<size_t>(b)].store(static_cast<float>(x->getDoubleAttribute("inSend" + juce::String(a) + "_" + juce::String(b), 0.0)));
        clampLoadedValues();
        // 曲は最後に変える。自動の ON/OFF を見て流し始めることがある（仕様書 11.1）
    }

    MixerEngine& engine_;
    PluginHost& host_;
    juce::File folder_;
    CrashMarker marker_;
    double sampleRate_ = 48000.0;
    int maxBlock_ = 256;
    bool audioRunning_ = false;
    bool dirty_ = false;
    double dirtySince_ = 0.0;
    double now_ = 0.0;
    Songs songs_{};
    juce::String currentSave_;
    juce::StringArray saveNames_;
    SaveParams savedParams_;
    juce::int64 savedStructure_ = 0;
    juce::int64 lastSavedHash_ = 0;
    juce::int64 lastSubmittedHash_ = 0;   // 保存の係へ最後に渡した中身（仕様書 2.124）
    std::optional<MuteState> switchMutes_;   // 切り替えた先のミュート（仕様書 2.128）
    SaveWriter writer_;                   // 保存の係（仕様書 2.124）
    bool sessionReadable_ = true;   // 読めない session.xml を「1 つ前の保存」へ写さない
    bool sessionLocked_ = false;    // 起動のときに開けなかった
    bool saveFailing_ = false;
    PcSource pcSource_;
    bool vstChanged_ = false;
    double lastVstSaveAt_ = -1.0e9;
    bool stickyModified_ = false;    // 閉じる前から変更があった、または削除してどこにも残っていない
    bool slotsModified_ = false;
    bool baselinePending_ = true;
    double baselineAt_ = -1.0;
    juce::int64 structureAtBaseline_ = 0;
    std::array<ColumnData, kColumns> columns_;
    std::array<SendState, kMaxSends> sends_;
    std::array<bool, kFoldCount> folded_{};
    static std::array<int, kColourIds> noColours()
    {
        std::array<int, kColourIds> none{};
        none.fill(-1);
        return none;
    }
    // 最初の色（仕様書 2.147）。セーブデータを読む前と、読めずに空で始めたとき
    static std::array<int, kColourIds> initialColours()
    {
        auto c = noColours();
        c[static_cast<size_t>(foldIdOfVoice(0))] = 0;
        c[static_cast<size_t>(foldIdOfVoice(1))] = 0;
        c[static_cast<size_t>(kOkeColour)] = 2;
        c[static_cast<size_t>(kOkeColour + 1)] = 7;
        c[static_cast<size_t>(kOkeColour + 2)] = 4;
        return c;
    }
    std::array<int, kColourIds> colours_ = initialColours();
    bool masterLocked_ = true;   // 最初はロック（仕様書 2.92）
};

} // namespace unleashing
