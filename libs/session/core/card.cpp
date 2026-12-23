#include "session/core/card.hpp"

#include <charconv>

namespace lichii::session::headless {

std::unique_ptr<Card> Card::Prepare(std::string_view json) {
    constexpr std::string_view suffix = R"("})";
    if (!json.starts_with(kModePrefix) || !json.ends_with(suffix) ||
        json.size() <= kModePrefix.size() + suffix.size()) {
        return {};
    }
    json.remove_prefix(kModePrefix.size());
    json.remove_suffix(suffix.size());
    if (json.size() > 2 * kMaxMode || json.size() % 2 != 0) {
        return {};
    }
    std::vector<u8> mode(json.size() / 2);
    for (auto& byte : mode) {
        const auto* end = json.data() + 2;
        const auto [next, error] = std::from_chars(json.data(), end, byte, 16);
        if (error != std::errc{} || next != end) {
            return {};
        }
        json.remove_prefix(2);
    }
    auto card = std::make_unique<Card>();
    using os::fs::vfs::Kind;
    constexpr auto path = "/amberlith/mode";
    if (!card->sd->Create("/amberlith", Kind::Directory).Ok() ||
        !card->sd->Create(path, Kind::File, static_cast<i64>(mode.size())).Ok()) {
        return {};
    }
    auto file = card->sd->Open(path, 2);
    if (!file || !(*file)->Write(0, mode).Ok()) {
        return {};
    }
    file->reset();
    os::service::InstallFamilies(*card->services);
    os::service::fs::Register(*card->services, {.sd = card->sd});
    return card;
}

std::optional<DebugReply> Card::Report() const {
    auto file = sd->Open("/amberlith/runs/21c75b5/report.jsonl", 1);
    if (!file) {
        return {};
    }
    const auto size = (*file)->Size();
    if (size <= 0 || size > static_cast<i64>(kMaxReport)) {
        return {};
    }
    DebugReply reply{kCard, kReport, std::vector<u8>(static_cast<size_t>(size))};
    i64 count{};
    if (!(*file)->Read(0, reply.attachment, count).Ok() || count != size) {
        return {};
    }
    return reply;
}

} // namespace lichii::session::headless
