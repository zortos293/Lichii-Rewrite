// SPDX-License-Identifier: GPL-2.0-or-later
// RomFS layout and name hash adapted from Lichii ce9a6ca748bb, src/core/file_sys/fsmitm_romfsbuild.cpp.
#include "os/fs/vfs/romfs.hpp"

#include <bit>
#include <cstring>

namespace lichii::os::fs::vfs {
namespace {

constexpr u32 kEmpty = ~u32{0};
constexpr u32 kBudget = 128 * 1024 * 1024;
using Error = container::ContainerError;
using Buffer = std::vector<u8>;

void Put(std::span<u8> buffer, std::size_t offset, auto value) {
    std::memcpy(buffer.data() + offset, &value, sizeof(value));
}

void Align(Buffer& buffer, std::size_t alignment) {
    buffer.resize((buffer.size() + alignment - 1) & ~(alignment - 1));
}

} // namespace

u32 RomFsTables::Table::Add(u32 parent, std::string_view name, u32 length) {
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

void RomFsTables::Table::Append(std::span<u8> header, u32 field, Buffer& image, u64 base) const {
    const u64 bucket_bytes = buckets.size() * sizeof(u32);
    Put(header, field, base + image.size());
    Put(header, field + 8, bucket_bytes);
    const auto start = image.size();
    image.resize(start + bucket_bytes);
    std::memcpy(image.data() + start, buckets.data(), bucket_bytes);
    Put(header, field + 16, base + image.size());
    Put(header, field + 24, static_cast<u64>(records.size()));
    image.append_range(records);
}

RomFsTables::Directory RomFsTables::Root() {
    return {dirs_.Add(0, {}, 24), 8};
}

RomFsTables::Directory RomFsTables::AddDirectory(Directory& parent, std::string_view name) {
    const auto at = dirs_.Add(parent.offset, name, 24);
    Put(dirs_.records, parent.directory_link, at);
    parent.directory_link = at + 4;
    return {at, at + 8};
}

void RomFsTables::AddFile(Directory& parent, std::string_view name, u64 offset, u64 size) {
    const auto at = files_.Add(parent.offset, name, 32);
    if (parent.previous_file == kEmpty) {
        Put(dirs_.records, parent.offset + 12, at);
    } else {
        Put(files_.records, parent.previous_file + 4, at);
    }
    parent.previous_file = at;
    Put(files_.records, at + 8, offset - kStart);
    Put(files_.records, at + 16, size);
}

Buffer RomFsTables::Finish(std::span<u8> header, u64 start) const {
    Put(header, 0, u64{0x50});
    Put(header, 72, kStart);
    Buffer tables;
    dirs_.Append(header, 8, tables, start);
    files_.Append(header, 40, tables, start);
    return tables;
}

container::Parsed<std::vector<u8>> BuildRomFs(const container::Nup& nup, u32 root) {
    if (root >= nup.directories.size()) {
        return std::unexpected(Error::InvalidLayout);
    }
    Buffer image(RomFsTables::kStart);
    RomFsTables tables;
    std::vector<std::pair<u32, RomFsTables::Directory>> pending{{root, tables.Root()}};
    std::vector<bool> visited(nup.directories.size());
    visited[root] = true;
    u32 nodes = 1;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        auto [index, parent] = pending[i];
        const auto& dir = nup.directories[index];
        for (const u32 child : dir.directories) {
            if (child >= visited.size() || visited[child] || nup.directories[child].name.size() > 255) {
                return std::unexpected(Error::InvalidLayout);
            }
            if (++nodes > RomFsTables::kMaxNodes) {
                return std::unexpected(Error::Unsupported);
            }
            visited[child] = true;
            pending.emplace_back(child, tables.AddDirectory(parent, nup.directories[child].name));
        }
        for (const u32 child : dir.files) {
            if (child >= nup.files.size() || nup.files[child].name.size() > 255) {
                return std::unexpected(Error::InvalidLayout);
            }
            const auto& member = nup.files[child];
            Align(image, 16);
            if (++nodes > RomFsTables::kMaxNodes || member.size > kBudget - image.size()) {
                return std::unexpected(Error::Unsupported);
            }
            const auto offset = image.size();
            tables.AddFile(parent, member.name, offset, member.size);
            image.resize(offset + member.size);
            if (auto result = member.Extract(std::span(image).subspan(offset)); !result) {
                return std::unexpected(result.error());
            }
        }
    }
    Align(image, 4);
    image.append_range(tables.Finish(image, image.size()));
    return image;
}

} // namespace lichii::os::fs::vfs
