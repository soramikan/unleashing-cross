// 音を動かさずに画面だけを確かめるための窓口。見本と同じ値を返す。
#pragma once

#include <JuceHeader.h>

#include <map>

#include <utility>
#include <vector>

#include "Controls.h"
#include "MixerModel.h"
#include "../DriverNames.h"

namespace unleashing::ui {

class DemoModel : public MixerModel {
public:
    explicit DemoModel(bool alerts) : alerts_(alerts)
    {
        auto& p = engine_.params;
        p.voiceFader.store(dbToGain(-3.0f));
        p.voiceFaders[1].store(dbToGain(-6.0f));
        p.okeFader.store(dbToGain(-6.0f));
        p.masterFader.store(1.0f);
        p.sendReturn[0].store(dbToGain(-10.0f));
        p.sendReturn[1].store(dbToGain(-12.0f));
        p.sendAmount[0][0].store(dbToGain(-12.0f));
        p.sendAmount[1][0].store(dbToGain(-18.0f));
        p.headphones.store(dbToGain(-6.0f));
        const float gains[kMonitorPointCount] = {-3.0f, -3.0f, -8.0f, -6.0f, -6.0f, 0.0f, -8.0f, -8.0f, -8.0f, 0.0f, -8.0f, -8.0f};
        for (size_t i = 0; i < kMonitorPointCount; ++i)
            p.monitorGain[i].store(dbToGain(gains[i]));
        if (alerts) {
            p.voiceMute.store(true);
            p.voiceMutesOther[0].store(true);   // 両方（仕様書 2.115）
            p.monitorOn[MasterOut].store(true);
        }
        sendList = {{0, ja("リバーブ"), SlotSend}, {1, ja("ディレイ"), SlotSend}};
        // 本体（MixerController）と同じ最初の形。内蔵リバーブは OFF で強さ 60・声の内蔵リミッターは ON（仕様書 2.97）
        for (auto& fx : engine_.params.stripFx) {
            fx.reverbOn.store(false);
            fx.reverbAmount.store(kReverbStartAmount);
        }
        for (int s = 0; s < kVoiceStrips; ++s)
            engine_.params.stripFx[static_cast<size_t>(stripFxOfVoice(s))].limiterOn.store(true);
    }

    MixerEngine::Params& params() override { return engine_.params; }

    MeterPeaks readMeters() override
    {
        const auto level = [](float heightPercent) { return dbToGain(faderTaper().dbOf(heightPercent / 100.0f)); };
        MeterPeaks m;
        m.voice = {level(58.0f), level(44.0f)};
        m.voiceRight = {level(50.0f), level(40.0f)};   // ステレオの声の右（仕様書 2.87）
        m.voiceIn = {level(56.0f), level(40.0f)};
        if (voiceInDemo[0] >= 0.0f)
            m.voiceIn = voiceInDemo;   // ミュート中の知らせの試験（仕様書 2.64）
        m.sendL = {level(34.0f), level(14.0f), 0.0f, 0.0f};
        m.sendR = {level(30.0f), level(12.0f), 0.0f, 0.0f};
        m.okeL = level(46.0f);
        m.okeR = level(42.0f);
        m.masterL = alerts_ ? 1.5f : level(68.0f);
        m.masterR = alerts_ ? 1.5f : level(64.0f);
        return m;
    }

    TopInfo topInfo() override
    {
        TopInfo t;
        t.driver = "Yamaha Steinberg USB ASIO";
        t.obsConnected = !alerts_;
        t.format = ja("48 kHz・128 サンプル");
        if (alerts_)
            t.problem = ja("音が途切れています。ASIO 設定でバッファを増やしてください");
        if (scanDemo.running)
            t.notice = ja("VST を調べています ") + juce::String(scanDemo.done) + " / " + juce::String(scanDemo.total);
        if (wasapiDemo) {
            // WASAPI で動かしている見本（仕様書 2.36）
            t.driver = drivernames::wasapi();
            t.wasapi = true;
            t.format = ja("48 kHz・480 サンプル");
        }
        return t;
    }

    std::vector<DetailLine> details() override
    {
        return {{ja("サンプルレート"), "48 kHz"}, {ja("バッファ"), ja("128 サンプル")}, {ja("ASIO の往復"), "7.2 ms"}, {ja("PC の音に足している遅延"), "8.7 ms"}, {ja("負荷"), "18 %"}, {ja("音切れ：間に合わなかった"), ja("0 回")}};
    }
    double directTrimMs() override { return trimMs; }
    void setDirectTrimMs(double ms) override { trimMs = ms; }

    void changed() override {}
    juce::StringArray drivers() override { return {"Yamaha Steinberg USB ASIO", "ASIO Fireface USB", drivernames::wasapi()}; }
    bool wasapiDemo = false;   // WASAPI で動かしている見本（仕様書 2.36）
    void selectDriver(const juce::String&) override {}
    void showAsioPanel() override {}

