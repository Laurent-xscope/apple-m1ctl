# `com.apple.driver.ApplePMGR` Properties & Tuning ABI (`T8103` / M1, macOS 15.7.4 `24G517`)

**Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePMGR`  
**Imagebase**: `0xfffffe000759a180` (`AppleT8103PMGR` live `IOClass` on `pmgr@3B700000`, `compatible = "pmgr1,t8103"`)  
**Target Functions**:
1. `ApplePMGR::setProperties(OSObject *)` — `0xfffffe0009ec92b4` (size `0xa54`)
2. `ApplePMGR::_setFixedFreq(unsigned int, ApplePMGR::PerfDomain *)` — `0xfffffe0009ec8b44` (size `0xbc`)
3. `ApplePMGR::_applyParam(ApplePMGR::Param, bool)` — `0xfffffe0009ec9d08` (size `0x38c`)

---

## 1. `ApplePMGR::setProperties(OSObject *)` (`0xfffffe0009ec92b4`)

### 1.1 Access Control, Type Validation & Error Returns
- **Privilege Gate** (`0xfffffe0009ec92b4` prologue):
  - Obtains `current_task()` (`0xfffffe00087CC6D4`) and calls `IOUserClient::clientHasPrivilege(task, "root")` (`0xfffffe0008F71B58`).
  - If not root (`v5 != 0`), checks `IOUserClient::copyClientEntitlement(task, "com.apple.private.kernel.system-override")` (`0xfffffe0008F723F0`) and requires `entitlement == *kOSBooleanTrue` (`0xfffffe000c36f870`), releasing the returned object via vtable `+40`; otherwise returns `v5` (e.g. `kIOReturnNotPrivileged`).
- **Top-Level Argument Check**:
  - Casts `a2` with `OSMetaClassBase::safeMetaCast(a2, OSDictionary::metaClass)` (`0xfffffe0008E35568`, `0xfffffe000c36ed10`).
  - If `NULL`, returns `0xe00002c2` (`3758097090LL`, `kIOReturnBadArgument`, `0xfffffe0009ec9ca8: MOV W21, #0xE00002C2`).
- **Per-Key Processing**:
  - Missing keys or values that fail `safeMetaCast` to the expected `OSNumber`/`OSData` class are silently skipped (`setProperties` still returns `0` / `kIOReturnSuccess`).

```c
// ApplePMGR::setProperties(OSObject *a2) @ 0xfffffe0009ec92b4 (verified prologue)
v4 = current_task();                                   // 0xfffffe00087CC6D4
v5 = IOUserClient::clientHasPrivilege(v4, "root");     // 0xfffffe0008F71B58
if ( (int)v5 != 0 ) {
  v7 = IOUserClient::copyClientEntitlement(v4, "com.apple.private.kernel.system-override"); // 0xfffffe0008F723F0
  if ( !v7 )
    return v5;
  v8 = (OSBoolean *)v7;
  v9 = *kOSBooleanTrue;                                // 0xfffffe000c36f870
  v8->release();                                       // vtable + 40
  if ( v8 != v9 )
    return v5;
}
dict = safeMetaCast(a2, OSDictionary::metaClass);      // 0xfffffe0008E35568
if ( !dict )
  return 0xe00002c2;                                   // kIOReturnBadArgument
```

### 1.2 Valid Dictionary Keys, Types, Units & Ranges

`setProperties` runs three sequential loops over the input `OSDictionary`:

#### Loop 1 — Ring Oscillator (ROSC) Command & Data Keys (per `PerfDomain`, stride `280` bytes at `*((_QWORD *)this + 2737)`, count `*((_DWORD *)this + 5476)`)
1. **`ApplePMGR%sRoscCommand`** (`0xfffffe000759e419`, pointer at `perfDomain + 40`):
   - **Type**: `OSNumber` (`0xfffffe000c36f0a8`), read via `unsigned32BitValue()` (vtable `+360`) and truncated to 16 bits (`__int16 v19`).
   - **Bitfield / Range**:
     - Bits `13..12` (`0x3000`): trigger mask. If `(cmd & 0x3000) == 0`, no ROSC read/phase-4 action runs and the property is simply reset to `0`.
     - Bit `13` (`0x2000`): runs `roscDataRead` (`vtable + 0xca8 = 3240`, `ApplePMGR::roscDataRead` at `0xfffffe0009eff6e0`) for `phase = 0` (start measurement if idle), `phase = 1` (under `IOLock` + `splhigh`/`splx` `0x88E5968`), and `phase = 2` (compute averages/values). `phase = 1` return value sets/clears bit `0x2000` in `v20`.
     - Bit `12` (`0x1000`): invokes `roscDataRead` with `phase = 4`.
     - Bits `5..0` (`0x3F`): `RoscTypeID`. If `0`, iterates `typeID = 1` then `2`; if non-zero (`!= 3`), searches `perfDomain->roscData` (`*(perfDomain + 56)`, 24-byte entries, count `*(perfDomain + 64)`) for `*(_DWORD *)entry == typeID` (`typeID == 3` skips the loop).
   - **Side-effect / Reset**: Refreshes `ApplePMGR%sRoscData` via `OSData::withBytes(perfDomain->roscData, 24 * perfDomain->roscDataCount)` and writes `ApplePMGR%sRoscCommand` back as a 32-bit `OSNumber` (`1` if `(v20 & 0x2000) != 0`, else `0`).

