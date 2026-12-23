#include <bit>
#include <cstdlib>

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
    if (!version || !channel->output.WriteWord(lx_api_version()) || *version != lx_api_version()) {
        return 1;
    }
    const LxHost host{*version, &channel->events, Event};
    RunWorker(host, Heartbeat, [&](LxSession* session) {
        for (;;) {
            const auto message = channel->input.Receive();
            if (!message) {
                std::_Exit(1);
            }
            if (message->empty()) {
                return;
            }
            const auto status = lx_session_send(session, message->data(), message->size());
            if (!channel->output.WriteWord(std::bit_cast<u32>(status))) {
                std::_Exit(1);
            }
        }
    });
    return 0;
}

} // namespace lichii::session
