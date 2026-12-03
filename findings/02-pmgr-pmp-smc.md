# M1 (T8103) Power KEXT Reverse Engineering Findings: PMGR, PMP, and SMC

Target platform: Apple Silicon T8103 / M1 (macOS 15.7.4 24G517, arm64e kernelcache extracted KEXT slices).
Analysis method: Sequential headless IDA Pro 9.5 (`ida-pro-mcp`, Hex-Rays decompiler, cross-references). All virtual addresses (`0x...`) are kernelcache-slid VAs observed in each extracted Mach-O slice.

---

## Executive Summary

| Binary | KEXT Base | Boot-Args (`RELEASE` vs Debugger-Gated) | `sysctl` OIDs | `IOUserClient` / External Methods | `setProperties` & Privilege Gate | Key Telemetry / Special Findings |
|---|---|---|---|---|---|---|
| `com.apple.driver.AppleT8103PMGR` | `0xfffffe0007630330` | 2 `RELEASE` (`cpm-power-gating`, `wait-sep-pg`); 1 debugger-gated (`dvc-error-disable`) | None | None in slice (inherits `ApplePMGR`) | None in slice (inherits `ApplePMGR`) | `sendSMCUpdate` (`0xfffffe000a243120`) writes `FilteredPkgPower`, `AccumPkgEnergy`, `AccumACCEnergy`, `AccumGPUEnergy` to PMGR MMIO (`0x39000..0x3901c`) |
| `com.apple.driver.ApplePMGR` | `0xfffffe000759a180` | 12 debugger-gated (`pmgr-debug*`, `pmgr-trace`, etc.); 93 feature + 27 param + `-restore`/`rd`/`pmc` overrides active in `RELEASE` (`sram-debug` use is debugger-gated) | None | None (`ApplePMGR` / `ApplePMGRNub` expose kernel/platform interfaces, no `IOUserClient` subclass) | `ApplePMGR::setProperties` (`0xfffffe0009ec92b4`): `root` OR entitlement `com.apple.private.kernel.system-override` | DVFS/DVFM state tables, `DVDPeriodUS1`/`DVDThresholdUS1`/`DVDFactor1*` tuning, IOReport channels (`Energy Model`, `CPU Stats`, `SoC Stats`), `checkEnergy` panic thresholds |
| `com.apple.driver.ApplePMP` | `0xfffffe00075a9840` | 1 debugger-gated (`pmp-msg-timout-panic`) | None | 3 classes: `ApplePMPUserClient` (18 sel), `ApplePMPv2UserClient` (7 sel), `ApplePMPThermalUserClient` (2 sel, ungated) | `ApplePMP::setProperties` (`0xfffffe0009f2113c`) handles `LifetimeServoDieTemperatureTargetPropertyKey` (no explicit privilege check) | Owns `LifetimeServoDieTemperatureTargetPropertyKey` (`cmd 0x74`, Q16.16 °C), DVFS floor/ceiling via `setDVFSStates`, fan RPM via `ApplePMPThermalUserClient`, `ExternalControlEffort` |
| `com.apple.driver.AppleSMC` | `0xfffffe00075dd430` | 15 `RELEASE` boot-args (`smc`, `smcdebug`, `smc-logsize`, `smc-*-on-key-timeout`, `smc-pmu-*`, `smc-charger-debug`, `smc-aop-*`, `battery-state`, etc.); no `PE_i_can_has_debugger` import | None | 3 classes: `AppleSMCClient` (3 indices), `AppleSMCSensorDispatcherUserClient` (7 sel), `AppleSMCACAMUserClient` (unsupported `externalMethod`) | `AppleSMC::setProperties` (`0xfffffe000a0667f8`): `gTimeChangeSymbol` gated by `com.apple.private.applesmc-timeset`; `gSOCDClearDataKey` ungated | `com.apple.private.applesmc.user-access` (boolean OR per-key dict), `EFBS`/`EFMS`/`EFKI`/`CHLS`/`BCSL` gates; ADC/power/charger/thermal keys (`aDC*`, `AC-W`, `PwrB`, `DPBW`, `D%d*`, `TG0B`, `tGA*`) |

---

