#include "host/thread/thread.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace lichii::host {
namespace {

std::size_t StackBytes() {
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(&info, &info, sizeof(info))) {
        return 0;
    }
    return reinterpret_cast<std::uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase) -
           reinterpret_cast<std::uintptr_t>(info.AllocationBase);
#elif defined(__APPLE__)
    return pthread_get_stacksize_np(pthread_self());
#else
    pthread_attr_t attributes;
    if (pthread_getattr_np(pthread_self(), &attributes)) {
        return 0;
    }
    std::size_t size = 0;
    pthread_attr_getstacksize(&attributes, &size);
    pthread_attr_destroy(&attributes);
    return size;
#endif
}

TEST_CASE("Host threads reserve the requested stack and join before releasing the entry") {
    constexpr std::size_t kBytes = 32 << 20;
    std::size_t observed = 0;
    std::thread::id id;
    {
        Thread thread{kBytes, [&] {
                          id = std::this_thread::get_id();
                          observed = StackBytes();
                      }};
        SECTION("Explicit join") {
            thread.Join();
            CHECK(observed >= kBytes);
        }
        SECTION("Implicit join") {}
    }
    CHECK(id != std::this_thread::get_id());
    CHECK(observed >= kBytes);
    CHECK_THROWS_AS((Thread{0, [] {}}), std::system_error);
}

} // namespace
} // namespace lichii::host
