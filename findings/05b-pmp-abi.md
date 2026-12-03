# `com.apple.driver.ApplePMP` Userspace IOKit ABI (macOS 15.7.4 / T8103)

**Target Binary:** `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePMP`  
**Imagebase:** `0xfffffe00075a9840`  
**MD5:** `e0d6e0f98a30e29cc49bf644fc97fdb5`

---

## 1. Service Matching, `IOServiceOpen` Type, and Access Control

### 1.1 Service Class & `IOServiceOpen` Type
- **Service class (`IOServiceMatching`):** `"ApplePMP"`
- **UserClient registration:** `ApplePMP` does **not** override `IOService::newUserClient`. Instead, `ApplePMP::start` (`0xfffffe0009f2010c`) sets the registry property `IOUserClientClass` (`gIOUserClientClassKey`) to `"ApplePMPUserClient"` (`0xfffffe00075aa2f5`).
- **`IOServiceOpen` `type`:** `ApplePMPUserClient` does **not** override `IOUserClient::initWithTask`. `ApplePMPUserClient::start` (`0xfffffe0009f26fe4`) only calls `IOUserClient::start(provider)` (`vtable + 0x600`) and casts `provider` to `ApplePMP *` via `OSMetaClassBase::safeMetaCast` (`0xfffffe0008e35568`), storing it at `this + 0xd8` (`*((_QWORD *)this + 27)`). Any `type` (conventionally `0`) is accepted by `IOServiceOpen`.