    SettingsChoice voiceInputs(int strip) override
    {
        if (wasapiDemo)
            return {{ja("マイク (USB Microphone)（モノ）"), ja("マイク (USB Microphone)（ステレオ）"), ja("マイク (Realtek(R) Audio)（モノ）"), ja("マイク (Realtek(R) Audio)（ステレオ）")}, 0};
        if (split)
            return {{ja("IN 1（左）"), ja("IN 2（右）"), ja("IN 3")}, strip == 0 ? 0 : 1};
        return {{ja("IN 1（モノ）"), ja("IN 2（モノ）"), ja("IN 3（モノ）"), ja("IN 1 + IN 2（ステレオ）")}, stereoInput ? 3 : 2};
    }
    // 欄に出す 1 つだけ。見本の一覧は小さいので一覧から引く（作り直しても軽い。数える試験が継いだ口を通らないように名前で呼ぶ）
    SettingsChoice voiceInputChosen(int strip) override { return onlyChosen(DemoModel::voiceInputs(strip)); }
    void selectVoiceInput(int, int) override {}
    bool voiceHasTwoInputs() override { return split || stereoInput; }
    bool voiceSplit() override { return split; }
    void setVoiceSplit(bool on) override
    {
        split = on;
        engine_.params.voiceSplit.store(on);
    }

    bool okeDirect() override { return direct; }
    void setOkeDirect(bool on) override
    {
        direct = on;
        engine_.params.okeDirect.store(on);
    }
    SettingsChoice okeInputs() override { return {{"CABLE Input"}, 0}; }
    void selectOkeInput(int) override {}
    void refreshOkeInputs() override {}
    juce::String okeStatus() override { return {}; }

    bool pcAppsOnly() override { return appsOnly; }
    void setPcAppsOnly(bool only) override { appsOnly = only; }
    std::vector<PcAppView> pcApps() override
    {
        if (demoApps_.empty()) {
            struct Sample {
                const char* key;
                const char* name;
                bool on, running, system;
                float peak;
            };
            static const Sample samples[] = {
                {"*system", "システム音（Windows の通知音など）", false, true, true, 0.0f},
                {"chrome.exe", "Google Chrome", true, true, false, 0.35f},
                {"discord.exe", "Discord", false, true, false, 0.2f},
                {"spotify.exe", "Spotify", true, true, false, 0.5f},
                {"obs64.exe", "OBS Studio", false, true, false, 0.0f},
                {"game.exe", "ゲームのアプリ", true, false, false, 0.0f},
            };
            for (const auto& s : samples) {
                auto row = std::make_unique<DemoApp>();
                row->view.key = juce::String::fromUTF8(s.key);
                row->view.name = ja(s.name);
                row->view.on = s.on;
                row->view.running = s.running;
                row->view.system = s.system;
                row->view.peak = s.peak;
                demoApps_.push_back(std::move(row));
            }
        }
        std::vector<PcAppView> out;
        for (const auto& row : demoApps_)
            out.push_back(row->view);
        return out;
    }
    void setPcAppOn(const juce::String& key, bool on) override
    {
        for (auto& row : demoApps_)
            if (row->view.key == key)
                row->view.on = on;
    }
    // 試験から：アプリのトラックの親子の行にする（仕様書 2.122）
    void setPcAppFamilyForTest(const juce::String& key, bool family)
    {
        pcApps();
        for (auto& row : demoApps_)
            if (row->view.key == key)
                row->view.familyOfColumn = family;
    }
    void openVolumeMixer() override { volumeMixerOpened = true; }
    void pcAppVolumeMoved(const juce::String&) override { ++pcVolumeMoves; }
    bool appsOnly = false;
    bool volumeMixerOpened = false;
    int pcVolumeMoves = 0;

    // 出力する場所（仕様書 2.62）
    SettingsChoice slotTargets(int slot) override
    {
        SettingsChoice c;
        c.items.add(ja("配信に流れる音"));
        c.items.add("ADAT (3+4)");
        c.items.add("CABLE Input");
        c.selected = demoSlotTarget[static_cast<size_t>(slot)];
        return c;
    }
    void selectSlotTarget(int slot, int index) override { demoSlotTarget[static_cast<size_t>(slot)] = index; }
    juce::String slotTargetName(int slot) override
    {
        const auto c = slotTargets(slot);
        return c.selected > 0 ? c.items[c.selected] : juce::String();
    }
    juce::String slotTargetProblem(int) override { return demoSlotTargetProblem; }
    std::array<int, kMaxSends> demoSlotTarget{};
    juce::String demoSlotTargetProblem;

    // ジュークボックスのキー（仕様書 2.63）
    std::vector<HotkeyRow> bgmKeyRows() override
    {
        std::vector<HotkeyRow> rows;
        for (int k = 0; k < kBgmKeys; ++k) {
            const auto at = hotkeys.find(kHotkeyBgm + k);
            rows.push_back({kHotkeyBgm + k, {}, at != hotkeys.end() ? at->second : juce::String(), k == demoBgmKeyProblemRow ? ja("キーを受け取る仕組みを始められませんでした") : juce::String(),
                            at != hotkeys.end() ? demoLinks(at->second, kHotkeyBgm + k, -1) : juce::String()});
        }
        return rows;
    }
    int demoBgmKeyProblemRow = -1;


    std::vector<SendInfo> sends() override { return sendList; }
    void moveSlotColumn(int slot, int position) override
    {
        const auto at = std::find_if(sendList.begin(), sendList.end(), [&](const SendInfo& s) { return s.index == slot; });
        if (at == sendList.end())
            return;
        const SendInfo moved = *at;
        sendList.erase(at);
        sendList.insert(sendList.begin() + juce::jlimit(0, static_cast<int>(sendList.size()), position), moved);
    }

