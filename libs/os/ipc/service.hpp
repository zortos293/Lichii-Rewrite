#pragma once

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

#include "os/ipc/wire.hpp"
#include "os/kernel/types.hpp"

// What the C++ that tools/osgen makes from a .swipc file is written against, and so what a service sees.
namespace lichii::os::ipc {

class Call;
class ServiceObject;
using ObjectRef = std::shared_ptr<ServiceObject>;

// ---------------------------------------------------------------- arguments

struct ProcessId {
    u64 value = 0;
    bool operator==(const ProcessId&) const = default;
};

struct AppletResourceUserId {
    u64 value = 0;
    bool operator==(const AppletResourceUserId&) const = default;
};

// A bool as it lies in guest memory, where it can hold any byte.
struct Bool8 {
    u8 raw = 0;

    constexpr Bool8() = default;
    constexpr Bool8(bool value) : raw(value) {}
    constexpr operator bool() const { return raw != 0; }
};

template <std::size_t N, std::size_t Alignment = 1>
struct alignas(Alignment) Bytes {
    std::array<u8, N> bytes;
    bool operator==(const Bytes&) const = default;
};

// A guest buffer that the runtime has checked: every byte is mapped with the access it needs. Guest threads
// can change it at any time, and it is gone when the call returns.
struct MappedBuffer {
    u64 address = 0; // the guest's
    std::span<u8> bytes;
};

// Values are copied, because a guest's buffer need not be aligned.
template <class T>
class InBuffer {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    InBuffer() = default;
    explicit InBuffer(const MappedBuffer& buffer) : address_(buffer.address), bytes_(buffer.bytes) {}
    InBuffer(const MappedBuffer& buffer, std::size_t fixed_size) : InBuffer(buffer) {
        bytes_ = bytes_.first(std::min(bytes_.size(), fixed_size));
    }

    u64 Address() const { return address_; }
    std::span<const u8> Bytes() const { return bytes_; }
    std::size_t Count() const { return bytes_.size() / sizeof(T); }

    std::optional<T> Read(std::size_t index = 0) const {
        if (index >= Count()) {
            return std::nullopt;
        }
        T value;
        std::memcpy(&value, bytes_.data() + index * sizeof(T), sizeof(T));
        return value;
    }

    std::vector<T> ReadAll() const {
        std::vector<T> values(Count());
        if (!values.empty()) {
            std::memcpy(values.data(), bytes_.data(), values.size() * sizeof(T));
        }
        return values;
    }

private:
    u64 address_ = 0;
    std::span<const u8> bytes_;
};

template <class T>
class OutBuffer {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    OutBuffer() = default;
    explicit OutBuffer(const MappedBuffer& buffer) : address_(buffer.address), bytes_(buffer.bytes) {}
    OutBuffer(const MappedBuffer& buffer, std::size_t fixed_size) : OutBuffer(buffer) {
        bytes_ = bytes_.first(std::min(bytes_.size(), fixed_size));
    }

    u64 Address() const { return address_; }
    std::span<u8> Bytes() const { return bytes_; }
    std::size_t Count() const { return bytes_.size() / sizeof(T); }

    // False when the client has no room for it.
    bool Write(const T& value, std::size_t index = 0) const {
        if (index >= Count()) {
            return false;
        }
        std::memcpy(bytes_.data() + index * sizeof(T), &value, sizeof(T));
        return true;
    }

    // As many as there is room for, and how many that was.
    std::size_t WriteAll(std::span<const T> values) const {
        const std::size_t count = std::min(values.size(), Count());
        if (count) {
            std::memcpy(bytes_.data(), values.data(), count * sizeof(T));
        }
        return count;
    }

private:
    u64 address_ = 0;
    std::span<u8> bytes_;
};

// ---------------------------------------------------------------- tables

enum class Disposition : u8 {
    Served, // by a method of the interface's class
    Stub,   // explicitly answers success with zeros and counts the call
    Todo,   // declared only
};

enum class ProtocolSet : u8 { Any, Cmif, Tipc };

// What a request must carry to reach a command. The console refuses any other.
struct RequestShape {
    u8 process_id = 0;
    u8 send = 0;
    u8 receive = 0;
    u8 pointer = 0; // at least
    u8 copy_handles = 0;
    u8 objects = 0;
    u16 raw = 0; // at least
    u16 raw_tipc = 0;
};

struct ReplyShape {
    u16 raw = 0;
    u8 copy_handles = 0;
    u8 move_handles = 0;
    u8 objects = 0;
};

struct Command {
    u32 id = 0;
    std::string_view name; // "nn::sm::detail::IUserInterface::GetServiceHandle"
    Disposition disposition = Disposition::Served;
    ProtocolSet protocol = ProtocolSet::Any;
    Firmware since = {};
    Firmware until = {255, 255, 255};
    bool switch2_only = false;
    bool by_size = false; // over TIPC, only the size of the data tells it from another command with its id
    RequestShape in = {};
    ReplyShape out = {};
    Result (*invoke)(ServiceObject&, Call&) = nullptr;
};

// What answers a command that the interface does not declare.
enum class Fallback : u8 {
    Unimplemented, // as MissingCommands says
    Succeed,       // success with zeros, in tests too
    Refuse,        // the console's error, in releases too
    Custom,        // the object's AnswerUndeclared
};

struct InterfaceInfo {
    std::string_view name;
    std::span<const std::string_view> services;
    std::span<const Command> commands; // by id
    Fallback fallback = Fallback::Unimplemented;
    bool stand_in = false; // no class serves it
};

// ---------------------------------------------------------------- objects and calls

// One object behind a session or in a domain. Derive from the interface's generated class, not from this one.
// Two guest threads can call one object at the same time.
class ServiceObject {
public:
    ServiceObject() = default;
    ServiceObject(const ServiceObject&) = delete;
    ServiceObject& operator=(const ServiceObject&) = delete;
    virtual ~ServiceObject() = default;

