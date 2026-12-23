# Switch 1 A64 NVN calls

`Guest` owns one address space's recorder, mapped resources, [textures](../texture/README.md),
replay, queues, syncs, events, samplers, descriptor pools and one live window.
The [session](../../../session/core/gpu/README.md) serializes access on the renderer owner thread.
The [test host](machine.test.hpp) uses the real CPU and OS arena. Its two backends
are a [trace](../../../../tests/nvn/guest.test.cpp) and
[Vulkan on lavapipe](../../../../tests/nvn/clear.test.cpp).

## Install and dispatch

1. Reserve a private, page-aligned guest code region. Construct `Guest` with its base,
   the driver's API 55 minor version (8 for the public fixture), `Memory`, `Renderer`
   and `Mappings`. Copy `Guest::Code()` there, round up the mapping to whole pages,
   protect it RX and include it in the CPU code images. Reject a zero `Bootstrap()`.
2. Before compilation, redirect the exported `nvnBootstrapLoader` to `Bootstrap()`,
   preserving LR. Use a branch within range or a veneer. Do not intercept ordinary
   driver functions. The loader takes a guest name in X0. Its `nvnDeviceGetProcAddress`
   result takes a device or null in X0 and a name in X1. Each resolved address points
   to a guest `svc; ret` pair, never a host pointer. Names need a NUL within 128 bytes.
   Resolving a declaration does **not** mean calling it is supported.
3. While this mapping is registered, pass the **advanced** PC and SVC number to
   `Trap`. On no match, run the normal SVC path. Revoke the registration before
   replacing or removing the mapping. Do not reserve this immediate globally.
4. Copy X0–X7 and bit-cast the low 32 bits of V0–V7 independently into `Frame<u64>`.
   No supported A64 route spills. For a future spilled signature use a checked
   `Pins::Stack(sp, bytes)` span. Implement `Memory::Mapping::Pin` with the current
   call's `Pins::Access` (`Read` or `ReadWrite`); return exactly the requested span
   or empty on failure. Keep those pins through `Invoke`, `Pump` and `Complete`,
   not through a parked wait.
   Quiesce CPU users and disarm CPU tracking before any host access. Notify the
   renderer of reads and writes before accessing tracked memory.
