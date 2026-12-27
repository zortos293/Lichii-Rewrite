#include "os/service/vi/client.test.hpp"

#include "os/service/vi/vi.results.hpp"

namespace lichii::os::service::vi {
namespace {
using namespace display_test;
using result::vi::kOperationFailed;
using Arguments = std::array<u32, 8>;
using Registration = std::array<u32, 95>;
constexpr u32 kUsage = 0xb00;
constexpr u32 kAddress = kBacking + 4096;
constexpr std::array<u32, 5> kDequeue{1, 13, 9, 1, kUsage};

Registration Buffer(u32 id, u32 slot = 0, u32 offset = 0) {
    return {slot,       1,        364, 0,          0x47424652, 13, 9,      16,   1, kUsage, 42,   0, 0, 81,
            0xffffffff, id,       0,   0xdaffcaff, 42,         0,  kUsage, 1,    1, 16,     8192, 1, 0, 13,
            9,          0x532120, 1,   3,          64,         0,  offset, 0xfe, 4, 0,      0,    0, 0, 8192};
}

struct ProducerClient : Client {
    Handle app = Object(Service("vi:u"), Request(0, 1));
    Handle relay = Object(app, Request(100));
    Handle driver;
    u32 fd{};
    i32 binder{};

    ProducerClient() {
        OpenDriver();
        Send(app, Request(1011));
        Send(app, Request(2030, 4).Map(kOut, 0x3c));
        binder = process->Memory().Read<i32>(kOut + 24).value();
        Connect();
    }

    void OpenDriver() {
        driver = Service("nvdrv");
        InitializeDriver();
    }

    void InitializeDriver() {
        auto transfer = MakeRef<TransferMemory>(process, kBacking, 4096u, MemoryPermission::None);
        auto handle = process->Handles().Add(transfer).value();
        REQUIRE(Send(driver, Request(3, 1).Special(false, {kCurrentProcess, handle}).Arg(0, 4096u))[8] == 0);
        REQUIRE(process->Handles().Close(handle));
        constexpr char kDevice[] = "/dev/nvmap";
        REQUIRE(process->Memory().Write(kIn, kDevice));
        auto reply = Send(driver, Request(0).Map(kIn, sizeof(kDevice), true));
        REQUIRE(reply[9] == 0);
        fd = reply[8];
    }

    Arguments Map(u32 request, Arguments args) {
        REQUIRE(process->Memory().Write(kIn, args));
        const u32 size = request >> 16 & 0x3fff;
        auto call = Request(1, 2).Pointer().Map(kIn, size, true).Map(kOut, size).Arg(0, fd).Arg(1, request);
        REQUIRE(Send(driver, call)[8] == 0);
        return process->Memory().Read<Arguments>(kOut).value();
    }

    u32 Allocate(u32 size = 16384) {
        const u32 handle = Map(0xc0080101, {size})[1];
        Map(0xc0200104, {handle, 0, 0, 4096, 0, 0, kAddress});
        return Map(0xc008010e, {0, handle})[0];
    }

    using Reply = std::array<u32, 100>;
    Reply Parcel(u32 code, std::span<const u32> args, Result expected = kSuccess, u32 capacity = 400) {
        CAPTURE(code);
        const auto size = static_cast<u32>(96 + args.size_bytes());
        std::array<u32, 119> parcel{size - 16, 16, 0, size, 0x100, 34};
        std::memcpy(&parcel[6], u"android.gui.IGraphicBufferProducer", 70);
        std::ranges::copy(args, parcel.begin() + 24);
        auto& mem = process->Memory();
        REQUIRE(mem.Write(kIn, parcel));
        REQUIRE(mem.Write(kOut, Reply{0xdeadbeef}));
        Send(relay, Request(0, 3).Map(kIn, size, true).Map(kOut, capacity).Arg(0, binder).Arg(1, code),
             expected);
        const auto reply = mem.Read<Reply>(kOut).value();
        if (expected.Ok()) {
            REQUIRE(reply[1] == 16);
            REQUIRE(reply[2] == 0);
            REQUIRE(reply[3] == 16 + reply[0]);
        } else {
            REQUIRE(reply[0] == 0xdeadbeef);
        }
        return reply;
    }

