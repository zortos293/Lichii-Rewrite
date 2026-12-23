#include "os/ipc/wire.hpp"

#include <algorithm>
#include <cstring>

using namespace lichii;
using namespace lichii::os;
using namespace lichii::os::ipc;

extern "C" int LLVMFuzzerTestOneInput(const u8* data, std::size_t size) {
    const std::span input{data, size};
    if (const auto message = ReadMessage(input)) {
        const auto cmif = ReadCmif(*message);
        const auto domain = ReadDomain(*message);
        LICHII_ASSERT(!cmif || cmif->raw.size() <= message->data.size());
        LICHII_ASSERT(!domain || !domain->request || domain->request->raw.size() <= message->data.size());
    }
    Message body;
    body.cmif_data = input;
    (void)ReadDomain(body);
    (void)ReadCmif(body);

    if (size >= 4) {
        std::array<u32, 32> words{};
        std::memcpy(words.data(), data, std::min(size, sizeof(words)));
        const std::span values{words};
        const Reply reply{kSuccess, input.subspan(4), values.first(data[0] % 32), values.first(data[1] % 32)};
        std::array<u8, kServerMessageSize> out{};
        const auto bytes = std::span{out}.first(data[2] + 1u);
        (void)WriteCmifReply(bytes, 0, reply);
        (void)WriteDomainReply(bytes, 0, reply, values.first(data[3] % 32));
        (void)WriteTipcReply(bytes, 16, reply);
    }
    return 0;
}
