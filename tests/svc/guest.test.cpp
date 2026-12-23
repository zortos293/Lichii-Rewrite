#include <vector>

#include "cpu/testing/a64.hpp"
#include "os/svc/program.test.hpp"

namespace lichii::os::svc {
namespace {

using namespace lichii::test::a64;

TEST_CASE("A64 lends heap pages to nvdrv until the copied transfer reference closes") {
    constexpr u32 kWorkSize = 0x4000;
    constexpr std::array code{AddImmediate(1, 23, 0),
                              Svc(1),
                              Store(0, 20),
                              AddImmediate(19, 1, 0),
                              Movz(2, kWorkSize),
                              Movz(3, 0),
                              Svc(0x15),
                              Store(0, 20, 8),
                              AddImmediate(24, 1, 0),
                              Store(1, 21, 16),
                              AddImmediate(0, 21, 0),
                              Movz(1, 0x1000),
                              AddImmediate(2, 22, 0),
                              Svc(0x22),
                              Store(0, 20, 16),
                              AddImmediate(0, 24, 0),
                              Svc(0x16),
                              Store(0, 20, 24),
                              AddImmediate(0, 20, 0x100),
                              AddImmediate(2, 19, 0),
                              Svc(6),
                              Store(0, 20, 32),
                              AddImmediate(0, 22, 0),
                              Svc(0x16),
                              Store(0, 20, 40),
                              Store(22, 19),
                              Svc(7)};
    Program program{code};
    auto& process = *program.process;
    auto session = MakeRef<ipc::Session>(program.registry->Open("nvdrv", process));
    const auto driver = process.Handles().Add(std::move(session)).value();
    constexpr u64 kMessage = kData + 0x1000;
    constexpr std::array<u32, 13> request{
        4, 0x80000009, 4, kCurrentProcess.value, 0, 0, 0, 0, 0x49434653, 0, 3, 0, kWorkSize};
    REQUIRE(process.Memory().Write(kMessage, request));
    program.initial.x[21] = kMessage;
    program.initial.x[22] = driver.value;
    program.initial.x[23] = 2 << 20;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    REQUIRE(program.Read(0) == 0);
    REQUIRE(program.Read(8) == 0);
    REQUIRE(program.Read(16) == 0);
    CHECK(program.Read(0x1010) == 0x4f434653);
    CHECK(program.Read(0x1018) == 0);
    CHECK(program.Read(0x1020) == 0);
    CHECK(program.Read(24) == 0);
    REQUIRE(program.Read(32) == 0);
    CHECK(program.Read(0x108) == kWorkSize);
    CHECK(program.Read(0x110) == (u64{memory::kLocked} << 32 | std::to_underlying(MemoryType::Normal)));
    CHECK(program.Read(0x118) == 0);
    CHECK(program.Read(40) == 0);
    CHECK(process.Memory().Read<u64>(program.Read(0x100)) == driver.value);
    CHECK(process.Limits().Current(LimitableResource::TransferMemories) == 0);
}

TEST_CASE("Recompiled A64 enters with real TLS and reaches sm: through both IPC buffers") {
    constexpr std::array code{Store(1, 20),
                              kReadTls,
                              Store(9, 20, 8),
                              Load(10, 9, 0x110),
                              Store(10, 20, 16),
                              ReadCounter(10),
                              Store(10, 20, 24),
                              Svc(0x1e),
                              Store(0, 20, 32),
                              ReadCounter(10),
                              Store(10, 20, 40),
                              AddImmediate(1, 20, 0x100),
                              Svc(0x1f),
                              Store(0, 20, 48),
                              AddImmediate(19, 1, 0),
                              Load(10, 20, 0x1000),
                              Store(10, 9),
                              Load(10, 20, 0x1008),
                              Store(10, 9, 8),
                              AddImmediate(0, 19, 0),
                              Svc(0x21),
                              Store(0, 20, 56),
                              Load(10, 9, 8),
                              Store(10, 20, 64),
                              AddImmediate(0, 20, 0),
                              AddImmediate(0, 0, 0x800),
                              AddImmediate(0, 0, 0x800),
                              Movz(1, 0x1000),
                              AddImmediate(2, 19, 0),
                              Svc(0x22),
                              Store(0, 20, 72),
                              AddImmediate(1, 21, 0),
                              Svc(0x24),
                              Store(1, 20, 80),
                              Movz(1, 18),
                              AddImmediate(2, 21, 0),
                              Movz(3, 0),
                              Svc(0x29),
                              Store(0, 20, 88),
                              Store(1, 20, 96),
                              Svc(7),
                              Brk(1)};
    Program program{code};
    program.initial.x[21] = kCurrentProcess.value;
    auto& memory = program.process->Memory();
    REQUIRE(memory.Write(kData + 0x100, "sm:"));
    REQUIRE(memory.Write(kData + 0x1000, std::array<u32, 4>{17, 2, 0x003a6d73, 0}));
    std::weak_ptr weak = program.registry;
    program.registry.reset();
    REQUIRE_FALSE(weak.expired());
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    REQUIRE_FALSE(weak.expired());
    CHECK(program.Read(80) == 81);
    CHECK(program.Read(88) == 0);
    CHECK(program.Read(96) == 0);
    CHECK(program.Read(0) != 0);
    CHECK(program.Read(0) == program.Read(16));
    CHECK(memory.Query(program.Read(8)).type == MemoryType::ThreadLocal);
    CHECK(program.Read(24) > 0);
    CHECK(program.Read(24) <= program.Read(32));
    CHECK(program.Read(32) <= program.Read(40));
    CHECK(program.Read(48) == 0);
    CHECK(program.Read(56) == 0);
    CHECK(program.Read(64) >> 32 != 0);
    CHECK(program.Read(72) == 0);
    CHECK(program.Read(0x1008) >> 32 != 0);
    CHECK(program.Read(0x1008) != program.Read(64));
    program.guest.reset();
    CHECK(weak.expired());
}

TEST_CASE("Recompiled A64 maps a read-only shared section, reads it, then unmaps it") {
    constexpr std::array code{AddImmediate(0, 19, 0),
                              AddImmediate(1, 21, 0),
                              AddImmediate(2, 22, 0),
                              Movz(3, 1),
                              Svc(0x13),
                              Store(0, 20),
                              Load(10, 21),
                              Store(10, 20, 8),
                              AddImmediate(0, 19, 0),
                              AddImmediate(1, 21, 0),
                              AddImmediate(2, 22, 0),
                              Svc(0x14),
                              Store(0, 20, 16),
                              Svc(7)};
    Program program{code};
    auto shared = memory::CreateShared(kSize, MemoryPermission::Read);
    REQUIRE(shared);
    shared->Bytes()[0] = 42;
    program.initial.x[19] = program.process->Handles().Add(shared).value().value;
    program.initial.x[21] = kShared;
    program.initial.x[22] = kSize;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    CHECK(program.Read(0) == 0);
    CHECK(program.Read(8) == 42);
    CHECK(program.Read(16) == 0);
    CHECK(program.process->Memory().Query(kShared).type == MemoryType::Free);
}

TEST_CASE("A64 creates, starts and waits for a higher priority guest thread on the same core") {
    constexpr std::array code{AddImmediate(1, 19, 0),
                              AddImmediate(2, 20, 0),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 40),
                              Movz(5, 0),
                              Svc(8),
                              Store(0, 20),
                              Store(1, 20, 8),
                              AddImmediate(0, 1, 0),
                              Svc(9),
                              Store(0, 20, 16),
                              AddImmediate(1, 20, 8),
                              Movz(2, 1),
                              SubImmediate(3, 2, 2),
                              Svc(0x18),
                              Store(0, 20, 24),
                              Svc(7),
                              kReadTls,
                              Store(9, 0, 32),
                              Load(10, 9, 0x110),
                              Store(10, 0, 40),
                              Svc(10),
                              Brk(2)};
    Program program{code};
    program.initial.x[19] = kCode + 17 * 4;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    CHECK(program.Read(0) == 0);
    CHECK(program.Read(8) != 0);
    CHECK(program.Read(16) == 0);
    CHECK(program.Read(24) == 0);
    CHECK(program.Read(32) != 0);
    CHECK(program.Read(40) == program.Read(8));
}

TEST_CASE("A64 threads report their placement through a stack borrowed from writable image data") {
    constexpr u64 offset = 0x4000;
    constexpr u64 stack = kCode + kSize;
    constexpr u64 size = 0x4000;
    constexpr std::array child{
        AddImmediate(1, 0, 0), Svc(0x10), SubImmediate(31, 31, 16), Store(0, 31), Svc(0x0c),
        Store(1, 31, 8),       Svc(10)};
    constexpr std::array parent{AddImmediate(1, 22, 0),
                                Svc(4),
                                Store(0, 20),
                                BranchNonzero(0, -4),
                                AddImmediate(1, 19, 0),
                                AddImmediate(2, 23, 0),
                                AddImmediate(3, 24, 0),
                                Svc(8),
                                Store(0, 20, 8),
                                Store(1, 20, 16),
                                AddImmediate(0, 1, 0),
                                Svc(9),
                                Store(0, 20, 24),
                                AddImmediate(1, 20, 16),
                                Movz(2, 1),
                                SubImmediate(3, 2, 2),
                                Svc(0x18),
                                Store(0, 20, 32),
                                AddImmediate(0, 21, 0),
                                AddImmediate(1, 22, 0),
                                Movz(2, size),
                                Svc(5),
                                Store(0, 20, 40),
                                Svc(7)};
    std::vector<u32> code{child.begin(), child.end()};
    code.insert(code.end(), parent.begin(), parent.end());
    for (auto [core, priority] : {std::pair{0u, 50u}, {1u, 43u}, {2u, 40u}}) {
        CAPTURE(core, priority);
        Program program{code};
        program.initial.pc += sizeof(child);
        program.initial.x[0] = stack;
        program.initial.x[2] = size;
        program.initial.x[4] = priority;
        program.initial.x[5] = core;
        program.initial.x[19] = kCode;
        program.initial.x[21] = stack;
        program.initial.x[22] = kData + offset;
        program.initial.x[23] = kCurrentThread.value;
        program.initial.x[24] = stack + size;
        program.Run();
        REQUIRE(program.Read(0) == 0);
        REQUIRE_FALSE(program.guest->Fault());
        CHECK(program.Read(8) == 0);
        CHECK(program.Read(24) == 0);
        CHECK(program.Read(32) == 0);
        CHECK(program.Read(40) == 0);
        CHECK(program.Read(offset + size - 16) == core);
        CHECK(program.Read(offset + size - 8) == priority);
    }
}

TEST_CASE("Direct launch refuses checked-only or A32 and never widens a partial host page") {
    constexpr std::array code{AddImmediate(0, 20, 0), Movz(1, 4096), Movz(2, 1), Svc(2),
                              Store(0, 20),           Svc(7)};
    Program checked{code, {.minimum_host_page = 16384}};
    CHECK(checked.guest->Start(checked.initial) == kInvalidState);
    Program no_id{code, {.direct_cpu = true}, true, 0};
    CHECK(no_id.guest->Start(no_id.initial) == kInvalidState);
    Program a32{code, {.direct_cpu = true}, false};
    CHECK(a32.guest->Start(a32.initial) == kInvalidState);
    Program large{code, {.minimum_host_page = 16384, .direct_cpu = true}};
    large.Run();
    REQUIRE_FALSE(large.guest->Fault());
    CHECK(large.Read(0) == kInvalidMemoryRegion.raw);
    CHECK(large.process->Memory().Query(kData).permission == MemoryPermission::ReadWrite);
}

TEST_CASE("A closed exited worker frees the last TLS slot for a new guest thread") {
    constexpr std::array code{Movz(24, 119),
                              AddImmediate(1, 19, 0),
                              Movz(2, 0),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 40),
                              Movz(5, 0),
                              Svc(8),
                              SubImmediate(24, 24, 1),
                              BranchNonzero(24, -7),
                              Store(0, 20),
                              Store(1, 20, 8),
                              AddImmediate(0, 1, 0),
                              Svc(9),
                              Store(0, 20, 16),
                              AddImmediate(1, 20, 8),
                              Movz(2, 1),
                              SubImmediate(3, 2, 2),
                              Svc(0x18),
                              Store(0, 20, 24),
                              AddImmediate(0, 21, 0),
                              Svc(0x0b),
                              AddImmediate(1, 19, 0),
                              Movz(2, 0),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 40),
                              Movz(5, 0),
                              Svc(8),
                              Store(0, 20, 48),
                              Load(0, 20, 8),
                              Svc(0x16),
                              Store(0, 20, 32),
                              AddImmediate(1, 19, 0),
                              Movz(2, 0),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 40),
                              Movz(5, 0),
                              Svc(8),
                              Store(0, 20, 40),
                              Svc(7),
                              Svc(10)};
    Program program{code};
    REQUIRE(program.process->Limits().SetLimit(LimitableResource::Threads, 120));
    program.initial.x[19] = kCode + sizeof(code) - sizeof(u32);
    program.initial.x[21] = 10'000'000;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    CHECK(program.Read(0) == 0);
    CHECK(program.Read(8) != 0);
    CHECK(program.Read(16) == 0);
    CHECK(program.Read(24) == 0);
    CHECK(program.Read(32) == 0);
    CHECK(program.Read(48) == kOutOfResource.raw);
    CHECK(program.Read(40) == 0);
}