2. **`ApplePMGR%sRoscData`** (`0xfffffe000759e44e`, pointer at `perfDomain + 48`, checked only when `ApplePMGR%sRoscCommand` is absent or not an `OSNumber`):
   - **Type**: `OSData` (`0xfffffe000c36f080`), read via `getBytesNoCopy()` (vtable `+408`) and `getLength()` (vtable `+352`).
   - **Unit / Record Layout**: Packed array of **24-byte (`0x18`) `RoscData` records** (`length < 24` is a no-op; `length / 24` records processed under `IOLock`).
   - From `ApplePMGR::roscDataUpdate` (`0xfffffe0009eff448`, vtable `+0xcb8 = 3256`) and `ApplePMGR::roscDataRead` (`0xfffffe0009eff6e0`), each 24-byte `RoscData` entry is matched by:
     - `+0x00` (`uint32_t`): `type` (`1` = `kRoscTypeDataRaw`, `3` = reference calibration)
     - `+0x04` (`uint32_t`): `subType` (must be `1` when `sum == true`, checked by `.cold` asserts in `roscDataUpdate`)
     - `+0x08` (`uint32_t`): `id` / measurement kind
     - `+0x0c` (`uint16_t`): `field_c`
     - `+0x0e` (`uint16_t`): `node` (`1..16` when `type == 1 && subType == 1 && id == 2`, or `type == 1 && subType == 3 && id == 4`)
     - `+0x10` (`uint64_t`): 56-bit `value` (`& 0x00FFFFFFFFFFFFFF`) | `(uint64_t)counter << 56` (`HIBYTE`, must be `0` when `type == 1` inside `roscDataUpdate`).
   - **Side-effect**: Overwrites `ApplePMGR%sRoscData` in IORegistry with the updated `perfDomain->roscData` buffer (`24 * roscDataCount` bytes).

#### Loop 2 — Per-Domain Fixed Frequency Keys
- **`ApplePMGR%sFixedFreq`** (`0xfffffe000759f13b`, `OSSymbol *` at `perfDomain + 32`):
  - **Type**: `OSNumber` (32-bit unsigned via `unsigned32BitValue()`, vtable `+360`).
  - **Units**: **MHz** (`0` clears the fixed-frequency lock; non-zero selects a P-state in `MHz`).
  - Calls `ApplePMGR::_setFixedFreq(this, requestedMHz, perfDomain)` (`0xfffffe0009ec9a5c`) and writes the actual selected MHz (or `0` when cleared) back to the `ApplePMGR%sFixedFreq` property as a 32-bit `OSNumber`.

```c
// ApplePMGR::setProperties Loop 2 @ 0xfffffe0009ec9a14..0xfffffe0009ec9a9c (Hex-Rays cleaned)
for ( idx = 0; idx < perfDomainCount; ++idx ) {
  perfDomain = perfDomains[idx];
  sym = perfDomain->fixedFreqSymbol;                   // *(perfDomain + 32)
  if ( sym ) {
    valObj = dict->getObject(sym);                     // vtable + 552
    num = safeMetaCast(valObj, OSNumber::metaClass);
    if ( num ) {
      reqMHz = num->unsigned32BitValue();              // vtable + 360
      actualMHz = ApplePMGR::_setFixedFreq(this, reqMHz, perfDomain); // 0xfffffe0009ec9a5c
      outNum = OSNumber::withNumber(actualMHz, 32);    // 0xfffffe0008E74C94
      this->setProperty(sym, outNum);                  // vtable + 632
      outNum->release();
    }
  }
}
```

#### Valid `%s` Domain Names on `T8103`
`ApplePMGR::initFixedFreq` (`0xfffffe0009ede3c4`) constructs `"ApplePMGR%sFixedFreq"` with `snprintf(buf, 35, "ApplePMGR%sFixedFreq", perfDomain->data->name)` for **every** entry in `perf-domains` (`IODeviceTree:/arm-io/pmgr`, `pmgr1,t8103`). On `T8103`, `perf-domains` contains 6 entries (`28` bytes each):

