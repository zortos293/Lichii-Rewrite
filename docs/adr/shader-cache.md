# Shader translation cache

Date: 2026-12-23

The [translation contract](gpu-contracts.md) stays independent of the backend. The ScarletNX
adapter provides a session-local `ShaderCache` in `gpu/shader/snx/cache.hpp`. Give it one
owner, or serialize access. The cache retains its sources and variants until destruction.
It does not write guest code to disk.

1. Call `Intern` when installing a program. Keep the returned `ShaderKey` for that cache.
   It covers the pinned translator revision, ISA, stage, header and code. The cache owns the
   bytes and compares them on a hash hit, so two sources cannot share a variant by accident.
2. If the bindings are unknown, use `Discover`. It clears the formats and allows formatless
   access for reflection only. Resolve each `StorageImage::handle` against the bound view
   and put its format in `PipelineFacts::storage_formats[slot]`. A binding number is not a slot.
3. Call `Specialize` with the real facts and caps. Only a successful translation enters the
   cache. The returned pointer remains valid for the cache's lifetime. Reuse the module, not
   the discovery result. A host that cannot read formatless images needs a declared read
   format even if it can write without one.
4. Keep a `SamplerKey` (set and binding) for each sampled texture. `ReadHandle` reads the
   current element with the draw's constant reader. It combines split words, including
   immediate sampler bits. A missing word returns no handle, not zero.

The key for a variant includes every field of `PipelineFacts` and `HostCaps`, the presence
of a constant reader and the words the translator asked for. An unreadable word matters:
it can end a branch table. A lookup samples each location at most once, even when it compares
several variants before translating. The reader must expose a consistent view during a call.
Sampler reads at draw time do not invalidate a translation.

## Limits

- A memory-derived texture handle is a probe, not a constant offset. The adapter refuses it.
  A draw-time evaluator would need coherent guest memory. It could not supply a single
  descriptor for handles that differ between invocations.
- The backend sometimes reports only a mnemonic. If the available fields do not isolate
  one instruction, the refusal reports an ambiguous offset and uses zero.
- For `Warp32` compute, the adapter orders shared reads after stores with a subgroup memory
  barrier. It treats incoming control flow conservatively. This is not an execution barrier
  and does not force divergent lanes to reconverge. See
  [Lichii's shared-memory ordering](https://github.com/zortos293/lichii/commit/42f94b8d7ee30f7476a86021349b7f075d9f7e95).
- The synthetic tests validate Vulkan 1.3 SPIR-V and inspect its instructions. Register
  surface handles and mixed indexed/direct attribute stores currently produce named refusals.
  Output-stage reads require task or mesh state. Equal position z and w stores do not prove
  that a rasterizer will round every fragment to the far plane.
