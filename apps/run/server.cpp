#include <bit>
#include <cstdlib>
#include <memory>

#include "session/core/session.hpp"
#include "session/transport/pipe.hpp"

namespace lichii::session {
namespace {

void Event(void* user, const u8* message, size_t size) {
    if (!static_cast<Pipe*>(user)->Write({message, size})) {
        std::_Exit(1);
    }
}

void Heartbeat(void* user) {
    if (!static_cast<Pipe*>(user)->WriteWord(0)) {
        std::_Exit(1);
    }
}

} // namespace

int Serve(std::span<char*> arguments) {
    auto channel = Inherited(arguments);
    if (!channel) {
        return 2;
    }
    const auto version = channel->input.ReadWord();
    if (!version) {
        return 1;
    }
    const LxHost host{*version, &channel->events, Event};
    LxSession* session = nullptr;
    const auto created = CreateWorker(&host, &session, Heartbeat);
    const std::unique_ptr<LxSession, decltype(&lx_session_destroy)> owner{session, lx_session_destroy};
    if ((created != LX_OK && created != LX_BAD_VERSION) || !channel->output.WriteWord(lx_api_version()) ||
        created != LX_OK) {
        return 1;
    }
    for (;;) {
        const auto message = channel->input.Receive();
        if (!message) {
            std::_Exit(1);
        }
        if (message->empty()) {
            return 0;
        }
        const auto status = lx_session_send(session, message->data(), message->size());
        if (!channel->output.WriteWord(std::bit_cast<u32>(status))) {
            std::_Exit(1);
        }
    }
}

} // namespace lichii::session
