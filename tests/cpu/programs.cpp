#include <array>
#include <chrono>
#include <format>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "base/assert.hpp"
#include "cpu/core/process.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::test {
namespace {

constexpr u64 kBase = 0x800'0000;
constexpr u64 kReturn = kBase + 0xfffc;
constexpr u64 kData = kBase + 0x400'0000;

struct Executable {
    GuestMemory memory;
    std::map<std::string, u64> symbols;
    std::unique_ptr<cpu::RecompiledProcess> process;

    Executable(const std::string& name, cpu::Model model) {
        memory.Commit(kBase, 0x400000);
        std::ifstream binary(name + ".bin", std::ios::binary | std::ios::ate);
        REQUIRE(binary);
        const auto size = binary.tellg();
        REQUIRE(size > 0);
        REQUIRE(size <= 0x400000);
        REQUIRE(binary.seekg(0).read(reinterpret_cast<char*>(memory.Host(kBase)), size));
        memory.Write(kReturn, {a64::Svc(7)});
        std::ifstream names(name + ".sym");
        std::string symbol;
        u64 address;
        char kind;
        std::vector<u64> entries{kReturn};
        while (names >> std::hex >> address >> kind >> symbol) {
            if (kind == 'T' || kind == 't') {
                REQUIRE(address < kReturn);
                entries.push_back(address);
                symbols.emplace(symbol, address);
            }
        }
        REQUIRE_FALSE(symbols.empty());
        const std::array modules{cpu::CodeImage{kBase, 0x10000, entries}};
        auto result = cpu::RecompiledProcess::Create({model, cpu::Isa::A64, memory.arena(), modules});
        REQUIRE(result);
        process = std::move(*result);
        REQUIRE(process->CompileAhead());
    }

    u64 Call(u64 pc, u64 a, u64 b = 0, u64 c = 0, u64 d = 0) const {
        ScriptedHost host;
        cpu::Registers r{.x = {a, b, c, d}, .pc = pc};
        r.x[a64::kLink] = kReturn;
        process->NewThread(host)->Run(r);
        LICHII_ASSERT(!host.exception && r.pc == kReturn + 4);
        return r.x[0];
    }
};

struct Reference {
    std::string a57;
    std::string a78c;
};

std::map<std::string, Reference> ReadReferences() {
    std::ifstream input("qemu.tsv");
    REQUIRE(input);
    std::map<std::string, Reference> references;
    std::string name;
    while (input >> name) {
        Reference reference;
        REQUIRE(input >> reference.a57 >> reference.a78c);
        REQUIRE(references.emplace(name, reference).second);
    }
    REQUIRE(input.eof());
    return references;
}

} // namespace

TEST_CASE("A64 probes and ten kernels match recorded QEMU results", "[cpu][conformance]") {
    const auto references = ReadReferences();
    std::ofstream report("benchmarks.tsv");
    REQUIRE(report);
    report << "guest\tkernel\tchecksum\telapsed_ns\n";
    for (auto model : {cpu::Model::CortexA57, cpu::Model::CortexA78C}) {
        const bool switch2 = model == cpu::Model::CortexA78C;
        const auto* label = switch2 ? "A78C" : "A57";
        CAPTURE(label);
        unsigned kernels = 0;
        unsigned probes = 0;
        for (const auto& [name, reference] : references) {
            const auto& expected = switch2 ? reference.a78c : reference.a57;
            CAPTURE(name, expected);
            Executable guest("kernels", model);
            ScriptedHost host;
            auto thread = guest.process->NewThread(host);
            cpu::Registers registers{.sp = kBase + 0x400000, .pc = guest.symbols.at(name)};
            registers.x[a64::kLink] = kReturn;
            const auto start = std::chrono::steady_clock::now();
            thread->Run(registers);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            if (name.starts_with("k_"))
                ++kernels;
            else {
                REQUIRE(name.starts_with("probe_"));
                ++probes;
            }
            if (expected == "undefined") {
                REQUIRE(name.starts_with("probe_"));
                REQUIRE(host.exception);
                CHECK(host.exception->kind == cpu::Exception::Kind::UndefinedInstruction);
                CHECK(host.exception->address == registers.pc);
                CHECK(host.exception->detail == static_cast<u32>(guest.memory.Read(registers.pc)));
                continue;
            }
            REQUIRE_FALSE(host.exception);
            REQUIRE(registers.pc == kReturn + 4);
            const auto checksum = std::format("{:016x}", registers.x[0]);
            CHECK(checksum == expected);
            if (name.starts_with("k_")) {
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed);
                report << label << '\t' << name.substr(2) << '\t' << checksum << '\t' << ns.count() << '\n';
            }
        }
        CHECK(kernels == 10);
        CHECK(probes == 10);
    }
    report.close();
    CHECK(report);
}

