# Vulkan pipeline cache

Keep one `Pipelines` per `Device`. `Pipelines::Open(device)` creates an empty cache. The
optional second argument is a **trusted** previous `Snapshot()` from the same driver.
`Open` ignores a short or incompatible Vulkan header. It cannot validate the driver's
private payload. Do not pass guest bytes, downloaded data or a partially written file.

## Record a draw

1. The composition layer owns shader translation. On program changes, intern the guest
   stages in the shader cache. Resolve storage formats before specialization. Pass
   `device.Caps().ShaderCaps(stage)` to `Specialize` and to `Import` for that same stage.
   Stop on a refusal and report its instruction, offset and reason. Do not import a
   discovery module, guess a replacement shader or reuse the previous draw's pipeline.
2. Call `Import(stage, caps, specialized->Module())` for each new specialization. Keep the
   returned `const PipelineShader*` with that specialization. The cache owns the SPIR-V
   and the Vulkan module. A new specialization can share a module only if the stage,
   exact words and descriptor layout agree. The cache and its enabled capabilities
   belong to one logical device. Program IDs and guest addresses alone never select a pipeline.
3. Call `Graphics(*vertex, *fragment, state, call.topology)` or `Compute(*compute, bindings)`.
   `bindings.push_constants` spans the **whole** range required by the program, starting at
   zero. Its length, not its contents, selects the layout. Check the result before recording.
   A worker can call the same method to prewarm a known variant. The draw waits for an
   in-progress build and receives its result, including an error. A later call may retry a
   failure. No branch returns a successful null pipeline.
4. On the single graphics queue owner, bind `Pipeline::handle` with `vkCmdBindPipeline`.
   Allocate descriptor sets from `sets` in set-number order, including empty layouts at
   gaps. Populate them from the specialized resource lists and current bindings. Use
   `layout` for sets and push constants, with `Pipeline::stages` for the push range.
   Bind the current vertex and index buffers.
5. For graphics, begin dynamic rendering with compatible attachments, including null
   slots. Unless rasterization is discarded, set one viewport, scissor and the blend
   constants. Record the draw even for discard. For
   compute, record the dispatch outside rendering. The renderer owns commands, barriers,
   resource lifetime, submission and completion. Pipeline creation never touches a queue.
6. Join prewarm workers, retire GPU work, release the cache, then release the device.
   All returned handles, pointers and spans are borrowed until cache destruction.

Static discard keeps the program layout but omits the fragment stage. The graphics key
includes discard, depth clamp and the effective provoking vertex. Each draw starts its own
command buffer and rendering instance, so first and last never share a pass, even if
`provokingVertexModePerPipeline` is false. Last uses `VK_EXT_provoking_vertex`. During
capture it also requires [preserved vertex order](https://docs.vulkan.org/spec/latest/chapters/vertexpostproc.html#vertexpostproc-transform-feedback),
including the separate triangle fan property for fans.

The cache builds whole pipelines. G1 does not enable graphics pipeline libraries.
`Policy().Applies("vkCreateGraphicsPipelines")` serializes compilation on affected
drivers. The push-window exclusion limits graphics push ranges to 128 bytes there.
The layout follows the translator's [descriptor kinds](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/pipeline.c#L704-L715)
and [storage image dimensions](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/sm86_translate.c#L3743-L3745).

The graphics path accepts points, lines, line strips, triangles, triangle strips and fans with
vertex and fragment stages. Patch lists also require an evaluation module. Pass it
as the last argument to `Graphics`. The cache keys it and the control-point count,
not the level values. On a miss, the pipeline checks the interstage locations and
component limits before generating a [pass-through control stage](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/tess_passthrough.c).
Each invocation copies its position and the float4 varyings read by evaluation.
Invocation zero copies two inner levels from push bytes 56–63 and four outer levels
from bytes 64–79. Guest control shaders, evaluation `PointMode`, patch restart,
feedback, per-patch user varyings and other per-vertex built-ins are not supported
on this path.

The graphics path rejects other topologies, multiviewport, conservative
rasterization, dual-source blending, non-unit instance divisors and nonstandard restart.
Byte indices require [device support](../device/README.md#choosing-a-device).
It checks enabled features, descriptor limits, vertex and attachment
formats and storage image format features. The image owner must also check actual usage
combinations, dimensions, sampled views and filtering. Import expects trusted translator
output, not arbitrary SPIR-V. There is no eviction, filesystem store or guest API here.

For point lists, the [translated vertex shader](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/spirv_translate.c#L3404-L3409)
writes `PointSize`. The fixed size comes from push byte 48, not the pipeline key.
Line lists, strips and wireframe polygons use a static line width in the key.
Non-unit sizes require the corresponding device feature and must fit the reported
range. Non-unit point sizes for polygons and point-list restart are unsupported.

## Check reuse

Build the Linux preset and run:

```sh
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
ctest --preset linux -R pipeline -V
```

The Linux test uses Xvfb, lavapipe and the optional `vulkan-validationlayers` package for
the command above. It delays the first real graphics creation at the Vulkan dispatch
table until the draw joins that build. Four synthetic GLSL draws write four different
stripes; all 128 pixels are read back. Two workgroup sizes specialize the same synthetic
Maxwell compute program. The test creates the compute pipelines but does not dispatch them.

Run 1 repeats run 0 on the same device. It must issue **zero** new shader-module or
pipeline creation calls. The test then destroys the device and repeats on a fresh one
seeded with the Vulkan blob. Vulkan handles cannot survive that transition. Count
`driver_cache_hits` only for valid application-cache feedback. Neither the number of
creation calls nor the blob size measures compiler invocations or Mesa's own disk cache.
