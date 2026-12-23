#include "session/core/card.hpp"

#include <charconv>

namespace lichii::session::headless {
namespace {

constexpr auto kJournalPath = "/amberlith/runs/21c75b5/journal";
constexpr auto kReportPath = "/amberlith/runs/21c75b5/report.jsonl";
constexpr size_t kMaxJournal = 4 * 1024 * 1024;

std::vector<u8> Read(os::fs::vfs::Volume& sd, std::string_view path, size_t limit) {
    auto file = sd.Open(path, 1);
    if (!file) {
        return {};
    }
    const auto size = (*file)->Size();
    if (size <= 0 || size > static_cast<i64>(limit)) {
        return {};
    }
    std::vector<u8> bytes(static_cast<size_t>(size));
    i64 count{};
    if (!(*file)->Read(0, bytes, count).Ok() || count != size) {
        return {};
    }
    return bytes;
}

std::string_view Text(const std::vector<u8>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace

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
    card->mode_ = std::move(mode);
    return card;
}

std::shared_ptr<os::service::ServiceRegistry> Card::Services() const {
    auto services = std::make_shared<os::service::ServiceRegistry>();
    os::service::InstallFamilies(*services);
    os::service::fs::Register(*services, {.sd = sd});
    return services;
}

bool Card::Resume() {
    return Read(*sd, "/amberlith/mode", kMaxMode) == mode_ &&
           journal_.Resume(Text(mode_), Text(Read(*sd, kJournalPath, kMaxJournal)),
                           Text(Read(*sd, kReportPath, kMaxReport)));
}

std::optional<DebugReply> Card::Report(bool amberlith) const {
    auto bytes = Read(*sd, kReportPath, kMaxReport);
    if (bytes.empty() ||
        (amberlith && !journal_.Finished(Text(Read(*sd, kJournalPath, kMaxJournal)), Text(bytes)))) {
        return {};
    }
    return DebugReply{kCard, kReport, std::move(bytes)};
}

} // namespace lichii::session::headless
