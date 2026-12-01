#include "MacMixerModel.h"

namespace unleashing {

std::vector<ui::SendInfo> MacMixerModel::sends()
{
    std::vector<ui::SendInfo> result;
    for (int i : controller_.slotOrder()) {
        const auto& send = controller_.send(i);
        result.push_back({i, send.name, send.kind, send.fromVoice, send.fromSlot});
    }
    return result;
}

void MacMixerModel::addSlot(int kind)
{
    if (kind == SlotSend || kind == SlotInput || kind == SlotPad || kind == SlotJukebox || (kind == SlotApp && supportsPcAudio()))
        controller_.addSlot(kind);
}
void MacMixerModel::moveSlotColumn(int slot, int position) { controller_.moveSlotColumn(slot, position); }
void MacMixerModel::removeSend(int slot)
{
    for (const auto& plugin : controller_.slots(sendColumn(slot)))
        pluginWindows_.erase(plugin);
    controller_.removeSend(slot);
}
void MacMixerModel::renameSend(int slot, const juce::String& name) { controller_.renameSend(slot, name); }

ui::SettingsChoice MacMixerModel::slotInputs(int slot)
{
    const auto& send = controller_.send(slot);
    ui::SettingsChoice result{{ui::ja("なし")}, 0};
    const auto append = [&](const juce::String& text, int channel, bool stereo) {
        if (send.asioChannel == channel && send.asioStereo == stereo && send.asioDriver == deviceName_)
            result.selected = result.items.size();
        result.items.add(text);
    };
    for (int channel = 0; channel < inputNames_.size(); ++channel)
        append(inputNames_[channel], channel, false);
    for (int channel = 0; channel + 1 < inputNames_.size(); ++channel)
        append(inputNames_[channel] + " / " + inputNames_[channel + 1], channel, true);
    return result;
}

void MacMixerModel::selectSlotInput(int slot, int index)
{
    const int n = inputNames_.size();
    if (index < 0 || index >= std::max(1, 2 * n))
        return;
    const bool stereo = index > n;
    controller_.setSlotInputAsio(slot, index - 1 - (stereo ? n : 0), stereo, deviceName_);
}

juce::String MacMixerModel::slotInputProblem(int slot)
{
    const auto& send = controller_.send(slot);
    if (send.usesWindowsInput() || (send.asioChannel >= 0 && slotInputs(slot).selected == 0))
        return ui::ja("入力が見つかりません");
    return {};
}

void MacMixerModel::setSlotTrimMs(int slot, int ms)
{
    controller_.setSlotTrim(slot, ms);
    applySlots();
}

void MacMixerModel::applySlots()
{
    for (int i = 0; i < kMaxSends; ++i) {
        const auto index = static_cast<size_t>(i);
        const auto& send = controller_.send(i);
        const bool isPad = send.exists && send.kind == SlotPad;
        const bool input = send.exists && send.kind == SlotInput && !send.usesWindowsInput() && send.asioDriver == deviceName_;
        const int channel = input && send.asioChannel >= 0 && juce::isPositiveAndBelow(send.asioChannel + (send.asioStereo ? 1 : 0), inputNames_.size())
            ? send.asioChannel : -1;
        const InputRoute route{channel, channel >= 0 && send.asioStereo};
        params().slotWindows[index].store(false);
        if (inputRoutes_[index].exchange(route) != route)
            params().slotSourceSerial[index].fetch_add(1);
        params().slotTrim[index].store(channel >= 0 ? juce::roundToInt(send.trimMs * rate_ / 1000.0) : 0);
        params().slotDest[index].store(MixerEngine::kDestStream);
        engine().pads(i).setOverlap(isPad && send.padOverlap);
        for (int pad = 0; pad < PadPlayer::kPads; ++pad)
            padBank_.setFile(i, pad, isPad ? send.padFiles[static_cast<size_t>(pad)] : juce::String());
    }
    params().bgmDest.store(MixerEngine::kDestStream);
    if (!supportsPcAudio())
        params().bgmAuto.store(false);
}

ui::PadView MacMixerModel::padView(int slot, int pad)
{
    const auto info = padBank_.info(slot, pad);
    return {info.path, info.problem, engine().pads(slot).playing(pad), {}, matchLoudness() ? info.hint : juce::String(), {}};
}

void MacMixerModel::setPadFile(int slot, int pad, const juce::String& path)
{
    if (padBank_.info(slot, pad).path == path)
        padBank_.reload(slot, pad);
    else {
        controller_.setPadFile(slot, pad, path);
        applySlots();
    }
}
void MacMixerModel::togglePad(int slot, int pad) { engine().pads(slot).toggle(pad); }
bool MacMixerModel::padOverlap(int slot) { return controller_.send(slot).padOverlap; }
void MacMixerModel::setPadOverlap(int slot, bool overlap)
{
    controller_.setPadOverlap(slot, overlap);
    engine().pads(slot).setOverlap(overlap);
}

ui::SongView MacMixerModel::songView(int row)
{
    ui::SongView view;
    view.path = controller_.songs()[static_cast<size_t>(row)];
    const auto status = bgmReader_.songStatus(row);
    if (status == BgmReader::Status::Missing)
        view.problem = ui::ja("見つかりません");
    else if (status == BgmReader::Status::Unreadable)
        view.problem = ui::ja("読めませんでした");
    view.current = bgmReader_.nowPlaying() == row;
    view.playing = view.current && params().bgmTransport.load() == BgmPlayer::Playing;
    if (view.playing && bgmReader_.measuringLoudness())
        view.note = ui::ja("大きさを測っています");
    return view;
}
void MacMixerModel::setSong(int row, const juce::String& path) { controller_.setSong(row, path); }
void MacMixerModel::jumpToSong(int row)
{
    if (controller_.songs()[static_cast<size_t>(row)].isNotEmpty()) {
        bgmReader_.jumpTo(row);
        params().bgmTransport.store(BgmPlayer::Playing);
    }
}
void MacMixerModel::nextSong() { bgmReader_.next(); }
void MacMixerModel::previousSong() { bgmReader_.previous(); }
void MacMixerModel::setBgmTransport(int transport)
{
    const auto& songs = controller_.songs();
    if (transport != BgmPlayer::Stopped && std::none_of(songs.begin(), songs.end(), [](const auto& s) { return s.isNotEmpty(); }))
        return;
    if (transport == BgmPlayer::Playing)
        bgmReader_.recheck();
    params().bgmTransport.store(transport);
}

void MacMixerModel::songsChanged(bool replaced)
{
    const auto& songs = controller_.songs();
    const bool changed = songs != lastSongs_;
    const bool any = std::any_of(songs.begin(), songs.end(), [](const auto& song) { return song.isNotEmpty(); });
    auto& p = params();
    if ((replaced && changed) || !any)
        p.bgmTransport.store(BgmPlayer::Stopped);
    lastSongs_ = songs;
    bgmReader_.setSongs(songs);
    for (const auto& path : songs)
        loudnessScanner_.request(path);
    if (running_.load() && changed && any && p.bgmAuto.load() && p.okeMute.load()
        && p.bgmTransport.load() == BgmPlayer::Stopped) {
        if (p.onBreak.load())
            bgmStartAfterBreak_ = true;
        else
            setBgmTransport(BgmPlayer::Playing);
    }
}

ui::RecorderView MacMixerModel::recorder()
{
    const auto t = tape_.view();
    return {t.state, t.position, t.length, t.saved, t.gap, t.problem, t.saving, t.saveProgress};
}
void MacMixerModel::recorderRecord() { tape_.record(); }
juce::String MacMixerModel::recorderSave(const juce::File& file)
{
    tape_.save(file);
    if (tape_.view().saving) {
        lastRecording_ = file;
        setRecordingSaveFolder(file.getParentDirectory());
    }
    return {};
}

ui::LoudnessView MacMixerModel::loudness()
{
    const auto l = engine().loudness();
    return {l.momentary, l.shortTerm, l.integrated, l.seconds};
}
void MacMixerModel::startSoundCheck()
{
    checkRun_ = params().soundCheckRun.fetch_add(1) + 1;
    params().soundCheckOn.store(true);
}
ui::SoundCheckView MacMixerModel::soundCheck()
{
    const auto c = engine().soundCheck();
    return {c.run == checkRun_, c.seconds, c.voicedSeconds,
        c.integrated[MixerEngine::CheckStream], c.shortTerm[MixerEngine::CheckStream],
        c.integrated[MixerEngine::CheckVoice], c.shortTerm[MixerEngine::CheckVoice],
        c.integrated[MixerEngine::CheckOther], c.integrated[MixerEngine::CheckPre], c.shortTerm[MixerEngine::CheckPre]};
}
ui::AutoGainView MacMixerModel::autoGain()
{
    const auto a = engine().autoGainState();
    return {a.db, a.guarding};
}
void MacMixerModel::startAutoGainMeasure()
{
    autoRun_ = params().autoGainMeasureRun.fetch_add(1) + 1;
    params().autoGainMeasureOn.store(true);
}
ui::AutoGainMeasureView MacMixerModel::autoGainMeasure()
{
    const auto a = engine().autoGainState();
    return {a.measureRun == autoRun_, a.measureSeconds, a.measureIntegrated, a.measureShort};
}

} // namespace unleashing