## 1. `com.apple.driver.AppleT8103PMGR`

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleT8103PMGR` (base `0xfffffe0007630330`)
- **Imports**: `_PE_i_can_has_debugger` (`0xfffffe000c3ba170` -> `0xFFFFFE0008FF0D24`), `IORegistryEntry::setProperty`, `IORegistryEntry::removeProperty`, `IORegistryEntry::setPropertyTable`, `AppleARMFunction::withProvider`, `IOPMGR::enableCPUCore`.
- **Absent Interfaces**: No direct imports or implementations of `PE_parse_boot_argn`, `PE_parse_boot_arg_str`, `sysctl_register_oid`, `IOUserClient` (`newUserClient`, `externalMethod`), or `setProperties` (class hierarchy inherits from `ApplePMGR`). Boot-arg and DeviceTree lookups call `ApplePMGR::getBootArg` (`0xFFFFFE0009EC4B38`) and `ApplePMGR::getDTProperty` (`0xFFFFFE0009EC4B88`).

### 1.1 Boot-Args, Feature Gates, and DeviceTree Properties

#### `AppleT8101PMGR::initDriver` (`0xfffffe000a210428`)
```c
v5 = MEMORY[0xFFFFFE0008FF0D24](a1: 0); // _PE_i_can_has_debugger(0)
v4[1] = v5 != 0;
if ( v5 != 0 )
{
  v6 = ((unsigned int)MEMORY[0xFFFFFE0009EC4B38](a1: this, a2: "dvc-error-disable", a3: &v46) == 0 || v46 == 0)
    && (unsigned int)MEMORY[0xFFFFFE0009EC4D9C](a1: this, a2: 62) != 0
    && (unsigned int)MEMORY[0xFFFFFE0009EC4DF4](a1: this, a2: 62) != 0;
  *v4 = v6;
}
```
- **Debugger-gated (`PE_i_can_has_debugger(0) != 0`, NOT available in `RELEASE`)**:
  - `"dvc-error-disable"` (boot-arg via `ApplePMGR::getBootArg` `0xFFFFFE0009EC4B38`, combined with `ApplePMGR` feature `62` = `dvc-debug`).
- **`RELEASE`-available boot-args (via `ApplePMGR::getBootArg`)**:
  - `"cpm-power-gating"` (`v4[318] = v46 != 0`)
  - `"wait-sep-pg"` (`v4[319] = false` if `== 0`)
- **`RELEASE`-available DeviceTree / IORegistry reads**:
  - `"avus-pmu"` (via `ApplePMGR::getDTProperty` `0xFFFFFE0009EC4B88`, sets `v4[322] = true` if `!= 0`)
  - `"IODeviceTree:/chosen"` -> `"chip-id"`
  - Provider DT -> `"tunableh-board-id"`, `"tunableh-major-rev"`, `"tunableh-minor-rev"`, `"mtr-polynom-fuse-agx"` (published to IORegistry as `"MtrPolynomGFX"`).
  - `"function-mcc_ctrl"` (loaded via `0xFFFFFE00091CFF1C` when feature `53` = `mcx-fast-pcpu-frequency` is active; logs `"ApplePMGR: mcx-fast-pcpu-frequency set to %u MHz\n"`).
- **`ApplePMGR` feature IDs checked in `AppleT8101PMGR::initDriver`** (via `validFeature` `0xFFFFFE0009EC4D9C` / `getFeatureValue` `0xFFFFFE0009EC4DF4`):
  - `2` (`cpu-tvm`), `20` (`ppt-thrtl`), `38` (`noise-hack`), `50` (`voltage-changes`), `51` (`cpu-scw`), `53` (`mcx-fast-pcpu-frequency`), `55` (`frc-cpm-on-hack`), `56` (`sep-pwr-gating-hack`), `62` (`dvc-debug`), `63` (`apsc-snooze`).

#### `AppleT8103PMGR::initDriver` (`0xfffffe000a241394`)
- Reads `"IODeviceTree:/chosen"` -> `"chip-id"`, provider -> `"tunableh-board-id"`, `"tunableh-major-rev"`, `"tunableh-minor-rev"`.
- Checks feature `67` (`ane-acg-hack`).
- Creates 4 `OSSymbol`s cached at `*((_QWORD *)this + 45907..45910)`: `"FilteredPkgPower"`, `"AccumPkgEnergy"`, `"AccumACCEnergy"`, `"AccumGPUEnergy"`.

### 1.2 Power Telemetry, Clock Gating, Idle Power-Down & Throttler Handlers

| Symbol | VA | Role & Verified Mechanism |
|---|---|---|
| `AppleT8103PMGR::sendSMCUpdate(OSDictionary *)` | `0xfffffe000a243120` | Extracts `OSNumber`s for `"FilteredPkgPower"` (32-bit at reg map 1 offset `0x39004`), `"AccumPkgEnergy"` (lo/hi at `0x39008`/`0x3900c`), `"AccumACCEnergy"` (lo/hi at `0x39010`/`0x39014`), and `"AccumGPUEnergy"` (lo/hi at `0x39018`/`0x3901c`), bracketed by sequence register `0x39000`. |
| `AppleT8101PMGR::enableCPMPowerDomainGating` | `0xfffffe000a214d60` | Sets/clears bit 31 (`0x80000000`) in MMIO offsets `114816` (`0x1c080`) / `114824` (`0x1c088`). |
| `AppleT8101PMGR::configCPUComplexPowerState` | `0xfffffe000a2111fc` | Configures CPU complex power state at offsets `98304` (`0x18000`) / `98308` (`0x18004`) (low 4 bits `0xf` vs `0`, polls bit `16`). |
| `AppleT8103PMGR::configCPUComplexPowerState` | `0xfffffe000a244f70` | T8103 variant configuring CPU complex power state registers `0x18000` / `0x18004`. |
| `AppleT8101PMGR::cpuComplexIdleEnter` | `0xfffffe000a214c7c` | Enters CPU complex idle and waits for APSC pending via `_waitAPSCPending` (`0xfffffe000a214100`, domains `2` or `5`). |
| `AppleT8101PMGR::enableThrottler` | `0xfffffe000a213448` | Cases `1`, `11`, `12` toggle bit 63 (`0x8000000000000000`) at MMIO offsets `14976000` (`0xe48400`), `14942784` (`0xe40240`), and `14942800` (`0xe40250`). |
| `AppleT8101PMGR::checkEnergy` | `0xfffffe000a215e0c` | Compares `"GPU"`, `"DRAM"`, `"DCS"` energy node power against mW thresholds (`this+356124`, `356132`, `356128`); panics (`"GPU power > max. power..."` / `"PMGR panic: %s power > max threshold..."`) unless disabled by debugger-gated boot-arg `"pmgr-disable-energy-panic"`. |
| `AppleT8103PMGR::enableFrScaling` | `0xfffffe000a242ea4` | Enables frequency/frame-rate scaling control. |
| `AppleT8103PMGR::enableCioReconfig` | `0xfffffe000a242f00` | Writes CIO reconfiguration control registers at offsets `540672` (`0x84000`) / `557056` (`0x88000`). |

---

## 2. `com.apple.driver.ApplePMGR`

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePMGR` (base `0xfffffe000759a180`)
- **Imports**: `_PE_i_can_has_debugger` (`0xFFFFFE0008FF0D24`), `_PE_parse_boot_argn`, `IOUserClient::clientHasPrivilege`, `IOUserClient::copyClientEntitlement`, `IORegistryEntry::setProperty`/`removeProperty`/`setPropertyTable`.
- **Absent Interfaces**: No `sysctl_register_oid`, no `IOUserClient` subclass (`newUserClient`/`externalMethod`), and no `LifetimeServoDieTemperatureTargetPropertyKey` handling.