    // 種類ごとに数える（MixerController と同じ）
    juce::String nextName(int kind) const
    {
        if (kind == SlotJukebox)
            return "BGM";
        const auto base = ja(kind == SlotInput ? "別の入力 " : kind == SlotPad ? "効果音 " : kind == SlotApp ? "アプリ " : "センド ");
        for (int number = 1;; ++number) {
            const auto name = base + juce::String(number);
            if (std::none_of(sendList.begin(), sendList.end(), [&](const SendInfo& s) { return s.name == name; }))
                return name;
        }
    }

    void recorderDiscard() override
    {
        recorderDemo = {};
    }

    void addSlot(int kind) override
    {
        if (kind == SlotOutput)
            kind = SlotInput;   // 出力の列はやめた（仕様書 2.80）
        if (kind == SlotJukebox && std::any_of(sendList.begin(), sendList.end(), [](const SendInfo& s) { return s.kind == SlotJukebox; }))
            return;
        for (int i = 0; i < kMaxSends; ++i) {
            const bool used = std::any_of(sendList.begin(), sendList.end(), [&](const SendInfo& s) { return s.index == i; });
            if (!used) {
                sendList.push_back({i, nextName(kind), kind});
                engine_.params.slotKind[static_cast<size_t>(i)].store(engineSlotKind(kind));
                engine_.params.slotEqOn[static_cast<size_t>(i)].store(kind == SlotPad || kind == SlotApp);
                engine_.params.sendAmount[0][static_cast<size_t>(i)].store(kind == SlotSend ? 0.25118864f : 0.0f);
                engine_.params.monitorOn[static_cast<size_t>(sendReturnPoint(i))].store(kind != SlotApp);   // アプリの列は最初は OFF（仕様書 2.114）
                if (kind == SlotApp)
                    engine_.params.stripFx[static_cast<size_t>(stripFxOfSlot(i))].limiterOn.store(true);
                if (kind == SlotJukebox) {
                    // 本物と同じ足したときの形（仕様書 2.136）。順に・常に・フェード 2 秒ずつ・クロスフェード ON
                    engine_.params.bgmEqOn.store(true);
                    engine_.params.bgmAuto.store(false);
                    engine_.params.bgmFadeIn.store(BgmPlayer::kDefaultFadeSeconds);
                    engine_.params.bgmFadeOut.store(BgmPlayer::kDefaultFadeSeconds);
                    engine_.params.bgmCrossfade.store(true);
                }
                padOverlapDemo[static_cast<size_t>(i)] = kind == SlotPad;   // 効果音は最初は「重ねて再生」（仕様書 2.137）
                return;
            }
        }
    }
    void removeSend(int index) override
    {
        sendList.erase(std::remove_if(sendList.begin(), sendList.end(), [&](const SendInfo& s) { return s.index == index; }), sendList.end());
        for (auto& s : sendList)
            if (juce::isPositiveAndBelow(index, kMaxSends))
                s.fromSlot[static_cast<size_t>(index)] = false;
    }

    // センドの送る元（仕様書 2.28）。本物と同じく、OFF の元から送る量は 0 にする
    void setSendSource(int send, int source, bool on) override
    {
        for (auto& s : sendList) {
            if (s.index != send || s.kind != SlotSend)
                continue;
            if (source < 0) {
                s.fromVoice = on;
                engine_.params.sendAmount[0][static_cast<size_t>(send)].store(on ? 0.25118864f : 0.0f);
            } else if (juce::isPositiveAndBelow(source, kMaxSends)) {
                s.fromSlot[static_cast<size_t>(source)] = on;
                engine_.params.inputSendAmount[static_cast<size_t>(source)][static_cast<size_t>(send)].store(on ? 0.25118864f : 0.0f);
            }
        }
    }
    void renameSend(int index, const juce::String& name) override
    {
        for (auto& s : sendList)
            if (s.index == index)
                s.name = name;
    }

