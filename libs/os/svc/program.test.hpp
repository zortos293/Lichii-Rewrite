#pragma once

#include "os/kernel/kernel.results.hpp"
#include "os/kernel/memory/memory.hpp"
#include "os/svc/guest.hpp"

#include <catch2/catch_test_macros.hpp>

namespace lichii::os::svc {
namespace {

using namespace std::chrono_literals;
using namespace result::svc;
constexpr u64 kCode = 0x8000000;
constexpr u64 kData = 0x100000;
constexpr u64 kShared = 0x200000;
constexpr u64 kSize = 0x10000;
constexpr u32 kReadTls = 0xd53bd069;

struct Program {
    explicit Program(std::span<const u32> code, memory::Options options = {.direct_cpu = true},
                     bool a64 = true, u64 process_id = 81) {
        auto arena = memory::Arena::Create(32, options);
        REQUIRE(arena);
        const auto bytes = std::span{reinterpret_cast<const u8*>(code.data()), code.size_bytes()};
        REQUIRE(arena->Map(kCode, kSize, MemoryType::Code, MemoryPermission::ReadExecute, bytes).Ok());
        REQUIRE(arena->Map(kData, kSize, MemoryType::CodeData, MemoryPermission::ReadWrite).Ok());
        auto limits = arena->Limits();
        ProcessInfo info{.id = process_id, .name = "test", .is_64bit = a64};
        if (arena->CpuBase() && a64) {
            const std::array images{cpu::CodeImage{kCode, kSize, {}}};
            auto backend = cpu::Process::Create({.model = cpu::Model::CortexA57,
                                                 .isa = cpu::Isa::A64,
                                                 .arena = {arena->CpuBase(), 32},
                                                 .modules = images});
            REQUIRE(backend.has_value());
            process = MakeRef<Process>(info, std::move(arena), limits);
            process->AttachCpu(std::move(*backend));
        } else {
            process = MakeRef<Process>(info, std::move(arena), limits);
        }
        service::InstallFamilies(*registry);
        guest = std::make_unique<Guest>(process, registry);
        initial.x[20] = kData;
    }

    void Run() {
        REQUIRE(guest->Start(initial).Ok());
        REQUIRE(guest->Wait(Clock::now() + 10s));
        guest->Join();
        CHECK(process->Handles().Count() == 0);
        CHECK(process->Limits().Current(LimitableResource::Threads) == 0);
    }

    u64 Read(u64 offset) const { return process->Memory().Read<u64>(kData + offset).value(); }

    Ref<Process> process;
    std::shared_ptr<service::ServiceRegistry> registry = std::make_shared<service::ServiceRegistry>();
    std::unique_ptr<Guest> guest;
    cpu::Registers initial{.sp = kData + kSize, .pc = kCode};
};

} // namespace
} // namespace lichii::os::svc
