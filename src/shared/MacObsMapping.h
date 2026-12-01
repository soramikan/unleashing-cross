#pragma once

#include "unleashing_shared.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <limits.h>
#include <new>
#include <string>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace unleashing {

class MacObsMapping {
public:
    enum class Result { Open, InUse, Unavailable };

    MacObsMapping() = default;
    MacObsMapping(const MacObsMapping&) = delete;
    MacObsMapping& operator=(const MacObsMapping&) = delete;
    ~MacObsMapping() { close(); }

    Result openWriter() { return open(Access::Writer); }
    bool openReader() { return open(Access::Reader) == Result::Open; }
    SharedAudio* audio() const noexcept { return layout_ ? &layout_->audio : nullptr; }

    void close() noexcept
    {
        if (layout_)
            ::munmap(layout_, sizeof(Layout));
        if (fd_ >= 0)
            ::close(fd_);
        layout_ = nullptr;
        fd_ = -1;
    }

private:
    enum class Access { Writer, Reader };

    struct Layout {
        alignas(std::atomic_ref<uint32_t>::required_alignment) uint32_t initialized;
        SharedAudio audio;
    };

    static_assert(std::atomic_ref<uint32_t>::is_always_lock_free);
    static_assert(std::atomic<uint64_t>::is_always_lock_free);
    static_assert(std::atomic<int64_t>::is_always_lock_free);

    static constexpr uint32_t kInitialized = 1;
    static constexpr char kFileName[] = "audio-v1";

    static std::string directory(Access access)
    {
        if (const auto* override = std::getenv("UNLEASHING_OBS_IPC_DIR"))
            return *override == '/' ? override : "";
        char temp[PATH_MAX];
        const auto size = ::confstr(_CS_DARWIN_USER_TEMP_DIR, temp, sizeof(temp));
        if (size == 0 || size > sizeof(temp))
            return {};
        std::string path = std::string(temp) + "/UnleashingCross-OBS";
        if (access == Access::Writer && ::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST)
            return {};
        return path;
    }

    static bool ownerOnly(const struct stat& info)
    {
        return info.st_uid == ::geteuid() && (info.st_mode & (S_IRWXG | S_IRWXO)) == 0;
    }

    static int openFile(Access access)
    {
        const auto path = directory(access);
        if (path.empty())
            return -1;
        const int dir = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dir < 0)
            return -1;
        struct stat info{};
        const int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        const int fd = ::fstat(dir, &info) == 0 && ownerOnly(info)
            ? ::openat(dir, kFileName, access == Access::Writer ? flags | O_CREAT : flags, 0600)
            : -1;
        ::close(dir);
        return fd;
    }

    Result open(Access access)
    {
        close();
        fd_ = openFile(access);
        if (fd_ < 0)
            return Result::Unavailable;

        const auto fail = [this](Result result = Result::Unavailable) {
            close();
            return result;
        };
        struct stat info{};
        if (::fstat(fd_, &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1 || !ownerOnly(info))
            return fail();
        if (access == Access::Writer) {
            if (::flock(fd_, LOCK_EX | LOCK_NB) != 0)
                return fail(errno == EWOULDBLOCK ? Result::InUse : Result::Unavailable);
            if (::fstat(fd_, &info) != 0)
                return fail();
            if (info.st_size == 0) {
                if (::ftruncate(fd_, sizeof(Layout)) != 0)
                    return fail();
                info.st_size = sizeof(Layout);
            }
        }
        if (info.st_size != static_cast<off_t>(sizeof(Layout)))
            return fail();

        void* view = ::mmap(nullptr, sizeof(Layout), PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (view == MAP_FAILED)
            return fail();
        layout_ = static_cast<Layout*>(view);
        std::atomic_ref initialized(layout_->initialized);
        const uint32_t state = initialized.load(std::memory_order_acquire);
        if (state != kInitialized) {
            if (access != Access::Writer || state != 0)
                return fail();
            auto* audio = new (&layout_->audio) SharedAudio{};
            audio->header.magic = kSharedMagic;
            audio->header.version = kSharedVersion;
            initialized.store(kInitialized, std::memory_order_release);
        }
        if (layout_->audio.header.magic != kSharedMagic || layout_->audio.header.version != kSharedVersion)
            return fail();
        return Result::Open;
    }

    int fd_ = -1;
    Layout* layout_ = nullptr;
};

} // namespace unleashing
