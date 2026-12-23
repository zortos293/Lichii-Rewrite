#include "session/transport/pipe.hpp"

using namespace lichii;
using namespace lichii::session;

namespace {

#include "programs.inc"

int CheckWire(Endpoint& peer) {
    if (!peer.output.WriteWord(LX_API_VERSION)) {
        return 1;
    }
    const auto first = peer.input.Receive();
    if (!first || DecodeToEmulator(*first) != ToEmulator{SetSurface{LX_SURFACE_OWN_WINDOW, 800, 600, 1, 0}} ||
        !peer.output.WriteWord(LX_OK)) {
        return 1;
    }
    const auto shutdown = peer.input.Receive();
    return shutdown && shutdown->empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        return 2;
    }
    auto control = Inherited(std::span{argv, static_cast<size_t>(argc)}.subspan(2));
    if (!control) {
        return 1;
    }
    const auto mode = control->input.ReadWord();
    if (mode == LX_API_VERSION) {
        return CheckWire(*control);
    }
    if (mode != 0) {
        return 1;
    }
    const LxHost host{LX_API_VERSION, nullptr, [](void*, const u8*, size_t) {}};
    auto client = Launch(kRunner, host);
    if (!client) {
        return 1;
    }
    const auto hang = Encode(ToEmulator{DebugRequest{1, R"({"method":"fake.hang"})"}});
    if ((*client)->Send(*hang) != LX_OK || !control->output.WriteWord((*client)->Pid())) {
        return 1;
    }
    control->input.ReadWord();
    return 0;
}
