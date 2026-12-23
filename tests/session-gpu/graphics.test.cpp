#include <fstream>

#include <catch2/catch_test_macros.hpp>

#include "os/service/family.hpp"
#include "session/core/guest.hpp"

namespace lichii::session {
namespace {

using namespace std::chrono_literals;

std::optional<Fatal> Run(const std::string& path) {
    Guest guest;
    auto services = std::make_shared<os::service::ServiceRegistry>();
    os::service::InstallFamilies(*services);
    REQUIRE_FALSE(guest.Start({path, 0, {}}, services));
    REQUIRE(guest.WaitUntil(std::chrono::steady_clock::now() + 15s));
    return guest.Join();
}

TEST_CASE("A synthetic NRO resolves NVN, waits for a fence and reads a Vulkan uniform upload") {
    const auto fatal = Run("guest.nro");
    INFO((fatal ? fatal->message + ": " + fatal->details : ""));
    REQUIRE_FALSE(fatal);
}

TEST_CASE("An unimplemented function reached through its thunk stops the session") {
    std::ifstream input{"guest.nro", std::ios::binary};
    std::string bytes{std::istreambuf_iterator<char>{input}, {}};
    const auto offset = bytes.find("nvnDeviceBuilderSetDefaults");
    REQUIRE(offset != std::string::npos);
    constexpr std::string_view name = "nvnTextureBuilderSetDevice";
    bytes.replace(offset, name.size() + 1, name.data(), name.size() + 1);
    std::ofstream{"unsupported.nro", std::ios::binary} << bytes;
    const auto fatal = Run("unsupported.nro");
    REQUIRE(fatal);
    CHECK(fatal->details.contains(name));
}

} // namespace
} // namespace lichii::session
