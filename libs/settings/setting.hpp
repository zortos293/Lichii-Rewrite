#pragma once

#include <array>
#include <concepts>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>

#include "base/types.hpp"

// How settings are declared. docs/settings.md has an example.
namespace lichii::settings {

enum class Scope : u8 { Global, PerGame };

enum class Apply : u8 { Now, NextGame, Restart };

template <class T>
concept Number = std::is_arithmetic_v<T> && !std::same_as<T, bool>;

template <class T>
struct Setting;

template <>
struct Setting<bool> {
    std::string_view key;
    bool initial;
    Scope scope;
    Apply apply;

    constexpr bool Accepts(bool) const { return true; }
};

template <Number T>
struct Setting<T> {
    std::string_view key;
    T initial;
    T low;
    T high;
    Scope scope;
    Apply apply;

    constexpr bool Accepts(T value) const {
        return value >= low && value <= high; // false for NaN
    }
};

template <>
struct Setting<std::string> {
    std::string_view key;
    std::string_view initial;
    Scope scope;
    Apply apply;

    constexpr bool Accepts(std::string_view) const { return true; }
};

// `names` holds the stored text of each enumerator, which count up from 0.
template <class T>
    requires std::is_enum_v<T>
struct Setting<T> {
    std::string_view key;
    T initial;
    std::span<const std::string_view> names;
    Scope scope;
    Apply apply;

    constexpr bool Accepts(T value) const { return static_cast<u64>(value) < names.size(); }
};

template <class Group, class T>
struct Binding {
    T Group::* member;
    Setting<T> setting;
};

template <class Group, class T>
constexpr Binding<Group, T> Bind(T Group::* member, std::type_identity_t<Setting<T>> setting) {
    return {member, setting};
}

template <class T>
concept SettingsGroup = std::is_aggregate_v<T> && std::tuple_size_v<decltype(T::kSettings)> > 0;

namespace detail {

template <class Group>
constexpr size_t FieldCount() {
    auto [... fields] = Group{};
    return sizeof...(fields);
}

template <class A, class B>
constexpr bool SameMember(const A& a, const B& b) {
    if constexpr (std::same_as<A, B>) {
        return a.member == b.member;
    } else {
        return false;
    }
}

// The key of the first setting whose member another setting already has.
template <class Group>
consteval std::string_view SharedMember() {
    size_t left_index = 0;
    template for (constexpr auto& left : Group::kSettings) {
        size_t right_index = 0;
        template for (constexpr auto& right : Group::kSettings) {
            if (left_index < right_index && SameMember(left, right)) {
                return right.setting.key;
            }
            ++right_index;
        }
        ++left_index;
    }
    return {};
}

constexpr bool IsKey(std::string_view key) {
    bool after_letter = false;
    bool dotted = false;
    for (const char c : key) {
        const bool letter = (c >= 'a' && c <= 'z') || (after_letter && ((c >= '0' && c <= '9') || c == '_'));
        if (!letter && (c != '.' || !after_letter)) {
            return false;
        }
        dotted |= c == '.';
        after_letter = letter;
    }
    return dotted && after_letter;
}

} // namespace detail

// Empty if the declarations are sound, else what is wrong with the first bad one.
template <SettingsGroup... Groups>
consteval std::string Problem() {
    std::array<std::string_view, (std::tuple_size_v<decltype(Groups::kSettings)> + ... + 0)> keys{};
    size_t count = 0;
    std::string problem;
    const auto check_group = [&]<class Group>(std::type_identity<Group>) {
        if (detail::FieldCount<Group>() != std::tuple_size_v<decltype(Group::kSettings)> && problem.empty()) {
            problem = "a group has a value without a setting, before the key ";
            problem += std::get<0>(Group::kSettings).setting.key;
        }
        if (constexpr auto shared = detail::SharedMember<Group>(); !shared.empty() && problem.empty()) {
            problem = "two settings share one value, the second is ";
            problem += shared;
        }
        std::apply(
            [&](const auto&... binding) {
                const auto check = [&](const auto& setting) {
                    if (!problem.empty()) {
                        return;
                    }
                    if (!detail::IsKey(setting.key)) {
                        problem = "a key is not in the form area.name: ";
                    } else if (!setting.Accepts(setting.initial)) {
                        problem = "the initial value is out of range: ";
                    }
                    for (size_t i = 0; i < count && problem.empty(); ++i) {
                        if (keys[i] == setting.key) {
                            problem = "two settings share the key ";
                        }
                    }
                    if (!problem.empty()) {
                        problem += setting.key;
                    }
                    keys[count++] = setting.key;
                };
                (check(binding.setting), ...);
            },
            Group::kSettings);
    };
    (check_group(std::type_identity<Groups>{}), ...);
    return problem;
}

// The values of every group. Starts with the initial values.
template <SettingsGroup... Groups>
class SettingValues {
    static_assert(Problem<Groups...>().empty(), Problem<Groups...>());

public:
    constexpr SettingValues() {
        ForEach([](const auto& setting, auto& value) { value = setting.initial; });
    }

    template <class Group>
    constexpr Group& Get() {
        return std::get<Group>(groups_);
    }

    template <class Group>
    constexpr const Group& Get() const {
        return std::get<Group>(groups_);
    }

    // Calls visit(const Setting<T>&, T&) for each setting, in the order of declaration.
    template <class Visit>
    constexpr void ForEach(Visit&& visit) {
        ForEachIn(groups_, visit);
    }

    template <class Visit>
    constexpr void ForEach(Visit&& visit) const {
        ForEachIn(groups_, visit);
    }

private:
    static constexpr void ForEachIn(auto& groups, auto& visit) {
        template for (auto& group : groups) {
            using Group = std::remove_cvref_t<decltype(group)>;
            template for (constexpr auto& binding : Group::kSettings) {
                visit(binding.setting, group.*(binding.member));
            }
        }
    }

    std::tuple<Groups...> groups_{};
};

} // namespace lichii::settings
