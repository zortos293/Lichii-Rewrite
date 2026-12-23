// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Adapted from ScarletNX tests/ipc_message.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/ipc/runtime.hpp"

#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/ipc/delivery.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/service/family.hpp"

namespace lichii::os::ipc {
namespace {

constexpr u32 kIn = 0x49434653;
constexpr u32 kOut = 0x4F434653;
constexpr u64 kTls = 0x1000;
constexpr u64 kUser = 0x2000;
constexpr ServiceOptions kTest{.missing = MissingCommands::Refuse};
using Words = std::array<u32, kServerMessageSize / 4>;

struct Storage {
    std::array<u8, 0x20000> bytes{};
};

class Memory final : private Storage, public AddressSpace {
public:
    Memory() : AddressSpace(bytes.data(), bytes.size()) {
        for (std::size_t i = 0; i < pages.size(); ++i) {
            pages[i] = {i * 4096, 4096, MemoryType::Normal, MemoryPermission::ReadWrite};
        }
        pages[0] = {};
        pages[1].type = MemoryType::ThreadLocal;
    }

    std::array<MemoryInfo, 32> pages{};
    u32 pins = 0;
    MemoryInfo Query(u64 address) const override { return pages.at(address / 4096); }

private:
    bool IsAccessible(u64 address, u64 size, MemoryPermission needed) const override {
        for (u64 i = address / 4096; i <= (address + size - 1) / 4096; ++i) {
            if ((static_cast<u32>(pages[i].permission) & static_cast<u32>(needed)) !=
                static_cast<u32>(needed)) {
                return false;
            }
        }
        return true;
    }
};

struct Pins {
    explicit Pins(AddressSpace& space) : memory(static_cast<Memory&>(space)) {}
    ~Pins() { memory.pins -= acquired; }

    u8* Access(u64 address, u64 size, MemoryPermission permission) {
        auto* const data = memory.Access(address, size, permission);
        if (size && data) {
            ++acquired;
            ++memory.pins;
        }
        return data;
    }
    Memory& memory;
    u32 acquired = 0;
};

struct Cores final : CoreSet {
    u32 releases = 0;
    void Release(Thread&) override { ++releases; }
    void Acquire(Thread&) override { FAIL(); }
    void Yield(Thread&, YieldType) override { FAIL(); }
    Result Block(Thread&, std::unique_lock<std::mutex>&, Deadline) override {
        FAIL();
        return result::svc::kInvalidState;
    }
    void Wake(Thread&, Result) override { FAIL(); }
    void Reschedule(Thread&) override { FAIL(); }
};

struct Client final : Thread {
    Client(Ref<Process> owner, CoreSet& cores) : Thread(owner, cores, {.tls_address = kTls}) {}
};

class Object final : public ServiceObject {
public:
    const InterfaceInfo& Info() const override {
        static constexpr InterfaceInfo info{"test:p", {}, {}, Fallback::Custom};
        return info;
    }
    u16 PointerBufferSize() const override { return 0x6000; }
    Result AnswerUndeclared(Call& call) override {
        ++calls;
        if (handler) {
            return handler(call);
        }
        switch (call.command) {
        case 1:
            if (call.raw.size() < 8) {
                return result::sf_hipc::kInvalidCmifRequest;
            }
            call.Out(0, call.In<u32>(0, 0) + call.In<u32>(4, 4));
            call.Out(4, u64{0x1122334455667788});
            call.out_size = 12;
            return kSuccess;
        case 2:
            call.Out(0, u32{55});
            call.out_size = 4;
            call.OutCopy(MakeRef<Event>());
            call.OutMove(MakeRef<Event>());
            call.OutObject(Child());
            return Result::Make(5, 7);
        case 3:
            call.OutObject(Child());
            return kSuccess;
        case 4:
            call.OutObject(nullptr);
            return kSuccess;
        default:
            return result::sf::kUnknownMethodId;
        }
    }

    ObjectRef Child() {
        auto child = std::make_shared<Object>();
        last_child = child;
        return child;
    }