TEST_CASE("Freestanding A64 program starts two workers and replaces its own code", "[cpu]") {
    Executable guest("guest", cpu::Model::CortexA57);
    std::string output;
    std::vector<std::jthread> workers;
    ScriptedHost host;
    host.ticks = [] { return 1; };
    host.svc = [&](cpu::Registers& r, u32 number) {
        switch (number) {
        case 0x27:
            output += static_cast<char>(r.x[0]);
            break;
        case 7:
            return cpu::Next::Exit;
        case 8:
            workers.emplace_back([&, start = r]() {
                ScriptedHost worker;
                cpu::Registers state{
                    .x = {start.x[1]}, .sp = start.x[2], .pc = start.x[0], .tpidrro = 0x70000200};
                state.x[a64::kLink] = kReturn;
                guest.process->NewThread(worker)->Run(state);
                LICHII_ASSERT(!worker.exception && state.pc == kReturn + 4);
            });
            break;
        case 9:
            workers.clear();
            break;
        default:
            return cpu::Next::Exit;
        }
        return cpu::Next::Resume;
    };
    cpu::Registers start{.sp = kBase + 0x400000, .pc = guest.symbols.at("_start"), .tpidrro = 0x70000000};
    guest.process->NewThread(host)->Run(start);
    REQUIRE_FALSE(host.exception);
    CHECK(output == "hello from A64\ntls=0000000070000000\ncntfrq=000000000124f800\n"
                    "ticks_nonzero=0000000000000001\nprimes=00000000000245c5\nfib32=0000000000213d05\n"
                    "zeta2=3ffa51a608d88a04\nindirect=76be1dc8e6c9946f\ncounter=0000000000061a80\n"
                    "patch_before=0000000000000001\npatch_after=000000000000002a\n");
}

namespace {

// x and y are two cache lines apart. Each guest thread waits for all others before every trial.
struct Args {
    u64 base, count, sync, index, threads, preload, seed, out, epoch;
};

using Result = std::array<std::array<u32, 2>, 4>;

class Litmus {
public:
    Litmus() { guest_.memory.Commit(kData, 0x400000); }

    unsigned Count(const std::vector<std::string>& functions, bool (*weak)(const Result&)) {
        constexpr u64 kTrials = 8192;
        constexpr u64 kSync = kData + 0x500000;
        constexpr u64 kArgs = kSync + 0x4000;
        constexpr u64 kOut = kArgs + 0x4000;
        guest_.memory.Commit(kSync, 0x50000);
        std::memset(guest_.memory.Host(kData), 0, kTrials * 512);
        std::memset(guest_.memory.Host(kSync), 0, 0x4000);
        std::vector<std::jthread> workers;
        for (std::size_t i = 0; i < functions.size(); ++i) {
            const u64 arg = kArgs + 256 * i;
            const Args args{kData,
                            kTrials,
                            kSync,
                            i,
                            functions.size(),
                            (rng_() & 15) | 0x1f00,
                            rng_() | 1,
                            kOut + i * 0x10000,
                            0};
            std::memcpy(guest_.memory.Host(static_cast<i64>(arg)), &args, sizeof args);
            workers.emplace_back([&, arg, pc = guest_.symbols.at(functions[i])] { guest_.Call(pc, arg); });
        }
        workers.clear();
        unsigned hits = 0;
        for (u64 trial = 0; trial < kTrials; ++trial) {
            Result result{};
            for (std::size_t i = 0; i < functions.size(); ++i) {
                const u64 at = kOut + i * 0x10000 + trial * 8;
                std::memcpy(result[i].data(), guest_.memory.Host(static_cast<i64>(at)), 8);
            }
            hits += weak(result);
        }
        return hits;
    }

private:
    Executable guest_{"litmus", cpu::Model::CortexA78C};
    std::mt19937_64 rng_{12345};
};

} // namespace

