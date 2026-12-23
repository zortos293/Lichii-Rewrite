#include "os/service/vi/client.test.hpp"

#include "os/kernel/kernel.results.hpp"

namespace lichii::os::service::nv {
namespace {
using namespace display_test;

struct Nv : Client {
    Handle driver = Service("nvdrv");

    Handle Transfer() {
        auto transfer = MakeRef<TransferMemory>(process, kBacking, 4096u, MemoryPermission::None);
        return process->Handles().Add(transfer).value();
    }

    void Initialize() {
        auto memory = Transfer();
        auto request = Request(3, 1).Special(false, {kCurrentProcess, memory}).Arg(0, 4096u);
        REQUIRE(Send(driver, request)[8] == 0);
        REQUIRE(process->Handles().Close(memory));
    }

    u32 Open(std::string_view path, u32 error = 0) {
        auto* buffer = process->Memory().Access(kIn, path.size(), MemoryPermission::Write);
        REQUIRE(buffer);
        std::memcpy(buffer, path.data(), path.size());
        auto reply = Send(driver, Request(0).Map(kIn, static_cast<u32>(path.size()), true));
        REQUIRE(reply[9] == error);
        return reply[8];
    }

    Request Ioctl(u32 fd, u32 code, u32 size, u32 out = kOut) {
        return Request(1, 2).Pointer().Map(kIn, size, true).Map(out, size).Arg(0, fd).Arg(1, code);
    }

