# OS definitions

CMake runs `osgen.py` on the build host. The output appears in `build/<preset>/generated` under
the input's path below `libs/`. Include `os/service/sm/sm.swipc.hpp`, `os/svc/hos.svc.hpp` or
`os/kernel/kernel.results.hpp`. Edit the source definition, not the generated file.

## Add a service

1. In `libs/os/service/<family>`, put the wire definitions in a `.swipc` file. Only shared types
   belong in `service/types.swipc`. Define a type before using it in the same file.
2. Derive the implementation from the generated class. Override every served command, returning
   `os::Result`. Methods receive values, checked buffers and references to objects, not guest
   handles. Fill output references only on success. `os/ipc/service.hpp` defines these types.
3. In the family's `register.hpp`, declare `void Register(ServiceRegistry&)` in
   `lichii::os::service::<family>`. Register each interface's `kInfo` with a factory taking the
   client `Process&`. See `libs/os/service/sm`. Add the source files to that family's
   `lichii_library` target. CMake discovers the family and its registration header automatically.
4. Call `service::InstallFamilies` once per registry before opening services. Give the registry a
   longer lifetime than the processes that use it. An interface without a factory still has its
   command names and reply layouts, but no handlers.

## Wire language

```text
type nn::demo::Name = bytes<8>;
interface nn::demo::IExample is demo:u, demo:s {
    [0] Open(pid, nn::demo::Name name) -> handle<move, session> session;
    @version(23.0.0+) [1] Read(array<u32, 6> values) -> u32 count;
    @todo [2] Query() -> u64 value;
}
```

Raw values are fixed-width integers, floats, one-byte booleans, `bytes<size, alignment>`,
`T[count]` or named `struct` types. Their C++ sizes, alignments and field offsets are checked
at compile time. Commands order raw values by increasing alignment unless marked `@unsorted`.
`pid` requests the kernel's process ID and occupies no raw slot over TIPC. `aruid` requests the
same flag but supplies an applet resource user ID in the raw data.

`buffer<T, attributes, size>` and `array<T, attributes>` go in the argument list. Combine one
direction (1 input, 2 output) with one transfer mode (4 mapped, 8 pointer, 0x20 auto-select).
0x10 fixes a buffer's size. `object<Interface>` names a service object. `handle<copy, kind>`
can go in or out; `handle<move, kind>` can only go out.

The default firmware is 23.0.0. `@version` accepts a single version, a closed range or a
minimum followed by `+`. `@ounce` restricts a command to Switch 2. `@cmif` and `@tipc`
select a protocol. Repeated command IDs must be distinguishable by firmware, protocol or the
word-rounded TIPC input size. Use a different method name for each variant.

`@todo` declares a missing handler; `@stub` explicitly requests a zero response and cannot
return handles or objects. Both count calls by name. `ServiceOptions::missing` selects
`MissingCommands::Refuse` for tests and `MissingCommands::Succeed` for release sessions.
An explicit interface fallback overrides the default for undeclared IDs: `ipc_unknown` refuses,
`quiet_ok` succeeds, and a custom name requires `AnswerUndeclared`.

## Check the layouts

Run `python3 -B tests/os/osgen/layout_test.py`. It compares the IPC and SVC layouts with output
recorded from [ScarletNX](https://github.com/scarletnx/ScarletNX/commit/e1ceb819bd2b48d11322bafc7852584c6c0a5c84)
and checks the diagnostics for all 31 rejected files. `record_scarletnx.py CHECKOUT` rebuilds the
reference tools from that commit. The production definitions also include
[older IPC interfaces](https://github.com/scarletnx/ScarletNX/commit/3e55ae453d8ce31449e508785bdd5f0dd98e35e5).
Layout parity does not establish that the services are implemented or accurate on hardware.