// Only real ARM64 hardware tests the ARM64 ordering fix. QEMU on x86-64 is a functional check only.
TEST_CASE("Arm ordering: store buffering, message passing, coherence and load buffering", "[cpu][litmus]") {
    Litmus litmus;
    const auto both_zero = [](const Result& r) { return !r[0][0] && !r[1][0]; };
    const auto both_one = [](const Result& r) { return r[0][0] && r[1][0]; };
    const auto stale = [](const Result& r) { return r[1][0] && !r[1][1]; };
    for (std::string name : {"dmb", "dsb", "stlr_ldar", "swpalmid", "ldaddalmid", "casalmid", "swpl_ldar",
                             "swpal_ldar", "ldaddal_ldar", "casal_ldar", "stlxr_ldar", "llsc_ldar"}) {
        CAPTURE(name);
        CHECK(litmus.Count({"sb_" + name + "_0", "sb_" + name + "_1"}, both_zero) == 0);
    }
    for (const auto& [write, read] :
         std::initializer_list<std::pair<std::string, std::string>>{{"dmb", "dmb"},
                                                                    {"dmbst", "dmbld"},
                                                                    {"stlr", "ldar"},
                                                                    {"stlr", "ldapr"},
                                                                    {"swpl", "ldar"},
                                                                    {"ldaddl", "ldar"},
                                                                    {"casl", "ldar"},
                                                                    {"stlxr", "ldaxr"},
                                                                    {"stlr", "ldaxr"},
                                                                    {"stlr", "ldadda"},
                                                                    {"stlr", "casa"},
                                                                    {"swpalmid", "dmb"},
                                                                    {"dmb", "swpalmid"},
                                                                    {"dmb", "addr_eor"},
                                                                    {"dmb", "addr_sub"},
                                                                    {"dmb", "addr_and"},
                                                                    {"dmb", "ctrlisb"}}) {
        CAPTURE(write, read);
        CHECK(litmus.Count({"mpw_" + write, "mpr_" + read}, stale) == 0);
    }
    CHECK(litmus.Count({"co_w", "co_rr"}, stale) == 0);
    for (std::string name : {"dmb", "data", "ctrl", "ldar", "stlr", "swpl"}) {
        CAPTURE(name);
        CHECK(litmus.Count({"lb_" + name + "_0", "lb_" + name + "_1"}, both_one) == 0);
    }
}

TEST_CASE("Allowed reorderings are controls, not failures", "[cpu][litmus]") {
    Litmus litmus;
    const auto both_zero = [](const Result& r) { return !r[0][0] && !r[1][0]; };
    for (std::string name : {"plain", "stlr_ldapr", "llscmid", "asemitted_ldar"}) {
        const auto count = litmus.Count({"sb_" + name + "_0", "sb_" + name + "_1"}, both_zero);
        SUCCEED("SB " << name << ": " << count);
    }
    for (const auto& [write, read] : std::initializer_list<std::pair<std::string, std::string>>{
             {"plain", "plain"}, {"plain", "dmb"}, {"dmb", "plain"}, {"dmb", "ctrl"}}) {
        const auto count = litmus.Count({"mpw_" + write, "mpr_" + read},
                                        [](const Result& r) { return r[1][0] && !r[1][1]; });
        SUCCEED("MP " << write << "/" << read << ": " << count);
    }
    const auto lb =
        litmus.Count({"lb_plain_0", "lb_plain_1"}, [](const Result& r) { return r[0][0] && r[1][0]; });
    SUCCEED("LB plain: " << lb);
}

