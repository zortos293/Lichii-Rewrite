#include "host/persistence/snapshot.hpp"

#include <fstream>

namespace lichii::host::persistence {

bool Snapshot::DiscardStage() const {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(stage_, error);
    return status.type() == std::filesystem::file_type::not_found ||
           (std::filesystem::is_regular_file(status) && std::filesystem::remove(stage_, error));
}

std::optional<std::vector<u8>> Snapshot::Read(std::size_t limit) const {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path_, error);
    if (status.type() == std::filesystem::file_type::not_found) {
        return std::vector<u8>{};
    }
    if (!std::filesystem::is_regular_file(status)) {
        return {};
    }
    const auto size = std::filesystem::file_size(path_, error);
    if (error || !size || size > limit) {
        return {};
    }
    std::ifstream stream(path_, std::ios::binary);
    std::vector<u8> bytes(size);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        return {};
    }
    return bytes;
}

} // namespace lichii::host::persistence
