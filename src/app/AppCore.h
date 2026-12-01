// 本体の中心。ASIO・PC の音・VST・保存を束ねて、画面に窓口（MixerModel）を出す（仕様書 3.1・4.2・10・11 章）。
#pragma once

#include <JuceHeader.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "../core/AppsLag.h"
#include "DriverNames.h"
#include "../core/AudioWatchdog.h"
#include "../core/DropoutWarning.h"
#include "../core/DirectMeasure.h"
#include "../core/LatencyMeasure.h"
#include "../core/MixerEngine.h"
#include "BgmReader.h"
#include "LoudnessScan.h"
#include "TapeMachine.h"
#include "MicEndpoints.h"
#include "MicRelayWriter.h"
#include "MixerController.h"
#include "PadBank.h"
#include "PcApps.h"
#include "PcCapture.h"
#include "PcRender.h"
#include "PluginHost.h"
#include "ProcessWatch.h"
#include "SharedMapping.h"
#include "SweepPlayer.h"
#include "VstChain.h"
#include "StartupShortcut.h"
#include "VstWindow.h"
#include "KeyHook.h"
#include "ui/Controls.h"
#include "ui/MixerModel.h"

namespace unleashing {

class AppCore final : public ui::MixerModel, private juce::AudioIODeviceCallback, private juce::Timer {
public:
    // connectObs を false にすると OBS へ音を渡さない。耐久試験の音が開いている OBS へ届かないようにする。
    // allowMicRelay を false にするとマイクの橋（仕様書 8.5）の共有メモリへ書かない。確認用の本体の音が通話アプリのマイクへ混ざらないようにする（v0.34 の検査 2 回目）。
    // 作った後で決めると、コンストラクターの中の最初の applyExtraOutput が先に共有メモリを開いていた（v0.34 の検査 3 回目）
    explicit AppCore(const juce::File& dataFolder, bool connectObs = true, bool allowMicRelay = true)
        : folder_(dataFolder), controller_(*engine_, host_, dataFolder), thisExe_(juce::File::getSpecialLocation(juce::File::currentExecutableFile)), connectObs_(connectObs), micRelayAllowed_(allowMicRelay)
    {
        folder_.createDirectory();
        bgmReader_.setAheadSeconds(6.0);   // BGM の 5 秒のフェードアウトの間も前の曲が足りるように（仕様書 2.104）
        AppLog::instance().open(folder_.getChildFile("app.log"));
        removeOldTempFiles(folder_);
        // セーブデータの一時ファイルも。名前に _temp が付いたセーブデータは消さないように、拡張子で見る
        for (const auto& f : folder_.getChildFile("saves").findChildFiles(juce::File::findFiles, false, "*.xml.tmp"))
            f.deleteFile();
        loadSettings();
        ui::loadImportedSkins(skinsFolder());   // 読み込んだスキン（仕様書 2.69）。窓を作る前に並べる
        syncPcSource();
        controller_.setFirstPcSource(pcSourceNow(settings_.okeEndpointName));
        controller_.onPcSourceLoaded = [this](const MixerController::PcSource& source) { applyPcSource(source); };
        controller_.onSaveResult = [this](const SaveWriter::Result& r) { settingsSaved(r); };   // 仕様書 2.124
        // 前の版のセーブデータへ切り替えたら、前のセーブデータの再生先は待たない。待ったままだと、つながったときに開いていないセーブデータの再生先へ替わった（0.31 の検査）
        controller_.onPcSourceAbsent = [this] {
            waitingPcSource_.reset();
            syncPcSource();
        };
        // 見つからない再生先を待っていたセーブデータを開いたまま終わった。起動し直しても待ち続ける。
        // 待たないと、次の上書きでセーブデータの再生先が設定の値に替わった（0.31 の検査）
        controller_.onPcSourceAtStart = [this](const MixerController::PcSource& source) {
            // 直接から戻るのを待っていたときは、再生先が設定と同じでも待つ（切り替えのときと同じ条件）。
            // 設定を開けなかった回は初期値で動いているので、session の値を初期値で上書きしない。上書きすると次の起動で「直接」が消えた（0.31 の検査）
            if (settingsLocked_ || (!source.direct && source.endpoint.isNotEmpty() && (source.endpoint != settings_.okeEndpoint || settings_.okeDirect))) {
                waitingPcSource_ = source;
                syncPcSource();
                AppLog::instance().write("still waiting for the pc audio source of this save data: " + source.name);
            }
        };
        // 保存したときの場所に VST がないときは一覧から探す（仕様書 2.54）
        controller_.findMovedPlugin = [this](const juce::PluginDescription& wanted, juce::PluginDescription& found) {
            // 起動の直後はまだ一覧を読んでいないことがある。読んだ後は読み直さない。調べている途中の結果が消える（0.31）
            if (catalog_.isEmpty())
                catalog_.load(folder_.getChildFile("catalog.xml"));
            return catalog_.findMoved(wanted, found);
        };
        lastRun_ = controller_.marker().inspectLastRun();
        controller_.marker().markRunning(lastRun_.wasUnclean);
        asioType_.reset(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
        if (connectObs_)
            shared_.open();
        if (shared_.audio() != nullptr)
            obsOverrunsAtOpen_ = shared_.audio()->header.readerOverruns.load(std::memory_order_relaxed);
        engine_->params.okeDirect.store(settings_.okeDirect);
        capture_.setDirect(settings_.okeDirect);
        capture_.setHoldStamps(true);   // 「別の再生先から取る」でも Windows の時刻で読む（仕様書 2.129）
        capture_.setAppsOnly(appsOnlyNow());
        appsOnlyApplied_ = appsOnlyNow();
        capture_.start(engine_->pcInput());
        // アプリ毎の選択の揺れを測るときだけ、既定の再生デバイスの全部の音も受け取る（仕様書 2.83）
        appsRef_.setDirect(true);
        appsRef_.setActive(false);
        appsRef_.start(appsRefInput_);
        capture_.setEndpoint(settings_.okeEndpoint);
        // アプリ毎の選択（仕様書 2.55）。受け取るプロセスはこの係が探す
        pcAppsWatcher_.onTargets = [this](std::vector<AppStreamTarget> targets) { capture_.setAppTargets(std::move(targets)); };
        pcAppsWatcher_.start();
        sendPcAppTargets();
        // マイクの遅れは見込みの値で揃えるので、受け口の遅れを時間で変えない（0.30 の検査 D4）
        micInput_.setKeepTarget(true);
        // WASAPI で動かすときのマイク（仕様書 2.36）。ASIO のときは何もつながない
        micCapture_.setRecording(true);
        micCapture_.setActive(false);
        micCapture_.setEndpoint(settings_.wasapiInput);
        micCapture_.start(micInput_);
        controller_.onSongsChanged = [this](bool replaced) { songsChanged(replaced); };
        controller_.onSlotsChanged = [this] { applySlots(); };
        controller_.mutesToKeep = [this] { return mutesToKeep(); };
        pcRender_.start();
        applyExtraOutput();
        applyPhones();
        startHotkey();
        applyMuteKeys();
        startScan();
    }

    ~AppCore() override { shutDown(); }

    const CrashMarker::LastRun& lastRun() const { return lastRun_; }

    std::function<void(double)> onDisplayScaleChanged;

    // 最初に 1 回呼ぶ。safeMode なら VST を読み込まずに開く（仕様書 9.4）
    bool hasStarted() const { return started_; }

    void startUp(bool safeMode)
    {
        controller_.marker().clearReason();   // 案内に答えた後
        // ここから画面のスレッドを見張る（前回の案内を待っている間は見張らない）
        HangWatch::instance().start();
        // Waves の新しい版は、exe の場所に英数字以外があると本来の画面を出せない（仕様書 2.58）。場所そのものはユーザー名が入るので書かない
        if (exeFolderHasNonAscii())
            AppLog::instance().write("the folder of this exe has non-ascii characters");
        const bool opened = useAsio_ && openDevice();
        // 前回が途中で終わっていたら、そのテープを読める形にする（仕様書 2.49）
        tape_.start(recordingFolderNow(), settings_.lastTapeFolder.isNotEmpty() ? juce::File(settings_.lastTapeFolder) : juce::File());
        const auto loadReport = controller_.load(safeMode ? MixerController::LoadMode::Safe : MixerController::LoadMode::Load);
        if (loadReport.usedBackup)
            AppLog::instance().write(loadReport.ok ? "session.xml could not be read, opened the backup" : "session.xml and the backup could not be read, starting empty");
        logKeptMutes();
        syncVoiceInputs();
        // 読み込むときにこの形式で準備したので、動き出すときに準備し直さない
        preparedRate_ = rate_;
        preparedBlock_ = block_;
        if (opened)
            startDevice();
        startTimerHz(10);
        started_ = true;
    }

    // 機材を開かずに動かす（起動と終了だけを確かめるとき。前回 ASIO を開く途中で落ちたときの「ASIO を開かずに開く」も）
    void disableAsio() { useAsio_ = false; }
    MixerEngine::LatencyInfo latencyInfoForTest() const { return engine_->latencyInfo(); }
    void reopenForTest() { reopen(); }
    int pcAppStreamsForTest() const { return capture_.appStreamCount(); }
    bool appColumnLiveForTest(int slot) const { return juce::isPositiveAndBelow(slot, kMaxSends) && appPull_[static_cast<size_t>(slot)].load() != nullptr; }   // 音のスレッドが読む受け取りがある

    void shutDown()
    {
        if (down_)
            return;
        down_ = true;
        alive_->store(false);
        stopTimer();
        HangWatch::instance().beat();
        HangWatch::Doing doing("shutting down");
        windows_.clear();
        if (started_) {
            // VST が大きな中身でメモリを使い切るなど。終わりの片付けは止めない
            bool saved = false;
            try {
                saved = controller_.save();
            } catch (...) {
            }
            if (!saved)
                AppLog::instance().write("session could not be saved at exit");
        }
        saveSettings();
        // 保存の係の書き待ちを書き終えてから閉じる（仕様書 2.124）
        if (!controller_.flushSaves(15000))
            AppLog::instance().write("saving was still running at exit");
        closeDevice();
        tape_.shutDown(discardTape_);   // 機材を止めてから。録っている途中の音まで書く
        pcAppsWatcher_.stop();
        for (int i = 0; i < kMaxSends; ++i) {
            dropAppColumn(i);   // アプリの列の受け取りも止める（仕様書 2.114）
            dropWinColumn(i);   // 別の入力の Windows の入力デバイスも（仕様書 2.142）
        }
        capture_.stop();
        appsRef_.stop();
        micCapture_.stop();
        pcRender_.stop();
        for (auto& r : routeRenders_)
            r.stop();
        micWriter_.close();
        hotkey_.stop();
        padHotkeys_.stop();
        muteHotkeys_.stop();
        cancelScan_.store(true);
        singleCancel_.store(true);
        if (scanThread_.joinable())
            scanThread_.join();
        if (singleThread_.joinable())
            singleThread_.join();
        if (analysis_.joinable())
            analysis_.join();
        HangWatch::instance().stop();
        // 前回の案内に答えずに閉じたら、次の起動でもう一度聞く。ここで印を消すと、落ちた VST をそのまま読み込んでしまう（0.31・C7）
        if (started_ || !lastRun_.wasUnclean)
            controller_.marker().markCleanExit();
    }

    double initialDisplayScale() const { return settings_.scale; }

    // --- 耐久試験の窓口。ふだんは使わない --------------------------------------------
    // 機材の代わりを使う
    std::function<juce::AudioIODevice*()> deviceFactoryForTest;
    // マイクの代わりに雑音の塊を入れる。ヘッドホンへは出さないので聞こえない
    void setTestSignal(bool on) { testSignal_.store(on); }

    struct Health {
        long long blocks = 0;
        long long overruns = 0;
        long long pcUnderruns = 0;
        long long pcOverflows = 0;
        long long bgmUnderruns = 0;
        bool stalled = false;
        bool deviceOpen = false;
        int vstCount = 0;
        juce::String problem;
        // WASAPI のとき（仕様書 2.36）
        bool wasapi = false;
        long long micUnderruns = 0;
        long long micOverflows = 0;
        double micTargetMs = 0.0;
        bool micConnected = false;
        bool excludingSelf = false;
    };

    // 曲を読み終えて音が用意できたか
    bool engineBgmReady() { return bgmReader_.status() == BgmReader::Status::Ready && engine_->bgm().buffered() > 0; }

    Health health()
    {
        Health h;
        h.blocks = processedBlocks_.load();
        h.overruns = overruns_.load();
        const auto pc = engine_->pcInput().stats();
        h.pcUnderruns = pc.underruns;
        h.pcOverflows = pc.overflows;
        h.bgmUnderruns = engine_->bgm().underruns();
        h.stalled = stallProblem_.isNotEmpty();
        h.deviceOpen = device_ != nullptr && device_->isOpen();
        h.wasapi = wasapiActive_.load();
        if (h.wasapi) {
            const auto mic = micInput_.stats();
            h.micUnderruns = mic.underruns;
            h.micOverflows = mic.overflows;
            h.micTargetMs = mic.targetMs;
            h.micConnected = micCapture_.status() == PcCapture::Status::Connected;
        }
        h.excludingSelf = capture_.excludingSelf();
        for (int c = 0; c < kColumnCount; ++c)
            h.vstCount += static_cast<int>(controller_.slots(static_cast<Column>(c)).size());
        h.problem = problem();
        return h;
    }

    // --- MixerModel ---------------------------------------------------------

    MixerEngine::Params& params() override { return engine_->params; }

    ui::MeterPeaks readMeters() override
    {
        ui::MeterPeaks m;
        for (size_t s = 0; s < m.voice.size(); ++s) {
            m.voiceIn[s] = engine_->meterVoiceIn[s].readAndReset();
            m.voice[s] = engine_->meterVoice[s].readAndReset();
            m.voiceRight[s] = engine_->meterVoiceRight[s].readAndReset();
        }
        for (size_t i = 0; i < m.sendL.size(); ++i) {
            m.sendL[i] = engine_->meterSendL[i].readAndReset();
            m.sendR[i] = engine_->meterSendR[i].readAndReset();
            m.slotIn[i] = engine_->meterSlotIn[i].readAndReset();
        }
        m.bgmL = engine_->meterBgmL.readAndReset();
        m.bgmR = engine_->meterBgmR.readAndReset();
        m.okeL = engine_->meterOkeL.readAndReset();
        m.okeR = engine_->meterOkeR.readAndReset();
        m.masterL = engine_->meterMasterL.readAndReset();
        m.masterR = engine_->meterMasterR.readAndReset();
        return m;
    }

    ui::TopInfo topInfo() override
    {
        ui::TopInfo t;
        t.driver = settings_.driver;
        t.wasapi = isWasapi();
        t.obsConnected = obsConnected_;
        t.problem = problem();
        if (device_ != nullptr && device_->isOpen() && rate_ > 0.0)
            t.format = ui::formatSampleRate(rate_) + ui::ja("・") + juce::String(block_) + ui::ja(" サンプル");
        if (scanning_.load(std::memory_order_relaxed)) {
            const int total = scanTotal_.load(std::memory_order_relaxed);
            t.notice = ui::ja("VST を調べています");
            if (total > 0)
                t.notice += " " + juce::String(scanDone_.load(std::memory_order_relaxed)) + " / " + juce::String(total);
            if (const auto note = scanNote(); note.isNotEmpty())
                t.notice += ui::ja("・") + note;
        }
        if (t.notice.isEmpty() && engine_->delayOverLimit())
            t.notice = ui::ja("揃えるのに要る遅れが 2 秒を超えました。超えた分は揃いません。VST の遅れを確かめてください");
        // 映像と揃えられない分（仕様書 2.84）。2 秒を超えたときの知らせを先に出す
        if (t.notice.isEmpty()) {
            const auto lag = videoLag();
            if (lag.ms >= kVideoLagNoticeMs) {
                const auto n = juce::String(juce::roundToInt(lag.ms));
                t.notice = lag.obs ? ui::ja("OBS の音声バッファの設定で、配信の音が映像より ") + n + ui::ja(" ms 遅れます")
                                   : ui::ja("配信の音が映像より ") + n + ui::ja(" ms 遅れます。VST の遅れを減らしてください");
            }
        }
        return t;
    }

    // 設定の「詳しい情報」（仕様書 10.7）。メインの画面には出さない数字をまとめる
    // 映像と揃えられない分（仕様書 6.4・2.84）。本体の上限（200 ms）を超えた分と、OBS の設定で決まる上限を超えた分を足す。
    // obs は OBS の設定が上限を決めているとき
    struct VideoLag {
        double ms = 0.0;
        bool obs = false;
    };
    static constexpr double kVideoLagNoticeMs = 5.0;
    VideoLag videoLag() const
    {
        const auto i = engine_->latencyInfo();
        VideoLag lag;
        lag.ms = std::max(0.0, i.xOverCapMs);
        if (obsConnected_ && shared_.audio() != nullptr) {
            const double cap = shared_.audio()->header.readerXCapMicros.load(std::memory_order_relaxed) / 1000.0;
            const double obsOver = i.xMs - cap;
            if (obsOver > 0.0) {
                lag.ms += obsOver;
                // VST の遅れも上限を超えているときは VST の言葉にする。OBS のせいにすると減らす手がかりがなくなる（検査）
                lag.obs = obsOver >= kVideoLagNoticeMs && i.xOverCapMs < kVideoLagNoticeMs;
            }
        }
        return lag;
    }

    // --- アプリ毎の選択の揺れを戻す（仕様書 2.83）--------------------------------------
    // 選んだアプリの音は、張り替えるたびに ±5〜10 ms 動き、張り替えの間にも遅れていく（2.55）。
    // 既定の再生デバイスの全部の音（6.7 の読み方で時刻が合う）と中身で比べて、本当のずれを測って揃える位置を直す
    static constexpr double kAppsMeasureSeconds = 2.0;
    static constexpr double kAppsSettleSeconds = 4.0;       // 全部の音の受け取りが Bp を決め終えるまで（6.7 の 3 秒＋余裕）
    static constexpr double kAppsThresholdSeconds = 0.002;  // これより大きくずれたら直す
    static constexpr double kAppsAgreeSeconds = 0.001;      // 2 回続けてこの幅に入ったら本物のずれとみなす
    static constexpr double kAppsQuietSeconds = 0.3;        // PC の音が途切れている間に直す
    static constexpr double kAppsWaitSeconds = 1.0;         // 途切れなければこの後にクロスフェードで直す
    static constexpr double kAppsVoiceWaitSeconds = 8.0;    // 声の側が動くときに、声の切れ目を待つ長さ

    void updateAppsDrift(double now)
    {
        const bool wanted = settings_.okeDirect && appsOnlyNow() && measureStage_ == MeasureStage::Idle && device_ != nullptr && running_.load();
        if (wanted != appsRefLive_.load()) {
            appsRefLive_.store(wanted);
            appsRef_.setActive(wanted);
            appsLag_.clear();
            appsHaveLast_ = false;
            appsPendingSince_ = -1.0;
            appsRefSince_ = now;
            if (!wanted)
                setAppsDrift(0.0, "off");
        }
        if (!wanted)
            return;
        // つながってから Bp が決まるまでは測らない
        if (appsRef_.status() != PcCapture::Status::Connected) {
            appsRefSince_ = now;
            appsLag_.clear();
            return;
        }
        // 両方が Windows の時刻で読めていて、Bp が決まってから測る。見込みの値のまま比べると、その外れを揺れと間違える（検査）
        const auto refStats = appsRefInput_.stats();
        const auto mainStats = engine_->pcInput().stats();
        const bool timed = refStats.stamped && refStats.holdSet && mainStats.holdSet;
        if (timed && now - appsRefSince_ >= kAppsSettleSeconds && now - appsLastMeasure_ >= kAppsMeasureSeconds) {
            appsLastMeasure_ = now;
            // 両方が時刻どおりに読めていれば、選んだアプリの音は全部の音より Bp の差だけ遅れて並ぶ。それより遅れた分が揺れ
            const double expected = (engine_->pcInput().bufferedOutputSamples() - appsRefInput_.bufferedOutputSamples()) / rate_;
            const auto r = appsLag_.measure(expected);
            if (r.ok) {
                const double drift = r.lagSeconds - expected;
                if (appsHaveLast_ && std::abs(drift - appsLastDrift_) <= kAppsAgreeSeconds && std::abs(drift - appsAppliedDrift_) > kAppsThresholdSeconds) {
                    if (appsPendingSince_ < 0.0)
                        appsPendingSince_ = now;
                    appsPendingDrift_ = 0.5 * (drift + appsLastDrift_);
                } else if (std::abs(drift - appsAppliedDrift_) <= kAppsThresholdSeconds) {
                    appsPendingSince_ = -1.0;   // 戻った。直さない
                }
                appsLastDrift_ = drift;
                appsHaveLast_ = true;
            }
        }
        if (appsPendingSince_ >= 0.0) {
            // 直すと動くのは、A が正なら PC の音の遅延 D、負なら声の側の遅延 W（6.2）。動く側が静かな間に直す。
            // 前は PC の音だけを見ていて、直接のときは W が動くことが多く、歌っている途中で声がクロスフェードで 2〜15 ms 跳んだ（検査・2026-11-12）
            const auto info = engine_->latencyInfo();
            const int aNow = info.d - info.w;
            const int aNew = aNow - (static_cast<int>(std::lround(appsPendingDrift_ * rate_)) - engine_->params.pcAppsDrift.load());
            const bool movesPc = std::max(aNow, 0) != std::max(aNew, 0);
            const bool movesVoice = std::max(-aNow, 0) != std::max(-aNew, 0);
            const bool pcQuiet = !movesPc || capture_.secondsSinceSound() >= kAppsQuietSeconds;
            const bool voiceQuiet = !movesVoice || engine_->voiceQuietSeconds() >= kAppsQuietSeconds;
            const bool quiet = pcQuiet && voiceQuiet;
            // 声は息つぎまで待つ。歌い続けていれば、長く待ってからクロスフェードで直す
            if (quiet || now - appsPendingSince_ >= (movesVoice ? kAppsVoiceWaitSeconds : kAppsWaitSeconds)) {
                setAppsDrift(appsPendingDrift_, quiet ? "quiet" : "crossfade");
                appsPendingSince_ = -1.0;
            }
        }
    }

    void setAppsDrift(double seconds, const char* why)
    {
        appsAppliedDrift_ = seconds;
        const int samples = rate_ > 0.0 ? static_cast<int>(std::lround(seconds * rate_)) : 0;
        if (engine_->params.pcAppsDrift.exchange(samples) != samples)
            AppLog::instance().write("pc apps drift " + juce::String(seconds * 1000.0, 1) + " ms (" + why + ")");
    }

    std::vector<ui::DetailLine> details() override
    {
        std::vector<ui::DetailLine> out;
        const auto add = [&](const char* label, const juce::String& value) { out.push_back({ui::ja(label), value}); };
        const auto ms = [](double v) { return juce::String(v, 1) + " ms"; };
        if (device_ == nullptr || !device_->isOpen()) {
            add(isWasapi() ? "WASAPI" : "ASIO", ui::ja("開いていません"));
            return out;
        }
        const double rate = rate_;
        const auto i = engine_->latencyInfo();
        const auto toMs = [rate](int samples) { return samples * 1000.0 / rate; };
        add("サンプルレート", ui::formatSampleRate(rate));
        add("バッファ", juce::String(block_) + ui::ja(" サンプル"));
        if (wasapiActive_.load()) {
            // WASAPI のときの機材とマイクの受け取り（仕様書 2.36）
            const auto mic = micInput_.stats();
            add("再生デバイス", wasapiOpenedName_);
            add("録音デバイス", micCapture_.connectedName().isNotEmpty() ? micCapture_.connectedName() : ui::ja("つながっていません"));
            add("マイクのバッファ", ms(mic.targetMs));
            add("音切れ：マイク", juce::String(mic.underruns + mic.overflows) + ui::ja(" 回"));
            add("出力の往復（見込み）", ms(toMs(i.li + i.lo + i.k)));
            if (capture_.excludingSelf())
                add("PC の音", ui::ja("Unleashing の音を除いて受け取っています"));
        } else {
            add("ASIO の往復", ms(toMs(i.li + i.lo + i.k)));
            if (capture_.excludingSelf())
                add("PC の音", ui::ja("Unleashing の音を除いて受け取っています"));
        }
        add("PC の音に足している遅延", ms(toMs(i.d)));
        if (i.s > 0)
            add("センドに揃えて声に足している遅延", ms(toMs(i.s)));   // 仕様書 2.81
        add("BGM と効果音に足している遅延", ms(toMs(i.b)));          // 仕様書 2.82
        if (appsRefLive_.load())
            add("アプリ毎の選択のずれの直し", ms(appsAppliedDrift_ * 1000.0));   // 仕様書 2.83
        add("声に足している遅延", ms(toMs(i.w)));
        add("声の VST の遅延", ms(toMs(i.v)));
        add("PC の音の VST の遅延", ms(toMs(i.e)));
        add("配信の音の VST の遅延", ms(toMs(i.m)));
        add("リミッターの遅延", juce::String(toMs(engine_->limiter().latencySamples()), 2) + " ms");
        add("映像と揃えるために引く時間", ms(i.xMs));
        const double over = videoLag().ms;
        if (over >= 1.0)
            add("映像より遅れる分", ms(over));
        const auto pc = engine_->pcInput().stats();
        add("PC の音のバッファ", ms(pc.targetMs));
        if (settings_.okeDirect) {
            add("再生先", capture_.connectedName());
            if (appsOnlyNow()) {
                const int streams = capture_.appStreamCount();
                add("アプリ毎の選択", streams >= 0 ? ui::ja("受け取っている数 ") + juce::String(streams) + ui::ja("・遅れて捨てた音 ") + juce::String(capture_.appLateCount()) + ui::ja(" 回") : ui::ja("つないでいません"));
            }
            add("Windows の時刻", pc.stamped ? (pc.holdSet ? ms(pc.holdMs) + ui::ja("後に読む") : ui::ja("読めています")) : ui::ja("読めません（残量で揃えます）"));
            const auto it = settings_.directMeasured.find(directKey());
            add("揃え方", it != settings_.directMeasured.end() ? ui::ja("測った値（Windows から声まで ") + ms(toMs(it->second)) + ui::ja("）") : ui::ja("見込みの値（測ると機材に合わせられます）"));
        } else if (engine_->pcHeardDirect()) {
            // 「別の再生先から取る」で PC の音をモニターで聞いていない（仕様書 2.129）。受け取った再生先から直接聞いているとみなす
            add("再生先", capture_.connectedName());
            add("Windows の時刻", pc.stamped ? (pc.holdSet ? ms(pc.holdMs) + ui::ja("後に読む") : ui::ja("読めています")) : ui::ja("読めません（残量で揃えます）"));
            const auto it = settings_.directMeasured.find(directKey());
            add("揃え方", ui::ja("Windows から直接聞く形・") + (it != settings_.directMeasured.end() ? ui::ja("測った値（Windows から声まで ") + ms(toMs(it->second)) + ui::ja("）") : ui::ja("見込みの値（測ると機材に合わせられます）")));
        } else {
            add("揃え方", ui::ja("モニターで聞く形"));
        }
        add("微調整", ms(settings_.directTrimMs));
        if (isWasapi()) {
            const auto mic = micInput_.stats();
            add("マイクの受け口", mic.stamped && mic.holdSet ? ms(mic.holdMs) + ui::ja("（Windows の時刻で読んでいます）") : ms(mic.targetMs) + ui::ja("（残量で読んでいます）"));
        }
        if (engine_->delayOverLimit())
            add("揃えられない遅れ", ui::ja("2 秒を超えました"));
        add("負荷", juce::String(juce::roundToInt(loadPercent_)) + " %");
        const uint32_t obs = shared_.audio() != nullptr ? shared_.audio()->header.readerOverruns.load(std::memory_order_relaxed) - obsOverrunsAtOpen_ : 0u;
        add("音切れ：追いつけなかった", juce::String(lateBlocks_.load(std::memory_order_relaxed)) + ui::ja(" 回"));
        add("音切れ：ドライバーの知らせ", driverReports_ ? juce::String(driverDropouts_) + ui::ja(" 回") : ui::ja("知らせない機材です"));
        {
            // 処理が長かった回（仕様書 2.85）。1 回だけ長くても、音は途切れないことが多い
            juce::String slow = juce::String(overruns_.load(std::memory_order_relaxed)) + ui::ja(" 回");
            const double most = slowMostMs_.load(std::memory_order_relaxed);
            if (most > 0.0) {
                slow += ui::ja("・一番長い ") + ms(most);
                const auto name = controller_.pluginNameOfRow(slowMostRow_.load(std::memory_order_relaxed));
                if (name.isNotEmpty())
                    slow += ui::ja("（") + name + " " + ms(slowMostPluginMs_.load(std::memory_order_relaxed)) + ui::ja("）");
            }
            add("処理が長かった回", slow);
        }
        add("音切れ：PC の音", juce::String(pc.underruns + pc.overflows) + ui::ja(" 回"));
        add("音切れ：OBS", juce::String(obs) + ui::ja(" 回"));
        add("BGM の読み遅れ", juce::String(engine_->bgm().underruns()) + ui::ja(" 回"));
        if (settings_.extraEndpoint.isNotEmpty())
            add("音切れ：別の出力", juce::String(pcRender_.dropouts()) + ui::ja(" 回"));
        add("OBS", obsConnected_ ? ui::ja("接続中") : ui::ja("未接続"));
        for (int c = 0; c < kColumnCount; ++c)
            for (const auto& s : controller_.slots(static_cast<Column>(c)))
                out.push_back({s->description.name, ms(toMs(s->latencySamples()))});
        return out;
    }

    double directTrimMs() override { return settings_.directTrimMs; }

    void setDirectTrimMs(double value) override
    {
        settings_.directTrimMs = juce::jlimit(-kTrimLimitMs, kTrimLimitMs, value);
        saveSettings();
        updateDirectLatency();
    }

    void changed() override { controller_.markDirty(); }

    juce::StringArray drivers() override
    {
        asioType_->scanForDevices();
        auto names = asioType_->getDeviceNames();
        names.add(wasapiDriverName());   // ASIO のない機材でも使えるように（仕様書 2.36）
        return names;
    }

    // WASAPI で動かすときの機材の名前（仕様書 2.36）。設定にもこの名前で残す
    // 機材の一覧の名前（仕様書 2.36）。「Windows の音（WASAPI）」では分かりにくいので変えた（2026-11-08 ゆるいこ）
    static juce::String wasapiDriverName() { return drivernames::wasapi(); }   // 設定に残す名前。画面では訳す（2.145）
    // 前の名前。保存した設定を読むときだけ使う
    static juce::String oldWasapiDriverName() { return drivernames::oldWasapi(); }
    bool isWasapi() const { return settings_.driver == wasapiDriverName(); }

    // 選ぶ欄を開く直前に呼ぶ。WASAPI の録音デバイスと再生デバイスの一覧を読み直す
    void refreshDeviceLists() override
    {
        if (!isWasapi())
            return;
        recordingEndpoints_ = PcCapture::listEndpoints(eCapture);
        recordingDefault_ = PcCapture::currentDefaultEndpoint(eCapture);
        if (wasapiType_ != nullptr) {
            wasapiType_->scanForDevices();
            wasapiOutputs_ = wasapiType_->getDeviceNames(false);
        }
    }

    void selectDriver(const juce::String& name) override
    {
        // 「ASIO を開かずに開く」で起動していても、選んだら開く（仕様書 2.21）
        useAsio_ = true;
        // 同じ機材を選び直しただけなら、選んだ入力とヘッドホンの出力を消さない。音も切らない
        if (name == settings_.driver) {
            if (device_ == nullptr || !running_.load())
                reopen();
            return;
        }
        settings_.driver = name;
        deviceLost_ = false;   // 抜けた機材を待つのはやめる（最終チェック 1 回目の C4）
        applySlots();   // 別の機材では入力の列の番号の意味が違う
        settings_.outChannel = -1;   // 機種ごとに番号が違うので選び直してもらう
        // 覚えた名前も前の機材のもの（仕様書 2.146）
        settings_.outChannelName.clear();
        settings_.extraAsioChannelName.clear();
        settings_.voiceChannelName.clear();
        outNameAt_ = extraNameAt_ = voiceNameAt_ = -1;
        settings_.voiceChannel = 0;
        settings_.voiceChannelRight = -1;
        settings_.voiceStereo = false;
        // 覚えた番号も機種ごとに意味が違う。残すとセーブデータを切り替えたときに声が無音か別の入力になった（0.31 の検査）
        settings_.voiceJoinedChannel = -1;
        settings_.voiceJoinedStereo = false;
        settings_.voiceSplitLeft = -1;
        settings_.voiceSplitRight = -1;
        outChannel_.store(-1);
        voiceChannel_.store(0);
        voiceChannelRight_.store(-1);
        voiceStereo_.store(false);
        // ASIO の別の出力も機種ごとに番号が違う。Windows の再生デバイスはそのまま
        if (settings_.extraAsioChannel >= 0) {
            settings_.extraAsioChannel = -1;
            settings_.extraName.clear();
            applyExtraOutput();
        }
        saveSettings();
        reopen();
    }

    void showAsioPanel() override
    {
        // WASAPI のときは Windows のサウンドの設定を開く（仕様書 2.36）
        if (isWasapi()) {
            juce::Process::openDocument("control.exe", "mmsys.cpl");
            return;
        }
        if (device_ != nullptr && device_->hasControlPanel()) {
            // 窓を開いている間は呼び出しの中で時計が回る。止まりの開き直しで機材を消さないようにする（0.31・D1）
            runInsidePanel([this] { device_->showControlPanel(); });
        }
    }

    // 設定窓の呼び出しの間。頼まれた開き直しは窓を閉じた後でする。消すと機材の名前と動いている機材が違うままになった（0.31）
    void runInsidePanel(const std::function<void()>& panel)
    {
        inControlPanel_ = true;
        panel();
        inControlPanel_ = false;
        if (reopenAfterPanel_) {
            reopenAfterPanel_ = false;
            reopen(reopenAfterPanelRate_);
        }
    }

    ui::SettingsChoice voiceInputs(int strip) override { return listVoiceInputs(strip, true); }
    // 欄に出す 1 つだけ。画面が 1 秒に 5 回読むので一覧を作らない（最終チェック 1 回目の F4）
    ui::SettingsChoice voiceInputChosen(int strip) override { return listVoiceInputs(strip, false); }

    // all が偽のときは選んでいる項目の字だけ（items は 0 か 1 個）。字と選び方は一覧と同じ
    ui::SettingsChoice listVoiceInputs(int strip, bool all)
    {
        if (isWasapi())
            return wasapiVoiceInputs(strip, all);
        ui::SettingsChoice c;
        if (device_ == nullptr)
            return c;
        const auto names = device_->getInputChannelNames();
        const auto only = [&c](const juce::String& text) {
            c.items.add(text);
            c.selected = 0;
            return c;
        };
        if (engine_->params.voiceSplit.load()) {
            // 左右別は列ごとに 1 本ずつ選ぶ（仕様書 5.5）
            const int selected = strip == 0 ? settings_.voiceChannel : settings_.voiceChannelRight;
            if (!all)
                return juce::isPositiveAndBelow(selected, names.size()) ? only(names[selected]) : c;
            c.items = names;
            c.selected = selected;
            return c;
        }
        const int selected = settings_.voiceStereo ? names.size() + settings_.voiceChannel / 2 : settings_.voiceChannel;
        if (!all) {
            // 並びは「モノ」が names の数だけ、続いて 2 本ずつの「ステレオ」
            if (juce::isPositiveAndBelow(selected, names.size()))
                return only(names[selected] + ui::ja("（モノ）"));
            const int first = (selected - names.size()) * 2;
            if (selected >= names.size() && first + 1 < names.size())
                return only(names[first] + " + " + names[first + 1] + ui::ja("（ステレオ）"));
            return c;
        }
        for (const auto& n : names)
            c.items.add(n + ui::ja("（モノ）"));
        for (int i = 0; i + 1 < names.size(); i += 2)
            c.items.add(names[i] + " + " + names[i + 1] + ui::ja("（ステレオ）"));
        c.selected = selected;
        return c;
    }

    void selectVoiceInput(int strip, int index) override
    {
        if (isWasapi()) {
            selectWasapiVoiceInput(strip, index);
            return;
        }
        if (device_ == nullptr)
            return;
        if (engine_->params.voiceSplit.load()) {
            if (strip == 0)
                settings_.voiceChannel = index;
            else
                settings_.voiceChannelRight = index;
        } else {
            const int count = device_->getInputChannelNames().size();
            settings_.voiceStereo = index >= count;
            settings_.voiceChannel = settings_.voiceStereo ? (index - count) * 2 : index;
        }
        rememberChannelNames();
        publishVoiceInputs();
        saveSettings();
    }

    bool voiceHasTwoInputs() override { return settings_.voiceStereo || engine_->params.voiceSplit.load(); }
    bool voiceSplit() override { return engine_->params.voiceSplit.load(); }

    void setVoiceSplit(bool split) override
    {
        if (split == engine_->params.voiceSplit.load())
            return;
        if (!split)
            closeWindowsOf(Column::VoiceRight);
        AppLog::instance().write(split ? "voice split" : "voice joined");
        controller_.setVoiceSplit(split);
        syncVoiceInputs(VoiceSync::Hand);
        saveSettings();
    }

    // PC の音の流し方（仕様書 7.5）
    bool okeDirect() override { return settings_.okeDirect; }

    void setOkeDirect(bool direct) override
    {
        // 今と同じものを選び直しただけなら、セーブデータの再生先を待ち続ける。待ちを捨てると保存で再生先が替わった（0.31 の検査）
        const bool changed = direct != settings_.okeDirect;
        applyOkeDirect(direct);
        if (changed)
            pcSourceChosenByHand();
    }

    void applyOkeDirect(bool direct)
    {
        settings_.okeModeChosen = true;
        if (direct == settings_.okeDirect) {
            saveSettings();
            return;
        }
        AppLog::instance().write(direct ? "oke heard directly from the device" : "oke taken from another output");
        settings_.okeDirect = direct;
        saveSettings();
        // PC の音を短く絞ってから受け取り先を変える
        engine_->params.okeDirect.store(direct);
        controller_.duckColumn(Column::Oke);
        // 前に選んでいたアプリの音を一瞬でも入れない。正しい一覧はすぐ届く
        capture_.holdRestart(columnFadeSeconds());
        capture_.setAppTargets({});
        // 直接から戻るとヘッドホンと同じ再生デバイスを受け取ることがある。受け取り先を確かめ直す。しないと自分の音がループした（0.31 の検査）
        applyOkeEndpoint();
        capture_.setDirect(direct);
        syncAppColumns();   // PC の音の受け取り方とアプリの列の二重の見張りも合わせる（仕様書 2.114）
    }

    // --- PC の音の「アプリ毎の選択」（仕様書 2.55）---------------------------------

    bool pcAppsOnly() override { return settings_.pcAppsOnly; }

    void setPcAppsOnly(bool only) override
    {
        if (only == settings_.pcAppsOnly)
            return;
        AppLog::instance().write(only ? "pc audio: only the chosen apps" : "pc audio: everything");
        settings_.pcAppsOnly = only;
        applyPcAppsOnly();
        saveSettings();
        pcSourceChosenByHand();
    }

    // 列を絞り終わるまでの時間。絞りは次のブロックから 10 ms
    double columnFadeSeconds() const { return 0.015 + (rate_ > 0.0 ? 2.0 * block_ / rate_ : 0.0); }

    // 出力する場所の ASIO の出力が今の機材にあるか（仕様書 2.62）。別の機材では番号の意味が違う
    bool slotAsioFits(const MixerController::SendState& s) const
    {
        if (s.toAsio < 0 || wasapiActive_.load() || s.toDriver != settings_.driver || device_ == nullptr)
            return false;
        return s.toAsio + 1 < device_->getOutputChannelNames().size();
    }

    // 出力する場所を音のスレッドと出力のスレッドへ渡す（仕様書 2.62）。
    // 出力デバイスを替えるときは、前の出力デバイスで絞り終えてから替える。その間は配信にも出さない
    void applySlotTargets()
    {
        auto& p = engine_->params;
        struct Want {
            juce::String endpoint;
            int asio = -1;
            bool device = false;
        };
        std::array<Want, kMaxSends> wants;
        bool hold = false;
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const auto& s = controller_.send(i);
            auto& want = wants[idx];
            want.device = s.exists && (s.kind == SlotPad || s.kind == SlotJukebox) && s.hasTarget();
            // PC の音の受け取りへ戻る再生デバイスには出さない。配信にも流さない（v0.34 の検査 1 回目）
            slotLooping_[idx] = slotLoopsNow(i);
            want.endpoint = want.device && s.toAsio < 0 && !slotLooping_[idx] ? s.toEndpoint : juce::String();
            want.asio = want.device && slotAsioFits(s) ? s.toAsio : -1;
            const auto& now = routeApplied_[idx];
            const bool moved = want.endpoint != now.endpoint || want.asio != now.asio;
            if (now.device && moved) {
                // 前の出力デバイスで絞る
                (now.bgm ? p.bgmDest : p.slotDest[idx]).store(MixerEngine::kDestNone);
                hold = true;
            }
        }
        if (hold && started_)
            juce::Thread::sleep(juce::jlimit(1, 800, juce::roundToInt(std::ceil(columnFadeSeconds() * 1000.0))));
        // ジュークボックスの列がなければ BGM はどこにも出さない。配信へ戻すと、外したときの絞りの残り（約 0.25 秒）が配信へ漏れた（v0.34 の検査 2 回目）
        int bgmDest = MixerEngine::kDestNone;
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const auto& s = controller_.send(i);
            const auto& want = wants[idx];
            auto& render = routeRenders_[idx];
            if (want.endpoint.isNotEmpty() && !routeStarted_[idx]) {
                routeStarted_[idx] = true;
                render.start();
            }
            // 新しい行き先を先に渡してから開く
            routeWindows_[idx].store(want.endpoint.isNotEmpty());
            if (routeStarted_[idx])
                render.setEndpoint(want.endpoint);
            routeAsioPlus1_[idx].store(want.asio + 1);
            routeApplied_[idx] = {want.endpoint, want.asio, want.device, s.exists && s.kind == SlotJukebox};
            const int dest = want.device ? MixerEngine::kDestDevice : MixerEngine::kDestStream;
            p.slotDest[idx].store(s.exists && s.kind == SlotPad ? dest : MixerEngine::kDestStream);
            if (s.exists && s.kind == SlotJukebox)
                bgmDest = dest;
        }
        p.bgmDest.store(bgmDest);
    }

    void applyPcAppsOnly()
    {
        // PC の音を短く絞ってから受け取り先を変える
        if (settings_.okeDirect)
            controller_.duckColumn(Column::Oke);
        // 前に選んでいたアプリの音を一瞬でも入れない。正しい一覧はすぐ届く
        capture_.holdRestart(columnFadeSeconds());
        capture_.setAppTargets({});
        capture_.setAppsOnly(appsOnlyNow());
        appsOnlyApplied_ = appsOnlyNow();
        sendPcAppTargets();
    }

    void setPcAppsPanelOpen(bool open) override { pcAppsWatcher_.setPanelOpen(open); }

    void setPcAppOn(const juce::String& key, bool on) override
    {
        auto& entry = pcAppEntry(key, {});
        if (entry.on == on)
            return;
        entry.on = on;
        sendPcAppTargets();
        saveSettings();
        pcSourceChosenByHand();
    }

    // Windows の音量ミキサーを開く。自分に聞こえる音も配信へ行く音も一緒に変わる。配信だけ変えるのは小窓のスライダー（仕様書 2.56）
    void openVolumeMixer() override
    {
        if (!juce::Process::openDocument("ms-settings:apps-volume", {}))
            juce::Process::openDocument("sndvol.exe", {});
    }

    // スライダーを動かした。値はもう受け取りのスレッドへ届いている。「＊」と「保存」のためにセーブデータの側へはすぐ写す。
    // ディスクへの保存は同期するので、動かし終えて 1 秒後に 1 回だけ（仕様書 2.56）。
    // 見つからない再生先を待っている間は、待っているセーブデータの中の動かした行だけを変える。全部写すとほかの行の値が今の値で消える
    void pcAppVolumeMoved(const juce::String& key) override
    {
        if (waitingPcSource_) {
            auto& volumes = waitingPcSource_->volumes;
            volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [&](const MixerController::PcAppVolume& v) { return v.key == key; }), volumes.end());
            if (const float now = pcAppEntry(key, {}).volume.load(std::memory_order_relaxed); now != 1.0f)
                volumes.push_back({key, now});
        }
        syncPcSource();
        pcVolumeSaveAt_ = PcCapture::qpcSeconds() + kPcVolumeSaveDelaySeconds;
    }

    void savePcVolumesIfPending()
    {
        if (pcVolumeSaveAt_ <= 0.0)
            return;
        pcVolumeSaveAt_ = 0.0;
        saveSettings();
        controller_.markDirty();
    }

    std::vector<ui::PcAppView> pcApps() override
    {
        std::vector<ui::PcAppView> out;
        auto& systemEntry = pcAppEntry(ui::kPcAppSystemKey, {});
        ui::PcAppView system;
        system.key = ui::kPcAppSystemKey;
        system.name = ui::ja("システム音（Windows の通知音など）");
        system.system = true;
        system.on = systemEntry.on;
        system.peak = pcAppsWatcher_.systemPeak();
        system.volume = &systemEntry.volume;
        out.push_back(system);
        std::unordered_set<juce::String> shown;
        const auto byName = [](const ui::PcAppView& a, const ui::PcAppView& b) { return a.name.compareIgnoreCase(b.name) < 0; };
        for (const auto& row : pcAppsWatcher_.rows()) {
            const juce::String key(row.key.c_str());
            auto& entry = pcAppEntry(key, row.name);
            entry.name = row.name;
            ui::PcAppView view;
            view.key = key;
            view.name = row.name;
            view.icon = row.icon;
            view.on = entry.on;
            view.peak = row.peak;
            view.volume = &entry.volume;
            if (!row.insideKey.empty()) {
                const auto owner = pcApps_.find(juce::String(row.insideKey.c_str()));
                view.insideOf = owner != pcApps_.end() && owner->second->name.isNotEmpty() ? owner->second->name : juce::String(row.insideKey.c_str());
            }
            view.familyOfColumn = row.familyOfColumn;
            out.push_back(view);
            shown.insert(key);
        }
        std::sort(out.begin() + 1, out.end(), byName);
        // 起動していないけれど、覚えてあるアプリ
        const auto running = out.size();
        for (auto& [key, entry] : pcApps_) {
            if (key == ui::kPcAppSystemKey || shown.count(key) != 0 || !entry->on)
                continue;
            ui::PcAppView view;
            view.key = key;
            view.name = entry->name.isNotEmpty() ? entry->name : key;
            view.on = entry->on;
            view.running = false;
            view.volume = &entry->volume;
            out.push_back(view);
        }
        std::sort(out.begin() + static_cast<std::ptrdiff_t>(running), out.end(), byName);
        return out;
    }

    struct PcAppEntry {
        juce::String name;
        bool on = false;
        std::atomic<float> volume{1.0f};   // 配信の音量の倍率（仕様書 2.56）。画面が書いて受け取りのスレッドが読む。行は本体が終わるまで消えない
    };

    static constexpr double kPcVolumeSaveDelaySeconds = 1.0;
    double pcVolumeSaveAt_ = 0.0;   // 0 より大きければ、この時刻に保存する

    PcAppEntry& pcAppEntry(const juce::String& key, const juce::String& name)
    {
        auto found = pcApps_.find(key);
        if (found == pcApps_.end())
            found = pcApps_.emplace(key, std::make_unique<PcAppEntry>()).first;
        if (found->second->name.isEmpty())
            found->second->name = name;
        return *found->second;
    }

    void sendPcAppTargets()
    {
        // アプリの列のアプリは PC の音に入れない（仕様書 2.114）。全部の音の形なら「自分と列のアプリ以外の全部」をアプリごとに受け取る
        const auto columns = appColumnKeys();
        if (settings_.okeDirect && !settings_.pcAppsOnly && !columns.empty()) {
            pcAppsWatcher_.setWantedAllExcept(true, columns);
            return;
        }
        std::vector<std::wstring> wanted;
        std::vector<const std::atomic<float>*> volumes;
        for (const auto& [key, entry] : pcApps_)
            if (entry->on && std::find(columns.begin(), columns.end(), std::wstring(key.toWideCharPointer())) == columns.end()) {
                wanted.emplace_back(key.toWideCharPointer());
                volumes.push_back(&entry->volume);
            }
        // アプリのトラックのアプリの親子（Steam から起動したゲームなど）も PC の音に入れない（仕様書 2.122）
        pcAppsWatcher_.setWanted(settings_.okeDirect && settings_.pcAppsOnly, std::move(wanted), std::move(volumes), columns);
    }

    std::vector<MixerController::PcAppSetting> pcAppSettings() const
    {
        std::vector<MixerController::PcAppSetting> out;
        for (const auto& [key, entry] : pcApps_)
            if (entry->on)
                out.push_back({key, entry->name});
        return out;
    }

    // 0 dB でない行だけ残す。チェックを外した行の値も残す（仕様書 2.56）。
    // チェックの一覧とは別に持つ。0.31 で開いても「チェックした行」が増えないように
    std::vector<MixerController::PcAppVolume> pcAppVolumes() const
    {
        std::vector<MixerController::PcAppVolume> out;
        for (const auto& [key, entry] : pcApps_)
            if (const float v = entry->volume.load(std::memory_order_relaxed); v != 1.0f)
                out.push_back({key, v});
        return out;
    }

    static float saneAppVolume(double v) { return std::isfinite(v) ? static_cast<float>(juce::jlimit(0.0, 1.9952623, v)) : 1.0f; }

    MixerController::PcSource pcSourceNow(const juce::String& endpointName) const
    {
        MixerController::PcSource source;
        source.direct = settings_.okeDirect;
        source.endpoint = settings_.okeEndpoint;
        source.name = endpointName;
        source.appsKnown = true;
        source.appsOnly = settings_.pcAppsOnly;
        source.apps = pcAppSettings();
        source.volumes = pcAppVolumes();
        return source;
    }

    // セーブデータを切り替えた。覚えていないアプリは選んでいない形へ戻す
    void applyPcApps(const MixerController::PcSource& source)
    {
        for (auto& [key, entry] : pcApps_) {
            entry->on = false;
            entry->volume.store(1.0f, std::memory_order_relaxed);   // 前の版の保存には値がないので 0 dB
        }
        for (const auto& a : source.apps)
            pcAppEntry(a.key, a.name).on = true;
        for (const auto& v : source.volumes)
            pcAppEntry(v.key, {}).volume.store(saneAppVolume(v.volume), std::memory_order_relaxed);
        pcVolumeSaveAt_ = 0.0;   // 切り替えの前に動かした分は、切り替えた先の値で上書きされた
        const bool modeChanged = source.appsOnly != settings_.pcAppsOnly;
        settings_.pcAppsOnly = source.appsOnly;
        if (modeChanged)
            applyPcAppsOnly();
        else
            sendPcAppTargets();
        saveSettings();
    }

    // センド（仕様書 5.6）
    std::vector<ui::SendInfo> sends() override
    {
        std::vector<ui::SendInfo> out;
        for (const int i : controller_.slotOrder()) {
            const auto& s = controller_.send(i);
            ui::SendInfo info;
            info.index = i;
            info.name = s.name;
            info.kind = s.kind;
            info.fromVoice = s.fromVoice;
            info.fromSlot = s.fromSlot;
            out.push_back(info);
        }
        return out;
    }

    void setSendSource(int send, int source, bool on) override { controller_.setSendSource(send, source, on); }

    void addSlot(int kind) override { controller_.addSlot(kind); }
    void moveSlotColumn(int slot, int position) override { controller_.moveSlotColumn(slot, position); }

    void removeSend(int index) override
    {
        if (juce::isPositiveAndBelow(index, kMaxSends)) {
            closeWindowsOf(sendColumn(index));
            // 出力デバイスへ出している BGM は、列を外す前に絞る。外した次のブロックで機材の音が波の途中で切れた（v0.34 の検査 2 回目）
            const auto& s = controller_.send(index);
            if (s.exists && s.kind == SlotJukebox && routeApplied_[static_cast<size_t>(index)].device && started_) {
                engine_->params.bgmDest.store(MixerEngine::kDestNone);
                juce::Thread::sleep(juce::jlimit(1, 800, juce::roundToInt(std::ceil(columnFadeSeconds() * 1000.0))));
            }
        }
        controller_.removeSend(index);
    }

    void renameSend(int index, const juce::String& name) override { controller_.renameSend(index, name); }

    // 別の入力の列が受け取る音（仕様書 5.10・2.80・2.142）。「なし」・ASIO の入力・Windows の入力デバイス
    ui::SettingsChoice slotInputs(int slot) override { return listSlotInputs(slot, true); }
    // 欄に出す 1 つだけ。画面が 1 秒に 5 回読むので、一覧も選ぶときの控え（slotChoices_）も作らない（最終チェック 1 回目の F4）
    ui::SettingsChoice slotInputChosen(int slot) override { return listSlotInputs(slot, false); }

    // all が偽のときは、同じ順にたどって選んでいる項目の字だけを作る（字と選び方を一覧と揃えるため、同じ道を通す）
    ui::SettingsChoice listSlotInputs(int slot, bool all)
    {
        if (all)
            slotChoices_.clear();
        ui::SettingsChoice c;
        int count = 0, selected = -1;
        juce::String chosen;
        const auto add = [&](auto&& text, SlotChoice choice) {
            if (all) {
                c.items.add(text());
                slotChoices_.push_back(std::move(choice));
            } else if (count == selected) {
                chosen = text();
            }
            ++count;
        };
        const auto& s = controller_.send(slot);
        const bool windowsNow = s.usesWindowsInput();
        selected = s.asioChannel < 0 && !windowsNow ? 0 : -1;
        add([] { return ui::ja("なし"); }, {});
        const bool fits = !windowsNow && MixerController::slotInputFits(s, settings_.driver);
        if (device_ != nullptr) {
            const auto names = inputChannelNames();
            for (int i = 0; i < names.size(); ++i) {
                if (fits && i == s.asioChannel && !s.asioStereo)
                    selected = count;
                add([&] { return names[i] + ui::ja("（モノ）"); }, {i, false});
            }
            for (int i = 0; i + 1 < names.size(); i += 2) {
                if (fits && i == s.asioChannel && s.asioStereo)
                    selected = count;
                add([&] { return names[i] + " + " + names[i + 1] + ui::ja("（ステレオ）"); }, {i, true});
            }
        }
        // Windows の入力デバイス（仕様書 2.142）。見出しの下に Windows の名前のまま並べる。
        // WASAPI のときの声の入力デバイスと、Windows のマイクとして送っている先（8.5）は並べない
        const int windowsFrom = count;
        for (const auto& e : captureEndpoints_) {
            if ((isWasapi() && e.id == wasapiVoiceDevice()) || (settings_.micActive && e.id == settings_.micEndpoint)) {
                if (windowsNow && e.id == s.winInput) {
                    // 今選んでいるものは残す。欄には理由が出る
                } else {
                    continue;
                }
            }
            if (windowsNow && e.id == s.winInput)
                selected = count;
            add([&] { return e.name; }, {-1, false, e.id, e.name});
        }
        // 見つからない入力デバイスも、選んだまま一覧に残す
        if (windowsNow && selected < 0) {
            selected = count;
            add([&] { return s.winInputName.isNotEmpty() ? s.winInputName : s.winInput; }, {-1, false, s.winInput, s.winInputName, true});
        }
        if (!all) {
            if (juce::isPositiveAndBelow(selected, count)) {
                c.items.add(chosen);
                c.selected = 0;
            }
            return c;
        }
        c.selected = selected;
        if (count > windowsFrom)
            c.sections.push_back({windowsFrom, ui::ja("Windows の入力デバイス")});
        return c;
    }

    void selectSlotInput(int slot, int index) override
    {
        slotInputs(slot);   // ほかの列の一覧に替わっていることがある
        if (!juce::isPositiveAndBelow(index, static_cast<int>(slotChoices_.size())))
            return;
        const auto choice = slotChoices_[static_cast<size_t>(index)];
        if (choice.keep)
            return;   // 見つからない今の入力デバイスをもう一度選んだ
        if (choice.windows.isNotEmpty()) {
            AppLog::instance().write("input column " + juce::String(slot + 1) + " takes " + quoted(choice.name));
            controller_.setSlotInputWindows(slot, choice.windows, choice.name);
            return;
        }
        controller_.setSlotInputAsio(slot, choice.channel, choice.stereo, choice.channel >= 0 ? settings_.driver : juce::String());
    }

    // ポン出し（仕様書 5.10）
    ui::PadView padView(int slot, int pad) override
    {
        auto v = padRowView(slot, pad);
        const auto& key = controller_.send(slot).padKeys[static_cast<size_t>(pad)];
        if (key.key != 0)
            v.linked = keyLinks(key.modifiers, key.key, -1, slot, pad);
        return v;
    }
    ui::PadView padRowView(int slot, int pad) override
    {
        const auto info = padBank_.info(slot, pad);
        const auto& key = controller_.send(slot).padKeys[static_cast<size_t>(pad)];
        return {info.path, info.problem, engine_->pads(slot).playing(pad), key.key != 0 ? keyName(key.modifiers, key.key) : juce::String(), settings_.matchLoudness ? info.hint : juce::String(), {}};
    }

    void setPadFile(int slot, int pad, const juce::String& path) override
    {
        // 使えなかった音を選び直したときは読み直す。ファイルが戻っていることがある
        const auto info = padBank_.info(slot, pad);
        if (info.path == path && info.problem.isNotEmpty())
            padBank_.reload(slot, pad);
        controller_.setPadFile(slot, pad, path);
    }
    void togglePad(int slot, int pad) override { engine_->pads(slot).toggle(pad); }

    // ポン出しのキー（仕様書 5.10）。ミュートのキーと同じように Windows 全体で効く。
    // どのキーでも 1〜3 つ。ほかの行と同じキーでも断らない（仕様書 2.101）
    juce::String setPadKey(int slot, int pad, unsigned key) override
    {
        if (!ui::validKeyCode(key))
            return {};
        controller_.setPadKey(slot, pad, 0, key);
        AppLog::instance().write("pad key set " + juce::String(slot) + "/" + juce::String(pad + 1) + " " + keyName(0, key));
        return {};
    }

    void clearPadKey(int slot, int pad) override { controller_.setPadKey(slot, pad, 0, 0); }

    // 再生中に同じ行を押したとき（仕様書 2.126）
    bool padOverlap(int slot) override { return juce::isPositiveAndBelow(slot, kMaxSends) && controller_.send(slot).padOverlap; }
    void setPadOverlap(int slot, bool overlap) override
    {
        controller_.setPadOverlap(slot, overlap);
        AppLog::instance().write("pad overlap " + juce::String(slot) + (overlap ? " on" : " off"));
    }

    // フックをかけられなかったときだけ（仕様書 2.101）。ほかのアプリやほかの行と同じキーでも効く
    juce::String padKeyProblem(int slot, int pad) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends) || !juce::isPositiveAndBelow(pad, PadPlayer::kPads))
            return {};
        const auto& key = controller_.send(slot).padKeys[static_cast<size_t>(pad)];
        return key.key != 0 && !hotkeysPaused_ && keysFailed() ? keysFailedText() : juce::String();
    }

    // キーを入れる（仕様書 2.101）。組みたいキーを全部押してから離す
    void beginKeyCapture() override { KeyHookService::instance().beginCapture(); }
    ui::KeyCaptureView keyCapture() override
    {
        const auto c = KeyHookService::instance().captureState();
        return {c.phase, ui::chordName(c.chord, &winKeyName), c.phase == ui::ChordCapture::Done ? ui::packChord(c.chord) : 0u};
    }
    void endKeyCapture() override { KeyHookService::instance().endCapture(); }

    // キーを受け取る仕組み（フック）を始められなかった。キーが入っているのにフックがかかっていない
    static bool keysFailed() { return KeyHookService::instance().bindingCountForTest() > 0 && !KeyHookService::instance().hooked(); }
    static juce::String keysFailedText() { return ui::ja("キーを受け取る仕組みを始められませんでした"); }

    void pauseHotkeys(bool paused) override
    {
        // 片付けた後は何もしない。キーを入れている途中で終わると、shutDown の後に小窓が消えるときの KeyCaptureWatch::stop がここを呼び、
        // マイクのミュートのキーを登録し直していた（最終チェック 1 回目の B4。applyPadKeys と applyMuteKeys と同じ）
        if (down_ || paused == hotkeysPaused_)
            return;
        hotkeysPaused_ = paused;
        if (paused) {
            hotkey_.stop();
            padHotkeys_.stop();
            muteHotkeys_.stop();
            padKeysApplied_.clear();
            padKeyTargets_.clear();
            muteKeysApplied_.clear();
            muteKeyIds_.clear();
        } else {
            startHotkey();
            applyPadKeys();
            applyMuteKeys();
        }
    }
    bool padsIdle() const { return padBank_.idle(); }

    // マスターの別の出力（仕様書 8.4）
    ui::SettingsChoice extraOutputs() override
    {
        readEndpoints();
        extraChoices_.clear();
        ui::SettingsChoice c;
        c.items.add(ui::ja("なし"));
        extraChoices_.push_back({});
        const bool none = settings_.extraEndpoint.isEmpty() && settings_.extraAsioChannel < 0 && !settings_.micActive;
        c.selected = none ? 0 : -1;
        // 受け取りがまだつながっていなくても、既定の再生先は外す
        const auto defaultId = settings_.okeDirect ? PcCapture::currentDefaultEndpoint() : juce::String();
        for (const auto& e : endpoints_) {
            // PC の音の受け取りに使っている再生先へ出すと、音がループする
            if (isCaptured(e.id) || e.id == defaultId)
                continue;
            if (e.id == settings_.extraEndpoint)
                c.selected = c.items.size();
            c.items.add(e.name);
            extraChoices_.push_back({e.id, -1, e.name});
        }
        // WASAPI のときの出力はヘッドホンの再生デバイスだけなので、ASIO の組は出さない（仕様書 2.36）
        if (device_ != nullptr && !wasapiActive_.load()) {
            const auto names = device_->getOutputChannelNames();
            for (int i = 0; i + 1 < names.size(); i += 2) {
                // ヘッドホンに選んでいる出力は、別の音で上書きしない
                if (i == settings_.outChannel)
                    continue;
                const auto name = "ASIO " + names[i] + " + " + names[i + 1];
                if (i == settings_.extraAsioChannel)
                    c.selected = c.items.size();
                c.items.add(name);
                extraChoices_.push_back({{}, i, name});
            }
        }
        return c;
    }

    // --- 出力する場所（仕様書 2.62）--------------------------------------------------------
    // ポン出しとジュークボックスの列の音を、配信に流さずに出力デバイスへ出す。最初の項目は「配信に流れる音」

    ui::SettingsChoice slotTargets(int slot) override
    {
        ui::SettingsChoice c;
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return c;
        readEndpoints();
        const auto& s = controller_.send(slot);
        auto& choices = targetChoices_[static_cast<size_t>(slot)];
        choices.clear();
        c.items.add(ui::ja("配信に流れる音"));
        choices.push_back({});
        c.selected = s.hasTarget() ? -1 : 0;
        // PC の音の受け取りに使っている再生先は出さない。出すとその音が PC の音から配信へ戻る（v0.34 の検査 1 回目）
        const auto defaultId = settings_.okeDirect && !appsOnlyNow() && !excludeSelfNow() ? PcCapture::currentDefaultEndpoint() : juce::String();
        for (const auto& e : endpoints_) {
            if (slotWouldLoop(e.id) || (defaultId.isNotEmpty() && e.id == defaultId))
                continue;
            if (s.toAsio < 0 && e.id == s.toEndpoint)
                c.selected = c.items.size();
            c.items.add(e.name);
            choices.push_back({e.id, -1, e.name});
        }
        // WASAPI のときの出力はヘッドホンの再生デバイスだけなので、ASIO の組は出さない（仕様書 2.36）
        if (device_ != nullptr && !wasapiActive_.load()) {
            const auto names = device_->getOutputChannelNames();
            for (int i = 0; i + 1 < names.size(); i += 2) {
                // ヘッドホンに選んでいる出力は、別の音で上書きしない
                if (i == settings_.outChannel)
                    continue;
                const auto name = "ASIO " + names[i] + " + " + names[i + 1];
                if (s.toAsio == i && s.toDriver == settings_.driver)
                    c.selected = c.items.size();
                c.items.add(name);
                choices.push_back({{}, i, name});
            }
        }
        // 見つからない出力も、選んだまま一覧に残す
        if (c.selected < 0 && s.hasTarget()) {
            c.selected = c.items.size();
            c.items.add(s.toName);
            choices.push_back({s.toEndpoint, s.toAsio, s.toName, true});
        }
        return c;
    }

    void selectSlotTarget(int slot, int index) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return;
        const auto& choices = targetChoices_[static_cast<size_t>(slot)];
        if (!juce::isPositiveAndBelow(index, static_cast<int>(choices.size())))
            return;
        const auto choice = choices[static_cast<size_t>(index)];
        if (choice.keep)
            return;   // 見つからない今の出力をもう一度選んだ
        AppLog::instance().write("slot " + juce::String(slot) + " plays to " + (choice.name.isEmpty() ? juce::String("the stream") : quoted(choice.name)));
        controller_.setSlotTarget(slot, choice.endpoint, choice.asio, settings_.driver, choice.name);
    }

    juce::String slotTargetName(int slot) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return {};
        const auto& s = controller_.send(slot);
        return s.hasTarget() ? s.toName : juce::String();
    }

    juce::String slotTargetProblem(int slot) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return {};
        const auto& s = controller_.send(slot);
        if (!s.exists || !s.hasTarget() || (s.kind != SlotPad && s.kind != SlotJukebox))
            return {};
        if (s.toAsio >= 0) {
            if (!slotAsioFits(s))
                return ui::ja("今の機材にはない出力です");
            if (s.toAsio == settings_.outChannel && !phonesOff())
                return ui::ja("ヘッドホンと同じ出力です");
            return {};
        }
        if (slotLooping_[static_cast<size_t>(slot)])
            return ui::ja("ループになるので止めました");
        switch (routeRenders_[static_cast<size_t>(slot)].status()) {
            case PcRender::Status::Missing: return ui::ja("見つかりません");
            case PcRender::Status::InUse: return ui::ja("別のアプリが使っています");
            case PcRender::Status::Off:
            case PcRender::Status::Connected: break;
        }
        return {};
    }

    // 試験で使う
    bool slotTargetConnected(int slot) const { return routeRenders_[static_cast<size_t>(slot)].status() == PcRender::Status::Connected; }

    void selectExtraOutput(int index) override
    {
        if (!juce::isPositiveAndBelow(index, static_cast<int>(extraChoices_.size())))
            return;
        const auto& choice = extraChoices_[static_cast<size_t>(index)];
        settings_.micActive = false;   // 部品は付けたまま、書くのを止める（仕様書 8.5）
        settings_.extraEndpoint = choice.endpoint;
        settings_.extraAsioChannel = choice.asioChannel;
        settings_.extraName = choice.name;
        AppLog::instance().write("extra output: " + (choice.name.isEmpty() ? juce::String("none") : choice.name));
        rememberChannelNames();
        applyExtraOutput();
        saveSettings();
    }

    ExtraSend extraSend() override
    {
        // 「声と入力の列」は 2.86 でやめた。前の版でそれを選んでいた設定は「声だけ」で開く
        return settings_.extraVoiceOnly ? ExtraSend::Voice : ExtraSend::Master;
    }

    void setExtraSend(ExtraSend send) override
    {
        settings_.extraVoiceOnly = send != ExtraSend::Master;
        AppLog::instance().write(send == ExtraSend::Master ? "extra output sends the master" : "extra output sends the voice only");
        applyExtraOutput();
        saveSettings();
    }

    juce::String extraOutputName() override
    {
        if (settings_.micActive)
            return ui::ja("マイク：") + settings_.micName + (micState_ == micendpoints::State::Attached ? (micCaptures_ > 0 ? ui::ja("・送っています") : ui::ja("・待機中")) : juce::String());
        return settings_.extraName;
    }

    juce::String extraOutputProblem() override
    {
        if (settings_.micActive) {
            if (!micWriter_.isOpen())
                return ui::ja("送る準備ができません");
            switch (micState_) {
                case micendpoints::State::Missing: return ui::ja("見つかりません");
                case micendpoints::State::NotAttached:
                case micendpoints::State::Disabled: return ui::ja("つながっていません");
                case micendpoints::State::Attached: break;
            }
            // 上書きで新しい版にしたとき、付けてある部品は古いまま（仕様書 2.33）
            if (micPart_ == micendpoints::PartState::Outdated)
                return ui::ja("部品が新しくなりました。つなぎ直してください");
            return {};
        }
        if (extraLooping_)
            return ui::ja("ループになるので止めました");
        if (settings_.extraAsioChannel >= 0 && settings_.extraAsioChannel == settings_.outChannel)
            return ui::ja("ヘッドホンと同じ出力です");
        if (settings_.extraEndpoint.isEmpty())
            return {};
        switch (pcRender_.status()) {
            case PcRender::Status::Missing: return ui::ja("見つかりません");
            case PcRender::Status::InUse: return ui::ja("別のアプリが使っています");
            case PcRender::Status::Off:
            case PcRender::Status::Connected: break;
        }
        return {};
    }

    // 別の出力へつながったか。試験で使う
    bool extraConnected() const { return pcRender_.status() == PcRender::Status::Connected; }

    // --- Windows のマイクとして送る（仕様書 8.5） ----------------------------------------
    // 試験では、録音デバイスの一覧・状態・レート・つなぐ係を差し替える
    std::function<std::vector<MicEndpoint>()> micListForTest;
    std::function<micendpoints::State(const juce::String&)> micStateForTest;
    std::function<int(const juce::String&)> micRateForTest;
    std::function<int(const juce::String&)> runMicHelperForTest;
    std::function<micendpoints::PartState()> micPartForTest;
    const MicRelayWriter& micWriterForTest() const { return micWriter_; }

    ui::MixerModel::MicChoice micOutputs() override
    {
        micChoices_ = micListForTest ? micListForTest() : micendpoints::list();
        // WASAPI で声に使っている録音デバイスへは送らない。自分の音を受け取ってループする（仕様書 2.36）
        if (wasapiActive_.load()) {
            const auto voice = micCapture_.connectedId();
            micChoices_.erase(std::remove_if(micChoices_.begin(), micChoices_.end(), [&voice](const MicEndpoint& m) { return voice.isNotEmpty() && m.id == voice; }), micChoices_.end());
        }
        ui::MixerModel::MicChoice c;
        for (const auto& e : micChoices_) {
            if (e.id == settings_.micEndpoint) {
                c.attached = c.names.size();
                if (settings_.micActive)
                    c.selected = c.names.size();
            }
            c.names.add(e.name);
            c.rates.add(e.rate);
        }
        c.broken = settings_.micEndpoint.isNotEmpty() && (micState_ != micendpoints::State::Attached || micPart_ == micendpoints::PartState::Outdated);
        return c;
    }

    void connectMic(int index, std::function<void(juce::String)> done) override
    {
        if (!juce::isPositiveAndBelow(index, static_cast<int>(micChoices_.size()))) {
            done(ui::ja("録音デバイスが見つかりません"));
            return;
        }
        const auto e = micChoices_[static_cast<size_t>(index)];
        const auto state = micStateOf(e.id);
        if (state == micendpoints::State::Attached) {
            // もう付いている。管理者の許可は要らない
            settings_.micEndpoint = e.id;
            activateMic(e);
            done({});
            return;
        }
        const bool switching = settings_.micEndpoint.isNotEmpty() && settings_.micEndpoint != e.id && micStateOf(settings_.micEndpoint) != micendpoints::State::Missing;
        const auto args = switching ? "switch " + quoted(settings_.micEndpoint) + " " + quoted(e.id) : juce::String(state == micendpoints::State::NotAttached ? "attach " : "repair ") + quoted(e.id);
        runMicHelper(args, [this, e, done](int code) {
            if (code == micrelay::kOk || code == micrelay::kAudioRestartFailed) {
                settings_.micEndpoint = e.id;
                activateMic(e);
                done({});
            } else {
                done(micHelperError(code));
            }
        });
    }

    void detachMic(std::function<void(juce::String)> done) override
    {
        if (settings_.micEndpoint.isEmpty()) {
            done({});
            return;
        }
        runMicHelper("detach " + quoted(settings_.micEndpoint), [this, done](int code) {
            if (code == micrelay::kOk || code == micrelay::kNothingToRestore || code == micrelay::kAudioRestartFailed || code == micrelay::kEndpointNotFound) {
                AppLog::instance().write("mic relay: detached from " + settings_.micName);
                settings_.micEndpoint.clear();
                settings_.micName.clear();
                if (settings_.micActive) {
                    settings_.micActive = false;
                    settings_.extraName.clear();
                }
                applyExtraOutput();
                saveSettings();
                done({});
            } else {
                done(micHelperError(code));
            }
        });
    }

    void repairMic(std::function<void(juce::String)> done) override
    {
        if (settings_.micEndpoint.isEmpty()) {
            done({});
            return;
        }
        runMicHelper("repair " + quoted(settings_.micEndpoint), [this, done](int code) {
            checkMic(PcCapture::qpcSeconds(), true);
            done(code == micrelay::kOk || code == micrelay::kAudioRestartFailed ? juce::String() : micHelperError(code));
        });
    }

    juce::String takeMicNotice() override { return std::exchange(micNotice_, {}); }

    // ジュークボックス（仕様書 5.7）
    ui::SongView songView(int row) override
    {
        ui::SongView v;
        v.path = controller_.songs()[static_cast<size_t>(row)];
        if (v.path.isEmpty())
            return v;
        switch (bgmReader_.songStatus(row)) {
            case BgmReader::Status::Missing: v.problem = ui::ja("見つかりません"); break;
            case BgmReader::Status::Unreadable: v.problem = ui::ja("読めませんでした"); break;
            case BgmReader::Status::NoSystemDecoder: v.problem = ui::ja("この Windows では m4a と aac を読めません"); break;
            case BgmReader::Status::Empty:
            case BgmReader::Status::Loading:
            case BgmReader::Status::Ready: break;
        }
        v.current = bgmReader_.nowPlaying() == row;
        v.playing = v.current && engine_->params.bgmTransport.load(std::memory_order_relaxed) == BgmPlayer::Playing;
        // 大きさを揃える倍率（仕様書 2.65）
        if (settings_.matchLoudness && v.problem.isEmpty()) {
            // 画面は 1 秒に 30 回読むので、ファイルを見に行くのは行ごとに 0.5 秒に 1 回にする（v0.34 の検査 2 回目）
            auto& memo = songHints_[static_cast<size_t>(row)];
            const double now = juce::Time::getMillisecondCounterHiRes() * 0.001;
            if (memo.path != v.path || now - memo.at >= 0.5) {
                memo.path = v.path;
                memo.at = now;
                // 字も、覚え書きを取り直すときだけ作る。値は同じなのに 1 秒に 30 回、曲の数だけ作り直していた（2026-11-20 の最適化）
                const auto r = loudnessScanner_.lookup(v.path);
                memo.hint = r.has_value() && !r->partial ? r->hint() : ui::ja("大きさを測っています");
            }
            v.hint = memo.hint;
            if (v.current && bgmReader_.measuringLoudness())
                v.note = ui::ja("大きさを測っています");
        }
        return v;
    }

    void setSong(int row, const juce::String& path) override { controller_.setSong(row, path); }

    void jumpToSong(int row) override
    {
        if (controller_.songs()[static_cast<size_t>(row)].isEmpty())
            return;
        bgmReader_.jumpTo(row);
        engine_->params.bgmTransport.store(BgmPlayer::Playing);
    }

    void nextSong() override { bgmReader_.next(); }
    void previousSong() override { bgmReader_.previous(); }

    void setBgmTransport(int transport) override
    {
        // 曲がなければ ▶ も ⏸ も効かない
        if (transport != BgmPlayer::Stopped && !anySong())
            return;
        // 見つからなかった曲は ▶ でもう一度探す
        if (transport == BgmPlayer::Playing)
            bgmReader_.recheck();
        engine_->params.bgmTransport.store(transport);
    }

    // 読み込みが落ち着いたか。試験で使う
    int songNowPlaying() const { return bgmReader_.nowPlaying(); }

    bool isFolded(int foldId) override { return controller_.isFolded(foldId); }
    bool masterLocked() override { return controller_.masterLocked(); }
    void setMasterLocked(bool locked) override
    {
        controller_.setMasterLocked(locked);
        AppLog::instance().write(locked ? "master fader locked" : "master fader unlocked");
    }
    int trackColour(int id) override { return controller_.trackColour(id); }
    void setTrackColour(int id, int colour) override { controller_.setTrackColour(id, colour); }
    void setFolded(int foldId, bool folded) override { controller_.setFolded(foldId, folded); }

    ui::SettingsChoice okeInputs() override
    {
        ui::SettingsChoice c;
        if (!endpointsRead_)
            readEndpoints();
        for (size_t i = 0; i < endpoints_.size(); ++i) {
            c.items.add(endpoints_[i].name);
            if (endpoints_[i].id == settings_.okeEndpoint)
                c.selected = static_cast<int>(i);
        }
        return c;
    }

    void selectOkeInput(int index) override
    {
        if (!juce::isPositiveAndBelow(index, static_cast<int>(endpoints_.size())))
            return;
        if (endpoints_[static_cast<size_t>(index)].id == settings_.okeEndpoint)
            return;
        // PC の音を短く絞ってから受け取り先を変える。絞らないと前の音が段差で切れた（0.31 の検査）
        if (!settings_.okeDirect) {
            controller_.duckColumn(Column::Oke);
            capture_.holdRestart(columnFadeSeconds());
        }
        settings_.okeEndpoint = endpoints_[static_cast<size_t>(index)].id;
        settings_.okeEndpointName = endpoints_[static_cast<size_t>(index)].name;
        applyOkeEndpoint();
        saveSettings();
        pcSourceChosenByHand();
    }

    // PC の音の流し方と再生先をセーブデータの側へ写す（仕様書 2.54）。
    // 見つからなかった再生先を待っている間はセーブデータの中身を守る。今の再生先で上書きしない
    void syncPcSource()
    {
        if (waitingPcSource_) {
            controller_.setPcSource(*waitingPcSource_);
            return;
        }
        juce::String name = settings_.okeEndpointName;
        for (const auto& e : endpoints_)
            if (e.id == settings_.okeEndpoint)
                name = e.name;
        settings_.okeEndpointName = name;
        controller_.setPcSource(pcSourceNow(name));
    }

    // 手で選んだら、前のセーブデータの再生先は待たない
    void pcSourceChosenByHand()
    {
        waitingPcSource_.reset();
        syncPcSource();
        controller_.markDirty();
    }

    // セーブデータを切り替えて流し方や再生先が変わった。見つからない再生先は流し方も今のままにして知らせる。
    // 流し方だけ変えると、PC の音が古い再生先や無音になった（0.31）
    void applyPcSource(const MixerController::PcSource& source)
    {
        waitingPcSource_.reset();
        // 直接から戻るときは、前に使っていた再生先と同じでも確かめる。その間に抜かれていると、動いている直接から消えた再生先へ移って無音になった（0.31 の検査）
        if (!source.direct && source.endpoint.isNotEmpty() && (source.endpoint != settings_.okeEndpoint || settings_.okeDirect)) {
            readEndpoints();
            const bool found = std::any_of(endpoints_.begin(), endpoints_.end(), [&](const PcCapture::Endpoint& e) { return e.id == source.endpoint; });
            if (!found) {
                waitingPcSource_ = source;
                switchNotice_ = ui::ja("PC の音の再生先「") + source.name + ui::ja("」が見つからないので、今の流し方と再生先のままにしました。つなぐと選ぶ欄を開いたときに戻ります。");
                AppLog::instance().write("save data asked for a pc audio source that is missing: " + source.name);
                syncPcSource();
                return;
            }
            if (source.endpoint != settings_.okeEndpoint) {
                if (!settings_.okeDirect) {
                    controller_.duckColumn(Column::Oke);
                    capture_.holdRestart(columnFadeSeconds());
                }
                settings_.okeEndpoint = source.endpoint;
                settings_.okeEndpointName = source.name;
                applyOkeEndpoint();
                saveSettings();
                AppLog::instance().write("save data changed the pc audio source");
            }
        }
        // 「今のままにしました」と知らせるときは選ぶアプリも替えない。上で戻っている（0.31 の検査）
        if (source.appsKnown)
            applyPcApps(source);
        if (source.direct != settings_.okeDirect)
            applyOkeDirect(source.direct);
        syncPcSource();
    }

    bool pcSourceWaitingForTest() const { return waitingPcSource_.has_value(); }

    juce::String takeSwitchNotice() override
    {
        const auto text = switchNotice_;
        switchNotice_.clear();
        return text;
    }

    void refreshOkeInputs() override
    {
        readEndpoints();
        captureEndpoints_ = PcCapture::listEndpoints(eCapture);   // 別の入力の Windows の入力デバイス（仕様書 2.142）
    }

    juce::String okeStatus() override
    {
        switch (capture_.status()) {
            case PcCapture::Status::Missing: return ui::ja("再生先が見つかりません");
            case PcCapture::Status::InUse: return ui::ja("別のアプリが再生先を排他で使っています");
            case PcCapture::Status::Connected:
                // 直接流すときは、何も再生していないだけなので知らせない
                if (settings_.okeDirect && settings_.pcAppsOnly && pcAppSettingsOn() == 0)
                    return ui::ja("PC の音に入れるアプリを選んでいません");
                return {};
            case PcCapture::Status::NotSelected: break;
        }
        return !settings_.okeDirect && settings_.okeEndpoint.isEmpty() ? ui::ja("再生先を選んでください") : juce::String();
    }


    int pcAppSettingsOn() const
    {
        int count = 0;
        for (const auto& [key, entry] : pcApps_)
            count += entry->on ? 1 : 0;
        return count;
    }

    std::vector<ui::SlotView> slots(Column col) override
    {
        std::vector<ui::SlotView> out;
        for (const auto& s : controller_.slots(col)) {
            ui::SlotView v;
            v.name = s->description.name;
            v.mono = s->isMonoOnly();
            v.hasSide = s->hasSideInput();
            if (v.hasSide)
                v.keyText = keyName(s->keySource.load());
            using State = ui::SlotView::State;
            if (s->status == VstSlot::Status::LoadFailed) {
                v.state = State::Failed;
                v.message = ui::ja("読み込めませんでした");
            } else if (s->status == VstSlot::Status::NotLoaded) {
                v.state = State::NotLoaded;
            } else if (s->rateBlocked.load()) {
                v.state = State::RateBlocked;
                v.message = ui::ja("このレートでは使えません");
            } else if (s->isolated.load()) {
                v.state = State::Isolated;
                v.message = ui::ja("音の異常で止めました");
            } else if (!s->on.load()) {
                v.state = State::Off;
            }
            out.push_back(v);
        }
        return out;
    }

    void toggleSlot(Column col, int index) override
    {
        const auto& v = controller_.slots(col);
        if (juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            controller_.setSlotOn(col, index, !v[static_cast<size_t>(index)]->on.load());
    }

    void removeSlot(Column col, int index) override
    {
        const auto& v = controller_.slots(col);
        if (juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            windows_.erase(v[static_cast<size_t>(index)].get());
        controller_.removeSlot(col, index);
    }

    void moveSlot(Column col, int from, int to) override { controller_.moveSlot(col, from, to); }
    int filterRow(Column col) override { return controller_.filterAt(col); }
    void moveRow(Column col, int from, int to) override { controller_.moveRow(col, from, to); }

    void openSlot(Column col, int index) override
    {
        const auto& v = controller_.slots(col);
        if (!juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            return;
        const auto slot = v[static_cast<size_t>(index)];
        if (slot->status != VstSlot::Status::Loaded) {
            // 「未読み込み」と読めなかった行は、押すとその VST だけ読み込む（仕様書 9.4）
            juce::String error;
            controller_.loadSlot(col, index, error);
            return;
        }
        auto it = windows_.find(slot.get());
        if (it != windows_.end()) {
            it->second->toFront(true);
            return;
        }
        auto* key = slot.get();
        // VST の窓を作る間に固まる・落ちる VST がある。どれだったかを記録と次の起動の案内に残す
        const auto name = slot->description.name;
        AppLog::instance().write("open window of " + name);
        const double started = PcCapture::qpcSeconds();
        controller_.marker().markOpeningWindow(name);
        {
            HangWatch::Doing doing("opening the window of " + name);
            windows_[key] = std::make_unique<VstWindow>(slot, [this, key, alive = alive_] {
                juce::MessageManager::callAsync([this, key, alive] {
                    if (!alive->load())
                        return;
                    windows_.erase(key);
                    controller_.markDirty();   // 窓で変えた分を残す。変わっていなければ書かない
                });
            });
        }
        controller_.marker().clearLoading();
        // 最前面化の間は VST の窓も前に出す。ミキサーの後ろに隠れないように（仕様書 2.105）
        if (settings_.alwaysOnTop) {
            if (auto found = windows_.find(key); found != windows_.end() && found->second != nullptr)
                found->second->setAlwaysOnTop(true);
        }
        AppLog::instance().write("opened window of " + name + " in " + juce::String((PcCapture::qpcSeconds() - started) * 1000.0, 0) + " ms");
    }

    void resumeSlot(Column col, int index) override
    {
        const auto& v = controller_.slots(col);
        if (juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            v[static_cast<size_t>(index)]->resume();
    }

    // サイドチェイン（仕様書 9.5）
    ui::SettingsChoice slotKeys(Column col, int index) override
    {
        ui::SettingsChoice c;
        const auto& v = controller_.slots(col);
        if (!juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            return c;
        const int current = v[static_cast<size_t>(index)]->keySource.load();
        const auto keys = keyChoices();
        for (size_t i = 0; i < keys.size(); ++i) {
            c.items.add(keyName(keys[i]));
            if (keys[i] == current)
                c.selected = static_cast<int>(i);
        }
        return c;
    }

    bool slotKeyNeedsReload(Column col, int index, int choice) override
    {
        const auto keys = keyChoices();
        return juce::isPositiveAndBelow(choice, static_cast<int>(keys.size())) && controller_.slotKeyNeedsReload(col, index, keys[static_cast<size_t>(choice)]);
    }

    juce::String selectSlotKey(Column col, int index, int choice) override
    {
        const auto keys = keyChoices();
        const auto& v = controller_.slots(col);
        if (!juce::isPositiveAndBelow(choice, static_cast<int>(keys.size())) || !juce::isPositiveAndBelow(index, static_cast<int>(v.size())))
            return {};
        const int source = keys[static_cast<size_t>(choice)];
        const auto slot = v[static_cast<size_t>(index)];
        const bool reload = controller_.slotKeyNeedsReload(col, index, source);
        if (reload)
            windows_.erase(slot.get());   // 読み込み直すので、開いている窓は閉じる
        juce::String error;
        const bool ok = controller_.setSlotKey(col, index, source, error);
        AppLog::instance().write("side chain of " + slot->description.name + " set to " + juce::String(source) + (reload ? " with reload" : "") + (ok ? "" : ", failed: " + error));
        return ok ? juce::String() : (error.isNotEmpty() ? error : ui::ja("サイドチェインを有効にできませんでした"));
    }

    std::vector<juce::PluginDescription> plugins() override
    {
        auto list = catalog_.effects();
        if (static_cast<int>(list.size()) != lastLoggedPlugins_) {
            lastLoggedPlugins_ = static_cast<int>(list.size());
            AppLog::instance().write("plugin list has " + juce::String(lastLoggedPlugins_) + " effects, scanning " + juce::String(scanning_.load() ? "yes" : "no"));
        }
        return list;
    }

    ui::ScanProgress scanProgress() override
    {
        ui::ScanProgress p;
        p.running = scanning_.load();
        p.done = scanDone_.load();
        p.total = scanTotal_.load();
        p.excluded = static_cast<int>(catalog_.failures().size());
        p.note = scanNote();
        return p;
    }

    void addPlugin(Column col, const juce::PluginDescription& description) override
    {
        juce::String error;
        const double started = PcCapture::qpcSeconds();
        AppLog::instance().write("add plugin " + description.name + " from " + description.fileOrIdentifier);
        HangWatch::Doing doing("adding " + description.name);
        auto slot = controller_.addPlugin(col, description, error);
        AppLog::instance().write("added " + description.name + " in " + juce::String((PcCapture::qpcSeconds() - started) * 1000.0, 0) + " ms, loaded " + juce::String(slot->status == VstSlot::Status::Loaded ? "yes" : "no") + (error.isNotEmpty() ? ", " + error : juce::String()));
    }

    juce::StringArray vstFolders() override { return settings_.vstFolders; }

    void addVstFolder(const juce::File& folder) override
    {
        settings_.vstFolders.addIfNotAlreadyThere(folder.getFullPathName());
        saveSettings();
        startScan();
    }

    void removeVstFolder(int index) override
    {
        settings_.vstFolders.remove(index);
        saveSettings();
        startScan();
    }

    void rescan() override
    {
        // 全部を調べ直す（仕様書 9.2）。前は失敗した分だけだった（0.31・C8）
        // 動いている調べを先に止める。終わり際の保存が忘れた後のファイルを上書きして、失敗が読み戻ることがあった（0.31 の検査）
        cancelScan_.store(true);
        if (scanThread_.joinable())
            scanThread_.join();
        catalog_.forgetAll();
        // 調べるスレッドは最初にファイルを読み直すので、忘れたことも書いておく。書かないと失敗が戻って何も調べなかった（0.30 の検査）
        catalog_.save(folder_.getChildFile("catalog.xml"));
        startScan();
    }

    juce::StringArray excludedPlugins() override
    {
        juce::StringArray out;
        for (const auto& e : catalog_.failures())
            out.add(juce::File(e.path).getFileName() + ": " + ui::tr(e.failure));
        return out;
    }

    ui::SettingsChoice sampleRates() override
    {
        ui::SettingsChoice c;
        for (const double rate : availableRates()) {
            c.items.add(ui::formatSampleRate(rate));
            if (rate == rate_)
                c.selected = c.items.size() - 1;
        }
        return c;
    }

    void selectSampleRate(int index) override
    {
        const auto rates = availableRates();
        if (!juce::isPositiveAndBelow(index, static_cast<int>(rates.size())))
            return;
        // 同じレートなら開き直さない。配信の音が切れるので
        if (rates[static_cast<size_t>(index)] == rate_ && device_ != nullptr)
            return;
        settings_.rate = rates[static_cast<size_t>(index)];
        saveSettings();
        reopen(settings_.rate);   // ここで選んだときだけ、機材のレートを変える（仕様書 3.1）
    }

private:
    // ヘッドホンの出力の選択肢（仕様書 2.77・2.80）。「なし」と ASIO の出力の組だけ
    struct PhonesChoice {
        enum Kind { None, Asio } kind = None;
        int asio = -1;
    };

public:
    ui::SettingsChoice headphoneOutputs() override
    {
        // 欄の文字を出すとき（画面が 1 秒に何度も呼ぶ）。選ぶときに使う控え（phonesChoices_）には触らない
        std::vector<PhonesChoice> unused;
        return buildPhones(unused);
    }

    // 選ぶ欄を開くとき。並びを控えて、選んだ番号はこの控えで引く。開いている間に機材が開いたり一覧が替わったりしても、
    // 押した項目と違う出力を選ばない（1 回目の検査 A3。スピーカーを選んでハウリングするおそれ）
    ui::SettingsChoice headphoneMenu() override { return buildPhones(phonesChoices_); }

    // いちばん上に「なし」（仕様書 2.77）。その下に ASIO の出力の組。Windows の再生デバイスは遅れるのでやめた（2.80）。
    // WASAPI のときと ASIO の出力がないときは「なし」だけ
    ui::SettingsChoice buildPhones(std::vector<PhonesChoice>& choices)
    {
        ui::SettingsChoice c;
        choices.clear();
        c.items.add(ui::ja("なし"));
        choices.push_back({PhonesChoice::None});
        if (phonesOff())
            c.selected = 0;
        if (isWasapi() || device_ == nullptr)
            return c;
        const auto names = device_->getOutputChannelNames();
        for (int i = 0; i + 1 < names.size(); i += 2) {
            if (!phonesOff() && settings_.outChannel == i)
                c.selected = c.items.size();
            c.items.add(names[i] + " + " + names[i + 1]);
            choices.push_back({PhonesChoice::Asio, i});
        }
        return c;
    }

    void selectHeadphoneOutput(int index) override
    {
        // 番号は選ぶ欄を開いたとき（headphoneMenu）の並び。まだ開いていなければ今の並びで作る
        if (phonesChoices_.empty())
            (void)headphoneMenu();
        if (!juce::isPositiveAndBelow(index, static_cast<int>(phonesChoices_.size())))
            return;
        const auto choice = phonesChoices_[static_cast<size_t>(index)];
        // 控えは 1 回選んだら捨てる。次は欄を開き直したときの並びで選ぶ（2 回目の検査 6）
        phonesChoices_.clear();
        // WASAPI はいつも「なし」（2.80）。ASIO で選んだ形は覚えたまま変えない
        if (isWasapi())
            return;
        if (choice.kind == PhonesChoice::None) {
            AppLog::instance().write("headphones: none");
            settings_.phonesNone = true;
            settings_.outChannel = -1;
        } else {
            AppLog::instance().write("headphones: asio " + juce::String(choice.asio));
            settings_.phonesNone = false;
            settings_.outChannel = choice.asio;
        }
        rememberChannelNames();
        applyPhones();
        saveSettings();
    }

    bool phonesNone() override { return phonesOff(); }

    // ヘッドホンの出力を音のスレッドへ渡す（仕様書 2.77・2.80）
    void applyPhones()
    {
        // 鳴っている間に組を替えるときは、前の組で 10 ms 絞ってから替えて、新しい組で戻す。そのまま替えると前の組は鳴っていた所から 0 へ、
        // 新しい組は 0 から今の音へ 1 サンプルで跳んで両方でプツッと鳴った（最終チェック 1 回目の A3）
        const int next = phonesOff() ? -1 : settings_.outChannel;
        if (running_.load() && next != outChannel_.load()) {
            phonesHold_.store(true);
            juce::Thread::sleep(juce::jlimit(1, 800, juce::roundToInt(std::ceil(columnFadeSeconds() * 1000.0))));
        }
        outChannel_.store(next);
        phonesHold_.store(false);
        engine_->params.kOutputOnly.store(wasapiActive_.load());
        // ヘッドホンで BGM と効果音を聞いているか。聞いていなければ揃える位置に Lo を入れない（仕様書 2.82）
        engine_->params.phonesHeard.store(!phonesOff() && settings_.outChannel >= 0);
        // 効果音と BGM の出力する場所と別の出力も、すぐ見直す（ASIO の組がヘッドホンと重なるか）
        if (started_) {
            applySlotTargets();
            applyExtraOutput();
        }
    }

    juce::String hotkeyText() override
    {
        return keyName(settings_.hotkeyModifiers, settings_.hotkeyKey);
    }


    // --- 「ホットキー」のタブ（仕様書 2.30）---------------------------------------
    struct HotkeyTarget {
        int id = 0;
        juce::String label;
        unsigned modifiers = 0;
        unsigned key = 0;
    };

    // 最初からある列、足した列（画面の並び）の順
    std::vector<HotkeyTarget> hotkeyTargets() const
    {
        std::vector<HotkeyTarget> out;
        out.push_back({ui::kHotkeyVoiceMute, ui::ja("マイクのミュート（両方）"), settings_.hotkeyModifiers, settings_.hotkeyKey});
        // 仕様書 2.115。分けて使えないとき（OBS 以外の出力が「声だけ」でない）は効かない
        out.push_back({ui::kHotkeyVoiceMuteStream, ui::ja("マイクのミュート（配信だけ）"), settings_.voiceStreamModifiers, settings_.voiceStreamKey});
        out.push_back({ui::kHotkeyVoiceMuteOther, ui::ja("マイクのミュート（配信以外）"), settings_.voiceOtherModifiers, settings_.voiceOtherKey});
        out.push_back({ui::kHotkeyOkeMute, ui::ja("PC の音のミュート"), settings_.okeMuteModifiers, settings_.okeMuteKey});
        out.push_back({ui::kHotkeyVoiceReverb, ui::ja("マイクの内蔵リバーブ"), settings_.voiceReverbModifiers, settings_.voiceReverbKey});
        for (const int i : controller_.slotOrder()) {
            const auto& s = controller_.send(i);
            out.push_back({ui::kHotkeySlotMute + i, ui::ja("「") + s.name + ui::ja("」のミュート"), s.muteKey.modifiers, s.muteKey.key});
            // 別の入力の内蔵リバーブは 2.142 でなくしたので、そのキーも並べない（セーブデータのキーは残すが効かない）
        }
        // モニターの行。画面の並びと同じ（仕様書 2.52）
        const auto fixedMonitor = [&](MonitorPoint point, const char* text) {
            const auto at = static_cast<size_t>(point);
            out.push_back({ui::kHotkeyMonitorFixed + point, ui::ja(text), settings_.monitorKeyMods[at], settings_.monitorKeyCodes[at]});
        };
        fixedMonitor(VoicePre, "モニター：マイク（VST 前）");
        fixedMonitor(VoicePost, "モニター：マイク（VST 後）");
        for (const int i : controller_.slotOrder()) {
            const auto& s = controller_.send(i);
            out.push_back({ui::kHotkeySlotMonitor + i, ui::ja("モニター：「") + s.name + ui::ja("」"), s.monitorKey.modifiers, s.monitorKey.key});
        }
        fixedMonitor(OkePre, "モニター：PC の音（そのまま）");
        fixedMonitor(OkePost, "モニター：PC の音（VST・EQ 後）");
        fixedMonitor(MasterOut, "モニター：配信の音（VST 後）");
        // ジュークボックスのキー（仕様書 2.63）。「ホットキー」のタブには出さず、BGM の列の「キー設定」で入れる
        if (const int j = controller_.jukeboxSlot(); j >= 0) {
            const auto& keys = controller_.send(j).bgmKeys;
            for (int k = 0; k < kBgmKeys; ++k) {
                const auto& key = keys[static_cast<size_t>(k)];
                out.push_back({ui::kHotkeyBgm + k, bgmKeyLabel(k), key.modifiers, key.key});
            }
        }
        return out;
    }

    static bool isBgmKeyId(int id) { return id >= ui::kHotkeyBgm && id < ui::kHotkeyBgm + kBgmKeys; }

    static juce::String bgmKeyLabel(int k)
    {
        switch (k) {
            case kBgmKeyPlay: return ui::ja("BGM の再生");
            case kBgmKeyPause: return ui::ja("BGM の一時停止");
            case kBgmKeyPrevious: return ui::ja("BGM の前の曲");
            case kBgmKeyNext: return ui::ja("BGM の次の曲");
            default: return ui::ja("BGM の ") + juce::String(k - kBgmKeySong + 1) + ui::ja(" 曲目");
        }
    }

    // 鎖のマーク（仕様書 2.101）。同じ組か、片方の組がもう片方に入っている行（押すと一緒に動く）の名前。
    // exceptId の行と、ポン出しの exceptSlot / exceptPad の行は数えない。なければ空
    juce::String keyLinks(unsigned modifiers, unsigned key, int exceptId, int exceptSlot = -1, int exceptPad = -1) const
    {
        return keyLinks(hotkeyTargets(), modifiers, key, exceptId, exceptSlot, exceptPad);
    }
    // 行の一覧を作るときは、相手の一覧を 1 回だけ作って渡す（v1.00 の最適化。前は行ごとに作り直していた）
    juce::String keyLinks(const std::vector<HotkeyTarget>& targets, unsigned modifiers, unsigned key, int exceptId, int exceptSlot = -1, int exceptPad = -1) const
    {
        const auto mine = ui::chordOf(modifiers, key);
        if (mine.empty())
            return {};
        juce::StringArray names, larger;
        // マイクのミュートの 3 つの間で、片方の組がもう片方に入っているときは一緒には動かない（仕様書 2.123）
        const auto micMute = [](int id) { return id == ui::kHotkeyVoiceMute || id == ui::kHotkeyVoiceMuteStream || id == ui::kHotkeyVoiceMuteOther; };
        for (const auto& target : targets) {
            const auto theirs = ui::chordOf(target.modifiers, target.key);
            if (target.id == exceptId || !ui::chordsLinked(mine, theirs))
                continue;
            const auto name = target.label.startsWith(ui::ja("「")) ? target.label : ui::ja("「") + target.label + ui::ja("」");
            if (micMute(exceptId) && micMute(target.id) && mine.count != theirs.count)
                larger.add(name);
            else
                names.add(name);
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            if (!s.exists || s.kind != SlotPad)
                continue;
            for (int p = 0; p < PadPlayer::kPads; ++p) {
                const auto& other = s.padKeys[static_cast<size_t>(p)];
                if (!(i == exceptSlot && p == exceptPad) && ui::chordsLinked(mine, ui::chordOf(other.modifiers, other.key)))
                    names.add(ui::ja("「") + s.name + ui::ja("」の ") + juce::String(p + 1));
            }
        }
        juce::String text = names.isEmpty() ? juce::String() : ui::ja("一緒に動きます：") + names.joinIntoString(ui::ja("・"));
        if (!larger.isEmpty())
            text << (text.isEmpty() ? juce::String() : ui::ja("。")) << ui::ja("大きい組だけ動きます：") << larger.joinIntoString(ui::ja("・"));
        return text;
    }

    std::vector<ui::HotkeyRow> hotkeyRows() override { return hotkeyRowsWhere(false); }

    // ジュークボックスのキー（仕様書 2.63）。BGM の列の「キー設定」の小窓に出す
    std::vector<ui::HotkeyRow> bgmKeyRows() override { return hotkeyRowsWhere(true); }

    std::vector<ui::HotkeyRow> hotkeyRowsWhere(bool bgm)
    {
        std::vector<ui::HotkeyRow> rows;
        const auto targets = hotkeyTargets();
        for (const auto& target : targets) {
            if (isBgmKeyId(target.id) != bgm)
                continue;
            ui::HotkeyRow row;
            row.id = target.id;
            row.label = target.label;
            row.key = target.key != 0 ? keyName(target.modifiers, target.key) : juce::String();
            // ほかのアプリやほかの行と同じキーでも効く。言葉を出すのはフックをかけられなかったときだけ（仕様書 2.101）
            if (!hotkeysPaused_ && target.key != 0 && keysFailed())
                row.problem = keysFailedText();
            if (target.key != 0)
                row.linked = keyLinks(targets, target.modifiers, target.key, target.id);
            if (target.key != 0 && row.problem.isEmpty() && settings_.okeDirect && isMonitorBlockedByDirect(target.id - ui::kHotkeyMonitorFixed))
                row.problem = ui::ja("デスクトップ音声を直接流している間は効きません");
            if (target.key != 0 && row.problem.isEmpty() && (target.id == ui::kHotkeyVoiceMuteStream || target.id == ui::kHotkeyVoiceMuteOther) && !ui::voiceMuteSplitUsable(engine_->params))
                row.problem = ui::ja("OBS 以外の出力が「声だけ」のときだけ効きます");
            rows.push_back(row);
        }
        return rows;
    }

    // どのキーでも 1〜3 つ。ほかの行と同じキーでも断らない（仕様書 2.101）。key は詰めた Code（Mods は 0）
    juce::String setHotkeyFor(int id, unsigned key) override
    {
        if (!ui::validKeyCode(key))
            return {};
        storeHotkey(id, 0, key);
        AppLog::instance().write("hotkey set " + juce::String(id) + " " + keyName(0, key));
        return {};
    }

    void clearHotkeyFor(int id) override
    {
        storeHotkey(id, 0, 0);
        AppLog::instance().write("hotkey cleared " + juce::String(id));
    }

    void storeHotkey(int id, unsigned modifiers, unsigned key)
    {
        if (id == ui::kHotkeyVoiceMute) {
            settings_.hotkeyModifiers = modifiers;
            settings_.hotkeyKey = key;
            saveSettings();
            startHotkey();
        } else if (id == ui::kHotkeyOkeMute || id == ui::kHotkeyVoiceReverb) {
            (id == ui::kHotkeyOkeMute ? settings_.okeMuteModifiers : settings_.voiceReverbModifiers) = modifiers;
            (id == ui::kHotkeyOkeMute ? settings_.okeMuteKey : settings_.voiceReverbKey) = key;
            saveSettings();
            applyMuteKeys();
        } else if (id == ui::kHotkeyVoiceMuteStream || id == ui::kHotkeyVoiceMuteOther) {
            // 仕様書 2.115
            (id == ui::kHotkeyVoiceMuteStream ? settings_.voiceStreamModifiers : settings_.voiceOtherModifiers) = modifiers;
            (id == ui::kHotkeyVoiceMuteStream ? settings_.voiceStreamKey : settings_.voiceOtherKey) = key;
            saveSettings();
            applyMuteKeys();
        } else if (id >= ui::kHotkeyMonitorFixed && id < ui::kHotkeyMonitorFixed + kMonitorPointCount) {
            settings_.monitorKeyMods[static_cast<size_t>(id - ui::kHotkeyMonitorFixed)] = modifiers;
            settings_.monitorKeyCodes[static_cast<size_t>(id - ui::kHotkeyMonitorFixed)] = key;
            saveSettings();
            applyMuteKeys();
        } else if (id >= ui::kHotkeySlotMonitor && id < ui::kHotkeySlotMonitor + kMaxSends) {
            controller_.setSlotKey(id - ui::kHotkeySlotMonitor, 2, modifiers, key);
            applyMuteKeys();
        } else if (id >= ui::kHotkeySlotReverb && id < ui::kHotkeySlotReverb + kMaxSends) {
            controller_.setSlotKey(id - ui::kHotkeySlotReverb, 1, modifiers, key);
            applyMuteKeys();
        } else if (id >= ui::kHotkeySlotMute && id < ui::kHotkeySlotMute + kMaxSends) {
            controller_.setSlotKey(id - ui::kHotkeySlotMute, 0, modifiers, key);
            applyMuteKeys();
        } else if (isBgmKeyId(id)) {
            controller_.setBgmKey(id - ui::kHotkeyBgm, modifiers, key);
            applyMuteKeys();
        }
    }

    // ミュートと内蔵リバーブのキーを登録し直す。変わっていなければ何もしない（声の配信ミュートは startHotkey）
    void applyMuteKeys()
    {
        if (hotkeysPaused_ || down_)
            return;
        std::vector<GlobalHotkeys::Key> keys;
        std::vector<int> ids;
        juce::String signature;
        for (const auto& target : hotkeyTargets()) {
            if (target.id == ui::kHotkeyVoiceMute || target.key == 0)
                continue;
            keys.push_back({target.modifiers, target.key});
            ids.push_back(target.id);
            signature << target.id << "=" << static_cast<int>(target.modifiers) << "+" << static_cast<int>(target.key) << ",";
        }
        if (signature == muteKeysApplied_)
            return;
        muteKeysApplied_ = signature;
        muteKeyIds_ = ids;
        const int count = static_cast<int>(keys.size());
        std::vector<ui::KeyChord> chords;
        for (const auto& k : keys)
            chords.push_back(ui::chordOf(k.modifiers, k.key));
        // キーのスレッドから直接切り替える。画面が止まっていても効く
        muteHotkeys_.start(std::move(keys), [this, ids, chords](int index) {
            if (juce::isPositiveAndBelow(index, static_cast<int>(ids.size())))
                pressHotkey(ids[static_cast<size_t>(index)], chords[static_cast<size_t>(index)]);
        });
        if (count > 0)
            AppLog::instance().write("mute keys set " + juce::String(count) + (muteHotkeys_.registered() ? juce::String() : ", the keyboard hook is not running"));
    }

    // デスクトップ音声を直接流している間は、PC の音と配信に流す音のモニターは押せない（仕様書 7.5。画面のボタンと同じ）
    static bool isMonitorBlockedByDirect(int point) { return point == OkePre || point == OkePost || point == MasterOut; }

    // マイクのミュートの 3 つのキー（仕様書 2.115・2.123）。キーのスレッドから。
    // 3 つの間で片方の組がもう片方に入っているときは、キーの多い組だけ動く（先に動いた小さい組は戻す）
    bool pressMicMuteKey(ui::VoiceMuteSide side, const ui::KeyChord& chord)
    {
        auto& p = engine_->params;
        // 分けて使えないときの「配信だけ」「配信以外」は何もしないので、比べる相手にも入れない（「両方」は今までどおり動く）
        if (side != ui::VoiceMuteSide::Both && !ui::voiceMuteSplitUsable(p))
            return false;
        const auto snapshot = [&p] {
            MicMuteState s;
            for (int i = 0; i < kVoiceStrips; ++i) {
                s.stream[static_cast<size_t>(i)] = p.voiceMutes[static_cast<size_t>(i)].load(std::memory_order_relaxed);
                s.other[static_cast<size_t>(i)] = p.voiceMutesOther[static_cast<size_t>(i)].load(std::memory_order_relaxed);
            }
            return s;
        };
        const auto& hook = KeyHookService::instance();
        switch (micMuteGate_.press(chord, hook.heldForCallback(), hook.pressForCallback(), hook.keyForCallback())) {
            case ui::MicMuteGate::Do::Skip:
                AppLog::instance().write("mic mute key skipped, a larger key set already acted");
                return true;
            case ui::MicMuteGate::Do::RestoreThenRun:
                for (int i = 0; i < kVoiceStrips; ++i) {
                    p.voiceMutes[static_cast<size_t>(i)].store(micMuteBefore_.stream[static_cast<size_t>(i)], std::memory_order_relaxed);
                    p.voiceMutesOther[static_cast<size_t>(i)].store(micMuteBefore_.other[static_cast<size_t>(i)], std::memory_order_relaxed);
                }
                AppLog::instance().write("mic mute key undid the smaller key set first");
                break;
            case ui::MicMuteGate::Do::Run:
                micMuteBefore_ = snapshot();
                break;
        }
        ui::pressVoiceMuteAll(p, side);
        return true;
    }

    // キーのスレッドから。画面のボタンを押すのと同じ切り替え。atomic だけを触る。
    // chord はそのキーの組（マイクのミュートの 3 つの重なりを見る・仕様書 2.123）。試験から呼ぶときは空でよい
    void pressHotkey(int id, const ui::KeyChord& chord = {})
    {
        auto& p = engine_->params;
        if (isBgmKeyId(id)) {
            pressBgmKey(id - ui::kHotkeyBgm);
            hotkeyPressed_.store(true);
            return;
        }
        const auto flip = [](std::atomic<bool>& b) { b.store(!b.load(std::memory_order_relaxed), std::memory_order_relaxed); };
        if (id == ui::kHotkeyOkeMute) {
            flip(p.okeMute);
        } else if (id == ui::kHotkeyVoiceMuteStream || id == ui::kHotkeyVoiceMuteOther) {
            // マイクのミュートの「配信だけ」「配信以外」（仕様書 2.115）。分けて使えないときは何もしない
            if (!pressMicMuteKey(id == ui::kHotkeyVoiceMuteStream ? ui::VoiceMuteSide::Stream : ui::VoiceMuteSide::Other, chord)) {
                AppLog::instance().write("hotkey pressed " + juce::String(id) + " but the extra output is not voice only");
                return;
            }
        } else if (id == ui::kHotkeyVoiceReverb) {
            // 左右別なら両方をそろえる（声のミュートと同じ考え方）
            auto& left = p.stripFx[static_cast<size_t>(stripFxOfVoice(0))].reverbOn;
            const bool on = !left.load(std::memory_order_relaxed);
            left.store(on, std::memory_order_relaxed);
            if (p.voiceSplit.load(std::memory_order_relaxed))
                p.stripFx[static_cast<size_t>(stripFxOfVoice(1))].reverbOn.store(on, std::memory_order_relaxed);
        } else if (id >= ui::kHotkeyMonitorFixed && id < ui::kHotkeyMonitorFixed + kMonitorPointCount) {
            const int point = id - ui::kHotkeyMonitorFixed;
            if (!(p.okeDirect.load(std::memory_order_relaxed) && isMonitorBlockedByDirect(point)))
                flip(p.monitorOn[static_cast<size_t>(point)]);
        } else if (id >= ui::kHotkeySlotMonitor && id < ui::kHotkeySlotMonitor + kMaxSends) {
            // BGM の行だけは BGM の経路（画面の monitorPointOf と同じ）
            const int i = id - ui::kHotkeySlotMonitor;
            const bool bgm = p.slotKind[static_cast<size_t>(i)].load(std::memory_order_relaxed) == SlotJukebox;
            flip(p.monitorOn[static_cast<size_t>(bgm ? BgmOut : sendReturnPoint(i))]);
        } else if (id >= ui::kHotkeySlotReverb && id < ui::kHotkeySlotReverb + kMaxSends) {
            // 別の入力の内蔵リバーブはなくした（仕様書 2.142）。キーは登録しないので来ないが、来ても何もしない
        } else if (id >= ui::kHotkeySlotMute && id < ui::kHotkeySlotMute + kMaxSends) {
            const int i = id - ui::kHotkeySlotMute;
            if (p.slotKind[static_cast<size_t>(i)].load(std::memory_order_relaxed) == SlotJukebox)
                flip(p.bgmMute);
            else
                flip(p.sendMutes[static_cast<size_t>(i)]);
        }
        hotkeyPressed_.store(true);
        AppLog::instance().write("hotkey pressed " + juce::String(id));
    }

    // ジュークボックスのキー（仕様書 2.63）。キーのスレッドから。画面のボタンと同じ動き。
    // 曲の一覧は画面のスレッドのものなので読まない。読み込みの側の atomic で曲があるかを見る
    void pressBgmKey(int k)
    {
        auto& p = engine_->params;
        const auto hasSong = [this](int row) { return bgmReader_.songStatus(row) != BgmReader::Status::Empty; };
        bool any = false;
        for (int row = 0; row < kJukeboxSongs && !any; ++row)
            any = hasSong(row);
        if (k == kBgmKeyPlay) {
            if (any) {
                bgmReader_.recheck();
                p.bgmTransport.store(BgmPlayer::Playing);
            }
        } else if (k == kBgmKeyPause) {
            if (any)
                p.bgmTransport.store(BgmPlayer::Paused);
        } else if (k == kBgmKeyPrevious) {
            bgmReader_.previous();
        } else if (k == kBgmKeyNext) {
            bgmReader_.next();
        } else if (k >= kBgmKeySong && k < kBgmKeys && hasSong(k - kBgmKeySong)) {
            bgmReader_.jumpTo(k - kBgmKeySong);
            p.bgmTransport.store(BgmPlayer::Playing);
        }
        AppLog::instance().write("bgm key pressed " + juce::String(k));
    }

    // --- 「VST」のタブ（仕様書 2.31）------------------------------------------------
    std::vector<ui::ExcludedPlugin> excludedList() override
    {
        std::vector<ui::ExcludedPlugin> out;
        for (const auto& e : catalog_.failures())
            out.push_back({e.path, juce::File(e.path).getFileName(), ui::tr(e.failure)});
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.file.compareIgnoreCase(b.file) < 0; });
        return out;
    }

    // 1 本だけ、ほかと同時にせず、長く待って調べ直す。窓は閉じない（ライセンスの窓などに答えられるように）
    void rescanOne(const juce::String& path) override
    {
        if (singleRunning_.load() || scanning_.load())
            return;
        if (singleThread_.joinable())
            singleThread_.join();
        {
            std::lock_guard<std::mutex> lock(singleMutex_);
            singleFile_ = juce::File(path).getFileName();
            singleResult_.clear();
            singleFailed_ = false;
        }
        singleCount_.store(0);
        singleCancel_.store(false);
        singleStarted_ = juce::Time::getMillisecondCounterHiRes();
        singleRunning_.store(true);
        AppLog::instance().write("rescan one " + path);
        const auto cache = folder_.getChildFile("catalog.xml");
        singleThread_ = std::thread([this, path, cache] {
            auto entry = PluginCatalog::scanInChildProcess(thisExe_, path, PluginCatalog::kSingleTimeoutMs, {}, [this](int count) { singleCount_.store(count); }, &singleCancel_);
            const bool cancelled = singleCancel_.load();
            if (!cancelled) {
                catalog_.put(entry);
                catalog_.save(cache);
            }
            {
                std::lock_guard<std::mutex> lock(singleMutex_);
                singleFailed_ = cancelled || entry.failure.isNotEmpty();
                if (cancelled)
                    singleResult_ = ui::ja("やめました");
                else if (entry.failure.isEmpty())
                    singleResult_ = ui::ja("調べ終わりました。VST の一覧に入りました（") + juce::String(static_cast<int>(entry.plugins.size())) + ui::ja(" 本）");
                else
                    singleResult_ = ui::tr(entry.failure);
            }
            AppLog::instance().write("rescan one finished: " + (cancelled ? juce::String("cancelled") : scanLine(entry)));
            singleRunning_.store(false);
        });
    }

    void cancelRescanOne() override { singleCancel_.store(true); }

    ui::SingleScan singleScan() override
    {
        ui::SingleScan s;
        s.running = singleRunning_.load();
        s.count = singleCount_.load();
        if (s.running)
            s.seconds = (juce::Time::getMillisecondCounterHiRes() - singleStarted_) / 1000.0;
        std::lock_guard<std::mutex> lock(singleMutex_);
        s.file = singleFile_;
        s.result = singleResult_;
        s.failed = singleFailed_;
        return s;
    }

    // 4 本同時に調べている間の、中の VST が多いファイルの言葉
    juce::String scanNote() const
    {
        std::lock_guard<std::mutex> lock(singleMutex_);
        return scanNote_;
    }

    ui::LoudnessView loudness() override
    {
        const auto l = engine_->loudness();
        return {l.momentary, l.shortTerm, l.integrated, l.seconds};
    }
    void resetLoudness() override
    {
        engine_->params.loudnessReset.store(true);
        AppLog::instance().write("loudness measured again from now");
    }

    // スキン（仕様書 2.50）。設定には名前で残す。番号は増やすと変わるので使わない
    int skin() override { return ui::skinIndexOf(settings_.skin); }
    void setSkin(int index) override
    {
        if (!juce::isPositiveAndBelow(index, ui::skinCount()))
            return;
        settings_.skin = ui::skinId(index);
        saveSettings();
        AppLog::instance().write("skin " + settings_.skin);
    }

    // スキンを読み込む・外す（仕様書 2.69）。設定のフォルダの skins に写す
    juce::File skinsFolder() const { return folder_.getChildFile("skins"); }
    ui::SkinImport importSkin(const juce::File& file, bool overwrite) override
    {
        auto r = ui::importSkinInto(skinsFolder(), file, overwrite);
        AppLog::instance().write("import skin " + file.getFileName() + ": " + (r.error.isNotEmpty() ? r.error : r.exists ? juce::String("same name") : "ok as " + r.name));
        return r;
    }
    bool removeSkin(int index) override
    {
        const auto id = ui::skinId(index);
        if (!ui::removeImportedSkin(skinsFolder(), index))
            return false;
        AppLog::instance().write("removed skin " + id);
        // 使っていたスキンを外したらデフォルトへ
        if (settings_.skin == id) {
            settings_.skin = "default";
            saveSettings();
        }
        return true;
    }
    // 開いている VST の窓のタイトルバーも合わせる
    void tintVstWindows()
    {
        for (auto& [key, window] : windows_)
            if (window != nullptr) {
                window->setBackgroundColour(ui::colour::window);
                tintTitleBar(*window);
            }
    }

    // 録音機（仕様書 2.49）
    ui::RecorderView recorder() override
    {
        const auto t = tape_.view();
        ui::RecorderView v;
        v.state = t.state;
        v.position = t.position;
        v.length = t.length;
        v.saved = t.saved;
        v.gap = t.gap;
        v.problem = t.problem;
        v.saving = t.saving;
        v.saveProgress = t.saveProgress;
        return v;
    }
    void recorderRecord() override
    {
        const auto refused = tape_.record();
        if (refused.isNotEmpty())
            AppLog::instance().write("recorder refused: " + refused);
    }
    void recorderStop() override { tape_.stop(); }
    void recorderDiscard() override
    {
        tape_.discard();
        AppLog::instance().write("recorder discarded the tape");
    }
    void recorderPlay() override { tape_.togglePlay(); }
    void recorderSeek(double seconds) override { tape_.seek(seconds); }
    juce::String recorderSave(const juce::File& file) override
    {
        tape_.save(file);
        AppLog::instance().write("recorder saving to " + file.getFullPathName());
        // 保存の窓で選んだフォルダーを次の保存先にする（仕様書 2.67）。一時ファイルの置き場には保存できないので覚えない
        const auto parent = file.getParentDirectory();
        if (parent != recordingFolderNow()) {
            settings_.recordingSaveFolder = parent.getFullPathName();
            settings_.lastRecordingFile = file.getFullPathName();
            saveSettings();
        }
        return {};
    }
    bool recorderUnsaved() const { return tape_.hasUnsaved(); }

    // Windows の終了のとき。返した後はいつ止められるか分からないので、先に全部を保存して「正しく終わった」と書く（0.30 の検査）
    void saveForWindowsExit()
    {
        // 前回の案内を待っている間は、まだ何も読み込んでいない。保存すると空の状態で上書きする（0.31・A1）。
        // 案内も次の起動でもう一度出す
        if (!started_)
            return;
        controller_.saveNow();
        saveSettings();
        controller_.flushSaves();   // 設定も書き終えてから閉じた印を書く（仕様書 2.124）
        controller_.marker().markCleanExit();
        AppLog::instance().write("saved for the Windows shutdown");
    }
    void discardTapeOnQuit() { discardTape_ = true; }
    // 試験用（仕様書 2.124）
    SaveWriter& saveWriterForTest() { return controller_.saveWriter(); }
    bool settingsSaveFailedForTest() const { return settingsSaveFailed_; }
    bool sessionSaveFailingForTest() const { return controller_.saveFailing(); }
    void setTapeRateForTest(double rate) { tape_.setDeviceRate(rate); }
    MixerEngine& engineForTest() { return *engine_; }
    void timerTickForTest() { timerCallback(); }   // 1 秒に 10 回の定期の処理 1 回分。重さを測る道具が呼ぶ（test_app --bench-ui）
    MixerController& controllerForTest() { return controller_; }
    void runInsidePanelForTest(const std::function<void()>& panel) { runInsidePanel(panel); }

    // 録音の一時ファイルの置き場。空なら設定のフォルダの中（仕様書 2.49）
    juce::String recordingFolder() override { return recordingFolderNow().getFullPathName(); }
    void setRecordingFolder(const juce::File& folder) override
    {
        settings_.recordingFolder = folder == juce::File() ? juce::String() : folder.getFullPathName();
        saveSettings();
        tape_.setFolder(recordingFolderNow());
        AppLog::instance().write("recording folder " + recordingFolderNow().getFullPathName());
    }

    // 録音の保存先（仕様書 2.67）。空ならミュージック。見つからないときは名前を残してミュージックで開く
    juce::String recordingSaveFolder() override
    {
        return settings_.recordingSaveFolder.isNotEmpty() ? settings_.recordingSaveFolder : juce::File::getSpecialLocation(juce::File::userMusicDirectory).getFullPathName();
    }
    void setRecordingSaveFolder(const juce::File& folder) override
    {
        settings_.recordingSaveFolder = folder == juce::File() ? juce::String() : folder.getFullPathName();
        saveSettings();
        AppLog::instance().write("recording save folder " + recordingSaveFolder());
    }
    void openRecordingSaveFolder() override
    {
        const juce::File configured(settings_.recordingSaveFolder.isNotEmpty() ? settings_.recordingSaveFolder : juce::String());
        const auto folder = settings_.recordingSaveFolder.isNotEmpty() && configured.isDirectory() ? configured : juce::File::getSpecialLocation(juce::File::userMusicDirectory);
        const juce::File last(settings_.lastRecordingFile.isNotEmpty() ? settings_.lastRecordingFile : juce::String());
        const bool select = settings_.lastRecordingFile.isNotEmpty() && last.existsAsFile() && last.getParentDirectory() == folder;
        AppLog::instance().write("open the recording folder " + folder.getFullPathName() + (select ? " with the last recording" : ""));
        if (revealForTest_) {
            revealForTest_(select ? last : folder, select);
            return;
        }
        if (select)
            last.revealToUser();
        else
            folder.startAsProcess();
    }
    // 試験ではエクスプローラーを開かずに、開く先を受け取る
    void setRevealForTest(std::function<void(const juce::File&, bool)> f) { revealForTest_ = std::move(f); }

    // ミュート中の知らせ（仕様書 2.64）と大きさを揃える（2.65）の設定
    bool muteAlertFlash() override { return settings_.muteAlertFlash; }
    void setMuteAlertFlash(bool on) override
    {
        settings_.muteAlertFlash = on;
        saveSettings();
    }
    bool muteAlertChime() override { return settings_.muteAlertChime; }
    void setMuteAlertChime(bool on) override
    {
        settings_.muteAlertChime = on;
        saveSettings();
    }
    void playMuteChime() override { engine_->params.muteChime.fetch_add(1, std::memory_order_relaxed); }

    // 配信前の音合わせ（仕様書 2.66）
    void startSoundCheck() override
    {
        auto& p = engine_->params;
        checkRun_ = p.soundCheckRun.fetch_add(1) + 1;
        p.soundCheckOn.store(true);
        AppLog::instance().write("sound check started");
    }
    void stopSoundCheck() override
    {
        if (engine_->params.soundCheckOn.exchange(false))
            AppLog::instance().write("sound check stopped");
    }
    ui::SoundCheckView soundCheck() override
    {
        const auto c = engine_->soundCheck();
        ui::SoundCheckView v;
        v.valid = c.run == checkRun_;
        if (!v.valid)
            return v;
        v.seconds = c.seconds;
        v.voicedSeconds = c.voicedSeconds;
        v.streamIntegrated = c.integrated[MixerEngine::CheckStream];
        v.streamShort = c.shortTerm[MixerEngine::CheckStream];
        v.voiceIntegrated = c.integrated[MixerEngine::CheckVoice];
        v.voiceShort = c.shortTerm[MixerEngine::CheckVoice];
        v.otherIntegrated = c.integrated[MixerEngine::CheckOther];
        v.preIntegrated = c.integrated[MixerEngine::CheckPre];
        v.preShort = c.shortTerm[MixerEngine::CheckPre];
        return v;
    }
    // 音量の自動調整（仕様書 2.113）
    ui::AutoGainView autoGain() override
    {
        const auto a = engine_->autoGainState();
        return {a.db, a.guarding};
    }
    void startAutoGainMeasure() override
    {
        auto& p = engine_->params;
        autoRun_ = p.autoGainMeasureRun.fetch_add(1) + 1;
        p.autoGainMeasureOn.store(true);
        AppLog::instance().write("auto gain measure started");
    }
    void stopAutoGainMeasure() override
    {
        if (engine_->params.autoGainMeasureOn.exchange(false))
            AppLog::instance().write("auto gain measure stopped");
    }
    ui::AutoGainMeasureView autoGainMeasure() override
    {
        const auto a = engine_->autoGainState();
        ui::AutoGainMeasureView v;
        v.valid = a.measureRun == autoRun_;
        if (!v.valid)
            return v;
        v.seconds = a.measureSeconds;
        v.integrated = a.measureIntegrated;
        v.shortTerm = a.measureShort;
        return v;
    }
    void setAutoGainMeasured(double lufs) override
    {
        AppLog::instance().write("auto gain measured " + juce::String(lufs, 2) + " LUFS");
        MixerModel::setAutoGainMeasured(lufs);
    }
    void muteAlertChanged(bool alerting) override { AppLog::instance().write(alerting ? "voice while muted, telling" : "voice while muted, stopped telling"); }
    bool matchLoudness() override { return settings_.matchLoudness; }
    void setMatchLoudness(bool on) override
    {
        settings_.matchLoudness = on;
        engine_->params.matchLoudness.store(on);
        saveSettings();
        AppLog::instance().write(on ? "match loudness on" : "match loudness off");
    }

    // × でタスクトレイにしまう（仕様書 2.37）
    bool trayOnClose() override { return settings_.trayOnClose; }
    void setTrayOnClose(bool on) override
    {
        if (settings_.trayOnClose == on)
            return;
        settings_.trayOnClose = on;
        saveSettings();
        AppLog::instance().write(on ? "close button hides in the tray" : "close button quits");
        if (onTrayChanged)
            onTrayChanged(on);
    }
    std::function<void(bool)> onTrayChanged;   // 本体がトレイのアイコンを出し入れする

    // 最前面化（仕様書 2.105）。設定に残して次の起動でも同じにする
    bool alwaysOnTop() override { return settings_.alwaysOnTop; }
    void setAlwaysOnTop(bool on) override
    {
        if (settings_.alwaysOnTop == on)
            return;
        settings_.alwaysOnTop = on;
        saveSettings();
        AppLog::instance().write(on ? "window always on top" : "window not on top");
        // 開いている VST の窓も揃える。ミキサーの後ろに隠れないように
        for (auto& [slotKey, window] : windows_)
            if (window != nullptr)
                window->setAlwaysOnTop(on);
        if (onAlwaysOnTopChanged)
            onAlwaysOnTopChanged(on);
    }
    std::function<void(bool)> onAlwaysOnTopChanged;   // 本体が窓を最前面にする／戻す

    // 半透明化（仕様書 2.108）。設定に残して次の起動でも同じにする
    bool translucent() override { return settings_.translucent; }
    void setTranslucent(bool on) override
    {
        if (settings_.translucent == on)
            return;
        settings_.translucent = on;
        saveSettings();
        AppLog::instance().write(on ? "window translucent" : "window opaque");
        if (onTranslucentChanged)
            onTranslucentChanged(on);
    }
    std::function<void(bool)> onTranslucentChanged;   // 本体が窓を透かす／戻す

    // 画面の言語（仕様書 2.145）。選び直したら設定に残し、次の起動から効く
    int languageChoice() override
    {
        lang::Lang l = lang::current();
        lang::parse(settings_.language, l);
        return static_cast<int>(l);
    }
    void setLanguageChoice(int choice) override
    {
        const auto code = juce::String(lang::codeOf(static_cast<lang::Lang>(juce::jlimit(0, 2, choice))));
        if (settings_.language == code)
            return;
        settings_.language = code;
        saveSettings();
        AppLog::instance().write("language " + code + " (from the next start)");
    }
    bool trayNoticeShown() const { return settings_.trayNoticeShown; }
    void markTrayNoticeShown()
    {
        settings_.trayNoticeShown = true;
        saveSettings();
    }

    // しまう間は VST の窓も隠して、出すときに戻す
    void hideVstWindows()
    {
        hiddenWindows_.clear();
        for (auto& [key, window] : windows_)
            if (window != nullptr && window->isVisible()) {
                window->setVisible(false);
                hiddenWindows_.push_back(key);
            }
    }
    void showVstWindows()
    {
        for (const auto* key : hiddenWindows_)
            if (const auto it = windows_.find(key); it != windows_.end() && it->second != nullptr)
                it->second->setVisible(true);
        hiddenWindows_.clear();
    }

    // Windows の起動時に開く（仕様書 2.38）
    bool startWithWindows() override { return startup_.exists(); }
    juce::String setStartWithWindows(bool on) override
    {
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        const bool ok = on ? startup_.create(exe) : startup_.remove();
        AppLog::instance().write(juce::String(on ? "start with Windows: on " : "start with Windows: off ") + (ok ? "done" : "failed") + " (" + startup_.file().getFullPathName() + ")");
        if (ok)
            return {};
        return on ? ui::ja("スタートアップに登録できませんでした") : ui::ja("スタートアップから外せませんでした");
    }
    juce::String startupNote() override { return startup_.disabledInTaskManager() ? ui::ja("タスクマネージャーで無効になっています") : juce::String(); }

    double displayScale() override { return settings_.scale; }

    void setDisplayScale(double scale) override
    {
        settings_.scale = scale;
        saveSettings();
        if (onDisplayScaleChanged)
            onDisplayScaleChanged(scale);
    }

    // 今は測れない理由（仕様書 2.95）。画面は【測定する】を押す前にこれを出す。startMeasure も同じ理由で断る
    juce::String measureBlockedReason() override
    {
        if (device_ == nullptr || !running_.load())
            return ui::ja("機材が動いていないので測れません");
        // 計算の段でやめた前の測定の計算が、まだ測定の入れ物を読んでいる。測り直すと新しい録音と取り合い、
        // 録り終えたところで画面のスレッドが前の計算を待って止まった（192 kHz で 10 秒を超える。最終チェック 1 回目の B3）
        if (analysis_.joinable() && !analysisDone_.load())
            return ui::ja("前の測定の計算が終わるまでお待ちください");
        // 「別の再生先から取る」でヘッドホンの出力をまだ選んでいない（初回の小窓で選ぶ前）ときは、選んでから測る。
        // 選んでいないとテスト音がどこにも出ず、「届きませんでした」を繰り返した（2.95 の検査）。
        // 選んでいない間も揃え方は「Windows から直接聞く形」（2.129）になるが、測るのは出力を決めてから（「なし」を選んでもよい）
        if (!settings_.okeDirect && !phonesOff() && (settings_.outChannel < 0 || (deviceOutputs_ > 0 && settings_.outChannel + 1 >= deviceOutputs_)))
            return ui::ja("ヘッドホンの出力を選んでから測ってください");
        // ヘッドホンの音をマイクで拾う測り（6.6）は、PC の音をモニターで聞いているときだけ。
        // 「なし」と WASAPI（いつも「なし」・2.80）ではヘッドホンへ何も出さないので PC の音を Windows から直接聞く形（2.129）になり、
        // デスクトップ音声を直接のときと同じく Windows の再生先へ流して測る（6.7）。前は「なし」と WASAPI の「別の再生先から取る」では測れなかった
        return {};
    }

    void startMeasure() override
    {
        // 前の結果は先に消す。機材が止まっているときに前の結果が残って、測れたように見えた（2.95 の検査）
        measureResult_.clear();
        measureOk_ = false;
        if (const auto reason = measureBlockedReason(); reason.isNotEmpty()) {
            measureResult_ = reason + ui::ja("。何も変えていません");
            return;
        }
        // デスクトップ音声を直接のときは、Windows の再生先からテスト音を流して測る（6.7・2.22）。
        // 「別の再生先から取る」で PC の音を Windows から直接聞いているときも同じ（仕様書 2.129）
        directMeasuring_ = engine_->pcHeardDirect();
        if (directMeasuring_ && capture_.connectedId().isEmpty()) {
            directMeasuring_ = false;
            measureResult_ = ui::ja("Windows の再生先が分かりません。PC の音が流れているか確かめてください。何も変えていません");
            return;
        }
        // WASAPI の直接は自分のアプリの音を除いて受け取るので、自分で流すテスト音が届かない。測る間だけ除かない（0.31・A4）。
        // 測る間は本体の出力を絞っているので、自分の音は混ざらない
        if (directMeasuring_) {
            capture_.setExcludeSelf(false);
            capture_.setAppsPaused(true);
        }
        // 経路を切ってから流す（仕様書 6.6）
        engine_->params.measuring.store(true);
        measureStage_ = MeasureStage::Cutting;
        measureStartedAt_ = PcCapture::qpcSeconds();
    }

    void cancelMeasure() override
    {
        if (measureStage_ == MeasureStage::Idle)
            return;
        endMeasure();
        measureResult_ = ui::ja("やめました。何も変えていません");
    }

    bool isMeasuring() override { return measureStage_ != MeasureStage::Idle; }
    juce::String measureResult() override { return measureResult_; }
    bool lastMeasureOk() override { return measureOk_; }

    // 今の組み合わせで測ったか（仕様書 2.95）。直接のときは 6.7 の値、ほかは 6.6 の値
    juce::String measureStatus() override
    {
        const bool direct = engine_->pcHeardDirect();   // 仕様書 2.129
        const auto key = direct ? directKey() : measuredKey();
        const auto& values = direct ? settings_.directMeasured : settings_.measured;
        if (values.find(key) == values.end())
            return ui::ja("まだ測っていません（機材の報告で揃えています）");
        const auto& dates = direct ? settings_.directMeasuredAt : settings_.measuredAt;
        const auto at = dates.find(key);
        const auto parts = at != dates.end() ? juce::StringArray::fromTokens(at->second, "-", "") : juce::StringArray();
        if (parts.size() != 3)
            return ui::ja("測った値で揃えています");
        return ui::ja("測った値で揃えています（") + juce::String(parts[1].getIntValue()) + "/" + juce::String(parts[2].getIntValue()) + ui::ja("）");
    }

    // 初回の小窓（仕様書 2.95）。前の版から上書きした人にも 1 回出す
    bool needsSetup() override { return ui::compareVersions(settings_.setupVersion.isEmpty() ? juce::String("0") : settings_.setupVersion, "0.34") < 0; }
    void markSetupSeen() override
    {
        settings_.setupVersion = ui::kAppVersion;
        saveSettings();
        AppLog::instance().write("setup finished");
    }
    juce::String defaultOutputName() override
    {
        const auto id = PcCapture::currentDefaultEndpoint();
        for (const auto& e : PcCapture::listEndpoints())
            if (e.id == id)
                return e.name;
        return {};
    }

    // --- セーブデータ（仕様書 11.1）-------------------------------------------------

    ui::SaveInfo saves() override { return {controller_.saveNames(), controller_.currentSave(), controller_.isSaveModified()}; }
    void refreshSaves() override { controller_.refreshSaves(); }
    bool saveCurrent() override { return logSave(controller_.saveCurrent(), "overwrite " + controller_.currentSave()); }
    bool saveAs(const juce::String& name) override { return logSave(controller_.saveAs(name), "save as " + name); }
    bool renameSave(const juce::String& name) override { return logSave(controller_.renameSave(name), "rename to " + name); }
    bool deleteSave() override
    {
        const bool ok = logSave(controller_.deleteSave(), "delete");
        // 消したセーブデータの再生先を待たない。後でつなぐと PC の音が勝手に移った（0.31 の検査）
        if (ok) {
            waitingPcSource_.reset();
            syncPcSource();
        }
        return ok;
    }

    // 設定をバックアップ・読み込む（仕様書 2.70）
    bool backupSettings(const juce::File& file) override
    {
        const bool ok = controller_.writeBackup(file, ui::kAppVersion);
        AppLog::instance().write(juce::String(ok ? "backed up the settings" : "could not back up the settings") + " (" + file.getFileName() + ")");
        return ok;
    }
    ui::BackupInfo readBackup(const juce::File& file) override
    {
        ui::BackupInfo info;
        const auto xml = MixerController::readBackupXml(file);
        if (xml == nullptr)
            return info;
        info.ok = true;
        // 保存の名前の欄と同じ決まりで直す。JUCE の createLegalFileName は欄で付けられる # @ , ; ^ も消して、「歌枠#2」が「歌枠2」になった（検査・2026-11-12）
        info.name = legalSaveName(xml->getStringAttribute("backupName"));
        info.version = xml->getStringAttribute("backupVersion");
        info.newer = info.version.isNotEmpty() && ui::compareVersions(info.version, ui::kAppVersion) > 0;
        return info;
    }
    // セーブデータの名前に使えない文字を除く。保存の名前の欄（SaveNamePanel）と同じ決まり。使えない名前なら空
    static juce::String legalSaveName(const juce::String& raw)
    {
        juce::String name;
        for (auto p = raw.getCharPointer(); !p.isEmpty();) {
            const juce::juce_wchar c = p.getAndAdvance();
            if (c >= 32 && !juce::String("\\/:*?\"<>|").containsChar(c))
                name += c;
        }
        name = name.trim();
        while (name.endsWithChar('.'))
            name = name.dropLastCharacters(1).trimEnd();
        name = name.substring(0, 100).trim();   // SaveNamePanel::kMaxNameLength と同じ
        static const juce::StringArray reserved{"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
        if (reserved.contains(name.upToFirstOccurrenceOf(".", false, false).trim().toUpperCase()))
            return {};
        return name;
    }

    bool installBackup(const juce::File& file, const juce::String& name) override
    {
        MixerController::BackupInstallReport report;
        const bool ok = controller_.installBackup(file, name, &report);
        AppLog::instance().write(juce::String(ok ? "installed the backup as " : "could not install the backup as ") + name);
        // 入れた中身で知らせることは、続けてそのセーブデータへ切り替えたときに出す（最終チェック 1 回目の D2）
        backupNotice_ = {};
        if (ok) {
            backupNotice_.save = name;
            backupNotice_.text = backupNoticeText(report);
            if (report.networkItems > 0)
                AppLog::instance().write("removed " + juce::String(report.networkItems) + " network location(s) from the backup");
            if (!report.refusedPlugins.isEmpty())
                AppLog::instance().write("the backup has " + juce::String(report.refusedPlugins.size()) + " plugin(s) that are not in the list of this pc, not loading them");
        }
        return ok;
    }

    // バックアップを入れたときの知らせ（最終チェック 1 回目の D2）。名前の並べ方はスキンの知らせと同じ（多いときは「ほか n 個」）
    static juce::String backupNoticeText(const MixerController::BackupInstallReport& report)
    {
        juce::StringArray lines;
        // 外したネットワークの場所（最終チェック 1 回目の D5）
        if (report.networkItems > 0)
            lines.add(ui::ja("ネットワークの場所の項目を ") + juce::String(report.networkItems) + ui::ja(" 個外しました。読み込んだ設定のネットワークの場所は開きません。曲や効果音はこの PC のファイルを選び直してください。"));
        if (!report.refusedPlugins.isEmpty())
            lines.add(ui::ja("この PC の VST の一覧にないので、次の VST は読み込みませんでした：") + ui::skinNoticeList(report.refusedPlugins) + ui::ja("。この PC に入れて調べ直すと読み込みます。"));
        return lines.joinIntoString("\n");
    }

    bool switchSave(const juce::String& name) override
    {
        // 入れたバックアップの知らせは、そのセーブデータへの切り替えで 1 回だけ出す。ほかへ切り替えたら捨てる（最終チェック 1 回目の D2）
        const auto backupNotice = std::exchange(backupNotice_, {});
        if (isMeasuring())
            return false;
        // 読めないファイルで VST の窓を閉じない（0.31・C11）
        if (!controller_.canReadSave(name))
            return false;
        const double started = PcCapture::qpcSeconds();
        windows_.clear();
        keepBreakBeforeSwitch();   // 切り替えで増える列も先に絞る（0.30 の検査）
        const bool ok = controller_.switchSave(name);
        if (ok && backupNotice.save == name && backupNotice.text.isNotEmpty())
            switchNotice_ = switchNotice_.isEmpty() ? backupNotice.text : backupNotice.text + "\n" + switchNotice_;
        // ミュートも切り替えた先のものにする（仕様書 2.128）。全ミュートの間は戻したときの状態に入れる
        if (const auto mutes = controller_.takeSwitchMutes(); ok && mutes.has_value()) {
            std::array<bool, kMaxSends> exists{};
            for (int i = 0; i < kMaxSends; ++i)
                exists[static_cast<size_t>(i)] = controller_.send(i).exists;
            applySwitchedMutes(*mutes, exists);
        }
        syncVoiceInputs(VoiceSync::SaveSwitch);
        saveSettings();
        logSave(ok, "switch to " + name + " in " + juce::String((PcCapture::qpcSeconds() - started) * 1000.0, 0) + " ms");
        return ok;
    }

private:
    static constexpr double kRetrySeconds = 2.0;
    static constexpr double kSlowOpenSeconds = 1.0;   // これより長くかかって失敗したら、自動では試し直さない
    static constexpr double kAsioSettleSeconds = 2.0;   // 動き出してこれだけたったら、ASIO を開く途中の印を消す（仕様書 2.21）
public:
    static constexpr double kTrimLimitMs = 300.0;       // 微調整の範囲（2.22。v0.27 までは ±100 ms でデスクトップ音声を直接のときだけ）
private:

    void markAsio()
    {
        controller_.marker().markOpeningAsio(settings_.driver);
        asioMarked_ = true;
    }

    void clearAsioMark()
    {
        if (!asioMarked_)
            return;
        controller_.marker().clearOpeningAsio();
        asioMarked_ = false;
    }
    static constexpr double kStallReopenSeconds = 1.5;   // 表示が出てから。止まり始めからは約 2 秒
    static constexpr double kDirectBeyondStampMs = 10.0;     // 6.7 の X。Windows の時刻から機材が実際に音を出すまで（Babyface Pro の実測）

    enum class MeasureStage { Idle, Cutting, Playing, Analyzing };

    // 別の入力の Windows の入力デバイスを受け取らない理由（仕様書 2.142）
    enum class WinBlock { None, Loop, Voice };

    // 別の入力の列の選択肢（仕様書 5.10・2.80）。windows があれば Windows の入力デバイス（仕様書 2.142）
    struct SlotChoice {
        int channel = -1;
        bool stereo = false;
        juce::String windows;
        juce::String name;
        bool keep = false;   // 見つからない今の入力デバイス
    };

    // 別の出力の選択肢（仕様書 8.4）
    struct ExtraChoice {
        juce::String endpoint;
        int asioChannel = -1;
        juce::String name;
    };


    struct Settings {
        juce::String driver;
        juce::String wasapiOutput;      // WASAPI のヘッドホンの再生デバイス（JUCE の名前）。空なら Windows の既定（仕様書 2.36）
        juce::String wasapiInput;       // WASAPI の声の録音デバイスの ID。空なら Windows の既定
        juce::String wasapiInputName;
        double rate = 48000.0;
        int voiceChannel = 0;
        int voiceChannelRight = -1;   // 左右別の右（仕様書 5.5）。まだ選んでいなければ −1
        bool voiceStereo = false;
        // 1 つのときと左右別のときの選び方をそれぞれ覚える。−1 はまだない
        int voiceJoinedChannel = -1;
        bool voiceJoinedStereo = false;
        int voiceSplitLeft = -1;
        int voiceSplitRight = -1;
        // 選んだ ASIO の出力と入力の名前（仕様書 2.146）。番号だけだと、同じドライバーの別の機材や並びで別の出力を指す
        juce::String outChannelName;
        juce::String extraAsioChannelName;
        juce::String voiceChannelName;
        int outChannel = -1;   // 選ぶまでは出さない。マイクの音が別の出力へ出てハウリングしないように
        bool phonesNone = false;       // ヘッドホンの出力に「なし」を選んだ（仕様書 2.77）。選んでいないのとは別で、上の帯で案内しない
        juce::String okeEndpoint;
        bool okeDirect = false;       // デスクトップ音声を直接流す（仕様書 7.5）
        bool pcAppsOnly = false;      // 全部の音ではなく、選んだアプリの音だけ（仕様書 2.55）
        bool okeModeChosen = false;   // 流し方を決めた後か。最初だけ自動で決める（仕様書 10.2）
        double directTrimMs = 0.0;    // 6.7 の微調整 N
        juce::String extraEndpoint;   // 別の出力の Windows の再生デバイス（仕様書 8.4）
        int extraAsioChannel = -1;    // 別の出力の ASIO の出力の 1 本目
        juce::String extraName;       // 見つからないときも名前を出す
        bool extraVoiceOnly = true;    // 最初は「声だけ」（仕様書 2.139）。前の版の「声と入力の列」（2.71）も「声だけ」として読む（2.86）
        juce::String micEndpoint;   // 部品を付けた録音デバイスの ID（仕様書 8.5）。別の出力を変えても外さない
        juce::String micName;
        bool micActive = false;     // 別の出力として、その録音デバイスへ送っている
        unsigned hotkeyModifiers = MOD_CONTROL | MOD_ALT;
        unsigned hotkeyKey = 'M';
        // PC の音のミュートと声の内蔵リバーブのキー（仕様書 2.30）。0 ならなし
        unsigned okeMuteModifiers = 0;
        unsigned okeMuteKey = 0;
        unsigned voiceReverbModifiers = 0;
        unsigned voiceReverbKey = 0;
        // マイクのミュートの「配信だけ」と「配信以外」のキー（仕様書 2.115）。0 ならなし
        unsigned voiceStreamModifiers = 0;
        unsigned voiceStreamKey = 0;
        unsigned voiceOtherModifiers = 0;
        unsigned voiceOtherKey = 0;
        // モニターの最初からある行のキー（仕様書 2.52）。番号は MonitorPoint。足した列の行はセーブデータ
        std::array<unsigned, kMonitorPointCount> monitorKeyMods{};
        std::array<unsigned, kMonitorPointCount> monitorKeyCodes{};
        double scale = 1.0;
        bool trayOnClose = false;       // × でタスクトレイにしまう（仕様書 2.37）。最初は切
        bool alwaysOnTop = false;       // 最前面化（仕様書 2.105）。最初は切
        bool translucent = false;       // 半透明化（仕様書 2.108）。最初は切
        juce::String language;          // 画面の言語（仕様書 2.145）。ja・en・ko。空は Windows の表示言語で決める
        bool trayNoticeShown = false;   // 「しまいました」の通知を 1 回だけ出す
        juce::String okeEndpointName;   // 見つからないときに出す名前
        juce::String recordingFolder;   // 録音の一時ファイルの置き場。空なら設定のフォルダの中（仕様書 2.49）
        juce::String lastTapeFolder;    // 最後に録った置き場。テープが残っていれば次の起動で読む
        juce::String recordingSaveFolder;   // 録音の保存先（仕様書 2.67）。空ならミュージック
        juce::String lastRecordingFile;     // 最後に保存した録音。フォルダーのボタンで選んだ形で開く
        bool muteAlertFlash = true;         // ミュート中に声が入ったらタスクバーを点滅させる（仕様書 2.64）
        bool muteAlertChime = true;         // ヘッドホンに知らせの音を鳴らす
        juce::String setupVersion;          // 初回の小窓を最後まで見た版（仕様書 2.95）。0.34 より前なら出す
        std::map<juce::String, juce::String> measuredAt, directMeasuredAt;   // 測った日（YYYY-MM-DD・2.95）
        bool matchLoudness = true;          // BGM と効果音の大きさを揃える（仕様書 2.65）
        juce::String skin = "default";  // スキン（仕様書 2.50・2.60）。新しく入れた人はデフォルト。前の版の設定を持っている人は今までの見た目のまま
        juce::StringArray vstFolders;
        bool vst2FoldersAdded = false;   // 旧形式の最初のフォルダを 1 回だけ足す（仕様書 9.2）
        std::map<juce::String, int> measured;   // 機材・レート・バッファ・入力・出力ごとの補正量（6.6）
        std::map<juce::String, int> directMeasuredLi;  // 測ったときの機材の入力の遅れ
        std::map<juce::String, double> directBpMs;     // 前に読めた Bp（ms）。最初の音までの見込み
        std::map<juce::String, int> directMeasured;   // デスクトップ音声を直接のときに測った、Windows の時刻から声として届くまで（サンプル・2.22）
    };

    // --- 設定の保存 ---------------------------------------------------------

    juce::File settingsFile() const { return folder_.getChildFile("settings.xml"); }
    juce::File settingsBackupFile() const { return folder_.getChildFile("settings.backup.xml"); }   // 1 つ前の保存
    juce::File recordingFolderNow() const { return settings_.recordingFolder.isNotEmpty() ? juce::File(settings_.recordingFolder) : folder_.getChildFile("recording"); }

    void loadSettings()
    {
        settings_.vstFolders.add("C:\\Program Files\\Common Files\\VST3");
        // 別のソフトが一瞬開いているだけのことがある。読めないのと壊れているのは別。開けないまま初期値で上書きすると全部の設定が消えた（0.31 の検査）
        settingsLocked_ = !MixerController::fileCanBeOpened(settingsFile());
        if (settingsLocked_)
            AppLog::instance().write("settings.xml could not be opened, starting with the defaults and not saving");
        // 読めない設定は次の保存で消えてしまうので控えを残す（0.30 の検査）。途中で切れたファイルも読めないものとして扱い、
        // 1 つ前の保存から開く。前は切れた所までの値だけで開いて、残りの設定が初期値のまま保存された（検査・2026-11-12）
        auto settingsXml = settingsLocked_ ? nullptr : MixerController::readCompleteXml(settingsFile(), "UNLEASHING_SETTINGS");
        settingsReadable_ = settingsXml != nullptr;
        if (!settingsLocked_ && settingsFile().existsAsFile() && settingsXml == nullptr) {
            settingsFile().copyFileTo(settingsFile().getSiblingFile("settings.broken.xml"));
            settingsXml = MixerController::readCompleteXml(settingsBackupFile(), "UNLEASHING_SETTINGS");
            AppLog::instance().write(settingsXml != nullptr ? "settings.xml could not be read, kept as settings.broken.xml and opened the previous save"
                                                            : "settings.xml could not be read, kept as settings.broken.xml");
        }
        if (auto xml = std::move(settingsXml)) {
            settings_.driver = xml->getStringAttribute("driver");
            if (settings_.driver == oldWasapiDriverName())
                settings_.driver = wasapiDriverName();
            settings_.wasapiOutput = xml->getStringAttribute("wasapiOutput");
            settings_.wasapiInput = xml->getStringAttribute("wasapiInput");
            settings_.wasapiInputName = xml->getStringAttribute("wasapiInputName");
            settings_.rate = xml->getDoubleAttribute("rate", 48000.0);
            // 番号は −1〜1023 に収める。壊れたファイルの大きな値で、使うときの +1 が溢れた（v0.34 の検査 2 回目）
            constexpr int limit = MixerController::kChannelLimit;
            settings_.voiceChannel = juce::jlimit(-1, limit, xml->getIntAttribute("voiceChannel", 0));
            settings_.voiceChannelRight = juce::jlimit(-1, limit, xml->getIntAttribute("voiceChannelRight", -1));
            settings_.voiceStereo = xml->getBoolAttribute("voiceStereo", false);
            settings_.voiceJoinedChannel = juce::jlimit(-1, limit, xml->getIntAttribute("voiceJoinedChannel", -1));
            settings_.voiceJoinedStereo = xml->getBoolAttribute("voiceJoinedStereo", false);
            settings_.voiceSplitLeft = juce::jlimit(-1, limit, xml->getIntAttribute("voiceSplitLeft", -1));   // v0.34 の検査 3 回目
            settings_.voiceSplitRight = juce::jlimit(-1, limit, xml->getIntAttribute("voiceSplitRight", -1));
            settings_.outChannel = juce::jlimit(-1, limit, xml->getIntAttribute("outChannel", -1));
            settings_.phonesNone = xml->getBoolAttribute("phonesNone", false);
            // 0.33 の途中で選べた Windows の再生デバイス（phonesEndpoint）は読まない。outChannel は −1 で書いてあるので
            // 「選んでいない」で開いて、上の帯で案内する（仕様書 2.80）
            if (settings_.phonesNone)
                settings_.outChannel = -1;
            // WASAPI の時計の再生デバイス（2 回目の検査 1）。WASAPI はいつも「なし」で保存するので、「なし」を選んでいなくても読む（2.80 の検査）
            if (settings_.wasapiOutput.isEmpty())
                settings_.wasapiOutput = xml->getStringAttribute("wasapiClock");
            settings_.okeEndpoint = xml->getStringAttribute("okeEndpoint");
            settings_.okeEndpointName = xml->getStringAttribute("okeEndpointName");
            // v0.14 までに再生先を選んでいた人は、そのままの形で開く
            settings_.okeModeChosen = xml->getBoolAttribute("okeModeChosen", settings_.okeEndpoint.isNotEmpty());
            settings_.okeDirect = xml->getBoolAttribute("okeDirect", false);
            settings_.pcAppsOnly = xml->getBoolAttribute("pcAppsOnly", false);
            if (const auto* apps = xml->getChildByName("PC_APPS")) {
                for (const auto* app : apps->getChildWithTagNameIterator("APP"))
                    if (app->getStringAttribute("key").isNotEmpty())
                        pcAppEntry(app->getStringAttribute("key"), app->getStringAttribute("name")).on = true;
            }
            if (const auto* volumes = xml->getChildByName("PC_APP_VOLUMES")) {
                for (const auto* app : volumes->getChildWithTagNameIterator("APP"))
                    if (app->getStringAttribute("key").isNotEmpty())
                        pcAppEntry(app->getStringAttribute("key"), {}).volume.store(saneAppVolume(app->getDoubleAttribute("volume", 1.0)), std::memory_order_relaxed);
            }
            settings_.directTrimMs = xml->getDoubleAttribute("directTrimMs", 0.0);
            if (!std::isfinite(settings_.directTrimMs))
                settings_.directTrimMs = 0.0;
            settings_.directTrimMs = juce::jlimit(-300.0, 300.0, settings_.directTrimMs);
            settings_.extraEndpoint = xml->getStringAttribute("extraEndpoint");
            settings_.extraAsioChannel = juce::jlimit(-1, limit, xml->getIntAttribute("extraAsioChannel", -1));
            settings_.extraName = xml->getStringAttribute("extraName");
            // 選んだ ASIO の出力と入力の名前（仕様書 2.146）。前の版の設定にはないので、次に開いたときに今の名前を覚える
            settings_.outChannelName = xml->getStringAttribute("outChannelName");
            settings_.extraAsioChannelName = xml->getStringAttribute("extraAsioChannelName");
            settings_.voiceChannelName = xml->getStringAttribute("voiceChannelName");
            outNameAt_ = settings_.outChannel;
            extraNameAt_ = settings_.extraAsioChannel;
            voiceNameAt_ = settings_.voiceChannel;
            // 値のある設定はそのまま読む。値のない設定は「声だけ」で開く（仕様書 2.139）
            settings_.extraVoiceOnly = xml->getBoolAttribute("extraVoiceOnly", true);
            settings_.micEndpoint = xml->getStringAttribute("micEndpoint");
            settings_.micName = xml->getStringAttribute("micName");
            settings_.micActive = xml->getBoolAttribute("micActive", false) && settings_.micEndpoint.isNotEmpty();
            // Code は 0.35 から最大 3 つのキーを 1 バイトずつ詰めたもの（仕様書 2.101）。0.34 までは Mods と 1 つのキー
            {
                const int c = xml->getIntAttribute("hotkeyKey", 'M');
                settings_.hotkeyKey = c == 0 || ui::validKeyCode(c) ? static_cast<unsigned>(c) : 0u;
                settings_.hotkeyModifiers = settings_.hotkeyKey != 0 ? static_cast<unsigned>(xml->getIntAttribute("hotkeyModifiers", MOD_CONTROL | MOD_ALT)) & 0x7u : 0u;
            }
            const auto readKey = [&xml](const char* mods, const char* code, unsigned& m, unsigned& k) {
                const int c = xml->getIntAttribute(code, 0);
                k = ui::validKeyCode(c) ? static_cast<unsigned>(c) : 0u;
                m = k != 0 ? static_cast<unsigned>(xml->getIntAttribute(mods, 0)) & 0x7u : 0u;
            };
            readKey("okeMuteMods", "okeMuteKey", settings_.okeMuteModifiers, settings_.okeMuteKey);
            readKey("voiceReverbMods", "voiceReverbKey", settings_.voiceReverbModifiers, settings_.voiceReverbKey);
            readKey("voiceStreamMods", "voiceStreamKey", settings_.voiceStreamModifiers, settings_.voiceStreamKey);   // 仕様書 2.115
            readKey("voiceOtherMods", "voiceOtherKey", settings_.voiceOtherModifiers, settings_.voiceOtherKey);
            for (const int point : {VoicePre, VoicePost, OkePre, OkePost, MasterOut}) {
                const auto at = static_cast<size_t>(point);
                readKey(("monitorKeyMods" + juce::String(point)).toRawUTF8(), ("monitorKeyCode" + juce::String(point)).toRawUTF8(), settings_.monitorKeyMods[at], settings_.monitorKeyCodes[at]);
            }
            settings_.scale = xml->getDoubleAttribute("scale", 1.0);
            if (!std::isfinite(settings_.scale) || settings_.scale <= 0.0)
                settings_.scale = 1.0;
            settings_.scale = juce::jlimit(0.5, 3.0, settings_.scale);
            settings_.trayOnClose = xml->getBoolAttribute("trayOnClose", false);
            settings_.alwaysOnTop = xml->getBoolAttribute("alwaysOnTop", false);
            settings_.translucent = xml->getBoolAttribute("translucent", false);
            settings_.language = xml->getStringAttribute(lang::kSettingsAttribute);   // 起動のときの言語の決め方と同じ名前（最終チェック 1 回目の H6）
            settings_.trayNoticeShown = xml->getBoolAttribute("trayNoticeShown", false);
            settings_.recordingFolder = xml->getStringAttribute("recordingFolder");
            settings_.lastTapeFolder = xml->getStringAttribute("lastTapeFolder");
            settings_.recordingSaveFolder = xml->getStringAttribute("recordingSaveFolder");
            settings_.lastRecordingFile = xml->getStringAttribute("lastRecordingFile");
            settings_.muteAlertFlash = xml->getBoolAttribute("muteAlertFlash", true);
            settings_.muteAlertChime = xml->getBoolAttribute("muteAlertChime", true);
            settings_.setupVersion = xml->getStringAttribute("setupVersion");
            settings_.matchLoudness = xml->getBoolAttribute("matchLoudness", true);
            engine_->params.matchLoudness.store(settings_.matchLoudness);
            settings_.skin = xml->getStringAttribute("skin", "classic");
            if (auto* folders = xml->getChildByName("FOLDERS")) {
                settings_.vstFolders.clear();
                for (auto* f : folders->getChildIterator())
                    settings_.vstFolders.add(f->getStringAttribute("path"));
            }
            settings_.vst2FoldersAdded = xml->getBoolAttribute("vst2FoldersAdded", false);
            // 前の機材の名前で測ったものも読む（仕様書 2.36）
            const auto keyOf = [](const juce::XmlElement& m) {
                const auto key = m.getStringAttribute("key");
                return key.startsWith(oldWasapiDriverName()) ? wasapiDriverName() + key.substring(oldWasapiDriverName().length()) : key;
            };
            // 測った値はサンプル数。本物は ±数万サンプルなので、壊れた値（2147483647 など）で足し算が溢れないように収める（2026-11-21 の検査）
            const auto sampleValue = [](const juce::XmlElement& m, const char* name) { return juce::jlimit(-kSaneMeasuredSamples, kSaneMeasuredSamples, m.getIntAttribute(name)); };
            for (auto* m : xml->getChildWithTagNameIterator("MEASURED")) {
                settings_.measured[keyOf(*m)] = sampleValue(*m, "k");
                if (m->hasAttribute("at"))
                    settings_.measuredAt[keyOf(*m)] = m->getStringAttribute("at");
            }
            for (auto* m : xml->getChildWithTagNameIterator("DIRECT_MEASURED"))
            {
                settings_.directMeasured[keyOf(*m)] = sampleValue(*m, "z");
                if (m->hasAttribute("at"))
                    settings_.directMeasuredAt[keyOf(*m)] = m->getStringAttribute("at");
                if (m->hasAttribute("li"))
                    settings_.directMeasuredLi[keyOf(*m)] = sampleValue(*m, "li");
            }
            for (auto* m : xml->getChildWithTagNameIterator("DIRECT_BP")) {
                const double ms = m->getDoubleAttribute("ms", -1.0);
                if (std::isfinite(ms) && ms >= 0.0 && ms < 1000.0)
                    settings_.directBpMs[keyOf(*m)] = ms;
            }
        }
        // 1 回足したら、外した人のフォルダは戻さない
        if (!settings_.vst2FoldersAdded) {
            settings_.vst2FoldersAdded = true;
            for (const auto* path : {"C:\\Program Files\\VSTPlugins", "C:\\Program Files\\Steinberg\\VSTPlugins", "C:\\Program Files\\Common Files\\VST2"})
                if (juce::File(path).isDirectory())
                    settings_.vstFolders.addIfNotAlreadyThere(path);
        }
        if (!settings_.okeModeChosen)
            chooseOkeModeFirstTime();
        publishVoiceInputs();
        outChannel_.store(phonesOff() ? -1 : settings_.outChannel);
    }

    // 最初だけ流し方を決める。VB-CABLE があればそれを使い、なければデスクトップ音声を直接（仕様書 10.2）。設定なしで音が出るため
    void chooseOkeModeFirstTime()
    {
        readEndpoints();
        settings_.okeDirect = settings_.okeEndpoint.isEmpty();
    }

    void publishVoiceInputs()
    {
        voiceChannel_.store(settings_.voiceChannel);
        voiceChannelRight_.store(settings_.voiceChannelRight);
        voiceStereo_.store(settings_.voiceStereo);
    }

    enum class VoiceSync { Normal, Hand, SaveSwitch };

    // 「1 つ／左右別」が変わったときに、入力の選び方を合わせる（仕様書 5.5）。
    // 声の入力はセーブデータで切り替えないので、切り替えで 1 つと左右別を行き来してもそれぞれの形の選び方へ戻す。
    // 前は 1 つのモノのマイクがステレオの組になって声が片側へ寄り、左右別の右の選択も消えた（0.31 の検査）
    void syncVoiceInputs(VoiceSync how = VoiceSync::Normal)
    {
        const bool split = engine_->params.voiceSplit.load();
        const bool changed = split != wasSplit_;
        // 覚えた番号が今の機材にあるときだけ戻す。分からない（機材を閉じている）ときは戻す
        const int inputs = wasapiActive_.load() ? 2 : deviceInputs_;
        const auto fits = [&](int channel) { return channel >= 0 && (inputs <= 0 || channel < inputs); };
        if (changed && how != VoiceSync::Normal) {
            if (split) {
                settings_.voiceJoinedChannel = settings_.voiceChannel;
                settings_.voiceJoinedStereo = settings_.voiceStereo;
            } else {
                settings_.voiceSplitLeft = settings_.voiceChannel;
                settings_.voiceSplitRight = settings_.voiceChannelRight;
            }
        }
        if (split && changed && how == VoiceSync::SaveSwitch && fits(settings_.voiceSplitLeft) && (settings_.voiceSplitRight < 0 || fits(settings_.voiceSplitRight))) {
            settings_.voiceChannel = settings_.voiceSplitLeft;
            settings_.voiceChannelRight = settings_.voiceSplitRight;
            settings_.voiceStereo = false;
        } else if (split) {
            if (settings_.voiceStereo) {
                settings_.voiceChannelRight = settings_.voiceChannel + 1;
                settings_.voiceStereo = false;
            }
        } else if (changed && how == VoiceSync::SaveSwitch && fits(settings_.voiceJoinedChannel) && (!settings_.voiceJoinedStereo || fits(settings_.voiceJoinedChannel + 1))) {
            settings_.voiceChannel = settings_.voiceJoinedChannel;
            settings_.voiceStereo = settings_.voiceJoinedStereo;
        } else if (changed && how == VoiceSync::Hand && settings_.voiceJoinedChannel >= 0 && !settings_.voiceJoinedStereo) {
            // 左右別にする前はモノのマイクだった。左の入力のままモノへ戻す
        } else if (settings_.voiceChannelRight >= 0 && !settings_.voiceStereo && wasSplit_) {
            // 2 本をまとめて選ぶ形に戻す。左を含む組にする。組の右がない機材（入力が奇数）なら、左だけのモノにする（2026-11-08 の検査 3-4）
            settings_.voiceChannel = settings_.voiceChannel / 2 * 2;
            const int names = inputChannelNames().size();
            settings_.voiceStereo = names == 0 || settings_.voiceChannel + 1 < names;
        }
        wasSplit_ = split;
        publishVoiceInputs();
    }

    // PC の音の受け取りに使っている再生先か。デスクトップ音声を直接のときは、Windows の既定の再生先が変わると変わる
    bool isPcAudioSource(const juce::String& id) const
    {
        return id.isNotEmpty() && (settings_.okeDirect ? capture_.connectedId() == id : settings_.okeEndpoint == id);
    }

    // 本体が受け取っている再生先か。ここへ別の出力を出すと音がループする
    bool isCaptured(const juce::String& id) const
    {
        if (isPcAudioSource(id))
            return true;
        return false;
    }

    // 別の出力がループするか（0.31・B13）。ヘッドホンは Windows の再生デバイスに出ない（2.80）
    bool extraWouldLoop() const { return isCaptured(settings_.extraEndpoint); }

    // 効果音と BGM の出力する場所が PC の音の受け取りへ戻るか（仕様書 2.62・v0.34 の検査 1 回目）。
    // 戻ると、配信に流さないはずの音が PC の音から配信へ入る。アプリ毎の選択と WASAPI のときは自分の音を受け取らないので戻らない
    bool slotWouldLoop(const juce::String& endpoint) const
    {
        if (endpoint.isEmpty() || (settings_.okeDirect && (appsOnlyNow() || excludeSelfNow())))
            return false;
        return isPcAudioSource(endpoint);
    }
    bool slotLoopsNow(int slot) const
    {
        const auto& s = controller_.send(slot);
        return s.exists && (s.kind == SlotPad || s.kind == SlotJukebox) && s.hasTarget() && s.toAsio < 0 && slotWouldLoop(s.toEndpoint);
    }

    // 足した列の中身を音のスレッドと受け取りのスレッドへ渡す（仕様書 5.10）
    void applySlots()
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const auto& s = controller_.send(i);
            // 再生中に同じ行を押したとき（仕様書 2.126）。読み込み・切り替え・足したときに合わせる
            engine_->pads(i).setOverlap(s.exists && s.kind == SlotPad && s.padOverlap);
            const bool input = s.exists && s.kind == SlotInput;   // 別の入力は ASIO の入力か Windows の入力デバイス（仕様書 2.80・2.142）
            const bool windowsWanted = input && s.usesWindowsInput();
            const int channel = input && !windowsWanted && MixerController::slotInputFits(s, settings_.driver) ? s.asioChannel : -1;
            // Windows の入力デバイスは、ループになるときと WASAPI の声と同じデバイスのときは受け取らない（仕様書 2.142）
            winBlocked_[idx] = windowsWanted ? windowsInputBlock(s.winInput, s.winInputName) : WinBlock::None;
            const juce::String windows = windowsWanted && winBlocked_[idx] == WinBlock::None ? s.winInput : juce::String();
            const bool sourceMoved = channel != slotChannel_[idx].load() || (input && s.asioStereo) != slotStereo_[idx].load() || windows != winApplied_[idx];
            if (windows != winApplied_[idx] && windowsWanted)
                AppLog::instance().write("input column " + juce::String(i + 1) + (windows.isNotEmpty() ? ": windows input " + quoted(s.winInputName) : ": windows input " + quoted(s.winInputName) + " refused, " + (winBlocked_[idx] == WinBlock::Loop ? "it would loop" : "it is the voice input")));
            slotChannel_[idx].store(channel);
            slotStereo_[idx].store(input && s.asioStereo);
            winApplied_[idx] = windows;
            engine_->params.slotWindows[idx].store(windows.isNotEmpty(), std::memory_order_release);
            // 値を書いた後で番号を進める。音のスレッドは今の音を絞ってから新しい値を読む
            if (sourceMoved)
                engine_->params.slotSourceSerial[idx].fetch_add(1);
            for (int pad = 0; pad < PadPlayer::kPads; ++pad)
                padBank_.setFile(i, pad, s.exists && s.kind == SlotPad ? s.padFiles[static_cast<size_t>(pad)] : juce::String());
        }
        applySlotTrims();
        applySlotTargets();
        applyPadKeys();
        applyMuteKeys();
        syncAppColumns();
        syncWinColumns();
        if (started_)
            applyExtraOutput();
    }

    // --- 別の入力の Windows の入力デバイス（仕様書 2.142）------------------------------------

    // ずれ調整をサンプルにして音のスレッドへ渡す。レートが変わったら渡し直す（updateDirectLatency から）
    // 音を受け取っていないトラック（「なし」・今の機材にない ASIO の入力・断った Windows の入力デバイス）は 0。
    // 前は − のずれ調整が何も鳴らないトラックのために配信の音全体を遅らせた（2026-11-21 の検査）
    void applySlotTrims()
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            const auto idx = static_cast<size_t>(i);
            const bool receiving = slotChannel_[idx].load() >= 0 || winApplied_[idx].isNotEmpty();
            const int samples = s.exists && s.kind == SlotInput && receiving && rate_ > 0.0 ? juce::roundToInt(s.trimMs * rate_ / 1000.0) : 0;
            engine_->params.slotTrim[static_cast<size_t>(i)].store(samples, std::memory_order_relaxed);
        }
    }

    // かっこの中（機材の名前）。「CABLE Output (VB-Audio Virtual Cable)」なら「VB-Audio Virtual Cable」
    // 最後の閉じかっこと対になる開きかっこから取る。「ステレオ ミキサー (Realtek(R) Audio)」は「Realtek(R) Audio」。
    // 前は最後の開きかっこから取っていて「R) Audio」になり、Intel(R) などほかの機材とも同じになってループと見なした（2026-11-21 の検査）
    static juce::String deviceInParens(const juce::String& name)
    {
        const int close = name.lastIndexOfChar(')');
        if (close < 0)
            return {};
        int depth = 0;
        for (int i = close; i >= 0; --i) {
            const auto c = name[i];
            if (c == ')')
                ++depth;
            else if (c == '(' && --depth == 0)
                return name.substring(i + 1, close).trim();
        }
        return {};
    }

public:
    // 出力デバイスへ出した音がそのまま入ってくる入力デバイスか（仕様書 2.142。見分け方は 2.79 の決まり）。
    // VB-Audio（VB-CABLE・Voicemeeter）はかっこの中が同じもの。Virtual Audio Cable は名前全体が同じもの。
    // ステレオ ミキサーはかっこの中が同じ機材の全部の出力デバイス。名前で分からない機材の中の経路は見分けられない
    static bool comesBackFrom(const juce::String& inputName, const juce::String& outputName)
    {
        if (inputName.isEmpty() || outputName.isEmpty())
            return false;
        if (inputName == outputName)
            return true;
        const auto in = deviceInParens(inputName);
        if (in.isEmpty() || in != deviceInParens(outputName))
            return false;
        if (in.containsIgnoreCase("VB-Audio"))
            return true;
        // ステレオ ミキサーの名前は Windows の言語で変わる。英語と日本語のほかに、よく使われる言語の名前も見る（仕様書 2.146）
        static const char* const stereoMix[] = {"Stereo Mix", "ステレオ ミキサー", "스테레오 믹스", "立体声混音", "立體聲混音", "Stereomix",
                                                "Mixage stéréo", "Mezcla estéreo", "Missaggio stereo", "Mixagem estéreo", "Стерео микшер", "Miks stereo"};
        for (const char* name : stereoMix)
            if (inputName.startsWithIgnoreCase(juce::String::fromUTF8(name)))
                return true;
        return false;
    }

    // 最初に PC の音を取る再生先として選ぶ VB-CABLE か（仕様書 2.146）。名前の頭で見る。
    // 「Hi-Fi CABLE Input」（別の仮想ケーブル）など、名前の途中に CABLE Input を含むものは選ばない
    static bool isVbCableInput(const juce::String& endpointName) { return endpointName.startsWithIgnoreCase("CABLE Input"); }

private:
    // Unleashing が音を出している Windows の再生デバイスの名前。OBS 以外の出力と、効果音と BGM の出力する場所
    juce::StringArray windowsOutputNames() const
    {
        juce::StringArray out;
        if (settings_.extraEndpoint.isNotEmpty() && settings_.extraName.isNotEmpty())
            out.add(settings_.extraName);
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            if (s.exists && (s.kind == SlotPad || s.kind == SlotJukebox) && s.toEndpoint.isNotEmpty() && s.toAsio < 0)
                out.add(s.toName);
        }
        return out;
    }

    // Windows の入力デバイスを受け取らない理由（仕様書 2.142）
    WinBlock windowsInputBlock(const juce::String& id, const juce::String& name) const
    {
        // Windows のマイクとして送っている先（8.5）は、Unleashing の音そのものが入ってくる
        if (settings_.micActive && id == settings_.micEndpoint)
            return WinBlock::Loop;
        for (const auto& output : windowsOutputNames())
            if (comesBackFrom(name, output))
                return WinBlock::Loop;
        // WASAPI のときの声の入力デバイスは、声が二重になる
        if (isWasapi() && id == wasapiVoiceDevice())
            return WinBlock::Voice;
        return WinBlock::None;
    }

    // 出力を替えたなどで受け取らない理由が変わったら、受け取りを合わせる。画面の時計から
    void watchWindowsInputs()
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            const auto block = s.exists && s.usesWindowsInput() ? windowsInputBlock(s.winInput, s.winInputName) : WinBlock::None;
            if (block != winBlocked_[static_cast<size_t>(i)]) {
                applySlots();
                return;
            }
        }
    }

    // 受け取りを止めて消す。先に音のスレッドから見えなくして、読んでいる途中なら終わるまで待つ（アプリの列と同じ）
    void dropWinColumn(int i)
    {
        const auto idx = static_cast<size_t>(i);
        winDropAt_[idx] = 0.0;
        if (winColumns_[idx] == nullptr)
            return;
        winPull_[idx].store(nullptr, std::memory_order_seq_cst);
        const double until = PcCapture::qpcSeconds() + 0.5;
        while (winPulling_[idx].load(std::memory_order_seq_cst) && PcCapture::qpcSeconds() < until)
            SwitchToThread();
        winColumns_[idx].reset();
        AppLog::instance().write("input column " + juce::String(i + 1) + ": windows input stopped");
    }

    void dropFadedWinColumns(double now)
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const double at = winDropAt_[static_cast<size_t>(i)];
            if (at > 0.0 && now >= at)
                dropWinColumn(i);
        }
    }

    // 受け取りを applySlots の結果（winApplied_）に合わせる
    void syncWinColumns()
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const auto& id = winApplied_[idx];
            auto& col = winColumns_[idx];
            if (id.isEmpty()) {
                // 音が動いている間は、列の入口の絞りが終わってから外す。すぐ外すと絞っている途中の音が段差で切れる（アプリの列と同じ）
                if (col != nullptr && device_ != nullptr && running_.load()) {
                    if (winDropAt_[idx] == 0.0)
                        winDropAt_[idx] = PcCapture::qpcSeconds() + columnFadeSeconds();
                } else {
                    dropWinColumn(i);
                }
                continue;
            }
            winDropAt_[idx] = 0.0;
            if (col == nullptr) {
                col = std::make_unique<PcCapture>();
                col->setRecording(true);   // 録音の形（ループバックなし）。共有モードなのでほかのアプリも同じ入力を使える
                col->setEndpoint(id);
                col->setActive(true);
                col->start(engine_->windowsInput(i));
                if (rate_ > 0.0 && block_ > 0)
                    col->setOutputFormat(rate_, block_);
                winPull_[idx].store(col.get(), std::memory_order_seq_cst);   // ここから音のスレッドが読む
                AppLog::instance().write("input column " + juce::String(i + 1) + ": windows input started");
            } else if (col->endpoint() != id) {
                // 別のデバイスへ替える。列の入口を絞り終えてから受け取り直す（WASAPI の声と同じ）。
                // 受け口には前のデバイスの音が残っているので、新しいデバイスの音が届くまで受け口の出口も閉じておく。
                // 閉じないとエンジンが入口を開け直した後に前の音が戻り、受け取り直すところで段差で切れた（2026-11-21 の検査）
                engine_->params.slotWindowsHold[idx].store(true);
                winOpenAt_[idx] = PcCapture::qpcSeconds() + columnFadeSeconds() + kMicSwitchSeconds;
                col->holdRestart(columnFadeSeconds());
                col->setEndpoint(id);
            }
        }
    }

public:
    // 別の入力の欄に出す理由（仕様書 2.142）。なければ空
    juce::String slotInputProblem(int slot) override
    {
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return {};
        const auto& s = controller_.send(slot);
        if (!(s.exists && s.usesWindowsInput()))
            return {};
        switch (winBlocked_[static_cast<size_t>(slot)]) {
            case WinBlock::Loop: return ui::ja("ループになるので受け取りません");
            case WinBlock::Voice: return ui::ja("声の入力と同じデバイスです");
            case WinBlock::None: break;
        }
        if (const auto& col = winColumns_[static_cast<size_t>(slot)]; col != nullptr) {
            switch (col->status()) {
                case PcCapture::Status::Missing: return ui::ja("見つかりません");
                case PcCapture::Status::InUse: return ui::ja("別のアプリが使っています");
                case PcCapture::Status::NotSelected:
                case PcCapture::Status::Connected: break;
            }
        }
        return {};
    }
    int slotTrimMs(int slot) override { return juce::isPositiveAndBelow(slot, kMaxSends) ? controller_.send(slot).trimMs : 0; }
    void setSlotTrimMs(int slot, int ms) override
    {
        controller_.setSlotTrim(slot, ms);
        AppLog::instance().write("input column " + juce::String(slot + 1) + " offset " + juce::String(slotTrimMs(slot)) + " ms");
    }
    // 試験で使う
    bool windowsInputConnected(int slot) const
    {
        const auto& col = winColumns_[static_cast<size_t>(slot)];
        return col != nullptr && col->status() == PcCapture::Status::Connected;
    }
    bool windowsInputRunning(int slot) const { return winColumns_[static_cast<size_t>(slot)] != nullptr; }

private:

    // --- アプリの列（仕様書 2.114）-------------------------------------------------
    // 列ごとに、PC の音と同じ受け取りの係（アプリ毎の選択の形・選んだアプリ 1 つだけ）と、そのアプリを探す係を持つ

    struct AppColumn {
        PcAppsWatcher watcher;
        PcCapture capture;
        juce::String key;
        bool started = false;
        ~AppColumn()
        {
            watcher.stop();
            capture.stop();
        }
    };

    bool hasAppColumnKey() const
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            if (s.exists && s.kind == SlotApp && s.appKey.isNotEmpty())
                return true;
        }
        return false;
    }

    std::vector<std::wstring> appColumnKeys() const
    {
        std::vector<std::wstring> keys;
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            if (s.exists && s.kind == SlotApp && s.appKey.isNotEmpty())
                keys.emplace_back(s.appKey.toWideCharPointer());
        }
        return keys;
    }

    // アプリの列の受け取りを止めて消す。先に音のスレッドから見えなくして、読んでいる途中なら終わるまで待つ
    void dropAppColumn(int i)
    {
        const auto idx = static_cast<size_t>(i);
        appDropAt_[idx] = 0.0;
        if (appColumns_[idx] == nullptr)
            return;
        appPull_[idx].store(nullptr, std::memory_order_seq_cst);
        const double until = PcCapture::qpcSeconds() + 0.5;
        while (appPulling_[idx].load(std::memory_order_seq_cst) && PcCapture::qpcSeconds() < until)
            SwitchToThread();
        appColumns_[idx].reset();
    }

    // 外したアプリの列のうち、絞り終わった物の受け取りを外す。画面の時計から
    void dropFadedAppColumns(double now)
    {
        for (int i = 0; i < kMaxSends; ++i) {
            const double at = appDropAt_[static_cast<size_t>(i)];
            if (at > 0.0 && now >= at)
                dropAppColumn(i);
        }
    }

    // PC の音をアプリごとに受け取るか。アプリの列があって全部の音の形なら「自分と列のアプリ以外の全部」をアプリごとに受け取る
    bool appsOnlyNow() const { return settings_.pcAppsOnly || (settings_.okeDirect && hasAppColumnKey()); }

    void syncAppColumns()
    {
        bool any = false;
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            auto& col = appColumns_[static_cast<size_t>(i)];
            if (!(s.exists && s.kind == SlotApp)) {
                // 音が動いている間は、列の絞りが終わってから外す（画面の時計の dropFadedAppColumns）。
                // すぐ外すと、音のスレッドが絞っている途中の列の入口が 0 になって段差で切れた（v1.00 の検査 2026-11-19）
                if (col != nullptr && device_ != nullptr && running_.load()) {
                    if (appDropAt_[static_cast<size_t>(i)] == 0.0)
                        appDropAt_[static_cast<size_t>(i)] = PcCapture::qpcSeconds() + columnFadeSeconds();
                } else {
                    dropAppColumn(i);
                }
                continue;
            }
            appDropAt_[static_cast<size_t>(i)] = 0.0;   // 外すのを待っている間に、同じ置き場へまたアプリの列を足した
            any = true;
            if (col == nullptr) {
                col = std::make_unique<AppColumn>();
                auto* c = col.get();
                c->capture.setDirect(true);
                c->capture.setAppsOnly(true);
                c->capture.start(engine_->appInput(i));
                if (rate_ > 0.0 && block_ > 0)
                    c->capture.setOutputFormat(rate_, block_);
                c->watcher.onTargets = [c](std::vector<AppStreamTarget> targets) { c->capture.setAppTargets(std::move(targets)); };
                c->watcher.start();
                c->started = true;
                appPull_[static_cast<size_t>(i)].store(&c->capture, std::memory_order_seq_cst);   // ここから音のスレッドが読む
                AppLog::instance().write("app column " + juce::String(i + 1) + " started");
            }
            if (col->key != s.appKey) {
                col->key = s.appKey;
                // 前のアプリの音を一瞬でも入れない。新しい一覧はすぐ届く
                col->capture.setAppTargets({});
                if (s.appKey.isNotEmpty())
                    col->watcher.setWanted(true, {std::wstring(s.appKey.toWideCharPointer())});
                else
                    col->watcher.setWanted(false, {});
                AppLog::instance().write("app column " + juce::String(i + 1) + ": " + (s.appKey.isNotEmpty() ? s.appKey : juce::String("none")));
            }
            // 「別の再生先から取る」のときは、そのアプリが PC の音の再生先へも出していないか見る
            col->watcher.setWatchDevice(settings_.okeDirect ? juce::String() : settings_.okeEndpoint);
        }
        if (any && !settings_.okeDirect)
            appDefaultEndpoint_ = PcCapture::currentDefaultEndpoint();
        // PC の音の受け取り方を合わせる
        if (appsOnlyNow() != appsOnlyApplied_)
            applyPcAppsOnly();
        else
            sendPcAppTargets();
    }

public:
    ui::AppColumnView appColumn(int slot) override
    {
        ui::AppColumnView v;
        if (!juce::isPositiveAndBelow(slot, kMaxSends))
            return v;
        const auto& s = controller_.send(slot);
        if (!(s.exists && s.kind == SlotApp))
            return v;
        v.key = s.appKey;
        v.name = s.appName.isNotEmpty() ? s.appName : s.appKey;
        if (const auto& col = appColumns_[static_cast<size_t>(slot)]; col != nullptr) {
            v.running = col->capture.appStreamCount() > 0;
            v.doubled = !settings_.okeDirect && col->watcher.playingOnWatchedDevice();
        }
        if (v.doubled)
            v.doubledOn = capture_.connectedName();
        return v;
    }
    void setAppColumnApp(int slot, const juce::String& key, const juce::String& name) override { controller_.setSlotApp(slot, key, name); }

private:

    // 選んだ別の出力を音のスレッドと出力のスレッドへ渡す（仕様書 8.4）
    void applyExtraOutput()
    {
        extraLooping_ = extraWouldLoop();
        const bool toWindows = settings_.extraEndpoint.isNotEmpty() && !extraLooping_;
        const juce::String endpoint = toWindows ? settings_.extraEndpoint : juce::String();
        // 行き先が変わるときは先に絞る。そのまま切ると前の行き先で段差になった（0.31 の検査）
        if (engine_->params.extraActive.load() && (endpoint != liveExtraEndpoint_ || settings_.extraAsioChannel != extraAsioChannel_.load())) {
            engine_->params.extraActive.store(false);
            juce::Thread::sleep(juce::jlimit(1, 800, juce::roundToInt(std::ceil(columnFadeSeconds() * 1000.0))));
        }
        liveExtraEndpoint_ = endpoint;
        pcRender_.setEndpoint(endpoint);
        extraToWindows_.store(toWindows);
        extraAsioChannel_.store(settings_.extraAsioChannel);
        const bool toMic = applyMicOutput();
        auto& p = engine_->params;
        p.extraVoiceOnly.store(settings_.extraVoiceOnly);
        p.extraActive.store(toWindows || settings_.extraAsioChannel >= 0 || toMic);
    }

    static juce::String quoted(const juce::String& s) { return "\"" + s + "\""; }

    micendpoints::State micStateOf(const juce::String& id) const { return micStateForTest ? micStateForTest(id) : micendpoints::stateOf(id); }

    void activateMic(const MicEndpoint& e)
    {
        settings_.micName = e.name;
        settings_.micActive = true;
        settings_.extraEndpoint.clear();
        settings_.extraAsioChannel = -1;
        settings_.extraName = ui::ja("マイク：") + e.name;
        AppLog::instance().write("mic relay: sending to " + e.name + " at " + juce::String(e.rate) + " Hz");
        applyExtraOutput();
        saveSettings();
        checkMic(PcCapture::qpcSeconds(), true);
    }

    // つなぐ係を管理者で動かす。待つ間も画面は止めない。終わったら画面のスレッドで then を呼ぶ
    void runMicHelper(const juce::String& args, std::function<void(int)> then)
    {
        if (micBusy_) {
            then(-2);
            return;
        }
        micBusy_ = true;
        AppLog::instance().write("mic relay: running the helper: " + args);
        auto alive = alive_;
        const auto helper = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("UnleashingMicRelay.exe");
        auto runner = runMicHelperForTest;
        std::thread([this, alive, helper, args, runner, then = std::move(then)] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            const int code = runner ? runner(args) : micendpoints::runHelper(helper, args);
            CoUninitialize();
            juce::MessageManager::callAsync([this, alive, code, then] {
                if (!alive->load())
                    return;
                micBusy_ = false;
                AppLog::instance().write("mic relay: the helper ended with " + juce::String(code));
                // 6 は値を書けたので済んだ扱いのまま、Windows の音を戻せなかったことを画面に知らせる。
                // 前は何も出さず、PC の音が止まったままになることがあった（最終チェック 1 回目の E3）
                micNotice_ = code == micrelay::kAudioRestartFailed ? micHelperError(code) : juce::String();
                then(code);
            });
        }).detach();
    }

    static juce::String micHelperError(int code)
    {
        switch (code) {
            case micrelay::kCancelled: return ui::ja("許可されなかったので、何も変えていません");
            case micrelay::kEndpointNotFound: return ui::ja("録音デバイスが見つかりません");
            case micrelay::kInstallFailed: return ui::ja("部品を置けませんでした。ウイルス対策ソフトが止めていないか確かめてください");
            case micrelay::kRegistryFailed: return ui::ja("Windows の設定を書けませんでした。何も変えていません");
            case micrelay::kNothingToRestore: return ui::ja("元の設定の控えがありません");
            case micrelay::kAudioRestartFailed: return ui::ja("Windows の音を入れ直せませんでした。PC の音が出ないときは PC を再起動してください");
            case -1: return ui::ja("つなぐ係（UnleashingMicRelay.exe）が見つかりません。zip の中身を全部同じフォルダーに置いてください");
            case -2: return ui::ja("前の操作がまだ終わっていません");
            case -3: return ui::ja("つなぐ係が 10 分たっても終わりません。PC を再起動してから押し直してください");
            default: return ui::ja("つなげませんでした（") + juce::String(code) + ui::ja("）");
        }
    }

    // 付けた録音デバイスを見張る（仕様書 8.5）。10 秒ごとと、つないだ直後
    void checkMic(double now, bool force = false)
    {
        // 送れていない間は早く試す。すぐ起動し直すと、前の共有メモリが約 2.5 秒残っている（0.31・C18）
        if (settings_.micEndpoint.isEmpty() || (!force && now - lastMicCheck_ < (settings_.micActive && !micWriter_.isOpen() ? 1.0 : 10.0)))
            return;
        lastMicCheck_ = now;
        const auto state = micStateOf(settings_.micEndpoint);
        if (state != micState_)
            AppLog::instance().write("mic relay: " + settings_.micName + " is " +
                                     (state == micendpoints::State::Attached ? "attached" : state == micendpoints::State::Disabled ? "attached but Windows turned its effects off" : state == micendpoints::State::Missing ? "missing" : "not attached"));
        micState_ = state;
        // 部品が同じ zip のものかは、つないだ直後とつなぎ直した後と起動のときだけ見る（ファイルを読むので 10 秒ごとにはしない）
        if (force || !micPartChecked_) {
            micPartChecked_ = true;
            const auto part = micPartForTest ? micPartForTest()
                                             : micendpoints::installedPart(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("UnleashingMicRelay.exe"));
            if (part != micPart_ && part == micendpoints::PartState::Outdated)
                AppLog::instance().write("mic relay: the installed part is older than this version, asking to reconnect");
            micPart_ = part;
        }
        micCaptures_ = settings_.micActive && !micLooping_ && state == micendpoints::State::Attached && !micStateForTest ? micendpoints::activeCaptures(settings_.micEndpoint) : 0;
        // 録音デバイスの形式（レート）が変わったか、起動のときに見つからなかった録音デバイスが戻ったら、合わせ直して書き始める
        if (settings_.micActive) {
            const int rate = micRateForTest ? micRateForTest(settings_.micEndpoint) : micendpoints::rateOf(settings_.micEndpoint);
            if (rate > 0 && (rate != micDeviceRate_ || !extraToMic_.load()))
                applyExtraOutput();
        }
    }

    // Windows のマイクとして送る（仕様書 8.5）。書く側を録音デバイスのレートで用意する。送らないときは書くのを止める
    bool applyMicOutput()
    {
        const bool wasLooping = micLooping_;
        micLooping_ = micLoopsNow();
        if (micLooping_ && !wasLooping)
            AppLog::instance().write("mic relay: the voice uses the same recording device, not sending");
        const bool toMic = micRelayAllowed_ && settings_.micActive && settings_.micEndpoint.isNotEmpty() && !micLooping_;
        if (!toMic) {
            extraToMic_.store(false);
            micWriter_.stop();
            return false;
        }
        if (!micWriter_.isOpen() && !micWriter_.open() && !micOpenFailureLogged_) {
            micOpenFailureLogged_ = true;
            AppLog::instance().write(micWriter_.nameAlreadyUsed() ? "mic relay: the shared memory is still held, by the last run or another program, retrying" : "mic relay: shared memory could not be created");
        }
        micDeviceRate_ = micRateForTest ? micRateForTest(settings_.micEndpoint) : micendpoints::rateOf(settings_.micEndpoint);
        if (!micWriter_.writingAs(rate_, micDeviceRate_, block_))
            micWriter_.configure(rate_, micDeviceRate_, std::max(block_, 8192), block_);   // 機材を開く前でも足りる大きさ
        extraToMic_.store(micWriter_.isOpen() && micDeviceRate_ > 0);
        return extraToMic_.load();
    }

    bool anySong() const
    {
        const auto& songs = controller_.songs();
        return std::any_of(songs.begin(), songs.end(), [](const juce::String& s) { return s.isNotEmpty(); });
    }

    // 一覧が変わったら読み込みの側へ渡す。セーブデータで曲が入れ替わったら止める。
    // 自動でPC の音がミュート中に止まっていれば、新しい曲を流し始める（仕様書 11.1）。
    // 起動の読み込みでは流さない。PC の音のミュートが戻っていても BGM は止めて開く（仕様書 11 章・v0.28）
    void songsChanged(bool replaced)
    {
        const auto& songs = controller_.songs();
        const bool same = songs == lastSongs_;
        if (!same)
            AppLog::instance().write("jukebox songs " + juce::String(std::count_if(songs.begin(), songs.end(), [](const juce::String& s) { return s.isNotEmpty(); })));
        lastSongs_ = songs;
        bgmReader_.setSongs(songs);
        // 曲の大きさを裏で測っておく（仕様書 2.65）。覚えてあれば測らない
        for (const auto& song : songs)
            loudnessScanner_.request(song);
        auto& p = engine_->params;
        if (!anySong() || (replaced && !same))
            p.bgmTransport.store(BgmPlayer::Stopped);
        // 休憩の PC の音のミュートでは流さない（仕様書 2.46）。休憩の後でふだんどおりに流す
        if (started_ && !same && anySong() && p.bgmAuto.load() && p.okeMute.load() && p.bgmTransport.load() == BgmPlayer::Stopped) {
            if (p.onBreak.load())
                bgmStartAfterBreak_ = true;
            else
                p.bgmTransport.store(BgmPlayer::Playing);
        }
    }

    // 「声が出ない」と言われたときに読めるように、前回から持ち越したミュートを記録に残す（仕様書 11 章）
    void logKeptMutes()
    {
        const auto m = mutesToKeep();
        juce::StringArray on;
        // 配信の側と配信以外の側（仕様書 2.115）。両方なら名前だけ、片方なら側を足す
        const auto voice = [&](int s, const char* name) {
            const bool a = m.voice[static_cast<size_t>(s)], b = m.voiceOther[static_cast<size_t>(s)];
            if (a || b)
                on.add(juce::String(name) + (a && b ? "" : a ? " (stream only)" : " (other only)"));
        };
        voice(0, engine_->params.voiceSplit.load() ? "voice L" : "voice");
        voice(1, "voice R");
        if (m.oke)
            on.add("oke");
        for (int i = 0; i < kMaxSends; ++i)
            if (m.sends[static_cast<size_t>(i)])
                on.add("send " + juce::String(i + 1));
        if (m.bgm)
            on.add("bgm");
        if (m.master)
            on.add("master");   // 配信の音（仕様書 2.98）
        if (!on.isEmpty())
            AppLog::instance().write("mutes kept from last time: " + on.joinIntoString(", "));
    }

    // 実機で確かめるときに読めるように、BGM の動きを記録に残す
    void logBgmState()
    {
        const auto status = bgmReader_.status();
        if (status != lastBgmStatus_) {
            lastBgmStatus_ = status;
            AppLog::instance().write("bgm status " + juce::String(static_cast<int>(status)));
        }
        const int transport = engine_->params.bgmTransport.load(std::memory_order_relaxed);
        if (transport != lastBgmTransport_) {
            lastBgmTransport_ = transport;
            AppLog::instance().write(transport == BgmPlayer::Playing ? "bgm playing" : transport == BgmPlayer::Paused ? "bgm paused" : "bgm stopped");
        }
        const bool okeMute = engine_->params.okeMute.load(std::memory_order_relaxed);
        if (okeMute != lastOkeMuteLogged_) {
            lastOkeMuteLogged_ = okeMute;
            AppLog::instance().write(okeMute ? "oke muted" : "oke unmuted");
        }
        const bool bgmAuto = engine_->params.bgmAuto.load(std::memory_order_relaxed);
        if (bgmAuto != lastBgmAutoLogged_) {
            lastBgmAutoLogged_ = bgmAuto;
            AppLog::instance().write(bgmAuto ? "bgm auto on" : "bgm auto off");
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const bool muted = engine_->params.sendMutes[static_cast<size_t>(i)].load(std::memory_order_relaxed);
            if (muted != lastSendMuteLogged_[static_cast<size_t>(i)]) {
                lastSendMuteLogged_[static_cast<size_t>(i)] = muted;
                AppLog::instance().write("send " + juce::String(i + 1) + (muted ? " muted" : " unmuted"));
            }
        }
    }

    void closeWindowsOf(Column col)
    {
        for (const auto& s : controller_.slots(col))
            windows_.erase(s.get());
    }

    // 選べるサイドチェインの音（仕様書 9.5）。マスターは選べない
    std::vector<int> keyChoices()
    {
        std::vector<int> keys{KeyNone, KeyVoicePre, KeyVoicePost};
        if (engine_->params.voiceSplit.load()) {
            keys.push_back(KeyRightPre);
            keys.push_back(KeyRightPost);
        }
        keys.push_back(KeyOke);
        for (int i = 0; i < kMaxSends; ++i)
            if (controller_.send(i).exists && controller_.send(i).kind != SlotJukebox)
                keys.push_back(KeySend1 + i);
        return keys;
    }

    juce::String keyName(int source) const
    {
        const bool split = engine_->params.voiceSplit.load();
        switch (source) {
            case KeyVoicePre: return split ? ui::ja("マイク 左（VST 前）") : ui::ja("マイク（VST 前）");
            case KeyVoicePost: return split ? ui::ja("マイク 左（VST 後）") : ui::ja("マイク（VST 後）");
            case KeyRightPre: return ui::ja("マイク 右（VST 前）");
            case KeyRightPost: return ui::ja("声 右（VST 後）");
            case KeyOke: return ui::ja("PC の音");
            case KeySend1:
            case KeySend2:
            case KeySend3:
            case KeySend4:
            case KeySend5:
            case KeySend6: return controller_.send(source - KeySend1).name;
            default: return ui::ja("なし");
        }
    }

    // 6.7 の X（測った値があればそれ）と、どちらの流し方にも足す微調整 N を音の処理へ渡す（2.22）
    void updateDirectLatency()
    {
        // 全部の音の受け取りは、何か鳴るまで時刻が届かない。前に読めた値を見込みにする。
        // 見込みが外れると最初の PC の音で声の遅れと映像の位置が動いて、OBS の音が 0.1 秒ほど欠けた（0.31 の検査）
        // 自分の音を除いて受け取るとき（WASAPI と、ヘッドホンが Windows の再生デバイスのとき・2.73）は受け取りの側が見込みを決める。
        // 上書きすると、時刻が届くまで A が数十 ms ずれた（1 回目の検査 A2）。
        // 「別の再生先から取る」でも PC の音を Windows から直接聞くときは 6.7 の式で Bp を使うので、同じように見込みを渡す（仕様書 2.129）。
        // 6.2 の式は Bp を使わないので、渡しても変わらない
        if (!appsOnlyNow() && !excludeSelfNow() && capture_.connectedId().isNotEmpty()) {
            // 切り替えの途中はまだアプリの流れの値が残っている。その値は全部の音の値ではない。目印を値より先に読む（0.31 の検査）
            const bool allAudio = capture_.statsAreAllAudio();
            const auto pc = engine_->pcInput().stats();
            const auto key = directKey();
            if (allAudio && pc.stamped && pc.holdSet)
                settings_.directBpMs[key] = pc.holdMs;
            const auto known = settings_.directBpMs.find(key);
            const double estimate = known != settings_.directBpMs.end() ? known->second : -1.0;
            capture_.setAllAudioEstimateMs(estimate);
            engine_->pcInput().setNoStampEstimateMs(estimate);
        }
        engine_->params.pcTrim.store(juce::roundToInt(settings_.directTrimMs * rate_ / 1000.0));
        applySlotTrims();   // 別の入力のずれ調整（仕様書 2.142）。レートが変わったときのため
        {
            // アプリの列（仕様書 2.114）は PC の音の流し方に関係なく「直接」の式で揃える。
            // 測った値は Windows の既定の再生デバイスごとに持っているので、そのデバイスの鍵で探す
            int appLatency = juce::roundToInt(kDirectBeyondStampMs * rate_ / 1000.0);
            const auto key = settings_.okeDirect ? directKey() : directKeyFor(appDefaultEndpoint_);
            const auto it = settings_.directMeasured.find(key);
            if (it != settings_.directMeasured.end()) {
                const auto i = engine_->latencyInfo();
                const auto li = settings_.directMeasuredLi.find(it->first);
                const int moved = li != settings_.directMeasuredLi.end() ? (i.li - i.extra) - li->second : 0;
                appLatency = directLatencyFor(it->second + moved, i);
            }
            engine_->params.appDirectLatency.store(appLatency);
        }
        // 「別の再生先から取る」でも PC の音を Windows から直接聞いているときは 6.7 の式で揃えるので、受け取っている再生先の測った値を渡す（仕様書 2.129）。
        // 使うのは音の処理が 6.7 の式を選んだときだけ
        {
            const auto it = settings_.directMeasured.find(directKey());
            if (capture_.connectedId().isNotEmpty() && it != settings_.directMeasured.end()) {
                // 測った Z は「Windows の時刻から声として届くまで」。式の Li＋K/2 を引いて X の欄へ入れる
                const auto i = engine_->latencyInfo();
                // 測った後に機材の入力の遅れが変わった（ドライバーの設定を変えたなど）。その分は Z も動く（0.31 の検査）
                const auto li = settings_.directMeasuredLi.find(it->first);
                const int moved = li != settings_.directMeasuredLi.end() ? (i.li - i.extra) - li->second : 0;
                engine_->params.directLatency.store(directLatencyFor(it->second + moved, i));
                logStampState();
                return;
            }
        }
        engine_->params.directLatency.store(juce::roundToInt(kDirectBeyondStampMs * rate_ / 1000.0));
        logStampState();
    }

    void logStampState()
    {
        if (engine_->pcHeardDirect()) {
            const auto pc = engine_->pcInput().stats();
            const int state = pc.stamped ? (pc.holdSet ? 2 : 1) : 0;
            if (state != lastStampState_) {
                lastStampState_ = state;
                AppLog::instance().write(state == 2 ? "windows time stamps in use, read " + juce::String(pc.holdMs, 1) + " ms after on " + capture_.connectedName()
                                                    : state == 1 ? "windows time stamps seen on " + capture_.connectedName() : juce::String("windows time stamps not available"));
            }
        }
    }

    // 「ずれを測る」の値を残す鍵。機材・レート・バッファ・声の入力・Windows の再生先ごと（2.22）
    juce::String directKey() const { return directKeyFor(capture_.connectedId()); }
    juce::String directKeyFor(const juce::String& endpoint) const
    {
        return settings_.driver + "|" + juce::String(rate_) + "|" + juce::String(block_) + "|" + juce::String(settings_.voiceChannel) + "|" + endpoint + wasapiKeyPart();
    }

    static bool logSave(bool ok, const juce::String& what)
    {
        AppLog::instance().write("save data: " + what + (ok ? "" : " failed"));
        return ok;
    }

    void saveSettings()
    {
        juce::XmlElement xml("UNLEASHING_SETTINGS");
        xml.setAttribute("driver", settings_.driver);
        // 「なし」のとき（仕様書 2.77）は時計の再生デバイスを別の名前で残す。0.32 は wasapiOutput が一覧にあると
        // ヘッドホンへ出し始めるので、空にしておく。0.32 では「選んでいない」で開いて上の帯で案内が出る（2 回目の検査 1）。
        // WASAPI はいつも「なし」（2.80）
        if ((settings_.phonesNone || isWasapi()) && settings_.wasapiOutput.isNotEmpty()) {
            xml.setAttribute("wasapiOutput", juce::String());
            xml.setAttribute("wasapiClock", settings_.wasapiOutput);
        } else {
            xml.setAttribute("wasapiOutput", settings_.wasapiOutput);
        }
        xml.setAttribute("wasapiInput", settings_.wasapiInput);
        xml.setAttribute("wasapiInputName", settings_.wasapiInputName);
        xml.setAttribute("rate", settings_.rate);
        xml.setAttribute("voiceChannel", settings_.voiceChannel);
        xml.setAttribute("voiceChannelRight", settings_.voiceChannelRight);
        xml.setAttribute("voiceStereo", settings_.voiceStereo);
        xml.setAttribute("voiceJoinedChannel", settings_.voiceJoinedChannel);
        xml.setAttribute("voiceJoinedStereo", settings_.voiceJoinedStereo);
        xml.setAttribute("voiceSplitLeft", settings_.voiceSplitLeft);
        xml.setAttribute("voiceSplitRight", settings_.voiceSplitRight);
        xml.setAttribute("outChannel", settings_.outChannel);
        // ヘッドホンの「なし」（2.77）。0.32 は読まないので、ヘッドホンは選んでいない形で開く
        if (settings_.phonesNone)
            xml.setAttribute("phonesNone", true);
        xml.setAttribute("okeEndpoint", settings_.okeEndpoint);
        xml.setAttribute("okeEndpointName", settings_.okeEndpointName);
        xml.setAttribute("okeDirect", settings_.okeDirect);
        xml.setAttribute("pcAppsOnly", settings_.pcAppsOnly);
        {
            auto* apps = xml.createNewChildElement("PC_APPS");
            for (const auto& a : pcAppSettings()) {
                auto* app = apps->createNewChildElement("APP");
                app->setAttribute("key", a.key);
                app->setAttribute("name", a.name);
            }
            auto* volumes = xml.createNewChildElement("PC_APP_VOLUMES");
            for (const auto& v : pcAppVolumes()) {
                auto* app = volumes->createNewChildElement("APP");
                app->setAttribute("key", v.key);
                app->setAttribute("volume", static_cast<double>(v.volume));
            }
        }
        xml.setAttribute("okeModeChosen", true);
        xml.setAttribute("directTrimMs", settings_.directTrimMs);
        xml.setAttribute("extraEndpoint", settings_.extraEndpoint);
        xml.setAttribute("extraAsioChannel", settings_.extraAsioChannel);
        xml.setAttribute("extraName", settings_.extraName);
        xml.setAttribute("outChannelName", settings_.outChannelName);   // 仕様書 2.146
        xml.setAttribute("extraAsioChannelName", settings_.extraAsioChannelName);
        xml.setAttribute("voiceChannelName", settings_.voiceChannelName);
        xml.setAttribute("extraVoiceOnly", settings_.extraVoiceOnly);
        xml.setAttribute("micEndpoint", settings_.micEndpoint);
        xml.setAttribute("micName", settings_.micName);
        xml.setAttribute("micActive", settings_.micActive);
        xml.setAttribute("hotkeyModifiers", static_cast<int>(settings_.hotkeyModifiers));
        xml.setAttribute("hotkeyKey", static_cast<int>(settings_.hotkeyKey));
        xml.setAttribute("okeMuteMods", static_cast<int>(settings_.okeMuteModifiers));
        xml.setAttribute("okeMuteKey", static_cast<int>(settings_.okeMuteKey));
        xml.setAttribute("voiceReverbMods", static_cast<int>(settings_.voiceReverbModifiers));
        xml.setAttribute("voiceReverbKey", static_cast<int>(settings_.voiceReverbKey));
        xml.setAttribute("voiceStreamMods", static_cast<int>(settings_.voiceStreamModifiers));   // 仕様書 2.115
        xml.setAttribute("voiceStreamKey", static_cast<int>(settings_.voiceStreamKey));
        xml.setAttribute("voiceOtherMods", static_cast<int>(settings_.voiceOtherModifiers));
        xml.setAttribute("voiceOtherKey", static_cast<int>(settings_.voiceOtherKey));
        for (const int point : {VoicePre, VoicePost, OkePre, OkePost, MasterOut}) {
            const auto at = static_cast<size_t>(point);
            if (settings_.monitorKeyCodes[at] != 0) {
                xml.setAttribute("monitorKeyMods" + juce::String(point), static_cast<int>(settings_.monitorKeyMods[at]));
                xml.setAttribute("monitorKeyCode" + juce::String(point), static_cast<int>(settings_.monitorKeyCodes[at]));
            }
        }
        xml.setAttribute("scale", settings_.scale);
        xml.setAttribute("trayOnClose", settings_.trayOnClose);
        xml.setAttribute("alwaysOnTop", settings_.alwaysOnTop);
        xml.setAttribute("translucent", settings_.translucent);
        if (settings_.language.isNotEmpty())
            xml.setAttribute(lang::kSettingsAttribute, settings_.language);
        xml.setAttribute("trayNoticeShown", settings_.trayNoticeShown);
        xml.setAttribute("recordingFolder", settings_.recordingFolder);
        xml.setAttribute("lastTapeFolder", settings_.lastTapeFolder);
        xml.setAttribute("recordingSaveFolder", settings_.recordingSaveFolder);
        xml.setAttribute("lastRecordingFile", settings_.lastRecordingFile);
        xml.setAttribute("muteAlertFlash", settings_.muteAlertFlash);
        xml.setAttribute("muteAlertChime", settings_.muteAlertChime);
        if (settings_.setupVersion.isNotEmpty())
            xml.setAttribute("setupVersion", settings_.setupVersion);
        xml.setAttribute("matchLoudness", settings_.matchLoudness);
        xml.setAttribute("skin", settings_.skin);
        xml.setAttribute("vst2FoldersAdded", settings_.vst2FoldersAdded);
        auto* folders = xml.createNewChildElement("FOLDERS");
        for (const auto& f : settings_.vstFolders)
            folders->createNewChildElement("F")->setAttribute("path", f);
        for (const auto& [key, k] : settings_.measured) {
            auto* m = xml.createNewChildElement("MEASURED");
            m->setAttribute("key", key);
            m->setAttribute("k", k);
            if (const auto at = settings_.measuredAt.find(key); at != settings_.measuredAt.end())
                m->setAttribute("at", at->second);
        }
        for (const auto& [key, z] : settings_.directMeasured) {
            auto* m = xml.createNewChildElement("DIRECT_MEASURED");
            m->setAttribute("key", key);
            m->setAttribute("z", z);
            if (const auto at = settings_.directMeasuredAt.find(key); at != settings_.directMeasuredAt.end())
                m->setAttribute("at", at->second);
            if (const auto li = settings_.directMeasuredLi.find(key); li != settings_.directMeasuredLi.end())
                m->setAttribute("li", li->second);
        }
        for (const auto& [key, ms] : settings_.directBpMs) {
            auto* m = xml.createNewChildElement("DIRECT_BP");
            m->setAttribute("key", key);
            m->setAttribute("ms", ms);
        }
        if (settingsLocked_)
            return;
        const auto text = xml.toString();
        const auto hash = text.hashCode64();
        // 中身が同じなら書かない。1 つ前の保存も同じになってしまう。書き待ちと同じでも書かない
        auto& writer = controller_.saveWriter();
        if (hash == settingsSubmittedHash_ && (writer.busyWith(settingsFile()) || settingsFile().existsAsFile()))
            return;
        // 書くのは保存の係（仕様書 2.124）。読めた設定だけを 1 つ前の保存に残す。切れたファイルで控えを潰さない
        writer.submit({settingsFile(), text, settingsReadable_ ? settingsBackupFile() : juce::File(), hash});
        settingsSubmittedHash_ = hash;
    }

    // 保存の係から settings.xml の結果（仕様書 2.124）。画面のスレッドの時計から
    void settingsSaved(const SaveWriter::Result& r)
    {
        if (r.file != settingsFile())
            return;
        const bool newer = controller_.saveWriter().busyWith(settingsFile());
        if (r.ok) {
            settingsReadable_ = true;
            settingsSavedHash_ = r.tag;
            if (!newer)
                settingsSaveFailed_ = false;
        } else {
            AppLog::instance().write("settings could not be saved");
            settingsSaveFailed_ = true;   // 時計が 5 秒ごとに書き直す
            if (!newer)
                settingsSubmittedHash_ = settingsSavedHash_;
        }
    }

    // キーの組の名前（仕様書 2.101）。Ctrl・Alt・Shift・Win を先に、残りは入れた順
    static juce::String keyName(unsigned modifiers, unsigned key) { return ui::chordName(ui::chordOf(modifiers, key), &winKeyName); }

    // 1 つのキーの名前。記号は今のキー配列の文字で出す。決まった名前のないキーは Windows の名前
    static juce::String winKeyName(unsigned k)
    {
        const bool symbol = (k >= 0xBA && k <= 0xC0) || (k >= 0xDB && k <= 0xDF) || k == 0xE2;
        if (symbol) {
            const UINT ch = MapVirtualKeyW(k, MAPVK_VK_TO_CHAR) & 0x7FFFFFFFu;
            if (ch > 0x20)
                return juce::String::charToString(static_cast<juce::juce_wchar>(ch));
        }
        auto name = ui::defaultKeyName(k);
        if (name.startsWith("Key ")) {
            const UINT scan = MapVirtualKeyW(k, MAPVK_VK_TO_VSC);
            wchar_t text[64]{};
            if (scan != 0 && GetKeyNameTextW(static_cast<LONG>(scan << 16), text, 64) > 0)
                return juce::String(text);
        }
        return name;
    }

    // ポン出しのキーを登録し直す。変わっていなければ何もしない
    void applyPadKeys()
    {
        if (hotkeysPaused_ || down_)
            return;
        std::vector<GlobalHotkeys::Key> keys;
        std::vector<std::pair<int, int>> targets;
        juce::String signature;
        for (int i = 0; i < kMaxSends; ++i) {
            const auto& s = controller_.send(i);
            if (!s.exists || s.kind != SlotPad)
                continue;
            for (int p = 0; p < PadPlayer::kPads; ++p) {
                const auto& key = s.padKeys[static_cast<size_t>(p)];
                if (key.key == 0)
                    continue;
                keys.push_back({key.modifiers, key.key});
                targets.emplace_back(i, p);
                signature << i << ":" << p << "=" << static_cast<int>(key.modifiers) << "+" << static_cast<int>(key.key) << ",";
            }
        }
        if (signature == padKeysApplied_)
            return;
        padKeysApplied_ = signature;
        padKeyTargets_ = targets;
        // 押された瞬間に鳴らす。画面のスレッドが VST の読み込みで止まっていても遅れない
        const int count = static_cast<int>(keys.size());
        padHotkeys_.start(std::move(keys), [this, targets = std::move(targets)](int index) {
            if (juce::isPositiveAndBelow(index, static_cast<int>(targets.size()))) {
                const auto& target = targets[static_cast<size_t>(index)];
                engine_->pads(target.first).toggle(target.second);
                // 鳴らしてから書く。効かないと言われたときに、キーが届いたかをここで分ける
                AppLog::instance().write("pad key pressed " + juce::String(target.first) + "/" + juce::String(target.second + 1));
            }
        });
        if (count > 0)
            AppLog::instance().write("pad keys set " + juce::String(count) + (padHotkeys_.registered() ? juce::String() : ", the keyboard hook is not running"));
    }

    void startHotkey()
    {
        if (down_)
            return;   // 片付けた後は登録しない（最終チェック 1 回目の B4）
        if (settings_.hotkeyKey == 0) {
            hotkey_.stop();
            return;
        }
        const auto chord = ui::chordOf(settings_.hotkeyModifiers, settings_.hotkeyKey);
        hotkey_.start({{settings_.hotkeyModifiers, settings_.hotkeyKey}}, [this, chord](int) {
            // 左右別なら両方を切り替える。片方でも鳴っていれば両方をミュートする（仕様書 5.5）。
            // 2.115 からは上の「ミュート」（配信と配信以外の両方）と同じ。3 つのキーの重なりは 2.123
            pressMicMuteKey(ui::VoiceMuteSide::Both, chord);
        });
    }

    // --- VST を調べる -------------------------------------------------------

    // 調べた結果の記録の 1 行（仕様書 2.35）。報告を受けたときに、どこで止まったかを見るため
    static juce::String scanLine(const PluginCatalog::Entry& e)
    {
        juce::String line = "scanned " + juce::File(e.path).getFileName() + " in " + juce::String(e.seconds, 1) + " s";
        if (e.count > 0)
            line << ", " << e.count << " inside";
        if (e.listOnly)
            line << ", list only";
        line << ": ";
        if (e.failure.isNotEmpty())
            line << e.failure;
        else if (e.instrumentOnly)
            line << "instruments only";
        else
            line << static_cast<int>(e.plugins.size()) << " plugins";
        return line;
    }

    void startScan()
    {
        // 1 本だけ調べ直している間に全体を調べると、同じ VST を 2 つの子プロセスで同時に調べて、
        // 後から来た結果が先の結果を上書きした。1 本の方は止める（0.1 秒で止まる・v0.34 の検査 2 回目）
        if (singleRunning_.load())
            singleCancel_.store(true);
        if (singleThread_.joinable())
            singleThread_.join();
        cancelScan_.store(true);
        if (scanThread_.joinable())
            scanThread_.join();
        cancelScan_.store(false);
        scanning_.store(true);
        // 時計が動き出す前に調べ終わっても、動かした VST を読み直す（0.31 の検査）
        scanWasRunning_ = true;
        scanDone_.store(0);
        scanTotal_.store(0);
        const auto cache = folder_.getChildFile("catalog.xml");
        const auto folders = settings_.vstFolders;
        catalog_.childWatcher = [this](const juce::String&, juce::uint32 pid) {
            // 閉じるときと調べ直すときは待たない。最大 2 分も窓のないプロセスが残るので
            if (cancelScan_.load())
                return true;
            const auto tree = processTree(pid);
            if (visibleWindows(tree).isEmpty())
                return false;
            killTree(tree, pid);
            return true;
        };
        scanThread_ = std::thread([this, cache, folders] {
            catalog_.load(cache);
            juce::StringArray files;
            for (const auto& f : folders)
                files.addArray(host_.findPluginFiles(juce::File(f)));
            // フォルダーが重なっていると同じ VST を 2 つの子プロセスで同時に調べて、後に終わった方の失敗で「使えない」と覚えた（検査・2026-11-12）
            files.removeDuplicates(true);
            catalog_.rescan(thisExe_, files, 4, PluginCatalog::kDefaultTimeoutMs, [this](const PluginCatalog::Entry& entry, int done, int total) {
                scanDone_.store(done);
                scanTotal_.store(total);
                AppLog::instance().write(scanLine(entry));
                std::lock_guard<std::mutex> lock(singleMutex_);
                if (scanNoteFile_ == entry.path) {
                    scanNote_.clear();
                    scanNoteFile_.clear();
                }
            }, &cancelScan_, [this](const juce::String& path, int count) {
                // 中に VST がたくさん入っているファイルは時間が掛かるので、何をしているかを出す（仕様書 2.31）
                if (count < 20)
                    return;
                std::lock_guard<std::mutex> lock(singleMutex_);
                scanNoteFile_ = path;
                scanNote_ = juce::File(path).getFileNameWithoutExtension() + ui::ja(" の中の ") + juce::String(count) + ui::ja(" 本を調べています");
            });
            {
                std::lock_guard<std::mutex> lock(singleMutex_);
                scanNote_.clear();
                scanNoteFile_.clear();
            }
            catalog_.save(cache);
            scanning_.store(false);
        });
    }

    // --- ASIO ---------------------------------------------------------------

    std::vector<double> availableRates()
    {
        std::vector<double> out;
        if (device_ == nullptr)
            return out;
        bool syncroom = false;
        for (int c = 0; c < kColumnCount; ++c)
            for (const auto& s : controller_.slots(static_cast<Column>(c)))
                syncroom = syncroom || s->isSyncroom();
        for (const double rate : device_->getAvailableSampleRates())
            if (rate <= kMaxSampleRate && (!syncroom || rate == 44100.0 || rate == 48000.0))   // 仕様書 9.3
                out.push_back(rate);
        return out;
    }

    // 開くレート。設定画面で選んだときだけそのレートにする。ほかは機材の今のレートに従う。
    // 起動や開き直しで機材のレートを勝手に変えないため（仕様書 3.1・v0.27）
    double rateToOpen(double requestedRate) const
    {
        if (requestedRate > 0.0)
            return requestedRate;
        const double current = device_->getCurrentSampleRate();
        if (current > 0.0 && current <= kMaxSampleRate && device_->getAvailableSampleRates().contains(current))
            return current;
        return settings_.rate;
    }

public:
    // 最初の起動で選ぶ機材。一覧は名前の順なので、先頭が Realtek ASIO や ASIO4ALL のような汎用のドライバーになることがある。
    // 機材のドライバーがあればそちらを選ぶ（仕様書 2.21。Realtek ASIO は 0 Hz を返して落ちる元になった）
    static juce::String preferredDriver(const juce::StringArray& names)
    {
        static const char* const generic[] = {"realtek", "asio4all", "flexasio", "generic low latency", "asio2wasapi", "voicemeeter"};
        for (const auto& name : names) {
            bool isGeneric = false;
            for (const auto* g : generic)
                isGeneric = isGeneric || name.containsIgnoreCase(g);
            if (!isGeneric)
                return name;
        }
        return names.isEmpty() ? juce::String() : names[0];
    }

    // 機材が返したレートとバッファで動けるか。Realtek ASIO はレートを 0 Hz と返して、そのまま動かすと数秒で落ちた（仕様書 2.21）
    static bool usableFormat(double rate, int block)
    {
        return std::isfinite(rate) && rate >= 8000.0 && rate <= kMaxSampleRate && block > 0 && block <= 16384;
    }

    // 機材の報告する遅延が 1 秒を超えるか負なら、壊れた値として 0 に読む
    static int saneLatency(int samples, double rate) { return samples >= 0 && samples <= static_cast<int>(rate) ? samples : 0; }

private:

    // --- WASAPI で動かす（仕様書 2.36）----------------------------------------------
    // 時計は再生デバイス（ヘッドホン）。声は録音デバイスを PcInput で受け取り、時計の差を吸収して入力の 2 本として読む

    // マイクの遅れの見込み。受け口の 40 ms と、届いたかたまりの古さの平均 5 ms。これに 1 ブロック足す。
    // ASIO の報告の値もブロックを含むので揃える。前は 50 ms で固定で、ふだんの 10 ms のブロックで 5 ms 足りなかった（0.31 の検査）
    static constexpr double kWasapiMicSeconds = 0.045;
    static constexpr double kWasapiOutputExtraSeconds = 0.0535;
    bool openWasapi(double requestedRate)
    {
        const double started = PcCapture::qpcSeconds();
        if (wasapiType_ == nullptr)
            wasapiType_.reset(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
        if (wasapiType_ == nullptr) {
            deviceProblem_ = ui::ja("USB マイクの接続（WASAPI）を使えません");
            autoRetry_ = false;
            return false;
        }
        if (!endpointsRead_)
            readEndpoints();
        refreshDeviceLists();
        if (wasapiOutputs_.isEmpty()) {
            deviceProblem_ = ui::ja("Windows の再生デバイスが見つかりません");
            return false;
        }
        auto name = settings_.wasapiOutput;
        if (!wasapiOutputs_.contains(name)) {
            if (name.isNotEmpty()) {
                AppLog::instance().write("wasapi headphones not found: " + name + ", opening the default. Found: " + wasapiOutputs_.joinIntoString(" / "));
                // 別の再生デバイスで開くので、ヘッドホンは選び直してもらう。スピーカーから声が出てハウリングしないように
                settings_.outChannel = -1;
                outChannel_.store(-1);
            }
            name = wasapiOutputs_[juce::jlimit(0, wasapiOutputs_.size() - 1, wasapiType_->getDefaultDeviceIndex(false))];
        }
        bool opened = openWasapiNamed(name, requestedRate, started);
        if (!opened && name == settings_.wasapiOutput) {
            // 選んだ時計の再生デバイスが一覧にあっても開けない（ほかのアプリの独占など）。既定の再生デバイスで動かして、配信まで止めない（0.31）。
            // WASAPI ではヘッドホンへ出さない（仕様書 2.80）。測った K の組を分けるために出力の番号は外したままにする
            const auto fallback = wasapiOutputs_[juce::jlimit(0, wasapiOutputs_.size() - 1, wasapiType_->getDefaultDeviceIndex(false))];
            if (fallback != name) {
                AppLog::instance().write("wasapi headphones cannot be opened: " + name + ", opening the default: " + fallback);
                settings_.outChannel = -1;
                outChannel_.store(-1);
                name = fallback;
                opened = openWasapiNamed(name, requestedRate, started);
            }
        }
        if (!opened) {
            const double spent = PcCapture::qpcSeconds() - started;
            // 機材を抜いた後は戻るまで試し続ける。遅い失敗では間をあける（0.31・A3）
            autoRetry_ = true;
            retrySeconds_ = spent < kSlowOpenSeconds ? kRetrySeconds : 15.0;
            deviceProblem_ = ui::ja("Windows の再生デバイスを開けません。つなぐと自動で戻ります");
            return false;
        }
        wasapiOpenedName_ = name;
        retrySeconds_ = kRetrySeconds;
        AppLog::instance().write("wasapi opened " + name + " in " + juce::String((PcCapture::qpcSeconds() - started) * 1000.0, 0) + " ms, " +
                                 juce::String(device_->getCurrentSampleRate(), 0) + " Hz " + juce::String(device_->getCurrentBufferSizeSamples()) + " samples");
        micCapture_.setEndpoint(settings_.wasapiInput);
        micCapture_.setActive(true);
        wasapiActive_.store(true);
        applyOkeEndpoint();
        autoRetry_ = true;
        rate_ = device_->getCurrentSampleRate();
        block_ = device_->getCurrentBufferSizeSamples();
        controller_.setFormat(rate_, block_);
        lastOpenAttempt_ = PcCapture::qpcSeconds();
        lastOpenError_.clear();
        keepRateInSettings();
        return true;
    }

    bool openWasapiNamed(const juce::String& name, double requestedRate, double started)
    {
        device_.reset(wasapiType_->createDevice(name, {}));
        if (device_ == nullptr)
            return false;
        juce::BigInteger outputs;
        outputs.setRange(0, device_->getOutputChannelNames().size(), true);
        const double openRate = rateToOpen(requestedRate);
        const auto error = device_->open({}, outputs, openRate, device_->getDefaultBufferSize());
        if (error.isEmpty() && usableFormat(device_->getCurrentSampleRate(), device_->getCurrentBufferSizeSamples()))
            return true;
        const auto line = "WASAPI " + name + " at " + juce::String(openRate, 0) + " Hz: " + (error.isNotEmpty() ? error : juce::String("unusable format"));
        if (line != lastOpenError_) {
            lastOpenError_ = line;
            AppLog::instance().write("device open failed in " + juce::String((PcCapture::qpcSeconds() - started) * 1000.0, 0) + " ms: " + line);
        }
        if (error.isEmpty())
            device_->close();
        device_.reset();
        return false;
    }

    // 入力の名前。WASAPI のときは録音デバイスの 1 本目と 2 本目
    juce::StringArray inputChannelNames() const
    {
        if (wasapiActive_.load()) {
            auto name = micCapture_.connectedName();
            if (name.isEmpty())
                name = settings_.wasapiInputName.isNotEmpty() ? settings_.wasapiInputName : ui::ja("マイク");
            return {name + " 1", name + " 2"};
        }
        return device_ != nullptr ? device_->getInputChannelNames() : juce::StringArray();
    }

    // ヘッドホンへ何も出さないか。「なし」を選んだとき（2.77）と、WASAPI のとき（いつも「なし」・2.80）。
    // ヘッドホンが Windows の再生デバイスに出ることはないので、本体の音が Windows の再生先へ戻ってループすることもない
    bool phonesOff() const { return settings_.phonesNone || isWasapi(); }

    // 自分（Unleashing）の音を除いて受け取るか。WASAPI のときは時計の再生デバイスを開いているので除いておく（2.36）
    bool excludeSelfNow() const { return isWasapi(); }

    void applyOkeEndpoint()
    {
        capture_.setEndpoint(settings_.okeEndpoint);
        for (auto& col : appColumns_)
            if (col != nullptr)
                col->watcher.setWatchDevice(settings_.okeDirect ? juce::String() : settings_.okeEndpoint);   // 仕様書 2.114
    }

    // 声の入力デバイス。選んでいなければ Windows の既定の録音デバイスについていくので、受け取りの係が今つないでいるものを見る。
    // 一覧を読んだときの既定だけを見ていて、起動の後に Windows の既定を替えると今の声のマイクを別の入力に選べた（2026-11-21 の検査）
    juce::String wasapiVoiceDevice() const
    {
        if (settings_.wasapiInput.isNotEmpty())
            return settings_.wasapiInput;
        const auto now = micCapture_.connectedId();
        return now.isNotEmpty() ? now : recordingDefault_;
    }

    // 声の入力は録音デバイスから選ぶ。1 つならモノかステレオ、左右別なら左か右
    // all が偽のときは選んでいる項目の字だけ（最終チェック 1 回目の F4）。字と選び方は一覧と同じ道で決める
    ui::SettingsChoice wasapiVoiceInputs(int strip, bool all = true)
    {
        ui::SettingsChoice c;
        int count = 0, selected = -1;
        juce::String chosen;
        const auto add = [&](auto&& text) {
            if (all)
                c.items.add(text());
            else if (count == selected)
                chosen = text();
            ++count;
        };
        const auto current = wasapiVoiceDevice();
        const bool split = engine_->params.voiceSplit.load();
        const int channel = strip == 0 ? settings_.voiceChannel : settings_.voiceChannelRight;
        for (const auto& e : recordingEndpoints_) {
            // マイクとして送っている録音デバイスは選べない。自分の音を受け取ってループする
            const bool relayed = settings_.micActive && e.id == settings_.micEndpoint;
            const bool here = e.id == current;
            const auto tail = [&] { return relayed ? ui::ja("・マイクとして送っています") : juce::String(); };
            if (split) {
                if (here && channel == 0)
                    selected = count;
                add([&] { return e.name + ui::ja("（左）") + tail(); });
                if (here && channel == 1)
                    selected = count;
                add([&] { return e.name + ui::ja("（右）") + tail(); });
            } else {
                if (here && !settings_.voiceStereo)
                    selected = count;
                add([&] { return e.name + ui::ja("（モノ）") + tail(); });
                if (here && settings_.voiceStereo)
                    selected = count;
                add([&] { return e.name + ui::ja("（ステレオ）") + tail(); });
            }
        }
        if (!all) {
            if (juce::isPositiveAndBelow(selected, count)) {
                c.items.add(chosen);
                c.selected = 0;
            }
            return c;
        }
        c.selected = selected;
        return c;
    }

    void selectWasapiVoiceInput(int strip, int index)
    {
        if (!juce::isPositiveAndBelow(index, static_cast<int>(recordingEndpoints_.size()) * 2))
            return;
        const auto e = recordingEndpoints_[static_cast<size_t>(index / 2)];
        if (settings_.micActive && e.id == settings_.micEndpoint)
            return;   // マイクとして送っている先。選ぶとループする
        const int channel = index % 2;
        if (engine_->params.voiceSplit.load()) {
            if (strip == 0)
                settings_.voiceChannel = channel;
            else
                settings_.voiceChannelRight = channel;
        } else {
            settings_.voiceChannel = 0;
            settings_.voiceStereo = channel == 1;
        }
        settings_.wasapiInput = e.id;
        settings_.wasapiInputName = e.name;
        // 声を短く絞ってからマイクを替える。受け口が空になるところで段差が出た（0.31 の検査）。
        // 列で絞るとヘッドホンの VST 前の声に効かないので、受け口の出口で絞る
        if (micCapture_.endpoint() != e.id) {
            micMuted_.store(true);
            micUnmuteAt_ = PcCapture::qpcSeconds() + columnFadeSeconds() + kMicSwitchSeconds;
            micCapture_.holdRestart(columnFadeSeconds());
        }
        micCapture_.setEndpoint(e.id);
        AppLog::instance().write("wasapi voice input: " + e.name + (channel == 1 ? " (second)" : ""));
        publishVoiceInputs();
        saveSettings();
    }

    bool openDevice(double requestedRate = 0.0)
    {
        deviceProblem_.clear();
        const double openStarted = PcCapture::qpcSeconds();   // ドライバーの読み込みから数える
        if (deviceFactoryForTest) {
            device_.reset(deviceFactoryForTest());
        } else {
            asioType_->scanForDevices();
            const auto names = asioType_->getDeviceNames();
            if (settings_.driver.isEmpty()) {
                // ASIO がひとつもなければ WASAPI で開く（仕様書 2.36）
                settings_.driver = names.size() > 0 ? preferredDriver(names) : wasapiDriverName();
                saveSettings();
            }
            capture_.setExcludeSelf(excludeSelfNow());
            if (isWasapi())
                return openWasapi(requestedRate);
            applyOkeEndpoint();
            if (!names.contains(settings_.driver)) {
                deviceProblem_ = names.isEmpty() ? ui::ja("ASIO の機材が見つかりません") : ui::ja("機材が見つかりません");
                return false;
            }
            // 開く途中や動き出しで落ちたら、次の起動で「ASIO を開かずに開く」を出す（仕様書 2.21）
            markAsio();
            device_.reset(asioType_->createDevice(settings_.driver, settings_.driver));
        }
        if (device_ == nullptr) {
            clearAsioMark();
            deviceProblem_ = ui::ja("機材が見つかりません");
            return false;
        }
        juce::BigInteger inputs, outputs;
        inputs.setRange(0, device_->getInputChannelNames().size(), true);
        outputs.setRange(0, device_->getOutputChannelNames().size(), true);
        const double openRate = rateToOpen(requestedRate);
        const auto error = device_->open(inputs, outputs, openRate, device_->getDefaultBufferSize());
        if (error.isEmpty() && !usableFormat(device_->getCurrentSampleRate(), device_->getCurrentBufferSizeSamples())) {
            // 開けたと言いながら使えないレートを返す機材。動かさずに閉じて、選び直してもらう。
            // 一度動いた機材が抜けている間（deviceLost_）は、つなぎ直すまで同じ値が来るので、知らせはそのままで試し続ける（最終チェック 1 回目の C4）
            const bool keepTrying = deviceLost_ && PcCapture::qpcSeconds() - openStarted < kSlowOpenSeconds;
            const auto line = settings_.driver + " returned an unusable format";
            if (!keepTrying || line != lastOpenError_)
                AppLog::instance().write("device returned an unusable format: " + settings_.driver + " " + juce::String(device_->getCurrentSampleRate()) + " Hz " +
                                         juce::String(device_->getCurrentBufferSizeSamples()) + " samples, closed without starting" + (keepTrying ? juce::String(", trying again until it is plugged in") : juce::String()));
            device_->close();
            device_.reset();
            clearAsioMark();
            autoRetry_ = keepTrying;
            lastOpenError_ = keepTrying ? line : juce::String();
            deviceProblem_ = keepTrying ? ui::ja("機材が見つかりません") : ui::ja("この ASIO はサンプルレートを返しません。別の機材を選んでください");
            return false;
        }
        if (error.isNotEmpty()) {
            clearAsioMark();
            device_.reset();
            const double spent = PcCapture::qpcSeconds() - openStarted;
            // 失敗に時間がかかるドライバーは、2 秒おきに試すと画面が固まる。
            // Realtek ASIO は音が来ないまま JUCE が 3 秒待つので、毎回 3 秒以上止まっていた（仕様書 3.1・v0.27）
            autoRetry_ = spent < kSlowOpenSeconds;
            // 理由はドライバーごとに違うので記録に残す。開き直しのたびには書かない
            const auto line = settings_.driver + " at " + juce::String(openRate, 0) + " Hz: " + error;
            if (line != lastOpenError_ || !autoRetry_) {
                lastOpenError_ = line;
                AppLog::instance().write("device open failed in " + juce::String(spent * 1000.0, 0) + " ms: " + line + (autoRetry_ ? juce::String() : juce::String(", not retrying by itself")));
            }
            // 一度動いた機材が抜けている間は、ほかのアプリではなく機材がないので開けない（最終チェック 1 回目の C4）
            deviceProblem_ = autoRetry_ ? (deviceLost_ ? ui::ja("機材が見つかりません") : ui::ja("他のアプリが ASIO を使っています")) : ui::ja("ASIO を開けません。選び直すと試します");
            return false;
        }
        autoRetry_ = true;
        deviceLost_ = false;
        rate_ = device_->getCurrentSampleRate();
        block_ = device_->getCurrentBufferSizeSamples();
        controller_.setFormat(rate_, block_);
        lastOpenAttempt_ = PcCapture::qpcSeconds();
        lastOpenError_.clear();
        keepRateInSettings();
        followChannelNames();
        return true;
    }

    // 選んだ ASIO の出力と入力の名前を覚える（仕様書 2.146）。選んだときと、開いて確かめた後に呼ぶ。名前は開いている機材から読む
    void rememberChannelNames()
    {
        if (device_ == nullptr || wasapiActive_.load())
            return;
        const auto outs = device_->getOutputChannelNames();
        const auto ins = device_->getInputChannelNames();
        const auto keep = [](int channel, juce::String& name, int& nameAt, const juce::StringArray& list) {
            if (juce::isPositiveAndBelow(channel, list.size())) {
                name = list[channel];
                nameAt = channel;
            } else if (channel < 0) {
                name.clear();
                nameAt = -1;
            }
            // 番号が機材の出力の数を超えるとき（高いレートで本数が減った機材など）は覚えたまま。上の帯で選び直しを案内する
        };
        keep(settings_.outChannel, settings_.outChannelName, outNameAt_, outs);
        keep(settings_.extraAsioChannel, settings_.extraAsioChannelName, extraNameAt_, outs);
        keep(settings_.voiceChannel, settings_.voiceChannelName, voiceNameAt_, ins);
    }

    // ASIO を開いたときに、選んだ出力と入力を名前でも確かめる（仕様書 2.146）。
    // 番号だけで覚えると、同じドライバーのまま機材や並びが替わったとき（同じドライバーを使う別の機種・ドライバーの更新）、
    // ヘッドホンの番号がスピーカーの出力を指して、声がスピーカーから出るおそれがあった。
    // 同じ名前の出力が 1 つだけあればそこへ移す。なければヘッドホンと別の出力は外して選び直してもらう（ヘッドホンは上の帯で案内する）。
    // 声の入力は無音にしないように番号のまま使い、記録にだけ残す（マイクのトラックで選び直すまで、開くたびに書く）
    void followChannelNames()
    {
        if (device_ == nullptr || wasapiActive_.load())
            return;
        const auto outs = device_->getOutputChannelNames();
        const auto ins = device_->getInputChannelNames();
        // 名前を覚えたときから番号は選び直していないのに、その番号の名前が変わった
        const auto changedUnder = [](int channel, const juce::String& name, int nameAt, const juce::StringArray& list) {
            return channel >= 0 && channel == nameAt && name.isNotEmpty() && juce::isPositiveAndBelow(channel, list.size()) && list[channel] != name;
        };
        // 同じ名前の出力の番号。2 本ずつ使うので組の 1 本目（偶数）で、2 本目もあるときだけ。2 つ以上あれば決めない
        const auto pairOf = [&outs](const juce::String& name) {
            int found = -1;
            for (int i = 0; i < outs.size(); ++i)
                if (outs[i] == name) {
                    if (found >= 0)
                        return -1;
                    found = i;
                }
            return found >= 0 && found % 2 == 0 && found + 1 < outs.size() ? found : -1;
        };
        bool changed = false, extraChanged = false;
        const auto follow = [&](const char* what, int& channel, const juce::String& name, int nameAt) {
            if (!changedUnder(channel, name, nameAt, outs))
                return false;
            const int found = pairOf(name);
            AppLog::instance().write(juce::String(what) + ": ASIO output " + juce::String(channel + 1) + " was \"" + name + "\" and is now \"" + outs[channel] + "\". " +
                                     (found >= 0 ? "Moved to output " + juce::String(found + 1) : juce::String("No single output has that name, so it is no longer chosen")));
            channel = found;
            changed = true;
            return true;
        };
        follow("headphones", settings_.outChannel, settings_.outChannelName, outNameAt_);
        if (follow("extra output", settings_.extraAsioChannel, settings_.extraAsioChannelName, extraNameAt_)) {
            extraChanged = true;
            settings_.extraName = settings_.extraAsioChannel >= 0 ? "ASIO " + outs[settings_.extraAsioChannel] + " + " + outs[settings_.extraAsioChannel + 1] : juce::String();
        }
        const bool voiceChanged = changedUnder(settings_.voiceChannel, settings_.voiceChannelName, voiceNameAt_, ins);
        if (voiceChanged)
            AppLog::instance().write("voice: ASIO input " + juce::String(settings_.voiceChannel + 1) + " was \"" + settings_.voiceChannelName + "\" and is now \"" +
                                     ins[settings_.voiceChannel] + "\". Kept the number");
        const auto voiceName = settings_.voiceChannelName;
        const auto before = settings_.outChannelName + "|" + settings_.extraAsioChannelName + "|" + settings_.voiceChannelName;
        rememberChannelNames();
        if (voiceChanged)
            settings_.voiceChannelName = voiceName;   // 選び直すまで前の名前のまま（記録に出し続ける）
        if (extraChanged)
            applyExtraOutput();   // 起動のときは開く前に入れているので、ここで入れ直す
        if (changed || before != settings_.outChannelName + "|" + settings_.extraAsioChannelName + "|" + settings_.voiceChannelName)
            saveSettings();
    }

    void startDevice()
    {
        // ASIO と WASAPI を替えたときに、ヘッドホンの出し方を見直す（仕様書 2.73・2.77）
        applyPhones();
        if (device_ != nullptr) {
            // ここからの開始は openDevice で端子の名前を確かめた後（仕様書 2.146）。ASIO が自分で開き直した開始と分ける（最終チェック 1 回目の C5）
            startingHere_ = true;
            device_->start(this);
            startingHere_ = false;
        }
    }

    void closeDevice()
    {
        if (device_ == nullptr)
            return;
        // 測定の途中なら元に戻す（仕様書 6.6）
        if (measureStage_ != MeasureStage::Idle) {
            endMeasure();
            measureResult_ = ui::ja("機材を開き直したのでやめました。何も変えていません");
        }
        // 音を 10 ms で絞ってから止める（仕様書 3.1）
        if (running_.load()) {
            engine_->params.measuring.store(true);
            // 大きなバッファでも絞りが 1 ブロックは回るように待つ（0.31・B14）
            Sleep(static_cast<DWORD>(std::max(20.0, 2000.0 * block_ / std::max(rate_, 1.0) + 5.0)));
        }
        device_->stop();
        device_->close();
        device_.reset();
        engine_->params.measuring.store(false);
        if (wasapiActive_.exchange(false))
            micCapture_.setActive(false);
    }

    void reopen(double requestedRate = 0.0)
    {
        // 設定窓を開いている間に機材を消さない。窓の呼び出しの中で時計や画面が回ることがある（0.31・D1）
        if (inControlPanel_) {
            reopenAfterPanel_ = true;
            reopenAfterPanelRate_ = requestedRate;
            return;
        }
        closeDevice();
        if (openDevice(requestedRate))
            startDevice();
    }

    // 機材の側で変わったレートを設定にも残す。機材のレートが読めない次の起動で、最後に使ったレートで開くように（仕様書 3.1・v0.27）
    void keepRateInSettings()
    {
        if (device_ == nullptr || rate_ <= 0.0 || rate_ == settings_.rate)
            return;
        AppLog::instance().write("rate follows the device: " + juce::String(rate_, 0) + " Hz (was " + juce::String(settings_.rate, 0) + " Hz)");
        settings_.rate = rate_;
        saveSettings();
    }

    // ASIO が動き出す直前（開き直しのときも JUCE から呼ばれる）
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override
    {
        AppLog::instance().write("device about to start " + juce::String(device->getCurrentSampleRate()) + " Hz " + juce::String(device->getCurrentBufferSizeSamples()) + " samples, in " + juce::String(device->getInputLatencyInSamples()) + " out " + juce::String(device->getOutputLatencyInSamples()));
        deviceInputs_ = device->getInputChannelNames().size();
        deviceOutputs_ = device->getOutputChannelNames().size();
        // 開き直し（機材の側からの頼み）でも 0 Hz などが来ることがある。準備せずに無音で待ち、画面のスレッドが閉じる（仕様書 2.21）
        if (!usableFormat(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples())) {
            AppLog::instance().write("device started with an unusable format, not processing");
            running_.store(false);
            unusableFormat_.store(true);
            return;
        }
        unusableFormat_.store(false);
        blocksAtStart_ = processedBlocks_.load();   // 最終チェック 1 回目の C4
        // ASIO が自分で開き直したとき（ドライバーの画面で使う機材を替えた・機材の側でレートを変えたなど）は openDevice を通らない。
        // 端子の名前の確かめ（仕様書 2.146）は画面のスレッドの時計でする。それまではヘッドホンと ASIO の別の出力へ出さない。
        // 番号のまま、新しい機材の同じ番号（スピーカー）へ声が出るおそれがあった（最終チェック 1 回目の C5）
        const bool namesUnchecked = !startingHere_ && !wasapiActive_.load();
        namesPending_.store(namesUnchecked);
        if (namesUnchecked) {
            phonesHold_.store(true);
            if (settings_.extraAsioChannel >= 0)
                engine_->params.extraActive.store(false);
        }
        rate_ = device->getCurrentSampleRate();
        block_ = device->getCurrentBufferSizeSamples();
        tape_.setDeviceRate(rate_);
        controller_.setAudioRunning(false);
        if (rate_ != preparedRate_ || block_ != preparedBlock_) {
            controller_.reconfigure(rate_, block_);
            preparedRate_ = rate_;
            preparedBlock_ = block_;
        }
        controller_.setFormat(rate_, block_);
        controller_.applyBeforeStart();
        MixerEngine::Config config;
        config.sampleRate = rate_;
        config.maxBlock = block_;
        // WASAPI のマイクは受け取りのバッファの分だけ遅れる。最初の見込みの値で揃える（仕様書 2.36）
        config.inputLatency = wasapiActive_.load() ? static_cast<int>(rate_ * kWasapiMicSeconds) + block_ : saneLatency(device->getInputLatencyInSamples(), rate_);
        micLatencyBase_ = config.inputLatency;
        micGate_.prepare(rate_, 10.0);
        micGate_.reset(micMuted_.load() ? 0.0f : 1.0f);
        phonesGate_.prepare(rate_, 10.0);
        phonesGate_.reset(phonesHold_.load() ? 0.0f : 1.0f);
        // 微調整とずれ調整はサンプルで渡すので、新しいレートの値にしてから動かす。前は次の時計（最大 0.1 秒）まで前のレートの値で、
        // 48 kHz から 96 kHz では +100 ms が 50 ms として働いてから移った（2026-11-21 の検査）
        engine_->params.pcTrim.store(juce::roundToInt(settings_.directTrimMs * rate_ / 1000.0));
        applySlotTrims();
        engine_->params.kOutputOnly.store(wasapiActive_.load());
        engine_->params.phonesHeard.store(!phonesOff() && settings_.outChannel >= 0);   // 仕様書 2.82
        // WASAPI の報告は 1 ブロック分（10 ms）だけで、実際はずっと長い。Babyface Pro で音を出して測ると Windows の時刻まで 53.5 ms、
        // そこから機材が音を出すまで 10 ms（2026-11-09 の実測）。報告の値に足りない分を足す。機材ごとの違いは「ずれを測る」で合わせる（0.31 の検査）
        config.outputLatency = saneLatency(device->getOutputLatencyInSamples(), rate_) + (wasapiActive_.load() ? static_cast<int>(rate_ * kWasapiOutputExtraSeconds) : 0);
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        config.ticksPerSecond = static_cast<double>(f.QuadPart);
        engine_->params.measuredK.store(measuredForCurrent());
        engine_->prepare(config, shared_.audio(), SharedMapping::wake, shared_.wakeArg());
        silence_.assign(static_cast<size_t>(block_), 0.0f);
        outL_.assign(static_cast<size_t>(block_), 0.0f);
        outR_.assign(static_cast<size_t>(block_), 0.0f);
        // 解析の途中で測定の入れ物を作り直さない
        if (analysis_.joinable())
            analysis_.join();
        if (measureStage_ == MeasureStage::Analyzing)
            measureStage_ = MeasureStage::Idle;
        measure_.prepare(rate_);
        directMeasure_.prepare(rate_);
        liveSerial_.fill(-1);   // 最初のブロックで今の受け取り先を読む
        const bool resetTargets = resetTargetsOnStart_;
        resetTargetsOnStart_ = false;
        engine_->pcInput().markStreamStart(resetTargets);
        capture_.setOutputFormat(rate_, block_);
        // アプリの列の受け取り（仕様書 2.114）も PC の音と同じく
        for (int i = 0; i < kMaxSends; ++i)
            if (auto& col = appColumns_[static_cast<size_t>(i)]; col != nullptr) {
                engine_->appInput(i).markStreamStart(resetTargets);
                col->capture.setOutputFormat(rate_, block_);
            }
        // 別の入力の Windows の入力デバイス（仕様書 2.142）も。止まっていた間に溜まった音は捨てる
        for (int i = 0; i < kMaxSends; ++i)
            if (auto& col = winColumns_[static_cast<size_t>(i)]; col != nullptr) {
                engine_->windowsInput(i).markStreamStart(true);
                col->setOutputFormat(rate_, block_);
            }
        // アプリ毎の選択の揺れの測り（仕様書 2.83）。レートやバッファが変わると Bp も変わるので測り直す
        appsRef_.setOutputFormat(rate_, block_);
        appsRefInput_.markStreamStart(true);
        appsLag_.prepare(rate_);
        appsRefL_.assign(static_cast<size_t>(block_), 0.0f);
        appsRefR_.assign(static_cast<size_t>(block_), 0.0f);
        appsHaveLast_ = false;
        appsPendingSince_ = -1.0;
        engine_->params.pcAppsDrift.store(0);
        appsAppliedDrift_ = 0.0;
        // マイクも、止まっていた間に溜まった音を捨てる（2026-11-08 の検査 1-1）
        micInput_.markStreamStart(true);
        micCapture_.setOutputFormat(rate_, block_);
        micBufL_.assign(static_cast<size_t>(block_), 0.0f);
        micBufR_.assign(static_cast<size_t>(block_), 0.0f);
        voiceFadeL_.assign(static_cast<size_t>(block_), 0.0f);
        voiceFadeR_.assign(static_cast<size_t>(block_), 0.0f);
        voiceFadeRight_.assign(static_cast<size_t>(block_), 0.0f);
        pcRender_.setInputFormat(rate_, block_);
        for (auto& r : routeRenders_)
            r.setInputFormat(rate_, block_);
        if (extraToMic_.load())
            micWriter_.configure(rate_, micDeviceRate_, std::max(block_, 8192), block_);
        bgmReader_.setOutputRate(rate_);
        blockMs_ = block_ * 1000.0 / rate_;
        lateMeter_.reset();       // 音のスレッドはまだ動いていない
        // 今の数から数える。JUCE は機材が開き直しを頼んだときは 0 に戻さないので、0 にすると前の数をもう一度足した（v0.34 の検査 1 回目）
        lastDriverXruns_ = device != nullptr ? std::max(0, device->getXRunCount()) : 0;
        running_.store(true);
        controller_.setAudioRunning(true);
        watchdog_.setBlockSeconds(rate_ > 0.0 ? block_ / rate_ : 0.0);
        watchdog_.setRunning(true, PcCapture::qpcSeconds());
        lastLoadBlocks_ = processedBlocks_.load();
        lastLoadSum_ = processSum_.load();
        firstBlockAt_.store(0.0);
        firstBlockLogged_ = false;
        deviceStartedAt_ = PcCapture::qpcSeconds();
    }

    void audioDeviceStopped() override
    {
        AppLog::instance().write("device stopped, blocks " + juce::String(processedBlocks_.load()) + " overruns " + juce::String(overruns_.load()) + " bgm underruns " + juce::String(engine_->bgm().underruns()));
        running_.store(false);
        tape_.setDeviceRate(0.0);
        watchdog_.setRunning(false, PcCapture::qpcSeconds());
        controller_.setAudioRunning(false);
    }

    void audioDeviceIOCallbackWithContext(const float* const* in, int numIn, float* const* out, int numOut, int n, const juce::AudioIODeviceCallbackContext&) override
    {
        juce::ScopedNoDenormals noDenormals;
        const double t = PcCapture::qpcSeconds();
        VstSlot::slowestInBlock() = {};
        if (firstBlockAt_.load(std::memory_order_relaxed) == 0.0)
            firstBlockAt_.store(t, std::memory_order_relaxed);
        for (int c = 0; c < numOut; ++c)
            if (out[c] != nullptr)
                std::fill_n(out[c], n, 0.0f);
        if (unusableFormat_.load(std::memory_order_relaxed))
            return;   // 準備していない。画面のスレッドが閉じるまで無音
        if (n > block_) {
            return;   // 準備した大きさを超えるブロックは処理しない
        }
        // WASAPI で動かすときは、録音デバイスから受け取った音を入力の 1 本目と 2 本目として読む（仕様書 2.36）
        const float* wasapiIn[2] = {nullptr, nullptr};
        if (wasapiActive_.load(std::memory_order_relaxed) && static_cast<int>(micBufL_.size()) >= n) {
            if (micCapture_.beginPull()) {
                micInput_.pull(micBufL_.data(), micBufR_.data(), n, t);
                micGate_.setTarget(micMuted_.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
                {
                    float* const mic[2] = {micBufL_.data(), micBufR_.data()};
                    micGate_.apply(mic, n);
                }
                // Windows の時刻で読めるときは、読むまでの時間がマイクの遅れそのもの（0.31 の検査）
                // 読めないマイクは見込みの値。音切れで受け口の目標が増えたら、声はその分だけ遅れるので足す（0.31・B6）
                if (const double age = micInput_.holdSecondsNow(); age >= 0.0)
                    engine_->setInputLatencyExtra(static_cast<int>(age * rate_ + 0.5) - micLatencyBase_);
                else
                    engine_->setInputLatencyExtra(static_cast<int>((micInput_.targetSeconds() + 0.005) * rate_ + 0.5) + block_ - micLatencyBase_);
                micCapture_.endPull();
            } else {
                std::fill_n(micBufL_.data(), n, 0.0f);
                std::fill_n(micBufR_.data(), n, 0.0f);
            }
            wasapiIn[0] = micBufL_.data();
            wasapiIn[1] = micBufR_.data();
            in = wasapiIn;
            numIn = 2;
        }

        const int vi = voiceChannel_.load(std::memory_order_relaxed);
        const bool stereo = voiceStereo_.load(std::memory_order_relaxed);
        const float* micL = silence_.data();
        const float* micR = silence_.data();
        const float* rawMic = nullptr;
        if (juce::isPositiveAndBelow(vi, numIn) && in[vi] != nullptr) {
            rawMic = in[vi];
            micL = in[vi];
            micR = stereo && vi + 1 < numIn && in[vi + 1] != nullptr ? in[vi + 1] : in[vi];
        }
        // 左右別：右の列の入力を別に読む。選んでいなければ無音（仕様書 5.5）。
        // 切り替えは処理の中で決まるので、どちらも渡す。先に選ぶと切り替えのブロックだけ前の入力が鳴った（0.31・B4）
        const int ri = voiceChannelRight_.load(std::memory_order_relaxed);
        const float* splitRight = juce::isPositiveAndBelow(ri, numIn) && in[ri] != nullptr ? in[ri] : silence_.data();
        // 声の入力を替えた。前の入力から 10 ms でつなぐ。一度に替えると 2 つの入力の差がそのまま段差になった（0.31 の検査）
        if (voiceInputLive_[0] < -1 || (!voiceFade_.running() && (vi != voiceInputLive_[0] || ri != voiceInputLive_[1] || (stereo ? 1 : 0) != voiceInputLive_[2]))) {
            const bool first = voiceInputLive_[0] < -1;
            voiceInputBefore_ = voiceInputLive_;
            voiceInputLive_ = {vi, ri, stereo ? 1 : 0};
            if (!first)
                voiceFade_.start(rate_);
        }
        if (voiceFade_.running() && static_cast<int>(voiceFadeL_.size()) >= n) {
            const auto inputAt = [&](int channel) { return juce::isPositiveAndBelow(channel, numIn) && in[channel] != nullptr ? in[channel] : silence_.data(); };
            const float* beforeL = inputAt(voiceInputBefore_[0]);
            const float* beforeR = voiceInputBefore_[2] != 0 && voiceInputBefore_[0] + 1 < numIn ? inputAt(voiceInputBefore_[0] + 1) : beforeL;
            const float* beforeRight = inputAt(voiceInputBefore_[1]);
            voiceFade_.mix(beforeL, micL, voiceFadeL_.data(), n);
            voiceFade_.mix(beforeR, micR, voiceFadeR_.data(), n);
            voiceFade_.mix(beforeRight, splitRight, voiceFadeRight_.data(), n);
            voiceFade_.advance(n);
            micL = voiceFadeL_.data();
            micR = voiceFadeR_.data();
            splitRight = voiceFadeRight_.data();
        }
        if (testSignal_.load(std::memory_order_relaxed)) {
            // 耐久試験：マイクの代わり。0.2 秒ごとに雑音と無音を繰り返す
            for (int i = 0; i < n; ++i) {
                testNoise_ = testNoise_ * 1664525u + 1013904223u;
                const bool burst = (testPosition_++ / 9600u) % 2u == 0u;
                outL_[static_cast<size_t>(i)] = burst ? 0.2f * (static_cast<float>(testNoise_ >> 8) / 8388608.0f - 1.0f) : 0.0f;
            }
            micL = outL_.data();
            micR = outL_.data();
            splitRight = outL_.data();
        }
        // 絞り終わってから入力を切る。同じブロックで切ると声が段差で切れた（0.31・B5）
        const bool measuring = engine_->params.measuring.load(std::memory_order_relaxed) && engine_->measureCutDone();
        if (measuring) {
            micL = silence_.data();   // マイクの音は VST を通さない（6.6）
            micR = silence_.data();
            splitRight = silence_.data();
        }
        engine_->setSplitRightInput(splitRight);

        float* const* oke = engine_->okeInputBuffer();
        if (capture_.beginPull()) {
            engine_->pcInput().pull(oke[0], oke[1], n, t);
            capture_.endPull();
        } else {
            std::fill_n(oke[0], n, 0.0f);
            std::fill_n(oke[1], n, 0.0f);
        }
        directMeasure_.process(rawMic, oke[0], oke[1], n);   // 「ずれを測る」の間だけ録る（2.22）
        // アプリ毎の選択の揺れを測る（仕様書 2.83）。選んだアプリの音と全部の音を同じ時刻で並べる
        if (appsRefLive_.load(std::memory_order_relaxed) && static_cast<int>(appsRefL_.size()) >= n) {
            if (appsRef_.beginPull()) {
                appsRefInput_.pull(appsRefL_.data(), appsRefR_.data(), n, t);
                appsRef_.endPull();
            } else {
                std::fill_n(appsRefL_.data(), n, 0.0f);
                std::fill_n(appsRefR_.data(), n, 0.0f);
            }
            appsLag_.push(oke[0], oke[1], appsRefL_.data(), appsRefR_.data(), n);
        }
        // 入力の列（仕様書 5.10）
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            // 受け取り先は、エンジンが前の音を絞り終えてから替える（0.31・D12）。外す列も絞っている間は前の音を入れ続ける
            if (engine_->slotSourceNow(i) != liveSerial_[idx]) {
                liveSerial_[idx] = engine_->slotSourceNow(i);
                liveChannel_[idx] = slotChannel_[idx].load(std::memory_order_relaxed);
                liveStereo_[idx] = slotStereo_[idx].load(std::memory_order_relaxed);
                liveWindows_[idx] = engine_->slotWindowsNow(i);   // エンジンが同じ番号と一緒に読んだ値（仕様書 2.142）
            }
            // アプリの列（仕様書 2.114）は列ごとの受け口から読む。外した列も絞り終わるまでは読む。
            // 前はエンジンの process() だけが読んでいて、本体（processWithOke）では列が無音だった（2026-11-17 ゆるいこ「アプリが指定しても音出なかった」）
            const auto feed = MixerEngine::slotFeed(engine_->slotKindNow(i), engine_->params.slotKind[idx].load(std::memory_order_relaxed));
            if (feed == MixerEngine::SlotFeed::App) {
                float* const* buffer = engine_->slotInputBuffer(i);
                bool filled = false;
                appPulling_[idx].store(true, std::memory_order_seq_cst);
                if (auto* cap = appPull_[idx].load(std::memory_order_seq_cst); cap != nullptr && cap->beginPull()) {
                    engine_->appInput(i).pull(buffer[0], buffer[1], n, t);
                    cap->endPull();
                    filled = true;
                }
                appPulling_[idx].store(false, std::memory_order_seq_cst);
                if (!filled) {
                    std::fill_n(buffer[0], n, 0.0f);
                    std::fill_n(buffer[1], n, 0.0f);
                }
                continue;
            }
            // 外した列も、絞り終わるまでは埋める。前のブロックの音を繰り返さないように
            if (feed != MixerEngine::SlotFeed::Input)
                continue;
            float* const* buffer = engine_->slotInputBuffer(i);
            bool filled = false;
            // Windows の入力デバイス（仕様書 2.142）。アプリの列と同じく受け口から Windows の時刻で読む。
            // 測定の間も読み続けて受け口を進める（音は使わない）
            if (liveWindows_[idx]) {
                winPulling_[idx].store(true, std::memory_order_seq_cst);
                bool reading = false;
                if (auto* cap = winPull_[idx].load(std::memory_order_seq_cst); cap != nullptr && cap->beginPull()) {
                    engine_->windowsInput(i).pull(buffer[0], buffer[1], n, t);
                    reading = engine_->windowsInput(i).readingNow();   // endPull の前に読む。後は受け取りの係が準備し直すことがある
                    cap->endPull();
                    filled = !measuring;
                }
                winPulling_[idx].store(false, std::memory_order_seq_cst);
                if (!filled) {
                    std::fill_n(buffer[0], n, 0.0f);
                    std::fill_n(buffer[1], n, 0.0f);
                }
                engine_->setWindowsFed(i, filled && reading);   // 読めなかったブロックと読み始める前はエンジンが出口を閉じる（2026-11-21 の検査）
                continue;
            }
            if (!measuring) {
                const int channel = liveChannel_[idx];
                if (juce::isPositiveAndBelow(channel, numIn) && in[channel] != nullptr) {
                    const int second = liveStereo_[idx] && channel + 1 < numIn && in[channel + 1] != nullptr ? channel + 1 : channel;
                    std::copy_n(in[channel], n, buffer[0]);
                    std::copy_n(in[second], n, buffer[1]);
                    filled = true;
                }
            }
            if (!filled) {
                std::fill_n(buffer[0], n, 0.0f);
                std::fill_n(buffer[1], n, 0.0f);
            }
        }
        engine_->processWithOke(micL, micR, outL_.data(), outR_.data(), n, t);

        measure_.process(rawMic, outL_.data(), outR_.data(), n);

        // ヘッドホンの組を替える間の絞り（最終チェック 1 回目の A3）。1.0 のままなら何もしない
        phonesGate_.setTarget(phonesHold_.load(std::memory_order_relaxed) ? 0.0f : 1.0f);
        {
            float* const phones[2] = {outL_.data(), outR_.data()};
            phonesGate_.apply(phones, n);
        }
        const int oc = outChannel_.load(std::memory_order_relaxed);
        if (oc >= 0 && oc + 1 < numOut && out[oc] != nullptr && out[oc + 1] != nullptr) {
            std::copy_n(outL_.data(), n, out[oc]);
            std::copy_n(outR_.data(), n, out[oc + 1]);
        } else if (oc == 0 && numOut == 1 && out[0] != nullptr) {
            // モノの再生デバイス（Bluetooth のヘッドセットの通話モードなど）。左右を混ぜて出す。前は無音だった（2026-11-08 の検査 2-2）
            for (int i = 0; i < n; ++i)
                out[0][i] = 0.5f * (outL_[static_cast<size_t>(i)] + outR_[static_cast<size_t>(i)]);
        }

        // 別の出力（仕様書 8.4）。ASIO は同じ時計なので、そのまま書く。ヘッドホンの出力は上書きしない
        if (engine_->extraThisBlock()) {
            const float* const* extra = engine_->extraOutput();
            // 切るときは絞り終わるまで前の行き先へ書く
            if (engine_->params.extraActive.load(std::memory_order_relaxed))
                liveExtraAsio_ = extraAsioChannel_.load(std::memory_order_relaxed);
            const int ec = liveExtraAsio_;
            if (ec >= 0 && ec != oc && ec + 1 < numOut && out[ec] != nullptr && out[ec + 1] != nullptr) {
                std::copy_n(extra[0], n, out[ec]);
                std::copy_n(extra[1], n, out[ec + 1]);
            }
            if (extraToMic_.load(std::memory_order_relaxed))
                micWriter_.write(extra[0], extra[1], n);
            if (extraToWindows_.load(std::memory_order_relaxed))
                pcRender_.push(extra[0], extra[1], n, t);
        }

        // ポン出しと BGM の出力する場所（仕様書 2.62）。ASIO は足して書く。別の出力やほかの列と同じ出力を選んでも消し合わない
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const int ac = routeAsioPlus1_[idx].load(std::memory_order_relaxed) - 1;
            const bool toWindows = routeWindows_[idx].load(std::memory_order_relaxed);
            if (ac < 0 && !toWindows)
                continue;
            const float* const* src = engine_->slotDeviceOutput(i);
            if (ac >= 0 && ac != oc && ac + 1 < numOut && out[ac] != nullptr && out[ac + 1] != nullptr) {
                for (int k = 0; k < n; ++k) {
                    out[ac][k] += src[0][k];
                    out[ac + 1][k] += src[1][k];
                }
            }
            if (toWindows)
                routeRenders_[idx].push(src[0], src[1], n, t);
        }

        const double used = (PcCapture::qpcSeconds() - t) * 1000.0;
        processSum_.store(processSum_.load(std::memory_order_relaxed) + used, std::memory_order_relaxed);
        processedBlocks_.fetch_add(1, std::memory_order_relaxed);
        const double periodMs = n * 1000.0 / rate_;
        // 音切れ（仕様書 2.85）。遅れがたまって追いつけなかったときだけ数える。1 回だけ長くても、続く短い回で取り返せば音は途切れない
        if (lateMeter_.feed(used * 0.001, periodMs * 0.001))
            lateBlocks_.fetch_add(1, std::memory_order_relaxed);
        // 処理が長かった回。一番時間を使った VST と一緒に残して、画面のスレッドが記録へ書く
        if (used > periodMs) {
            overruns_.fetch_add(1, std::memory_order_relaxed);
            const auto& slowest = VstSlot::slowestInBlock();
            const double pluginMs = slowest.ticks * 1000.0 / static_cast<double>(juce::Time::getHighResolutionTicksPerSecond());
            slowLastMs_.store(used, std::memory_order_relaxed);
            slowLastPeriodMs_.store(periodMs, std::memory_order_relaxed);
            slowLastRow_.store(slowest.row, std::memory_order_relaxed);
            slowLastPluginMs_.store(pluginMs, std::memory_order_relaxed);
            if (used > slowMostMs_.load(std::memory_order_relaxed)) {
                slowMostMs_.store(used, std::memory_order_relaxed);
                slowMostRow_.store(slowest.row, std::memory_order_relaxed);
                slowMostPluginMs_.store(pluginMs, std::memory_order_relaxed);
            }
            slowSerial_.fetch_add(1, std::memory_order_release);
        }
    }

    // ドライバーが自分で知らせる音切れ（ASIO の Overload）。知らせない機材は -1（仕様書 2.85）
    void updateDriverDropouts()
    {
        if (device_ == nullptr || !running_.load())
            return;
        const int now = device_->getXRunCount();
        driverReports_ = now >= 0;
        if (now < 0)
            return;
        if (now > lastDriverXruns_)
            driverDropouts_ += now - lastDriverXruns_;
        lastDriverXruns_ = now;
    }

    // 処理が長かった回を記録へ書く（仕様書 2.85）。1 回の起動で 100 行まで。その後は 1 分に 1 行でまとめる
    static constexpr int kSlowLogLines = 100;
    void logSlowBlocks(double now)
    {
        const uint32_t serial = slowSerial_.load(std::memory_order_acquire);
        if (serial == slowSeen_)
            return;
        const uint32_t added = serial - slowSeen_;
        if (slowLogged_ < kSlowLogLines) {
            slowSeen_ = serial;
            ++slowLogged_;
            juce::String line = "slow block " + juce::String(slowLastMs_.load(std::memory_order_relaxed), 1) + " ms of " + juce::String(slowLastPeriodMs_.load(std::memory_order_relaxed), 1) + " ms";
            const auto name = controller_.pluginNameOfRow(slowLastRow_.load(std::memory_order_relaxed));
            if (name.isNotEmpty())
                line += ", longest plugin " + name + " " + juce::String(slowLastPluginMs_.load(std::memory_order_relaxed), 1) + " ms";
            if (added > 1)
                line += " (" + juce::String(added) + " since the last line)";
            line += ", dropouts counted " + juce::String(lateBlocks_.load(std::memory_order_relaxed)) + " / driver " + (driverReports_ ? juce::String(driverDropouts_) : juce::String("not reported"));
            AppLog::instance().write(line);
            return;
        }
        if (now - slowSummaryAt_ < 60.0)
            return;
        slowSummaryAt_ = now;
        AppLog::instance().write("slow blocks " + juce::String(added) + " in the last minute or more, longest so far " + juce::String(slowMostMs_.load(std::memory_order_relaxed), 1) + " ms, dropouts counted " + juce::String(lateBlocks_.load(std::memory_order_relaxed)));
        slowSeen_ = serial;
    }

    void audioDeviceError(const juce::String& message) override
    {
        // どのスレッドから来るか決まっていないので、画面のスレッドへ渡す
        AppLog::instance().write("device error " + message);
        auto alive = alive_;
        juce::MessageManager::callAsync([this, alive, message] {
            if (alive->load())
                deviceProblem_ = message;
        });
    }

    // --- 定期の処理（画面のスレッド） -----------------------------------------

    void timerCallback() override
    {
        HangWatch::instance().beat();
        const double now = PcCapture::qpcSeconds();
        if (lastTimerAt_ > 0.0 && now - lastTimerAt_ > 0.4)
            AppLog::instance().write("screen thread was busy for " + juce::String((now - lastTimerAt_) * 1000.0, 0) + " ms");
        lastTimerAt_ = now;
        if (pcVolumeSaveAt_ > 0.0 && now >= pcVolumeSaveAt_)
            savePcVolumesIfPending();
        if (!firstBlockLogged_ && firstBlockAt_.load(std::memory_order_relaxed) > 0.0) {
            firstBlockLogged_ = true;
            AppLog::instance().write("first block after " + juce::String((firstBlockAt_.load(std::memory_order_relaxed) - deviceStartedAt_) * 1000.0, 1) + " ms");
        }
        controller_.pump(now);
        // 入力や出力の選び直し・セーブデータの切り替え・WASAPI のマイクがつながった直後で、測った K の名前が変わる。
        // 機材を開くときにしか読まなかったので、前の K のままになり、Windows の既定のマイクでは起動のたびに K が 0 になった（0.30 の検査）
        if (measureStage_ == MeasureStage::Idle) {
            const auto key = measuredKey();
            if (key != lastMeasuredKey_) {
                lastMeasuredKey_ = key;
                engine_->params.measuredK.store(measuredForCurrent());
            }
        }
        // キーで切り替えた内蔵リバーブとモニターも自動で保存する（0.30 の検査）
        if (hotkeyPressed_.exchange(false))
            controller_.markDirty();
        // 休憩の間に曲が変わった。戻ってから、ふだんどおり流し始める（仕様書 11.1）
        if (bgmStartAfterBreak_ && !onBreak()) {
            bgmStartAfterBreak_ = false;
            auto& p = engine_->params;
            if (anySong() && p.bgmAuto.load() && p.okeMute.load() && p.bgmTransport.load() == BgmPlayer::Stopped)
                p.bgmTransport.store(BgmPlayer::Playing);
        }
        // 出力する場所の ASIO の組は、機材が開いてから使えるかが決まる。開き直しの後も 1 秒ごとに見直す（仕様書 2.62）。
        // 変わっていなければ同じ値を書き直すだけ
        if (now - lastTargetCheck_ >= 1.0) {
            lastTargetCheck_ = now;
            applySlotTargets();
        }
        watchRecorder();
        if (micMuted_.load() && now >= micUnmuteAt_)
            micMuted_.store(false);
        // 別の入力の Windows の入力デバイスを替えた後（2026-11-21 の検査）。開けても、受け口が新しい音を読み始めるまではエンジンが閉じたまま
        for (int i = 0; i < kMaxSends; ++i)
            if (engine_->params.slotWindowsHold[static_cast<size_t>(i)].load() && now >= winOpenAt_[static_cast<size_t>(i)])
                engine_->params.slotWindowsHold[static_cast<size_t>(i)].store(false);
        // 保存に失敗したら試し直す。次に設定を変えるまで待つと、その間に落ちたときに変更が消えた（0.31 の検査）
        if (settingsSaveFailed_ && now - lastSettingsRetry_ >= 5.0) {
            lastSettingsRetry_ = now;
            saveSettings();
        }
        // 調べ終わったら、動かした VST の行を読み直す。起動の読み込みのときはまだ新しい場所を知らなかった（0.31・E2）。
        // 読み直す前に印を下ろす。VST を作る間に確かめの窓（更新のお知らせ・認証など）が出ると、その間もこの時計が入れ子で動く。
        // 前は印が立ったままなので、入れ子の時計が同じ行を何度も読み直し、答えるまで VST の実体が増え続けた（最終チェック 1 回目の B2）
        const bool scanningNow = scanning_.load();
        const bool scanFinished = scanWasRunning_ && !scanningNow;
        if (scanFinished && retryingMoved_) {
            // 読み直しの途中で調べ直しがもう一度終わった。印は残して、今の読み直しが終わった次の回に読み直す
        } else {
            scanWasRunning_ = scanningNow;
            if (scanFinished) {
                const juce::ScopedValueSetter<bool> retrying(retryingMoved_, true);
                controller_.retryMovedSlots();
            }
        }
        watchWasapiDevice(now);
        watchMicLoop();
        updateObsState(now);
        updateLoad();
        updateMeasure(now);
        // 揃え方の形が変わったら記録に書く（仕様書 2.129）。測った値の X もこの形で使う値に合わせる
        if (device_ != nullptr && running_.load()) {
            const bool heardDirect = engine_->pcHeardDirect();
            if (heardDirect != lastHeardDirect_) {
                const bool first = !heardDirectKnown_;
                heardDirectKnown_ = true;
                lastHeardDirect_ = heardDirect;
                if (!settings_.okeDirect || !first)
                    AppLog::instance().write(heardDirect ? "pc heard directly from windows" : "pc heard through the monitor");
                updateDirectLatency();
            }
        }
        updateDirectLatency();
        updateAppsDrift(now);
        dropFadedAppColumns(now);
        dropFadedWinColumns(now);   // 仕様書 2.142
        watchWindowsInputs();
        checkMic(now);
        logBgmState();
        // Windows の既定の再生先やPC の音の再生先が変わって、別の出力がループになったら止める。戻ったら再開する（仕様書 8.4）
        padBank_.setRate(rate_);
        padBank_.collect(juce::Time::getMillisecondCounterHiRes() * 0.001);
        keepRateInSettings();
        if (extraWouldLoop() != extraLooping_) {
            AppLog::instance().write(extraLooping_ ? "extra output resumed" : "extra output stopped, it would loop back into oke or double the headphones");
            applyExtraOutput();
        }
        // 効果音と BGM の出力する場所も同じ（v0.34 の検査 1 回目）
        for (int i = 0; i < kMaxSends; ++i)
            if (slotLoopsNow(i) != slotLooping_[static_cast<size_t>(i)]) {
                AppLog::instance().write("slot " + juce::String(i) + (slotLooping_[static_cast<size_t>(i)] ? " output resumed" : " output stopped, it would loop back into oke"));
                applySlotTargets();
                break;
            }
        const auto extraStatus = pcRender_.status();
        if (extraStatus != lastExtraStatus_) {
            lastExtraStatus_ = extraStatus;
            AppLog::instance().write("extra output status " + juce::String(static_cast<int>(extraStatus)) + (extraStatus == PcRender::Status::Connected ? " at " + juce::String(pcRender_.deviceRate(), 0) + " Hz" : juce::String()));
        }
        for (int i = 0; i < kMaxSends; ++i) {
            const auto idx = static_cast<size_t>(i);
            const auto status = routeRenders_[idx].status();
            if (status != lastRouteStatus_[idx]) {
                lastRouteStatus_[idx] = status;
                AppLog::instance().write("slot " + juce::String(i) + " output status " + juce::String(static_cast<int>(status)) + (status == PcRender::Status::Connected ? " at " + juce::String(routeRenders_[idx].deviceRate(), 0) + " Hz" : juce::String()));
            }
        }
        updateDriverDropouts();
        logSlowBlocks(now);
        // 上の帯の音切れ（仕様書 2.85・10.5）：追いつけなかった回とドライバーの知らせ
        dropoutWarning_.update(now, lateBlocks_.load(std::memory_order_relaxed) + driverDropouts_);

        // 音の処理の見張り（仕様書 4.2）
        const auto counter = engine_->blockCounter();
        const bool stalled = running_.load() && watchdog_.poll(counter, now);
        if (stalled) {
            if (stallProblem_.isEmpty()) {
                stallStartedAt_ = now;
                AppLog::instance().write("stall counter " + juce::String(static_cast<juce::int64>(counter)) + " processed " + juce::String(processedBlocks_.load()) + " in " + MixerController::stalledPluginName());
            }
            stalledPlugin_ = MixerController::stalledPluginName();
            stallProblem_ = stalledPlugin_.isNotEmpty()
                ? ui::ja("音の処理が止まっています（") + stalledPlugin_ + ui::ja("）。本体を起動し直してください")
                : ui::ja("音の処理が止まっています");
            // VST の中で固まっているときは開き直せない。そうでなければ ASIO を開き直す。
            // すぐに戻る短い止まりで開き直すと、かえって長く音が切れるので、止まり続けているときだけにする
            if (!inControlPanel_ && stalledPlugin_.isEmpty() && now - stallStartedAt_ > kStallReopenSeconds && now - lastOpenAttempt_ > kRetrySeconds) {
                lastOpenAttempt_ = now;
                AppLog::instance().write("reopen after stall");
                reopen();
            }
        } else {
            if (stallProblem_.isNotEmpty())
                AppLog::instance().write("stall ended after " + juce::String(now - stallStartedAt_, 2) + " s");
            stallProblem_.clear();
            // 残すと、後でヘッドホンがなくなっても「VST の中で固まっている」と見て開き直さなかった（0.31）
            stalledPlugin_.clear();
        }

        // 使えないレートで動き出した機材は閉じて、選び直してもらう（仕様書 2.21）。
        // 一度動いた ASIO の機材なら、機材が抜けた（USB を抜いた・電源が落ちた）ときの開き直しなので「機材が見つかりません」にして、
        // つなぎ直したら 2 秒おきの試し直しで開く。最初に開いたときの 0 Hz（Realtek ASIO）は今のまま試し直さない（最終チェック 1 回目の C4・仕様書 2.148）
        if (unusableFormat_.load() && device_ != nullptr) {
            const bool lost = !wasapiActive_.load() && processedBlocks_.load() > blocksAtStart_;   // 前の開始で 1 ブロックでも処理した
            AppLog::instance().write("closing " + settings_.driver + ", it started with an unusable format" + (lost ? juce::String(" after running, so it was unplugged") : juce::String()));
            closeDevice();
            unusableFormat_.store(false);
            clearAsioMark();
            deviceLost_ = lost;
            autoRetry_ = lost;
            if (lost) {
                lastOpenAttempt_ = now;   // 次に試すのは 2 秒後
                retrySeconds_ = kRetrySeconds;
                lastOpenError_.clear();
            }
            deviceProblem_ = lost ? ui::ja("機材が見つかりません") : ui::ja("この ASIO はサンプルレートを返しません。別の機材を選んでください");
        }
        // ASIO が自分で開き直した後の端子の名前の確かめ（仕様書 2.146・最終チェック 1 回目の C5）。音のスレッドではしない
        if (namesPending_.load() && !inControlPanel_ && device_ != nullptr && running_.load()) {
            namesPending_.store(false);
            AppLog::instance().write("device restarted by itself, checking the channel names");
            followChannelNames();
            applyPhones();   // ヘッドホンの番号を音のスレッドへ渡し直して、絞りを戻す。別の出力もここで戻す
        }
        // ASIO が動き出して 2 秒たったら、開く途中の印を消す。ここまでに落ちたら次の起動で案内する
        if (asioMarked_ && running_.load() && firstBlockAt_.load(std::memory_order_relaxed) > 0.0 && now - deviceStartedAt_ > kAsioSettleSeconds)
            clearAsioMark();

        // 開けなかった機材を試し直す（機材が戻ったら自動で開く）。失敗に時間がかかる機材は、選び直すまで試さない
        if (useAsio_ && device_ == nullptr && autoRetry_ && now - lastOpenAttempt_ > retrySeconds_) {
            lastOpenAttempt_ = now;
            if (openDevice())
                startDevice();
        }
    }

    // WASAPI のヘッドホンがなくなったとき（USB を抜く・Bluetooth が切れる・ほかのアプリが独占する）。JUCE は知らせてくれない。
    // 音のスレッドが待たずに空回りするか止まるかなので、ブロックの数で見つけて開き直す。戻るまでは開けない理由を出して試し続ける（0.31・A3）
    void watchWasapiDevice(double now)
    {
        if (!wasapiActive_.load() || device_ == nullptr) {
            wasapiCheckAt_ = 0.0;
            return;
        }
        const auto counter = engine_->blockCounter();
        if (wasapiCheckAt_ <= 0.0) {
            wasapiCheckAt_ = now;
            wasapiCheckBlocks_ = counter;
            return;
        }
        const double elapsed = now - wasapiCheckAt_;
        if (elapsed < 1.0)
            return;
        const auto blocks = counter - wasapiCheckBlocks_;
        wasapiCheckAt_ = now;
        wasapiCheckBlocks_ = counter;
        const bool spinning = isSpinning(blocks, elapsed, rate_, block_);
        const bool starving = isStarving(blocks, elapsed, rate_, block_);
        wasapiBadChecks_ = spinning || starving ? wasapiBadChecks_ + 1 : 0;
        const bool lost = wasapiBadChecks_ >= (spinning ? 2 : 3) || !running_.load();
        // VST の中で固まっているときは開き直せない（止まりの見張りが知らせる）
        if (!lost || !stalledPlugin_.isEmpty() || now - lastOpenAttempt_ <= kRetrySeconds)
            return;
        lastOpenAttempt_ = now;
        wasapiBadChecks_ = 0;
        resetTargetsOnStart_ = true;   // 空回りの間の音切れで増えた受け口の目標を戻す
        AppLog::instance().write(spinning ? juce::String("wasapi device lost, the audio thread is spinning: reopening") : starving ? juce::String("wasapi device lost, hardly any blocks: reopening") : juce::String("wasapi device stopped by itself: reopening"));
        reopen();
    }

public:
    // 測った Z から X の欄の値を求める。受け口が音切れで増やした分は引かない。引くと遅れの見込みが増えた分を打ち消して、声だけが遅れた（0.31・B6）
    static int directLatencyFor(int z, const MixerEngine::LatencyInfo& i) { return z - (i.li - i.extra) - i.kInput; }

    // 待たずに空回りしているか。機材の時計で動くので本来の 1.5 倍は超えない。重い処理だと空回りでも 3 倍までは届かない
    static bool isSpinning(uint64_t blocks, double seconds, double rate, int block)
    {
        return block > 0 && static_cast<double>(blocks) > seconds * rate / block * 1.5 + 20.0;
    }

    // 機材が音を受け取らなくなって、ほとんど回らないか（JUCE は 1 秒待っては 1 回呼ぶ）
    static bool isStarving(uint64_t blocks, double seconds, double rate, int block)
    {
        return block > 0 && static_cast<double>(blocks) < seconds * rate / block * 0.1;
    }

private:
    // 声に使っている録音デバイスとマイクの橋の先が同じになったら送らない。声がそれ自身を拾ってループする（0.31・B9）
    bool micLoopsNow() const
    {
        if (!wasapiActive_.load() || !settings_.micActive || settings_.micEndpoint.isEmpty())
            return false;
        return (settings_.wasapiInput.isNotEmpty() ? settings_.wasapiInput : micCapture_.connectedId()) == settings_.micEndpoint;
    }

    void watchMicLoop()
    {
        if (micLoopsNow() != micLooping_)
            applyExtraOutput();
    }

    // ほかのアプリが使っていて登録できなかったキーを試し直す。そのアプリを閉じれば効くようになる（0.31・C9）
    // 登録できなかった効果音のキーを、ほかの列のキーと重ならなければすぐ登録し直す。
    // セーブデータを切り替えると、前のセーブデータのミュートなどのキーがまだ持っている間に効果音のキーを登録するので、
    // 同じキーだと 15 秒後の試し直しまで鳴らなかった（v0.34 の検査 2 回目）

    // 録音機の記録と前の置き場。本当に録り始めてから覚える。先に書くと、断られたときに前のテープの置き場を忘れた（0.31・A9）
    void watchRecorder()
    {
        const bool recording = tape_.recordingStarted();
        if (recording && !recorderWasRecording_) {
            AppLog::instance().write("recorder started");
            const auto folder = tape_.tapeFile().getParentDirectory().getFullPathName();
            if (settings_.lastTapeFolder != folder) {
                settings_.lastTapeFolder = folder;
                saveSettings();
            }
        } else if (!recording && recorderWasRecording_) {
            AppLog::instance().write("recorder stopped");
        }
        recorderWasRecording_ = recording;
        const auto problem = tape_.view().problem;
        if (problem != recorderProblem_) {
            recorderProblem_ = problem;
            if (problem.isNotEmpty())
                AppLog::instance().write("recorder: " + problem);
        }
    }

    void updateObsState(double now)
    {
        const uint64_t beat = shared_.audio() != nullptr ? shared_.audio()->header.readerBeat.load(std::memory_order_relaxed) : 0;
        if (beat != lastReaderBeat_) {
            lastReaderBeat_ = beat;
            lastReaderChange_ = now;
        }
        obsConnected_ = now - lastReaderChange_ < 1.0;
    }

    void updateLoad()
    {
        const long long blocks = processedBlocks_.load(std::memory_order_relaxed);
        const double sum = processSum_.load(std::memory_order_relaxed);
        const long long deltaBlocks = blocks - lastLoadBlocks_;
        if (deltaBlocks >= 8 && blockMs_ > 0.0) {
            const double percent = (sum - lastLoadSum_) / static_cast<double>(deltaBlocks) / blockMs_ * 100.0;
            loadPercent_ += (percent - loadPercent_) * 0.25;
            lastLoadBlocks_ = blocks;
            lastLoadSum_ = sum;
        }
    }

    juce::String problem() const
    {
        if (stallProblem_.isNotEmpty())
            return stallProblem_;
        if (deviceProblem_.isNotEmpty())
            return deviceProblem_;
        if (wasapiActive_.load()) {
            switch (micCapture_.status()) {
                case PcCapture::Status::Missing: return ui::ja("マイク（録音デバイス）が見つかりません");
                case PcCapture::Status::InUse: return ui::ja("マイクを別のアプリが排他で使っています");
                case PcCapture::Status::Connected:
                case PcCapture::Status::NotSelected: break;
            }
        }
        // 初期値で動いているので、ここで選び直す前に知らせる
        if (settingsLocked_ || controller_.sessionLocked())
            return ui::ja("設定のファイルを開けなかったので保存を止めています。起動し直してください");
        // 「なし」のときは案内しない（仕様書 2.77）。WASAPI はいつも「なし」（2.80）
        if (device_ != nullptr && settings_.outChannel < 0 && !phonesOff())
            return ui::ja("ヘッドホンの出力を選んでください");
        // 同じ機材名でチャンネルが減ったとき（別の機材や高いレート）。何も出ないまま無音になっていた（0.31・B10）
        if (device_ != nullptr && !wasapiActive_.load() && deviceOutputs_ > 0 && settings_.outChannel + 1 >= deviceOutputs_ && !(settings_.outChannel == 0 && deviceOutputs_ == 1))
            return ui::ja("ヘッドホンの出力が機材にありません。選び直してください");
        const int voiceInputs = wasapiActive_.load() ? 2 : deviceInputs_;
        if (device_ != nullptr && voiceInputs > 0 && (settings_.voiceChannel >= voiceInputs || (engine_->params.voiceSplit.load() && settings_.voiceChannelRight >= voiceInputs)))
            return ui::ja("声の入力が機材にありません。マイクのトラックで選び直してください");
        if (micLooping_)
            return ui::ja("マイクとして送っている録音デバイスを声に使っています。声の入力を選び直してください");
        if (dropoutWarning_.showing())
            return ui::ja("音が途切れています。ASIO 設定でバッファを増やしてください");
        if (controller_.saveFailing() || settingsSaveFailed_)
            return ui::ja("設定を保存できません。ディスクの空きを確かめてください");
        return {};
    }

    // Windows の再生先の一覧を読む。読むのは選ぶ欄を開くときだけにする。定期的に読むと画面が固まり、
    // 機材によっては音の処理まで待たされることがある
    void readEndpoints()
    {
        const double t0 = PcCapture::qpcSeconds();
        endpointsRead_ = true;
        endpoints_ = PcCapture::listEndpoints();
        // セーブデータの再生先がつながったら戻す（仕様書 2.54）
        if (waitingPcSource_ && std::any_of(endpoints_.begin(), endpoints_.end(), [this](const PcCapture::Endpoint& e) { return e.id == waitingPcSource_->endpoint; })) {
            const auto source = *waitingPcSource_;
            applyPcSource(source);
        }
        AppLog::instance().write("endpoints read in " + juce::String((PcCapture::qpcSeconds() - t0) * 1000.0, 1) + " ms");
        if (settings_.okeEndpoint.isEmpty()) {
            // 最初は VB-CABLE があればそれを選ぶ。既定の再生先を選ぶと、直の音が聞こえたまま二重になる
            for (const auto& e : endpoints_)
                if (isVbCableInput(e.name)) {
                    settings_.okeEndpoint = e.id;
                    applyOkeEndpoint();   // ヘッドホンと同じ再生デバイスなら受け取らない（2 回目の検査 4）
                    break;
                }
        }
    }

    // --- 測定（仕様書 6.6） ---------------------------------------------------

    // WASAPI では機材の名前が変わらないので、測った値をマイクとヘッドホンの再生デバイスにも結びつける。
    // 前はマイクやヘッドホンを替えても前の値が残った（2026-11-08 の検査 3-2）
    juce::String wasapiKeyPart() const
    {
        if (!isWasapi())
            return {};
        // 0.31 で遅れの見込みが変わったので、前の版で測った値は使わない
        return "|v2|" + wasapiOpenedName_ + "|" + (settings_.wasapiInput.isNotEmpty() ? settings_.wasapiInput : micCapture_.connectedId());
    }

    juce::String measuredKey() const
    {
        return settings_.driver + "|" + juce::String(rate_) + "|" + juce::String(block_) + "|" + juce::String(settings_.voiceChannel) + "|" + juce::String(settings_.outChannel) + wasapiKeyPart();
    }

    int measuredForCurrent() const
    {
        const auto it = settings_.measured.find(measuredKey());
        return it != settings_.measured.end() ? it->second : 0;
    }

    void updateMeasure(double now)
    {
        if (measureStage_ == MeasureStage::Idle)
            return;
        if (directMeasuring_) {
            updateDirectMeasure(now);
            return;
        }
        if (measureStage_ == MeasureStage::Cutting && now - measureStartedAt_ > 0.05) {
            measure_.start();
            measureStage_ = MeasureStage::Playing;
        }
        if (measureStage_ == MeasureStage::Playing) {
            if (measure_.finished()) {
                measureStage_ = MeasureStage::Analyzing;
                engine_->params.measuring.store(false);
                if (analysis_.joinable())
                    analysis_.join();
                analysisDone_.store(false);
                analysis_ = std::thread([this] {
                    analysisResult_ = measure_.analyze();
                    analysisDone_.store(true);
                });
            } else if (now - measureStartedAt_ > LatencyMeasure::kTimeoutSeconds) {
                endMeasure();
                measureResult_ = ui::ja("時間切れで測れませんでした。何も変えていません");
            }
        }
        if (measureStage_ == MeasureStage::Analyzing && analysisDone_.load()) {
            measureStage_ = MeasureStage::Idle;
            measure_.acknowledge();
            if (!analysisResult_.ok) {
                measureResult_ = ui::ja("測れませんでした。ヘッドホンやイヤホンをもっとマイクに近づけて、もう一度試してください。何も変えていません");
                return;
            }
            const auto i = engine_->latencyInfo();
            const int k = analysisResult_.samples - (i.li + i.lo);
            settings_.measured[measuredKey()] = k;
            settings_.measuredAt[measuredKey()] = juce::Time::getCurrentTime().formatted("%Y-%m-%d");   // 仕様書 2.95
            measureOk_ = true;
            const auto trimNote = clearTrimAfterMeasure();
            saveSettings();
            engine_->params.measuredK.store(k);
            controller_.markDirty();
            measureResult_ = ui::ja("往復 ") + juce::String(analysisResult_.samples * 1000.0 / rate_, 1) + ui::ja(" ms・報告値との差 ") + juce::String(k * 1000.0 / rate_, 1) + " ms" + trimNote;
        }
    }

    void endMeasure()
    {
        measure_.cancel();
        directMeasure_.cancel();
        sweepPlayer_.stop();
        directMeasuring_ = false;
        capture_.setExcludeSelf(excludeSelfNow());
        capture_.setAppsPaused(false);
        engine_->params.measuring.store(false);
        measureStage_ = MeasureStage::Idle;
    }

    // 測ったら微調整は 0 へ戻す。残すと測った値にその分だけ足されて、「この値で揃えます」と出たのにずれたままになった（0.31 の検査）
    juce::String clearTrimAfterMeasure()
    {
        if (settings_.directTrimMs == 0.0)
            return {};
        settings_.directTrimMs = 0.0;
        updateDirectLatency();
        return ui::ja("。微調整は 0 に戻しました");
    }

    // デスクトップ音声を直接のときの「ずれを測る」（6.7・2.22）
    void updateDirectMeasure(double now)
    {
        // 受け取りをつなぎ直す分だけ待つ（WASAPI のとき）
        // 自分の音を除いて受け取っていたときも、測る間は受け取り直すので待つ（ヘッドホンが Windows の再生デバイスのとき・2 回目の検査 3）
        if (measureStage_ == MeasureStage::Cutting && now - measureStartedAt_ > (excludeSelfNow() || appsOnlyNow() ? 0.6 : 0.05)) {
            directMeasure_.start();
            sweepPlayer_.play(capture_.connectedId(), DirectMeasure::kLeadSeconds, [](double rate) { return DirectMeasure::makeSweep(rate); });
            measureStage_ = MeasureStage::Playing;
        }
        if (measureStage_ == MeasureStage::Playing) {
            if (sweepPlayer_.status() == SweepPlayer::Status::Failed) {
                endMeasure();
                measureResult_ = ui::ja("Windows の再生先にテスト音を流せませんでした。何も変えていません");
                return;
            }
            if (directMeasure_.finished()) {
                sweepPlayer_.stop();
                // 受け取りを戻すと Bp が変わるので、測った間の値を残す（WASAPI のとき）
                // 読み始めて 3 秒の間は Bp の値が決まりきっていないので、実際に読んでいる位置を残す（0.31 の検査）
                {
                    const double age = engine_->pcInput().readAgeSeconds();
                    directBpSnapshot_ = age >= 0.0 ? static_cast<int>(age * rate_ + 0.5) : engine_->pcInput().bufferedOutputSamples();
                }
                capture_.setExcludeSelf(excludeSelfNow());
                capture_.setAppsPaused(false);
                measureStage_ = MeasureStage::Analyzing;
                engine_->params.measuring.store(false);
                // 前の解析が終わるのを待ってから下ろす。逆だと前の結果を今の結果として読んだ（0.31・C12）
                if (analysis_.joinable())
                    analysis_.join();
                analysisDone_.store(false);
                analysis_ = std::thread([this] {
                    directResult_ = directMeasure_.analyze();
                    analysisDone_.store(true);
                });
            } else if (now - measureStartedAt_ > DirectMeasure::kTimeoutSeconds) {
                endMeasure();
                measureResult_ = ui::ja("時間切れで測れませんでした。何も変えていません");
                return;
            }
        }
        if (measureStage_ == MeasureStage::Analyzing && analysisDone_.load()) {
            measureStage_ = MeasureStage::Idle;
            directMeasure_.acknowledge();
            directMeasuring_ = false;
            const auto& r = directResult_;
            AppLog::instance().write("direct measure: pc lag " + juce::String(r.pc.lag) + " score " + juce::String(r.pc.score, 1) + ", mic lag " + juce::String(r.mic.lag) + " score " + juce::String(r.mic.score, 1));
            if (!r.pc.ok) {
                measureResult_ = ui::ja("PC の音にテスト音が届きませんでした。Windows の再生先を確かめてください。何も変えていません");
                return;
            }
            if (!r.mic.ok) {
                measureResult_ = ui::ja("マイクにテスト音が届きませんでした。ヘッドホンやイヤホンをもっとマイクに近づけて、もう一度試してください。何も変えていません");
                return;
            }
            const double offsetMs = r.offset() * 1000.0 / rate_;
            if (offsetMs < -50.0 || offsetMs > 1000.0) {
                measureResult_ = ui::ja("測った値（") + juce::String(offsetMs, 1) + ui::ja(" ms）がおかしいので使いません。何も変えていません");
                return;
            }
            // Windows の時刻から声として届くまで。本体が PC の音を読む時刻（Bp）は起動ごとに変わることがあるので足して残す
            // 音切れで増えた分は開き直すと戻るので、測った値に残さない
            const int z = r.offset() + (directBpSnapshot_ >= 0 ? directBpSnapshot_ : engine_->latencyInfo().bp) - engine_->latencyInfo().extra;
            settings_.directMeasured[directKey()] = z;
            settings_.directMeasuredAt[directKey()] = juce::Time::getCurrentTime().formatted("%Y-%m-%d");   // 仕様書 2.95
            measureOk_ = true;
            settings_.directMeasuredLi[directKey()] = engine_->latencyInfo().li - engine_->latencyInfo().extra;
            const auto trimNote = clearTrimAfterMeasure();
            saveSettings();
            updateDirectLatency();
            controller_.markDirty();
            measureResult_ = ui::ja("PC の音から声まで ") + juce::String(offsetMs, 1) + ui::ja(" ms でした。この値で揃えます") + trimNote;
        }
    }

    juce::File folder_;
    std::unique_ptr<MixerEngine> engine_ = std::make_unique<MixerEngine>();
    // BGM と効果音の大きさを揃える（仕様書 2.65）。測った値は設定のフォルダの loudness.xml
    LoudnessCache loudnessCache_{folder_.getChildFile("loudness.xml")};
    LoudnessScanner loudnessScanner_{loudnessCache_};
    BgmReader bgmReader_{engine_->bgm(), &engine_->params.bgmOneLoop,
                         [this](const juce::String& path, double waitSeconds) {
                             const auto r = waitSeconds > 0.0 ? loudnessScanner_.waitFor(path, waitSeconds) : loudnessScanner_.lookup(path);
                             return r.has_value() ? r->gain() : 1.0f;
                         },
                         &engine_->params.matchLoudness};
    TapeMachine tape_{engine_->tapeRing(), engine_->tapePlayer(), engine_->params.tapeTransport};
    bool discardTape_ = false;
    std::function<void(const juce::File&, bool)> revealForTest_;   // 録音のフォルダーのボタン（仕様書 2.67）
    int checkRun_ = 0;   // 音合わせの今の頼み（仕様書 2.66）
    int autoRun_ = -1;   // 最初の音量の測定の今の頼み（仕様書 2.113）
    MixerController::Songs lastSongs_{};
    PadBank padBank_{*engine_, &loudnessCache_};
    BgmReader::Status lastBgmStatus_ = BgmReader::Status::Empty;
    int lastBgmTransport_ = BgmPlayer::Stopped;
    bool lastOkeMuteLogged_ = false;
    bool lastBgmAutoLogged_ = false;
    std::array<bool, kMaxSends> lastSendMuteLogged_{};
    PluginHost host_;
    MixerController controller_;
    juce::File thisExe_;
    bool connectObs_ = true;
    bool micRelayAllowed_ = true;   // 確認用の起動（--data）は --mic を付けたときだけ（v0.34 の検査 2 回目・3 回目）
    Settings settings_;
    CrashMarker::LastRun lastRun_;

    std::unique_ptr<juce::AudioIODeviceType> asioType_;
    // WASAPI で動かすとき（仕様書 2.36）
    std::unique_ptr<juce::AudioIODeviceType> wasapiType_;
    PcInput micInput_;
    PcCapture micCapture_;
    std::atomic<bool> wasapiActive_{false};
    std::vector<float> micBufL_, micBufR_;
    juce::String wasapiOpenedName_;
    juce::StringArray wasapiOutputs_;
    std::vector<PcCapture::Endpoint> recordingEndpoints_;
    juce::String recordingDefault_;
    std::unique_ptr<juce::AudioIODevice> device_;
    SharedMapping shared_;
    // 声の入力の切り替え（音のスレッドだけが触る）。左・右・ステレオ
    int micLatencyBase_ = 0;   // 開くときに決める。音のスレッドは読むだけ
    // マイクを替える間は受け口の出口で絞る
    GainRamp micGate_;
    std::atomic<bool> micMuted_{false};
    // ヘッドホンの組を替える間は 10 ms で絞る（最終チェック 1 回目の A3）。画面のスレッドが hold を立て、音のスレッドが絞る
    GainRamp phonesGate_;
    std::atomic<bool> phonesHold_{false};
    double micUnmuteAt_ = 0.0;
    double lastSettingsRetry_ = 0.0;
    bool settingsLocked_ = false;   // 起動のときに settings.xml を開けなかった
    bool settingsReadable_ = false; // 今の settings.xml を最後まで読めたか書けた。読めないものは 1 つ前の保存へ写さない
    juce::int64 settingsSavedHash_ = 0;       // 最後に書けた中身（仕様書 2.124）
    juce::int64 settingsSubmittedHash_ = 0;   // 保存の係へ最後に渡した中身
    static constexpr double kMicSwitchSeconds = 0.25;   // 新しいマイクの音が届くまで
    static constexpr int kSaneMeasuredSamples = 1000000;   // 設定に残る測った値の上限（192 kHz で約 5 秒）
    int liveExtraAsio_ = -1;
    juce::String liveExtraEndpoint_;
    std::array<int, 3> voiceInputLive_{-2, -2, 0};
    std::array<int, 3> voiceInputBefore_{-1, -1, 0};
    InputCrossfade voiceFade_;
    std::vector<float> voiceFadeL_, voiceFadeR_, voiceFadeRight_;
    PcCapture capture_;
    // アプリ毎の選択の揺れを戻す（仕様書 2.83）
    PcCapture appsRef_;
    PcInput appsRefInput_;
    AppsLagMeter appsLag_;
    std::atomic<bool> appsRefLive_{false};
    std::vector<float> appsRefL_, appsRefR_;
    double appsRefSince_ = 0.0;
    double appsLastMeasure_ = 0.0;
    double appsLastDrift_ = 0.0;
    bool appsHaveLast_ = false;
    double appsPendingDrift_ = 0.0;
    double appsPendingSince_ = -1.0;
    double appsAppliedDrift_ = 0.0;
    PcAppsWatcher pcAppsWatcher_;
    std::array<std::unique_ptr<AppColumn>, kMaxSends> appColumns_;   // アプリの列（仕様書 2.114）
    // 音のスレッドが読むアプリの列の受け取り。列を消す前に null にして、読んでいる途中なら終わるまで待つ
    std::array<std::atomic<PcCapture*>, kMaxSends> appPull_{};
    std::array<std::atomic<bool>, kMaxSends> appPulling_{};
    std::array<double, kMaxSends> appDropAt_{};   // 外したアプリの列の受け取りを外す時刻（qpcSeconds）。0 なら待っていない
    // 別の入力の Windows の入力デバイス（仕様書 2.142）。置き場ごとに 1 つの受け取り。読み方はアプリの列と同じ
    std::array<std::unique_ptr<PcCapture>, kMaxSends> winColumns_;
    std::array<std::atomic<PcCapture*>, kMaxSends> winPull_{};
    std::array<std::atomic<bool>, kMaxSends> winPulling_{};
    std::array<double, kMaxSends> winDropAt_{};
    std::array<double, kMaxSends> winOpenAt_{};          // 替えた後に受け口の出口を開ける時刻（qpcSeconds）
    std::array<juce::String, kMaxSends> winApplied_;     // 受け取りに渡している ID。空なら受け取っていない
    std::array<WinBlock, kMaxSends> winBlocked_{};        // 受け取らない理由
    std::array<bool, kMaxSends> liveWindows_{};           // 音のスレッドが今読んでいる受け取り先が Windows の入力デバイスか
    std::vector<PcCapture::Endpoint> captureEndpoints_;   // Windows の入力デバイスの一覧。選ぶ欄を開くときだけ読む
    bool appsOnlyApplied_ = false;   // PC の音の受け取りに今渡しているアプリごとの形
    juce::String appDefaultEndpoint_;   // 「別の再生先」のときにアプリの列の揃え方を探す既定の再生デバイス
    std::map<juce::String, std::unique_ptr<PcAppEntry>> pcApps_;
    PcRender pcRender_;
    std::atomic<bool> extraToWindows_{false};
    std::vector<PhonesChoice> phonesChoices_;
    // 出力する場所（仕様書 2.62）。置き場ごとに 1 つ。Windows の再生デバイスを選んだ置き場だけ動かす
    std::array<PcRender, kMaxSends> routeRenders_;
    std::array<bool, kMaxSends> routeStarted_{};
    std::array<std::atomic<bool>, kMaxSends> routeWindows_{};
    std::array<std::atomic<int>, kMaxSends> routeAsioPlus1_{};   // ASIO の出力の 1 本目 + 1。0 なら ASIO へは出さない
    struct RouteApplied {
        juce::String endpoint;
        int asio = -1;
        bool device = false;
        bool bgm = false;   // ジュークボックスの列。音は BGM の経路
    };
    std::array<RouteApplied, kMaxSends> routeApplied_;
    std::array<PcRender::Status, kMaxSends> lastRouteStatus_{};
    struct SongHint {
        juce::String path;
        double at = -1.0;
        juce::String hint;   // 行の説明文に出す字。0.5 秒に 1 回だけ作る
    };
    std::array<SongHint, kJukeboxSongs> songHints_;   // BGM の行の大きさの覚え書き（v0.34 の検査 2 回目）
    std::array<bool, kMaxSends> slotLooping_{};   // PC の音の受け取りへ戻るので Windows へ出していない（v0.34 の検査 1 回目）
    double lastTargetCheck_ = 0.0;
    struct TargetChoice {
        juce::String endpoint;
        int asio = -1;
        juce::String name;
        bool keep = false;   // 見つからない今の出力
    };
    std::array<std::vector<TargetChoice>, kMaxSends> targetChoices_;
    // Windows のマイクとして送る（仕様書 8.5）
    MicRelayWriter micWriter_;
    std::atomic<bool> extraToMic_{false};
    int micDeviceRate_ = 0;
    std::vector<MicEndpoint> micChoices_;
    micendpoints::State micState_ = micendpoints::State::NotAttached;
    micendpoints::PartState micPart_ = micendpoints::PartState::Unknown;
    bool micPartChecked_ = false;
    int micCaptures_ = 0;
    double lastMicCheck_ = -100.0;
    bool micBusy_ = false;
    juce::String micNotice_;   // 済んだけれど伝えること。画面が takeMicNotice で読んで消す（最終チェック 1 回目の E3）
    std::atomic<int> extraAsioChannel_{-1};
    bool extraLooping_ = false;
    PcRender::Status lastExtraStatus_ = PcRender::Status::Off;
    std::vector<ExtraChoice> extraChoices_;
    std::vector<SlotChoice> slotChoices_;
    std::array<std::atomic<int>, kMaxSends> slotChannel_{};
    // 音のスレッドが今読んでいる受け取り先
    std::array<int, kMaxSends> liveSerial_{};
    std::array<int, kMaxSends> liveChannel_{};
    std::array<bool, kMaxSends> liveStereo_{};
    std::array<std::atomic<bool>, kMaxSends> slotStereo_{};
    GlobalHotkeys hotkey_;
    GlobalHotkeys padHotkeys_;
    juce::String padKeysApplied_;
    std::vector<std::pair<int, int>> padKeyTargets_;   // 登録した順の列と行
    bool hotkeysPaused_ = false;
    AudioWatchdog watchdog_;
    LatencyMeasure measure_;
    DirectMeasure directMeasure_;   // デスクトップ音声を直接のときの「ずれを測る」（2.22）
    SweepPlayer sweepPlayer_;
    bool directMeasuring_ = false;
    bool lastHeardDirect_ = false;   // 揃え方の形（仕様書 2.129）
    bool heardDirectKnown_ = false;

    double rate_ = 48000.0;
    int block_ = 256;
    double preparedRate_ = 0.0;
    int preparedBlock_ = 0;
    double blockMs_ = 0.0;
    std::vector<float> silence_, outL_, outR_;
    std::atomic<int> voiceChannel_{0};
    std::atomic<int> voiceChannelRight_{-1};
    std::atomic<bool> voiceStereo_{false};
    std::atomic<int> outChannel_{-1};
    std::atomic<bool> running_{false};
    std::atomic<long long> overruns_{0};
    std::atomic<bool> testSignal_{false};
    unsigned testNoise_ = 12345u;
    unsigned testPosition_ = 0u;
    bool wasSplit_ = false;
    int lastStampState_ = -1;
    DropoutWarning dropoutWarning_;
    // 音切れの数え方（仕様書 2.85）
    LateBlockMeter lateMeter_;                  // 音のスレッドだけ
    std::atomic<long long> lateBlocks_{0};      // 遅れがたまって追いつけなかった回
    long long driverDropouts_ = 0;              // ドライバーの知らせ（画面のスレッド）
    int lastDriverXruns_ = 0;
    bool driverReports_ = false;
    std::atomic<uint32_t> slowSerial_{0};       // 処理が長かった回の通し番号。下の値は音のスレッドが書く
    std::atomic<double> slowLastMs_{0.0}, slowLastPeriodMs_{0.0}, slowLastPluginMs_{0.0}, slowMostMs_{0.0}, slowMostPluginMs_{0.0};
    std::atomic<juce::uint32> slowLastRow_{0}, slowMostRow_{0};
    uint32_t slowSeen_ = 0;
    int slowLogged_ = 0;
    double slowSummaryAt_ = 0.0;
    uint32_t obsOverrunsAtOpen_ = 0;
    std::atomic<double> firstBlockAt_{0.0};
    int lastLoggedPlugins_ = -1;
    double deviceStartedAt_ = 0.0;
    bool firstBlockLogged_ = false;
    std::atomic<long long> processedBlocks_{0};
    std::atomic<double> processSum_{0.0};
    long long lastLoadBlocks_ = 0;
    double lastLoadSum_ = 0.0;
    double loadPercent_ = 0.0;

    uint64_t lastReaderBeat_ = 0;
    double lastReaderChange_ = -100.0;
    bool obsConnected_ = false;

    juce::String deviceProblem_, stallProblem_, stalledPlugin_;
    double lastOpenAttempt_ = 0.0;
    juce::String lastOpenError_;
    bool autoRetry_ = true;   // 開けなかったときに 2 秒おきに試し直すか
    bool startingHere_ = false;                // startDevice から動かしている間（最終チェック 1 回目の C5）
    std::atomic<bool> namesPending_{false};    // ASIO が自分で開き直した。画面のスレッドで端子の名前を確かめるまでヘッドホンと別の出力へ出さない
    long long blocksAtStart_ = 0;   // 使えるレートで動き出したときの processedBlocks_。0 Hz で開き直されたときに、動いていた機材かを見る（最終チェック 1 回目の C4）
    bool deviceLost_ = false;       // 動いていた ASIO の機材が抜けた。つなぎ直すまで「機材が見つかりません」で試し続ける
    double stallStartedAt_ = 0.0;
    bool started_ = false;
    bool down_ = false;
    bool useAsio_ = true;
    bool asioMarked_ = false;                  // ASIO を開く途中の印を書いている（仕様書 2.21）
    std::atomic<bool> unusableFormat_{false};  // 機材が使えないレートで動き出した。音の処理はしない
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

    std::vector<PcCapture::Endpoint> endpoints_;
    bool endpointsRead_ = false;
    double lastTimerAt_ = 0.0;

    PluginCatalog catalog_;
    std::thread scanThread_;
    // 1 本だけ調べ直す（仕様書 2.31）
    std::thread singleThread_;
    std::atomic<bool> singleRunning_{false}, singleCancel_{false};
    std::atomic<int> singleCount_{0};
    double singleStarted_ = 0.0;
    mutable std::mutex singleMutex_;   // 下の文字と scanNote_ を守る
    juce::String singleFile_, singleResult_, scanNote_, scanNoteFile_;
    bool singleFailed_ = false;
    // ミュートと内蔵リバーブのキー（仕様書 2.30）
    GlobalHotkeys muteHotkeys_;
    // マイクのミュートの 3 つのキーの重なり（仕様書 2.123）。キーのスレッドだけが触る
    struct MicMuteState {
        std::array<bool, kVoiceStrips> stream{}, other{};
    };
    ui::MicMuteGate micMuteGate_;
    MicMuteState micMuteBefore_;
    juce::String muteKeysApplied_;
    std::atomic<bool> hotkeyPressed_{false};
    juce::String lastMeasuredKey_;
    double wasapiCheckAt_ = 0.0;
    uint64_t wasapiCheckBlocks_ = 0;
    bool micLooping_ = false;
    bool micOpenFailureLogged_ = false;
    int directBpSnapshot_ = -1;
    int wasapiBadChecks_ = 0;
    bool resetTargetsOnStart_ = false;
    double retrySeconds_ = kRetrySeconds;
    bool scanWasRunning_ = false;
    bool retryingMoved_ = false;   // 動かした VST を読み直している途中（最終チェック 1 回目の B2）
    bool settingsSaveFailed_ = false;
    bool inControlPanel_ = false;
    bool reopenAfterPanel_ = false;
    double reopenAfterPanelRate_ = 0.0;
    int deviceInputs_ = 0, deviceOutputs_ = 0;
    // 上の ASIO の名前を覚えたときの番号（仕様書 2.146）。番号を選び直していれば名前を覚え直し、同じ番号なら名前で確かめる
    int outNameAt_ = -1, extraNameAt_ = -1, voiceNameAt_ = -1;
    juce::String switchNotice_;
    struct BackupNotice {
        juce::String save, text;
    };
    BackupNotice backupNotice_;   // 入れたバックアップで知らせること。そのセーブデータへ切り替えたときに出す（最終チェック 1 回目の D2）
    std::optional<MixerController::PcSource> waitingPcSource_;   // 見つからなかったセーブデータの再生先
    bool recorderWasRecording_ = false;
    juce::String recorderProblem_;
    bool bgmStartAfterBreak_ = false;
    std::vector<int> muteKeyIds_;
    std::atomic<bool> cancelScan_{false};
    std::atomic<bool> scanning_{false};
    std::atomic<int> scanDone_{0};
    std::atomic<int> scanTotal_{0};

    std::map<const VstSlot*, std::unique_ptr<VstWindow>> windows_;
    std::vector<const VstSlot*> hiddenWindows_;   // トレイにしまう間に隠した VST の窓（仕様書 2.37）
    // 試験ではスタートアップのフォルダーを UNL_TEST_STARTUP_FOLDER で別にする
    StartupShortcut startup_{juce::File(juce::SystemStats::getEnvironmentVariable("UNL_TEST_STARTUP_FOLDER", {}))};

    MeasureStage measureStage_ = MeasureStage::Idle;
    double measureStartedAt_ = 0.0;
    juce::String measureResult_;
    bool measureOk_ = false;   // 最後の測定で値を使えた（仕様書 2.95）
    std::thread analysis_;
    std::atomic<bool> analysisDone_{false};
    LatencyMeasure::Result analysisResult_;
    DirectMeasure::Result directResult_;
};

} // namespace unleashing
