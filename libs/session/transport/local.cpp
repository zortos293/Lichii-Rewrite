#include "session/transport/launcher.hpp"

#include <utility>

namespace lichii::session {
namespace {

class Local final : public Client {
public:
    ~Local() override { Close(); }

    LxStatus Send(std::span<const u8> message) override {
        return lx_session_send(session_, message.data(), message.size());
    }

    std::optional<Exit> Poll() const override {
        if (session_) {
            return {};
        }
        return Exit{Reason::Normal};
    }

    Exit Close() override {
        lx_session_destroy(session_);
        session_ = nullptr;
        return {Reason::Normal};
    }

    u32 Pid() const override { return 0; }
    LxSession* session_ = nullptr;
};

} // namespace

LaunchResult InProcess(LxHost host) {
    auto client = std::make_unique<Local>();
    const auto status = lx_session_create(&host, &client->session_);
    if (status != LX_OK) {
        return std::unexpected{
            Exit{status == LX_BAD_VERSION ? Reason::VersionMismatch : Reason::LaunchFailed}};
    }
    return client;
}

} // namespace lichii::session
