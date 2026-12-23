# Tracking guest buffers

G6 handles private, CPU-backed read/write pools. It copies bytes rather than giving Vulkan
ownership of guest pages. One `vk::Buffers` owns a `memory::Tracker`, one mapped `VkBuffer`
per live `PoolId`, and one pending transfer at most. This is a buffer-copy path, not the whole
`Renderer`. See [the GPU contracts](../../../docs/adr/gpu-contracts.md).

## Compose one process

The OS adapter is still needed. `arena.test.hpp` shows how to connect the real U3 and C2
APIs without putting Vulkan in the OS. The owner must serialize these steps:

1. Create U3 with `direct_cpu = true` and an `Options::observer` that outlives the arena.
   Pass `{arena->CpuBase(), address_bits}` and `arena->HostPage()` to `Tracker::Create`.
   This registers with `cpu::fault::RegisterGpu`. A null return, including a registration
   conflict, prevents launch. Never substitute `Base()`.
2. Move the tracker into `vk::Buffers::Create(device, ...)` and connect the resulting
   `memory::MappingObserver` before mapping pools or starting any guest thread. On the
   **same serialized device owner** as `Device::PresentClear`, run all transfers, mapping
   callbacks and teardown. Both paths submit to `Device::GraphicsQueue()`. A fence orders
   device work, not simultaneous host calls to that queue.
3. Pass G2's `Pool::id` and `description.storage` to `Map` with the exact byte span from
   `Pins::Access(address, size, ReadWrite)`. Keep the pins through this call. Reject a missing
   pin, aliases, shared sections, partial host pages, overlapping pools and any mapping
   without exclusive control of its host protections. `Map` checks the span against the CPU
   arena; only the OS adapter can certify permissions and private backing. Do not pass an
   unchecked raw span. The observer protects the mapping lifetime after the pins go away.
4. Quiesce **all** guest execution and host users of the pages before a phase change or
   mapping transaction. In U3 `Begin`, forward each region to `BeginChange`; in `End`, call
   `EndChange(committed)` once. U3 holds its mutex. Do not call it back or wait on an owner
   that needs the mutex. `BeginChange` drains the copy and disarms traps before U3 can
   change access. A commit retires every overlapping pool, even on reprotection. A rollback
   keeps the mapping. Re-pin before mapping a replacement. U3 `Invalidate` evicts CPU code;
   it is not a substitute for the mapping callbacks.
5. On pool finalization, call `Unmap(storage)` before reusing its bytes. Drain guest threads,
   call `EndCpu` and `LandWrites`, disconnect the observer and destroy the buffers **before**
   the arena or device. A replacement surface/device needs a fresh registration and mappings.

## Order access

- Before entering guest code, check `BeginCpu()`. This lands pending transfers and
  write-protects live pools. Run only inside C2's guest boundary. On the first write, the
  callback restores that host page and marks its lock-free dirty bit. It never handles
  reads, execute faults or untracked addresses. After all guest runs stop, call `EndCpu()`
  to restore access and invalidate dirty pages. Faults do not tell us the store width, so
  they invalidate the whole host page. Host writes outside C2, including SVC callbacks,
  must not touch trapped pages.
- For a host read (`WillRead`), drain with `LandWrites()` first. For a host write, check
  `WillWrite(range)` **before** modifying bytes. This drains transfers and invalidates
  exactly the overlapping ranges. Use checked OS access for the actual read or write.
- `Resolve(id, offset, size)` drains previous work and returns the latest generation.
  `Copy` refuses stale ranges, unequal lengths and overlapping copies. It flushes uploaded
  bytes, submits `vkCmdCopyBuffer` and returns without waiting. `LandWrites` waits for the
  fence after the transfer-to-host barrier, invalidates mapped memory and copies just the
  destination bytes back. Resolve the destination again before reuse.
- A driver failure latches `Failure()`. Stop the session on failure, including after a
  mapping callback; do not resume with a missing GPU write. A rejected range alone does
  not poison the device.

## Verify

Run `ctest --preset linux -R 'libs/gpu/(memory|vk/buffer)'` after building. The memory test
uses synthetic host stores inside C2. The Vulkan test runs a synthetic A64 load/store program
through the recompiler and interleaves a presentation with buffer transfers on Xvfb and
lavapipe. To check synchronization with
the validation layer installed, set `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` and
`VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT` for CTest.
