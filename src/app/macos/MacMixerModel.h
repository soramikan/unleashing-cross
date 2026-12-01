#pragma once

#include "../ui/MixerModel.h"
#include "../../core/MicMonitor.h"

namespace unleashing {

class MacMixerModel final : public ui::MixerModel,
                            private juce::AudioIODeviceCallback,
                            public std::enable_shared_from_this<MacMixerModel> {
public:
    MacMixerModel();
    ~MacMixerModel() override;

    bool microphoneAndMonitorOnly() const override { return true; }
    juce::String audioBackend() const override { return "CoreAudio"; }
    MixerEngine::Params& params() override { return monitor_.mixer().params; }
    ui::MeterPeaks readMeters() override;
    ui::TopInfo topInfo() override;
    void changed() override {}

    juce::StringArray drivers() override;
    void selectDriver(const juce::String& name) override;
    void showAsioPanel() override {}
    ui::SettingsChoice voiceInputs(int) override;
    void selectVoiceInput(int, int index) override;
    bool voiceHasTwoInputs() override { return false; }
    bool voiceSplit() override { return false; }
    void setVoiceSplit(bool) override {}
    ui::SettingsChoice headphoneOutputs() override;
    ui::SettingsChoice headphoneMenu() override;
    void selectHeadphoneOutput(int index) override;
    bool phonesNone() override { return !running_.load(); }
    std::vector<ui::DetailLine> details() override;

    juce::var audioReport(); // Message thread. Contains levels and counters only.

    bool okeDirect() override { return false; }
    void setOkeDirect(bool) override {}
    ui::SettingsChoice okeInputs() override { return {}; }
    void selectOkeInput(int) override {}
    void refreshOkeInputs() override {}
    juce::String okeStatus() override { return {}; }

    std::vector<ui::SendInfo> sends() override { return {}; }
    void addSlot(int) override {}
    void moveSlotColumn(int, int) override {}
    void removeSend(int) override {}
    void renameSend(int, const juce::String&) override {}
    ui::SettingsChoice slotInputs(int) override { return {}; }
    void selectSlotInput(int, int) override {}

    ui::PadView padView(int, int) override { return {}; }
    void setPadFile(int, int, const juce::String&) override {}
    void togglePad(int, int) override {}
    juce::String setPadKey(int, int, unsigned) override { return {}; }
    void clearPadKey(int, int) override {}
    bool padOverlap(int) override { return false; }
    void setPadOverlap(int, bool) override {}
    juce::String padKeyProblem(int, int) override { return {}; }
    void pauseHotkeys(bool) override {}

    ui::SettingsChoice extraOutputs() override { return {}; }
    void selectExtraOutput(int) override {}
    ExtraSend extraSend() override { return ExtraSend::Master; }
    void setExtraSend(ExtraSend) override {}
    juce::String extraOutputName() override { return {}; }
    juce::String extraOutputProblem() override { return {}; }

    ui::SongView songView(int) override { return {}; }
    void setSong(int, const juce::String&) override {}
    void jumpToSong(int) override {}
    void nextSong() override {}
    void previousSong() override {}
    void setBgmTransport(int) override {}

    bool isFolded(int id) override { return folded_[static_cast<size_t>(id)]; }
    void setFolded(int id, bool folded) override { folded_[static_cast<size_t>(id)] = folded; }
    std::vector<ui::SlotView> slots(Column) override { return {}; }
    void toggleSlot(Column, int) override {}
    void removeSlot(Column, int) override {}
    void moveSlot(Column, int, int) override {}
    void openSlot(Column, int) override {}
    void resumeSlot(Column, int) override {}
    ui::SettingsChoice slotKeys(Column, int) override { return {}; }
    bool slotKeyNeedsReload(Column, int, int) override { return false; }
    juce::String selectSlotKey(Column, int, int) override { return {}; }

    std::vector<juce::PluginDescription> plugins() override { return {}; }
    ui::ScanProgress scanProgress() override { return {}; }
    void addPlugin(Column, const juce::PluginDescription&) override {}
    juce::StringArray vstFolders() override { return {}; }
    void addVstFolder(const juce::File&) override {}
    void removeVstFolder(int) override {}
    void rescan() override {}
    juce::StringArray excludedPlugins() override { return {}; }
    ui::SettingsChoice sampleRates() override { return {}; }
    void selectSampleRate(int) override {}
    juce::String hotkeyText() override { return {}; }
    double displayScale() override { return 1.0; }
    void setDisplayScale(double) override {}
    double directTrimMs() override { return 0.0; }
    void setDirectTrimMs(double) override {}
    void startMeasure() override {}
    void cancelMeasure() override {}
    bool isMeasuring() override { return false; }
    juce::String measureResult() override { return {}; }
    ui::SaveInfo saves() override { return {}; }
    void refreshSaves() override {}
    bool saveCurrent() override { return false; }
    bool saveAs(const juce::String&) override { return false; }
    bool renameSave(const juce::String&) override { return false; }
    bool deleteSave() override { return false; }
    bool switchSave(const juce::String&) override { return false; }

private:
    void openDevice(const juce::String& name, int channel);
    void closeDevice();
    void audioDeviceAboutToStart(juce::AudioIODevice*) override;
    void audioDeviceStopped() override;
    void audioDeviceError(const juce::String&) override;
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const*, int, int,
                                          const juce::AudioIODeviceCallbackContext&) override;

    MicMonitor monitor_;
    std::unique_ptr<juce::AudioIODeviceType> deviceType_;
    std::unique_ptr<juce::AudioIODevice> device_;
    juce::StringArray inputNames_, headphoneMenuItems_;
    juce::String deviceName_, pendingDevice_, error_;
    std::array<bool, ui::kFoldIdCount> folded_{};
    int inputChannel_ = 0;
    bool requestingPermission_ = false;
    std::atomic<bool> running_{false};
    std::atomic<int> starts_{0}, errors_{0}, invalidBlocks_{0};
    std::atomic<uint64_t> frames_{0}, callbacks_{0};
    std::atomic<uint64_t> timestampBlocks_{0}, timestampDiscontinuities_{0};
    uint64_t previousHostTime_ = 0;
    int previousFrames_ = 0;
    double nanosecondsPerFrame_ = 0.0;
    PeakMeter diagnosticInput_, diagnosticOutput_;
};

} // namespace unleashing
