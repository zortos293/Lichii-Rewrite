#include "base/unimplemented.hpp"

#include <map>
#include <mutex>

#include "base/log.hpp"

namespace lichii {
namespace {

std::mutex g_mutex;
std::map<std::string, u64, std::less<>> g_calls;

} // namespace

void Unimplemented(std::string_view name) {
    {
        const std::scoped_lock lock{g_mutex};
        if (const auto call = g_calls.find(name); call != g_calls.end()) {
            ++call->second;
            return;
        }
        g_calls.emplace(name, 1);
    }
    Log(LogLevel::Warning, "unimplemented", "{}", name);
}

std::vector<UnimplementedCall> UnimplementedCalls() {
    const std::scoped_lock lock{g_mutex};
    std::vector<UnimplementedCall> calls;
    calls.reserve(g_calls.size());
    for (const auto& [name, count] : g_calls) {
        calls.push_back({name, count});
    }
    return calls;
}

} // namespace lichii
