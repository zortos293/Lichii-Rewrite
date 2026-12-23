# Vulkan replay renderer

`vk::VulkanRenderer` consumes the neutral `gpu::Renderer` calls. It owns one G1 device,
one G6 buffer manager and one G7 pipeline cache. Create, use and destroy it on the same
thread. Do not submit to that device elsewhere. Release the renderer before the window
surface or guest arena goes away.

## Compose a session

1. Open the device on the native surface. Move it and the guest arena's single memory
   tracker into `VulkanRenderer::Create`. Supply a checked, writable mapping callback
   for `Map`. Keep its pin through the call. Route committed and aborted mapping edits
   through the renderer's `MappingObserver` interface. Follow the
   [memory rules](../../memory/README.md) for whole pages, exclusive access and CPU transitions.
2. Map each fresh pool ID once. Outside CPU execution, call `WillWrite` **before**
   a host write. Use `WillRead` before a CPU read. `Resolve` lands pending work and
   returns the current generation for one checked pool range. Stop on `Failure()`.
3. Specialize each shader with `Renderer::ShaderCaps(stage)`. Vertex, fragment and
   compute return capabilities, as does evaluation on tessellation devices. Use
   `Renderer::RegisterGraphics` for trusted vertex and fragment output. For direct
   patch draws use `RegisterPatches` with vertex, evaluation and fragment modules
   and their hashes in that order. Supply at least 80 push bytes including [the
   six levels](../pipeline/README.md). Graphics and compute share one
   program key space. Use a fresh key per specialization and layout. G7 owns imported
   modules, even if the second import fails. See the [registration contract](../../../../docs/adr/gpu-contracts.md#translation-and-binding).
4. Supply the replay resource provider. Pin buffer ranges, upload storage and image
   mappings through retirement, including while a queue is blocked. Return `Resolve`'s
   current generation at execution. `Written` reports replay order, not completed
   writeback. Do not invalidate the destination a second time.
5. Submit handles to replay. `Pump()` issues ready work. Outside `Pump`, call
   `NextCompletion()` until it returns an empty optional. For each returned submission,
   call `Complete` on replay and check its result. Pump again to release dependent queues.
   A blocked queue alone cannot make progress. Do not poll it in a loop.
6. Call `Resize` with the drawable extent. To present, resolve the image again after
   writeback. Pass its current view and crop to `Present`. Check `Failure()` and
   `LastPresent()` for error, retry or suspension. There is one display per renderer.
   `Device::PresentImage` borrows a same-device, blit-capable RGBA8 image in transfer
   source layout and a checked in-bounds crop. It waits for the blit before returning.

`Submit` does not wait for the GPU. `NextCompletion` can block. The renderer serializes
operations through a reusable command buffer and fence. A later operation, mapping edit
or host access can force earlier work to land first. Each image write goes through G4
staging, Vulkan readback, fence wait, invalidation, conversion and a generation-checked
G6 write. G6 handles buffer copies and their fences. A failed command stops the renderer.
Do not retire failed work. Drain or stop the device before discarding replay's leases.

On devices with `occlusionQueryPrecise`, each draw runs inside a precise occlusion
query. `Drain` reads the completed result into the issuing queue's total before the
next draw reuses the slot. No query spans a render pass boundary. Devices without
precise queries can draw but cannot supply sample counts.

For transform feedback, registration reads the vertex entry point's Xfb mode,
buffer and stride. A direct draw with a capture target requires enabled
`VK_EXT_transform_feedback`, one output of at most 64 MiB and a separate
four-byte cursor. The renderer stages both, enables capture only around the
draw, then commits the result and the device's byte count after the fence.
The same pipeline can draw with capture paused or off.

Clock reads submit a timestamp on the graphics queue after prior work drains. The
first reading sets the origin. Subsequent readings use differences modulo the queue's
`timestampValidBits` and `timestampPeriod` in nanoseconds per tick. If the interval
from the previous submission to this fence could include a whole counter period,
the clock refuses the ambiguous reading and all later ones. The steady clock only
bounds this interval; all reported times come from GPU ticks. Zero valid bits
means no clock. Each read waits for a fence.

Registration accepts whole words from 0 through 128 bytes. It does not reflect SPIR-V.
Supply the same number of bytes on every draw. The pinned translator's
[default Maxwell graphics layout](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/pipeline.c#L691-L697)
reserves 128 bytes. The 64-byte range in the triangle test covers that specific pair of
shaders, not every program. An empty descriptor list does not imply zero push bytes.

The renderer packs each draw's uniforms into one mapped buffer at device-aligned offsets.
The binding may start at an unaligned guest address. It copies the required bytes before
`Draw` returns. The most recent descriptor layout, sets, uniform buffer, samplers and
sampled images survive until at least the draw fence. After the fence, the renderer reuses
the sets for the same program and pipeline. It compares sampler settings by value and
checks the image view and storage generation before reusing uploaded texels. Switching
descriptor layouts replaces this cache. No descriptor setup is needed for empty layouts.

Only an explicit `NullSampledImage` selects the renderer's shared 1×1 RGBA8 UNORM
image. On first use the renderer clears it to transparent black outside rendering,
then transitions it to shader-read layout. The image outlives descriptor sets and
needs no guest storage. The binding uses the same sampler checks and limits as a
real image. Missing descriptors and invalid views still fail.
See [ScarletNX's zero image](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/texture.c#L4523-L4585)
and [separate sampler selection](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L8863-L8877).
Copyright 2026 the ScarletNX contributors.

## Scope and verification

The supported paths are full D32Float and D24S8 clears, RGBA8 color clears and readback,
RGBA8 UNORM uploads and blits, buffer copy, barriers, direct
descriptor-free compute, and direct or indirect graphics with one RGBA8 UNORM color
target, an optional equal-sized D32Float or D24S8 attachment, one signed viewport and
optional vertex streams. Rendering and blits use
single-sample 2D views. Presentation uses a nearest blit to a FIFO UNORM
swapchain. No general render-state recording, storage descriptors,
frame capture, guest window calls or production resource
provider. This path stages each operation separately. It is not a performance baseline.

Slot zero accepts float clears for RGBA8 UNORM and matching unsigned or signed
integer clears for RGBA8 UINT or SINT. Vulkan converts the clear value within the
clipped render area. After the fence, the renderer restores channels excluded by
`ClearColor::mask` from the original packed texels before writing guest storage.
An empty area or zero mask leaves the generation unchanged. Resolve the image
again before a subsequent clear or image-to-buffer copy. Integer readback copies
the raw bytes without normalization.

For block-linear four-sample RGBA8 UNORM, `Clear` doubles both dimensions and
the clipped rectangle. The resulting single-sample Vulkan image holds every
sample separately. The expanded extent must fit the host framebuffer limits.
`Copy` reserves the 4× to 1× pair for full, unfiltered resolves between
disjoint equal-size surfaces. It waits for earlier writes, unpacks the source,
averages each 2×2 group per channel and rounds ties to even. It repacks into
the previous destination bytes to preserve padding, then writes through the
memory tracker. This path does not support multisample draws or depth resolves.

Draws load both attachments from disjoint guest ranges and keep them alive until
the draw fence signals. D24S8 uses one view for depth and stencil but two copy
regions. [ImageTransfer](../image/transfer.cpp) packs stencil in the low byte of
each guest word. A full-surface clear of one aspect loads the other first.
Partial stencil clear masks and partial depth/stencil rectangles fail. A draw
writes the packed target back if it can change depth or stencil. Read-only
tests leave the attachment generation unchanged.

Devices with `depthBounds` use the native test. Otherwise a single-sample,
read-only D32Float draw can use a private D32FloatS8Uint attachment. After prior
writes land, the renderer unpacks the guest depth plane and sets a stencil byte
to one for each stored depth inside the inclusive interval. It uploads both
planes together. A read-only stencil comparison gates the ordinary depth test,
color writes and precise sample counts. The guest layout stays D32Float.
The fallback rejects depth writes, guest stencil tests and multisampling.

Buffer uploads gather packed or pitched source rows into the destination's staging
image before a Vulkan buffer-to-image copy. Readback copies the rectangle into packed
staging, then writes only the guest texels after its fence, optionally reversing Y.
For a 3D image, staging holds the whole mip. Upload changes one slice before sending
the volume to Vulkan. Readback selects one slice with the image's Z offset.
Image rectangles use a nearest Vulkan blit with optional scaling and X and Y
source reversal. Both images stay alive through completion. NVN texture copies
still require equal extents. `DrawTexture` can scale a source rectangle.
No linear filtering, mirrored uploads or X-mirrored readbacks.

### Vertex streams and viewport

Pass the prepared viewport directly: `(x, y + h, w, -h)` or `(x, y, w, h)`.
Both Y endpoints must fit the device bounds. The renderer does not reflect the
scissor, invert `raster.clockwise` or alter the depth range.

Use current pool ranges for every binding. The renderer accepts one to four
32-bit float components, with four-byte aligned fetch addresses and strides.
An absent divisor selects vertex rate; divisor one selects instance rate. The
last fetch, including first vertex or first instance, must fit the declared
range. A zero stride repeats one element. The pipeline key includes the layout,
not the pool, generation, buffer offset or viewport. The queue owner drains the
previous fence before uploads and before retiring any pool.

An index binding selects `vkCmdDrawIndexed`. Its offset counts bytes; `Direct::first`
and `count` count indices. The renderer scans only that subrange, skips enabled restart
markers and checks each unsigned index plus the signed base before fetching attributes.
It binds the original pool buffer without widening or rebasing the data. U8 requires
[device support](../device/README.md#choosing-a-device). U16 and U32 use the core types.

`Indirect` uses the same checked vertex path. After previous work drains, the renderer
reads the live command words on the CPU and issues ordinary Vulkan draws in order.
It reads at most `max_count` records, skips zero counts and zero instances, and uploads
only the selected index bytes. Nonzero base instances require shader draw parameters.
This is not a native Vulkan multi-draw or a general GPU-resident argument path.

Indirect quads expand into two triangles per complete group of four, with a 64 MiB
limit on generated indices per call. A restart discards an unfinished group. An
indirect triangle strip splits at each enabled restart value before adding the base
vertex. Only runs of three or more indices draw. The queue retains the generated
index buffer until its fence signals.

`tests/renderer/vertex` uses synthetic GLSL and a headless lavapipe device.
It checks triangle coverage, scissor, winding, depth and attribute values in
guest memory, including after changing a buffer range and rewriting its bytes.
Four indexed draws check all three widths and both signs of the base vertex.
It does not run guest shaders or NVN commands.

### Run the tests

After building the Linux preset, run with `vulkan-validationlayers` installed:

```sh
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
ctest --preset linux -R tests/renderer -V
```

The test supplies synthetic Switch 1 command frames, GPU addresses and a one-slot upload
allocator. It uses a real memory arena, pins, recorder, replay, shader translator, pipeline
cache and Vulkan queue on lavapipe. The synthetic Maxwell vertex program uses vertex ID
bits to select the signs of X and Y. It emits `(-1,-1)`, `(1,-1)`, `(-1,1)` at Z = -1.
The test registers through `Renderer`, destroys the shader cache and clears the original
hashes before drawing. It repeats with 64- and 128-byte push ranges. The vertex push
selects clipping or depth adjustment. The test overwrites that word after each submit,
compares every pixel against a pixel-center triangle equation and scissor, then checks
the Xvfb screen independently. A second test overlaps a scissored red triangle at
Z = 0.25 with a green one at Z = 0.75. With `Less`, the 115 overlapping pixels stay
red only if the first draw writes depth. The test checks both images and row padding.
The compute shader has no observable output; that test
checks dispatch and retirement only.

The descriptor test builds a second synthetic Maxwell pair. Vertex bank 3 controls Z.
Fragment banks 3 and 2 supply coordinates, and `TEX.B` uses the handle from bank 2 at
byte 40. A simulated table gives byte 32 a different texture. The test uses G3's handle
reader, not guest pool resolution. It checks every output pixel after changing uniforms,
filters, address modes and image generations. It tests an opaque green custom border on
devices with `VK_EXT_custom_border_color` enabled and refusal otherwise.
The null texture test switches a binding from a real red image to transparent
black and back, with linear filtering and clamp-to-edge. Changing only the
sampler to clamp-to-border returns opaque white outside the image.

The synthetic instruction encodings and push layout use the pinned ScarletNX
[Maxwell decoder](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/sm53.decode),
[texture instructions](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/spirv_translate.c#L1545-L1638),
[integer operations](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/sail/sm53_int.sail),
[position fix](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/emit_io.c#L72-L120)
and [push block declarations](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/spirv_translate.c#L3090-L3111)
as references. Copyright 2026 the ScarletNX contributors.
