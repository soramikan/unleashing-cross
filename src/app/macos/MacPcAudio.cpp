#include "MacPcAudio.h"

#include <chrono>

namespace unleashing {

struct MacPcAudio::Graph {
    struct Source {
        Route route;
        std::shared_ptr<MacProcessTap> tap;
        std::unique_ptr<std::atomic<bool>> enabled{std::make_unique<std::atomic<bool>>(true)};
    };
    std::vector<Source> sources;
    std::array<std::vector<float>, 2> scratch;
    double rate = 0.0;
    int block = 0;
};

bool MacPcAudio::Plan::keeps(const Route& oldRoute) const
{
    return std::any_of(routes.begin(), routes.end(), [&](const Route& next) {
        return next.destination == oldRoute.destination && next.level == oldRoute.level
            && std::includes(next.processes.begin(), next.processes.end(), oldRoute.processes.begin(), oldRoute.processes.end());
    });
}

MacPcAudio::Plan MacPcAudio::plan(double rate, int block, bool desktopEnabled, bool selectedOnly,
                                const std::vector<uint32_t>& self, const std::vector<App>& apps)
{
    if (self.empty())
        return {};
    Plan plan{rate, block, {}};
    std::vector<uint32_t> desktopProcesses;
    for (const auto& app : apps) {
        std::vector<uint32_t> processes;
        for (const auto process : app.processes)
            if (std::find(self.begin(), self.end(), process) == self.end())
                processes.push_back(process);
        if (processes.empty())
            continue;
        std::sort(processes.begin(), processes.end());
        processes.erase(std::unique(processes.begin(), processes.end()), processes.end());
        const bool dedicatedTrack = app.slot != desktop;
        const bool inDesktop = desktopEnabled && (!selectedOnly || app.selected);
        const auto gain = app.level->gain.load(std::memory_order_relaxed);
        if (dedicatedTrack || (inDesktop && (selectedOnly || gain != 1.0f) && gain > 0.0f)) {
            plan.routes.push_back({std::move(processes), app.slot, app.level});
        } else if (inDesktop) {
            if (!selectedOnly && gain == 1.0f)
                desktopProcesses.insert(desktopProcesses.end(), processes.begin(), processes.end());
            if (app.metering)
                plan.routes.push_back({std::move(processes), meterOnly, app.level});
        }
    }
    if (!desktopProcesses.empty()) {
        std::sort(desktopProcesses.begin(), desktopProcesses.end());
        desktopProcesses.erase(std::unique(desktopProcesses.begin(), desktopProcesses.end()), desktopProcesses.end());
        plan.routes.push_back({std::move(desktopProcesses), desktop, {}});
    }
    return plan;
}

MacPcAudio::MacPcAudio() : worker_([this] { run(); }) {}

MacPcAudio::~MacPcAudio()
{
    {
        const std::lock_guard lock(mutex_);
        closing_ = true;
    }
    wake_.notify_one();
    worker_.join();
}

void MacPcAudio::configure(Plan plan)
{
    const std::lock_guard lock(mutex_);
    if (plan == pending_)
        return;
    if (auto* current = publishedGraph_.load(std::memory_order_seq_cst)) {
        const bool sameFormat = current->rate == plan.rate && current->block == plan.block;
        for (const auto& source : current->sources)
            source.enabled->store(sameFormat && plan.keeps(source.route), std::memory_order_relaxed);
    }
    pending_ = std::move(plan);
    requested_.fetch_add(1);
    error_.clear();
    wake_.notify_one();
}

void MacPcAudio::retry()
{
    const std::lock_guard lock(mutex_);
    if (pending_.routes.empty())
        return;
    requested_.fetch_add(1);
    error_.clear();
    wake_.notify_one();
}

juce::String MacPcAudio::error() const
{
    const std::lock_guard lock(mutex_);
    return error_;
}

bool MacPcAudio::ready() const noexcept
{
    return requested_.load() == resolved_.load() && available_.load();
}

bool MacPcAudio::ready(const Level& level) const noexcept
{
    const auto revision = requested_.load();
    return revision != 0 && revision == resolved_.load() && revision == level.activeRevision.load();
}

void MacPcAudio::run()
{
    std::unique_ptr<Graph> current;
    std::vector<std::unique_ptr<Graph>> retired;
    uint64_t handled = 0;
    for (;;) {
        Plan plan;
        uint64_t revision;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(30), [&] {
                return closing_ || requested_.load() != handled;
            });
            if (closing_)
                return;
            revision = requested_.load();
            if (revision != handled)
                plan = pending_;
        }
        if (!renderInProgress_.load(std::memory_order_seq_cst))
            retired.clear();
        if (revision == handled)
            continue;
        auto next = std::make_unique<Graph>();
        next->rate = plan.rate;
        next->block = plan.block;
        for (auto& channel : next->scratch)
            channel.resize(static_cast<size_t>(plan.block));
        juce::String failure;
        for (const auto& route : plan.routes) {
            if (requested_.load() != revision)
                break;
            std::shared_ptr<MacProcessTap> tap;
            if (current != nullptr && current->rate == plan.rate && current->block == plan.block)
                for (const auto& source : current->sources)
                    if (route.processes == source.route.processes
                        && (route.destination == meterOnly) == (source.route.destination == meterOnly)) {
                        tap = source.tap;
                        break;
                    }
            if (tap == nullptr) {
                juce::String reason;
                tap = MacProcessTap::start(route.processes, plan.rate, plan.block, reason);
                if (tap == nullptr && failure.isEmpty())
                    failure = reason;
            }
            if (tap != nullptr)
                next->sources.push_back({route, std::move(tap)});
        }
        handled = revision;
        const std::lock_guard lock(mutex_);
        if (requested_.load() != revision)
            continue;
        error_ = failure;
        for (const auto& source : next->sources)
            if (source.route.level != nullptr) {
                source.route.level->peak.store(0.0f);
                source.route.level->activeRevision.store(revision);
            }
        available_.store(std::any_of(next->sources.begin(), next->sources.end(),
            [](const auto& source) { return source.route.destination != meterOnly; }));
        publishedGraph_.store(next.get(), std::memory_order_seq_cst);
        if (current != nullptr)
            retired.push_back(std::move(current));
        current = std::move(next);
        resolved_.store(revision);
    }
}

