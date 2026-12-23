#include "session/core/romfs_snapshot.hpp"

#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace lichii::session::headless {
namespace {

class Descriptor {
public:
    explicit Descriptor(int fd) : fd_(fd) {}
    Descriptor(Descriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    ~Descriptor() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }
    int Get() const { return fd_; }

private:
    int fd_;
};

class Node {
public:
    static std::optional<Node> Root(const std::filesystem::path& path) {
        constexpr int flags = O_RDONLY | O_NOFOLLOW | O_DIRECTORY | O_CLOEXEC;
        std::optional<Descriptor> dir{std::in_place, open(path.is_absolute() ? "/" : ".", flags)};
        for (const auto& part : path.relative_path()) {
            if (part.empty() || part == ".") {
                continue;
            }
            dir.emplace(openat(dir->Get(), part.c_str(), flags));
            if (dir->Get() < 0) {
                return {};
            }
        }
        struct stat info{};
        if (fstat(dir->Get(), &info) != 0) {
            return {};
        }
        return Node{std::move(*dir), info};
    }

    std::optional<Node> Open(const std::string& name) const {
        struct stat before{};
        if (fstatat(fd_.Get(), name.c_str(), &before, AT_SYMLINK_NOFOLLOW) != 0 ||
            before.st_dev != info_.st_dev ||
            !(S_ISDIR(before.st_mode) || (S_ISREG(before.st_mode) && before.st_nlink == 1))) {
            return {};
        }
        Descriptor child{
            openat(fd_.Get(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC)};
        struct stat info{};
        if (fstat(child.Get(), &info) != 0 || info.st_dev != before.st_dev || info.st_ino != before.st_ino ||
            info.st_mode != before.st_mode || info.st_nlink != before.st_nlink || info.st_size < 0) {
            return {};
        }
        return Node{std::move(child), info};
    }

    bool List(const auto& add) const {
        const int fd = dup(fd_.Get());
        std::unique_ptr<DIR, decltype(&closedir)> dir{fdopendir(fd), closedir};
        if (!dir) {
            close(fd);
            return false;
        }
        for (;;) {
            errno = 0;
            const auto* entry = readdir(dir.get());
            if (!entry) {
                return errno == 0;
            }
            if (!add(entry->d_name)) {
                return false;
            }
        }
    }

    bool Directory() const { return S_ISDIR(info_.st_mode); }
    u64 Size() const { return static_cast<u64>(info_.st_size); }
    u64 SkipHole(u64 left) const {
        if (static_cast<u64>(info_.st_blocks) >= Size() / 512) {
            return 0;
        }
        const auto start = info_.st_size - static_cast<off_t>(left);
        const auto next = lseek(fd_.Get(), start, SEEK_DATA);
        if (next == -1 && errno == ENXIO) {
            return left;
        }
        return next > start ? std::min(left, static_cast<u64>(next - start)) : 0;
    }
    bool Read(std::span<u8> bytes) const {
        return read(fd_.Get(), bytes.data(), bytes.size()) == std::ssize(bytes);
    }

    bool Stable() const {
        const auto changed = [](const auto& info) {
            if constexpr (requires { info.st_ctimespec; }) {
                return info.st_ctimespec;
            } else {
                return info.st_ctim;
            }
        };
        struct stat after{};
        return fstat(fd_.Get(), &after) == 0 && after.st_size == info_.st_size &&
               after.st_nlink == info_.st_nlink && changed(after).tv_sec == changed(info_).tv_sec &&
               changed(after).tv_nsec == changed(info_).tv_nsec;
    }

private:
    Node(Descriptor fd, const struct stat& info) : fd_(std::move(fd)), info_(info) {}
    Descriptor fd_;
    struct stat info_;
};

class Temporary {
public:
    bool Write(std::span<const u8> bytes) {
        return file_ && std::fwrite(bytes.data(), 1, bytes.size(), file_.get()) == bytes.size();
    }
    bool Flush() {
        return std::fflush(file_.get()) == 0 && !std::ferror(file_.get()) && fsync(fileno(file_.get())) == 0;
    }
    bool Read(u64 offset, std::span<u8> bytes) const {
        return pread(fileno(file_.get()), bytes.data(), bytes.size(), static_cast<off_t>(offset)) ==
               std::ssize(bytes);
    }

private:
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{std::tmpfile(), std::fclose};
};

} // namespace

Mount SnapshotDirectory(const std::filesystem::path& root, const ContinueLoad& progress) {
    return BuildSnapshot<Node, Temporary>(root, progress);
}

} // namespace lichii::session::headless
