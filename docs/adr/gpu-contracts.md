# GPU contracts

Date: 2026-12-23

## Replay owns the guest API

`Renderer` consumes graphics state, not guest commands. NVN replay resolves object layouts,
programs and descriptors before calling it. A second frontend can produce the same `DrawState`
from another command stream. Neither frontend builds host handles. In particular, an empty
color slot keeps its location, `indices` selects indexed drawing, and `Direct::first` counts
indices or vertices, not bytes.

All spans are borrowed for the duration of the call. The renderer copies any data it retains.
Replay owns queue scheduling. A wait is a dependency, not a host-thread sleep: another queue
may submit its signal later. `Submit` closes the named submission without waiting for the GPU.
The renderer retires the submission's storage only after completion. `Present` identifies the
source submission, display and crop separately from the swapchain.

The OS owns the guest mappings. `Map` associates a pool with a guest byte range. `LandWrites`
makes pending GPU writes visible in guest memory. `WillRead` prepares a CPU read of that range,
including any required writeback. `Unmap` must retire overlapping references before the OS
reuses the address. The memory tracker registers with the CPU fault dispatcher.

## Keep repeated work out of Draw

1. Map a pool once. Use one host buffer per `PoolId`; every `BufferRange` gives its byte offset
   and size. A frontend without pools assigns an ID per allocation. Never reuse a live pool ID.
2. Give each `(QueueId, SubmissionId)` a uniform arena. On the first use of a uniform range,
   copy it into the arena. Reuse the same slice for later draws with the same `BufferRange`.
   Inline byte spans are values, not addresses suitable as cache keys.
3. Version each address range independently. A write increments the `generation` of overlapping
   ranges only. `BufferRange` equality includes that generation. A write between draws needs a
   new slice even in the same submission.
4. When the guest sets a program, intern the stage combination and keep its `ProgramKey`.
   Draws reuse the key. `ShaderHash` identifies each constituent shader for debugging. Rejecting
   one shader does not invalidate every program or change its key.

