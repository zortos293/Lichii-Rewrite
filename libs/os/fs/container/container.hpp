#pragma once

#include <expected>
#include <span>
#include <string_view>
#include <vector>

#include "base/types.hpp"

namespace lichii::os::fs::container {

using Bytes = std::span<const u8>;
enum class ContainerError {
    InvalidLayout,
    OutOfBounds,
    ProtectedOrOpaque,
    Unsupported,
    Integrity,
    Compression
};
template <class T>
using Parsed = std::expected<T, ContainerError>;

Parsed<Bytes> Slice(Bytes image, u64 offset, u64 length);

struct File {
    std::string_view name;
    Bytes data;
};

struct Partition {
    File partition;
    std::vector<File> files;
};

struct GameCard {
    u64 package_id;
    std::vector<Partition> partitions;
};

Parsed<std::vector<File>> OpenNsp(Bytes image);
Parsed<GameCard> OpenXci(Bytes image);

enum class Content : u8 { Program, Meta, Control, Manual, Data, PublicData };
enum class FileSystem : u8 { RomFs, PartitionFs };
struct Section {
    u32 slot;
    FileSystem type;
    Bytes data;
};

struct Archive {
    u64 program_id;
    Content content;
    std::vector<Section> sections;
};

Parsed<Archive> OpenNca(Bytes image);
Parsed<u64> NczSize(Bytes image);
Parsed<Archive> DecodeNcz(Bytes image, std::span<u8> output);

} // namespace lichii::os::fs::container
