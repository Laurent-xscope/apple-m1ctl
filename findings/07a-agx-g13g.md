# `com.apple.AGXG13G` (macOS 15.7.4, Apple M1 T8103 GPU) — Power, Perf & ABI Analysis

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.AGXG13G` (kernelcache-extracted ARM64e Mach-O; C++ symbols intact)
- **Fileset fixup base**: `0xfffffe0007004000` (kext `__text` starts at `0xfffffe0009076800`)
- **Active M1 accelerator subclasses**: `AGXAccelerator` -> `AGXFamilyAccelerator` -> `AGXAcceleratorG13` -> `AGXAcceleratorG13G_A0` / `AGXAcceleratorG13G_B0` (`"Apple M1"`, `AGXFirmwareKextG13RTBuddy`).

---

## 1. Boot Arguments (`PE_parse_boot_argn` / `PE_parse_boot_arg_str` / `PE_i_can_has_debugger`)

**None in `com.apple.AGXG13G`.**

- Full enumeration of all 924 imports in the IDB confirms **zero** imports of `_PE_parse_boot_argn`, `_PE_parse_boot_arg_str`, or `_PE_i_can_has_debugger`.
- The only `PE_*` import is `_PE_enter_debugger` (`0xfffffe000c31cdb8`, unreferenced in `__text`).
- **Release vs. disabled/stubbed knobs inside `com.apple.AGXG13G`**: Rather than runtime `PE_i_can_has_debugger()` branches, `RELEASE`-disabled knobs are compiled out or stubbed directly:
  - `kAGXPropertySetters[8]` (`"SetQoSKnob"`, `0xfffffe0007d932b0`) has its disabled-in-release byte at `+0x18 == 1`; `AGXAccelerator::setProperties` drops the result and forwards to `IOGPU::setProperties`.
  - `AGXAccelerator::setPropertyNoiseSuppressionGPUIdlePowerOffState` (`0xfffffe00090f8eb4`) returns `0xe00002c7` (`kIOReturnUnsupported`).
  - `AGXDeviceUserClient::{create,destroy}DeadlineProfile` (`0xfffffe00090aff40`, `0xfffffe00090aff30`) return `0xe00002c7` (`kIOReturnUnsupported`).
  - `AGXArmFirmware::updateDPEPPT` (`0xfffffe00090cbd48`) and `AGXArmFirmware::updateFwUtilPerfMonitorConfig` (`0xfffffe00090cb7c8`, reading `"SetFabPStateThreshold"` / `"SetFabPStateStepSize"`) have no live callers (`AGXFirmware::updateDPEPPT` at `0xfffffe00090b6308` returns `0xe00002c7`), and `AGXAccelerator::setPropertyDefaultQoSThresholds` (`0xfffffe0009095b18`) / `AGXAcceleratorG13::setPropertyQoSMode` (`0xfffffe00090efa74`) have zero references from `setProperties`.

---

## 2. `sysctl` OIDs (`sysctl_register_oid`)

**None.** Zero imports of `_sysctl_register_oid` or `_sysctl_unregister_oid`.

---

## 3. `setProperties`, Platform Functions, and DeviceTree / IORegistry Knobs

### 3.1 `AGXAccelerator::setProperties` (`0xfffffe0009090984`)

- **Class hierarchy**: Only `AGXAccelerator::setProperties(OSObject *)` is defined; `AGXFamilyAccelerator` / `AGXAcceleratorG13*` inherit it. Unmatched dictionaries (and `"SetQoSKnob"`) fall back to `IOGPU::setProperties` (`__ZTV5IOGPU` slot `102`).
- **Privilege / entitlement gate**: **No** `clientHasPrivilege` or `IOTaskHasEntitlement` check inside `AGXAccelerator::setProperties` itself — access relies on IOKit's standard `IORegistryEntrySetCFProperties` root / registry-write privilege gate.
- **Type requirement**: Top-level object must be an `OSDictionary` (`0xe00002c2` `kIOReturnBadArgument` otherwise). Dispatch checks `kAGXPropertySetters` (`0xfffffe0007d931b0`, 9 × 32-byte entries: `+0x00` key, `+0x08` handler, `+0x18` disabled-in-release flag, `+0x1c` lock flag acquiring `*((_QWORD *)this + 8081)`):

| # | Property Key (`a2` dict) | Handler VA | Release Status | Expected Value Types | Exact Runtime Effect |
|---|---|---|---|---|---|
| 0 | `"SetMaxGPUUtilization"` | `0xfffffe00090956fc` | **ACTIVE** | `a3` (`SetMaxGPUUtilization`): `OSBoolean`; `a2["Target"]`: `OSNumber` (`0..100`) | Computes `mW = (gpu_device_max_power * Target) / 100` using `*(this + 63944)` and calls `AGXFirmware::updatePowerInterfaceTarget(fw, 0, mW, 0)` (`0xfffffe00090bbd38`). Writes `*(fw_shmem + 116) = mW` and invokes `0xfffffe0008f8c148` with percentage `/ 10`. Returns `0xe00002d8` if `fw == nullptr`. |
| 1 | `"SetMaxGPUAbsolutePower"` | `0xfffffe0009095810` | **ACTIVE** | `a3`: `OSBoolean`; `a2["AbsoluteTarget"]`: `OSNumber` (mW) | Calls `AGXFirmware::updatePowerInterfaceTarget(fw, 0, AbsoluteTarget, 0)` (`0xfffffe00090bbd38`), capping GPU power budget in mW via `*(fw_shmem + 116)` and `0xfffffe0008f8c148`. |
| 2 | `"SetLifetimeServoFastDieTemperatureTarget"` | `0xfffffe0009095900` | **ACTIVE** (unless `*(byte*)(this+1549) & 0x20`, else `0xe00002c7`) | `a3`: `OSNumber` | Calls `fw->vtable[+1016]` -> `AGXArmFirmware::updateLifetimeServoTempTarget` (`0xfffffe00090dc428`): clamps `val` against `*(accel + 62948)`, writes `*(accel + 62940)` and `*(fw_power_buf + 168/172)`, sets enable flag `*(fw_power_buf + 164) = 1`. (`AGXFirmware` base returns `0xe00002c7`.) |
| 3 | `"LifetimeServoFastDieTemperatureTarget"` | `0xfffffe0009095900` | **ACTIVE** (same guard as #2) | `a3`: `OSNumber` | Alias for entry #2 (`AGXAccelerator::setPropertyLifetimeServoFastDieTemperatureTarget`). |
| 4 | `"SetCLTMPerfMax"` | `0xfffffe00090959e4` | **ACTIVE** | `a3`: `OSBoolean`; `a2["PerfMaxTarget"]`: `OSNumber` (`<= 0x10000`, Q16.16 fraction) | Calls `AGXFirmware::updatePowerInterfaceTarget(fw, 1, PerfMaxTarget, 0)`. Interpolates frequency fraction into `perf_state * 100` (clamped `>= fw+2664` base/min P-state) and writes `*(fw_shmem + 120)`. |
| 5 | `"SetCLPCDeadlineControlEffort"` | `0xfffffe0009095adc` | **ACTIVE** | `a3`: `OSNumber` (`<= 0x10000`, Q16.16) | Calls `fw->vtable[+2496]` -> `AGXArmFirmware::updateCLPCDeadlineInterfaceCE` (`0xfffffe00090cbc64`) -> `AGXArmFirmware::setCLPCDeadlineControlEffort` (`0xfffffe00090ca99c`): writes `*(fw + 6708)` and `*(fw_shmem + 212)`. |
| 6 | `"SetNoiseSuppressionGPUIdlePoweroffState"` | `0xfffffe0009090d74` -> `0xfffffe00090f8eb4` | **DISABLED (`kIOReturnUnsupported`)** | (locked via `this+8081`) | On `AGXAcceleratorG13*`, `0xfffffe00090f8eb4` unconditionally returns `0xe00002c7`. |
| 7 | `"SetDefaultQoSTargets"` | `0xfffffe0009090d40` -> `0xfffffe00090ef8f4` | **GATED BY CHECKSUM** (locked via `this+8081`) | `a3`: `OSBoolean`; `a2["Targets"]`: `OSNumber` (`uint64_t`) | Checks `(uint8_t)sum_of_all_8_bytes(Targets) == *((_DWORD *)this + 25030)` (`+0x18718`); if matched, calls `AGXArmFirmware::setDefaultQoSTargets` (`0xfffffe00090dc8cc`), sending FW device-control command `23`. Fails with `0xe00002c2` on checksum mismatch. |
| 8 | `"SetQoSKnob"` | `0xfffffe0009095c50` (`+0x18 == 1`) | **DISABLED IN RELEASE** | `OSNumber` + 4 `CtrlRegister*` keys | Flagged disabled (`+0x18 = 1`). `AGXAccelerator::setProperties` (`0xfffffe0009090cb0`) discards lookup result and chains to `IOGPU::setProperties`. |

Note: `AGXFirmware::updatePowerInterfaceTarget` (`0xfffffe00090bbd38`) checks an interface-enable byte `*((_BYTE *)fw + 2684 + 12*ifIdx)` (`0x1` set in `AGXFirmware::setupConfig` / `AGXArmFirmware::setupConfig` for interfaces `0..4`); if `0`, the override is ignored and the stored default at `*(fw + 2688 + 12*ifIdx)` is used instead.

### 3.2 `callPlatformFunction` Kernel-to-Kernel Knobs

- **`gPPMSetBudgetFunctionKey`** (`AGXAcceleratorG13G_B0::callPlatformFunction`, `0xfffffe00090fa47c`): Requires `AGXPeakPowerManager` registered with `ApplePPM` (`*(ppm + 24) == 1`). `a5 != nullptr` updates average-power controller (`fw->vtable[+2584]` -> `AGXArmFirmware::setPPMControllerTarget` at `0xfffffe00090caa3c`, writing `*(fw_shmem + 268)` in mW and calling `0xfffffe0008f8c148`); `a7 != nullptr` calls `updatePowerInterfaceTarget(fw, 2, *a7, 0)` (writes `*(fw_shmem + 124)` P-state cap in `[0..0x10000]`).
- **`gAGXSetBudgetFunctionKey`** (`AGXFamilyAccelerator::callPlatformFunction`, `0xfffffe00090b4de8`): Accepts array of `{type, target, arg2}` records: `type=1` -> `updatePowerInterfaceTarget(fw, 0, target, arg2)` (max power mW); `type=2` -> `setPPMControllerTarget` (requires PPM attached); `type=3` -> `updatePowerInterfaceTarget(fw, 2, target, arg2)` (requires PPM attached).
- **`gAGXSetGameModeKey`** (`AGXAccelerator::callPlatformFunction`, `0xfffffe0009084f1c`): Calls `this->vtable[+3136](this, a4 != nullptr)`.
- **`gAGXGetFilteredGPUPowerFunctionKey`** (`0xfffffe0009084f1c`): Read-only query returning filtered GPU power values from `*(fw + 2160)`.

### 3.3 DeviceTree Boot/Config Properties vs. Read-Only IORegistry Properties

- **Idle timeouts & keepalive (DeviceTree `OSData`, read in `AGXArmFirmware::setupConfig` `0xfffffe00090e48b4` & `AGXAccelerator::configureDevice`)**:
  - `"gpu-idle-off-delay-ms"` (default `2` ms -> `*(fw + 7484)` -> `*(fw_shmem + 2468)`)
  - `"gpu-fender-idle-off-delay-ms"` (default `40` ms -> `*(fw + 7496)` -> `*(fw_shmem + 2472)`)
  - `"gpu-power-sample-period"` (default `5` -> `*(fw + 7508)`), `"gpu-keepalive-off-mode-threshold"`, `"gpu-keepalive-perf-mode-threshold"`
  - Smart idle-off DT properties (`AGXAccelerator::configureDevice`): `"gpu-idleoff-fi-hit"`, `"gpu-idleoff-fi-miss"`, `"gpu-idleoff-fn-miss"`, `"gpu-idleoff-high-conf"`, `"gpu-idleoff-min_conf"`, `"gpu-idleoff-nei-hit"`, `"gpu-idleoff-prob-init-val"`, `"gpu-idleoff-reset-iter"`, `"gpu-idleoff-standby-timer"`.
- **Power/DVFS/CLPC/SE DT properties (`AGXFirmware::setupConfig` `0xfffffe00090bf4bc`, `AGXArmFirmware::setupConfig` `0xfffffe00090e48b4`, `AGXAccelerator::populatePerfStateInfo` `0xfffffe000908cae4`)**:
  - `"afr-perf-states"`, `"perf-states"`, `"perf-states-sram"`, `"perf-state-table-count"`, `"cs-perf-states"`
  - `"gpu-device-max-power"` / `"gpu-max-power"`, `"gpu-perf-base-pstate"`, `"gpu-pwr-min-duty-cycle"`, `"gpu-pwr-{integral-gain,integral-min-clamp,proportional-gain}"`, `"gpu-perf-{filter-time-constant,filter-time-constant2,filter-drop-threshold,integral-gain,integral-gain2,integral-min-clamp,proportional-gain,proportional-gain2,limiter-filter-time-constant,boost-ce-step,reset-iters}"`
  - `"gpu-power-zone-target-{0..4}"`, `"gpu-power-zone-target-offset-{0..4}"`, `"gpu-power-zone-filter-tc-{0..4}"`, `"gpu-avg-power-{min-duty-cycle,target-filter-tc,filter-tc-ms,input-filter-tc,ki,ki-only,kp}"`, `"gpu-fast-die0-{prop-tgt-delta,proportional-gain,integral-gain}"`, `"gpu-ppm-{kp,ki}"`, `"gpu-se-*"`.
- **Throttlers (`HWPI` / `IVDM` / `DPE`)**:
  - `"Throttle Counter HWPI "`, `"Throttle Counter IVDM "`, `"IVDM: Min Active Throttle Percent"`, `"IVDM: Max Throttle Percent       "` are **read-only IOReporting counters** registered in `AGXStatistics::initIOReporting` (`0xfffffe0009123c40..0xfffffe0009123ce4`). `"DFender IVDM Regs"` and `"ThrottleStateCounters"` are MMIO register mappings in `AGXAccelerator::configureDevice` (`0xfffffe00090823d4`). DPE budget updates (`AGXArmFirmware::updateDPEPPT` / `"SetDPEBudget"`) are not exposed to `setProperties` or `IOUserClient`.
- **Parameter buffer properties**:
  - `"AGXParameterBufferMaxSize"`, `"AGXParameterBufferMaxSizeEverMemless"`, and `"AGXParameterBufferMaxSizeNeverMemless"` are **read-only IORegistry outputs** published via `IOService::setProperty` in `AGXParameterManagement::init` (`0xfffffe000910b584..0xfffffe000910b624`), computed from `AGXCommandQueuePMConfig::init` (`0xfffffe000910be10`) and `AGXAccelerator::halGetDefaultParameterBufferSize{Min,Max}` (`0xfffffe00090f9090`, `0xfffffe00090f9014`; both `*Override` hooks at `0xfffffe00090f8fc0`/`0xfffffe00090f8fcc` return `0`).

---

## 4. `IOUserClient` / `externalMethod` Selectors & Entitlement Gates

`AGXAccelerator::newDeviceUserClient` (`0xfffffe0009080c08`) creates `AGXDeviceUserClient` (`__ZTV19AGXDeviceUserClient` at `0xfffffe0007d951a8`).

- `AGXDeviceUserClient::externalMethod` (`0xfffffe00090b1068`) intercepts selectors **`263`** (`0x107`) and **`264`** (`0x108`) directly using `IOExternalMethodDispatch` structs at `0xfffffe0007d95fe8`, and delegates all other selectors to `IOGPUDeviceUserClient::externalMethod` -> `AGXDeviceUserClient::getTargetAndMethodForIndex` (`0xfffffe00090af9f0`) -> `kAGXDeviceMethods` (`0xfffffe0007d95cb8`, selectors `256..272`; `< 256` or `> 272` fall back to `IOGPUDeviceUserClient[304]`):

| Selector | Method & VA | Gate / Privilege Check | Effect (Perf / Power / P-State / Scheduler) |
|---|---|---|---|
| `256` (`0x100`) | `getDeviceConfig` (`0xfffffe00090b0ec8` -> `0xfffffe00090af8a4`) | None | Copies 136-byte `AGXGPUCoreConfig` (core mask, chip info). |
| `257..260` | `get{Device,Driver,Verbosity,FrameDump}Info` (`0xfffffe00090af814`..`0xfffffe00090af6d8`) | None | Read-only device/driver/telemetry info structs. |
| `261` (`0x105`) | `performanceCounterSamplerControl` (`0xfffffe00090b0474`) | `op == 12`: none (returns serialized `CoreConfig`); other ops: `doesEntitlementExist("com.apple.private.agx.performance-spi")` **AND** `csproc_get_platform_binary(proc_find(pid)) != 0` | Hardware performance counter sampler control (`op 0..12`). |
| `262` (`0x106`) | `getSettingsFromKMD` (`0xfffffe00090b0440` -> `0xfffffe00090af6cc`) | None | Stub returning `0` (writes nothing). |
| `263` (`0x107`) | `s_set_device_notification_port` (`0xfffffe00090b120c`) | None | Registers Mach notification port (`scalarIn=0, structIn=0`). |
| `264` (`0x108`) | `s_set_command_queue_config` (`0xfffffe00090b10b0`) | Bit `36` (`0x1000000000`): `IOTaskHasEntitlement(..., "com.apple.private.agx.performance-spi")` | `scalarIn=2`: `[0]=queueID`, `[1]=flags`. Low 32b sets queue workqueue/priority index (`*(q+1988)`); bits `32..35` set queue flags (`q+1993..1996`); bit `36` (entitled) sets `*(pmConfig+37)=1`, selecting the privileged high-limit parameter buffer size in `AGXParameterManagement::init` (`0xfffffe000910ac28`). |
| `265` (`0x109`) | `consistentPerfStateControl` (`0xfffffe00090aff84`) | `doesEntitlementExist("com.apple.private.agx.performance-spi")` **AND** `csproc_get_platform_binary != 0` (else `0xe00002c1`) | `structIn=8, structOut=8`: `op=0` acquire/release exclusive consistent-perf-state ownership (`accel+64712`, blocked `0xe00002cc` if perf-state refcount `accel+64728 != 0`); `op=1` lock GPU P-state level (`0` off, `2` mid, `3` max via `AGXArmFirmware::enableConsistentGPUPerfState` `0xfffffe00090d3258`); `op=2` query current level; `op=3` query levels `[1..3]`. |
| `266` (`0x10a`) | `getDeviceUserVARange` (`0xfffffe00090aff50`) | None | Read-only 16-byte GPU VA range. |
| `267, 268` | `createDeadlineProfile`, `destroyDeadlineProfile` (`0xfffffe00090aff40`, `0xfffffe00090aff30`) | — | Both unconditionally return `0xe00002c7` (`kIOReturnUnsupported`). |
| `269` (`0x10d`) | `performanceStateControl` (`0xfffffe00090afabc`) | (`doesEntitlementExist("com.apple.private.agx.performance-spi")` **AND** `csproc_get_platform_binary != 0`) **OR** `IOTaskHasEntitlement(task, "com.apple.developer.metal.performance-state-assertion")` (else `0xe00002c1`) | `structIn=8, structOut=8`: `op=1` assert/release sustained GPU P-state (`a2[1]=4` releases; `!=4` maps state via `fw->vtable[+1840]` and calls `fw->vtable[+1856]`, refcounted at `accel+64728`, returns `0xe00002e2` if consistentPerfState `accel+64712` is active); `op=2` query sustained perf state & availability. |
| `271, 272` | `getDeviceUMAPoolSizes`, `invalidateICache` (`0xfffffe00090afa88`, `0xfffffe00090afa54`) | None | Query 32-byte UMA pool sizes / invalidate GPU instruction cache. |

Additional non-`kAGXDeviceMethods` UserClient / shared controls:
- **`AGXDeviceUserClient::set_display_params_for_gpu`** (vtable slot `310`, `0xfffffe00090af8d4`): Gated by `doesEntitlementExist("com.apple.internal.display-params-access-privileged")` **AND** `csproc_get_platform_binary != 0`. Calls `AGXAccelerator::updateDisplayPMParams` -> `AGXArmFirmware::updateDisplayPowerManagementParams` (`0xfffffe00090cab28`, clamping `a3` to `[100000, 400000]`).
- **`AGXShared::{get,set}_app_gpu_role`** (`0xfffffe000911cd1c`..`0xfffffe000911cf70`): Gated by `doesEntitlementExist("com.apple.agx.gpurole")`.
- **Command queue scheduler priority**: `AGXCommandQueue::setPriority` (`0xfffffe00090a3f54`) / `AGXChannel::setPriority` (`0xfffffe0009097e18`) validate priority/QoS levels per `IOGPU` queue priority ABI (called from `IOGPU` parent methods).

---

## 5. `core_mask_list` / `gpu-core-count` Handling (7-of-8 Core Mask)

**Strictly derived from hardware fuse MMIO + DeviceTree FSTP downgrade; there is no runtime or boot-arg software override.**

1. **Hardware Fuse Read (`AGXAcceleratorG13::readChipInfo`, `0xfffffe00090ef250`)**:
   - Reads GPU config MMIO `0xD04000..0xD0401C` and hardware fuse MMIO at offsets `0xD01500` and `0xD01514` (`13636864` / `13636884`), populating `AGXGPUCoreConfig::FSTPBitArray` at `this + 1024..1056`.
2. **DeviceTree FSTP Downgrade (`AGXFamilyAccelerator::checkForFSTPDowngrade`, `0xfffffe00090b3750`)**:
   - Checks provider DT properties `"gpu-fstp-downgrade"` (`OSData`; if nonzero, clears the MSB enabled core from the fuse mask) and `"gpu-fstp-downgrade-mask"` (`OSData`; clears specified bits from the fuse mask). Specifying both fails startup.
3. **`core_mask_list` (`AGXAccelerator::getPropertyCoreConfigImpl`, `0xfffffe0009093834`)**:
   - Computes `"CoreConfig"` -> `"core_mask_list"` array exclusively from the active `FSTPBitArray` (`*(this+1024..1040)`, or `*(this+1040..1056)` if nonzero), masked per mGPU core slice.
4. **`gpu-core-count` (`AGXAccelerator::setSystemProfilerProperties`, `0xfffffe0009092f24`)**:
   - Computes popcount directly via NEON `vcntq_s8` on the active 128-bit `FSTPBitArray` and publishes `"gpu-core-count"` as a 64-bit integer (`7` on 7-core M1 bin, `8` on 8-core M1 bin).