### 2.1 Boot-Args in `ApplePMGR::start` (`0xfffffe0009ec3b44`) and `ApplePMC::_getPMCFeatures` (`0xfffffe0009f0ddb0`)

In `ApplePMGR::start` (`0xfffffe0009ec3b44`, lines 1-500 verified):
- Evaluates `v6 = MEMORY[0xFFFFFE0008FF0D24](0);` (`PE_i_can_has_debugger(0)`) and stores `*(BYTE *)(this + 357) = (v6 != 0)`.

#### Debugger-Gated Boot-Args (`PE_i_can_has_debugger(0) != 0` — NOT available in `RELEASE`)
1. `"pmgr-debug"` (`+264`)
2. `"pmgr-debug-devices"` (`+5992`)
3. `"pmgr-debug-always-on"` (`+5996`)
4. `"pmgr-debug-energy-model"` (`+6000`)
5. `"pmgr-disable-energy-panic"` (`+6004`)
6. `"pmgr-profile"` (`+6008`)
7. `"pmgr-reconfig-events"` (`+6012`)
8. `"pmgr-trace"` (`+6016 = 1` if absent or `!= 0`)
9. `"light-em-up"` (`+6017 = 1` if `!= 0`)
10. `"pmgr-debug-no-wakeup"` (`+269 = 1`)
11. `"pmgr-debug-restore-counter"` (`+270 = 1`)
12. `"pmgr-disable-pscheck-panic"` (`+272`)

#### `RELEASE`-Available Boot-Args & Feature/Parameter Tables
- **Restore detection**: Reads `"-restore"` and `"rd"`; if `"rd"` == `"md0"`, sets `*(BYTE *)(this + 359) = 1`.
- **93 Feature Flags (`unk_FFFFFE00080383A0`, copied to `this + 6496`, 24 bytes/entry)**:
  For `i in 0..92`, `ApplePMGR::start` reads DeviceTree property `feat[i].name` (`getDTProperty`), checks `vtable+2704` = `ApplePMGR::isFeatureSupportOverride()` (`0xfffffe0009f07db0`, unconditionally returns `1`!), and calls `PE_parse_boot_argn(feat[i].name, &v74, 4)`. Thus all 93 names accept boot-arg overrides in `RELEASE` builds (exception: feature `[61]` `"sram-debug"` is additionally gated at use by `*(BYTE *)(this + 357) == 1` in `ApplePMGR::start` line 213):
  - `[0..17]`: `cpu-apsc`, `soc-apsc`, `cpu-tvm`, `soc-tvm`, `socgm-tvm`, `disp-tvm`, `ave-tvm`, `avemsr-tvm`, `gfx-tvm`, `gfx1-tvm`, `dcs-tvm`, `aon-tvm`, `ane-tvm`, `ane1-tvm`, `afr-tvm`, `disp2-tvm`, `fab-tvm`, `warm-tvm`
  - `[18..34]`: `dvmr`, `dpe-thrtl`, `ppt-thrtl`, `llc-thrtl`, `amx-thrtl`, `ecpu-trig`, `pcpu-trig`, `pcpu1-trig`, `ane-trig`, `ane1-trig`, `gpu-trig`, `gpu1-trig`, `gpu2-trig`, `gpu3-trig`, `fab-trig`, `afr-trig`, `c1ppt-trig`
  - `[35..54]`: `l2c-acc-sleep`, `l2c-wpd`, `l2c-retention`, `noise-hack`, `dvtm-hack`, `vco-hack`, `pmp`, `periodic-calib`, `droop-slowdown`, `idle-hack`, `aes-domain-hack`, `cpu-fast-pll-relock`, `cpu-fixed-freq-pll-relock`, `apsc-sleep-dcs`, `apsc-sleep-soc`, `voltage-changes`, `cpu-scw`, `fane`, `mcx-fast-pcpu-frequency`, `rosc-apply`
  - `[55..73]`: `frc-cpm-on-hack`, `sep-pwr-gating-hack`, `soc-dpe`, `ane-dpe`, `dpe-without-pmp`, `rosc`, `sram-debug` *(use gated by `PE_i_can_has_debugger`)*, `dvc-debug`, `apsc-snooze`, `atcusb-poll`, `wake-time-events`, `acc-harvesting`, `ane-acg-hack`, `reset-noaccess-poll`, `soc-cluster-power-gating`, `cpm-power-gating-hack`, `cpu-energy-debug`, `skip-ps-lock`, `wake-perf-boost`
  - `[74..92]`: `vdd-cio-rail-pg`, `vdd-cio-rail-always-on`, `volman-sw-err-check`, `acc-cluster-power-gating`, `dcs-perf-state-hacks`, `dvfm-cop-action`, `acc-notification-timeout`, `generic-ptd`, `edt-property-ver`, `snooze-counter`, `pmgr-regdump-panic`, `pmc`, `check-ps-b4-sleep`, `axi2af-hack`, `config-ret-mem-grp-mode`, `default-boot-ok`, `deprecate-virtual-perf-devices`, `check-energy-ver`, `pwrgateretention-workaround`
- **27 Tunable Parameters (`unk_FFFFFE0008038C58`, copied to `this + 8728`, 32 bytes/entry)**:
  Read from DeviceTree via `getDTProperty`, overridable via `PE_parse_boot_argn` in `RELEASE` when the DT property exists, and published to IORegistry when a property key string is configured:
  - `[0]` `cpu-power-gate-latency-us`, `[1]` `l2c-flush-timeout`
  - `[2]` `dvd-period-us` -> `AppleARMPerformanceControllerDVDPeriodUS1`
  - `[3]` `dvd-threshold-us` -> `AppleARMPerformanceControllerDVDThresholdUS1`
  - `[4..8]` `dvd-factor` -> `AppleARMPerformanceControllerDVDFactor1`, `dvd-factor-slowloop`, `dvd-factor-hip`, `dvd-factor-upo`, `dvd-factor-lpm`
  - `[9..17]` `cllt-freq-change-level`, `cllt-calibrate-level`, `cllt-cpm0-pg-level`, `cllt-cpm1-pg-level`, `cllt-disp0-config`, `cllt-dispext-config`, `cllt-isp-config`, `cllt-usb-config`, `cllt-floor`
  - `[18]` `clpc` (`clpc=0` skips publishing CLPC nub in `ApplePMGR::_publishNubs` `0xfffffe0009ec6ad0`)
  - `[19..26]` `pmgr-dock-fifo-agent`, `pmgr-dock-fifo-channel`, `first-acc-dvfm-map-state`, `gpu-pwc-win-size`, `panic-nub-pg-wa`, `panic-debug-switch-pg-wa`, `int-dis-threshold`, `acc-dpe-tel0-mode`