    // 「なし」・ASIO の入力・Windows の入力デバイス（仕様書 2.80・2.142）
    SettingsChoice slotInputs(int) override
    {
        SettingsChoice c{{ja("なし"), ja("IN 1（モノ）"), ja("IN 2（モノ）"), ja("IN 1 + IN 2（ステレオ）"), ja("デジタル オーディオ インターフェイス (USB Capture HDMI)"), ja("マイク (USB Audio Device)")}, slotInputSelected, {}};
        c.sections.push_back({4, ja("Windows の入力デバイス")});
        return c;
    }
    SettingsChoice slotInputChosen(int slot) override { return onlyChosen(DemoModel::slotInputs(slot)); }
    void selectSlotInput(int, int index) override { slotInputSelected = index; }
    juce::String slotInputProblem(int) override { return demoSlotInputProblem; }
    int slotTrimMs(int) override { return demoSlotTrimMs; }
    void setSlotTrimMs(int, int ms) override { demoSlotTrimMs = juce::jlimit(-300, 300, ms); }
    juce::String demoSlotInputProblem;
    int demoSlotTrimMs = 0;
    PadView padView(int, int pad) override
    {
        PadView v{padPaths[static_cast<size_t>(pad)], {}, padPlaying == pad, padKeys[static_cast<size_t>(pad)]};
        v.linked = demoLinks(v.key, -1, pad);
        return v;
    }
    void setPadFile(int, int pad, const juce::String& path) override { padPaths[static_cast<size_t>(pad)] = path; }
    void togglePad(int, int pad) override
    {
        if (padPlaying == pad)
            padPlaying = -1;
        else if (padPaths[static_cast<size_t>(pad)].isNotEmpty())
            padPlaying = pad;
    }
    juce::String setPadKey(int, int pad, unsigned key) override
    {
        if (padKeyRefusal.isEmpty())
            padKeys[static_cast<size_t>(pad)] = chordName(chordOf(0, key));
        return padKeyRefusal;
    }
    void clearPadKey(int, int pad) override { padKeys[static_cast<size_t>(pad)].clear(); }
    bool padOverlap(int slot) override { return juce::isPositiveAndBelow(slot, kMaxSends) && padOverlapDemo[static_cast<size_t>(slot)]; }
    void setPadOverlap(int slot, bool overlap) override
    {
        if (juce::isPositiveAndBelow(slot, kMaxSends))
            padOverlapDemo[static_cast<size_t>(slot)] = overlap;
    }
    std::array<bool, kMaxSends> padOverlapDemo{};   // 仕様書 2.126
    juce::String padKeyProblem(int, int) override { return padKeyTaken; }
    void pauseHotkeys(bool paused) override { hotkeysPaused = paused; }
    bool alwaysOnTop() override { return alwaysOnTopDemo; }
    void setAlwaysOnTop(bool on) override { alwaysOnTopDemo = on; }
    bool translucent() override { return translucentDemo; }
    void setTranslucent(bool on) override { translucentDemo = on; }
    int languageChoice() override { return languageDemo < 0 ? static_cast<int>(lang::current()) : languageDemo; }
    void setLanguageChoice(int choice) override { languageDemo = choice; }
    // キーを入れる（仕様書 2.101）。試験は demoKeys でキーを押した形にする
    void beginKeyCapture() override
    {
        demoCapture.begin();
        ++captureBegins;
    }
    KeyCaptureView keyCapture() override
    {
        return {demoCapture.phase, chordName(demoCapture.chord), demoCapture.phase == ChordCapture::Done ? packChord(demoCapture.chord) : 0u};
    }
    void endKeyCapture() override { demoCapture = {}; }
    void demoKey(unsigned key, bool down) { demoCapture.key(key, down); }
    // 全部押してから全部離す
    void demoKeys(std::initializer_list<unsigned> keys)
    {
        for (const auto k : keys)
            demoCapture.key(k, true);
        for (const auto k : keys)
            demoCapture.key(k, false);
    }
    // 鎖のマークの相手（見本は名前が同じキーだけを数える）
    juce::String demoLinks(const juce::String& key, int exceptId, int exceptPad)
    {
        if (key.isEmpty())
            return {};
        juce::StringArray names;
        for (const auto& [id, text] : hotkeys)
            if (id != exceptId && text == key)
                names.add(ja("「") + juce::String(id) + ja("」"));
        for (int p = 0; p < PadPlayer::kPads; ++p)
            if (p != exceptPad && padKeys[static_cast<size_t>(p)] == key)
                names.add(ja("「効果音」の ") + juce::String(p + 1));
        return names.isEmpty() ? juce::String() : ja("一緒に動きます：") + names.joinIntoString(ja("・"));
    }

    SettingsChoice extraOutputs() override { return {extraItems, extraSelected}; }
    void selectExtraOutput(int index) override
    {
        extraSelected = index;
        engine_.params.extraActive.store(index > 0);
    }
    ExtraSend extraSend() override
    {
        return engine_.params.extraVoiceOnly.load() ? ExtraSend::Voice : ExtraSend::Master;
    }
    void setExtraSend(ExtraSend send) override
    {
        engine_.params.extraVoiceOnly.store(send != ExtraSend::Master);
    }
    juce::String extraOutputName() override { return extraSelected > 0 ? extraItems[extraSelected] : juce::String(); }
    juce::String extraOutputProblem() override { return extraProblemText; }

    // Windows のマイクとして送る（仕様書 8.5）の見本。つなぐは成功したことにする
    MicChoice micOutputs() override
    {
        MicChoice c;
        c.names = {"Analog (1+2) (RME Babyface Pro)", ja("マイク (C922 Pro Stream Webcam)")};
        c.rates = {48000, 16000};
        c.selected = micSelected;
        c.attached = micAttached;
        c.broken = micBroken;
        return c;
    }
    void connectMic(int index, std::function<void(juce::String)> done) override
    {
        micAttached = index;
        micSelected = index;
        done({});
    }
    void detachMic(std::function<void(juce::String)> done) override
    {
        micAttached = -1;
        micSelected = -1;
        done({});
    }
    juce::String takeMicNotice() override { return std::exchange(micNoticeForTest, {}); }
    int micSelected = -1, micAttached = -1;
    bool micBroken = false;
    juce::String micNoticeForTest;   // 試験用：済んだ後の知らせ（最終チェック 1 回目の E3）

