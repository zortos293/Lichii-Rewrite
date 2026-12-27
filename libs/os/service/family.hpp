#pragma once

#include <functional>
#include <map>

#include "os/ipc/service.hpp"

namespace lichii::os::service {

namespace nv {
struct Directory;
}

std::span<const ipc::InterfaceInfo* const> DeclaredServices();

// Populate once before starting guest threads. The registry outlives all the sessions it opens.
class ServiceRegistry {
public:
    using Factory = std::function<ipc::ObjectRef(Process&)>;

    ServiceRegistry();
    ServiceRegistry(const ServiceRegistry&) = delete;
    ServiceRegistry& operator=(const ServiceRegistry&) = delete;

    void Register(const ipc::InterfaceInfo& info, Factory factory);
    bool Contains(std::string_view name) const;
    ipc::ObjectRef Open(std::string_view name, Process& client) const;

    std::shared_ptr<nv::Directory> nvmap;

private:
    std::map<std::string_view, Factory> factories_;
};

// Links the Register functions of all families with a register.hpp.
void InstallFamilies(ServiceRegistry& registry);

} // namespace lichii::os::service
