#include <execution>
namespace ex = std::execution;
int main() {
    auto s = ex::just(0) | ex::then([](int i) { return i; });
    auto [r] = std::this_thread::sync_wait(s).value();
    return r;
}
