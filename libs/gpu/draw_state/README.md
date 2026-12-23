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
