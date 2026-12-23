#include <fstream>
#include <future>
#include <iostream>
#include <memory>

#include "debug/diagnostics.hpp"

namespace lichii::debug {
namespace {

struct Fixture {
    FixtureDiagnostics diagnostics;
    std::promise<void> started;
    bool first = true;

    static void Event(void* user, const u8* data, size_t size) {
        auto& fixture = *static_cast<Fixture*>(user);
        const auto event = session::DecodeToFrontend({data, size}).value();
        fixture.diagnostics.Observe(event);
        if (fixture.first && std::holds_alternative<session::FrameStats>(event)) {
            fixture.first = false;
            fixture.started.set_value();
        }
    }
};

int Run(bool listen) {
    Fixture fixture;
    LxHost host{LX_API_VERSION, &fixture, Fixture::Event};
    LxSession* session{};
    if (lx_session_create(&host, &session) != LX_OK) {
        return 1;
    }
    std::unique_ptr<LxSession, decltype(&lx_session_destroy)> owner{session, lx_session_destroy};
    const auto send = [&](const session::ToEmulator& command) {
        const auto bytes = session::Encode(command).value();
        return lx_session_send(session, bytes.data(), bytes.size()) == LX_OK;
    };
    if (!send(session::SetSetting{"fixture", "omit-raw-override"}) ||
        !send(session::Boot{"synthetic.bin", 0, {1}})) {
        return 1;
    }
    if (fixture.started.get_future().wait_for(std::chrono::seconds{10}) != std::future_status::ready) {
        return 1;
    }
    if (listen) {
        const auto port = fixture.diagnostics.Listen(0);
        if (!port || fixture.diagnostics.Listen(0)) {
            return 1;
        }
        std::cout << *port << std::endl;
    } else {
        std::cout << "off" << std::endl;
    }
    std::cin.get();
    owner.reset();
    const auto bundle = fixture.diagnostics.Bundle({{17}, {42}});
    if (!bundle) {
        std::cerr << bundle.error() << '\n';
        return 1;
    }
    std::ofstream output{"lichii-bug-fixture.zip", std::ios::binary};
    output.write(reinterpret_cast<const char*>(bundle->data()), static_cast<std::streamsize>(bundle->size()));
    output.close();
    return output ? 0 : 1;
}

} // namespace
} // namespace lichii::debug

int main(int argc, char** argv) {
    if (argc == 1) {
        return lichii::debug::Run(false);
    }
    if (argc == 2 && std::string_view{argv[1]} == "--listen") {
        return lichii::debug::Run(true);
    }
    return 2;
}
