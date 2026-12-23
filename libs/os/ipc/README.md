# Synchronous IPC

Create one `ipc::Runtime` per process. Use `ServiceOptions{.missing = MissingCommands::Refuse}`
in tests. Releases use the default `Succeed` policy. Both paths count missing commands. A
successful fallback or a registry stand-in is not evidence of a working service.

`ServiceRegistry::Open` returns a service object, not a handle. Wrap it in `MakeRef<ipc::Session>`
and use the client's `HandleTable::Add`. Keep the registry alive until the process has stopped
its threads and cleared its handles.

## SVC handoff

Call the same entry point for TLS and user buffers. Omit `buffer` to use TLS, or pass
`ipc::UserBuffer{address, size}`. The dependencies below come from the caller, not the IPC library.

```cpp
return runtime.SendSyncRequest<memory::Pins>(
    client, handle, [&] { return scheduler.AnotherThreadRunning(client); }, buffer);
```

The runtime releases the client's core before processing a request. `Pins` must implement
`Pins(AddressSpace&)` and `Access(address, size, MemoryPermission)` and keep each successful
mapping stable until destruction. The request owns one such set, including the message
buffer. The runtime snapshots the raw arguments. Service buffer views refer to guest memory,
which can change during a call. Do not retain them after returning.

The result of `SendSyncRequest` is the kernel result. On error, the client gets no reply and
the runtime does not overwrite the request. Service errors go in the reply instead. The runtime
holds a completed reply for up to 50 µs while another guest uses the released core. SVC exit
must acquire a core before returning to guest code.

## Sessions and domains

Duplicate handles refer to one session, including its closed state. A control clone creates
an independent session and shares the domain if the source already has one. Copying an object
out of a domain creates a plain session. A domain close releases just that ID. Calls keep the
target and input objects alive without holding a domain lock during service execution.

The runtime allocates copy handles first. On plain sessions, object sessions precede declared
move handles. On domains, IDs follow the raw payload. If allocation or serialization fails,
the runtime closes the new handles and publishes no IDs. It does not undo a service's writes
to mapped memory.

## Checks and sources

`ctest --preset linux-asan -R libs/os/ipc` runs the wire tests, parser fuzzer and the
`ipc_message` port. Its memory, core and service fixtures do not require a CPU or console data.
It exercises the generated service manager as well. It does not test ScarletNX's diagnostic
ring or profiler. Unlike the original tests for oversized replies, it requires the entire
declared message to fit, including the alignment allowance.

- [ScarletNX IPC runtime and tests](https://github.com/scarletnx/ScarletNX/commit/e1ceb819bd2b48d11322bafc7852584c6c0a5c84):
  `src/nx/hle/kernel/ipc.c`, `ipc.h`, `tests/ipc_message.c`.
- [Lichii reply timing](https://github.com/zortos293/lichii/blob/9f36998388aecb8340261bbb98b509fc68fd9cc4/src/core/hle/kernel/k_server_session.cpp#L1240-L1279).
- [Switchbrew IPC marshalling](https://switchbrew.org/wiki/IPC_Marshalling).