    SongView songView(int row) override
    {
        const auto idx = static_cast<size_t>(row);
        const bool current = row == songCurrent && songPaths[idx].isNotEmpty();
        return {songPaths[idx], songProblems[idx], current, current && engine_.params.bgmTransport.load() == BgmPlayer::Playing};
    }
    void setSong(int row, const juce::String& path) override
    {
        songPaths[static_cast<size_t>(row)] = path;
        if (songCurrent < 0 || songPaths[static_cast<size_t>(songCurrent)].isEmpty())
            songCurrent = path.isNotEmpty() ? row : -1;
    }
    void jumpToSong(int row) override
    {
        songCurrent = row;
        engine_.params.bgmTransport.store(BgmPlayer::Playing);
    }
    void nextSong() override { ++nextPressed; }
    void previousSong() override { ++previousPressed; }
    void setBgmTransport(int transport) override
    {
        if (transport == BgmPlayer::Stopped || std::any_of(songPaths.begin(), songPaths.end(), [](const juce::String& p) { return p.isNotEmpty(); }))
            engine_.params.bgmTransport.store(transport);
    }

    bool isFolded(int foldId) override { return folded[static_cast<size_t>(foldId)]; }
    void setFolded(int foldId, bool value) override { folded[static_cast<size_t>(foldId)] = value; }

    std::vector<SlotView> slots(Column col) override
    {
        const auto row = [](const juce::String& name) {
            SlotView v;
            v.name = name;
            return v;
        };
        const auto keyed = [&](const juce::String& name, const juce::String& key) {
            auto v = row(name);
            v.hasSide = true;
            v.keyText = key;
            return v;
        };
        switch (col) {
            case Column::Voice: {
                if (split)
                    return {row(ja("ボーカル EQ（例）")), row(ja("コンプ（例）"))};
                std::vector<SlotView> v{row("Stream Expander"), row("Stream Denoiser"), row("Stream De-Esser"), keyed(ja("コンプ（例）"), ja("なし"))};
                if (alerts_) {
                    v[3].state = SlotView::State::Failed;
                    v[3].hasSide = false;
                    v[3].message = ja("読み込めませんでした");
                }
                return v;
            }
            case Column::VoiceRight: return {row(ja("ギター EQ（例）"))};
            case Column::Aux: return {row(ja("リバーブ（例）"))};
            case Column::Send2: return {row(ja("ディレイ（例）"))};
            case Column::Oke: return direct ? std::vector<SlotView>{} : std::vector<SlotView>{keyed(ja("ダッカー（例）"), ja("マイク（VST 後）"))};
            case Column::Master: return {row("Awakening")};
            default: return {};
        }
    }

    void toggleSlot(Column, int) override {}
    void removeSlot(Column, int) override {}
    void moveSlot(Column, int, int) override {}

    // 内蔵フィルタの行（仕様書 2.19）。見本の VST は動かないので、内蔵フィルタの位置だけ変える
    std::array<int, kColumnCount> demoFilterAt{};

    int filterRow(Column col) override
    {
        bool has = col == Column::Voice || col == Column::VoiceRight;
        for (const auto& s : sends())
            has = has || (sendColumn(s.index) == col && s.kind == SlotInput);
        if (!has)
            return -1;
        return juce::jlimit(0, static_cast<int>(slots(col).size()), demoFilterAt[static_cast<size_t>(col)]);
    }

    void moveRow(Column col, int from, int to) override
    {
        const int at = filterRow(col);
        if (at < 0 || from == to)
            return;
        int next = at;
        if (from == at)
            next = to;
        else if (from < at && to >= at)
            next = at - 1;
        else if (from > at && to <= at)
            next = at + 1;
        demoFilterAt[static_cast<size_t>(col)] = next;
    }

    void openSlot(Column, int) override {}
    void resumeSlot(Column, int) override {}
    SettingsChoice slotKeys(Column, int) override { return {{ja("なし"), ja("マイク（VST 前）"), ja("マイク（VST 後）"), ja("PC の音"), ja("リバーブ")}, 0}; }
    bool slotKeyNeedsReload(Column, int, int) override { return false; }
    juce::String selectSlotKey(Column, int, int) override { return {}; }
    std::vector<juce::PluginDescription> plugins() override
    {
        std::vector<juce::PluginDescription> out;
        if (scanDemo.running || legacyDemo)
            for (const char* name : {"Awakening", "Stream De-Esser", "Stream Expander"}) {
                juce::PluginDescription d;
                d.name = name;
                d.manufacturerName = "Yuruico Vaisravana";
                out.push_back(d);
                if (legacyDemo) {
                    d.pluginFormatName = "VST";
                    out.push_back(d);
                }
            }
        return out;
    }
    ScanProgress scanProgress() override { return scanDemo; }
    void addPlugin(Column, const juce::PluginDescription&) override {}
    juce::StringArray vstFolders() override { return {"C:\\Program Files\\Common Files\\VST3"}; }
    void addVstFolder(const juce::File&) override {}
    void removeVstFolder(int) override {}
    void rescan() override {}
    juce::StringArray excludedPlugins() override { return {}; }
    SettingsChoice sampleRates() override { return {{"44.1 kHz", "48 kHz", "96 kHz"}, 1}; }
    void selectSampleRate(int) override {}
    // いちばん上に「なし」（仕様書 2.77）。ASIO のときは出力の組の下に Windows の再生デバイス（2.73）
    SettingsChoice headphoneOutputs() override
    {
        // 「なし」と ASIO の出力の組だけ。WASAPI は「なし」だけ（仕様書 2.80）
        if (wasapiDemo)
            return {{ja("なし")}, 0};
        SettingsChoice c{{ja("なし"), "OUT 1/2", "PH 3/4"}, direct ? 1 : 2};
        if (demoPhonesNone)
            c.selected = 0;
        return c;
    }
    void selectHeadphoneOutput(int index) override
    {
        if (!wasapiDemo)
            demoPhonesNone = index == 0;
    }
    bool phonesNone() override { return demoPhonesNone || wasapiDemo; }
    bool demoPhonesNone = false;      // 試験用（仕様書 2.77）
    juce::String hotkeyText() override { return "Ctrl + Alt + M"; }

