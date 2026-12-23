# Image copy layout

`CopyCall::buffer_row_stride` counts bytes between row starts on the buffer side
of an image transfer. Zero means tightly packed. A nonzero stride must cover
at least one row. For a 2D region with `n` rows, the buffer range covers
`(n - 1) * stride + row_bytes` after resolving zero. Padding is not pixel data.
Uploads skip it and readbacks leave it unchanged. Image-to-image and
buffer-to-buffer copies use zero.

`mirror_x` reverses source texels within each row. `mirror_y` reverses the order
of source rows. Coordinates are relative to the copied region, not the entire
image. On upload the source is the buffer's pixel grid. On readback and
image-to-image copies it is the source image rectangle. Neither flag changes
the destination origin or the order of bytes inside a texel.

Buffer-to-buffer copies have no pixel grid and use neither flag. A renderer
must reject layouts it cannot perform rather than treating them as packed
or unmirrored.

# Sampled images

`SampledImage::sampler` identifies the sampler. `description` holds its settings
by value at binding time. An empty optional means the settings are unavailable.
A draw that needs them must fail if they are missing or unsupported. Never
substitute a default sampler or a different border color.

`NullSampledImage` explicitly binds a 1×1 RGBA8 UNORM 2D image with one
transparent black texel and no guest storage. It carries the sampler settings
by value, so sampling outside the image can still return a border color.
A missing binding, invalid view or unresolved sampler never implies this value.
See ScarletNX's [sampled view and sampler selection](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/render.c#L8863-L8877)
and [zero image](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/vk/texture.c#L4523-L4585)
(Copyright 2026 the ScarletNX contributors, GPL-3.0-or-later).

An explicit `SamplerDescription{}` selects nearest minification and magnification,
no mip filtering, repeat on all three axes, LOD limits of 0 and 1000, and zero
bias. `border_color` holds four floating-point components in RGBA order. It
defaults to transparent black and applies to axes that use `ClampToBorder`.

# Conservative rasterization

`Raster::dilation` adds zero to three quarter pixels to the conservative
footprint. It has no effect while `conservative` is false. `subpixel_bias`
adds zero to eight bits of grid precision independently on X and Y. It does
not translate vertices. Changing the enable bit resets neither value.
Reject unsupported precision even when conservative coverage is off.
See [NV_conservative_raster](https://registry.khronos.org/OpenGL/extensions/NV/NV_conservative_raster.txt)
and the [command encoding](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_cmd.c#L1852-L1893).

# Alpha test

`DrawState::alpha_test` compares the fragment's first color output alpha
against `alpha_reference` before blending. A failed comparison discards
the fragment. The default `Always` ignores the reference, which starts at
zero. A renderer that cannot perform an active test must reject the draw.
Changing the reference does not change the comparison or blend state.

# Flat shading

`Raster::provoking_vertex` selects which vertex supplies flat fragment inputs.
The neutral default is `First`. `Last` requires last-vertex support. A renderer
that cannot honor it must reject the draw. `PreferLast` selects the last vertex
where available and permits the first otherwise. This keeps the
[NVN default](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_draw.c#L231)
distinct from an explicit request on a host without last-vertex support.

# Vertex transform feedback

`shader::HostCaps::max_feedback_stride` is the effective byte limit for one
vertex on stream zero. Zero means unavailable. `PipelineFacts::feedback`
selects a shader variant. `FeedbackLayout::stride` counts bytes per vertex.
`slots` lists output words in capture order: position components are 28–31,
and generic attribute `n` starts at `32 + 4*n` (last component 159).
This follows the [Maxwell output word numbering](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/shader/shader.h#L127-L135).

`DrawState::feedback` requests capture for this draw only. Its absence leaves
the shader usable for ordinary draws, including draws during a pause.
`FeedbackTarget::output` covers the whole destination. `counter` covers one
32-bit byte offset relative to its start. Capture reads this cursor and
updates it with the actual number of bytes in the buffer after the draw.
Replay retains both pins until completion. The renderer must reject a
requested capture it cannot perform.

# Viewport swizzle

`shader::PipelineFacts::viewport_swizzle` selects the signed source of each
clip-space position component, in X, Y, Z, W order. All four selectors read
the original position. They can repeat. The default is `+X, +Y, +Z, +W`.
The last stage before rasterization applies this mapping before clipping.
It is independent of the enabled clip distances in `clip_mask`. Translators
that cannot apply a requested mapping must refuse it.

# Tessellation

`PipelineFacts::tessellation` specifies the evaluation shader's domain,
spacing and output. Points work in every domain. Lines require isolines.
Clockwise and counterclockwise winding describe triangles generated from
triangles or quads. No other stage takes these facts.

`PipelineFacts::last_pre_raster` defaults to true. A vertex shader followed
by tessellation sets it to false. Only the last pre-raster stage applies the
depth conversion, clip distances and viewport swizzle.

`Renderer::RegisterPatches` takes the vertex, evaluation and fragment modules
in that order, matching `Program::shaders`. The renderer supplies a pass-through
control stage or refuses registration. `DrawState::patch_control_points` is
the number of input vertices per patch (1–32). Zero means unset, not a
default patch size. Non-patch draws ignore this field.
