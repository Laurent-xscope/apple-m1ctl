# M1 (T8103) Power & Thermal Tuning Surfaces: `AppleT8103CLPCv3`, `AppleT8020SOCTuner`, and `ApplePassthroughPPM`

Target system: Apple Silicon T8103 (M1), macOS 15.7.4 (`24G517`), `RELEASE_ARM64_T8103` extracted KEXTs:
1. `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleT8103CLPCv3`
2. `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleT8020SOCTuner`
3. `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePassthroughPPM`

---

## Executive Summary: Production (`RELEASE_ARM64_T8103`) vs. Gated Surfaces

| Component | Production (`RELEASE`) Tunable Surfaces | Gated (`DEVELOPMENT`/`DEBUG`, Entitlement, or DT/Fuse) |
|---|---|---|
| **`AppleT8103CLPCv3`** | **16 unconditional boot-args** (incl. `clpc-disable-cpu-turbo`, `clpc-cpu-min-perf-config`, `cpus`, `pmp`, `ane-disabled`, `ppz`, `pz`).<br>**7 runtime-writable IORegistry properties** via `AppleCLPC::setProperties` (`root` only, no private entitlement): `#clpc-analysis-level`, `#clpc-profile-level`, `#clpc-start-trace`, `!clpc-dev-intrs-timeout`, `` `pkg-avg-therm-power-target ``, `` `pkg-hip-power-target ``, `` `pkg-low-power-target ``.<br>**1 `sysctlbyname` read**: `kern.sched` (`"edge"`). | **533 CLPC config properties as boot-args** + `handle-non-monotonic-power` boot-arg: gated behind `PE_i_can_has_debugger(0) != 0`.<br>**526 of 533 CLPC properties**: `PropertySetter.writable` (`+1`) is compiled to `0` on `RELEASE` (immutable at runtime; DT `ApplePMGRNub` properties only).<br>**`AppleCLPCUserClient` selectors**: Sel 0 requires `root` + `com.apple.private.clpc.analysis`; Sel 4 (System Policy: Game/Sustainable/HiP/Tasking; note LowPower/Dock/Contextual return `kIOReturnUnsupported`) requires `root` + `com.apple.private.clpc.policy`; Sel 5 requires `com.apple.private.clpc.reporting`; Sel 6 requires `root` + `com.apple.private.clpc.seeding`; `hasInternalAccess` (`+227`) is hardcoded off. |
| **`AppleT8020SOCTuner`** | **5 unconditional boot-args** (only effective if the corresponding DT property exists on `ApplePMGRNub`): `soc-tuning`, `fb-caching`, `mcc-power-gating`, `dcs-power-gating`, `sbr-clk-gating-wa`.<br>**No** `IOUserClient`, **no** `setProperties`, **no** `sysctl`. | **`soc-tuner-debug`** boot-arg and `IOReportLegend`/`IOReportLegendPublic` publishing: gated behind `PE_i_can_has_debugger(0) != 0`.<br>8 other hardware WA/config flags (`fr-scaling-wa`, `usb-audio-wa`, `cio-config`, `ane-gpu-mccpwrgt`, `gpu-dpe-sync`, `vdd-cio-pg`, `cio-reconfig-wait-enable`, `mcc-configs`, `devices`) are DT-only. |
| **`ApplePassthroughPPM`** | **3 unconditional boot-args**: `ppm_power` (in `ApplePPMCPMS::initLocal` — forces `UseOverrideSystemCapability=1` & `OverrideSystemCapability`), `tGraphClient` (`2` enables PPM tGraph mode), `ppm_cpms` (overrides `cpms-supported-client-ids` bitmask).<br>**`ApplePPM::setProperties` / `ApplePPMCPMS::setProperties`**: 192 scalar + 16 array override keys (`OverrideSystemCapability`, `OverrideOperationMode`, `FullOperationModePowerFraction`, `OverridePowerServoControlEfforts`, `OverrideClientPowerBudgets`, `OverrideBrownoutRisk*`, `Client0..8Carrots`, etc.) — **no** `PE_i_can_has_debugger` or entitlement check inside the KEXT itself (subject only to IOKit/sandbox caller access). | **`ppm_flags`, first `ppm_power`, and `ppm_debug`** in `ApplePPM::initLocal`: gated behind `PE_i_can_has_debugger(0) != 0`.<br>**`ApplePPMUserClient`** (41 selectors, `0..40`): `start()` requires `com.apple.private.ppm.superclient` or `com.apple.private.ppm.client`. Privileged controls (`setBudget`, `setDebugFlag`, `setEnableAutoControl`, `setPowerBudget`, `setDetailedThermalBudgets`) additionally require `com.apple.private.ppm.superclient`. |

> **Note on `RELEASE_ARM64_T8103` KEXT environment:** None of the three KEXTs call `sysctl_register_oid`. All kernel-to-KEXT external calls in extracted slices appear as direct kernelcache `BL 0xFFFFFE0008...` targets:
> - `0xFFFFFE0008FEEA4C` = `_PE_parse_boot_argn`
> - `0xFFFFFE0008FF0D24` = `_PE_i_can_has_debugger`
> - `0xFFFFFE0008FB0A54` = `_IOTaskHasEntitlement`
> - `0xFFFFFE0008F71B58` = `IOUserClient::clientHasPrivilege`
> - `0xFFFFFE0008D04F0C` = `_sysctlbyname`

---

## 1. `com.apple.driver.AppleT8103CLPCv3`

### 1.1 Unconditional Boot Arguments (`RELEASE` Active)

Parsed via `PE_parse_boot_argn` (`BL 0xFFFFFE0008FEEA4C`) without checking `PE_i_can_has_debugger`:

| Boot-arg | Type / Size | Default | Function & VA | Effect |
|---|---|---|---|---|
| `clpc-debug` | `uint32_t` (4B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a3848` / call `0xfffffe000a1a3888`) | Sets `clpc::debug_level` (`0xfffffe000c38fd38`). |
| `clpc-assert-energy` | `uint32_t` (4B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a38a0`) | Sets `clpc::panic_on_bad_nub_energy` (`0xfffffe000c3869dc`). |
| `clpc-assert-node-energy` | `uint32_t` (4B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a38b8`) | Sets `clpc::panic_on_bad_node_energy` (`0xfffffe000c38fd3c`). |
| `-restore` | flag (0B) | absent | `AppleCLPC::start` (`0xfffffe000a1a38cc`) | If present, clears `clpc::panic_on_bad_node_energy = 0`. |
| `clpc-cpu-min-perf-config` | `uint32_t` (4B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a3934`) | Sets `clpc::override_minimum_perf_configuration` (`0xfffffe000c38fd78`); read in `clpc::CLPC::init` (`0xfffffe000a1a9440`) to override minimum CPU perf state configuration (upper byte `>> 16` indexes cluster/perf table). |
| `clpc-enable-tg-block` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a394c`) | Sets `clpc::enable_thread_block_callouts` (`0xfffffe000c3869e0`), checked in scheduler block/unblock callbacks (`0xfffffe000a1ac5ec`, `0xfffffe000a1ac674`). |
| `clpc-assume-new-budgets` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a3964`) | Sets `clpc::assume_cpms_budgets_updated` (`0xfffffe000c3869e2`), used in `PackageLimiter::update1s` (`0xfffffe000a18814c`) and `PackageLimiter::update100ms` (`0xfffffe000a188704`). |
| `cpu-critical-create-enable` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a397c`) | Sets `clpc::cpu_critical_group_create_enable` (`0xfffffe000c38fd7c`). |
| `clpc-disable-pmc` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a3994`) | Sets `clpc::disable_pmc_voter_interface` (`0xfffffe000c38fd7d`). |
| `clpc-disable-perf-map-warp` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a39ac`) | Sets `clpc::disable_perf_map_warp` (`0xfffffe000c38fd7e`). |
| `clpc-disable-cpu-turbo` | `uint8_t` (1B) | `0` | `AppleCLPC::start` (`0xfffffe000a1a39c4`) | Sets `clpc::disable_cpu_turbo` (`0xfffffe000c38fd7f`); checked in `clpc::CLPC::init` (`0xfffffe000a1a9078`) to cap CPU DVFM states below turbo. |
| `cpus` | `int32_t` (4B) | `8` | `clpc::cpu::Topology::initStaticCPUTopology` (`0xfffffe000a19c6dc` / call `0xfffffe000a19c858`) | Clamps active core count to `[1, 8]` and masks out cores/clusters above `cpus` from E/P cluster masks. |
| `pmp` | `uint32_t` (4B) | DT `pmp` (`0` -> enabled) | `clpc::CLPC::init` (`0xfffffe000a1a7a24` / call `0xfffffe000a1a7b70`) | Sets `this+0x48 = (val == 0)`. Setting `pmp=1` disables PMP mode. |
| `ane-disabled` | `uint32_t` (4B) | DT `ane-disabled` (`0`) | `clpc::CLPC::init` (`0xfffffe000a1a7c14`) | Sets `this+0x8 = (val == 1)`. Disables ANE perf registration in `registerPerfDevice`. |
| `ppz` | `int32_t` (4B) | `1` | `PropertyFactory::power_package_zone<0>` (`0xfffffe000a1cffbc` / call `0xfffffe000a1cfff0`) | If `ppz=0`, forces `*a1 = 0xFFFF8000` in package power zone handler. |
| `pz` | `int32_t` (4B) | `1` | `PropertyFactory::power_cpu_zone<0>` (`0xfffffe000a1d081c` / call `0xfffffe000a1d0850`) | If `pz=0`, forces `*a1 = 0xFFFF0000` in CPU power zone handler. |