- **Other `ApplePMGR::start` / `ApplePMC` reads**:
  - `ApplePMGR::start` also reads `"cluster-enable-timeout-ms"`, `"die-stride"`, `"perf-counter-version"`, `"function-mcc_ctrl"`.
  - `ApplePMC::_getPMCFeatures` (`0xfffffe0009f0ddb0`): checks `ApplePMC::isFeatureSupportOverride` (`0xfffffe0009f0fb58`, returns `1`), allows boot-arg override via `ApplePMGR::getBootArg`, and reads `"pmc"` (`pmc=0` disables both PMC features; available in `RELEASE`).
  - `ApplePMC::_getPMCProperties` (`0xfffffe0009f0deb4`): reads DeviceTree `"pmp-voter-agent-idx"`, `"clpc-voter-agent-idx"`, `"ap-voter-agent-idx"`, `"voter-rail-data"`, `"dvfm-voter-dev"`, `"bwr-agent"`.

### 2.2 `ApplePMGR::setProperties` (`0xfffffe0009ec92b4`) & Privilege Gate

- **Availability**: Active in **`RELEASE`** builds, gated at runtime by `root` privilege OR private entitlement `com.apple.private.kernel.system-override`:
  - `IOUserClient::clientHasPrivilege(current_task(), "root") == 0` OR
  - `IOUserClient::copyClientEntitlement(current_task(), "com.apple.private.kernel.system-override") == kOSBooleanTrue`.
- **Handled `OSDictionary` mutations**:
  1. PerfDomain DVFS `OSNumber` / `OSData` voltage/perf states (24-byte entries; bits `0x3000`/`0x2000` enable, `0x1000` voltage, `0x3f` domain).
  2. `ApplePMGR%sFixedFreq` (via `_setFixedFreq`).
  3. Any of the 27 tunable parameters carrying an IORegistry key (`AppleARMPerformanceControllerDVDPeriodUS1`, `AppleARMPerformanceControllerDVDThresholdUS1`, `AppleARMPerformanceControllerDVDFactor1*`), clamping `dvd-factor` to `<= 0x10000` and invoking `ApplePMGR::_applyParam` (`0xfffffe0009ec9d08`).

### 2.3 DVFS/P-State, DeviceTree, Trace, IOReporting, and Platform Nubs

- `ApplePMGR::_initPerfDomainInfo` (`0xfffffe0009edb618`): Builds DVFS dictionaries published to IORegistry with keys `"DVFMStates"` (`"StateID"`, `"Frequency"`, `"Voltage"`, `"fANE0"`, `"fANE1"`, `"fANE2"`, `"MaxDVMRWeight"`), `"IDS"`, `"ANEFrequencies"`, `"DVMRWeights"`, `"DVMRWeightTypes"`.
- `ApplePMGR::_publishTraceProperties` (`0xfffffe0009ec6294`): Publishes `"AppleARMPerformanceControllerTraceBufferNomenclature"`, `"PerformanceDomainCount"`, `"PerformanceDomainDPSM"`, `"PerformanceDomainDVC"`, `"VoltageStateCount"`, `"PerformanceStateCount"`, `"PerformanceDomains"`, `"DeviceEnables"`, `"DeviceClockNames"`.
- `ApplePMGR::initDriver` (`0xfffffe0009ecccb0`): Reads DeviceTree `"clusters"`, `"acc-cores"`, `"soc-clusters"`, `"%s-cluster-hyst-us"`, `"cio-cluster"`, `"pwrgate-regs"`, `"#bridges"`, `"perf-domains"`, `"voltage-states%u"`, `"voltage-states%u-sram"`, `"energy-counters"`, `"ap-wake-sources"`, `"hw-dpe-reg"`, `"retention_config_ff"`, `"retention_config_mem"`; publishes `IOReportLegend` (`Energy Model`, `SoC Stats`, `CPU Stats`, `Cluster Power States`, `CPU Complex Performance States`, `CPU Complex Idle Time`, `CPU Core Idle Time`, `CPU Complex Thermal/UPO Limiting`, `Power Gate Count`).
- `ApplePMGRNub` (`initWithRegistryEntry` `0xfffffe0009f0a1c8`): Publishes `clpc`, `ppm`, and `pmgr-dock-fifo-client` nubs exposing `enableDevice` (`0xfffffe0009f0b088`), `enableDeviceAutoPowerGating` (`0xfffffe0009f0b0b4`), `enableDeviceAutoClockGating` (`0xfffffe0009f0b0d8`), `enableIdleHandshake` (`0xfffffe0009f0b100`), `requestCPUPerformance` (`0xfffffe0009f0ad6c`), `requestPerfState` (`0xfffffe0009f0ae64`), and `dashboardOpsExternal` (`0xfffffe0009f0d5b8`, ops `1..5`).

---

