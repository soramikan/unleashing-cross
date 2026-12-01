#include <obs.h>
#include <obs-module.h>
#include <util/platform.h>

#include "../../src/core/MixerEngine.h"
#include "../../src/shared/MacObsMapping.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <filesystem>
#include <spawn.h>
#include <stdexcept>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

using namespace unleashing;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr uint64_t second = 1'000'000'000;
constexpr uint64_t onset = 250'000'000;
constexpr const char* sourceId = "unleashing_mixer_source";

uint64_t nowNs() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

void waitUntil(uint64_t target)
{
    const uint64_t now = nowNs();
    if (now < target)
        std::this_thread::sleep_for(std::chrono::nanoseconds(target - now));
}

void require(bool passed, const char* message)
{
    if (!passed) {
        std::fprintf(stderr, "FAIL %s\n", message);
        throw std::runtime_error(message);
    }
    std::printf("PASS %s\n", message);
    std::fflush(stdout);
}

class MasterLatency final : public AudioChain {
public:
    explicit MasterLatency(int samples) : samples_(samples)
    {
        delay_.prepare(samples, 1);
        delay_.setDelayNow(samples);
    }

    int latencySamples() const override { return samples_; }
    bool hasActiveProcessing() const override { return samples_ > 0; }
    void process(float* const* output, int frames) override { delay_.process(output, frames); }

private:
    const int samples_;
    StereoDelay delay_;
};

int writer(uint32_t rate, uint64_t epoch)
{
    const auto parent = getppid();
    if (parent == 1)
        return 1;
    MacObsMapping mapping;
    require(mapping.openWriter() == MacObsMapping::Result::Open, "one mixer writer opens isolated mapping");
    auto engine = std::make_unique<MixerEngine>();
    constexpr int block = 128;
    MixerEngine::Config config;
    config.sampleRate = rate;
    config.maxBlock = block;
    config.ticksPerSecond = second;
    const auto* latencyMs = std::getenv("UNL_OBS_PROOF_LATENCY_MS");
    const auto latencySamples = latencyMs ? std::clamp(std::atoi(latencyMs), 0, 180) * rate / 1000 : 0;
    MasterLatency latency(static_cast<int>(latencySamples));
    if (latency.hasActiveProcessing())
        engine->setChainBeforeStart(Column::Master, &latency);
    engine->params.startupFade.store(false);
    engine->prepare(config, mapping.audio());
    auto nominal = nowNs() + 2'000'000;
    float mic[block]{}, left[block]{}, right[block]{};
    for (uint64_t frame = 0;; frame += block) {
        if (getppid() != parent)
            return 0;
        auto tick = nominal + frame * second / rate;
        waitUntil(tick);
        for (int i = 0; i < block; ++i) {
            uint64_t phase = (tick + i * second / rate - epoch) % second;
            mic[i] = phase >= onset && phase < onset + 40'000'000
                ? static_cast<float>(0.2 * std::sin((phase - onset) * (6.283185307179586e-6)))
                : 0.0f;
        }
        engine->process(mic, mic, left, right, block, tick * 1e-9);
    }
}

struct Child {
    pid_t pid = -1;
    ~Child() { stop(); }

    void start(const char* bin, uint32_t rate, uint64_t epoch)
    {
        auto sampleRate = std::to_string(rate);
        auto startTime = std::to_string(epoch);
        char* args[] = {const_cast<char*>(bin), const_cast<char*>("--writer"),
                        sampleRate.data(), startTime.data(), nullptr};
        require(posix_spawn(&pid, bin, nullptr, nullptr, args, environ) == 0, "spawn synthetic mixer process");
    }
    void stop()
    {
        if (pid < 0)
            return;
        int status = 0;
        kill(pid, SIGTERM);
        waitpid(pid, &status, 0);
        pid = -1;
    }
};

void loadModule(const fs::path& bundle, const std::string& module)
{
    obs_module_t* plugin = nullptr;
    const auto contents = bundle / "Contents";
    const auto binary = contents / "MacOS" / module;
    const auto resources = contents / "Resources";
    if (const int result = obs_open_module(&plugin, binary.c_str(), resources.c_str()); result != MODULE_SUCCESS)
        std::fprintf(stderr, "Module error %d: %s\n", result, binary.c_str());
    require(plugin && obs_init_module(plugin), ("load module " + module).c_str());
}

