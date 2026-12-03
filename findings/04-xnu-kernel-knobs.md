# XNU Kernel Power/Performance Knobs & Live `MacBookAir10,1` (`J313AP` / `T8103`) Hardware/IOKit State

**Target Host**: `MacBookAir10,1` (`J313` / `J313AP`, Apple M1 / `T8103`)  
**Kernel & OS**: `Darwin Kernel Version 24.6.0: Mon Jan 19 21:58:37 PST 2026; root:xnu-11417.140.69.708.3~1/RELEASE_ARM64_T8103`, macOS 15.7.4 (`24G517`)  
**Live `kern.bootargs` / `IODeviceTree:/options` `"boot-args"`**: `amfi_get_out_of_my_way=1 -v` (read-only baseline; no power/CLPC/PPM/SOCTuner boot-args active)

---

## Executive Summary

1. **Cross-Reference (`xnu_power_scan.txt` vs. `01-clpc-soctuner.md` & `03-powerd-thermal.md`)**:
   - `/Users/blessed/RE/m1-power-re/_tmp/xnu_power_scan.txt` only captured `1` `PE_PARSE_BOOT_ARG*` hit (`aprr_jit <- _panic_with_options_and_initiator@0xfffffe00090339c4`), `0` `SYSCTL__` symbols, and `1074` candidate identifier strings (truncated at line 310), because XNU registers `sysctl` OIDs via linker sets and parses boot-args indirectly in the kernelcache.
   - Live host inspection confirms **213** matching `sysctl` keys (`sysctl -a | grep -iE 'clpc|perf|power|thermal|pmgr|sched|qos|cluster|kperf|idle|timer|amp|ppm|vm\.compressor'`) alongside `AppleT8103CLPCv3`, `AppleT8020SOCTuner`, `ApplePassthroughPPM`, `AppleT8103PMGR`, `ApplePMP`, and `IOPMrootDomain` live IORegistry state.
   - Confirmed via `nm -u` on `/Users/blessed/RE/m1-power-re/_tmp/kexts/*`: none of the five extracted power/PMGR/PMP/SMC KEXTs import `_sysctl_register_oid`; only `AppleT8103CLPCv3` imports `_sysctlbyname` (to read `kern.sched` -> `"edge"`), while `powerd` and `thermalmonitord` read `kern.bootargs` / `IODeviceTree:/options`.
