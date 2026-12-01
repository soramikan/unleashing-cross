#pragma once

#include "../ui/MixerModel.h"
#include "../../core/MicMonitor.h"
#include "../../shared/MacObsMapping.h"
#include "../MixerController.h"
#include "../PadBank.h"
#include "../TapeMachine.h"
#include "../VstWindow.h"
#include "MacPcAudio.h"

namespace unleashing {

class MacMixerModel final : public ui::MixerModel,
                            private juce::AudioIODeviceCallback,
                            private juce::Timer,
                            public std::enable_shared_from_this<MacMixerModel> {
public:
    explicit MacMixerModel(juce::File folder, bool sendToObs = false);
    ~MacMixerModel() override;

    static bool sendToObs(const juce::StringArray& args) { return !args.contains("--data") || args.contains("--obs"); }
    static juce::File dataFolder(const juce::StringArray& args);
    static juce::File pluginScannerExecutable(const juce::File& hostExecutable);
    void restoreDevice();
    juce::String audioBackend() const override { return "CoreAudio"; }
    MixerEngine::Params& params() override { return monitor_.mixer().params; }
    ui::MeterPeaks readMeters() override;
    ui::TopInfo topInfo() override;
    void changed() override { controller_.markDirty(); }

    juce::StringArray drivers() override;
    void selectDriver(const juce::String& name) override;
    void showAsioPanel() override {}
    ui::SettingsChoice voiceInputs(int) override;
    void selectVoiceInput(int, int index) override;
    bool voiceHasTwoInputs() override;
    bool voiceSplit() override;
    void setVoiceSplit(bool) override;
    ui::SettingsChoice headphoneOutputs() override;
    ui::SettingsChoice headphoneMenu() override;
    void selectHeadphoneOutput(int index) override;
    bool phonesNone() override { return !running_.load() || !params().phonesHeard.load(); }
    std::vector<ui::DetailLine> details() override;

    juce::var audioReport(); // Message thread. Contains levels and counters only.

    bool supportsPcAudio() const override;
    bool okeDirect() override { return pcDesktop_; }
    void setOkeDirect(bool) override;
    ui::SettingsChoice okeInputs() override { return {}; }
    void selectOkeInput(int) override {}
    void refreshOkeInputs() override {}
    juce::String okeStatus() override;
    bool pcAppsOnly() override { return pcOnly_; }
    void setPcAppsOnly(bool) override;
    std::vector<ui::PcAppView> pcApps() override;
    void setPcAppOn(const juce::String&, bool) override;
    void pcAppVolumeMoved(const juce::String&) override;
    void setPcAppsPanelOpen(bool) override;
    ui::AppColumnView appColumn(int) override;
    void setAppColumnApp(int, const juce::String&, const juce::String&) override;

    std::vector<ui::SendInfo> sends() override;
    void addSlot(int) override;
    void moveSlotColumn(int, int) override;
    void removeSend(int) override;
    void renameSend(int, const juce::String&) override;
    ui::SettingsChoice slotInputs(int) override;
    void selectSlotInput(int, int) override;

    ui::PadView padView(int, int) override;
    void setPadFile(int, int, const juce::String&) override;
    void togglePad(int, int) override;
    juce::String setPadKey(int, int, unsigned) override { return {}; }
    void clearPadKey(int, int) override {}
    bool padOverlap(int) override;
    void setPadOverlap(int, bool) override;
    juce::String padKeyProblem(int, int) override { return {}; }
    void pauseHotkeys(bool) override {}

    bool canSelectExtraOutput() override;
    ui::SettingsChoice extraOutputs() override;
    void selectExtraOutput(int) override;
    ExtraSend extraSend() override;
    void setExtraSend(ExtraSend) override;
    juce::String extraOutputName() override;
    juce::String extraOutputProblem() override;

    ui::SongView songView(int) override;
    void setSong(int, const juce::String&) override;
    void jumpToSong(int) override;
    void nextSong() override;
    void previousSong() override;
    void setBgmTransport(int) override;

    bool isFolded(int id) override;
    void setFolded(int id, bool folded) override;
    std::vector<ui::SlotView> slots(Column) override;
    void toggleSlot(Column, int) override;
    void removeSlot(Column, int) override;
    void moveSlot(Column, int, int) override;
    void openSlot(Column, int) override;
    void resumeSlot(Column, int) override;
    ui::SettingsChoice slotKeys(Column, int) override;
    bool slotKeyNeedsReload(Column, int, int) override;
    juce::String selectSlotKey(Column, int, int) override;

    std::vector<juce::PluginDescription> plugins() override;
    ui::ScanProgress scanProgress() override;
    void addPlugin(Column, const juce::PluginDescription&) override;
    juce::StringArray vstFolders() override;
    void addVstFolder(const juce::File&) override;
    bool canRemoveVstFolder(int index) override;
    void removeVstFolder(int index) override;
    void rescan() override;
    juce::StringArray excludedPlugins() override;
    ui::SettingsChoice sampleRates() override;
    void selectSampleRate(int) override;
    juce::String hotkeyText() override { return {}; }
    double displayScale() override;
    void setDisplayScale(double) override;
    double directTrimMs() override { return 0.0; }
    void setDirectTrimMs(double) override {}
    void startMeasure() override {}
    void cancelMeasure() override {}
    bool isMeasuring() override { return false; }
    juce::String measureResult() override { return {}; }
    ui::SaveInfo saves() override;
    void refreshSaves() override;
    bool saveCurrent() override;
    bool saveAs(const juce::String&) override;
    bool renameSave(const juce::String&) override;
    bool deleteSave() override;
    bool switchSave(const juce::String&) override;

    void setSendSource(int send, int source, bool on) override { controller_.setSendSource(send, source, on); }
    juce::String slotInputProblem(int slot) override;
    int slotTrimMs(int slot) override { return controller_.send(slot).trimMs; }
    void setSlotTrimMs(int slot, int ms) override;
    bool masterLocked() override { return controller_.masterLocked(); }
    void setMasterLocked(bool locked) override { controller_.setMasterLocked(locked); }
    int trackColour(int id) override { return controller_.trackColour(id); }
    void setTrackColour(int id, int colour) override { controller_.setTrackColour(id, colour); }
    ui::LoudnessView loudness() override;
    void resetLoudness() override { params().loudnessReset.store(true); }
    void startSoundCheck() override;
    void stopSoundCheck() override { params().soundCheckOn.store(false); }
    ui::SoundCheckView soundCheck() override;
    ui::AutoGainView autoGain() override;
    void startAutoGainMeasure() override;
    void stopAutoGainMeasure() override { params().autoGainMeasureOn.store(false); }
    ui::AutoGainMeasureView autoGainMeasure() override;
    bool muteAlertFlash() override { return false; }
    bool muteAlertChime() override { return chime_; }
    void setMuteAlertChime(bool on) override;
    void playMuteChime() override { params().muteChime.fetch_add(1); }

    ui::RecorderView recorder() override;
    void recorderRecord() override;
    void recorderStop() override { tape_.stop(); }
    void recorderDiscard() override { tape_.discard(); }
    void recorderPlay() override { tape_.togglePlay(); }
    void recorderSeek(double seconds) override { tape_.seek(seconds); }
    juce::String recorderSave(const juce::File& file) override;
    juce::String recordingFolder() override;
    void setRecordingFolder(const juce::File& folder) override;
    juce::String recordingSaveFolder() override;
    void setRecordingSaveFolder(const juce::File& folder) override;
    void openRecordingSaveFolder() override;
    bool matchLoudness() override { return params().matchLoudness.load(); }
    void setMatchLoudness(bool on) override;

    int languageChoice() override { return static_cast<int>(language_); }
    void setLanguageChoice(int choice) override;
    int skin() override { return ui::skinIndexOf(skinId_); }
    void setSkin(int index) override;
    ui::SkinImport importSkin(const juce::File& file, bool overwrite) override;
    bool removeSkin(int index) override;
    bool alwaysOnTop() override { return alwaysOnTop_; }
    void setAlwaysOnTop(bool on) override;
    bool translucent() override { return translucent_; }
    void setTranslucent(bool on) override;
    std::function<void()> onWindowSettings;
    bool backupSettings(const juce::File& file) override;
    ui::BackupInfo readBackup(const juce::File& file) override;
    bool installBackup(const juce::File& file, const juce::String& name) override;

    int filterRow(Column column) override { return controller_.filterAt(column); }
    void moveRow(Column column, int from, int to) override { controller_.moveRow(column, from, to); }
    std::vector<ui::ExcludedPlugin> excludedList() override;
    void rescanOne(const juce::String& path) override;
    void cancelRescanOne() override { cancelScan_.store(true); }
    ui::SingleScan singleScan() override;

private:
    friend struct MacMixerTest;
    MixerEngine& engine() { return monitor_.mixer(); }
    void timerCallback() override;
    void updateObsConnection(double now);
    double obsVideoLag(bool& bufferLimited);
    void applySlots();
    void refreshPcAudio();
    void updatePcRoutes();
    void savePcMix();
    void restorePcMix(const MixerController::PcSource&);
    struct PcApp {
        juce::String name;
        std::vector<uint32_t> processes;
        std::shared_ptr<MacPcAudio::Level> level = std::make_shared<MacPcAudio::Level>();
        int slot = MacPcAudio::desktop;
        bool selected = false;
        bool runningOutput = false;
    };
    MacPcAudio pcAudio_;
    std::map<juce::String, PcApp> pcApps_;
    std::vector<uint32_t> pcSelf_;
    juce::String pcDiscoveryError_;
    double pcRefreshAt_ = 0.0;
    bool pcDesktop_ = false, pcOnly_ = false, pcPanelOpen_ = false;
    void applyExtraOutput();
    void songsChanged(bool replaced);
    void loadSettings();
    void saveSettings();
    void startScan(bool refresh);
    void stopScan();
    std::vector<std::pair<int, juce::String>> keySources();
    void closePluginWindows();
    void openDevice(const juce::String& name, int channel);
    void prepareAudio(double sampleRate, int block, int inputLatency, int outputLatency);
    void closeDevice();
    void audioDeviceAboutToStart(juce::AudioIODevice*) override;
    void audioDeviceStopped() override;
    void audioDeviceError(const juce::String&) override;
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const*, int, int,
                                          const juce::AudioIODeviceCallbackContext&) override;

