// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-FileCopyrightText: 2016 Citra Emulator Project
// Adapted from ScarletNX src/nx/hle/kernel/ipc.c at e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/ipc/runtime.hpp"

#include <format>
#include <thread>

#include "base/unimplemented.hpp"
#include "os/ipc/delivery.hpp"
#include "os/kernel/kernel.results.hpp"

namespace lichii::os::ipc {
namespace {

constexpr u32 kMaxDomains = 64;
constexpr u32 kDomainObjects = 1024;
constexpr u64 kPageSize = 0x1000;

bool IsUserBuffer(const AddressSpace& memory, UserBuffer buffer) {
    const u64 end = buffer.address + buffer.size;
    const MemoryType type = memory.Query(buffer.address).type;
    if (type != MemoryType::Normal && type != MemoryType::CodeData && type != MemoryType::AliasCodeData) {
        return false;
    }
    for (u64 at = buffer.address; at < end;) {
        const auto block = memory.Query(at);
        if (block.type != type || block.permission != MemoryPermission::ReadWrite || block.attribute ||
            block.address + block.size <= at) {
            return false;
        }
        at = block.address + block.size;
    }
    return true;
}

Result MapBuffers(Call& call, const Message& message, const auto& access) {
    const auto map = [&](BufferList list, const GuestBuffers& descriptors, MemoryPermission permission) {
        auto& buffers = call.buffers[static_cast<std::size_t>(list)];
        for (const auto& descriptor : descriptors) {
            u8* const data = access(descriptor.address, descriptor.size, permission);
            if (!data && descriptor.size) {
                return false;
            }
            buffers.Add({descriptor.address, {data, static_cast<std::size_t>(descriptor.size)}});
        }
        return true;
    };
    const bool mapped = map(BufferList::Pointer, message.pointer, MemoryPermission::Read) &&
                        map(BufferList::Send, message.send, MemoryPermission::Read) &&
                        map(BufferList::Receive, message.receive, MemoryPermission::Write) &&
                        map(BufferList::Exchange, message.exchange, MemoryPermission::ReadWrite) &&
                        map(BufferList::ReceiveList, message.receive_list, MemoryPermission::Write);
    return mapped ? kSuccess : result::svc::kInvalidCurrentMemory;
}

class ReplyHandles {
public:
    explicit ReplyHandles(HandleTable& table) : table_(table) {}

    ~ReplyHandles() {
        if (!committed_) {
            for (const u32 value : allocated_) {
                table_.Close({value});
            }
        }
    }

    Result Add(std::span<const Ref<KObject>> objects) {
        for (const auto& object : objects) {
            if (!object) {
                allocated_.Add(0);
                continue;
            }
            const auto handle = table_.Add(object);
            if (!handle) {
                return handle.error();
            }
            allocated_.Add(handle->value);
        }
        return kSuccess;
    }

    std::span<const u32> Values() const { return allocated_; }
    void Commit() { committed_ = true; }

private:
    HandleTable& table_;
    FixedList<u32, 2 * kMaxDescriptors> allocated_;
    bool committed_ = false;
};

} // namespace

class Domain {
public:
    Domain(std::shared_ptr<std::atomic<u32>> count, const ObjectRef& root) : count_(std::move(count)) {
        objects_[0] = root;
    }
    ~Domain() { --*count_; }

    ObjectRef Find(u32 id) const {
        const std::scoped_lock lock{mutex_};
        return Lookup(id);
    }

    Result DispatchRequest(const DomainMessage& request, Call& call, const ServiceOptions& options) {
        ObjectRef target;
        {
            const std::scoped_lock lock{mutex_};
            target = Lookup(request.object_id);
            if (!target) {
                return result::sf::kTargetObjectNotFound;
            }
            if (request.closes) {
                objects_[request.object_id - 1].reset();
                return kSuccess;
            }
            if (!request.request) {
                return request.request.error();
            }
            for (const u32 id : request.request->object_ids) {
                auto input = Lookup(id);
                if (!input) {
                    return result::sf::kTargetObjectNotFound;
                }
                call.objects.push_back(std::move(input));
            }
        }
        call.command = request.request->command;
        call.raw = request.request->raw;
        return Dispatch(*target, call, options);
    }

