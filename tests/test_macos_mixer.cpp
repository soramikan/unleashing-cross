#include "../src/app/macos/MacMixerModel.h"
#include "../src/app/ui/DemoModel.h"
#include "../src/app/ui/MainComponent.h"

#include <cstdio>
#include <sys/stat.h>

namespace unleashing {

struct MacMixerTest {
    static constexpr double rate = 48000.0;
    static constexpr int block = 128;

    explicit MacMixerTest(MacMixerModel& model, int inputLatency = 0, int outputLatency = 0) : model(model)
    {
        model.inputNames_ = {"One", "Two", "Three", "Four"};
        model.deviceName_ = "Test CoreAudio";
        model.prepareAudio(rate, block, inputLatency, outputLatency);
    }

    void tick(float mic = 0.0f, float other = 0.0f)
    {
        for (int i = 0; i < block; ++i) {
            const auto angle = (frame + i) * (6.283185307179586 / 48.0);
            inputs[0][i] = mic * static_cast<float>(std::sin(angle));
            inputs[2][i] = other * static_cast<float>(std::sin(angle));
        }
        const float* in[] = {inputs[0].data(), inputs[1].data(), inputs[2].data(), inputs[3].data()};
        float* out[] = {outputs[0].data(), outputs[1].data(), outputs[2].data(), outputs[3].data()};
        const auto time = static_cast<juce::uint64>(1e9 * (1.0 + frame / rate));
        model.audioDeviceIOCallbackWithContext(in, 4, out, 4, block, {&time});
        frame += block;
    }

    float settled(float mic = 0.0f, float other = 0.0f, int channel = 0)
    {
        for (int i = 0; i < 100; ++i)
            tick(mic, other);
        return peak(channel);
    }

    float peak(int channel) const
    {
        float result = 0;
        for (float sample : outputs[static_cast<size_t>(channel)])
            result = std::max(result, std::abs(sample));
        return result;
    }

    void runFor(double seconds, float mic = 0.1f)
    {
        for (int i = 0; i * block < seconds * rate; ++i) {
            tick(mic);
            if (i % 10 == 0) {
                model.timerCallback();
                juce::MessageManager::getInstance()->runDispatchLoopUntil(3);
            }
        }
    }

    void extra(bool enabled)
    {
        model.extraChannel_.store(enabled ? 2 : -1);
        model.params().extraActive.store(enabled);
    }

    bool padReady() const { return model.padBank_.idle(); }
    bool songReady() const { return model.bgmReader_.songStatus(0) == BgmReader::Status::Ready; }
    bool recording() const { return model.tape_.recordingStarted(); }
    static SaveWriter& saveWriter(MacMixerModel& model) { return model.controller_.saveWriter(); }
    void setRecordingFreeSpace(std::function<juce::int64(const juce::File&)> bytes)
    {
        model.tape_.freeBytesForTest = std::move(bytes);
    }
    juce::AudioPluginInstance* voiceEffect() const
    {
        const auto& slots = model.controller_.slots(Column::Voice);
        return slots.empty() ? nullptr : slots.front()->instance();
    }

    void setSendChain(int slot, AudioChain* chain) { model.engine().setChainBeforeStart(sendColumn(slot), chain); }
    void updateUi() { model.timerCallback(); }

    void stop()
    {
        model.audioDeviceStopped();
        model.stopScan();
    }

    MacMixerModel& model;
    std::array<std::array<float, block>, 4> inputs{}, outputs{};
    int64_t frame = 0;
};

} // namespace unleashing

namespace {

template<typename Predicate>
bool waitFor(Predicate ready, int timeoutMs = 4000)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    while (!ready() && juce::Time::getMillisecondCounterHiRes() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(15);
    return ready();
}

void click(juce::Component& c)
{
    const auto at = c.getLocalBounds().getCentre().toFloat();
    const auto now = juce::Time::getCurrentTime();
    const juce::MouseEvent e(juce::Desktop::getInstance().getMainMouseSource(), at, {}, 1.0f, 0.0f,
                             0.0f, 0.0f, 0.0f, &c, &c, now, at, now, 1, false);
    c.mouseDown(e);
    c.mouseUp(e);
}

bool decodeAac(const juce::File& tone, const juce::File& encoded, const juce::String& container)
{
    juce::ChildProcess encode;
    if (!encode.start({"/usr/bin/afconvert", tone.getFullPathName(), encoded.getFullPathName(),
                       "-f", container, "-d", "aac"}, 0) ||
        !encode.waitForProcessToFinish(5000) || encode.getExitCode() != 0)
        return false;
    juce::AudioFormatManager formats;
    unleashing::BgmReader::registerFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(encoded));
    juce::AudioBuffer<float> pcm(1, 4096);
    return reader != nullptr && reader->sampleRate == 48000.0 &&
        reader->read(&pcm, 0, 4096, 0, true, false) && pcm.getMagnitude(0, 4096) > 0.04f;
}

