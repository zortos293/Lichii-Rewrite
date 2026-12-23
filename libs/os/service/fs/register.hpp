#pragma once

#include <functional>

#include "os/fs/vfs/volume.hpp"
#include "os/service/family.hpp"

namespace lichii::os::service::fs {

class RomFs {
public:
    using Reader = std::function<bool(u64, std::span<u8>)>;

    RomFs() = default;
    RomFs(std::shared_ptr<const std::vector<u8>> image);
    RomFs(u64 size, Reader read) : size_(size), read_(std::move(read)) {}

    explicit operator bool() const { return static_cast<bool>(read_); }
    u64 Size() const { return size_; }
    bool Read(u64 offset, std::span<u8> output) const;

private:
    u64 size_{};
    Reader read_;
};

struct Mounts {
    std::shared_ptr<os::fs::vfs::Volume> sd{};
    std::filesystem::path save_root{};
    std::array<u8, 16> user{};
    RomFs romfs{};
};

void Register(ServiceRegistry& registry, Mounts mounts = {});

} // namespace lichii::os::service::fs
