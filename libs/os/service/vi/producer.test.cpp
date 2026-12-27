// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Amberlith contributors
// History cases: Amberlith 21c75b5ff574a4b7, source/tests/t_binder.c and source/binderref.c.
#include "os/service/vi/client.test.hpp"

#include "os/service/vi/producer.hpp"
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
    std::shared_ptr<Display> display;
    Handle app = Object(Service("vi:u"), Request(0, 1));
    Handle relay = Object(app, Request(100));
    Handle driver;
    u32 fd{};
    i32 binder{};

    explicit ProducerClient(bool windowed = false) : display(Register(registry, windowed)) {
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

constexpr std::array<u32, 24> kQueue{0, 84, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

struct FrameClient : ProducerClient {
    FrameClient() : ProducerClient(true) {}
    void Prepare() {
        Parcel(14, Buffer(Allocate(), 0, 8192));
        REQUIRE(Parcel(3, kDequeue)[4] == 0);
        Parcel(1, std::array{0u});
    }
};

TEST_CASE_METHOD(FrameClient, "VI history returns the newest eight accepted queues on one producer") {
    REQUIRE(Parcel(17, std::array{0u}) == Reply{12, 16, 0, 28, 0xffffffea, 0, 0});
    REQUIRE(Parcel(17, std::array{8u}) == Reply{12, 16, 0, 28, 0, 0, 0});
    Prepare();
    Parcel(7, kQueue, kOperationFailed, 35);
    Parcel(8, std::array<u32, 12>{0, 36});
    for (u32 n = 1; n <= 10; ++n) {
        REQUIRE(Parcel(3, kDequeue)[4] == 0);
        Parcel(7, kQueue);
        if (n == 3 || n == 10) {
            const auto count = std::min(n, 8u);
            const auto size = 28 + count * 32;
            Parcel(17, std::array{8u}, kOperationFailed, size - 1);
            const auto reply = Parcel(17, std::array{8u}, kSuccess, size);
            REQUIRE(reply[0] == size - 16);
            REQUIRE(reply[4] == 0);
            REQUIRE(reply[5] == count);
            for (u32 i = 0; i < count; ++i) {
                REQUIRE(reply[6 + 8 * i] == n - i);
                REQUIRE(reply[7 + 8 * i] == 0);
                REQUIRE(reply[13 + 8 * i] == 0);
            }
            REQUIRE(reply[6 + 8 * count] == 0);
            REQUIRE(Parcel(17, std::array{0x7fffffffu}) == reply);
            const auto one = Parcel(17, std::array{1u});
            REQUIRE(one[0] == 44);
            REQUIRE(one[5] == 1);
            REQUIRE(one[6] == n);
            REQUIRE(one[14] == 0);
        }
        const auto frame = display->Acquire();
        REQUIRE(frame);
        REQUIRE(display->Complete(*frame, true));
    }
}

TEST_CASE_METHOD(FrameClient, "VI history distinguishes queue, acquire, presentation and failed release") {
    Prepare();
    const auto now = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    };
    const auto time = [](const Reply& reply, u32 index) {
        i64 ns;
        std::memcpy(&ns, &reply[index], sizeof(ns));
        return ns;
    };
    const auto before = now();
    Parcel(7, kQueue);
    const auto queued = Parcel(17, std::array{8u});
    REQUIRE(time(queued, 8) >= before);
    REQUIRE(time(queued, 8) <= now());
    REQUIRE(time(queued, 10) == 0);
    REQUIRE(queued[12] == 2);
    const auto frame = display->Acquire();
    REQUIRE(frame);
    REQUIRE(display->Presented(binder));
    auto acquired = queued;
    acquired[12] = 3;
    REQUIRE(Parcel(17, std::array{8u}) == acquired);
    const auto start = now();
    REQUIRE(display->Complete(*frame, true));
    const auto completed = Parcel(17, std::array{8u});
    REQUIRE(completed[12] == 0);
    REQUIRE(time(completed, 8) == time(queued, 8));
    REQUIRE(time(completed, 10) >= start);
    REQUIRE(time(completed, 10) <= now());
    Parcel(3, kDequeue);
    Parcel(7, kQueue);
    const auto second = display->Acquire();
    REQUIRE(second);
    REQUIRE_FALSE(display->Complete(*second, false));
    const auto failed = Parcel(17, std::array{8u});
    REQUIRE(failed[12] == 0);
    REQUIRE(time(failed, 10) == 0);
    REQUIRE(std::equal(completed.begin() + 6, completed.begin() + 14, failed.begin() + 14));
}

TEST_CASE_METHOD(FrameClient, "VI history ignores a completion after its record has been evicted") {
    const auto id = Allocate();
    Parcel(14, Buffer(id));
    Parcel(14, Buffer(id, 1, 8192));
    Parcel(3, kDequeue);
    Parcel(1, std::array{0u});
    Parcel(7, kQueue);
    const auto old = display->Acquire();
    REQUIRE(old);
    auto queue = kQueue;
    queue[0] = 1;
    for (u32 n = 0; n < 8; ++n) {
        REQUIRE(Parcel(3, kDequeue)[4] == 1);
        Parcel(1, std::array{1u});
        Parcel(7, queue);
        const auto frame = display->Acquire();
        REQUIRE(frame);
        REQUIRE_FALSE(display->Complete(*frame, false));
    }
    const auto recent = Parcel(17, std::array{8u});
    REQUIRE(recent[6] == 9);
    REQUIRE(display->Complete(*old, true));
    REQUIRE(Parcel(17, std::array{8u}) == recent);
}

TEST_CASE_METHOD(FrameClient, "VI history rejects malformed requests and stale or foreign binders") {
    Parcel(17, {}, kOperationFailed);
    Parcel(17, std::array{8u, 0u}, kOperationFailed);
    Parcel(17, std::array{0u}, kOperationFailed, 27);
    REQUIRE(Parcel(17, std::array{0xffffffffu}) == Reply{12, 16, 0, 28, 0xffffffea, 0, 0});
    Prepare();
    Parcel(7, kQueue);
    const auto frame = display->Acquire();
    REQUIRE(frame);
    const auto prior = Parcel(17, std::array{8u});
    const auto other = Object(Service("vi:u"), Request(0, 1));
    const auto foreign = Object(other, Request(100));
    Send(foreign, Request(0, 3).Map(kIn, 100, true).Map(kOut, 400).Arg(0, binder).Arg(1, 17u),
         result::vi::kNotFound);
    const auto first = binder;
    Send(app, Request(2030, 4).Map(kOut, 0x3c));
    binder = process->Memory().Read<i32>(kOut + 24).value();
    Connect();
    REQUIRE(Parcel(17, std::array{8u})[5] == 0);
    binder = first;
    REQUIRE(Parcel(17, std::array{8u}) == prior);
    Parcel(11, std::array{2u});
    Parcel(17, std::array{8u}, kOperationFailed);
    Connect();
    REQUIRE(Parcel(17, std::array{8u})[5] == 0);
    Prepare();
    Parcel(7, kQueue);
    const auto fresh = Parcel(17, std::array{8u});
    REQUIRE(fresh[6] == 1);
    REQUIRE_FALSE(display->Complete(*frame, true));
    REQUIRE(Parcel(17, std::array{8u}) == fresh);
    Send(app, Request(2031, 2).Arg(0, 0x10000ULL));
    Parcel(17, std::array{8u}, result::vi::kNotFound);
}

TEST_CASE("VI bounds the padded storage grid, not just the visible rectangle") {
    const auto registration = Buffer(1);
    GraphicBuffer buffer;
    std::memcpy(&buffer, &registration[4], sizeof(buffer));
    buffer.stride = buffer.native_stride = 4096;
    buffer.height = buffer.plane_height = 2304;
    buffer.pitch = buffer.stride * 4;
    buffer.size = buffer.size_low = buffer.pitch * 2304;
    REQUIRE(buffer.Valid());
    SECTION("An extra block row") {
        buffer.height = buffer.plane_height = 2305;
        buffer.size = buffer.size_low = buffer.pitch * 2432;
    }
    SECTION("An extra GOB column") {
        buffer.stride = buffer.native_stride = 4112;
        buffer.pitch = buffer.stride * 4;
        buffer.size = buffer.size_low = buffer.pitch * 2304;
    }
    REQUIRE_FALSE(buffer.Valid());
}

TEST_CASE_METHOD(ProducerClient, "VI without a consumer refuses a valid queue without releasing the slot") {
    Parcel(14, Buffer(Allocate()));
    Parcel(3, kDequeue);
    Parcel(1, std::array{0u});
    Parcel(7, kQueue, kOperationFailed);
    REQUIRE_FALSE(display->Acquire());
    REQUIRE(Parcel(3, kDequeue)[6] == static_cast<u32>(-11));
    Parcel(8, std::array<u32, 12>{0, 36});
}

TEST_CASE_METHOD(FrameClient, "VI bounds pending snapshots and preserves FIFO order under backpressure") {
    const auto id = Allocate(32768);
    auto queue = kQueue;
    for (u32 index = 0; index < 4; ++index) {
        Parcel(14, Buffer(id, index, index * 8192));
        REQUIRE(Parcel(3, kDequeue)[4] == index);
        Parcel(1, std::array{index});
        queue[0] = index;
        if (index < 3) {
            REQUIRE(Parcel(7, queue)[7] == index + 1);
        }
    }
    Parcel(7, queue, kOperationFailed);
    auto first = display->Acquire();
    REQUIRE(first);
    REQUIRE(first->slot == 0);
    REQUIRE(Parcel(7, queue)[7] == 3);
    REQUIRE(display->Complete(*first, true));
    for (u32 index = 1; index < 4; ++index) {
        auto next = display->Acquire();
        REQUIRE(next);
        REQUIRE(next->slot == index);
        REQUIRE(display->Complete(*next, true));
    }
    REQUIRE_FALSE(display->Acquire());
}

TEST_CASE_METHOD(FrameClient, "VI only accepts the complete untransformed unfenced CPU queue") {
    Prepare();
    for (u32 i = 0; i < 24; ++i) {
        CAPTURE(i);
        auto bad = kQueue;
        ++bad[i];
        Parcel(7, bad, kOperationFailed);
    }
    Parcel(7, std::span{kQueue}.first(23), kOperationFailed);
    Parcel(7, kQueue, kOperationFailed, 35);
    REQUIRE_FALSE(display->Acquire());
    auto& arena = dynamic_cast<memory::Arena&>(process->Memory());
    REQUIRE(arena.Protect(kAddress + 8192, 4096, MemoryPermission::Read).Ok());
    Parcel(7, kQueue, kOperationFailed);
    REQUIRE(arena.Protect(kAddress + 8192, 4096, MemoryPermission::ReadWrite).Ok());
    REQUIRE(process->Handles().Close(driver));
    Parcel(7, kQueue, kOperationFailed);
    REQUIRE_FALSE(display->Acquire());
}

TEST_CASE_METHOD(FrameClient, "VI keeps a snapshot and the slot until the consumer finishes") {
    auto available = GetEvent(relay, Request(2, 2).Arg(0, binder).Arg(1, 15u));
    auto manager = Object(app, Request(102));
    auto presenting = GetEvent(manager, Request(2300, 2).Arg(0, 0x10000ULL));
    Prepare();
    auto& mem = process->Memory();
    REQUIRE(mem.Write(kAddress + 8192, 0x10203040u));
    REQUIRE(mem.Write(kAddress + 16380, 0x55667788u));
    REQUIRE(Parcel(7, kQueue) == Reply{20, 16, 0, 36, 1280, 720, 0, 1, 0});
    REQUIRE(mem.Write(kAddress + 8192, 0u));
    const auto frame = display->Acquire();
    REQUIRE(frame);
    REQUIRE_FALSE(display->Acquire());
    REQUIRE(frame->binder == binder);
    REQUIRE(frame->width == 13);
    REQUIRE(frame->height == 9);
    REQUIRE(frame->stride == 16);
    REQUIRE(frame->rows == 128);
    REQUIRE(frame->block_height_log2 == 4);
    REQUIRE(frame->bytes.size() == 8192);
    REQUIRE(frame->bytes.front() == std::byte{0x40});
    REQUIRE(frame->bytes.back() == std::byte{0x55});
    Parcel(7, kQueue, kOperationFailed);
    Parcel(8, std::array<u32, 12>{0, 36}, kOperationFailed);
    Parcel(14, std::array{0u, 0u}, kOperationFailed);
    REQUIRE(Parcel(3, kDequeue)[6] == static_cast<u32>(-11));
    REQUIRE_FALSE(available->IsSignaled());
    REQUIRE_FALSE(presenting->IsSignaled());
    REQUIRE_FALSE(display->Complete(*frame, false));
    REQUIRE_FALSE(presenting->IsSignaled());
    REQUIRE(available->Reset());
    REQUIRE(Parcel(3, kDequeue)[4] == 0);
    Parcel(7, kQueue);
    const auto next = display->Acquire();
    REQUIRE(next);
    REQUIRE_FALSE(display->Complete(*frame, true));
    REQUIRE_FALSE(presenting->IsSignaled());
    REQUIRE(display->Complete(*next, true));
    REQUIRE(presenting->Reset());
    REQUIRE(available->Reset());
    REQUIRE_FALSE(display->Complete(*next, true));
    REQUIRE_FALSE(presenting->IsSignaled());
}

TEST_CASE_METHOD(FrameClient, "VI drops disconnected frames and rejects stale completion after reconnect") {
    Prepare();
    Parcel(7, kQueue);
    Parcel(11, std::array{2u});
    REQUIRE_FALSE(display->Acquire());
    Connect();
    Prepare();
    Parcel(7, kQueue);
    auto frame = display->Acquire();
    REQUIRE(frame);
    Parcel(11, std::array{2u});
    Connect();
    Prepare();
    Parcel(7, kQueue);
    REQUIRE_FALSE(display->Complete(*frame, true));
    REQUIRE(Parcel(3, kDequeue)[6] == static_cast<u32>(-11));
    Send(app, Request(2031, 2).Arg(0, 0x10000ULL));
    REQUIRE_FALSE(display->Acquire());
}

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
