#include "cpu/aot/builder.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <semaphore>

#include <catch2/catch_test_macros.hpp>

#include "cpu/aot/cache.hpp"
#include "cpu/core/process.hpp"
#include "cpu/testing/a64.hpp"
#include "cpu/testing/guest.hpp"

namespace lichii::cpu::aot {
namespace {

namespace fs = std::filesystem;

struct Directory {
    fs::path path = fs::temp_directory_path() / ("lichii-aot-" + std::to_string(std::random_device{}()));
    fs::path file = path / "aot.cache";

    Directory() { REQUIRE(fs::create_directory(path)); }
    ~Directory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

TEST_CASE("Only a complete snapshot replaces the previous set of modules") {
    Directory directory;
    const Digest key{1, 2};
    const Images images{{3, 4, 5}, std::vector<u8>(65536, 6)};
    Cache cache(directory.path, key);
    for (const auto& image : images)
        REQUIRE(cache.Append(image));
    REQUIRE(cache.Commit());
    const auto size = fs::file_size(directory.file);
    CHECK(size < images[1].size());
    const auto partial = directory.path / "aot.cache.123.tmp";
    for (auto offset : {0ull, 1ull, 32ull, 64ull, size - 1ull, size + 0ull}) {
        fs::copy_file(directory.file, partial);
        fs::resize_file(partial, offset);
        CHECK(Cache(directory.path, key).Read(2) == images);
        CHECK_FALSE(fs::exists(partial));
    }
    CHECK(cache.Read(1).empty());
    CHECK(cache.Read(3).empty());
    CHECK(Cache(directory.path, Digest{2, 1}).Read(2).empty());
    Cache replacement(directory.path, key);
    REQUIRE(replacement.Append(images.front()));
    REQUIRE(replacement.Commit());
    CHECK(cache.Read(1) == Images{images.front()});
}

TEST_CASE("A truncated, corrupt or oversized file is a cache miss") {
    Directory directory;
    Cache cache(directory.path, {});
    REQUIRE(cache.Append(std::array<u8, 4>{1, 2, 3, 4}));
    REQUIRE(cache.Commit());
    SECTION("checksum") {
        std::fstream file(directory.file, std::ios::binary | std::ios::in | std::ios::out);
        file.seekp(-1, std::ios::end);
        file.put(0);
        REQUIRE(file);
    }
    SECTION("partial header") {
        fs::resize_file(directory.file, 63);
    }
    SECTION("partial frame") {
        fs::resize_file(directory.file, fs::file_size(directory.file) - 1);
    }
    SECTION("too large") {
        fs::resize_file(directory.file, Cache::kPackedLimit + 1);
    }
    CHECK(cache.Read(1).empty());
}

TEST_CASE("Only a matching native image can complete on the caller") {
    using namespace test::a64;
    Directory directory;
    test::GuestMemory memory;
    constexpr u64 kBase = 0x10000;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 7), Svc(0), kReturn});
    const std::array entries{kBase};
    std::array modules{CodeImage{kBase, 4096, entries}};
    ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), modules, directory.path};
    const auto run = [&](bool hit) {
        std::thread::id publisher;
        auto worker = Start(config, 17, [&](u64 generation, LxSnxModule* module) {
            if (generation == 17 && (lx_snx_module_cached(module) != 0) == hit)
                publisher = std::this_thread::get_id();
            lx_snx_module_free(module);
            return true;
        });
        CHECK(worker.joinable() == !hit);
        if (worker.joinable())
            worker.join();
        REQUIRE(publisher != std::thread::id{});
        CHECK((publisher == std::this_thread::get_id()) == hit);
    };
    run(false);
    REQUIRE(fs::exists(directory.file));
    run(true);
    SECTION("a valid archive but not a loadable host module") {
        Digest key;
        REQUIRE(std::ifstream(directory.file, std::ios::binary)
                    .read(reinterpret_cast<char*>(key.data()), key.size()));
        Cache invalid(directory.path, key);
        REQUIRE(invalid.Append(std::array<u8, 4>{0, 1, 2, 3}));
        REQUIRE(invalid.Commit());
        REQUIRE(invalid.Read(1).size() == 1);
        run(false);
        run(true);
    }
    SECTION("patch outside discovered code") {
        memory.Write(kBase + 4092, {kReturn});
        run(false);
        run(true);
    }
    SECTION("guest features") {
        config.model = Model::CortexA78C;
        run(false);
        run(true);
    }
    SECTION("entry points") {
        const std::array more{kBase, kBase + 8};
        modules[0].entries = more;
        run(false);
        run(true);
    }
    SECTION("layout") {
        memory.Write(kBase + 4096, {Movz(0, 7), Svc(0), kReturn});
        const std::array relocated{kBase + 4096};
        modules[0] = {kBase + 4096, 4096, relocated};
        run(false);
        run(true);
    }
    SECTION("no persistence") {
        config.cache_directory.clear();
        run(false);
        run(false);
    }
    SECTION("A32 and unseeded images stay off this path") {
        config.isa = Isa::A32;
        CHECK_FALSE(Start(config, 17, {}).joinable());
        config.isa = Isa::A64;
        modules[0].entries = {};
        CHECK_FALSE(Start(config, 17, {}).joinable());
    }
}

