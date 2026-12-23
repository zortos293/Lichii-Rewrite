#include "os/service/vi/client.test.hpp"

#include "os/kernel/kernel.results.hpp"
#include "os/service/network/network.results.hpp"

namespace lichii::os::service::network {
namespace {
using namespace display_test;
using namespace result::ldn;

using Network = std::array<u8, 0x480>;

struct Wireless : Client {
    Handle creator = Service("ldn:u");
    Handle local = Object(creator, Request(0));

    void Initialize() { Send(local, Request(402, 4).Special(true).Arg(0, 4)); }
    Request Create(u8 room = 5) {
        return Request(202, 38)
            .Arg(0, 0x00100001u)
            .Arg(17, 0x6f684365u)
            .Arg(30, 0x12345678ULL)
            .Arg(32, 0x23450000u)
            .Arg(34, (u32{room} << 16) | 11)
            .Arg(35, 29u);
    }
    Network Info() {
        Send(local, Request(1).Receive(kOut, sizeof(Network)));
        return process->Memory().Read<Network>(kOut).value();
    }
    Request Updates(u32 count) {
        Request request(101);
        request.Receive(kOut, sizeof(Network));
        request.words[1] += 1 << 10;
        request.words[12] = kExtra;
        request.words[13] = (count * 8) << 16;
        return request;
    }
};

TEST_CASE_METHOD(Wireless, "LDN objects isolate state and signal a copied event on changes") {
    auto monitor = Object(creator, Request(1));
    Send(monitor, Request(0, 2), result::sf_hipc::kInvalidCmifRequest);
    Send(monitor, Request(0, 2).Special(true));
    Send(monitor, Request(0, 2).Special(true), kInvalidState);
    auto other = Object(creator, Request(0));
    auto event = GetEvent(local, Request(100));
    Send(local, Request(200), kInvalidState);
    CHECK_FALSE(event->IsSignaled());
    Initialize();
    Send(local, Request(200));
    event->Clear();
    Send(local, Create(9), kInvalidNodeCount);
    REQUIRE_FALSE(event->IsSignaled());
    Send(local, Create());
    CHECK(event->Reset());
    CHECK(Send(local, Request(0))[8] == 3);
    CHECK(Send(other, Request(0))[8] == 0);
    const auto info = Info();
    CHECK(info[10] == 0x45);
    CHECK(info[0x48] == 11);
    CHECK(info[0x66] == 5);
    CHECK(info[0x67] == 1);
    CHECK(info[0x74] == 'e');
    CHECK(info[0x96] == 29);
    CHECK(Send(local, Request(5))[12] == 0x5000b);
    Send(local, Request(204));
    CHECK(event->Reset());
    Send(local, Request(4), kInvalidState);
    Send(local, Request(201));
    Send(local, Request(300));
    Send(local, Request(207, 1), result::sf::kUnknownMethodId);
    Send(local, Request(102, 26).Map(kOut, 0), kInvalidArgument);
    CHECK(Send(local, Request(102, 26).Map(kOut, sizeof(Network)))[8] == 0);
    auto join = Request(302, 31).Pointer(kIn, sizeof(Network));
    REQUIRE(process->Memory().Write(kIn, Network{}));
    Send(local, join, kInvalidNodeCount);
    REQUIRE(process->Memory().Write(kIn, info));
    Send(local, join, kConnectionTimeout);
    CHECK(Send(local, Request(0))[8] == 4);
    Send(local, Request(401));
    CHECK(Send(local, Request(0))[8] == 0);
}

TEST_CASE_METHOD(Wireless, "LDN consumes history on a valid read and preserves advertisements on error") {
    Initialize();
    Send(local, Request(200));
    Send(local, Create());
    const auto first = Info();
    Send(local, Updates(9), kInvalidBufferCount);
    Send(local, Updates(0), kInvalidArgument);
    Send(local, Updates(1));
    CHECK(process->Memory().Read<u64>(kExtra) == 1);
    Send(local, Updates(8));
    CHECK(process->Memory().Read<u64>(kExtra) == 0);
    std::array<u8, 385> bytes{};
    bytes.fill(0x79);
    REQUIRE(process->Memory().Write(kIn, bytes));
    Send(local, Request(206).Pointer().Map(kIn, 384, true));
    Send(local, Request(206).Pointer().Map(kIn, 385, true), kAdvertiseDataTooLarge);
    CHECK(Info()[0x3eb] == 0x79);
    Send(local, Request(206).Pointer().Map(0, 0, true));
    CHECK(Info() == first);
    Send(local, Request(401));
    Initialize();
    Send(local, Request(200));
    Send(local, Create());
    CHECK(Info() != first);
}

struct Sockets : Client {
    Handle bsd = Service("bsd:u");
    Handle monitor = Service("bsd:u");
    Handle transfer = process->Handles()
                          .Add(MakeRef<TransferMemory>(process, kBacking, 4096u, MemoryPermission::None))
                          .value();
    Request Register(u64 size = 4096) {
        return Request(0, 12)
            .Special(true, {transfer})
            .Arg(0, 1)
            .Arg(5, 512)
            .Arg(6, 512)
            .Arg(7, 1)
            .Arg(10, size);
    }
    void Start() {
        Send(bsd, Register());
        Send(monitor, Request(1, 2).Special(true));
        REQUIRE(process->Handles().Close(transfer));
    }
    u32 Datagram() {
        auto reply = Send(bsd, Request(2, 3).Arg(0, 2).Arg(1, 2));
        REQUIRE(reply[9] == 0);
        return reply[8];
    }
};

TEST_CASE_METHOD(Sockets, "BSD checks registration, socket type, timeout range and descriptor lifetime") {
    Send(bsd, Register(8192), result::svc::kInvalidSize);
    Start();
    const auto raw = Send(bsd, Request(2, 3).Arg(0, 2).Arg(1, 3));
    CHECK(raw[8] == 0xffffffff);
    CHECK(raw[9] == 22);
    auto fd = Datagram();
    auto set = [&](u32 size, i64 sec, i64 usec, u32 option = 0x1006) {
        REQUIRE(process->Memory().Write(kIn, std::array<i64, 2>{sec, usec}));
        return Send(
            bsd, Request(21, 3).Pointer().Map(kIn, size, true).Arg(0, fd).Arg(1, 0xffff).Arg(2, option))[9];
    };
    CHECK(set(4, 1, 0) == 22);
    CHECK(set(16, 0, 1000000) == 33);
    CHECK(set(16, -1, 0, 0x1005) == 33);
    CHECK(set(16, 2, 999999) == 0);
    CHECK(set(16, 3, -1) == 33);
    auto get = Request(17, 3).Map(kOut, 16).Arg(0, fd).Arg(1, 0xffff).Arg(2, 0x1006);
    CHECK(Send(bsd, get)[10] == 16);
    CHECK(process->Memory().Read<std::array<i64, 2>>(kOut) == std::array<i64, 2>{2, 999999});
    CHECK(Send(bsd, Request(26, 1).Arg(0, fd))[9] == 0);
    CHECK(Send(bsd, get)[9] == 9);
}

TEST_CASE_METHOD(Sockets, "BSD checks process registration and shares descriptors only through clones") {
    Send(monitor, Request(1, 2).Special(true), result::svc::kInvalidState);
    Send(bsd, Request(0, 12).Special(true, {monitor}), result::svc::kInvalidHandle);
    Send(bsd, Register().Arg(7, 2), result::svc::kInvalidSize);
    Send(bsd, Register());
    Send(monitor, Register(), result::svc::kInvalidState);
    Send(monitor, Request(1, 2).Special(true));
    Send(monitor, Request(2, 3).Arg(0, 2).Arg(1, 2), result::svc::kInvalidState);
    const auto fd = Datagram();
    auto clone = Request(4, 1).Arg(0, 1u);
    clone.words[0] = 5;
    const auto session = Object(bsd, clone);
    REQUIRE(process->Handles().Close(bsd));
    CHECK(Send(session, Request(26, 1).Arg(0, fd))[9] == 0);
    REQUIRE(process->Handles().Close(session));
    bsd = Service("bsd:u");
    Send(bsd, Register());
    CHECK(Send(bsd, Request(26, 1).Arg(0, fd))[9] == 9);
    Send(bsd, Request(14, 1).Pointer().Map(kIn, 16, true), result::sf::kUnknownMethodId);
}

TEST_CASE_METHOD(Sockets, "BSD loopback binds reserve ports and return only the requested address bytes") {
    Start();
    const auto first = Datagram();
    const auto second = Datagram();
    using Address = std::array<u8, 16>;
    Address loopback{0, 2, 0, 0, 127, 0, 0, 1};
    REQUIRE(process->Memory().Write(kIn, loopback));
    auto bind = [&](u32 fd) { return Send(bsd, Request(13, 1).Pointer().Map(kIn, 16, true).Arg(0, fd))[9]; };
    CHECK(bind(first) == 0);
    CHECK(bind(first) == 22);
    REQUIRE(process->Memory().Write(kIn, Address{16, 2, 0, 0, 192, 0, 2, 1}));
    CHECK(bind(second) == 99);
    Address sentinel{};
    sentinel.fill(0xee);
    REQUIRE(process->Memory().Write(kOut, sentinel));
    const auto name = Send(bsd, Request(16, 1).Map(kOut, 8).Arg(0, first));
    CHECK(name[9] == 0);
    CHECK(name[10] == 8);
    auto result = process->Memory().Read<Address>(kOut).value();
    CHECK(result[0] == 16);
    CHECK(result[1] == 2);
    CHECK((result[2] | result[3]) != 0);
    CHECK(result[4] == 127);
    CHECK(result[7] == 1);
    CHECK(result[8] == 0xee);
    REQUIRE(process->Memory().Write(kIn, result));
    CHECK(bind(second) == 98);
    CHECK(Send(bsd, Request(26, 1).Arg(0, first))[9] == 0);
    CHECK(bind(second) == 0);
}
} // namespace
} // namespace lichii::os::service::network
