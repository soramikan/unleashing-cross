// 録音機の本体（仕様書 2.49）。テープレコーダーのように 1 本だけ録って、ヘッドホンだけで聞き直す。編集はしない。
//
// 音のスレッドは TapeRing へ写すのと BgmPlayer から取り出すのだけをやる。ファイルに触るのは全部このスレッド。
// テープは一時ファイル（WAV・24 bit）。メモリにはためない。5 秒ごとに WAV の頭を書き直すので、落ちても次の起動で読める。
// 録っている途中でサンプルレートが変わったら止める。違うレートで録ったものはレートを変換して聞く。
#pragma once

#include <JuceHeader.h>
#include "Lang.h"

#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>

#include "../core/BgmPlayer.h"
#include "../core/TapeRing.h"
#include "../core/VariableResampler.h"
#include "AppFiles.h"

#if !JUCE_WINDOWS
#include <sys/stat.h>
#endif

namespace unleashing {

inline void AppLogLine(const juce::String& text) { AppLog::instance().write(text); }

class TapeMachine final : private juce::Thread {
public:
    enum State { Empty = 0, Stopped = 1, Recording = 2, Playing = 3 };

    struct View {
        int state = Empty;
        double position = 0.0;
        double length = 0.0;
        bool saved = false;
        bool gap = false;
        bool saving = false;
        double saveProgress = 0.0;
        juce::String problem;
    };

    static constexpr juce::int64 kMinFreeBytes = 200ll * 1024 * 1024;   // ここまで減ったら録音を止める。C ドライブを埋めない

    // 試験用：保存先のドライブの空きを差し替える（最終チェック 1 回目の E6）。空なら本物の空き
    std::function<juce::int64(const juce::File&)> freeBytesForTest;

    TapeMachine(TapeRing& ring, BgmPlayer& player, std::atomic<int>& transport) : juce::Thread("Unleashing Tape"), ring_(ring), player_(player), transport_(transport)
    {
        transport_.store(BgmPlayer::Paused);
    }

    ~TapeMachine() override { shutDown(); }

    // 動かし始める。前回が途中で終わっていて一時ファイルが残っていれば、そのテープを読める形にする。
    // lastTapeFolder は前回録った置き場。録った後で置き場を変えて落ちても、そのテープを見つける
    void start(const juce::File& folder, const juce::File& lastTapeFolder = {})
    {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            folder_ = folder;
            const auto tapeIn = [](const juce::File& directory) {
                const auto previous = directory.getChildFile(kPreviousFileName);
                return previous.existsAsFile() ? previous : directory.getChildFile(kFileName);
            };
            file_ = tapeIn(folder);
            if (lastTapeFolder != juce::File() && tapeIn(lastTapeFolder).existsAsFile())
                file_ = tapeIn(lastTapeFolder);
        }
        startThread(juce::Thread::Priority::normal);
    }

    // 録り終えて片付ける。保存していないテープは残して、次の起動で読めるようにする。discard なら消す
    void shutDown(bool discard = false)
    {
        if (saver_ != nullptr)
            saver_->stopThread(5000);
        saver_.reset();
        if (isThreadRunning()) {
            discardOnExit_.store(discard);
            signalThreadShouldExit();
            notify();
            stopThread(10000);
        }
    }