    std::function<Result(Call&)> handler;
    u32 calls = 0;
    std::weak_ptr<Object> last_child;
};

Words Control(u32 id, u32 argument = 0) {
    return {5, id == 1 || id == 4 ? 9u : 8u, 0, 0, kIn, 0, id, 0, argument};
}

Words Request(u32 id) {
    return {4, 8, 0, 0, kIn, 0, id};
}

Words InDomain(u32 target, u32 id) {
    return {6, 12, 0, 0, 0x00100001, target, 0, 77, kIn, 1, id, 456};
}

struct Fixture {
    explicit Fixture(u32 capacity = 128)
        : process(MakeRef<Process>(ProcessInfo{.id = 81, .name = "test", .handle_capacity = capacity},
                                   std::make_unique<Memory>(), MakeRef<ResourceLimit>())),
          memory(static_cast<Memory&>(process->Memory())), thread(MakeRef<Client>(process, cores)),
          handles(process->Handles()), session(Open(root)) {}

    Handle Open(ObjectRef object) { return handles.Add(MakeRef<Session>(std::move(object))).value(); }

    Words Send(Words words, std::optional<Handle> handle = {}, Result expected = kSuccess,
               std::optional<UserBuffer> buffer = {}) {
        const u64 address = buffer ? buffer->address : kTls;
        REQUIRE(memory.Write(address, words));
        const u32 before = cores.releases;
        const Result result = runtime.SendSyncRequest<Pins>(*thread, handle.value_or(session), busy, buffer);
        CAPTURE(result.raw, expected.raw, words[0], words[1]);
        REQUIRE(result == expected);
        REQUIRE(cores.releases == before + 1);
        REQUIRE(memory.pins == 0);
        const auto after = memory.Read<Words>(address).value();
        if (!expected.Ok()) {
            CHECK(after == words);
        }
        return after;
    }

    void Convert() { CHECK(Send(Control(0)) == Words{0, 9, 0, 0, kOut, 0, 0, 0, 1}); }