| Index | `%s` Domain Name | `perf-domains` ID (`+0x00`) | `isCPU` flag (`+0x02`) | `ApplePMGR%sFixedFreq` Key | Hardware Effect in `_setFixedFreq` |
|---|---|---|---|---|---|
| 0 | `SOC` | `0` | `0` | `ApplePMGRSOCFixedFreq` | Stores `fixedFreqState` (`+0x11`); `cpuComplex == NULL` (no `_handleCPUPerfRequest`) |
| 1 | `ECPU` | `1` | `1` | `ApplePMGRECPUFixedFreq` | Stores `fixedFreqState` (`+0x11`) **and** calls `_handleCPUPerfRequest` |
| 2 | `DCS` | `2` | `0` | `ApplePMGRDCSFixedFreq` | Stores `fixedFreqState` (`+0x11`); `cpuComplex == NULL` (no `_handleCPUPerfRequest`) |
| 3 | `PCPU` | `5` | `1` | `ApplePMGRPCPUFixedFreq` | Stores `fixedFreqState` (`+0x11`) **and** calls `_handleCPUPerfRequest` |
| 4 | `ANE` | `8` | `0` | `ApplePMGRANEFixedFreq` | Stores `fixedFreqState` (`+0x11`); `cpuComplex == NULL` (no `_handleCPUPerfRequest`) |
| 5 | `DISP` | `11` (`0x0b`) | `0` | `ApplePMGRDISPFixedFreq` | Stores `fixedFreqState` (`+0x11`); `cpuComplex == NULL` (no `_handleCPUPerfRequest`) |

*(Note: Live `IODeviceTree:/arm-io/pmgr` `perf-domains` verified via `ioreg`; `ApplePMGR::initFixedFreq` at `0xfffffe0009ede3c4` allocates symbols for all domains unconditionally, while `cpuComplex != NULL` (`perfDomain + 232`) is populated only for `ECPU`/`PCPU` where `isCPU == 1`.)*

#### Loop 3 — Duty-Cycle Voltage / Frequency Droop (DVD) Parameters
`ApplePMGR::ApplePMGR` (`0xfffffe0009ec3864`) copies a 27-entry `Param` table (`864` bytes = `27 * 32` bytes) from `0xfffffe0008038c58` to `this + 8728` (`0x2218`). Each 32-byte struct has layout:
```c
struct ParamEntry {          // 32 bytes at this + 8728 + 32 * idx
  const char *dtName;        // +0x00 (DT property & boot-arg name)
  const char *propName;      // +0x08 (IORegistry property name; NULL except idx 2..8)
  OSSymbol   *propSym;       // +0x10 (created in start() if dtName found & propName != NULL)
  uint8_t     valid;         // +0x18 (1 if dtName existed in DT during start())
  uint32_t    value;         // +0x1c (current parameter value; this + 2189 uint32s = +8756)
};
```
In `0xfffffe0008038c58`, **only indices `2..8` have a non-NULL `propName`** (all other 20 `Param` indices `[0..1, 9..26]` have `propName == NULL` and cannot be written via `setProperties`). All 7 keys expect a 32-bit unsigned `OSNumber` (`vtable + 360`):

| `Param` Index | Key String (`propName`) | DT / Boot-Arg Name (`dtName`) | Type & Units | Validation / Clamping (`setProperties` & `_verifyParamValue`) | `T8103` DT / `ioreg` Default |
|---|---|---|---|---|---|
| `2` (`0xfffffe000759b004`) | `AppleARMPerformanceControllerDVDPeriodUS1` | `dvd-period-us` (`0xfffffe000759aff6`) | `OSNumber` (`u32`, **microseconds**) | Must satisfy `val >= 4 * DVDThresholdUS1`; if violated, **rejected** (retains current `DVDPeriodUS1`) | `8000` us (`0x1f40`) |
| `3` (`0xfffffe000759b03f`) | `AppleARMPerformanceControllerDVDThresholdUS1` | `dvd-threshold-us` (`0xfffffe000759b02e`) | `OSNumber` (`u32`, **microseconds**) | Must satisfy `val <= (DVDPeriodUS1 >> 2)`; if violated, **rejected** (retains current `DVDThresholdUS1`) | `1000` us (`0x03e8`) |
| `4` (`0xfffffe000759b077`) | `AppleARMPerformanceControllerDVDFactor1` | `dvd-factor` (`0xfffffe000759b06c`) | `OSNumber` (`u32`, **Q16.16 fixed-point**, `65536 = 1.0`) | Clamped to **`<= 0x10000` (`65536`)** (`min(val, 65536)`) | `65536` (`0x10000`) |
| `5` (`0xfffffe000759b09f`) | `AppleARMPerformanceControllerDVDFactor1-slowloop` | `dvd-factor` | `OSNumber` (`u32`, **Q16.16**) | Clamped to **`<= 0x10000` (`65536`)** | `65536` (`0x10000`) |
| `6` (`0xfffffe000759b0d0`) | `AppleARMPerformanceControllerDVDFactor1-hip` | `dvd-factor` | `OSNumber` (`u32`, **Q16.16**) | Clamped to **`<= 0x10000` (`65536`)** | `65536` (`0x10000`) |
| `7` (`0xfffffe000759b0fc`) | `AppleARMPerformanceControllerDVDFactor1-upo` | `dvd-factor` | `OSNumber` (`u32`, **Q16.16**) | Clamped to **`<= 0x10000` (`65536`)** | `65536` (`0x10000`) |
| `8` (`0xfffffe000759b128`) | `AppleARMPerformanceControllerDVDFactor1-lpm` | `dvd-factor` | `OSNumber` (`u32`, **Q16.16**) | Clamped to **`<= 0x10000` (`65536`)** | `65536` (`0x10000`) |

