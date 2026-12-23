#include "session/message.hpp"

#include <algorithm>
#include <cstring>

#include "base/assert.hpp"

using namespace lichii;
using namespace lichii::session;

namespace {

// What decodes must encode to the same bytes, so no two inputs mean the same message.
void Check(std::span<const u8> bytes) {
    if (const auto message = DecodeToEmulator(bytes)) {
        LICHII_ASSERT(std::ranges::equal(Encode(*message).value(), bytes));
    }
    if (const auto message = DecodeToFrontend(bytes)) {
        LICHII_ASSERT(std::ranges::equal(Encode(*message).value(), bytes));
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const u8* data, size_t size) {
    Check({data, size});

    // The first byte picks a type and gets a valid header, to reach every body.
    if (size > 0) {
        const LxMessageHeader header{static_cast<u32>(sizeof(header) + size - 1), LX_API_VERSION, data[0]};
        std::vector<u8> bytes(header.size);
        std::memcpy(bytes.data(), &header, sizeof(header));
        std::memcpy(bytes.data() + sizeof(header), data + 1, size - 1);
        Check(bytes);
    }
    return 0;
}
