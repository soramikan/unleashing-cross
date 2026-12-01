// 窓の中身（仕様書 10 章）。高さは 734 で固定し、幅は列の合計に合わせて変わる。表示の大きさは外で変える。
#pragma once

#include <JuceHeader.h>

#include <array>
#include <memory>

#include "MixerModel.h"
#include "MuteAlert.h"
#include "Overlays.h"
#include "Panels.h"
#include "Theme.h"

namespace unleashing::ui {

class MainComponent final : public juce::Component, public juce::FileDragAndDropTarget, private juce::Timer {
public:
    static constexpr int kHeight = 734;
    static constexpr int kMinWidth = 760;     // 全部畳んでも上の帯の文字が読める幅
    static constexpr int kMargin = 12;
    static constexpr int kGap = 8;
    static constexpr int kBusyPaintMs = 60;   // 窓が描かれるのを待つ時間

    explicit MainComponent(MixerModel& model) : model_(model), top_(model), master_(model), monitor_(model), saveBar_(model), infoBar_(model)
    {
        addAndMakeVisible(top_);
        addAndMakeVisible(stripsView_);
        addAndMakeVisible(master_);
        addAndMakeVisible(monitor_);
        addAndMakeVisible(saveBar_);
        addAndMakeVisible(infoBar_);
        stripsView_.setViewedComponent(&stripsContent_, false);
        stripsView_.setScrollBarsShown(false, true);
        stripsView_.setScrollBarThickness(6);
        saveBar_.onSave = [this] { pressSave(); };
        infoBar_.onSoundCheck = [this] { showSoundCheck(); };   // 配信前の音合わせ（仕様書 2.66）
        saveBar_.onSaveAs = [this] { showSaveName(); };
        saveBar_.onBackup = [this] { showBackupSaver(); };   // 設定をバックアップ・読み込む（仕様書 2.70）
        saveBar_.onImport = [this] { showBackupLoader(); };
        saveBar_.onRename = [this] { showRename(); };
        saveBar_.onDelete = [this] { showDeleteConfirm(); };
        saveBar_.onSwitch = [this](const juce::String& name) { requestSwitch(name); };
        for (int s = 0; s < kVoiceStrips; ++s) {
            auto& strip = voice_[static_cast<size_t>(s)];
            strip = std::make_unique<VoiceStrip>(model, s);
            stripsContent_.addChildComponent(*strip);
            const auto column = voiceColumn(s);
            strip->setAddHandler([this, column] { showPicker(column); });
            strip->onStructureChanged = [this] { syncStructure(); };
            strip->onChooseSplit = [this](bool split) { requestSplit(split); };
            strip->fx().onOpen = [this, s] { showChannelStrip(stripFxOfVoice(s), columnName(voiceColumn(s))); };
            strip->reverb().onOpen = [this, s] { showReverb(stripFxOfVoice(s), columnName(voiceColumn(s))); };
            hookKeys(strip->slots());
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            sends_[idx] = std::make_unique<SendStrip>(model, i);
            inputs_[idx] = std::make_unique<InputStrip>(model, i);
            pads_[idx] = std::make_unique<PadStrip>(model, i);
            jukeboxes_[idx] = std::make_unique<JukeboxStrip>(model, i);
            apps_[idx] = std::make_unique<AppStrip>(model, i);   // 仕様書 2.114
            hookSlotStrip(*apps_[idx], i);
            apps_[idx]->onChooseApp = [this, i] { showAppPicker(i); };
            hookSlotStrip(*sends_[idx], i);
            hookSlotStrip(*inputs_[idx], i);
            hookSlotStrip(*pads_[idx], i);
            hookSlotStrip(*jukeboxes_[idx], i);
            jukeboxes_[idx]->onChooseSong = [this](int row) { showSongChooser(row); };
            jukeboxes_[idx]->onKeys = [this, i] { showBgmKeys(i); };
            inputs_[idx]->fx().onOpen = [this, i] { showChannelStrip(stripFxOfSlot(i), inputs_[static_cast<size_t>(i)]->name()); };
            inputs_[idx]->trim().onOpen = [this, i] { showTrim(i, inputs_[static_cast<size_t>(i)]->name()); };   // 仕様書 2.142
            pads_[idx]->onChoosePad = [this, i](int pad) { showPadChooser(i, pad); };
            pads_[idx]->onKeys = [this, i] { showPadKeys(i); };
        }
        stripsContent_.addChildComponent(addSend_);
        addSend_.onChoose = [this](int kind) { addSlot(kind); };
        addSend_.hasJukebox = [this] {
            const auto list = model_.sends();
            return std::any_of(list.begin(), list.end(), [](const SendInfo& s) { return s.kind == SlotJukebox; });
        };
        master_.onAppsClicked = [this] { showPcApps(); };
        master_.onAutoGainSettings = [this] { showAutoGain(); };   // 仕様書 2.113
        master_.onStructureChanged = [this] { syncStructure(); };   // PC の音と配信の音を畳む（仕様書 2.98）
        master_.masterSlots().onAdd = [this] { showPicker(Column::Master); };
        master_.okeSlots().onAdd = [this] { showPicker(Column::Oke); };
        hookKeys(master_.masterSlots());
        hookKeys(master_.okeSlots());
        // Windows のマイクとして送る（仕様書 8.5）。つなぐ前に確かめる。箱はモニターのいちばん下（2.98）
        monitor_.extraOutput().onMicChosen = [this](int index) { requestMicOutput(index, monitor_.extraOutput().shownMics()); };
        monitor_.extraOutput().onMicDetach = [this] { requestMicDetach(); };
        monitor_.extraOutput().onMicRepair = [this] { startMicWork(ja("つなぎ直しています"), ja("つなぎ直しました"), [this](auto done) { model_.repairMic(done); }); };
        top_.onSettings = [this] { showSettings(); };
        // 録音機（仕様書 2.49）
        monitor_.recorder().onRecord = [this] { requestRecord(); };
        monitor_.recorder().onDiscard = [this] { requestDiscard(); };
        monitor_.recorder().onSave = [this] { showRecordingSaver(); };
        if (model_.audioBackend().isNotEmpty())
            addSend_.allowApp = false;
        setSize(kMinWidth, kHeight);
        syncStructure(true);
        lastTick_ = juce::Time::getMillisecondCounterHiRes();
        refreshNow(0.0f);
    }

    // 窓の幅が変わるときに呼ぶ。外の窓の大きさを合わせる
    std::function<void()> onWidthChanged;
    // スキンを変えたときに呼ぶ。タイトルバーの色を合わせる（仕様書 2.50）
    std::function<void()> onSkinChanged;

    // スキンを変えた後の描き直し。メニューと入力欄の色も入れ替える
    void skinApplied()
    {
        if (auto* look = dynamic_cast<Look*>(&juce::LookAndFeel::getDefaultLookAndFeel()))
            look->applyColours();
        sendLookAndFeelChange();
        if (auto* top = getTopLevelComponent())
            top->repaint();
        repaint();
        if (onSkinChanged)
            onSkinChanged();
    }

    // 画面に入る幅の上限（基準の大きさで）。超えた分は列の部分だけ横にスクロールする
    void setMaxWidth(int width)
    {
        maxWidth_ = width;
        syncStructure(true);
    }

    void startUpdates() { startTimerHz(30); }
    // 終わるときは最初に止める。片付けの途中で画面の更新が走ると、消しかけの部品や止めた中身を読む
    void stopUpdates() { stopTimer(); }

    // 部品は基底の Timer より先に消えるので、ここで止めておかないと消している間に更新が走り得る
    ~MainComponent() override
    {
        stopTimer();
        if (hoverOn_)
            juce::Desktop::getInstance().removeGlobalMouseListener(&hover_);
    }

    // 画面の確認で、今の値を 1 回だけ反映する
    void refreshNow(float seconds)
    {
        model_.keepBreakOnSlots();
        syncStructure();
        syncHoverRepaint();
        const auto peaks = model_.readMeters();
        const auto info = model_.topInfo();
        top_.update(info);
        infoBar_.setWarnings(info.problem, info.notice);   // 注意の言葉はセーブデータの段の右（仕様書 2.98）
        saveBar_.update();
        infoBar_.update();
        tickAll(seconds, peaks, info, true);
    }

