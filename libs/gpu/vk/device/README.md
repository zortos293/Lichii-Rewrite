# Vulkan device and presentation

Link `gpu/vk/device` for the pinned Vulkan headers and volk. Use `<vulkan/vulkan_core.h>` for
types and `Device::Api()` for device commands. The loader comes from the system at runtime.
No SDK or link to a particular Vulkan driver is required.

## Window lifetime

1. On `SurfaceReplaced`, call `Device::Open(window.Native())` on the window thread. The device
   owns the Vulkan surface, not the native handles. XCB, Wayland, Win32 and Android have adapters.
   Headless and unsupported targets return an error. There is no macOS window adapter yet.
2. Call `PresentClear` on that same thread with the drawable size in pixels. `Presented` means
   the presentation engine accepted the frame. `Suspended` means the drawable is empty. On
   `Retry`, poll the window and use its latest size on the next call.
3. Release the device **before returning** from `SurfaceLost`. If Vulkan reports
   `VK_ERROR_SURFACE_LOST_KHR` first, tell the window owner to call `LoseSurface()`.
   An error other than `Retry` or `Suspended` ends this device's presentation lifetime.

This path presents a clear, not an NVN frame. It uses FIFO, one submission fence and a
[present semaphore per image](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html).
Size changes and out-of-date or suboptimal results retire the old swapchain before reuse.
Rebuilding waits for the device; ordinary frames do not idle the queue.

## Choosing a device

The floor is Vulkan 1.3 with timeline semaphores, buffer device address, synchronization2 and
dynamic rendering. A graphics and compute queue must be available. Presentation can use a
second family. Only devices that can present an 8-bit RGBA or BGRA transfer destination to
the supplied surface qualify. Discrete GPUs rank above integrated, virtual and software devices.

`Caps().ShaderCaps(stage)` supplies G0's shader specialization inputs for the enabled features
and stage. A narrow subgroup does not count as a 32-lane warp. Check storage reads and writes
separately and supply known image formats even on devices with formatless access.

`Caps().index_type_uint8` names the enabled extension or is null. Byte indices
require `indexTypeUint8` and either `VK_EXT_index_type_uint8` or `VK_KHR_index_type_uint8`.
The device prefers the EXT name when both are present so Vulkan 1.3 validation layers
that predate the KHR promotion recognize the index type.

`Caps().max_custom_border_color_samplers` is zero when typed custom borders are unavailable.
Otherwise it limits the number of live custom-border samplers. They also count towards
`Caps().properties.limits.maxSamplerAllocationCount`. Supply the image view's format in
`VkSamplerCustomBorderColorCreateInfoEXT` because the device does not enable
`customBorderColorWithoutFormat`.

`Caps().FeedbackStride()` is zero unless `VK_EXT_transform_feedback`, the
`transformFeedback` feature and all three buffer bind, begin and end commands
are available. The device requests neither geometry streams nor feedback
queries. The vertex shader limit uses the smallest of the stream, buffer,
stride and storage limits, rounded down to a whole word. This is not a
guarantee of byte-count indirect draw support.

The Maxwell vertex translator passes the requested ordered words to
[ShXfb](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/spirv_translate.c#L2535-L2613).
It rejects repeated or missing outputs instead of accepting a partial
capture. The shader cache stores the host limit, layout presence, byte
stride and ordered slots, not the draw's destination addresses.

## Driver rules

`quirks.py` compiles the
[ScarletNX table](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/common/gpu/vk/extension_bans.txt)
from the existing pin. The data is copyright 2026 the ScarletNX contributors, GPL-3.0-or-later.
`QuirkTable()` retains the line number, source, reason, version range, retest and upstream check.
Of 102 rules, 79 say `never`: upstream has not retested them. None is a verified Lichii hardware
result. The tests exercise matching and overrides, not the reported driver bugs.

`Device::Open` logs the matching rules. Its optional second argument is a span of exact keys to
ignore for this device, for example `std::array<std::string_view, 1>{"shaderFloat16"}`. This
removes a rule, never enables a missing feature. Use `Policy().Applies(key)` for exclusions and
`Policy().Applies(key, Action::Prefer)` for opt-in paths. Warnings do not ban features.
The table describes optional paths: for example `maxPushConstantsSize` excludes placing
constant-buffer windows in push constants, not all push constants. A performance warning
about emulated timeline semaphores cannot remove the required Vulkan floor.

## Verify visible output

Run `ctest --preset linux -R libs/gpu/vk/device -V` after building. Linux requires the distribution
lavapipe ICD. The test maps an XCB window on Xvfb, presents twelve clears, and reads the entire
window rectangle from the **X screen** after each one. It checks resize and zero-size suspension.
It never maps a Vulkan image. The log includes the Mesa and LLVM versions.

To check a second Mesa build without changing the system driver, set `VK_DRIVER_FILES` to its
lavapipe manifest and run:

```sh
xvfb-run -a -s '-noreset -screen 0 640x480x24' build/linux/libs/gpu/vk/device/test-vk-present
```

For synchronization checks, install `vulkan-validationlayers` and set
`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` and
`VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` before CTest.