const char* getVideoName(void*) { return "Synchronized flash fixture"; }
void* createVideo(obs_data_t*, obs_source_t* source) { return source; }
void destroyVideo(void*) {}

struct RawSignal {
    std::atomic<uint64_t> positiveFrames{0};
};

void signalCallback(void* context, obs_source_t*, const audio_data* block, bool muted)
{
    if (muted || !block->data[0])
        return;
    auto& data = *static_cast<RawSignal*>(context);
    const auto* samples = reinterpret_cast<const float*>(block->data[0]);
    uint64_t count = 0;
    for (uint32_t i = 0; i < block->frames; ++i)
        count += std::abs(samples[i]) > 0.01f;
    data.positiveFrames.fetch_add(count, std::memory_order_relaxed);
}

obs_source_t* makeScene(const char* name, obs_source_t* video, obs_source_t* audio)
{
    auto* scene = obs_scene_create(name);
    require(scene != nullptr, "create OBS scene");
    obs_scene_add(scene, video);
    if (audio)
        obs_scene_add(scene, audio);
    auto* source = obs_source_get_ref(obs_scene_get_source(scene));
    obs_scene_release(scene);
    return source;
}

bool removeItem(obs_scene_t*, obs_sceneitem_t* item, void*)
{
    obs_sceneitem_remove(item);
    return true;
}