## 3. `com.apple.driver.ApplePMP`

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePMP` (base `0xfffffe00075a9840`)
- **Imports**: `_PE_i_can_has_debugger`, `_PE_parse_boot_argn`, `IOUserClient::clientHasPrivilege`, `IOUserClient::copyClientEntitlement`.
- **Absent Interfaces**: No `sysctl_register_oid`.

### 3.1 Boot-Args and DeviceTree Properties

- **Debugger-Gated Boot-Arg (`PE_i_can_has_debugger(0) != 0` — NOT in `RELEASE`)**:
  - `ApplePMP::start` (`0xfffffe0009f2010c`) reads `"pmp-msg-timout-panic"` *(sic)* via `PE_parse_boot_argn` ONLY if `PE_i_can_has_debugger(0) != 0`.
- **DeviceTree Properties (`RELEASE`)**:
  - `ApplePMP::start` (`0xfffffe0009f2010c`): `"IODeviceTree:/chosen"` -> `"chip-id"`, `"dram-vendor-id"`; `AppleA7IOPNub` -> `"dram-capacity"`.
  - `ApplePMP::_readyMessageHandler` (`0xfffffe0009f21980`): `"energy-model-dram-configs"` (loaded at `+0x2000` in shared memory), `"pio-reg-index"`, `"reg"`.
  - `ApplePMPv2::start` (`0xfffffe0009f287ac`): `"role"`, `"ptd-update-reg-index"`, `"wait-for"`, `"pmptool-config"`.

### 3.2 `LifetimeServoDieTemperatureTargetPropertyKey` Handling

`LifetimeServoDieTemperatureTargetPropertyKey` is owned and handled exclusively in `ApplePMP` via two paths:
1. **`ApplePMP::setProperties(OSObject *)` (`0xfffffe0009f2113c`)**:
   - Extracts `OSNumber` for `"LifetimeServoDieTemperatureTargetPropertyKey"` and forwards the signed integer (centi-°C) through the command gate to `ApplePMP::_setFastDieLifeTimeServoTempTargetGated` (`0xfffffe0009f240f4`):
     ```c
     // ApplePMP::_setFastDieLifeTimeServoTempTargetGated (0xfffffe0009f240f4)
     v6 = (unsigned int)((*a2 << 16) / 100) | 0x74000000000000LL;
     ```
     Encodes Q16.16 °C (`centiC * 65536 / 100`) with RTBuddyEndpoint command `0x74`. Note: `ApplePMP::setProperties` performs no privilege/entitlement check in the KEXT method itself.
2. **`ApplePMPUserClient::_fastDieControllerSetLifeTimeServoTempTarget` (`0xfffffe0009f26d38`, selector `12`)**:
   - Calls `ApplePMP::_setFastDieLifeTimeServoTempTarget` (`0xfffffe0009f21270`), gated by `ApplePMPUserClient::externalMethod` (`root` or `com.apple.private.pmp.performance-spi`).

### 3.3 `IOUserClient` Implementations and Privilege Gates

#### A. `ApplePMPUserClient` (for `ApplePMP`)
- **`externalMethod` (`0xfffffe0009f27050`) Gate**: Available in `RELEASE`; requires `clientHasPrivilege("root") == 0` OR `_checkEntitlement` (`0xfffffe0009f27148`, `"com.apple.private.pmp.performance-spi"` == `kOSBooleanTrue`).
- **`clientMemoryForType` (`0xfffffe0009f27220`)**: Requires `"root"`; type `0` maps `this+27 -> +288` (`_memoryDescriptor`).
- **Dispatch Table `ApplePMPUserClient::_methods` (`0xfffffe0008046d40`, 18 selectors `0..17`)**:

| Selector | Handler Symbol | VA | Scalar (In/Out) / Struct Out |
|---|---|---|---|
| `0` | `_pmuTelemetryEnable` | `0xfffffe0009f26750` | in=4, out=3 |
| `1` | `_pmuTelemetryDisable` | `0xfffffe0009f2683c` | in=1, out=0 |
| `2` | `_ping` | `0xfffffe0009f26890` | in=0, out=1 |
| `3` | `_samplerEnable` | `0xfffffe0009f268f0` | in=5, out=4 |
| `4` | `_samplerDisable` | `0xfffffe0009f269d8` | in=1, out=0 |
| `5` | `_samplerConfigCustomReg` | `0xfffffe0009f26a2c` | in=10, out=0 |
| `6` | `_pmSendCommand` | `0xfffffe0009f26ae4` | in=5, out=0 |
| `7` | `_setProperty` | `0xfffffe0009f26b94` | in=2, out=1 |
| `8` | `_pBattEnable` | `0xfffffe0009f26c08` | in=1, out=0 |
| `9` | `_pBattDisable` | `0xfffffe0009f26c84` | in=0, out=0 |
| `10` | `_fastDieControllerEnable` | `0xfffffe0009f26cc0` | in=0, out=0 |
| `11` | `_fastDieControllerDisable` | `0xfffffe0009f26cfc` | in=0, out=0 |
| `12` | `_fastDieControllerSetLifeTimeServoTempTarget` | `0xfffffe0009f26d38` | in=1, out=0 |
| `13` | `_getNumDVFSDomains` | `0xfffffe0009f26d8c` | in=0, out=1 |
| `14` | `_getNumDVFSStates` | `0xfffffe0009f26ddc` | in=1, out=3 |
| `15` | `_getDVFSDomainName` | `0xfffffe0009f26e60` | in=1, out_struct=10 |
| `16` | `_getDVFSStateName` | `0xfffffe0009f26ee4` | in=2, out_struct=10 |
| `17` | `_setDVFSStates` | `0xfffffe0009f26f6c` | in=5, out=0 (calls `ApplePMP::_setDVFSStates` `0xfffffe0009f251a8`, updates DVFS floor/ceiling via PM command 6) |

#### B. `ApplePMPv2UserClient` (for `ApplePMPv2`)
- **`externalMethod` (`0xfffffe0009f26230`) Gate**: Selectors `0..1` are **UNGATED** (`a2 < 2`); selectors `>= 2` require `"root"` OR `checkEntitlement` (`0xfffffe0009f26374`, `"com.apple.private.pmp.performance-spi"`).
- **`ApplePMPv2::setProperties` (`0xfffffe0009f1d2c4`)**: Iterates `OSDictionary` keys and calls `ApplePMPv2::setRegistryEntry`.
- **Dispatch Table `ApplePMPv2UserClient::methods` (`0xfffffe00080461d8`, 7 selectors `0..6`)**:

| Selector | Handler Symbol | VA | Scalar / Struct |
|---|---|---|---|
| `0` | `writeDashboard` | `0xfffffe0009f25bd0` | in=2 (UNGATED) |
| `1` | `ping` | `0xfffffe0009f25cbc` | out=1 (UNGATED) |
| `2` | `getNumDVFSDomains` | `0xfffffe0009f25d58` | out=1 |
| `3` | `getNumDVFSStates` | `0xfffffe0009f25df0` | in=1, out=3 |
| `4` | `getDVFSDomainName` | `0xfffffe0009f25eb8` | in=1, out_struct=16 |
| `5` | `getDVFSStateName` | `0xfffffe0009f25fa4` | in=2, out_struct=16 |
| `6` | `setDVFSStates` | `0xfffffe0009f26094` | in=5 |

#### C. `ApplePMPThermalUserClient` (for `ApplePMPThermal`)
- **`externalMethod` (`0xfffffe0009f1fcd8`)**: **No privilege or entitlement check** in `externalMethod`. Uses dispatch table `ApplePMPThermalUserClient::_methods` (`0xfffffe0008044ac0`, count `2`):
  - Selector `0`: `_setRPM` (`0xfffffe0009f1fbc8`, in=1, out=0) -> `ApplePMPThermal::_set_rpm`
  - Selector `1`: `_getRPM` (`0xfffffe0009f1fc20`, in=0, out=1) -> `ApplePMPThermal::_get_rpm`

### 3.4 Telemetry & Platform Functions
- `ApplePMP::_pmonMessageHandler` (`0xfffffe0009f214d4`): Dispatches `ApplePMPEvent` (`0..2`) and invokes `setAETSMaxControlEffortFunction` on `AppleCLPC` with `{"ExternalControlEffort": OSNumber}` when `(a2 >> 50) & 3 == 0`.
- `ApplePMP::callPlatformFunction` (`0xfffffe0009f20ed0`): Handles `gAppleARMFunctionNew` for tag `0x504D5043` (`'PMPC'` -> `ApplePMPControlFunction`).

---

## 4. `com.apple.driver.AppleSMC`

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleSMC` (base `0xfffffe00075dd430`)
- **Imports**: `_PE_parse_boot_argn` (`0xFFFFFE0008FEEA4C`). **Does NOT import `_PE_i_can_has_debugger` or `_sysctl_register_oid`**. Therefore, **every boot-arg check in `AppleSMC` is compiled unconditionally into `RELEASE` builds**.

