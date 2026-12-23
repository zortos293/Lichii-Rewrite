// This file must not compile.
#include "settings/setting.hpp"

using namespace lichii::settings;

struct Group {
    bool first;
    bool second;
    static constexpr std::tuple kSettings{
        Bind(&Group::first, {"test.same", false, Scope::Global, Apply::Now}),
        Bind(&Group::second, {"test.same", false, Scope::Global, Apply::Now}),
    };
};

SettingValues<Group> g_values;
