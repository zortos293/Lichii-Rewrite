# Settings

A setting is declared once. Storage, range checks, the settings pages and the merge of the levels all
read that declaration.

```cpp
struct AudioSettings {
    i32 volume;
    bool muted;

    static constexpr std::tuple kSettings{
        Bind(&AudioSettings::volume, {"audio.volume", 100, 0, 200, Scope::PerGame, Apply::Now}),
        Bind(&AudioSettings::muted, {"audio.muted", false, Scope::Global, Apply::Now}),
    };
};

using AllSettings = SettingValues<AudioSettings, GraphicsSettings>;
```

| Type | Fields between the key and the scope |
|---|---|
| number | initial value, lowest, highest |
| `bool` | initial value |
| `std::string` | initial value |
| enum | initial value, and the stored name of each enumerator, which count up from 0 |

- `Scope::PerGame` settings can also be set for one game. `Scope::Global` ones cannot.
- `Apply` says when a change takes effect: `Now`, `NextGame` or `Restart`.
- A key has the form `area.name`, in lower case.
- `SettingValues` starts with the initial values. `Get<AudioSettings>().volume` reads one, and `ForEach`
  visits every setting with its value.

These mistakes stop the build with a message that names the key: two settings with one key, two
settings for one value, a bad key, an initial value outside its range, and a value in the struct that no
setting describes.