    // 「ホットキー」と「VST」のタブ（仕様書 2.30・2.31）
    std::vector<HotkeyRow> hotkeyRows() override
    {
        const auto keyOf = [this](int id) {
            const auto at = hotkeys.find(id);
            return at != hotkeys.end() ? at->second : juce::String();
        };
        std::vector<HotkeyRow> rows;
        rows.push_back({kHotkeyVoiceMute, ja("マイクのミュート（両方）"), keyOf(kHotkeyVoiceMute), {}});
        rows.push_back({kHotkeyVoiceMuteStream, ja("マイクのミュート（配信だけ）"), keyOf(kHotkeyVoiceMuteStream), {}});   // 仕様書 2.115
        rows.push_back({kHotkeyVoiceMuteOther, ja("マイクのミュート（配信以外）"), keyOf(kHotkeyVoiceMuteOther), {}});
        rows.push_back({kHotkeyOkeMute, ja("PC の音のミュート"), keyOf(kHotkeyOkeMute), {}});
        rows.push_back({kHotkeyVoiceReverb, ja("マイクの内蔵リバーブ"), keyOf(kHotkeyVoiceReverb), {}});
        for (const auto& s : sendList) {
            rows.push_back({kHotkeySlotMute + s.index, ja("「") + s.name + ja("」のミュート"), keyOf(kHotkeySlotMute + s.index), {}});
            // 別の入力の内蔵リバーブは 2.142 でなくした
        }
        rows.push_back({kHotkeyMonitorFixed + VoicePre, ja("モニター：マイク（VST 前）"), keyOf(kHotkeyMonitorFixed + VoicePre), {}});
        rows.push_back({kHotkeyMonitorFixed + VoicePost, ja("モニター：マイク（VST 後）"), keyOf(kHotkeyMonitorFixed + VoicePost), {}});
        for (const auto& s : sendList)
            rows.push_back({kHotkeySlotMonitor + s.index, ja("モニター：「") + s.name + ja("」"), keyOf(kHotkeySlotMonitor + s.index), {}});
        rows.push_back({kHotkeyMonitorFixed + OkePre, ja("モニター：PC の音（そのまま）"), keyOf(kHotkeyMonitorFixed + OkePre), {}});
        rows.push_back({kHotkeyMonitorFixed + OkePost, ja("モニター：PC の音（VST・EQ 後）"), keyOf(kHotkeyMonitorFixed + OkePost), {}});
        rows.push_back({kHotkeyMonitorFixed + MasterOut, ja("モニター：配信の音（VST 後）"), keyOf(kHotkeyMonitorFixed + MasterOut), {}});
        for (auto& row : rows)
            row.linked = demoLinks(row.key, row.id, -1);
        return rows;
    }
    juce::String setHotkeyFor(int id, unsigned key) override
    {
        hotkeys[id] = chordName(chordOf(0, key));
        return {};
    }
    void clearHotkeyFor(int id) override { hotkeys.erase(id); }
    std::vector<ExcludedPlugin> excludedList() override { return excluded; }
    void rescanOne(const juce::String& path) override { rescannedPath = path; single.running = true; single.file = juce::File(path).getFileName(); }
    void cancelRescanOne() override { single.running = false; single.result = ja("やめました"); }
    SingleScan singleScan() override { return single; }
    bool trayOnClose() override { return trayOn; }
    void setTrayOnClose(bool on) override { trayOn = on; }
    bool startWithWindows() override { return startupOn; }
    juce::String setStartWithWindows(bool on) override
    {
        if (startupRefusal.isEmpty())
            startupOn = on;
        return startupRefusal;
    }
    juce::String startupNote() override { return startupOn && startupDisabled ? ja("タスクマネージャーで無効になっています") : juce::String(); }
    bool trayOn = false;
    bool startupOn = false;
    bool startupDisabled = false;
    juce::String startupRefusal;

