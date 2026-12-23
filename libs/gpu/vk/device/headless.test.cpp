#include "gpu/vk/device/device.hpp"

#include <catch2/catch_test_macros.hpp>

namespace lichii::gpu::vk {

TEST_CASE("Surface-free devices have a graphics queue but cannot present") {
    auto device = Device::OpenHeadless();
    REQUIRE(device);
    CHECK((*device)->Caps().MeetsFloor());
    CHECK((*device)->GraphicsQueue() != VK_NULL_HANDLE);
    auto result = (*device)->PresentClear({640, 480}, {});
    REQUIRE_FALSE(result);
    CHECK(result.error().operation == "presentation requires a surface");
    CHECK_FALSE((*device)->PresentImage({}, {}));
}

} // namespace lichii::gpu::vk