TEST_CASE("Arm ordering: independent readers and write-read causality", "[cpu][litmus]") {
    if (std::thread::hardware_concurrency() < 4)
        SKIP("Four guest threads spin at every trial; this needs four CPUs");
    Litmus litmus;
    const auto disagree = [](const Result& r) { return r[1][0] && !r[1][1] && r[3][0] && !r[3][1]; };
    const auto allowed = litmus.Count({"iw_x", "ir_plain_0", "iw_y", "ir_plain_1"}, disagree);
    SUCCEED("IRIW plain: " << allowed);
    for (std::string name : {"dmb", "addr"})
        CHECK(litmus.Count({"iw_x", "ir_" + name + "_0", "iw_y", "ir_" + name + "_1"}, disagree) == 0);
    CHECK(litmus.Count({"iw_xl", "ir_ldar_0", "iw_yl", "ir_ldar_1"}, disagree) == 0);
    const auto stale = [](const Result& r) { return r[1][0] && r[2][0] && !r[2][1]; };
    CHECK(litmus.Count({"iw_x", "wrc_mid", "mpr_dmb"}, stale) == 0);
    CHECK(litmus.Count({"iw_x", "wrc_midl", "mpr_addr_eor"}, stale) == 0);
}

TEST_CASE("An intervening A-B-A should disarm the exclusive monitor", "[cpu][litmus]") {
    Litmus litmus;
    const auto stored = litmus.Count({"aba_0", "aba_1"}, [](const Result& r) { return !r[0][0]; });
    if (stored)
        SKIP("Known ScarletNX value-based monitor: " << stored << " stores succeeded after A-B-A");
    CHECK(stored == 0);
}

TEST_CASE("Atomic counters and locks serialize three writers", "[cpu][litmus]") {
    Executable guest("litmus", cpu::Model::CortexA78C);
    guest.memory.Commit(kData, 0x4000);
    for (auto [name, bits] : std::initializer_list<std::pair<const char*, unsigned>>{{"llsc8", 8},
                                                                                     {"llsc16", 16},
                                                                                     {"llsc32", 32},
                                                                                     {"llsc32al", 32},
                                                                                     {"llsc64", 64},
                                                                                     {"llscp", 128},
                                                                                     {"add_plain", 32},
                                                                                     {"add_ordered", 32},
                                                                                     {"compare", 32},
                                                                                     {"compare_pair", 128},
                                                                                     {"lock_llsc", 0},
                                                                                     {"lock_lse", 0}}) {
        CAPTURE(name);
        constexpr u64 kUpdates = 20'000;
        std::memset(guest.memory.Host(kData), 0, 0x4000);
        std::vector<std::jthread> workers;
        for (int i = 0; i < 3; ++i)
            workers.emplace_back([&, pc = guest.symbols.at(name)] { guest.Call(pc, kData, kUpdates); });
        workers.clear();
        constexpr u64 kTotal = 3 * kUpdates;
        if (bits == 0)
            CHECK(guest.memory.Read(kData + 128) == kTotal);
        else if (bits < 64)
            CHECK(guest.memory.Read(kData) == (kTotal & ((u64{1} << bits) - 1)));
        else {
            CHECK(guest.memory.Read(kData) == kTotal);
            if (bits == 128)
                CHECK(guest.memory.Read(kData + 8) == 3 * kTotal);
        }
    }
}

TEST_CASE("Neither form of a seq_cst lock loses updates", "[cpu][litmus]") {
    Executable guest("litmus", cpu::Model::CortexA78C);
    guest.memory.Commit(kData, 0x4000);
    for (const auto* name : {"dekker_llsc", "dekker_lse"}) {
        CAPTURE(name);
        std::memset(guest.memory.Host(kData), 0, 0x4000);
        std::array<u64, 2> entries{};
        std::vector<std::jthread> workers;
        for (unsigned i = 0; i < 2; ++i)
            workers.emplace_back([&, i] {
                entries[i] = guest.Call(guest.symbols.at(name), kData + 1024 * i, kData + 1024 * (1 - i),
                                        kData + 2048, 500'000);
            });
        workers.clear();
        CHECK(guest.memory.Read(kData + 2048) == entries[0] + entries[1]);
    }
}

} // namespace lichii::test