    LoudnessView loudness() override { return {-17.1f, -16.8f, -17.2f, 1234.0}; }
    bool masterLocked() override { return masterLockedDemo; }
    void setMasterLocked(bool locked) override { masterLockedDemo = locked; }
    bool masterLockedDemo = true;   // 最初はロック（仕様書 2.92）
    int trackColour(int id) override { return juce::isPositiveAndBelow(id, kColourIdCount) ? colours[static_cast<size_t>(id)] : -1; }
    void setTrackColour(int id, int colour) override
    {
        if (juce::isPositiveAndBelow(id, kColourIdCount))
            colours[static_cast<size_t>(id)] = juce::isPositiveAndBelow(colour, kTrackColourCount) ? colour : -1;
    }
    std::array<int, kColourIdCount> colours = [] {
        std::array<int, kColourIdCount> none{};
        none.fill(-1);
        return none;
    }();
    void resetLoudness() override { ++loudnessResets; }
    int loudnessResets = 0;

    // 音合わせ（仕様書 2.66）。試験が checkDemo に値を入れる
    SoundCheckView checkDemo;
    bool checkRunning = false;
    int checkStarts = 0;
    void startSoundCheck() override
    {
        checkRunning = true;
        ++checkStarts;
    }
    void stopSoundCheck() override { checkRunning = false; }
    SoundCheckView soundCheck() override { return checkDemo; }

    // 音量の自動調整（仕様書 2.113）。試験が autoDemo と autoMeasureDemo に値を入れる
    AutoGainView autoDemo;
    AutoGainMeasureView autoMeasureDemo;
    bool autoMeasureRunning = false;
    int autoMeasureStarts = 0;
    AutoGainView autoGain() override { return autoDemo; }

    // アプリの列（仕様書 2.114）。試験が appDemo に値を入れる
    std::array<AppColumnView, kMaxSends> appDemo{};
    AppColumnView appColumn(int slot) override { return juce::isPositiveAndBelow(slot, kMaxSends) ? appDemo[static_cast<size_t>(slot)] : AppColumnView{}; }
    void setAppColumnApp(int slot, const juce::String& key, const juce::String& name) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return;
        auto& v = appDemo[static_cast<size_t>(slot)];
        v.key = key;
        v.name = name;
        v.running = key.isNotEmpty();
    }
    void startAutoGainMeasure() override
    {
        autoMeasureRunning = true;
        ++autoMeasureStarts;
    }
    void stopAutoGainMeasure() override { autoMeasureRunning = false; }
    AutoGainMeasureView autoGainMeasure() override { return autoMeasureDemo; }

    // スキン（仕様書 2.50）
    int demoSkin = skinIndexOf("classic");
    int skin() override { return demoSkin; }
    void setSkin(int index) override { demoSkin = index; }
    // スキンの読み込み（仕様書 2.69）。試験が置き場を決める
    juce::File demoSkinsFolder;
    SkinImport importSkin(const juce::File& file, bool overwrite) override
    {
        if (demoSkinsFolder == juce::File())
            return MixerModel::importSkin(file, overwrite);
        return importSkinInto(demoSkinsFolder, file, overwrite);
    }
    bool removeSkin(int index) override
    {
        const auto id = skinId(index);
        const auto current = skinId(demoSkin);
        if (demoSkinsFolder == juce::File() || !removeImportedSkin(demoSkinsFolder, index))
            return false;
        demoSkin = id == current ? skinIndexOf("default") : skinIndexOf(current);
        return true;
    }

    // 録音機（仕様書 2.49）。画面の確認用に、押したとおりに状態だけ変える
    RecorderView recorderDemo;
    juce::File savedRecording;
    RecorderView recorder() override { return recorderDemo; }
    void recorderRecord() override { recorderDemo = {RecorderView::Recording, 0.0, 0.0, false, false, {}}; }
    void recorderStop() override
    {
        if (recorderDemo.state == RecorderView::Recording || recorderDemo.state == RecorderView::Playing)
            recorderDemo.state = RecorderView::Stopped;
    }
    void recorderPlay() override
    {
        if (recorderDemo.state == RecorderView::Stopped)
            recorderDemo.state = RecorderView::Playing;
        else if (recorderDemo.state == RecorderView::Playing)
            recorderDemo.state = RecorderView::Stopped;
    }
    void recorderSeek(double seconds) override
    {
        if (recorderDemo.state == RecorderView::Stopped || recorderDemo.state == RecorderView::Playing)
            recorderDemo.position = juce::jlimit(0.0, recorderDemo.length, recorderDemo.position + seconds);
    }
    juce::String recorderSave(const juce::File& file) override
    {
        savedRecording = file;
        recorderDemo.saved = true;
        demoSaveFolder = file.getParentDirectory().getFullPathName();   // 本物と同じく、選んだフォルダーが次の保存先になる（2.67）
        return {};
    }
    // 録音の保存先（仕様書 2.67）
    juce::String demoSaveFolder;
    int openedSaveFolder = 0;
    juce::String recordingSaveFolder() override { return demoSaveFolder.isNotEmpty() ? demoSaveFolder : juce::File::getSpecialLocation(juce::File::userMusicDirectory).getFullPathName(); }
    void setRecordingSaveFolder(const juce::File& folder) override { demoSaveFolder = folder == juce::File() ? juce::String() : folder.getFullPathName(); }
    void openRecordingSaveFolder() override { ++openedSaveFolder; }
    // ミュート中の知らせ（2.64）と大きさを揃える（2.65）の設定
    bool demoAlertFlash = true, demoAlertChime = true, demoMatchLoudness = true;
    bool muteAlertFlash() override { return demoAlertFlash; }
    void setMuteAlertFlash(bool on) override { demoAlertFlash = on; }
    bool muteAlertChime() override { return demoAlertChime; }
    void setMuteAlertChime(bool on) override { demoAlertChime = on; }
    void playMuteChime() override { ++chimes; }
    void muteAlertChanged(bool alerting) override { alertLog.add(alerting ? "on" : "off"); }
    int chimes = 0;
    juce::StringArray alertLog;
    std::array<float, kVoiceStrips> voiceInDemo{-1.0f, -1.0f};   // 負なら決まった見本の値
    bool matchLoudness() override { return demoMatchLoudness; }
    void setMatchLoudness(bool on) override { demoMatchLoudness = on; }

