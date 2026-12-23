#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/types.hpp"

namespace lichii::host::persistence {

class Snapshot {
public:
    using Checkpoint = void (*)(std::string_view);

    static std::unique_ptr<Snapshot> Open(const std::filesystem::path& path);
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    ~Snapshot();

    std::optional<std::vector<u8>> Read(std::size_t limit) const;
    [[nodiscard]] bool Publish(std::span<const u8> bytes, Checkpoint checkpoint) const;

private:
    Snapshot(const std::filesystem::path& path, std::intptr_t lock) : path_(path), stage_(path), lock_(lock) {
        stage_ += ".next";
    }
    bool DiscardStage() const;

    std::filesystem::path path_;
    std::filesystem::path stage_;
    std::intptr_t lock_;
};

} // namespace lichii::host::persistence
