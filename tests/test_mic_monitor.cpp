#include "../src/core/MicMonitor.h"

#include <array>
#include <cstdio>
#include <memory>

int main()
{
    using namespace unleashing;
    constexpr double rate = 48000.0;
    constexpr int block = 256;
    auto monitor = std::make_unique<MicMonitor>();
    auto& mixer = monitor->mixer();
    auto& params = mixer.params;
    monitor->prepare({rate, block});
    std::array<float, block> input{}, left{}, right{};
    int64_t position = 0;
    bool valid = true;
    const auto settledPeak = [&] {
        float peak = 0.0f;
        for (int b = 0; b < 32; ++b) {
            for (float& sample : input) {
                sample = 0.15f * std::sin((position % 48) * (6.283185307179586 / 48));
                ++position;
            }
            valid &= monitor->process(input.data(), left.data(), right.data(), block, (position - block) / rate);
        }
        for (int i = 0; i < block; ++i) {
            peak = std::max(peak, std::abs(left[i]));
            valid &= std::abs(left[i] - right[i]) < 1.0e-6f;
        }
        return peak;
    };

    const auto cold = settledPeak();
    const auto inputPeak = mixer.meterVoiceIn[0].readAndReset();
    params.monitorOn[MasterOut].store(true);
    const auto unity = settledPeak();
    params.voiceFader.store(0.5f);
    const auto half = settledPeak();
    params.voiceMute.store(true);
    const auto muted = settledPeak();
    params.voiceMute.store(false);
    const auto restored = settledPeak();
    monitor->prepare({rate, block});
    const auto restarted = settledPeak();
    left.fill(1.0f);
    right.fill(1.0f);
    const bool missingInputSilent = !monitor->process(nullptr, left.data(), right.data(), block, position / rate)
        && std::ranges::all_of(left, [](float sample) { return sample == 0.0f; })
        && std::ranges::all_of(right, [](float sample) { return sample == 0.0f; });

    params.voiceFader.store(1.0f);
    constexpr int monitoringBlock = 128;
    monitor->prepare({rate, monitoringBlock});
    params.monitorOn[MasterOut].store(true);
    input.fill(0.0f);
    for (int b = 0; b < 48; ++b)
        valid &= monitor->process(input.data(), left.data(), right.data(), monitoringBlock, b * monitoringBlock / rate);
    input[0] = 0.15f;
    int impulseTaps = 0;
    for (int b = 0; b < 120; ++b) {
        valid &= monitor->process(input.data(), left.data(), right.data(), monitoringBlock, (b + 48) * monitoringBlock / rate);
        input[0] = 0.0f;
        for (int i = 0; i < monitoringBlock; ++i) {
            impulseTaps += std::abs(left[i]) > 1.0e-7f;
            valid &= std::abs(left[i] - right[i]) < 1.0e-6f;
        }
    }

    const float changeDb = 20.0f * std::log10(half / unity);
    std::printf("input %.6f, startup %.6f, unity %.6f, half %.6f (%+.3f dB), mute %.6f, restored %.6f, restart %.6f, impulse taps %d\n",
                inputPeak, cold, unity, half, changeDb, muted, restored, restarted, impulseTaps);
    const bool passed = valid && inputPeak > 0.14f && cold == 0.0f && unity > 0.04f && std::abs(changeDb + 6.0206f) < 0.1f
        && muted == 0.0f && std::abs(restored - half) < 1.0e-5f && restarted == 0.0f && missingInputSilent && impulseTaps == 1;
    return passed ? 0 : 1;
}
