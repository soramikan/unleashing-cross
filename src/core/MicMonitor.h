#pragma once

#include "MixerEngine.h"

namespace unleashing {

class MicMonitor {
public:
    MicMonitor()
    {
        auto& voice = mixer_.params.stripFx[static_cast<size_t>(stripFxOfVoice(0))];
        voice.reverbOn.store(false);
        voice.reverbAmount.store(kReverbStartAmount);
        voice.limiterOn.store(true);
        muteMonitor();
    }

    MixerEngine& mixer() { return mixer_; }

    void prepare(const MixerEngine::Config& config, SharedAudio* obs = nullptr)
    {
        muteMonitor();
        mixer_.prepare(config, obs);
        capacity_ = config.maxBlock;
    }

    // The caller owns the device buffers and serializes prepare with the callback.
    bool process(const float* mic, float* left, float* right, int frames, double seconds)
    {
        return process(mic, mic, left, right, frames, seconds);
    }

    bool validFrames(int frames) const { return frames > 0 && frames <= capacity_; }

    bool process(const float* micL, const float* micR, float* left, float* right, int frames, double seconds, bool inputsReady = false)
    {
        if (frames <= 0)
            return false;
        if (micL != nullptr && micR != nullptr && left != nullptr && right != nullptr && validFrames(frames)) {
            if (inputsReady)
                mixer_.processWithOke(micL, micR, left, right, frames, seconds);
            else
                mixer_.process(micL, micR, left, right, frames, seconds);
            return true;
        }
        if (left != nullptr)
            std::fill_n(left, frames, 0.0f);
        if (right != nullptr)
            std::fill_n(right, frames, 0.0f);
        return false;
    }

private:
    void muteMonitor()
    {
        for (auto& enabled : mixer_.params.monitorOn)
            enabled.store(false, std::memory_order_relaxed);
    }

    MixerEngine mixer_;
    int capacity_ = 0;
};

} // namespace unleashing