    using Args = std::array<u32, 8>;
    Args Map(u32 fd, u32 code, Args args, u32 error = 0) {
        auto& mem = process->Memory();
        REQUIRE(mem.Write(kIn, args));
        REQUIRE(mem.Write(kOut, Args{0xdeadbeef}));
        const auto size = (code >> 16) & 0x3fff;
        REQUIRE(Send(driver, Ioctl(fd, code, size))[8] == error);
        const auto result = mem.Read<Args>(kOut).value();
        if (error) {
            REQUIRE(result == Args{0xdeadbeef});
        }
        return result;
    }
};

TEST_CASE_METHOD(Nv, "nvdrv startup checks transferred handles and shares state with CloneCurrentObjectEx") {
    REQUIRE(Open("/dev/nvmap", 3) == 0xffffffff);
    const auto transfer = Transfer();
    Send(driver, Request(3, 1).Special(false, {kCurrentProcess, driver}).Arg(0, 4096u),
         result::svc::kInvalidHandle);
    REQUIRE(Send(driver, Request(3, 1).Special(false, {kCurrentProcess, transfer}).Arg(0, 8192u))[8] == 4);
    Initialize();
    auto clone = Request(4, 1).Arg(0, 1u);
    clone.words[0] = 5;
    const auto other = Object(driver, clone);
    REQUIRE(Send(other, Request(8, 2).Special(true).Arg(0, 81ULL))[8] == 0);
    REQUIRE(Send(driver, Request(8, 2).Special(true).Arg(0, 82ULL))[8] == 8);
    Send(driver, Request(13, 2).Arg(0, 1ULL));
    Send(other, Request(13, 2).Arg(0, 2ULL), result::svc::kInvalidState);
    REQUIRE(Open("/dev/null", 0x30003) == 0xffffffff);
    REQUIRE(Open(std::string_view{"/dev/nvmap\0x", 12}, 0x30003) == 0xffffffff);
    const auto fd = Open("/dev/nvmap");
    REQUIRE(fd == 1);
    REQUIRE(Send(other, Request(2, 1).Arg(0, fd))[8] == 0);
    REQUIRE(Send(driver, Request(2, 1).Arg(0, fd))[8] == 8);
    REQUIRE(Send(Service("nvdrv:a"), Request(2, 1).Arg(0, fd))[8] == 3);
}

TEST_CASE_METHOD(Nv, "nvmap ioctls check guest backing and return it on last free") {
    Initialize();
    auto fd = Open("/dev/nvmap");
    const auto handle = Map(fd, 0xc0080101, {8192})[1];
    REQUIRE(handle != 0);
    const auto id = Map(fd, 0xc008010e, {0, handle})[0];
    REQUIRE(Map(fd, 0xc0080103, {id})[1] == handle);
    for (const u32 invalid : {0u, kBacking + 1, 0x3f000u, 0x40000u}) {
        Map(fd, 0xc0200104, {handle, 0, 2, 4096, 7, 0, invalid}, 4);
    }
    constexpr u32 kAddress = kBacking + 4096;
    Map(fd, 0xc0200104, {handle, 0, 2, 4096, 7, 0, kAddress});
    constexpr std::array<u32, 6> kProperties{8192, 4096, kAddress, 0x40000000, 7, 0};
    for (u32 i = 0; i < kProperties.size(); ++i) {
        REQUIRE(Map(fd, 0xc00c0109, {handle, i + 1})[2] == kProperties[i]);
    }
    REQUIRE(Map(fd, 0xc0180105, {handle, 0, 99, 99, 99, 99}) == Args{handle});
    REQUIRE(Map(fd, 0xc0180105, {handle}) == Args{handle, 0, kAddress, 0, 8192, 1});
    Map(fd, 0xc0080103, {id}, 11);
    Map(fd, 0xc0180105, {handle}, 11);
}

TEST_CASE_METHOD(Nv, "ioctl shape and permission failures cannot publish a mapping") {
    Initialize();
    const auto fd = Open("/dev/nvmap");
    auto& mem = process->Memory();
    REQUIRE(mem.Write(kIn, Args{4096}));
    constexpr u32 kCreate = 0xc0080101;
    Send(driver, Ioctl(fd, kCreate, 8, 0x40000), kSuccess, result::svc::kInvalidCurrentMemory);
    auto& arena = dynamic_cast<memory::Arena&>(mem);
    REQUIRE(arena.Protect(kBacking, 4096, MemoryPermission::Read).Ok());
    Send(driver, Ioctl(fd, kCreate, 8, kBacking), kSuccess, result::svc::kInvalidCurrentMemory);
    REQUIRE(Send(driver, Ioctl(fd, kCreate, 7))[8] == 4);
    REQUIRE(Send(driver, Ioctl(fd, 0xc0040101, 4))[8] == 1);
    REQUIRE(Send(driver, Ioctl(fd, 0x80080101, 8))[8] == 1);
    REQUIRE(Send(driver, Ioctl(fd, 0xc0080201, 8))[8] == 1);
    REQUIRE(Send(driver, Ioctl(fd, kCreate, 8, kIn))[8] == 0);
    REQUIRE(mem.Read<u32>(kIn + 4) == 1);
    auto request = Request(11, 2)
                       .Pointer()
                       .Pointer()
                       .Map(kIn, 8, true)
                       .Map(kExtra, 4, true)
                       .Map(kOut, 8)
                       .Arg(0, fd)
                       .Arg(1, kCreate);
    REQUIRE(Send(driver, request)[8] == 1);
}

TEST_CASE_METHOD(Nv, "control GPU: pointer input, mapped Ioctl3 outputs and event lifetime") {
    Initialize();
    const auto fd = Open("/dev/nvhost-ctrl-gpu");
    auto query = Request(4, 2).Arg(0, fd).Arg(1, 1u);
    auto event = GetEvent(driver, query);
    REQUIRE(GetEvent(driver, query) == event);
    auto& mem = process->Memory();
    REQUIRE(mem.Write(kIn, Args{4, 0, 0x12345678, 0x9abcdef0}));
    auto masks = [fd](u32 bytes) {
        return Request(12, 2)
            .Pointer(kIn, 24)
            .Map(0, 0, true)
            .Map(kOut, 24)
            .Map(kExtra, bytes)
            .Arg(0, fd)
            .Arg(1, 0xc0184706u);
    };
    REQUIRE(Send(driver, masks(3))[8] == 4);
    REQUIRE(Send(driver, masks(4))[8] == 0);
    REQUIRE(mem.Read<u32>(kOut + 8) == 0x12345678);
    REQUIRE(mem.Read<u32>(kOut + 16) == 3);
    REQUIRE(mem.Read<u32>(kExtra) == 3);
    REQUIRE(Send(driver, Request(2, 1).Arg(0, fd))[8] == 0);
    REQUIRE(Send(driver, masks(4))[8] == 8);
    auto reply = Send(driver, query);
    REQUIRE(reply[8] == 8);
    REQUIRE(reply[3] == 0);
    REQUIRE(Open("/dev/nvhost-ctrl-gpu") == fd);
    REQUIRE(GetEvent(driver, query) != event);
}

} // namespace
} // namespace lichii::os::service::nv
