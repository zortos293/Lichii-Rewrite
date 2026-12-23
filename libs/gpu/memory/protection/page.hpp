#pragma once

#include <cstddef>

namespace lichii::gpu::memory {

std::size_t NativePageSize() noexcept;
bool SetWritable(std::byte* page, std::size_t size, bool writable) noexcept;

} // namespace lichii::gpu::memory