    // 次に録るテープの置き場。今のテープはそのまま
    void setFolder(const juce::File& folder)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        folder_ = folder;
    }

    // 機材が動き出したときに呼ぶ。止まっている間は 0
    void setDeviceRate(double rate)
    {
        deviceRate_.store(rate);
        notify();
    }

    // --- 画面の側 ---------------------------------------------------------------------

    View view() const
    {
        View v;
        v.state = state_.load();
        v.length = lengthSeconds_.load();
        v.position = positionNow();
        v.saved = saved_.load();
        v.gap = gap_.load();
        v.saving = saver_ != nullptr && saving_.load();
        v.saveProgress = saveProgress_.load();
        const std::lock_guard<std::mutex> lock(mutex_);
        // 理由は少しの間だけ出す。ずっと出すと、未保存や欠けの表示を隠す（0.31・C3）
        if (juce::Time::getMillisecondCounter() - problemAt_ < kProblemShownMs)
            v.problem = problem_;
        return v;
    }

    // 閉じる前に聞く必要があるか
    bool hasUnsaved() const
    {
        const int s = state_.load();
        // 保存している途中で閉じると、その保存は残らない
        return s == Recording || (s != Empty && (saving_.load() || !saved_.load()) && lengthSeconds_.load() > 0.0);
    }

    // 新しく録り始める。前のテープは消える。消してよいかは画面の側で聞く。できなかったら理由を返す
    juce::String record()
    {
        if (state_.load() == Recording)
            return {};
        if (saving_.load())
            return lang::tr("保存が終わってから録ってください");
        if (deviceRate_.load() <= 0.0) {
            const auto text = lang::tr("機材が動いていないので録れません");
            setProblem(text);
            return text;
        }
        setProblem({});
        transport_.store(BgmPlayer::Paused);
        // 録れなかったときは前のテープの表示へ戻す
        savedBefore_.store(saved_.load());
        gapBefore_.store(gap_.load());
        positionBefore_.store(positionNow());
        // 画面はすぐ変える。ファイルを作るのはスレッドの側。状態を先に書いてから頼む（断るのはスレッドの側なので、後から上書きしない）
        lengthSeconds_.store(0.0);
        saved_.store(false);
        gap_.store(false);
        state_.store(Recording);
        stopWanted_.store(false);
        recordWanted_.store(true);
        notify();
        return {};
    }

    // 今の録音を捨てる。保存したファイルは消えない（仕様書 2.54）
    void discard()
    {
        const int s = state_.load();
        if ((s != Stopped && s != Playing) || saving_.load())
            return;
        transport_.store(BgmPlayer::Paused);
        setProblem({});
        lengthSeconds_.store(0.0);
        saved_.store(false);
        gap_.store(false);
        state_.store(Empty);
        discardWanted_.store(true);
        notify();
    }

    void stop()
    {
        const int s = state_.load();
        if (s == Recording) {
            stopWanted_.store(true);
            notify();
        } else if (s == Playing) {
            transport_.store(BgmPlayer::Paused);
            state_.store(Stopped);
        }
    }

    // 再生と停止を切り替える。最後まで聞いた後は頭から
    void togglePlay()
    {
        const int s = state_.load();
        if (s == Playing) {
            stop();
        } else if (s == Stopped && lengthSeconds_.load() > 0.0) {
            setProblem({});
            if (positionNow() >= lengthSeconds_.load() - 0.02)
                seekTo(0.0);
            transport_.store(BgmPlayer::Playing);
            state_.store(Playing);
            notify();
        }
    }

    void seek(double seconds)
    {
        const int s = state_.load();
        if (s == Stopped || s == Playing)
            seekTo(positionNow() + seconds);
    }

    // 選んだ場所へ写す。すぐ戻る。終わったら view().saved が true になる。失敗の理由は view().problem
    void save(const juce::File& target)
    {
        const int s = state_.load();
        if (s == Empty || s == Recording || saving_.load())
            return;
        juce::File source;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            source = file_;
        }
        // 一時ファイルそのものへ保存すると、終わるときや次の録音で消える
        if (target == source) {
            setProblem(lang::tr("録音の一時ファイルと同じ場所には保存できません"));
            return;
        }
        // 写す前に保存先の空きを見る。テープの大きさと余裕（録音と同じ kMinFreeBytes）より少なければ写さない。
        // 前は書けなくなるまで写したので、保存先のドライブ（多くは C:）の空きを 0 にした（最終チェック 1 回目の E6）
        if (const auto freeBytes = freeBytesOn(target); freeBytes >= 0 && freeBytes < source.getSize() + kMinFreeBytes) {
            setProblem(lang::tr("空きが足りないので保存できませんでした"));
            return;
        }
        setProblem({});
        saving_.store(true);
        saveProgress_.store(0.0);
        saver_ = std::make_unique<Saver>(*this, source, target);
        saver_->startThread(juce::Thread::Priority::low);
    }

    juce::File tapeFile() const
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return file_;
    }

    // 本当に録っているか。record() の後でも、断られると false のまま
    bool recordingStarted() const { return ring_.enabled.load(); }

    // WAV の頭の長さを、ファイルにある音の長さに合わせる。入っている音のフレーム数を返す。WAV でなければ −1。
    // 書き込みに失敗したときや途中で落ちたときは頭と中身がずれる。頭の方が長いと JUCE は 0 サンプルと読むので、
    // このままではテープが消えてしまう。頭の方が短いときは、書けていた最後の分まで取り戻せる。
    // 中身は 1 バイトも動かさず、頭の決まった場所の数字だけを書き換える（空きがなくても書ける）
    static juce::int64 repairHeader(const juce::File& file)
    {
        const auto name = [](const char* text) { return static_cast<int>(juce::ByteOrder::littleEndianInt(text)); };
        const auto total = file.getSize();
        juce::int64 dataStart = -1, ds64At = -1, shownData = -1;
        int frameBytes = 0;
        bool rf64 = false;
        {
            juce::FileInputStream in(file);
            if (!in.openedOk())
                return -1;
            const int first = in.readInt();
            in.readInt();
            rf64 = first == name("RF64");
            if ((!rf64 && first != name("RIFF")) || in.readInt() != name("WAVE"))
                return -1;
            juce::int64 at = 12;
            while (at + 8 <= total) {
                in.setPosition(at);
                const int id = in.readInt();
                const auto length = static_cast<juce::uint32>(in.readInt());
                if (id == name("data")) {
                    dataStart = at + 8;
                    if (!rf64)
                        shownData = length;
                    break;
                }
                if (id == name("ds64")) {
                    ds64At = at + 8;
                    in.readInt64();
                    shownData = in.readInt64();
                } else if (id == name("fmt ")) {
                    in.skipNextBytes(12);
                    frameBytes = static_cast<int>(static_cast<unsigned short>(in.readShort()));
                }
                at += 8 + static_cast<juce::int64>(length) + static_cast<juce::int64>(length & 1u);
            }
        }
        if (dataStart < 0 || frameBytes <= 0 || (rf64 && ds64At < 0))
            return -1;
        juce::int64 data = juce::jmax<juce::int64>(0, total - dataStart);
        if (!rf64)
            data = juce::jmin<juce::int64>(data, 0xFFFFFFFFll - dataStart);   // RIFF の頭で書ける分まで
        const auto frames = data / frameBytes;
        data = frames * frameBytes;
        if (data == shownData)
            return frames;
        const auto riff = dataStart - 8 + data;
        juce::FileOutputStream out(file);
        if (!out.openedOk())
            return -1;
        if (rf64) {
            out.setPosition(ds64At);
            out.writeInt64(riff);
            out.writeInt64(data);
        } else {
            out.setPosition(4);
            out.writeInt(static_cast<int>(static_cast<juce::uint32>(riff)));
            out.setPosition(dataStart - 4);
            out.writeInt(static_cast<int>(static_cast<juce::uint32>(data)));
        }
        out.flush();
        return out.getStatus().wasOk() ? frames : -1;
    }