    void paint(juce::Graphics& g) override
    {
        // プレミアムスキンパックで窓・上の帯・列の絵か飾りがあれば、まとめて覚えた絵から描く（仕様書 2.106）
        if (skinHasBackdrop()) {
            paintBackdrop(g);
            return;
        }
        // 2 ピクセルの枠。クラシックはグラデーション
        drawWindowBackground(g, getLocalBounds().toFloat());
    }

    // 試験用：覚えた地を作り直した回数・地の場所
    int backdropBuildsForTest() const { return backdropBuilds_; }
    struct BackdropArea {
        juce::String name;
        juce::Rectangle<int> area;
        juce::Rectangle<int> clip;
    };
    std::vector<BackdropArea> backdropAreasForTest() const { return backdropAreas(); }

    void resized() override
    {
        const int width = getWidth();
        top_.setBounds(kMargin, kMargin, width - kMargin * 2, 52);
        saveBar_.setBounds(kMargin, kFlowY, SaveBar::kWidth, SaveBar::kHeight);
        const int infoX = kMargin + SaveBar::kWidth + 6;   // 音量テストと休憩は保存の隣（仕様書 2.98）
        infoBar_.setBounds(infoX, kFlowY, width - kMargin - 2 - infoX, InfoBar::kHeight);
        const int mainY = kMainY;
        const int mainH = getHeight() - mainY - kMargin;
        monitor_.setBounds(width - kMargin - MonitorPanel::kWidth, mainY, MonitorPanel::kWidth, mainH);
        master_.setBounds(monitor_.getX() - kGap - master_.currentWidth(), mainY, master_.currentWidth(), mainH);
        stripsView_.setBounds(kMargin, mainY, master_.getX() - kGap - kMargin, mainH);
        layoutStrips();
        if (overlay_)
            overlay_->setBounds(getLocalBounds());
    }

    void showPicker(Column column)
    {
        auto picker = std::make_unique<PluginPicker>(model_, column, columnName(column), getLocalBounds());
        picker->onChoose = [this, column](const juce::PluginDescription& d) {
            runWithBusy(d.name + ja(" を読み込み中"), ja("読み込みの間も今の音は鳴り続けます"), [this, column, d] { model_.addPlugin(column, d); });
        };
        overlay_ = std::move(picker);
        placeOverlay();
    }

    // 「読み込み中」の窓を描いてから重い処理をする（仕様書 10.6）。処理の間は画面が固まることがある
    void runWithBusy(const juce::String& text, const juce::String& note, std::function<void()> work)
    {
        juce::Component::SafePointer<MainComponent> self(this);
        juce::MessageManager::callAsync([self, text, note, work = std::move(work)] {
            if (self == nullptr)
                return;
            self->showBusyNow(text, note);
            juce::Timer::callAfterDelay(kBusyPaintMs, [self, work] {
                if (self == nullptr)
                    return;
                work();
                if (self == nullptr)
                    return;
                // 処理の中で別の画面（失敗の知らせなど）に替わっていたら、それは閉じない
                if (dynamic_cast<BusyPanel*>(self->overlay_.get()) != nullptr)
                    self->overlay_.reset();
                self->refreshNow(0.0f);
            });
        });
    }

    void showBusyNow(const juce::String& text, const juce::String& note)
    {
        overlay_ = std::make_unique<BusyPanel>(getLocalBounds(), text, note);
        addAndMakeVisible(*overlay_);
        overlay_->setBounds(getLocalBounds());
    }