```c
// ApplePMP::start (0xfffffe0009f2010c) [excerpt]
v35 = MEMORY[0xFFFFFE0008E7D2A8]("ApplePMPUserClient");
(*(void (__fastcall **)(ApplePMP *, const OSSymbol *, __int64))(*(_QWORD *)this + 632LL))(
  this, gIOUserClientClassKey, v35);

// ApplePMPUserClient::start (0xfffffe0009f26fe4)
__int64 __fastcall ApplePMPUserClient::start(ApplePMPUserClient *this, IOService *a2)
{
  v4 = (ApplePMPUserClient *)(*((__int64 (**)(void))&`vtable for'IOUserClient + 192))();
  if ( ((unsigned __int8)v4 & 1) == 0 )
    ApplePMPUserClient::start(v4, v5); // cold panic
  v6 = MEMORY[0xFFFFFE0008E35568](a2, ApplePMP::metaClass);
  *((_QWORD *)this + 27) = v6;
  if ( v6 == 0 )
    ApplePMPUserClient::start(nullptr, v7); // cold panic
  return 1;
}
```

### 1.2 Authorization Gate (`ApplePMPUserClient::externalMethod` & `_checkEntitlement`)
`ApplePMPUserClient::externalMethod` (`0xfffffe0009f27050`) enforces that the calling task is **either** running as `"root"` (`IOUserClient::clientHasPrivilege(current_task(), "root") == 0`) **or** holds the boolean entitlement `"com.apple.private.pmp.performance-spi"` (`== *kOSBooleanTrue`) checked by `ApplePMPUserClient::_checkEntitlement` (`0xfffffe0009f27148`). Otherwise it returns `0xe00002c1` (`kIOReturnNotPrivileged`).

```c
// ApplePMPUserClient::externalMethod (0xfffffe0009f27050)
v12 = current_task(); // 0xfffffe00087cc6d4
v13 = IOUserClient::clientHasPrivilege(v12, "root"); // 0xfffffe0008f71b58
if ( (_DWORD)v13 != 0 )
{
  v14 = v13;
  if ( (unsigned int)ApplePMPUserClient::_checkEntitlement(v13) != 0 )
    return v14; // 0xe00002c1 (kIOReturnNotPrivileged)
}
```

```c
// ApplePMPUserClient::_checkEntitlement (0xfffffe0009f27148)
v1 = 0xE00002C1LL; // 3758097089LL
v2 = current_task();
v3 = IOUserClient::copyClientEntitlement(v2, "com.apple.private.pmp.performance-spi"); // 0xfffffe0008f723f0
if ( v3 != 0 )
{
  v4 = (OSBoolean *)v3;
  v5 = *kOSBooleanTrue;
  v4->release();
  return (v4 == v5) ? 0 : 0xE00002C1LL;
}
return v1;
```

Note on `clientMemoryForType` (`0xfffffe0009f27220`): `type == 0` maps the PMP shared-memory `IOMemoryDescriptor *` (`*(provider + 288)`), gated solely on `clientHasPrivilege(..., "root") == 0` (no entitlement fallback).

Note on sibling classes in the same kext: `com.apple.driver.ApplePMP` also contains `ApplePMPv2` / `ApplePMPv2UserClient` (7 selectors, `0..6`, requiring root or `com.apple.private.pmp.performance-spi` for selectors `>= 2`) and `ApplePMPThermal` / `ApplePMPThermalUserClient` (fan RPM `_setRPM`/`_getRPM`). On T8103, the primary PMP driver matching `ApplePMP` uses `ApplePMPUserClient`.

---

## 2. `ApplePMPUserClient::_methods` Dispatch Table (`0xfffffe0008046d40`)

`ApplePMPUserClient::externalMethod` (`0xfffffe0009f27050`) dispatches selectors `0..17` (`selector < 0x12`) using the 18-entry `IOExternalMethodDispatch` array `ApplePMPUserClient::_methods` at `0xfffffe0008046d40` (24 bytes per entry).

| Sel | Method Symbol | VA | `scalarIn` | `structIn` | `scalarOut` | `structOut` |
|---:|---|---|---:|---:|---:|---:|
| 0 | `_pmuTelemetryEnable` | `0xfffffe0009f26750` | 4 | 0 | 3 | 0 |
| 1 | `_pmuTelemetryDisable` | `0xfffffe0009f2683c` | 1 | 0 | 0 | 0 |
| **2** | **`_ping`** | **`0xfffffe0009f26890`** | **0** | **0** | **1** | **0** |
| 3 | `_samplerEnable` | `0xfffffe0009f268f0` | 5 | 0 | 4 | 0 |
| 4 | `_samplerDisable` | `0xfffffe0009f269d8` | 1 | 0 | 0 | 0 |
| 5 | `_samplerConfigCustomReg` | `0xfffffe0009f26a2c` | 10 | 0 | 0 | 0 |
| 6 | `_pmSendCommand` | `0xfffffe0009f26ae4` | 5 | 0 | 0 | 0 |
| 7 | `_setProperty` | `0xfffffe0009f26b94` | 2 | 0 | 1 | 0 |
| 8 | `_pBattEnable` | `0xfffffe0009f26c08` | 1 | 0 | 0 | 0 |
| 9 | `_pBattDisable` | `0xfffffe0009f26c84` | 0 | 0 | 0 | 0 |
| **10** | **`_fastDieControllerEnable`** | **`0xfffffe0009f26cc0`** | **0** | **0** | **0** | **0** |
| **11** | **`_fastDieControllerDisable`** | **`0xfffffe0009f26cfc`** | **0** | **0** | **0** | **0** |
| **12** | **`_fastDieControllerSetLifeTimeServoTempTarget`** | **`0xfffffe0009f26d38`** | **1** | **0** | **0** | **0** |
| **13** | **`_getNumDVFSDomains`** | **`0xfffffe0009f26d8c`** | **0** | **0** | **1** | **0** |
| **14** | **`_getNumDVFSStates`** | **`0xfffffe0009f26ddc`** | **1** | **0** | **3** | **0** |
| **15** | **`_getDVFSDomainName`** | **`0xfffffe0009f26e60`** | **1** | **0** | **0** | **10** |
| **16** | **`_getDVFSStateName`** | **`0xfffffe0009f26ee4`** | **2** | **0** | **0** | **10** |
| **17** | **`_setDVFSStates`** | **`0xfffffe0009f26f6c`** | **5** | **0** | **0** | **0** |

---

## 3. Detailed Selector ABIs, Bounds Checks & Reset Behavior

### 3.1 Selector `2` — `_ping` (`0xfffffe0009f26890`)
- **Dispatch counts:** `scalarIn = 0`, `structIn = 0`, `scalarOut = 1`, `structOut = 0`.
- **Implementation:** `ApplePMPUserClient::_ping` (`0xfffffe0009f26890`) -> `ApplePMP::_ping` (`0xfffffe0009f24d88`) -> `ApplePMP::_pingGated` (`0xfffffe0009f24de4`).
- **Behavior:**
  - Requires `*((_DWORD *)pmp + 34) == 2` (PMP initialized) and `(*((_BYTE *)pmp + 376) & 1) == 0` (no ping in flight); otherwise returns `0xe00002d8` (`kIOReturnNotReady`).
  - Records start time via `MEMORY[0xFFFFFE00088ED78C]()`, sends message `0x5000000000000ULL` over RTBuddy endpoint `*(pmp + 55)`, sleeps with timeout `1000000000` ns (`commandSleep(..., 1, 1000000000)`), and computes `*a2 = MEMORY[0xFFFFFE00088ED78C]() - start` (32-bit delta, stored zero-extended into `scalarOutput[0]`).
  - Returns `0xe00002d6` (`kIOReturnTimeout`) if timed out, `0` on reply (`_messageHandler` sees `(msg >> 48) & 0xF == 6`).

```c
// ApplePMPUserClient::_ping (0xfffffe0009f26890)
result = ApplePMP::_ping(*(ApplePMP **)(v5 + 216), &v10);
a3[20] = 1;                  // scalarOutputCount = 1
**((_QWORD **)a3 + 9) = v10; // scalarOutput[0] = uint32 delta
return result;
```

---

### 3.2 Selectors `10`, `11`, `12` — Fast-Die Controller & LifetimeServo Temp Target

#### Sel `10`: `_fastDieControllerEnable` (`0xfffffe0009f26cc0`)
- **Dispatch counts:** `0, 0, 0, 0`.
- **Implementation:** Calls `ApplePMP::_enableFastDieController` (`0xfffffe0009f23ebc`) -> `ApplePMP::_enableFastDieControllerGated` (`0xfffffe0009f23d94`).
- **Behavior:** Waits while `*((_BYTE *)pmp + 393) == 1` (returns `0xe00002d7` if `state == 3`), sends `0x70000000000001ULL` (msg type `7`, subtype `0`, enable=`1`) to RTBuddy endpoint `*(pmp + 55)`, sets `*(pmp + 393) = 1`, wakes waiters, returns `0`.

#### Sel `11`: `_fastDieControllerDisable` (`0xfffffe0009f26cfc`)
- **Dispatch counts:** `0, 0, 0, 0`.
- **Implementation:** Calls `ApplePMP::_disableFastDieController` (`0xfffffe0009f24098`) -> `ApplePMP::_disableFastDieControllerGated` (`0xfffffe0009f23f18`).
- **Behavior:** Waits while `*(pmp + 393) == 1`, sends `0x70000000000000ULL` (msg type `7`, subtype `0`, enable=`0`) to RTBuddy endpoint `*(pmp + 55)`, sets `*(pmp + 393) = 1`, wakes waiters, and then invokes `commandGate->runAction(ApplePMP::_applyFastDieMitigationsGated)` (`0xfffffe0009f23c00`) to re-apply `AppleCLPC` `"setAETSMaxControlEffortFunction"` mitigations from shared memory (`+49152`).

#### Sel `12`: `_fastDieControllerSetLifeTimeServoTempTarget` (`0xfffffe0009f26d38`)
- **Dispatch counts:** `scalarIn = 1`, `structIn = 0`, `scalarOut = 0`, `structOut = 0`.
- **Input:** `scalarInput[0]` = `int32_t target_centi_C` (signed hundredths of °C, e.g., `8500` = `85.00 °C`).
- **Implementation:** `ApplePMPUserClient::_fastDieControllerSetLifeTimeServoTempTarget` (`0xfffffe0009f26d38`) -> `ApplePMP::_setFastDieLifeTimeServoTempTarget` (`0xfffffe0009f21270`) -> `ApplePMP::_setFastDieLifeTimeServoTempTargetGated` (`0xfffffe0009f240f4`).
  - Also reachable via `IORegistryEntrySetCFProperties` (`ApplePMP::setProperties` `0xfffffe0009f2113c`) using property key `"LifetimeServoDieTemperatureTargetPropertyKey"` (`OSNumber`).
- **Encoding:** Converts centi-°C to unsigned 32-bit Q16.16 °C and sends RTBuddy message type `7`, subtype `4`:
  ```c
  // ApplePMP::_setFastDieLifeTimeServoTempTargetGated (0xfffffe0009f240f4)
  v6 = (unsigned int)((*a2 << 16) / 100) | 0x74000000000000LL;
  ```
  Verified in ARM64 assembly (`0xfffffe0009f24120..0xfffffe0009f24140`): `LSL W8, W8, #0x10`, signed multiply-shift divide by `100` (`0x51EB851F`), `ORR X8, X8, #0x74000000000000`.