Verified decompiled snippet (`AppleCLPC::start` at `0xfffffe000a1a3848`):
```c
MEMORY[0xFFFFFE0008FEEA4C]("clpc-debug", &clpc::debug_level, 4);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-assert-energy", &clpc::panic_on_bad_nub_energy, 4);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-assert-node-energy", &clpc::panic_on_bad_node_energy, 4);
if ( MEMORY[0xFFFFFE0008FEEA4C]("-restore", 0, 0) != 0 )
  clpc::panic_on_bad_node_energy = 0;
...
MEMORY[0xFFFFFE0008FEEA4C]("clpc-cpu-min-perf-config", &clpc::override_minimum_perf_configuration, 4);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-enable-tg-block", &clpc::enable_thread_block_callouts, 1);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-assume-new-budgets", &clpc::assume_cpms_budgets_updated, 1);
MEMORY[0xFFFFFE0008FEEA4C]("cpu-critical-create-enable", &clpc::cpu_critical_group_create_enable, 1);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-disable-pmc", &clpc::disable_pmc_voter_interface, 1);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-disable-perf-map-warp", &clpc::disable_perf_map_warp, 1);
MEMORY[0xFFFFFE0008FEEA4C]("clpc-disable-cpu-turbo", &clpc::disable_cpu_turbo, 1);
```