```c
// ApplePMGR::setProperties Loop 3 @ 0xfffffe0009ec9ae8..0xfffffe0009ec9c94
for ( idx = 0; idx != 27; ++idx ) {
  sym = params[idx].propSym;                           // *(v73 - 3)
  if ( sym ) {
    valObj = dict->getObject(sym);                     // vtable + 552
    num = safeMetaCast(valObj, OSNumber::metaClass);
    if ( num ) {
      v77 = num->unsigned32BitValue();                 // vtable + 360
      v78 = v77;
      if ( idx >= 9 || idx <= 4 ) {                    // NOTE: idx 4 missing from clamp? Wait: unsigned(idx) <= 4 covers 0..4? NO!
        ...
```
**Important Decompiler / Validation Note on Index 4**: Wait — look closely at the branch condition in both `setProperties` (`0xfffffe0009ec9b70`) and `ApplePMGR::_verifyParamValue` (`0xfffffe0009ec4e4c`..`0xfffffe0009ec4ea4`):
- In `ApplePMGR::_verifyParamValue(this, idx, val)` (`0xfffffe0009ec4e4c`):
  ```c
  if ( 9 <= a2 || a2 <= 4 ) {
    if ( a2 == 3 ) {
      if ( (unsigned int)a3 > *(_DWORD *)(a1 + 8820) >> 2 ) // val > DVDPeriodUS1 / 4
        return *(unsigned int *)(a1 + 8852);                // current DVDThresholdUS1
    } else if ( a2 == 2 && (unsigned int)a3 < 4 * *(_DWORD *)(a1 + 8852) ) { // val < 4 * DVDThresholdUS1
      return *(unsigned int *)(a1 + 8820);                  // current DVDPeriodUS1
    }
    return a3;
  } else if ( (unsigned int)a3 >= 0x10000 ) {               // idx in {5, 6, 7, 8}
    return 0x10000;
  } else {
    return (unsigned int)a3;
  }
  ```
- Notice the range check bug/quirk in **both** `setProperties` (`if (9 <= v72 || v72 <= 4)`) and `_verifyParamValue` (`if (9 <= a2 || a2 <= 4)`): **only indices `5..8`** (`DVDFactor1-slowloop`, `-hip`, `-upo`, `-lpm`) are clamped to `<= 0x10000` (`65536`) in `setProperties` and `_verifyParamValue`! By contrast, `ApplePMGR::start` (`0xfffffe0009ec3b44`) checks `(unsigned int)(v30 - 4) < 5` (`4 <= v30 && v30 < 9`) on the DT value (`params[4..8]`) **and panics if DT exceeds `0x10000`**, yet its boot-arg re-check (`9 <= v30 || v30 <= 4`) repeats the same `<= 4` off-by-one, leaving `idx == 4` (`AppleARMPerformanceControllerDVDFactor1`) unclamped against `0x10000` at runtime in `setProperties`! (Wait: in `_resetDVD`, `0x10000 - v22` is stored at `a2 + 21024 + 4*idx` and `v19 = min(v22)`, so keeping `DVDFactor1 <= 65536` is still required by callers to avoid underflow/freq > maxFreq.)
- When `v78 != params[idx].value`, `setProperties` stores `params[idx].value = v78`, calls `ApplePMGR::_applyParam(this, idx, false)` (`0xfffffe0009ec9bc0`: `MOV W2, #0`), and updates the IORegistry property to a 32-bit `OSNumber`.

