// 保存のファイルの置き換えと、動作の記録。
#pragma once

#include <JuceHeader.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if JUCE_WINDOWS
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace unleashing {

// 本体のセーブデータと設定の場所。--data <フォルダ> は確認用で、ほかはいつもの %APPDATA%\Unleashing。
// 起動のときに言語を決める所（lang::chooseAtStart）と本体で同じ場所を読む（最終チェック 1 回目の H6）
inline juce::File dataFolderFor(const juce::StringArray& args)
{
    const int dataAt = args.indexOf("--data");
    return dataAt >= 0 ? juce::File(args[dataAt + 1]) : juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Unleashing");
}

// 書き終えた一時ファイルで本物を置き換える。普通は名前の変更なので、途中で落ちても古いか新しいかのどちらかが残る。
// Windows Defender などが一瞬ファイルを開いていると失敗するので、少し試し直す。
// COPY_ALLOWED：パッケージ（MSIX）のアプリから起動すると %APPDATA% が別の場所へ振り向けられて、
// 同じフォルダーの中の名前の変更でも ERROR_NOT_SAME_DEVICE で失敗する（実機で確認）。そのときだけコピーになる
inline bool replaceFileWith(const juce::File& temp, const juce::File& target)
{
#if JUCE_WINDOWS
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (MoveFileExW(temp.getFullPathName().toWideCharPointer(), target.getFullPathName().toWideCharPointer(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
            return true;
        Sleep(10);
    }
    return false;
#else
    return std::rename(temp.getFullPathName().toRawUTF8(), target.getFullPathName().toRawUTF8()) == 0;
#endif
}

// JUCE の XmlElement::writeTo と File::replaceWithText は使わない。置き換える先があると ReplaceFileW を呼ぶが、
// 上と同じ場合にこれが必ず失敗する（ERROR_UNABLE_TO_REMOVE_REPLACED・実機で確認）。
// しかも 100 ms ずつ 5 回試すので、失敗のたびに画面が 0.5 秒止まる

// 中身をそのまま書く。開き方は juce::FileOutputStream と同じ。
// JUCE の truncate() は空のファイルでもディスクへの同期（FlushFileBuffers）を待つので使わない。
// 同期は PC 全体でディスクが詰まると数秒待つことがあって、画面のスレッドで呼ぶと画面が止まる（0.31 の耐久試験で実測）。
// sync：電源が切れても残るように同期する。アプリが落ちるだけなら Windows のキャッシュに残るので、落ちたときの印には要らない
inline bool writeTextFile(const juce::File& file, const juce::String& text, bool sync = true)
{
#if JUCE_WINDOWS
    HANDLE handle = CreateFileW(file.getFullPathName().toWideCharPointer(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const auto bytes = static_cast<DWORD>(text.getNumBytesAsUTF8());
    DWORD written = 0;
    bool ok = SetEndOfFile(handle) != FALSE && WriteFile(handle, text.toRawUTF8(), bytes, &written, nullptr) != FALSE && written == bytes;
    if (ok && sync)
        ok = FlushFileBuffers(handle) != FALSE;
    CloseHandle(handle);
    return ok;
#else
    auto* stream = std::fopen(file.getFullPathName().toRawUTF8(), "wb");
    if (stream == nullptr)
        return false;
    const auto bytes = text.getNumBytesAsUTF8();
    bool ok = std::fwrite(text.toRawUTF8(), 1, bytes, stream) == bytes && std::fflush(stream) == 0;
    if (ok && sync)
        ok = fsync(fileno(stream)) == 0;
    return std::fclose(stream) == 0 && ok;
#endif
}

// 途中で落ちても古いか新しいかのどちらかが残る
inline bool writeTextAtomically(const juce::File& file, const juce::String& text)
{
    const auto temp = file.getSiblingFile(file.getFileName() + ".tmp");
    return writeTextFile(temp, text) && replaceFileWith(temp, file);
}

// 保存の係（仕様書 2.124）。画面のスレッドで作った中身を、別のスレッドで 1 つずつ書く。
// 書き込みと同期（FlushFileBuffers）と置き換えは、ディスクが詰まると数秒待つことがある（v1.00 の耐久で画面が 2.8 秒止まった）。
// 同じファイルの書き待ちが残っていれば、古い方は捨てて新しい方だけ書く。結果は take() で画面のスレッドが受け取る
class SaveWriter {
public:
    struct Job {
        juce::File file;
        juce::String text;
        juce::File backup;      // 空でなければ、置き換える前に今のファイルをここへ写す（ファイルがあるときだけ）
        juce::int64 tag = 0;    // 呼ぶ側の印（中身のハッシュなど）。結果にそのまま返す
    };
    struct Result {
        juce::File file;
        juce::int64 tag = 0;
        bool ok = false;
    };

    SaveWriter() : thread_([this] { run(); }) {}
    ~SaveWriter() { stop(); }

    // 書き待ちを全部書いてから止める。止めた後の submit はその場で書く
    void stop()
    {
        flushAll(15000);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

    // 試験用：その場で書く。保存の直後にファイルを読む前からの試験のため（裏で書く形は 2.124 の試験と耐久で確かめる）
    static inline std::atomic<bool> writeInPlaceForTests{false};

    void submit(Job job)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!quit_ && !writeInPlaceForTests.load()) {
                const auto path = job.file.getFullPathName();
                for (auto& waiting : queue_)
                    if (waiting.file.getFullPathName() == path) {
                        waiting = std::move(job);   // 古い書き待ちは捨てる
                        ++replaced_;
                        return;
                    }
                queue_.push_back(std::move(job));
                wake_.notify_all();
                return;
            }
        }
        // 止めた後（終わるときの最後の保存）は、その場で書く。先に書き待ちがあればそれを書き終えてから
        flush(job.file);
        Result r{job.file, job.tag, write(job)};
        std::lock_guard<std::mutex> lock(mutex_);
        results_.push_back(std::move(r));
    }

    // そのファイルの書き待ちと書いている途中の分が終わるまで待つ。ファイルを読む・写す・名前を変える・消す前に呼ぶ
    bool flush(const juce::File& file, int timeoutMs = 10000)
    {
        const auto path = file.getFullPathName();
        std::unique_lock<std::mutex> lock(mutex_);
        return done_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
            if (writing_ == path)
                return false;
            return std::none_of(queue_.begin(), queue_.end(), [&](const Job& j) { return j.file.getFullPathName() == path; });
        });
    }

    // 書き待ちを全部書き終えるまで待つ。閉じるとき・Windows が終わるとき
    bool flushAll(int timeoutMs = 10000)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        return done_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return queue_.empty() && writing_.isEmpty(); });
    }

    std::vector<Result> take()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(results_, {});
    }

    bool idle() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.empty() && writing_.isEmpty();
    }

    // そのファイルの書き待ちか書いている途中の分があるか
    bool busyWith(const juce::File& file) const
    {
        const auto path = file.getFullPathName();
        std::lock_guard<std::mutex> lock(mutex_);
        return writing_ == path || std::any_of(queue_.begin(), queue_.end(), [&](const Job& j) { return j.file.getFullPathName() == path; });
    }

    // 試験用：書く前に待つ長さ（遅いディスクのまね）と、捨てた古い書き待ちの数
    void setDelayForTest(int ms) { delayMs_.store(ms); }
    int replacedForTest() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return replaced_;
    }

