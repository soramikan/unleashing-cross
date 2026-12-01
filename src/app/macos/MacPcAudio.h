#pragma once

#include "MacProcessTap.h"
#include "../../core/MixerEngine.h"

#include <condition_variable>
#include <mutex>
#include <thread>

namespace unleashing {

class MacPcAudio {
public:
    struct Level {
        std::atomic<float> gain{1.0f};
        std::atomic<float> peak{0.0f};
        std::atomic<uint64_t> activeRevision{0};
    };

    static constexpr int desktop = -1;
    static constexpr int meterOnly = -2;
    struct Route {
        std::vector<uint32_t> processes;
        int destination = desktop;
        std::shared_ptr<Level> level;
        bool operator==(const Route&) const = default;
    };

    struct Plan {
        double rate = 0.0;
        int block = 0;
        std::vector<Route> routes;
        bool operator==(const Plan&) const = default;
        bool keeps(const Route&) const;
    };

    struct App {
        std::vector<uint32_t> processes;
        std::shared_ptr<Level> level;
        int slot = desktop;
        bool selected = false;
        bool metering = false;
    };

    static Plan plan(double rate, int block, bool desktopEnabled, bool selectedOnly,
                     const std::vector<uint32_t>& self, const std::vector<App>& apps);

    MacPcAudio();
    ~MacPcAudio();

    void configure(Plan plan);
    void retry();
    juce::String error() const;
    bool ready() const noexcept;
    bool ready(const Level&) const noexcept;
    void render(MixerEngine&, int frames, double seconds) noexcept;

private:
    struct Graph;
    void run();

    std::atomic<Graph*> publishedGraph_{nullptr};
    std::atomic<bool> renderInProgress_{false};
    std::atomic<uint64_t> requested_{0}, resolved_{0};
    std::atomic<bool> available_{false};
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Plan pending_;
    juce::String error_;
    bool closing_ = false;
    std::thread worker_;
};

}
