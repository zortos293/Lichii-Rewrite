# Texture transfers

`ImageTransfer::Plan(view, mip, layer)` selects one mip and array layer **relative to the view**.
The guest span starts at `view.storage.offset` in the pool, not at the selected subresource.
`Offset()` and `GuestBytes()` describe the padded subresource within that span. `Upload` reads
it into a separate staging span. `Download` writes the reverse direction without changing
guest padding. Both check span sizes and overlap before writing.

Pass the original level-zero extent, even for a view that starts at a later level. For arrays,
provide `layer_stride` if the view omits levels at the end of the allocation or if the allocation
has extra alignment. Otherwise a zero stride selects the visible mip chain rounded up to the
base block size. Linear images need a byte pitch and one mip. Block-linear images use the
level's reduced block height and depth. A GOB is 64 bytes by eight rows of format blocks.

Use the resolved `BlockLinear::gob_order` for **both** directions. The Switch 2 descriptor hint
does not identify the order of the bytes. A hinted upload can contain Maxwell data, and the
same view can later refer to a native Ampere render target. Replay and memory tracking must
provide the current order and generation. This unit never infers them from a title or address.

## Vulkan staging

`HostFormat` gives the matching Vulkan format, not a support guarantee. Check the device's
format features for the intended use before creating an image. `VK_FORMAT_UNDEFINED` has no
transfer plan. No fallback or decompression runs here.

- `StagingBytes()` covers tightly packed rows, then slices. Compressed formats copy whole
  encoded blocks, including partial blocks at the right and bottom edges. Set Vulkan's
  `bufferRowLength` and `bufferImageHeight` to zero. Use the mip extent in texels.
- For combined depth and stencil, copy the two aspects separately. Depth starts at zero,
  stencil at `StencilOffset()`. D24 uses X8_D24 words in staging and a low stencil byte in
  guest memory. D32F_S8 stores the float followed by stencil and three unused guest bytes.
  Other formats have no separate stencil plane and return zero for `StencilOffset()`.
- Multisampled 2D storage uses a 2×1, 2×2 or 4×2 sample grid for 2, 4 or 8 samples.
  Staging preserves that grid. Vulkan buffer-to-image transfers require single-sample images:
  a multisample upload or readback needs a separate GPU pass.

Sparse tiles, hardware compression metadata, format reinterpretation and partial region copies
are outside this path.

## Sources and notices

The C++ implementation adapts the storage rules in ScarletNX's
[blocklinear.h](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/texture/blocklinear.h),
[nvn_tex.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tex.c)
and [depth.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/texture/depth.c).
See also [Lichii's hinted upload rules](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/video_core/texture_cache/image_info.cpp)
and the [Vulkan format definitions](https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html#formats).
The layout code is an altered implementation, not the original nxnative or deko3d source.

### nxnative

```text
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

### deko3d

```text
Copyright (C) 2018-2020 fincs

This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any
damages arising from the use of this software.

Permission is granted to anyone to use this software for any
purpose, including commercial applications, and to alter it and
redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you
   must not claim that you wrote the original software. If you use
   this software in a product, an acknowledgment in the product
   documentation would be appreciated but is not required.
2. Altered source versions must be plainly marked as such, and
   must not be misrepresented as being the original software.
3. This notice may not be removed or altered from any source
   distribution.
```
