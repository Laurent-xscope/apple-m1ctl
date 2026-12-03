# `com.apple.iokit.IOGPUFamily` — Verified Kernel ABI & Tuning Reference

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.iokit.IOGPUFamily`
- **Target**: macOS 15.7.4 (Apple M1 T8103, arm64e kernelcache kext slice)
- **Image Base**: `0xfffffe00078fc1d0`
- **SHA-256**: `272a014662dabe07dcbdac8deabc8fd145549c98c95f91dbc88fd1dbd2c5c725`

---

## 1. Registered `sysctl` OIDs & Live Wired/Debug Knobs

All `sysctl` OIDs are registered in `__GLOBAL__sub_I_IOGPU.cpp` (`0xfffffe000ae84d14`) via `_sysctl_register_oid` (`0xfffffe0008d0393c`).

- **Permissions**: Every leaf OID has `oid_kind = 0xc0400002` (`CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_WR | CTLFLAG_LOCKED`). **`CTLFLAG_ANYBODY` (`0x10000000`) is NOT set** — all 8 writable `sysctl`s require root (`uid == 0`).
- **Handler**: All 8 leaf OIDs use `_sysctl_handle_int` directly with `oid_arg2 = 0` — there is **no custom sysctl write handler** and **no write-time clamping**.
- **Aliasing**: `debug.iogpu.wired_lwm_mb`, `debug.iogpu.dynamic_lwm`, and `debug.iogpu.wired_limit` alias the exact same kernel globals as `iogpu.wired_lwm_mb`, `iogpu.dynamic_lwm`, and `iogpu.wired_limit_mb`.

| OID Path | Symbol (`struct sysctl_oid`) | `oid_kind` | Backing Global | Addr |
|---|---|---|---|---|
| `debug.iogpu` | `_sysctl__debug_iogpu` | `0xc0400001` (node) | `_sysctl__debug_iogpu_children` | `0xfffffe000c3e1468` |
| `debug.iogpu.wired_lwm_mb` | `_sysctl__debug_iogpu_wired_lwm_mb` | `0xc0400002` (RW int) | `_gIOGPUWiredLowWaterMarkDebugOverrideMB` | `0xfffffe000c3e14b8` |
| `debug.iogpu.dynamic_lwm` | `_sysctl__debug_iogpu_dynamic_lwm` | `0xc0400002` (RW int) | `_gIOGPUDynamicLowWaterMark` | `0xfffffe000c3e1508` |
| `debug.iogpu.wired_limit` | `_sysctl__debug_iogpu_wired_limit` | `0xc0400002` (RW int) | `_gIOGPUWiredLimitOverrideMB[0]` | `0xfffffe000c3e1558` |
| `iogpu` | `_sysctl__iogpu` | `0xc0400001` (node) | `_sysctl__iogpu_children` | `0xfffffe000c3e15a8` |
| `iogpu.wired_lwm_mb` | `_sysctl__iogpu_wired_lwm_mb` | `0xc0400002` (RW int) | `_gIOGPUWiredLowWaterMarkDebugOverrideMB` | `0xfffffe000c3e15f8` |
| `iogpu.dynamic_lwm` | `_sysctl__iogpu_dynamic_lwm` | `0xc0400002` (RW int) | `_gIOGPUDynamicLowWaterMark` | `0xfffffe000c3e1648` |
| `iogpu.wired_limit_mb` | `_sysctl__iogpu_wired_limit_mb` | `0xc0400002` (RW int) | `_gIOGPUWiredLimitOverrideMB[0]` | `0xfffffe000c3e1698` |
| `iogpu.debug_flags` | `_sysctl__iogpu_debug_flags` | `0xc0400002` (RW int) | `_gIOGPUConfigDebugBits` | `0xfffffe000c3e16e8` |
| `iogpu.disable_wired_collector` | `_sysctl__iogpu_disable_wired_collector` | `0xc0400002` (RW int) | `_gIOGPUDisableWiredCollector` | `0xfffffe000c3e1738` |

### 1.1 `iogpu.wired_limit_mb` / `debug.iogpu.wired_limit` (`_gIOGPUWiredLimitOverrideMB[0]`, `0xfffffe000c3e1dc0`)

- **Consumers**:
  - `IOGPU::getMaxWiredSysMemorySize(eIOGPUWiredMemoryType)` (`0xfffffe000ae83808`)
  - `IOGPU::calcMaxGPUPhysicalMemoryInternalBytes(uint64_t)` (`0xfffffe000ae839d8`)
  - `IOGPU::reserve_sysmem_wired(uint64_t, eIOGPUWiredMemoryType)` (`0xfffffe000ae8488c`)
- **Runtime Logic**:
  - If `gIOGPUWiredLimitOverrideMB[type] == 0` (default): uses `*(this + 272 + 8 * type)` initialized in `IOGPU::start()` (`0xfffffe000ae8009c`) via vtable `+0x748` / `+0x750`. Base `IOGPU::calcMaxGPUPhysicalMemoryBytes()` (`0xfffffe000ae83998`) computes `page_align(max(hw.memsize / 3, 64 MB))` (~2730.67 MB on 8 GB M1; `AGXAccelerator` may override).
  - If `gIOGPUWiredLimitOverrideMB[type] != 0`: computes `bytes = ((uint64_t)(uint32_t)val) << 20`, **clamped at `hw.memsize`** (`*(this + 768)` = 8192 MB on 8 GB M1).
  - Note: `gIOGPUWiredLimitOverrideMB` is a 2-element `int[2]` array (`0xfffffe000c3e1dc0` and `0xfffffe000c3e1dc4`); `sysctl` only exposes index `0`. Unless `debugBits & 0x2000` is set at boot, all sysmem wiring uses index `0`.
- **Bounds & 8 GB M1 Safety**:
  - **Upper bound**: Clamped to `hw.memsize` (8192 MB). Negative values cast to `uint32_t` before `<< 20` and clamp to `hw.memsize`.
  - **Lower bound**: None for non-zero values (`1` -> `1 MB`). Values below active GPU working set cause `IOGPU::reserve_sysmem_wired()` to return `false`, triggering `IOGPUScheduler::freeToWireSysMemory()` (`0xfffffe000ae7257c`) LRU eviction or failing allocations with `kIOReturnNoMemory` (`0xe00002be`).
  - **8 GB M1 Guidance**: Raising above ~4096–5120 MB risks kernel wired-memory starvation / Jetsam pressure under heavy Metal/compute workloads. `0` restores the driver default.

### 1.2 `iogpu.wired_lwm_mb` / `debug.iogpu.wired_lwm_mb` (`_gIOGPUWiredLowWaterMarkDebugOverrideMB`, `0xfffffe000c3e1db8`)

- **Consumers**:
  - `IOGPUScheduler::enable_gart_collector()` (`0xfffffe000ae7195c`)
  - `IOGPUScheduler::gart_collector_thread()` (`0xfffffe000ae707bc`)
  - `IOGPUScheduler::gart_wired_cache_size()` (`0xfffffe000ae72840`)
  - `IOGPUScheduler::collectGartWirings()` (`0xfffffe000ae7298c`)
- **Runtime Logic**:
  - Initialized at boot only if `iogpu_wired_lwm_mb` boot-arg is present (`0` otherwise).
  - When `!= 0`: overrides `IOGPUScheduler + 168` (`fGartLowWaterMark`) with `((uint64_t)(uint32_t)val) << 20` bytes in all collector threshold checks and eviction loops.
  - When `== 0`: reverts to `IOGPUScheduler + 168` (dynamic or configured LWM).
- **Bounds & 8 GB M1 Safety**:
  - **UNCLAMPED**: Does **not** clamp against `hw.memsize`. Negative values wrap as `uint32_t` and shift into multi-TB `uint64_t` values, effectively suppressing background GART reclamation until `wired_limit_mb` is hit.

### 1.3 `iogpu.dynamic_lwm` / `debug.iogpu.dynamic_lwm` (`_gIOGPUDynamicLowWaterMark`, `0xfffffe000c3e1dbc`)

- **Initializer / Consumer**: Set to `1` in `IOGPU::start()` (`0xfffffe000ae80100`); consumed in `IOGPUScheduler::enable_gart_collector()` (`0xfffffe000ae7195c`).
- **Runtime Logic** (when `!= 0` and `wired_lwm_mb == 0`):
  On every `enable_gart_collector()` call, queries `IOSurfaceRoot` display footprint `d = fn(fIOSurfaceRoot)` (`0xFFFFFE000B1F5ACC` at `0xfffffe000ae71980`) and `hw_memsize = *(fIOGPU + 768)`:
  ```c
  v5 = min(3 * d, hw_memsize / 6);         // 8 GB M1 cap: 1365.33 MB
  v7 = min(2 * v5, hw_memsize >> 4);       // 8 GB M1 cap: 512 MB
  fGartLowWaterMark = max(v5, v7, 32 MB);  // floor: 0x2000000 (32 MB)
  ```
  - Setting `dynamic_lwm = 0` freezes `fGartLowWaterMark` at its most recent value (or initial `GARTCacheSize` / default `32 MB`).
  - Default `GARTReclaimInterval` is `250 ms`, `GARTReclaimTimeout` is `4` ticks (`1000 ms`) (`IOGPU::start()`, `0xfffffe000ae80e48`–`0xfffffe000ae81030`).

### 1.4 `iogpu.disable_wired_collector` (`_gIOGPUDisableWiredCollector`, `0xfffffe000c3e1dcc`)

- **Consumer**: `IOGPUScheduler::enable_gart_collector()` (`0xfffffe000ae7195c`).
- **Runtime Logic**:
  ```c
  if (total_wired > lwm && ((fIOGPU->fConfig.debugBits & 0x40) | gIOGPUDisableWiredCollector) == 0) {
      if (atomic_load(&fGARTCollectorDisableCount) == 0) {
          // schedule fGARTCollectorThread (250 ms interval)
      }
  }
  ```
  - When non-zero, **stops the background GART wired memory collector timer** from running when `total_wired > lwm`.
  - **Important**: Synchronous on-demand eviction in `IOGPUScheduler::freeToWireSysMemory()` (`0xfffffe000ae7257c`) **still runs** if an allocation hits `wired_limit_mb`.
  - **8 GB M1 Safety**: Safe to toggle live (`0` re-enables). Leaving it `1` permanently allows idle wired GPU buffers to stay pinned up to `wired_limit_mb` (~2.67 GB default), reducing GPU re-wiring latency at the cost of higher idle wired RAM pressure.

### 1.5 `iogpu.debug_flags` (`_gIOGPUConfigDebugBits`, `0xfffffe000c3e1dc8`) & `fConfig.debugBits` (`IOGPU + 0x244`)

> [!IMPORTANT]
> **Critical ABI Split**: At boot, `IOGPU::start()` (`0xfffffe000ae804e0`–`0xfffffe000ae80620`) constructs `this + 0x244` (`fConfig.debugBits`) from boot-args (`iogpu_debug & 0x700714F`, `panic_on_gpu_hang`, `spin_wait_for_gpu`, `gpu_no_zero_fill`) and copies it **once** into `_gIOGPUConfigDebugBits`. Writing `iogpu.debug_flags` via `sysctl` updates **`_gIOGPUConfigDebugBits` ONLY** — it does **NOT** update `this + 0x244` (`fConfig.debugBits`) on the live `IOGPU` instance!

Every bit in the `IOGPU::start()` `iogpu_debug` mask (`0x700714F`):

| Bit | Mask | Boot-arg | Live via `iogpu.debug_flags`? | Storage Checked | Exact Consumer & Behavior |
|---|---|---|---|---|---|
| 0 | `0x00000001` | `spin_wait_for_gpu` / `iogpu_debug` | No (`+0x244`) | `IOGPU + 0x244` | `IOGPUEventMachine::waitForStamp()` (`0xfffffe000ae5d3bc`): busy-spins on `*gpu_stamp` instead of `thread_block`/sleep. |
| 1 | `0x00000002` | `panic_on_gpu_hang` / `iogpu_debug` | No (`+0x244`) | `IOGPU + 0x244` | `IOGPUWorkQueue::restart()` (`0xfffffe000ae6e858` -> `0xfffffe000ae90e64`): panics (`"GPU hang (boot-args contains \"panic_on_gpu_hang=1\")"`) on GPU hang instead of restarting. |
| 2 | `0x00000004` | `gpu_no_zero_fill` / `iogpu_debug` | No (`+0x244`) | `IOGPU + 0x244` | `IOGPUResource::init()` (`0xfffffe000ae64a7c`): skips setting `0x10000` (zero-fill flag) on resource flags. Force-cleared in `IOGPU::start()` if `(*(this + 570) & 0x20) != 0`. |
| 3 | `0x00000008` | `iogpu_debug` | No (`+0x244`) | `IOGPU + 0x244` | `IOGPUDeviceUserClient::s_new_command_queue()` (`0xfffffe000ae571d4`): when queue count exceeds `*(IOGPU + 656)`, fails creation with `0xe0078001` if bit 3 is set (otherwise logs only). |
| 6 | `0x00000040` | `iogpu_debug` | No (`+0x244`) | `IOGPU + 0x244` | `IOGPUScheduler::enable_gart_collector()` (`0xfffffe000ae7195c`): disables GART wired collector (OR'd with `gIOGPUDisableWiredCollector`). |
| 8 | `0x00000100` | `iogpu_debug` | No (`+0x245` bit 0) | `IOGPU + 0x245` | `IOGPU::emitFirstFlushEvents()` (`0xfffffe000ae8472c`): calls `IOGPU::traceAllResources()` directly synchronously on first flush instead of signaling interrupt event source. |
| 12 | `0x00001000` | `iogpu_debug` | No (`+0x245` bit 4) | Passed in `fConfig` | Allowed by `0x700714F` mask in `IOGPU::start()`; no direct consumer inside `IOGPUFamily` (exposed to vendor subclass e.g. `AGXAccelerator`). |
| 13 | `0x00002000` | `iogpu_debug` | No (`+0x245` bit 5) | `IOGPU + 0x245` | `IOGPUSysMemory::wire()` (`0xfffffe000ae8f2e0`), `unwire()` (`0xfffffe000ae8f710`), `IOGPUScheduler::freeToWireMemory()` (`0xfffffe000ae7248c`), `freeToWireSysMemory()` (`0xfffffe000ae7257c`): splits wired sysmem accounting into two pools (`type = flags & 1`) instead of pooling all under `type = 0`. |
| 14 | `0x00004000` | `iogpu_debug` | **YES** (`_gIOGPUConfigDebugBits` byte 1 `0x40`) | `byte_FFFFFE000C3E1DC9` | `_ioGPUErrorGetBadObject()` (`0xfffffe000ae53ec0`): panics (`"trying to get apparently bogus resource handle %d"`) when a bogus resource handle is resolved. **Only live consumer of `iogpu.debug_flags` in `IOGPUFamily`!** |
| 24 | `0x01000000` | `iogpu_debug` | No (`+0x247` bit 0) | Passed in `fConfig` | Allowed by `0x700714F` mask in `IOGPU::start()`; no direct consumer inside `IOGPUFamily` (subclass-consumed). |
| 25 | `0x02000000` | `iogpu_debug` | No (`+0x247` bit 1) | Passed in `fConfig` | Allowed by `0x700714F` mask in `IOGPU::start()`; no direct consumer inside `IOGPUFamily` (subclass-consumed). |
| 26 | `0x04000000` | `iogpu_debug` | No (`+0x247` bit 2) | `IOGPU + 0x247` | `IOGPUCommandQueue::submit_command_buffer()` (`0xfffffe000ae85c64`) & `submit_command_buffers()` (`0xfffffe000ae8590c`): when set, suppresses per-buffer `kick_scheduler()` and calls `IOGPUScheduler::flush_scheduler(scheduler, 0)` once after the entire batch. |

---

## 2. Boot-Args (`PE_parse_boot_argn`) & `PE_i_can_has_debugger` Gates

There are **7** `PE_parse_boot_argn` (`0xfffffe0008feea4c`) calls in `IOGPUFamily` (all inside `IOGPU::start()` at `0xfffffe000ae8009c`), and **0** `PE_parse_boot_arg_str` calls.

### 2.1 `RELEASE`-Active Boot-Args (All 7 parsed unconditionally)

| Boot-arg | Call Site | Effect |
|---|---|---|
| `iogpu_debug` | `0xfffffe000ae80504` | ORs `val & 0x700714F` into `fConfig.debugBits` (`IOGPU + 0x244`) and `_gIOGPUConfigDebugBits`. |
| `wq_stall_panic_seconds` | `0xfffffe000ae80540` | Overrides `*(IOGPU + 692)` (`0x2b4`). When `!= 0`, `IOGPUWorkQueue::addCommandToTail_slow()` (`0xfffffe000ae6e594`) panics if ring-full stall exceeds N seconds. |
| `panic_on_gpu_hang` | `0xfffffe000ae80564` | If `!= 0`, sets bit 1 (`0x2`) in `fConfig.debugBits` (panic on GPU hang in `IOGPUWorkQueue::restart()`). |
| `spin_wait_for_gpu` | `0xfffffe000ae80594` | If `!= 0`, sets bit 0 (`0x1`) in `fConfig.debugBits` (busy-spin in `IOGPUEventMachine::waitForStamp()`). |
| `gpu_no_zero_fill` | `0xfffffe000ae805c4` | If `!= 0`, sets bit 2 (`0x4`) in `fConfig.debugBits` (unless cleared by `*(IOGPU + 570) & 0x20`). |
| `iogpu_pagingoff_timeout` | `0xfffffe000ae805f4` | Sets `*(IOGPU + 696)` (`0x2b8`). In `IOGPU::systemPagingOff()` (`0xfffffe000ae84bdc`), overrides default 30 s sleep timeout **and** enables panic on timeout (`0xfffffe000ae912c4`). |
| `iogpu_wired_lwm_mb` | `0xfffffe000ae80d44` | Sets `_gIOGPUWiredLowWaterMarkDebugOverrideMB` and initial LWM `val << 20` bytes (overrides `GARTCacheSize`). |

### 2.2 `PE_i_can_has_debugger`-Gated Behavior (`0xfffffe0008ff0d24`)

1. `IOGPU::initializeConfigStructure()` (`0xfffffe000ae7ff54`): If `PE_i_can_has_debugger(0) != 0`, defaults `wq_stall_panic_seconds` (`IOGPU + 692`) to `60` seconds; on `RELEASE` (`0`), defaults to `0` (no stall panic unless `wq_stall_panic_seconds` boot-arg is set).
2. `IOGPUEventMachine::waitForStamp()` (`0xfffffe000ae5d490`): If `PE_i_can_has_debugger(0) != 0` and a 1-second stamp wait times out while all submitted stamps are already finished, triggers `testAllStampsUnlocked` / assert panic (`IOGPUEventMachine.cpp:193`).

*(Note: `IOGPU::start()` at `0xfffffe000ae800ec` also calls `0xFFFFFE0008CA4AC4(16)` and stores `ret == 0` in `*(IOGPU + 788)` (`0x314`), which gates `com.apple.private.ggdsw.ParavirtualizedGraphics` and `com.apple.private.ggdsw.GPUProcessProtectedContent` entitlement checks in `IOGPUWorkQueue::init()` at `0xfffffe000ae6d79c`.)*

---

## 3. IORegistry Properties (`setProperties` / `getProperty`) & Entitlement Gates

### 3.1 `setProperties` Support

- **`IOGPU::setProperties`**: **Not overridden** in `IOGPUFamily` (verified across `__ZTV5IOGPU` `0xfffffe000830dcb0..0x830e4e8` and global text search). Inherited from `IOAccelerator` / `IOService`.
- **`IOGPUDevice` / `IOGPUCommandQueue`**: Inherit from `IOGPUObject` (`OSObject`), **not** `IOService` — neither implements `setProperties`.

### 3.2 Properties Read/Written by `IOGPUFamily`

- **Read via `getProperty` in `IOGPU::start()` (`0xfffffe000ae8009c`)** (from Info.plist / provider / `AGXAccelerator` registry dictionary):
  - `"model"` (`OSData` on provider)
  - `"GARTCacheSize"` (`OSNumber`, bytes — overrides initial LWM `32 MB` / `8 MB`, before `iogpu_wired_lwm_mb`)
  - `"GARTReclaimInterval"` (`OSNumber`, ms — default `250` ms)
  - `"GARTReclaimTimeout"` (`OSNumber`, ms — divided by `GARTReclaimInterval` for `fGartCollectorAgeThreshold`; default `4` ticks = `1000` ms)
- **Read in `IOGPUCommandQueue::updatePriority()` (`0xfffffe000ae85b98`)**:
  - `"foreground"` via `0xFFFFFE0008F71B58(fGPUTask->task, "foreground")`: when returning `0xe00002c1` (`-536870207`, non-foreground), switches active priority from `priority` (`+1092`) to `background_priority` (`+1096`) and sets `*(this + 1312) = 6` if `priority == 3`.
- **Written via `setProperty`**: `"KDebugVersion"` (`0x100000000`), `"API"` (via `IOGPUDeviceUserClient` selector 7), `"CommandQueueCount"`, `"CommandQueueCountMax"`, `"surfaceType"`.

### 3.3 Entitlement Gates

| Entitlement | Where Checked | Effect |
|---|---|---|
| `com.apple.private.agx.rt-priority-spi` | `IOGPUDevice::init()` (`0xfffffe000ae75b80`) -> `*(device + 248) & 1` | Required to set `MTLGPUPriorityRealTime` (`5`) in `IOGPUCommandQueue::set_priority_and_background()` (`0xfffffe000ae85fa0`); without it, silently downgraded to `MTLGPUPriorityHigh` (`0`). |
| `com.apple.private.gpu-restricted` | `IOGPUDevice::isRestrictedClient()` (`0xfffffe000ae7663c`) | Switches `IOGPUDeviceUserClient` dispatch from `sDeviceMethods` to `sDeviceMethodsRestricted` (`0xfffffe0008306d20`), blocking selectors `26` and `32–59` (except `40`) with `s_restricted`. |
| `com.apple.private.iogpu.disable_wired_collector` | `IOGPUDevice::create_device_assertion()` (`0xfffffe000ae79280`) | Required for selector `59` (`assertionType == 1`), which increments `fGARTCollectorDisableCount`. |
| `com.apple.private.ioaccelmemoryinfo` | `IOGPUMemoryInfoUserClient::s_allowed_to_gather()` (`0xfffffe000ae8c8f0`) | Required for all 3 selectors (`0, 1, 2`) on `IOGPUMemoryInfoUserClient` (type `0x21`). |
| `com.apple.private.hid.client.event-monitor` / `...ParavirtualizedGraphics` / `...GPUProcessProtectedContent` | `IOGPUWorkQueue::init()` (`0xfffffe000ae6d79c`, first two ROT-47 obfuscated) | Sets `*(device + 64) |= 2` (protected/privileged workqueue capability). |

---

## 4. `IOUserClient` `externalMethod` Selectors (Performance, Priority, Residency)

`IOGPU::newUserClient()` (`0xfffffe000ae82614`) dispatches 4 user client types:
- Type `5` -> `IOGPUDeviceUserClient` (`sDeviceMethods` at `0xfffffe0008306780`, 60 selectors `0..59`; `sDeviceMethodsRestricted` at `0xfffffe0008306d20`)
- Type `7` -> `IOGPUGLDrawableUserClient` (`sMethodDispatch` at `0xfffffe0008305110`, selectors `0..5`)
- Type `0x20` (32) -> `IOGPUSurfaceMTL` (`sSurfaceMethods` at `0xfffffe00083081b8`, selectors `0..11`)
- Type `0x21` (33) -> `IOGPUMemoryInfoUserClient` (`gather_dispatch` at `0xfffffe000830f630`, selectors `0..2`)

### 4.1 `IOGPUDeviceUserClient` (Type `5`) Key Selectors

| Sel | Method | Args (scalar/struct) | Restricted? | Behavior |
|---|---|---|---|---|
| `8` | `s_new_command_queue` (`0xfffffe000ae571d4`) | in(0, 1032), out(0, 16) | No | Creates `IOGPUCommandQueue`; checks queue limit (`debugBits & 8` enforces `0xe0078001`). Initial priority=`1` (Normal), bg=`2`, QoS=`0..4` (`a4+1024`). |
| `13` | `s_set_resource_purgeable` (`0xfffffe000ae57774` -> `0xfffffe000ae775ec`) | in(2, 0), out(1, 0) | No | Memory residency / purgeability (`a3` in `1..6`): `5` calls `IOGPUMemory::prepareMemory()` + `completeMemory()` (make resident); `6` calls `evict()` / `try_evict()` (GroupMemory). |
| `26` | `s_get_memory_data` (`0xfffffe000ae57864`) | in(0, 0), out(0, 48) | **Yes** | Queries per-device `IOGPUMemoryData` (`0xfffffe000ae77188`). |
| `30` | `s_submit_command_buffers` (`0xfffffe000ae5795c`) | in(4, var), out(0, 0) | No | Submits batch to `IOGPUCommandQueue::submit_command_buffers()`; calls `updatePriority()`, honors `debugBits & 0x04000000` (batch-end `flush_scheduler` vs per-buffer `kick_scheduler`). |
| `31` | `s_set_priority_and_background` (`0xfffffe000ae57c0c` -> `0xfffffe000ae85fa0`) | in(1, 12), out(1, 0) | No | Sets `priority` (`0`=High, `1`=Normal, `2`=Low, `3`->`2` in `updatePriority`, `4`, `5`=RealTime requiring `com.apple.private.agx.rt-priority-spi`) & `background_priority` (`2` or `3`). Returns effective priority. |
| `32` | `s_set_quality_of_service` (`0xfffffe000ae57cb8` -> `0xfffffe000ae860c4`) | in(1, 4), out(0, 0) | **Yes** | Sets `qos_level` (`0..4`) on queue (`+0x450`). `IOGPUCommandQueue::isOpportunisticWorkload()` (`0xfffffe000ae860dc`) returns `true` when `effective_priority == 2` or `(effective_priority == 1 && qos_level == 4)`. |
| `37` | `s_set_display_params_for_gpu` (`0xfffffe000ae57fd4`) | in(2, 0), out(0, 0) | **Yes** | Calls virtual `set_display_params_for_gpu()` (`0xfffffe000ae59e58` returns `0xe00002c7` `kIOReturnUnsupported` in base `IOGPUDeviceUserClient`). |
| `38`/`39` | `s_set_app_gpu_role` / `s_get_app_gpu_role` (`0xfffffe000ae58010` / `0x8054`) | in(2,0)/in(1,0), out(0,0)/(1,0) | **Yes** | Virtual `IOGPUDevice::{set,get}_app_gpu_role` (`0xfffffe000ae78690`/`0x86a0` return `0xe00002c7` in base; subclass hook). |
| `57`/`58` | `s_group_add_resources` / `s_group_remove_resources` (`0xfffffe000ae58f2c` / `0x90fc`) | in(2, var), out(0, 0) | **Yes** | Adds/removes resources in `IOGPUGroupMemory` residency group. |
| `59` | `s_create_device_assertion` (`0xfffffe000ae592cc` -> `0xfffffe000ae7924c`) | in(2, 0), out(1, 0) | **Yes** | With `scalar[0]=1, scalar[1]=0` & `com.apple.private.iogpu.disable_wired_collector`, instantiates `IOGPUDeviceAssertion` (`0xfffffe000ae6d428`) and increments `fGARTCollectorDisableCount` until device/client closes. |

### 4.2 `IOGPUMemoryInfoUserClient` (Type `0x21` = 33) Selectors

All 3 selectors (`0xfffffe000830f630`) gate on `IOGPUMemoryInfoUserClient::s_allowed_to_gather()` (`com.apple.private.ioaccelmemoryinfo`):
- `0`: `s_gather_memory_data` (`0xfffffe000ae8c690`) — enumerates GPU allocations (`IOGPU::createAllocationList`).
- `1`: `s_gather_memory_data_totals` (`0xfffffe000ae8c7f0`) — returns 112-byte `IOAccelMemoryInfoAllocTotals`.
- `2`: `s_purge_all_vid_memory` (`0xfffffe000ae8c868`) — calls `IOGPUScheduler::unwireAllSysMemory()` (`0xfffffe000ae72bb0`) to immediately unwire/evict all eligible sysmem allocations.