    void Connect() { REQUIRE(Parcel(10, std::array{0u, 2u, 0u})[8] == 0); }
};

TEST_CASE_METHOD(ProducerClient, "VI registers two nvmap slots and returns the dequeued graphic buffer") {
    const auto id = Allocate();
    auto first = Buffer(id);
    REQUIRE(Parcel(14, first)[0] == 0);
    REQUIRE(Parcel(14, Buffer(id, 63, 8192))[0] == 0);
    const auto dequeue = Parcel(3, kDequeue);
    REQUIRE(dequeue == Reply{56, 16, 0, 72, 0, 1, 36});
    const auto reply = Parcel(1, std::array{0u});
    REQUIRE(reply[0] == 380);
    REQUIRE(reply[4] == 1);
    REQUIRE(reply[5] == 364);
    REQUIRE(reply[6] == 0);
    REQUIRE(std::equal(first.begin() + 4, first.end(), reply.begin() + 7));
    REQUIRE(reply[98] == 0);
}

TEST_CASE_METHOD(ProducerClient, "VI rejects malformed or out-of-range preallocation before publication") {
    auto id = Allocate(8192);
    const auto registration = Buffer(id);
    for (const auto& [word, value] : std::initializer_list<std::pair<u32, u32>>{
             {0, 64}, {1, 0},  {2, 360}, {3, 1},     {4, 0},           {5, 0},  {6, 10},
             {7, 15}, {8, 2},  {9, 0},   {12, 1},    {13, 82},         {15, 0}, {17, 0},
             {21, 2}, {22, 2}, {23, 15}, {24, 8191}, {25, 2},          {27, 0}, {28, 10},
             {29, 0}, {30, 0}, {31, 1},  {32, 128},  {34, 0xfffff000}, {35, 0}, {36, 32},
             {37, 1}, {38, 1}, {39, 1},  {41, 8191}, {42, 1},          {43, 1}}) {
        CAPTURE(word, value);
        auto bad = registration;
        bad[word] = value;
        Parcel(14, bad, kOperationFailed);
    }
    auto huge = registration;
    huge[6] = huge[28] = 0xffffffff;
    Parcel(14, huge, kOperationFailed);
    auto protected_buffer = registration;
    protected_buffer[9] = protected_buffer[20] = 0x4000;
    Parcel(14, protected_buffer, kOperationFailed);
    Parcel(14, std::span{registration}.first(94), kOperationFailed);
    Parcel(14, registration, kOperationFailed, 15);
    Parcel(14, registration);
    Parcel(14, Buffer(id, 1), kOperationFailed);
    Parcel(14, Buffer(id, 1, 8192), kOperationFailed);
    Parcel(14, Buffer(Allocate(), 1), kOperationFailed);
    for (u32 word : {1u, 2u, 3u, 4u}) {
        auto bad = kDequeue;
        bad[word] += 1;
        Parcel(3, bad, kOperationFailed);
    }
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
}

TEST_CASE_METHOD(ProducerClient, "VI checks token and binder ownership before changing a slot") {
    const auto id = Allocate();
    const auto binder_request = Request(0, 3).Map(kIn, 476, true).Map(kOut, 400).Arg(0, binder).Arg(1, 14u);
    Parcel(14, Buffer(id), kOperationFailed, 15);
    auto second = Object(Service("vi:u"), Request(0, 1));
    auto foreign = Object(second, Request(100));
    Send(foreign, binder_request, result::vi::kNotFound);
    auto& mem = process->Memory();
    REQUIRE(mem.Write(kIn + 24, 0u));
    Send(relay, binder_request, kOperationFailed);
    Parcel(3, kDequeue, kOperationFailed);
    Parcel(14, Buffer(id));
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
    Send(app, Request(2031, 2).Arg(0, 0x10000ULL));
    Parcel(1, std::array{0u}, result::vi::kNotFound);
    Send(app, Request(2030, 4).Map(kOut, 0x3c));
    binder = mem.Read<i32>(kOut + 24).value();
    Connect();
    Parcel(1, std::array{0u}, kOperationFailed);
    Parcel(3, kDequeue, kOperationFailed);
}

TEST_CASE_METHOD(ProducerClient, "VI cancels only producer-owned slots and never recycles a refused queue") {
    const auto id = Allocate();
    auto available = GetEvent(relay, Request(2, 2).Arg(0, binder).Arg(1, 15u));
    auto cancel = std::array<u32, 12>{0, 36};
    auto queue = std::array<u32, 24>{0, 84};
    Parcel(14, Buffer(id));
    Parcel(14, Buffer(id, 63, 8192));
    REQUIRE(available->Reset());
    Parcel(8, cancel, kOperationFailed);
    Parcel(3, kDequeue, kOperationFailed, 71);
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
    REQUIRE(available->Reset());
    Parcel(1, std::array{63u}, kOperationFailed);
    Parcel(14, Buffer(id), kOperationFailed);
    Parcel(14, std::array{0u, 0u}, kOperationFailed);
    Parcel(7, queue, kOperationFailed);
    Parcel(1, std::array{0u}, kOperationFailed, 395);
    Parcel(1, std::array{0u});
    queue[15] = 1;
    Parcel(7, queue, kOperationFailed);
    queue[15] = 0;
    Parcel(7, queue, kOperationFailed);
    REQUIRE(Parcel(3, kDequeue)[4] == 63);
    REQUIRE_FALSE(available->IsSignaled());
    REQUIRE(Parcel(3, kDequeue)[6] == static_cast<u32>(-11));
    cancel[3] = 1;
    Parcel(8, cancel, kOperationFailed);
    REQUIRE_FALSE(available->IsSignaled());
    cancel[3] = 0;
    REQUIRE(Parcel(8, cancel)[0] == 0);
    REQUIRE(available->Reset());
    Parcel(8, cancel, kOperationFailed);
    Parcel(14, std::array{0u, 0u});
    REQUIRE_FALSE(available->IsSignaled());
    REQUIRE(Parcel(11, std::array{1u})[4] == static_cast<u32>(-22));
    Parcel(1, std::array{63u});
    REQUIRE(Parcel(11, std::array{2u})[4] == 0);
    Parcel(14, Buffer(id), kOperationFailed);
    Connect();
    Parcel(1, std::array{63u}, kOperationFailed);
    Parcel(3, kDequeue, kOperationFailed);
    Parcel(14, Buffer(id));
}

TEST_CASE_METHOD(ProducerClient, "VI requires a live allocation from its own process and registry") {
    const auto handle = Map(0xc0080101, {8192})[1];
    const auto id = Map(0xc008010e, {0, handle})[0];
    Parcel(14, Buffer(id), kOperationFailed);
    Map(0xc0200104, {handle, 0, 0, 4096, 0, 0, kAddress});
    ProducerClient other;
    other.Parcel(14, Buffer(id), kOperationFailed);
    REQUIRE(other.Allocate() == id);
    other.Parcel(14, Buffer(id));
    Parcel(14, Buffer(id));
    REQUIRE(other.process->Handles().Close(other.driver));
    auto session = MakeRef<ipc::Session>(registry.Open("nvdrv", *other.process));
    other.driver = other.process->Handles().Add(session).value();
    other.InitializeDriver();
    const auto foreign = other.Allocate();
    REQUIRE(foreign != id);
    Parcel(14, Buffer(foreign, 1, 8192), kOperationFailed);
    Map(0xc0080103, {id});
    Map(0xc0180105, {handle});
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
    Map(0xc0180105, {handle});
    Parcel(1, std::array{0u}, kOperationFailed);
    Parcel(8, std::array<u32, 12>{0, 36});
    Parcel(3, kDequeue, kOperationFailed);
    other.Parcel(3, kDequeue, kOperationFailed);
}

TEST_CASE_METHOD(ProducerClient, "VI cannot rebind a stale slot after driver reopen or access loss") {
    const auto id = Allocate();
    auto& arena = dynamic_cast<memory::Arena&>(process->Memory());
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::Read).Ok());
    Parcel(14, Buffer(id), kOperationFailed);
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::ReadWrite).Ok());
    Parcel(14, Buffer(id));
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::Read).Ok());
    Parcel(3, kDequeue, kOperationFailed);
    REQUIRE(arena.Protect(kAddress + 4096, 4096, MemoryPermission::ReadWrite).Ok());
    REQUIRE(process->Handles().Close(driver));
    OpenDriver();
    const auto fresh = Allocate();
    REQUIRE(fresh != id);
    Parcel(3, kDequeue, kOperationFailed);
    Parcel(14, Buffer(id, 1), kOperationFailed);
    Parcel(14, Buffer(fresh));
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
}

} // namespace
} // namespace lichii::os::service::vi