### 4.1 `AppleSMCClient` & Other UserClient Methods + Entitlements

#### A. `AppleSMCClient` (attached by `AppleSMC::start` `0xfffffe000a061da4` setting `gIOUserClientClassKey = "AppleSMCClient"`)

1. **`AppleSMCClient::initWithTask` (`0xfffffe000a052fcc`)**:
   ```c
   v8 = MEMORY[0xFFFFFE0008F71B58](a1: a3, a2: "root"); // IOUserClient::clientHasPrivilege
   *((_BYTE *)v7 + 232) = v8 == 0;                      // fUCHasPrivilege
   v14 = (OSBoolean *)MEMORY[0xFFFFFE0008F723F0](a1: a2, a2: "com.apple.private.applesmc.user-access");
   v15 = MEMORY[0xFFFFFE0008E35568](a1: v14, a2: OSDictionary::metaClass);
   if ( v15 != 0 )
     *((_QWORD *)v7 + 30) = v15;                        // per-key entitlement dictionary
   else if ( v14 != nullptr )
     if ( v14 == *kOSBooleanTrue )
       *((_BYTE *)v7 + 233) = 1;                        // fUCHasEntitlement (blanket)
   ```
2. **`AppleSMCClient::getTargetAndMethodForIndex` (`0xfffffe000a052478`) -> `sMethods` (`0xfffffe0008080648`, indices `0..2`)**:
   - Index `0`: `AppleSMCClient::open()` (`0xfffffe000a0525a0` -> `0xfffffe000a053658`, flags `0`, scalar `0`/`0`)
   - Index `1`: `AppleSMCClient::close()` (`0xfffffe000a0525d4` -> `0xfffffe000a0537c8`, flags `0`, scalar `0`/`0`)
   - Index `2`: `AppleSMCClient::smcYPCEventCheck` (`0xfffffe000a052608`, flags `3` = `kIOUCStructIStructO`, variable `-1`/`-1`; validates struct size `80` `SMCParamStruct` with data size `<= 32`, or `168` `SMCLargeParamStruct` with data size `<= 120`).
3. **`AppleSMCClient::smcYPCEventCheck` (`0xfffffe000a052608`) & `check_specific_entitlements` (`0xfffffe000a0520e0`) Gates**:
   - Reads/writes to keys `'CHLS'` (`0x43484C53` = `1128811603`) and `'BCSL'` (`0x4243534C` = `1111708492`) require `com.apple.private.applesmc.user-access` (boolean `true` or non-empty key dictionary; `root` alone is insufficient for these two checks in `smcYPCEventCheck`).
   - General write (`cmd == 6`) requires `fUCHasEntitlement` (`a5 & 1`) OR `root` (`*((_BYTE *)this + 232) & 1`).
   - Keys `'EFBS'` (`0x45464253` = `1162232403`), `'EFMS'` (`0x45464D53` = `1162235219`), `'EFKI'` (`0x45464B49` = `1162234697`) in `check_specific_entitlements`:
     ```c
     // Read/write check (0xfffffe000a0520e0)
     if ( (a2 == 1162232403 || a2 == 1162235219 || a2 == 1162234697) && (a5 & 1) == 0 && (*((_BYTE *)this + 232) & 1) == 0 )
       return 0xE00002C1LL; // kIOReturnNotPrivileged
     if ( (a3 == 17 || a3 == 5) && a2 == 1162234697 && (a4 & 1) == 0 ) // reading EFKI requires per-key dict entry
       return 0xE00002C1LL;
     if ( a3 == 6 && (a2 == 1162232403 || a2 == 1162235219 || a2 == 1162234697) && (a4 & 1) == 0 ) // writing any of the 3 requires per-key dict entry
       return 0xE00002C1LL;
     ```
     Additionally, for `cmd == 9` (get key info) on `'EFBS'`/`'EFMS'`/`'EFKI'` without per-key entitlement (`!v20`), `smcYPCEventCheck` alters key attributes.