Verified decompiled snippet (`clpc::CLPC::init` at `0xfffffe000a1a7a24` & `clpc::cpu::Topology::initStaticCPUTopology` at `0xfffffe000a19c6dc`):
```c
// clpc::CLPC::init (0xfffffe000a1a7a24)
if ( v9 != 0 ) {
  v627.val[0].i32[0] = *(DWORD *)(v9->getBytesNoCopy()); // DT "pmp"
  MEMORY[0xFFFFFE0008FEEA4C]("pmp", &v627, 4);
  v10 = v627.val[0].i32[0] == 0;
} else { v10 = true; }
*(_BYTE *)(v5 + 72) = v10;

v11 = provider->getProperty("ane-disabled");
if ( v12 != 0 ) {
  v627.val[0].i32[0] = *(DWORD *)(v12->getBytesNoCopy());
  MEMORY[0xFFFFFE0008FEEA4C]("ane-disabled", &v627, 4);
  v13 = v627.val[0].i32[0] == 1;
} else { v13 = false; }
*(_BYTE *)(v5 + 8) = v13;

// clpc::cpu::Topology::initStaticCPUTopology (0xfffffe000a19c858)
v31 = 8;
result = MEMORY[0xFFFFFE0008FEEA4C]("cpus", &v31, 4);
```

### 1.2 Debugger-Gated Boot Arguments & Device Tree Properties (`clpc::CLPC::initProperties`)

In `clpc::CLPC::initProperties` (`0xfffffe000a1b5200`), CLPC iterates over the 533 entries of `clpc::merged_names` (`0xfffffe000c388848`, 56-byte stride) and `clpc::merged_setters` (`0xfffffe00080eb980`, 24-byte stride) configured in `clpc::T8103CLPC::initPropertyNamesAndSetters` (`0xfffffe000a1ce410`).