TEST_CASE("JIT execution continues through publication and the next launch has no misses") {
    using namespace test::a64;
    using namespace std::chrono_literals;
    Directory directory;
    test::GuestMemory memory;
    constexpr u64 kBase = 0x8000000;
    constexpr u64 kFar = kBase + (1ull << 32);
    constexpr u32 kCount = 1024;
    memory.Commit(kBase, 0x4000);
    memory.Commit(kFar, 0x4000);
    std::array<u64, kCount> entries;
    for (u32 i = 0; i < kCount; ++i) {
        entries[i] = kBase + 16 * i;
        memory.Write(entries[i], {AddImmediate(0, 0, i + 1), Svc(i), kReturn});
    }
    const std::array distant{kFar};
    memory.Write(kFar, {AddImmediate(0, 0, 7), Svc(kCount), kReturn});
    const std::array modules{CodeImage{kFar, 4096, distant}, CodeImage{kBase, 0x4000, entries}};
    const ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), modules, directory.path};

    for (bool warm : {false, true}) {
        CAPTURE(warm);
        auto result = RecompiledProcess::Create(config);
        REQUIRE(result);
        auto& process = **result;
        std::binary_semaphore running(0);
        std::atomic<unsigned> published{};
        auto worker = Start(config, process.Generation(), [&](u64 generation, LxSnxModule* module) {
            if (!warm && !published && !running.try_acquire_for(20s))
                return false;
            if (!process.Publish(generation, module))
                return false;
            ++published;
            return true;
        });
        REQUIRE(worker.joinable() == !warm);
        test::ScriptedHost host;
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        bool entered = false;
        u32 step{};
        host.svc = [&](Registers& r, u32 number) {
            if (!entered) {
                running.release();
                entered = true;
            }
            if (number != step || std::chrono::steady_clock::now() >= deadline)
                return Next::Exit;
            if (published != modules.size()) {
                r.x[0] = 0;
                r.pc = kBase;
                return Next::Resume;
            }
            if (++step > kCount)
                return Next::Exit;
            r.pc = step == kCount ? kFar : entries[step];
            return Next::Resume;
        };
        Registers registers{.pc = kBase};
        process.NewThread(host)->Run(registers);
        if (worker.joinable())
            worker.join();
        REQUIRE_FALSE(host.exception);
        REQUIRE(published == modules.size());
        CHECK(step == kCount + 1);
        CHECK(registers.x[0] == kCount * (kCount + 1) / 2 + 7);
        CHECK(process.GetStats().misses == (warm ? 0 : 1));
        REQUIRE(fs::exists(directory.file));
        if (warm) {
            CHECK(process.GetStats().cached >= modules.size());
            memory.Write(kFar, {Movz(0, 42)});
            process.Invalidate(kFar, 4);
            registers = {.pc = kFar};
            host.svc = {};
            process.NewThread(host)->Run(registers);
            REQUIRE_FALSE(host.exception);
            CHECK(registers.x[0] == 42);
            CHECK(process.GetStats().misses == 1);
        }
    }
}

TEST_CASE("An edit rejects the outstanding module and leaves its slot to the JIT") {
    using namespace test::a64;
    Directory directory;
    test::GuestMemory memory;
    constexpr u64 kBase = 0x8000000;
    memory.Commit(kBase, 0x4000);
    memory.Write(kBase, {Movz(0, 1), Svc(0), kReturn});
    const std::array entries{kBase};
    const std::array modules{CodeImage{kBase, 4096, entries}};
    ProcessConfig config{Model::CortexA57, Isa::A64, memory.arena(), modules, directory.path};
    auto result = RecompiledProcess::Create(config);
    REQUIRE(result);
    auto& process = **result;
    bool rejected = false;
    auto worker = Start(config, process.Generation(), [&](u64 generation, LxSnxModule* module) {
        memory.Write(kBase, {Movz(0, 42)});
        process.Invalidate(kBase, 4);
        rejected = !process.Publish(generation, module);
        return !rejected;
    });
    REQUIRE(worker.joinable());
    worker.join();
    REQUIRE(rejected);
    CHECK_FALSE(fs::exists(directory.file));
    test::ScriptedHost host;
    Registers registers{.pc = kBase};
    process.NewThread(host)->Run(registers);
    REQUIRE_FALSE(host.exception);
    CHECK(registers.x[0] == 42);
    CHECK(process.GetStats().misses == 1);
}

} // namespace
} // namespace lichii::cpu::aot