5. After a successful `Invoke` or `ResumeRecording`, check `TakeCallback` before
   returning anything to the application. See [memory callbacks](#memory-callbacks).
   On error stop the call; never write a synthetic result. If `Invoke` returns an
   empty optional, copy `frame.core[0]` to X0 and `frame.fp[0]` to S0, preserving
   the other 96 bits of V0. Resume at the thunk's `ret`. The generated signature
   selects the result register. Void calls preserve both. A32 execution is unsupported.

## Memory callbacks

The last `svc; ret` pair is a private `CallbackReturn`, not a procedure address.
On a refill request the session saves the caller's registers, releases call pins
and resumes the same A64 thread at the callback. X0–X3 hold the command buffer,
[event](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/include/nvn/nvn.h#L778-L779),
minimum bytes and guest data. LR points to the private pair. The guest can call
`AddCommandMemory` or `AddControlMemory` through the usual thunks.

At the return SVC, restore the saved caller for that thread and stack pointer.
Pass its original function and frame to `ResumeRecording` with fresh pins.
Check again for another request. A completed `EndRecording` supplies its handle
in X0. A missing or undersized refill stops the call. Recursive callbacks on the
same thread are unsupported.

With the pinned public NRO, the optional Vulkan test runs the unmodified
[Grow routine](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvncmd.c#L632-L651)
at offset `0xf0da0` on a synthetic kit, procedure table and 8×6 triangle scene.
It checks the arguments, replacement window and readback, not the full case.

## Device lifetime

`DeviceInitialize` accepts one live API 55 device with zero flags. A builder can
round-trip other flags, but initializing a debug or deferred-finalize device
reports `Unsupported`. `DeviceGetInteger` answers the API version, descriptor sizes,
pool limits, reserved counts, command and control alignments and minimum sizes, shader
code padding and [ZCull save/restore alignment](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn.h#L316)
([32 bytes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L90)).
Other items report `Unsupported` without writing the output.

On this release path, `DeviceApplyDeferredFinalizes` has no deferred objects to
free. `DeviceSetIntermediateShaderCache` addresses an offline compiler, not the
renderer or its caches. Both validate the live device and preserve X0. Neither
submits work, waits for it, releases a mapping nor changes a recording.
`DeviceFinalizeCommandHandle` retires the handle immediately. Already submitted
snapshots and their leases live until completion.

Close queues and finalize syncs, command buffers, buffers, textures, samplers and pools before
`DeviceFinalize`. A closed recording can outlive its command buffer. Successful
device teardown discards remaining recordings without reusing their handles.

Origin and depth queries start at lower left and near = −w. The two mode setters
change device state, not the renderer's viewport or clip transform. Fast-clear
registrations accept depth, stencil and matching RGBA8, RGBA8I and RGBA8UI
color hints. They do not clear or compress an image.

References: [ScarletNX device behavior and constants](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L74-L216),
Amberlith's [release calls](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/api55_command.c#L730-L747)
and [device questions](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvncmd.c#L2240-L2302).

## Release debug calls

The API 55 release driver has no external debugger. The global enable switch
does nothing, and a live device always reports detached. The callback and
database-walk calls neither retain nor invoke guest pointers. The six checkpoint
setters return true without recording checkpoints or call stacks. Debug domains
count from zero per `Guest`, across device recreation.

Each `SetDebugLabel` checks its live object, then ignores the label pointer.
It changes neither guest storage nor renderer state. Buffer, texture and sampler
debug IDs are zero.

During recording, API 55 markers and groups name work for a debugger. The
release driver ignores their text and domains. Both dynamic and static
checkpoints return true. None of these calls adds a record, consumes command
or control memory, or changes draw state. See ScarletNX's
[markers and groups](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1987-L2031)
and [checkpoints](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1925-L1936).

See [ScarletNX's release answers](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L146-L209)
and [Amberlith's debug layer](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/api55_debug.c#L6-L89).
The `[debug]` tests use synthetic A64 calls. With the pinned NRO, `[.amberlith]`
also runs [DebugCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L2650-L2772)
from the successful `ReportStart` branch to `ReportCase` on the `BringUp` fixture.

## Fixed-function and vertex state

The [A64 state calls](state.cpp) operate on guest bytes, not device handles. A byte copy
is an independent state. The [packed layout](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_obj.h#L428-L488)
uses four bytes for a channel mask, color state, polygon state or vertex attribute,
eight for a blend state, depth/stencil state or vertex stream, and 24 for multisampling.
The last 16 bytes of a multisample state hold X and Y in the low and high nibbles,
respectively, in sixteenths of a pixel. The grid uses the larger of the two sample counts.

Getters validate every output range before writing any result. Channel booleans take
one byte, enums four and the A64 vertex attribute offset eight. The `[state]` tests
use synthetic A64 calls to check [defaults and updates](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L2597-L3057)
against packed words as well as getter results. The [recorder](../recorder/README.md#draw-state)
copies the active fields on a bind, not on a setter. The `[bind-state]` tests use synthetic
A64 calls and inspect draws at a tracing renderer.

With the [pinned public NRO](../../../../tests/amberlith/README.md), the optional guest test
runs [Amberlith's fixed-state block, depth helper and vertex layouts](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/drawpath_nvn.c#L420-L546)
at offsets `0x160d0`, `0x15b60` and `0x15c00`. It supplies the procedure table and exits
the block at the first texture-pool call. The surrounding command buffer, vertex buffers,
program, target and draws are fixtures. This does not run or judge the complete scene.

## Samplers

The 48-byte builder carries 44 bytes of state and the generation of the one
live device. `SetDefaults` preserves the device. Copying a builder copies its
binding, but closing the device invalidates it even if the next device uses
the same address. Set the device again before initializing a sampler.

`SamplerInitialize` snapshots the state. Equal states produce identical
48-byte objects. Queries and comparisons require live objects at their original
addresses. Border colors round-trip as four raw words through all three APIs.
Bias, anisotropy and builder LOD snap return in S0. Debug IDs are zero on
the release device. Texture sampling remains unsupported.

References: ScarletNX [object sizes](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_obj.h#L176-L190)
and [sampler state](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L1512-L1701),
and Amberlith's [builder and object cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1343-L1499).

## API 55 programs

`ProgramInitialize` creates a 0x78-byte record on the live device. Its address and
serial identify the program. Finalize every program before `DeviceFinalize`.
`ProgramSetShaders` reads 16 bytes per stage. [`ProgramSetShadersExt`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L2179-L2192)
reads 24, including eight trailing bytes that do not affect the stage. Both
replace the stage set and serial only after all checks and the guest record
write succeed. A failed replacement preserves the previous set.

`ProgramSetSampleShading` accepts only [mode zero](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L2204-L2229):
the shader determines sample frequency. Forced modes are unsupported.
`ProgramGetSubtileSize` returns zero for a live program, regardless of any
command buffer override.

Each A64 entry pairs a GPU address with a guest control pointer. The adapter checks
the control words, stage, offsets, and Maxwell header against the full range of a
live shader-code pool. It snapshots the 20-word header, instructions, and bank 1
constants while it holds the range pin. The copy keeps the original pool ID,
offset, size, and generation without keeping the mapping alive. The guest accepts
single-entry vertex, evaluation and fragment stages. A vertex stage can declare one
[capture layout](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L2061-L2090)
for stream and buffer zero. The snapshot preserves the order of the position
and generic component groups. Their combined width must equal the byte stride.

`ProgramSetSubroutineLinkage` requires one map per declaring stage and no other
maps. A program without declarations returns false, including for a zero count.
The adapter checks the table, call arrays, and targets before replacing any map.
It stores the maps but does not execute subroutine choices. A stage with subroutines
cannot produce a translation request.

[`CommandBufferSetProgramSubroutines`](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1937-L1950)
checks the live program, stage, signed index range and choice pointer. A present
stage without subroutine declarations has no map to receive the choices.
The recorder neither reads the array nor charges bytes for that selection.

For [evaluation controls](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L2030-L2053)
before format 16, the guest translates all four fields at offsets `0x738`–`0x744`.
It accepts filled triangles and quads with equal, fractional odd or fractional even
spacing. The [source winding](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L1273-L1291)
is reversed for Vulkan. Point mode, isolines, partial declarations, evaluation
feedback and guest control shaders are unsupported.

`CommandBufferBindProgram` selects any combination of vertex (bit 0),
fragment (bit 1) and evaluation (bit 4).
For each selected stage it checks the live shader pool and compares the header,
code and constants with the saved bytes. Generation alone is not conclusive:
the session invalidates a larger range when returning to the CPU. A replacement
pool at the same address is not the original pool.

The renderer owner queries capabilities for each stage. `ProgramStage::Request`
borrows the snapshot only during translation. The supported pipeline has no
integer inputs, integer targets, user clip mask or early fragment tests. The code
address comes from that stage. Translation supplies an immutable shader ID only
after each resource maps to a supported binding. On a hash match the guest
compares the complete SPIR-V and binding layout, including the source slots.

Each base vertex or evaluation module also owns the checked stage snapshot and host
capabilities. The guest compares those inputs before sharing that module.
At each draw, a nonidentity viewport swizzle selects a variant of the base
module, not of the previous draw. A miss translates the saved bytes and
lowers the resulting bindings before replay asks for their layout. No guest
shader memory is read after recording to select a variant.

The translator reports one set per stage. Evaluation uses NVN stage 4 and
descriptor set 3. Uniform banks 3 through 17 map to
[guest slots 0 through 14](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L1190-L1200).
Bank 2 supplies the driver table. Single 2D sampled images use handles at byte
`32 + 8 * slot` in that bank. A shader can combine the low words of two distinct
slots. The NVN layout retains both slots and gives the renderer one combined
image and sampler binding. Fragment shaders can request the native resolution
scale uniform. Arrays, shadow or multisample reads, immediate sampler operands,
storage and other auxiliary resources fail the bind. A short uniform or
invalid bound handle fails the submission at the draw that needs it.

The recorder saves IDs, not pointers into the program. Replacement, finalization
or closing a separate shader pool cannot change an earlier bind. A null program
or absent selected stage clears that slot. Submission registers complete programs
used by draws once per renderer. The guest and renderer share a lifetime. Use
the high bit of the program key for these graphics programs, not external or compute
registrations. See [replay](../replay/README.md) for push data and viewport rules.

Sources: ScarletNX's [program layout](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_obj.h#L194-L223),
[stage and linkage checks](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L1851-L2357),
[Maxwell header fields](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/shipped.c#L160-L174),
and Amberlith's [control section](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/api55_control.h#L15-L34).

## Descriptor pools

Initialize a texture or sampler pool in a CPU- and GPU-accessible memory pool.
The byte offset must fit in 32 bits and align to 32 bytes. The count includes
reserved entries and cannot exceed 1,048,576 textures or 4,096 samplers. A
sampler pool with room for both built-ins starts with linear clamp-to-edge
samplers at IDs 0 and 1, with anisotropies 1 and 2. Other slots keep their bytes.

Registration writes one 32-byte Maxwell descriptor at `offset + 32 * id`.
`RegisterSampler` uses the initialized snapshot. `RegisterSamplerBuilder` checks
the builder's device generation and encodes its current state. Both preserve
all four raw border words alongside the three sRGB bytes. LOD snap remains
builder and sampler state, not a field in the reference TSC. For texture
and image registrations see [texture descriptors](../texture/README.md#texture-descriptors).

The descriptor pool has its own lifetime. After the backing pool closes, only
finalization is valid, even if another pool takes the same address. Finalization
leaves the descriptors in memory.

### Handles and selection

`DeviceGetTextureHandle` packs the texture ID in bits 0–19 and the sampler ID in
bits 20–31. Creation checks the device and both field widths, not a queue's current
pools. Separate texture and texel-fetch handles set bit 32. Separate sampler handles
contain the upper field alone. An image handle is its texture-pool ID.
These are the [pinned API encodings](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L284-L310).

`SetTexturePool` and `SetSamplerPool` record the object's address and serial.
`BindTexture` keeps the whole handle in the queue's stage and slot. At submission,
each draw resolves it against the pools selected at that draw. A pool switch or
registration change can redirect a later draw without changing an earlier submission.
The resolver checks the backing ID and compares all 32 guest bytes with the last
registration at that offset. It does not decode arbitrary writes. The batch pins both
descriptor ranges and image storage until completion.

An absent texture binding leaves its [driver word](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L1849-L1854)
at zero. Only translated graphics draws can resolve it to `NullSampledImage`.
Both pools must be live. Texture descriptor zero must have no registration
and all 32 bytes must read as zero. Sampler zero must still be the current
pool's reserved sampler, with its registered bytes intact. The draw snapshots
that sampler by value for the [zero texture](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/texture.c#L4523-L4585).
An explicit bind, even of handle zero, always takes the ordinary resolver.

The sampled binding carries a sampler ID and a copy of its filters, address modes,
LOD limits, bias and float border color. Unsupported views, compare sampling,
anisotropy above one, reduction filters and LOD snap cannot resolve as plain samples.
The synthetic A64 tests use a tracing renderer and a supplied pipeline layout. They
do not prove Vulkan sampling. The optional `amberlith.nro` test runs the compiled
[registration and handle calls](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/drawpath_nvn.c#L394-L403)
with a supplied stack, objects and function table, not the complete scene.

The [synthetic A64 tests](../../../../tests/nvn/guest.test.cpp) compare all eight words
against outputs of the pinned ScarletNX [TSC encoder](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tic.c#L247-L284).
This is an altered C++ implementation of its [pool behavior](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L742-L917).
See the [deko3d notice](../../vk/image/README.md#sources-and-notices),
Amberlith's [storage checks](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/api55_draw.c#L596-L640)
and [descriptor pool case](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1501-L1578).

## Queue status and memory

`QueueGetError` checks the live queue address and ID. On this replay path no
guest GPU channel can fault, so it returns `GPU_NO_ERROR` and never accesses
the optional error info. This is not a completion test. `QueueFinish` still
waits for the tail. Mapping, presentation and renderer failures stop dispatch;
none is a guest MMU fault or a successful queue result.

`QueueBuilderSetDefaults` keeps the device and restores priority 100. Each
command, control, compute and flush size getter writes a 32-bit value and
returns whether the caller set it. An unset field writes zero and returns
false. An explicit zero returns true. `GetMemorySize` reports the caller's
allocation, while `GetQueueMemorySize` calculates the Switch 1 requirement
using the release device's defaults, overrides and flags.

Queue creation supports default settings only. The builder can describe a
priority, primary queue or caller allocation without creating such a queue.
Replay uses host storage, not the queue's guest command, control or compute
blocks. All three usage totals are therefore zero before and after reset.
Command buffer recording has its own byte counts.

References: ScarletNX [builder and sizing rules](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_queue.c#L89-L222)
and [queue usage and errors](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_queue.c#L832-L860).

## Map resources

On Switch 1, `MemoryPoolMap` returns the guest storage address, not the GPU
address. A buffer adds its offset to each base separately. Neither map returns
a pointer for `CPU_NO_ACCESS`. A flush takes a writable view of the exact slice
so the session invalidates its upload generation. An invalidate takes a read view
so the session lands pending renderer writes. Neither operation submits a list.

Setting a native handle clears the builder's storage and setting storage clears
the handle. Native-backed initialization is unsupported. Buffer builder defaults
preserve the device, unlike pool builder defaults. A live buffer pins its slice.
After pool finalization the buffer can still be finalized, but it cannot address
a new pool at the old guest location. Submitted copies hold their own leases.

Session supplies three `Mappings` operations. Keep the backend alive longer than `Guest`.

| Operation | Session responsibility |
| --- | --- |
| `MapPool(pool)` | Allocate a fresh nonzero GPU address. For a virtual pool, reserve a 64 KiB-aligned range without a lease. Otherwise pin the whole private RW storage and map `pool.id` and `pool.description.storage` once. Release the mapping only when its last lease dies. |
| `ReserveUpload(size)` | Reserve an exclusive, writable, mapped staging slice outside guest-controlled storage. Check `WillWrite` before returning its exact byte span, pool, offset and lease. Do not recycle it until that lease expires. The adapter copies the snapshot into it. |
| `Resolve(pool, offset, size)` | Return the renderer's current checked range and generation, or no value on failure. Replay refreshes it at execution. `Written` is a notice only; do not invalidate the same range again. |

`Storage().Buffer(gpu_address, size)` checks the pool bounds and returns a lease. For
a full depth clear, construct a D32Float `ImageView` with that range and pass both
the view and lease in `Inputs.depth`. Submit inputs are snapshots; do not infer a
target or program from a title. Use a new program key per specialization.

`MemoryPoolMapVirtual` maps 64 KiB pages of a physical pool into a virtual
pool with no CPU backing. A null physical pool removes the requested pages.
Requests apply [in order](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L534-L575):
a bad range returns false without rolling back earlier valid requests. Only
buffer storage class zero is supported. A buffer access must resolve to one
contiguous physical range. Holes, discontiguous spans and direct GPU access
to a physical pool fail. No shadow allocation or second renderer mapping is needed.

Submission resolves the current alias and pins the physical range through
writeback. Remapping or closing either pool affects subsequent submissions,
not pending work. `Storage().Shader(address, size)` returns the live pool
description and pinned range with its current generation for direct,
GPU-accessible shader-code pools only. Release the pin after copying the code.

`QueueSubmitCommands` snapshots recordings. `QueueFlush` pumps ready work; it
does not signal completion. `QueueFenceSync` fences the queue's current tail,
including an empty submission for a new queue. `QueueWaitSync` inserts a GPU
dependency.

`CommandBufferFenceSync` records an all-GPU-commands fence with zero flags.
`CommandBufferWaitSync` records a dependency. Neither changes the sync at record
time. Submission checks the original sync identity and resolves each wait in list
order, including earlier fences in nested lists. A sync can be fenced after the
wait is recorded but must have a producer or an available window slot by the
time the wait is submitted. A CPU wait on an unfenced sync returns `FAILED` (3).
After submission, finalizing or reusing a sync cannot redirect captured waits.

There is no OpenGL context. Following the [API 55.8 no-OpenGL case](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1160-L1190),
import returns false and writes status 4 if requested. Export returns 4. Neither
creates a sync or writes a handle.

`QueueFinish` and a nonzero `SyncWait` can return a `Wait`. Park that
CPU thread, releasing its core. A missing timeout means a queue marker; a sync timeout
is in nanoseconds, infinite above `INT64_MAX`. Drive replay as follows:

1. Check `Guest::Pump()` and stop on error or renderer failure. A failed generation
   refresh stops replay before issuing the affected command, signal or submission.
   The adapter latches this failure; never retry an interrupted batch.
2. Outside `Pump`, consume actual renderer completions (including writeback).
   Call `Guest::Complete` once per successful result and check its return. Never
   complete failed work. Pump again after retiring work to release dependent queues.
3. On completion or timeout, call `Resume` with the saved wait, original frame
   and deadline status. Only copy X0 and resume if it returns true. Do not spin on
   blocked queues. Drain or stop the device before destroying outstanding leases.

## Events

An event refers to one aligned 32-bit word in a CPU- and GPU-accessible pool.
Initialization preserves its value. The builder stores the pool identity and a signed
offset. `GetStorage` returns the pool and writes the A64 offset to guest memory.
Finalizing or reusing the pool invalidates the builder's storage, not a submitted
operation's lease. `EventGetValue` reads the mapped word. A CPU signal writes or adds
modulo 2³² to that same word. Access goes through the mapping on each operation.

The recorder checks the event serial again at submission. Bottom signals with zero
flags write or add only when the owner retires the batch after renderer writeback.
Top, vertex-pipe and flagged signals are unsupported. Equal and wrapping greater-or-equal
waits test the word when the queue reaches them. A blocked queue yields to other queues.
Pump again after a CPU signal or renderer completion. An event cannot make a sync
behind its wait visible before the gated work completes.

## Windows

Pass a `WindowSystem` only when presentation is available. Its resolver reads the
native object through checked guest memory and returns the signed ID of a live
opening. The adapter never interprets it as a host handle. Initialization fixes the
opening and pins each distinct, non-overlapping RGBA8 texture. Builder setters copy
up to four texture addresses, not the guest array pointer. Initialize at interval one.
The live window accepts intervals one and two and positive, in-bounds SDR crops.
Until a crop is set the getter returns four zeros and presentation uses the whole image.

`WindowAcquireTexture` and `QueueAcquireTexture` rotate through the active slots.
Changing the active count limits future acquisitions to the first N slots, not
presentations of slots already acquired. Zero or excess counts select all slots.
Only free slots are returned, so a supplied sync is already satisfied. An invalid
output address consumes no slot. `QueuePresentTexture` accepts an acquired slot and
snapshots the crop and interval, then returns a `Wait` for an ordered submission.
On completion the adapter refreshes
the image generation and calls `WindowSystem::Present`. Only success releases that
slot. Stop on failure. Finalization can release a stale opening, but not an in-flight
presentation. Never reuse a resolved ID across VI close and reopen.

The Vulkan backend uses strict FIFO. For interval two it submits the same cropped
source twice and waits for both blit fences. VI receives one notification only if
both presents succeed. The fences establish source reuse, not scanout timing.

## Reproduce the guest boundary

The normal `tests/nvn/guest` test uses a synthetic A64 `blr` caller. To also run
compiled call sites from the [pinned public NRO](../../../../tests/amberlith/README.md):

```sh
cmake --preset linux -DLICHII_AMBERLITH_NRO=/absolute/path/to/amberlith-1.32.0-21c75b5.nro
cmake --build --preset linux --target test-tests-nvn-guest test-nvn-clear
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
ctest --preset linux -R '^tests/nvn/' --output-on-failure
```

The optional cases check the NRO hash at configure time and redirect its bootstrap export.
[NvnLoadProcs](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/nvnlayer/source/layer.c#L270-L318)
performs one bootstrap and 526 device lookups. The harness supplies a device, queue
and open recording containing a barrier. The NRO's
[Finish](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/drawpath_nvn.c#L187-L199)
ends recording, submits the guest stack's handle array and waits for the queue.
This is not a boot, the full NVN suite or a rendered frame.

The device test enters the compiled
[initialization and version checks](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L3803-L3841)
after report setup and stops at each `ReportCase`. It supplies a scratch stack
and procedure table base. For `DeviceAskedRecorded`, it sets the two scene modes
through guest calls, supplies the table and device pointers on that stack and
reads the flags, modes and five Boolean results before `KitBegin`. It does not
run the scene or judge its draw.

The [suite](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L4059-L4070)
runs scene, command and layer-own cases before the looked-up path. Those direct
calls use deko3d and bypass this adapter. The looked-up path sets device defaults
and flags, initializes the device, queries major/minor, sets the queue device
**before** defaults, initializes it and builds two pools. The second test enters the compiled
[BringUp](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L194-L251)
block after loading the procedure table and initializing the device. It supplies a stack and
table base, replaces `aligned_alloc` with a guest bump allocator in X26 and branches back to
the test caller after `AddControlMemory`. The target is a pinned 64×64 RGBA8 image in pool three.
The harness enters the compiled
[ClearAndRead](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L298-L347)
separately. It checks all twelve calls, including the barrier and queue finish. The trace
uses simulated addresses and completion, so the guest's readback preset stays intact.
`tests/nvn/clear` uses simulated GPU addresses but actual Vulkan fences and G6 writes.
It checks every pixel returned by the guest against Amberlith's
[red and mid-red cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L3861-L3867).

The Vulkan test enters Amberlith's [list event cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L2434-L2541)
after `ReportStart` at `0xe49e4` and `0xe6fb0`. It supplies the add selector and
simulates expiration of the first 50 ms wait **only after** verifying no completion
or successful resume. The guest signals 9, waits on its fence and judges all 256
cyan pixels. The session fixture tests a real scheduler deadline separately.

The same test enters the compiled
[BringCopies and CopyCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L449-L598)
blocks after report setup at image offsets `0xefbec` and `0xe8c04`. The harness
supplies the stack and live registers, including the case selector in W22, and
returns at `ReportCase`. The guest stages the pattern, records the work, waits
and compares 20,480 bytes per case, including row padding and the unused tail.
The six cases cover round trip, image blit, buffer copy, Y-mirrored readback,
X-mirrored blit and 288-byte readback pitch. The harness checks the guest's
exact-success report arguments after each Vulkan completion.

The trace test enters [QueueBuilderCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1240-L1286)
and [QueueRestCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L2381-L2417)
after report setup at `0xe5e30` and `0xe2a70`. It supplies the stack and suite
register and checks the guest's exact-success arguments at `ReportCase`.

The trace test also enters [TextureBuilderCase and TextureViewCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L615-L739)
at `0xe63b8` and `0xe8098`. The Vulkan test continues with [BringLevels and LevelsCase](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L741-L905)
at `0xef95c` and `0xea508`. The guest copies different pictures to the 64×64, 32×32 and
16×16 levels and checks all 24,576 readback bytes, including the 3,072-byte tail.

The Vulkan test enters the compiled [pool cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L924-L1017)
at `0xe94a8` and `0xea228`, [native handle builder case](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1195-L1222)
at `0xe2788` and [buffer cases](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L1584-L1713)
at `0xe98a8` and `0xeb9b8`. The harness supplies live registers and the stack after
report setup. The guest compares both 4 KiB pages after the first copy and the
entire pool, including bytes outside both 2 KiB slices, after the second.

The default Linux `tests/nvn/readback` needs no NRO. It uses synthetic A64 calls to
check scissored clears, target switches, strided uploads and mirrored subrectangles
on lavapipe. A separate array test clears the second layer's middle mip, blits it to
the first layer and checks the physical bytes of both layers, including untouched mips.

The optional trace also runs the compiled
[Acquire](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L3328-L3343)
routine at image offset `0xe4320` twice. It uses `BringUp`'s queue and first target,
a supplied second texture and a simulated native opening. It checks return indices
0 and 1, not rendering or a full window case.

The isolated program tests use unmodified code from the pinned NRO, simulated
GPU addresses, and a supplied stack and lookup table. The
[linkage case](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c#L2780-L2812)
starts after `ReportStart` at `0xef71c`. The fixture leaves `ReportCaseFrom`
unmapped and checks the arguments at the instruction abort at `0x44940`.
The [first scene](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvnscene.c#L78-L81)
uses the vertex and fragment modules at `0x3525c0` and `0x3522c0`. The test runs
`NvnLayerShaderControl` at `0x19d750`, copies both code sections into the pool,
and enters [ProgramOf](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/drawpath_nvn.c#L290-L329)
at `0x17530`. After closing and overwriting the pool, it translates the saved
stages and checks the Vulkan 1.3 SPIR-V and resource layouts. This is not a scene
verdict or a full-suite run.

## Sources

The adapter follows ScarletNX's
[lookup](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_loader.c),
[objects](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c)
and [queue/sync behavior](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_queue.c).
See the [nxnative MIT notice](../recorder/README.md#references) and
[NVN enum MIT notice](../replay/README.md#references). Amberlith is
[GPL-3.0-or-later](https://github.com/scarletnx/amberlith/tree/21c75b5ff574a4b7c596721ba36cef27c5da12e2),
Copyright 2026 Amberlith contributors.
