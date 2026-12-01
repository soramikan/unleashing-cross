#include "MacMixerModel.h"

namespace unleashing {

namespace {

juce::String scanSourceName(const juce::String& source)
{
    if (PluginHost::isAudioUnitIdentifier(source))
        return juce::AudioUnitPluginFormat{}.getNameOfPluginFromIdentifier(source);
    return juce::File(source).getFileName();
}

}

std::vector<std::pair<int, juce::String>> MacMixerModel::keySources()
{
    std::vector<std::pair<int, juce::String>> keys{
        {KeyNone, ui::ja("なし")}, {KeyVoicePre, ui::ja("マイク") + " / " + ui::ja("VST 前")},
        {KeyVoicePost, ui::ja("マイク") + " / " + ui::ja("VST 後")}
    };
    if (supportsPcAudio())
        keys.push_back({KeyOke, ui::ja("PC の音")});
    if (voiceSplit()) {
        keys.push_back({KeyRightPre, "R / " + ui::ja("VST 前")});
        keys.push_back({KeyRightPost, "R / " + ui::ja("VST 後")});
    }
    for (const auto& s : sends())
        if (s.kind == SlotSend || s.kind == SlotInput || s.kind == SlotApp)
            keys.push_back({KeySend1 + s.index, s.name});
    return keys;
}

std::vector<ui::SlotView> MacMixerModel::slots(Column col)
{
    std::vector<ui::SlotView> result;
    const auto& source = controller_.slots(col);
    for (size_t i = 0; i < source.size(); ++i) {
        const auto& slot = source[i];
        ui::SlotView view;
        view.name = slot->description.name;
        view.mono = slot->isMonoOnly();
        view.hasSide = slot->hasSideInput();
        if (view.hasSide) {
            const auto keys = slotKeys(col, static_cast<int>(i));
            view.keyText = keys.items[keys.selected];
        }
        using State = ui::SlotView::State;
        if (slot->status == VstSlot::Status::LoadFailed) {
            view.state = State::Failed;
            view.message = slot->failReason.isNotEmpty() ? slot->failReason : ui::ja("読み込めませんでした");
        } else if (slot->status == VstSlot::Status::NotLoaded) {
            view.state = State::NotLoaded;
        } else if (slot->rateBlocked.load()) {
            view.state = State::RateBlocked;
            view.message = ui::ja("このレートでは使えません");
        } else if (slot->isolated.load()) {
            view.state = State::Isolated;
            view.message = ui::ja("音の異常で止めました");
        } else if (!slot->on.load()) {
            view.state = State::Off;
        }
        result.push_back(std::move(view));
    }
    return result;
}

void MacMixerModel::toggleSlot(Column col, int index)
{
    const auto& list = controller_.slots(col);
    if (juce::isPositiveAndBelow(index, static_cast<int>(list.size())))
        controller_.setSlotOn(col, index, !list[static_cast<size_t>(index)]->on.load());
}
void MacMixerModel::removeSlot(Column col, int index)
{
    const auto& list = controller_.slots(col);
    if (juce::isPositiveAndBelow(index, static_cast<int>(list.size())))
        pluginWindows_.erase(list[static_cast<size_t>(index)]);
    controller_.removeSlot(col, index);
}
void MacMixerModel::moveSlot(Column col, int from, int to) { controller_.moveSlot(col, from, to); }

void MacMixerModel::openSlot(Column col, int index)
{
    const auto& list = controller_.slots(col);
    if (!juce::isPositiveAndBelow(index, static_cast<int>(list.size())))
        return;
    const auto slot = list[static_cast<size_t>(index)];
    if (slot->status != VstSlot::Status::Loaded) {
        juce::String error;
        controller_.loadSlot(col, index, error);
        return;
    }
    if (const auto found = pluginWindows_.find(slot); found != pluginWindows_.end()) {
        found->second->toFront(true);
        return;
    }
    controller_.marker().markOpeningWindow(slot->description.name);
    const auto self = weak_from_this();
    auto window = std::make_unique<VstWindow>(slot, [self, slot] {
        juce::MessageManager::callAsync([self, slot] {
            if (const auto model = self.lock()) {
                model->pluginWindows_.erase(slot);
                model->changed();
            }
        });
    });
    window->setAlwaysOnTop(alwaysOnTop());
    pluginWindows_[slot] = std::move(window);
    controller_.marker().clearLoading();
}
void MacMixerModel::closePluginWindows() { pluginWindows_.clear(); }
void MacMixerModel::resumeSlot(Column col, int index)
{
    const auto& list = controller_.slots(col);
    if (juce::isPositiveAndBelow(index, static_cast<int>(list.size())))
        list[static_cast<size_t>(index)]->resume();
}

ui::SettingsChoice MacMixerModel::slotKeys(Column col, int index)
{
    const auto& list = controller_.slots(col);
    if (!juce::isPositiveAndBelow(index, static_cast<int>(list.size())))
        return {};
    ui::SettingsChoice choice;
    const int selected = list[static_cast<size_t>(index)]->keySource.load();
    for (const auto& [key, name] : keySources()) {
        if (key == selected)
            choice.selected = choice.items.size();
        choice.items.add(name);
    }
    return choice;
}
bool MacMixerModel::slotKeyNeedsReload(Column col, int index, int choice)
{
    const auto keys = keySources();
    return juce::isPositiveAndBelow(choice, static_cast<int>(keys.size()))
        && controller_.slotKeyNeedsReload(col, index, keys[static_cast<size_t>(choice)].first);
}
juce::String MacMixerModel::selectSlotKey(Column col, int index, int choice)
{
    const auto keys = keySources();
    const auto& list = controller_.slots(col);
    if (!juce::isPositiveAndBelow(index, static_cast<int>(list.size()))
        || !juce::isPositiveAndBelow(choice, static_cast<int>(keys.size())))
        return {};
    const int key = keys[static_cast<size_t>(choice)].first;
    if (controller_.slotKeyNeedsReload(col, index, key))
        pluginWindows_.erase(list[static_cast<size_t>(index)]);
    juce::String error;
    controller_.setSlotKey(col, index, key, error);
    return error;
}

std::vector<juce::PluginDescription> MacMixerModel::plugins() { return catalog_.effects(); }
ui::ScanProgress MacMixerModel::scanProgress()
{
    return {scanning_.load(), scanDone_.load(), scanTotal_.load(), static_cast<int>(catalog_.failures().size()), {}};
}
void MacMixerModel::addPlugin(Column col, const juce::PluginDescription& description)
{
    if ((col != Column::Oke || supportsPcAudio()) && host_.formatNamed(description.pluginFormatName) != nullptr) {
        juce::String error;
        controller_.addPlugin(col, description, error);
        changed();
    }
}
juce::StringArray MacMixerModel::vstFolders()
{
    auto folders = host_.defaultVstFolders();
    folders.addArray(vstFolders_);
    return folders;
}
void MacMixerModel::addVstFolder(const juce::File& folder)
{
    if (folder.isDirectory() && !vstFolders().contains(folder.getFullPathName())) {
        vstFolders_.add(folder.getFullPathName());
        saveSettings();
        startScan(false);
    }
}
bool MacMixerModel::canRemoveVstFolder(int index)
{
    const int custom = index - host_.defaultVstFolders().size();
    return juce::isPositiveAndBelow(custom, vstFolders_.size());
}
void MacMixerModel::removeVstFolder(int index)
{
    if (canRemoveVstFolder(index)) {
        const int custom = index - host_.defaultVstFolders().size();
        vstFolders_.remove(custom);
        saveSettings();
        startScan(false);
    }
}
void MacMixerModel::rescan() { startScan(true); }
juce::StringArray MacMixerModel::excludedPlugins()
{
    juce::StringArray result;
    for (const auto& e : catalog_.failures())
        result.add(e.path);
    return result;
}
std::vector<ui::ExcludedPlugin> MacMixerModel::excludedList()
{
    std::vector<ui::ExcludedPlugin> result;
    for (const auto& e : catalog_.failures())
        result.push_back({e.path, scanSourceName(e.path), lang::tr(e.failure)});
    return result;
}
void MacMixerModel::stopScan()
{
    cancelScan_.store(true);
    if (scanThread_.joinable())
        scanThread_.join();
}

juce::File MacMixerModel::pluginScannerExecutable(const juce::File& hostExecutable)
{
    const auto binaries = hostExecutable.getParentDirectory();
    const auto contents = binaries.getParentDirectory();
    if (binaries.getFileName() != "MacOS" || contents.getFileName() != "Contents")
        return hostExecutable;
    return contents.getChildFile("Helpers/Unleashing Plugin Scanner.app/Contents/MacOS/Unleashing Plugin Scanner");
}

void MacMixerModel::startScan(bool refresh)
{
    stopScan();
    const auto folders = vstFolders();
    cancelScan_.store(false);
    singlePath_.clear();
    scanDone_.store(0);
    scanTotal_.store(0);
    scanning_.store(true);
    scanThread_ = std::thread([this, folders, refresh] {
        auto paths = host_.findAudioUnits();
        for (const auto& folder : folders)
            paths.addArray(host_.findPluginFiles(juce::File(folder)));
        paths.removeDuplicates(false);
        if (refresh)
            catalog_.forgetAll();
        const auto scanner = pluginScannerExecutable(juce::File::getSpecialLocation(juce::File::currentExecutableFile));
        catalog_.rescan(scanner, paths,
            2, PluginCatalog::kDefaultTimeoutMs, [this](const auto&, int done, int total) {
                scanDone_.store(done);
                scanTotal_.store(total);
            }, &cancelScan_);
        catalog_.save(folder_.getChildFile("plugins.xml"));
        scanning_.store(false);
    });
}
void MacMixerModel::rescanOne(const juce::String& path)
{
    if (scanning_.load())
        return;
    stopScan();
    cancelScan_.store(false);
    singlePath_ = path;
    singleStarted_ = juce::Time::getMillisecondCounterHiRes() * 0.001;
    scanning_.store(true);
    scanThread_ = std::thread([this, path] {
        const auto scanner = pluginScannerExecutable(juce::File::getSpecialLocation(juce::File::currentExecutableFile));
        auto e = PluginCatalog::scanInChildProcess(scanner,
            path, PluginCatalog::kDefaultTimeoutMs, {}, {}, &cancelScan_);
        if (!cancelScan_.load()) {
            catalog_.put(e);
            catalog_.save(folder_.getChildFile("plugins.xml"));
        }
        scanning_.store(false);
    });
}
ui::SingleScan MacMixerModel::singleScan()
{
    ui::SingleScan view;
    if (singlePath_.isEmpty())
        return view;
    view.file = scanSourceName(singlePath_);
    view.running = scanning_.load();
    view.seconds = juce::Time::getMillisecondCounterHiRes() * 0.001 - singleStarted_;
    if (!view.running) {
        view.result = ui::ja(cancelScan_.load() ? "やめました" : "調べ終わりました");
        for (const auto& e : catalog_.entries())
            if (e.path == singlePath_) {
                view.count = static_cast<int>(e.plugins.size());
                if (!cancelScan_.load() && e.failure.isNotEmpty()) {
                    view.failed = true;
                    view.result = lang::tr(e.failure);
                }
                break;
            }
    }
    return view;
}

} // namespace unleashing
