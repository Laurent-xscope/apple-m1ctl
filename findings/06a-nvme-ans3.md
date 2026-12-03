# IONVMeFamily (`AppleANS3NVMeController` / `IONVMeController` / `IOEmbeddedNVMeBlockDevice`) Reverse Engineering Report

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.iokit.IONVMeFamily` (`com.apple.iokit.IONVMeFamily`)
- **Platform / Build Target**: `RELEASE_ARM64_T8103` (macOS 15.7.4 24G517 kernelcache extraction)
- **Hashes & Image Base**:
  - Base VA: `0xfffffe0007937d50`
  - MD5: `ea7b22e04e782e83015c7caeb3610976`
  - SHA-256: `bd2e6794226caf741f1f077f9303b39e4e035b7dddbd5ba44477e364cee9e49c`

## Class Hierarchy Verified in Binary

MetaClass registrations confirm the exact inheritance chains:
- `AppleANS3NVMeController` (`0xfffffe000affe7c8`, size `2488`) → `AppleANS2CGNVMeController` (`0xfffffe000b006a24`, size `2488`) → `AppleANS2NVMeController` → `AppleEmbeddedNVMeController` → `AppleNVMeController` → `IONVMeController`
- `AppleANS3CGv2Controller` (`0xfffffe000affcbb8`, size `2488`) → `AppleANS2CGv2Controller`
- `IOEmbeddedNVMeBlockDevice` (`0xfffffe000b0082c0`, size `520`) → `IONVMeBlockStorageDevice` → `IOBlockStorageDevice`

```c
// AppleANS3NVMeController::MetaClass::MetaClass (0xfffffe000affe7c8)
result = OSMetaClass::OSMetaClass(this, "AppleANS3NVMeController", &AppleANS2CGNVMeController::gMetaClass, 2488);
*(_QWORD *)result = &unk_FFFFFE00083754B0;

