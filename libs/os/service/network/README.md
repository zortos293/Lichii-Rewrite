# Offline network services

`InstallFamilies` installs `ldn:u` and `bsd:u`. Neither opens host sockets, looks up
interfaces, sends packets or discovers other clients. The loopback address is part
of the guest model only.

Each LDN object has a state, a manual-reset kernel event and, while hosting, a
network with one connected node. Creating the network records the caller's
configuration and generates a new session. A valid history read consumes the
reported changes. Destroying the network, closing its access point or finalizing
clears the network and history. Scanning with room for results returns zero
networks. A station rejects a target without nodes and reports a timeout for an
absent peer, without entering the connected state.

BSD registration takes a process-owned transfer memory handle. The registering
session and its clones share a 128-entry descriptor table. A separate session
can monitor the registered process. IPv4 datagram sockets support local bind,
address readback, send and receive timeouts, and close. Port zero reserves a
free ephemeral port. The service accepts only loopback or wildcard addresses.
Socket errors use guest errno, not the host's. Send, receive, remote connect,
private LDN creation and other unimplemented calls have no transport behind
them. Use strict IPC to get named refusals.

## Verify

```sh
cmake --build --preset linux --target test-libs-os-service-network-offline
ctest --preset linux -R '/network/offline' --output-on-failure
```

The tests send synthetic HIPC requests through `sm:` and the generated
interfaces. They use a mapped arena, handle table and kernel events with a
simulated caller and core set. They construct the transfer memory object, not
the `CreateTransferMemory` SVC. The [guest comparison](../../../../tests/amberlith/README.md)
also requires that SVC before libnx can register its BSD client.

## References

- [ScarletNX network services](https://github.com/scarletnx/ScarletNX/tree/e1ceb819bd2b48d11322bafc7852584c6c0a5c84/src/nx/hle/services/network):
  LDN state transitions, BSD wire values and error conventions, not the host transport.
- [Amberlith service tests](https://github.com/scarletnx/amberlith/blob/21c75b5ff574a4b7c596721ba36cef27c5da12e2/source/tests/t_service.c):
  public IPC requests and expected results, not hardware measurements.
- [libnx LDN layouts](https://github.com/switchbrew/libnx/blob/7644c9b26099aa2d2145bc72a21ee24190e92085/nx/include/switch/services/ldn.h)
  and [BSD initialization](https://github.com/switchbrew/libnx/blob/7644c9b26099aa2d2145bc72a21ee24190e92085/nx/source/services/bsd.c).

Copyright 2017-2018 libnx Authors

Permission to use, copy, modify, and/or distribute this software for any purpose with or without fee is hereby granted, provided that the above copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