- **Gating (`DEVELOPMENT`/`DEBUG` vs `RELEASE`):** For every property, `PE_i_can_has_debugger(0)` (`0xfffffe000a1b5238`, `BL 0xFFFFFE0008FF0D24`) is checked. Only if `PE_i_can_has_debugger(0) != 0` is `PE_parse_boot_argn(&name[strip_prefix], &val, 4)` called (where `strip_prefix = 1` if the first char is `#`, `` ` ``, `~`, or `!`). On `RELEASE_ARM64_T8103`, all 533 property boot-args are **ignored**; CLPC instead checks `ApplePMGRNub->getProperty(&name[strip_prefix])` (Device Tree `OSData` 32-bit value) and otherwise falls back to the compiled-in default (`*(uint32_t *)(entry + 36)`).
- The exact same `PE_i_can_has_debugger(0)` gate applies to `handle-non-monotonic-power` (`0xfffffe0007623374`) in `clpc::power::CPUCorePowerMap::init` (`0xfffffe000a18b3f0` / `0xfffffe000a18b43c`..`0xfffffe000a18b454`).

Verified decompiled snippet (`clpc::CLPC::initProperties` at `0xfffffe000a1b5200`):
```c
v8 = MEMORY[0xFFFFFE0008FF0D24](0); // PE_i_can_has_debugger(0)
...
v17 = *v15;
v18 = (v17 == '#' || v17 == '`' || v17 == '~' || v17 == '!');
v28 = 0;
if ( v9 == 0 || MEMORY[0xFFFFFE0008FEEA4C](&v15[v18], &v28, 4) == 0 ) {
  v19 = (*(...)(*(_QWORD *)(a1 + 16) + 728LL))(*(_QWORD *)(a1 + 16), &v16[v18]); // getProperty
  v20 = OSDynamicCast(OSData, v19);
  v21 = v20 ? *(uint32_t *)v20->getBytesNoCopy() : *(uint32_t *)(v12 + 36);
  v28 = v21;
}
```

Other Device Tree `getProperty` lookups in `AppleT8103CLPCv3`:
- `clpc::pmgr::DashboardManager<true>::initWithProvider` (`0xfffffe000a1a7598`): `function-clpc_clvr_read_0`, `function-clpc_clvr_peek_0`, `interrupts`, `ptd-ranges`.
- `clpc::CLPC::registerPerfDevice` (`0xfffffe000a1bb570`): `gIODTTypeKey` (`"ane"`, `"sgx"`, `"scaler"`), `"ane-id"`.
- `clpc::CLPC::init` (`0xfffffe000a1ab918`): `` "`cpu-peak-power-max-w2r" ``.

### 1.3 `sysctl` Lookups

- **No OIDs registered**: `_sysctl_register_oid` is not imported.
- **`_sysctlbyname` (`0xfffffe00080e9730`)**: Called once in `clpc::CLPC::init` at `0xfffffe000a1aaecc`..`0xfffffe000a1aaf08` (`BL 0xFFFFFE0008D04F0C`): reads `"kern.sched"` (16-byte buffer) and compares against `"edge"` (`0xfffffe000a1aaeec`). If equal, sets `*(this + 0x4B) = 1` (Edge scheduler mode).

### 1.4 `setProperties` & Runtime-Writable Properties (`RELEASE`)

`AppleCLPC::setProperties` (`0xfffffe000a1a5c6c`) checks `clientHasPrivilege(current_task(), "root") == 0` (`BL 0xFFFFFE0008F71B58` with `"root"`, **no private entitlement required**) and calls `clpc::CLPC::setProperties` (`0xfffffe000a1adc60` -> `0xfffffe000a1add50`).

Crucially, `clpc::CLPC::setProperties` (`0xfffffe000a1add50`) checks **both** `PropertySetter[+2] == 1` (IORegistry settable) **and** `PropertySetter[+1] == 1` (`writable`):
```c
if ( symbol->isEqualTo(key) != 0 && *(_BYTE *)(setter + 2) == 1 ) {
  if ( *(_BYTE *)(setter + 1) == 1
    && (*(setter + 16))(&val, *(setter + 8), flags) != 0 ) {
    if ( *(_BYTE *)setter == 1 ) // publish to IORegistry
      provider->setProperty(symbol, OSNumber::withNumber(val, 32));
    *(_DWORD *)(entry + 40) = val;
  }
}
```
Out of 533 entries in `merged_setters` (`0xfffffe00080eb980`), 524 have `+2 == 1`, **but only 7 have `+1 == 1` (`writable`) in `RELEASE_ARM64_T8103`**. All 526 others (including `#cpu-dynamic-control`, `#cpu-core-mask`, `#cpu-group-fixed-recommendation`, `#cpu-perf-fixed-cluster-0/1`, `#cpu-edge-weight-e-to-p-us`, `#mem-dynamic-control`, `#fabric-dynamic-control`, `#gpu-unified-budget-interface`) have `writable = 0` compiled into `__DATA_CONST.__const` and are **read-only at runtime** on production kernels:

| Index | Property Key (exact `OSSymbol` for `setProperties`) | Default (`uint32_t`) | Publish (`+0`) | Setter VA & Effect |
|---|---|---|---|---|
| 15 | `#clpc-analysis-level` | `0` | `1` | `0xfffffe000a1cf150` (`setSimpleProperty<uint32_t, 0>`) |
| 16 | `#clpc-profile-level` | `0` | `1` | `0xfffffe000a1cf150` (`setSimpleProperty<uint32_t, 0>`) |
| 17 | `#clpc-start-trace` | `0` | `0` | `0xfffffe000a1cf16c` (triggers CLPC kdebug trace dump) |
| 18 | `!clpc-dev-intrs-timeout` | `0` | `0` | `0xfffffe000a1cf150` (device interrupt timeout) |
| 19 | `` `pkg-avg-therm-power-target `` | `0xff000000` (`255.0` W in Q8.24) | `1` | `0xfffffe000a1cf190` -> `clpc::CLPC::setSlowThermalBudget` (`0xfffffe000a1ae0a8`); converts Q8.24 W (`* 2^-24 * 1000.0`) to mW and overrides sustained thermal package power budget. |
| 20 | `` `pkg-hip-power-target `` | `0xff000000` (`255.0` W) | `1` | `0xfffffe000a1cf1ec` -> `clpc::CLPC::setHotInPocketBudget` (`0xfffffe000a1ae134`); overrides HiP package power budget in mW. |
| 22 | `` `pkg-low-power-target `` | `0xff000000` (`255.0` W) | `1` | `0xfffffe000a1cf268` -> `clpc::CLPC::setLowPowerModeBudget` (`0xfffffe000a1ae50c`); if `< 25.0` W, sets low-power budget (`*(float *)(clpc+9524)`) and engages LPM (`atomic_store(v < 25.0, clpc+0x2000+1240)`). Values `>= 25.0` clamp to `65535.0` W (`0xff000000`) and disengage LPM. |

> **Important practical finding:** On `RELEASE_ARM64_T8103`, `root` can tune sustained thermal package power (`` `pkg-avg-therm-power-target ``) and low-power mode package power cap (`` `pkg-low-power-target ``) directly via `IORegistryEntrySetCFProperties` on `AppleCLPC` **without any private entitlement**.

### 1.5 `AppleCLPCUserClient` (`IOUserClient`)

`AppleCLPCUserClient::initWithTask` (`0xfffffe000a1a69f8`) probes 5 privileges/entitlements:
- `+224`: `IOTaskHasEntitlement(task, "com.apple.private.clpc.analysis")`
- `+225`: `IOTaskHasEntitlement(task, "com.apple.private.clpc.policy")`
- `+226`: `IOTaskHasEntitlement(task, "com.apple.private.clpc.reporting")`
- `+227`: `hasInternalAccess()` (`0xfffffe000a1a6c94`) — never populated in `initWithTask`, permanently `0` on `RELEASE`.
- `+228`: `clientHasPrivilege(task, "root") == 0`
- `+229`: `IOTaskHasEntitlement(task, "com.apple.private.clpc.seeding")`

`AppleCLPCUserClient::externalMethod` (`0xfffffe000a1a6b58`) reads `clpc::method_access` (`0xfffffe0007626888`: `[2, 1, 0, 0, 3, 4, 6]`) and dispatches via `clpc::method_dispatch` (`0xfffffe00080eaee0`):

| Selector | `method_access` | Required Privilege / Entitlement | Handler VA & Behavior |
|---|---|---|---|
| `0` | `2` | `root` + `com.apple.private.clpc.analysis` | `0xfffffe000a1a6cb4` -> `AppleCLPC::handleUserClientMethod` (`0xfffffe000a1a5e04`) -> `clpc::CLPC::handleUserClientMethod` (`0xfffffe000a1aea48`). Accepts serialized XML `OSDictionary` with `"method"` (`OSNumber` 1..19 or `OSString`) and `"params"`. Supported: `getVersionInfo`(1), `getStatus`(2), `getProperties`(4), `setProperties`(5, calls `clientSetProperties` `0xfffffe000a1b04cc` — still rejects `wr==0` properties!), `getPerfMap`(6), `getPowerMap`(7), `getPerfDomainInfo`(8), `getDVFMTable`(9), `getTopology`(10), `listThreadGroups`(15), `threadGroupPowerLimit`(19, `0xfffffe000a1b43a0`). Disabled on `RELEASE` (return `0xe00002c2` `-536870206`): `getCurrentStateKTrace`, `getCurrentState`, `getDPE`, `clampThreadGroup`, `getThreadGroup`, `preferThreadGroups`. |
| `1` | `1` | None | `0xfffffe000a1a6f18` -> returns UserClient API version `3` (`*a3[9] = 3`). |
| `2` | `0` | Unreachable (`kIOReturnNotPrivileged`) | `0xfffffe000a1a6f30` |
| `3` | `0` | Unreachable (`kIOReturnNotPrivileged`) | `0xfffffe000a1a6f3c` |
| `4` | `3` | `root` + `com.apple.private.clpc.policy` | `0xfffffe000a1a6f48` -> `AppleCLPC::handleGetSetSystemPolicy` (`0xfffffe000a1a644c`):<br>• `1` LowPowerMode: `handleSetLowPowerMode` (`0xfffffe000a1b6dd8`) returns `kIOReturnUnsupported` (`0xe00002c7`)<br>• `2` GameMode: `handleSetGameMode` (`0xfffffe000a1b6edc`) forwards to `setAGXGameModeKey`<br>• `3` SustainableMode: `handleSetSustainableMode` (`0xfffffe000a1b6f7c`)<br>• `4` HotInPocketMode: `handleSetHotInPocketMode` (`0xfffffe000a1b6df8`)<br>• `5` DockMode: `handleSetDockMode` (`0xfffffe000a1b6fec`) returns `0xe00002c7`<br>• `6` TaskingMode: `handleSetTaskingMode` (`0xfffffe000a1b700c`)<br>• `7` ContextualPowerMode: `handleSetContextualPowerMode` (`0xfffffe000a1b70ec`) returns `0xe00002c7` |
| `5` | `4` | `com.apple.private.clpc.reporting` | `0xfffffe000a1a6fcc` -> returns 32-byte `kReportingObfuscationData`. |
| `6` | `6` | `root` + `com.apple.private.clpc.seeding` | `0xfffffe000a1a6fec` -> `AppleCLPC::handleGetSeedingInfo` (`0xfffffe000a1a6580`). |

Additionally, `clpc::CLPC::copyProperty` (`0xfffffe000a1b54dc`) gates reading `IOReportLegend` behind `IOTaskHasEntitlement(current_task(), "com.apple.private.clpc.reporting")` (`0xfffffe000a1b5530`).

---

## 2. `com.apple.driver.AppleT8020SOCTuner`

`AppleT8020SOCTuner` subclasses `AppleSOCTuner` (`ApplePMGRNub` client). It has **no** `IOUserClient`, **no** `setProperties` override, and **no** `sysctl` references.

### 2.1 Boot Arguments

All boot-args are parsed via `PE_parse_boot_argn` (`0xFFFFFE0008FEEA4C`) in `AppleSOCTuner::start` (`0xfffffe000a171dfc`) and `AppleSOCTuner::getBootArg` (`0xfffffe000a172508`):

| Boot-arg | Gating | Precondition / DT Key | Function & VA | Effect |
|---|---|---|---|---|
| `soc-tuning` | **Production (`RELEASE`)** | DT `"soc-tuning"` must exist on `ApplePMGRNub` | `AppleSOCTuner::start` (`0xfffffe000a171dfc`) | Sets `this+153 = (val != 0)`; enables `setMCCConfig` (`function-mcc_ctrl` cmd `1`, `0xfffffe000a1727e4`). |
| `fb-caching` | **Production (`RELEASE`)** | DT `"fb-caching"` must exist | `AppleSOCTuner::start` (`0xfffffe000a171dfc`) | Sets `this+154 = (val != 0)`; enables `hintFBCaching` (`function-dispidle_ctrl`, `0xfffffe000a172978`). |
| `mcc-power-gating` | **Production (`RELEASE`)** | DT `"mcc-power-gating"` must exist | `AppleSOCTuner::start` (`0xfffffe000a171dfc`) | Sets `this+155 = (val != 0)`; enables `enableMCCPowerGating` (`function-mcc_ctrl` cmd `2`, `0xfffffe000a172888`). |
| `dcs-power-gating` | **Production (`RELEASE`)** | DT `"mcc-power-gating"` must exist | `AppleSOCTuner::start` (`0xfffffe000a171dfc`) | Parsed immediately after `mcc-power-gating`, overriding `this+155 = (val != 0)`. |
| `sbr-clk-gating-wa` | **Production (`RELEASE`)** | DT `"sbr-clk-gating-wa"` must exist | `AppleT8020SOCTuner::initTuner` (`0xfffffe000a172d54`) | Sets `this+300 = (val != 0)`; controls `ApplePMGRNub::enableDeviceAutoClockGating(0, ...)` on SBR clock gating changes (`0xfffffe000a172ee4`). |
| `soc-tuner-debug` | **`PE_i_can_has_debugger(0) != 0` (`DEVELOPMENT`/`DEBUG`)** | None | `AppleSOCTuner::start` (`0xfffffe000a171dfc`) | Sets `this+136 = (val != 0)` for `IOLog` tracing of MCC/DCS/SBR/SPMI/VddCio states. |

Verified decompiled snippet (`AppleSOCTuner::start` at `0xfffffe000a171dfc`):
```c
if ( AppleSOCTuner::getDTProperty(this, "mcc-power-gating", &v30) ) {
  *((_BYTE *)this + 155) = v30 != 0;
  v31 = 0;
  if ( MEMORY[0xFFFFFE0008FEEA4C]("mcc-power-gating", &v31, 4) )
    *((_BYTE *)this + 155) = v31 != 0;
  v31 = 0;
  if ( MEMORY[0xFFFFFE0008FEEA4C]("dcs-power-gating", &v31, 4) )
    *((_BYTE *)this + 155) = v31 != 0;
}
v6 = MEMORY[0xFFFFFE0008FF0D24](0); // PE_i_can_has_debugger(0)
*((_BYTE *)this + 152) = v6 != 0;
if ( v6 != 0 ) {
  v31 = 0;
  if ( MEMORY[0xFFFFFE0008FEEA4C]("soc-tuner-debug", &v31, 4) )
    *((_BYTE *)this + 136) = v31 != 0;
}
```

### 2.2 Device Tree Properties (`ApplePMGRNub`)

Read via `AppleSOCTuner::getDTProperty` (`0xfffffe000a172460`) and `a2->getProperty(...)`:
- `AppleSOCTuner::start` (`0xfffffe000a171dfc`): `soc-tuning`, `fb-caching`, `mcc-power-gating`, `devices`, `#device-sets`, `mcc-configs`, `function-mcc_ctrl`, `function-dispidle_ctrl`, `IOReportLegend` (published with `IOReportLegendPublic = 1` only if `PE_i_can_has_debugger(0) != 0`).
- `AppleT8020SOCTuner::initTuner` (`0xfffffe000a172d54`): `sbr-clk-gating-wa` (`+300`), `fr-scaling-wa` (`+301`), `gpu-dpe-sync` (`+302`), `cio-config` (`+303`), `ane-gpu-mccpwrgt` (`+304`), `usb-audio-wa` (`+305`), `vdd-cio-pg` (`+306`), `cio-reconfig-wait-enable` (`+307`).

---

## 3. `com.apple.driver.ApplePassthroughPPM`

Contains `ApplePPM`, `ApplePPMCPMS`, `ApplePassthroughPPM`, and `ApplePPMUserClient`. There are **no** `sysctl` OIDs or `sysctlbyname` imports.

### 3.1 Boot Arguments

| Boot-arg | Gating | Default | Function & VA | Effect |
|---|---|---|---|---|
| `ppm_power` | **Production (`RELEASE`)** in `ApplePPMCPMS::initLocal` | `0x7FFFFFFF` | `ApplePPMCPMS::initLocal` (`0xfffffe0009f3c3fc` / call `0xfffffe0009f3ca48`) | Sets `UseOverrideSystemCapability = 1` (`0x10000` Q16.16) and `OverrideSystemCapability = [val, val, val]` (system power capability cap in mW). Note: a duplicate check in `ApplePPM::initLocal` IS gated by `PE_i_can_has_debugger`. |
| `tGraphClient` | **Production (`RELEASE`)** | `0` | `ApplePPM::initLocal` (`0xfffffe0009f36cf8` / call `0xfffffe0009f37804`) | When `tGraphClient=2`, configures `ApplePPM` tGraph mode (`this+9232 = 2`) and schedules `tGraphSyncTimeoutHandler`. |
| `ppm_cpms` | **Production (`RELEASE`)** | DT `cpms-supported-client-ids` (`-1` if absent) | `ApplePPMCPMS::establishCPMSSupport` (`0xfffffe0009f3e538` / call `0xfffffe0009f3e5d0`) | Overrides `CPMSSupported` client bitmask (`0` disables CPMS support). |
| `ppm_flags` | **`PE_i_can_has_debugger(0) != 0` (`DEVELOPMENT`/`DEBUG`)** | `0` | `ApplePPM::initLocal` (`0xfffffe0009f36d4c` / call `0xfffffe0009f36e24`) | Controls bitflags for `UseBaselineSystemCapability`, `UseOverrideSystemCapability`, `EnableBatteryModelToSafeHarborFallback`, `EnableBatteryAgingModel`, `UseFreshCellParamsForPmax`. |
| `ppm_debug` | **`PE_i_can_has_debugger(0) != 0` (`DEVELOPMENT`/`DEBUG`)** | `0` | `ApplePPM::initLocal` (`0xfffffe0009f36e80`) | Sets `_debugFlags` (`0xfffffe000c36f398`). |

Verified decompiled snippet (`ApplePPMCPMS::initLocal` at `0xfffffe0009f3ca48`):
```c
v139 = 0x7FFFFFFF;
if ( MEMORY[0xFFFFFE0008FEEA4C]("ppm_power", &v139, 4) != 0 ) {
  MEMORY[0xFFFFFE0008EB48E8]("ApplePPM::initLocal ppm_power %d\n", v139);
  LOBYTE(v3->__vftable) = 1; // this + 9137 (UseOverrideSystemCapability)
  this->setProperty("UseOverrideSystemCapability", 0x10000, 32);
}
```

### 3.2 Device Tree Properties (`ApplePMGRNub`)

- `ApplePPM::initLocal` (`0xfffffe0009f36cf8`): `auto-rate-change`, `droop-timer-interval-ms`, `enable-aging-model`, `enable-battmodel-to-safeharbor`, `clients`, `client_powers`, `client_budgets`, `clients_extra`, `client_powers_extra`, `client_budgets_extra`, `droop-power-removal-factor`.
- `ApplePPMCPMS::establishCPMSSupport` (`0xfffffe0009f3e538`): `cpms-supported-client-ids`.
- `ApplePPMCPMS::initLocal` (`0xfffffe0009f3c3fc`): `cpms-full-mode-load-fraction`, `cpms-full-mode-load-frac-hyst`, `brownout-risk-Pmargin`, `brownout-risk-debounce-time`, `brownout-risk-CE-lane`, `brownout-risk-CE-threshold`, `cpms-min-update-interval`, `maintain-pkg-max-insta-handling`, `maintain-thermal-bdgt-clipping`, `maintain-1s-min-budget-interval`, `cpms-use-centralized-data`, `separate-thermal-budget-adds`, `client-predictive-pmax*`, `client-predictive-horizon-pmax`, `cpms-client-demand-scale`, `interrupt-idx-smc-targets`, `reg-idx-smc-targets`, `is-IOPort-faux-client`, `smc-interface-comm-enabled`, `use-filtered-Rss-I3-I4`, `enable-actual-Ps-Calc`, `ptd-feature-enabled`, `ptd-outbound-min-packet-gap-ms`, `pwr-consumption-input-source`, `btm-enabled`, `dynamic-Pmax-Vcut-enabled`, `dynamic-PMU-Vthr-enabled`, `PMU-pmax-sampling-enabled`.

### 3.3 `setProperties` Tuning & Override Surfaces

`ApplePPM::setProperties` (`0xfffffe0009f3a9c8` -> `ApplePPM::setPropertiesGated` `0xfffffe0009f3aa7c`) and `ApplePPMCPMS::setProperties` (`0xfffffe0009f44da0` -> `ApplePPMCPMS::setPropertiesGated` `0xfffffe0009f44e54`) accept `OSDictionary` property writes **without** any `PE_i_can_has_debugger`, `IOTaskHasEntitlement`, or `clientHasPrivilege` check inside the KEXT itself (gated only by standard IOKit/sandbox caller restrictions on `IORegistryEntrySetCFProperties`).

Key override/tuning families (out of 60 scalar + 4 array keys in `ApplePPM` and 132 scalar + 12 array keys in `ApplePPMCPMS`):
- **System Power & Operation Mode Overrides**: `UseBaselineSystemCapability`, `BaselineSystemCapability` (array), `UseOverrideSystemCapability`, `OverrideSystemCapability` (array), `UseOverrideOperationMode`, `OverrideOperationMode`, `FullOperationModePowerFraction`, `FullOperationModePowerFractionHyst`, `UseOverrideAllowPolicyRun`, `OverrideAllowPolicyRun`.
- **Client Budgets & Power Servo Overrides**: `UseOverrideClientPowerBudgets`, `OverrideClientPowerBudgets` (array), `UseOverridePowerServoControlEfforts`, `OverridePowerServoControlEfforts` (array), `PowerServoGains` (array), `PowerServoIntegratorMinimums` (array), `ClientDemandScaleFactor` (array), `Client0Carrots`..`Client8Carrots`.
- **Droop & Brownout Controls**: `DroopUtilizationTarget0`, `DroopUtilizationKiUp0`, `DroopUtilizationKiDown0`, `DroopPowerRemovalFactor0`, `UseOverrideDroopControlEffort`, `OverrideDroopControlEffort`, `UseOverrideUnDroopControlEffort`, `OverrideUnDroopControlEffort`, `OverrideBrownoutRiskNotif` (writes SMC key `'PwrS'`), `OverrideDisableBrownoutRiskShutdownTrigger`, `OverrideBrownoutRiskPmargin`, `OverrideBrownoutRiskDebounceTime`, `OverrideBrownoutRiskCELane`, `OverrideBrownoutRiskCEThreshold`.
- **Battery Model & PMU Overrides**: `EnableBatteryAgingModel`, `UseFreshCellParamsForPmax`, `ForceBatteryModelFallback`, `UseOverrideBatteryPowerConsumptionPMU`, `OverrideBatteryPowerConsumptionPMU` (array), `UseOverrideBatteryInput*` / `OverrideBatteryInput*` (Temp, DOD, Iss, V, Rss, Qmax, MeasuredPu/Ps/Pp/Pb, RaTable, TimeScales).

### 3.4 `ApplePPMUserClient` (`IOUserClient`)

- **Entitlement Gate (`ApplePPMUserClient::ApplePPMUserClient` `0xfffffe0009f4a998` & `start` `0xfffffe0009f4bbc4`)**:
  - `copyClientEntitlement(task, "com.apple.private.ppm.superclient") != NULL` -> sets `*(this + 248) = 1` (superclient) and succeeds.
  - Otherwise requires `copyClientEntitlement(task, "com.apple.private.ppm.client") == kOSBooleanTrue`; all unentitled processes are rejected at `start()`.
- **External Methods (`ApplePPMUserClient::externalMethod` `0xfffffe0009f4ba04`, `sMethods` `0xfffffe000804f298`, selectors `0..40`)**:
  - **Superclient-gated (`*(this + 248) == 1`, returns `0xe00002c1` otherwise)**:
    - Sel `15` (`sSetBudget` `0xfffffe0009f4ad20` -> `setBudget` `0xfffffe0009f4c570`)
    - Sel `17` (`sSetDebugFlag` `0xfffffe0009f4ae00` -> `setDebugFlag` `0xfffffe0009f4c634`)
    - Sel `20` (`sSetEnableAutoControl` `0xfffffe0009f4ae88` -> `setEnableAutoControl` `0xfffffe0009f4c664`)
    - Sel `28` (`sSetPowerBudget` `0xfffffe0009f4b1f0` -> `setPowerBudget` `0xfffffe0009f4ce90`)
    - Sel `35` (`sSetDetailedThermalBudgets` `0xfffffe0009f4b6d8` -> `setDetailedThermalBudgets` `0xfffffe0009f4d4b8`)
  - **Client-accessible (with `com.apple.private.ppm.client`)**:
    - Sel `0..14` (legacy WatchPPM / open / close / admissionCheck / startActivity / stopActivity), Sel `23` (`sPushTelemetry`), Sel `24` (`sSetBattModelParams`), Sel `26` (`sRegisterClient`), Sel `27` (`sRequestPowerBudget` `0xfffffe0009f4b134`), Sel `29..34` (`sGetClientState`, `sGetCPMSControlState`, `sAckClientBudget`, `sGet/SetClientCurrentPowerConsumption`, `sGetCPMSBatteryPmaxState`), Sel `38..40` (`sRequestPowerBudgetWithPowerProfileHint`, `sGetDefaultPowerProfile`, `sUpdateClientPredictiveProperties`).