    juce::File folder_;
    MacObsMapping obsMapping_;
    const std::optional<MacObsMapping::Result> obsMappingResult_;
    uint64_t obsReaderBeat_ = 0;
    uint32_t obsOverrunsAtOpen_ = 0;
    double obsReaderSeenAt_ = -1.0;
    bool obsConnected_ = false;
    MicMonitor monitor_;
    PluginHost host_;
    PluginCatalog catalog_;
    MixerController controller_{engine(), host_, folder_};
    LoudnessCache loudnessCache_{folder_.getChildFile("loudness.xml")};
    LoudnessScanner loudnessScanner_{loudnessCache_};
    BgmReader bgmReader_{engine().bgm(), &params().bgmOneLoop,
        [this](const juce::String& path, double wait) {
            const auto result = wait > 0.0 ? loudnessScanner_.waitFor(path, wait) : loudnessScanner_.lookup(path);
            return result.has_value() ? result->gain() : 1.0f;
        }, &params().matchLoudness};
    PadBank padBank_{engine(), &loudnessCache_};
    TapeMachine tape_{engine().tapeRing(), engine().tapePlayer(), params().tapeTransport};
    std::map<std::shared_ptr<VstSlot>, std::unique_ptr<VstWindow>> pluginWindows_;
    BgmReader::Songs lastSongs_;
    bool bgmStartAfterBreak_ = false;
    juce::StringArray vstFolders_;
    std::thread scanThread_;
    std::atomic<bool> scanning_{false}, cancelScan_{false}, retryMovedAfterScan_{false};
    std::atomic<int> scanDone_{0}, scanTotal_{0};
    juce::String singlePath_;
    double singleStarted_ = 0.0;
    juce::File tapeFolder_, lastTapeFolder_, saveFolder_, lastRecording_;
    bool settingsReadable_ = false, settingsLocked_ = false;
    juce::int64 settingsSubmittedHash_ = 0;
    juce::String skinId_{"classic"}, savedDevice_, savedInput_, savedRight_, savedExtra_, settingsError_;
    lang::Lang language_ = lang::Lang::Ja;
    double scale_ = 0.0;
    bool chime_ = true, alwaysOnTop_ = false, translucent_ = false;
    bool safeLoad_ = false;
    std::atomic<bool> stereoVoice_{false};
    int checkRun_ = -1, autoRun_ = -1;
    std::atomic<int> extraChannel_{-1};
    std::vector<int> extraMenuChannels_;
    struct InputRoute {
        int channel = -1;
        bool stereo = false;