private:
    static bool write(const Job& job)
    {
        const auto temp = job.file.getSiblingFile(job.file.getFileName() + ".tmp");
        if (!writeTextFile(temp, job.text))
            return false;
        // 読めた中身だけを控えに残す（読めたかは呼ぶ側が決めて backup を渡す）
        if (job.backup != juce::File() && job.file.existsAsFile()) {
            const auto pending = job.backup.getSiblingFile(job.backup.getFileName() + ".tmp");
            if (!job.file.copyFileTo(pending) || !replaceFileWith(pending, job.backup)) {
                pending.deleteFile();
                temp.deleteFile();
                return false;
            }
        }
        return replaceFileWith(temp, job.file);
    }

    void run()
    {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return quit_ || !queue_.empty(); });
                if (queue_.empty())
                    return;
                job = std::move(queue_.front());
                queue_.erase(queue_.begin());
                writing_ = job.file.getFullPathName();
            }
            if (const int ms = delayMs_.load(); ms > 0)
                juce::Thread::sleep(ms);
            bool ok = false;
            try {
                ok = write(job);
            } catch (...) {
                ok = false;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                results_.push_back({job.file, job.tag, ok});
                writing_.clear();
            }
            done_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::vector<Job> queue_;
    std::vector<Result> results_;
    juce::String writing_;
    bool quit_ = false;
    int replaced_ = 0;
    std::atomic<int> delayMs_{0};
    std::thread thread_;
};

