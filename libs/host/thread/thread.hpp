#pragma once

#include <cstddef>
#include <functional>
#include <memory>

namespace lichii::host {

class Thread final {
public:
    Thread(std::size_t stack_bytes, std::function<void()> entry);
    ~Thread();
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    void Join();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lichii::host
