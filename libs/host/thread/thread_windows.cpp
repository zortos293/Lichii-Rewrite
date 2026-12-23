#include "host/thread/thread.hpp"

#include <cerrno>
#include <limits>
#include <process.h>
#include <system_error>
#include <windows.h>

#include "base/assert.hpp"

namespace lichii::host {

struct Thread::Impl {
    HANDLE handle;
    std::function<void()> entry;
};

Thread::Thread(std::size_t stack_bytes, std::function<void()> entry)
    : impl_(std::make_unique<Impl>(Impl{nullptr, std::move(entry)})) {
    if (!stack_bytes || stack_bytes > std::numeric_limits<unsigned>::max()) {
        throw std::system_error(std::make_error_code(std::errc::invalid_argument));
    }
    const auto handle = _beginthreadex(
        nullptr, static_cast<unsigned>(stack_bytes),
        [](void* argument) -> unsigned {
            static_cast<Impl*>(argument)->entry();
            return 0;
        },
        impl_.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!handle) {
        throw std::system_error(errno, std::generic_category(), "_beginthreadex");
    }
    impl_->handle = reinterpret_cast<HANDLE>(handle);
}

Thread::~Thread() {
    Join();
}

void Thread::Join() {
    if (impl_) {
        const auto result = WaitForSingleObject(impl_->handle, INFINITE);
        LICHII_ASSERT(result == WAIT_OBJECT_0);
        CloseHandle(impl_->handle);
        impl_.reset();
    }
}

} // namespace lichii::host
