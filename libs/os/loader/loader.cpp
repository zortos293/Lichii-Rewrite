// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// Copyright 2026 the ScarletNX contributors

#include "os/loader/loader.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include <lz4.h>
#include <picosha2.h>

#include "os/loader/entries.hpp"
#include "os/loader/zbic.hpp"

namespace lichii::os::loader {
namespace {

namespace container = fs::container;
using File = container::File;
constexpr u64 kBase = 0x08000000;
constexpr u64 kBudget = 512u << 20;
constexpr u64 kMemberLimit = 256u << 20;
constexpr std::array<std::string_view, 13> kOrder{"rtld",    "main",    "subsdk0", "subsdk1", "subsdk2",
                                                  "subsdk3", "subsdk4", "subsdk5", "subsdk6", "subsdk7",
                                                  "subsdk8", "subsdk9", "sdk"};

template <class T = u32>
T Field(Bytes bytes, u64 offset) {
    static_assert(std::endian::native == std::endian::little);
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool Magic(Bytes bytes, u64 offset, std::string_view magic) {
    return offset <= bytes.size() && magic.size() <= bytes.size() - offset &&
           std::memcmp(bytes.data() + offset, magic.data(), magic.size()) == 0;
}

u64 PageSize(u64 bytes, u64 page = memory::kPage) {
    return (bytes + page - 1) & ~(page - 1);
}

std::string Name(Bytes bytes) {
    const auto end = std::ranges::find(bytes, 0);
    return {bytes.begin(), end};
}

bool DigestMatches(Bytes bytes, Bytes digest) {
    picosha2::hash256_one_by_one sha;
    while (!bytes.empty()) {
        auto chunk = bytes.first(std::min<std::size_t>(65536, bytes.size()));
        sha.process(chunk.begin(), chunk.end());
        bytes = bytes.subspan(chunk.size());
    }
    sha.finish();
    BuildId actual{};
    sha.get_hash_bytes(actual.begin(), actual.end());
    return std::ranges::equal(actual, digest);
}

Result<Title> Metadata(Bytes npdm) {
    if (npdm.size() < 0x80 || npdm.size() > 0x8000 || !Magic(npdm, 0, "META")) {
        return std::unexpected(Error::InvalidLayout);
    }
    const u64 aci_start = Field(npdm, 0x70);
    const u64 acid_start = Field(npdm, 0x78);
    const auto aci = container::Slice(npdm, aci_start, Field(npdm, 0x74));
    const auto acid = container::Slice(npdm, acid_start, Field(npdm, 0x7c));
    if (!aci || !acid || aci_start < 0x80 || acid_start < 0x80 || aci->size() < 0x40 ||
        !Magic(*aci, 0, "ACI0") ||
        (aci_start < acid_start + acid->size() && acid_start < aci_start + aci->size())) {
        return std::unexpected(Error::InvalidLayout);
    }
    const bool ounce = !Magic(*acid, 0x200, "ACID");
    const u64 body = ounce ? 0x300 : 0x200;
    if (acid->size() < body + 0x40 || !Magic(*acid, body, "ACID")) {
        return std::unexpected(Error::InvalidLayout);
    }
    if (!std::ranges::all_of(acid->first(body), [](u8 byte) { return byte == 0; })) {
        return std::unexpected(Error::ProtectedOrOpaque);
    }
    for (auto [record, offset] : {std::pair{*aci, u64{0}}, std::pair{*acid, body}}) {
        for (u64 i = offset + 0x20; i < offset + 0x38; i += 8) {
            const u64 start = Field(record, i);
            const u64 size = Field(record, i + 4);
            if (size && (start < offset + 0x40 || !container::Slice(record, start, size))) {
                return std::unexpected(Error::InvalidLayout);
            }
        }
    }
    const auto flags = npdm[0xc];
    if ((flags != 3 && flags != 7) || npdm[0xd] != 0) {
        return std::unexpected(Error::Unsupported);
    }
    Title title;
    title.process.program_id = Field<u64>(*aci, 0x10);
    title.process.name = Name(npdm.subspan(0x20, 16));
    title.process.platform = ounce ? Platform::Switch2 : Platform::Switch;
    title.address_bits = flags == 3 ? 36 : 39;
    title.stack_size = Field(npdm, 0x1c);
    title.system_resource = Field(npdm, 0x14);
    title.priority = npdm[0xe];
    title.core = npdm[0xf];
    if (title.stack_size == 0 || title.stack_size % memory::kPage || title.stack_size > kMemberLimit ||
        title.system_resource % memory::kPage || title.system_resource > 0x1fe00000 || title.priority >= 64 ||
        title.core >= (ounce ? 6 : 4)) {
        return std::unexpected(Error::InvalidLayout);
    }
    return title;
}

enum class Codec { Raw, Lz4, Zbic };

struct Segment {
    Bytes stored;
    Bytes digest;
    Codec codec;
    u64 offset;
    u64 size;
    u64 mapped;
};

struct Layout {
    std::array<Segment, 3> segments;
    u64 size = 0;
    BuildId build_id;
};

Result<Layout> Parse(Bytes file, bool nro) {
    const u64 header = nro ? 0x80 : 0x100;
    if (file.size() < header || !(nro ? Magic(file, 0x10, "NRO0") : Magic(file, 0, "NSO0"))) {
        return std::unexpected(Error::InvalidLayout);
    }
    const auto flags = Field(file, nro ? 0x1c : 0xc);
    // NSO flag 6 requests execute-only text, which cannot back a readable CPU image.
    const bool unsupported = nro ? (flags & ~1u) || Field(file, 0x3c) : (flags & ~0xbfu) != 0;
    if (unsupported) {
        return std::unexpected(Error::Unsupported);
    }
    const u64 bss = Field(file, nro ? 0x38 : 0x3c);
    Layout layout{};
    layout.build_id = Field<BuildId>(file, 0x40);
    u64 previous = nro ? 0 : header;
    for (unsigned i = 0; i < 3; ++i) {
        const auto at = nro ? 0x20 + 8 * i : 0x10 + 16 * i;
        const u64 start = Field(file, at);
        const u64 offset = nro ? start : Field(file, at + 4);
        const u64 size = Field(file, at + (nro ? 4 : 8));
        const bool compressed = !nro && (flags & (1u << i));
        const u64 stored = compressed ? Field(file, 0x60 + 4 * i) : size;
        const u64 mapped = PageSize(size + (i == 2 ? bss : 0));
        const auto bytes = container::Slice(file, start, stored);
        if (!bytes || (stored == 0) != (size == 0) || (stored && start < previous) ||
            (nro && start != previous) || (mapped && (offset < layout.size || offset % memory::kPage)) ||
            (i == 0 && (offset || size < (nro ? header : 4) || size % 4))) {
            return std::unexpected(Error::InvalidLayout);
        }
        if (stored > kMemberLimit || size > kMemberLimit || offset + mapped > kBudget) {
            return std::unexpected(Error::TooLarge);
        }
        const auto digest = !nro && (flags & (8u << i)) ? file.subspan(0xa0 + i * 32, 32) : Bytes{};
        const auto codec = !compressed ? Codec::Raw : (flags & 128) ? Codec::Zbic : Codec::Lz4;
        layout.segments[i] = {*bytes, digest, codec, offset, size, mapped};
        if (mapped) {
            layout.size = offset + mapped;
        }
        if (stored) {
            previous = start + stored;
        }
    }
    if (nro && previous != Field(file, 0x18)) {
        return std::unexpected(Error::InvalidLayout);
    }
    return layout;
}

Result<std::vector<u8>> Decode(const Segment& segment, bool pad) {
    const auto input = segment.stored;
    std::vector<u8> bytes(pad ? segment.mapped : segment.size);
    const auto output = std::span{bytes}.first(segment.size);
    if (!output.empty()) {
        switch (segment.codec) {
        case Codec::Raw:
            std::ranges::copy(input, output.begin());
            break;
        case Codec::Lz4: {
            const auto size = static_cast<int>(output.size());
            if (LZ4_decompress_safe(reinterpret_cast<const char*>(input.data()),
                                    reinterpret_cast<char*>(output.data()), static_cast<int>(input.size()),
                                    size) != size) {
                return std::unexpected(Error::Compression);
            }
            break;
        }
        case Codec::Zbic:
            if (!DecodeZbic(input, output)) {
                return std::unexpected(Error::Compression);
            }
            break;
        }
    }
    if (!segment.digest.empty() && !DigestMatches(output, segment.digest)) {
        return std::unexpected(Error::Integrity);
    }
    return bytes;
}

struct Input {
    std::string_view name;
    Bytes bytes;
    Layout layout;
};

bool CollectExport(Bytes symbols, Bytes strings, std::string_view name, u64 base, u64 text_size, bool nro,
                   std::optional<u64>& pc) {
    for (u64 at = 24; at < symbols.size(); at += 24) {
        const u64 offset = Field(symbols, at);
        if (!nro && offset >= strings.size()) {
            return false;
        }
        if (offset >= strings.size() || name.size() >= strings.size() - offset ||
            !Magic(strings, offset, name) || strings[offset + name.size()] != 0) {
            continue;
        }
        const auto section = Field<u16>(symbols, at + 6);
        if (!nro && !section) {
            continue;
        }
        const auto address = Field<u64>(symbols, at + 8);
        const auto size = Field<u64>(symbols, at + 16);
        if (pc || symbols[at + 4] != 0x12 || symbols[at + 5] != 0 || !section || section >= 0xff00 ||
            (nro && address < 0x80) || address % 4 || address >= text_size || size < 4 ||
            size > text_size - address || base + address == kBase) {
            return false;
        }
        pc = base + address;
    }
    return true;
}

std::optional<u64> NroExport(const Input& input, std::string_view name) {
    const auto& [text, ro, data] = input.layout.segments;
    const auto file = input.bytes.first(Field(input.bytes, 0x18));
    const u64 mod = Field(file, 4);
    if (mod > text.size - 8 || !Magic(file, mod, "MOD0")) {
        return {};
    }
    const u64 dynamic = mod + Field(file, mod + 4);
    std::array<u64, 12> tags{};
    u64 at = dynamic;
    for (;; at += 16) {
        if (at < data.offset || at + 16 > file.size() || at - dynamic >= 65536) {
            return {};
        }
        const auto tag = Field<u64>(file, at);
        if (!tag) {
            break;
        }
        if (tag < tags.size()) {
            tags[tag] = Field<u64>(file, at + 8);
        }
    }
    // ELF64 DT_HASH (nchain), DT_STRTAB, DT_SYMTAB, DT_STRSZ, DT_SYMENT.
    const auto in_ro = [&](u64 address, u64 size) {
        return address >= ro.offset && size <= ro.size && address - ro.offset <= ro.size - size;
    };
    if (tags[11] != 24 || !in_ro(tags[4], 8) || !in_ro(tags[5], tags[10])) {
        return {};
    }
    const u64 count = Field(file, tags[4] + 4);
    if (count > (1 << 20) || !in_ro(tags[6], count * 24)) {
        return {};
    }
    std::optional<u64> result;
    if (!CollectExport(file.subspan(tags[6], count * 24), file.subspan(tags[5], tags[10]), name, kBase,
                       text.size, true, result)) {
        return {};
    }
    return result;
}

bool CollectNsoExport(const Input& input, Bytes ro, std::string_view name, u64 base, std::optional<u64>& pc) {
    const u64 strings = Field(input.bytes, 0x90);
    const u64 string_size = Field(input.bytes, 0x94);
    const u64 symbols = Field(input.bytes, 0x98);
    const u64 symbol_size = Field(input.bytes, 0x9c);
    if (!symbol_size && !string_size) {
        return true;
    }
    if (!string_size || strings + string_size > ro.size() || symbols + symbol_size > ro.size() ||
        (strings < symbols + symbol_size && symbols < strings + string_size) || symbols % 8 ||
        symbol_size < 24 || symbol_size % 24 || symbol_size / 24 > (1u << 20)) {
        return false;
    }
    const auto names = ro.subspan(strings, string_size);
    const auto table = ro.subspan(symbols, symbol_size);
    if (names.front() || names.back() || !std::ranges::all_of(table.first(24), [](u8 b) { return !b; })) {
        return false;
    }
    return CollectExport(table, names, name, base, input.layout.segments[0].size, false, pc);
}

Result<Loaded> Map(const Title& title, std::span<const Input> inputs, bool nro, const Options& options) {
    auto settings = options.memory;
    settings.platform = title.process.platform;
    settings.system_resource = title.system_resource;
    settings.direct_cpu = true;
    auto arena = memory::Arena::Create(title.address_bits, settings);
    if (!arena || !arena->CpuBase()) {
        return std::unexpected(Error::AddressSpace);
    }
    Loaded loaded{};
    loaded.title = title;
    loaded.registers.pc = kBase;
    const bool stage_ro = !nro && options.redirect;
    std::optional<u64> pc;
    bool unique = true;
    u64 end = kBase;
    for (const auto& input : inputs) {
        if (end + input.layout.size > kBase + kBudget) {
            return std::unexpected(Error::TooLarge);
        }
        if (stage_ro) {
            const auto& ro = input.layout.segments[1];
            auto data = Decode(ro, false);
            if (!data) {
                return std::unexpected(data.error());
            }
            if (unique && !CollectNsoExport(input, *data, options.redirect->symbol, end, pc)) {
                unique = false;
                pc.reset();
            }
            if (ro.mapped &&
                !arena->Map(end + ro.offset, ro.mapped, MemoryType::Code, MemoryPermission::Read, *data)
                     .Ok()) {
                return std::unexpected(Error::Mapping);
            }
        }
        end += input.layout.size;
    }
    if (nro && options.redirect) {
        pc = NroExport(inputs.front(), options.redirect->symbol);
    }
    u64 thunk_size{};
    u64 base = kBase;
    for (const auto& [name, bytes, layout] : inputs) {
        constexpr std::array permissions{MemoryPermission::ReadExecute, MemoryPermission::Read,
                                         MemoryPermission::ReadWrite};
        for (unsigned i = 0; i < 3; ++i) {
            const auto& segment = layout.segments[i];
            if (!segment.mapped || (i == 1 && stage_ro)) {
                continue;
            }
            auto initial = Decode(segment, i == 0);
            if (!initial) {
                return std::unexpected(initial.error());
            }
            if (i == 0 && options.patch && !options.patch(title, name, layout.build_id, *initial)) {
                return std::unexpected(Error::Patch);
            }
            if (i == 0 && pc && *pc >= base && *pc < base + segment.size) {
                const auto& [symbol, code, entry] = *options.redirect;
                loaded.thunk_base = PageSize(end, arena->HostPage());
                thunk_size = PageSize(code.size_bytes(), arena->HostPage());
                if (entry >= code.size_bytes() || entry % 4 ||
                    thunk_size > kBase + kBudget - loaded.thunk_base ||
                    loaded.thunk_base + entry - *pc >= (1 << 27)) {
                    return std::unexpected(Error::Patch);
                }
                const u32 branch = 0x14000000 | static_cast<u32>((loaded.thunk_base + entry - *pc) / 4);
                std::memcpy(initial->data() + (*pc - base), &branch, sizeof(branch));
                const Bytes thunks{reinterpret_cast<const u8*>(code.data()), code.size_bytes()};
                if (!arena
                         ->Map(loaded.thunk_base, thunk_size, MemoryType::Code, MemoryPermission::ReadExecute,
                               thunks)
                         .Ok()) {
                    return std::unexpected(Error::Mapping);
                }
            }
            const auto type = i == 2 ? MemoryType::CodeData : MemoryType::Code;
            if (!arena->Map(base + segment.offset, segment.mapped, type, permissions[i], *initial).Ok()) {
                return std::unexpected(Error::Mapping);
            }
        }
        const auto& text = layout.segments[0];
        const auto& ro = layout.segments[1];
        const u64 symbols = nro ? Field(bytes, 0x78) : ro.offset + Field(bytes, 0x98);
        const u64 length = Field(bytes, nro ? 0x7c : 0x9c);
        auto entries = Entries(*arena, {base, layout.size}, text.size, symbols, length);
        Bytes executable{arena->Access(base, text.mapped, MemoryPermission::ReadExecute), text.mapped};
        loaded.modules.push_back({std::string{name}, layout.build_id, executable, std::move(entries)});
        loaded.images.push_back({base, text.mapped, loaded.modules.back().entries});
        base += layout.size;
    }
    if (loaded.thunk_base) {
        loaded.images.push_back({loaded.thunk_base, thunk_size, {}});
    }
    const auto stack = arena->Regions().stack;
    const auto result = arena->Map(stack.End() - title.stack_size, title.stack_size, MemoryType::Stack,
                                   MemoryPermission::ReadWrite);
    if (!result.Ok()) {
        return std::unexpected(Error::Mapping);
    }
    loaded.registers.sp = stack.End();
    loaded.arena = std::move(arena);
    return loaded;
}

Result<Homebrew> Assets(Bytes nro, const Layout& layout) {
    Homebrew app{};
    app.title.main_build_id = layout.build_id;
    app.title.process.name = "Homebrew";
    const auto assets = nro.subspan(Field(nro, 0x18));
    if (assets.empty()) {
        return app;
    }
    if (assets.size() < 0x38 || !Magic(assets, 0, "ASET") || Field(assets, 4) != 0) {
        return std::unexpected(Error::InvalidLayout);
    }
    u64 previous = 0x38;
    u64 at = 8;
    for (auto* view : {&app.icon, &app.nacp, &app.romfs}) {
        const auto offset = Field<u64>(assets, at);
        const auto size = Field<u64>(assets, at + 8);
        if (size) {
            const auto section = container::Slice(assets, offset, size);
            if (offset < previous || !section) {
                return std::unexpected(Error::InvalidLayout);
            }
            *view = *section;
            previous = offset + size;
        }
        at += 16;
    }
    if (app.nacp.size() >= 0x3000) {
        for (u64 offset = 0; offset < 0x3000; offset += 0x300) {
            if (app.nacp[offset] != 0) {
                app.title.process.name = Name(app.nacp.subspan(offset, 0x200));
                break;
            }
        }
    }
    return app;
}

} // namespace

Result<Homebrew> InspectNro(Bytes nro) {
    const auto layout = Parse(nro, true);
    if (!layout) {
        return std::unexpected(layout.error());
    }
    return Assets(nro, *layout);
}

Result<Title> InspectNso(Bytes nso, Bytes npdm) {
    auto title = Metadata(npdm);
    if (!title) {
        return title;
    }
    auto layout = Parse(nso, false);
    if (!layout) {
        return std::unexpected(layout.error());
    }
    title->main_build_id = layout->build_id;
    return title;
}

cpu::ProcessConfig Loaded::Config() const {
    const auto model =
        title.process.platform == Platform::Switch2 ? cpu::Model::CortexA78C : cpu::Model::CortexA57;
    return {model, cpu::Isa::A64, {arena ? arena->CpuBase() : nullptr, title.address_bits}, images};
}

std::expected<Ref<Process>, std::string> Loaded::CreateProcess(u64 process_id,
                                                               const std::filesystem::path& cache_directory) {
    if (!arena) {
        return std::unexpected("the program arena has already been transferred");
    }
    auto config = Config();
    config.cache_directory = cache_directory;
    auto cpu = cpu::Process::Create(config);
    if (!cpu) {
        return std::unexpected(cpu.error());
    }
    title.process.id = process_id;
    auto limits = arena->Limits();
    auto process = MakeRef<Process>(title.process, std::move(arena), std::move(limits));
    process->AttachCpu(std::move(*cpu));
    return process;
}

Result<Loaded> LoadNro(Bytes nro, const Options& options) {
    const auto layout = Parse(nro, true);
    if (!layout) {
        return std::unexpected(layout.error());
    }
    const auto app = Assets(nro, *layout);
    if (!app) {
        return std::unexpected(app.error());
    }
    const Input input{"main", nro, *layout};
    return Map(app->title, {&input, 1}, true, options);
}

Result<Loaded> LoadNso(Bytes nso, Bytes npdm, const Options& options) {
    const std::array files{File{"main", nso}, File{"main.npdm", npdm}};
    return LoadExeFs(files, options);
}

namespace {

Result<Loaded> LoadFiles(std::span<const File> files, const Options& options, std::optional<u64> title_id) {
    std::array<std::optional<Bytes>, kOrder.size()> slots{};
    std::optional<Bytes> npdm;
    for (const auto& file : files) {
        const auto it = std::ranges::find(kOrder, file.name);
        if (it == kOrder.end() && file.name != "main.npdm") {
            continue;
        }
        auto& slot = it == kOrder.end() ? npdm : slots[static_cast<std::size_t>(it - kOrder.begin())];
        if (slot) {
            return std::unexpected(Error::InvalidLayout);
        }
        slot = file.data;
    }
    if (!npdm || !slots[1]) {
        return std::unexpected(Error::InvalidLayout);
    }
    auto title = Metadata(*npdm);
    if (!title) {
        return std::unexpected(title.error());
    }
    if (title_id && *title_id != title->process.program_id) {
        return std::unexpected(Error::Integrity);
    }
    std::vector<Input> inputs;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (!slots[i]) {
            continue;
        }
        auto layout = Parse(*slots[i], false);
        if (!layout) {
            return std::unexpected(layout.error());
        }
        if (kOrder[i] == "main") {
            title->main_build_id = layout->build_id;
        }
        inputs.push_back({kOrder[i], *slots[i], *layout});
    }
    return Map(*title, inputs, false, options);
}

} // namespace

Result<Loaded> LoadExeFs(std::span<const File> files, const Options& options) {
    return LoadFiles(files, options, std::nullopt);
}

Result<Loaded> LoadNup(const container::Nup& nup, std::size_t package, const Options& options) {
    if (package >= nup.packages.size()) {
        return std::unexpected(Error::InvalidLayout);
    }
    const auto& selected = nup.packages[package];
    if (!selected.exefs || selected.kind != container::PackageKind::Base) {
        return std::unexpected(Error::Unsupported);
    }
    if (*selected.exefs >= nup.directories.size()) {
        return std::unexpected(Error::InvalidLayout);
    }
    std::vector<std::vector<u8>> storage;
    std::vector<File> files;
    u64 budget = kBudget;
    for (auto index : nup.directories[*selected.exefs].files) {
        if (index >= nup.files.size()) {
            return std::unexpected(Error::InvalidLayout);
        }
        const auto& member = nup.files[index];
        if (!std::ranges::contains(kOrder, member.name) && member.name != "main.npdm") {
            continue;
        }
        if (member.size > kMemberLimit || member.size > budget) {
            return std::unexpected(Error::TooLarge);
        }
        budget -= member.size;
        auto& data = storage.emplace_back(member.size);
        if (auto result = member.Extract(data); !result) {
            return std::unexpected(result.error() == container::ContainerError::Integrity
                                       ? Error::Integrity
                                       : Error::Compression);
        }
        files.push_back({member.name, data});
    }
    for (const auto& tag : selected.metadata) {
        if (tag.tag == container::MetadataTag::Npdm) {
            const auto it = std::ranges::find(files, "main.npdm", &File::name);
            if (it == files.end()) {
                files.push_back({"main.npdm", tag.value});
            } else if (!std::ranges::equal(it->data, tag.value)) {
                return std::unexpected(Error::Integrity);
            }
        }
    }
    return LoadFiles(files, options, selected.title_id);
}

} // namespace lichii::os::loader
