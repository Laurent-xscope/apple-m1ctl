# `AppleT8103CLPCv3` (`AppleCLPC` / `AppleCLPCUserClient`) Userspace IOKit ABI

**Target Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleT8103CLPCv3` (macOS 15.7.4 `24G517`, `T8103` / M1, image base `0xfffffe00076229c0`)

---

## 1. UserClient Instantiation (`IOServiceOpen`) & Entitlement Gates

### 1.1 `AppleCLPC::newUserClient` & `AppleCLPCUserClient::initWithTask`

* `AppleCLPC::newUserClient` (`0xfffffe000a1a5dd0`) checks only that `owningTask != nullptr` and forwards directly to `IOService::newUserClient` (`vtable + 246`), which instantiates `AppleCLPCUserClient` (registered via `OSMetaClass` at `0xfffffe000a1a7058`). Neither `AppleCLPC::newUserClient` nor `AppleCLPCUserClient::initWithTask` (`0xfffffe000a1a69f8`) inspects the `IOServiceOpen` `type` (`uint32_t a4`) parameter—any `type` value (standard `0`) is accepted and forwarded to `IOUserClient::initWithTask`.
* Instead of rejecting at `IOServiceOpen`, `AppleCLPCUserClient::initWithTask` (`0xfffffe000a1a69f8`) caches task privilege/entitlement booleans into the `AppleCLPCUserClient` object (`sizeof = 232` bytes), and `AppleCLPCUserClient::externalMethod` (`0xfffffe000a1a6b58`) enforces them per selector:

| Offset | Field / Check | Entitlement / Privilege String |
|---|---|---|
| `+0xE0` (`+224`) | `hasAnalysisAccess()` (`0xfffffe000a1a6c70`) | `IOTaskHasEntitlement(task, "com.apple.private.clpc.analysis")` |
| `+0xE1` (`+225`) | `hasPolicyAccess()` (`0xfffffe000a1a6c7c`) | `IOTaskHasEntitlement(task, "com.apple.private.clpc.policy")` |
| `+0xE2` (`+226`) | `hasReportingAccess()` (`0xfffffe000a1a6c88`) | `IOTaskHasEntitlement(task, "com.apple.private.clpc.reporting")` |
| `+0xE3` (`+227`) | `hasInternalAccess()` (`0xfffffe000a1a6c94`) | Zero-initialized in constructor (`0xfffffe000a1a68f8`); never set to `1` in release builds |
| `+0xE4` (`+228`) | Root check | `IOUserClient::clientHasPrivilege(task, "root") == 0` |
| `+0xE5` (`+229`) | `hasSeedingAccess()` (`0xfffffe000a1a6ca0`) | `IOTaskHasEntitlement(task, "com.apple.private.clpc.seeding")` |

```c
// AppleCLPC::newUserClient (0xfffffe000a1a5dd0)
__int64 __fastcall AppleCLPC::newUserClient(
        AppleCLPC *this, task *a2, void *a3, __int64 a4, OSDictionary *a5, IOUserClient **a6)
{
  *a6 = nullptr;
  if ( a2 != nullptr )
    return IOService::newUserClient(this, a2, a3, a4, a5); // vtable+246
  else
    return 0xe00002c2; // kIOReturnBadArgument
}

