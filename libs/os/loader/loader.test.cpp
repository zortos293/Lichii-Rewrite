// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// Copyright 2026 the ScarletNX contributors

#include "os/loader/loader.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>

#include <catch2/catch_test_macros.hpp>
#include <lz4.h>
#include <picosha2.h>

#include "host/thread/thread.hpp"

namespace lichii::os::loader {
namespace {

using Buffer = std::vector<u8>;
constexpr u32 kUnit = 65536;
constexpr u32 kMov = 0xd2800540;
constexpr u32 kSvc = 0xd4000061;

void Put(std::span<u8> data, u64 offset, u64 value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
        data[offset + i] = static_cast<u8>(value >> (8 * i));
    }
}

void Text(Buffer& data, u64 offset, std::string_view text) {
    std::memcpy(data.data() + offset, text.data(), text.size());
}

Buffer Nro(u32 unit = kUnit) {
    Buffer file(3 * unit);
    Put(file, 0, 0x14000020);
    Put(file, 4, 0xf0);
    Text(file, 8, "HOMEBREWNRO0");
    Put(file, 0x18, file.size());
    for (u32 i = 0; i < 3; ++i) {
        Put(file, 0x20 + 8 * i, i * unit);
        Put(file, 0x24 + 8 * i, unit);
    }
    Put(file, 0x38, unit);
    file[0x5f] = 77;
    Put(file, 0x80, kMov);
    Put(file, 0x84, kSvc);
    Text(file, 0xf0, "MOD0");
    Put(file, 0xf4, 2 * unit - 0xf0);
    Put(file, 0x100, unit - 0xf0);
    Put(file, 0x104, unit - 0xf0 + 28);
    Put(file, unit, 0x3b031b01);
    Put(file, unit + 8, 2);
    Put(file, unit + 12, 0x80 - unit);
    Put(file, unit + 20, 0x85 - unit);
    Put(file, 0x78, unit + 32);
    Put(file, 0x7c, 24);
    Put(file, unit + 36, 0x10012);
    Put(file, unit + 40, 0x84);
    return file;
}

Buffer Npdm(bool ounce = false) {
    const u32 prefix = ounce ? 0x300 : 0x200;
    Buffer file(0x100 + prefix + 0x40);
    Text(file, 0, "META");
    file[0xc] = 7;
    file[0xe] = 33;
    file[0xf] = ounce ? 5 : 2;
    Put(file, 0x14, kUnit);
    Put(file, 0x1c, kUnit * 2);
    Text(file, 0x20, "Fixture");
    Put(file, 0x70, 0x80);
    Put(file, 0x74, 0x40);
    Put(file, 0x78, 0x100);
    Put(file, 0x7c, prefix + 0x40);
    Text(file, 0x80, "ACI0");
    Put(file, 0x90, 1234, 8);
    Text(file, 0x100 + prefix, "ACID");
    return file;
}

Buffer Nso() {
    Buffer file(0x100 + 3 * kUnit);
    Text(file, 0, "NSO0");
    for (unsigned i = 0; i < 3; ++i) {
        Put(file, 0x10 + i * 16, 0x100 + i * kUnit);
        Put(file, 0x14 + i * 16, i * kUnit);
        Put(file, 0x18 + i * 16, kUnit);
    }
    Put(file, 0x3c, kUnit);
    file[0x5f] = 99;
    Put(file, 0x100, kMov);
    Put(file, 0x104, kSvc);
    return file;
}

class Host final : public cpu::Host {
public:
    cpu::Next Svc(cpu::Registers&, u32 number) noexcept override {
        called = number;
        return cpu::Next::Exit;
    }
    cpu::Next Poll(cpu::Registers&) noexcept override { return cpu::Next::Exit; }
    cpu::Next Raise(cpu::Registers&, const cpu::Exception&) noexcept override { return cpu::Next::Exit; }
    u64 Ticks() noexcept override { return 0; }
    u32 called = 0;
};

void Run(Loaded& loaded, u64 value, u64 advance) {
    auto* memory = loaded.arena.get();
    auto process = loaded.CreateProcess(17);
    REQUIRE(process);
    CHECK((*process)->Info().id == 17);
    CHECK(&(*process)->Memory() == memory);
    CHECK(loaded.Config().arena.base == nullptr);
    CHECK_FALSE(loaded.CreateProcess(18));
    Host host;
    auto thread = (*process)->Cpu().NewThread(host);
    REQUIRE(thread);
    const u64 entry = loaded.registers.pc;
    host::Thread worker(cpu::kHostStackSize, [&] { thread->Run(loaded.registers); });
    worker.Join();
    CHECK(host.called == 3);
    CHECK(loaded.registers.pc == entry + advance);
    CHECK(loaded.registers.x[0] == value);
}

TEST_CASE("NRO redirects only a unique public A64 function in the MOD0 export table") {
    auto file = Nro();
    constexpr u64 dynamic = 2 * kUnit;
    constexpr u64 hash = kUnit + 200;
    constexpr u64 symbols = kUnit + 256;
    constexpr u64 strings = kUnit + 512;
    constexpr u64 function = symbols + 24;
    constexpr std::array<u64, 12> tags{4, hash, 5, strings, 6, symbols, 10, 7, 11, 24, 0, 0};
    std::memcpy(file.data() + dynamic, tags.data(), sizeof(tags));
    Put(file, hash + 4, 2);
    Text(file, strings + 1, "route");
    Put(file, function, 1);
    Put(file, function + 4, 0x10012);
    Put(file, function + 8, 0x84);
    Put(file, function + 16, 4);
    constexpr std::array<u32, 4> thunks{0xd4200000, 0xd65f03c0, kSvc, 0xd65f03c0};
    const Options options{.redirect = NroRedirect{"route", thunks, 8}};

    SECTION("A short thunk table occupies a whole host page") {
        for (u64 page : {16384u, 65536u}) {
            auto program =
                LoadNro(file, {.memory = {.minimum_host_page = page}, .redirect = options.redirect});
            REQUIRE(program);
            REQUIRE(program->images.size() == 2);
            CHECK(program->images[1].size == program->arena->HostPage());
            CHECK(program->arena->Query(program->thunk_base).size == program->images[1].size);
        }
        return;
    }

    SECTION("The branch preserves the link register and the CPU sees both immutable images") {
        auto program = LoadNro(file, options);
        REQUIRE(program);
        REQUIRE(program->images.size() == 2);
        const auto base = program->registers.pc;
        const auto target = program->thunk_base + 8;
        CHECK(program->images[1].address == program->thunk_base);
        CHECK(program->arena->Query(target).permission == MemoryPermission::ReadExecute);
        CHECK(program->arena->Read<u32>(target) == kSvc);
        CHECK(program->arena->Read<u32>(base + 0x84) == (0x14000000 | ((target - base - 0x84) / 4)));
        Run(*program, 42, target + 4 - base);
        return;
    }
    SECTION("Unexported local") {
        Put(file, function + 4, 0x10002);
    }
    SECTION("Undefined import") {
        Put(file, function + 4, 0x12);
    }
    SECTION("String extends outside its table") {
        Put(file, dynamic + 56, 6);
    }
    SECTION("Out-of-range address") {
        Put(file, function + 8, kUnit);
    }
    SECTION("Unaligned address") {
        Put(file, function + 8, 0x83);
    }
    SECTION("Ambiguous definitions") {
        Put(file, hash + 4, 3);
        std::memcpy(file.data() + function + 24, file.data() + function, 24);
    }
    SECTION("Invalid table") {
        Put(file, dynamic + 40, ~u64{}, 8);
    }
    auto program = LoadNro(file, options);
    REQUIRE(program);
    CHECK(program->thunk_base == 0);
    CHECK(program->images.size() == 1);
    CHECK(program->arena->Read<u32>(program->registers.pc + 0x84) == kSvc);
}

TEST_CASE("NRO maps final executable pages and enters a synthetic A64 program") {
    auto program = LoadNro(Nro());
    REQUIRE(program);
    const u64 entry = program->registers.pc;
    auto& arena = *program->arena;
    CHECK(program->Config().arena.base == arena.CpuBase());
    CHECK(program->title.main_build_id.back() == 77);
    CHECK(arena.Query(entry).permission == MemoryPermission::ReadExecute);
    CHECK_FALSE(arena.Write(entry, 42));
    CHECK(arena.Query(entry + kUnit).permission == MemoryPermission::Read);
    CHECK_FALSE(arena.Write(entry + kUnit, 42));
    CHECK(arena.Query(entry + 2 * kUnit).permission == MemoryPermission::ReadWrite);
    CHECK_FALSE(arena.Access(entry + 2 * kUnit, 1, MemoryPermission::Execute));
    CHECK(arena.Read<u64>(entry + 4 * kUnit - 8) == 0);
    CHECK(arena.Write(entry + 3 * kUnit, 42));
    CHECK(arena.Query(entry + 4 * kUnit).type == MemoryType::Free);
    CHECK(arena.Query(program->registers.sp - 1).type == MemoryType::Stack);
    REQUIRE(program->images.size() == 1);
    CHECK(program->images[0].size == kUnit);
    CHECK(std::ranges::equal(program->images[0].entries, std::array{entry, entry + 0x80, entry + 0x84}));
    Run(*program, 42, 0x88);
}

TEST_CASE("ExeFS resolves a single defined function across NSO modules before mapping text") {
    constexpr u64 ro = 0x100 + kUnit;
    constexpr u64 symbol = ro + 24;
    const auto module = [](u32 info) {
        auto file = Nso();
        Put(file, 0x90, 96);
        Put(file, 0x94, 7);
        Put(file, 0x98, 0);
        Put(file, 0x9c, 48);
        Text(file, ro + 97, "route");
        Put(file, symbol, 1);
        Put(file, symbol + 4, info);
        Put(file, symbol + 8, 4);
        Put(file, symbol + 16, 4);
        return file;
    };
    auto rtld = Nso();
    auto main = module(0x12);
    auto provider = module(0x10012);
    auto last = Nso();
    const auto npdm = Npdm();
    constexpr std::array<u32, 3> thunks{0xd4200000, kSvc, 0xd65f03c0};
    Options options{.redirect = NroRedirect{"route", thunks, 4}};
    const auto load = [&] {
        const std::array files{fs::container::File{"main", main}, fs::container::File{"main.npdm", npdm},
                               fs::container::File{"sdk", last}, fs::container::File{"rtld", rtld},
                               fs::container::File{"subsdk3", provider}};
        return LoadExeFs(files, options);
    };
    SECTION("The RX thunk follows the last module including BSS and leaves the import intact") {
        for (u64 page : {4096u, 16384u, 65536u}) {
            options.memory.minimum_host_page = page;
            auto program = load();
            REQUIRE(program);
            REQUIRE(program->images.size() == 5);
            const auto base = program->registers.pc;
            const auto entry = base + 8 * kUnit + 4;
            const auto target = program->thunk_base + 4;
            CHECK(program->thunk_base == base + 16 * kUnit);
            CHECK(program->images.back().address == program->thunk_base);
            CHECK(program->images.back().size == program->arena->HostPage());
            CHECK(program->arena->Query(target).permission == MemoryPermission::ReadExecute);
            CHECK(program->arena->Read<u32>(target) == kSvc);
            CHECK(program->arena->Read<u32>(base + 4 * kUnit + 4) == kSvc);
            CHECK(program->arena->Read<u32>(entry) == (0x14000000 | ((target - entry) / 4)));
            CHECK(provider == module(0x10012));
        }
    }
    SECTION("RO export tables are decoded and verified before use") {
        picosha2::hash256(Bytes{provider}.subspan(ro, kUnit), provider.data() + 0xc0, provider.data() + 0xe0);
        Buffer encoded(kUnit);
        const int stored = LZ4_compress_default(reinterpret_cast<const char*>(provider.data() + ro),
                                                reinterpret_cast<char*>(encoded.data()), kUnit, kUnit);
        REQUIRE(stored > 0);
        std::copy_n(encoded.begin(), stored, provider.data() + ro);
        Put(provider, 0xc, 0x12);
        Put(provider, 0x64, static_cast<u32>(stored));
        const auto program = load();
        REQUIRE(program);
        CHECK(program->thunk_base != 0);
        provider[0xc0] ^= 1;
        CHECK((load() == std::unexpected(Error::Integrity)));
    }
    SECTION("The forward branch cannot reach past a large later module") {
        Put(last, 0x3c, 1u << 27);
        CHECK((load() == std::unexpected(Error::Patch)));
    }
    SECTION("A reachable branch still needs room for the thunk within the mapping budget") {
        Put(rtld, 0x34, (512u << 20) - 14 * kUnit);
        CHECK((load() == std::unexpected(Error::Patch)));
    }
    SECTION("The thunk entry must be an instruction in the supplied image") {
        options.redirect->entry_offset = thunks.size() * 4;
        CHECK((load() == std::unexpected(Error::Patch)));
    }
    SECTION("Missing, ambiguous or malformed definitions do not install a route") {
        SECTION("A duplicate in another module") {
            last = provider;
        }
        SECTION("A duplicate in the same table") {
            Put(provider, 0x9c, 72);
            std::memcpy(provider.data() + symbol + 24, provider.data() + symbol, 24);
        }
        SECTION("Undefined only") {
            provider = main;
        }
        SECTION("Local symbol") {
            Put(provider, symbol + 4, 0x10002);
        }
        SECTION("Hidden symbol") {
            Put(provider, symbol + 4, 0x10212);
        }
        SECTION("Reserved section") {
            Put(provider, symbol + 4, 0xfff10012);
        }
        SECTION("Unaligned code") {
            Put(provider, symbol + 8, 5);
        }
        SECTION("Function extends into executable padding") {
            options.memory.minimum_host_page = kUnit;
            Put(provider, 0x18, kUnit - 4);
            Put(provider, symbol + 16, kUnit - 4);
        }
        SECTION("Symbol table extends into data") {
            Put(provider, 0x98, kUnit - 24);
        }
        SECTION("Truncated final symbol") {
            Put(provider, 0x9c, 49);
        }
        SECTION("String lacks a terminator in its table") {
            Put(provider, 0x94, 6);
        }
        SECTION("An invalid string index makes the table unusable") {
            Put(provider, 0x9c, 72);
            Put(provider, symbol + 24, 7);
        }
        SECTION("A definition cannot replace the process entry") {
            rtld = provider;
            Put(rtld, symbol + 8, 0);
            provider = main;
        }
        SECTION("Overlapping table ranges") {
            Put(provider, 0x94, 7);
            Put(provider, 0x90, 8);
            Text(provider, ro + 9, "route");
        }
        SECTION("A later definition cannot mask ambiguity in an earlier module") {
            rtld = provider;
            Put(rtld, 0x9c, 72);
            std::memcpy(rtld.data() + symbol + 24, rtld.data() + symbol, 24);
        }
        auto program = load();
        REQUIRE(program);
        REQUIRE(program->images.size() == 4);
        CHECK(program->thunk_base == 0);
        CHECK(program->arena->Read<u32>(program->images[2].address + 4) == kSvc);
    }
}

TEST_CASE("Original title and build ID select a patch before CPU creation") {
    for (bool ounce : {false, true}) {
        auto file = Nso();
        Put(file, 0xc, 8);
        picosha2::hash256(Bytes{file}.subspan(0x100, kUnit), file.data() + 0xa0, file.data() + 0xc0);
        const auto patch = [&](const Title& title, std::string_view name, const BuildId& id,
                               std::span<u8> text) {
            CHECK(title.process.program_id == 1234);
            CHECK(name == "main");
            CHECK(id == title.main_build_id);
            CHECK(id.back() == 99);
            Put(text, 0, 0xd28000e0);
            return true;
        };
        auto program = LoadNso(file, Npdm(ounce), {.patch = patch});
        REQUIRE(program);
        CHECK(file[0x100] == 0x40);
        CHECK(program->modules.front().executable[0] == 0xe0);
        CHECK(program->title.process.name == "Fixture");
        CHECK(program->title.priority == 33);
        CHECK(program->title.core == (ounce ? 5 : 2));
        CHECK(program->arena->Accounting().system_resource == kUnit);
        CHECK(program->Config().model == (ounce ? cpu::Model::CortexA78C : cpu::Model::CortexA57));
        Run(*program, 7, 8);
        file[0x100] ^= 1;
        CHECK((LoadNso(file, Npdm(ounce)) == std::unexpected(Error::Integrity)));
    }
}

Buffer Hex(std::string_view encoded) {
    Buffer bytes(encoded.size() / 2);
    const char* ptr = encoded.data();
    for (auto& byte : bytes) {
        const auto result = std::from_chars(ptr, ptr + 2, byte, 16);
        REQUIRE(result.ptr == ptr + 2);
        ptr += 2;
    }
    return bytes;
}

TEST_CASE("Plain NUP: U5 Zstandard extraction and ZBIC entropy decoding work together") {
    const auto frame =
        Hex("28b52ffda07b010200fc010024024e534f300084010101020000000200c000000040ff00637b00400580d2610000d400"
            "0a00f4fe203f131c451682c5e19ff9c28b43161731ff501673c11b1d0400b4075a42494320c0950300028c1b070361b2"
            "a22c4f7ca438b6adf2bbdf88d63867398e2147169581050d86a412c6ae17dfb84040b25c66b1771d615864cc6f2fd25d"
            "6c18491260c713411708185502cd44460f39bcfbd3ad0f8119c6bd646045ddcfaaef7a065372451c35961ce53b688e01"
            "b1449baefaab3c6b34130001007d280704");
    const auto digest = Hex("4e7903fbed6139cf6d95b65c81627373f5acfba0d7bca42a6c314bac3bce5eab");
    const auto npdm = Npdm(true);
    constexpr u64 blob = 400;
    constexpr u64 toc = 128;
    constexpr u64 package = toc + 48;
    constexpr u64 directories = package + 64;
    constexpr u64 file = directories + 48;
    constexpr u64 children = file + 80;
    constexpr u64 pool = children + 8;
    Buffer nup(blob);
    Text(nup, 0, "NUP\1");
    Put(nup, 4, 128, 2);
    Put(nup, 6, 1, 2);
    Put(nup, 8, toc);
    Put(nup, 16, blob - toc);
    Put(nup, 56, blob);
    Put(nup, 72, 1);
    Text(nup, toc, "TOC\1");
    Put(nup, toc + 4, 1);
    Put(nup, toc + 8, 2);
    Put(nup, toc + 16, 1);
    Put(nup, toc + 24, pool - toc);
    Put(nup, toc + 32, 9);
    Put(nup, package, 1234);
    Put(nup, package + 12, 1);
    Put(nup, package + 16, ~u32{0});
    Put(nup, package + 32, blob + frame.size());
    Put(nup, package + 40, 8 + npdm.size());
    Put(nup, directories + 12, 1);
    Put(nup, directories + 28, 5);
    Put(nup, directories + 32, 1);
    Put(nup, directories + 36, 1);
    Put(nup, file, 5);
    Put(nup, file + 4, 4);
    Put(nup, file + 8, 131451);
    Put(nup, file + 16, blob);
    Put(nup, file + 24, frame.size());
    std::ranges::copy(digest, nup.data() + file + 32);
    nup[file + 64] = 1;
    Put(nup, children, 1);
    Put(nup, children + 4, 2);
    Text(nup, pool, "exefsmain");
    picosha2::hash256(Bytes{nup}.subspan(toc), nup.data() + 24, nup.data() + 56);
    nup.insert(nup.end(), frame.begin(), frame.end());
    const auto tag = nup.size();
    nup.resize(tag + 8);
    Put(nup, tag, 1);
    Put(nup, tag + 4, npdm.size());
    nup.insert(nup.end(), npdm.begin(), npdm.end());
    Put(nup, 64, nup.size());

    auto package_view = fs::container::OpenNup(nup);
    REQUIRE(package_view);
    auto program = LoadNup(*package_view, 0);
    REQUIRE(program);
    CHECK(program->title.main_build_id.back() == 99);
    const auto address = program->registers.pc + 2 * kUnit;
    for (u32 i = 0; i < 192; ++i) {
        CHECK(program->arena->Read<u8>(address + i) == (i * i * i / 11 + i * i / 3) % 19);
    }
    CHECK(program->arena->Read<u8>(address + 192) == 0);
    Run(*program, 42, 8);
    CHECK_FALSE(LoadNup(*package_view, 1));
    package_view->packages[0].title_id = 99;
    CHECK((LoadNup(*package_view, 0) == std::unexpected(Error::Integrity)));
    Buffer nso(131451);
    REQUIRE(package_view->files[0].Extract(nso));
    Put(nso, 0x68, 122);
    CHECK((LoadNso(nso, npdm) == std::unexpected(Error::Compression)));
    Put(nso, 0x68, 123);
    Put(nso, 0x38, 193);
    CHECK((LoadNso(nso, npdm) == std::unexpected(Error::Compression)));
    package_view->directories[1].files = {1};
    CHECK((LoadNup(*package_view, 0) == std::unexpected(Error::InvalidLayout)));
    package_view->packages[0].exefs = 2;
    CHECK((LoadNup(*package_view, 0) == std::unexpected(Error::InvalidLayout)));
}

TEST_CASE("LZ4 text decompresses to the declared length, not the page-rounded length") {
    auto file = Nso();
    Buffer encoded(static_cast<unsigned>(LZ4_compressBound(kUnit)));
    const int stored = LZ4_compress_default(reinterpret_cast<const char*>(file.data() + 0x100),
                                            reinterpret_cast<char*>(encoded.data()), kUnit,
                                            static_cast<int>(encoded.size()));
    REQUIRE(stored > 0);
    std::copy_n(encoded.begin(), stored, file.data() + 0x100);
    Put(file, 0xc, 1);
    Put(file, 0x60, static_cast<u32>(stored));
    auto program = LoadNso(file, Npdm());
    REQUIRE(program);
    Run(*program, 42, 8);
    Put(file, 0x60, static_cast<u32>(stored - 1));
    CHECK((LoadNso(file, Npdm()) == std::unexpected(Error::Compression)));
    Put(file, 0x60, static_cast<u32>(stored));
    Put(file, 0x18, kUnit - 4);
    CHECK((LoadNso(file, Npdm()) == std::unexpected(Error::Compression)));
}

TEST_CASE("NRO assets stay out of memory and carry no invented title ID") {
    auto bytes = Nro();
    const u64 base = bytes.size();
    bytes.resize(base + 0x4040);
    Text(bytes, base, "ASET");
    Put(bytes, base + 8, 0x38);
    Put(bytes, base + 16, 4);
    Put(bytes, base + 24, 0x3c);
    Put(bytes, base + 32, 0x4000);
    Put(bytes, base + 40, 0x403c);
    Put(bytes, base + 48, 4);
    Text(bytes, base + 0x3c + 0x300, "Second locale");
    Text(bytes, base + 0x403c, "data");
    const auto app = InspectNro(bytes);
    REQUIRE(app);
    CHECK(app->title.process.name == "Second locale");
    CHECK(app->title.process.program_id == 0);
    CHECK(app->icon.size() == 4);
    CHECK(app->nacp.size() == 0x4000);
    CHECK(app->romfs.data() == bytes.data() + base + 0x403c);
    const auto program = LoadNro(bytes);
    REQUIRE(program);
    CHECK(program->arena->Read<u64>(program->registers.pc + base) == 0);
    Put(bytes, base + 40, ~u64{0}, 8);
    CHECK_FALSE(InspectNro(bytes));
    Put(bytes, base + 40, 0x38, 8);
    CHECK_FALSE(LoadNro(bytes));
}

TEST_CASE("ExeFS maps rtld first and keeps the original main identity and final text spans") {
    auto main = Nso();
    auto rtld = Nso();
    rtld[0x5f] = 55;
    Put(rtld, 0x18, kUnit - 16);
    Put(rtld, 0x98, 16);
    Put(rtld, 0x9c, 24);
    Put(rtld, 0x100 + kUnit + 20, 0x10002);
    Put(rtld, 0x100 + kUnit + 24, 4);
    auto npdm = Npdm();
    npdm[0xc] = 3;
    const auto title = InspectNso(main, npdm);
    REQUIRE(title);
    CHECK(title->address_bits == 36);
    CHECK(title->process.program_id == 1234);
    CHECK(title->main_build_id.back() == 99);
    const std::array<fs::container::File, 3> files{{{"main", main}, {"main.npdm", npdm}, {"rtld", rtld}}};
    const auto patch = [](const Title& original, std::string_view name, const BuildId& id,
                          std::span<u8> text) {
        CHECK(original.main_build_id.back() == 99);
        if (name == "rtld") {
            CHECK(id.back() == 55);
            CHECK(text.back() == 0);
            text.back() = 42;
        }
        return true;
    };
    auto program = LoadExeFs(files, {.patch = patch});
    REQUIRE(program);
    REQUIRE(program->images.size() == 2);
    const auto entry = program->registers.pc;
    CHECK(program->images[0].address == entry);
    CHECK(program->modules[0].name == "rtld");
    CHECK(program->modules[0].executable.back() == 42);
    CHECK(program->modules[0].executable.size() == program->images[0].size);
    CHECK(std::ranges::equal(program->images[0].entries, std::array{entry, entry + 4}));
    CHECK(program->images[1].address == entry + 4 * kUnit);
    CHECK(program->modules[1].name == "main");
    CHECK(program->images[1].entries.front() == program->images[1].address);
    CHECK(program->Config().arena.address_bits == 36);
    Run(*program, 42, 8);
    auto duplicate = files;
    duplicate[2] = duplicate[0];
    CHECK_FALSE(LoadExeFs(duplicate));
}

TEST_CASE("Invalid extent, signature, ABI and address-space requests refuse launch") {
    const auto nro = Nro();
    const auto nso = Nso();
    const auto npdm = Npdm();
    for (u64 size = 0; size < 0x100; ++size) {
        CHECK_FALSE(InspectNso(Bytes{nso}.first(size), npdm));
        CHECK_FALSE(InspectNro(Bytes{nro}.first(size)));
    }
    for (u64 size = 0; size < npdm.size(); ++size) {
        CHECK_FALSE(InspectNso(nso, Bytes{npdm}.first(size)));
    }
    for (auto offset : {0x18, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38}) {
        auto bad = nro;
        Put(bad, static_cast<u64>(offset), ~u32{0});
        CHECK_FALSE(InspectNro(bad));
    }
    for (auto offset : {0x10, 0x14, 0x18, 0x20, 0x24, 0x28, 0x30, 0x34, 0x38, 0x3c}) {
        auto bad = nso;
        Put(bad, static_cast<u64>(offset), ~u32{0});
        CHECK_FALSE(InspectNso(bad, npdm));
    }
    for (auto offset : {0x70, 0x74, 0x78, 0x7c, 0x80, 0xb4, 0x300, 0x334}) {
        auto bad = npdm;
        Put(bad, static_cast<u64>(offset), ~u32{0});
        CHECK_FALSE(InspectNso(nso, bad));
    }
    auto bad = npdm;
    bad[0x100] = 1;
    CHECK((LoadNso(nso, bad) == std::unexpected(Error::ProtectedOrOpaque)));
    bad = npdm;
    bad[0xc] = 6;
    CHECK((LoadNso(nso, bad) == std::unexpected(Error::Unsupported)));
    auto overlap = nso;
    Put(overlap, 0x24, kUnit - 4096);
    CHECK_FALSE(LoadNso(overlap, npdm));
    Put(overlap, 0x24, kUnit);
    Put(overlap, 0x20, 0x100);
    CHECK_FALSE(LoadNso(overlap, npdm));
    const auto reject = [](const Title&, std::string_view, const BuildId&, std::span<u8>) { return false; };
    CHECK((LoadNro(nro, {.patch = reject}) == std::unexpected(Error::Patch)));
    CHECK((LoadNro(nro, {.memory = {.minimum_host_page = 3}}) == std::unexpected(Error::AddressSpace)));
}

TEST_CASE("Simulated larger host pages never widen adjacent RX and R mappings") {
    for (u64 page : {16384u, 65536u}) {
        const Options options{.memory = {.minimum_host_page = page}};
        CHECK((LoadNro(Nro(4096), options) == std::unexpected(Error::Mapping)));
        auto program = LoadNro(Nro(), options);
        REQUIRE(program);
        CHECK(program->Config().arena.base != nullptr);
        CHECK(program->arena->Query(program->registers.pc + kUnit).permission == MemoryPermission::Read);
    }
}

TEST_CASE("Execute-only text and protected layouts cannot silently become readable") {
    auto nso = Nso();
    Put(nso, 0xc, 1u << 6);
    CHECK((LoadNso(nso, Npdm()) == std::unexpected(Error::Unsupported)));
    auto npdm = Npdm();
    npdm[0xc] |= 1u << 7;
    CHECK((LoadNso(Nso(), npdm) == std::unexpected(Error::Unsupported)));
    npdm = Npdm();
    npdm[0xd] = 1;
    CHECK((LoadNso(Nso(), npdm) == std::unexpected(Error::Unsupported)));
    auto nro = Nro();
    Put(nro, 0x3c, 0x100);
    CHECK((LoadNro(nro) == std::unexpected(Error::Unsupported)));
}

TEST_CASE("Public Amberlith homebrew reaches the first host callback", "[.homebrew]") {
    std::ifstream file("amberlith-1.32.0-21c75b5.nro", std::ios::binary);
    REQUIRE(file);
    Buffer bytes(3950232);
    REQUIRE(file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
    REQUIRE(picosha2::hash256_hex_string(bytes) ==
            "ffc37a1fc0d219eafcfe3fc857f356e3364307360f660b2c55ad01c314687b52");
    auto program = LoadNro(bytes);
    REQUIRE(program);
    REQUIRE(program->title.process.name == "Amberlith");
    REQUIRE(program->registers.pc == 0x08000000);
    CHECK(std::ranges::equal(program->modules[0].executable, Bytes{bytes}.first(0x1fd000)));
    const auto tls = program->arena->Regions().kernel.address;
    REQUIRE(program->arena->Map(tls, kUnit, MemoryType::ThreadLocal, MemoryPermission::ReadWrite).Ok());
    program->registers.tpidrro = tls;
    program->registers.x[1] = 1;
    auto process = program->CreateProcess(17);
    REQUIRE(process);
    Host host;
    auto thread = (*process)->Cpu().NewThread(host);
    REQUIRE(thread);
    host::Thread worker(cpu::kHostStackSize, [&] { thread->Run(program->registers); });
    worker.Join();
    CHECK(host.called == 2);
    CHECK(program->registers.pc == 0x081cbd7c);
    CHECK(program->registers.x[0] == 0x083a2000);
    CHECK(program->registers.x[1] == 0x15000);
    CHECK(program->registers.x[2] == 1);
}

} // namespace
} // namespace lichii::os::loader