    void showSettings()
    {
        auto panel = std::make_unique<SettingsPanel>(model_, getLocalBounds());
        if (model_.audioBackend().isNotEmpty())
            panel->licensesFolder = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                .getParentDirectory().getSiblingFile("Resources").getChildFile("licenses");
        panel->onSkinChanged = [this] { skinApplied(); };
        panel->onDetails = [this] {
            juce::Component::SafePointer<MainComponent> self(this);
            juce::MessageManager::callAsync([self] {
                if (self != nullptr)
                    self->showDetails();
            });
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // スキンのファイルを窓のどこへ落としても読み込む（仕様書 2.69）。効果音や BGM の行に落としても音としては読まない
    bool isInterestedInFileDrag(const juce::StringArray& files) override
    {
        return std::any_of(files.begin(), files.end(), [](const juce::String& f) { return isSkinFileName(f); });
    }

    void filesDropped(const juce::StringArray& files, int, int) override
    {
        for (const auto& f : files)
            if (isSkinFileName(f)) {
                importDroppedSkin(juce::File(f), false);
                return;
            }
    }

    void importDroppedSkin(const juce::File& file, bool overwrite)
    {
        const auto r = model_.importSkin(file, overwrite);
        if (r.exists) {
            auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("スキンを読み込む"), ja("「") + r.name + ja("」というスキンはもう読み込んであります。上書きしますか？"),
                                                       juce::StringArray{ja("やめる"), ja("上書きする")});
            panel->onChoice = [this, file](int choice) {
                closeOverlayLater();
                if (choice == 1) {
                    juce::Component::SafePointer<MainComponent> self(this);
                    juce::MessageManager::callAsync([self, file] {
                        if (self != nullptr)
                            self->importDroppedSkin(file, true);
                    });
                }
            };
            overlay_ = std::move(panel);
            placeOverlay();
            return;
        }
        if (r.error.isNotEmpty()) {
            showNotice(ja("スキンを読み込めませんでした"), r.error);
            return;
        }
        model_.setSkin(r.index);
        applySkin(r.index);
        skinApplied();
        showNotice(ja("スキンを読み込みました"), ja("「") + r.name + ja("」に切り替えました。設定のスキンのボタンからいつでも選び直せます") + (r.notice.isNotEmpty() ? ja("。") + r.notice : juce::String()));
    }

    void showDetails()
    {
        overlay_ = std::make_unique<DetailsPanel>(model_, getLocalBounds());
        placeOverlay();
    }

    // 初回の小窓（仕様書 2.95）
    void showSetup()
    {
        overlay_ = std::make_unique<SetupPanel>(model_, getLocalBounds());
        placeOverlay();
    }
    void showSetupIfNeeded()
    {
        if (model_.needsSetup())
            showSetup();
    }

    void showCrashPanel(const juce::String& pluginName, std::function<void(bool safeMode)> onChoice, bool inWindow = false, const juce::String& asioName = {})
    {
        auto panel = std::make_unique<CrashPanel>(getLocalBounds(), pluginName, inWindow, asioName);
        panel->onChoice = [this, onChoice](bool safe) {
            // 前は this をそのままつかんで、後回しが動いたときの小窓を消していた（最終チェック 1 回目の T1）
            closeOverlayLater();
            onChoice(safe);
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // --- 声の「1 つ」と「左右別」（仕様書 5.5）-------------------------------------

    void requestSplit(bool split)
    {
        if (split == model_.voiceSplit())
            return;
        if (split || model_.slots(Column::VoiceRight).empty()) {
            model_.setVoiceSplit(split);
            syncStructure();
            return;
        }
        // 右の VST は外れるので確かめる
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「1 つ」に戻します"), ja("右のトラックの VST は外れます。元に戻せません。"), juce::StringArray{ja("やめる"), ja("戻す")});
        panel->onChoice = [this](int choice) {
            if (choice == 1) {
                model_.setVoiceSplit(false);
                syncStructure();
            }
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // --- 足した列（仕様書 5.6・5.10）-------------------------------------------------

    void addSlot(int kind)
    {
        model_.addSlot(kind);
        syncStructure();
    }

    // チャンネルストリップの小窓（仕様書 5.9）
    void showChannelStrip(int fxIndex, const juce::String& name)
    {
        overlay_ = std::make_unique<ChannelStripPanel>(model_, fxIndex, name, getLocalBounds());
        placeOverlay();
    }

    // 内蔵リバーブの強さと長さ（仕様書 5.11・2.23）
    void showReverb(int fxIndex, const juce::String& name)
    {
        overlay_ = std::make_unique<ReverbPanel>(model_, fxIndex, name, getLocalBounds());
        placeOverlay();
    }

    // 別の入力のずれ調整の設定ウィンドウ（仕様書 2.142）
    void showTrim(int slot, const juce::String& name)
    {
        overlay_ = std::make_unique<TrimPanel>(model_, slot, name, getLocalBounds());
        placeOverlay();
    }
    TrimPanel* trimPanel() { return dynamic_cast<TrimPanel*>(overlay_.get()); }

    // 「音を入れるアプリを選択」の小窓（仕様書 2.55）
    void showPcApps()
    {
        overlay_ = std::make_unique<PcAppsPanel>(model_, getLocalBounds());
        placeOverlay();
    }

    // BGM のキー設定の小窓（仕様書 2.63）
    // 配信前の音合わせ（仕様書 2.66）
    void showSoundCheck()
    {
        if (model_.onBreak())
            return;
        overlay_ = std::make_unique<SoundCheckPanel>(model_, getLocalBounds());
        placeOverlay();
    }
    SoundCheckPanel* soundCheckPanel() { return dynamic_cast<SoundCheckPanel*>(overlay_.get()); }

    // 音量の自動調整の小窓（仕様書 2.113）
    void showAutoGain()
    {
        overlay_ = std::make_unique<AutoGainPanel>(model_, getLocalBounds());
        placeOverlay();
    }
    AutoGainPanel* autoGainPanel() { return dynamic_cast<AutoGainPanel*>(overlay_.get()); }

    void showBgmKeys(int slot)
    {
        overlay_ = std::make_unique<BgmKeysPanel>(model_, slotName(slot), getLocalBounds());
        placeOverlay();
    }

    // ポン出しのキー設定の小窓（仕様書 5.10）
    void showPadKeys(int slot)
    {
        overlay_ = std::make_unique<PadKeysPanel>(model_, slot, slotName(slot), getLocalBounds());
        placeOverlay();
    }

    void showPadChooser(int slot, int pad)
    {
        padChooser_ = std::make_unique<juce::FileChooser>(ja("効果音を選ぶ"), juce::File(), audioFilePattern());
        juce::Component::SafePointer<MainComponent> self(this);
        padChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [self, slot, pad](const juce::FileChooser& c) {
            if (self != nullptr && c.getResult().existsAsFile())
                self->model_.setPadFile(slot, pad, c.getResult().getFullPathName());
        });
    }

    bool slotHasPadSounds(int index)
    {
        // ジュークボックスの曲も同じ扱い
        const auto list = model_.sends();
        for (const auto& s : list)
            if (s.index == index && s.kind == SlotJukebox)
                for (int row = 0; row < kJukeboxSongs; ++row)
                    if (model_.songView(row).path.isNotEmpty())
                        return true;
        for (int p = 0; p < PadPlayer::kPads; ++p)
            if (model_.padRowView(index, p).path.isNotEmpty())
                return true;
        return false;
    }

    // 列の × は中身があってもなくても毎回聞く（仕様書 2.117・2026-11-18 ゆるいこ「〇〇を消しますか？　はい / いいえ」）
    static constexpr int kRemoveYes = 0;
    static constexpr int kRemoveNo = 1;

    juce::String removeConfirmText(int index)
    {
        int kind = SlotSend;
        for (const auto& s : model_.sends())
            if (s.index == index)
                kind = s.kind;
        juce::String text;
        if (!model_.slots(sendColumn(index)).empty())
            text << ja("中の VST も消えます。");
        if (kind == SlotJukebox) {
            if (slotHasPadSounds(index))
                text << ja("入れた曲の一覧も消えます。");
        } else if (kind == SlotPad) {
            if (slotHasPadSounds(index))
                text << ja("入れた効果音も消えます。");
        } else if (kind == SlotApp) {
            const auto app = model_.appColumn(index);
            if (app.key.isNotEmpty())
                text << ja("選んだアプリ（") << (app.name.isNotEmpty() ? app.name : app.key) << ja("）も外れます。");
        }
        return text + ja("元に戻せません。");
    }

    void requestRemoveSend(int index)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + slotName(index) + ja("」を消しますか？"), removeConfirmText(index), juce::StringArray{ja("はい"), ja("いいえ")}, kRemoveYes);
        panel->onChoice = [this, index](int choice) {
            if (choice == kRemoveYes) {
                model_.removeSend(index);
                syncStructure();
            }
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // VST の行の × も、トラックの × と同じく毎回確かめる（仕様書 2.117・最終チェック 1 回目の G5・仕様書 2.148）。
    // 中の設定は戻せないので、押し間違えで外さないように
    void requestRemoveVst(Column column, int row, const juce::String& name, juce::Component::SafePointer<SlotList> list)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + name + ja("」を外しますか？"), ja("中の設定も消えます。元に戻せません。"), juce::StringArray{ja("はい"), ja("いいえ")}, kRemoveYes);
        panel->onChoice = [this, column, row, name, list](int choice) {
            // 確かめている間に行が動いたり消えたりしていたら外さない。押した行と違う VST を外さないように
            const auto now = model_.slots(column);
            if (choice == kRemoveYes && juce::isPositiveAndBelow(row, static_cast<int>(now.size())) && now[static_cast<size_t>(row)].name == name) {
                model_.removeSlot(column, row);
                if (list != nullptr)
                    list->afterChange();
            }
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void showSendRename(int index)
    {
        // ほかのトラックと同じ名前は付けさせない（仕様書 2.146）。サイドチェインの元・キーの一覧・センド受取先で、
        // どのトラックか見分けられなくなるため。画面に出している名前（訳したもの）とも比べる。大文字と小文字は区別しない
        juce::StringArray others;
        for (const auto& s : model_.sends())
            if (s.index != index) {
                others.addIfNotAlreadyThere(s.name);
                others.addIfNotAlreadyThere(tr(s.name));
            }
        auto panel = std::make_unique<SaveNamePanel>(getLocalBounds(), ja("トラックの名前"), slotName(index), others, false, false);
        panel->onName = [this, index](const juce::String& name) {
            model_.renameSend(index, name);
            syncStructure();
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // --- サイドチェイン（仕様書 9.5）--------------------------------------------

    void chooseKey(Column column, int row, int choice)
    {
        const auto apply = [this, column, row, choice] {
            const auto error = model_.selectSlotKey(column, row, choice);
            if (error.isNotEmpty())
                showNotice(ja("サイドチェインを使えませんでした"), error);
        };
        if (model_.slotKeyNeedsReload(column, row, choice))
            runWithBusy(ja("サイドチェインの入力を有効にしています"), ja("このトラックの音が短く切れます"), apply);
        else
            apply();
    }

    // --- ジュークボックス（仕様書 5.7）-------------------------------------------------

    // 何曲でも選べる。この行から下へ入る
    void showSongChooser(int row)
    {
        songChooser_ = std::make_unique<juce::FileChooser>(ja("BGM の曲を選ぶ"), juce::File(), audioFilePattern());
        juce::Component::SafePointer<MainComponent> self(this);
        songChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems, [self, row](const juce::FileChooser& c) {
            if (self == nullptr)
                return;
            juce::StringArray files;
            for (const auto& file : c.getResults())
                if (file.existsAsFile())
                    files.add(file.getFullPathName());
            self->model_.addSongs(row, files);
        });
    }

    // --- 録音機（仕様書 2.49）---------------------------------------------------------

    // 保存していない録音があれば、消してよいかを聞いてから録り始める
    void requestRecord()
    {
        const auto v = model_.recorder();
        if (v.state == RecorderView::Recording)
            return;
        if (v.state == RecorderView::Empty || v.saved || v.length <= 0.0) {
            model_.recorderRecord();
            return;
        }
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("前の録音を消して録り始めます"), ja("まだ保存していない録音があります。消すと元に戻せません。"),
                                                   juce::StringArray{ja("やめる"), ja("消して録る")});
        panel->onChoice = [this](int choice) {
            if (choice == 1)
                model_.recorderRecord();
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // 今の録音を捨てる（仕様書 2.54）。保存していなければ聞く
    void requestDiscard()
    {
        const auto v = model_.recorder();
        if (v.state == RecorderView::Empty || v.state == RecorderView::Recording)
            return;
        if (v.saved) {
            model_.recorderDiscard();
            return;
        }
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("今の録音を捨てます"), ja("まだ保存していない録音です。捨てると元に戻せません。"), juce::StringArray{ja("やめる"), ja("捨てる")});
        panel->onChoice = [this](int choice) {
            if (choice == 1)
                model_.recorderDiscard();
            closeOverlayLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // 保存していない録音があるまま終わるときに聞く（仕様書 2.49）
    void askBeforeQuit(std::function<void()> quitAnyway)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("保存していない録音があります"), ja("このまま終わると録音は消えます。録っている途中なら止まります。"),
                                                   juce::StringArray{ja("やめる"), ja("保存せずに終わる")});
        panel->onChoice = [this, quitAnyway = std::move(quitAnyway)](int choice) {
            closeOverlayLater();
            if (choice == 1 && quitAnyway)
                quitAnyway();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // WAV で保存する。名前の最初は録った日時。窓は録音の保存先で開く（仕様書 2.67）。なければミュージック
    void showRecordingSaver()
    {
        const auto name = "Unleashing " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M") + ".wav";
        const auto path = model_.recordingSaveFolder();
        auto folder = path.isNotEmpty() ? juce::File(path) : juce::File();
        if (folder == juce::File() || !folder.isDirectory())
            folder = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
        const auto start = folder.getChildFile(name);
        recordingChooser_ = std::make_unique<juce::FileChooser>(ja("録音を保存"), start, "*.wav");
        juce::Component::SafePointer<MainComponent> self(this);
        recordingChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
                                       [self](const juce::FileChooser& c) {
                                           if (self == nullptr)
                                               return;
                                           auto file = c.getResult();
                                           if (file == juce::File())
                                               return;
                                           // 上書きの確認は打った名前で出ているので、名前を変えた先は上書きしない
                                           if (!file.hasFileExtension("wav")) {
                                               file = file.withFileExtension("wav");
                                               if (file.exists())
                                                   file = file.getNonexistentSibling(true);
                                           }
                                           const auto error = self->model_.recorderSave(file);
                                           if (error.isNotEmpty())
                                               self->showNotice(ja("録音を保存できませんでした"), error);
                                       });
    }

    // --- セーブデータ（仕様書 11.1）-------------------------------------------------

    void pressSave()
    {
        if (model_.saves().current.isEmpty())
            showSaveName();
        else if (!model_.saveCurrent())
            showSaveFailed();
        saveBar_.update();
    }

    // blocked：この後で入れるバックアップの名前。同じ名前で保存すると、保存した直後にバックアップで上書きされて今の状態が消えた（検査・2026-11-12）
    void showSaveName(std::function<void()> afterSave = {}, const juce::String& blocked = {})
    {
        // 開いているものがあれば複製。なければ今の状態に初めて名前を付ける
        const auto info = model_.saves();
        const auto title = info.current.isEmpty() ? ja("名前を付けて保存") : ja("「") + info.current + ja("」を複製する");
        auto panel = std::make_unique<SaveNamePanel>(getLocalBounds(), title, juce::String(), info.names, true);
        panel->setBlockedName(blocked, ja("これから読み込む設定と同じ名前です。別の名前にしてください"));
        panel->onName = [this, afterSave](const juce::String& name) {
            const bool ok = model_.saveAs(name);
            saveBar_.update();
            if (!ok) {
                showSaveFailedLater();
                return;
            }
            closeOverlayLater();
            if (afterSave)
                afterSave();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void showRename()
    {
        const auto info = model_.saves();
        auto others = info.names;   // 今の名前のままでも、大文字と小文字だけを変えてもよい
        others.removeString(info.current, true);
        auto panel = std::make_unique<SaveNamePanel>(getLocalBounds(), ja("名前を変える"), info.current, others, false);
        panel->onName = [this](const juce::String& name) {
            const bool ok = name == model_.saves().current || model_.renameSave(name);
            saveBar_.update();
            if (ok)
                closeOverlayLater();
            else
                showSaveFailedLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void showDeleteConfirm()
    {
        const auto name = model_.saves().current;
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + name + ja("」を削除しますか"), ja("元に戻せません。今の音は変わりません。"), juce::StringArray{ja("やめる"), ja("削除する")});
        panel->onChoice = [this](int choice) {
            const bool ok = choice != 1 || model_.deleteSave();
            saveBar_.update();
            if (ok)
                closeOverlayLater();
            else
                showSaveFailedLater();
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // --- Windows のマイクとして送る（仕様書 8.5）--------------------------------------

    // 選んだとき。付いていて動いていればそのまま送る。そうでなければ注意文を出してから、つなぐ。
    // 一覧は欄を開いたときのものを使う。読み直すと、開いている間に録音デバイスが増減したときに番号がずれた（v0.34 の検査 2 回目）
    void requestMicOutput(int index, const MixerModel::MicChoice& mics)
    {
        if (!juce::isPositiveAndBelow(index, mics.names.size()))
            return;
        if (index == mics.attached && !mics.broken) {
            model_.connectMic(index, [this](juce::String error) { micWorkDone(error, ja("つなぎました")); });
            return;
        }
        showMicCaution(index, mics.names[index], mics.rates[index]);
    }

    // 選んだときの注意文（2026-11-07 ゆるいこ決定）
    void showMicCaution(int index, const juce::String& name, int rate)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + name + ja("」へ送ります"),
                                                   ja("選んだ録音デバイスの音を、Unleashing の音に入れ替えます。ほかのアプリでも、このデバイスは Unleashing の音になります。つなぐときに管理者の許可を求め、Windows の音（PC の音を含む）が数秒止まります。"),
                                                   juce::StringArray{ja("やめる"), ja("つなぐ")});
        panel->onChoice = [this, index, rate](int choice) {
            if (choice == 0) {
                closeOverlayLater();
                return;
            }
            juce::Component::SafePointer<MainComponent> self(this);
            juce::MessageManager::callAsync([self, index, rate] {
                if (self == nullptr)
                    return;
                // つなぐ前に、44100 Hz より低ければ警告する（2026-11-07 ゆるいこ決定）。止めずに選んでもらう
                if (rate > 0 && rate < 44100)
                    self->showMicLowRate(index, rate);
                else
                    self->startMicConnect(index);
            });
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void showMicLowRate(int index, int rate)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("音がこもる可能性があります"),
                                                   ja("この録音デバイスは ") + juce::String(rate) + ja(" Hz です。音がこもる可能性があります。Windows のサウンド設定でこのデバイスの形式を 48000 Hz にすると良くなります。"),
                                                   juce::StringArray{ja("やめる"), ja("このままつなぐ")});
        panel->onChoice = [this, index](int choice) {
            if (choice == 0) {
                closeOverlayLater();
                return;
            }
            juce::Component::SafePointer<MainComponent> self(this);
            juce::MessageManager::callAsync([self, index] {
                if (self != nullptr)
                    self->startMicConnect(index);
            });
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void startMicConnect(int index)
    {
        startMicWork(ja("つないでいます"), ja("つなぎました"), [this, index](auto done) { model_.connectMic(index, done); });
    }

    void requestMicDetach()
    {
        const auto mics = model_.micOutputs();
        const auto name = juce::isPositiveAndBelow(mics.attached, mics.names.size()) ? mics.names[mics.attached] : juce::String();
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + name + ja("」から外します"),
                                                   ja("部品を外して、録音デバイスを元の設定に戻します。管理者の許可を求め、Windows の音（PC の音を含む）が数秒止まります。"),
                                                   juce::StringArray{ja("やめる"), ja("外す")});
        panel->onChoice = [this](int choice) {
            if (choice == 0) {
                closeOverlayLater();
                return;
            }
            juce::Component::SafePointer<MainComponent> self(this);
            juce::MessageManager::callAsync([self] {
                if (self != nullptr)
                    self->startMicWork(ja("外しています"), ja("外しました"), [m = &self->model_](auto done) { m->detachMic(done); });
            });
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // 管理者の許可を待つ間は「つないでいます」を出す。画面は止めない。doneTitle は済んだけれど伝えることがあるときの見出し
    void startMicWork(const juce::String& text, const juce::String& doneTitle, std::function<void(std::function<void(juce::String)>)> work)
    {
        showBusyNow(text, ja("管理者の許可を求めます。Windows の音が数秒止まります"));
        juce::Component::SafePointer<MainComponent> self(this);
        work([self, doneTitle](juce::String error) {
            if (self != nullptr)
                self->micWorkDone(error, doneTitle);
        });
    }

    void micWorkDone(const juce::String& error, const juce::String& doneTitle)
    {
        if (error.isNotEmpty()) {
            showNotice(ja("できませんでした"), error);
            return;
        }
        // 済んだけれど Windows の音を戻せなかったときは、済んだ見出しで知らせる。「できませんでした」にすると失敗に見える（最終チェック 1 回目の E3）
        if (const auto notice = model_.takeMicNotice(); notice.isNotEmpty()) {
            showNotice(doneTitle, notice);
            refreshNow(0.0f);
            return;
        }
        if (dynamic_cast<BusyPanel*>(overlay_.get()) != nullptr)
            closeOverlayLater();
        refreshNow(0.0f);
    }

    void showSaveFailed() { showNotice(ja("保存できませんでした"), ja("今の音はそのままです。ファイルが開かれていないか、名前に問題がないかを確かめてください。")); }

    void showNotice(const juce::String& title, const juce::String& text)
    {
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), title, text, juce::StringArray{ja("閉じる")});
        panel->onChoice = [this](int) { closeOverlayLater(); };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    // --- 設定をバックアップ・読み込む（仕様書 2.70）-----------------------------------------

    static juce::String backupFileName(const juce::String& saveName)
    {
        const auto date = juce::Time::getCurrentTime().formatted("%Y-%m-%d");
        return juce::File::createLegalFileName(ja("Unleashing 設定 ") + (saveName.isNotEmpty() ? saveName + " " : juce::String()) + date) + ".unleashing";
    }

    void showBackupSaver()
    {
        const auto start = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(backupFileName(model_.saves().current));
        backupChooser_ = std::make_unique<juce::FileChooser>(ja("設定をバックアップ"), start, "*.unleashing");
        juce::Component::SafePointer<MainComponent> self(this);
        backupChooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
                                    [self](const juce::FileChooser& c) {
                                        if (self == nullptr || c.getResult() == juce::File())
                                            return;
                                        self->backupTo(c.getResult());
                                    });
    }

    void backupTo(juce::File file)
    {
        if (!file.hasFileExtension("unleashing")) {
            file = file.withFileExtension("unleashing");
            if (file.exists())
                file = file.getNonexistentSibling(true);
        }
        if (model_.backupSettings(file))
            showNotice(ja("設定をバックアップしました"), file.getFullPathName() + ja("\nASIO の機材やヘッドホンなど PC ごとのもの・音のファイル・VST そのものは入っていません。"));
        else
            showNotice(ja("バックアップできませんでした"), ja("その場所に書けませんでした。別の場所を選んでください。"));
    }

    void showBackupLoader()
    {
        backupChooser_ = std::make_unique<juce::FileChooser>(ja("設定を読み込む"), juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.unleashing");
        juce::Component::SafePointer<MainComponent> self(this);
        backupChooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [self](const juce::FileChooser& c) {
            if (self != nullptr && c.getResult().existsAsFile())
                self->loadBackup(c.getResult());
        });
    }

    // 読めたらセーブデータとして入れて、そのまま切り替える。試験でも使う
    void loadBackup(const juce::File& file)
    {
        const auto info = model_.readBackup(file);
        if (!info.ok) {
            showNotice(ja("設定を読み込めませんでした"), ja("Unleashing の設定のファイルではないか、壊れています。今の設定は何も変えていません。"));
            return;
        }
        const auto name = info.name.isNotEmpty() ? info.name : ja("読み込んだ設定");
        if (info.newer) {
            auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("設定を読み込む"), ja("新しいバージョン（") + info.version + ja("）で作った設定です。一部が読めないことがあります。"),
                                                       juce::StringArray{ja("やめる"), ja("読み込む")});
            panel->onChoice = [this, file, name](int choice) {
                closeOverlayLater();
                if (choice == 1)
                    later([this, file, name] { chooseBackupName(file, name); });
            };
            overlay_ = std::move(panel);
            placeOverlay();
            return;
        }
        chooseBackupName(file, name);
    }

    // 同じ名前のセーブデータがあれば、上書きするか別の名前にするかを聞く
    void chooseBackupName(const juce::File& file, const juce::String& wanted)
    {
        const auto names = model_.saves().names;
        // Windows のファイル名は大文字と小文字を分けない。分けて比べると「Stream」を「stream」のバックアップで聞かずに上書きした（検査・2026-11-12）
        const int same = names.indexOf(wanted, true);
        if (same < 0) {
            requestSwitch(wanted, [this, file, wanted] { return model_.installBackup(file, wanted); });
            return;
        }
        const auto name = names[same];   // 上書きするときは、今あるセーブデータの名前のまま
        juce::String other;
        for (int n = 2; other.isEmpty() || names.contains(other, true); ++n)
            other = wanted + " (" + juce::String(n) + ")";
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("設定を読み込む"), ja("「") + name + ja("」というセーブデータがもうあります。"),
                                                   juce::StringArray{ja("やめる"), ja("別の名前で入れる（") + other + ja("）"), ja("上書きする")});
        panel->onChoice = [this, file, name, other](int choice) {
            closeOverlayLater();
            if (choice == 0)
                return;
            const auto target = choice == 1 ? other : name;
            later([this, file, target] { requestSwitch(target, [this, file, target] { return model_.installBackup(file, target); }); });
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    void later(std::function<void()> f)
    {
        juce::Component::SafePointer<MainComponent> self(this);
        juce::MessageManager::callAsync([self, f = std::move(f)] {
            if (self != nullptr)
                f();
        });
    }

    // prepare は切り替える直前に呼ぶ（バックアップをセーブデータとして入れる）。保存していない変更を聞いた後にする。
    // 先に入れると、同じ名前を上書きしたときに「保存して」で今の状態がバックアップの上に書かれてしまう
    void requestSwitch(const juce::String& name, std::function<bool()> prepare = {})
    {
        const auto go = [this, name, prepare] {
            if (prepare && !prepare()) {
                later([this] { showNotice(ja("設定を読み込めませんでした"), ja("セーブデータの場所に書けませんでした。今の設定は何も変えていません。")); });
                return;
            }
            startSwitch(name);
        };
        const auto info = model_.saves();
        if (!info.modified) {
            go();
            return;
        }
        // 今開いているセーブデータへバックアップを上書きするときは、同じ名前へ保存してもすぐ上書きされる。名前を付けて保存させる（v0.34 の検査 2 回目）
        const bool overwritingCurrent = prepare && info.current.isNotEmpty() && name.equalsIgnoreCase(info.current);
        auto text = info.current.isEmpty()
            ? ja("今の状態にはまだ名前がありません。切り替えると今の状態はなくなります。")
            : ja("「") + info.current + ja("」への変更を保存していません。");
        if (overwritingCurrent)
            text << ja("読み込む設定で上書きするので、残すときは別の名前で保存してください。");
        const auto saveLabel = info.current.isEmpty() || overwritingCurrent ? ja("名前を付けて保存") : ja("保存して切り替える");
        // 切り替える先の名前では保存させない。バックアップなら入れた瞬間に上書きされ、セーブデータなら保存した今の状態をそのまま開いて、
        // 切り替える先の中身が消えた（v0.34 の検査 3 回目。前はバックアップのときだけ止めていた）
        const juce::String blocked = name;
        auto panel = std::make_unique<ChoicePanel>(getLocalBounds(), ja("「") + name + ja("」に切り替えます"), text, juce::StringArray{ja("やめる"), ja("保存せず切り替える"), saveLabel});
        panel->onChoice = [this, name, go, blocked, overwritingCurrent](int choice) {
            if (choice == 0) {
                closeOverlayLater();
            } else if (choice == 1) {
                go();
            } else if (model_.saves().current.isEmpty() || overwritingCurrent) {
                juce::Component::SafePointer<MainComponent> self(this);
                juce::MessageManager::callAsync([self, go, blocked] {
                    if (self != nullptr)
                        self->showSaveName([self, go] {
                            if (self != nullptr)
                                go();
                        }, blocked);
                });
            } else if (model_.saveCurrent()) {
                go();
            } else {
                showSaveFailedLater();
            }
        };
        overlay_ = std::move(panel);
        placeOverlay();
    }

    VoiceStrip& voiceStrip(int strip) { return *voice_[static_cast<size_t>(strip)]; }
    SendStrip& sendStrip(int send) { return *sends_[static_cast<size_t>(send)]; }
    InputStrip& inputStrip(int slot) { return *inputs_[static_cast<size_t>(slot)]; }
    AppStrip& appStrip(int slot) { return *apps_[static_cast<size_t>(slot)]; }   // 仕様書 2.114

    // アプリの列に入れるアプリを選ぶ小窓（仕様書 2.114）
    void showAppPicker(int slot)
    {
        overlay_ = std::make_unique<AppPickerPanel>(model_, slot, slotName(slot), getLocalBounds());
        placeOverlay();
    }
    AppPickerPanel* appPickerPanel() { return dynamic_cast<AppPickerPanel*>(overlay_.get()); }
    PadStrip& padStrip(int slot) { return *pads_[static_cast<size_t>(slot)]; }
    JukeboxStrip& jukeboxStrip(int slot) { return *jukeboxes_[static_cast<size_t>(slot)]; }
    AddSendButton& addSendButton() { return addSend_; }
    MasterPanel& master() { return master_; }
    MonitorPanel& monitor() { return monitor_; }
    TopBar& topBar() { return top_; }
    Overlay* overlay() { return overlay_.get(); }
    SaveBar& saveBar() { return saveBar_; }
    InfoBar& infoBar() { return infoBar_; }

    // 今の窓の幅。列の増減と畳むのに合わせて変わる

    // センド・左右別・畳んだ状態に合わせて、見せる列と窓の幅を決める
    void syncStructure(bool force = false)
    {
        auto sends = model_.sends();
        const bool split = model_.voiceSplit();
        const bool twoInputs = model_.voiceHasTwoInputs();
        std::array<bool, kFoldIdCount> folded{};   // PC の音と配信の音も（仕様書 2.98）
        for (size_t i = 0; i < folded.size(); ++i)
            folded[i] = model_.isFolded(static_cast<int>(i));
        if (!force && sends == sendsShown_ && split == splitShown_ && folded == foldedShown_ && twoInputs == twoInputsShown_)
            return;
        sendsShown_ = sends;
        splitShown_ = split;
        foldedShown_ = folded;
        twoInputsShown_ = twoInputs;

        for (int s = 0; s < kVoiceStrips; ++s) {
            const bool show = s == 0 || split;
            voice_[static_cast<size_t>(s)]->setVisible(show);
            voice_[static_cast<size_t>(s)]->setStructure(sends, split, model_.isFolded(foldIdOfVoice(s)), twoInputs);
        }
        // 足した列は、種類ごとの部品のうち 1 つだけを見せる
        for (int i = 0; i < kMaxSends; ++i) {
            for (auto* strip : allSlotStrips(i))
                strip->setVisible(false);
            slotShown_[static_cast<size_t>(i)] = nullptr;
        }
        slotOrder_.clear();
        for (const auto& s : sends) {
            const auto idx = static_cast<size_t>(s.index);
            SlotStrip* strip = allSlotStrips(s.index)[static_cast<size_t>(s.kind)];
            slotShown_[idx] = strip;
            slotOrder_.push_back(strip);
            strip->setVisible(true);
            strip->setStructure(s.name, model_.isFolded(foldIdOfSend(s.index)), sends);
        }
        addSend_.setVisible(static_cast<int>(sends.size()) < kMaxSends);
        monitor_.setSends(sends);
        master_.setFolded(model_.isFolded(kOkeFoldId), model_.isFolded(kMasterFoldId));

        const int strips = stripsWidth();
        int width = kMargin * 2 + strips + kGap + master_.currentWidth() + kGap + MonitorPanel::kWidth;
        width = juce::jmax(width, kMinWidth);
        if (maxWidth_ > 0)
            width = juce::jmin(width, juce::jmax(maxWidth_, kMinWidth));
        wantedWidth_ = width;
        if (getWidth() != width) {
            setSize(width, kHeight);
            if (onWidthChanged)
                onWidthChanged();
        } else {
            resized();
        }
    }

private:
    static constexpr int kFlowY = 72;
    static constexpr int kMainY = 102;
    static constexpr int kAddSendWidth = 34;

    juce::String columnName(Column column) const
    {
        switch (column) {
            case Column::Voice: return model_.voiceSplit() ? ja("マイク 左") : ja("マイク");
            case Column::VoiceRight: return ja("マイク 右");
            case Column::Oke: return ja("PC の音");
            case Column::Master: return ja("配信の音");
            default: break;
        }
        for (int i = 0; i < kMaxSends; ++i)
            if (sendColumn(i) == column)
                return slotName(i);
        return ja("センド");
    }

    // 並びは SlotKind と同じ
    std::array<SlotStrip*, 6> allSlotStrips(int i)
    {
        const auto idx = static_cast<size_t>(i);
        // 出力の列（SlotOutput）はやめた（仕様書 2.80）。前の保存は別の入力として読むので来ないが、来ても別の入力で出す
        return {sends_[idx].get(), inputs_[idx].get(), pads_[idx].get(), jukeboxes_[idx].get(), inputs_[idx].get(), apps_[idx].get()};
    }

    juce::String slotName(int i) const
    {
        const auto* strip = slotShown_[static_cast<size_t>(i)];
        return strip != nullptr ? strip->name() : juce::String();
    }

    void hookSlotStrip(SlotStrip& strip, int i)
    {
        stripsContent_.addChildComponent(strip);
        const auto column = sendColumn(i);
        strip.setAddHandler([this, column] { showPicker(column); });
        strip.onStructureChanged = [this] { syncStructure(); };
        strip.onRename = [this, i] { showSendRename(i); };
        strip.onRemove = [this, i] { requestRemoveSend(i); };
        strip.onDragStart = [this](SlotStrip& s) { slotDragStart(s); };
        strip.onDragMove = [this](SlotStrip& s, int dx) { slotDragMove(s, dx); };
        strip.onDragEnd = [this](SlotStrip& s) { slotDragEnd(s); };
        hookKeys(strip.slots());
    }

    // --- 足した列の並べ替え（仕様書 10.1）。声・PC の音・マスター・モニターは動かさない ---

    static int widthOf(const SlotStrip& s) { return s.folded() ? kFoldedWidth : kStripWidth; }

    int firstSlotX() const
    {
        int x = 0;
        for (const auto& strip : voice_)
            if (strip->isVisible())
                x += (strip->folded() ? kFoldedWidth : kStripWidth) + kGap;
        return x;
    }

    void slotDragStart(SlotStrip& s)
    {
        dragged_ = &s;
        dragStartX_ = s.getX();
        const auto at = std::find(slotOrder_.begin(), slotOrder_.end(), &s);
        dragTarget_ = static_cast<int>(at - slotOrder_.begin());
        s.toFront(false);
    }

    void slotDragMove(SlotStrip& s, int dx)
    {
        int span = 0;
        for (const auto* strip : slotOrder_)
            span += widthOf(*strip) + kGap;
        const int left = firstSlotX();
        const int x = juce::jlimit(left, juce::jmax(left, left + span - kGap - s.getWidth()), dragStartX_ + dx);
        s.setTopLeftPosition(x, s.getY());
        // 持っている列の中心が、ほかの列の中心を越えたら入れ替わる
        const int centre = x + s.getWidth() / 2;
        int target = 0, walk = left;
        for (const auto* strip : slotOrder_) {
            if (strip == &s)
                continue;
            if (centre > walk + widthOf(*strip) / 2)
                ++target;
            walk += widthOf(*strip) + kGap;
        }
        if (target != dragTarget_) {
            dragTarget_ = target;
            layoutStrips();
        }
    }

    void slotDragEnd(SlotStrip& s)
    {
        dragged_ = nullptr;
        model_.moveSlotColumn(s.index(), dragTarget_);
        syncStructure(true);
    }

    void hookKeys(SlotList& list)
    {
        const auto column = list.column();
        list.onChooseKey = [this, column](int row, int choice) { chooseKey(column, row, choice); };
        juce::Component::SafePointer<SlotList> safe(&list);
        list.onRemove = [this, column, safe](int row, const juce::String& name) { requestRemoveVst(column, row, name, safe); };
    }

    int stripsWidth() const
    {
        int x = 0;
        for (const auto& strip : voice_)
            if (strip->isVisible())
                x += (strip->folded() ? kFoldedWidth : kStripWidth) + kGap;
        for (const auto* strip : slotOrder_)
            x += (strip->folded() ? kFoldedWidth : kStripWidth) + kGap;
        if (addSend_.isVisible())
            x += kAddSendWidth + kGap;
        return juce::jmax(0, x - kGap);
    }

    void layoutStrips()
    {
        int height = stripsView_.getHeight();
        const int total = stripsWidth();
        if (total > stripsView_.getWidth())
            height -= 8;   // 横のスクロールバーの分
        int x = 0;
        const auto place = [&](juce::Component& c, int width) {
            c.setBounds(x, 0, width, height);
            x += width + kGap;
        };
        for (auto& strip : voice_)
            if (strip->isVisible())
                place(*strip, strip->folded() ? kFoldedWidth : kStripWidth);
        // 持ち上げている列はマウスに付いていく。ほかの列はその分の隙間を空ける
        int position = 0;
        for (auto* strip : slotOrder_) {
            if (strip == dragged_)
                continue;
            if (dragged_ != nullptr && position == dragTarget_)
                x += widthOf(*dragged_) + kGap;
            place(*strip, strip->folded() ? kFoldedWidth : kStripWidth);
            ++position;
        }
        if (dragged_ != nullptr && position == dragTarget_)
            x += widthOf(*dragged_) + kGap;
        if (addSend_.isVisible())
            place(addSend_, kAddSendWidth);
        stripsContent_.setSize(juce::jmax(total, 1), height);
    }

    // 頼んだときに開いていた小窓だけを、後で閉じる。前は後回しが動いたときに開いている小窓を閉じたので、
    // 頼んだ後で同じ処理の中から別の小窓を開くと、その新しい小窓が消えた（最終チェック 1 回目の T1・ASan で見つけた）
    void closeOverlayLater()
    {
        juce::Component::SafePointer<MainComponent> self(this);
        juce::Component::SafePointer<Overlay> which(overlay_.get());
        juce::MessageManager::callAsync([self, which] {
            if (self != nullptr && which != nullptr && self->overlay_.get() == which.getComponent())
                self->overlay_.reset();
        });
    }

    // 重ねた画面のボタンの中から呼ぶので、後で置き換える
    void showSaveFailedLater()
    {
        juce::Component::SafePointer<MainComponent> self(this);
        juce::MessageManager::callAsync([self] {
            if (self != nullptr)
                self->showSaveFailed();
        });
    }

    void startSwitch(const juce::String& name)
    {
        // 測定の間は切り替えない。「ファイルが壊れています」と出していた（0.31・C11）
        if (model_.isMeasuring()) {
            // 重ねた画面のボタンの中から呼ばれるので、後で出す
            juce::Component::SafePointer<MainComponent> self(this);
            juce::MessageManager::callAsync([self] {
                if (self != nullptr)
                    self->showNotice(ja("測定の間は切り替えられません"), ja("測定が終わってから切り替えてください。"));
            });
            return;
        }
        runWithBusy(ja("「") + name + ja("」に切り替え中"), ja("読み込みの間も今の音は鳴り続けます"), [this, name] {
            if (!model_.switchSave(name))
                showNotice(ja("「") + name + ja("」を読めませんでした"), ja("今の音はそのままです。ファイルが壊れているか、消えています。"));
            else if (const auto note = model_.takeSwitchNotice(); note.isNotEmpty())
                showNotice(ja("「") + name + ja("」に切り替えました"), note);
            syncStructure();
        });
    }

    void placeOverlay()
    {
        // 閉じるのはこの小窓だけ（最終チェック 1 回目の T1。closeOverlayLater と同じ）
        auto* placed = overlay_.get();
        overlay_->onClose = [this, placed] {
            juce::Component::SafePointer<MainComponent> self(this);
            juce::Component::SafePointer<Overlay> which(placed);
            juce::MessageManager::callAsync([self, which] {
                if (self != nullptr && which != nullptr && self->overlay_.get() == which.getComponent())
                    self->overlay_.reset();
            });
        };
        addAndMakeVisible(*overlay_);
        overlay_->setBounds(getLocalBounds());
        overlay_->grabKeyboardFocus();
    }

    void tickAll(float seconds, const MeterPeaks& peaks, const TopInfo& info, bool slow)
    {
        for (auto& strip : voice_)
            if (strip->isVisible()) {
                strip->setWasapi(info.wasapi);   // 入力の欄の説明文（最終チェック 1 回目の G12）
                strip->tick(seconds, peaks, slow);
            }
        for (auto* strip : slotShown_)
            if (strip != nullptr)
                strip->tick(seconds, peaks, slow);
        master_.tick(seconds, peaks, info, slow);
        monitor_.tick(slow);
    }

    // 窓・上の帯・列の地の場所（仕様書 2.106）。列は横のスクロールの中にあるので、見えている分だけ。
    // 列の全部が見えていれば光を外へ出せるように窓の全体で切り、端が隠れていればスクロールの枠で切る
    std::vector<BackdropArea> backdropAreas() const
    {
        std::vector<BackdropArea> list;
        const auto window = getLocalBounds();
        if (skinOwnsTopBar())
            list.push_back({"topBar", top_.getBounds(), window});
        if (!skinOwnsColumns())
            return list;
        const auto view = stripsView_.getBounds();
        const auto add = [&](const juce::Component& c, const char* name) {
            if (!c.isVisible())
                return;
            const auto r = getLocalArea(&c, c.getLocalBounds());
            if (!r.intersects(view))
                return;
            const bool inside = r.getX() >= view.getX() && r.getRight() <= view.getRight();
            list.push_back({name, r, inside ? window : view});
        };
        for (const auto& v : voice_)
            add(*v, "column.voice");
        for (size_t i = 0; i < sends_.size(); ++i) {
            add(*sends_[i], "column.send");
            add(*inputs_[i], "column.input");
            add(*pads_[i], "column.pad");
            add(*jukeboxes_[i], "column.bgm");
            add(*apps_[i], "column.input");   // アプリの列（仕様書 2.114）は別の入力と同じ地
        }
        for (const auto& [area, name] : master_.columnAreas())
            if (!area.isEmpty())
                list.push_back({name, area.translated(master_.getX(), master_.getY()), window});
        list.push_back({"column.monitor", monitor_.getBounds(), window});
        return list;
    }

    // 窓の地を一度だけ描いて覚え、あとは写すだけにする（仕様書 2.106 の軽さ）。大きさ・倍率・スキン・列の場所が変わったら描き直す
    void paintBackdrop(juce::Graphics& g)
    {
        const float scale = juce::jmax(0.25f, g.getInternalContext().getPhysicalPixelScaleFactor());
        const auto areas = backdropAreas();
        juce::String key;
        key << getWidth() << "x" << getHeight() << "@" << juce::String(scale, 3) << "#" << skinGeneration() << (skinMapRecording() ? "m" : "");
        for (const auto& a : areas)
            key << "|" << a.name << a.area.toString() << a.clip.toString();
        if (key != backdropKey_ || !backdrop_.isValid()) {
            backdropKey_ = key;
            ++backdropBuilds_;
            backdrop_ = juce::Image(juce::Image::ARGB, juce::jmax(1, juce::roundToInt(static_cast<float>(getWidth()) * scale)), juce::jmax(1, juce::roundToInt(static_cast<float>(getHeight()) * scale)), true);
            {
                // 描いた中身は Graphics を閉じたときに画像へ入る（Windows の描き方）。閉じてから写す
                juce::Graphics cg(backdrop_);
                cg.addTransform(juce::AffineTransform::scale(scale));
                drawWindowBackground(cg, getLocalBounds().toFloat());
                for (const auto& a : areas) {
                    juce::Graphics::ScopedSaveState save(cg);
                    cg.reduceClipRegion(a.clip);
                    drawSkinArea(cg, a.name, a.area.toFloat(), this);
                }
            }
        }
        g.drawImage(backdrop_, getLocalBounds().toFloat());
    }

    // 状態の絵（乗せた・押している）があるスキンのときだけ、マウスの出入りで部品を描き直す（仕様書 2.106）
    struct HoverRepaint final : public juce::MouseListener {
        void mouseEnter(const juce::MouseEvent& e) override { touch(e); }
        void mouseExit(const juce::MouseEvent& e) override { touch(e); }
        void mouseDown(const juce::MouseEvent& e) override { touch(e); }
        void mouseUp(const juce::MouseEvent& e) override { touch(e); }
        static void touch(const juce::MouseEvent& e)
        {
            if (e.eventComponent != nullptr)
                e.eventComponent->repaint();
        }
    };

    void syncHoverRepaint()
    {
        const bool want = skinHasStateImages();
        if (want == hoverOn_)
            return;
        hoverOn_ = want;
        if (want)
            juce::Desktop::getInstance().addGlobalMouseListener(&hover_);
        else
            juce::Desktop::getInstance().removeGlobalMouseListener(&hover_);
    }

public:
    bool hoverRepaintForTest() const { return hoverOn_; }
    void tickForTest() { timerCallback(); }   // 画面の時計 1 回分。重さを測る道具が呼ぶ（test_app --bench-ui）

private:
    void timerCallback() override
    {
        const double now = juce::Time::getMillisecondCounterHiRes();
        const float seconds = static_cast<float>((now - lastTick_) * 0.001);
        lastTick_ = now;
        model_.keepBreakOnSlots();
        const auto peaks = model_.readMeters();
        const auto info = model_.topInfo();
        top_.update(info);
        infoBar_.setWarnings(info.problem, info.notice);   // 注意の言葉はセーブデータの段の右（仕様書 2.98）
        updateMuteAlert(seconds, peaks);
        const bool slowUpdate = (++tick_ % 6) == 0;
        if (slowUpdate) {
            saveBar_.update();
            infoBar_.update();
            syncStructure();
            syncHoverRepaint();
        }
        tickAll(seconds, peaks, info, slowUpdate);
    }

    // ミュートのまま喋っているときの知らせ（仕様書 2.64）。窓をしまっている間も時計は回っている
    void updateMuteAlert(double seconds, const MeterPeaks& peaks)
    {
        const auto& p = model_.params();
        const bool split = p.voiceSplit.load(std::memory_order_relaxed);
        // 声がどこへも出ていないときだけ知らせる。片方だけのミュートは、もう片方へ喋っていると見る（仕様書 2.115）
        const std::array<bool, MuteTalkWatch::kStrips> muted{voiceMuteState(p, 0).both, split && voiceMuteState(p, 1).both};
        const std::array<float, MuteTalkWatch::kStrips> level{peaks.voiceIn[0], peaks.voiceIn[1]};
        const auto r = muteWatch_.feed(seconds, level, muted, split ? 2 : 1, model_.onBreak());
        if (r.alerting != infoBar_.muteAlertShown())
            model_.muteAlertChanged(r.alerting);
        infoBar_.setMuteAlert(r.alerting);
        if (r.chime && model_.muteAlertChime())
            model_.playMuteChime();
        if (r.started && model_.muteAlertFlash() && onAttention)
            onAttention(true);
        if (r.muteCleared && onAttention)
            onAttention(false);
    }

public:
    // タスクバーの点滅とトレイの印（Main.cpp）。true で出す、false で止める
    std::function<void(bool)> onAttention;
    void feedMuteAlertForTest(double seconds, const MeterPeaks& peaks) { updateMuteAlert(seconds, peaks); }

private:
    MuteTalkWatch muteWatch_;
    MixerModel& model_;
    TopBar top_;
    MasterPanel master_;
    MonitorPanel monitor_;
    SaveBar saveBar_;
    InfoBar infoBar_;
    std::unique_ptr<juce::FileChooser> songChooser_, padChooser_, recordingChooser_, backupChooser_;
    juce::Viewport stripsView_;
    juce::Component stripsContent_;
    std::array<std::unique_ptr<VoiceStrip>, kVoiceStrips> voice_;
    std::array<std::unique_ptr<SendStrip>, kMaxSends> sends_;
    std::array<std::unique_ptr<InputStrip>, kMaxSends> inputs_;
    std::array<std::unique_ptr<PadStrip>, kMaxSends> pads_;
    std::array<std::unique_ptr<JukeboxStrip>, kMaxSends> jukeboxes_;
    std::array<std::unique_ptr<AppStrip>, kMaxSends> apps_;   // アプリの列（仕様書 2.114）
    std::array<SlotStrip*, kMaxSends> slotShown_{};
    std::vector<SlotStrip*> slotOrder_;   // 画面の並びの順
    SlotStrip* dragged_ = nullptr;
    int dragStartX_ = 0;
    int dragTarget_ = 0;
    AddSendButton addSend_;
    juce::TooltipWindow tooltip_{this, 500};
    std::unique_ptr<Overlay> overlay_;
    std::vector<SendInfo> sendsShown_;
    bool splitShown_ = false;
    bool twoInputsShown_ = false;
    std::array<bool, kFoldIdCount> foldedShown_{};
    int wantedWidth_ = kMinWidth;
    int maxWidth_ = 0;
    double lastTick_ = 0.0;
    int tick_ = 0;
    // プレミアムスキンパック（仕様書 2.106）
    juce::Image backdrop_;
    juce::String backdropKey_;
    int backdropBuilds_ = 0;
    HoverRepaint hover_;
    bool hoverOn_ = false;
};

// 表示の大きさ（75〜150 %）に合わせて全体を縮小・拡大する入れ物
class ScaledContent final : public juce::Component {
public:
    explicit ScaledContent(MainComponent& main) : main_(main)
    {
        addAndMakeVisible(main_);
        main_.onWidthChanged = [this] {
            fit();
            if (onSizeChanged)
                onSizeChanged();
        };
        setDisplayScale(1.0);
    }

    std::function<void()> onSizeChanged;

    void setDisplayScale(double scale)
    {
        scale_ = scale;
        main_.setTransform(juce::AffineTransform::scale(static_cast<float>(scale)));
        fit();
    }

    double displayScale() const { return scale_; }

    void resized() override { main_.setTopLeftPosition(0, 0); }

private:
    void fit() { setSize(juce::roundToInt(main_.getWidth() * scale_), juce::roundToInt(MainComponent::kHeight * scale_)); }

    MainComponent& main_;
    double scale_ = 1.0;
};

} // namespace unleashing::ui
