// 画面の写しの状態（--snapshot の --state・仕様書 13 章）。見本の DemoModel と画面にその形を入れる。
// 本体の写し（Main.cpp）と試験（英語と韓国語のはみ出しの数え）で同じものを使う。前は Main.cpp の中だけにあった（最終チェック 1 回目の H9）
#pragma once

#include <JuceHeader.h>

#include "DemoModel.h"
#include "MainComponent.h"

namespace unleashing::ui {

// --state に渡せる名前の全部。approved は見本そのまま
inline const juce::StringArray& snapshotStates()
{
    static const juce::StringArray names{
        "approved", "alerts", "scanning", "picker-legacy", "wasapi", "colours", "pc-apps", "pc-apps-chosen", "app-column", "app-picker",
        "app-doubled", "stereo", "split", "four-sends", "six-sends", "six-mixed", "extra-output", "filter-moved", "folded", "pc-folded",
        "both-folded", "master-mute", "voice-mute-3", "bgm", "bgm-remove", "bgm-mute", "bgm-missing", "recorder", "recording", "playback", "break",
        "pad-bgm", "pad-bgm-problem", "bgm-keys", "strip-panel", "slots", "pad-keys", "input-windows", "input-trim", "input-missing", "loading",
        "save-confirm", "save-name", "save-delete", "settings-measure", "settings", "settings-keys", "settings-vst", "settings-about",
        "auto-gain-down", "auto-gain-on", "auto-gain", "auto-gain-measure", "auto-gain-guard", "auto-gain-low", "details", "setup", "setup-measure",
        "setup-guide", "setup-skipped", "setup-welcome", "picker", "crash", "crash-asio", "mic-caution", "mic-low-rate", "reverb-panel", "save"
    };
    return names;
}

// 画面を作る前に、見本の中身をその状態にする
inline void prepareSnapshotModel(DemoModel& model, const juce::String& state)
{
    model.demoSkin = ui::activeSkinIndex();
    model.saveInfo.modified = state.startsWith("save");
    if (state == "scanning")
        model.scanDemo = {true, 12, 207, 3};
    model.legacyDemo = state == "picker-legacy";
    model.wasapiDemo = state == "wasapi";
    if (state == "colours") {
        // 列の色の見本（仕様書 2.40）。声は青・センドは赤と桃・PC の音は緑
        model.colours[static_cast<size_t>(ui::foldIdOfVoice(0))] = 7;
        model.colours[static_cast<size_t>(ui::foldIdOfSend(0))] = 0;
        model.colours[static_cast<size_t>(ui::foldIdOfSend(1))] = 10;
        model.colours[static_cast<size_t>(ui::kOkeColourId)] = 4;
        model.colours[static_cast<size_t>(ui::kMasterColourId)] = 9;   // 配信に流す音（仕様書 2.91）
        model.masterLockedDemo = false;   // 解除した錠（2.92。最初はロック）
        model.setFolded(ui::foldIdOfSend(1), true);   // 畳んだ列の ■ も見せる
    }
    if (state == "pc-apps" || state == "pc-apps-chosen") {
        // アプリ毎の選択の小窓（仕様書 2.55）
        model.setOkeDirect(true);
        model.appsOnly = state == "pc-apps-chosen";
    }
    if (state == "app-column" || state == "app-picker" || state == "app-doubled") {
        // アプリの列（仕様書 2.114）。2 本目は Discord を選んだ形
        model.addSlot(SlotApp);
        model.addSlot(SlotApp);
        for (const auto& s : model.sends())
            if (s.kind == SlotApp && s.name.endsWith("2")) {
                model.setAppColumnApp(s.index, "discord.exe", "Discord");
                model.appDemo[static_cast<size_t>(s.index)].doubled = state == "app-doubled";
                model.appDemo[static_cast<size_t>(s.index)].doubledOn = "CABLE Input (VB-Audio Virtual Cable)";
            }
    }
    if (state == "stereo") {
        // 声にステレオの入力をつないで「1 つ」の形。音量バーが左右 2 本（仕様書 2.87）
        model.stereoInput = true;
    }
    if (state == "split") {
        // 見本の 2 枚目：左右別・センドを畳む・デスクトップ音声を直接
        model.setVoiceSplit(true);
        model.setOkeDirect(true);
        model.setFolded(ui::foldIdOfSend(0), true);
        model.setFolded(ui::foldIdOfSend(1), true);
    }
    if (state == "four-sends") {
        model.addSend();
        model.addSend();
        model.setVoiceSplit(true);
    }
    if (state == "six-sends") {
        // 足せる列の上限（v0.24）。センド 6 本と左右別で、声の列のフェーダーが短くなる形
        for (int i = 0; i < 4; ++i)
            model.addSend();
        model.stereoInput = true;
        model.setVoiceSplit(true);
    }
    if (state == "six-mixed") {
        // センド 5 本と入力の列。入力の列にも送る行が 5 本出る
        for (int i = 0; i < 3; ++i)
            model.addSend();
        model.addSlot(SlotInput);
    }
    if (state == "extra-output")
        model.extraSelected = 1;   // OBS 以外の出力を選んだ形（v0.27）
    if (state == "filter-moved") {
        // 内蔵フィルタを VST の間へ動かした形（v0.28・仕様書 2.19）。入力の列は VST がないので 1 行だけ
        model.demoFilterAt[static_cast<size_t>(Column::Voice)] = 2;
        model.params().stripFx[stripFxOfVoice(0)].on.store(true);
        model.addSlot(SlotInput);
    }
    if (state == "folded") {
        model.setFolded(ui::foldIdOfVoice(0), true);
        model.setFolded(ui::foldIdOfSend(0), true);
        model.setFolded(ui::foldIdOfSend(1), true);
    }
    // PC の音と配信の音を畳んだ形（仕様書 2.98）
    if (state == "pc-folded" || state == "both-folded")
        model.setFolded(ui::kOkeFoldId, true);
    if (state == "both-folded")
        model.setFolded(ui::kMasterFoldId, true);
    if (state == "master-mute") {
        // 配信の音のミュートと声のミュートと音切れの札（仕様書 2.98）
        model.params().masterMute.store(true);
        model.params().voiceMutes[0].store(true);
        model.params().voiceMutesOther[0].store(true);   // 両方（仕様書 2.115）
    }
    if (state == "voice-mute-3") {
        // マイクのミュートを 3 つに分けた形（仕様書 2.115）。OBS 以外の出力に声だけを送っていて、配信だけミュート
        model.selectExtraOutput(1);
        model.setExtraSend(ui::MixerModel::ExtraSend::Voice);
        model.params().extraActive.store(true);
        model.params().voiceMutes[0].store(true);
    }
    if (state == "bgm" || state == "bgm-remove" || state == "bgm-mute") {
        // 曲を入れて自動で流している形。センドをミュートしていて、別の出力も使っている
        model.selectExtraOutput(1);
        model.setExtraSend(ui::MixerModel::ExtraSend::Voice);
        model.addSlot(SlotJukebox);
        model.addSongs(0, {"C:\\Music\\waiting-room-bgm.mp3", "C:\\Music\\opening.flac", "C:\\Music\\ending-theme.wav"});
        model.jumpToSong(1);
        model.params().bgmAuto.store(true);
        model.params().okeMute.store(true);
        model.params().sendMutes[0].store(true);
    }
    if (state == "bgm-missing") {
        model.addSlot(SlotJukebox);
        model.setSong(0, "C:\\Music\\waiting-room-bgm.mp3");
        model.songProblems[0] = ui::ja("見つかりません");
    }
    // 録音機（仕様書 2.49）。止めて 12 分 34 秒の所・録音中・再生中
    if (state == "recorder" || state == "six-mixed")
        model.recorderDemo = {ui::RecorderView::Stopped, 754.0, 3725.0, false, false, {}};
    if (state == "recording")
        model.recorderDemo = {ui::RecorderView::Recording, 0.0, 1834.0, false, false, {}};
    if (state == "playback")
        model.recorderDemo = {ui::RecorderView::Playing, 2410.0, 3725.0, true, false, {}};
    if (state == "break") {
        // 休憩（仕様書 2.46）。ポン出しと BGM もミュートになる
        model.addSlot(SlotPad);
        model.addSlot(SlotJukebox);
        model.addSongs(0, {"C:\\Music\\waiting-room-bgm.mp3"});
        model.setBreak(true);
    }
    if (state == "pad-bgm" || state == "pad-bgm-problem" || state == "bgm-keys") {
        // 効果音と BGM の列（仕様書 2.62・2.63）。効果音は ADAT へ出して、BGM は配信に流す
        model.addSlot(SlotPad);
        model.addSlot(SlotJukebox);
        model.setPadFile(2, 0, "C:\\Sounds\\applause.wav");
        model.setPadFile(2, 1, "C:\\Sounds\\drum-roll.wav");
        model.setPadFile(2, 2, "C:\\Sounds\\chime.wav");
        model.addSongs(0, {"C:\\Music\\The Missing 1.mp3", "C:\\Music\\Psycho.mp3", "C:\\Music\\opening.flac", "C:\\Music\\ending-theme.wav", "C:\\Music\\waiting-room-bgm.mp3",
                           "C:\\Music\\talk-loop.mp3", "C:\\Music\\after-talk.mp3", "C:\\Music\\good-night.mp3", "C:\\Music\\extra-1.mp3"});
        model.jumpToSong(0);
        model.demoSlotTarget[2] = 1;
        if (state == "pad-bgm-problem")
            model.demoSlotTargetProblem = ui::ja("見つかりません");
        if (state == "bgm-keys") {
            model.hotkeys[ui::kHotkeyBgm + kBgmKeyPlay] = "Ctrl + Alt + B";
            model.hotkeys[ui::kHotkeyBgm + kBgmKeyNext] = "Ctrl + Alt + N";
            model.hotkeys[ui::kHotkeyBgm + kBgmKeySong + 1] = "F13";
            model.demoBgmKeyProblemRow = kBgmKeySong + 1;
        }
    }
    if (state == "strip-panel")
        model.params().stripFx[stripFxOfVoice(0)].expanderOn.store(false);   // 外した形も見本に出す（v0.25）
    if (state == "slots" || state == "strip-panel" || state == "pad-keys") {
        // センド 2 本に入力とポン出しを足した形（仕様書 5.10）
        model.addSlot(SlotInput);
        model.addSlot(SlotPad);
        model.setPadFile(3, 0, "C:\\Sounds\\applause.wav");
        model.setPadFile(3, 1, "C:\\Sounds\\drum-roll.wav");
        model.setPadFile(3, 2, "C:\\Sounds\\chime.wav");
        model.togglePad(3, 1);
        model.params().stripFx[stripFxOfVoice(0)].on.store(true);
        model.params().inputSendAmount[2][0].store(0.5f);
    }
    if (state == "input-windows" || state == "input-trim" || state == "input-missing") {
        // 別の入力に Windows の入力デバイスとずれ調整（仕様書 2.142）
        model.addSlot(SlotInput);
        model.slotInputSelected = 4;
        model.demoSlotTrimMs = 40;
        if (state == "input-missing")
            model.demoSlotInputProblem = ui::ja("見つかりません");
    }
    model.params().monitorOn[SendReturn2].store(false);
}

// 画面を作って 1 回描いた後に、その状態の小窓などを開く
inline void prepareSnapshotScreen(DemoModel& model, MainComponent& main, const juce::String& state)
{
    if (state == "input-trim")
        for (const auto& s : model.sends())
            if (s.kind == SlotInput) {
                main.showTrim(s.index, s.name);
                break;
            }
    if (state == "scanning")
        main.showPicker(Column::Voice);
    if (state == "loading")
        main.showBusyNow("Stream Expander" + ui::ja(" を読み込み中"), ui::ja("読み込みの間も今の音は鳴り続けます"));
    if (state == "save-confirm")
        main.requestSwitch(ui::ja("雑談"));
    if (state == "save-name")
        main.showSaveName();
    if (state == "save-delete")
        main.showDeleteConfirm();
    if (state == "settings-measure") {
        // 測定の案内（仕様書 2.99）。テスト音の行も出る直接の形で、いちばん長い案内を見る
        model.direct = true;
        main.showSettings();
        if (auto* settings = dynamic_cast<ui::SettingsPanel*>(main.overlay()))
            settings->measureControl().beginConfirm();
    }
    if (state == "settings" || state == "settings-keys" || state == "settings-vst" || state == "settings-about") {
        // 見本の 2 枚目と 3 枚目：ホットキーと外した VST のタブ（仕様書 2.30・2.31）
        if (state == "settings-keys") {
            model.addSlot(SlotSend);
            model.addSlot(SlotInput);
            model.hotkeys[ui::kHotkeyOkeMute] = "Ctrl + Alt + P";
            model.hotkeys[ui::kHotkeySlotMute + 0] = "F9";
            // 文字のキーだけの組と、被りの鎖のマーク（仕様書 2.101）
            model.hotkeys[ui::kHotkeyVoiceReverb] = "X + L + T";
            model.hotkeys[ui::kHotkeyMonitorFixed + VoicePre] = "F9";
        }
        if (state == "settings-vst") {
            model.excluded = {{"C:/Program Files/Common Files/VST3/WaveShell1-VST3 17.1_x64.vst3", "WaveShell1-VST3 17.1_x64.vst3", ui::ja("時間が掛かりすぎました")},
                              {"C:/Program Files/Common Files/VST3/Example.vst3", "Example.vst3", ui::ja("ウィンドウが出たので閉じました")}};
            model.single.running = true;
            model.single.file = "WaveShell1-VST3 17.1_x64.vst3";
            model.single.seconds = 95.0;
            model.single.count = 214;
        }
        main.showSettings();
        if (auto* settings = dynamic_cast<ui::SettingsPanel*>(main.overlay()))
            settings->showTab(state == "settings-keys" ? ui::SettingsPanel::kHotkeys : state == "settings-vst" ? ui::SettingsPanel::kVst : state == "settings-about" ? ui::SettingsPanel::kAbout : ui::SettingsPanel::kBasic);
    }
    // BGM のミュートは配信だけ（仕様書 2.116）
    if (state == "bgm-mute")
        model.params().bgmMute.store(true);
    // 列の × で確かめる小窓（仕様書 2.117）
    if (state == "bgm-remove")
        for (const auto& s : model.sends())
            if (s.kind == SlotJukebox)
                main.requestRemoveSend(s.index);
    // 音量の自動調整（仕様書 2.113）。列の行の今の量・設定の小窓・測定の画面。下げている形（仕様書 2.118）
    if (state == "auto-gain-down") {
        model.params().autoGainOn.store(true);
        model.params().autoGainMeasured.store(-14.0f);
        model.autoDemo.db = -2.0f;
        main.master().autoGain().sync();
        main.showAutoGain();
    }
    if (state == "auto-gain-on" || state == "auto-gain" || state == "auto-gain-measure" || state == "auto-gain-guard" || state == "auto-gain-low") {
        if (state == "auto-gain-low") {
            model.params().autoGainTarget.store(-20.0f);   // −19 を下回ると赤字（仕様書 2.113）
            model.params().limiterOn.store(false);
        }
        model.params().autoGainOn.store(state != "auto-gain-measure");
        model.params().autoGainMeasured.store(-22.0f);
        model.autoDemo.db = state == "auto-gain-guard" ? 2.4f : 3.1f;
        model.autoDemo.guarding = state == "auto-gain-guard";
        main.master().autoGain().sync();   // 見本の画像では時計が回らないので、今の量をここで読む
        if (state != "auto-gain-on")
            main.showAutoGain();
        if (auto* panel = main.autoGainPanel(); panel != nullptr && state == "auto-gain-measure") {
            model.autoMeasureDemo = {true, 3.2, -22.4f, -21.8f};
            panel->measureButton().onClick();
            panel->tickForTest(3.2);
        }
    }
    for (const auto& s : model.sends())
        if (s.kind == SlotApp)
            main.appStrip(s.index).sync();   // 見本の画像では時計が回らないので、選んだアプリをここで読む
    if (state == "app-picker")
        for (const auto& s : model.sends())
            if (s.kind == SlotApp && s.name.endsWith("1"))
                main.showAppPicker(s.index);
    if (state == "details")
        main.showDetails();
    if (state == "setup" || state == "setup-measure" || state == "setup-guide" || state == "setup-skipped" || state == "setup-welcome") {
        // 初回の小窓（仕様書 2.95）
        main.showSetup();
        if (auto* setup = dynamic_cast<ui::SetupPanel*>(main.overlay())) {
            if (state != "setup")
                setup->showPage(state == "setup-welcome" ? ui::SetupPanel::kWelcome : ui::SetupPanel::kMeasure);
            if (state == "setup-guide")
                setup->measureControl().beginConfirm();
            if (state == "setup-skipped")
                setup->notNowButton().onClick();   // 2.99 で文の下へ下げた「いつでも測定できます」を見る
        }
    }
    if (state == "picker" || state == "picker-legacy")
        main.showPicker(Column::Voice);
    if (state == "crash")
        main.showCrashPanel("Example VST", [](bool) {});
    if (state == "crash-asio")
        main.showCrashPanel({}, [](bool) {}, false, "Realtek ASIO");
    if (state == "mic-caution")
        main.showMicCaution(0, "Analog (1+2) (RME Babyface Pro)", 48000);
    if (state == "mic-low-rate")
        main.showMicLowRate(1, 16000);
    if (state == "strip-panel")
        main.showChannelStrip(stripFxOfVoice(0), ui::ja("声"));
    if (state == "reverb-panel")
        main.showReverb(stripFxOfVoice(0), ui::ja("声"));
    if (state == "pc-apps" || state == "pc-apps-chosen")
        main.showPcApps();
    if (state == "bgm-keys")
        main.showBgmKeys(3);
    if (state == "pad-keys") {
        model.setPadKey(3, 0, ui::packKeys({ui::vk::control, ui::vk::menu, '1'}));
        model.setPadKey(3, 1, ui::packKeys({ui::vk::f1 + 12}));
        // 鎖のマーク（仕様書 2.101）。3 と 1 を同じ組にする
        model.setPadKey(3, 2, ui::packKeys({ui::vk::control, ui::vk::menu, '1'}));
        model.setPadKey(3, 3, ui::packKeys({'X', 'L', 'T'}));
        main.showPadKeys(3);
    }
}

}  // namespace unleashing::ui
