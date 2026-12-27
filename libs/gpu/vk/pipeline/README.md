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

The graphics path rejects other topologies, multiviewport, dual-source blending,
non-unit instance divisors and nonstandard restart.
Byte indices require [device support](../device/README.md#choosing-a-device).
It checks enabled features, descriptor limits, vertex and attachment
formats and storage image format features. The image owner must also check actual usage
combinations, dimensions, sampled views and filtering. Import expects trusted translator
output, not arbitrary SPIR-V. There is no eviction, filesystem store or guest API here.

The alpha comparison selects a graphics pipeline unless rasterization is
discarded. `Always` leaves the fragment
module at its default. Other comparisons require the translator's [alpha test](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/emit_io.c#L27-L52).
The pipeline checks the unsigned specialization constant (ID 0, default 7),
the reference load from push member 0, component 2, and the comparison and
discard instructions before specializing the fragment stage. The renderer
pushes [the reference at byte 24](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L12588)
after binding the draw's push block. Neither that value nor the RGBA blend
constant selects a different pipeline.

For point lists, the [translated vertex shader](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/spirv_translate.c#L3404-L3409)
writes `PointSize`. The fixed size comes from push byte 48, not the pipeline key.
Line lists, strips and wireframe polygons use a static line width in the key.
Non-unit sizes require the corresponding device feature and must fit the reported
range. Non-unit point sizes for polygons and point-list restart are unsupported.

## Conservative coverage on Vulkan

For direct, filled triangle lists the renderer can insert a private geometry
stage between the translated vertex and fragment stages. CPU, integrated and
discrete devices need exactly eight subpixel bits, geometry shaders, 64-bit
integers and vertex pipeline stores and atomics. Integrated and discrete GPUs
also need standard sample locations and precise occlusion queries. The single
sample then lies at the center of each pixel, inside the integer-edged strip,
and the query counts overlapping primitives separately. Virtual and other
device types remain unsupported.

This is a **simulated grid**, not a measurement of console rounding. The
renderer neither requests native conservative rasterization nor depends on
the driver's maximum extra overestimation. Driver bans still apply.

The viewport must cover a single-sample RGBA8 target from the origin with
negative height. Both dimensions must be powers of two no larger than 64.
No culling, blending, depth/stencil, feedback or other active shader stages.
Each transformed triangle must be inside the clip volume with unit W, constant
Z and nonzero area after snapping. The shader rounds the signed offset from
the viewport center to the nearest even grid value before adding the center.
Grid scales, dimensions, dilation and the flat vertex select the pipeline.

For each row, the geometry stage intersects the pixel boxes with the triangle
using both box axes and all three edge normals. A box radius of half a pixel
plus dilation includes exact edge and corner contact. Four invocations each
emit at most 16 one-row strips (64 vertices, 768 components). Each primitive
keeps its own spans. The original fragment shader runs on every hit, including
overlaps. Location 0 must be constant smooth float4 and location 1 flat float4.
The interface check rejects unknown instructions, interpolation and side effects.
An implicit texture sample is allowed only in a block entered solely when a
known uniform word is zero. The renderer checks the uploaded word on every
draw and refuses active sampling.

The interface permits the translator's 32-bit `DenormFlushToZero` execution
mode. Shader import checks float controls and the enabled Vulkan 1.3
`shaderDemoteToHelperInvocation` feature before creating modules. Helper
queries and subgroup operations remain unsupported for spans even when
ordinary draws can use them.

On a 32-lane device an implicit sample can cause the Maxwell translator to
emit a subgroup dispatch loop even if the guest never reads another lane.
The [ScarletNX adapter](../../shader/snx/fragment-flow.patch) uses the
translator's structured branches for acyclic fragment flow when derivatives
alone require reconvergence. Guest lane operations, barriers, helper-dependent
work, loops and unstructured control flow retain their original handling.
The patch participates in the shader cache revision.

The geometry stage writes errors to a private storage buffer at set 2, binding 0.
The renderer flushes the zeroed word before submission and records a
geometry-write to host-read barrier. After the fence it invalidates the mapping
and checks the word before publishing the draw's readback or precise sample
query. An unsupported primitive fails the whole draw.

CTest pins `tests/renderer/conservative` to lavapipe. To check the same
pixels, sample counts and refusal paths on a physical GPU, build the Linux
test and run it directly with only that device's ICD. Check the selected
device in the Vulkan log.

```sh
cmake --build --preset linux --target test-tests-renderer-conservative
VK_DRIVER_FILES="$icd" build/linux/tests/renderer/test-tests-renderer-conservative
```

`conservative.spv` contains only the host shader in `conservative.geom`.
Unlike the Linux test shaders, production builds embed it and need no GLSL
compiler. To verify the checked-in module offline with glslang 15.1.0:

```sh
cd libs/gpu/vk/pipeline
glslangValidator -V --target-env vulkan1.3 -g0 conservative.geom -o /tmp/conservative.spv
spirv-val --target-env vulkan1.3 /tmp/conservative.spv
cmp conservative.spv /tmp/conservative.spv
```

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