    Runtime runtime{kTest};
    Cores cores;
    Ref<Process> process;
    Memory& memory;
    Ref<Client> thread;
    HandleTable& handles;
    std::shared_ptr<Object> root = std::make_shared<Object>();
    Handle session;
    std::function<bool()> busy = [] { return false; };
};

TEST_CASE_METHOD(Fixture, "plain CMIF and TIPC requests carry words and return the right protocol") {
    CHECK(Send({4, 10, 0, 0, kIn, 0, 1, 0, 0x11223344, 0x01020304}) ==
          Words{0, 11, 0, 0, kOut, 0, 0, 0, 0x12243648, 0x55667788, 0x11223344});
    CHECK(Send({17, 0x80000002, 1, 0xCAFE, 0, 0xAABBCCDD, 0x11111111}) ==
          Words{17, 4, 0, 0xBBCCDDEE, 0x55667788, 0x11223344});
    CHECK(root->calls == 2);
    CHECK(Send(Request(4)) == Words{0, 0x80000008, 32, 0, kOut});
    const auto out = Send(Request(3));
    const Handle child{out[3]};
    REQUIRE(out == Words{0, 0x80000008, 32, child.value, kOut});
    CHECK(&handles.Find<Session>(child)->Root() == root->last_child.lock().get());
    REQUIRE(handles.Close(child));
    CHECK(root->last_child.expired());
    CHECK(Send(Request(1), child, result::svc::kInvalidHandle) == Request(1));
}

TEST_CASE_METHOD(Fixture, "mapping pins all five buffer lists, snapshots input and resolves pseudo handles") {
    memory.pages[3].permission = MemoryPermission::Read;
    memory.pages[4].permission = MemoryPermission::Write;
    bool observed = false;
    busy = [&] {
        observed = memory.pins == 6 && memory.Read<u32>(kTls + 16) == kOut;
        return false;
    };
    root->handler = [&](Call& call) {
        CHECK(cores.releases == 1);
        CHECK(memory.pins == 6);
        CHECK(call.ClientId().value == 81);
        CHECK(call.has_process_id);
        REQUIRE(call.copy_handles.size() == 3);
        CHECK(call.copy_handles[0].Get() == process.Get());
        CHECK(call.copy_handles[1].Get() == thread.Get());
        CHECK_FALSE(call.copy_handles[2]);
        CHECK(call.Buffer(BufferList::Pointer, 0).address == 0x3001);
        CHECK(call.Buffer(BufferList::Send, 0).bytes.size() == 0x40);
        CHECK(call.Buffer(BufferList::Receive, 0).address == 0x4002);
        CHECK(call.Buffer(BufferList::Exchange, 0).address == 0x5003);
        const auto out = call.Buffer(BufferList::ReceiveList, 0);
        CHECK(out.address == kTls + 96);
        REQUIRE(OutBuffer<u32>{out}.Write(99));
        CHECK(call.In<u32>(0, 0) == 15);
        return kSuccess;
    };
    const Words request{0x11110006,
                        0x80000C09,
                        7,
                        0xCAFE,
                        0,
                        kCurrentProcess.value,
                        kCurrentThread.value,
                        0,
                        8 << 16,
                        0x3001,
                        0x40,
                        0x3000,
                        0,
                        20,
                        0x4002,
                        0,
                        12,
                        0x5003,
                        0,
                        0,
                        kIn,
                        1,
                        1,
                        99,
                        15,
                        0,
                        0,
                        0,
                        kTls + 96,
                        4 << 16};
    CHECK(Send(request) == Words{0, 8, 0, 0, kOut, 0, 0, 99});
    CHECK(observed);
    CHECK(root->calls == 1);
}

TEST_CASE_METHOD(Fixture, "kernel refusals preserve the request, even for a close") {
    using namespace result::svc;
    Send({4, 63}, {}, kInvalidCombination);
    Send({2, 0x80000000, 32}, {}, kInvalidCombination);
    Send({4, 0x80000000, 2, 0x55}, {}, result::svc::kInvalidHandle);
    Send({4, 0}, handles.Add(MakeRef<Event>()).value(), result::svc::kInvalidHandle);
    Send({4, 0}, Handle{0x55}, result::svc::kInvalidHandle);
    Send({0x01000004, 0, 1, 0x20000}, {}, kInvalidCurrentMemory);
    Send({0x01000004, 0, 2, 0x1FFFF}, {}, kInvalidCurrentMemory);
    Send({0x01000004, 0, 1, 0x3000, 1u << 24}, {}, kInvalidCurrentMemory);
    memory.pages[4].permission = MemoryPermission::None;
    Send({0x00010004, 0, 8 << 16, 0x4000}, {}, kInvalidCurrentMemory);
    Send({0x00100004, 0, 2, 0x3FFF}, {}, kInvalidCurrentMemory);
    Send({4, 0xC00, 0x4000, 8 << 16}, {}, kInvalidCurrentMemory);
    memory.pages[4].permission = MemoryPermission::Read;
    Send({0x10000004, 0, 1, 0x4000}, {}, kInvalidCurrentMemory);
    Send({0x01000004, 0, 1, 0x4000}, {}, kInvalidCurrentMemory);
    Send({4, 63 | 1 << 20}, {}, kMessageTooLarge);
    Send({0x01000004, 8 | 3 << 20 | 0xC00, 1, 0x4000}, {}, kInvalidCurrentMemory);
    Send({0x01000004, 8 | 3 << 20 | 0xC00, 1, 0x5000}, {}, kInvalidCombination);
    CHECK(root->calls == 0);
    CHECK(Send(Control(3))[8] == 0x6000);
}

TEST_CASE_METHOD(Fixture, "every descriptor is mapped, including the last of a long list") {
    Words request{0x00AC0004, 8};
    request[53] = 1;
    request[54] = 0x20000;
    request[56] = kIn;
    Send(request, {}, result::svc::kInvalidCurrentMemory);
    CHECK(root->calls == 0);
    request[53] = 0;
    request[54] = 0;
    root->handler = [](Call& call) {
        CHECK(call.buffers[static_cast<std::size_t>(BufferList::Pointer)].size() == 12);
        CHECK(call.buffers[static_cast<std::size_t>(BufferList::Send)].size() == 10);
        return kSuccess;
    };
    CHECK(Send(request)[6] == 0);
    CHECK(root->calls == 1);
}

TEST_CASE_METHOD(Fixture, "SF errors overwrite the request and keep the session open") {
    for (auto request : {Words{4, 7, 0, 0, kIn}, Words{4, 0x80000007, 1, 0, 0, 0, 0, 0, kIn}}) {
        CHECK(Send(request) == Words{0, 8, 0, 0, kOut, 0, 0x1940A});
    }
    for (auto request : {Words{4, 8, 0, 0, 0x58434653}, Words{4, 8, 0, 0, kIn, 2}}) {
        CHECK(Send(request) == Words{0, 8, 0, 0, kOut, 0, 0x1A60A});
    }
    CHECK(root->calls == 0);
    CHECK(Send({7, 8, 0, 0, kIn, 1, 3, 44}) == Words{0, 9, 0, 0, kOut, 0, 0, 44, 0x6000});
}

TEST_CASE_METHOD(Fixture, "user buffers must be whole pages of the same writable IPC-capable state") {
    using namespace result::svc;
    const auto send = [&](u64 address, u64 size) {
        return runtime.SendSyncRequest<Pins>(*thread, session, busy, UserBuffer{address, size});
    };
    for (u64 at = 0x10000; at < 0x1E000; at += 4096) {
        REQUIRE(memory.Write(at, Control(3)));
    }
    memory.pages[20].type = MemoryType::Code;
    memory.pages[21].permission = MemoryPermission::Read;
    memory.pages[22].attribute = 1;
    memory.pages[24].type = MemoryType::CodeData;
    memory.pages[26].permission = MemoryPermission::Read;
    memory.pages[28].attribute = 1;
    memory.pages[29].permission = static_cast<MemoryPermission>(0x10000003);
    CHECK(send(0x10000, 4096).Ok());
    REQUIRE(memory.Write(0x10000, Control(3)));
    CHECK(send(0x10000, 4 * 4096).Ok());
    CHECK(send(0x10800, 4096) == kInvalidAddress);
    CHECK(send(0x10000, 0) == kInvalidSize);
    CHECK(send(0x10000, 2048) == kInvalidSize);
    for (u64 address : {0x14000u, 0x15000u, 0x16000u, 0x1D000u, 0x20000u}) {
        CHECK(send(address, 4096) == kInvalidCurrentMemory);
    }
    for (u64 address : {0x13000u, 0x17000u, 0x19000u, 0x1B000u, 0x1F000u}) {
        CHECK(send(address, 8192) == kInvalidCurrentMemory);
    }
    CHECK(send(~u64{4095}, 8192) == kInvalidCurrentMemory);
    for (u64 address : {0x17000u, 0x18000u, 0x19000u, 0x1B000u}) {
        CHECK(send(address, 4096).Ok());
    }
    CHECK(memory.pins == 0);
}

TEST_CASE_METHOD(Fixture, "user buffers may extend the receive list but not the raw data") {
    const UserBuffer user{kUser, 4096};
    Send({4, 68}, {}, result::svc::kMessageTooLarge, user);
    Send({4, 0x80000044, 32}, {}, result::svc::kMessageTooLarge, user);
    Words request{4, 60 | 4 << 10, 0, 0, kIn, 0, 1, 0, 1, 2};
    request[62] = 0x5000;
    request[63] = 0x40 << 16;
    REQUIRE(memory.Write(kUser + 256, std::array<u32, 2>{0x6000, 0x1000 << 16}));
    root->handler = [](Call& call) {
        CHECK(call.raw.size() == 0xD0);
        CHECK(call.Buffer(BufferList::ReceiveList, 0).address == 0x5000);
        CHECK(call.Buffer(BufferList::ReceiveList, 1).address == 0x6000);
        CHECK(call.Buffer(BufferList::ReceiveList, 1).bytes.size() == 4096);
        return kSuccess;
    };
    CHECK(Send(request, {}, kSuccess, user) == Words{0, 8, 0, 0, kOut});
    CHECK(memory.Read<u32>(kUser + 256) == 0x6000);
    CHECK(root->calls == 1);
}

TEST_CASE_METHOD(Fixture, "explicit C list offsets must follow raw data and fit TLS") {
    for (u32 i = 1; i < 64; ++i) {
        Words request{4, 10 | 3 << 10 | i << 20, 0, 0, kIn, 0, 1, 0, 3, 4};
        if (i == 3) {
            Send(request, {}, result::svc::kInvalidCurrentMemory);
            continue;
        }
        if (i < 12 || i == 63) {
            Send(request, {}, result::svc::kInvalidCombination);
            continue;
        }
        request[i] = 0x6000 + i;
        request[i + 1] = 32 << 16;
        root->handler = [i](Call& call) {
            CHECK(call.Buffer(BufferList::ReceiveList, 0).address == 0x6000 + i);
            CHECK(call.raw.size() == 8);
            return kSuccess;
        };
        CHECK(Send(request)[6] == 0);
    }
    CHECK(root->calls == 51);
}

TEST_CASE_METHOD(Fixture, "domain dispatch resolves target and in objects and reuses closed ids") {
    Convert();
    Convert();
    CHECK(Send(Control(3))[8] == 0x6000);
    CHECK(Send(Control(99))[6] == result::sf::kUnknownMethodId.raw);
    CHECK(Send(InDomain(1, 3)) == Words{0, 13, 0, 0, 1, 0, 0, 0, kOut, 0, 0, 77, 2});
    REQUIRE_FALSE(root->last_child.expired());
    root->last_child.lock()->handler = [&](Call& call) {
        REQUIRE(call.in_domain);
        REQUIRE(call.objects.size() == 2);
        CHECK(call.objects[0] == root);
        CHECK(call.objects[1] == root->last_child.lock());
        CHECK(call.raw.size() == 8);
        call.Out(0, call.In<u32>(0, 0) + call.In<u32>(4, 4));
        call.out_size = 4;
        return kSuccess;
    };
    Words request{6, 16, 0, 0, 0x00180201, 2, 0, 77, kIn, 1, 1, 456, 7, 8, 1, 2};
    CHECK(Send(request) == Words{0, 13, 0, 0, 0, 0, 0, 0, kOut, 0, 0, 77, 15});
    request[15] = 3;
    CHECK(Send(request)[10] == result::sf::kTargetObjectNotFound.raw);
    CHECK(root->last_child.lock()->calls == 1);
    const Words close{4, 8, 0, 0, 2, 2};
    CHECK(Send(close) == Words{0, 12, 0, 0, 0, 0, 0, 0, kOut});
    CHECK(root->last_child.expired());
    CHECK(Send(close)[10] == result::sf::kTargetObjectNotFound.raw);
    CHECK(Send(InDomain(2, 3))[10] == result::sf::kTargetObjectNotFound.raw);
    CHECK(Send(InDomain(1, 4)) == Words{0, 13, 0, 0, 1, 0, 0, 0, kOut, 0, 0, 77, 0});
    CHECK(Send(InDomain(1, 3))[12] == 2);
    CHECK(handles.Count() == 1);
    CHECK(Send({17, 2, 4, 5}) == Words{17, 4, 0, 9, 0x55667788, 0x11223344});
}

TEST_CASE_METHOD(Fixture, "the domain header precedes target lookup, which precedes payload checks") {
    Convert();
    CHECK(Send({4, 6, 0, 0, 0x00100001, 9})[10] == 0x1940A);
    auto bad = InDomain(1, 1);
    bad[4] = 0x00100101;
    CHECK(Send(bad)[10] == 0x1940A);
    bad[5] = 9;
    CHECK(Send(bad)[10] == 0x20A0A);
    bad[5] = 1;
    bad[1] = 21;
    bad[4] = 0x00100901;
    CHECK(Send(bad)[10] == 0x1D60A);
    bad[4] = 0x000C0001;
    CHECK(Send(bad)[10] == 0x1940A);
    bad[4] = 3;
    CHECK(Send(bad)[10] == 0x1A60A);
    bad[4] = 0x00100001;
    bad[8] = 0x58434653;
    CHECK(Send(bad)[10] == 0x1A60A);
    bad[8] = kIn;
    bad[9] = 2;
    CHECK(Send(bad)[10] == 0x1A60A);
    CHECK(root->calls == 0);
}

TEST_CASE_METHOD(Fixture, "clones share a domain but copies from it get independent plain sessions") {
    CHECK(Send(Control(1, 1))[6] == 0x3D60B);
    Convert();
    REQUIRE(Send(InDomain(1, 3))[12] == 2);
    CHECK(Send(Control(1, 3))[6] == 0x3D80B);
    CHECK(Send({5, 8, 0, 0, kIn, 0, 1})[6] == result::sf_hipc::kInvalidCmifRequest.raw);
    const Handle copy{Send(Control(1, 2))[3]};
    REQUIRE(handles.Find<Session>(copy));
    CHECK(&handles.Find<Session>(copy)->Root() == root->last_child.lock().get());
    CHECK(Send(Request(4), copy) == Words{0, 0x80000008, 32, 0, kOut});
    for (u32 id : {2u, 4u}) {
        const auto reply = Send(Control(id, 99));
        const Handle clone{reply[3]};
        REQUIRE(reply == Words{0, 0x80000008, 32, clone.value, kOut});
        REQUIRE(handles.Find<Session>(clone) != handles.Find<Session>(session));
        CHECK(&handles.Find<Session>(clone)->Root() == root.get());
        CHECK(Send(InDomain(2, 4), clone)[4] == 1);
        if (id == 2) {
            CHECK(handles.Close(clone));
        } else {
            CHECK(handles.Close(session));
            session = clone;
        }
    }
    CHECK(Send({4, 8, 0, 0, 2, 2})[10] == 0);
    CHECK_FALSE(root->last_child.expired());
    CHECK(handles.Close(copy));
    CHECK(root->last_child.expired());
}

TEST_CASE_METHOD(Fixture, "duplicate handles retain session state until the last reference is gone") {
    Convert();
    REQUIRE(Send(InDomain(1, 3))[12] == 2);
    const Handle duplicate = handles.Add(handles.Find<Session>(session)).value();
    CHECK(handles.Close(session));
    CHECK_FALSE(root->last_child.expired());
    CHECK(Send(InDomain(2, 4), duplicate)[4] == 1);
    auto retained = handles.Find<Session>(duplicate);
    handles.Clear();
    CHECK(handles.Count() == 0);
    CHECK_FALSE(root->last_child.expired());
    retained = nullptr;
    CHECK(root->last_child.expired());
    session = Open(root);
    Convert();
    REQUIRE(Send(InDomain(1, 3))[12] == 2);
    handles.Clear();
    CHECK(root->last_child.expired());
}

TEST_CASE_METHOD(Fixture, "a second client can close an in-flight target without invalidating it") {
    Convert();
    REQUIRE(Send(InDomain(1, 3))[12] == 2);
    const auto other = MakeRef<Client>(process, cores);
    REQUIRE(memory.Write(kUser, Words{4, 8, 0, 0, 2, 2}));
    root->last_child.lock()->handler = [&](Call& call) {
        Result status;
        std::jthread closer{
            [&] { status = runtime.SendSyncRequest<Pins>(*other, session, busy, UserBuffer{kUser, 4096}); }};
        closer.join();
        CHECK(status.Ok());
        CHECK(memory.Read<u32>(kUser + 40) == 0);
        CHECK_FALSE(root->last_child.expired());
        CHECK(memory.pins == 1);
        call.Out(0, u32{42});
        call.out_size = 4;
        return kSuccess;
    };
    REQUIRE(memory.Write(kTls, InDomain(2, 1)));
    REQUIRE(runtime.SendSyncRequest<Pins>(*thread, session, busy).Ok());
    CHECK(memory.Read<u32>(kTls + 48) == 42);
    CHECK(root->last_child.expired());
    CHECK(memory.pins == 0);
}

TEST_CASE_METHOD(Fixture, "unserved types close only that session, without consuming its handles") {
    for (u32 type = 0; type < 16; ++type) {
        if (type >= 4 && type <= 7) {
            continue;
        }
        const Handle other = Open(root);
        const Handle alias = handles.Add(handles.Find<Session>(other)).value();
        Send({type, 8}, other, result::svc::kSessionClosed);
        Send(Request(1), alias, result::svc::kSessionClosed);
        CHECK(handles.Close(alias));
        CHECK(handles.Close(other));
    }
    CHECK(root->calls == 0);
    CHECK(Send(Control(3))[8] == 0x6000);
}

TEST_CASE_METHOD(Fixture, "failed handlers return no data, handles or objects on any transport") {
    CHECK(Send(Request(2)) == Words{0, 8, 0, 0, kOut, 0, 0xE05});
    CHECK(root->last_child.expired());
    CHECK(Send({18, 0}) == Words{18, 1, 0xE05});
    CHECK(root->last_child.expired());
    Convert();
    CHECK(Send(InDomain(1, 2)) == Words{0, 12, 0, 0, 0, 0, 0, 0, kOut, 0, 0xE05, 77});
    CHECK(root->last_child.expired());
    CHECK(handles.Count() == 1);
    CHECK(Send(InDomain(1, 3))[12] == 2);
}

TEST_CASE("a partial allocation and both failed clones roll back with OutOfHandles") {
    Fixture f{3};
    f.root->handler = [&](Call& call) {
        call.OutCopy(MakeRef<Event>());
        call.OutObject(f.root->Child());
        call.OutObject(f.root->Child());
        call.out_size = 4;
        return kSuccess;
    };
    const Words error{0, 8, 0, 0, kOut, 0, result::svc::kOutOfHandles.raw};
    CHECK(f.Send(Request(11)) == error);
    CHECK(f.handles.Count() == 1);
    CHECK(f.root->last_child.expired());
    REQUIRE(f.handles.Add(MakeRef<Event>()));
    REQUIRE(f.handles.Add(MakeRef<Event>()));
    CHECK(f.Send(Control(2)) == error);
    CHECK(f.Send(Control(4)) == error);
    CHECK(f.root.use_count() == 2);
}

TEST_CASE_METHOD(Fixture, "copies, moves and plain objects are ordered and independently owned") {
    const auto event = MakeRef<Event>();
    const Handle input = handles.Add(event).value();
    root->handler = [&](Call& call) {
        REQUIRE(handles.Close(input));
        Ref<Event> sent;
        REQUIRE(call.InHandle(0, sent));
        CHECK(sent == event);
        call.OutCopy(sent);
        call.OutMove(MakeRef<Event>());
        call.OutObject(root->Child());
        return kSuccess;
    };
    const auto out = Send({4, 0x80000008, 2, input.value, kIn, 0, 1});
    REQUIRE(out == Words{0, 0x80000008, 66, out[3], out[4], out[5], 0, 0, kOut});
    CHECK(handles.Find<Event>({out[3]}) == event);
    CHECK(handles.Find<Session>({out[4]}));
    CHECK(handles.Find<Event>({out[5]}));
    CHECK_FALSE(handles.Find<Event>(input));
    CHECK(handles.Count() == 4);
}

TEST_CASE_METHOD(Fixture, "bounded replies include the CMIF allowance and never leak oversized outputs") {
    std::size_t size = 216;
    bool with_objects = false;
    root->handler = [&](Call& call) {
        call.out_size = size;
        for (std::size_t i = 0; i < size; i += 4) {
            call.Out(i, 0xA0000000u + static_cast<u32>(i));
        }
        if (with_objects) {
            call.OutCopy(MakeRef<Event>());
            call.OutObject(root->Child());
        }
        return kSuccess;
    };
    const auto largest = Send(Request(1));
    CHECK(largest[1] == 62);
    CHECK(largest[61] == 0xA00000D4);
    with_objects = true;
    CHECK(Send(Request(1))[6] == result::svc::kMessageTooLarge.raw);
    CHECK(root->last_child.expired());
    CHECK(handles.Count() == 1);
    Convert();
    size = 200;
    CHECK(Send(InDomain(1, 1))[10] == result::svc::kMessageTooLarge.raw);
    CHECK(root->last_child.expired());
    CHECK(handles.Count() == 1);
    with_objects = false;
    const auto domain = Send(InDomain(1, 1));
    CHECK(domain[1] == 62);
    CHECK(domain[61] == 0xA00000C4);
    root->handler = {};
    CHECK(Send(InDomain(1, 3))[12] == 2);
}

TEST_CASE_METHOD(Fixture, "domain exhaustion leaves the session plain until a domain becomes available") {
    std::vector<Handle> others;
    for (unsigned i = 0; i < 64; ++i) {
        others.push_back(Open(root));
        REQUIRE(Send(Control(0), others.back())[8] == 1);
    }
    CHECK(Send(Control(0))[6] == result::sf_hipc::kOutOfDomains.raw);
    CHECK(Send(Request(4))[2] == 32);
    const Handle clone{Send(Control(2), others.back())[3]};
    REQUIRE(handles.Close(others.back()));
    CHECK(Send(Control(0))[6] == result::sf_hipc::kOutOfDomains.raw);
    REQUIRE(handles.Close(clone));
    Convert();
}

TEST_CASE_METHOD(Fixture, "domain object exhaustion rolls back a batch including its handle") {
    Convert();
    for (u32 id = 2; id < 1024; ++id) {
        REQUIRE(Send(InDomain(1, 3))[12] == id);
    }
    root->handler = [&](Call& call) {
        call.OutCopy(MakeRef<Event>());
        call.OutObject(root->Child());
        call.OutObject(root->Child());
        return kSuccess;
    };
    CHECK(Send(InDomain(1, 3))[10] == result::svc::kOutOfResource.raw);
    CHECK(handles.Count() == 1);
    CHECK(root->last_child.expired());
    root->handler = {};
    CHECK(Send(InDomain(1, 3))[12] == 1024);
}

TEST_CASE_METHOD(Fixture, "generated sm delivers typed sessions through the real handle table") {
    service::ServiceRegistry registry;
    service::InstallFamilies(registry);
    const Handle manager = Open(registry.Open("sm:", *process));
    const auto cmif = Send({6, 10, 0, 0, kIn, 1, 1, 11, 0x003A6D73}, manager);
    const Handle second{cmif[3]};
    REQUIRE(cmif == Words{0, 0x80000008, 32, second.value, kOut, 0, 0, 11});
    const auto tipc = Send({17, 2, 0x656D6974, 0x753A}, second);
    const Handle time{tipc[3]};
    REQUIRE(tipc == Words{17, 0x80000001, 32, time.value, 0});
    REQUIRE(handles.Find<Session>(time));
    CHECK(Send(Request(102), time)[6] == result::sf::kUnknownMethodId.raw);
    CHECK(Send(Request(777), manager)[6] == result::sf::kUnknownMethodId.raw);
    const auto counts = UnimplementedCalls();
    CHECK(std::ranges::find(counts, "nn::sm::detail::IUserInterface::[777]", &UnimplementedCall::name) !=
          counts.end());
    handles.Clear();
}

TEST_CASE("the reply hold ends on idle or after 50 microseconds of other guest work") {
    using namespace std::chrono_literals;
    for (const auto other : {0us, 13us, 100us}) {
        auto elapsed = 0us;
        detail::HoldReply([&] { return elapsed < other; }, [&] { return elapsed; }, [&] { elapsed += 1us; });
        CHECK(elapsed == std::min(other, 50us));
    }
}

} // namespace
} // namespace lichii::os::ipc
