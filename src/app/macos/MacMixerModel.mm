#import <AVFoundation/AVFoundation.h>

#include "MacMixerModel.h"
#include "../ui/Controls.h"
#include "../ui/MixerReadouts.h"

#include <time.h>

namespace unleashing {

MacMixerModel::MacMixerModel(juce::File folder, bool sendToObs)
    : folder_(std::move(folder)),
      obsMappingResult_(sendToObs ? std::optional(obsMapping_.openWriter()) : std::nullopt),
      deviceType_(juce::AudioIODeviceType::createAudioIODeviceType_CoreAudio())
{
    if (const auto* shared = obsMapping_.audio()) {
        obsReaderBeat_ = shared->header.readerBeat.load(std::memory_order_relaxed);
        obsOverrunsAtOpen_ = shared->header.readerOverruns.load(std::memory_order_relaxed);
    }
    AppLog::instance().open(folder_.getChildFile("app.log"));
    loadSettings();
    safeLoad_ = controller_.marker().inspectLastRun().wasUnclean;
    controller_.marker().markRunning();
    catalog_.load(folder_.getChildFile("plugins.xml"));
    controller_.findMovedPlugin = [this](const auto& wanted, auto& found) { return catalog_.findMoved(wanted, found); };
    controller_.onSlotsChanged = [this] {
        applySlots();
        updatePcRoutes();
    };
    controller_.onPcSourceAtStart = [this](const auto& source) { restorePcMix(source); };
    controller_.onPcSourceLoaded = [this](const auto& source) { restorePcMix(source); };
    controller_.onSongsChanged = [this](bool replaced) { songsChanged(replaced); };
    controller_.mutesToKeep = [this] { return mutesToKeep(); };
    controller_.onSaveResult = [this](const SaveWriter::Result& result) {
        if (result.file != folder_.getChildFile("settings.xml"))
            return;
        if (result.ok)
            settingsReadable_ = true;
        if (result.tag == settingsSubmittedHash_) {
            if (!result.ok)
                settingsSubmittedHash_ = 0;
            settingsError_ = result.ok ? juce::String() : ui::ja("保存できませんでした");
        }
    };
    controller_.load(safeLoad_ ? MixerController::LoadMode::Safe : MixerController::LoadMode::Load);
    applySlots();
    for (auto& monitor : params().monitorOn)
        monitor.store(false);
    tape_.start(juce::File(recordingFolder()), lastTapeFolder_);
    startTimerHz(10);
    startScan(false);
}

MacMixerModel::~MacMixerModel()
{
    stopTimer();
    stopScan();
    closeDevice();
    closePluginWindows();
    tape_.shutDown();
    controller_.saveNow();
    controller_.flushSaves();
    controller_.marker().markCleanExit();
}

void MacMixerModel::timerCallback()
{
    const auto now = juce::Time::getMillisecondCounterHiRes() * 0.001;
    if (!scanning_.load() && retryMovedAfterScan_.exchange(false))
        controller_.retryMovedSlots();
    controller_.pump(now);
    if (bgmStartAfterBreak_ && !params().onBreak.load()) {
        bgmStartAfterBreak_ = false;
        if (params().bgmAuto.load() && params().okeMute.load()
            && params().bgmTransport.load() == BgmPlayer::Stopped)
            setBgmTransport(BgmPlayer::Playing);
    }
    padBank_.collect(now);
    updateObsConnection(now);
    if (now >= pcRefreshAt_) {
        pcRefreshAt_ = now + 0.5;
        refreshPcAudio();
    }
    if (tape_.recordingStarted()) {
        const auto folder = tape_.tapeFile().getParentDirectory();
        if (folder != juce::File() && folder != lastTapeFolder_) {
            lastTapeFolder_ = folder;
            saveSettings();
        }
    }
}

void MacMixerModel::restoreDevice()
{
    if (savedDevice_.isNotEmpty() && drivers().contains(savedDevice_))
        selectDriver(savedDevice_);
}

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
    if (name != savedDevice_) {
        requestedRate_ = 0.0;
        stereoVoice_.store(false);
    }

