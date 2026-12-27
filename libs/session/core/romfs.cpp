#include "session/core/romfs.hpp"

#include <cstring>
#include <fstream>

#include "os/loader/loader.hpp"

namespace lichii::session::headless {
namespace {

constexpr size_t kMaxImage = 128u << 20;
constexpr size_t kMaxNodes = 65536;

template <typename T>
T Field(std::span<const u8> bytes, size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

bool ValidLayout(std::span<const u8> image) {
    constexpr u64 header = 0x50;
    if (image.size() < header || Field<u64>(image, 0) != header) {
        return false;
    }
    const auto data = Field<u64>(image, 72);
    if (data < header || data > image.size()) {
        return false;
    }
    u64 end = data;
    size_t nodes = 0;
    for (size_t i = 0; i < 4; ++i) {
        const auto start = Field<u64>(image, 8 + i * 16);
        const auto size = Field<u64>(image, 16 + i * 16);
        if (start < end || start > image.size() || size > image.size() - start || start % 4 || size % 4) {
            return false;
        }
        end = start + size;
        if (i == 0 || i == 2) {
            if (!size) {
                return false;
            }
            continue;
        }
        const bool files = i == 3;
        const size_t record = files ? 32 : 24;
        auto table = image.subspan(start, size);
        if (!files && table.empty()) {
            return false;
        }
        while (!table.empty()) {
            if (table.size() < record || ++nodes > kMaxNodes) {
                return false;
            }
            const auto length = Field<u32>(table, record - 4);
            if (length > 255 || length > table.size() - record) {
                return false;
            }
            const bool root = nodes == 1;
            if ((length == 0) != root || (root && Field<u32>(table, 0) != 0)) {
                return false;
            }
            if (files) {
                const auto available = Field<u64>(image, 8) - data;
                const auto offset = Field<u64>(table, 8);
                if (offset > available || Field<u64>(table, 16) > available - offset) {
                    return false;
                }
            }
            table = table.subspan(record + ((length + 3) & ~3u));
        }
    }
    return true;
}

} // namespace

Mount MountNroRomFs(std::shared_ptr<const std::vector<u8>> nro) {
    const auto app = os::loader::InspectNro(*nro);
    if (!app) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, "Invalid NRO layout", {}});
    }
    const auto image = app->romfs;
    if (image.empty()) {
        return os::service::fs::RomFs{};
    }
    if (!ValidLayout(image)) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, "Invalid plain RomFS layout", {}});
    }
    const std::shared_ptr<const u8> data{std::move(nro), image.data()};
    return os::service::fs::RomFs{image.size(), [data](u64 offset, std::span<u8> output) {
                                      std::memcpy(output.data(), data.get() + offset, output.size());
                                      return true;
                                  }};
}

Mount MountRomFs(const RomFsInput& source, const ContinueLoad& progress) try {
    if (source.kind == RomFsKind::Directory) {
        return SnapshotDirectory(source.path, progress);
    }
    const auto& path = source.path;
    namespace fs = std::filesystem;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || fs::hard_link_count(path, error) != 1) {
        return std::unexpected(
            Fatal{FatalKind::CannotLoad, "Expected a regular RomFS file without links", {}});
    }
    const auto size = fs::file_size(path, error);
    if (error || !size || size > kMaxImage) {
        return std::unexpected(
            Fatal{FatalKind::CannotLoad, "Expected a readable RomFS of at most 128 MiB", {}});
    }
    std::ifstream input{path, std::ios::binary};
    std::vector<u8> bytes(size);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, "Cannot read RomFS", {}});
    }
    if (!ValidLayout(bytes)) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, "Invalid plain RomFS layout", {}});
    }
    return os::service::fs::RomFs{std::make_shared<const std::vector<u8>>(std::move(bytes))};
} catch (const std::filesystem::filesystem_error&) {
    return std::unexpected(Fatal{FatalKind::CannotLoad, "Cannot read RomFS directory", {}});
} catch (const std::bad_alloc&) {
    return std::unexpected(Fatal{FatalKind::OutOfMemory, "Not enough memory to read RomFS", {}});
}

} // namespace lichii::session::headless