class Passthrough final : public unleashing::AudioChain {
public:
    void process(float* const*, int) override {}
    int latencySamples() const override { return 0; }
    bool hasActiveProcessing() const override { return true; }
};

bool writeTone(const juce::File& file)
{
    const int frames = 48000;
    juce::AudioBuffer<float> tone(1, frames);
    for (int i = 0; i < frames; ++i)
        tone.setSample(0, i, 0.1f * static_cast<float>(std::sin(i * (6.283185307179586 / 48.0))));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> output = file.createOutputStream();
    auto writer = wav.createWriterFor(output, juce::AudioFormatWriterOptions{}
        .withSampleRate(48000.0).withNumChannels(1).withBitsPerSample(24));
    return writer != nullptr && writer->writeFromAudioSampleBuffer(tone, 0, frames);
}

void testHostedEffect(const juce::File& app, const juce::File& folder,
                      const juce::String& format, const juce::String& identifier,
                      const std::function<void(bool, const juce::String&)>& check)
{
    using namespace unleashing;
    const auto verify = [&](bool result, const char* behavior) { check(result, format + " " + behavior); };
    if (folder.createDirectory().failed()) {
        verify(false, "test directory created");
        return;
    }
    const auto scan = PluginCatalog::scanInChildProcess(MacMixerModel::pluginScannerExecutable(app),
                                                        identifier, PluginCatalog::kDefaultTimeoutMs);
    verify(scan.failure.isEmpty() && scan.plugins.size() == 1 && scan.plugins.front().pluginFormatName == format,
           "signed scanner helper");
    if (scan.plugins.size() != 1)
        return;
    const auto description = scan.plugins.front();
    float processed = 0.0f;
    {
        auto model = std::make_shared<MacMixerModel>(folder);
        if (format == "VST")
            model->addVstFolder(juce::File(identifier).getParentDirectory());
        const bool scanned = waitFor([&] { return !model->scanProgress().running; }, 20000);
        const auto catalog = model->plugins();
        const auto found = std::find_if(catalog.begin(), catalog.end(), [&](const auto& candidate) {
            return candidate.pluginFormatName == format && candidate.fileOrIdentifier == description.fileOrIdentifier;
        });
        verify(scanned && found != catalog.end(), "listed by the mixer");
        if (found == catalog.end())
            return;

        MacMixerTest audio(*model);
        model->params().monitorOn[MasterOut].store(true);
        const float dry = audio.settled(0.1f);
        model->addPlugin(Column::Voice, *found);
        auto* effect = audio.voiceEffect();
        verify(effect != nullptr, "loaded into the microphone chain");
        if (effect == nullptr)
            return;
        if (format == "VST") {
            constexpr char config[] = "gain=0.5";
            auto* vst = effect->getVSTClient();
            verify(vst != nullptr && vst->setChunkData({reinterpret_cast<const std::byte*>(config), sizeof config}, false),
                   "loaded gain setting");
        } else {
            const auto& parameters = effect->getParameters();
            const auto cutoff = std::find_if(parameters.begin(), parameters.end(), [](auto* parameter) {
                return parameter->getName(128).containsIgnoreCase("cutoff");
            });
            verify(cutoff != parameters.end(), "exposes filter cutoff");
            if (cutoff != parameters.end())
                (*cutoff)->setValueNotifyingHost(0.0f);
        }
        audio.runFor(0.25);
        processed = audio.settled(0.1f);
        verify(dry > 0.04f && processed > 0.0f &&
                   (format == "VST" ? std::abs(processed / dry - 0.5f) < 0.01f : processed < dry * 0.25f),
               "changes the monitored signal");
        model->toggleSlot(Column::Voice, 0);
        verify(std::abs(audio.settled(0.1f) - dry) < 0.0005f, "bypass restores dry signal");
        model->toggleSlot(Column::Voice, 0);
        const auto backup = folder.getChildFile("effect.unleashing");
        verify(model->saveAs("Effect") && model->backupSettings(backup) && model->installBackup(backup, "Imported")
                   && model->switchSave("Imported") && audio.voiceEffect() != nullptr, "backup restores the installed effect");
        audio.stop();
    }
    {
        auto model = std::make_shared<MacMixerModel>(folder);
        MacMixerTest audio(*model);
        model->params().monitorOn[MasterOut].store(true);
        const float reopened = audio.settled(0.1f);
        verify(audio.voiceEffect() != nullptr && processed > 0.0f && std::abs(reopened - processed) < 0.0005f,
               "restored audio matches the saved setting after restart");
        audio.stop();
    }
    if (format == "VST") {
        const auto data = folder.getChildFile("moved-effect");
        const juce::File source(identifier);
        const auto oldDir = folder.getChildFile("old-location");
        const auto newDir = folder.getChildFile("new-location");
        const auto oldPath = oldDir.getChildFile(source.getFileName());
        const auto newPath = newDir.getChildFile(source.getFileName());
        const bool copied = oldDir.createDirectory().wasOk() && newDir.createDirectory().wasOk()
            && source.copyDirectoryTo(oldPath);
        verify(copied, "fixture copied to the old scan location");
        if (!copied)
            return;
        {
            auto model = std::make_shared<MacMixerModel>(data);
            auto oldDescription = description;
            oldDescription.fileOrIdentifier = oldPath.getFullPathName();
            model->addPlugin(Column::Voice, oldDescription);
            verify(model->slots(Column::Voice).size() == 1
                   && model->slots(Column::Voice).front().state == ui::SlotView::State::Normal,
                   "session saved with the original VST2 path");
        }
        const bool moved = oldPath.moveFileTo(newPath);
        verify(moved, "fixture moved to a different scan location");
        if (!moved)
            return;
        auto model = std::make_shared<MacMixerModel>(data);
        const auto initial = model->slots(Column::Voice);
        verify(initial.size() == 1 && initial.front().state == ui::SlotView::State::Failed,
               "session initially reports the missing VST2");
        model->addVstFolder(newDir);
        verify(waitFor([&] {
            const auto slots = model->slots(Column::Voice);
            return slots.size() == 1 && slots.front().state == ui::SlotView::State::Normal;
        }, 15000), "scan reconnects the moved VST2 without reopening the session");
    }
}

} // namespace