- **Bounds Checks:** **NONE** in the UserClient or `ApplePMP` kext (no min/max centi-°C clamp or rejection). Note that `LSL W8, W8, #16` is a 32-bit signed shift, so values outside `[-32768, 32767]` centi-°C (`[-327.68 °C, +327.67 °C]`) wrap/overflow 32-bit `W8` before `/ 100`.
- **Reset Behavior:** **No default is cached** by `ApplePMP` and `ApplePMPUserClient::clientClose` (`0xfffffe0009f271cc`) does **not** reset it. To restore normal behavior from userspace, you must either write the originally observed value back or disable the fast-die controller via Sel `11` (`_fastDieControllerDisable`).

---

### 3.3 Selectors `13`–`16` — DVFS Domain & State Queries

All four query selectors read from the PMP shared-memory descriptor `*(pmp + 37)` at offset `+0x4000`. Each domain record is `44` (`0x2C`) bytes:

```c
// Shared-memory layout at (sharedMem + 0x4000)
struct ApplePMPDVFSDomainEntry {
    char name[8];              // +0x00: null-terminated (copied up to 10 bytes by _getDVFSDomainName)
    struct {
        char name[12];         // +0x08 + 12*s: state name (copied up to 10 bytes by _getDVFSStateName)
    } states[3];               // max 3 states per domain in ApplePMP
}; // sizeof == 44 (0x2C) bytes; max 4 domains (176 bytes total)

// At (sharedMem + 0x4000 + 1264) (+0x4F0): uint32_t defaultMinState[4];
// At (sharedMem + 0x4000 + 1280) (+0x500): uint32_t defaultInvMaxState[4];
```