private:
    static constexpr const char* kFileName = "unleashing-tape.wav";
    static constexpr const char* kPreviousFileName = "unleashing-tape.previous.wav";
    static constexpr int kChunk = 8192;
    static constexpr double kAheadSeconds = 1.0;
    static constexpr int kKeepFree = 16384;
    static constexpr juce::uint32 kProblemShownMs = 15000;
    static constexpr juce::int64 kSaveCheckBytes = 4ll * 1024 * 1024;   // 保存で写す間に空きを見る間隔（最終チェック 1 回目の E6）

    static bool sameVolume(const juce::File& oldFile, const juce::File& destinationFolder)
    {
#if JUCE_WINDOWS
        wchar_t oldVolume[MAX_PATH], destinationVolume[MAX_PATH];
        return GetVolumePathNameW(oldFile.getFullPathName().toWideCharPointer(), oldVolume, MAX_PATH)
            && GetVolumePathNameW(destinationFolder.getFullPathName().toWideCharPointer(), destinationVolume, MAX_PATH)
            && CompareStringOrdinal(oldVolume, -1, destinationVolume, -1, TRUE) == CSTR_EQUAL;
#else
        struct stat oldStat{}, destinationStat{};
        return stat(oldFile.getFullPathName().toRawUTF8(), &oldStat) == 0
            && stat(destinationFolder.getFullPathName().toRawUTF8(), &destinationStat) == 0
            && oldStat.st_dev == destinationStat.st_dev;
#endif
    }

    // そのファイルを置くドライブの、このユーザーが使える空き。読めなければ −1。
    // そのときは写してみて、書けなければ今までどおり「保存できませんでした。空きと場所を確かめてください」を出す
    juce::int64 freeBytesOn(const juce::File& file) const
    {
        if (freeBytesForTest)
            return freeBytesForTest(file);
#if JUCE_WINDOWS
        auto folder = file.getParentDirectory().getFullPathName();
        if (!folder.endsWithChar('\\'))
            folder << '\\';   // ネットワークの場所は最後に「\」が要る
        ULARGE_INTEGER available{};
        return GetDiskFreeSpaceExW(folder.toWideCharPointer(), &available, nullptr, nullptr) ? static_cast<juce::int64>(available.QuadPart) : -1;
#else
        return file.getParentDirectory().getBytesFreeOnVolume();
#endif
    }

    class Saver final : public juce::Thread {
    public:
        Saver(TapeMachine& owner, juce::File source, juce::File target) : juce::Thread("Unleashing Tape Save"), owner_(owner), source_(std::move(source)), target_(std::move(target)) {}
        ~Saver() override { stopThread(5000); }

        void run() override
        {
            const auto partial = target_.getSiblingFile(target_.getFileName() + ".part");
            partial.deleteFile();
            // 消せないまま開くと、FileOutputStream は前の中身の後ろへ足してしまう
            bool ok = !partial.existsAsFile();
            bool lowSpace = false;
            if (ok) {
                juce::FileInputStream in(source_);
                juce::FileOutputStream out(partial);
                ok = in.openedOk() && out.openedOk();
                if (ok) {
                    juce::HeapBlock<char> block(1 << 20);
                    const auto total = juce::jmax<juce::int64>(1, in.getTotalLength());
                    juce::int64 done = 0, nextCheck = 0;
                    while (ok && !threadShouldExit() && !in.isExhausted()) {
                        // 写している間も数 MB ごとに空きを見る。ほかのアプリが使って余裕を切ったら止めて、書きかけを消す（最終チェック 1 回目の E6）
                        if (done >= nextCheck) {
                            nextCheck = done + kSaveCheckBytes;
                            if (const auto freeBytes = owner_.freeBytesOn(partial); freeBytes >= 0 && freeBytes < kMinFreeBytes) {
                                lowSpace = true;
                                ok = false;
                                break;
                            }
                        }
                        const int got = in.read(block.get(), 1 << 20);
                        if (got <= 0)
                            break;
                        ok = out.write(block.get(), static_cast<size_t>(got));
                        done += got;
                        owner_.saveProgress_.store(static_cast<double>(done) / static_cast<double>(total));
                    }
                    out.flush();
                    ok = ok && !threadShouldExit() && done == in.getTotalLength() && out.getStatus().wasOk();
                }
            }
            // 全部写せてから名前を付ける。途中で切れたファイルを本物の名前で残さない
            // 消してから名前を付けると、ウイルス対策などで失敗したときに前の保存まで消えた（0.31 の検査）。置き換えは 1 回で試し直す
            if (ok)
                ok = replaceFileWith(partial, target_);
            if (!ok)
                partial.deleteFile();
            if (ok)
                owner_.saved_.store(true);
            else if (!threadShouldExit())
                owner_.setProblem(lowSpace ? lang::tr("空きが足りないので保存できませんでした") : lang::tr("保存できませんでした。空きと場所を確かめてください"));
            owner_.saving_.store(false);
        }

    private:
        TapeMachine& owner_;
        juce::File source_, target_;
    };

    void setProblem(const juce::String& text)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        problem_ = text;
        problemAt_ = juce::Time::getMillisecondCounter();
    }

    // 今聞いている位置（秒）
    double positionNow() const
    {
        const double wanted = pendingSeek_.load();
        if (wanted >= 0.0)
            return wanted;
        const int s = state_.load();
        if (s == Recording)
            return lengthSeconds_.load();
        const double rate = feedRate_.load();
        const long long moved = rate > 0.0 ? player_.readPosition() - baseRead_.load() : 0;
        const double at = baseSeconds_.load() + (moved > 0 ? static_cast<double>(moved) / rate : 0.0);
        return juce::jmin(at, lengthSeconds_.load());
    }

    void seekTo(double seconds)
    {
        pendingSeek_.store(juce::jlimit(0.0, lengthSeconds_.load(), seconds));
        notify();
    }

    void run() override
    {
        openLeftover();
        double usedRate = 0.0;
        juce::uint32 lastCheck = juce::Time::getMillisecondCounter();
        while (!threadShouldExit()) {
            if (discardWanted_.exchange(false))
                discardTape();
            // ● の後に ■ が届いていても、この順なら録って止める形になる。逆だと録音だけが見えないまま残る
            if (recordWanted_.exchange(false))
                beginRecording();
            if (stopWanted_.exchange(false))
                finishRecording();

            const double rate = deviceRate_.load();
            if (writer_ != nullptr) {
                // 録っている途中でレートが変わったら、そこまでを 1 本にする。1 本の中でレートは変えない
                if (rate > 0.0 && rate != tapeRate_) {
                    finishRecording();
                    setProblem(lang::tr("サンプルレートが変わったので録音を止めました"));
                } else {
                    // 機材を開き直している間の音は録れない。録音は続くが時間が飛ぶので印を出す
                    if (rate <= 0.0) {
                        deviceStopped_ = true;
                    } else if (deviceStopped_) {
                        deviceStopped_ = false;
                        gap_.store(true);
                    }
                    drainRing();
                    const auto now = juce::Time::getMillisecondCounter();
                    // 書けなくて drainRing が止めたときは writer_ が空
                    if (writer_ != nullptr && now - lastCheck >= 5000) {
                        lastCheck = now;
                        writer_->flush();   // 落ちても読めるように WAV の頭を書き直す
                        if (file_.getBytesFreeOnVolume() < kMinFreeBytes) {
                            finishRecording();
                            setProblem(lang::tr("ディスクの空きが少ないので録音を止めました"));
                        }
                    }
                }
            } else if (reader_ != nullptr) {
                if (rate != usedRate) {
                    usedRate = rate;
                    if (rate > 0.0)
                        moveTo(positionNow());
                }
                if (double target = pendingSeek_.load(); target >= 0.0) {
                    moveTo(target);
                    // moveTo の間に次の ◀◀ ▶▶ が来ていたら残す
                    pendingSeek_.compare_exchange_strong(target, -1.0);
                }
                if (feed())
                    continue;   // 足りない間は待たずに続きを読む
                // 最後まで聞いた。同じ瞬間に ● を押されていたら録音の状態を上書きしない
                if (fileDone_ && player_.buffered() <= 0) {
                    int playing = Playing;
                    if (state_.compare_exchange_strong(playing, Stopped))
                        transport_.store(BgmPlayer::Paused);
                }
            } else if (int playing = Playing; state_.compare_exchange_strong(playing, Stopped)) {
                // ファイルを開けなかったテープ（保存はできる）
                transport_.store(BgmPlayer::Paused);
                setProblem(lang::tr("録音のファイルを読めませんでした"));
            } else if (keepFile_ && state_.load() == Empty) {
                // 開けなかったテープは少しずつ試し直す。ウイルス対策が離せばそのまま使える（0.31）
                retryKeptTape();
            }
            wait(writer_ != nullptr ? 40 : 20);
        }
        if (writer_ != nullptr)
            finishRecording();
        ring_.enabled.store(false);
        reader_.reset();
        // 開けなかったテープは残す。次の起動でまた試す
        if (discardOnExit_.load() || (!keepFile_ && (saved_.load() || lengthSeconds_.load() <= 0.0)))
            file_.deleteFile();
    }

    void retryKeptTape()
    {
        const auto now = juce::Time::getMillisecondCounter();
        if (now - lastKeptTry_ < 2000)
            return;
        lastKeptTry_ = now;
        if (!file_.existsAsFile()) {
            keepFile_ = false;
            return;
        }
        const auto frames = repairHeader(file_);
        if (frames > 0 && openReader() && lengthSeconds_.load() > 0.0) {
            int empty = Empty;
            if (state_.compare_exchange_strong(empty, Stopped)) {
                keepFile_ = false;
                setProblem({});
                AppLogLine("the kept tape can be opened now");
            }
        } else {
            reader_.reset();
            lengthSeconds_.store(0.0);
        }
    }

    void discardTape()
    {
        player_.flush();
        player_.hasAudio.store(false);
        reader_.reset();
        // ウイルス対策などが閉じた直後のファイルを掴んでいることがある
        discardFailed_ = !file_.deleteFile();
        for (int attempt = 0; attempt < 5 && discardFailed_; ++attempt) {
            juce::Thread::sleep(100);
            discardFailed_ = !file_.deleteFile();
        }
        if (discardFailed_)
            AppLogLine("the discarded tape could not be deleted: " + file_.getFullPathName());
        pendingSeek_.store(-1.0);
        baseSeconds_.store(0.0);
        keepFile_ = false;
        fileDone_ = false;
    }

    // 前回が途中で終わったときのテープ
    void openLeftover()
    {
        if (state_.load() != Empty || !file_.existsAsFile())
            return;
        const auto frames = repairHeader(file_);
        if (frames == 0) {
            // 音が入っていない
            file_.deleteFile();
            return;
        }
        // ウイルス対策などが少しの間だけ掴んでいることがある。開けないだけなら消さない（0.31・A8）
        bool opened = openReader();
        for (int attempt = 0; attempt < 3 && !opened; ++attempt) {
            juce::Thread::sleep(200);
            opened = openReader();
        }
        if (opened && lengthSeconds_.load() > 0.0) {
            int empty = Empty;
            state_.compare_exchange_strong(empty, Stopped);
        } else {
            reader_.reset();
            lengthSeconds_.store(0.0);
            keepFile_ = true;
            setProblem(lang::tr("前回の録音を開けませんでした。ファイルは残しています"));
            AppLogLine("leftover tape could not be opened, kept: " + file_.getFullPathName());
        }
    }

    void beginRecording()
    {
        const double rate = deviceRate_.load();
        juce::File folder, oldFile;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            folder = folder_;
            oldFile = file_;
        }
        const auto newFile = folder.getChildFile(kFileName);
        // 録れないときは前のテープを残す。確かめ終わるまで消さない
        const auto refuse = [&](const char* text) {
            setProblem(lang::tr(text));
            // 捨てたテープは読み直さない。消せなかっただけで、人は捨てた（0.31 の検査）
            if (reader_ == nullptr && oldFile.existsAsFile()) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    file_ = oldFile;
                }
                if (!discardFailed_ && openReader())
                    moveTo(positionBefore_.load());
            }
            if (reader_ != nullptr) {
                lengthSeconds_.store(static_cast<double>(reader_->lengthInSamples) / reader_->sampleRate);
                saved_.store(savedBefore_.load());
                gap_.store(gapBefore_.load());
                state_.store(Stopped);
            } else {
                // 前のファイルがあるのに開けないときは残す
                keepFile_ = !discardFailed_ && oldFile.existsAsFile();
                lengthSeconds_.store(0.0);
                state_.store(Empty);
            }
        };
        if (rate <= 0.0) {
            refuse("機材が動いていないので録れません");
            return;
        }
        folder.createDirectory();
        if (!folder.isDirectory()) {
            refuse("録音の一時ファイルの置き場を作れませんでした");
            return;
        }
        // 前のテープを消せば空く分も数える
        auto freeBytes = freeBytesOn(newFile);
        if (freeBytes >= 0 && !keepFile_ && oldFile.existsAsFile() && sameVolume(oldFile, folder))
            freeBytes += oldFile.getSize();
        if (freeBytes < kMinFreeBytes) {
            refuse("ディスクの空きが少ないので録れません");
            return;
        }
        if (newFile.isDirectory()) {
            refuse("録音の一時ファイルを作れませんでした");
            return;
        }

        const auto parked = folder.getChildFile(kPreviousFileName);
        const bool replaceCurrent = newFile == oldFile && oldFile.existsAsFile();
        if (replaceCurrent) {
            reader_.reset();
            if (parked.exists() || !replaceFileWith(oldFile, parked)) {
                refuse("前の録音のファイルを動かせませんでした");
                return;
            }
            oldFile = parked;
        } else if (newFile.existsAsFile() && !newFile.deleteFile()) {
            refuse("前の録音のファイルを消せませんでした");
            return;
        }

        auto stream = std::make_unique<juce::FileOutputStream>(newFile);
        const auto restorePrevious = [&] {
            writer_.reset();
            if (newFile.existsAsFile())
                newFile.deleteFile();
            if (replaceCurrent && replaceFileWith(parked, newFile))
                oldFile = newFile;
            refuse("録音の一時ファイルを作れませんでした");
        };
        if (!stream->openedOk()) {
            stream.reset();
            restorePrevious();
            return;
        }
        auto* fileStream = stream.get();
        juce::WavAudioFormat wav;
        auto options = juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24);
        std::unique_ptr<juce::OutputStream> out(std::move(stream));
        writer_ = wav.createWriterFor(out, options);
        if (writer_ != nullptr)
            fileStream->flush();
        if (writer_ == nullptr || fileStream->getStatus().failed()) {
            out.reset();
            restorePrevious();
            return;
        }

        reader_.reset();
        if (oldFile != newFile && oldFile.existsAsFile()) {
            if (keepFile_) {
                const auto kept = oldFile.getSiblingFile("unleashing-tape-kept.wav").getNonexistentSibling(true);
                if (!replaceFileWith(oldFile, kept)) {
                    restorePrevious();
                    return;
                }
                AppLogLine("the tape that could not be opened was kept as " + kept.getFullPathName());
            } else if (!oldFile.deleteFile()) {
                restorePrevious();
                return;
            }
        }
        discardFailed_ = false;
        transport_.store(BgmPlayer::Paused);
        player_.flush();
        player_.hasAudio.store(false);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            file_ = newFile;
        }
        tapeRate_ = rate;
        written_ = 0;
        deviceStopped_ = false;
        keepFile_ = false;
        droppedAtStart_ = ring_.dropped();
        block_.setSize(2, kChunk, false, false, true);
        pendingSeek_.store(-1.0);
        ring_.discardPending();
        ring_.enabled.store(true);
        baseSeconds_.store(0.0);
        state_.store(Recording);
    }

    // 箱の音をファイルへ書く
    void drainRing()
    {
        while (writer_ != nullptr) {
            const int got = ring_.pop(block_.getWritePointer(0), block_.getWritePointer(1), kChunk);
            if (got <= 0)
                break;
            const float* const channels[2] = {block_.getReadPointer(0), block_.getReadPointer(1)};
            if (!writer_->writeFromFloatArrays(channels, 2, got)) {
                finishRecording();
                setProblem(lang::tr("書き込めないので録音を止めました"));
                return;
            }
            written_ += got;
            lengthSeconds_.store(static_cast<double>(written_) / tapeRate_);
        }
        if (ring_.dropped() != droppedAtStart_)
            gap_.store(true);
    }

    void finishRecording()
    {
        if (writer_ == nullptr) {
            // ファイルを作る前に止めた
            if (state_.load() == Recording)
                state_.store(Empty);
            return;
        }
        ring_.enabled.store(false);
        // 音のスレッドが入れている途中の分まで取りきる。notify で早く起きないように sleep
        juce::Thread::sleep(30);
        auto* keep = writer_.get();
        drainOnly(keep);
        writer_.reset();   // WAV の頭を書いて閉じる
        // 書けなかった分があると頭の長さがずれる。書けた分だけのテープにする
        const auto frames = written_ > 0 ? repairHeader(file_) : juce::int64(0);
        if (frames == 0 || !file_.existsAsFile()) {
            file_.deleteFile();
            lengthSeconds_.store(0.0);
            state_.store(Empty);
            return;
        }
        // ウイルス対策などが少しの間だけ掴んでいることがある。開けなくてもテープは消さない。保存はできて、次の起動でも読める
        bool opened = openReader();
        for (int attempt = 0; attempt < 3 && !opened; ++attempt) {
            juce::Thread::sleep(100);
            opened = openReader();
        }
        if (!opened)
            setProblem(lang::tr("録音のファイルを開けませんでした。保存はできます"));
        state_.store(Stopped);
    }

    void drainOnly(juce::AudioFormatWriter* writer)
    {
        for (;;) {
            const int got = ring_.pop(block_.getWritePointer(0), block_.getWritePointer(1), kChunk);
            if (got <= 0)
                break;
            const float* const channels[2] = {block_.getReadPointer(0), block_.getReadPointer(1)};
            if (!writer->writeFromFloatArrays(channels, 2, got))
                break;
            written_ += got;
        }
        if (tapeRate_ > 0.0)
            lengthSeconds_.store(static_cast<double>(written_) / tapeRate_);
        if (ring_.dropped() != droppedAtStart_)
            gap_.store(true);
    }

    bool openReader()
    {
        juce::WavAudioFormat wav;
        reader_.reset(wav.createReaderFor(new juce::FileInputStream(file_), true));
        // 自分の録音だけを読むが、壊れた頭のとんでもないレートは読まない（最終チェック 1 回目の C7。BGM と同じ範囲）
        if (reader_ == nullptr || reader_->lengthInSamples <= 0 || reader_->sampleRate < 8000.0 || reader_->sampleRate > 768000.0 || reader_->numChannels < 1) {
            reader_.reset();
            return false;
        }
        lengthSeconds_.store(static_cast<double>(reader_->lengthInSamples) / reader_->sampleRate);
        player_.hasAudio.store(true);
        moveTo(0.0);
        return true;
    }

    // ここから読み直す。今の音を捨てる
    void moveTo(double seconds)
    {
        const double rate = deviceRate_.load();
        if (reader_ == nullptr)
            return;
        const double fileRate = reader_->sampleRate;
        position_ = juce::jlimit<juce::int64>(0, reader_->lengthInSamples, static_cast<juce::int64>(std::llround(seconds * fileRate)));
        fileDone_ = false;
        player_.flush();
        // flush の印がこの位置の頭になる。読み終わった長さはここから数える
        baseRead_.store(player_.writePosition());
        baseSeconds_.store(static_cast<double>(position_) / fileRate);
        feedRate_.store(rate);
        prepareConversion(fileRate, rate);
    }

    void prepareConversion(double fileRate, double rate)
    {
        resampling_ = rate > 0.0 && fileRate != rate;
        step_ = rate > 0.0 ? fileRate / rate : 1.0;
        maxOut_ = resampling_ ? static_cast<int>(std::ceil(kChunk / step_)) + 8 : kChunk;
        block_.setSize(2, kChunk, false, false, true);
        if (resampling_) {
            // 下げるときは折り返しが出ないように帯域も下げて、その分だけタップを増やす（BgmReader と同じ）
            VariableResampler::Config config;
            const int stretch = juce::jmax(1, static_cast<int>(std::ceil(step_)));
            config.taps = 64 * stretch;
            config.cutoff = 0.92 / juce::jmax(1.0, step_);
            config.channels = 2;
            resampler_ = std::make_unique<VariableResampler>();
            resampler_->prepare(config);
            made_.setSize(2, maxOut_, false, false, true);
        } else {
            resampler_.reset();
        }
    }

    // 少し読んで入れる。もっと入れられるなら true
    bool feed()
    {
        const double rate = deviceRate_.load();
        if (reader_ == nullptr || rate <= 0.0 || fileDone_)
            return false;
        const int target = juce::jmin(juce::roundToInt(kAheadSeconds * rate), BgmPlayer::kCapacity - kKeepFree);
        if (player_.buffered() >= target || player_.freeFrames() < maxOut_)
            return false;
        const int frames = static_cast<int>(juce::jmin<juce::int64>(kChunk, reader_->lengthInSamples - position_));
        if (frames <= 0) {
            finishConversion();
            fileDone_ = true;
            return false;
        }
        if (!reader_->read(&block_, 0, frames, position_, true, true)) {
            fileDone_ = true;
            setProblem(lang::tr("録音のファイルを読めませんでした"));
            return false;
        }
        position_ += frames;
        if (!resampling_) {
            player_.push(block_.getReadPointer(0), block_.getReadPointer(1), frames);
            return true;
        }
        const float* const in[2] = {block_.getReadPointer(0), block_.getReadPointer(1)};
        resampler_->push(in, frames);
        float* const out[2] = {made_.getWritePointer(0), made_.getWritePointer(1)};
        const int made = resampler_->pull(out, maxOut_, step_);
        if (made > 0)
            player_.push(out[0], out[1], made);
        return true;
    }

    // 変換の途中に残っている最後の分を出す
    void finishConversion()
    {
        if (!resampling_ || resampler_ == nullptr)
            return;
        const double remaining = resampler_->available();
        if (remaining <= 0.0)
            return;
        const int pad = juce::jmin(kChunk, static_cast<int>(resampler_->groupDelay()) + 4);
        block_.clear(0, pad);
        const float* const in[2] = {block_.getReadPointer(0), block_.getReadPointer(1)};
        resampler_->push(in, pad);
        float* const out[2] = {made_.getWritePointer(0), made_.getWritePointer(1)};
        const int made = resampler_->pull(out, juce::jmin(maxOut_, static_cast<int>(std::floor(remaining / step_))), step_);
        if (made > 0 && player_.freeFrames() >= made)
            player_.push(out[0], out[1], made);
    }

    TapeRing& ring_;
    BgmPlayer& player_;
    std::atomic<int>& transport_;

    mutable std::mutex mutex_;
    juce::File folder_, file_;
    juce::String problem_;
    juce::uint32 problemAt_ = 0;

    std::atomic<int> state_{Empty};
    std::atomic<double> lengthSeconds_{0.0};
    std::atomic<double> baseSeconds_{0.0};
    std::atomic<long long> baseRead_{0};
    std::atomic<double> feedRate_{0.0};
    std::atomic<double> deviceRate_{0.0};
    std::atomic<double> pendingSeek_{-1.0};
    std::atomic<bool> saved_{false};
    std::atomic<bool> gap_{false};
    std::atomic<double> positionBefore_{0.0};
    std::atomic<bool> savedBefore_{false};
    std::atomic<bool> gapBefore_{false};
    std::atomic<bool> saving_{false};
    std::atomic<double> saveProgress_{0.0};
    std::atomic<bool> recordWanted_{false};
    std::atomic<bool> discardWanted_{false};
    std::atomic<bool> stopWanted_{false};
    std::atomic<bool> discardOnExit_{false};
    std::unique_ptr<Saver> saver_;

    // スレッドの側だけが使う
    std::unique_ptr<juce::AudioFormatWriter> writer_;
    std::unique_ptr<juce::AudioFormatReader> reader_;
    std::unique_ptr<VariableResampler> resampler_;
    juce::AudioBuffer<float> block_, made_;
    juce::int64 position_ = 0;
    juce::int64 written_ = 0;
    long long droppedAtStart_ = 0;
    double tapeRate_ = 0.0;
    bool deviceStopped_ = false;
    bool keepFile_ = false;   // 開けなかったテープ。閉じるときに消さない
    bool discardFailed_ = false;   // 捨てたテープを消せなかった。読み直さず、次の ● で消す
    juce::uint32 lastKeptTry_ = 0;
    double step_ = 1.0;
    int maxOut_ = kChunk;
    bool resampling_ = false;
    bool fileDone_ = false;
};

} // namespace unleashing