// IOEmbeddedNVMeBlockDevice::MetaClass::MetaClass (0xfffffe000b0082c0)
result = OSMetaClass::OSMetaClass(this, "IOEmbeddedNVMeBlockDevice", &IONVMeBlockStorageDevice::gMetaClass, 520);
*(_QWORD *)result = &unk_FFFFFE0008377E28;
```

Note that `AppleANS3NVMeController` (`0xfffffe000affea18` constructor, vtable `0xfffffe00083746c8`) only overrides 10 non-boilerplate methods (`probe`, `SetSQEntry`, `EnableLinearSQ`, `GetSQIndex`, `RingSQTailDoorbell`, `SubmitCommand`, `GetNVMePPLProtocolVersion`, `GetMaxPendingCommands`, `setProperties`, `GetVirtualCardSize`) and inherits all power management, gating, firmware table, tunable, and user-client behavior from `AppleANS2CGNVMeController` / `AppleANS2NVMeController` / `AppleEmbeddedNVMeController` / `AppleNVMeController` / `IONVMeController`.

---

## 1. Boot-Args, DeviceTree & `getProperty` Lookups (`RELEASE`-Active vs Debugger-Gated)

### 1.1 Debugger Gate Check (`PE_i_can_has_debugger` & `PE_parse_boot_arg_str`)

`imports_query` confirms:
- `_PE_parse_boot_argn` is imported at `0xfffffe000c407cb8` (called via `BL 0xFFFFFE0008FEEA4C`).
- `PE_parse_boot_arg_str` is **not imported**.
- `PE_i_can_has_debugger` is **not imported** (zero `can_has` or `debugger` imports).

**Result**: Every single `PE_parse_boot_argn` check in `com.apple.iokit.IONVMeFamily` (all 26 call sites across 18 distinct boot-arg keys) is **`RELEASE`-active** with zero debugger gates.

### 1.2 Complete `PE_parse_boot_argn` Inventory (26 Call Sites)

| Boot-Arg | Type / Width | Function & VA | Call Site | Effect & `AppleANS3NVMeController` Applicability |
|---|---|---|---|---|
| `nvme` | `uint32` (bitmask) | `NVMeGlobals::NVMeGlobals` (`0xfffffe000b0374a4`) | `0xfffffe000b0374ec` | ORs into `gNVMeDebugFlags` (`0xfffffe000c407658`). Bits observed: `0x1` verbose logging, `0x2`/`0x2000` kdebug tracing, **`0x200` disables `Unmap` (TRIM)** in `IOStorageFeatures`. |
| `io` | `uint32` (bitmask) | `AppleEmbeddedNVMeController::start` (`0xfffffe000aff4c54`) | `0xfffffe000aff4c84` | If `(io & 0x2400000) == 0x2400000`, sets `this+1013 = 1` (extended wait/timeout mode). |
| `-restore` | flag | `AppleEmbeddedNVMeController::GetRestoreEnvironment` (`0xfffffe000aff5158`) | `0xfffffe000aff5184` | Sets `this+1010 = 1` (restore environment; gates FW check & `SetTTParams`). |
| `burnin-size` | `int32` | `AppleEmbeddedNVMeController::InitializeController` (`0xfffffe000aff54c8`), `AppleANS2NVMeController::start` (`0xfffffe000afff954`) | `0xfffffe000aff5504`, `0xfffffe000afffa00` | Sets `this+143 = v8 << 8` if `>= 0`. **Blocked on ANS2/ANS3**: `AppleANS2NVMeController::start` asserts `"burnin-size boot-arg should not be set..."` (`0xfffffe000b040434`). |
| `nvme-clockgating-timeoutus` | `uint32` | `AppleEmbeddedNVMeController::InitializeNVMe` (`0xfffffe000aff66e4`) | `0xfffffe000aff6738` | Calls vtable `+3432` (`SetClockGatingTimeout`). **No-op on ANS3**: `AppleANS2NVMeController::SetClockGatingTimeout` (`0xfffffe000b00358c`) returns `0`. |
| `nvme-powergating-timeoutus` | `uint32` | `AppleEmbeddedNVMeController::InitializeNVMe` (`0xfffffe000aff66e4`) | `0xfffffe000aff67b8` | Calls vtable `+3440` (`SetPowerGatingTimeout`). **No-op on ANS3**: `AppleANS2NVMeController::SetPowerGatingTimeout` (`0xfffffe000b003598`) returns `0`. |
| `nand-io-timeoutms` | `uint32` / `uint64` | `AppleEmbeddedNVMeController::GetDefaultRequestTimeout` (`0xfffffe000affa8cc`), `...GetDefaultPolledRequestTimeout` (`0xfffffe000affaa3c`), `IONVMeController::GetDefaultRequestTimeout` (`0xfffffe000b0208dc`) | `0xfffffe000affa8f8`, `0xfffffe000affaa68`, `0xfffffe000b020908` | Overrides request timeout in ms (default `35000` / `25000` ms) and polled timeout `1000000 * val` ns (default 10s). **Active on ANS3**. |
| `nvme-s2r-timeout` | `uint32` (seconds) | `AppleEmbeddedNVMeController::GetDefaultSuspendTimeout` (`0xfffffe000affa9c8`) | `0xfffffe000affa9f4` | If non-zero, returns `1000 * val` ms (default `35000` or `1800000` ms). **Active on ANS3**. |
| `rd`, `rootdev` | `char[32]` | `AppleEmbeddedNVMeController::IsRootDeviceRamdisk` (`0xfffffe000affab00`) | `0xfffffe000affab44`, `0xfffffe000affab5c` | Returns `1` if `"md0"` (ramdisk boot detection). |
| `nvme-fw-minor-check-disable` | `uint32` | `AppleEmbeddedNVMeController::FirmwareVersionCheck` (`0xfffffe000affc600`) | `0xfffffe000affc75c` | Disables firmware minor-version mismatch gate during check. |
| `nand-qual` | `uint32` | `AppleEmbeddedNVMeController::SetNANDQual` (`0xfffffe000b038994`) | `0xfffffe000b0389c4` | If non-zero, sends tunnel command `CORE_DEBUG_SET_NAND_QUAL`. |
| `nand-debug` | `uint64` | `AppleANS2NVMeController::GetNANDDebugProperty` (`0xfffffe000b004e64`) | `0xfffffe000b004e90` | 64-bit bitmask (falls back to DT `nand-debug`); passed to ANS via `SetNANDDebug` (`0xfffffe000b03e0d8`, DebugServiceWrite `0xB00`/`0xB01`). |
| `ean-debug` | `uint32` | `AppleNVMeEAN::initWithOptions` (`0xfffffe000b0111d8`) | `0xfffffe000b011274` | Stores EAN debug flags at `this+208`. |
| `nvme-linear-sq-disable` | `uint32` | `AppleANS3NVMeController::probe` (`0xfffffe000b03da70`), `AppleANS3CGv2Controller::probe` (`0xfffffe000b03cba8`) | `0xfffffe000b03dc08`, `0xfffffe000b03cd48` | When `!= 0`, prevents `AppleANS3NVMeController` (`score=300000`) / `AppleANS3CGv2Controller` (`score=500000`) from matching; falls back to ANS2CG non-linear SQ driver (`200000`/`400000`). |
| `nvme-sptm` | `uint32` | `AppleANS3CGv2Controller::probe` (`0xfffffe000b03cba8`), `AppleANS2CGv2Controller::probe` (`0xfffffe000b04e3f0`) | `0xfffffe000b03cdb0`, `0xfffffe000b04e5b8` | Overrides probe acceptance for CGv2/SPTM path alongside DT `nvme-sppl`. |
| `nvme-coastguard-disable` | `uint32` | `AppleANS2CGNVMeController::probe` (`0xfffffe000b041e3c`), `AppleANS2CGv2Controller::probe` (`0xfffffe000b04e3f0`) | `0xfffffe000b041fd4`, `0xfffffe000b04e540` | Disables CoastGuard controllers in probe. |
| `raid`, `fastbm` | `uint8` | `AppleANS2NVMeController::SetTTParams` (`0xfffffe000b03e5d8`) | `0xfffffe000b03e638`, `0xfffffe000b03e64c` | Only parsed if `-restore` (`this+1010 == 1`) AND `gib-pcie-up` (`this+2201 == 1`); sends tunnel `177` (`CORE_DEBUG_SET_DEVICE_CONFIG`). |
| `enable-IO-log` | `uint32` | `AppleNVMeController::SetNANDIOLog` (`0xfffffe000b04f5f8`) | `0xfffffe000b04f62c` | If non-zero, sends tunnel `34` (`CORE_DEBUG_ENABLE_IOLOG`). |

Key verified snippets:

```c
// NVMeGlobals::NVMeGlobals (0xfffffe000b0374a4, call at 0xfffffe000b0374ec)
v2 = 0;
if ( PE_parse_boot_argn("nvme", &v2, 4) != 0 )
  gNVMeDebugFlags |= v2; // 0xfffffe000c407658