2. **Live Hardware & IOKit Verification of `01-clpc-soctuner.md` and `03-powerd-thermal.md`**:
   - **`AppleT8103CLPCv3` -> live `AppleCLPC` (`id 0x10000035d`)**: Matches DT nub `clpc` (`clpc-match-version = 3`). Publishes 46 properties including `#clpc-version = 2`, `#cpu-num-cores = 8`, `#cpu-num-clusters = 2` (E-cluster mask `15` = `0x0F`, P-cluster mask `240` = `0xF0`), and 5 of the 7 `RELEASE`-writable properties (`#clpc-analysis-level = 0`, `#clpc-profile-level = 0`, `` `pkg-avg-therm-power-target ``, `` `pkg-hip-power-target ``, `` `pkg-low-power-target `` all at `18446744073692774400` = `0xffffffffff000000` = `0xff000000` = `255.0 W` in Q8.24). `IOReportLegendPublic = Yes` is set, but `IOReportLegend` itself is omitted for unentitled `ioreg` callers (`com.apple.private.clpc.reporting` gate verified). Active client: `AppleCLPCUserClient` (`pid 14137, PerfPowerService`).
   - **`AppleT8020SOCTuner` (`id 0x10000035e`)**: No `IOUserClient` and no `IOReportLegend` (confirming `PE_i_can_has_debugger(0) == 0` on `RELEASE`). DT parent `soc-tuner` (`ApplePMGRNub`) carries `soc-tuning = 1`, `mcc-power-gating = 1`, `fb-caching = 0`, `sbr-clk-gating-wa = 0`, confirming all 5 `RELEASE` boot-arg preconditions exist on `J313AP`.
   - **`ApplePassthroughPPM` (`id 0x10000035f`)**: `CPMSSupported = 1`, `BaselineSystemCapability = (50000)` (50 W), `SystemCapabilityFallbackPowersLow = (3500,3500,3500)` (3.5 W), `UseOverrideSystemCapability = 0`, `OverrideSystemCapability = (2147483647,2147483647,2147483647)`, `FullOperationModePowerFraction = 58982` (`~0.9` Q16.16).
   - **`IOPMrootDomain` (`id 0x10000022d`) & `pmset`**: `Supported Features` has **9 keys** (`WakeByCalendarDate`, `MaintenanceWakeCalendarDate`, `SleepServiceWakeCalendarKey`, `PowerByCalendarDate`, `PowerRelativeToShutdown`, `WakeOnMagicPacket`, `WakeRelativeToSleep`, `AdaptiveDimming`, `Hibernation`) — **neither `HighPowerMode` nor `LowPowerMode` appears in `IOPMrootDomain`'s `Supported Features`**. `pmset -g cap` advertises `lowpowermode` (via userspace/platform config) and omits `highpowermode`; `IODeviceTree:/product` also reports `"has-applelpm" = <00000000>`.
3. **Undocumented / Notable XNU `sysctl`s Observed Live**:
   - Writable (`sysctl -aW`) scheduler/idle/PM/GPU knobs active on `RELEASE_ARM64_T8103`: `kern.suspend_cluster_powerdown = 0`, `kern.sched_allow_NO_SMT_threads = 1`, `kern.sched_rt_avoid_cpu0 = 0`, `kern.pmcallouttimer = 2000`, `kern.timer.coalescing_enabled = 1`, `kern.timer_coalesce_*`, `debug.sched = 2`, `debug.noidle = 0`, `debug.mcc_debug = 2`, `debug.mcc_clampwaycount = -1`, `debug.batman = 3`, `debug.iosa.{idle_power_off_us=1000, power_down_hyst_us=0, disable_pg_in_intr_filter=1, ...}`, `debug.iogpu.*`, `kperf.debug_level = 0`, `machdep.user_idle_level = 128`.
   - Read-only telemetry/policy sysctls: `kern.serverperfmode = 0`, `kern.sched = edge`, `kern.sched_recommended_cores = 255`, `kern.pervasive_energy = 1`, `debug.sched_hygiene_debug_available = 0`, `kperf.limits.*`, `vm.compressor_mode = 4`.

---

## 1. Cross-Reference: `xnu_power_scan.txt` vs. `01-clpc-soctuner.md` & `03-powerd-thermal.md`

### 1.1 Coverage & Gaps in `/Users/blessed/RE/m1-power-re/_tmp/xnu_power_scan.txt`

| Scan Section in `xnu_power_scan.txt` | Reported Count / Output | Cross-Reference Against `01-clpc-soctuner.md`, `03-powerd-thermal.md`, and Live Host |
|---|---|---|
| `PE_PARSE_BOOT_ARG* CALL SITES` | `1` call site, `1` unique arg (`aprr_jit` at `0xfffffe00090339c4` in `_panic_with_options_and_initiator`) | Incomplete for KEXTs and XNU: `01-clpc-soctuner.md` proved **16** unconditional + **534** debugger-gated boot-args in `AppleT8103CLPCv3`, **5** unconditional + **1** debugger-gated in `AppleT8020SOCTuner`, and **3** unconditional + **2** debugger-gated in `ApplePassthroughPPM` (all calling `_PE_parse_boot_argn` at kernelcache `0xFFFFFE0008FEEA4C`). `03-powerd-thermal.md` also proved `thermalmonitord` reads `kern.bootargs` for `default_tgraph_disabled` and `powerd` reads `IODeviceTree:/options` `"boot-args"` for `debug=`. |
| `SYSCTL__ SYMBOLS MATCHING POWER/PERF` | `0` | Static symbol scan missed `__DATA_CONST.__sysctl_set` OIDs in XNU. Live `sysctl -a` finds **213** matching sysctls (Section 3). Meanwhile, `nm -u` across all 5 extracted KEXTs (`/Users/blessed/RE/m1-power-re/_tmp/kexts/*`) confirms **zero** `_sysctl_register_oid` imports and only **1** `_sysctlbyname` import (`AppleT8103CLPCv3` reading `"kern.sched"`). |
| `CANDIDATE IDENTIFIER STRINGS (1074)` (lines 11–310 shown) | Sorted C++/C symbol prefixes (`IOPerfControlClient`, `_sched_perfcontrol_*`, `IOPMrootDomain`, `IOPMPowerSource`, `IOPMGR.cpp`, `Thermal_Level_Warning`, `-qos-policy-allow`) | Directly corroborates the XNU↔CLPC bridge (`_sched_perfcontrol_register_callbacks`, `_sched_perfcontrol_edge_matrix_{get,set}`, `_sched_perfcontrol_edge_cpu_rotation_bitmasks_{get,set}`, `_sched_perfcontrol_thread_group_{recommend,preferred_clusters_set}`, `_sched_perfcontrol_update_{powered,recommended}_cores`, `IOPerfControlClient::registerPerformanceController`, `_ml_update_cluster_wfe_recommendation`) and power/thermal state symbols (`IOPMrootDomain`, `Thermal_Level_Warning` read by `powerd` `sub_10003337C` in `03-powerd-thermal.md` §1.5). |

### 1.2 KEXT Imports & `sysctl` String Cross-Check (`nm -u` & `strings`, Zero IDA)

Running `nm -u` and `strings` against `/Users/blessed/RE/m1-power-re/_tmp/kexts/{AppleT8103CLPCv3,AppleT8020SOCTuner,ApplePassthroughPPM,AppleT8103PMGR,ApplePMP,ApplePMGR,AppleSMC}` verified:
- **`AppleT8103CLPCv3`**: Imports `_PE_parse_boot_argn`, `_PE_i_can_has_debugger`, `_IOTaskHasEntitlement`, `_sysctlbyname`. Only sysctl string present across all extracted KEXTs is **`kern.sched`**.
- **`AppleT8020SOCTuner`**: Imports `_PE_parse_boot_argn`, `_PE_i_can_has_debugger`. No `sysctl` or entitlement imports.
- **`ApplePassthroughPPM`**: Imports `_PE_parse_boot_argn`, `_PE_i_can_has_debugger`, `IOUserClient::copyClientEntitlement`. No `sysctl` imports.
- **`AppleT8103PMGR` / `ApplePMP`**: Import `_PE_i_can_has_debugger` (and `ApplePMP` imports `_PE_parse_boot_argn` and `IOUserClient::copyClientEntitlement`). Neither imports `_sysctl_register_oid` or `_sysctlbyname`.

---

## 2. Live `MacBookAir10,1` (`J313AP`) Hardware & IOKit State

### 2.1 Platform, CPU/GPU Topology & Power Configuration Baseline

From `sysctl`, `IOPlatformExpertDevice`, `IODeviceTree:/product`, `AGXAcceleratorG13G_B0`, and `AppleSmartBattery`:
- **Platform (`IOPlatformExpertDevice` `J313AP`, `id 0x100000222`)**:
  - `hw.model = MacBookAir10,1`, `hw.targettype = J313`, `target-sub-type = J313AP`, `platform-name = t8103`, `device-tree-tag = EmbeddedDeviceTrees-9747.140.47`.
  - `IODeviceTree:/product`: `"has-applelpm" = <00000000>`, `"builtin-battery" = <01000000>`, `"device-perf-memory-class" = <10000000>` (`16`).
- **CPU Topology (`hw.nperflevels = 2`, `hw.tbfrequency = 24000000`)**:
  - `hw.perflevel0` (`Performance`): `physicalcpu = 4`, `logicalcpu = 4`, `l1icachesize = 196608`, `l1dcachesize = 131072`, `l2cachesize = 12582912`, `cpusperl2 = 4`.
  - `hw.perflevel1` (`Efficiency`): `physicalcpu = 4`, `logicalcpu = 4`, `l1icachesize = 131072`, `l1dcachesize = 65536`, `l2cachesize = 4194304`, `cpusperl2 = 4`.
- **GPU (`AGXAcceleratorG13G_B0`, `id 0x100000690`)**:
  - `model = "Apple M1"`, `gpu-core-count = 7`, `GPUConfigurationVariable = {"num_gps"=4,"gpu_gen"=13,"is_sksm"=0,"usc_gen"=2,"num_cores"=8,"num_mgpus"=1,"gpu_var"="G","core_mask_list"=(254),"num_frags"=8}`.
- **Power Source (`AppleSmartBattery` + `pmset -g adapter` + `pmset -g ps`)**:
  - Connected to `30W USB-C Power Adapter` (`1500mA @ 20000mV`); `CurrentCapacity = 100%`, `LPM Active = false`, live `SystemLoad = 4572` mW, `SystemPowerIn = 4572` mW.

### 2.2 `AppleT8103CLPCv3` -> Live `AppleCLPC` (`id 0x10000035d`)

Note: In IORegistry, the driver bundle `com.apple.driver.AppleT8103CLPCv3` instantiates class **`AppleCLPC`** under `ApplePMGRNub` (`clpc`, `id 0x10000035a`, `clpc-match-version = 3`).

**Parent `clpc` (`ApplePMGRNub`) DT Properties**:
- `"compatible" = <"clpc,t8103">`, `"clpc-match-version" = 3`
- `"devices" = <36010000370100003801000039010000>`
- `"events" = <300000003500000036000000370000003900000041000000420000006000000065000000>`
- `"function-ane_perf_ctr" = <eb00000052434e41>` (`'ANCR'`)

**Live `AppleCLPC` Properties Summary (46 properties observed)**:
- **Runtime-Writable (`RELEASE`, `root`-only, no entitlement per `01-clpc-soctuner.md` §1.4)**:
  - `#clpc-analysis-level = 0`
  - `#clpc-profile-level = 0`
  - `` `pkg-avg-therm-power-target = 18446744073692774400 `` (`0xffffffffff000000` -> signed 32-bit `0xff000000` = `255.0 W` in Q8.24)
  - `` `pkg-hip-power-target = 18446744073692774400 `` (`0xff000000` = `255.0 W` in Q8.24)
  - `` `pkg-low-power-target = 18446744073692774400 `` (`0xff000000` = `255.0 W` in Q8.24; confirms LPM budget disengaged)
  - *(Note: `#clpc-start-trace` and `!clpc-dev-intrs-timeout` have `publish (+0) = 0`, matching their absence from IORegistry.)*
- **Topology & Version**:
  - `#clpc-version = 2`, `#cpu-num-cores = 8`, `#cpu-num-clusters = 2`, `#ane-num-clusters = 1`
  - `#cpu-core-mask-cluster-0 = 15` (`0b00001111`, 4 E-cores), `#cpu-core-mask-cluster-1 = 240` (`0b11110000`, 4 P-cores)
- **Package Power Limits & Domain Splits (Q16.16 fixed-point, `65536 = 1.0`)**:
  - `~pkg-avg-max-power = 3276800` (`0x320000` = `50.0 W`)
  - `~pkg-power-zone-target-0 = 3276800` (`50.0 W`), `~pkg-power-zone-target-offset-0 = 0`
  - `~pkg-lowpeak-max-power = 3276800` (`50.0 W`)
  - `~carplay-power-limit = 16711680` (`0xff0000` = `255.0 W`)
  - `~pkg-power-split-cpu-fraction = 32768` (`0.5`), `~pkg-power-split-gpu-fraction = 32768` (`0.5`), `~pkg-power-split-ane-fraction = 0` (`0.0`)
- **PI Limiter Gains (Q8.24 fixed-point, `16777216 = 1.0`) & Time Constants (ms)**:
  - `` `pkg-avg-limiter-kp = 3355 `` (`0.000200`), `` `pkg-avg-limiter-ki = 1879 `` (`0.000112`)
  - `` `pkg-lowpeak-limiter-kp = 23488 `` (`0.001400`), `` `pkg-lowpeak-limiter-ki = 57043 `` (`0.003400`)
  - `` `cpu-avg-limiter-kp = 2628990 `` (`0.156700`), `` `cpu-avg-limiter-ki = 85564 `` (`0.005100`)
  - `` `cpu-lowpeak-limiter-kp = 16777 `` (`0.001000`), `` `cpu-lowpeak-limiter-ki = 117441 `` (`0.007000`)
  - Time constants: `#pkg-avg-limiter-input-tc = 1000`, `#pkg-avg-limiter-target-tc = 0`, `#pkg-avg-therm-power-target-tc = 0`, `#pkg-avg-batt-power-target-tc = 0`, `#pkg-low-power-target-tc = 100`, `#pkg-lowpeak-limiter-input-tc = 20`, `#pkg-lowpeak-limiter-target-tc = 30`, `#pkg-peak-power-target-tc = 10`, `#pkg-power-zone-filter-tc-0 = 0`, `#cpu-avg-limiter-input-tc = 500`, `#cpu-avg-limiter-target-tc = 0`, `#cpu-lowpeak-limiter-input-tc = 0`, `#cpu-lowpeak-limiter-target-tc = 0`
- **PM / Entitlements / Client State**:
  - `IOPlatformActiveAction = 500`, `IOPlatformWakeAction = 500`, `IOPlatformSleepAction = 500`, `IOPlatformHaltRestartAction = 500`
  - `IOReportLegendPublic = Yes`, yet `IOReportLegend` is **not** returned to unentitled `ioreg` (matches `clpc::CLPC::copyProperty` entitlement check `"com.apple.private.clpc.reporting"` at `0xfffffe000a1b5530` in `01-clpc-soctuner.md` §1.5).
  - Active `AppleCLPCUserClient`: `id 0x1004394b7` (`IOUserClientCreator = "pid 14137, PerfPowerService"`).

### 2.3 `AppleT8020SOCTuner` (`id 0x10000035e`) & `soc-tuner` (`ApplePMGRNub`, `id 0x10000035b`)

- **`AppleT8020SOCTuner`**: Publishes **only** matching/PM metadata (`IOClass = "AppleT8020SOCTuner"`, `IONameMatched = "soc-tuner,t8020"`, `IOPlatformActiveAction = 88000`, `IOPlatformWakeAction = 88000`, `IOPlatformQuiesceAction = 88000`). **No** `IOUserClientClass`, **no** `IOReportLegend`/`IOReportLegendPublic` (confirming `PE_i_can_has_debugger(0) == 0` in `AppleSOCTuner::start`).
- **Parent `soc-tuner` (`ApplePMGRNub`) DT Properties**:
  - Boot-arg-overridable on `RELEASE`: `soc-tuning = <01000000>` (`1`), `mcc-power-gating = <01000000>` (`1`), `fb-caching = <00000000>` (`0`), `sbr-clk-gating-wa = <00000000>` (`0`).
  - DT-only flags present on `J313AP`: `fr-scaling-wa = <01000000>`, `gpu-dpe-sync = <01000000>`, `cio-config = <01000000>`, `ane-gpu-mccpwrgt = <01000000>`, `usb-audio-wa = <01000000>`, `mcc-configs = <01000000020000000300000004000000>`, `devices = <09000000>`, `#device-sets = <0e000000>` (`14`), `function-mcc_ctrl = <66000000246d654d>`.
  - Absent on `J313AP` DT: `vdd-cio-pg`, `cio-reconfig-wait-enable`, `function-dispidle_ctrl`.

### 2.4 `ApplePassthroughPPM` (`id 0x10000035f`) & `ppm@3D2B9040` (`ApplePMGRNub`, `id 0x10000035c`)

- **Live `ApplePassthroughPPM`**:
  - `CPMSSupported = 1`, `BaselineSystemCapability = (50000)` (50.0 W), `SystemCapabilityFallbackPowersLow = (3500,3500,3500)` (3.5 W), `FullOperationModePowerFraction = 58982` (`~0.9` in Q16.16), `FullOperationModePowerFractionHyst = 3276` (`~0.05` in Q16.16).
  - Overrides currently inactive: `UseBaselineSystemCapability = 0`, `UseOverrideSystemCapability = 0`, `OverrideSystemCapability = (2147483647,2147483647,2147483647)`, `UseOverrideOperationMode = 0`, `OverrideOperationMode = 0`, `UseOverrideClientPowerBudgets = 0`, `UseOverridePowerServoControlEfforts = 0`, `ForceBatteryModelFallback = 0`, `EnableBatteryAgingModel = 0`, `EnableBatteryModelToSafeHarborFallback = 65536` (`1.0`).
  - Live telemetry snapshot (`PPMVector` / `PPMDebug`): `BaselineSysCap=(50000)`, `ModeledSysCap=(50000)`, `ProactiveSysCap=(50000)`, `NetSysCap=(50000)`, `TotalDemandRaw=(10)`, `TotalDemandAdj=(10)`, `DroopCtrlEff=(0)`, `DroopPwrRemoval=(0)`, `Client5={"Car"=(0),"reqBdg"=65536,"Pwr"=(10),"Idx"=0,"Bdg"=65536}`.
  - `IOReportLegendPublic = Yes` (Droop Controller, CPMS Lanes engagement, CPMS Power Reduction, CPMS Ferocity, Policy CPMS, Client2/5/6).
- **Parent `ppm@3D2B9040` DT Properties**:
  - `compatible = <"ppm,passthrough">`, `btm-enabled = <01000000>`, `auto-rate-change = <01000000>`, `cpms-policy-type = <03000000>`, `maintain-pkg-max-insta-handling = <01000000>`, `maintain-1s-min-budget-interval = <01000000>`, `clients` referencing `AppleCLPC`, `AppleNAND`, `AppleH10CamIn`, plus `cpms-dt-curve` and `cpms-dt-topology` (`droop`, `spike_power.f`, `pulse_power.s`).

### 2.5 `AppleT8103PMGR` (`id 0x10000033a`) & `pmgr@3B700000`

- **Live `AppleT8103PMGR`**:
  - `AppleARMPerformanceControllerDVDFactor1 = 65536` (`1.0` Q16.16), plus identical `65536` values for `-slowloop`, `-lpm`, `-upo`, `-hip`.
  - `AppleARMPerformanceControllerDVDPeriodUS1 = 8000` (us), `AppleARMPerformanceControllerDVDThresholdUS1 = 1000` (us).
  - `MtrPolynomGFX` (binary calibration polynomial blob), `IOPlatformActiveAction = 90000`, `IOPlatformQuiesceAction = 90000`, `IOPlatformHaltRestartAction = 90000`, `IOPlatformWakeAction = 600`, `IOPlatformSleepAction = 600`, `IOPlatformPanicAction = 1000`.
  - `IOReportLegendPublic = Yes`: `CPU Stats` (Complex Voltage/DVD/Performance States for `ECPU`/`PCPU`), `Core Performance Level` (`ECPU`/`PCPU`), `SoC Stats` (PMGR Counters, `Events` incl. `SOCHOT0/1`, `*_ADCLK_TRIG`, `*_DITHR_TRIG`, `*_PRE_UVLO`, `*_SW_SHUTDN`, `SLP_S2R`, `DEEP_WAIT`, `oprtp`), `Energy Model` (`ECPU0..3`, `PCPU0..3`, `ECPM`, `PCPM`, `ECPU`, `PCPU`, `CPU Energy`, `ECPUDTL*`, `PCPUDTL*`).
- **Parent `pmgr@3B700000` DT Properties**:
  - `perf-domains`: `SOC`, `ECPU`, `DCS`, `PCPU`, `ANE`, `DISP`
  - `clusters = <0400000004000000>` (`[4, 4]`), `clpc = <03000000>`, `apsc-snooze = <01000000>`, `amx-thrtl = <01000000>`, `cpu-fixed-freq-pll-relock = <01000000>`, `dcs-tvm = <01000000>`, `disp-tvm = <01000000>`, `soc-dpe = <01000000>`, `ane-dpe = <01000000>`, `ane-acg-hack = <01000000>`, `ane-dpe = <01000000>`.

### 2.6 `ApplePMP` (`id 0x10000048c`) & `pmp@3BC00000`

- **Live `ApplePMP`**: Exposes `IOClass = "ApplePMP"`, `IOProviderClass = "RTBuddyEndpointService"`, `IONameMatched = "PMPEndpoint1"`, `IOUserClientClass = "ApplePMPUserClient"`, `IOPlatformWakeAction = 610`, `IOPlatformSleepAction = 610`.
  - `ApplePMPThermal` has `0` active instances in `IOKitDiagnostics`.
  - `LifetimeServoDieTemperatureTargetPropertyKey` (written by `thermalmonitord`'s `LifetimeServoController` via `IORegistryEntrySetCFProperty` per `03-powerd-thermal.md` §2.3) is not currently materialized as a retained property on `ApplePMP`.
- **Parent `iop-pmp-nub` (`AppleA7IOPNub`)**: `firmware-name = "t8103pmp"`, `KDebugCoreID = 14`, `dram-capacity = 8`, `user-power-managed = 1`, `energy-model-dram-configs`.

### 2.7 `IOPMrootDomain` (`id 0x10000022d`), `pmset`, Preferences & Notify State

- **`IOPMrootDomain` Key Properties**:
  - `Supported Features` (9 keys): `WakeByCalendarDate` (`32964615`), `MaintenanceWakeCalendarDate` (`33030151`), `SleepServiceWakeCalendarKey` (`33095687`), `PowerByCalendarDate` (`33161223`), `PowerRelativeToShutdown` (`33292295`), `WakeOnMagicPacket` (`33357831`), `WakeRelativeToSleep` (`33226759`), `AdaptiveDimming` (`32899079`), `Hibernation` (`32833543`).
  - **Notable absences**: Neither `HighPowerMode` nor `LowPowerMode` nor `SleepServices` (as an explicit key) appears in `IOPMrootDomain`'s `Supported Features`.
  - `IOPowerManagement`: `{"ChildrenPowerState"=0,"DevicePowerState"=4,"CurrentPowerState"=4,"CapabilityFlags"=2,"MaxPowerState"=4}`
  - `System Capabilities = 15`, `IOSleepSupported = Yes`, `Hibernate Mode = 0`, `Hibernate File Min = 4294967296`, `Standby Enabled = No`, `SleepDisabled = No`, `DestroyFVKeyOnStandby = No`, `IOPMSystemSleepType = 7`, `SystemPowerProfileOverrideDict = {}`, `Wake Reason = "smc.70070000 lid SMC.OutboxNotEmpty"`.
- **`pmset -g cap` (Capabilities for AC Power)**:
  - Lists: `displaysleep`, `disksleep`, `sleep`, `womp`, `standby`, `powernap`, `ttyskeepawake`, `hibernatemode`, `hibernatefile`, `tcpkeepalive`, **`lowpowermode`**.
  - **Does NOT list `highpowermode`** (corroborating `03-powerd-thermal.md` §1.1 & §1.6: `HighPowerMode` is unsupported on `MacBookAir10,1`).
- **`pmset -g custom` & `pmset -g everything` (`live` / `therm` / `sysload` / `stats`)**:
  - Both AC and Battery have `lowpowermode 0`, `hibernatemode 0`, `powernap 0`, `womp 0`, `SleepServices 0`, `displaysleep 45`, `sleep 45`, `disksleep 10`, `ttyskeepawake 1`, `tcpkeepalive 0`; `standby` is `1` on Battery / `0` on AC; `lessbright 1` on Battery.
  - `pmset -g therm`: no thermal warning, performance warning, or CPU power limit recorded.
  - `pmset -g sysload`: `combined level = OK`, `user level = OK`, `battery level = Great`, `thermal level = Great`.
  - `pmset -g systemstate`: `Current System Capabilities are: CPU Graphics Audio Network`, `Current Power State: 4`.
- **Live Plists & Darwin Notification State**:
  - `notifyutil -g`: `com.apple.system.lowpowermode = 0`, `com.apple.system.highpowermode = 0`, `com.apple.system.thermalpressurelevel = 0`.
  - `/Library/Preferences/SystemConfiguration/OSThermalStatus.plist`: `{"CLTMStatus" => 3, "OSThermalNotificationLoggingEnabled" => 0}` (no `LifetimeServo*` overrides set).
  - `/Library/Preferences/com.apple.PowerManagement.69F0BF7C-74A2-580D-8EAB-76E23692A436.plist`: `"LowPowerMode" => 0` under both `"AC Power"` and `"Battery Power"`.

---

## 3. Boot-Arg & `sysctl` Cross-Verification and Undocumented XNU Knobs

### 3.1 Verification of `01-clpc-soctuner.md` & `03-powerd-thermal.md` Surfaces on `RELEASE_ARM64_T8103`

| Mechanism | Claim in `01` / `03` Reports | Live `RELEASE_ARM64_T8103` Host Verification |
|---|---|---|
| `AppleT8103CLPCv3` `sysctlbyname("kern.sched")` -> `"edge"` | `01` §1.3 (`0xfffffe000a1aaecc`) | **Confirmed**: `sysctl kern.sched` returns `edge` (`Timeshare scheduler implementation`), enabling Edge scheduler mode in CLPC. |
| `AppleT8103CLPCv3` 533 CLPC property boot-args + `handle-non-monotonic-power` | `01` §1.2: gated by `PE_i_can_has_debugger(0) != 0` | **Confirmed inert on `RELEASE`**: `kern.version` is `RELEASE_ARM64_T8103` (`PE_i_can_has_debugger(0) == 0`); 526/533 properties in `AppleCLPC` remain immutable at DT/compiled defaults. |
| `AppleT8103CLPCv3` 7 `RELEASE`-writable IORegistry keys | `01` §1.4: 5 published (`+0=1`), 2 unpublished (`+0=0`) | **Confirmed**: Exact 5 published keys (`#clpc-analysis-level`, `#clpc-profile-level`, `` `pkg-avg-therm-power-target ``, `` `pkg-hip-power-target ``, `` `pkg-low-power-target ``) appear on live `AppleCLPC`; `#clpc-start-trace` and `!clpc-dev-intrs-timeout` do not. |
| `AppleT8103CLPCv3` `IOReportLegend` entitlement gate | `01` §1.5 (`com.apple.private.clpc.reporting`) | **Confirmed**: `AppleCLPC` sets `IOReportLegendPublic = Yes`, yet unentitled `ioreg` receives no `IOReportLegend` property. |
| `AppleT8020SOCTuner` DT preconditions & debugger gate | `01` §2.1–2.2 | **Confirmed**: `soc-tuning`, `fb-caching`, `mcc-power-gating`, `sbr-clk-gating-wa` all exist on `soc-tuner` nub; `AppleT8020SOCTuner` omits `IOReportLegend`/`IOReportLegendPublic` (`PE_i_can_has_debugger(0) == 0`). |
| `ApplePassthroughPPM` `CPMSSupported` & overrides | `01` §3.1–3.3 | **Confirmed**: `CPMSSupported = 1`, `BaselineSystemCapability = (50000)`, all override switches (`UseOverride*`) exist in live IORegistry at `0`. |
| `powerd` / `thermalmonitord` `HighPowerMode` unsupported on `J313AP` | `03` §1.1, §1.6, §2.1 | **Confirmed**: `HighPowerMode` is absent from `IOPMrootDomain` `Supported Features` and `pmset -g cap`; `com.apple.system.highpowermode = 0`. |
| `thermalmonitord` `kern.bootargs` (`default_tgraph_disabled`) | `03` §2.4 | **Confirmed**: `kern.bootargs` sysctl exists and returns `amfi_get_out_of_my_way=1 -v`. |

### 3.2 Undocumented & Power/Performance XNU `sysctl` Inventory (Live Host)

Writability below is verified directly against `sysctl -aW` (writable) vs. `sysctl -a` (read-only if absent from `-aW`), and descriptions are exact outputs of `sysctl -d <key>` (`—` = empty description string in XNU).

#### A. Scheduler, Cluster Powerdown & Performance Mode (`kern.*`, `debug.sched*`, `debug.noidle`)

| Sysctl | Live Value | Access (`-W`) | `sysctl -d` Description | Notes / Observed Relevance |
|---|---|---|---|---|
| `kern.sched` | `edge` | Read-only | `Timeshare scheduler implementation` | Read by `AppleT8103CLPCv3` (`_sysctlbyname`) at `init` to enable Edge scheduler mode (`01` §1.3). |
| `kern.suspend_cluster_powerdown` | `0` | **Writable** | `—` | Undocumented XNU knob controlling cluster power-down behavior during suspend/idle paths (`0` = default on M1). |
| `kern.serverperfmode` | `0` | Read-only | `—` | Server performance mode flag (set at boot via `serverperfmode=1` boot-arg on macOS Server configs; `0` on `MacBookAir10,1`). |
| `kern.sched_recommended_cores` | `255` | Read-only | `—` | 8-bit core recommendation bitmask (`0xFF` = all 4 E-cores + 4 P-cores active/recommended, updated via `_sched_perfcontrol_update_recommended_cores` from CLPC). |
| `kern.sched_allow_NO_SMT_threads` | `1` | **Writable** | `—` | Undocumented scheduler SMT/thread exclusion knob (`1` on Apple Silicon). |
| `kern.sched_rt_avoid_cpu0` | `0` | **Writable** | `If 1, choose cpu0 after all other primaries; if 2, choose cpu0 and cpu1 last, after all other cpus including secondaries` | Controls real-time thread placement away from `cpu0`/`cpu1`. |
| `kern.pmcallouttimer` | `2000` | **Writable** | `Power Management Driver Callout Log Timer` | Threshold (ms) for IOKit PM driver callout logging. |
| `kern.pervasive_energy` | `1` | Read-only | `—` | Indicates pervasive energy accounting is active. |
| `debug.sched` | `2` | **Writable** | `scheduler debug` | Undocumented XNU scheduler debug/mode flag (`2` default on T8103). |
| `debug.sched_hygiene_debug_available` | `0` | Read-only | `—` | Indicates scheduler hygiene debug instrumentation is compiled out on `RELEASE`. |
| `debug.noidle` | `0` | **Writable** | `—` | Disables CPU idle power-down/WFI idle loop when non-zero (`0` = idle enabled). |

#### B. Silicon / Bus / GPU / Battery / Idle Hardware Debug Knobs (`debug.iosa.*`, `debug.mcc_*`, `debug.batman`, `debug.iogpu.*`, `iogpu.*`, `machdep.*`)

| Sysctl | Live Value | Access (`-W`) | `sysctl -d` Description |
|---|---|---|---|
| `debug.iosa.idle_power_off_us` | `1000` | **Writable** | `IOSA Idle Power Off Timeout in us` |
| `debug.iosa.power_down_hyst_us` | `0` | **Writable** | `IOSA Power down hyst in us` |
| `debug.iosa.disable_pg_in_intr_filter` | `1` | **Writable** | `IOSA Disable PG in interrupt filter` |
| `debug.iosa.panic_if_irqsts_zero` | `0` | **Writable** | `Panic if IRQSTS is zero before driver clearing it` |
| `debug.iosa.mapper_cache_policy` | `1` | **Writable** | `Select mapper cache flush policy` |
| `debug.iosa.simulated_model` | `0` | **Writable** | `Bifrost simulated model` |
| `debug.mcc_debug` | `2` | **Writable** | `—` |
| `debug.mcc_clampwaycount` | `-1` | **Writable** | `—` |
| `debug.batman` | `3` | **Writable** | `—` |
| `debug.iogpu.wired_lwm_mb` | `0` | **Writable** | `Wired Low Water Mark Megabytes` |
| `debug.iogpu.dynamic_lwm` | `1` | **Writable** | `Dynamic Wired Low Water Mark Enable` |
| `debug.iogpu.wired_limit` | `0` | **Writable** | `Wired Limit Megabytes` |
| `iogpu.wired_lwm_mb` | `0` | Read-only* | `Wired Low Water Mark Megabytes` |
| `iogpu.dynamic_lwm` | `1` | Read-only* | `Dynamic Wired Low Water Mark Enable` |
| `iogpu.wired_limit_mb` | `0` | Read-only* | `Wired Limit Megabytes` |
| `iogpu.debug_flags` | `0` | Read-only* | `Debug Flags` |
| `iogpu.disable_wired_collector` | `0` | Read-only* | `Disable wired memory collector` |
| `machdep.user_idle_level` | `128` | **Writable** | `User idle level heuristic, 0-128` |

*\*Absent from `sysctl -aW` output (or mirrored via writable `debug.iogpu.*`).*

#### C. Timer Coalescing, `kperf`, QoS/IO Throttling, & VM Compressor (`kern.timer*`, `kperf.*`, `debug.lowpri_*`, `vm.*`)

- **Timer Coalescing (all **Writable**, all `sysctl -d` = `—`)**:
  - `kern.timer.coalescing_enabled = 1`, `kern.wq_max_timer_interval_usecs = 50000`, `kern.timer_resort_threshold_ns = 50000000`
  - `kern.timer.longterm.threshold = 0`, `scan_limit = 100000`, `scan_interval = 100000` (plus read-only `qlen = 0`, `scan_pauses = 0`)
  - `kern.timer.scan_limit = 400000`, `scan_interval = 40000` (plus read-only `deadline_tracking_bin_1 = 48000`, `bin_2 = 120000`, `scan_pauses = 2`, `scan_postpones = 0`)
  - Per-tier coalescing scales & max windows: `bg` (`-5`, `100000000` ns), `kt`/`fp`/`ts`/`tier0`/`tier4`/`tier5` (`3`, `1000000` ns), `tier1` (`2`, `5000000` ns), `tier2` (`1`, `20000000` ns), `tier3` (`-2`, `75000000` ns).
- **`kperf` Limits & Debug**:
  - `kperf.debug_level = 0` (**Writable**, `debug level`)
  - Read-only limits: `kperf.limits.timer_min_period_ns = 50000` (`Minimum timer period in nanoseconds`), `timer_min_bg_period_ns = 1000000` (`Minimum background timer period in nanoseconds`), `timer_min_pet_period_ns = 1000000` (`Minimum PET timer period in nanoseconds`), `timer_min_bg_pet_period_ns = 1000000` (`Minimum background PET timer period in nanoseconds`), `max_action_count = 32` (`Maximum number of kperf actions`).
- **Low-Priority Disk I/O Throttling (`debug.lowpri_throttle_*`, all **Writable**, `sysctl -d` = `—`)**:
  - `debug.lowpri_throttle_enabled = 0`, `max_iosize = 131072`, `tier{1,2,3}_window_msecs = {25,100,500}`, `tier{1,2,3}_io_period_msecs = {40,85,200}`, `tier{1,2,3}_io_period_ssd_msecs = {5,15,25}`.
- **VM Compressor & DarkWake (`vm.*`)**:
  - `vm.compressor_mode = 4` (read-only, `—`), `vm.compressor_is_active = 1`, `vm.compressor_available = 1`, `vm.compressor_timing_enabled = 0` (writable), `vm.compressor_eval_period_in_msecs = 250` (writable), `vm.darkwake_mode = 0`, `vm.cluster_direct_write_wired = 0`.
