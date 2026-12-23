#include <algorithm>
#include <cstring>
#include <fstream>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "base/unimplemented.hpp"
#include "os/service/family.hpp"
#include "session/core/gpu/graphics.hpp"
#include "session/core/guest.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;

TEST_CASE("The public NRO has a redirectable NVN export and its own RX thunk image", "[.exports]") {
    std::ifstream input{"amberlith.nro", std::ios::binary};
    std::vector<u8> bytes{std::istreambuf_iterator<char>{input}, {}};
    const auto redirect = Graphics::Redirect();
    auto program = os::loader::LoadNro(bytes, {.redirect = redirect});
    REQUIRE(program);
    REQUIRE(program->thunk_base);
    REQUIRE(program->images.size() == 2);
    const auto target = program->thunk_base + redirect.entry_offset;
    CHECK(program->arena->Query(target).permission == os::MemoryPermission::ReadExecute);
    CHECK(program->arena->Read<u32>(target) == redirect.code[redirect.entry_offset / 4]);
    const auto entry = program->registers.pc;
    const auto branches = std::ranges::count_if(program->modules.front().entries, [&](u64 address) {
        const auto branch = 0x14000000 | ((target - address) / 4);
        const auto offset = address - entry;
        return program->arena->Read<u32>(address) == branch &&
               std::memcmp(bytes.data() + offset, program->modules.front().executable.data() + offset, 4) !=
                   0;
    });
    CHECK(branches == 1);
}

void Start(Guest& guest, u8 mode) {
    std::ifstream input{"guest.nro", std::ios::binary};
    std::string bytes{std::istreambuf_iterator<char>{input}, {}};
    REQUIRE(bytes.size() == 0x40000);
    bytes[0x1fffc] = static_cast<char>(mode);
    std::ofstream{"fixture.nro", std::ios::binary} << bytes;
    auto services = std::make_shared<os::service::ServiceRegistry>();
    os::service::InstallFamilies(*services);
    REQUIRE_FALSE(guest.Start({"fixture.nro", 0, {}}, services));
}

std::optional<Fatal> Run(u8 mode) {
    Guest guest;
    Start(guest, mode);
    REQUIRE(guest.WaitUntil(std::chrono::steady_clock::now() + 15s));
    return guest.Join();
}

TEST_CASE("A synthetic NRO resolves NVN, waits for a fence and reads a Vulkan uniform upload") {
    const auto fatal = Run(0);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("A synthetic NRO receives a sampler bias in S0 without changing X0 or the rest of V0") {
    const auto fatal = Run(7);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("A64 memory callbacks refill a uniform upload and return its list to the caller") {
    const auto fatal = Run(8);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("An A64 callback returning without memory stops the interrupted upload") {
    const auto fatal = Run(9);
    REQUIRE(fatal);
    CHECK(fatal->details.contains("nvnCommandBufferUpdateUniformBuffer"));
}

TEST_CASE("An invalid bootstrap name stops at the registered thunk") {
    const auto fatal = Run(3);
    REQUIRE(fatal);
    CHECK(fatal->details.contains("nvnBootstrapLoader"));
}

TEST_CASE("An unsatisfied GPU event times out before the guest releases the queue") {
    const auto fatal = Run(4);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("An event producer on the waiting guest's core releases a fenced submission") {
    const auto fatal = Run(5);
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("Stop cancels an unbounded wait behind a GPU event") {
    Guest guest;
    Start(guest, 6);
    const auto reached = [] {
        return std::ranges::any_of(UnimplementedCalls(),
                                   [](const auto& call) { return call.name == "svc::[0x4e58]"; });
    };
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!reached() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(reached());
    guest.Stop();
    REQUIRE(guest.WaitUntil(deadline));
    CHECK_FALSE(guest.Join());
}

TEST_CASE("A rejected Vulkan pool stops the guest instead of submitting or reporting success") {
    const auto fatal = Run(1);
    REQUIRE(fatal);
    CHECK(fatal->details.contains("map checked GPU pool"));
}

TEST_CASE("Stop joins a live GPU caller and a second core doing IPC and heap edits") {
    Guest guest;
    Start(guest, 2);
    const auto reached = [] {
        return std::ranges::any_of(UnimplementedCalls(),
                                   [](const auto& call) { return call.name == "svc::[0x4e57]"; });
    };
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!reached() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    REQUIRE(reached());
    guest.Stop();
    REQUIRE(guest.WaitUntil(deadline));
    CHECK_FALSE(guest.Join());
}

} // namespace
} // namespace lichii::session