// 前の版が残した一時ファイルを片付ける。本体は 1 つしか起動しないので、使用中のものはない。
// 消すのは本体が書くファイル（settings・session・catalog・loudness・app と起動の印）の一時ファイルだけ。前は名前の形だけで消したので、
// --data にふだん使いのフォルダーを渡すと、ほかのプログラムの一時ファイルや song_temp.wav のようなファイルも消した（最終チェック 1 回目の D10）
inline void removeOldTempFiles(const juce::File& folder)
{
    // running・loading・asio は起動の印（MixerController の CrashMarker）。前の JUCE の一時ファイルは頭に「.」が付く（.running_temp12.flag）
    static const juce::StringArray own{"settings", "session", "catalog", "loudness", "app", "running", "loading", "asio"};
    for (const auto& f : folder.findChildFiles(juce::File::findFiles, false, "*.tmp;*.tmp.xml;*_temp*")) {
        const auto name = f.getFileName().trimCharactersAtStart(".");
        const auto stem = name.upToFirstOccurrenceOf("_temp", false, true).upToFirstOccurrenceOf(".", false, false);
        if (own.contains(stem, true))
            f.deleteFile();
    }
}

// 問題の調査のための短い記録。起動のたびに作り直す。前回の分は app.prev.log に 1 つだけ残す
// （固まって閉じられた回の記録が、起動し直したときに消えないように）
class AppLog {
public:
    static AppLog& instance()
    {
        static AppLog log;
        return log;
    }

    void open(const juce::File& file)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stream_.reset();
        if (file.existsAsFile())
            writeTextFile(file.getSiblingFile("app.prev.log"), file.loadFileAsString());
        // 溜めずにそのまま Windows へ渡す。落ちても固まって閉じられても残る。1 行ごとに同期しない（電源断の分は要らない）
        stream_ = std::make_unique<juce::FileOutputStream>(file, 0);
        if (stream_->openedOk()) {
            stream_->setPosition(0);
            stream_->truncate();
            // 行の頭の数字は PC を起動してからの秒数。いつの記録かはこの行で分かる
            stream_->writeText("started at " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S") + "\n", false, false, "\n");
            stream_->flush();
        } else {
            stream_.reset();
        }
    }

    void write(const juce::String& text)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stream_ == nullptr)
            return;
#if JUCE_WINDOWS
        LARGE_INTEGER v, f;
        QueryPerformanceCounter(&v);
        QueryPerformanceFrequency(&f);
        const double seconds = static_cast<double>(v.QuadPart) / static_cast<double>(f.QuadPart);
#else
        const double seconds = juce::Time::getMillisecondCounterHiRes() * 0.001;
#endif
        stream_->writeText(juce::String(seconds, 3) + " " + text + "\n", false, false, "\n");
    }

private:
    std::mutex mutex_;
    std::unique_ptr<juce::FileOutputStream> stream_;
};

} // namespace unleashing
