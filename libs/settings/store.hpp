#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <variant>

#include "settings/catalog.hpp"

namespace lichii::settings {

using Value = std::variant<bool, i64, std::string>;

struct Range {
    i64 low;
    i64 high;
};

struct Description {
    std::string_view key;
    Scope scope;
    Apply apply;
    Value initial;
    std::optional<Range> range;
    std::span<const std::string_view> choices;

    std::string_view Group() const { return key.substr(0, key.find('.')); }
    std::string_view Name() const { return key.substr(key.find('.') + 1); }
};

std::span<const Description> Descriptions();
std::string ToToml(const Value& value);

enum class Source : u8 { Default, Profile, Global, Game, CommandLine };

struct Resolved {
    Value value;
    Source source;
    Apply apply;

    bool NeedsRestart() const { return apply == Apply::Restart; }
};

enum class Failure : u8 { Read, Syntax, UnknownKey, WrongScope, InvalidValue, ReadOnly, Write };

struct Error {
    Failure failure;
    Source source;
    std::string key;
};

class Store {
public:
    static std::expected<Store, Error> Load(std::filesystem::path root, std::optional<u64> game = {});
    Store(Store&&) noexcept;
    Store& operator=(Store&&) noexcept;
    ~Store();

    std::optional<Resolved> Inspect(std::string_view key) const;
    AllSettings Values() const;

    std::expected<void, Error> Set(Source source, std::string_view key, std::string_view toml_value);
    std::expected<void, Error> Reset(Source source, std::string_view key);
    std::expected<void, Error> Save(Source source);

private:
    Store();
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace lichii::settings
