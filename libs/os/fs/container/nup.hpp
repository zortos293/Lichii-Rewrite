#pragma once

#include <optional>

#include "os/fs/container/container.hpp"

namespace lichii::os::fs::container {

enum class PackageKind : u8 { Base, Update, Addon };
enum class Codec : u8 { Raw, Zstandard };
enum class MetadataTag : u16 {
    Npdm = 1,
    Nacp,
    Icon,
    DisplayVersion,
    TitleName,
    Publisher,
    BuildId,
    SourceDump,
    LocalizedTitles,
    LocalizedIcons,
};

struct Metadata {
    MetadataTag tag;
    Bytes value;
};

struct Package {
    u64 title_id;
    u32 version;
    PackageKind kind;
    bool standalone_update;
    u32 root;
    std::optional<u32> exefs;
    std::optional<u32> romfs;
    std::vector<Metadata> metadata;
};

struct Directory {
    std::string_view name;
    std::vector<u32> directories;
    std::vector<u32> files;
};

struct Member {
    std::string_view name;
    u64 size;
    Codec codec;
    Bytes stored;
    Bytes digest;

    Parsed<void> Extract(std::span<u8> output) const;
};

struct Nup {
    std::vector<Package> packages;
    std::vector<Directory> directories;
    std::vector<Member> files;
};

Parsed<Nup> OpenNup(Bytes image);

} // namespace lichii::os::fs::container
