# NVN recording

`Recorder` owns one guest address space's command buffers, pool identities and closed recordings.
Serialize access, including snapshots. `Memory` accepts a contiguous fixture span or a
`Memory::Mapping` that checks permissions and pins ranges through each call. See the
[guest adapter](../guest/README.md) for the OS handoff. The recorder accepts CPU-backed
storage only. It does not allocate GPU addresses or map pages.

## Dispatch

`Invoke` takes a name and `Frame<u32>` or `Frame<u64>`. The CPU/OS caller must supply the core
registers, single-precision argument lanes and a checked byte span starting at the guest stack
pointer. The generated binding checks the length before a stack read. Pointers remain guest
addresses. A successful result holds the return bits, including the full 64-bit handle on A32.
For a resolved A64 function use `InvokeA64`: it writes scalar return bits to `frame.core[0]`
according to the generated signature and preserves that register for void calls and errors.

Stop dispatch on **any error**. `Resolve` names and counts an unknown call. A known binding outside
the routes in `dispatch.cpp` calls `Unimplemented` and returns `Unsupported`. Neither path reads a
guest argument, mutates a command buffer or supplies a successful return.

The fixture's `Refill` adds memory synchronously. `GuestRefill` instead suspends the
recording at the first charge that needs memory. It keeps only the remaining decoded
commands and control entries, including the unrecorded suffix of a list copy.
The [A64 adapter](../guest/README.md#memory-callbacks) takes the request, runs the
application's callback and resumes those entries in order. The interrupted entry
must fit before recording continues. The request covers the interrupted entry
and, for control memory, the reserved link. It asks for at least 512 command
bytes or 256 control bytes, not an extra reservation.

See [ScarletNX's memory requests](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L877-L896)
and [Amberlith's callback](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvncmd.c#L630-L714).

## Memory and ownership

The guest's counters track driver bytes, not the size of C++ objects. Each add replaces one window
and resets its counters. A pending command range costs 32 bytes of control memory to open a block
or 24 to extend it. Both check for 32 bytes plus 16 reserved for a link. A call charges one entry
per handle. A copy charges the copied commands without charging their compute entries again.
`EndRecording` charges four command bytes if a list with guest records counted none and four bytes fit.
Those four bytes do not own the recording. Reusing the control entries retires it.

`ResolveDepthBuffer` is a host visibility marker. The [pinned recorder](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1905-L1908)
and its [test](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/tests/nvn_names.c#L615-L621)
record nothing for this call. We keep its position for replay without charging command or
control bytes. A resolve-only list costs the same as an empty list, including the normal
begin and end control entries. This is reference accounting, not a console measurement.

`SaveZCullData` and `RestoreZCullData` keep their position, 64-bit GPU address and
guest-sized byte count in host records. The A32 binding reads the aligned register
pair and the stacked size. Like [ScarletNX](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1970-L1981)
we charge no guest bytes, but [replay](../replay/README.md) performs the transfers
against the depth attachment active at submission.

Aligned draws, dispatches and inline updates use guest command bytes. Records that do not fit
their charge, and the rest of that recording, use owned storage. Control memory is counted, not
written. Handles are opaque IDs, not guest or host pointers. A handle survives buffer finalization
but not explicit handle release, pool retirement over its ranges or a write into a charged range.
Adding a window alone does not overwrite a recording.

The immediate backend has no tiled cache or hardware ZCull. Its
[cache actions and optimization hints](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1830-L1904)
require an open command buffer but charge no command or control bytes. A tile
flush is not a guest barrier. [Stencil cull criteria](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1961-L1969)
do not set stencil tests. Even with color reduction enabled, the renderer
blends normally instead of skipping work at an alpha threshold.

Supported tile axes are independent [powers of two from 16 through 16384](https://github.com/devkitPro/deko3d/blob/373bfd43d8b2d805fa2eb7d406dbb823032df958/source/maxwell/gpu_3d_state.cpp#L292-L303).
The recorder accepts byte-sized subtile overrides, with zero allowed only when disabled.
The [Maxwell register fields](https://github.com/NVIDIA/open-gpu-doc/blob/9fdf5c4062007929d9f4e6cbad9c9771fe61b880/classes/3d/clb197.h)
hold byte-sized stencil references, masks and thresholds for six color classes.

The guest supplies `ImageResolver` to look up a texture and its optional
[view](../texture/README.md#texture-views) **during** the call, while guest pages are pinned.
`SetRenderTargets` reads an array of color view pointers and a direct depth view pointer.
Copies take direct view pointers.
Target and copy records retain the selected surface and mapping lease, not pointers to the
objects, arrays or rectangles. Finalizing an image pool retires recordings that reference its
ID, even if their command bytes live in another pool. It also invalidates open recordings
that captured that pool. Submissions already made keep their own leases through completion.
Slot zero takes one RGBA8 UNORM, UINT or SINT target, optionally paired with a matching D32Float or D24S8
target. Both must be single-sample 2D surfaces with disjoint storage. Rebinding color
alone detaches depth. Float target clears require a full channel mask. Integer target
clears and explicit texture clears take a nonempty four-bit mask. The recorder
copies all four components with their original type. A texture clear also retains
its own in-bounds rectangle and surface. It does not bind that surface for later draws.

A color-only RGBA8 UNORM target can also have four samples. Replay checks the
multisample enable and count at the clear, so either state can be rebound first.
Draws still require a single sample. The [four downsample calls](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1578-L1602)
record a 200-byte image copy with both leases. Tiled and untiled calls have
the same result. They require null or default views, a four-sample source and
a disjoint single-sample destination with the same RGBA8 format and extent.
Ordinary texture copies still reject multisampled endpoints.

The [reference clear records](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1603-L1674)
charge 48 bytes for a float target, 32 for an integer target or buffer fill and
128 for a texture including its snapshot. A buffer fill requires a word-aligned
address and a positive multiple of four bytes.

The color-only bind costs 96 command bytes. The paired bind follows the
[reference fallback](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1402-L1422):
8 bytes of header, 240 for `NvnPSetRT` and two 40-byte snapshots. This is not a
hardware measurement.

`DiscardColor(0)` and `DiscardDepthStencil` each cost [four bytes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1952-L1960).
Replay requires the selected attachment to be bound at that point. A discard
[allows preservation](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L650-L669).
It neither clears nor detaches the image. The guest must write the discarded
region before relying on its contents.

`SetScissors` and `SetViewports` support one rectangle starting at slot zero.
They copy four integers or four floats at record time. The scissor costs 12 bytes.
The numbered viewport costs 40 bytes by the [reference fallback](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1675-L1704):
8 for the header, 8 for the range and 24 for one viewport. The scalar setter
still costs 36 bytes. Both forms update the same [queue state](../replay/README.md).

Copies snapshot both rectangles and the referenced RGBA8 images. Buffer addresses
resolve at submission. Image-to-buffer copies also support integer RGBA8 readback.
Each row or image stride setter updates its own getter on that command buffer and
records a state change for replay. Zero means packed. The adapter rejects
negative strides and values above the signed 32-bit getter limit.

[`DrawTexture`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2418-L2428)
charges 48 bytes: the eight-byte header, a combined texture and sampler handle,
and two rectangles of four floats. Recording copies the destination pixel corners
and source texel corners. [Replay](../replay/README.md#coverage) resolves the handle.

Charges follow the reference's aligned records, not hardware measurements:
24 bytes for either stride setter, 32 for buffer copies, 120 for transfers between
a buffer and an image, and 200 for two images. Each image snapshot costs 40 bytes.

Each recorded sync fence or wait costs 16 command bytes. The resolver checks the
sync at recording and submission. The list stores only its guest address and serial,
not a pointer or the fence value from recording time.

With a `ProgramResolver`, `CommandBufferBindProgram` snapshots the selected
shader IDs and charges 128 command bytes. Without a resolver the call is
unsupported. A failed lookup or translation does not append a command.

`Snapshot(handle)` copies one closed list. Before returning from submission, replay must snapshot
each `Call::target` as well, stop on invalid handles, and retain the copies until completion.
`CopyCommands` copies records, including inline data, but preserves nested calls as calls. No
queue, renderer, CPU callback bridge or direct guest driver command decoder runs here.

## Draw state

[`SetPatchSize`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1982-L1986)
records 1–32 control points in four command bytes. Both ABIs copy two floats
for `SetInnerTessellationLevels` and four for `SetOuterTessellationLevels`.
These [level setters](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1915-L1924)
charge 12 and 20 command bytes respectively.

`SetPointSize` and `SetLineWidth` each record one positive, finite float from
the first floating-point argument register on both ABIs. Each consumes
[12 command bytes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1764-L1803).
The renderer checks device limits when a draw uses the size.

`SetDepthRange` and `SetDepthRanges(0, 1, …)` record two floats by value. Either
endpoint can be larger, but both must be in [0, 1]. Other slots and counts fail
recording. `SetDepthBounds` takes an ordered interval when enabled.
[Command costs](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1705-L1798)
are 28 bytes for either range setter and 16 or 4 bytes to enable or disable bounds.

`SetConservativeRasterEnable` and `SetConservativeRasterDilate` each cost 24
command bytes. Dilation rounds up to the next quarter pixel, with a maximum
of three quarters. Negative values and NaN give zero. `SetSubpixelPrecisionBias`
costs 128 bytes. Either axis outside 0–8 rejects the whole command before
recording. See the [reference encoding](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1852-L1893).
Replay snapshots all three values for each draw. A polygon bind or an enable
change leaves the other settings intact. The blit path cannot apply conservative
coverage or precision bias and rejects either.

`DrawElements` and `DrawElementsBaseVertex` take a 64-bit index address on both ABIs.
The [reference charges](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2371-L2380)
are 24 and 48 command bytes respectively, even with a base of zero. The plain record
and its header do not fit in 24 bytes, so the recorder keeps that record in owned storage.

`DrawArraysInstanced` and `DrawElementsInstanced` record a base instance followed by
an instance count. They charge [32 and 44 command bytes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2295-L2377)
respectively. Both fit inline. The indexed form keeps the signed base vertex separate.

Indirect draws record GPU addresses, not the command or count words. The
[single and counted forms](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2316-L2363)
charge 48 bytes for arrays and 56 for elements. A nonpositive maximum records nothing.
The stride is a signed pointer-sized argument on each ABI. Enabling primitive restart
charges 12 bytes, disabling it four.

`CommandBufferBind*State` reads the whole [guest object](../guest/README.md#fixed-function-and-vertex-state)
or array before charging the command buffer. The recording owns the decoded values. Editing a
state, reusing its stack address or changing an immediate array cannot change the list.
The six scalar binds cost 40 bytes for blend, 12 for color, 20 for channel masks, 40 for
multisample, 20 for polygon and 8 for depth/stencil. Switch 1 attribute and stream binds
cost 68 and `64 + 4n` bytes. Vertex buffer binds cost 24 for the single call or `16 + 16n`
for the range call. These are [reference charges](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2062-L2167), not hardware measurements.

`BindColorState` records the blend enable and one of eight alpha comparisons (1–8).
[`SetBlendColor`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1758-L1760)
copies four floats in RGBA order and costs 20 bytes.
[`SetAlphaRef`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1847-L1849)
records one float and costs 8 bytes.

Only target zero is active. The recorder rejects other blend targets, advanced blending,
logic operations other than copy,
sample counts other than zero, one or four, separate raster sample counts, coverage modulation, coverage-to-color,
coverage truncation, active alpha-to-coverage dithering and programmable sample locations or grids.
Unused sample positions and disabled advanced-blend parameters have no effect. Unsupported
enumerants fail the bind instead of selecting a default.

The [stencil setters](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1743-L1783)
record the low byte of each value. The face bits select front (1), back (2) or both (3),
at four bytes per face. `SetSampleMask` charges 16 bytes and `SetPolygonOffsetClamp`
charges 24. A polygon bind selects the offset enable bit for its mode: point (1),
line (2) or fill (4).

Arrays replace up to 32 attributes and 16 streams. Format zero leaves a location disabled.
[Supported formats](state.cpp) are R8 and RG8 UNORM, R32 and RGBA32 float/uint/sint, RG32 and
RGB32 float, RGBA8 UNORM/SNORM/uint/sint and RGBA16 float/uint/sint. See the
[format table](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tic_format.inc)
and [enum credits](../replay/README.md#references). Buffer binds replace only the named slots.

## Uniform and texture arrays

`BindUniformBuffers` copies pairs of 64-bit GPU addresses and byte sizes. `BindTextures`
copies 64-bit combined handles. Both arrays start at a guest **CPU** address. The deferred
variants keep that address through `EndRecording`, `CallCommands` and `CopyCommands`.
[Replay](../replay/README.md#supply-resources) reads those arrays anew on each submission.
The device advertises [14 uniform and 32 texture slots per stage](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L80-L85).

The [reference recorder](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L2122-L2244)
charges 32 bytes per immediate uniform range, 32 for a nonempty deferred range list,
and `32 + 8n` for either texture array. Compute adds 24 control bytes per range or
16 per handle. A zero count changes no slots and reads no pointer.

[Amberlith's plural path](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/drawpath_nvn.c#L430-L453)
also sets an inactive coverage table and reserves a 4 KiB scratch page. A table costs 24
bytes, or 4 to disable it. Replay keeps the [16 quantized entries](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L1760-L1768);
active modulation still fails at the multisample bind. Scratch selection records the checked
pool ID, 4 KiB-aligned offset and byte size. It does not implement shader accesses to that
storage. Virtual scratch pools are unsupported.

## References

Accounting and object footprints follow ScarletNX
[nvn_cmd.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c),
[nvn_obj.h](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_obj.h)
and [the control memory notes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/docs/layers/gpu/nvn.md#control-memory-counted-as-the-driver-writes-it).
The C++ record layout and lifetime index are local to this implementation. The reference credits
[nxnative](https://github.com/seedds/nxnative) under the following license.

```
MIT License

Copyright (c) 2026 seedds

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