void MacPcAudio::render(MixerEngine& engine, int frames, double seconds) noexcept
{
    auto* const* desktopBuffer = engine.okeInputBuffer();
    for (int side = 0; side < 2; ++side)
        std::fill_n(desktopBuffer[side], frames, 0.0f);
    for (int slot = 0; slot < kMaxSends; ++slot) {
        engine.setExternalAppBufferSamples(slot, 0);
        if (MixerEngine::slotFeed(engine.slotKindNow(slot), engine.params.slotKind[static_cast<size_t>(slot)].load())
            == MixerEngine::SlotFeed::App)
            for (int side = 0; side < 2; ++side)
                std::fill_n(engine.slotInputBuffer(slot)[side], frames, 0.0f);
    }

    renderInProgress_.store(true, std::memory_order_seq_cst);
    auto* graph = publishedGraph_.load(std::memory_order_seq_cst);
    if (graph != nullptr && frames <= graph->block) {
        auto* left = graph->scratch[0].data();
        auto* right = graph->scratch[1].data();
        for (auto& source : graph->sources) {
            if (!source.enabled->load(std::memory_order_relaxed))
                continue;
            const auto& route = source.route;
            if (route.level != nullptr)
                route.level->peak.store(source.tap->peak(), std::memory_order_relaxed);
            if (route.destination == meterOnly)
                continue;
            const int buffered = source.tap->pull(left, right, frames, seconds);
            if (route.destination != desktop
                && MixerEngine::slotFeed(engine.slotKindNow(route.destination),
                                         engine.params.slotKind[static_cast<size_t>(route.destination)].load())
                   != MixerEngine::SlotFeed::App)
                continue;
            if (route.destination != desktop)
                engine.setExternalAppBufferSamples(route.destination, buffered);
            auto* const* out = route.destination == desktop ? desktopBuffer : engine.slotInputBuffer(route.destination);
            const float gain = route.destination == desktop && route.level != nullptr
                ? route.level->gain.load(std::memory_order_relaxed) : 1.0f;
            juce::FloatVectorOperations::addWithMultiply(out[0], left, gain, frames);
            juce::FloatVectorOperations::addWithMultiply(out[1], right, gain, frames);
        }
    }
    renderInProgress_.store(false, std::memory_order_seq_cst);
}

}