These rules follow [ScarletNX's draw cost analysis](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/docs/dev/draw-cost.md).
They describe the contracts, not a measured speedup.

## Guest texture storage

`ImageView::storage` starts at layer 0, mip 0. `extent` gives that mip's dimensions in texels.
`base_layer` and `base_mip` select the first visible subresource. `layers` and `levels` count
visible layers and mips. `layer_stride` is the byte distance between layer starts. Zero means
derive it from the mip chain through the last visible level. Supply it explicitly if hidden
levels or padding change that distance.

`BlockFor(format)` gives the width and height in texels and the guest bytes per block. It
returns no value for undefined or unknown formats. Shrink the texel extent for each mip before
rounding up to whole blocks. For example, 11 × 7 texels of ASTC 10 × 6 occupy four 16-byte
blocks before padding. `Linear::row_pitch` counts bytes between block rows. Uncompressed
formats use 1 × 1 blocks. `D24UnormS8Uint` stores [stencil in the low byte](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/texture/depth.c#L5-L9).

Block-linear storage groups bytes into 64-byte × 8-row groups of bytes (GOBs). The two log2
fields in `BlockLinear` give the maximum GOB counts in height and depth. Reduce them for
[smaller mip levels](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tex.c#L176-L191).
Replay supplies two independent facts:

- `gob_order` describes the bytes in memory. `Maxwell` is the Switch 1 order. `Ampere` is
  the native Switch 2 order, with [offset bits 5 and 6 exchanged](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/texture/blocklinear.h#L36-L46).
- `load_store_hint` preserves the [guest descriptor bit](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/video_core/textures/texture.h#L202).
  A hinted Switch 2 upload can use Maxwell order, while a [GPU write to the same range](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/video_core/texture_cache/texture_cache.h#L5641-L5652)
  can leave native bytes. Neither the hint nor the console selects the order on its own.

Use the resolved order for addressing. Cache by `ImageView` value, including both facts, the
storage generation, format, extent, layout and subresource selection. Never hash struct padding.

The BC and ASTC variants follow [ScarletNX's NVN texture formats](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tic_format.inc).
ETC2 and EAC come from [Lichii's guest descriptor lookup](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/video_core/texture_cache/format_lookup_table.cpp#L197-L218),
not additional NVN enum values. The [Khronos registry](https://github.com/KhronosGroup/Vulkan-Docs/blob/v1.4.321/xml/vk.xml)
specifies the compressed block sizes. A format here describes storage, not host support or
permission to use it as a vertex attribute or writable image.

## Ordered queries

Call `Renderer::SamplesPassed(queue)` and `Renderer::TimestampNanoseconds()` on the
renderer thread. Both observe earlier work issued to the renderer, even within a
submission before `Submit`. A backend may wait for that work. A query does not retire
the submission. Unsupported queries and failed measurements return no value, never a
substitute count or a host clock reading.

`SamplesPassed` counts samples that passed fragment tests on that queue since its first
draw, starting at zero. The count is cumulative, precise and unsigned, modulo 2⁶⁴.
Reading it does not reset it. Replay implements a reset by saving the current count
and subtracting it from later readings on the same queue. A recreated queue gets a
fresh `QueueId` and starts with a zero baseline, even at a reused guest address.

`TimestampNanoseconds` reads one nondecreasing GPU clock for the renderer's lifetime.
Its origin is unspecified. The device getter and recorded reports use the same clock;
the guest API owns tick conversion and report layout.

## Translation and binding

Pass instruction bytes separately from the shader program header. Graphics headers are 20 words
on Maxwell and 32 on Ampere. Compute has no header. Maxwell code starts with a scheduling word.
`code_address` is the low 32 bits of the address of the first code byte. Refusal offsets count
bytes from that byte. Program-wide failures use offset zero. Constant readers take byte offsets,
return no value for unreadable words and must not call back into translation.

The adapter serializes ScarletNX calls because the pinned C code stores its settings and
callbacks globally. The lock covers setting, translating and restoring them, not SPIR-V
processing. Only `gpu/shader/snx` links this code. Consumers include `gpu/shader/translator.hpp`.

The resource list names each emitted descriptor set and binding. A storage image also names
its handle location and slot. Resolve the handle against the bound view and put its format in
`PipelineFacts::storage_formats[slot]`. For offline discovery, translate with formatless access
enabled, then specialize with the actual host capabilities before creating a pipeline. Cache
the specialized module by code, header, stage, ISA, translator revision, facts, caps and any
constant words read during translation. A program key alone does not identify a pipeline.

Query `Renderer::ShaderCaps(stage)` on the renderer thread. No value means the renderer
cannot import that stage. Use the returned capabilities for that stage on that renderer,
not defaults or the capabilities of another stage. Pass the trusted vertex and fragment
specializations to `Renderer::RegisterGraphics` before drawing. `Translated` contains
neither the capabilities used to produce it nor the required push size. The caller must
know the shader's push layout and supply the complete byte range, including gaps.

Registration borrows both modules and the ordered shader hashes for the call. A successful
key names that specialization and push range for the renderer's lifetime. Reuse the key
and hashes on draws, not on another registration. A refusal leaves existing registrations
unchanged and does not reserve a new key. It is not permission to draw the previous program.

The Vulkan graphics path accepts regular uniform buffers and single, float-sampled 2D
textures at distinct `(set, binding)` pairs. Both stages may use the same bank number.
Supply one element-zero `Binding` at each translated location, in any order. For uniforms,
provide at least `UniformBuffer::bytes` in a current `BufferRange` or a byte span. Resolve
each texture handle before drawing. Use its recorded constant bank and byte offset for a
bindless handle, not the order in which textures were bound. Supply the resulting
`SampledImage` with an explicit sampler description.

Registration refuses storage-backed uniforms, storage buffers and images, auxiliary
resources, split samplers, descriptor arrays, array textures, shadow, multisample and
integer sampling. The draw requires single-level, single-layer RGBA8 UNORM views.
Non-core border colors require enabled typed custom borders and available sampler slots.
Compute remains descriptor-free.

ScarletNX shares image types between bindings. The adapter rebuilds storage image and pointer
types by shape **and format** and checks the remaining formatless reads and writes separately.
This lets two images use different formats even if both store unsigned integers. A missing
format on a host without the corresponding capability is a refusal, not a skipped draw.

## Generated NVN API

The build reads [nvn.hook](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn.hook)
directly from the pinned archive. Include `gpu/nvn/api/bindings.hpp` from the generated tree.
Use `Resolve` first. Its error is the name of the call that must stop the guest; never substitute
a successful empty handler. Select `a32` or `a64`, then call the binding's `Decode` with core
registers, floating-point lanes and a checked view of the guest stack. Pointers remain guest
addresses. Native CI compares the generated reads to ScarletNX's `hookgen` output and the two
handwritten loader routes.
