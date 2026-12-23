# Local profiles and default characters

The built-in `Player` account uses [an original JPEG](../acc/player.jpg), a 256×256 lychee
drawn from circles, polygons and an arc. `IProfile::LoadImage` copies at most the caller's
capacity and reports the full size, as in
[ScarletNX](https://github.com/scarletnx/ScarletNX/blob/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/acc.c#L226-L235).
It does not read a host profile or the application's save thumbnail.

The account has no saved Mii. The local database is empty and read-only: opening it or
building characters cannot fill it or mark it updated. The six original templates belong
to the default source, not to the database. The input mask selects the database with bit 0
and defaults with bit 1. Each default element reports source **1**, not the mask **2**.
The character's first 16 bytes are a fresh create ID. The remaining 72 bytes match between
`Get`, `Get1` and `BuildDefault` for the same template.

The [libnx interface](https://github.com/switchbrew/libnx/blob/v4.12.0/nx/include/switch/services/mii.h)
and [Lichii manager](https://github.com/zortos293/lichii/blob/ce9a6ca748bb841702f7b91dbaad85fc187c6cb6/src/core/hle/service/mii/mii_manager.cpp)
describe the layout and source semantics. Packed store data, random generation and editing
are not implemented. Run `ctest --preset linux -R '^tests/os/boot_services$'` after building
`test-tests-os-boot_services` to exercise the strict IPC path with synthetic requests.
