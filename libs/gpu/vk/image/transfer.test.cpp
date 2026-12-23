#include "gpu/vk/image/transfer.hpp"
#include "gpu/vk/image/format.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <vector>

namespace lichii::gpu::vk {
namespace {

using Byte = std::byte;

struct Case {
    Format format;
    u32 bytes;
    u32 width{1}, height{1};
    u32 vk{};
};

// VkFormat numbers from Khronos vk.xml, Vulkan 1.3.275.
constexpr Case kCases[]{
    {Format::R8Unorm, 1, 1, 1, 9},
    {Format::Rg8Unorm, 2, 1, 1, 16},
    {Format::Rgba8Unorm, 4, 1, 1, 37},
    {Format::Rgba8Srgb, 4, 1, 1, 43},
    {Format::Bgra8Unorm, 4, 1, 1, 44},
    {Format::Bgra8Srgb, 4, 1, 1, 50},
    {Format::R32Uint, 4, 1, 1, 98},
    {Format::R32Sint, 4, 1, 1, 99},
    {Format::R32Float, 4, 1, 1, 100},
    {Format::Rg32Float, 8, 1, 1, 103},
    {Format::Rgb32Float, 12, 1, 1, 106},
    {Format::Rgba16Float, 8, 1, 1, 97},
    {Format::Rgba32Float, 16, 1, 1, 109},
    {Format::Rgba8Snorm, 4, 1, 1, 38},
    {Format::Rgba8Uint, 4, 1, 1, 41},
    {Format::Rgba16Uint, 8, 1, 1, 95},
    {Format::Rgba32Uint, 16, 1, 1, 107},
    {Format::Rgba8Sint, 4, 1, 1, 42},
    {Format::Rgba16Sint, 8, 1, 1, 96},
    {Format::Rgba32Sint, 16, 1, 1, 108},
    {Format::D16Unorm, 2, 1, 1, 124},
    {Format::D24UnormS8Uint, 4, 1, 1, 129},
    {Format::D32Float, 4, 1, 1, 126},
    {Format::D32FloatS8Uint, 8, 1, 1, 130},
    {Format::Bc1RgbUnorm, 8, 4, 4, 131},
    {Format::Bc1RgbSrgb, 8, 4, 4, 132},
    {Format::Bc1RgbaUnorm, 8, 4, 4, 133},
    {Format::Bc1RgbaSrgb, 8, 4, 4, 134},
    {Format::Bc2Unorm, 16, 4, 4, 135},
    {Format::Bc2Srgb, 16, 4, 4, 136},
    {Format::Bc3Unorm, 16, 4, 4, 137},
    {Format::Bc3Srgb, 16, 4, 4, 138},
    {Format::Bc4Unorm, 8, 4, 4, 139},
    {Format::Bc4Snorm, 8, 4, 4, 140},
    {Format::Bc5Unorm, 16, 4, 4, 141},
    {Format::Bc5Snorm, 16, 4, 4, 142},
    {Format::Bc6hUfloat, 16, 4, 4, 143},
    {Format::Bc6hSfloat, 16, 4, 4, 144},
    {Format::Bc7Unorm, 16, 4, 4, 145},
    {Format::Bc7Srgb, 16, 4, 4, 146},
    {Format::Astc4x4Unorm, 16, 4, 4, 157},
    {Format::Astc4x4Srgb, 16, 4, 4, 158},
    {Format::Astc5x4Unorm, 16, 5, 4, 159},
    {Format::Astc5x4Srgb, 16, 5, 4, 160},
    {Format::Astc5x5Unorm, 16, 5, 5, 161},
    {Format::Astc5x5Srgb, 16, 5, 5, 162},
    {Format::Astc6x5Unorm, 16, 6, 5, 163},
    {Format::Astc6x5Srgb, 16, 6, 5, 164},
    {Format::Astc6x6Unorm, 16, 6, 6, 165},
    {Format::Astc6x6Srgb, 16, 6, 6, 166},
    {Format::Astc8x5Unorm, 16, 8, 5, 167},
    {Format::Astc8x5Srgb, 16, 8, 5, 168},
    {Format::Astc8x6Unorm, 16, 8, 6, 169},
    {Format::Astc8x6Srgb, 16, 8, 6, 170},
    {Format::Astc8x8Unorm, 16, 8, 8, 171},
    {Format::Astc8x8Srgb, 16, 8, 8, 172},
    {Format::Astc10x5Unorm, 16, 10, 5, 173},
    {Format::Astc10x5Srgb, 16, 10, 5, 174},
    {Format::Astc10x6Unorm, 16, 10, 6, 175},
    {Format::Astc10x6Srgb, 16, 10, 6, 176},
    {Format::Astc10x8Unorm, 16, 10, 8, 177},
    {Format::Astc10x8Srgb, 16, 10, 8, 178},
    {Format::Astc10x10Unorm, 16, 10, 10, 179},
    {Format::Astc10x10Srgb, 16, 10, 10, 180},
    {Format::Astc12x10Unorm, 16, 12, 10, 181},
    {Format::Astc12x10Srgb, 16, 12, 10, 182},
    {Format::Astc12x12Unorm, 16, 12, 12, 183},
    {Format::Astc12x12Srgb, 16, 12, 12, 184},
    {Format::Etc2RgbUnorm, 8, 4, 4, 147},
    {Format::Etc2RgbSrgb, 8, 4, 4, 148},
    {Format::Etc2RgbA1Unorm, 8, 4, 4, 149},
    {Format::Etc2RgbA1Srgb, 8, 4, 4, 150},
    {Format::Etc2RgbaUnorm, 16, 4, 4, 151},
    {Format::Etc2RgbaSrgb, 16, 4, 4, 152},
    {Format::EacR11Unorm, 8, 4, 4, 153},
    {Format::EacR11Snorm, 8, 4, 4, 154},
    {Format::EacRg11Unorm, 16, 4, 4, 155},
    {Format::EacRg11Snorm, 16, 4, 4, 156},
};

constexpr u32 kMaxwell[8][4]{
    {0, 2, 16, 18},  {1, 3, 17, 19},  {4, 6, 20, 22},   {5, 7, 21, 23},
    {8, 10, 24, 26}, {9, 11, 25, 27}, {12, 14, 28, 30}, {13, 15, 29, 31},
};
constexpr u32 kNative[8][4]{
    {0, 4, 16, 20},  {1, 5, 17, 21},  {2, 6, 18, 22},   {3, 7, 19, 23},
    {8, 12, 24, 28}, {9, 13, 25, 29}, {10, 14, 26, 30}, {11, 15, 27, 31},
};

struct Reference {
    std::vector<Byte> guest;
    std::vector<Byte> staging;
};

Reference Fixture(Case example, u32 columns, u32 rows, u32 depth, u32 pitch, u32 bh, u32 bd, bool native) {
    const auto format = example.format;
    const auto bytes = example.bytes;
    const bool d24 = format == Format::D24UnormS8Uint;
    const bool d32s8 = format == Format::D32FloatS8Uint;
    const u32 count = columns * rows * depth;
    Reference ref;
    ref.staging.resize(count * (d24 || d32s8 ? 5 : bytes));
    const auto put = [&](u32 address, u32 x, u32 y, u32 z) {
        if (x >= columns * bytes || y >= rows || z >= depth) {
            return;
        }
        const u32 i = (z * rows + y) * columns * bytes + x;
        const u32 texel = i / bytes, channel = i % bytes;
        if (d32s8 && channel >= 5) {
            return;
        }
        const auto value = static_cast<Byte>((i * 53 + i / 13 + 73) % 251);
        ref.guest.at(address) = value;
        if (d24) {
            ref.staging.at(channel == 0 ? count * 4 + texel : texel * 4 + channel - 1) = value;
        } else if (d32s8) {
            ref.staging.at(channel == 4 ? count * 4 + texel : texel * 4 + channel) = value;
        } else {
            ref.staging.at(i) = value;
        }
    };
    if (pitch) {
        ref.guest.resize(depth * rows * pitch, Byte{0xff});
        for (u32 row = 0; row < rows * depth; ++row) {
            for (u32 x = 0; x < pitch; ++x) {
                put(row * pitch + x, x, row % rows, row / rows);
            }
        }
        return ref;
    }
    const auto& sectors = native ? kNative : kMaxwell;
    for (u32 z = 0; z < depth; z += bd) {
        for (u32 y = 0; y < rows; y += bh * 8) {
            for (u32 x = 0; x < columns * bytes; x += 64) {
                for (u32 slice = z; slice < z + bd; ++slice) {
                    for (u32 gy = y; gy < y + bh * 8; gy += 8) {
                        const auto start = static_cast<u32>(ref.guest.size());
                        ref.guest.resize(start + 512, Byte{0xff});
                        for (u32 row = 0; row < 8; ++row) {
                            for (u32 col = 0; col < 64; ++col) {
                                put(start + sectors[row][col / 16] * 16 + col % 16, x + col, gy + row, slice);
                            }
                        }
                    }
                }
            }
        }
    }
    return ref;
}

void CheckBytes(std::span<const Byte> actual, std::span<const Byte> expected) {
    const auto first_difference = std::ranges::mismatch(actual, expected).in1 - actual.begin();
    REQUIRE(first_difference == std::ssize(expected));
    REQUIRE(first_difference == std::ssize(actual));
}

void Check(const ImageView& view, const Reference& ref, u32 mip = 0, u32 layer = 0) {
    const auto transfer = ImageTransfer::Plan(view, mip, layer);
    REQUIRE(transfer.has_value());
    REQUIRE(transfer->StagingBytes() == ref.staging.size());
    std::vector<Byte> host(ref.staging.size(), Byte{0xa5});
    REQUIRE(transfer->Upload(ref.guest, host).has_value());
    CheckBytes(host, ref.staging);
    std::vector<Byte> guest(ref.guest.size(), Byte{0xff});
    REQUIRE(transfer->Download(ref.staging, guest).has_value());
    CheckBytes(guest, ref.guest);
    std::ranges::fill(host, Byte{0x55});
    REQUIRE(transfer->Upload(guest, host).has_value());
    CheckBytes(host, ref.staging);
}

TEST_CASE("Image transfers match independent pitch and block walks in both directions") {
    for (const auto example : kCases) {
        CAPTURE(example.format);
        CHECK(static_cast<u32>(HostFormat(example.format)) == example.vk);
        const auto columns = 128 / example.bytes + 3;
        const auto pitch = columns * example.bytes + 17;
        const Extent extent{(columns - 1) * example.width + 1, 18 * example.height + 1, 3};
        ImageView view{{PoolId{1}, 64, 0, 0}, example.format, extent, Linear{pitch}};
        const auto linear = Fixture(example, columns, 19, 3, pitch, 0, 0, false);
        view.storage.size = linear.guest.size();
        Check(view, linear);
        for (const auto order : {GobOrder::Maxwell, GobOrder::Ampere}) {
            const auto tiled = Fixture(example, columns, 19, 3, 0, 2, 2, order == GobOrder::Ampere);
            view.storage.size = tiled.guest.size();
            for (const bool hint : {false, true}) {
                CAPTURE(order, hint);
                view.layout = BlockLinear{1, 1, order, hint};
                Check(view, tiled);
            }
        }
    }
}

TEST_CASE("Mip and array selection skips full levels and preserves unrelated storage") {
    ImageView view{{PoolId{1}, 32, 0, 1}, Format::R8Unorm, {131, 35}, BlockLinear{2, 0}, 18432, 1, 2, 1, 3};
    auto ref = Fixture({view.format, 1}, 32, 8, 1, 0, 1, 1, false);
    const u64 start = 2 * 18432 + 3 * 2 * 2048 + 2 * 1024 * 2;
    ref.guest.insert(ref.guest.begin(), start, Byte{0xff});
    ref.guest.resize(3 * 18432, Byte{0xff});
    view.storage.size = ref.guest.size();
    const auto transfer = ImageTransfer::Plan(view, 1, 1);
    REQUIRE(transfer.has_value());
    CHECK(transfer->Offset() == start);
    CHECK(transfer->GuestBytes() == 512);
    Check(view, ref, 1, 1);
}

TEST_CASE("An ASTC mip tail keeps whole blocks and aligns inferred layer starts") {
    ImageView view{
        {PoolId{1}, 0, 18944, 1}, Format::Astc10x6Srgb, {81, 103}, BlockLinear{2, 0, GobOrder::Ampere, true}};
    view.layers = 2;
    view.levels = 5;
    const auto last = ImageTransfer::Plan(view, 3, 1);
    REQUIRE(last.has_value());
    CHECK(last->StagingBytes() == 32);
    CHECK(last->GuestBytes() == 512);
    CHECK(last->Offset() == 10240 + 6144 + 1024 + 512);
    auto ref = Fixture({view.format, 16}, 1, 2, 1, 0, 1, 1, true);
    ref.guest.insert(ref.guest.begin(), 10240 + 6144 + 1024 + 512, Byte{0xff});
    ref.guest.resize(view.storage.size, Byte{0xff});
    Check(view, ref, 3, 1);
}

TEST_CASE("Multisample storage uses a two-dimensional sample grid") {
    constexpr Case format{Format::Rgba8Unorm, 4};
    for (const auto& [samples, sx, sy] : {std::array{2u, 2u, 1u}, {4u, 2u, 2u}, {8u, 4u, 2u}}) {
        CAPTURE(samples);
        const auto ref = Fixture(format, 13 * sx, 9 * sy, 1, 0, 2, 1, false);
        ImageView view{{PoolId{5}, 128, ref.guest.size(), 1}, format.format, {13, 9}, BlockLinear{1, 0}};
        view.samples = samples;
        Check(view, ref);
    }
}

TEST_CASE("Depth and stencil planes do not import or overwrite guest padding") {
    ImageView view{{PoolId{1}, 0, 8, 1}, Format::D32FloatS8Uint, {1, 1}, Linear{8}};
    auto transfer = ImageTransfer::Plan(view);
    REQUIRE(transfer.has_value());
    CHECK(transfer->StencilOffset() == 4);
    std::array<Byte, 8> guest{Byte{1}, Byte{2}, Byte{3}, Byte{4}, Byte{5}, Byte{6}, Byte{7}, Byte{8}};
    std::array<Byte, 5> host{};
    REQUIRE(transfer->Upload(guest, host).has_value());
    CHECK((host == std::array{Byte{1}, Byte{2}, Byte{3}, Byte{4}, Byte{5}}));
    host.fill(Byte{0x33});
    REQUIRE(transfer->Download(host, guest).has_value());
    CHECK((guest == std::array{Byte{0x33}, Byte{0x33}, Byte{0x33}, Byte{0x33}, Byte{0x33}, Byte{6}, Byte{7},
                               Byte{8}}));

    view.format = Format::D24UnormS8Uint;
    transfer = ImageTransfer::Plan(view);
    REQUIRE(transfer.has_value());
    host = {Byte{9}, Byte{10}, Byte{11}, Byte{12}, Byte{13}};
    REQUIRE(transfer->Download(host, guest).has_value());
    CHECK(
        (guest == std::array{Byte{13}, Byte{9}, Byte{10}, Byte{11}, Byte{0x33}, Byte{6}, Byte{7}, Byte{8}}));
    REQUIRE(transfer->Upload(guest, host).has_value());
    CHECK((host == std::array{Byte{9}, Byte{10}, Byte{11}, Byte{}, Byte{13}}));
}

TEST_CASE("Padded volumes shrink block dimensions at mip boundaries") {
    ImageView view{{PoolId{1}, 0, 128 * 1024, 1}, Format::R8Unorm, {129, 33, 5}, BlockLinear{2, 2}};
    view.levels = 3;
    const auto mip = ImageTransfer::Plan(view, 1);
    REQUIRE(mip.has_value());
    CHECK(mip->Offset() == 3 * 2 * 2 * 8192);
    CHECK(mip->GuestBytes() == 2048);
    auto ref = Fixture({view.format, 1}, 64, 16, 2, 0, 2, 2, false);
    ref.guest.insert(ref.guest.begin(), 3 * 2 * 2 * 8192, Byte{0xff});
    ref.guest.resize(view.storage.size, Byte{0xff});
    Check(view, ref, 1);
}

TEST_CASE("The largest height and depth shifts keep the final GOB inside its block") {
    const auto ref = Fixture({Format::R8Unorm, 1}, 64, 256, 32, 0, 32, 32, true);
    ImageView view{{PoolId{1}, 0, 512 * 32 * 32, 1},
                   Format::R8Unorm,
                   {64, 256, 32},
                   BlockLinear{5, 5, GobOrder::Ampere}};
    Check(view, ref);
}

TEST_CASE("Invalid transfers fail before writing any destination byte") {
    using enum TransferError;
    ImageView view{{PoolId{1}, 0, 16, 1}, Format::Rgba8Unorm, {2, 2}, Linear{8}};
    const auto transfer = ImageTransfer::Plan(view);
    REQUIRE(transfer.has_value());
    std::array<Byte, 16> guest{};
    std::array<Byte, 15> short_buffer{};
    guest.fill(Byte{0xff});
    const auto original = guest;
    CHECK(transfer->Upload(guest, short_buffer).error() == ShortStaging);
    CHECK(transfer->Download(guest, short_buffer).error() == ShortStorage);
    CHECK(transfer->Upload(guest, guest).error() == Overlap);
    CHECK(guest == original);
    CHECK((short_buffer == std::array<Byte, 15>{}));
    CHECK(ImageTransfer::Plan(view, 1).error() == InvalidSubresource);
    CHECK(ImageTransfer::Plan(view, 0, 1).error() == InvalidSubresource);
    view.layout = Linear{7};
    CHECK(ImageTransfer::Plan(view).error() == InvalidLayout);
    view.layout = Linear{std::numeric_limits<u64>::max()};
    CHECK(ImageTransfer::Plan(view).error() == Overflow);
    view.layout = BlockLinear{6, 0};
    CHECK(ImageTransfer::Plan(view).error() == InvalidLayout);
    view.layout = BlockLinear{0, 0, static_cast<GobOrder>(42)};
    CHECK(ImageTransfer::Plan(view).error() == InvalidLayout);
    view.layout = BlockLinear{0, 0};
    CHECK(ImageTransfer::Plan(view).error() == ShortStorage);
    view.samples = 3;
    CHECK(ImageTransfer::Plan(view).error() == UnsupportedSamples);
    view.samples = 4;
    view.format = Format::Bc7Srgb;
    CHECK(ImageTransfer::Plan(view).error() == UnsupportedSamples);
    view.samples = 1;
    view.layers = 2;
    view.storage.size = 1024;
    view.layer_stride = 511;
    CHECK(ImageTransfer::Plan(view).error() == InvalidLayout);
    view.layer_stride = std::numeric_limits<u64>::max();
    CHECK(ImageTransfer::Plan(view).error() == ShortStorage);
    view.base_mip = std::numeric_limits<u32>::max();
    CHECK(ImageTransfer::Plan(view).error() == InvalidSubresource);
    view.extent = {};
    CHECK(ImageTransfer::Plan(view).error() == InvalidExtent);
    view.format = Format::Undefined;
    CHECK(HostFormat(view.format) == VK_FORMAT_UNDEFINED);
    CHECK(ImageTransfer::Plan(view).error() == UnsupportedFormat);
    view.format = static_cast<Format>(999);
    CHECK(HostFormat(view.format) == VK_FORMAT_UNDEFINED);
    CHECK(ImageTransfer::Plan(view).error() == UnsupportedFormat);
}

} // namespace
} // namespace lichii::gpu::vk