    pendingDevice_ = name;
    error_.clear();
    const auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (status == AVAuthorizationStatusAuthorized) {
        openDevice(name, name == savedDevice_ ? -1 : 0);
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
                        model->openDevice(model->pendingDevice_, model->pendingDevice_ == model->savedDevice_ ? -1 : 0);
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
    const auto outputs = replacement->getOutputChannelNames();
    const bool restoring = requestedName == savedDevice_;
    if (channel < 0)
        channel = std::max(0, inputs.indexOf(savedInput_));
    if (!juce::isPositiveAndBelow(channel, inputs.size()) || outputs.size() < 2) {
        error_ = ui::ja("マイク入力とステレオ出力がある機材を選んでください");
        return;
    }

    juce::BigInteger in, out;
    in.setRange(0, inputs.size(), true);
    out.setRange(0, outputs.size(), true);
    constexpr int monitoringBufferSize = 128;
    const bool supportsMonitoringBuffer = replacement->getAvailableBufferSizes().contains(monitoringBufferSize);
    if (requestedRate_ != 0.0 && !replacement->getAvailableSampleRates().contains(requestedRate_))
        requestedRate_ = 0.0;
    error_ = replacement->open(in, out, requestedRate_, supportsMonitoringBuffer ? monitoringBufferSize : 0);
    if (error_.isNotEmpty() && supportsMonitoringBuffer)
        error_ = replacement->open(in, out, requestedRate_, 0);
    if (error_.isNotEmpty())
        return;

    device_ = std::move(replacement);
    deviceName_ = requestedName;
    inputNames_ = inputs;
    if (inputs.size() < 2)
        controller_.setVoiceSplit(false);
    if (channel + 1 >= inputs.size())
        stereoVoice_.store(false);
    inputChannel_.store(channel);
    const int chosenRight = restoring ? inputs.indexOf(savedRight_) : -1;
    rightChannel_.store(chosenRight >= 0 ? chosenRight : std::min(1, inputs.size() - 1));
    if (!restoring)
        savedExtra_.clear();
    applyExtraOutput();
    device_->start(this);
    if (!device_->isPlaying()) {
        error_ = device_->getLastError();
        closeDevice();
        return;
    }
    savedDevice_ = requestedName;
    savedInput_ = inputs[channel];
    savedRight_ = inputs[rightChannel_.load()];
    saveSettings();
}

void MacMixerModel::closeDevice()
{
    pendingDevice_.clear();
    if (device_ != nullptr)
        device_->close();
    device_.reset();
    deviceName_.clear();
    inputNames_.clear();
    extraChannel_.store(-1);
    params().extraActive.store(false);
}

ui::SettingsChoice MacMixerModel::voiceInputs(int strip)
{
    ui::SettingsChoice choice{inputNames_, strip == 0 ? inputChannel_.load() : rightChannel_.load()};
    if (strip == 0 && !voiceSplit()) {
        for (int i = 0; i + 1 < inputNames_.size(); ++i)
            choice.items.add(inputNames_[i] + " / " + inputNames_[i + 1]);
        if (stereoVoice_.load() && choice.selected + 1 < inputNames_.size())
            choice.selected += inputNames_.size();
    }
    return choice;
}

void MacMixerModel::selectVoiceInput(int strip, int index)
{
    const int channels = inputNames_.size();
    if (strip == 0) {
        const bool stereo = index >= channels;
        const int first = stereo ? index - channels : index;
        if ((!stereo || !voiceSplit()) && juce::isPositiveAndBelow(first + (stereo ? 1 : 0), channels) && first >= 0) {
            if (first != inputChannel_.load() || stereo != stereoVoice_.load()) {
                stereoVoice_.store(stereo);
                openDevice(deviceName_, first);
            }
        }
    } else if (juce::isPositiveAndBelow(index, channels)) {
        rightChannel_.store(index);
        savedRight_ = inputNames_[index];
        saveSettings();
    }
}

bool MacMixerModel::voiceHasTwoInputs() { return inputNames_.size() >= 2; }
bool MacMixerModel::voiceSplit() { return params().voiceSplit.load(); }
void MacMixerModel::setVoiceSplit(bool split)
{
    if (!split)
        for (const auto& slot : controller_.slots(Column::VoiceRight))
            pluginWindows_.erase(slot);
    controller_.setVoiceSplit(split && voiceHasTwoInputs());
}

ui::SettingsChoice MacMixerModel::sampleRates()
{
    ui::SettingsChoice result;
    if (device_ != nullptr) {
        const auto rates = device_->getAvailableSampleRates();
        for (double rate : rates)
            result.items.add(ui::formatSampleRate(rate));
        result.selected = rates.indexOf(device_->getCurrentSampleRate());
    }
    return result;
}

void MacMixerModel::selectSampleRate(int index)
{
    if (device_ == nullptr)
        return;
    const auto rates = device_->getAvailableSampleRates();
    if (!juce::isPositiveAndBelow(index, rates.size()) || rates[index] == rate_)
        return;
    const auto device = deviceName_;
    const int channel = inputChannel_.load();
    const auto previous = requestedRate_;
    requestedRate_ = rates[index];
    openDevice(device, channel);
    if (!running_.load()) {
        const auto problem = error_;
        requestedRate_ = previous;
        openDevice(device, channel);
        error_ = problem;
    }
}

bool MacMixerModel::canSelectExtraOutput()
{
    return device_ != nullptr && device_->getActiveOutputChannels().countNumberOfSetBits() >= 4;
}

ui::SettingsChoice MacMixerModel::extraOutputs()
{
    ui::SettingsChoice result{{ui::ja("なし")}, 0};
    extraMenuChannels_.clear();
    if (device_ != nullptr) {
        const auto outputs = device_->getOutputChannelNames();
        for (int i = 2; i + 1 < outputs.size(); i += 2) {
            if (extraChannel_.load() == i)
                result.selected = result.items.size();
            result.items.add(outputs[i] + " / " + outputs[i + 1]);
            extraMenuChannels_.push_back(i);
        }
    }
    return result;
}

void MacMixerModel::selectExtraOutput(int index)
{
    if (index == 0)
        savedExtra_.clear();
    else if (device_ != nullptr && juce::isPositiveAndBelow(index - 1, static_cast<int>(extraMenuChannels_.size()))) {
        const auto outputs = device_->getOutputChannelNames();
        const int channel = extraMenuChannels_[static_cast<size_t>(index - 1)];
        if (channel + 1 >= outputs.size())
            return;
        savedExtra_ = outputs[channel] + " / " + outputs[channel + 1];
    } else {
        return;
    }
    applyExtraOutput();
    saveSettings();
}

void MacMixerModel::applyExtraOutput()
{
    int pair = -1;
    if (device_ != nullptr && savedExtra_.isNotEmpty()) {
        const auto outputs = device_->getOutputChannelNames();
        for (int i = 2; i + 1 < outputs.size(); i += 2)
            if (outputs[i] + " / " + outputs[i + 1] == savedExtra_) {
                pair = i;
                break;
            }
    }
    extraChannel_.store(pair);
    params().extraActive.store(pair >= 0);
}

ui::MixerModel::ExtraSend MacMixerModel::extraSend() { return params().extraVoiceOnly.load() ? ExtraSend::Voice : ExtraSend::Master; }
void MacMixerModel::setExtraSend(ExtraSend send)
{
    params().extraVoiceOnly.store(send == ExtraSend::Voice);
    saveSettings();
}
juce::String MacMixerModel::extraOutputName() { return savedExtra_; }
juce::String MacMixerModel::extraOutputProblem()
{
    return savedExtra_.isNotEmpty() && extraChannel_.load() < 0 ? ui::ja("出力が見つかりません") : juce::String();
}

ui::SettingsChoice MacMixerModel::headphoneOutputs()
{
    if (deviceName_.isEmpty() || !params().phonesHeard.load())
        return {{ui::ja("なし")}, 0};
    return {{deviceName_}, 0};
}

ui::SettingsChoice MacMixerModel::headphoneMenu()
{
    headphoneMenuItems_ = drivers();
    headphoneMenuItems_.insert(0, ui::ja("なし"));
    return {headphoneMenuItems_, deviceName_.isEmpty() || !params().phonesHeard.load() ? 0 : headphoneMenuItems_.indexOf(deviceName_)};
}

void MacMixerModel::selectHeadphoneOutput(int index)
{
    if (!juce::isPositiveAndBelow(index, headphoneMenuItems_.size()) && index != 0)
        return;
    params().phonesHeard.store(index != 0);
    if (index != 0)
        selectDriver(headphoneMenuItems_[index]);
    saveSettings();
}

ui::MeterPeaks MacMixerModel::readMeters()
{
    return ui::collectMeterPeaks(engine());
}

ui::TopInfo MacMixerModel::topInfo()
{
    ui::TopInfo info;
    info.driver = deviceName_;
    info.obsConnected = obsConnected_ && running_.load();
    if (device_ != nullptr && running_.load()) {
        info.format = ui::formatSampleRate(device_->getCurrentSampleRate()) + ui::ja("・")
            + juce::String(device_->getCurrentBufferSizeSamples()) + ui::ja(" サンプル");
        bool bufferLimited = false;
        const double videoLag = obsVideoLag(bufferLimited);
        if (videoLag >= 5.0) {
            const auto lag = juce::String(juce::roundToInt(videoLag));
            info.notice = bufferLimited
                ? ui::ja("OBS の音声バッファの設定で、配信の音が映像より ") + lag + ui::ja(" ms 遅れます")
                : ui::ja("配信の音が映像より ") + lag + ui::ja(" ms 遅れます。VST の遅れを減らしてください");
        } else if (!info.obsConnected && !params().monitorOn[MasterOut].load()) {
            info.notice = ui::ja("モニター欄で配信の音をオンにしてください");
        }
    } else if (requestingPermission_) {
        info.notice = ui::ja("マイクの使用を許可してください");
    } else {
        info.notice = ui::ja("音声デバイスを選んでください");
    }
    if (info.notice.isEmpty() && scanProgress().running)
        info.notice = ui::ja("VST を調べています");
    if (safeLoad_ && info.notice.isEmpty())
        info.notice = ui::ja("VST を読み込まずに開きました");
    info.problem = error_.isNotEmpty() ? error_ : settingsError_;
    if (info.problem.isEmpty() && controller_.saveFailing())
        info.problem = ui::ja("保存できませんでした");
    if (info.problem.isEmpty() && device_ != nullptr && !running_.load())
        info.problem = ui::ja("音声デバイスが停止しました");
    if (info.problem.isEmpty() && obsMappingResult_) {
        if (*obsMappingResult_ == MacObsMapping::Result::InUse)
            info.problem = ui::ja("別の Unleashing Cross が OBS に音を送っています");
        else if (*obsMappingResult_ == MacObsMapping::Result::Unavailable)
            info.problem = ui::ja("OBS の共有メモリを開けません");
        else if (running_.load() && rate_ > kMaxSampleRate)
            info.problem = ui::ja("OBS へ送るには 192 kHz 以下のサンプルレートを選んでください");
    }
    return info;
}

void MacMixerModel::updateObsConnection(double now)
{
    if (const auto* shared = obsMapping_.audio()) {
        const auto beat = shared->header.readerBeat.load(std::memory_order_relaxed);
        if (beat != obsReaderBeat_) {
            obsReaderBeat_ = beat;
            obsReaderSeenAt_ = now;
        }
        obsConnected_ = running_.load() && rate_ <= kMaxSampleRate
            && obsReaderSeenAt_ >= 0.0 && now - obsReaderSeenAt_ < 1.0;
    }
}

double MacMixerModel::obsVideoLag(bool& bufferLimited)
{
    bufferLimited = false;
    const auto* shared = obsMapping_.audio();
    if (shared == nullptr || !obsConnected_ || !running_.load())
        return 0.0;
    const auto latency = engine().latencyInfo();
    const auto cap = shared->header.readerXCapMicros.load(std::memory_order_relaxed) * 0.001;
    const auto overBuffer = std::max(0.0, latency.xMs - cap);
    bufferLimited = overBuffer >= 5.0 && latency.xOverCapMs < 5.0;
    return std::max(0.0, latency.xOverCapMs) + overBuffer;
}

std::vector<ui::DetailLine> MacMixerModel::details()
{
    std::vector<ui::DetailLine> result;
    if (device_ != nullptr) {
        result = {{ui::ja("サンプルレート"), ui::formatSampleRate(device_->getCurrentSampleRate())},
                  {ui::ja("バッファ"), juce::String(device_->getCurrentBufferSizeSamples())},
                  {ui::ja("音切れ：間に合わなかった"), juce::String(device_->getXRunCount())}};
    }
    if (const auto* shared = obsMapping_.audio()) {
        result.push_back({"OBS", obsConnected_ && running_.load() ? ui::ja("接続中") : ui::ja("未接続")});
        const auto overruns = shared->header.readerOverruns.load(std::memory_order_relaxed) - obsOverrunsAtOpen_;
        result.push_back({ui::ja("音切れ：OBS"), juce::String(overruns) + ui::ja(" 回")});
        const auto sync = engine().latencyInfo().xMs;
        result.push_back({ui::ja("映像と揃えるために引く時間"), juce::String(sync, 1) + " ms"});
        bool bufferLimited = false;
        if (const auto lag = obsVideoLag(bufferLimited); lag >= 1.0)
            result.push_back({ui::ja("映像より遅れる分"), juce::String(lag, 1) + " ms"});
    }
    return result;
}

juce::var MacMixerModel::audioReport()
{
    auto report = std::make_unique<juce::DynamicObject>();
    report->setProperty("timeMs", juce::Time::getMillisecondCounterHiRes());
    report->setProperty("device", deviceName_);
    report->setProperty("input", inputNames_[inputChannel_.load()]);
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
    report->setProperty("pcCapture", pcAudio_.ready());
    report->setProperty("pcPeak", diagnosticPc_.readAndReset());
    report->setProperty("appTrackPeak", diagnosticApp_.readAndReset());
    report->setProperty("pcProblem", okeStatus());
    report->setProperty("obsConnected", obsConnected_ && running_.load());
    report->setProperty("obsSyncMs", engine().latencyInfo().xMs);
    if (const auto* shared = obsMapping_.audio()) {
        report->setProperty("obsFrames", static_cast<juce::int64>(shared->header.writeFrame.load()));
        report->setProperty("obsGeneration", static_cast<juce::int64>(shared->header.generation.load()));
        report->setProperty("obsOverruns", static_cast<juce::int64>(shared->header.readerOverruns.load() - obsOverrunsAtOpen_));
    }
    report->setProperty("problem", topInfo().problem);
    return juce::var(report.release());
}

void MacMixerModel::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    prepareAudio(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(),
                 device->getInputLatencyInSamples(), device->getOutputLatencyInSamples());
}