### 1.3 Assertions, Timing Checks & `RELEASE` vs `PE_i_can_has_debugger`
- **`PE_i_can_has_debugger(0)`** (`this + 357`, `0x165`) is **NOT checked** anywhere in `ApplePMGR::setProperties`, `ApplePMGR::_setFixedFreq`, or `ApplePMGR::_applyParam`. (It only gates `pmgr-debug*`, `pmgr-trace`, `light-em-up`, etc. boot-args in `ApplePMGR::start`.)
- **Unconditional `REQUIRE` / `panic` Assertions in `setProperties`** (`.cold.*` tail-calls to external kernel panic/fatal trap `0xfffffe0009028a60` with `"ApplePMGR: %s:%u REQUIRE failed: %s" @%s:%d"`, present in this RELEASE kext — Hex-Rays mis-renders these noreturn tail-calls as recursive calls to `setProperties`):
  - `.cold.7` (`0xfffffe0009f108a0`, `ApplePMGR.cpp:660` / `0x294`): `"perfDomain->roscDataCount > 0"` when `ApplePMGR%sRoscCommand` is present in the input dictionary on a domain with `roscDataCount == 0`.
  - `.cold.3` (`0xfffffe0009f10788`, `ApplePMGR.cpp:704` / `0x2c0`) & `.cold.6` (`0xfffffe0009f1085c`, `ApplePMGR.cpp:723` / `0x2d3`): `"data"` (`OSData::withBytes` allocation failure).
- **Lock-Hold / Critical-Section Timing Panics (Gated by `*((_BYTE *)this + 358) == 1`)**:
  - `*(this + 358)` (`0x166`) is initialized in `ApplePMGR::start` (`0xfffffe0009ec3b44`) from external kernel routine `0xfffffe0008775cc8()` (distinct from `PE_i_can_has_debugger` at `this + 357`).
  - When `*(this + 358) == 1`, `setProperties` measures `mach_absolute_time()` (`0xFFFFFE00088ED78C`) around `IOLockLock` and inside the `splhigh`/`IOLock` ROSC section against threshold `*(this + 6144)` (`720000` ticks = `30 ms` at 24 MHz default, or DT `"int-dis-threshold"` at `params[25]`):
    - `.cold.1` (`0xfffffe0009f106f8`, line `692` / `0x2b4`) & `.cold.4` (`0xfffffe0009f107cc`): `"\"ApplePMGR: %s:%u \" \"Lock took %lld  us\\n\" @%s:%d"`
    - `.cold.2` (`0xfffffe0009f1073c`, line `694`) & `.cold.5` (`0xfffffe0009f10810`, line `721`): `"\"ApplePMGR: %s:%u \" \"CPU Lock execution took %lld us startTime %llu endTime %llu \\n\" @%s:%d"`

---

## 2. `ApplePMGR::_setFixedFreq(unsigned int, ApplePMGR::PerfDomain *)` (`0xfffffe0009ec8b44`)

### 2.1 Behavior, Units, Selection Logic & Reset (`0`)
- **Parameters**: `a1` = `ApplePMGR *this`, `a2` = `unsigned int freqMHz`, `a3` = `ApplePMGR::PerfDomain *perfDomain`.
- **Reset (`a2 == 0`)**:
  - Writes `*(_BYTE *)(a3 + 17) = -1` (`0xff`), clearing the fixed-frequency state override on `perfDomain`, and returns `0`.
  - **Important**: Does **not** call `_handleCPUPerfRequest` directly when `a2 == 0`; normal dynamic DVFS requests (`_handleCPUPerfRequest` at `0xfffffe0009ee1e94`, which checks `*(perfDomain + 17) == 255`) resume on the next CLPC/scheduler perf request.
- **Non-Zero (`a2 != 0`)**:
  - Scans `perfDomain->perfStateFrequenciesMHz` (`uint64_t *` array at `*(_QWORD *)(a3 + 152)`, count `*(_DWORD *)(a3 + 8)`, units **MHz**).
  - Selects the **lowest P-state frequency `>= a2`** (ceiling match). If `a2` exceeds all entries in the table, selects the **highest available P-state** (`v6` MHz, index `v5`). If `perfStateCount == 0`, sets `v6 = 0, v5 = 0`.
  - Writes selected P-state index into `*(_BYTE *)(a3 + 17) = (uint8_t)v5`.
  - If `perfDomain->cpuComplex != NULL` (`*(_QWORD *)(a3 + 232)` — true for `ECPU` and `PCPU` on `T8103`), immediately calls:
    ```c
    ApplePMGR::_handleCPUPerfRequest(this, cpuComplex, (uint8_t)v5, 1, 0, 8 /* kPerfLimitingReasonNone */);
    ```
  - Returns `v6` (actual selected frequency in **MHz**).