#### Sel `13`: `_getNumDVFSDomains` (`0xfffffe0009f26d8c`)
- **Dispatch counts:** `scalarIn = 0`, `structIn = 0`, `scalarOut = 1`, `structOut = 0`.
- **Output:** `scalarOutput[0]` = `numDomains` (`0..4`), counted in `ApplePMP::_getNumDVFSDomains` (`0xfffffe0009f24f0c`) by scanning up to `4` entries (`stride = 44`) until `*entry == 0`.

#### Sel `14`: `_getNumDVFSStates` (`0xfffffe0009f26ddc`)
- **Dispatch counts:** `scalarIn = 1`, `structIn = 0`, `scalarOut = 3`, `structOut = 0`.
- **Input:** `scalarInput[0]` = `uint64_t domainIndex`.
- **Outputs (`scalarOutput[0..2]`):**
  From `ApplePMP::_getNumDVFSStates` (`0xfffffe0009f24f78`):
  ```c
  *a3 = v17;                                                  // scalarOutput[0]: numStates (0..3)
  *a4 = *(unsigned int *)(v11 + 1264 + 4 * a2);               // scalarOutput[1]: defaultMinState (floor index)
  *a5 = v17 + ~(unsigned __int64)*(unsigned int *)(v11 + 1280 + 4 * a2);
                                                              // scalarOutput[2]: defaultMaxState (ceiling index)
  ```
  - `scalarOutput[0]`: **`numStates`** (`0..3`) — number of non-empty state entries (`stride = 12`) in domain `domainIndex`.
  - `scalarOutput[1]`: **`defaultMinState`** — default/boot minimum (floor) DVFS state index (`cachedDefaultMinState[domainIndex]` in `_setDVFSStates`).
  - `scalarOutput[2]`: **`defaultMaxState`** — default/boot maximum (ceiling) DVFS state index in user-facing numbering (`(numStates - 1) - defaultInvMaxState[domainIndex]`, matching `cachedDefaultMaxState[domainIndex]` in `_setDVFSStates`).
