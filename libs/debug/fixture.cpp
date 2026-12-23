#include "debug/fixture.hpp"

#include <array>
#include <memory>

#include <miniz.h>

namespace lichii::debug {

std::vector<u8> TestPattern(unsigned height) {
    constexpr std::array<std::string_view, 5> label{
        "### ### ### ###", " #  #   #    # ", " #  ### ###  # ", " #  #     #  # ", " #  ### ###  # ",
    };
    const auto width = height * 16 / 9;
    const auto scale = height / 16;
    const auto top = (height - scale * 5) / 2;
    const auto left = (width - scale * 15) / 2;
    std::vector<u8> pixels(width * height * 3);
    for (unsigned y = 0; y < height; ++y) {
        const auto row = y >= top ? (y - top) / scale : label.size();
        for (unsigned x = 0; x < width; ++x) {
            const auto bar = x * 8 / width;
            const auto column = x >= left ? (x - left) / scale : 15;
            const bool ink = row < label.size() && column < label[row].size() && label[row][column] == '#';
            for (unsigned channel = 0; channel < 3; ++channel) {
                pixels[(y * width + x) * 3 + channel] =
                    ink ? 255 : (row < label.size() ? 16 : ((bar >> channel) & 1) * 210);
            }
        }
    }
    size_t size{};
    std::unique_ptr<void, decltype(&mz_free)> png{
        tdefl_write_image_to_png_file_in_memory(pixels.data(), static_cast<int>(width),
                                                static_cast<int>(height), 3, &size),
        mz_free};
    if (!png) {
        return {};
    }
    const auto* first = static_cast<const u8*>(png.get());
    return {first, first + size};
}

std::string Base64(const std::vector<u8>& bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    result.reserve(4 * ((bytes.size() + 2) / 3));
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const u32 a = bytes[i];
        const u32 b = i + 1 < bytes.size() ? bytes[i + 1] : 0;
        const u32 c = i + 2 < bytes.size() ? bytes[i + 2] : 0;
        result += alphabet[a >> 2];
        result += alphabet[((a & 3) << 4) | (b >> 4)];
        result += i + 1 < bytes.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
        result += i + 2 < bytes.size() ? alphabet[c & 63] : '=';
    }
    return result;
}

} // namespace lichii::debug
