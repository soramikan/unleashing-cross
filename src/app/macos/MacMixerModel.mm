#import <AVFoundation/AVFoundation.h>

#include "MacMixerModel.h"
#include "../ui/Controls.h"

namespace unleashing {

MacMixerModel::MacMixerModel()
    : deviceType_(juce::AudioIODeviceType::createAudioIODeviceType_CoreAudio())
{}

MacMixerModel::~MacMixerModel() { closeDevice(); }

juce::StringArray MacMixerModel::drivers()
{
    juce::StringArray result;
    if (deviceType_ != nullptr) {
        deviceType_->scanForDevices();
        const auto inputs = deviceType_->getDeviceNames(true);
        for (const auto& output : deviceType_->getDeviceNames(false))
            if (inputs.contains(output))
                result.addIfNotAlreadyThere(output);
    }
    return result;
}

void MacMixerModel::selectDriver(const juce::String& name)
{
    if (running_.load() && name == deviceName_)
        return;

    pendingDevice_ = name;
    error_.clear();
    const auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (status == AVAuthorizationStatusAuthorized) {
        openDevice(name, 0);
    } else if (status == AVAuthorizationStatusNotDetermined) {
        if (requestingPermission_)
            return;
        requestingPermission_ = true;
        const auto self = weak_from_this();
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL allowed) {
            juce::MessageManager::callAsync([self, allowed] {
                if (const auto model = self.lock()) {
                    model->requestingPermission_ = false;
                    if (model->pendingDevice_.isEmpty())
                        return;
                    if (allowed)
                        model->openDevice(model->pendingDevice_, 0);
                    else
                        model->error_ = ui::ja("システム設定でマイクの使用を許可してください");
                }
            });
        }];
    } else {
        error_ = ui::ja("システム設定でマイクの使用を許可してください");
    }
}

void MacMixerModel::openDevice(const juce::String& name, int channel)
{
    const auto requestedName = name;
    closeDevice();
    error_.clear();
    if (deviceType_ == nullptr)
        return;

    auto replacement = std::unique_ptr<juce::AudioIODevice>(deviceType_->createDevice(requestedName, requestedName));
    if (replacement == nullptr) {
        error_ = ui::ja("機材が見つかりません");
        return;
    }
    const auto inputs = replacement->getInputChannelNames();
    if (!juce::isPositiveAndBelow(channel, inputs.size()) || replacement->getOutputChannelNames().size() < 2) {
        error_ = ui::ja("マイク入力とステレオ出力がある機材を選んでください");
        return;
    }

    juce::BigInteger in, out;
    in.setBit(channel);
    out.setRange(0, 2, true);
    constexpr int monitoringBufferSize = 128;
    const bool supportsMonitoringBuffer = replacement->getAvailableBufferSizes().contains(monitoringBufferSize);
    error_ = replacement->open(in, out, 0.0, supportsMonitoringBuffer ? monitoringBufferSize : 0);
    if (error_.isNotEmpty() && supportsMonitoringBuffer)
        error_ = replacement->open(in, out, 0.0, 0);
    if (error_.isNotEmpty())
        return;

    device_ = std::move(replacement);
    deviceName_ = requestedName;
    inputNames_ = inputs;
    inputChannel_ = channel;
    device_->start(this);
    if (!device_->isPlaying()) {
        error_ = device_->getLastError();
        closeDevice();
    }
}

void MacMixerModel::closeDevice()
{
    pendingDevice_.clear();
    if (device_ != nullptr)
        device_->close();
    device_.reset();
    deviceName_.clear();
    inputNames_.clear();
}

ui::SettingsChoice MacMixerModel::voiceInputs(int) { return {inputNames_, inputChannel_}; }

void MacMixerModel::selectVoiceInput(int, int index)
{
    if (index != inputChannel_ && juce::isPositiveAndBelow(index, inputNames_.size()))
        openDevice(deviceName_, index);
}

ui::SettingsChoice MacMixerModel::headphoneOutputs()
{
    if (deviceName_.isEmpty())
        return {{ui::ja("なし")}, 0};
    return {{deviceName_}, 0};
}

ui::SettingsChoice MacMixerModel::headphoneMenu()
{
    headphoneMenuItems_ = drivers();
    headphoneMenuItems_.insert(0, ui::ja("なし"));
    return {headphoneMenuItems_, deviceName_.isEmpty() ? 0 : headphoneMenuItems_.indexOf(deviceName_)};
}

void MacMixerModel::selectHeadphoneOutput(int index)
{
    if (index == 0)
        closeDevice();
    else if (juce::isPositiveAndBelow(index, headphoneMenuItems_.size()))
        selectDriver(headphoneMenuItems_[index]);
}

ui::MeterPeaks MacMixerModel::readMeters()
{
    auto& mixer = monitor_.mixer();
    ui::MeterPeaks peaks;
    peaks.voiceIn[0] = mixer.meterVoiceIn[0].readAndReset();
    peaks.voice[0] = mixer.meterVoice[0].readAndReset();
    peaks.voiceRight[0] = mixer.meterVoiceRight[0].readAndReset();
    peaks.masterL = mixer.meterMasterL.readAndReset();
    peaks.masterR = mixer.meterMasterR.readAndReset();
    return peaks;
}

