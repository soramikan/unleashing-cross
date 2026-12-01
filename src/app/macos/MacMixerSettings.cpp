#include "MacMixerModel.h"

namespace unleashing {

juce::File MacMixerModel::dataFolder(const juce::StringArray& args)
{
    const int option = args.indexOf("--data");
    if (option >= 0 && args[option + 1].isNotEmpty())
        return juce::File::getCurrentWorkingDirectory().getChildFile(args[option + 1]);
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("Application Support/Unleashing Cross");
}

void MacMixerModel::loadSettings()
{
    language_ = lang::fromWindows();
    const auto file = folder_.getChildFile("settings.xml");
    settingsLocked_ = file.isDirectory() || !MixerController::fileCanBeOpened(file);
    auto xml = settingsLocked_ ? nullptr : MixerController::readCompleteXml(file, "SETTINGS");
    settingsReadable_ = xml != nullptr;
    if (xml == nullptr) {
        if (!settingsLocked_ && file.existsAsFile()) {
            const auto copy = folder_.getNonexistentChildFile("settings.broken", ".xml", false);
            settingsLocked_ = !file.copyFileTo(copy);
        }
        xml = MixerController::readCompleteXml(folder_.getChildFile("settings.backup.xml"), "SETTINGS");
    }
    if (settingsLocked_)
        settingsError_ = ui::ja("保存できませんでした");
    if (xml == nullptr)
        return;
    lang::parse(xml->getStringAttribute(lang::kSettingsAttribute), language_);
    skinId_ = xml->getStringAttribute("skin", "classic");
    savedDevice_ = xml->getStringAttribute("device");
    savedInput_ = xml->getStringAttribute("input");
    savedRight_ = xml->getStringAttribute("rightInput");
    stereoVoice_.store(xml->getBoolAttribute("stereoInput"));
    savedExtra_ = xml->getStringAttribute("extraOutput");
    params().phonesHeard.store(!xml->getBoolAttribute("phonesNone"));
    requestedRate_ = xml->getDoubleAttribute("rate");
    if (!std::isfinite(requestedRate_) || requestedRate_ < 8000.0 || requestedRate_ > 768000.0)
        requestedRate_ = 0.0;
    scale_ = xml->getDoubleAttribute("scale");
    if (!(scale_ >= 0.5 && scale_ <= 1.5))
        scale_ = 0.0;
    alwaysOnTop_ = xml->getBoolAttribute("alwaysOnTop");
    translucent_ = xml->getBoolAttribute("translucent");
    chime_ = xml->getBoolAttribute("muteAlertChime", true);
    params().extraVoiceOnly.store(xml->getBoolAttribute("extraVoiceOnly"));
    params().matchLoudness.store(xml->getBoolAttribute("matchLoudness", true));
    const auto readPath = [&](const char* key) {
        const auto path = xml->getStringAttribute(key);
        return juce::File::isAbsolutePath(path) ? juce::File(path) : juce::File();
    };
    tapeFolder_ = readPath("recordingFolder");
    lastTapeFolder_ = readPath("lastTapeFolder");
    saveFolder_ = readPath("saveFolder");
    lastRecording_ = readPath("lastRecording");
    for (const auto* child : xml->getChildWithTagNameIterator("VST_FOLDER")) {
        const auto path = child->getStringAttribute("path");
        if (juce::File::isAbsolutePath(path))
            vstFolders_.addIfNotAlreadyThere(path);
    }
}

void MacMixerModel::saveSettings()
{
    juce::XmlElement xml("SETTINGS");
    xml.setAttribute(lang::kSettingsAttribute, lang::codeOf(language_));
    xml.setAttribute("skin", skinId_);
    xml.setAttribute("device", savedDevice_);
    xml.setAttribute("input", savedInput_);
    xml.setAttribute("rightInput", savedRight_);
    xml.setAttribute("stereoInput", stereoVoice_.load());
    xml.setAttribute("extraOutput", savedExtra_);
    xml.setAttribute("phonesNone", !params().phonesHeard.load());
    xml.setAttribute("rate", requestedRate_);
    xml.setAttribute("scale", scale_);
    xml.setAttribute("alwaysOnTop", alwaysOnTop_);
    xml.setAttribute("translucent", translucent_);
    xml.setAttribute("muteAlertChime", chime_);
    xml.setAttribute("extraVoiceOnly", params().extraVoiceOnly.load());
    xml.setAttribute("matchLoudness", matchLoudness());
    xml.setAttribute("recordingFolder", tapeFolder_.getFullPathName());
    xml.setAttribute("lastTapeFolder", lastTapeFolder_.getFullPathName());
    xml.setAttribute("saveFolder", saveFolder_.getFullPathName());
    xml.setAttribute("lastRecording", lastRecording_.getFullPathName());
    for (const auto& path : vstFolders_)
        xml.createNewChildElement("VST_FOLDER")->setAttribute("path", path);
    if (settingsLocked_)
        return;
    const auto file = folder_.getChildFile("settings.xml");
    const auto text = xml.toString();
    const auto hash = text.hashCode64();
    auto& writer = controller_.saveWriter();
    if (settingsSubmittedHash_ == hash && (writer.busyWith(file) || file.existsAsFile()))
        return;
    writer.submit({file, text, settingsReadable_ ? folder_.getChildFile("settings.backup.xml") : juce::File(), hash});
    settingsSubmittedHash_ = hash;
}

bool MacMixerModel::isFolded(int id) { return controller_.isFolded(id); }
void MacMixerModel::setFolded(int id, bool folded) { controller_.setFolded(id, folded); }

ui::SaveInfo MacMixerModel::saves()
{
    return {controller_.saveNames(), controller_.currentSave(), controller_.isSaveModified()};
}
void MacMixerModel::refreshSaves() { controller_.refreshSaves(); }
bool MacMixerModel::saveCurrent() { return controller_.saveCurrent(); }
bool MacMixerModel::saveAs(const juce::String& name) { return controller_.saveAs(name); }
bool MacMixerModel::renameSave(const juce::String& name) { return controller_.renameSave(name); }
bool MacMixerModel::deleteSave() { return controller_.deleteSave(); }
bool MacMixerModel::switchSave(const juce::String& name)
{
    if (!controller_.canReadSave(name))
        return false;
    closePluginWindows();
    keepBreakBeforeSwitch();
    if (!controller_.switchSave(name))
        return false;
    if (const auto mutes = controller_.takeSwitchMutes()) {
        std::array<bool, kMaxSends> exists{};
        for (int i = 0; i < kMaxSends; ++i)
            exists[static_cast<size_t>(i)] = controller_.send(i).exists;
        applySwitchedMutes(*mutes, exists);
    }
    return true;
}

bool MacMixerModel::backupSettings(const juce::File& file) { return controller_.writeBackup(file, ui::kAppVersion); }
ui::BackupInfo MacMixerModel::readBackup(const juce::File& file)
{
    const auto xml = MixerController::readBackupXml(file);
    if (xml == nullptr)
        return {};
    const auto version = xml->getStringAttribute("backupVersion");
    return {true, xml->getStringAttribute("backupName"), version,
            version.isNotEmpty() && ui::compareVersions(version, ui::kAppVersion) > 0};
}
bool MacMixerModel::installBackup(const juce::File& file, const juce::String& name)
{
    MixerController::BackupInstallReport report;
    if (!controller_.installBackup(file, name, &report))
        return false;
    if (!report.refusedPlugins.isEmpty())
        error_ = ui::ja("読み込めませんでした") + ": " + report.refusedPlugins.joinIntoString(", ");
    return true;
}

void MacMixerModel::setLanguageChoice(int choice)
{
    if (juce::isPositiveAndBelow(choice, 3)) {
        language_ = static_cast<lang::Lang>(choice);
        saveSettings();
    }
}
void MacMixerModel::setSkin(int index)
{
    if (juce::isPositiveAndBelow(index, ui::skinCount())) {
        skinId_ = ui::skinId(index);
        saveSettings();
    }
}
ui::SkinImport MacMixerModel::importSkin(const juce::File& file, bool overwrite)
{
    return ui::importSkinInto(folder_.getChildFile("skins"), file, overwrite);
}
bool MacMixerModel::removeSkin(int index)
{
    const bool active = skin() == index;
    if (!ui::removeImportedSkin(folder_.getChildFile("skins"), index))
        return false;
    if (active)
        setSkin(ui::skinIndexOf("default"));
    return true;
}

double MacMixerModel::displayScale() { return scale_; }
void MacMixerModel::setDisplayScale(double scale)
{
    scale_ = scale;
    saveSettings();
    if (onWindowSettings)
        onWindowSettings();
}
void MacMixerModel::setAlwaysOnTop(bool on)
{
    alwaysOnTop_ = on;
    for (auto& [slot, window] : pluginWindows_)
        window->setAlwaysOnTop(on);
    saveSettings();
    if (onWindowSettings)
        onWindowSettings();
}
void MacMixerModel::setTranslucent(bool on)
{
    translucent_ = on;
    saveSettings();
    if (onWindowSettings)
        onWindowSettings();
}

juce::String MacMixerModel::recordingFolder()
{
    return (tapeFolder_ == juce::File() ? folder_.getChildFile("recording") : tapeFolder_).getFullPathName();
}
void MacMixerModel::setRecordingFolder(const juce::File& folder)
{
    tapeFolder_ = folder;
    tape_.setFolder(juce::File(recordingFolder()));
    saveSettings();
}
juce::String MacMixerModel::recordingSaveFolder()
{
    return (saveFolder_ == juce::File() ? juce::File::getSpecialLocation(juce::File::userMusicDirectory) : saveFolder_).getFullPathName();
}
void MacMixerModel::setRecordingSaveFolder(const juce::File& folder)
{
    if (folder == juce::File(recordingFolder()))
        return;
    saveFolder_ = folder;
    saveSettings();
}
void MacMixerModel::openRecordingSaveFolder()
{
    const juce::File folder(recordingSaveFolder());
    if (lastRecording_.getParentDirectory() == folder && lastRecording_.existsAsFile())
        lastRecording_.revealToUser();
    else
        folder.startAsProcess();
}
void MacMixerModel::setMuteAlertChime(bool on) { chime_ = on; saveSettings(); }
void MacMixerModel::setMatchLoudness(bool on) { params().matchLoudness.store(on); saveSettings(); }

} // namespace unleashing
