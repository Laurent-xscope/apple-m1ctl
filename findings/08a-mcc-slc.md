# `AppleT8103MemCacheController` / `AppleMemCacheController` & `AppleMCCUserClient` (SLC / MCC / DCS)

- **Binaries**:
  - `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleT8101` (`AppleT8103MemCacheController`, `MCPolicyMgrT8103`)
  - `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleARMPlatform` (`AppleMemCacheController`, `AppleMCCUserClient`, `MCPolicyMgrPMP`)
- **Platform**: `RELEASE_ARM64_T8103` (macOS 15.7.4 `24G517`)

---

## 1. Boot-Args & `sysctl` Interfaces (`AppleMemCacheController::start` @ `0xfffffe00091f0800`)

All boot-args in `AppleMemCacheController::start` (`0xfffffe00091f0800`) and `AppleT8103MemCacheController::start` (`0xfffffe000a173b74`) are parsed via `_PE_parse_boot_argn` without `PE_i_can_has_debugger`:

| Surface | Type / Default | Effect & `RELEASE` Status |
|---|---|---|
| `debug.mcc_debug` (`0xfffffe000c31ee58`) | Writable `int` (`sysctl`, default `2` on T8103) | Controls `gMccDebug` logging verbosity (`mcc_debug` boot-arg also parsed). |
| `debug.mcc_clampwaycount` (`0xfffffe000c31eea8`) | Writable `int` (`sysctl`, default `-1`) | Clamps SLC way count (`-1` = all ways enabled; `0` via `-disable_mcc` or DT `disable-mcc` skips switching M$ into cache mode). |
| `mcache-pmp` (boot-arg / DT) | `uint32` (`0` on T8103) | Enables `MCPolicyMgrPMP` and `MCCommandQueue` for PMP-managed cache size updates (`*((_DWORD *)this + 37)`). |
| `dcs_channel_enable_mask` (boot-arg) | `uint32` | Overrides DT `dcs-channel-enable-mask` (`dcs_num_channels` = `4`). |
| `-dcs_enable_thermal_loop` / `dcs-thermal-loop-timeout` | `uint32` (`1..1000` ms) | Enables DCS ODTS thermal loop. |

**Performance Verdict**: On T8103, `debug.mcc_clampwaycount = -1` (all 8 MiB / `0x800000` bytes SLC ways active) is already optimal. Lowering it reduces SLC capacity; setting `-disable_mcc` disables the System Level Cache entirely. `debug.mcc_debug` should remain `<= 2` (`>= 3` adds `os_log` overhead on platform/power transitions).

---

## 2. `AppleMCCUserClient` (`0xfffffe00091d7aec`, `0xfffffe00091d7ebc`)

### Access Gate (`AppleMCCUserClient::initWithTask` @ `0xfffffe00091d7aec`)
- Checks `IOTaskHasEntitlement(task, "com.apple.private.mcc.datacollection-access") == *kOSBooleanTrue` (`*((_BYTE *)this + 217) = 1`).
- Otherwise requires `clientHasPrivilege(task, "root") == 0 && PE_i_can_has_debugger(0) != 0`.
- **On `RELEASE`**, `root` alone is **rejected**; only callers holding `com.apple.private.mcc.datacollection-access` (with AMFI off) can open `AppleMCCUserClient`.

### `externalMethod` Selectors (`0xfffffe00091d7ebc`)
| Selector | Input / Output | Gate | Behavior |
|---|---|---|---|
| `1..4` | scalar/struct | `initWithTask` | Query / configure MCC perf counter slots |
| `5`, `6` | `scalarIn=1` / `structOut=112*N` | `initWithTask` | `dumpDataStream` / `dumpDataStreams` (112-byte `dataStreamInfo` records) |
| `7`, `8` | `structIn >= 16` (`stream <= 0x41`) | `initWithTask` | `enableDataStreamForTest` (stream quota testing) |
| `12` | `scalarIn=2` | `initWithTask` | `configurePeriodicTracer` |
| `13` | `scalarIn=1` | `initWithTask` | `MCPolicyMgrPMP::testMode(bool)` (`0xe00002d8` if datastreams unconfigured) |
| `14..16` | scalar / struct | `*(this+217)==1` (`.datacollection-access`) | Data collection enable/disable/dump |
| `17` | `scalarOut=2` | `initWithTask` | `AppleMemCacheController::getCacheSize` |
| `18` | `scalarIn=1` | `initWithTask` | `AppleMemCacheController::updateCacheSize` (returns `0xe00002c7` `kIOReturnUnsupported` if `mcache-pmp == 0`) |
| `19..22` | `scalarIn=1` | `initWithTask` | `_mccSelect{DCS,MCC}Dynamic{Clock,Power}GateMode` (vtable `+2368..+2400`) |

---

## 3. `AppleT8103MemCacheController` (`0xfffffe000a173b74`, `0xfffffe000a17577c`)

- Initializes `MCPolicyMgrT8103` with `0x800000` (8 MiB SLC).
- On `gIOPlatformActiveActionKey` (`0xfffffe000a17577c`), calls `_updateMccEcc()`, `_mccApplyTunables()` (configures `kDisplay_FBReplay` stream entry `11`), and restores AMC perf counter configs.
- `callPlatformFunction` vtable exposes `AppleT8103MemCacheModeFunction`, `AppleT8103MemCacheFlushFunction`, `AppleT8103MemCachePanicFunction`, and `AppleT8103AMCPerfFunction` to kernel callers (`AppleT8020SOCTuner`).
- **Practical takeaway**: No hidden `RELEASE` performance unlock exists in `AppleT8101` beyond keeping `debug.mcc_clampwaycount = -1` (already default).