// AppleCLPCUserClient::initWithTask (0xfffffe000a1a69f8)
__int64 __fastcall AppleCLPCUserClient::initWithTask(
        AppleCLPCUserClient *this, task *a2, void *a3, __int64 a4, OSDictionary *a5)
{
  *((_BYTE *)this + 224) = IOTaskHasEntitlement(a2, "com.apple.private.clpc.analysis") != 0;
  *((_BYTE *)this + 225) = IOTaskHasEntitlement(a2, "com.apple.private.clpc.policy") != 0;
  *((_BYTE *)this + 226) = IOTaskHasEntitlement(a2, "com.apple.private.clpc.reporting") != 0;
  *((_BYTE *)this + 228) = IOUserClient::clientHasPrivilege(a2, "root") == 0;
  *((_BYTE *)this + 229) = IOTaskHasEntitlement(a2, "com.apple.private.clpc.seeding") != 0;
  return IOUserClient::initWithTask(this, a2, a3, a4, a5);
}
```

### 1.2 `IOExternalMethodDispatch` Table & Access Matrix

* Table `clpc::method_dispatch` at `0xfffffe00080eaee0` (7 entries × 24 bytes), paired with `clpc::method_access` at `0xfffffe0007626888` (`02 01 00 00 03 04 06`):

| Sel | Handler VA | `scalarIn` | `structIn` | `scalarOut` | `structOut` | `method_access` | Required Privilege / Entitlement |
|---|---|---|---|---|---|---|---|
| `0` | `0xfffffe000a1a6cb4` | `0` | `0xffffffff` (`kIOUCVariableStructureSize`) | `0` | `0xffffffff` (`kIOUCVariableStructureSize`) | `2` | `root` (`+228 == 1`) AND `com.apple.private.clpc.analysis` (`+224 & 1`) |
| `1` | `0xfffffe000a1a6f18` | `0` | `0` | `1` | `0` | `1` | None (open to unprivileged callers) |
| `2` | `0xfffffe000a1a6f30` | `3` | `0` | `0` | `0` | `0` | Unreachable (`access == 0` always fails in `externalMethod` with `0xe00002c1` `kIOReturnNotPrivileged`) |
| `3` | `0xfffffe000a1a6f3c` | `2` | `0` | `1` | `0` | `0` | Unreachable (`access == 0` -> `0xe00002c1` `kIOReturnNotPrivileged`) |
| `4` | `0xfffffe000a1a6f48` | `6` | `0` | `1` | `0` | `3` | `root` (`+228 == 1`) AND `com.apple.private.clpc.policy` (`+225 & 1`) |
| `5` | `0xfffffe000a1a6fcc` | `0` | `0` | `4` | `0` | `4` | `com.apple.private.clpc.reporting` (`+226 & 1`) (no `root` check) |
| `6` | `0xfffffe000a1a6fec` | `0` | `0` | `0` | `0xffffffff` | `6` | `root` (`+228 == 1`) AND `com.apple.private.clpc.seeding` (`+229 == 1`) |

```c
// AppleCLPCUserClient::externalMethod (0xfffffe000a1a6b58)
if ( (unsigned int)a2 > 6 )
  return IOUserClient::externalMethod(this, a2, a3, a4, a5, a6);
