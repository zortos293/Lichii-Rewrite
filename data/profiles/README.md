# Build-specific settings

`profiles.toml` is the entire shipped catalog. It is empty until a reproducible test on the
rewrite supports a change. The [synthetic example](fixtures/synthetic.toml) is test input only.
Neither file contains executable edits.

## Add a profile

Replace `profile = []` with the first `[[profile]]` record. Append later records to that file.
Use one record per build:

- `title`: the original program ID, as 16 hexadecimal digits.
- `build_id`: all 32 bytes of the main module's original build ID, as 64 hexadecimal digits.
  Neither ID can be zero. Case does not matter. There is no prefix or title-only fallback.
- `evidence`: a public HTTPS link that demonstrates why the settings apply to this build.
  Do not include private logs or game data.
- `credit`: the author or source of the recommendation.
- `[profile.settings]`: at least one quoted `group.name` key with its native TOML value.
  Only per-game settings from [the catalog](../../libs/settings/catalog.hpp) are valid.

Run `cmake --build --preset linux` and `ctest --preset linux -R libs/mods`. The tests parse
the embedded catalog and apply every record through the settings store. Reviewers still need
to check the evidence and attribution.

## Use a profile

The session owner reads `mods::ShippedProfiles()` and passes the result, the user settings
directory and the resolved `mods::Build` to `mods::LoadSettings`. Each call loads a fresh store.
A miss leaves the user's settings unchanged. A malformed matching setting returns a settings
error, not a partially applied store. Apply CLI overrides with `Store::Set` after loading.
Precedence from lowest to highest is default, profile, user global, user per-game, CLI.

The build ID selects recommendations. It does **not** identify compiled code. After legitimate
user edits, call `mods::IdentifyModule` on exactly the final executable bytes that will back
`cpu::CodeImage` before `Create` or `Map`. The result is the SHA-256 digest of those bytes,
including padding inside the span. C3 hashes the same bytes independently and also accounts
for compilation inputs such as ABI and CPU model. A subsequent live edit still needs
`Process::Invalidate`. Computing a digest neither changes guest memory nor flushes a cache.

The implementation uses the repository pins for [toml++](https://github.com/marzer/tomlplusplus)
and [PicoSHA2](https://github.com/okdshin/PicoSHA2).