```c
// ApplePMGR::_setFixedFreq(this, a2=freqMHz, a3=perfDomain) @ 0xfffffe0009ec8b44
if ( a2 != 0 ) {
  count = *(unsigned int *)(a3 + 8);
  if ( (_DWORD)count != 0 ) {
    v4 = 0; v5 = 0; LODWORD(v6) = 0;
    do {
      v7 = *(_QWORD *)(*(_QWORD *)(a3 + 152) + 8 * v4); // perfStateFrequenciesMHz[v4]
      // Selects smallest frequency >= a2, or max frequency if all entries < a2
      ...
      ++v4;
    } while ( count != v4 );
  } else {
    v6 = 0; LOBYTE(v5) = 0;
  }
  *(_BYTE *)(a3 + 17) = v5;                              // fixedFreqState
  cpuComplex = *(_QWORD *)(a3 + 232);
  if ( cpuComplex != 0 )
    ApplePMGR::_handleCPUPerfRequest(a1, cpuComplex, (unsigned __int8)v5, 1, 0, 8);
} else {
  v6 = 0;
  *(_BYTE *)(a3 + 17) = -1;                              // 0xff clears override
}
return v6;
```

### 2.2 Callers, Boot-Arg Initialization & Non-CPU Domain Caveat
- **All 4 Callers** (`xrefs_to 0xfffffe0009ec8b44`):
  1. `ApplePMGR::initFixedFreq` (`0xfffffe0009ede3c4` -> `0xfffffe0009ede494`): called during `ApplePMGR::start`. Reads boot-arg `ApplePMGR%sFixedFreq` (via `PE_parse_boot_argn` at `0xfffffe0008FEEA4C`, **not** gated by `PE_i_can_has_debugger`), or for CPU domains (`v5[29] != 0`, i.e., `+232`) falls back to boot-arg **`clpc-cpu-mhz`** (`0xfffffe000759f150`). If present, applies `_setFixedFreq` and publishes the IORegistry property.
  2. `ApplePMGR::setProperties` (`0xfffffe0009ec92b4` -> `0xfffffe0009ec9a5c`).
  3. `ApplePMGR::callPlatformFunction` (`0xfffffe0009ec71dc` -> `0xfffffe0009ec74fc`): on `gIOPlatformWakeActionKey`, re-reads each domain's `ApplePMGR%sFixedFreq` property from IORegistry and calls `_setFixedFreq` to restore pins across wake.
  4. `ApplePMGR::_quiescePerfStateChanges` (`0xfffffe0009ec86d0` -> `0xfffffe0009ec8b40`): `.cold` tail-call artifact after panic in `_quiescePerfStateChanges`.
- **Non-CPU Domain Behavior**: Decompilation of `ApplePMGR::_handleSOCPerfStateRequest` (`0xfffffe0009efa1f4`), `ApplePMGR::_handlePerfStateRequest` (`0xfffffe0009efc7cc`), and `ApplePMGR::_setPerfState` (`0xfffffe0009efa968`) confirms **none** of them read `perfDomain + 17` (`fixedFreqState`), whereas `ApplePMGR::_handleCPUPerfRequest` (`0xfffffe0009ee1e94`) explicitly reads `*(unsigned __int8 *)(*(_QWORD *)(a2 + 80) + 17LL)` (`!= 255`). Thus, on `T8103`, `ApplePMGRSOCFixedFreq`, `ApplePMGRDCSFixedFreq`, `ApplePMGRANEFixedFreq`, and `ApplePMGRDISPFixedFreq` update `perfDomain + 17` and the IORegistry property, but do not lock hardware DVFS states; only `ECPU` and `PCPU` enforce fixed frequency in hardware.
- **Validation / Assertions**: None inside `_setFixedFreq`; `perfStateFrequenciesMHz` clamping prevents out-of-range MHz values, and `_handleCPUPerfRequest` clamps state index to `<= 0x10000` (panicking only on internal mismatch when `newPerf != newPerfTrue && reason == 8`).

---

## 3. `ApplePMGR::_applyParam(ApplePMGR::Param, bool)` (`0xfffffe0009ec9d08`)

### 3.1 Dispatch Table & Behavior

