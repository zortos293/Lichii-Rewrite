#include "host/thread/thread.hpp"

#include <pthread.h>
#include <system_error>

#include "base/assert.hpp"

namespace lichii::host {

struct Thread::Impl {
    pthread_t handle{};
    std::function<void()> entry;
};

Thread::Thread(std::size_t stack_bytes, std::function<void()> entry)
    : impl_(std::make_unique<Impl>(Impl{{}, std::move(entry)})) {
    pthread_attr_t attributes;
    if (const int error = pthread_attr_init(&attributes)) {
        throw std::system_error(error, std::generic_category(), "pthread_attr_init");
    }
    int error = pthread_attr_setstacksize(&attributes, stack_bytes);
    if (!error) {
        error = pthread_create(
            &impl_->handle, &attributes,
            [](void* argument) -> void* {
                static_cast<Impl*>(argument)->entry();
                return nullptr;
            },
            impl_.get());
    }
    pthread_attr_destroy(&attributes);
    if (error) {
        throw std::system_error(error, std::generic_category(), "starting host thread");
    }
}

Thread::~Thread() {
    Join();
}

void Thread::Join() {
    if (impl_) {
        const int error = pthread_join(impl_->handle, nullptr);
        LICHII_ASSERT(!error);
        impl_.reset();
    }
}

} // namespace lichii::host
