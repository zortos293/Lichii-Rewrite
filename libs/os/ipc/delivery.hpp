// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-License-Identifier: GPL-2.0-or-later
// Reply hold adapted from Lichii k_server_session.cpp at 9f36998388aecb8340261bbb98b509fc68fd9cc4.
#pragma once

#include <chrono>

#include "os/ipc/wire.hpp"

namespace lichii::os::ipc::detail {

// Descriptor mapping errors take priority over an overlapping receive list.
std::expected<Message, Result> ReadForDelivery(std::span<const u8> message, bool& overlapping_list);

void HoldReply(const auto& another_thread_running, auto now, auto yield) {
    const auto deadline = now() + std::chrono::microseconds{50};
    while (another_thread_running() && now() < deadline) {
        yield();
    }
}

} // namespace lichii::os::ipc::detail
