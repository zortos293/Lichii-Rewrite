# NVN queue replay

`Replay` takes closed G2 recordings and emits calls to `gpu::Renderer`. It has no guest ABI,
GPU thread or Vulkan dependency. Serialize calls for one address space, including recorder access.
The renderer and resource provider must outlive replay. Neither may call back into it.

## Submit and retire

1. `Open` each queue with a distinct queue ID and syncpoint. IDs stay reserved until teardown.
2. `Submit` takes handles in order and returns the tail fence (`Submission`). The first value on each
   queue is 1. Empty submissions can carry waits and signal a fence without drawing.
3. `Pump` issues ready work in FIFO order per queue. A wait can name a future submission on
   another open queue. Only that stream stalls. For example, submit A:1 waiting for B:1,
   then submit B:1. The first pump emits B:1. After `Complete(B:1)`, the next pump emits
   A:1, including its renderer wait. A cycle or a missing producer stays pending. `Pump`
   returns the number issued, not a promise that all queues drained.
4. The renderer owner calls `Complete` for each fence in queue order **after GPU completion**.
   `Renderer::Submit` alone does not release resources or advance `Finished`. The neutral
   renderer has no completion callback. Feed notifications back between pumps.
5. `Close` releases persistent bindings on an idle queue. It refuses to strand a wait for a
   future signal. Completed fences remain queryable. Drain issued work before destruction,
   or stop the device before discarding replay on failure.

An in-list fence ends a batch. Later commands on that queue cannot issue before
the owner retires the fence. A wait after work starts another batch, so the prefix
can run even if the wait blocks. One submit can therefore consume several consecutive
queue values. Waits snapshot the latest preceding promise, not the last use of
that sync in the list. Only after validation of the entire expansion does replay
publish the final promise for each sync. It keeps no guest sync pointers afterward.

A bottom event signal ends a batch too. `Complete` updates the leased word before
advancing the queue, so an add reads the value after writeback. A wait starts a
batch and samples the word after previous work retires. An unmet wait leaves that
stream pending. Pump again on a producer signal or completion. Lost access latches
`Failed()` instead of treating an unreadable word as zero or retiring a failed write.

Submission snapshots each reachable recording once. An explicit stack expands calls in place,
including calls preserved by `CopyCommands`. The owned renderer commands, shader hashes, waits,
upload bytes and backing leases survive until retirement. Replay never looks up a command or
texture handle after submission. Rejected batches publish no bindings, fence or GPU work.
Registration starts after list validation. If a later pair fails, earlier successful
registrations stay cached, but no draw from that submission issues.
Each batch allows 262,144 root, command and descriptor visits combined and 64 MiB of inline
updates. The bounded `Snapshot` overload charges the list before reserving its command vector
and each update before copying its bytes. Repeated calls charge the same costs even on a
snapshot cache hit. Vertex array storage uses the same byte budget, and each draw charges
its active attributes against the work limit. These are host limits, not NVN memory charges.

## Counter reports

`ResetCounter(SAMPLES_PASSED)` saves the renderer's cumulative sample count at execution.
Each queue starts with a zero baseline. Reports subtract the last reset on that queue;
reading does not reset the counter. `ReportCounter` writes a 64-bit count followed by a
64-bit GPU timestamp. A timestamp-only report has a zero count. `ReportValue` writes just
the supplied 32-bit word. The command charges are
[8 bytes for reset and 24 for either report](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1300-L1314).

`Submit` pins each complete destination and translates it to its physical guest address.
Replay refreshes the range before writing, so earlier copies land first. The session's
checked writable mapping invalidates prior uploads before the write. A later copy can
read the report in the same list. Missing measurements stop replay before it signals.