ui::TopInfo MacMixerModel::topInfo()
{
    ui::TopInfo info;
    info.driver = deviceName_;
    if (device_ != nullptr && running_.load()) {
        info.format = ui::formatSampleRate(device_->getCurrentSampleRate()) + ui::ja("・")
            + juce::String(device_->getCurrentBufferSizeSamples()) + ui::ja(" サンプル");
        if (!params().monitorOn[MasterOut].load())
            info.notice = ui::ja("モニター欄で配信の音をオンにしてください");
    } else if (requestingPermission_) {
        info.notice = ui::ja("マイクの使用を許可してください");
    } else {
        info.notice = ui::ja("音声デバイスを選んでください");
    }
    info.problem = error_;
    if (info.problem.isEmpty() && device_ != nullptr && !running_.load())
        info.problem = ui::ja("音声デバイスが停止しました");
    return info;
}

std::vector<ui::DetailLine> MacMixerModel::details()
{
    if (device_ == nullptr)
        return {};
    return {{ui::ja("サンプルレート"), ui::formatSampleRate(device_->getCurrentSampleRate())},
            {ui::ja("バッファ"), juce::String(device_->getCurrentBufferSizeSamples())},
            {ui::ja("音切れ：間に合わなかった"), juce::String(device_->getXRunCount())}};
}

juce::var MacMixerModel::audioReport()
{
    auto report = std::make_unique<juce::DynamicObject>();
    report->setProperty("timeMs", juce::Time::getMillisecondCounterHiRes());
    report->setProperty("device", deviceName_);
    report->setProperty("input", inputNames_[inputChannel_]);
    report->setProperty("rate", device_ != nullptr ? device_->getCurrentSampleRate() : 0.0);
    report->setProperty("buffer", device_ != nullptr ? device_->getCurrentBufferSizeSamples() : 0);
    report->setProperty("inputLatencySamples", device_ != nullptr ? device_->getInputLatencyInSamples() : 0);
    report->setProperty("outputLatencySamples", device_ != nullptr ? device_->getOutputLatencyInSamples() : 0);
    report->setProperty("xruns", device_ != nullptr ? device_->getXRunCount() : -1);
    report->setProperty("running", running_.load());
    report->setProperty("monitor", params().monitorOn[MasterOut].load());
    report->setProperty("voiceMute", params().voiceMute.load());
    report->setProperty("voiceGain", params().voiceFader.load());
    report->setProperty("masterMute", params().masterMute.load());
    report->setProperty("starts", starts_.load());
    report->setProperty("errors", errors_.load());
    report->setProperty("invalidBlocks", invalidBlocks_.load());
    report->setProperty("frames", static_cast<juce::int64>(frames_.load(std::memory_order_relaxed)));
    report->setProperty("callbacks", static_cast<juce::int64>(callbacks_.load(std::memory_order_relaxed)));
    report->setProperty("timestampBlocks", static_cast<juce::int64>(timestampBlocks_.load(std::memory_order_relaxed)));
    report->setProperty("timestampDiscontinuities", static_cast<juce::int64>(timestampDiscontinuities_.load(std::memory_order_relaxed)));
    report->setProperty("inputPeak", diagnosticInput_.readAndReset());
    report->setProperty("outputPeak", diagnosticOutput_.readAndReset());
    report->setProperty("problem", topInfo().problem);
    return juce::var(report.release());
}

void MacMixerModel::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    const auto sampleRate = device->getCurrentSampleRate();
    monitor_.prepare({sampleRate, device->getCurrentBufferSizeSamples(),
                      device->getInputLatencyInSamples(), device->getOutputLatencyInSamples()});
    nanosecondsPerFrame_ = 1.0e9 / sampleRate;
    previousHostTime_ = 0;
    previousFrames_ = 0;
    diagnosticInput_.readAndReset();
    diagnosticOutput_.readAndReset();
    starts_.fetch_add(1, std::memory_order_relaxed);
    running_.store(true);
}

void MacMixerModel::audioDeviceStopped()
{
    running_.store(false);
    params().monitorOn[MasterOut].store(false);
}

void MacMixerModel::audioDeviceError(const juce::String&)
{
    errors_.fetch_add(1, std::memory_order_relaxed);
}

void MacMixerModel::audioDeviceIOCallbackWithContext(const float* const* inputs, int nIn, float* const* outputs,
                                                     int nOut, int frames, const juce::AudioIODeviceCallbackContext& context)
{
    const auto* input = nIn == 1 ? inputs[0] : nullptr;
    const uint64_t hostTime = context.hostTimeNs != nullptr ? *context.hostTimeNs : 0;
    if (hostTime != 0) {
        if (previousHostTime_ != 0 && previousFrames_ > 0) {
            const double expected = previousFrames_ * nanosecondsPerFrame_;
            if (hostTime <= previousHostTime_ || std::abs(static_cast<double>(hostTime - previousHostTime_) - expected) > expected * 0.5)
                timestampDiscontinuities_.fetch_add(1, std::memory_order_relaxed);
        }
        timestampBlocks_.fetch_add(1, std::memory_order_relaxed);
    }
    previousHostTime_ = hostTime;
    previousFrames_ = frames;

    const double seconds = hostTime != 0 ? static_cast<double>(hostTime) * 1.0e-9 : juce::Time::getMillisecondCounterHiRes() * 0.001;
    auto* left = nOut > 0 ? outputs[0] : nullptr;
    auto* right = nOut > 1 ? outputs[1] : nullptr;
    if (monitor_.process(input, left, right, frames, seconds)) {
        diagnosticInput_.update(input, frames);
        diagnosticOutput_.update(left, frames);
        diagnosticOutput_.update(right, frames);
        frames_.fetch_add(static_cast<uint64_t>(frames), std::memory_order_relaxed);
    } else {
        invalidBlocks_.fetch_add(1, std::memory_order_relaxed);
    }
    for (int channel = 2; channel < nOut; ++channel)
        if (outputs[channel] != nullptr && frames > 0)
            std::fill_n(outputs[channel], frames, 0.0f);
    callbacks_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace unleashing
