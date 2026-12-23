#include "host/persistence/snapshot.hpp"

#include <algorithm>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace lichii::host::persistence {

std::unique_ptr<Snapshot> Snapshot::Open(const std::filesystem::path& path) {
    auto lock_path = path;
    lock_path += ".lock";
    const int lock = open(lock_path.c_str(), O_CLOEXEC | O_CREAT | O_RDWR | O_NOFOLLOW, 0600);
    if (lock < 0) {
        return {};
    }
    std::unique_ptr<Snapshot> store(new Snapshot(path, lock));
    if (flock(lock, LOCK_EX | LOCK_NB) != 0 || !store->DiscardStage()) {
        return {};
    }
    return store;
}

Snapshot::~Snapshot() {
    close(static_cast<int>(lock_));
}

bool Snapshot::Publish(std::span<const u8> bytes, Checkpoint checkpoint) const {
    if (!DiscardStage()) {
        return false;
    }
    const int fd = open(stage_.c_str(), O_CLOEXEC | O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        return false;
    }
    checkpoint("created");
    while (!bytes.empty()) {
        const auto count = write(fd, bytes.data(), std::min<std::size_t>(bytes.size(), 65536));
        if (count <= 0) {
            close(fd);
            return false;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(count));
        checkpoint(bytes.empty() ? "written" : "partial");
    }
    const bool synced = fsync(fd) == 0;
    checkpoint("flushed");
    if (close(fd) != 0 || !synced) {
        return false;
    }
    checkpoint("closed");
    if (rename(stage_.c_str(), path_.c_str()) != 0) {
        return false;
    }
    checkpoint("published");
    const int dir = open(path_.parent_path().c_str(), O_CLOEXEC | O_DIRECTORY | O_RDONLY);
    if (dir < 0) {
        return false;
    }
    const bool durable = fsync(dir) == 0;
    checkpoint("synced");
    return close(dir) == 0 && durable;
}

} // namespace lichii::host::persistence