        int channelForSide(int side) const { return channel < 0 ? -1 : channel + (stereo ? side : 0); }
        bool operator==(const InputRoute&) const = default;
    };
    static_assert(std::atomic<InputRoute>::is_always_lock_free);
    std::array<std::atomic<InputRoute>, kMaxSends> inputRoutes_{};
    std::array<InputRoute, kMaxSends> liveRoutes_{};
    std::array<int, kMaxSends> liveSerials_{};
    double rate_ = 48000.0, requestedRate_ = 0.0;
    int block_ = 128;
    std::atomic<int> rightChannel_{1};
    std::unique_ptr<juce::AudioIODeviceType> deviceType_;
    std::unique_ptr<juce::AudioIODevice> device_;
    juce::StringArray inputNames_, headphoneMenuItems_;
    juce::String deviceName_, pendingDevice_, error_;
    std::atomic<int> inputChannel_{0};
    bool requestingPermission_ = false;
    std::atomic<bool> running_{false};
    std::atomic<int> starts_{0}, errors_{0}, invalidBlocks_{0};
    std::atomic<uint64_t> frames_{0}, callbacks_{0};
    std::atomic<uint64_t> timestampBlocks_{0}, timestampDiscontinuities_{0};
    uint64_t previousHostTime_ = 0;
    int previousFrames_ = 0;
    double nanosecondsPerFrame_ = 0.0;
    PeakMeter diagnosticInput_, diagnosticOutput_, diagnosticPc_, diagnosticApp_;
};

} // namespace unleashing
