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
