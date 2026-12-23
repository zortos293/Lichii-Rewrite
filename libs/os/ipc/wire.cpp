// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// Ported from ScarletNX src/nx/hle/kernel/ipc.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/ipc/wire.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include "os/ipc/delivery.hpp"
#include "os/kernel/kernel.results.hpp"

namespace lichii::os::ipc {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr u32 kCmifIn = 0x49434653;  // "SFCI"
constexpr u32 kCmifOut = 0x4F434653; // "SFCO"
constexpr std::size_t kCmifHeader = 16;
constexpr std::size_t kDomainHeader = 16;

constexpr std::size_t AlignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

constexpr u32 Bits(u32 word, u32 first, u32 count) {
    return word >> first & ((1u << count) - 1);
}

u32 Word(std::span<const u8> bytes, std::size_t offset) {
    LICHII_ASSERT(offset <= bytes.size() && bytes.size() - offset >= sizeof(u32));
    u32 word;
    std::memcpy(&word, bytes.data() + offset, sizeof(word));
    return word;
}

void PutWord(std::span<u8> bytes, std::size_t offset, u32 word) {
    LICHII_ASSERT(offset <= bytes.size() && bytes.size() - offset >= sizeof(word));
    std::memcpy(bytes.data() + offset, &word, sizeof(word));
}

GuestBuffer PointerDescriptor(u32 first, u32 second) {
    return {.address = second | u64{Bits(first, 12, 4)} << 32 | u64{Bits(first, 6, 3)} << 36,
            .size = Bits(first, 16, 16),
            .attribute = Bits(first, 0, 6) | Bits(first, 9, 3) << 6};
}

GuestBuffer MapDescriptor(u32 first, u32 second, u32 third) {
    return {.address = second | u64{Bits(third, 28, 4)} << 32 | u64{Bits(third, 2, 22)} << 36,
            .size = first | u64{Bits(third, 24, 4)} << 32,
            .attribute = Bits(third, 0, 2)};
}

GuestBuffer ReceiveDescriptor(u32 first, u32 second) {
    return {.address = first | u64{Bits(second, 0, 16)} << 32, .size = Bits(second, 16, 16), .attribute = 0};
}

std::expected<CmifRequest, Result> ReadCmifHeader(std::span<const u8> payload) {
    if (payload.size() < kCmifHeader) {
        return std::unexpected{result::sf::kInvalidCmifHeaderSize};
    }
    if (Word(payload, 0) != kCmifIn || Word(payload, 4) > 1) {
        return std::unexpected{result::sf::kInvalidCmifInHeader};
    }
    return CmifRequest{.command = Word(payload, 8),
                       .token = Word(payload, 12),
                       .raw = payload.subspan(kCmifHeader),
                       .object_ids = {}};
}

enum class Protocol { Cmif, Domain, Tipc };

bool WriteReply(std::span<u8> message, Protocol protocol, u16 type, u32 token, Reply reply,
                std::span<const u32> object_ids) {
    if (!reply.result.Ok()) {
        reply = {.result = reply.result};
        object_ids = {};
    }
    const std::size_t handles = reply.copy_handles.size() + reply.move_handles.size();
    if (reply.copy_handles.size() > kMaxDescriptors || reply.move_handles.size() > kMaxDescriptors ||
        reply.raw.size() > kServerMessageSize || object_ids.size() > kServerMessageSize) {
        return false;
    }

    const std::size_t handles_end = 8 + (handles ? 4 + 4 * handles : 0);
    const std::size_t start = protocol == Protocol::Tipc ? handles_end : AlignUp(handles_end, 16);
    const std::size_t headers = protocol == Protocol::Tipc     ? 4
                                : protocol == Protocol::Domain ? kDomainHeader + kCmifHeader
                                                               : kCmifHeader;
    const std::size_t raw = AlignUp(reply.raw.size(), 4);
    const std::size_t size = headers + raw + 4 * object_ids.size();
    // CMIF counts the 16 bytes that it keeps for its alignment.
    const std::size_t words = (size + (protocol == Protocol::Tipc ? 0 : 16)) / 4;
    if (handles_end + 4 * words > std::min(message.size(), kServerMessageSize)) {
        return false;
    }

    std::array<u8, kServerMessageSize> built{};
    PutWord(built, 0, protocol == Protocol::Tipc ? type : 0);
    PutWord(built, 4, static_cast<u32>(words) | (handles ? 1u << 31 : 0));
    if (handles) {
        PutWord(built, 8,
                static_cast<u32>(reply.copy_handles.size()) << 1 | static_cast<u32>(reply.move_handles.size())
                                                                       << 5);
        std::ranges::copy(std::as_bytes(reply.copy_handles), reinterpret_cast<std::byte*>(built.data()) + 12);
        std::ranges::copy(std::as_bytes(reply.move_handles),
                          reinterpret_cast<std::byte*>(built.data()) + 12 + reply.copy_handles.size_bytes());
    }

    std::size_t offset = start;
    if (protocol == Protocol::Tipc) {
        PutWord(built, offset, reply.result.raw);
        offset += 4;
    } else {
        if (protocol == Protocol::Domain) {
            PutWord(built, offset, static_cast<u32>(object_ids.size()));
            offset += kDomainHeader;
        }
        PutWord(built, offset, kCmifOut);
        PutWord(built, offset + 8, reply.result.raw);
        PutWord(built, offset + 12, token);
        offset += kCmifHeader;
    }
    std::ranges::copy(reply.raw, built.begin() + static_cast<std::ptrdiff_t>(offset));
    offset += raw;
    for (const u32 id : object_ids) {
        PutWord(built, offset, id);
        offset += 4;
    }
    std::ranges::copy(std::span{built}.first(std::min(message.size(), built.size())), message.begin());
    return true;
}

} // namespace

