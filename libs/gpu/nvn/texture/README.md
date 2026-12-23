# Switch 1 texture setup

`Guest::Invoke` decodes A64 calls. Set the builder's device before or after defaults. Defaults
preserve the device and reset the target to 2D, all dimensions and mip count to one, and the
sample count to zero. Set format and dimensions before querying size and alignment.
`SetStorage` saves the live pool's identity and a signed byte offset. It does not allocate or
pin anything. Reusing a pool's guest address does not rebind an old builder.

`TextureInitialize` checks the device, pool identity, offset, alignment and full storage range.
Bad offsets, insufficient space and misalignment return false. An inaccessible object, stale
pool or failed mapping stops dispatch. A successful initialization snapshots the description,
GPU address and exact mapped range. Two textures can share storage.

## Using a texture

Call `Guest::Image(texture_address)` with the same per-call guest memory pins as `Invoke`.
It checks the live serial and returns a `Pinned<ImageView>` for the whole allocation. Keep
the owner with the view through submission and retirement. The generation is the one at
initialization; G5 refreshes it before execution. Other consumers must resolve the current
generation before use. Finalizing a pool removes its address lookup but leaves held mappings
alive. Finalizing a texture removes its serial and releases its lease, not the copies already held.
The view describes storage, not sampling swizzles or a sampler handle.

## Texture views

`TextureViewSetDefaults` resets the 16-byte value in guest memory. Each setter enables one
override. Getters write 32-bit outputs and return whether the override is present. Setting a
field to zero differs from not setting it. Copies of a view are independent. Comparison checks
which fields are set and their values, not padding or guest addresses.

Level and layer counts of zero select the remaining range. Both `GetViewOffset` queries
return the selected level's byte offset plus the first layer times the parent layer stride,
relative to the texture, not the pool. They check the whole requested range. With no view
the offset is zero. For a two-layer, three-level 64×64 RGBA8 array the offsets within a layer
are 0, 16,384 and 20,480 bytes. The next layer starts at 24,576, not 21,504.

The recorder uses `Textures::Surface` to snapshot the first mip of a single selected layer.
It rebases the extent and exact mapped byte range for the renderer and retains the original
pool lease. A null view starts at level zero. A 2D view can select one 2D array layer.
The current color paths require an effective RGBA8 UNORM format. They do not sample
through the view's swizzle, select stencil, or render multiple layers or volume slices.

## Storage limits

`DescribeTexture` selects NVN shape, tile shifts and page kind. Both this unit and Vulkan image
transfers use `gpu/image` for mip extents, format blocks, padding, offsets within a layer and
inferred array stride. For a 64×64 RGBA8 target the three-level chain occupies
16,384 + 4,096 + 1,024 = 21,504 bytes at 512-byte alignment. A 16×16 D32F allocation uses a
64 KiB page even though the level occupies only 1,024 bytes.

Supported storage is single-sample RGBA8, BGRA8 and D32F, block-linear 1D, 2D, 2D array or
3D, or pitched 2D. Display is a storage flag, not presentation. Builder queries can round-trip
other state, including a GL name and packaged data pointer. Initialization refuses GL imports,
packaged data uploads, compression metadata, stencil mode and sparse or multisampled images.
No `NvRmSurface` or CPU texel copy path is implemented here.

## Texture descriptors

`RegisterTexture` and `RegisterImage` write Maxwell TICs for the formats and
targets above. Pitched textures need one level and a pitch that fits in 16 bits
in units of 32 bytes. Block-linear descriptors keep the parent extent, tile
shifts and last mip. Image registration sets the load/store bit for that layout.
The descriptor stores a 48-bit GPU address, not the CPU mapping.

A view selects the mip interval and advances the base by the first layer's
stride. It may select one array layer as 2D, swap RGBA8 and BGRA8, and override
the texture's channel swizzle. API 55 depth channels default to `(R, 0, 0, 1)`.
Other target conversions, depth/color reinterpretation and stencil views fail
before writing the slot. The texture and its original backing pool must both
be live. None of these choices change the renderer's `ImageView`.

## Evidence and sources

- The synthetic pool tests compare all eight words to the pinned ScarletNX
  [TIC encoder](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tic.c#L157-L245)
  and [format table](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tic_format.inc).
  The 16×16 array fixture views layer 2, mips 1–2 as 2D BGRA8 with swizzle
  `(G, B, 1, 0)` at a simulated GPU address.

- [A64 tests](../../../../tests/nvn/guest.test.cpp) use synthetic calls and an optional
  [compiled Amberlith fixture](../guest/README.md#reproduce-the-guest-boundary).
  [Amberlith 21c75b5](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_nvn.c)
  supplies the call order and shapes. Copyright 2026 Amberlith contributors.
- [Storage tests](storage.test.cpp) use values measured with ScarletNX
  [nvn_tex.c](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_tex.c).
  The C++ behavior adapts its layout and page rules, [object handling](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c)
  and [NVN values](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn.h).
  This is an altered implementation, not the original nxnative or deko3d source. See the
  [nxnative and deko3d notices](../../vk/image/README.md#sources-and-notices) and the
  [NVN enum MIT notice](../replay/README.md#references).
- View layout and behavior follow ScarletNX's [16-byte view](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_obj.h#L161-L174),
  [overrides](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_object.c#L1413-L1511)
  and [copy plane selection](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/gpu/nvn/nvn_copy.c#L75-L108).