int main(int argc, char** argv)
{
    using namespace unleashing;
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool pass, const juce::String& name) {
        std::printf("%s  %s\n", pass ? "ok  " : "FAIL", name.toRawUTF8());
        ++checks;
        failures += pass ? 0 : 1;
    };

    const juce::ScopedJuceInitialiser_GUI gui;
    if (argc == 4 && std::string_view(argv[1]) == "--scan-one")
        return PluginHost().runScanChild(juce::String::fromUTF8(argv[2]), juce::File(juce::String::fromUTF8(argv[3])));

    const juce::TemporaryFile temp(".unleashing");
    const auto folder = temp.getFile();
    if (folder.createDirectory().failed())
        return 1;
    const auto tone = folder.getChildFile("tone.wav");
    check(writeTone(tone), "WAV fixture");
    check(decodeAac(tone, folder.getChildFile("tone.m4a"), "m4af"), "CoreAudio decodes AAC-LC in M4A");
    check(decodeAac(tone, folder.getChildFile("tone.aac"), "adts"), "CoreAudio decodes ADTS AAC-LC");

    check(MacMixerModel::sendToObs({}) && !MacMixerModel::sendToObs({"--data", "/tmp/test"})
          && MacMixerModel::sendToObs({"--data", "/tmp/test", "--obs"}),
          "diagnostic instances require explicit OBS opt-in");

    {
        const auto ipc = folder.getChildFile("obs-ipc");
        const auto config = folder.getChildFile("obs-mixer");
        const char* previous = std::getenv("UNLEASHING_OBS_IPC_DIR");
        const std::optional<std::string> savedIpc = previous != nullptr
            ? std::optional<std::string>(previous) : std::nullopt;
        const bool isolated = ipc.createDirectory().wasOk()
            && chmod(ipc.getFullPathName().toRawUTF8(), 0700) == 0
            && setenv("UNLEASHING_OBS_IPC_DIR", ipc.getFullPathName().toRawUTF8(), 1) == 0;
        check(isolated, "isolated OBS mapping directory");
        if (isolated) {
            MacObsMapping reader;
            check(!reader.openReader(), "OBS can start before the mixer creates shared memory");
            {
                auto diagnostic = std::make_shared<MacMixerModel>(config, MacMixerModel::sendToObs({"--data", config.getFullPathName()}));
                check(!reader.openReader(), "diagnostic instance leaves the OBS mapping unused");
            }
            uint64_t previousFrame = 0, previousGeneration = 0;
            {
                auto model = std::make_shared<MacMixerModel>(config, true);
                MacMixerTest audio(*model, 480, 240);
                MacObsMapping otherWriter;
                check(otherWriter.openWriter() == MacObsMapping::Result::InUse, "a second mixer cannot write to OBS");
                const bool readerOpened = reader.openReader();
                check(readerOpened, "mixer exposes the OBS mapping");
                if (readerOpened) {
                    const auto* shared = reader.audio();
                    check((shared->header.anchorSeq.load() & 1u) != 0, "no OBS anchor until the first device block");
                    check(audio.settled(0.1f) == 0.0f, "OBS does not require headphone monitoring");
                    previousFrame = shared->header.writeFrame.load();
                    previousGeneration = shared->header.generation.load();
                    const auto anchor = shared->header.anchorQpc.load();
                    check((shared->header.anchorSeq.load() & 1u) == 0 && anchor > 995000000 && anchor < 997000000,
                          "OBS anchor uses callback time with CoreAudio output lead removed");
                    const auto peak = [&](uint64_t start, uint64_t end) {
                        float value = 0.0f;
                        for (auto frame = start; frame < end; ++frame)
                            value = std::max(value, std::abs(shared->samples[0][frame % shared->header.ringFrames.load()]));
                        return value;
                    };
                    const auto level = peak(previousFrame - 1024, previousFrame);
                    check(level > 0.04f, "master audio reaches OBS PCM");
                    model->params().monitorOn[MasterOut].store(true);
                    model->selectHeadphoneOutput(0);
                    model->recorderRecord();
                    const bool recording = waitFor([&] { return audio.recording(); });
                    audio.runFor(0.12);
                    model->recorderStop();
                    const auto end = shared->header.writeFrame.load();
                    check(model->phonesNone() && audio.peak(0) == 0.0f && end > previousFrame
                          && peak(end - 1024, end) > 0.04f,
                          "headphones off silences playback and OBS keeps receiving microphone audio");
                    check(recording && waitFor([&] {
                        return model->recorder().state == ui::RecorderView::Stopped && model->recorder().length > 0.0;
                    }), "headphones off keeps the master recorder running");
                    model->params().masterMute.store(true);
                    audio.settled(0.1f);
                    previousFrame = shared->header.writeFrame.load();
                    check(peak(previousFrame - 1024, previousFrame) == 0.0f, "master mute silences OBS PCM");
                    check(!model->topInfo().obsConnected, "no OBS connection before a reader heartbeat");
                    reader.audio()->header.readerBeat.fetch_add(1);
                    audio.updateUi();
                    check(model->topInfo().obsConnected, "OBS connection follows reader heartbeat");
                    check(static_cast<double>(model->audioReport().getProperty("obsSyncMs", 0.0)) >= 10.0,
                          "OBS sync includes CoreAudio input latency");
                }
                audio.stop();
            }
            if (reader.audio() != nullptr) {
                auto model = std::make_shared<MacMixerModel>(config, true);
                MacMixerTest audio(*model);
                audio.settled(0.1f);
                const auto& header = reader.audio()->header;
                check(header.generation.load() == previousGeneration + 1 && header.writeFrame.load() > previousFrame,
                      "the same OBS reader sees a restarted mixer advance the generation");
                check(!model->topInfo().obsConnected, "a saved heartbeat does not light a restarted mixer's lamp");
                audio.stop();
            }
            if (savedIpc)
                setenv("UNLEASHING_OBS_IPC_DIR", savedIpc->c_str(), 1);
            else
                unsetenv("UNLEASHING_OBS_IPC_DIR");
        }
    }

    {
        using Capture = MacPcAudio;
        const auto first = std::make_shared<Capture::Level>();
        const auto second = std::make_shared<Capture::Level>();
        std::vector<Capture::App> apps{
            {{10, 11}, first, Capture::desktop, true, false},
            {{20}, second, Capture::desktop, false, false}
        };
        const std::vector<uint32_t> self{1, 2};
        const auto plan = [&](bool desktop, bool only) {
            return Capture::plan(48000.0, 128, desktop, only, self, apps).routes;
        };
        check(plan(true, false) == std::vector<Capture::Route>{{{10, 11, 20}, Capture::desktop, {}}},
              "desktop tap admits only identified non-mixer processes");
        const auto withoutPanel = Capture::plan(48000.0, 128, true, false, self, apps);
        apps[0].metering = true;
        const auto withPanel = Capture::plan(48000.0, 128, true, false, self, apps);
        check(withoutPanel != withPanel && withPanel.keeps(withoutPanel.routes.front())
              && !withoutPanel.keeps(withPanel.routes.front()) && withPanel.routes.front() == Capture::Route{{10, 11}, Capture::meterOnly, first},
              "opening the app panel adds a meter without changing the audible graph");
        apps[0].metering = false;
        first->gain.store(0.5f);
        check(plan(true, false) == std::vector<Capture::Route>{
                  {{10, 11}, Capture::desktop, first}, {{20}, Capture::desktop, {}}},
              "custom app gain separates the app from the desktop tap");
        check(plan(true, true) == std::vector<Capture::Route>{{{10, 11}, Capture::desktop, first}},
              "only checked apps enter the PC mix");
        first->gain.store(0.0f);
        check(plan(true, false) == std::vector<Capture::Route>{{{20}, Capture::desktop, {}}},
              "muted app stays excluded from desktop audio");
        apps[0].processes = {21, 22};
        check(plan(true, false) == std::vector<Capture::Route>{{{20}, Capture::desktop, {}}},
              "a restarted app still stays out of the desktop tap");
        apps[0].slot = 3;
        check(plan(true, false) == std::vector<Capture::Route>{
                  {{21, 22}, 3, first}, {{20}, Capture::desktop, {}}},
              "dedicated app track is removed from the desktop mix");
        const auto previouslyLive = Capture::plan(48000.0, 128, true, false, self, apps);
        apps[0].processes = {23};
        const auto afterRestart = Capture::plan(48000.0, 128, true, false, self, apps);
        check(!afterRestart.keeps(previouslyLive.routes.front()) && afterRestart.keeps(previouslyLive.routes.back()),
              "replacing one app allows the unaffected desktop tap to keep playing");
        check(plan(false, true) == std::vector<Capture::Route>{{{23}, 3, first}},
              "desktop capture off leaves dedicated app track running");
        check(Capture::plan(48000.0, 128, true, false, {}, apps).routes.empty(),
              "no taps start if the mixer cannot identify itself");
    }

    {
        struct UnsupportedCaptureModel final : ui::DemoModel {
            UnsupportedCaptureModel() : ui::DemoModel(false) {}
            bool supportsPcAudio() const override { return false; }
        };
        auto model = std::make_unique<UnsupportedCaptureModel>();
        ui::AppStrip strip(*model, 0);
        check(!strip.apps().isEnabled() && !strip.slots().isEnabled() && strip.isEnabled(),
              "unsupported app track keeps its strip and disables audio controls");
    }

    if (MacProcessTap::supported()) {
        const auto originalLanguage = lang::current();
        const std::array expected{
            "PC 音の経路が無効です", "Invalid system audio route", "시스템 오디오 경로가 잘못되었습니다"
        };
        for (size_t i = 0; i < expected.size(); ++i) {
            lang::setCurrent(static_cast<lang::Lang>(i));
            juce::String error;
            check(!MacProcessTap::start({}, 48000.0, 128, error) && error == juce::String::fromUTF8(expected[i]),
                  "system audio error is translated");
        }
        lang::setCurrent(originalLanguage);

        const auto settings = folder.getChildFile("pc-mix");
        const auto key = "mac.bundle.example.player";
        check(settings.createDirectory().wasOk() &&
            settings.getChildFile("session.xml").replaceWithText(
                "<UNLEASHING pcDirect=\"1\" pcEndpoint=\"coreaudio-taps\" pcAppsOnly=\"1\">"
                "<PC_APPS><APP key=\"mac.bundle.example.player\" name=\"Player\"/></PC_APPS>"
                "<PC_APP_VOLUMES><APP key=\"mac.bundle.example.player\" volume=\"0.25\"/></PC_APP_VOLUMES>"
                "</UNLEASHING>"), "PC capture settings fixture");
        {
            auto model = std::make_shared<MacMixerModel>(settings);
            const auto apps = model->pcApps();
            const auto player = std::find_if(apps.begin(), apps.end(), [&](const auto& app) { return app.key == key; });
            check(model->okeDirect() && model->pcAppsOnly() && player != apps.end() && player->on
                      && player->volume->load() == 0.25f, "PC routing and gain restore at start");
            model->addSlot(SlotApp);
            const auto sends = model->sends();
            const auto track = std::find_if(sends.begin(), sends.end(), [](const auto& s) { return s.kind == SlotApp; });
            check(track != sends.end(), "app track can be created");
            if (track != sends.end())
                model->setAppColumnApp(track->index, key, "Player");
            model->setOkeDirect(false);
        }
        {
            auto model = std::make_shared<MacMixerModel>(settings);
            const auto sends = model->sends();
            const auto track = std::find_if(sends.begin(), sends.end(), [](const auto& s) { return s.kind == SlotApp; });
            check(!model->okeDirect() && track != sends.end() && model->appColumn(track->index).key == key,
                  "app-track assignment survives restart independently of desktop capture");
        }
    }

    {
        auto model = std::make_shared<MacMixerModel>(folder);
        MacMixerTest audio(*model);
        ui::MainComponent ui(*model);
        const bool capture = model->supportsPcAudio();
        check(ui.master().eq().isEnabled() == capture && ui.master().limiter().isEnabled()
              && ui.addSendButton().allowApp == capture && ui.master().obsLamp().isEnabled(),
              "desktop EQ and app track reflect capture availability");
        const bool eqOn = model->params().eqOn.load();
        click(ui.master().eq());
        check((model->params().eqOn.load() != eqOn) == capture, "PC EQ toggle reflects capture availability");
        click(ui.master().eq());
        auto& voiceFx = model->params().stripFx[stripFxOfVoice(0)];
        click(ui.voiceStrip(0).reverb().power());
        check(voiceFx.reverbOn.load(), "voice reverb UI toggles DSP");
        click(ui.voiceStrip(0).reverb().power());
        click(ui.voiceStrip(0).limiter().power());
        check(!voiceFx.limiterOn.load(), "voice limiter UI toggles DSP");
        click(ui.voiceStrip(0).limiter().power());
        click(ui.master().limiter());
        check(!model->params().limiterOn.load(), "master limiter UI toggles DSP");
        click(ui.master().limiter());
        ui.showSettings();
        check(dynamic_cast<ui::SettingsPanel*>(ui.overlay()) != nullptr, "settings overlay opens");
        auto& p = model->params();
        check(audio.settled(0.15f) == 0.0f, "CoreAudio callback starts silent");
        check(model->masterLocked(), "master initially locked");
        model->setMasterLocked(false);
        check(!model->masterLocked(), "master unlock");
        p.monitorOn[MasterOut].store(true);
        const auto unity = audio.settled(0.15f);
        p.masterFader.store(0.5f);
        const auto half = audio.settled(0.15f);
        check(unity > 0.04f && std::abs(20.0 * std::log10(half / unity) + 6.0206) < 0.1, "master fader -6.02 dB");
        std::printf("master unity %.6f, half %.6f (%+.3f dB)\n", unity, half, 20.0 * std::log10(half / unity));
        p.masterFader.store(1.0f);
        audio.extra(true);
        const auto extra = audio.settled(0.15f, 0.0f, 2);
        check(extra > unity && std::abs(audio.peak(0) - unity) < 0.001f, "extra stereo bus leaves monitor gain unchanged");
        model->setExtraSend(ui::MixerModel::ExtraSend::Voice);
        check(audio.settled(0.15f, 0.0f, 2) > unity, "voice-only extra bus");
        audio.extra(false);
        check(audio.settled(0.15f, 0.0f, 2) == 0.0f, "inactive extra channels cleared");

        model->addSlot(SlotInput);
        model->addSlot(SlotSend);
        model->addSlot(SlotPad);
        model->addSlot(SlotJukebox);
        model->addSlot(SlotJukebox);
        const auto sends = model->sends();
        check(sends.size() == 4 && sends[0].kind == SlotInput && sends[1].kind == SlotSend
              && sends[2].kind == SlotPad && sends[3].kind == SlotJukebox, "track creation and one BGM limit");
        if (sends.size() != 4)
            return 1;
        model->selectSlotInput(sends[0].index, 3);
        check(audio.settled(0.0f, 0.18f) > 0.05f, "second input enters master");
        model->selectSlotInput(sends[0].index, 0);
        check(audio.settled(0.0f, 0.18f) < 1e-6f, "disconnected input becomes silent");
        const int send = sends[1].index;
        audio.settled(0.15f);
        check(model->readMeters().sendL[static_cast<size_t>(send)] == 0.0f, "empty send is silent");
        Passthrough chain;
        audio.setSendChain(send, &chain);
        audio.settled(0.15f);
        check(model->readMeters().sendL[static_cast<size_t>(send)] > 0.01f, "active send returns microphone signal");
        audio.setSendChain(send, nullptr);
        model->setVoiceSplit(true);
        check(model->voiceSplit(), "split microphone mode");
        model->setVoiceSplit(false);
        model->setMatchLoudness(false);
        model->setPadFile(sends[2].index, 0, tone.getFullPathName());
        check(waitFor([&] { return audio.padReady(); }), "pad WAV loaded asynchronously");
        model->togglePad(sends[2].index, 0);
        check(audio.settled() > 0.01f, "pad reaches master monitor");
        model->togglePad(sends[2].index, 0);
        audio.settled();
        if (MacProcessTap::supported()) {
            model->params().bgmAuto.store(true);
            model->params().okeMute.store(true);
        }
        model->setSong(0, tone.getFullPathName());
        if (MacProcessTap::supported()) {
            check(model->params().bgmTransport.load() == BgmPlayer::Playing,
                  "first song starts when PC audio is already muted and autoplay is enabled");
            model->params().bgmAuto.store(false);
            model->params().okeMute.store(false);
        }
        check(waitFor([&] { return audio.songReady(); }), "BGM WAV decoded");
        model->setBgmTransport(BgmPlayer::Playing);
        audio.runFor(0.2);
        check(audio.peak(0) > 0.01f && model->songView(0).playing, "BGM reaches master monitor");
        model->setBgmTransport(BgmPlayer::Stopped);

        model->recorderRecord();
        check(waitFor([&] { return audio.recording(); }), "recorder starts at device rate");
        audio.runFor(0.3);
        model->recorderStop();
        check(waitFor([&] { return model->recorder().state == ui::RecorderView::Stopped; }), "recorder stops");
        const auto target = folder.getChildFile("export.wav");
        model->recorderSave(target);
        check(waitFor([&] { return model->recorder().saved; }), "WAV save completes");
        juce::WavAudioFormat wav;
        auto recordedStream = target.createInputStream();
        std::unique_ptr<juce::AudioFormatReader> recorded(recordedStream != nullptr
            ? wav.createReaderFor(recordedStream.release(), true) : nullptr);
        juce::AudioBuffer<float> captured(2, 8192);
        const bool decoded = recorded != nullptr && recorded->numChannels == 2 && recorded->sampleRate == 48000.0
            && recorded->lengthInSamples >= 8192 && recorded->read(&captured, 0, 8192, 0, true, true);
        check(decoded && captured.getMagnitude(0, 8192) > 0.04f, "saved file contains stereo master audio");
        if (decoded)
            std::printf("recorded %lld frames at %.0f Hz\n", static_cast<long long>(recorded->lengthInSamples), recorded->sampleRate);

        model->recorderSeek(-5.0);
        model->recorderPlay();
        audio.runFor(0.12, 0.0f);
        check(model->recorder().state == ui::RecorderView::Playing && audio.peak(0) > 0.01f,
              "recorded tape plays through the monitor");
        model->recorderStop();

        const auto oldTape = model->recorder();
        const auto blockedFolder = folder.getChildFile("blocked-recording");
        check(blockedFolder.getChildFile("unleashing-tape.wav").createDirectory().wasOk(),
              "directory occupies new tape filename");
        model->setRecordingFolder(blockedFolder);
        model->recorderRecord();
        check(waitFor([&] {
            const auto tape = model->recorder();
            return tape.state == ui::RecorderView::Stopped && tape.length == oldTape.length && tape.saved;
        }), "failed restart keeps the previous tape and its saved status");
        model->recorderSeek(-5.0);
        model->recorderPlay();
        audio.runFor(0.12, 0.0f);
        check(model->recorder().state == ui::RecorderView::Playing && audio.peak(0) > 0.01f,
              "previous PCM still plays after a failed restart");
        model->recorderStop();

        model->setLanguageChoice(static_cast<int>(lang::Lang::Ko));
        model->setDisplayScale(0.75);
        const int classic = ui::skinIndexOf("classic");
        model->setSkin(ui::skinIndexOf("dark"));
        check(model->saveAs("Test mix"), "named session saved");
        const auto backup = folder.getChildFile("backup.unleashing");
        check(model->backupSettings(backup) && model->readBackup(backup).ok && model->installBackup(backup, "Imported"),
              "backup export/import");
        model->removeSend(sends[0].index);
        check(model->switchSave("Test mix") && model->sends().size() == 4, "named session restores track routing");
        check(model->renameSave("Renamed") && model->saves().current == "Renamed", "named session renamed");
        check(model->deleteSave() && model->saves().current.isEmpty(), "named session deleted");
        check(model->skin() != classic, "selected skin changed");
        const auto sampleSkin = juce::File(__FILE__).getParentDirectory().getParentDirectory()
            .getChildFile(juce::String::fromUTF8("docs/skins/サンプル.unleashing-skin"));
        const auto imported = model->importSkin(sampleSkin, false);
        check(imported.error.isEmpty() && imported.index >= 0, "bundled sample skin imports");
        check(imported.index >= 0 && model->removeSkin(imported.index), "imported skin removes");

        if (const auto pluginPath = juce::SystemStats::getEnvironmentVariable("UNL_TEST_VST3", {}); argc >= 2 && pluginPath.isNotEmpty()) {
            const auto scanner = MacMixerModel::pluginScannerExecutable(juce::File(juce::String::fromUTF8(argv[1])));
            const auto result = PluginCatalog::scanInChildProcess(scanner,
                pluginPath, PluginCatalog::kDefaultTimeoutMs);
            check(!result.plugins.empty(), "embedded arm64 helper scans a VST3");
            if (!result.plugins.empty()) {
                model->addPlugin(Column::Voice, result.plugins.front());
                auto slots = model->slots(Column::Voice);
                check(slots.size() == 1 && slots.front().state == ui::SlotView::State::Normal, "VST3 instantiates in mixer");
                for (int i = 0; i < 150; ++i)
                    audio.tick(0.08f);
                model->toggleSlot(Column::Voice, 0);
                check(model->slots(Column::Voice).front().state == ui::SlotView::State::Off, "VST3 bypass");
                model->toggleSlot(Column::Voice, 0);
            }
        }
        const bool checkVstRestore = juce::SystemStats::getEnvironmentVariable("UNL_TEST_VST3", {}).isNotEmpty();
        if (checkVstRestore)
            check(!model->slots(Column::Voice).empty(), "plugin retained before session save");
        check(model->saveAs("Retained"), "current session persisted");
        audio.stop();
    }
    {
        auto model = std::make_shared<MacMixerModel>(folder);
        check(lang::chooseAtStart({}, folder) == lang::Lang::Ko && model->displayScale() == 0.75
              && model->skin() == ui::skinIndexOf("dark"), "language, scale and skin survive restart");
        check(model->saves().current == "Retained" && model->sends().size() == 4 && !model->masterLocked(),
              "tracks and unlocked master survive restart");
        check(!model->params().monitorOn[MasterOut].load(), "monitor stays muted after session restore");
        if (juce::SystemStats::getEnvironmentVariable("UNL_TEST_VST3", {}).isNotEmpty())
            check(model->slots(Column::Voice).size() == 1 &&
                  model->slots(Column::Voice).front().state == ui::SlotView::State::Normal, "VST3 restored from session");
    }
    {
        const auto data = folder.getChildFile("settings-recovery");
        const auto settings = data.getChildFile("settings.xml");
        const auto backup = data.getChildFile("settings.backup.xml");
        const juce::String broken = "<SETTINGS scale=\"0.9\"><VST_FOLDER";
        {
            auto model = std::make_shared<MacMixerModel>(data);
            auto& writer = MacMixerTest::saveWriter(*model);
            writer.setDelayForTest(1000);
            model->setDisplayScale(0.75);
            check(writer.busyWith(settings) && !settings.existsAsFile(),
                  "settings setter returns while the disk write is pending");
            writer.setDelayForTest(0);
        }
        {
            auto model = std::make_shared<MacMixerModel>(data);
            model->setDisplayScale(1.25);
        }
        check(backup.loadFileAsString().contains("scale=\"0.75\"") && settings.replaceWithText(broken),
              "settings save keeps the previous readable version");
        {
            auto model = std::make_shared<MacMixerModel>(data);
            check(model->displayScale() == 0.75, "settings recover from a truncated XML file");
            model->setDisplayScale(1.0);
        }
        check(data.getChildFile("settings.broken.xml").loadFileAsString() == broken
              && backup.loadFileAsString().contains("scale=\"0.75\""),
              "saving recovered settings preserves the broken file and the valid backup");
    }
    {
        const auto data = folder.getChildFile("settings-backup-failure");
        const auto settings = data.getChildFile("settings.xml");
        check(data.getChildFile("settings.backup.xml").createDirectory().wasOk()
              && settings.replaceWithText("<SETTINGS scale=\"0.75\"/>"), "backup path is occupied");
        {
            auto model = std::make_shared<MacMixerModel>(data);
            model->setDisplayScale(1.25);
            check(waitFor([&] { return model->topInfo().problem == lang::tr("保存できませんでした"); }),
                  "failed generation backup reports a settings save failure");
        }
        check(settings.loadFileAsString().contains("scale=\"0.75\""),
              "failed generation backup leaves the readable settings untouched");
    }
    if (argc >= 2) {
        const juce::File app(juce::String::fromUTF8(argv[1]));
        testHostedEffect(app, folder.getChildFile("au"), "AudioUnit", "AudioUnit:Effects/aufx,lpas,appl", check);
        const auto vst2 = juce::SystemStats::getEnvironmentVariable("UNL_TEST_VST2", {});
        if (vst2.isNotEmpty())
            testHostedEffect(app, folder.getChildFile("vst2"), "VST", vst2, check);
    }
    if (const auto volume = juce::SystemStats::getEnvironmentVariable("UNL_TEST_RECORDING_VOLUME", {}); volume.isNotEmpty()) {
        const juce::File mount(volume);
        struct stat homeStat{}, mountStat{};
        const bool separateVolume = stat(folder.getFullPathName().toRawUTF8(), &homeStat) == 0
            && stat(mount.getFullPathName().toRawUTF8(), &mountStat) == 0 && homeStat.st_dev != mountStat.st_dev;
        check(separateVolume, "second recording volume is a distinct filesystem");
        if (separateVolume) {
            const auto destination = mount.getNonexistentChildFile("unleashing-tape-test", {}, false);
            auto model = std::make_shared<MacMixerModel>(folder.getChildFile("different-volume"));
            MacMixerTest audio(*model);
            audio.setRecordingFreeSpace([destination](const juce::File& path) {
                return path.isAChildOf(destination) ? TapeMachine::kMinFreeBytes - 1 : 2 * TapeMachine::kMinFreeBytes;
            });
            model->recorderRecord();
            check(waitFor([&] { return audio.recording(); }), "record a tape on the first volume");
            audio.runFor(0.12);
            model->recorderStop();
            check(waitFor([&] { return model->recorder().state == ui::RecorderView::Stopped; }),
                  "stop the tape on the first volume");
            const auto previous = model->recorder();
            model->setRecordingFolder(destination);
            model->recorderRecord();
            check(waitFor([&] {
                const auto tape = model->recorder();
                return tape.state == ui::RecorderView::Stopped && tape.problem.isNotEmpty()
                    && tape.length == previous.length && !destination.getChildFile("unleashing-tape.wav").exists();
            }), "disk space on the old volume cannot start a new tape on a low-space volume");
            audio.stop();
            destination.deleteRecursively();
        }
    }
    folder.deleteRecursively();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
