#pragma once

#include "os/fs/container/nup.hpp"

namespace lichii::os::fs::vfs {

class RomFsTables {
public:
    struct Directory {
        u32 offset;
        u32 directory_link;
        u32 previous_file = ~u32{0};
    };

    static constexpr u64 kStart = 0x200;
    static constexpr u32 kMaxNodes = 65536;

    Directory Root();
    Directory AddDirectory(Directory& parent, std::string_view name);
    void AddFile(Directory& parent, std::string_view name, u64 offset, u64 size);
    std::vector<u8> Finish(std::span<u8> header, u64 start) const;

private:
    struct Table {
        std::vector<u32> buckets = std::vector<u32>(257, ~u32{0});
        std::vector<u8> records;

        u32 Add(u32 parent, std::string_view name, u32 length);
        void Append(std::span<u8> header, u32 field, std::vector<u8>& tables, u64 start) const;
    };
    Table dirs_;
    Table files_;
};

container::Parsed<std::vector<u8>> BuildRomFs(const container::Nup& nup, u32 root);

} // namespace lichii::os::fs::vfs
