#include "mods/module.hpp"

#include <algorithm>

#include <picosha2.h>

namespace lichii::mods {

ModuleKey IdentifyModule(std::span<const std::byte> executable) {
    picosha2::hash256_one_by_one hash;
    while (!executable.empty()) {
        const auto chunk = executable.first(std::min<std::size_t>(executable.size(), 64 * 1024));
        const auto* bytes = reinterpret_cast<const u8*>(chunk.data());
        hash.process(bytes, bytes + chunk.size());
        executable = executable.subspan(chunk.size());
    }
    hash.finish();
    ModuleKey key;
    hash.get_hash_bytes(key.digest.begin(), key.digest.end());
    return key;
}

} // namespace lichii::mods
