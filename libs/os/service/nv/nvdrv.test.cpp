#include "os/service/vi/client.test.hpp"

#include "base/unimplemented.hpp"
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

TEST_CASE_METHOD(Nv, "nvmap keeps the requested alignment separate from page-aligned CPU backing") {
    Initialize();
    const auto fd = Open("/dev/nvmap");
    const auto handle = Map(fd, 0xc0080101, {8192})[1];
    constexpr u32 kAddress = kBacking + 4096;
    constexpr u32 kAlignment = 128 * 1024;
    static_assert(kAddress % 4096 == 0 && kAddress % kAlignment != 0);

    Map(fd, 0xc0200104, {handle, 0, 1, 3 * 4096, 0, 0, kAddress}, 4);
    Map(fd, 0xc0200104, {handle, 0, 1, kAlignment, 0, 0, kAddress + 1}, 4);
    auto& arena = dynamic_cast<memory::Arena&>(process->Memory());
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::Read).Ok());
    Map(fd, 0xc0200104, {handle, 0, 1, kAlignment, 0, 0, kAddress}, 4);
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::ReadWrite).Ok());

    Map(fd, 0xc0200104, {handle, 0, 1, kAlignment, 0, 0, kAddress});
    Map(fd, 0xc0200104, {handle, 0, 1, 4096, 0, 0, kAddress + 4096}, 4);
    REQUIRE(Map(fd, 0xc00c0109, {handle, 2})[2] == kAlignment);
    REQUIRE(Map(fd, 0xc00c0109, {handle, 3})[2] == kAddress);
    REQUIRE(Map(fd, 0xc0180105, {handle}) == Args{handle, 0, kAddress, 0, 8192, 0});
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

constexpr u32 kGetCharacteristics = 0xc0b04705;

TEST_CASE_METHOD(Nv, "control GPU returns Switch 1 characteristics inline without enabling channels") {
    Initialize();
    const auto fd = Open("/dev/nvhost-ctrl-gpu");
    auto& mem = process->Memory();
    constexpr u32 kSize = 0xb0;
    using Buffer = std::array<u32, kSize / 4 + 1>;
    Buffer input{0xa0, 0, 1};
    input.back() = 0xfeedface;
    REQUIRE(mem.Write(kIn, input));
    REQUIRE(Send(driver, Ioctl(fd, kGetCharacteristics, kSize, kIn))[8] == 0);
    const auto result = mem.Read<Buffer>(kIn).value();
    REQUIRE(result == Buffer{0xa0, 0,     1,       0,    0x120,      0xb,     0xa1,    1,  0x40000,
                             0,    0,     0,       2,    0x20,       0x20000, 0x20000, 27, 0,
                             1,    0x503, 0x503,   0x80, 40,         0,       0,       0,  0,
                             0,    0,     0,       0,    0,          1,       0,       2,  1,
                             0,    1,     0x21d70, 0,    0x30326d67, 0x62,    0,       0,  0xfeedface});
    REQUIRE(mem.Write(kIn, std::array<u64, 2>{0x100, 0x123456789abcdef0}));
    REQUIRE(mem.Write(kOut, input));
    REQUIRE(Send(driver, Ioctl(fd, kGetCharacteristics, kSize + 4))[8] == 0);
    REQUIRE(mem.Read<u64>(kOut) == 0xa0);
    REQUIRE(mem.Read<u64>(kOut + 8) == 0x123456789abcdef0);
    REQUIRE(mem.Read<u32>(kOut + kSize) == input.back());
    REQUIRE(Open("/dev/nvhost-as-gpu", 0x30003) == 0xffffffff);
    REQUIRE(Open("/dev/nvhost-gpu", 0x30003) == 0xffffffff);
}

TEST_CASE_METHOD(Nv, "control GPU refuses malformed characteristics without modifying output") {
    Initialize();
    const auto fd = Open("/dev/nvhost-ctrl-gpu");
    auto& mem = process->Memory();
    std::array<u8, 176> guard;
    guard.fill(0xcd);
    REQUIRE(mem.Write(kOut, guard));
    REQUIRE(mem.Write(kIn, Args{160, 0, 1}));
    auto query = [fd](u32 in, u32 out) {
        return Request(1, 2)
            .Pointer(kIn, in)
            .Map(0, 0, true)
            .Map(kOut, out)
            .Arg(0, fd)
            .Arg(1, kGetCharacteristics);
    };
    REQUIRE(Send(driver, query(175, 176))[8] == 4);
    REQUIRE(Send(driver, query(176, 175))[8] == 4);
    REQUIRE(Send(driver, Ioctl(fd, 0x80b04705, 176))[8] == 1);
    REQUIRE(Send(driver, Ioctl(fd, 0xc0e04705, 224))[8] == 1);
    for (const auto& header : {Args{159, 0, 1}, Args{160}, Args{0, 0, 1}}) {
        REQUIRE(mem.Write(kIn, header));
        REQUIRE(Send(driver, Ioctl(fd, kGetCharacteristics, 176))[8] == 4);
    }
    REQUIRE(mem.Read<decltype(guard)>(kOut).value() == guard);
}

