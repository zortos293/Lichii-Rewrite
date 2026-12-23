#include "host/persistence/snapshot.hpp"

#include <algorithm>
#include <windows.h>

namespace lichii::host::persistence {

std::unique_ptr<Snapshot> Snapshot::Open(const std::filesystem::path& path) {
    auto lock_path = path;
    lock_path += ".lock";
    const auto lock = CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::unique_ptr<Snapshot> store(new Snapshot(path, reinterpret_cast<std::intptr_t>(lock)));
    if (!store->DiscardStage()) {
        return {};
    }
    return store;
}

Snapshot::~Snapshot() {
    CloseHandle(reinterpret_cast<HANDLE>(lock_));
}

bool Snapshot::Publish(std::span<const u8> bytes, Checkpoint checkpoint) const {
    if (!DiscardStage()) {
        return false;
    }
    const auto file =
        CreateFileW(stage_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    checkpoint("created");
    while (!bytes.empty()) {
        DWORD count = 0;
        const auto length = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 65536));
        if (!WriteFile(file, bytes.data(), length, &count, nullptr) || !count) {
            CloseHandle(file);
            return false;
        }
        bytes = bytes.subspan(count);
        checkpoint(bytes.empty() ? "written" : "partial");
    }
    const bool synced = FlushFileBuffers(file);
    checkpoint("flushed");
    if (!CloseHandle(file) || !synced) {
        return false;
    }
    checkpoint("closed");
    if (!MoveFileExW(stage_.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return false;
    }
    checkpoint("published");
    return true;
}

} // namespace lichii::host::persistence
