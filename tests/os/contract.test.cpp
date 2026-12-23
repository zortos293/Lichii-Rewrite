#include <algorithm>
#include <array>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/kernel/kernel.results.hpp"
#include "os/service/family.hpp"
#include "os/service/sm/sm.results.hpp"
#include "os/service/sm/sm.swipc.hpp"
#include "os/svc/hos.svc.hpp"

namespace lichii::os {
namespace {

struct Storage {
    std::array<u8, 4096> page{};
};

class Memory final : private Storage, public AddressSpace {
public:
    Memory() : AddressSpace(page.data(), page.size()) {}
    MemoryInfo Query(u64) const override { return {.size = Size(), .type = MemoryType::Normal}; }

private:
    bool IsAccessible(u64, u64, MemoryPermission) const override { return true; }
};

Ref<Process> Client(bool wide = true) {
    return MakeRef<Process>(ProcessInfo{.id = 45, .name = "client", .is_64bit = wide},
                            std::make_unique<Memory>(), MakeRef<ResourceLimit>());
}

constexpr ipc::ServiceOptions kTest{.missing = ipc::MissingCommands::Refuse};
using Words = std::array<u32, ipc::kServerMessageSize / 4>;

// The test client has no descriptors, domains or control requests. sm returns at most one move handle.
void Send(Process& client, ipc::ServiceObject& service, Words& words) {
    const std::span bytes{reinterpret_cast<u8*>(words.data()), sizeof(words)};
    const auto message = ipc::ReadMessage(bytes);
    REQUIRE(message);
    ipc::Call call{client};
    call.has_process_id = message->has_process_id;
    call.is_tipc = message->IsTipcCommand();
    u32 token = 0;
    if (call.is_tipc) {
        call.command = message->TipcCommand();
        call.raw = message->data;
    } else {
        const auto request = ipc::ReadCmif(*message);
        REQUIRE(request);
        call.command = request->command;
        call.raw = request->raw;
        token = request->token;
    }
    ipc::Reply reply{.result = ipc::Dispatch(service, call, kTest)};
    reply.raw = std::span{call.out_raw}.first(call.out_size);
    REQUIRE(call.out_moves.size() <= 1);
    u32 handle = 0;
    if (!call.out_moves.empty()) {
        const auto added = client.Handles().Add(call.out_moves.front());
        REQUIRE(added);
        handle = added->value;
        reply.move_handles = {&handle, 1};
    }
    if (call.is_tipc) {
        REQUIRE(ipc::WriteTipcReply(bytes, message->type, reply));
    } else {
        REQUIRE(ipc::WriteCmifReply(bytes, token, reply));
    }
}

TEST_CASE("sm opens a typed session by name over CMIF and TIPC without a CPU") {
    service::ServiceRegistry registry;
    service::InstallFamilies(registry);
    auto client = Client();
    auto manager = registry.Open("sm:", *client);
    REQUIRE(manager);
    REQUIRE(&manager->Info() == &nn::sm::detail::IUserInterface::kInfo);
    Words words{4, 0x8000000A, 1, 0, 0, 0, 0, 0, 0x49434653, 0, 0, 10};
    Send(*client, *manager, words);
    CHECK(words == Words{0, 8, 0, 0, 0x4F434653, 0, 0, 10});

    words = {6, 10, 0, 0, 0x49434653, 1, 1, 11};
    std::memcpy(&words[8], "time:u", 6);
    Send(*client, *manager, words);
    const Handle first{words[3]};
    CHECK(words == Words{0, 0x80000008, 32, first.value, 0x4F434653, 0, 0, 11});
    const auto session = client->Handles().Find<ipc::Session>(first);
    REQUIRE(session);
    CHECK(session->Root().Info().name == "nn::timesrv::detail::service::IStaticService");
    CHECK_FALSE(client->Handles().Find<Event>(first));
    REQUIRE(client->Handles().Close(first));

    words = {17, 2};
    std::memcpy(&words[2], "sm:", 3);
    Send(*client, *manager, words);
    const Handle second{words[3]};
    CHECK(words == Words{17, 0x80000001, 32, second.value, 0});
    CHECK_FALSE(client->Handles().Find<ipc::Session>(first));
    const auto another = client->Handles().Find<ipc::Session>(second);
    REQUIRE(another);
    CHECK(&another->Root().Info() == &manager->Info());
    words = {17, 2, 0x610062};
    Send(*client, another->Root(), words);
    CHECK(words == Words{17, 1, result::sm::kInvalidServiceName.raw});
    words = {18, 5, 0, 0x61, 0, 2, 1};
    Send(*client, another->Root(), words);
    CHECK(words == Words{18, 1, result::sm::kNotAllowed.raw});
    words = {18, 3};
    Send(*client, another->Root(), words);
    CHECK(words == Words{18, 1, result::sf_hipc::kInvalidCmifRequest.raw});
    CHECK(client->Handles().Count() == 1);
    client->Handles().Clear();
}

TEST_CASE("a declared service without a factory still reports the full command name") {
    service::ServiceRegistry registry;
    auto client = Client();
    const auto object = registry.Open("time:u", *client);
    REQUIRE(object);
    ipc::Call call{*client};
    call.command = 102;
    CHECK(ipc::Dispatch(*object, call, kTest) == result::sf::kUnknownMethodId);
    call.out_raw.fill(0xAB);
    CHECK(ipc::Dispatch(*object, call, {}).Ok());
    CHECK(call.out_size == 4);
    CHECK(std::ranges::all_of(call.out_raw, [](u8 byte) { return byte == 0; }));
    const auto calls = UnimplementedCalls();
    const auto found = std::ranges::find(
        calls, "nn::timesrv::detail::service::IStaticService::GetStandardUserSystemClockInitialYear",
        &UnimplementedCall::name);
    REQUIRE(found != calls.end());
    CHECK(found->count == 2);
}

class Cores final : public CoreSet {
public:
    void Acquire(Thread&) override {}
    void Release(Thread&) override {}
    void Yield(Thread&, YieldType) override {}
    Result Block(Thread&, std::unique_lock<std::mutex>&, Deadline) override { return result::svc::kTimedOut; }
    void Wake(Thread&, Result) override {}
    void Reschedule(Thread&) override {}
};

class Guest final : public Thread {
public:
    Guest(Ref<Process> client, CoreSet& cores) : Thread(std::move(client), cores, {}) {}
};

class Handlers final : public svc::SvcHandlers {
public:
    Result SetHeapSize(Thread&, u64& address, u64 size) override {
        address = size + 1;
        return kSuccess;
    }
    void SleepThread(Thread&, i64 value) override { slept = value; }
    i64 GetSystemTick(Thread&) override { return 0x1122334455667788; }
    i64 slept = 0;
};

TEST_CASE("SVC dispatch uses the calling process ABI, including split and signed registers") {
    Cores cores;
    Handlers handlers;
    for (const bool wide : {true, false}) {
        auto guest = MakeRef<Guest>(Client(wide), cores);
        std::array<u64, 8> registers{0, 0x1122334455667788};
        svc::Dispatch(handlers, *guest, 1, registers);
        CHECK(registers[0] == 0);
        CHECK(registers[1] == (wide ? 0x1122334455667789ULL : 0x55667789ULL));
        registers = {wide ? ~u64{0} : 0xFFFFFFFF, 0xFFFFFFFF};
        svc::Dispatch(handlers, *guest, 0x0B, registers);
        CHECK(handlers.slept == -1);
        handlers.slept = 0;
        svc::Dispatch(handlers, *guest, 0x1E, registers);
        CHECK(registers[0] == (wide ? 0x1122334455667788ULL : 0x55667788ULL));
        if (!wide) {
            CHECK(registers[1] == 0x11223344);
        }
        for (const u32 number : {0x20u, 0xFFu, 0x100u}) {
            svc::Dispatch(handlers, *guest, number, registers);
            CHECK(registers[0] == result::svc::kNotImplemented.raw);
        }
    }
    CHECK(std::ranges::count_if(svc::kSvcInfo, [](const auto& info) { return !info.name.empty(); }) == 124);
}

} // namespace
} // namespace lichii::os
