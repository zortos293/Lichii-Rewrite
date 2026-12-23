#include "gpu/vk/device/quirks.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>

namespace lichii::gpu::vk {

TEST_CASE("Each pinned driver rule has evidence, a retest and a working override") {
    REQUIRE(QuirkTable().size() == 102);
    u32 untested{};
    for (const auto& rule : QuirkTable()) {
        CAPTURE(rule.line, rule.key);
        CHECK_FALSE(rule.source.empty());
        CHECK_FALSE(rule.retest.empty());
        untested += rule.upstream_check == "never";
        const Driver driver{rule.driver, rule.versions.first, rule.devices[0].first,
                            rule.systems.substr(0, rule.systems.find(','))};
        REQUIRE(rule.Matches(driver));
        CHECK(Quirks(driver, {}).Applies(rule.key, rule.action));
        CHECK_FALSE(Quirks(driver, std::array{rule.key}).Applies(rule.key, rule.action));
    }
    CHECK(untested == 79);
}

TEST_CASE("Driver version fields, OS and device ranges restrict the imported rules") {
    constexpr auto input = "VK_EXT_vertex_input_dynamic_state";
    constexpr auto mesh = "VK_EXT_mesh_shader";
    constexpr auto boundary = (580u << 22) | (119u << 14) | (2u << 6);
    Driver driver{VK_DRIVER_ID_NVIDIA_PROPRIETARY, boundary, 0x2180, "linux"};
    CHECK_FALSE(Quirks(driver, {}).Applies(input));
    --driver.version;
    CHECK(Quirks(driver, {}).Applies(input));
    CHECK(Quirks(driver, {}).Applies(mesh));
    driver.device = 0x217f;
    CHECK_FALSE(Quirks(driver, {}).Applies(mesh));
    CHECK(Quirks(driver, {}).Applies("vkCreateGraphicsPipelines"));
    driver.system = "windows";
    CHECK_FALSE(Quirks(driver, {}).Applies("vkCreateGraphicsPipelines"));

    Driver intel{VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (101u << 14) | 4096u, 0, "windows"};
    CHECK(Quirks(intel, {}).Applies("VK_SHADER_STAGE_COMPUTE_BIT", Action::Warn));
    intel.version += 286;
    CHECK_FALSE(Quirks(intel, {}).Applies("VK_SHADER_STAGE_COMPUTE_BIT", Action::Warn));
    intel.id = VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;
    intel.system = "linux";
    CHECK_FALSE(Quirks(intel, {}).Applies("VK_EXT_conditional_rendering"));
    CHECK(Quirks(intel, {}).Applies("VK_MEMORY_PROPERTY_HOST_CACHED_BIT", Action::Prefer));
}

} // namespace lichii::gpu::vk