- **Bounds Check & Kernel Panic Risk (Off-by-One Bug):**
  `ApplePMP::_getNumDVFSStates` (`0xfffffe0009f24fec..0xfffffe0009f24ff0`) checks:
  ```asm
  BL  ApplePMP::_getNumDVFSDomains
  CMP X0, X20                     ; X0 = numDomains, X20 = domainIndex
  B.CC ApplePMP::_getNumDVFSStates.cold.1 ; branch if numDomains < domainIndex
  ```
  `ApplePMP::_getNumDVFSStates.cold.1` (`0xfffffe0009f2a81c`) calls `panic` (`0xfffffe0009028a60`) with `"ApplePMP: %s:%u REQUIRE failed: %s"` (`"_domainIndex <= _getNumDVFSDomains()"`).
  - **Calling Sel `14` with `domainIndex > numDomains` triggers an immediate kernel panic.**
  - Due to the `<=` off-by-one, `domainIndex == numDomains` passes the check and reads 1 slot past the active domains. Always pass `domainIndex < scalarOutput_from_sel13`.

#### Sel `15`: `_getDVFSDomainName` (`0xfffffe0009f26e60`)
- **Dispatch counts:** `scalarIn = 1`, `structIn = 0`, `scalarOut = 0`, `structOut = 10`.
- **Input:** `scalarInput[0]` = `uint64_t domainIndex`.
- **Output:** `char structureOutput[10]` (10-byte `strlcpy` from `sharedMem + 0x4000 + 44 * domainIndex`, `structureOutputSize = 10`).
- **Bounds Check:** `ApplePMP::_getDVFSDomainName` (`0xfffffe0009f25054`) returns `0` if `domainIndex > 3`; `ApplePMPUserClient::_getDVFSDomainName` returns `0xe00002bc` (`kIOReturnError`).

#### Sel `16`: `_getDVFSStateName` (`0xfffffe0009f26ee4`)
- **Dispatch counts:** `scalarIn = 2`, `structIn = 0`, `scalarOut = 0`, `structOut = 10`.
- **Inputs:** `scalarInput[0]` = `uint64_t domainIndex`, `scalarInput[1]` = `uint64_t stateIndex`.
- **Output:** `char structureOutput[10]` (10-byte `strlcpy` from `sharedMem + 0x4000 + 44 * domainIndex + 8 + 12 * stateIndex`, `structureOutputSize = 10`).
- **Bounds Check:** `ApplePMP::_getDVFSStateName` (`0xfffffe0009f250e8`) returns `0` unless `domainIndex <= 3 && stateIndex <= 2`; otherwise `ApplePMPUserClient::_getDVFSStateName` returns `0xe00002bc` (`kIOReturnError`).

---

### 3.4 Selector `17` — `_setDVFSStates` (`0xfffffe0009f26f6c`)

- **Dispatch counts:** `scalarIn = 5`, `structIn = 0`, `scalarOut = 0`, `structOut = 0`.
- **Implementation:** `ApplePMPUserClient::_setDVFSStates` (`0xfffffe0009f26f6c`) -> `ApplePMP::_setDVFSStates` (`0xfffffe0009f251a8`).