#### B. `AppleSMCSensorDispatcherUserClient`
- **`initWithTask` (`0xfffffe000a0618c0`)**: Requires `"com.apple.private.smcsensor.user-access"` == `kOSBooleanTrue`:
  ```c
  v8 = MEMORY[0xFFFFFE0008F723F0](a1: a2, a2: "com.apple.private.smcsensor.user-access");
  ```
- **`externalMethod` (`0xfffffe000a0619ac`)**: Dispatches via `AppleSMCSensorDispatcherUserClient::_methods` (`0xfffffe0008086908`, count `7`):
  - `0`: `sGetSMCSensorCount` (`0xfffffe000a0615d8`) -> `getTemperatureSensorCount`
  - `1`: `sGetSMCSensor4CC` (`0xfffffe000a06161c`) -> `getTemperature4CC` (`0xfffffe000a057600`)
  - `2`: `sGetSMCSensorData` (`0xfffffe000a061678`) -> `getTemperatureData` (`0xfffffe000a0574d4`)
  - `3`: `sSetSMCSensorData` (`0xfffffe000a0616d4`) -> `setSMCKeyData` (`0xfffffe000a057574`)
  - `4`: `sGetMagnetKey` (`0xfffffe000a06172c`) -> `getMagnetKey` (`0xfffffe000a0576ec`)
  - `5`: `sGetPowerPauseKey` (`0xfffffe000a061794`) -> `getPowerPauseKey` (`0xfffffe000a05778c`)
  - `6`: `sGetNfcStateKey` (`0xfffffe000a0617fc`) -> `getNfcStateKey` (`0xfffffe000a057824`)

#### C. `AppleSMCACAMUserClient` & `AppleSMC::setProperties`
- `AppleSMCACAMUserClient::externalMethod` (`0xfffffe000a072f5c`): Returns `kIOReturnUnsupported` (`0xE00002C7`); uses `clientMemoryForType` and `registerNotificationPort`.
- `AppleSMC::setProperties` (`0xfffffe000a0667f8`):
  - Setting `gTimeChangeSymbol` requires `"com.apple.private.applesmc-timeset"` == `kOSBooleanTrue`.
  - Setting `gSOCDClearDataKey` clears `"socd-data"` and sets `"remove-socd-data" = false` (no entitlement check).

### 4.2 Complete Boot-Arg Inventory (`AppleSMC`, all active in `RELEASE`)

All `PE_parse_boot_argn` (`0xFFFFFE0008FEEA4C`) call sites in `__text`:

| Boot-Arg | Function | VA | Effect |
|---|---|---|---|
| `"smc"` | `AppleSMCFamily::start` | `0xfffffe000a06e828` (in `0xfffffe000a06e7dc`) | ORs bitmask into `gAppleSMCFlags` |
| `"smcdebug"` | `AppleSMCFamily::start` | `0xfffffe000a06e854` (in `0xfffffe000a06e7dc`) | `gAppleSMCDebugLevel |= (val & 0xf)` |
| `"smc-logsize"` | `AppleSMC::start` | `0xfffffe000a061f00` (in `0xfffffe000a061da4`) | Overrides SMC log size (default `128`) |
| `"panic-wait-forever"` | `AppleSMC::_getSMCPanicDoneWaitSettings` | `0xfffffe000a061d4c` (in `0xfffffe000a061d14`) | Sets wait-forever flag (`this+313`) during panic handoff |
| `"debug"` | `AppleSMC::_getSMCPanicDoneWaitSettings` | `0xfffffe000a061d7c` (in `0xfffffe000a061d14`) | Sets wait-forever if `(val & 0x104000) == 0x4000` |
| `"smc-panic-on-key-timeout"` | `AppleSMCKeysEndpoint::start` | `0xfffffe000a05cc74` (in `0xfffffe000a05cb94`) | Sets `panic_on_key_timeout` + publishes `"panicking-on-key-timeout"` |
| `"smc-nmi-on-key-timeout"` | `AppleSMCKeysEndpoint::start` | `0xfffffe000a05cd28` (in `0xfffffe000a05cb94`) | Sets `nmi_on_key_timeout` + publishes `"nmiing-on-key-timeout"` |
| `"smc-pmu-debug"` | `AppleSMCPMU::start` | `0xfffffe000a058014` (in `0xfffffe000a057fc0`) | Enables PMU debug flag (`this+200`) |
| `"smc-pmu-debug-wake"` | `AppleSMCPMU::start` | `0xfffffe000a05803c` (in `0xfffffe000a057fc0`) | Enables PMU wake debug logging (`this+204`) |
| `"smc-pmu-iclr"` | `AppleSMCPMU::start` | `0xfffffe000a058064` (in `0xfffffe000a057fc0`) | Enables interrupt clear behavior (`this+192`) |
| `"smc-ifc-debug"` | `AppleSMCInterface::_initWithRegistryEntry` | `0xfffffe000a0564a8` (in `0xfffffe000a056434`) | Sets interface debug level (`this+148`) |
| `"smc-aop-debug"` | `AppleAOPSMC::start` | `0xfffffe000a069658` (in `0xfffffe000a069604`) | Enables AOP SMC debug logging |
| `"smc-aop-use_ddr"` | `AppleAOPSMCLink::withProvider` | `0xfffffe000a0687ac` | Selects `"link-ddr_tx_config"` / `"link-ddr_rx_config"` vs `"link-tx_config"` |
| `"smc-charger-debug"` | `AppleSMCPowerOut::start`, `AppleSMCCharger::start`, `AppleSMCChargerUtil::*`, `AppleSMCAdapterSrcOption*::*` | `0xfffffe000a054fc0`, `0xfffffe000a069b88`, `0xfffffe000a051588..0a051c5c`, `0xfffffe000a060720..0a0611f8` | Charger/port power debug bitmask (`bootarg & 1`, `& 2`, `& 0x10`) |
| `"battery-state"` | `AppleSMCSensorDispatcher::readTemperatureKeysFromSMC` | `0xfffffe000a056cc8` (in `0xfffffe000a056bc0`) | If `== -1`, suppresses read error log for key `'TG0B'` |

