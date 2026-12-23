// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// The checks of a request are ported from ScarletNX src/nx/hle/kernel/ipc.h and ipc.c at
// e1ceb819bd2b48d11322bafc7852584c6c0a5c84.
#include "os/ipc/service.hpp"

#include <format>

#include "base/log.hpp"
#include "base/unimplemented.hpp"
#include "os/kernel/kernel.results.hpp"

namespace lichii::os::ipc {
namespace {

bool Applies(const Command& command, const Call& call, const ServiceOptions& options) {
    if (options.firmware < command.since || options.firmware > command.until) {
        return false;
    }
    if (command.switch2_only && call.Client().Info().platform != Platform::Switch2) {
        return false;
    }
    if (command.protocol != ProtocolSet::Any && (command.protocol == ProtocolSet::Tipc) != call.is_tipc) {
        return false;
    }
    return true;
}

Result CheckObjects(const Command& command, const Call& call) {
    if (call.in_domain) {
        return call.objects.size() == command.in.objects ? kSuccess : result::sf::kInvalidInObjectCount;
    }
    return command.in.objects == 0 ? kSuccess : result::sf::kNotSupported;
}

// The receive list is not counted. The unused half of libnx's AutoSelect buffers comes as empty pointer
// buffers.
Result CheckShape(const Command& command, const Call& call) {
    const auto count = [&](BufferList list) { return call.buffers[static_cast<std::size_t>(list)].size(); };
    const auto pointers =
        std::span<const MappedBuffer>{call.buffers[static_cast<std::size_t>(BufferList::Pointer)]};
    const RequestShape& in = command.in;
    const bool fits =
        call.has_process_id == (in.process_id != 0) && count(BufferList::Send) == in.send &&
        count(BufferList::Receive) == in.receive && count(BufferList::Exchange) == 0 &&
        call.copy_handles.size() == in.copy_handles &&
        call.raw.size() >= (call.is_tipc ? in.raw_tipc : in.raw) && pointers.size() >= in.pointer &&
        std::ranges::all_of(pointers.subspan(std::min<std::size_t>(in.pointer, pointers.size())),
                            [](const MappedBuffer& buffer) { return buffer.bytes.empty(); });
    return fits ? kSuccess : result::sf_hipc::kInvalidCmifRequest;
}

// Zeros in the declared shape, so a client finds every output where it looks for it.
void AnswerZeros(Call& call, const ReplyShape& out) {
    call.out_size = out.raw;
    call.out_copies.resize(out.copy_handles);
    call.out_moves.resize(out.move_handles);
    call.out_objects.resize(out.objects);
}

Result AnswerMissing(std::string_view name, Call& call, const ReplyShape& out, bool succeeds) {
    Unimplemented(name);
    if (!succeeds) {
        return result::sf::kUnknownMethodId;
    }
    AnswerZeros(call, out);
    return kSuccess;
}

Result AnswerUndeclared(ServiceObject& object, Call& call, const ServiceOptions& options) {
    const InterfaceInfo& info = object.Info();
    if (info.fallback == Fallback::Custom && !info.stand_in) {
        return object.AnswerUndeclared(call);
    }
    const bool succeeds = info.fallback == Fallback::Succeed ||
                          (info.fallback != Fallback::Refuse && options.missing == MissingCommands::Succeed);
    return AnswerMissing(std::format("{}::[{}]", info.name, call.command), call, {}, succeeds);
}

Result Find(ServiceObject& object, Call& call, const ServiceOptions& options) {
    const InterfaceInfo& info = object.Info();
    const auto candidates = std::ranges::equal_range(info.commands, call.command, {}, &Command::id);
    bool bad_size = false;
    const auto found = std::ranges::find_if(candidates, [&](const Command& command) {
        if (!Applies(command, call, options)) {
            return false;
        }
        if (command.by_size && call.is_tipc && call.raw.size() != (command.in.raw_tipc + 3u) / 4 * 4) {
            bad_size = true;
            return false;
        }
        return true;
    });
    if (found == candidates.end()) {
        if (bad_size) {
            return result::sf_hipc::kInvalidCmifRequest;
        }
        return AnswerUndeclared(object, call, options);
    }

    const Command& command = *found;
    Result refused = CheckObjects(command, call);
    if (refused.Ok()) {
        refused = CheckShape(command, call);
    }
    if (!refused.Ok()) {
        Log(LogLevel::Warning, "ipc",
            "{}: the request does not have the declared shape ({:#x} bytes of raw data)", command.name,
            call.raw.size());
        return refused;
    }
    if (command.disposition == Disposition::Stub) {
        return AnswerMissing(command.name, call, command.out, true);
    }
    if (command.disposition == Disposition::Todo || info.stand_in) {
        return AnswerMissing(command.name, call, command.out, options.missing == MissingCommands::Succeed);
    }
    call.out_size = command.out.raw;
    return command.invoke(object, call);
}

} // namespace

Result ServiceObject::AnswerUndeclared(Call&) {
    return result::sf::kUnknownMethodId;
}

MappedBuffer Call::Buffer(BufferList list, std::size_t index) const {
    const auto& buffers_of_kind = buffers[static_cast<std::size_t>(list)];
    return index < buffers_of_kind.size() ? buffers_of_kind[index] : MappedBuffer{};
}

MappedBuffer Call::AutoSelectBuffer(BufferList mapped, std::size_t mapped_index, BufferList pointer,
                                    std::size_t pointer_index) const {
    const MappedBuffer first = Buffer(mapped, mapped_index);
    return first.address ? first : Buffer(pointer, pointer_index);
}

Result Dispatch(ServiceObject& object, Call& call, const ServiceOptions& options) {
    call.out_raw.fill(0);
    call.out_size = 0;
    call.out_copies.clear();
    call.out_moves.clear();
    call.out_objects.clear();
    const Result result = Find(object, call, options);
    if (!result.Ok()) {
        call.out_size = 0;
        call.out_copies.clear();
        call.out_moves.clear();
        call.out_objects.clear();
    }
    return result;
}

} // namespace lichii::os::ipc