v6 = clpc::method_access[(unsigned int)a2]; // 0xfffffe0007626888: {2, 1, 0, 0, 3, 4, 6}
// v6==1: allowed; v6==2: +228==1 && +224&1; v6==3: +228==1 && +225&1;
// v6==4: +226&1; v6==5: +228==1 && +227&1; v6==6: +228==1 && +229==1; else: 0xe00002c1
```

---

## 2. Selector `0`: XML / Binary RPC (`AppleCLPC::handleUserClientMethod`)

### 2.1 Transport & Serialization (`0xfffffe000a1a6cb4` -> `0xfffffe000a1a5e04`)

* `$_4::__invoke` (`0xfffffe000a1a6cb4`) accepts input via either `arguments->structureInputDescriptor` (`a3[8]`) or `arguments->structureInput` / `structureInputSize` (`a3[6]`, `*((uint32_t *)a3 + 14)` -> wrapped in `IOMemoryDescriptor::withAddress(..., kIODirectionOut)`).
* Output is returned via either `arguments->structureOutputDescriptor` / `structureOutputDescriptorSize` (`a3[13]`, `*((uint32_t *)a3 + 28)`) or `arguments->structureOutput` / `structureOutputSize` (`a3[11]`, `*((uint32_t *)a3 + 24)` -> backed by a zeroed `IOBufferMemoryDescriptor::withCapacity(size, kIODirectionIn)` and copied back via `writeBytes`).
* `AppleCLPC::handleUserClientMethod` (`0xfffffe000a1a5e04`) maps both descriptors, calls `OSUnserializeXML(vaddr, len, nullptr)` (`0xfffffe0008e83f68`), and casts the root object to `OSDictionary` (`kIOReturnBadArgument` `0xe00002c2` on failure).
  * **NUL-terminator behavior**: `OSUnserializeXML` receives the exact `IOMemoryMap::getLength()` (`v16`); userspace callers passing XML strings should include the trailing `'\0'` byte in `structureInputSize` (standard `CFPropertyListCreateData` XML or NUL-terminated XML text).
  * **Output encoding**:
    1. If `clpc::CLPC::handleUserClientMethod` returns an `OSData` whose length is `>= 0x28` and starts with the 8-byte magic `"clpcbin1"` (`0x316e696263706c63ULL` little-endian), raw binary bytes are copied directly (`bcopy`) into the output buffer, capped at `*a4 = min(*a4, data->getLength())`.
    2. Otherwise, it creates `OSSerialize::withCapacity(min(*a4, 0x100000))` (`0xfffffe0008e7966c`, 1 MiB max), calls `result->serialize(s)`, sets `*a4 = min(*a4, s->getLength())`, and copies `s->text()` into the output buffer. Because `OSSerialize::getLength()` includes the trailing `'\0'`, XML output is NUL-terminated unless silently truncated by an undersized output buffer.

```c
// AppleCLPC::handleUserClientMethod (0xfffffe000a1a5e04)
v15 = inputMap->getVirtualAddress();
v16 = inputMap->getLength();
v17 = OSUnserializeXML(v15, v16, nullptr);
v18 = OSDynamicCast(OSDictionary, v17);
if ( !v18 ) return 0xe00002c2;
v20 = clpc::CLPC::handleUserClientMethod(&clpc::_clpc, v18, &v36);
if ( outPtr != 0 ) {
  if ( OSData *d = OSDynamicCast(OSData, v20) ) {
    if ( d->getLength() >= 0x28 && *(uint64_t *)d->getBytesNoCopy() == 0x316e696263706c63ULL ) {
      *a4 = min(*a4, d->getLength());
      bcopy(d->getBytesNoCopy(), outPtr, *a4);
      return v36;
    }
  }
  if ( v20 != 0 ) {
    OSSerialize *s = OSSerialize::withCapacity(*a4 >= 0x100000 ? 0x100000 : *a4);
    v20->serialize(s);
    *a4 = min(*a4, s->getLength());
    bcopy(s->text(), outPtr, *a4);
    return v36;
  }
}
*a4 = 0;
```

### 2.2 `clpc::CLPC::handleUserClientMethod` (`0xfffffe000a1aea48`) Dispatch & Schemas

**Critical Dispatch Quirk (`OSNumber` vs `OSString` `"method"`)**:
In `clpc::CLPC::handleUserClientMethod` (`0xfffffe000a1aea48`), if `"method"` is an **`OSNumber`**, `v8 != 0` evaluates to **`true` (`a3 = 1`, binary `"clpcbin1"` mode)** for methods `1`, `2`, `4`, and `5`. If `"method"` is an **`OSString`**, `v8 == 0` evaluates to **`false` (`a3 = 0`, XML `OSDictionary` mode)**. Methods `6`–`10` and `15` always pass `a3 = false` (XML mode).

| ID | String `"method"` | Handler VA | `"params"` Schema | Response (`a3=false` XML / `a3=true` `"clpcbin1"`) |
|---|---|---|---|---|
| `1` | `"getVersionInfo"` | `0xfffffe000a1af4f8` | Ignored (may be omitted) | **XML (`"getVersionInfo"`)**: `OSDictionary` `{ "Version": uint32(3), "BuildTag": OSString, "BuildDate": OSString, "BuildVariant": OSString, "DebugBuild": false }`.<br>**Binary (`method=1`)**: `580` B (`clpcbin1` 40-byte header + tag `0x100000002`, len `540`, version `3`, 128-B date, 384-B tag). |
| `2` | `"getStatus"` | `0xfffffe000a1af974` | Ignored (may be omitted) | **XML (`"getStatus"`)**: `OSDictionary` `{ "Initialized": bool, "Enabled": bool, "ControlCPU": bool, "ControlFabric": bool, "ControlMemory": bool, "ControlGroupPreferences": bool }`.<br>**Binary (`method=2`)**: `65` B (`clpcbin1` 40-byte header + tag `0x200000003`, len `25`, packed status bytes). |
| `4` | `"getProperties"` | `0xfffffe000a1afd84` | `OSDictionary` containing `"ids"` (`OSArray<OSNumber>`) and/or `"names"` (`OSArray<OSString>`). Fails with `0xe00002c2` if both missing/non-`OSArray`. | **XML (`"getProperties"`)**: `OSDictionary` keyed by property name (`OSSymbol`), each value an `OSDictionary` `{ "CurrentValue": uint32, "DefaultValue": uint32, "PropertyID": uint32, "InternalRep": uint32 }`.<br>**Binary (`method=4`)**: `clpcbin1` + sequence of `72`-B `PropertyValue` records (`tag 0x100000004`). |
| `5` | `"setProperties"` | `0xfffffe000a1b04cc` | `OSArray<OSDictionary>` (length `<= total_props`), each dict with `"value"` (`OSNumber`) and `"id"` (`OSNumber`) or `"name"` (`OSString`). | **XML (`"setProperties"`)**: `OSArray<OSDictionary>` `{ "Name"?: OSString, "PropertyID"?: uint32, "Result": bool }`.<br>**Binary (`method=5`)**: `clpcbin1` + `56`-B records (`tag 0x100000005`). |
| `6` | `"getPerfMap"` | `0xfffffe000a1b0e50` | `OSDictionary` `{ "domain": OSString }` | XML `OSDictionary` (`MapEntries`, `PerfRanges`, `ControlEfforts`, `PerfScores`, `OperatingStates`, `PerfScoreGain`, `PerfScoreOffset`) |
| `7` | `"getPowerMap"` | `0xfffffe000a1b2d20` | `OSDictionary` `{ "domain": OSString }` | XML `OSDictionary` |
| `8` | `"getPerfDomainInfo"` | `0xfffffe000a1b3344` | `OSDictionary` `{ "domain": "afi"\|"afc"\|"cpu"\|"ane", "cluster"?: uint32 }` | XML `OSDictionary` |
| `9` | `"getDVFMTable"` | `0xfffffe000a1b3718` | `OSDictionary` `{ "domain": "fabric"\|"FABRIC" }` OR `{ "domain": "cpu"\|"CPU", "cluster": uint32 (0..1) }` (Note: `"ane"`/`"ANE"` is unimplemented and returns `0` / `0xe00002c2`). | **Fabric**: `OSDictionary` `{ "Rows": [ { "BinnedVoltage": uint32, "Frequency": uint32 }, ... ] }`.<br>**CPU**: `OSDictionary` `{ "I_ds": uint64 (Q32.32), "Rows": [ { "BinnedVoltage": uint32, "Frequency": uint32, "MaxWeight": uint32, "Attributes": OSDictionary }, ... ], "WeightMap": uint64[16] }`. |
| `10` | `"getTopology"` | `0xfffffe000a1b3a04` | `OSDictionary` `{ "domain": "cpu"\|"CPU"\|"ane"\|"ANE" }` (ANE fails if `this->ane_disabled & 1`) | **CPU** (`0xfffffe000a19ce60`): `OSDictionary` `{ "CoreMask", "ClusterMask", "OnlineClusterMask", "DieMask", "NumCores", "NumClusters", "CoreToClusterMap"[8], "ClusterTypeToFirstCluster"[2], "ClusterTypeToClusterMask"[2], "DieToClusterMask"[1], "Clusters": [ { "Type", "DieID", "SharedANE", "CoreMask", "RecommendedCoreMasks"[4], "Leakage": { "Name":"Simple", "CoreRatio", "CPMRatio", "K", "Alpha", "Beta", "MaxTemperature" (Q40.24) }, "SwitchCap": { "Virus"[5], "Reference"[5] } }, ... ] }`.<br>**ANE** (`0xfffffe000a1a0b1c`): `{ "ClusterMask", "NumClusters", "Clusters": [ { "PMGRDomain", "DieID", "SharedCPU", "Leakage", "SwitchCap": { "Virus", "Reference" } } ] }`. |
| `15` | `"listThreadGroups"` | `0xfffffe000a1b3c30` | Ignored | `OSArray<OSDictionary>` where each element is `{ "group_id": uint64, "name": OSString, "type": "Normal"\|"Efficient"\|"Critical"\|"Invalid" }`. |
| `19` | `"threadGroupPowerLimit"` | `0xfffffe000a1b43a0` | `OSArray<OSDictionary>`, each element `{ "group_id": OSNumber (uint64), "enable": OSBoolean }`. | Calls `setThreadGroupPowerLimit(group_id, enable == *kOSBooleanTrue)` (`0xfffffe000a1b60bc`), atomically setting/clearing bit `0x800` at `+612` (`NormalThreadGroup`) or `+202` (`EfficientThreadGroup`). Returns `OSArray<OSDictionary>` of succeeded `{ "group_id", "enable" }` entries; returns `0xe00002f0` (`kIOReturnError`) if any group failed. |

*Note*: `"getCurrentState"` / `"getCurrentStateKTrace"` / `"getDPE"` / `"clampThreadGroup"` / `"getThreadGroup"` / `"preferThreadGroups"` hit `LABEL_13`/`LABEL_14` in `0xfffffe000a1aea48` and return `0xe00002c2` (`kIOReturnBadArgument`).

---

## 3. Selectors `1` & `5`

### 3.1 Selector `1` (`0xfffffe000a1a6f18`)
* **Counts**: `scalarInputCount = 0`, `structureInputSize = 0`, `scalarOutputCount = 1`, `structureOutputSize = 0`.
* **Privilege**: `method_access[1] = 1` (accessible to any unprivileged userspace caller).
* **Behavior**: Writes version `3` to `scalarOutput[0]` (`*a3[9] = 3`) and returns `kIOReturnSuccess` (`0`).

```c
__int64 __fastcall clpc::$_5::__invoke(..., _QWORD **a3, ...) { // 0xfffffe000a1a6f18
  *a3[9] = 3; // scalarOutput[0] = 3
  return 0;
}
```

### 3.2 Selector `5` (`0xfffffe000a1a6fcc`)
* **Counts**: `scalarInputCount = 0`, `structureInputSize = 0`, `scalarOutputCount = 4` (`32` bytes = 4 × `uint64_t`), `structureOutputSize = 0`.
* **Privilege**: `method_access[5] = 4` (requires `com.apple.private.clpc.reporting`; does NOT require `root`).
* **Behavior**: Copies 32 bytes from `clpc::report::kReportingObfuscationData` (`0xfffffe000762688f`) into `scalarOutput[0..3]` (`*(_OWORD *)a3[9]`, `*((_OWORD *)a3[9] + 1)`).
* **Exact 32 bytes** (`0xfffffe000762688f`):
  `c1 51 b2 7c 77 52 66 5e bf 33 6a d6 2c cc 1d a8 fb fc ca ef 1c 47 8f c3 af d5 3e 2d a3 fc 38 88`

---

## 4. Selector `4`: `AppleCLPC::handleGetSetSystemPolicy` (`0xfffffe000a1a6f48` -> `0xfffffe000a1a644c`)

### 4.1 ABI & Scalar Layout
* **Counts**: `scalarInputCount = 6`, `structureInputSize = 0`, `scalarOutputCount = 1`, `structureOutputSize = 0`.
* **Privilege**: `method_access[4] = 3` (requires `root` AND `com.apple.private.clpc.policy`).
* **Scalar Arguments** (`0xfffffe000a1a6f48`):
  * `scalarInput[0]`: `policy_id` (`uint64_t`).
  * `scalarInput[1]`: Operation & state bitfield:
    * **Bit 0 (`scalarInput[1] & 1`)**: `1` = **GET**, `0` = **SET**.
    * **Bit 1 (`(scalarInput[1] >> 1) & 1`)**: Desired boolean state (`0`/`1`) on **SET** (overwritten by the handler on **GET**).
  * `scalarInput[2..5]`: Passed as `clpc::array<uint64_t, 4>` (`*a5` = `scalarInput[2]`). Only `scalarInput[2]` is consumed (by `handleSetGameMode` and `handleSetContextualPowerMode`).
  * `scalarOutput[0]`: Resulting boolean policy state (`0` or `1`).

```c
// clpc::$_8::__invoke (0xfffffe000a1a6f48)
v6 = (__int64 *)a3[4]; // scalarInput
v7 = *v6;              // scalarInput[0] = policy_id
v8 = *((_DWORD *)v6 + 2); // (uint32_t)scalarInput[1]
v10 = (v8 & 2) != 0;      // desired state = bit 1
result = AppleCLPC::handleGetSetSystemPolicy(v5, /*get=*/v8 & 1, /*policy=*/v7, &v10, /*array<u64,4>=*/v6+2);
if ( (_DWORD)result == 0 )
  *(_QWORD *)a3[9] = v10; // scalarOutput[0]