std::expected<Message, Result> ReadMessage(std::span<const u8> message) {
    bool overlap = false;
    auto read = detail::ReadForDelivery(message, overlap);
    if (overlap) {
        return std::unexpected{result::svc::kInvalidCombination};
    }
    return read;
}

std::expected<Message, Result> detail::ReadForDelivery(std::span<const u8> message, bool& overlapping_list) {
    constexpr auto refuse = [](Result result) { return std::unexpected{result}; };
    if (message.size() < 8) {
        return refuse(result::svc::kInvalidCombination);
    }
    const u32 first = Word(message, 0);
    const u32 second = Word(message, 4);
    const u32 pointers = Bits(first, 16, 4);
    const u32 sends = Bits(first, 20, 4);
    const u32 receives = Bits(first, 24, 4);
    const u32 exchanges = Bits(first, 28, 4);
    const std::size_t data_size = 4 * std::size_t{Bits(second, 0, 10)};
    const u32 receive_mode = Bits(second, 10, 4);
    const std::size_t receive_offset = 4 * std::size_t{Bits(second, 20, 11)};

    Message read;
    read.type = static_cast<u16>(first);
    std::size_t offset = 8;
    u32 copies = 0;
    u32 moves = 0;
    if (Bits(second, 31, 1)) {
        if (message.size() < 12) {
            return refuse(result::svc::kInvalidCombination);
        }
        const u32 special = Word(message, offset);
        read.has_process_id = Bits(special, 0, 1);
        copies = Bits(special, 1, 4);
        moves = Bits(special, 5, 4);
        offset += read.has_process_id ? 12 : 4;
    }

    // All counts are checked against the buffer here, before anything they count is read.
    const std::size_t handles_at = offset;
    const std::size_t descriptors_at = handles_at + 4 * std::size_t{copies + moves};
    const std::size_t data_at =
        descriptors_at + 8 * std::size_t{pointers} + 12 * std::size_t{sends + receives + exchanges};
    const std::size_t data_end = data_at + data_size;
    const u32 receive_count = receive_mode == 2 ? 1 : receive_mode > 2 ? receive_mode - 2 : 0;
    const std::size_t receive_at = receive_offset ? receive_offset : data_end;
    if (data_at > message.size() || receive_at + 8 * std::size_t{receive_count} > message.size()) {
        return refuse(result::svc::kInvalidCombination);
    }
    if (data_end > kServerMessageSize) {
        return refuse(result::svc::kMessageTooLarge);
    }
    if (data_end > message.size() || moves != 0) {
        return refuse(result::svc::kInvalidCombination);
    }
    overlapping_list = receive_count && receive_at < data_end;

    for (u32 i = 0; i < copies; ++i) {
        read.copy_handles.Add(Word(message, handles_at + 4 * i));
    }
    offset = descriptors_at;
    for (u32 i = 0; i < pointers; ++i, offset += 8) {
        read.pointer.Add(PointerDescriptor(Word(message, offset), Word(message, offset + 4)));
    }
    const auto read_mapped = [&](GuestBuffers& list, u32 count) {
        for (u32 i = 0; i < count; ++i, offset += 12) {
            list.Add(
                MapDescriptor(Word(message, offset), Word(message, offset + 4), Word(message, offset + 8)));
        }
    };
    read_mapped(read.send, sends);
    read_mapped(read.receive, receives);
    read_mapped(read.exchange, exchanges);
    for (u32 i = 0; i < receive_count; ++i) {
        const std::size_t at = receive_at + 8 * i;
        read.receive_list.Add(ReceiveDescriptor(Word(message, at), Word(message, at + 4)));
    }

    read.data = message.subspan(data_at, data_size);
    // At most 12 bytes go to the alignment, and CMIF counts 16 for it.
    if (data_size >= 16) {
        read.cmif_data = message.subspan(AlignUp(data_at, 16), data_size - 16);
    }
    return read;
}

