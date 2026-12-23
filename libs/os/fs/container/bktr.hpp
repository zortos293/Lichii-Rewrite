#pragma once

#include "os/fs/container/container.hpp"

namespace lichii::os::fs::container {

class IndirectStorage {
public:
    u64 Size() const { return extents_.empty() ? 0 : extents_.back().start + extents_.back().data.size(); }
    Parsed<void> Read(u64 offset, std::span<u8> output) const;

private:
    struct Extent {
        u64 start;
        Bytes data;
    };
    std::vector<Extent> extents_;
    Bytes base_;
    Bytes patch_;

    friend Parsed<IndirectStorage> OpenBktr(Bytes, Bytes, Bytes, Bytes);
};

Parsed<IndirectStorage> OpenBktr(Bytes header, Bytes table, Bytes base, Bytes patch);

} // namespace lichii::os::fs::container
