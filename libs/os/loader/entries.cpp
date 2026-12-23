// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

#include "os/loader/entries.hpp"

#include <algorithm>

namespace lichii::os::loader {

std::vector<u64> Entries(const memory::Arena& arena, memory::Region image, u64 text_size, u64 symbols,
                         u64 length) {
    constexpr u64 kMaxEntries = 1 << 20;
    std::vector<u64> entries{image.address};
    const auto add = [&](u64 pc) {
        if (pc < text_size && pc % 4 == 0) {
            entries.push_back(image.address + pc);
        }
    };
    const auto read = [&]<class T = u32>(u64 offset, T fallback = {}) {
        if (offset <= image.size && sizeof(T) <= image.size - offset) {
            if (const auto value = arena.Read<T>(image.address + offset)) {
                return *value;
            }
        }
        return fallback;
    };
    const u64 mod = read(4);
    if (mod && read(mod) == 0x30444f4d) {
        const u64 dynamic = mod + read(mod + 4);
        u64 hash = 0;
        u64 symtab = 0;
        for (u64 at = dynamic; at + 16 <= image.size && at - dynamic < 65536; at += 16) {
            const auto tag = read(at, u64{});
            if (!tag) {
                break;
            }
            const u64 value = read(at + 8, u64{});
            if (tag == 4) {
                hash = value;
            } else if (tag == 6) {
                symtab = value;
            } else if (tag == 12 || tag == 13) {
                add(value);
            }
        }
        if (!length && symtab && hash && hash < image.size) {
            symbols = symtab;
            length = u64{read(hash + 4)} * 24;
        }
        // DW_EH_PE_pcrel/sdata4, udata4 count and datarel/sdata4 search table.
        const u64 start = mod + read(mod + 16);
        const u64 end = mod + read(mod + 20);
        const auto count = read(start + 8);
        if (read(start) == 0x3b031b01 && count <= kMaxEntries && start + 12 + 8u * count <= end &&
            end <= image.size) {
            for (u64 i = 0; i < count; ++i) {
                const auto delta = read(start + 12 + i * 8, i32{});
                add(static_cast<u64>(static_cast<i64>(start) + delta));
            }
        }
    }
    if (symbols <= image.size && length <= image.size - symbols && length % 24 == 0 &&
        length / 24 <= kMaxEntries) {
        for (u64 at = symbols; at < symbols + length; at += 24) {
            if ((read(at + 4, u8{}) & 15) == 2 && read(at + 6, u16{})) {
                add(read(at + 8, u64{}));
            }
        }
    }
    std::ranges::sort(entries);
    entries.erase(std::ranges::unique(entries).begin(), entries.end());
    return entries;
}

} // namespace lichii::os::loader
