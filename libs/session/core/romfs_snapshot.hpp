#pragma once

#include <algorithm>
#include <chrono>
#include <cstring>
#include <future>

#include "os/fs/vfs/romfs.hpp"
#include "session/core/romfs.hpp"

namespace lichii::session::headless {

bool FlushSnapshot(auto& file, const ContinueLoad& progress) {
    auto flushed = std::async(std::launch::async, [&file] { return file.Flush(); });
    while (flushed.wait_for(std::chrono::milliseconds{100}) == std::future_status::timeout) {
        if (!progress()) {
            return false;
        }
    }
    return flushed.get() && progress();
}

template <typename Backing>
class Snapshot {
public:
    bool Append(u64 offset, std::span<const u8> bytes) {
        if (!file_.Write(bytes)) {
            return false;
        }
        extents_.push_back({offset, offset + bytes.size(), written_});
        written_ += bytes.size();
        return true;
    }

    bool Read(u64 offset, std::span<u8> bytes) {
        std::ranges::fill(bytes, 0);
        const u64 end = offset + bytes.size();
        auto it = std::ranges::upper_bound(extents_, offset, {}, &Extent::end);
        for (; it != extents_.end() && it->start < end; ++it) {
            const u64 begin = std::max(it->start, offset);
            auto part = bytes.subspan(begin - offset, std::min(end, it->end) - begin);
            if (!file_.Read(it->physical + begin - it->start, part)) {
                return false;
            }
        }
        return true;
    }

    bool Finish(std::span<const u8> header, const ContinueLoad& progress) {
        if (!Append(0, header) || !FlushSnapshot(file_, progress)) {
            return false;
        }
        std::rotate(extents_.begin(), extents_.end() - 1, extents_.end());
        return true;
    }

private:
    struct Extent {
        u64 start;
        u64 end;
        u64 physical;
    };
    Backing file_;
    std::vector<Extent> extents_;
    u64 written_{};
};

template <typename Node, typename Backing>
Mount BuildSnapshot(const std::filesystem::path& path, const ContinueLoad& progress) {
    using Tables = os::fs::vfs::RomFsTables;
    constexpr u64 limit = 64ull << 30;
    constexpr size_t chunk = 256 << 10;
    static constexpr std::array<u8, chunk> zeros{};
    auto root = Node::Root(path);
    auto image = std::make_shared<Snapshot<Backing>>();
    Tables tables;
    std::vector<u8> buffer(chunk);
    u64 offset = Tables::kStart;
    u32 remaining = Tables::kMaxNodes - 1;
    const char* failure = "Cannot read RomFS directory: invalid, linked, changed or unreadable entry";
    const char* disk = "Cannot write private RomFS directory snapshot: check temporary disk space";
    const char* bounds = "RomFS directory exceeds 64 GiB, 65536 entries, 64 levels or 255 bytes per name";
    const auto walk = [&](this const auto& self, Node& directory, Tables::Directory parent,
                          u32 depth) -> bool {
        std::vector<std::string> names;
        if (depth > 64) {
            failure = bounds;
            return false;
        }
        if (!directory.List([&](std::string name) {
                if (name == "." || name == "..") {
                    return true;
                }
                if (!remaining || name.empty() || name.size() > 255) {
                    failure = bounds;
                    return false;
                }
                if (!progress() || name.find_first_of("/\\:") != name.npos) {
                    return false;
                }
                --remaining;
                names.push_back(std::move(name));
                return true;
            })) {
            return false;
        }
        std::ranges::sort(names);
        for (const auto& name : names) {
            if (!progress()) {
                return false;
            }
            auto child = directory.Open(name);
            if (!child) {
                return false;
            }
            if (child->Directory()) {
                if (!self(*child, tables.AddDirectory(parent, name), depth + 1)) {
                    return false;
                }
                continue;
            }
            offset = (offset + 15) & ~u64{15};
            u64 left = child->Size();
            if (left > limit - offset) {
                failure = bounds;
                return false;
            }
            tables.AddFile(parent, name, offset, left);
            while (left) {
                const auto hole = child->SkipHole(left);
                left -= hole;
                offset += hole;
                if (!left) {
                    break;
                }
                auto part = std::span(buffer).first(std::min<u64>(chunk, left));
                if (!progress() || !child->Read(part)) {
                    return false;
                }
                if (std::memcmp(part.data(), zeros.data(), part.size()) && !image->Append(offset, part)) {
                    failure = disk;
                    return false;
                }
                left -= part.size();
                offset += part.size();
            }
            if (!child->Stable()) {
                return false;
            }
        }
        return directory.Stable();
    };
    if (!root || !walk(*root, tables.Root(), 0)) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, failure, {}});
    }
    offset = (offset + 3) & ~u64{3};
    std::array<u8, 0x50> header{};
    const auto metadata = tables.Finish(header, offset);
    if (metadata.size() > limit - offset) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, bounds, {}});
    }
    if (!image->Append(offset, metadata) || !image->Finish(header, progress)) {
        return std::unexpected(Fatal{FatalKind::CannotLoad, disk, {}});
    }
    return os::service::fs::RomFs{offset + metadata.size(), [image](u64 start, std::span<u8> bytes) {
                                      return image->Read(start, bytes);
                                  }};
}

} // namespace lichii::session::headless