    Result Publish(std::span<u8> bytes, u32 token, const Reply& reply, std::span<const ObjectRef> objects) {
        FixedList<u32, kServerMessageSize / sizeof(u32)> ids;
        if (objects.size() > kServerMessageSize / sizeof(u32)) {
            return result::svc::kMessageTooLarge;
        }
        const std::scoped_lock lock{mutex_};
        u32 slot = 0;
        for (const auto& object : objects) {
            if (!object) {
                ids.Add(0);
                continue;
            }
            while (slot < objects_.size() && objects_[slot]) {
                ++slot;
            }
            if (slot == objects_.size()) {
                return result::svc::kOutOfResource;
            }
            ids.Add(++slot);
        }
        if (!WriteDomainReply(bytes, token, reply, ids)) {
            return result::svc::kMessageTooLarge;
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            if (ids[i]) {
                objects_[ids[i] - 1] = objects[i];
            }
        }
        return kSuccess;
    }

private:
    ObjectRef Lookup(u32 id) const { return id && id <= objects_.size() ? objects_[id - 1] : nullptr; }

    std::shared_ptr<std::atomic<u32>> count_;
    mutable std::mutex mutex_;
    std::array<ObjectRef, kDomainObjects> objects_;
};

namespace {

Result SendOutputs(Call& call, std::span<u8> bytes, Domain* domain, u16 type, u32 token) {
    if (call.out_size > call.out_raw.size() || call.out_copies.size() > kMaxDescriptors ||
        call.out_moves.size() > kMaxDescriptors ||
        (!domain && call.out_objects.size() > kMaxDescriptors - call.out_moves.size())) {
        return result::svc::kMessageTooLarge;
    }
    if (!domain && !call.out_objects.empty()) {
        call.out_moves.insert(call.out_moves.begin(), call.out_objects.size(), nullptr);
        for (std::size_t i = 0; i < call.out_objects.size(); ++i) {
            if (call.out_objects[i]) {
                call.out_moves[i] = MakeRef<Session>(std::move(call.out_objects[i]));
            }
        }
    }
    ReplyHandles handles{call.Client().Handles()};
    if (const auto result = handles.Add(call.out_copies); !result.Ok()) {
        return result;
    }
    if (const auto result = handles.Add(call.out_moves); !result.Ok()) {
        return result;
    }
    const auto values = handles.Values();
    const Reply reply{kSuccess, std::span{call.out_raw}.first(call.out_size),
                      values.first(call.out_copies.size()), values.subspan(call.out_copies.size())};
    if (domain) {
        const auto result = domain->Publish(bytes, token, reply, call.out_objects);
        if (!result.Ok()) {
            return result;
        }
    } else if (!(call.is_tipc ? WriteTipcReply(bytes, type, reply) : WriteCmifReply(bytes, token, reply))) {
        return result::svc::kMessageTooLarge;
    }
    handles.Commit();
    return kSuccess;
}

} // namespace

Result Runtime::Control(Session& session, Call& call) {
    switch (call.command) {
    case 0: {
        const std::scoped_lock lock{session.mutex_};
        if (!session.domain_) {
            if (domain_count_->fetch_add(1) >= kMaxDomains) {
                --*domain_count_;
                return result::sf_hipc::kOutOfDomains;
            }
            session.domain_ = std::make_shared<Domain>(domain_count_, session.root_);
        }
        call.Out(0, u32{1});
        call.out_size = 4;
        return kSuccess;
    }
    case 1: {
        std::shared_ptr<Domain> domain;
        {
            const std::scoped_lock lock{session.mutex_};
            domain = session.domain_;
        }
        if (!domain) {
            return result::sf_hipc::kTargetNotDomain;
        }
        if (call.raw.size() < sizeof(u32)) {
            return result::sf_hipc::kInvalidCmifRequest;
        }
        auto object = domain->Find(call.In<u32>(0, 0));
        if (!object) {
            return result::sf_hipc::kDomainObjectNotFound;
        }
        call.OutObject(std::move(object));
        return kSuccess;
    }
    case 2:
    case 4: {
        auto clone = MakeRef<Session>(session.root_);
        const std::scoped_lock lock{session.mutex_};
        clone->domain_ = session.domain_;
        call.OutMove(std::move(clone));
        return kSuccess;
    }
    case 3:
        call.Out(0, session.Root().PointerBufferSize());
        call.out_size = sizeof(u16);
        return kSuccess;
    default:
        Unimplemented(std::format("nn::sf::hipc::control::[{}]", call.command));
        return result::sf::kUnknownMethodId;
    }
}

Result Runtime::Serve(Session& session, Call& call, const Message& message, std::span<u8> reply) {
    const bool control = message.Is(MessageType::Control) || message.Is(MessageType::ControlWithContext);
    call.is_tipc = message.IsTipcCommand();
    std::shared_ptr<Domain> domain;
    if (!control && !call.is_tipc) {
        const std::scoped_lock lock{session.mutex_};
        if (!message.Is(MessageType::Request) && !message.Is(MessageType::RequestWithContext)) {
            session.closed_ = true;
            return result::svc::kSessionClosed;
        }
        domain = session.domain_;
    }

    u32 token = 0;
    Result result;
    if (call.is_tipc) {
        call.command = message.TipcCommand();
        call.raw = message.data;
        result = Dispatch(session.Root(), call, options_);
    } else if (domain) {
        call.in_domain = true;
        const auto request = ReadDomain(message);
        if (request) {
            token = request->token;
            result = domain->DispatchRequest(*request, call, options_);
        } else {
            result = request.error();
        }
    } else {
        const auto request = ReadCmif(message);
        if (request) {
            token = request->token;
            call.command = request->command;
            call.raw = request->raw;
            result = control ? Control(session, call) : Dispatch(session.Root(), call, options_);
        } else {
            result = request.error();
        }
    }
    if (result.Ok()) {
        result = SendOutputs(call, reply, domain.get(), message.type, token);
    }
    if (!result.Ok()) {
        const Reply error{result};
        const bool written = call.is_tipc ? WriteTipcReply(reply, message.type, error)
                             : domain     ? WriteDomainReply(reply, token, error, {})
                                          : WriteCmifReply(reply, token, error);
        LICHII_ASSERT(written);
    }
    return kSuccess;
}

Result Runtime::Send(Thread& client, Handle handle, const std::function<bool()>& another_thread_running,
                     std::optional<UserBuffer> buffer, const Access& access) {
    const auto session = client.Find<Session>(handle);
    if (!session) {
        return result::svc::kInvalidHandle;
    }
    {
        const std::scoped_lock lock{session->mutex_};
        if (session->closed_) {
            return result::svc::kSessionClosed;
        }
    }
    if (buffer) {
        if (buffer->address % kPageSize) {
            return result::svc::kInvalidAddress;
        }
        if (!buffer->size || buffer->size % kPageSize) {
            return result::svc::kInvalidSize;
        }
    }
    const auto [address, size] = buffer.value_or(UserBuffer{client.Info().tls_address, kServerMessageSize});
    u8* const data = access(address, size, MemoryPermission::ReadWrite);
    if (!data || (buffer && !IsUserBuffer(client.Owner().Memory(), *buffer))) {
        return result::svc::kInvalidCurrentMemory;
    }
    std::span<u8> reply{data, kServerMessageSize};
    bool overlap = false;
    auto message = detail::ReadForDelivery({data, static_cast<std::size_t>(size)}, overlap);
    if (!message) {
        return message.error();
    }
    std::array<u8, kServerMessageSize> snapshot;
    const std::size_t padding =
        message->cmif_data.empty()
            ? 0
            : static_cast<std::size_t>(message->cmif_data.data() - message->data.data());
    std::ranges::copy(message->data, snapshot.begin());
    message->data = std::span{snapshot}.first(message->data.size());
    message->cmif_data = message->data.subspan(padding, message->cmif_data.size());

    Call call{client.Owner()};
    call.has_process_id = message->has_process_id;
    if (const auto mapped = MapBuffers(call, *message, access); !mapped.Ok()) {
        return mapped;
    }
    if (overlap) {
        return result::svc::kInvalidCombination;
    }
    for (const u32 value : message->copy_handles) {
        auto object = client.Find<KObject>({value});
        if (value && !object) {
            return result::svc::kInvalidHandle;
        }
        call.copy_handles.push_back(std::move(object));
    }
    const auto result = Serve(*session, call, *message, reply);
    if (result.Ok()) {
        detail::HoldReply(another_thread_running, Clock::now, std::this_thread::yield);
    }
    return result;
}

} // namespace lichii::os::ipc
