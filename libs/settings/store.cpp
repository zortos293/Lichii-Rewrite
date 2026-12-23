#include "settings/store.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <vector>

#include <toml++/toml.hpp>

namespace lichii::settings {

namespace fs = std::filesystem;

std::span<const Description> Descriptions() {
    static const auto descriptions = [] {
        std::vector<Description> result;
        AllSettings{}.ForEach([&]<class T>(const Setting<T>& setting, const T& value) {
            Description entry{setting.key, setting.scope, setting.apply, {}, {}, {}};
            if constexpr (std::is_enum_v<T>) {
                entry.choices = setting.names;
                entry.initial = std::string(setting.names[static_cast<size_t>(value)]);
            } else if constexpr (Number<T>) {
                entry.range = Range{setting.low, setting.high};
                entry.initial = i64{value};
            } else {
                entry.initial = value;
            }
            result.push_back(std::move(entry));
        });
        return result;
    }();
    return descriptions;
}

std::string ToToml(const Value& value) {
    std::ostringstream out;
    std::visit([&](const auto& v) { out << toml::toml_formatter(toml::value{v}, toml::format_flags::none); },
               value);
    return out.str();
}

namespace {

const Description* Find(std::string_view key) {
    const auto entries = Descriptions();
    const auto it = std::ranges::find(entries, key, &Description::key);
    return it == entries.end() ? nullptr : &*it;
}

bool ForGame(Source source) {
    return source == Source::Game || source == Source::Profile;
}

std::optional<Value> Decode(const Description& entry, const toml::node& node) {
    if (entry.range) {
        if (auto n = node.value_exact<i64>(); n && *n >= entry.range->low && *n <= entry.range->high) {
            return *n;
        }
    } else if (std::holds_alternative<bool>(entry.initial)) {
        return node.value_exact<bool>();
    } else if (auto s = node.value_exact<std::string>();
               s && (entry.choices.empty() || std::ranges::find(entry.choices, *s) != entry.choices.end())) {
        return *s;
    }
    return {};
}

std::expected<toml::table, Error> Read(const fs::path& path, Source source) {
    std::error_code ec;
    if (!fs::exists(path, ec) && !ec) {
        return toml::table{};
    }
    if (!fs::is_regular_file(path, ec)) {
        return std::unexpected(Error{Failure::Read, source, {}});
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return std::unexpected(Error{Failure::Read, source, {}});
    }
    try {
        auto document = toml::parse(input);
        if (input.bad()) {
            return std::unexpected(Error{Failure::Read, source, {}});
        }
        for (const auto& entry : Descriptions()) {
            const auto group = document[entry.Group()];
            if (group && !group.is_table()) {
                return std::unexpected(Error{Failure::InvalidValue, source, std::string(entry.Group())});
            }
            if (const auto node = group[entry.Name()]) {
                if (ForGame(source) && entry.scope == Scope::Global) {
                    return std::unexpected(Error{Failure::WrongScope, source, std::string(entry.key)});
                }
                if (!Decode(entry, *node.node())) {
                    return std::unexpected(Error{Failure::InvalidValue, source, std::string(entry.key)});
                }
            }
        }
        return document;
    } catch (const toml::parse_error&) {
        return std::unexpected(Error{Failure::Syntax, source, {}});
    }
}

void Erase(toml::table& document, const Description& entry) {
    if (auto* group = document[entry.Group()].as_table()) {
        group->erase(entry.Name());
        if (group->empty()) {
            document.erase(entry.Group());
        }
    }
}

bool Write(const fs::path& path, const toml::table& document) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        return false;
    }
    auto temporary = path;
    temporary += std::format(".{}.tmp", std::random_device{}());
    std::ofstream out(temporary, std::ios::binary | std::ios::noreplace);
    if (!out) {
        return false;
    }
    out << toml::toml_formatter(document, toml::format_flags::indentation) << '\n';
    out.close();
    if (out) {
        fs::rename(temporary, path, ec);
        if (!ec) {
            return true;
        }
    }
    fs::remove(temporary, ec);
    return false;
}

} // namespace

struct Store::State {
    std::map<Source, fs::path> paths;
    std::map<Source, toml::table> layers;
    std::map<Source, std::set<const Description*>> edits;