The device getter and reports use the same ordered GPU clock. Both truncate to
[384 ticks per 625 nanoseconds](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvncmd.c#L399-L440).
The conversion getter reads the timestamp half of the supplied report, not the current
clock. Other counter types remain unsupported.

## Render enable

Each queue starts enabled. `SetRenderEnable` sets that queue's state directly.
`SetRenderEnableConditional` records a GPU address and a comparison, not a result.
The [reference charges](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1784-L1791)
are 4 command bytes for a direct enable and 16 for a condition.

Submission pins the two 64-bit counts at offsets 0 and 16. Replay reads them
after earlier copies and reports, ignoring the timestamps.
[Mode 0 tests equality and mode 1 tests inequality](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/maxwell/engines.c#L253-L269).
The decision holds across submissions until another enable command executes.
While disabled, the queue [skips draws, clears and DrawTexture](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/renderer.c#L208-L219).
Ordinary copies, dispatches, barriers and reports still execute. This path reads
the counts through guest memory and can wait for GPU writeback.

## Supply resources

- `Resources::Buffer` and `Texture` resolve live GPU addresses and texture handles at submission.
  `Upload` copies bytes to an immutable, renderer-readable staging range. These calls may reserve
  storage but must not mutate guest destinations. Return no pin on failure. Each `owner` keeps
  the mapping, allocation and any sampler alive. Reuse of a guest address needs a new identity.
- `Inputs` supplies the resolved programs, descriptor layouts, optional pinned depth view,
  optional pinned color target at slot zero and optional viewport for this submission.
  These are initial values. Target, viewport and scissor commands override them in
  list order. Each draw and clear snapshots its own state. Recorded bindings carry
  over on the same queue, not to other queues. Rebinding or closing releases the
  queue's lease, but a recording or in-flight submission can still own the image.
  Set `Pipeline::push_bytes` to the size of the registered layout's push range, in whole
  words up to 128 bytes. Submission checks `push_constants` against this range and copies
  the values. A descriptor maps one NVN kind, stage and slot to a renderer set, binding and array
  element. Mark storage descriptors that shaders can write. Queue bindings persist until replaced
  or closed. Direct buffers keep their leases. Virtual bindings keep the guest GPU address and
  size instead. Each draw or dispatch resolves them during submission and pins the current
  physical range in that batch. A later remap cannot redirect submitted work.
  Zero-sized buffer binds remove a slot. A missing required binding fails submission
  unless the guest verifies an [empty texture header](../guest/README.md#handles-and-selection)
  for an absent slot of a recorded graphics program.
- Immediate and deferred uniform and combined texture arrays feed the same slots as
  single binds. `Submit` reads each deferred array under the guest memory pin when it
  prepares that bind. The queue retains the resulting values, not the array address.
  Changing the array affects a later submission of the list, not earlier submitted
  draws or a later draw that only inherits the slots. There is no GPU-time reread
  after an in-list wait or a GPU write to the array.
- `Resources::Address` resolves the scratch pool by ID. The returned buffer lease must
  match the recorded pool, offset and size. Replacing scratch releases the queue's
  lease, but submitted work keeps the previous lease until completion.
- `Generation` queries the pinned range by pool identity, not by guest address. `Written` records
  a copy, clear, attachment or shader storage write in replay order. Advance generations for overlapping
  ranges only. This is not a notice of GPU completion. Mapping, CPU coherence and landing GPU
  writes remain the memory tracker's responsibility.

## Recorded programs

Vertex, evaluation and fragment selections persist independently on each queue.
A draw after a program command requires vertex and fragment stages, even if
`Inputs.graphics` was supplied. Only patch draws require and accept evaluation.
Each direct RGBA8 draw keeps its own ordered hashes and registration key. No
registration occurs for a bind alone. The owner registers a new program through
`Inputs.register_graphics` before the queue publishes the submission.

Direct patches require a recorded patch size. They reject primitive restart,
conservative rasterization and transform feedback. Each draw snapshots the
size and six levels. Inner and outer levels start at one and change independently.
The ordered hashes are vertex, evaluation, fragment. The renderer generates
the [pass-through control stage](../../vk/pipeline/README.md).

`SetViewportSwizzles` copies four signed selectors for viewport zero during
recording. Other slots and counts are unsupported. Replay keeps the selectors
on the queue even when the program changes. `Inputs.specialize_pre_raster`
selects an intermediate vertex variant for patches and applies nonidentity
mappings only to the final pre-raster stage before descriptor lookup. An external graphics
pipeline with no guest vertex source cannot apply them. [DrawTexture](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L17206-L17218)
uses its own pixel rectangle and identity mapping, so this setting does not
affect blit eligibility.

Transform feedback uses one output range, bound singly or as a one-element list.
Begin writes the vertex stride to the [control block](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/xfb.c#L29-L63)
and resets four private byte counters. With a control address, pause and end
publish the counters and resume reloads them. A temporary pause and resume
with address zero keep the private counters. Only active direct draws get a capture target. Paused draws
still rasterize. The queue retains the live counters across submissions and each
batch pins the ranges it uses. `DrawTransformFeedback` reads the stride and first
byte count after earlier writes land, then draws that many complete vertices
from the currently bound streams. A zero byte count emits no draw.

`Inputs.graphics_layout` supplies the descriptors for each selected stage.
Guest uniforms retain their buffer ranges. Each draw owns the requested bytes of
its [driver table](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L1220-L1234):
words 0 through 7 followed by the stage's 64-bit texture handles. The batch
keeps this storage alive across moves and replay. The renderer consumes the
byte span during `Draw`. Only slots selected by sampled-image descriptors
require resolution against the queue's current texture and sampler pools.

For a [two-word handle](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L1849-L1854),
both slots must be bound in the same stage. The first must contain a texture
ID tagged with bit 32 and the second only sampler bits 20–31. Replay combines
the low words without changing the table. A tagged handle read alone uses the
texture ID with sampler zero for the combined descriptor. A texel fetch does
not use the sampler's filters or address modes.

The renderer uses the guest image extent. When a fragment shader requests
the [resolution scale uniform](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L5698-L5714),
replay binds the constant vector `(1, 1, 1, 0)` at the translated binding.
The two inverse scales and the scale itself are one even if the host window
scales the presented image. The byte span points to static storage.

The [default Maxwell push range](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L14283-L14335)
is 128 bytes. Unused words are zero. For direct draws, word zero holds the base
instance on hosts without shader draw parameters. Otherwise it stays zero and
the [vertex shader](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/sail/sm53_io_spirv.h#L87-L98)
subtracts Vulkan's `BaseInstance` from `InstanceIndex`. Byte 4 selects conversion from near = −w
(1.0) or near = 0 (0.0). Byte 44 holds target height as an integer. Byte 48
holds the point-list size (1 for other topologies), bytes 56–63 the two inner
levels, bytes 64–79 the four outer levels and bytes 80–95
the signed viewport. Upper-left origin changes `(y, h)` to `(y + h, −h)` on the
draw copy only. It leaves scissor coordinates and the next draw's input intact.
Point size and line width start at 1 on each queue. Each setter changes only
its own value. Neither affects a filled `DrawTexture` blit.
The [device modes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L739-L758)
are sampled at submission, not when the guest records the command buffer.

## Coverage

The replay tests use the real recorder with synthetic memory, a resource fixture and a tracing
renderer. They exercise direct arrays, indexed draws with and without a base vertex, compute dispatch, depth/stencil
clear, barriers, combined textures, uniform and storage buffers, inline uniform updates and
nested lists. Ordering bits use `Order`. Invalidation bits conservatively use `All`.

The [guest adapter](../guest/README.md) owns the queue and sync ABI.
Each draw takes the [bound state](../recorder/README.md#draw-state) at that point on its queue.
The queue starts with rasterizer discard and depth clamp off and
[prefers the last vertex](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L231)
for flat shading. `SetProvokingVertexMode` requires first (0) or last (1). These
[three setters](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1761-L1777)
survive polygon binds. Rasterizer discard keeps vertex work and queries active.
Blend equations, enable and write mask update independently of the target image. Clear masks
are separate. The queue retains the [alpha comparison, reference and blend constant](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L671-L690)
across target changes. Rebinding color state does not reset either dynamic value.
`DrawTexture` cannot use a blit with an active alpha test.

[Queue creation](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L199-L204)
captures the device's window origin. A lower-left queue [reverses winding](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L9341-L9347)
in each prepared draw, including the initial counterclockwise state. Neither viewport updates
nor later device mode changes alter this rule. Standalone replay fixtures default to upper left.
Depth operations require a depth attachment and stencil testing requires its stencil aspect.
[Inactive operations](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L12742-L12759)
are omitted only from the prepared draw. The queue retains the full bind.

Stencil reference, compare mask and write mask persist independently for each face.
Rebinding depth/stencil changes the tests and operations, not those values. A polygon
bind controls whether the next draw uses the stored slope, units and clamp.
[NVN units](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L695-L714)
become twice that value in the raster state. Slope and clamp pass through unchanged.

The depth range changes only the viewport's two depth endpoints. Depth bounds
persist independently of depth/stencil binds. A color-only draw ignores bounds
without resetting them. With a depth target and bounds enabled, `DrawTexture`
cannot use a blit because it would bypass the stored depth test.
Replay rejects draws combining depth bounds with D24S8 before submission.
The renderer interface does not advertise native depth bounds, and its D32F
fallback needs a private stencil plane. A guest stencil plane cannot substitute.

Active vertex attributes keep their original locations, even across holes.
Each referenced stream needs a layout and buffer. A zero divisor selects per-vertex fetch.
Direct bindings retain the mapping. Virtual ones resolve at each submission. The renderer
receives the generation at issue. Direct [Vulkan draws](../../vk/renderer/draw.cpp) can use
vertex buffers and a D32Float or D24S8 attachment alongside RGBA8.

Instanced arrays and elements each issue one draw. Divisor one fetches entries
`base_instance` through `base_instance + instances - 1`, independent of vertex
indices. The Vulkan pipeline rejects larger divisors. Negative base instances
and counts fail submission. Zero instances fetch nothing.

All direct indexed calls pin exactly `count` unsigned indices at submission, aligned
to their width (one, two or four bytes). A zero count fetches nothing. The submitted
range starts at the first index, so `Direct::first` is zero. The renderer adds the
signed base to each fetched index and checks the resulting [vertex range](../../vk/renderer/README.md#vertex-streams-and-viewport).

Indirect draws pin the whole span through the last possible 16-byte array or 20-byte
indexed command and the optional four-byte count. Addresses and strides are word-aligned.
Zero stride means packed records. Padded records must not overlap. The maximum consumes
the same replay budget as that many separate draws.

The first index and count are not known at submit. `IndexRange` pins the contiguous
resident tail from the index address, stopping at a gap or change of backing. The pin
keeps that physical mapping through completion even if a virtual address is remapped.
Submitting again resolves the address again. Issue refreshes all three generations after
earlier writes. The renderer then selects just the indices each command fetches.

`DrawTexture` reads its combined handle from the current descriptor pools without
using or replacing the guest program. Replay can lower a nearest, clamp-to-edge
sample to a blit between disjoint single-level RGBA8 UNORM surfaces. This requires
upper-left coordinates, whole in-bounds corners, a nonempty source, a scissor
covering the destination, sample zero enabled and no fragment operations that would change the copy.
Rasterizer discard rules out the blit. The rectangle has no flat vertex attributes
and does not cross a clip plane, so provoking vertex and depth clamp do not.
Source axes can run backwards. A nonpositive destination size draws nothing.
Unsupported cases fail submission instead of dropping masks, clipping or filtering.
The [reference raster path](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L17167-L17181)
also handles fragment operations outside this subset.

Target clears use the current scissor and require a matching float, signed or
unsigned color type. [Explicit texture clears](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L1412-L1468)
issue the same renderer operation with a separate target and rectangle. Neither
changes the queue's bindings. [Buffer clears](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_copy.c#L827-L846)
resolve the full range at submission and stage repeated words against the upload
budget. They issue as ordered buffer copies rather than attachment clears.

`ResolveDepthBuffer` makes earlier depth writes visible. Replay checks the current
single-sample 2D D32F surface, including its padded storage, and retains its lease
until completion. An image barrier lands pending writes at that point, even if a
previous submission bound the target. [Depth decompression](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1871-L1873)
is unnecessary for these uncompressed surfaces. This is not a multisample resolve.

`SaveZCullData` and `RestoreZCullData` transfer **software depth bounds**, not depth
pixels. They require the same D32F surface, a 32-byte aligned GPU address and a
resident, non-overlapping range large enough for every software tile pair:
`8 × ceil(width / 32) × ceil(height / 32)` bytes. Replay validates the entire
caller span, pins both mappings through completion and lands earlier writes before
each transfer. An incomplete payload rejects the whole submission before execution.
The texture queries still report the [hardware region size](https://github.com/devkitPro/deko3d/blob/373bfd43d8b2d805fa2eb7d406dbb823032df958/source/maxwell/gpu_3d_zcull.cpp#L7-L26),
including the [hardware headers](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/f6913565e860631c94879f463d0f3e0a7e7da9e2/src/common/sdk/nvidia/inc/ctrl/ctrl2080/ctrl2080gr.h#L490-L517).
Accepting smaller ranges that fit the software payload is a Lichii policy, not a
claim about how a console handles them.

The queue caches the minimum and maximum D32F values of each 32×32 tile, including
partial edge tiles. A NaN makes that tile unbounded. A save writes just those float
pairs in tile row order, leaving the rest of the allocation alone. This opaque
representation is local to Lichii, not an NVIDIA encoding. A restore accepts bounds
only if they enclose the current ones. Otherwise the queue drops the cache. Changes
of surface or storage generation and full invalidation barriers also force a rebuild
from the image before reuse. Later saves reuse valid bounds without rescanning depth.
Vulkan still tests every draw against the actual attachment. Restoring older bounds
cannot undo a depth write or suppress a draw.

Replay applies recorded row and image strides in queue order, including nested lists.
Image stride is the spacing between slices. Only single-slice copies are supported.
Each copy keeps the pitch active at that point. A rejected submission leaves the
previous queue state intact. RGBA8 buffer ranges end at the last copied texel,
not at the next row start. An undersized pitch, overlapping buffer copy or
out-of-pool access rejects the submission. Both endpoints refresh by pool identity
immediately before the copy. See the [layout contract](../../draw_state/README.md). The
[Vulkan integration test](../../vk/renderer/README.md) exercises a subset of replay.
Task and mesh stages are unsupported. The CPU/OS bridge must still build checked
frames, route guest calls, supply mappings and return ABI results. See the
[recorder notes](../recorder/README.md) and [GPU contracts](../../../../docs/adr/gpu-contracts.md).

## References

Queue behavior follows ScarletNX
[nvn_replay.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_replay.c)
and [nvn_draw.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c),
Copyright 2026 the ScarletNX contributors. ScarletNX credits nxnative for the driver buffer
layout ([MIT, Copyright (c) 2026 seedds](../recorder/README.md#references)). Replay takes
descriptor locations from its caller instead of building those driver tables. Enum values come from
[nvn.h](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn.h).

```
MIT License

Copyright (c) 2020 h1k421

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
