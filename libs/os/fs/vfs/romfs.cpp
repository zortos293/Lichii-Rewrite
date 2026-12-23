// SPDX-License-Identifier: GPL-2.0-or-later
// RomFS layout and name hash adapted from Lichii ce9a6ca748bb, src/core/file_sys/fsmitm_romfsbuild.cpp.
#include "os/fs/vfs/romfs.hpp"

#include <bit>
#include <cstring>

namespace lichii::os::fs::vfs {
namespace {

constexpr u32 kEmpty = ~u32{0};
constexpr u32 kStart = 0x200;
constexpr u32 kBudget = 128 * 1024 * 1024;
constexpr u32 kMaxNodes = 65536;
using Error = container::ContainerError;
using Buffer = std::vector<u8>;

void Put(Buffer& buffer, std::size_t offset, auto value) {
    std::memcpy(buffer.data() + offset, &value, sizeof(value));
}

void Align(Buffer& buffer, std::size_t alignment) {
    buffer.resize((buffer.size() + alignment - 1) & ~(alignment - 1));
}

struct Table {
    std::vector<u32> buckets = std::vector<u32>(257, kEmpty);
    Buffer records;

    u32 Add(u32 parent, std::string_view name, u32 length) {
        const auto at = static_cast<u32>(records.size());
        u32 hash = parent ^ 123456789;
        for (const auto c : name) {
            hash = std::rotr(hash, 5) ^ static_cast<u8>(c);
        }
        auto& head = buckets[hash % buckets.size()];
        records.resize(at + length, 0xff);
        Put(records, at, parent);
        Put(records, at + length - 8, head);
        Put(records, at + length - 4, static_cast<u32>(name.size()));
        head = at;
        records.insert(records.end(), name.begin(), name.end());
        Align(records, 4);
        return at;
    }

    void Append(Buffer& image, u32 field) const {
        const u64 bucket_bytes = buckets.size() * sizeof(u32);
        Put(image, field, static_cast<u64>(image.size()));
        Put(image, field + 8, bucket_bytes);
        const auto start = image.size();
        image.resize(start + bucket_bytes);
        std::memcpy(image.data() + start, buckets.data(), bucket_bytes);
        Put(image, field + 16, static_cast<u64>(image.size()));
        Put(image, field + 24, static_cast<u64>(records.size()));
        image.append_range(records);
    }
};

} // namespace

container::Parsed<std::vector<u8>> BuildRomFs(const container::Nup& nup, u32 root) {
    if (root >= nup.directories.size()) {
        return std::unexpected(Error::InvalidLayout);
    }
    Buffer image(kStart);
    Table dirs;
    Table files;
    std::vector<std::pair<u32, u32>> pending{{root, dirs.Add(0, {}, 24)}};
    std::vector<bool> visited(nup.directories.size());
    visited[root] = true;
    u32 nodes = 1;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto [index, parent] = pending[i];
        const auto& dir = nup.directories[index];
        u32 link = parent + 8;
        for (const u32 child : dir.directories) {
            if (child >= visited.size() || visited[child] || nup.directories[child].name.size() > 255) {
                return std::unexpected(Error::InvalidLayout);
            }
            if (++nodes > kMaxNodes) {
                return std::unexpected(Error::Unsupported);
            }
            visited[child] = true;
            const auto at = dirs.Add(parent, nup.directories[child].name, 24);
            Put(dirs.records, link, at);
            pending.emplace_back(child, at);
            link = at + 4;
        }
        u32 previous = kEmpty;
        for (const u32 child : dir.files) {
            if (child >= nup.files.size() || nup.files[child].name.size() > 255) {
                return std::unexpected(Error::InvalidLayout);
            }
            const auto& member = nup.files[child];
            Align(image, 16);
            if (++nodes > kMaxNodes || member.size > kBudget - image.size()) {
                return std::unexpected(Error::Unsupported);
            }
            const auto at = files.Add(parent, member.name, 32);
            if (previous == kEmpty) {
                Put(dirs.records, parent + 12, at);
            } else {
                Put(files.records, previous + 4, at);
            }
            previous = at;
            const auto offset = image.size();
            Put(files.records, at + 8, static_cast<u64>(offset - kStart));
            Put(files.records, at + 16, member.size);
            image.resize(offset + member.size);
            if (auto result = member.Extract(std::span(image).subspan(offset)); !result) {
                return std::unexpected(result.error());
            }
        }
    }
    Align(image, 4);
    Put(image, 0, u64{0x50});
    Put(image, 72, u64{kStart});
    dirs.Append(image, 8);
    files.Append(image, 40);
    return image;
}

} // namespace lichii::os::fs::vfs