// AppleEmbeddedNVMeController::GetDefaultSuspendTimeout (0xfffffe000affa9c8, call at 0xfffffe000affa9f4)
if ( PE_parse_boot_argn("nvme-s2r-timeout", &v4, 4) != 0 && v4 != 0 )
  return 1000 * v4;

// AppleANS3NVMeController::probe (0xfffffe000b03da70, call at 0xfffffe000b03dc08)
// Checks provider "role" == "ANS2", IODeviceTree:/arm-io/ans has "nvme-linear-sq" (OSData),
// then PE_parse_boot_argn("nvme-linear-sq-disable", &v14, 4); if v14 == 0 -> score 300000.
```

### 1.3 DeviceTree (`IORegistryEntry::fromPath` `0xFFFFFE0008EBD5B0`) & `getProperty` Lookups

`AppleANS2NVMeController::GetDeviceTreePath` (`0xfffffe000b0010dc`, inherited by `AppleANS3NVMeController`) returns `"IODeviceTree:/arm-io/ans"`, overriding `AppleEmbeddedNVMeController::GetDeviceTreePath` (`0xfffffe000aff4fac`, `"IODeviceTree:/arm-io/apcie/pci-bridge0/s3e"`).

Properties read from `IODeviceTree:/arm-io/ans`:
- **Driver / Feature Configuration**:
  - `"namespaces"` (`AppleEmbeddedNVMeController::SetNamespacesStruct`, `0xfffffe000aff4cec`)
  - `"iobsd-wait-time"` (`AppleEmbeddedNVMeController::InitializeWallTime`, `0xfffffe000affc1c8`)
  - `"bdr-factor"` (`AppleEmbeddedNVMeController::SetBDRFactor`, `0xfffffe000affbd34` → tunnel `151`)
  - `"nvme-linear-sq"`, `"nvme-sppl"` (`AppleANS3NVMeController::probe`, `AppleANS3CGv2Controller::probe`)
  - `"nvme-coastguard"` (`AppleANS2CGNVMeController::probe`)
  - `"nvme-interrupt-idx"` (`AppleANS2NVMeController::CreateDeviceInterrupt`, `0xfffffe000b03f5f8`)
  - `"nand-debug"` (`AppleANS2NVMeController::GetNANDDebugProperty`, `0xfffffe000b004e64`)
  - `"ignore-gating"`, `"nvme-secure-bar"`, `"nvme-tl-wa"` (`AppleANS2NVMeController::CheckEDTProperties`, `0xfffffe000b005dfc`)
- **ANS Firmware Performance/Power/Thermal Tables** pushed via `SetFirmwareTables` (`0xfffffe000b004d64`) → `SetANS2Table` (`0xfffffe000b004ad4`):
  - Table `108`: `"power-budget-platform-modes"`
  - Table `109`: `"power-budget-active"`
  - Table `110`: `"thermal-throttling"`
  - Table `153`: `"low-latency-profile"`
  - Table `205`: `"bdr-af-table"`

```c
// AppleANS2NVMeController::SetFirmwareTables (0xfffffe000b004d64)
v2 = AppleANS2NVMeController::SetANS2Table(this, 108, "power-budget-platform-modes");
...
v3 = AppleANS2NVMeController::SetANS2Table(this, 109, "power-budget-active");
...
v4 = AppleANS2NVMeController::SetANS2Table(this, 110, "thermal-throttling");
...
v5 = AppleANS2NVMeController::SetANS2Table(this, 153, "low-latency-profile");
...
v6 = AppleANS2NVMeController::SetANS2Table(this, 205, "bdr-af-table");
```

- **MMIO Tunables** re-applied on every wake/power-on by `AppleANS2NVMeController::PowerStateAction` (`0xfffffe000b003ad8`) → `ApplyTunables` (`0xfffffe000b004198`) → `ApplyTunablesFromData` (`0xfffffe000b003ce0`):
  - `"afc-aiu-ans-dual-tunables"` (context `1`)
  - `"command-accelerator-tunables"` (context `0`)
  - `"storage-lane-common-tunables"` (context `2`)
  - `"ccu-security-interrupt-tunables"` (context `3`)
  - `"ecc-widget-llt-shadow"` (context `4`, if `*(this+259) != 0`)
  - `"ecc-widget-bulk-shadow"` (context `5`, if `*(this+260) != 0`)
  - `"parity-widget-shadow"` (context `6`, if `*(this+2201) == 1`)

Other DeviceTree / IORegistry `getProperty` lookups:
- `IODeviceTree:/defaults`: `"dual-spi-nand"`, `"gib-pcie-up"`, `"nvme-iboot-sptm-security"` (`CheckEDTProperties`, `0xfffffe000b005dfc`)
- `IODeviceTree:/product`: `"product-name" == "FastSim"` (`AppleEmbeddedNVMeController::CheckNVMemuDevice`, `0xfffffe000aff7344`)
- `IODeviceTree:/`: `"model" == "iFPGA"` (`AppleEmbeddedNVMeController::CheckRequireExtendedTimeouts`, `0xfffffe000aff7468`)
- `IODeviceTree:/chosen`: `"nvmemu-device"` (`0xfffffe000b001270`), `"extended-nvme-timeout"` (`0xfffffe000b0013ac`), `"chip-id"` (`IONVMeController::GetChipInfo`, `0xfffffe000b0225d0`), `"nvram-bank-size"` (`AppleEmbeddedNVMeNVRAM::GetNVRAMSize`, `0xfffffe000b00e760`)
- `IODeviceTree:/arm-io`: `"chip-revision"` (`IONVMeController::GetChipInfo`, `0xfffffe000b0225d0`)
- Provider (`IOService` / `IOPCIDevice` / `AppleARMDevice`):
  - `IONVMeController::CheckProviderProperties` (`0xfffffe000b01b968`): reads `"built-in"` (sets `*((_DWORD *)this + 100) |= 0x10u`), `"device-id"`, `"vendor-id"` (`0x1b96`/`0x2200` enables DSM workaround at `this+672`), `"CLx Enabled"` (`this+673`).
  - `AppleEmbeddedNVMeController::GetProviderFunctions` (`0xfffffe000aff5378`): `"function-pcie_port_control"`, `"function-boot_from_host"`.
  - `AppleANS2NVMeController::GetProviderFunctions` (`0xfffffe000b001538`): `"function-spi0_sclk_config"`, `"function-spi0_mosi_config"`.

---

## 2. `sysctl_register_oid` & `sysctlbyname` Interfaces

### 2.1 Registered OID: `debug.NVMe`

`NVMeGlobals::NVMeGlobals` (`0xfffffe000b0374a4`) calls `sysctl_register_oid` (`BL 0xFFFFFE0008D0393C` at `0xfffffe000b037510`) on `_sysctl__debug_NVMe` (`0xfffffe000c407660`, unregistered in `~NVMeGlobals` `0xfffffe000b0373a4` via `0xFFFFFE0008D03A30` at `0xfffffe000b037598`):
- Parent: `_sysctl__debug_children` (`0xfffffe000c409578`)
- Name: `"NVMe"` (`debug.NVMe`)
- Description: `"NVMe driver debug interface"`
- Kind: `0xC0400000` (`CTLTYPE_OPAQUE | CTLFLAG_RW` without `CTLFLAG_ANYBODY` — requires root to write)
- Handler: `NVMeSysctl` (`0xfffffe000b0373f4`)

```c
// NVMeSysctl (0xfffffe000b0373f4)
result = a4->newfunc(a4, &v7, 12);
if ( (_DWORD)result == 0 && (_DWORD)v7 == 1314278757 ) // 0x4E564D65 ('NVMe')
{
  if ( HIDWORD(v7) == 1 )      { gNVMeDebugFlags = v8; return 0; }
  else if ( HIDWORD(v7) == 0 ) { v8 = gNVMeDebugFlags; return a4->oldfunc(a4, &v7, 12); }
  else return 0;
}
```

The struct passed to `sysctlbyname("debug.NVMe", ...)` is 12 bytes: `{ uint32_t magic = 'NVMe' (0x4E564D65); uint32_t op (0=read, 1=write); uint32_t flags; }`. Note that changing `gNVMeDebugFlags` bit `0x200` at runtime does **not** retroactively re-publish `"Unmap"` on already-started `IOEmbeddedNVMeBlockDevice` nodes (checked only in `IONVMeBlockStorageDevice::SetNVMeProperties` at `0xfffffe000b030804`), so `nvme=0x200` must be passed via `boot-args` to disable TRIM.

### 2.2 `sysctlbyname` (`BL 0xFFFFFE0008D04F0C`) Call Sites (5 Total)

| Function | VA | Queried Kernel Sysctl |
|---|---|---|
| `AppleANS2CGNVMeController::SendOSBuildStrToDevice` | `0xfffffe000b007754` | `"kern.osversion"` |
| `AppleANS2CGv2Controller::SendOSBuildStrToDevice` | `0xfffffe000b026610` | `"kern.osversion"` |
| `AppleNVMeController::UpdateTime` | `0xfffffe000b02aabc`, `0xfffffe000b02ab00` | `"kern.boottime"` |
| `AppleEmbeddedNVMeController::InitializeWallTime.cold.1` | `0xfffffe000b03c83c` | `"kern.monotonicclock"` |

---

## 3. `setProperties`, `IOUserClient`, Entitlement Gates & Power/Cache/Queue Controls

### 3.1 `setProperties` Overrides & Privilege Gates

| Class | VA | Gate | Accepted Keys & Behavior |
|---|---|---|---|
| `IONVMeController::setProperties` | `0xfffffe000b01c1b8` | `clientHasPrivilege("root")` | Only `"NVMe Debug Data"` when `(gNVMeDebugFlags & 1) != 0`; publishes `"Retry Count"` and `"Command Timeout Count"`. |
| `AppleNVMeController::setProperties` | `0xfffffe000b02a2ac` | Inherits/calls super | `"NVMe Debug Data"` (publishes `"PRTC Extraction Status"`), `"nand-fragmentation"`. |
| `AppleEmbeddedNVMeController::setProperties` | `0xfffffe000aff7904` | `clientHasPrivilege("root")` | `"fw-write-done"`. |
| `AppleANS2NVMeController::setProperties` | `0xfffffe000b0036b8` | `clientHasPrivilege("root")` | `"bis-write-done"`, `"me-write-done"`, `"Enable Lifeboat Mode"`. |
| `AppleANS3NVMeController::setProperties` | `0xfffffe000affecb4` | `clientHasPrivilege("root")` | `"VCParams"` → calls `GetVirtualCardSize` (`0xfffffe000affefd0`) and sets `"VCActualSizeBytes"`. |
| `AppleANS3CGv2Controller::setProperties` | `0xfffffe000affd0a4` | `clientHasPrivilege("root")` | `"VCParams"` → sets `"VCActualSizeBytes"`. |
| `IONVMeBlockStorageDevice::setProperties` (inherited by `IOEmbeddedNVMeBlockDevice`) | `0xfffffe000b05159c` | `"SSDThermalThrottlingInfo"`: `ValidateEntitlement("com.apple.ssdthrottle.allow")`; `"Queue Depth Counters"`: **no gate** | `"SSDThermalThrottlingInfo"`: validates 4 `tier0BW..tier3BW` bytes in `[0, 100]` and invokes controller vtable `+2368`. `"Queue Depth Counters"`: reads/resets queue-depth histogram via `CopyAndResetQDArray` into `"QueueDepths"`. |

**Critical finding on `SSDThermalThrottlingInfo`**: Even with entitlement `com.apple.ssdthrottle.allow`, controller vtable `+2368` resolves on `AppleANS3NVMeController` (`0xfffffe00083746c8+2368`) to `AppleNVMeController::SetBWLimitsForPriorityTiers` (`0xfffffe000b029898`), which is an **empty stub** (and `AppleNVMeRequest::BuildCommandSetThrottling` at `0xfffffe000b02d520` has **0 xrefs**):

```c
// AppleNVMeController::SetBWLimitsForPriorityTiers (0xfffffe000b029898)
void __fastcall AppleNVMeController::SetBWLimitsForPriorityTiers(AppleNVMeController *this)
{
  ;
}
```

### 3.2 `IOUserClient` (`newUserClient`, `initWithTask`, `externalMethod`) & Entitlements

| Parent Service (`newUserClient`) | UserClient Class | `initWithTask` Gate | `externalMethod` Selectors & Per-Method Gates |
|---|---|---|---|
| `IONVMeBlockStorageDevice::newUserClient` (`0xfffffe000b0324ec`, inherited by `IOEmbeddedNVMeBlockDevice`) | `AppleNVMeSMARTUserClient` (`initWithTask` `0xfffffe000b0140f0`) | **None** | `0..27` (`0xfffffe000b014478`): SMART/Identify/GetLogPage/Counters/IOLog/Stats/Time. **Selector `3` (`ProductionTunnel`, `0xfffffe000b014fd8`)** requires `ValidateEntitlement("com.apple.nvmetunnel.allow")`. |
| `AppleEmbeddedNVMeController::newUserClient` (`0xfffffe000affac18`) | `AppleNVMeUpdateUC` (`initWithTask` `0xfffffe000b00daec`) | Requires `"root"` OR `"com.apple.nvmefwupdate.allow"` OR `"com.apple.nvmetunnel.allow"` | `gMethods` (`0xfffffe000837a8e0`, selectors `0..16`): `0..8, 10..16` (FW download/activate, `14` `TunableTableDownload`, `16` `TunableTableDownloadLegacyPath`) require `com.apple.nvmefwupdate.allow`; **`9` (`ProductionTunnel`, `0xfffffe000b043cdc`)** checks `IsTunnelPermitted` (`0xfffffe000b00e344`: allows `"root"`, `com.apple.nvmetunnel.allow`, or opcodes `{10..17, 22, 145, 221}`). |
| `AppleNVMeEAN::newUserClient` | `AppleNVMeEANUC` (`initWithTask` `0xfffffe000b0135ac`) | `com.apple.AppleNVMeEAN.allow` (plus `"root"` for type `0x45414E52` write/erase/format/swap) | EAN image/key/table management (`0xfffffe000b013...`). |
| `AppleNVMeNamespaceDevice::newUserClient` | `AppleNVMeNamespaceUC` (`initWithTask` `0xfffffe000b0183dc`) | `com.apple.AppleNVMeNamespaceDevice.allow` | Raw namespace read/write/unmap/flush/identify. |
| `AppleNVMeFWNamespaceDevice::newUserClient` | `AppleNVMeFWNamespaceUC` (`initWithTask` `0xfffffe000affddc0`) | `com.apple.AppleNVMeFWNamespace.allow` | FW namespace read/write. |

### 3.3 Power States, APST, Idle Sleep, Queue Depth, Write Cache & Flush Controls

| Feature | `IONVMeController` (Generic PCIe NVMe) | `AppleANS3NVMeController` (`AppleANS2CGNVMeController` / `AppleEmbeddedNVMeController`) |
|---|---|---|
| **APST (Autonomous Power State Transitions)** | **Not implemented** (`BuildCommandSetAPST` absent; `BuildCommandSetPowerManagement` `0xfffffe000b02d3d0` has **0 xrefs**). | **Not implemented** (0 xrefs to `BuildCommandSetPowerManagement`). |
| **IOPM Power States** | 3 states (`GetNumPowerStates` `0xfffffe000b01a854` / `AppleNVMeController` `0xfffffe000b0292c4`), with `ClampLowPowerState` (`0xfffffe000b01fb2c`) and `EnterLowPowerState` (`0xfffffe000b01a80c`). | **2 states** (`AppleEmbeddedNVMeController::GetNumPowerStates` `0xfffffe000aff6b3c` returns `2`; `sPowerStates` `0xfffffe000c407310`: state `0` = off, state `1` = `0x8000` active). |
| **Sleep / Wake Path** | `AppleNVMeController::ThreadEntry` (`0xfffffe000b028d68`) drains and calls `HandleControllerPowerOff` (`0xfffffe000b02925c`). | `AppleEmbeddedNVMeController::ThreadEntry` (`0xfffffe000aff6b48`) waits for `WaitForOk2Sleep()`, freezes queue, drains I/O, cancels housekeeping, and calls **`IONVMeController::ShutdownNVMe(true, false)`**. `AppleANS2NVMeController::systemPowerChange` (`0xfffffe000b0064a0`) notifies ANS firmware (`0x309` / `0x30a`, allowing ANS to cancel S2R idle sleep if `v17 == 0`). On wake: `PowerStateAction` (`0xfffffe000b003ad8`) un-gates PCIe STG lanes/clocks, re-runs **`ApplyTunables()`**, and runs full **`InitializeController()`**. |
| **`setAggressiveness`** | `IONVMeController::setAggressiveness` (`0xfffffe000b01a7e0`) forwards to `IOService::setAggressiveness`. | `AppleNVMeController::setAggressiveness` (`0xfffffe000b029534`) logs if `gNVMeDebugFlags & 1` and forwards to super (no NVMe power/idle timer tuning). |
| **Clock / Power Gating & QoS** | `SetPcieASPMState` (`0xfffffe000b04b014`) applies PCIe ASPM only when `"CLx Enabled" == true` AND `built-in == false` (`(*(this+400) & 0x10) == 0`). | `SetClockGatingTimeout` (`0xfffffe000b00358c`) → `return 0;`; `SetPowerGatingTimeout` (`0xfffffe000b003598`) → `return 0;`; `SetQoSParameters` (`0xfffffe000b0033c4`) → `return 1;` (all overridden to no-ops; `EnablePCIPowerManagement` `0xfffffe000b01bc6c` skipped/blocked for built-in). |
| **Power Budget** | N/A | `AppleANS2NVMeController::SetPowerBudget` (`0xfffffe000b00486c`, index `0..2`) invoked via `PPMArrivalHandler` (`0xfffffe000b004960`) and `callPlatformFunction` (`0xfffffe000b0046a0`, `gPPMSetBudgetFunctionKey`, values `0` or `1`). |
| **Queue Count & Queue Depth** | `InitializeNVMe` (`0xfffffe000b01d320`) calls `SetNumQueues(1, 1)` (`0xfffffe000b01d8b0`, 1 IO SQ + 1 IO CQ). `GetMaxPendingCommands` (`0xfffffe000b025424`) returns `256`, clamped to `CAP.MQES + 1`. | Still **1 IO SQ + 1 IO CQ** (`SetNumQueues(1, 1)`). `AppleANS3NVMeController::GetMaxPendingCommands` (`0xfffffe000affeca8`) restores **`256`** (up from `64` in `AppleEmbeddedNVMeController` `0xfffffe000affc918`), clamped to `CAP.MQES + 1` in `AppleEmbeddedNVMeController::SetNVMeProperties` (`0xfffffe000aff7064`). Uses Linear SQ doorbell (`0x24910` / `0x2490c` in `RingSQTailDoorbell` `0xfffffe000affeb3c`) unless `nvme-linear-sq-disable` is set. |
| **Write Cache (`get/setWriteCacheState`)** | `IONVMeBlockStorageDevice::getWriteCacheState` (`0xfffffe000b0513e4`) / `setWriteCacheState` (`0xfffffe000b051470`) gate on `(*((_DWORD *)this + 44) & 2) != 0` (bit 1 of `+0xb0`) before issuing `BuildCommandSetVolatileWriteCache` (`0xfffffe000b02d4ac`). | Bit 1 (`& 2`) of `+0xb0` is **never set** anywhere in `IONVMeFamily` (nor in `ProcessIdentifyData` `0xfffffe000b01e76c`), so `getWriteCacheState` / `setWriteCacheState` unconditionally return `0xe00002c7` (`kIOReturnUnsupported`). (`IONVMeEffaceableDevice` stubs both to `return 0;` at `0xfffffe000b00a158`/`0xfffffe000b00a164`). |
| **Flush / Barrier / Unmap** | `IONVMeBlockStorageDevice::doSynchronize` (`0xfffffe000b02fa38`) issues `BuildCommandFlush` with `fua/barrier = IsBarrierSupported() & ((flags & 2) != 0)`. | `IOEmbeddedNVMeBlockDevice::doSynchronize` (`0xfffffe000b043010`) forwards to `IONVMeBlockStorageDevice::doSynchronize` only for `NSTYPE == 1` (main storage). `AppleNVMeController::IsBarrierSupported` (`0xfffffe000b0288a0`) returns `true` (`built-in == true`). Max transfer bytes/segments are fixed by `gNVMeEmbeddedMaxTransferSizes[NSTYPE]` (`0xfffffe000b009720`). |

---

## 4. Practical `RELEASE_ARM64_T8103` Tuning Verdict (Tunable vs Locked in ANS3/MSP Firmware)

### What CAN Be Changed at Runtime or via `boot-args` on `RELEASE_ARM64_T8103`
1. **System Sleep / SSD Power-Down Prevention (Wake Latency)**: Because `AppleANS3NVMeController` has only 2 IOPM states (`0` = full `ShutdownNVMe` + STG lane/clock gating; `1` = active), there is no host-driven APST/idle latency knob in the kext. Wake-from-idle latency (including `ApplyTunables()` + full `InitializeController()` + ANS wake tunnel) is avoided only by keeping the host out of system sleep (e.g. `pmset` / IOPM power assertions holding state `1`). `nvme-s2r-timeout=<sec>` and `nand-io-timeoutms=<ms>` only adjust hang/abort timeouts.
2. **Disable TRIM/Unmap via `boot-args`**: Setting `nvme=0x200` sets `gNVMeDebugFlags |= 0x200`, which forces `IOStorageFeatures["Unmap"] = false` in `IONVMeBlockStorageDevice::SetNVMeProperties` (`0xfffffe000b030804`), suppressing `Dataset Management` (Unmap) commands at mount/runtime. (`sysctl` `debug.NVMe` can also mutate `gNVMeDebugFlags` as `root`, but `SetNVMeProperties` only runs at device attach.)
3. **Disable Linear Submission Queue via `boot-args`**: Setting `nvme-linear-sq-disable=1` forces `AppleANS3NVMeController::probe` (`0xfffffe000b03da70`) to decline and falls back to `AppleANS2CGNVMeController` (standard SQ submission rather than Linear SQ doorbell). Useful only for diagnostics/regression testing; Linear SQ is the faster path.
4. **Workload Flush / Cache Discipline**: Volatile Write Cache toggling is unsupported (`kIOReturnUnsupported`), and `IOEmbeddedNVMeBlockDevice::doSynchronize` executes hardware NVMe `Flush` + barrier for `NSTYPE == 1`, so only userspace/filesystem flush frequency (`F_FULLFSYNC` vs `fsync` vs `F_NOCACHE`) affects sync overhead.

### What Is Locked in ANS3/MSP Firmware, DeviceTree, or Stubbed in the Driver
1. **APST / NVMe Power States**: Completely absent from `IONVMeFamily`. Any fine-grained NAND/controller micro-sleep or low-power transition between I/Os is autonomous inside ANS3/MSP firmware (governed by DT tables `108` `power-budget-platform-modes`, `109` `power-budget-active`, `153` `low-latency-profile`, `205` `bdr-af-table`).
2. **Clock Gating, Power Gating & QoS**: `nvme-clockgating-timeoutus`, `nvme-powergating-timeoutus`, and `SetQoSParameters` are explicitly stubbed out in `AppleANS2NVMeController` (`0xfffffe000b00358c`, `0xfffffe000b003598`, `0xfffffe000b0033c4`), and `nvme-sptm`/`nvme-coastguard-disable` only alter driver matching (CoastGuard/SPTM security architecture).
3. **Queue Count & Queue Depth**: Fixed at **1 IO SQ + 1 IO CQ** (`SetNumQueues(1, 1)`) and hardware-bounded at **`min(CAP.MQES + 1, 256)`** (`AppleANS3NVMeController::GetMaxPendingCommands` `0xfffffe000affeca8`). No runtime or boot-arg knob increases queues or `IOCommandPoolSize`.
4. **Thermal / Bandwidth Throttling**: `SSDThermalThrottlingInfo` (`setProperties`) calls an empty stub (`AppleNVMeController::SetBWLimitsForPriorityTiers` `0xfffffe000b029898`); real throttling is enforced inside ANS firmware using DT table `110` (`"thermal-throttling"`) and PPM power-budget messages (`0` / `1` to `SetPowerBudget`).
5. **PCIe ASPM / Tunables**: `SetPcieASPMState` is skipped for `built-in` controllers, and all ANS3/PCIE PHY/widget tunables are read directly from signed DeviceTree `IODeviceTree:/arm-io/ans` on every wake.