TEST_CASE("A second core polls while the caller edits permissions, then exits on process stop") {
    constexpr std::array code{Svc(0x45),
                              Store(1, 20),
                              Store(2, 20, 8),
                              AddImmediate(1, 19, 0),
                              AddImmediate(2, 20, 0),
                              AddImmediate(3, 20, 0x800),
                              Movz(4, 44),
                              Movz(5, 1),
                              Svc(8),
                              AddImmediate(0, 1, 0),
                              Svc(9),
                              Movz(2, 1),
                              AddImmediate(1, 20, 8),
                              AddImmediate(3, 23, 0),
                              Svc(0x18),
                              Store(0, 20, 16),
                              AddImmediate(0, 21, 0),
                              AddImmediate(1, 22, 0),
                              Movz(2, 1),
                              Svc(2),
                              Store(0, 20, 24),
                              Svc(7),
                              Load(0, 0),
                              Svc(0x11),
                              AddImmediate(0, 0, 1),
                              Branch(-1)};
    Program program{code};
    auto& memory = dynamic_cast<memory::Arena&>(program.process->Memory());
    REQUIRE(memory.Map(kShared, kSize, MemoryType::CodeData, MemoryPermission::ReadWrite).Ok());
    program.initial.x[19] = kCode + 22 * 4;
    program.initial.x[21] = kShared;
    program.initial.x[22] = kSize;
    program.initial.x[23] = 5'000'000'000;
    program.Run();
    REQUIRE_FALSE(program.guest->Fault());
    CHECK(program.Read(16) == 0);
    CHECK(program.Read(24) == 0);
    CHECK(memory.Query(kShared).permission == MemoryPermission::Read);
}

TEST_CASE("An owner stop interrupts an infinite guest wait and joins exactly once") {
    constexpr std::array code{Movz(0, 0), Movz(1, 0), Movz(2, 0), SubImmediate(3, 2, 1), Svc(0x18), Brk(9)};
    Program program{code};
    REQUIRE(program.guest->Start(program.initial).Ok());
    CHECK_FALSE(program.guest->Wait(Clock::now() + 10ms));
    program.guest->Stop();
    REQUIRE(program.guest->Wait(Clock::now() + 2s));
    program.guest->Join();
    CHECK_FALSE(program.guest->Fault());
    CHECK(program.process->Handles().Count() == 0);
    CHECK(program.process->Limits().Current(LimitableResource::Threads) == 0);
}

} // namespace
} // namespace lichii::os::svc
