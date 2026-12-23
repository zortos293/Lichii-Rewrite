#include "os/service/family.hpp"

namespace lichii::os::service {
namespace {

class StandIn final : public ipc::ServiceObject {
public:
    explicit StandIn(const ipc::InterfaceInfo& info) : info_(info) { info_.stand_in = true; }
    const ipc::InterfaceInfo& Info() const override { return info_; }

private:
    ipc::InterfaceInfo info_;
};

} // namespace

ServiceRegistry::ServiceRegistry() {
    for (const auto* info : DeclaredServices()) {
        Register(*info, [info](Process&) { return std::make_shared<StandIn>(*info); });
    }
}

void ServiceRegistry::Register(const ipc::InterfaceInfo& info, Factory factory) {
    for (const auto name : info.services) {
        factories_.insert_or_assign(name, factory);
    }
}

bool ServiceRegistry::Contains(std::string_view name) const {
    return factories_.contains(name);
}

ipc::ObjectRef ServiceRegistry::Open(std::string_view name, Process& client) const {
    const auto found = factories_.find(name);
    return found != factories_.end() ? found->second(client) : nullptr;
}

} // namespace lichii::os::service
