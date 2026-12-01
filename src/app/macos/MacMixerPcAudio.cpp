#include "MacMixerModel.h"

namespace unleashing {

namespace {
constexpr auto macPcSource = "coreaudio-taps";
}

bool MacMixerModel::supportsPcAudio() const { return MacProcessTap::supported(); }

void MacMixerModel::setOkeDirect(bool enabled)
{
    if (!supportsPcAudio())
        return;
    const bool changed = pcDesktop_ != enabled;
    pcDesktop_ = enabled;
    if (!enabled) {
        params().monitorOn[OkePre].store(false);
        params().monitorOn[OkePost].store(false);
    }
    refreshPcAudio();
    if (changed)
        savePcMix();
    else if (enabled)
        pcAudio_.retry();
}

juce::String MacMixerModel::okeStatus()
{
    const auto error = pcAudio_.error();
    if (error.isNotEmpty())
        return ui::ja("PC の音を取り込めません") + " (" + error + ")";
    return pcDiscoveryError_;
}

void MacMixerModel::setPcAppsOnly(bool only)
{
    if (pcOnly_ == only)
        return;
    pcOnly_ = only;
    updatePcRoutes();
    savePcMix();
}

std::vector<ui::PcAppView> MacMixerModel::pcApps()
{
    std::vector<ui::PcAppView> result;
    for (auto& [key, app] : pcApps_) {
        if (app.processes.empty() && !app.selected && app.slot == MacPcAudio::desktop
            && (app.name.isEmpty() || app.level->gain.load() == 1.0f))
            continue;
        ui::PcAppView view;
        view.key = key;
        view.name = app.name;
        view.on = app.slot == MacPcAudio::desktop && (!pcOnly_ || app.selected);
        view.running = !app.processes.empty();
        view.peak = app.runningOutput && pcAudio_.ready(*app.level) ? app.level->peak.load() : 0.0f;
        view.volume = &app.level->gain;
        result.push_back(std::move(view));
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        const int names = a.name.compareIgnoreCase(b.name);
        return names == 0 ? a.key < b.key : names < 0;
    });
    return result;
}

void MacMixerModel::setPcAppOn(const juce::String& key, bool on)
{
    const auto found = pcApps_.find(key);
    if (found == pcApps_.end() || found->second.slot != MacPcAudio::desktop || found->second.selected == on)
        return;
    found->second.selected = on;
    updatePcRoutes();
    savePcMix();
}

void MacMixerModel::pcAppVolumeMoved(const juce::String&)
{
    updatePcRoutes();
    savePcMix();
}

void MacMixerModel::setPcAppsPanelOpen(bool open)
{
    pcPanelOpen_ = open;
    if (open)
        refreshPcAudio();
    else
        updatePcRoutes();
}

ui::AppColumnView MacMixerModel::appColumn(int slot)
{
    if (!juce::isPositiveAndBelow(slot, kMaxSends))
        return {};
    const auto& send = controller_.send(slot);
    const auto found = pcApps_.find(send.appKey);
    const bool running = found != pcApps_.end() && !found->second.processes.empty() && pcAudio_.ready(*found->second.level);
    return {send.appKey, send.appName, running};
}

void MacMixerModel::setAppColumnApp(int slot, const juce::String& key, const juce::String& name)
{
    if (!supportsPcAudio() || !juce::isPositiveAndBelow(slot, kMaxSends) ||
        controller_.send(slot).kind != SlotApp || (key.isNotEmpty() && !pcApps_.contains(key)))
        return;
    for (int other : controller_.slotOrder())
        if (other != slot && key.isNotEmpty() && controller_.send(other).appKey == key)
            return;
    controller_.setSlotApp(slot, key, name);
    refreshPcAudio();
}

void MacMixerModel::restorePcMix(const MixerController::PcSource& source)
{
    const bool native = source.endpoint == macPcSource;
    pcDesktop_ = native && source.direct && supportsPcAudio();
    pcOnly_ = native && source.appsOnly;
    for (auto& [key, app] : pcApps_) {
        app.selected = false;
        app.level->gain.store(1.0f);
    }
    if (native) {
        for (const auto& saved : source.apps) {
            auto& app = pcApps_[saved.key];
            app.name = saved.name;
            app.selected = true;
        }
        for (const auto& saved : source.volumes) {
            auto& app = pcApps_[saved.key];
            app.level->gain.store(std::isfinite(saved.volume) ? std::clamp(saved.volume, 0.0f, 2.0f) : 1.0f);
        }
    }
    savePcMix();
    refreshPcAudio();
}

void MacMixerModel::savePcMix()
{
    MixerController::PcSource source;
    source.direct = pcDesktop_;
    source.endpoint = macPcSource;
    source.appsKnown = true;
    source.appsOnly = pcOnly_;
    for (const auto& [key, app] : pcApps_) {
        if (app.selected)
            source.apps.push_back({key, app.name});
        const auto gain = app.level->gain.load();
        if (gain != 1.0f)
            source.volumes.push_back({key, gain});
    }
    controller_.setPcSource(source);
    changed();
}

void MacMixerModel::refreshPcAudio()
{
    if (!supportsPcAudio())
        return;
    bool assigned = false;
    for (int slot : controller_.slotOrder()) {
        const auto& send = controller_.send(slot);
        assigned = assigned || (send.kind == SlotApp && send.appKey.isNotEmpty());
    }
    if (!pcDesktop_ && !assigned && !pcPanelOpen_) {
        pcDiscoveryError_.clear();
        pcAudio_.configure({});
        return;
    }

    const auto processes = MacProcessTap::processes();
    for (auto& [key, app] : pcApps_) {
        app.processes.clear();
        app.runningOutput = false;
    }
    pcSelf_.clear();
    if (processes.has_value())
        for (const auto& process : *processes) {
            if (process.self) {
                pcSelf_.push_back(process.object);
            } else if (process.key.isNotEmpty()) {
                auto& app = pcApps_[process.key];
                app.name = process.name;
                app.processes.push_back(process.object);
                app.runningOutput = app.runningOutput || process.runningOutput;
            }
        }
    pcDiscoveryError_ = pcSelf_.empty() && (pcDesktop_ || assigned)
        ? ui::ja("PC の音の取り込み元を確認できません") : juce::String();
    updatePcRoutes();
}

void MacMixerModel::updatePcRoutes()
{
    for (auto& [key, app] : pcApps_)
        app.slot = MacPcAudio::desktop;
    for (int slot : controller_.slotOrder()) {
        const auto& send = controller_.send(slot);
        if (send.kind == SlotApp && send.appKey.isNotEmpty()) {
            auto& app = pcApps_[send.appKey];
            if (app.name.isEmpty())
                app.name = send.appName;
            if (app.slot == MacPcAudio::desktop)
                app.slot = slot;
        }
    }
    if (!running_.load()) {
        pcAudio_.configure({});
        return;
    }
    std::vector<MacPcAudio::App> apps;
    apps.reserve(pcApps_.size());
    for (auto& [key, app] : pcApps_) {
        std::sort(app.processes.begin(), app.processes.end());
        const bool metering = pcPanelOpen_ && app.runningOutput;
        apps.push_back({app.processes, app.level, app.slot, app.selected, metering});
        if (!app.runningOutput)
            app.level->peak.store(0.0f);
    }
    pcAudio_.configure(MacPcAudio::plan(rate_, block_, pcDesktop_, pcOnly_, pcSelf_, apps));
}

}