```c
// ApplePMGR::_applyParam(ApplePMGR *result, int a2 /*Param*/, int a3 /*resetDVD*/) @ 0xfffffe0009ec9d08
switch ( a2 ) {
  case 1:  // "l2c-flush-timeout"
    return (*(result + 2712))(result, result[2197]);     // ApplePMGR::setL2CFlushTimeout @ 0xfffffe0009ee7964
  case 2:  // "dvd-period-us" / AppleARMPerformanceControllerDVDPeriodUS1
    if ( (a3 & 1) != 0 ) goto RESET_DVD;
    return result;
  case 3:  // "dvd-threshold-us" / AppleARMPerformanceControllerDVDThresholdUS1
    if ( a3 != 0 ) goto RESET_DVD;
    return result;
  case 4: case 5: case 6: case 7: case 8: // "dvd-factor" / DVDFactor1*
RESET_DVD:
    for ( v5 = 0; v5 < result[55200]; ++v5 ) {            // cpuComplexCount at this + 220800
      cpuComplex = *((_QWORD *)result + 27599) + v5 * 23872;
      ApplePMGR::_resetDVD(result, cpuComplex);          // 0xfffffe0009eeae74
      result = ApplePMGR::_cpuIdleTimerTickle(result, cpuComplex); // 0xfffffe0009eeb5e4
    }
    return result;
  case 9: case 10: case 11: case 12: // cllt-*-level
    v6 = *(*result + 2720LL); goto CALL_VTABLE;          // setCLLTEventLevel
  case 13: case 14: case 15: case 16: // cllt-*-config
    v6 = *(*result + 2728LL); goto CALL_VTABLE;          // setCLLTAgentConfig
  case 17: // cllt-floor
    result = (*(result + 2736))(result, result[2325]);   // setCLLTFloor
    break;
}
```

- **Cases `0` and `18..26`**: `default:` no-op in `_applyParam` (e.g., `0` = `"cpu-power-gate-latency-us"`, `25` = `"int-dis-threshold"`, `26` = `"acc-dpe-tel0-mode"`).
- **Important `a3` (`bool`) Finding Across All Callers (`xrefs_to 0xfffffe0009ec9d08`)**:
  - `ApplePMGR::setProperties` (`0xfffffe0009ec9bc0`) passes **`a3 = 0` (`MOV W2, #0`)**.
  - `ApplePMGR::_applyValidParamDVDFactors` (`0xfffffe0009ec6204` -> `0xfffffe0009ec6274`, called from `start` and wake) passes **`a3 = 0`**.
  - `ApplePMGR::restoreHW` (`0xfffffe0009ee33d8` -> `0xfffffe0009ee37cc`) passes **`a3 = 0`** (and explicitly skips `params[4..8]` factors since `_applyValidParamDVDFactors` handles them on wake).
  - (`0xfffffe0009ec9d04` is a `.cold` tail fall-through artifact at the end of `setProperties`, not a real call.)
  - **Consequence**: Because **every** caller in `com.apple.driver.ApplePMGR` passes `a3 = false`, writing `AppleARMPerformanceControllerDVDPeriodUS1` (`case 2`) or `AppleARMPerformanceControllerDVDThresholdUS1` (`case 3`) alone via `setProperties` updates `params[2].value` / `params[3].value` in memory and in IORegistry **without** triggering `_resetDVD`. To apply the new `DVDPeriodUS1` or `DVDThresholdUS1` to hardware immediately, the caller must **also** write one of `AppleARMPerformanceControllerDVDFactor1*` (`case 4..8`) in the same or a subsequent `setProperties` call (or wait for wake -> `_applyValidParamDVDFactors`).

### 3.2 How `ApplePMGR::_resetDVD` (`0xfffffe0009eeae74`) Uses DVD Parameters & Defaults
- **DT / Boot-Arg Initialization & Assertions in `ApplePMGR::start` (`0xfffffe0009ec3b44`)**:
  - Template at `0xfffffe0008038c58` initializes all 27 `ParamEntry.valid = 0` and `ParamEntry.value = 0`.
  - For each `ParamEntry`: if `getDTProperty(dtName, &val)` succeeds, sets `valid = 1`. On DT values, `start()` validates `4 <= idx < 9` (`<= 0x10000`), `idx == 3` (`val <= DVDPeriodUS1 >> 2`), and `idx == 2` (`val >= 4 * DVDThresholdUS1`) — if DT fails this check, `start()` branches to `.cold.1` (`0xfffffe0009f0fbe8`, `ApplePMGR.cpp:131` / `0x83`, `"result"`, panic via `0xfffffe0009028a60`).
  - Next (not gated by `PE_i_can_has_debugger`), `start()` calls `PE_parse_boot_argn(dtName, &v74, 4)` (e.g., `dvd-period-us=`, `dvd-threshold-us=`, `dvd-factor=`) and applies `_verifyParamValue`-equivalent checks (non-panicking clamp/reject on boot-args).
  - **Live `T8103` DT & IORegistry Defaults** (`pmgr@3B700000`, `pmgr1,t8103`):
    - `DVDPeriodUS1` = `8000` us (`8 ms`)
    - `DVDThresholdUS1` = `1000` us (`1 ms`)
    - `DVDFactor1`, `DVDFactor1-slowloop`, `DVDFactor1-hip`, `DVDFactor1-upo`, `DVDFactor1-lpm` = `65536` (`0x10000` = `1.0`)