TEST_CASE_METHOD(Nv, "control GPU reports Zcull geometry in the output-only Switch 1 layout") {
    Initialize();
    const auto fd = Open("/dev/nvhost-ctrl-gpu");
    auto& mem = process->Memory();
    auto query = [fd](u32 out) {
        return Request(1, 2).Pointer().Map(0, 0, true).Map(kOut, out).Arg(0, fd).Arg(1, 0x80284702u);
    };
    using Buffer = std::array<u32, 11>;
    Buffer guard;
    guard.fill(0xcdcdcdcd);
    REQUIRE(mem.Write(kOut, guard));
    REQUIRE(Send(driver, query(39))[8] == 4);
    REQUIRE(Send(driver, Ioctl(fd, 0xc0284702, 40))[8] == 1);
    REQUIRE(mem.Read<Buffer>(kOut).value() == guard);
    REQUIRE(Send(driver, query(40))[8] == 0);
    REQUIRE(mem.Read<Buffer>(kOut).value() ==
            Buffer{32, 32, 1024, 2048, 32, 32, 192, 32, 64, 16, 0xcdcdcdcd});
}

constexpr u32 kRegister = 0xc004001f;
constexpr u32 kUnregister = 0xc0040020;

TEST_CASE_METHOD(Nv, "host control owns registered event slots for the lifetime of each descriptor") {
    Initialize();
    const auto fd = Open(std::string_view{"/dev/nvhost-ctrl\0", 17});
    const auto other = Open("/dev/nvhost-ctrl");
    auto query = Request(4, 2).Arg(0, fd).Arg(1, 0x10000000u);
    REQUIRE(Send(driver, query)[8] == 4);
    Map(fd, kRegister, {0});
    const auto event = GetEvent(driver, query);
    REQUIRE_FALSE(event->IsSignaled());
    REQUIRE(GetEvent(driver, Request(4, 2).Arg(0, fd).Arg(1, 0u)) == event);
    Map(other, kRegister, {0});
    REQUIRE(GetEvent(driver, Request(4, 2).Arg(0, other).Arg(1, 0x10000000u)) != event);
    Map(fd, kRegister, {0});
    const auto replacement = GetEvent(driver, query);
    REQUIRE(replacement != event);
    REQUIRE(Map(fd, kRegister, {63}) == Args{63});
    auto last = Request(4, 2).Arg(0, fd).Arg(1, 0x1000003fu);
    const auto distinct = GetEvent(driver, last);
    REQUIRE(distinct != event);
    Map(fd, kUnregister, {0});
    REQUIRE(Send(driver, query)[3] == 0);
    REQUIRE(GetEvent(driver, last) == distinct);
    Map(fd, kRegister, {0});
    REQUIRE(GetEvent(driver, query) != replacement);
    REQUIRE(Send(driver, Request(2, 1).Arg(0, fd))[8] == 0);
    REQUIRE(Send(driver, last)[8] == 8);
    REQUIRE(Open("/dev/nvhost-ctrl") == fd);
    REQUIRE(Send(driver, last)[8] == 4);
    REQUIRE_FALSE(distinct->IsSignaled());
}

TEST_CASE_METHOD(Nv, "host control rejects malformed slots, GPU ioctls and unsupported waits") {
    Initialize();
    const auto fd = Open("/dev/nvhost-ctrl");
    const auto gpu = Open("/dev/nvhost-ctrl-gpu");
    REQUIRE(process->Memory().Write(kIn, 1u));
    REQUIRE(Send(driver, Ioctl(fd, kRegister, 3))[8] == 4);
    auto short_output =
        Request(1, 2).Pointer(kIn, 4).Map(0, 0, true).Map(kOut, 3).Arg(0, fd).Arg(1, kRegister);
    REQUIRE(Send(driver, short_output)[8] == 4);
    auto query = Request(4, 2).Arg(0, fd).Arg(1, 0x10000001u);
    REQUIRE(Send(driver, query)[8] == 4);
    REQUIRE(Send(driver, Ioctl(fd, kRegister, 4, kIn))[8] == 0);
    const auto event = GetEvent(driver, query);
    REQUIRE(GetEvent(driver, Request(4, 2).Arg(0, gpu).Arg(1, 1u)) != event);
    for (const u32 id : {64u, 0x10000041u, 0x10010001u, 0x20000001u}) {
        Map(fd, kRegister, {id}, 4);
        Map(fd, kUnregister, {id}, 4);
        REQUIRE(Send(driver, Request(4, 2).Arg(0, fd).Arg(1, id))[8] == 4);
    }
    Map(gpu, kRegister, {1}, 1);
    Map(fd, 0x80044701, {}, 1);
    Map(fd, 0xc010001e, {1, 1, 0xffffffff, 1}, 1);
    REQUIRE(std::ranges::any_of(UnimplementedCalls(), [](const auto& call) {
        return call.name == "nns::nvdrv::INvDrvServices::Ioctl::HostControl";
    }));
    REQUIRE(GetEvent(driver, query) == event);
    REQUIRE_FALSE(event->IsSignaled());
}

} // namespace
} // namespace lichii::os::service::nv
