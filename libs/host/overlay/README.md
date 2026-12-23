# Offscreen overlays

The frontend draws the overlay, not the game. Only the renderer can present. The test uses an
offscreen frame instead of a swapchain, and never gives the frontend the renderer's frame.

## Draw and composite

1. Select the Qt Quick Vulkan backend before constructing a window. On the frontend thread, give
   `QuickOverlay::Initialize` a `QVulkanInstance`, an adopted `QQuickGraphicsDevice`, a
   `QQuickRenderTarget` for a Vulkan image, its pixel extent and a detached QML root item. Keep
   the borrowed objects and image alive through teardown. The window stays hidden. `Draw` runs
   one Qt Quick frame, including polish and scene graph synchronization.
2. Use a single-sample, top-left, premultiplied `R8G8B8A8_UNORM` image. The two processes must
   agree on the device and driver UUIDs, image creation parameters, memory type and allocation
   size. The test fixes the parameters and uses identical dedicated allocations on lavapipe.
3. In the renderer, pass the device table, device, SPIR-V from
   [composite.comp](../../gpu/vk/overlay/composite.comp) and two storage image views to
   `OverlayCompositor::Create`. The first is the overlay, the second a distinct RGBA8 renderer
   frame of the same size. Keep the table, device and views alive for the pass. Transition both
   images to `GENERAL` and make earlier writes visible before calling `Record` on a compute
   queue's command buffer. The shader computes `source + frame * (1 - source.a)` in UNORM space.
   Synchronize the frame's compute writes before reading it. Retire submissions before destroying
   the pass or changing image pairs. This pass does not handle HDR or color space conversion.

For a native surface, use the renderer's `Device::Api()` and `Device::Handle()`. In the window's
synchronous `SurfaceLost` callback, retire submissions, release the pass and its views, then
destroy the renderer device before returning. The borrowed native handles expire on return.

## Linux proof

After `tools/setup.sh linux` and the Linux build, run:

```sh
ctest --preset linux -R tests/host/overlay/composite -V
```

The frontend renders QML straight into an exportable Vulkan color attachment. It releases
ownership to `VK_QUEUE_FAMILY_EXTERNAL`, waits for the queue to finish, and passes an
`OPAQUE_FD` memory handle to a new Qt-free renderer process as its standard input descriptor.
The renderer imports the allocation, acquires ownership and dispatches the pass over a synthetic
clear. Only the completed frame goes through a readback buffer. The test compares all four
channels of every pixel, including transparent background, a translucent rectangle and an
opaque rectangle that reaches the last row and column. Unsupported sharing fails the test.

This proves a single handoff, not streaming. There is no CPU upload fallback, shared semaphore
or session protocol for overlay lifetimes. The blocking queue and process waits are test-only.
A running session needs an OS handle channel, negotiated device support, synchronization in both
directions before image reuse, and retirement on resize or peer exit. Never send Vulkan handles
or local descriptor numbers as ordinary session data. The native game surface and its swapchain
stay with the renderer.