### 4.3 Verified 4-Char SMC Keys Referenced by `AppleSMC`

1. **Thermal, ADC & PMU Sensor Telemetry**:
   - `'aDC#'` (`0x61444323` = `1631863587`, `AppleSMC::start` `0xfffffe000a061da4`): Number of ADC/PMU sensor channels to enumerate.
   - `'aDC?'` (`0x6144433F` = `1631863615`, `AppleSMC::_createSensor` `0xfffffe000a063184`): Descriptor read per channel `i`; maps source `'A'` (ALS), `'B'` (Baseband), `'G'` (gas gauge/`battery`), `'I'` (`i2c`), `'P'` (`PMU`), `'Q'` (`Charger`), `'R'` (`PMU2`), `'S'` (`SoC`), `'T'` (`TCON`) and generates `AppleARMPMUSensor` names `tcal`, `tdev%d`, `tjunc`, `tdie%d`, `vbuck%d`, `ibuck%d`, `vldo%d`, `ildo%d`.
   - `'aDCR'` (`0x61444352` = `1631863634`, `AppleSMC::_sensorADCRCallback` `0xfffffe000a065334`): ADC read callback.
   - `'TG0B'` (`0x54473042` = `1413951554`, `AppleSMCSensorDispatcher::readTemperatureKeysFromSMC` `0xfffffe000a056bc0`): Battery temperature sensor key polled in loop (`battery-state=-1` suppresses error log).
   - `'tGA0'`, `'tGA1'`, `'tGA2'`, `'tGAM'` (`AppleSMCSensorDispatcher` GPU/sensor table keys).
   - `'MGNT'` (`0x4D474E54` = `1296518740`, `AppleSMCSensorDispatcher::getMagnetKey` `0xfffffe000a0576ec`), `'NFCP'` (`0x4E464350` = `1313227600`, `getPowerPauseKey` `0xfffffe000a05778c`), `'NFCS'` (`0x4E464353` = `1313227603`, `getNfcStateKey` `0xfffffe000a057824`).

2. **Power, Current, Adapter & Charger Control/Telemetry**:
   - `'PwrB'` (`0x50777242`), `'DPBW'` (`0x44504257`), `'D1L1'`, `'D1L2'`, `'D1L3'`, `'D1SM'`, `'ANWP'`, `'BNOC'` (charger/power budget keys in `AppleSMCCharger` / `AppleSMCPowerOut`).
   - `'AC-W'` (`0x41432D57` = `1094921559`, `AppleSMCChargerUtil::handleSMCPortStatusChangeEventPwrInUpdate` `0xfffffe000a051354`): AC watt/power-in status read.
   - Port-indexed USB-C/PD & charger keys (`D0xx + (port << 16)` in `AppleSMCChargerUtil` and `AppleSMCChargerPS::handlePowerSourceDetect` `0xfffffe000a06cd8c`):
     - `D%dAI` (`0x44304149` = `1144013129`), `D%dSC` (`0x44305343` = `1144017731`), `D%dFC` (`0x44304643` = `1144014403`), `D%dIR` (`0x44304952` = `1144015186`, current), `D%dVR` (`0x44305652` = `1144018514`, voltage), `D%dDE` (`0x44304445` = `1144013893`), `D%dBD` (`0x44304244` = `1144013380`), `D%dos` (`0x44306F73` = `1144024947`), `D%dDB` (`0x44304442` = `1144013890`), plus `ATP0`+port, `D0BI`+port, `D0Rp`+port, `D0ST`+port, `D0ID`+port, `D0IG`+port, `D0SM`+port, `D0AR`+port, `D0NF`+port.

3. **Platform / Panic / Wake / Entitled Keys**:
   - `'EFBS'` (`0x45464253`), `'EFMS'` (`0x45464D53`), `'EFKI'` (`0x45464B49`), `'CHLS'` (`0x43484C53`), `'BCSL'` (`0x4243534C`): Entitled keys enforced in `AppleSMCClient::smcYPCEventCheck` (`0xfffffe000a052608`) / `check_specific_entitlements` (`0xfffffe000a0520e0`).
   - `'LGPE'` (`0x4C475045` = `1279742021`, `AppleSMC::start` & `callPlatformFunction` `0xfffffe000a0655f0`), `'RGEN'` (`0x5247454E` = `1380402510`, `smcPublishGeneration` `0xfffffe000a06fa2c`), `'LGDE'`, `'LGDD'`, `'sECC'` (`0x73454343` = `1933919555`, `AppleSMC::callPlatformFunction`), `'MBSE'` (`0x4D425345` = `1296192325`, written `'panb'` = `0x70616E62` in panic begin, `'waka'` = `0x77616B61` in `AppleSMCPMU::callPlatformFunction` `0xfffffe000a059b14`), `'MBSW'`, `'MESS'`, `'MSLD'`, `'CLKH'`, `'CLKT'`, `'WKTP'`.
   - `AppleSMCEmbeddedFunction::smcFunctionFactory` (`0xfffffe000a054a5c`): matches platform function 4CC tags `'bunR'`, `'keyR'`, `'keyW'`, `'mkqR'`, `'pKR4'`, `'pKR8'`, `'pKW4'`, `'pKW8'`, `'rawU'`.