```

### 4.2 Policy Handlers & Hardware / Budget / GPU Side Effects

* Policies `1` (LowPowerMode), `5` (DockMode), `7` (ContextualPowerMode), and any ID outside `{1..7}` return `0xe00002c7` (`kIOReturnUnsupported`) on `T8103`.

| Policy ID | Mode | GET / SET Handler VAs | Internal State & Hardware / Budget / GPU Side Effects |
|---|---|---|---|
| `2` | **GameMode** | GET: `0xfffffe000a1b6f60`<br>SET: `0xfffffe000a1b6edc` | **State**: Writes `this+10331` (`+0x285b`) `= enable & ~(uint8_t)scalarInput[2]` and `this+10332` (`+0x285c`) `= enable`. GET returns `*(this+10332) & 1`.<br>**GPU side effect**: If AGX GPU service (`*(this+5)`) is matched (`IOAccelerator`/`IOAcceleratorES`), calls `callPlatformFunction(*(this+2251) /* "setAGXGameModeKey" */, false, (void *)enable, 0, 0, 0)` (`vtable + 0x6E8`).<br>**CPU / Dynamic Splitter side effects**: `sampleThreadGroups` (`0xfffffe000a1be4c0`) passes `*(this+10332) & 1` as `ControlInputs::game_mode` (`+0x71`, used in `ThreadGroupInterface::runController`). `samplePowerAndThermals` (`0xfffffe000a1bfce0`) uses `*(this+10331)` & `*(this+10332)` to gate dynamic power splitting when `dword_FFFFFE000C386B8C > 1` (note: `dword_FFFFFE000C386B8C == 0` in static T8103 config). |
| `3` | **SustainableMode** | GET: `0xfffffe000a1b6fd0`<br>SET: `0xfffffe000a1b6f7c` | **State**: Sets `this+10330` (`+0x285a`) `= enable` and logs `"Sustained Execution Mode is now %s\n"`. GET returns `*(this+10330) & 1`.<br>**Budget side effect**: `samplePowerAndThermals` (`0xfffffe000a1bfce0`) copies `*(this+10330) & 1` into `SystemThermalSample + 390`. `PackageLimiter::update1s` (`0xfffffe000a188030`) checks `*(a3 + 390)`: if non-zero, loads `*(float *)&dword_FFFFFE000C386A54` into `PackageLimiter + 12` (`AverageSustainableMode`); if zero, loads `64.0f`. If `< 64.0f`, engages package 1s PI limiter with reason `0x31200009` (`824180745`). On `T8103`, `dword_FFFFFE000C386A54` is `0x477FFF00` (`65535.0f` >= `64.0f`), so no cap is applied unless configured lower. |
| `4` | **HotInPocketMode** | GET: `0xfffffe000a1b6eb8`<br>SET: `0xfffffe000a1b6df8` | **State / Budget side effect**: Logs `"HiP Mode is now %s\n"`. Sets `v6 = enable ? *(float *)&dword_FFFFFE000C386A5C : 64.0f`, and if `fabsf(*(float *)(this + 9500) - v6) >= 1e-5f`, writes `*(float *)(this + 9500)` (`+0x251c`, i.e., `PackageLimiter + 32` `"HiP"`) `= v6` and clears dirty flag `atomic_store(0, this + 9559)`. GET returns `*(float *)(this + 9500) < 64.0f`.<br>**T8103 quirk**: In the static binary, `dword_FFFFFE000C386A5C` (`0xfffffe000c386a5c`) is `0x477FFF00` (`65535.0f`), so `FCSEL S8, S0, S1, NE` stores `65535.0f` when `enable == true` and `64.0f` when `enable == false`—meaning `handleGetHotInPocketMode` (`< 64.0f`) always reads `false` on `T8103` unless `pkg-hip-power-target` (`< 64.0 W`) is set separately via `setProperties`. |
| `6` | **TaskingMode** | GET: `0xfffffe000a1b70d0`<br>SET: `0xfffffe000a1b700c` | **State & Side effect**: Under lock `this+88`, reads `mach_absolute_time()` (`0xFFFFFE00088ED78C`), atomically swaps `*a2` into `this+10334` (`+0x285e`), and if previously enabled, accumulates elapsed ticks into IOReport counter `qword_FFFFFE000C38FE08` (also updated in `updateReport` `0xfffffe000a1ad868`). Logs `"Tasking Mode is now %s\n"`. No direct DVFM/power budget change. |

---

## 5. `AppleCLPC::setProperties` (`0xfffffe000a1a5c6c`): Q8.24 Power Targets & Reset Value

### 5.1 Entrypoint & Key Matching (`0xfffffe000a1a5c6c` -> `0xfffffe000a1adc60` -> `0xfffffe000a1add50`)
* Called via `IORegistryEntrySetCFProperties` on the `AppleCLPC` service (`OSDictionary` input).
* Requires **`root`** (`IOUserClient::clientHasPrivilege(..., "root") == 0`; returns non-zero otherwise).
* `clpc::CLPC::setProperties` (`0xfffffe000a1add50`) iterates keys in the `OSDictionary`, extracts `OSNumber::unsigned32BitValue()`, and matches against `OSSymbol`s registered by `clpc::CLPC::initProperties` (`0xfffffe000a1b5200`).
* **Literal Backtick Keys**: While `initProperties` strips leading marker characters (`#`, `` ` ``, `~`, `!`) when checking boot-args or DeviceTree properties, the `OSSymbol` stored at `PropertyName + 48` **retains the literal leading backtick `` ` ``** (`0x60`)! Callers to `setProperties` (and `getProperties`) must pass the exact key strings including `` ` ``:
  * `` `pkg-avg-therm-power-target `` (table entry `0xfffffe000c388c70`, string at `0xfffffe000c388c71`, setter `0xfffffe000a1cf190`)
  * `` `pkg-hip-power-target `` (table entry `0xfffffe000c388ca8`, string at `0xfffffe000c388ca9`, setter `0xfffffe000a1cf1ec`)
  * `` `pkg-low-power-target `` (table entry `0xfffffe000c388d18`, string at `0xfffffe000c388d19`, setter `0xfffffe000a1cf268`)

### 5.2 Q8.24 Encoding, Clamping, and Reset Sentinel (`0xff000000`)

All three properties encode Watts as unsigned **Q8.24** fixed-point (`uint32_t`):
$$\text{watts} = \text{raw\_u32} \times 2^{-24} = \text{raw\_u32} \times 0.000000059604645\text{f}$$
Each setter converts Watts to milliwatts via `roundf(watts * 1000.0f)` (`0xfffffe000b78fab0`) before updating `clpc::CLPC`:

1. **`` `pkg-avg-therm-power-target `` (`0xfffffe000a1cf190` -> `setSlowThermalBudget` `0xfffffe000a1ae0a8`)**:
   * **Default / Reset Value**: `0xff000000` (`255.0 W`, stored at `0xfffffe000c388c70 + 0x24`).
   * **Behavior**: Computes `mW = (uint32_t)roundf((float)*a1 * 2^-24 * 1000.0f)` and calls `setSlowThermalBudget(mW, 2, 1, 0x3200000d)` -> sets `*(float *)(this + 9496)` (`PackageLimiter + 28` `"AverageThermal"`) `= (float)mW / 1000.0f` and clears dirty flag `this + 9559`.
   * **Clamping / Reset**: No explicit clamp in the setter lambda itself; in `PackageLimiter::update100ms` (`0xfffffe000a1886cc`), any value `>= 64.0f` (including `0xff000000` -> `255.0 W`) disables the slow thermal budget (`64.0f` ceiling).

