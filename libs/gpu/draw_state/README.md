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