    virtual const InterfaceInfo& Info() const = 0;

    // Only for an interface with @fallback(something of its own).
    virtual Result AnswerUndeclared(Call& call);

    // What the client is told that it may send through pointer buffers.
    virtual u16 PointerBufferSize() const { return 0x8000; }
};

class Domain;

class Session final : public KObject {
public:
    static constexpr ObjectType kType = ObjectType::Session;

    explicit Session(ObjectRef root) : KObject(kType), root_(std::move(root)) { LICHII_ASSERT(root_); }
    ServiceObject& Root() const { return *root_; }

private:
    friend class Runtime;

    ObjectRef root_;
    std::mutex mutex_;
    std::shared_ptr<Domain> domain_;
    bool closed_ = false;
};

enum class BufferList : u8 { Send, Receive, Exchange, Pointer, ReceiveList };

// One request on its way to an object, and the reply. The generated code reads and fills it. Services get
// plain arguments instead, except in AnswerUndeclared.
class Call {
public:
    explicit Call(Process& client) : client_(client) {}

    // The request, filled by the session. Everything in it has been checked.
    u32 command = 0;
    bool is_tipc = false;
    bool in_domain = false;
    bool has_process_id = false;
    std::span<const u8> raw;
    std::array<FixedList<MappedBuffer, kMaxDescriptors>, 5> buffers;
    std::vector<Ref<KObject>> copy_handles; // null for a handle of 0
    std::vector<ObjectRef> objects;

    // The reply.
    alignas(16) std::array<u8, kServerMessageSize> out_raw{};
    std::size_t out_size = 0;
    std::vector<Ref<KObject>> out_copies;
    std::vector<Ref<KObject>> out_moves;
    std::vector<ObjectRef> out_objects;

    Process& Client() const { return client_; }
    ProcessId ClientId() const { return {client_.Info().id}; }

    template <class T>
    T In(std::size_t cmif_offset, std::size_t tipc_offset) const {
        static_assert(std::is_trivially_copyable_v<T>);
        const std::size_t offset = is_tipc ? tipc_offset : cmif_offset;
        LICHII_ASSERT(offset + sizeof(T) <= raw.size());
        T value;
        std::memcpy(&value, raw.data() + offset, sizeof(T));
        return value;
    }

    // Empty past the end of the list.
    MappedBuffer Buffer(BufferList list, std::size_t index) const;
    // The mapped one, or the pointer one when the client left that empty.
    MappedBuffer AutoSelectBuffer(BufferList mapped, std::size_t mapped_index, BufferList pointer,
                                  std::size_t pointer_index) const;

    // False when the client sent another kind of object. A handle of 0 gives null.
    template <class T>
    [[nodiscard]] bool InHandle(std::size_t index, Ref<T>& object) const {
        object = Cast<T>(copy_handles.at(index));
        return object || !copy_handles.at(index);
    }

    // False when the client sent another interface.
    template <class T>
    [[nodiscard]] bool InObject(std::size_t index, std::shared_ptr<T>& object) const {
        const ObjectRef& sent = objects.at(index);
        if (!sent || &sent->Info() != &T::kInfo) {
            return false;
        }
        object = std::static_pointer_cast<T>(sent);
        return true;
    }

    template <class T>
    void Out(std::size_t offset, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        LICHII_ASSERT(offset + sizeof(T) <= out_raw.size());
        std::memcpy(out_raw.data() + offset, &value, sizeof(T));
    }
    void OutCopy(Ref<KObject> object) { out_copies.push_back(std::move(object)); }
    void OutMove(Ref<KObject> object) { out_moves.push_back(std::move(object)); }
    void OutObject(ObjectRef object) { out_objects.push_back(std::move(object)); }

private:
    Process& client_;
};

// ---------------------------------------------------------------- dispatch

// What a command that nobody implemented answers. It is counted by name in both cases.
enum class MissingCommands : u8 {
    Refuse,  // the console's own error, for tests
    Succeed, // success with zeros, for releases
};

struct ServiceOptions {
    Firmware firmware = kReportedFirmware;
    MissingCommands missing = MissingCommands::Succeed;
};

// Finds the command, checks the request against its shape and calls it. On success the reply in `call` is
// complete, and on failure it is empty.
Result Dispatch(ServiceObject& object, Call& call, const ServiceOptions& options);

} // namespace lichii::os::ipc