2. **`` `pkg-hip-power-target `` (`0xfffffe000a1cf1ec` -> `setHotInPocketBudget` `0xfffffe000a1ae134`)**:
   * **Default / Reset Value**: `0xff000000` (`255.0 W`, stored at `0xfffffe000c388ca8 + 0x24`).
   * **Behavior**: Computes `mW = (uint32_t)roundf((float)*a1 * 2^-24 * 1000.0f)` and calls `setHotInPocketBudget(mW, 2)` -> sets `*(float *)(this + 9500)` (`PackageLimiter + 32` `"HiP"`) `= (float)mW / 1000.0f` and clears dirty flag `this + 9559`.
   * **Clamping / Reset**: No explicit clamp in the setter lambda; `PackageLimiter::update100ms` and `handleGetHotInPocketMode` treat any value `>= 64.0f` (including `0xff000000` -> `255.0 W`) as disabled (`HiP` inactive).

3. **`` `pkg-low-power-target `` (`0xfffffe000a1cf268` -> `setLowPowerModeBudget` `0xfffffe000a1ae50c`)**:
   * **Default / Reset Value**: `0xff000000` (`255.0 W`, stored at `0xfffffe000c388d18 + 0x24`).
   * **Clamping & Reset Sentinel**:
     ```c
     // 0xfffffe000a1cf268
     v1 = (float)*a1 * 0.000000059604645f; // * 2^-24
     if ( v1 >= 25.0 ) {
       *a1 = 0xFF000000; // canonical reset value stored to IORegistry & PropertyName.CurrentValue
       v1 = 65535.0;     // internal unlimited sentinel
     }
     v2 = roundf(v1 * 1000.0f); // 0xfffffe000b78fab0
     clpc::CLPC::setLowPowerModeBudget(&clpc::_clpc, (unsigned int)v2, 1);
     ```
   * **Side Effect**: `setLowPowerModeBudget` (`0xfffffe000a1ae50c`) updates `*(float *)(this + 9524)` (`+0x2534` / `xmmword_FFFFFE000C396CB4`, `"LowPowerMode"`), clears dirty flag `this + 9560`, and sets `*(uint8_t *)(this + 9432)` `= (watts < 25.0f)`. When `watts < 25.0f`, `clpc::cpu::Limiter::run` (`0xfffffe000a1924e4`) engages a hard CPU effort cap (`flt_FFFFFE000C386D58[cluster]`, reason `0x31200003` `824180739`). Writing any value `>= 25.0 W` (e.g., `0xff000000`) resets the IORegistry property to `0xff000000` and disables the CPU low-power cap (`65535.0 W`).