- **`_resetDVD` Credit Calculation (`0xfffffe0009eeae74`)**:
  - Requires `params[2].valid == 1`, `params[3].valid == 1`, `params[4].valid == 1`, and `params[5..8].valid` all `1` (otherwise `.cold.1`..`.cold.5` panics).
  - Takes `minFactor = min(DVDFactor1, DVDFactor1-slowloop, DVDFactor1-hip, DVDFactor1-upo, DVDFactor1-lpm)`.
  - Computes `Effective Freq = minFreq + (((maxFreq - minFreq) * minFactor) >> 16)`, finds bracketing P-states `[lowFreqMHz, highFreqMHz]`, converts `1000 * DVDPeriodUS1` and `1000 * DVDThresholdUS1` ns to Mach absolute time ticks, and sets:
    - `High Perf State Max Credits = (periodTicks * (((EffectiveFreq - lowFreqMHz) << 16) / (highFreqMHz - lowFreqMHz))) >> 16`
    - `Low Perf State Max Credits = periodTicks - HighCredits`
    - `DVD Active = (HighCredits >= thresholdTicks) && (LowCredits >= thresholdTicks)`
  - When all `DVDFactor1*` are at their default `65536` (`0x10000`), `Effective Freq == maxFreq`, `LowCredits == 0 < thresholdTicks`, so DVD is inactive (`Active = false`).

---

## 4. Complete `Param` Table (`0xfffffe0008038c58`, 27 Entries)

| Index | `dtName` (`+0x00`) | `propName` (`+0x08`, `setProperties`-writable?) | `_applyParam` Action |
|---|---|---|---|
| `0` | `cpu-power-gate-latency-us` | `NULL` (No) | `default:` no-op |
| `1` | `l2c-flush-timeout` | `NULL` (No) | `setL2CFlushTimeout(val)` (`0xfffffe0009ee7964`) |
| `2` | `dvd-period-us` | `AppleARMPerformanceControllerDVDPeriodUS1` (**Yes**) | `_resetDVD` only if `a3 & 1` (never set) |
| `3` | `dvd-threshold-us` | `AppleARMPerformanceControllerDVDThresholdUS1` (**Yes**) | `_resetDVD` only if `a3 != 0` (never set) |
| `4` | `dvd-factor` | `AppleARMPerformanceControllerDVDFactor1` (**Yes**) | `_resetDVD` + `_cpuIdleTimerTickle` |
| `5` | `dvd-factor` | `AppleARMPerformanceControllerDVDFactor1-slowloop` (**Yes**) | `_resetDVD` + `_cpuIdleTimerTickle` |
| `6` | `dvd-factor` | `AppleARMPerformanceControllerDVDFactor1-hip` (**Yes**) | `_resetDVD` + `_cpuIdleTimerTickle` |
| `7` | `dvd-factor` | `AppleARMPerformanceControllerDVDFactor1-upo` (**Yes**) | `_resetDVD` + `_cpuIdleTimerTickle` |
| `8` | `dvd-factor` | `AppleARMPerformanceControllerDVDFactor1-lpm` (**Yes**) | `_resetDVD` + `_cpuIdleTimerTickle` |
| `9` | `cllt-freq-change-level` | `NULL` (No) | `setCLLTEventLevel` (vtable `+2720`) |
| `10` | `cllt-calibrate-level` | `NULL` (No) | `setCLLTEventLevel` (vtable `+2720`) |
| `11` | `cllt-cpm0-pg-level` | `NULL` (No) | `setCLLTEventLevel` (vtable `+2720`) |
| `12` | `cllt-cpm1-pg-level` | `NULL` (No) | `setCLLTEventLevel` (vtable `+2720`) |
| `13` | `cllt-disp0-config` | `NULL` (No) | `setCLLTAgentConfig` (vtable `+2728`) |
| `14` | `cllt-dispext-config` | `NULL` (No) | `setCLLTAgentConfig` (vtable `+2728`) |
| `15` | `cllt-isp-config` | `NULL` (No) | `setCLLTAgentConfig` (vtable `+2728`) |
| `16` | `cllt-usb-config` | `NULL` (No) | `setCLLTAgentConfig` (vtable `+2728`) |
| `17` | `cllt-floor` | `NULL` (No) | `setCLLTFloor` (vtable `+2736`) |
| `18..26` | `clpc`, `pmgr-dock-fifo-agent`, `pmgr-dock-fifo-channel`, `first-acc-dvfm-map-state`, `gpu-pwc-win-size`, `panic-nub-pg-wa`, `panic-debug-switch-pg-wa`, `int-dis-threshold`, `acc-dpe-tel0-mode` | `NULL` (No) | `default:` no-op (`25` configures lock-timeout threshold `*(this + 6144)` in `start()`, default `720000` ticks) |