    double displayScale() override { return 1.0; }
    void setDisplayScale(double) override {}
    // 測定は試験から動かす（仕様書 2.95）。startMeasure で測定中にして、試験が measuringDemo と結果を書いて終える
    void startMeasure() override
    {
        ++measureStarts;
        measuringDemo = true;
        measureResultDemo.clear();
        measureOkDemo = false;
    }
    void cancelMeasure() override
    {
        measuringDemo = false;
        measureResultDemo = ja("やめました。何も変えていません");
    }
    bool isMeasuring() override { return measuringDemo; }
    // 測れない理由は試験から入れる（本体はヘッドホンの出力を選ぶ前などに出す・仕様書 2.95・2.129）
    juce::String measureBlockedReason() override { return measureBlockedDemo; }
    juce::String measureBlockedDemo;
    juce::String measureResult() override { return measureResultDemo; }
    bool lastMeasureOk() override { return measureOkDemo; }
    juce::String measureStatus() override { return measureStatusDemo; }
    bool needsSetup() override { return setupNeededDemo; }
    void markSetupSeen() override
    {
        setupNeededDemo = false;
        ++setupSeenCount;
    }
    juce::String defaultOutputName() override { return "Analog (3+4) (RME Babyface Pro)"; }
    int measureStarts = 0;
    bool measuringDemo = false;
    bool measureOkDemo = false;
    juce::String measureResultDemo;
    juce::String measureStatusDemo = ja("まだ測っていません（機材の報告で揃えています）");
    bool setupNeededDemo = false;
    int setupSeenCount = 0;
    SaveInfo saves() override { return saveInfo; }
    void refreshSaves() override {}
    bool saveCurrent() override { return savesWork ? (saveInfo.modified = false, true) : false; }
    bool saveAs(const juce::String& name) override
    {
        if (!savesWork)
            return false;
        saveInfo.names.addIfNotAlreadyThere(name);
        saveInfo.current = name;
        saveInfo.modified = false;
        return true;
    }
    bool renameSave(const juce::String& name) override
    {
        if (!savesWork)
            return false;
        saveInfo.names.removeString(saveInfo.current);
        saveInfo.names.add(name);
        saveInfo.current = name;
        return true;
    }
    bool deleteSave() override
    {
        if (!savesWork)
            return false;
        saveInfo.names.removeString(saveInfo.current);
        saveInfo.current.clear();
        saveInfo.modified = true;
        return true;
    }
    bool switchSave(const juce::String& name) override
    {
        if (!savesWork)
            return false;
        saveInfo.current = name;
        saveInfo.modified = false;
        return true;
    }

    // 画面の確認で見せる値
    SaveInfo saveInfo{{ja("雑談"), ja("歌枠"), ja("弾き語り")}, ja("歌枠"), false};
    bool savesWork = true;
    ScanProgress scanDemo;
    std::vector<SendInfo> sendList;
    std::map<int, juce::String> hotkeys{{kHotkeyVoiceMute, "Ctrl + Alt + M"}};
    std::vector<ExcludedPlugin> excluded;
    juce::String rescannedPath;
    SingleScan single;
    std::array<bool, kFoldIdCount> folded{};   // PC の音と配信の音も（仕様書 2.98）
    bool split = false;
    bool direct = false;
    bool stereoInput = false;
    double trimMs = 0.0;
    std::array<juce::String, kJukeboxSongs> songPaths;
    std::array<juce::String, kJukeboxSongs> songProblems;
    int songCurrent = -1;
    int nextPressed = 0;
    int previousPressed = 0;
    bool legacyDemo = false;   // 一覧に旧形式の行も出す（画面の確認用）
    int slotInputSelected = 1;
    std::array<juce::String, PadPlayer::kPads> padPaths;
    int padPlaying = -1;
    std::array<juce::String, PadPlayer::kPads> padKeys;
    juce::String padKeyRefusal, padKeyTaken;
    bool hotkeysPaused = false;
    ChordCapture demoCapture;
    int captureBegins = 0;
    bool alwaysOnTopDemo = false;
    bool translucentDemo = false;
    int languageDemo = -1;
    juce::StringArray extraItems{ja("なし"), "CABLE Input", "ASIO ADAT 7 + ADAT 8"};
    int extraSelected = 0;
    juce::String extraProblemText;

private:
    struct DemoApp {
        PcAppView view;
    };
    std::vector<std::unique_ptr<DemoApp>> demoApps_;
    MixerEngine engine_;
    bool alerts_;
};

} // namespace unleashing::ui