std::expected<CmifRequest, Result> ReadCmif(const Message& message) {
    return ReadCmifHeader(message.cmif_data);
}

std::expected<DomainMessage, Result> ReadDomain(const Message& message) {
    const std::span<const u8> data = message.cmif_data;
    if (data.size() < kDomainHeader) {
        return std::unexpected{result::sf::kInvalidCmifHeaderSize};
    }
    const u32 first = Word(data, 0);
    const u32 kind = Bits(first, 0, 8);
    const std::size_t object_count = Bits(first, 8, 8);
    const std::size_t payload_size = Bits(first, 16, 16);

    DomainMessage read;
    read.object_id = Word(data, 4);
    read.token = Word(data, 12);
    if (kind == 2) {
        read.closes = true;
        return read;
    }
    if (kind != 1) {
        read.request = std::unexpected{result::sf::kInvalidCmifInHeader};
        return read;
    }
    if (kDomainHeader + payload_size + 4 * object_count > data.size()) {
        read.request = std::unexpected{result::sf::kInvalidCmifHeaderSize};
        return read;
    }
    if (object_count > 8) {
        read.request = std::unexpected{result::sf::kInvalidInObjectCount};
        return read;
    }
    read.request = ReadCmifHeader(data.subspan(kDomainHeader, payload_size));
    if (read.request) {
        read.request->token = read.token;
        for (std::size_t i = 0; i < object_count; ++i) {
            read.request->object_ids.Add(Word(data, kDomainHeader + payload_size + 4 * i));
        }
    }
    return read;
}

bool WriteCmifReply(std::span<u8> message, u32 token, const Reply& reply) {
    return WriteReply(message, Protocol::Cmif, 0, token, reply, {});
}

bool WriteDomainReply(std::span<u8> message, u32 token, const Reply& reply, std::span<const u32> object_ids) {
    return WriteReply(message, Protocol::Domain, 0, token, reply, object_ids);
}

bool WriteTipcReply(std::span<u8> message, u16 type, const Reply& reply) {
    return WriteReply(message, Protocol::Tipc, type, 0, reply, {});
}

} // namespace lichii::os::ipc