#### Exact Meaning of All 5 Input Scalars (`scalarInput[0..4]`)
From `ApplePMP::_setDVFSStates` (`0xfffffe0009f251a8`):
```c
for ( i = 0; i != NumDVFSDomains; ++i )
{
  v16 = (4 * i) & 0x3C;
  v17 = (i <= 0xF) ? a2 : a3;
  v32[i + 32] = (v17 >> v16) & 0xF; // minState[i] (floor)
  v18 = (i <= 0xF) ? a4 : a5;
  v32[i]      = (v18 >> v16) & 0xF; // maxState[i] (ceiling)
}
```
- **`scalarInput[0]` (`a2`):** Packed 4-bit **`minState` (floor)** nibbles for domains `0..15` (`minState[i] = (input[0] >> (4 * i)) & 0xF`).
- **`scalarInput[1]` (`a3`):** Packed 4-bit **`minState` (floor)** nibbles for domains `16..31` (unused on `ApplePMP`, where `NumDVFSDomains <= 4`).
- **`scalarInput[2]` (`a4`):** Packed 4-bit **`maxState` (ceiling)** nibbles for domains `0..15` (`maxState[i] = (input[2] >> (4 * i)) & 0xF`).
- **`scalarInput[3]` (`a5`):** Packed 4-bit **`maxState` (ceiling)** nibbles for domains `16..31` (unused on `ApplePMP`).
- **`scalarInput[4]` (`a6`):** **Watchdog override duration in seconds** (`uint64_t`). Passed to `IOTimerEventSource::setTimeout(a6, 1000000000)` (`0x3B9ACA00` ns scale) at `0xfffffe0009f2546c..0xfffffe0009f25480`. When the timer expires, `ApplePMP::_setDVFSTimerHandler` (`0xfffffe0009f25540`) automatically resets all domains via `_setDVFSStates(this, 0, 0, 0, 0, 0)`.

Before sending PM command `6` (`v31 = 6`), `_setDVFSStates` converts `maxState[v20]` to PMP firmware's inverted numbering and sends `(domainIndex, 0, minState, invMaxState)`:
```c
v33[0] = v20;               // domainIndex
v33[1] = 0;
v33[2] = v32[v20 + 32];     // minState (floor)
v33[3] = v30 + ~v32[v20];   // (numStates - 1) - maxState (inverted ceiling)
ApplePMP::_sendPMCommandGated(&v31 /* 6 */, v33);
```

#### Bounds Checks & Panic Risk
1. **No state-index bounds check in `_setDVFSStates`:** Unlike `ApplePMPv2::setDVFSStates` (`0xfffffe0009f2985c`), `ApplePMP::_setDVFSStates` (`0xfffffe0009f251a8`) does **not** verify `minState < numStates`, `maxState < numStates`, or `minState <= maxState`. Out-of-range nibbles (`maxState >= numStates`) wrap `v30 + ~maxState` (e.g., `0xFFF3` when truncated to 16 bits in `_sendPMCommand`).
2. **`_sendPMCommand` (`0xfffffe0009f232b8`) checks & panics:**
   - Returns `0xe00002c2` (`kIOReturnBadArgument`) if `domainIndex >= *(pmp + 196)` or `*(pmp + 216) == 0`.
   - **Firmware reply assertions (kernel panic):** `_sendPMCommand` panics at `0xfffffe0009f2a750` / `0xfffffe0009f2a794` / `0xfffffe0009f2a7d8` (`REQUIRE failed`) if PMP's reply message does not echo `cmd + 1`, `domainIndex`, and `a4` (`0`).
   - `_getNumDVFSStates` inside `_setDVFSStates` only loops `0 .. NumDVFSDomains - 1`, so it will not trigger the `_getNumDVFSStates` panic.

#### Exact Arguments to Reset / Clear Floor & Ceiling Overrides
- **Reset arguments:** `scalarInput[0..4] = { 0, 0, 0, 0, 0 }` (specifically, `scalarInput[4] == 0` while `dvfsStatesOverrideBySPI == 1`; `input[0..3]` are ignored on reset).
- **Reset behavior (`a6 == 0`):**
  - If `dvfsStatesOverrideBySPI == 0` (no override active): returns `0xe00002bc` (`kIOReturnError`) immediately.
  - If `dvfsStatesOverrideBySPI == 1`: cancels the watchdog timer (`IOTimerEventSource`), overwrites `v32[i + 32]` and `v32[i]` with `cachedDefaultMinState[i]` and `cachedDefaultMaxState[i]` (saved when the first override was applied), sends PM command `6` for all `0..NumDVFSDomains - 1`, clears `dvfsStatesOverrideBySPI = 0`, and disables the timer.
  - Note: `ApplePMPUserClient::clientClose` (`0xfffffe0009f271cc`) does **not** clear an active override; either send `{0, 0, 0, 0, 0}` explicitly or wait for the `scalarInput[4]`-second watchdog timer to fire.