int main(int argc, char** argv) try
{
    if (argc == 4 && std::string_view(argv[1]) == "--writer")
        return writer(std::stoul(argv[2]), std::stoull(argv[3]));
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s OBS.app plugin.plugin fresh-output-dir [seconds]\n", argv[0]);
        return 2;
    }
    const auto app = fs::absolute(argv[1]) / "Contents";
    const auto plugin = fs::absolute(argv[2]);
    const auto directory = fs::absolute(argv[3]);
    const bool baseline = plugin.filename() == "baseline";
    const bool replaceMapping = std::getenv("UNL_OBS_PROOF_REPLACE_MAPPING") != nullptr;
    const int duration = argc >= 5 ? std::max(14, std::atoi(argv[4])) : 14;
    require(fs::create_directory(directory), "new proof directory");
    const auto ipc = directory / "ipc";
    require(fs::create_directory(ipc), "new IPC directory");
    fs::permissions(ipc, fs::perms::owner_all, fs::perm_options::replace);
    setenv("UNLEASHING_OBS_IPC_DIR", ipc.c_str(), 1);

    require(obs_startup("en-US", directory.c_str(), nullptr), "start installed libobs");
    std::printf("libobs version: %s\n", obs_get_version_string());
    const auto frameworks = app / "Frameworks";
    obs_add_data_path((frameworks / "libobs.framework/Resources").c_str());
    obs_audio_info2 audioInfo{};
    audioInfo.samples_per_sec = 48000;
    audioInfo.speakers = SPEAKERS_STEREO;
    if (std::getenv("UNL_OBS_PROOF_FIXED_BUFFER")) {
        audioInfo.max_buffering_ms = 20;
        audioInfo.fixed_buffering = true;
    }
    require(obs_reset_audio2(&audioInfo), "configure 48 kHz stereo output");
    obs_video_info videoInfo{};
    auto graphics = (frameworks / (std::getenv("UNL_OBS_PROOF_METAL") ? "libobs-metal.dylib" : "libobs-opengl.dylib")).string();
    videoInfo.graphics_module = graphics.c_str();
    videoInfo.fps_num = 60;
    videoInfo.fps_den = 1;
    videoInfo.base_width = 128;
    videoInfo.base_height = 128;
    videoInfo.output_width = 128;
    videoInfo.output_height = 128;
    videoInfo.output_format = VIDEO_FORMAT_NV12;
    videoInfo.gpu_conversion = true;
    videoInfo.colorspace = VIDEO_CS_709;
    videoInfo.range = VIDEO_RANGE_PARTIAL;
    videoInfo.scale_type = OBS_SCALE_BILINEAR;
    require(obs_reset_video(&videoInfo) == OBS_VIDEO_SUCCESS, "configure video output at 60 fps");

    if (baseline) {
        const char* id = nullptr;
        bool found = false;
        for (size_t i = 0; obs_enum_input_types(i, &id); ++i)
            found = found || std::string_view(id) == sourceId;
        require(!found, "Unleashing source absent in baseline");
        obs_shutdown();
        return 0;
    }
    loadModule(app / "PlugIns/obs-x264.plugin", "obs-x264");
    loadModule(app / "PlugIns/obs-ffmpeg.plugin", "obs-ffmpeg");
    loadModule(plugin, "unleashing-obs");

    auto* audio = obs_source_create(sourceId, "Unleashing", nullptr, nullptr);
    auto* inactive = obs_source_create(sourceId, "Inactive Unleashing", nullptr, nullptr);
    require(audio && inactive, "register and instantiate both Unleashing sources");
    require((obs_get_source_output_flags(sourceId) & OBS_SOURCE_DO_NOT_DUPLICATE) != 0, "duplicated scenes share the audio source");
    RawSignal output{}, hidden{};
    obs_source_add_audio_capture_callback(audio, signalCallback, &output);
    obs_source_add_audio_capture_callback(inactive, signalCallback, &hidden);

    obs_source_info videoSource{};
    videoSource.id = "unleashing_sync_flash_fixture";
    videoSource.type = OBS_SOURCE_TYPE_INPUT;
    videoSource.output_flags = OBS_SOURCE_ASYNC_VIDEO;
    videoSource.get_name = getVideoName;
    videoSource.create = createVideo;
    videoSource.destroy = destroyVideo;
    obs_register_source(&videoSource);
    auto* video = obs_source_create(videoSource.id, "Flash", nullptr, nullptr);
    require(video, "create flash video source");
    obs_source_set_async_unbuffered(video, true);
    auto* listening = makeScene("Listening", video, audio);
    auto* silent = makeScene("Silent", video, nullptr);
    obs_set_output_source(0, listening);

    auto* outputSettings = obs_data_create();
    obs_data_set_string(outputSettings, "path", (directory / "proof.mkv").c_str());
    auto* recording = obs_output_create("ffmpeg_muxer", "Proof recording", outputSettings, nullptr);
    require(recording, "create native OBS recording");
    obs_data_release(outputSettings);
    auto* encoderSettings = obs_data_create();
    obs_data_set_string(encoderSettings, "rate_control", "CRF");
    obs_data_set_string(encoderSettings, "preset", "ultrafast");
    obs_data_set_int(encoderSettings, "crf", 15);
    obs_data_set_int(encoderSettings, "bitrate", 192);
    auto* vEncoder = obs_video_encoder_create("obs_x264", "Video", encoderSettings, nullptr);
    auto* aEncoder = obs_audio_encoder_create("ffmpeg_aac", "Audio", encoderSettings, 0, nullptr);
    require(vEncoder && aEncoder, "configure OBS H.264 and AAC encoders");
    obs_data_release(encoderSettings);
    obs_encoder_set_video(vEncoder, obs_get_video());
    obs_encoder_set_audio(aEncoder, obs_get_audio());
    obs_output_set_video_encoder(recording, vEncoder);
    obs_output_set_audio_encoder(recording, aEncoder, 0);
    require(obs_output_start(recording), "start OBS H.264/AAC recording before the mixer");

    MacObsMapping observation;
    Child child;
    std::vector<uint8_t> rgba(128 * 128 * 4);
    obs_source_frame frame{};
    frame.data[0] = rgba.data();
    frame.linesize[0] = 128 * 4;
    frame.width = 128;
    frame.height = 128;
    frame.format = VIDEO_FORMAT_RGBA;
    const auto epoch = nowNs() + 100'000'000;
    uint64_t formerBeat = 0;
    uint64_t formerSignal = 0;
    uint64_t generation = 0;
    uint64_t disconnectedBeat = 0;
    uint64_t disconnectedSignal = 0;
    for (int i = 0; i < duration * 60; ++i) {
        frame.timestamp = epoch + i * second / 60;
        waitUntil(frame.timestamp);
        const auto phase = (frame.timestamp - epoch) % second;
        const bool flash = phase >= onset && phase < onset + 100'000'000;
        std::fill(rgba.begin(), rgba.end(), flash ? 255 : 0);
        for (size_t px = 3; px < rgba.size(); px += 4)
            rgba[px] = 255;
        obs_source_output_video(video, &frame);

        if (i == 60)
            child.start(fs::absolute(argv[0]).c_str(), 48000, epoch);
        if (i == 4 * 60) {
            require(observation.openReader(), "OBS and diagnostic reader both attach to live mixer");
            auto& h = observation.audio()->header;
            require(h.readerBeat.load() > 0, "active OBS source signals connection");
            const bool fixedBuffer = std::getenv("UNL_OBS_PROOF_FIXED_BUFFER") != nullptr;
            require((h.readerXCapMicros.load() == 0) == fixedBuffer, "OBS sync budget follows fixed or dynamic buffering");
            require(h.sampleRate.load() == 48000 && output.positiveFrames.load() > 1000, "48 kHz master reaches the OBS source");
            require(hidden.positiveFrames.load() == 0, "inactive source emits no PCM");
            generation = h.generation.load();
            disconnectedSignal = output.positiveFrames.load();
            child.stop();
            if (replaceMapping) {
                observation.close();
                require(fs::remove(ipc / "audio-v1"), "remove the stopped writer's test backing file");
            }
        }
        if (i == 5 * 60) {
            const auto gain = output.positiveFrames.load() - disconnectedSignal;
            require(gain < 150, "stopped mixer does not replay its ring");
            formerSignal = output.positiveFrames.load();
            child.start(fs::absolute(argv[0]).c_str(), 44100, epoch);
        }
        if (i == 8 * 60) {
            if (replaceMapping)
                require(observation.openReader(), "open the replacement mapping");
            auto& h = observation.audio()->header;
            const auto restartedGeneration = replaceMapping ? 1 : generation + 1;
            require(h.generation.load() == restartedGeneration && h.sampleRate.load() == 44100,
                    "restarting publishes a new 44.1 kHz stream");
            require(output.positiveFrames.load() > formerSignal + 1000, "OBS recovers audio after writer restart and rate change");
            obs_set_output_source(0, silent);
        }
        if (i == (8 * 60 + 20)) {
            disconnectedBeat = observation.audio()->header.readerBeat.load();
            disconnectedSignal = output.positiveFrames.load();
        }
        if (i == 10 * 60) {
            auto& h = observation.audio()->header;
            require(h.readerBeat.load() == disconnectedBeat && output.positiveFrames.load() == disconnectedSignal,
                    "scene without source stops heartbeat and audio");
            formerBeat = h.readerBeat.load();
            formerSignal = output.positiveFrames.load();
            obs_set_output_source(0, listening);
        }
        if (i == 13 * 60) {
            auto& h = observation.audio()->header;
            require(h.readerBeat.load() > formerBeat && output.positiveFrames.load() > formerSignal + 1000, "return to scene resumes at live tail");
            require(h.readerOverruns.load() == 0, "no shared audio reader overruns");
        }
    }

    require(observation.audio()->header.readerOverruns.load() == 0, "no shared audio reader overruns through recording end");
    obs_output_stop(recording);
    for (int i = 0; i < 100 && obs_output_active(recording); ++i)
        std::this_thread::sleep_for(50ms);
    require(!obs_output_active(recording), "finish recording");
    obs_source_remove_audio_capture_callback(audio, signalCallback, &output);
    obs_source_remove_audio_capture_callback(inactive, signalCallback, &hidden);
    obs_set_output_source(0, audio);
    obs_scene_enum_items(obs_scene_from_source(listening), removeItem, nullptr);
    obs_scene_enum_items(obs_scene_from_source(silent), removeItem, nullptr);
    obs_output_release(recording);
    obs_encoder_release(vEncoder);
    obs_encoder_release(aEncoder);
    obs_source_release(listening);
    obs_source_release(silent);
    obs_source_release(audio);
    obs_source_release(inactive);
    obs_source_release(video);
    obs_wait_for_destroy_queue();
    obs_shutdown();
    child.stop();
    std::puts("PASS OBS shuts down while the mixer is sending");
    return 0;
}
catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
