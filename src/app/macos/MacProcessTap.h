#pragma once

#include <JuceHeader.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace unleashing {

struct MacAudioProcess {
    uint32_t object;
    juce::String key, name;
    bool runningOutput;
    bool self;
};

class MacProcessTap {
public:
    static bool supported();
    static std::optional<std::vector<MacAudioProcess>> processes();
    static std::unique_ptr<MacProcessTap> start(bool exclude, const std::vector<uint32_t>& processObjects,
                                                double mixerRate, int mixerBlock, juce::String& error);

    ~MacProcessTap();
    void pull(float* left, float* right, int frames, double hostSeconds) noexcept;
    float peak() const;

private:
    struct State;
    MacProcessTap();
    std::unique_ptr<State> state_;
};

}
