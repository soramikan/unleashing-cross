#pragma once

#include "MixerModel.h"
#include "../PluginHost.h"

namespace unleashing::ui {

inline SlotView describeSlot(const VstSlot& slot, const juce::String& failure = {})
{
    SlotView view;
    view.name = slot.description.name;
    view.mono = slot.isMonoOnly();
    view.hasSide = slot.hasSideInput();
    using State = SlotView::State;
    if (slot.status == VstSlot::Status::LoadFailed) {
        view.state = State::Failed;
        view.message = failure.isNotEmpty() ? failure : lang::tr("読み込めませんでした");
    } else if (slot.status == VstSlot::Status::NotLoaded) {
        view.state = State::NotLoaded;
    } else if (slot.rateBlocked.load()) {
        view.state = State::RateBlocked;
        view.message = lang::tr("このレートでは使えません");
    } else if (slot.isolated.load()) {
        view.state = State::Isolated;
        view.message = lang::tr("音の異常で止めました");
    } else if (!slot.on.load()) {
        view.state = State::Off;
    }
    return view;
}

inline MeterPeaks collectMeterPeaks(MixerEngine& mixer)
{
    MeterPeaks peaks;
    for (size_t i = 0; i < peaks.voice.size(); ++i) {
        peaks.voiceIn[i] = mixer.meterVoiceIn[i].readAndReset();
        peaks.voice[i] = mixer.meterVoice[i].readAndReset();
        peaks.voiceRight[i] = mixer.meterVoiceRight[i].readAndReset();
    }
    for (size_t i = 0; i < peaks.sendL.size(); ++i) {
        peaks.sendL[i] = mixer.meterSendL[i].readAndReset();
        peaks.sendR[i] = mixer.meterSendR[i].readAndReset();
        peaks.slotIn[i] = mixer.meterSlotIn[i].readAndReset();
    }
    peaks.okeL = mixer.meterOkeL.readAndReset();
    peaks.okeR = mixer.meterOkeR.readAndReset();
    peaks.bgmL = mixer.meterBgmL.readAndReset();
    peaks.bgmR = mixer.meterBgmR.readAndReset();
    peaks.masterL = mixer.meterMasterL.readAndReset();
    peaks.masterR = mixer.meterMasterR.readAndReset();
    return peaks;
}

}
