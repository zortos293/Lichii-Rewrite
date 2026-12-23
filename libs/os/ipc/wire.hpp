#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <span>

#include "base/assert.hpp"
#include "base/types.hpp"
#include "os/kernel/result.hpp"

// The bytes of an IPC message: HIPC, which the kernel reads, and CMIF and TIPC, which services read. Nothing
// here touches guest memory or handles. Layout: https://switchbrew.org/wiki/IPC_Marshalling
namespace lichii::os::ipc {

// A server's message buffer. The raw data of a request and every reply fit in it.
inline constexpr std::size_t kServerMessageSize = 0x100;

template <class T, std::size_t N>
class FixedList {
public:
    void Add(const T& item) {
        LICHII_ASSERT(count_ < N);
        items_[count_++] = item;
    }
    std::size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    const T& operator[](std::size_t index) const {
        LICHII_ASSERT(index < count_);
        return items_[index];
    }
    const T* begin() const { return items_.data(); }
    const T* end() const { return items_.data() + count_; }
    operator std::span<const T>() const { return {items_.data(), count_}; }

private:
    std::array<T, N> items_{};
    std::size_t count_ = 0;
};

// The header counts everything in 4 bits.
inline constexpr std::size_t kMaxDescriptors = 15;

struct GuestBuffer {
    u64 address;
    u64 size;
    u32 attribute; // a mapped buffer's mode, or a pointer buffer's receive index
};
using GuestBuffers = FixedList<GuestBuffer, kMaxDescriptors>;

enum class MessageType : u16 {
    Close = 2,
    Request = 4,
    Control = 5,
    RequestWithContext = 6,
    ControlWithContext = 7,
    TipcClose = 15,
    TipcFirstCommand = 16,
};

// A request as the kernel sees it. The spans point into the message that it was read from.
struct Message {
    u16 type = 0;
    bool has_process_id = false; // the client's word for it is not kept: the kernel knows its id
    FixedList<u32, kMaxDescriptors> copy_handles;
    GuestBuffers send;             // A: mapped, the server reads
    GuestBuffers receive;          // B: mapped, the server writes
    GuestBuffers exchange;         // W: mapped, both
    GuestBuffers pointer;          // X: copied to the server's pointer buffer
    GuestBuffers receive_list;     // C: where the server's pointer buffers are copied back to
    std::span<const u8> data;      // the data words
    std::span<const u8> cmif_data; // the part of them that CMIF uses, which starts at a multiple of 16

    bool Is(MessageType expected) const { return type == static_cast<u16>(expected); }
    bool IsTipcCommand() const { return type >= static_cast<u16>(MessageType::TipcFirstCommand); }
    u32 TipcCommand() const {
        LICHII_ASSERT(IsTipcCommand());
        return type - static_cast<u32>(MessageType::TipcFirstCommand);
    }
};

// Reads the client's buffer. An error is svcSendSyncRequest's own result, and the service sees nothing.
// Buffers are not looked up yet: the caller checks that each one is mapped.
std::expected<Message, Result> ReadMessage(std::span<const u8> message);

struct CmifRequest {
    u32 command = 0;
    u32 token = 0;
    std::span<const u8> raw;
    FixedList<u32, 8> object_ids; // in a domain only
};

// The request on a plain session. An error is the reply's result.
std::expected<CmifRequest, Result> ReadCmif(const Message& message);

struct DomainMessage {
    u32 object_id = 0;
    u32 token = 0;
    bool closes = false; // the object, and then there is no request
    // An error here is the reply's result, but only after the domain is known to have the object.
    std::expected<CmifRequest, Result> request;
};

// The request on a session that is a domain. An error is the reply's result.
std::expected<DomainMessage, Result> ReadDomain(const Message& message);

// A reply with an error carries nothing but the error, whatever else is set.
struct Reply {
    Result result;
    std::span<const u8> raw = {}; // sent in whole words
    std::span<const u32> copy_handles = {};
    std::span<const u32> move_handles = {};
};

// Overwrites the request, clearing spare bytes up to kServerMessageSize. No writes if the reply does not fit.
[[nodiscard]] bool WriteCmifReply(std::span<u8> message, u32 token, const Reply& reply);
[[nodiscard]] bool WriteDomainReply(std::span<u8> message, u32 token, const Reply& reply,
                                    std::span<const u32> object_ids);
[[nodiscard]] bool WriteTipcReply(std::span<u8> message, u16 type, const Reply& reply);

} // namespace lichii::os::ipc