void MacMixerModel::prepareAudio(double sampleRate, int block, int inputLatency, int outputLatency)
{
    pcAudio_.configure({});
    controller_.setAudioRunning(false);
    if (rate_ != sampleRate || block_ != block)
        controller_.reconfigure(sampleRate, block);
    rate_ = sampleRate;
    block_ = block;
    bgmReader_.setOutputRate(rate_);
    padBank_.setRate(rate_);
    tape_.setDeviceRate(rate_);
    applySlots();
    monitor_.prepare({sampleRate, block, inputLatency, outputLatency, 1.0e9},
                     sampleRate <= kMaxSampleRate ? obsMapping_.audio() : nullptr);
    controller_.applyBeforeStart();
    controller_.setAudioRunning(true);
    liveSerials_.fill(-1);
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
    pcAudio_.configure({});
    controller_.setAudioRunning(false);
    tape_.setDeviceRate(0.0);
    for (auto& monitor : params().monitorOn)
        monitor.store(false);
}

void MacMixerModel::audioDeviceError(const juce::String&)
{
    errors_.fetch_add(1, std::memory_order_relaxed);
}

void MacMixerModel::audioDeviceIOCallbackWithContext(const float* const* inputs, int nIn, float* const* outputs,
                                                     int nOut, int frames, const juce::AudioIODeviceCallbackContext& context)
{
    const double callbackSeconds = static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) * 1.0e-9;
    const auto inputAt = [&](int channel) -> const float* {
        return juce::isPositiveAndBelow(channel, nIn) ? inputs[channel] : nullptr;
    };
    const int micChannel = inputChannel_.load();
    const auto* input = inputAt(micChannel);
    const auto* stereoRight = stereoVoice_.load() ? inputAt(micChannel + 1) : nullptr;
    const auto* splitRight = inputAt(rightChannel_.load());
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

    const double seconds = hostTime != 0 ? static_cast<double>(hostTime) * 1.0e-9 : callbackSeconds;
    // JUCE supplies the DAC time in duplex mode. The OBS sender subtracts the input and DSP delays from the callback time.
    const double obsSeconds = hostTime != 0
        ? seconds - engine().outputLatencyNow() * nanosecondsPerFrame_ * 1.0e-9
        : callbackSeconds;
    auto* left = nOut > 0 ? outputs[0] : nullptr;
    auto* right = nOut > 1 ? outputs[1] : nullptr;
    if (monitor_.validFrames(frames)) {
        pcAudio_.render(engine(), frames, seconds);
        diagnosticPc_.update(engine().okeInputBuffer()[0], frames);
        diagnosticPc_.update(engine().okeInputBuffer()[1], frames);
        engine().setSplitRightInput(splitRight != nullptr ? splitRight : input);
        for (int i = 0; i < kMaxSends; ++i) {
            const auto index = static_cast<size_t>(i);
            const int serial = engine().slotSourceNow(i);
            if (liveSerials_[index] != serial) {
                liveSerials_[index] = serial;
                liveRoutes_[index] = inputRoutes_[index].load();
            }
            const auto feed = MixerEngine::slotFeed(engine().slotKindNow(i), params().slotKind[index].load());
            if (feed == MixerEngine::SlotFeed::App) {
                diagnosticApp_.update(engine().slotInputBuffer(i)[0], frames);
                diagnosticApp_.update(engine().slotInputBuffer(i)[1], frames);
            }
            if (feed != MixerEngine::SlotFeed::Input)
                continue;
            const auto route = liveRoutes_[index];
            auto* const* buffer = engine().slotInputBuffer(i);
            for (int side = 0; side < 2; ++side) {
                if (const auto* source = inputAt(route.channelForSide(side)))
                    std::copy_n(source, frames, buffer[side]);
                else
                    std::fill_n(buffer[side], frames, 0.0f);
            }
        }
    }
    const bool processed = monitor_.process(input, stereoRight != nullptr ? stereoRight : input, left, right, frames, obsSeconds, true);
    if (processed) {
        if (!params().phonesHeard.load(std::memory_order_relaxed)) {
            std::fill_n(left, frames, 0.0f);
            std::fill_n(right, frames, 0.0f);
        }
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
    const int extra = extraChannel_.load();
    if (processed && engine().extraThisBlock() && extra >= 2 && extra + 1 < nOut
        && outputs[extra] != nullptr && outputs[extra + 1] != nullptr) {
        std::copy_n(engine().extraOutput()[0], frames, outputs[extra]);
        std::copy_n(engine().extraOutput()[1], frames, outputs[extra + 1]);
    }
    callbacks_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace unleashing
