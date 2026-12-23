#include "session/transport/pipe.hpp"

#include <bit>
#include <charconv>
#include <cstring>

namespace lichii::session {

static_assert(std::endian::native == std::endian::little);

bool Pipe::WriteWord(u32 value) const {
    return Write(std::bit_cast<std::array<u8, 4>>(value));
}

std::optional<u32> Pipe::ReadWord() const {
    std::array<u8, 4> bytes;
    if (!Read(bytes)) {
        return {};
    }
    return std::bit_cast<u32>(bytes);
}

std::expected<std::vector<u8>, Exit> Pipe::Receive() const {
    std::array<u8, sizeof(LxMessageHeader)> header;
    const auto size = ReadWord();
    if (!size) {
        return std::unexpected{Exit{Reason::Exited}};
    }
    if (*size == 0) {
        return std::vector<u8>{};
    }
    std::memcpy(header.data(), &*size, sizeof(u32));
    if (!Read(std::span{header}.subspan(sizeof(u32)))) {
        return std::unexpected{Exit{Reason::ProtocolError}};
    }
    if (const auto checked = MessageSize(header); !checked) {
        return std::unexpected{Exit{checked.error() == MessageError::WrongVersion ? Reason::VersionMismatch
                                                                                  : Reason::ProtocolError}};
    }
    std::vector<u8> bytes(*size);
    std::memcpy(bytes.data(), header.data(), header.size());
    if (!Read(std::span{bytes}.subspan(header.size()))) {
        return std::unexpected{Exit{Reason::ProtocolError}};
    }
    return bytes;
}

std::optional<Endpoint> Inherited(std::span<char*> arguments) {
    if (arguments.size() != 3) {
        return {};
    }
    std::array<i64, 3> handles;
    for (size_t i = 0; i < handles.size(); ++i) {
        const std::string_view arg{arguments[i]};
        const auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), handles[i]);
        if (error != std::errc{} || end != arg.data() + arg.size() || handles[i] < 0) {
            return {};
        }
    }
    Endpoint channel{Pipe{handles[0]}, Pipe{handles[1]}, Pipe{handles[2]}};
    if (!channel.input.MakePrivate() || !channel.output.MakePrivate() || !channel.events.MakePrivate()) {
        return {};
    }
    return channel;
}

} // namespace lichii::session