    Resolved Resolve(const Description& entry, Source through = Source::CommandLine) const {
        for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
            if (it->first <= through) {
                if (const auto node = it->second[entry.Group()][entry.Name()]) {
                    return {*Decode(entry, *node.node()), it->first, entry.apply};
                }
            }
        }
        return {entry.initial, Source::Default, entry.apply};
    }

    std::expected<const Description*, Error> Editable(Source source, std::string_view key) const {
        const auto* entry = Find(key);
        if (!entry) {
            return std::unexpected(Error{Failure::UnknownKey, source, std::string(key)});
        }
        if (source == Source::Default) {
            return std::unexpected(Error{Failure::ReadOnly, source, std::string(key)});
        }
        if (ForGame(source) && (!paths.contains(Source::Game) || entry->scope == Scope::Global)) {
            return std::unexpected(Error{Failure::WrongScope, source, std::string(key)});
        }
        return entry;
    }
};

Store::Store() : state_(std::make_unique<State>()) {}
Store::Store(Store&&) noexcept = default;
Store& Store::operator=(Store&&) noexcept = default;
Store::~Store() = default;

std::expected<Store, Error> Store::Load(fs::path root, std::optional<u64> game) {
    Store store;
    store.state_->paths.emplace(Source::Global, root / "settings.toml");
    if (game) {
        store.state_->paths.emplace(Source::Game, root / "games" / std::format("{:016X}.toml", *game));
    }
    for (const auto& [source, path] : store.state_->paths) {
        auto document = Read(path, source);
        if (!document) {
            return std::unexpected(document.error());
        }
        store.state_->layers.emplace(source, std::move(*document));
    }
    return store;
}

std::optional<Resolved> Store::Inspect(std::string_view key) const {
    if (const auto* entry = Find(key)) {
        return state_->Resolve(*entry);
    }
    return {};
}

AllSettings Store::Values() const {
    AllSettings values;
    values.ForEach([&]<class T>(const Setting<T>& setting, T& target) {
        const auto resolved = Inspect(setting.key);
        if constexpr (std::is_enum_v<T>) {
            const auto it = std::ranges::find(setting.names, std::get<std::string>(resolved->value));
            target = static_cast<T>(it - setting.names.begin());
        } else if constexpr (Number<T>) {
            target = static_cast<T>(std::get<i64>(resolved->value));
        } else {
            target = std::get<T>(resolved->value);
        }
    });
    return values;
}

std::expected<void, Error> Store::Set(Source source, std::string_view key, std::string_view toml_value) {
    auto found = state_->Editable(source, key);
    if (!found) {
        return std::unexpected(found.error());
    }
    const auto& entry = **found;
    try {
        auto parsed = toml::parse(std::format("value = {}", toml_value));
        auto value = Decode(entry, *parsed.get("value"));
        if (parsed.size() != 1 || !value) {
            return std::unexpected(Error{Failure::InvalidValue, source, std::string(key)});
        }
        auto& document = state_->layers[source];
        auto [group, _] = document.emplace<toml::table>(entry.Group());
        group->second.as_table()->insert_or_assign(entry.Name(), *parsed.get("value"));
        if (state_->paths.contains(source)) {
            state_->edits[source].insert(&entry);
        }
        return {};
    } catch (const toml::parse_error&) {
        return std::unexpected(Error{Failure::Syntax, source, std::string(key)});
    }
}

std::expected<void, Error> Store::Reset(Source source, std::string_view key) {
    auto found = state_->Editable(source, key);
    if (!found) {
        return std::unexpected(found.error());
    }
    Erase(state_->layers[source], **found);
    state_->edits[source].erase(*found);
    return {};
}

std::expected<void, Error> Store::Save(Source source) {
    const auto it = state_->paths.find(source);
    if (it == state_->paths.end()) {
        return std::unexpected(Error{Failure::ReadOnly, source, {}});
    }
    auto document = state_->layers.at(source);
    for (const auto* entry : state_->edits[source]) {
        const auto value = state_->Resolve(*entry, source).value;
        if ((source == Source::Game && value == state_->Resolve(*entry, Source::Global).value) ||
            (source == Source::Global && value == entry->initial &&
             value == state_->Resolve(*entry, Source::Profile).value)) {
            Erase(document, *entry);
        }
    }
    if (!Write(it->second, document)) {
        return std::unexpected(Error{Failure::Write, source, {}});
    }
    state_->layers[source] = std::move(document);
    state_->edits[source].clear();
    return {};
}

} // namespace lichii::settings
