# SMC, IOReport & AMFI Entitlement ABI Reference (T8103 / macOS 15.7.4 24G517)

## 1. AMFI Self-Signed Entitlement Canary Result

### Canary Test Procedure & Observed Output
- **Directory**: `/Users/blessed/RE/m1-power-re/_tmp/` (all temporary files `.c`, `.plist`, and compiled Mach-O deleted immediately after execution).
- **Source**:
  ```c
  #include <stdio.h>
  int main(void){ puts("AMFI_OK"); return 0; }
  ```
- **Entitlements (`codesign --force --sign - --entitlements ...`)**:
  - `com.apple.private.clpc.reporting` = `true`
  - `com.apple.private.pmp.performance-spi` = `true`
  - `com.apple.private.ppm.superclient` = `true`
  - `com.apple.private.applesmc.user-access` = `true`
- **Observed Result**:
  - `codesign -d --entitlements :-` confirmed all 4 entitlement keys embedded in the ad-hoc signature.
  - Execution printed **`AMFI_OK`** and exited cleanly with **`EXIT_CODE=0`** (was **NOT** killed with `SIGKILL` / `Killed: 9`).
  - `ls -la /Users/blessed/RE/m1-power-re/_tmp/` verified zero canary files remain (only `kexts/`).

### Additional Entitlement Note Discovered in `AppleSMC`
While `AppleSMCClient` (`0xfffffe000a052fcc`) checks `com.apple.private.applesmc.user-access`, `AppleSMCSensorDispatcherUserClient::initWithTask` (`0xfffffe000a0618c0`) checks a **different** private entitlement:
- **`com.apple.private.smcsensor.user-access`** (`kOSBooleanTrue`) — required to open `AppleSMCSensorDispatcherUserClient`!

---

## 2. `libIOReport.tbd` Exported Symbols & C ABI Declarations

Source files inspected (no IDA):
- `/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/lib/libIOReport.tbd` (`tbd-version: 4`, `install-name: '/usr/lib/libIOReport.dylib'`)
- `/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/System/Library/Frameworks/Kernel.framework/Versions/A/Headers/IOKit/IOReportTypes.h`
- `/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_arm64e` (`libIOReport.dylib`, verified via `ipsw dyld symaddr` / `ipsw dyld disass`)

### 2.1 Complete Symbol List from `libIOReport.tbd` (59 Exported Symbols)

| Category | Symbols |
|---|---|
| **Channel Discovery & Filtering** | `_IOReportCopyAllChannels`, `_IOReportCopyChannelsForDriver`, `_IOReportCopyChannelsForDrivers`, `_IOReportCopyChannelsInCategories`, `_IOReportCopyChannelsInGroup`, `_IOReportCopyChannelsOfFormat`, `_IOReportCopyChannelsWithID`, `_IOReportCopyChannelsWithUnit`, `_IOReportCopyFilteredChannels`, `_IOReportSelectChannelsInGroup`, `_IOReportMergeChannels`, `_IOReportPrune`, `_IOReportGetChannelCount`, `_IOReportAddChannelDescription`, `_IOReportCopyCurrentProcessName`, `_IOReportCopyDriverName`, `_IOReportCreateAggregate` |
| **Subscription & Sampling** | `_IOReportCreateSubscription`, `_IOReportCreateSamples`, `_IOReportCreateSamplesDelta`, `_IOReportCreateSamplesProcessed`, `_IOReportCreateSamplesRaw`, `_IOReportCreateNewRawSamplesBuffer`, `_IOReportUpdateSamples`, `_IOReportUpdateSamplesRaw`, `_IOReportSampleCopyDescription`, `_IOReportSampleCreateDelta` |
| **Iteration** | `_IOReportIterate`, `_IOReportIterateNewSamples`, `_IOReportIterateSamplesRaw` |
| **Channel Metadata** | `_IOReportChannelCopyDescription`, `_IOReportChannelGetCategories`, `_IOReportChannelGetChannelID`, `_IOReportChannelGetChannelName`, `_IOReportChannelGetDriverID`, `_IOReportChannelGetDriverName`, `_IOReportChannelGetFormat`, `_IOReportChannelGetGroup`, `_IOReportChannelGetSubGroup`, `_IOReportChannelGetUnit`, `_IOReportChannelGetUnitLabel`, `_IOReportCreateUnitInfo`, `_IOReportWriteStringUTF8` |
| **Simple / Array Value Extraction** | `_IOReportSimpleGetIntegerValue`, `_IOReportArrayGetValueAtIndex`, `_IOReportScaleValue` |
| **State Residency (P-State / C-State)** | `_IOReportStateGetCount`, `_IOReportStateGetCurrent`, `_IOReportStateGetDutyCycle`, `_IOReportStateGetIDForIndex`, `_IOReportStateGetInTransitions`, `_IOReportStateGetIndexForID`, `_IOReportStateGetNameForIndex`, `_IOReportStateGetResidency` |
| **Histogram Extraction** | `_IOReportHistogramGetBucketBounds`, `_IOReportHistogramGetBucketCount`, `_IOReportHistogramGetBucketHits`, `_IOReportHistogramGetBucketMaxValue`, `_IOReportHistogramGetBucketMinValue`, `_IOReportHistogramGetBucketSum`, `_IOReportHistogramGetMaxValue`, `_IOReportHistogramGetMinValue` |

### 2.2 Verified C Declarations for CPU/GPU/ANE Power & P-State Residency

Every signature below is verified against `IOReportTypes.h` and `arm64e` machine code in `/usr/lib/libIOReport.dylib` (`dyld_shared_cache_arm64e`):

```c
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOReportTypes.h>
#include <stdint.h>

typedef struct IOReportSubscriptionRef *IOReportSubscriptionRef;
typedef CFDictionaryRef IOReportSampleRef;

// Iterator return codes used by IOReportIterate block
enum {
    kIOReportIterOk     = 0,
    kIOReportIterFailed = 1,
    kIOReportIterSkipped = 2
};

// 1. Channel Discovery (verified at 0x18fe747f0, 0x18fe748ac, 0x18fe74a28, 0x18fe75010, 0x18fe75b94)
// Note: IOReportCopyChannelsInGroup passes x2 to _IOReportCreateAggregate (NULL/0 creates new dict)
// and x3 as CFErrorRef *error (x4 is ignored/unused by implementation; callers commonly pass 0).
CFMutableDictionaryRef IOReportCopyChannelsInGroup(
    CFStringRef group,
    CFStringRef subgroup,
    uint64_t reserved_or_aggregate,
    CFErrorRef *error,
    uint64_t reserved2);

CFMutableDictionaryRef IOReportCopyAllChannels(uint64_t categories, CFErrorRef *error);

CFMutableDictionaryRef IOReportCopyChannelsForDriver(
    CFStringRef driverName,
    uint64_t reserved,
    CFErrorRef *error);

int IOReportMergeChannels(
    CFMutableDictionaryRef aggregate,
    CFDictionaryRef channels,
    CFTypeRef reserved);

int IOReportGetChannelCount(CFDictionaryRef channels);

// 2. Subscription & Sampling (verified at 0x18fe76490, 0x18fe76ed8, 0x18fe7a2e8)
// Note: x0 is unused/NULL; desiredChannels & subbedChannels must be non-NULL; x3 is unused (0).
IOReportSubscriptionRef IOReportCreateSubscription(
    void *reserved_null,
    CFMutableDictionaryRef desiredChannels,
    CFMutableDictionaryRef *subbedChannels,
    uint64_t channel_id,
    CFErrorRef *error);

CFDictionaryRef IOReportCreateSamples(
    IOReportSubscriptionRef subscription,
    CFMutableDictionaryRef subbedChannels,
    CFErrorRef *error);

CFDictionaryRef IOReportCreateSamplesDelta(
    CFDictionaryRef prevSamples,
    CFDictionaryRef curSamples,
    CFErrorRef *error);

// 3. Iteration & Pruning (verified at 0x18fe75168, 0x18fe75ac4)
typedef int (^IOReportIterateBlock)(IOReportSampleRef sample);
int IOReportIterate(CFDictionaryRef samples, IOReportIterateBlock block);
int IOReportPrune(CFMutableDictionaryRef samples, IOReportIterateBlock block);

// 4. Channel Metadata (verified at 0x18fe77ecc..0x18fe78bd4)
IOReportFormat IOReportChannelGetFormat(IOReportSampleRef sample);
CFStringRef    IOReportChannelGetGroup(IOReportSampleRef sample);
CFStringRef    IOReportChannelGetSubGroup(IOReportSampleRef sample);
CFStringRef    IOReportChannelGetChannelName(IOReportSampleRef sample);
IOReportUnit   IOReportChannelGetUnit(IOReportSampleRef sample);      // returns kIOReportInvalidValue (INT64_MIN) on error
CFStringRef    IOReportChannelGetUnitLabel(IOReportSampleRef sample);

// 5. Simple Energy / Power Values (verified at 0x18fe79138, 0x18fe7a99c)
// outUnit may be NULL; returns kIOReportInvalidIntValue (INT64_MIN) on error.
int64_t IOReportSimpleGetIntegerValue(IOReportSampleRef sample, IOReportUnit *outUnit);
double  IOReportScaleValue(int64_t value, IOReportUnit origUnit, IOReportUnit destUnit);

// 6. State Residency / P-State Counters (verified at 0x18fe79844..0x18fe79cd4)
int         IOReportStateGetCount(IOReportSampleRef sample); // -1 if not kIOReportFormatState
uint64_t    IOReportStateGetIDForIndex(IOReportSampleRef sample, int32_t index);
int         IOReportStateGetIndexForID(IOReportSampleRef sample, uint64_t stateID);
CFStringRef IOReportStateGetNameForIndex(IOReportSampleRef sample, int32_t index);
uint64_t    IOReportStateGetInTransitions(IOReportSampleRef sample, int32_t index);
uint64_t    IOReportStateGetResidency(IOReportSampleRef sample, int32_t index); // ticks (24MHz on Apple Silicon)
double      IOReportStateGetDutyCycle(IOReportSampleRef sample, int32_t index); // 0.0..1.0 or NaN
int         IOReportStateGetCurrent(IOReportSampleRef sample);
```

### 2.3 Disassembly Proofs for Non-Obvious Signatures
- **`_IOReportCopyChannelsInGroup` (`0x18fe747f0`)**: `x0` and `x1` are `group`/`subgroup` (`orr x9, x0, x1; cbz x9 -> "no group or subgroup!"`); `x2` is forwarded as `x0` to `_IOReportCopyFilteredChannels`; `x3` (`x19`) is forwarded as `x1` (`CFErrorRef *`) and receives `createCFErr` on failure (`str x8, [x19]` at `0x18fe74890`). `x4` is never read.
- **`_IOReportSimpleGetIntegerValue` (`0x18fe79138`)**: checks `format == 1` (`kIOReportFormatSimple`, `ldrb w8, [x0, #0x10]; cmp w8, #0x1`), loads `int64_t` value from `[x0, #0x20]`, and if `x1` (`x19`) is non-NULL, calls `_IOReportChannelGetUnit` and stores it to `[x19]`.
- **`_IOReportStateGetResidency` (`0x18fe79bb8`) / `_IOReportStateGetInTransitions` (`0x18fe79b7c`) / `_IOReportStateGetIDForIndex` (`0x18fe79898`)**: call `__getStateValues(sample, index, &stateVals)` (`IOStateReportValues`), returning `state_id` (`+0x0`), `intransitions` (`+0x8`), or `upticks` (`+0x10`), with `kIOReportInvalidValue` (`0x8000000000000000`) on failure.

---

## 3. `com.apple.driver.AppleSMC` Kernel ABI (IDA Pro 9.5)

Binary: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleSMC` (`imagebase: 0xfffffe00075dd430`, `__TEXT_EXEC: 0xfffffe000a04e850..0xfffffe000a07590c`, `__DATA_CONST: 0xfffffe000807e9c0..0xfffffe000808e9c0`).

### 3.1 `AppleSMC::newUserClient` & `AppleSMCClient` Open `type` (`0` vs `1`)

1. **Vtable & `newUserClient` dispatch**:
   - Scanning all 310 vtable slots of `AppleSMC` (`0xfffffe00080869c0`) and `AppleSMCKeysEndpoint` (`0xfffffe0008084748`) confirms **neither class overrides `IOService::newUserClient`**.
   - Instead, `AppleSMC::start` (`0xfffffe000a061da4`) explicitly sets `gIOUserClientClassKey` (`IOUserClientClass`) to `"AppleSMCClient"`:
     ```c
     // AppleSMC::start @ 0xfffffe000a061da4
     v88 = OSSymbol::withCString("AppleSMCClient");
     setProperty(this, gIOUserClientClassKey, v88);
     ```
   - On T8103 (M1), `AppleSMCKeysEndpoint` (subclass of `AppleSMC`, matching `IOProviderClass = RTBuddyEndpointService`, `IONameMatch = "SMCEndpoint1"`) inherits `AppleSMC::start` via `super::start` (`0xfffffe000a05cb94`) and publishes `"IOUserClientClass" = "AppleSMCClient"` in IORegistry (verified via `ioreg -c AppleSMCKeysEndpoint`).
   - Thus `IOServiceOpen(service, mach_task_self(), type, &conn)` invokes `IOService::newUserClient` -> `AppleSMCClient::initWithTask`.

2. **`IOServiceOpen` `type` (`0` vs `1`)**:
   - In `AppleSMCClient::initWithTask` (`0xfffffe000a052fcc`):
     ```c
     // 0xfffffe000a052fcc
     v8 = IOUserClient::clientHasPrivilege(a3, "root");
     *((_BYTE *)v7 + 232) = (v8 == 0); // fUCHasPrivilege (offset +232)
     v14 = IOUserClient::copyClientEntitlement(a2, "com.apple.private.applesmc.user-access");
     // Either OSDictionary of per-key permissions at *(v7 + 30) (+240),
     // or kOSBooleanTrue -> *((_BYTE *)v7 + 233) = 1 (fUCHasEntitlement)
     ...
     if (IOUserClient::initWithTask(v7, a2, a3, a4) & 1) {
       *((_QWORD *)v7 + 27) = 0;
       *((_QWORD *)v7 + 28) = a2;
       return 1;
     }
     ```
   - **Finding**: `a4` (`type`) is **not inspected or restricted** in `AppleSMCClient::initWithTask` (nor in `AppleSMCClient::start` `0xfffffe000a053424` or `AppleSMCClient::open` `0xfffffe000a053658`). Both `type = 0` and `type = 1` succeed identically when passed to `IOServiceOpen`.

3. **`AppleSMCClient` Selectors (`AppleSMCClient::sMethods` @ `0xfffffe0008080648`, `getTargetAndMethodForIndex` @ `0xfffffe000a052478`)**:
   - Selector range check: `if (a3 > 2) return 0;` (`0xfffffe000a052478`).
   - Table entries (each `IOExternalMethod` is 48 bytes):
     - **Sel `0`**: `AppleSMCClient::open` (`0xfffffe000a0525a0` -> `0xfffffe000a053658`), `flags = 0` (`kIOUCScalarIScalarO`), `count0 = 0`, `count1 = 0`. Calls `fAppleSMC->open(this, 0, 0)` (`AppleSMCFamily::handleOpen` @ `0xfffffe000a06ec04`, adds client to `fOpenClients` set; note `smcYPCEventCheck` does not even require calling Sel `0` first).
     - **Sel `1`**: `AppleSMCClient::close` (`0xfffffe000a0525d4` -> `0xfffffe000a0537c8`), `flags = 0` (`kIOUCScalarIScalarO`), `count0 = 0`, `count1 = 0`.
     - **Sel `2`**: `AppleSMCClient::smcYPCEventCheck` (`0xfffffe000a052608`), `flags = 3` (`kIOUCStructIStructO`), `count0 = 0xffffffff` (`kIOUCVariableStructureSize`), `count1 = 0xffffffff` (`kIOUCVariableStructureSize`).

---

### 3.2 `AppleSMCClient::smcYPCEventCheck` (`0xfffffe000a052608`) & `SMCParamStruct` 80-Byte Layout

#### Size, Access & Entitlement Checks in `smcYPCEventCheck` (`0xfffffe000a052608`) and `check_specific_entitlements` (`0xfffffe000a0520e0`)
```c
// AppleSMCClient::smcYPCEventCheck @ 0xfffffe000a052608
v11 = *(_DWORD *)a2;                        // input->key (offset 0x00)
v12 = *(unsigned __int8 *)(a2 + 42);        // input->data8 (offset 0x2A)
v13 = *((unsigned __int8 *)v9 + 233);       // fUCHasEntitlement
v15 = (v12 == 17) || (v12 >= 5 && v12 < 7); // cmds 5 (read), 6 (write), 17 (readPKey)

if ((_DWORD)a4 != 168 && (_DWORD)a4 != 80)   // accepts 80B SMCParamStruct or 168B SMCLargeParamStruct
    { *(uint8_t *)(a3 + 40) = 0x89 (-119); return kIOReturnBadArgument; }

if (v12 <= 0x11 && ((1 << v12) & 0x20060) != 0 && *(_DWORD *)(a2 + 28) >= 0x79u) // dataSize > 120
    { *(uint8_t *)(a3 + 40) = 0x89; return kIOReturnBadArgument; }

if (a4 == 80 && v15 && *(_DWORD *)(a2 + 28) >= 0x21u) // dataSize > 32 for 80B struct
    { *(uint8_t *)(a3 + 40) = 0x89; return kIOReturnBadArgument; }

if (a5 == NULL || *a5 != (unsigned int)a4)  // outputStructSize must equal inputStructSize
    { *(uint8_t *)(a3 + 40) = 0x89; return kIOReturnBadArgument; }
```
- **Entitlement & Root Enforcement**:
  - `fUCHasPrivilege` (`*((_BYTE *)this + 232)`): client running as `root`.
  - `fUCHasEntitlement` (`*((_BYTE *)this + 233)`): `com.apple.private.applesmc.user-access = true`.
  - Reads (`data8 = 5`, `9`, `7`, `8`, `12`, `17`): allowed **without root and without entitlement** (`v10` stays `kIOReturnNotPrivileged` `0xe00002c1` internally if `!v13`, then `check_specific_entitlements` returns `0` for non-restricted keys and overwrites `v10 = fAppleSMC->smcHandleYPCEvent(...)` which returns `0`!), **except** for restricted keys (`0x43485353` `'CHSS'`, `0x42444C4C` `'BDLL'` checked at `0xfffffe000a052608`, and `0x45464B49` `'EFKI'` checked in `check_specific_entitlements` @ `0xfffffe000a0520e0`).
  - Writes (`data8 = 6`): `check_specific_entitlements` (`0xfffffe000a0520e0`) requires **either** `com.apple.private.applesmc.user-access` (`a5 & 1`) **or** `root` (`*((_BYTE *)this + 232) & 1`), returning `0xe00002c1` (`kIOReturnNotPrivileged`) and `output->result = 2` otherwise.

#### Exact 80-Byte `SMCParamStruct` C Layout (Verified Field-by-Field)

| Offset | Size | Field | Type | Verified Kernel Proof (Function & Address) |
|---|---|---|---|---|
| `0x00` (0) | 4 | `key` | `uint32_t` | `*(_DWORD *)a2` in `smcYPCEventCheck` (`0xfffffe000a052608`); passed to `smcStringFromSMCKey` and written on `kSMCGetKeyFromIndex` (`case 8u` at `0xfffffe000a07035c` -> `_getKeyFromIndexGated` writes `*a3 = __builtin_bswap32(...)` at `0xfffffe000a05ec6c`). |
| `0x04` (4) | 6 | `vers` | `SMCVersion` (`6B`) | `case 0xCu` (`kSMCGetVers`) in `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`) calls `(*a1)[285](a1, a3 + 4)`; `smcGetVersWithSMC` (`0xfffffe000a06ef98`) & `smcPublishVersion` (`0xfffffe000a06f1b4`) access `+0` `major` (`u8`), `+1` `minor` (`u8`), `+2` `build` (`u8`), `+3` `reserved` (`u8`), `+4..+5` `release` (`u16`). |
| `0x0A` (10) | 2 | *(pad)* | `uint8_t[2]` | Alignment padding before `pLimitData` (`4`-byte aligned at `0x0C`). |
| `0x0C` (12) | 16 | `pLimitData` | `SMCPLimitData` (`16B`) | Occupies `0x0C..0x1B` between `vers` (`0x04..0x09`) and `keyInfo` (`0x1C`); unused in `smcHandleYPCEvent`. |
| `0x1C` (28) | 4 | `keyInfo.dataSize` | `uint32_t` | `*(_DWORD *)(a2 + 28)` in `smcYPCEventCheck` (`0xfffffe000a052608`); `a2[7]` in `smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 5u`/`6u`); `*(_DWORD *)a4 = v15[0]` in `_getKeyInfoGated` (`0xfffffe000a05ee48`, where `a4 = a3 + 28`). |
| `0x20` (32) | 4 | `keyInfo.dataType` | `uint32_t` | `*((_DWORD *)a4 + 1) = __builtin_bswap32(*(uint32_t*)&v15[1])` in `_getKeyInfoGated` (`0xfffffe000a05ee48`, `a4 + 4 = a3 + 32`). |
| `0x24` (36) | 1 | `keyInfo.dataAttributes` | `uint8_t` | `a4[8] = v15[5]` in `_getKeyInfoGated` (`0xfffffe000a05ee48`); `*(_BYTE *)(a3 + 36) &= ~0x80u; *(_BYTE *)(a3 + 36) &= ~0x40u;` in `smcYPCEventCheck` (`0xfffffe000a052608`). |
| `0x25` (37) | 3 | *(pad)* | `uint8_t[3]` | Padding at end of `SMCKeyInfoData` (`12B` total, `0x1C..0x27`). |
| `0x28` (40) | 1 | `result` | `uint8_t` | `*(_BYTE *)(a3 + 40) = ...` on every command & error path in `smcYPCEventCheck` (`0xfffffe000a052608`), `smcHandleYPCEvent` (`0xfffffe000a07035c`), and `AppleSMCKeysEndpoint::smcHandleYPCEvent` (`0xfffffe000a05fe04`). On input for `case 5u`/`6u`, `*((uint8_t *)a2 + 40)` is passed as `smcID`. |
| `0x29` (41) | 1 | `status` | `uint8_t` | 1 byte between `result` (`0x28`) and `data8` (`0x2A`). |
| `0x2A` (42) | 1 | `data8` | `uint8_t` | `*(unsigned __int8 *)(a2 + 42)` in `smcYPCEventCheck` (`0xfffffe000a052608`) & `smcHandleYPCEvent` (`0xfffffe000a07035c`). |
| `0x2B` (43) | 1 | *(pad)* | `uint8_t` | Alignment padding before `data32` (`4`-byte aligned at `0x2C`). |
| `0x2C` (44) | 4 | `data32` | `uint32_t` | Output `a3 + 44` in `case 7u` (`kSMCGetKeyCount`); input `a2[11]` (`11 * 4 = 44`) in `case 8u` (`kSMCGetKeyFromIndex`) at `0xfffffe000a07035c`. |
| `0x30` (48) | 32 | `bytes[32]` | `uint8_t[32]` | Output `a3 + 48` in `case 5u` (`kSMCReadKeyWithSMC`); input `a2 + 12` (`12 * 4 = 48`) in `case 6u` (`kSMCWriteKeyWithSMC`) at `0xfffffe000a07035c`. Total struct size = `48 + 32 = 80` bytes (`0x50`). |

*(Note: `SMCLargeParamStruct` shares the exact same 48-byte header `0x00..0x2F` followed by `uint8_t bytes[120]` at `0x30..0xA7`, total `168` bytes = `0xA8`.)*

```c
#pragma pack(push, 4) // natural 4-byte alignment; exact sizeof == 80 (0x50)
typedef struct __attribute__((packed)) {
    uint8_t  major;
    uint8_t  minor;
    uint8_t  build;
    uint8_t  reserved;
    uint16_t release;
} SMCVersion; // 6 bytes

typedef struct {
    uint16_t version;
    uint16_t length;
    uint32_t cpuPLimit;
    uint32_t gpuPLimit;
    uint32_t memPLimit;
} SMCPLimitData; // 16 bytes

typedef struct {
    uint32_t dataSize;
    uint32_t dataType;
    uint8_t  dataAttributes;
    uint8_t  _pad[3];
} SMCKeyInfoData; // 12 bytes

typedef struct {
    uint32_t       key;         // 0x00: 4CC packed big-endian integer (e.g. 'PSTR' = 0x50535452)
    SMCVersion     vers;        // 0x04: 6 bytes
    uint8_t        _pad0[2];    // 0x0A: 2 bytes
    SMCPLimitData  pLimitData;  // 0x0C: 16 bytes
    SMCKeyInfoData keyInfo;     // 0x1C: 12 bytes (dataSize @ 0x1C, dataType @ 0x20, dataAttributes @ 0x24)
    uint8_t        result;      // 0x28: SMC result code (0 = kSMCSuccess; input smcID on cmd 5/6)
    uint8_t        status;      // 0x29: SMC status
    uint8_t        data8;       // 0x2A: command selector (5, 6, 7, 8, 9, 12, 17)
    uint8_t        _pad1;       // 0x2B: 1 byte
    uint32_t       data32;      // 0x2C: key index (cmd 8 in) or key count (cmd 7 out)
    uint8_t        bytes[32];   // 0x30: key payload (read out / write in)
} SMCParamStruct;               // 0x50 = 80 bytes
#pragma pack(pop)
```

#### `data8` Command Dispatch (`AppleSMCFamily::smcHandleYPCEvent` @ `0xfffffe000a07035c` & `AppleSMCKeysEndpoint::smcHandleYPCEvent` @ `0xfffffe000a05fe04`)

| `data8` | Name (Verified Log String) | Handler & Address | Behavior |
|---|---|---|---|
| `5` | `kSMCReadKeyWithSMC` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 5u`) -> `AppleSMCKeysEndpoint::smcReadKeyWithSMC` (`0xfffffe000a05d8d0`) | Reads `keyInfo.dataSize` bytes of `key` (using `smcID = input->result`) into `output->bytes[32]`; writes SMC status to `output->result`. |
| `6` | `kSMCWriteKeyWithSMC` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 6u`) -> `AppleSMCKeysEndpoint::smcWriteKeyWithSMC` (`0xfffffe000a05e550`) | Requires root or `com.apple.private.applesmc.user-access` in `check_specific_entitlements`; writes `keyInfo.dataSize` bytes from `input->bytes[32]` to `key`. |
| `7` | `kSMCGetKeyCount` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 7u`) -> `AppleSMCFamily::smcGetKeyCount` (`0xfffffe000a07002c`) | Writes total key count (`uint32_t`) to `output->data32` (`a3 + 44`). |
| `8` | `kSMCGetKeyFromIndex` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 8u`) -> `AppleSMCKeysEndpoint::smcGetKeyFromIndex` (`0xfffffe000a05ebe8`) | Reads `index = input->data32` (`a2[11]`), writes 4CC key to `output->key` (`a3 + 0`). |
| `9` | `kSMCGetKeyInfo` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 9u`) -> `AppleSMCKeysEndpoint::smcGetKeyInfo` (`0xfffffe000a05edb8`) | Reads `input->key`, writes `output->keyInfo` (`a3 + 28`: `dataSize`, `dataType`, `dataAttributes`). Note: for keys `'CHSS'`/`'BDLL'`/`'EFKI'` without specific entitlement, `smcYPCEventCheck` clears bits `0x80`/`0x40` of `output->keyInfo.dataAttributes` (`a3 + 36`). |
| `12` (`0xC`) | `kSMCGetVers` | `AppleSMCFamily::smcHandleYPCEvent` (`0xfffffe000a07035c`, `case 0xCu`) -> `AppleSMCFamily::smcGetVers` (`0xfffffe000a06ef5c`) | Writes 6-byte `REV ` key into `output->vers` (`a3 + 4`). |
| `16` (`0x10`) | *(unhandled / rejected)* | Falls to `default:` in `0xfffffe000a07035c` -> `smcHandleYPCEventStatic` (`0xfffffe000a07092c`) -> `AppleSMC::smcHandleYPCEventAction` (`0xfffffe000a065f48`) | **Not supported on T8103 `AppleSMCKeysEndpoint`**: `AppleSMC::smcHandleYPCEventAction` (`0xfffffe000a065f48`) unconditionally logs `"ERROR: invalid argument: 0x%02x\n"` and returns `0xe00002c2` (`kIOReturnBadArgument`). |
| `17` (`0x11`) | `smcReadPKeyWithSMC` | `AppleSMCKeysEndpoint::smcHandleYPCEvent` (`0xfffffe000a05fe04`) | Parameterized read (`smcReadPKeyWithSMC`, `0xfffffe000a05e16c`): sends `keyInfo.dataSize` input payload from `input->bytes[32]` (`a2 + 12`) and reads `keyInfo.dataSize` bytes back into `output->bytes[32]` (`a3 + 48`). |

---

### 3.3 `AppleSMCSensorDispatcherUserClient` (`0xfffffe000a0615d8..0a0616d4`)

#### Service Matching, Open `type`, and Entitlement
- **Service Class & Matching** (`AppleSMC.kext/Contents/Info.plist`, `ioreg -c AppleSMCSensorDispatcher`, and `AppleSMCSensorDispatcher::start` @ `0xfffffe000a073c58`):
  - `IOClass`: `"AppleSMCSensorDispatcher"`
  - `IOProviderClass`: `"AppleARMIODevice"`
  - `IONameMatch`: `"smc-tempsensor"`
  - `IOUserClientClass`: `"AppleSMCSensorDispatcherUserClient"` (published via `gIOUserClientClassKey` at end of `AppleSMCSensorDispatcher::start` `0xfffffe000a073c58`).
- **Open `type` & Entitlement** (`AppleSMCSensorDispatcherUserClient::initWithTask` @ `0xfffffe000a0618c0`):
  - Checks `IOUserClient::copyClientEntitlement(task, "com.apple.private.smcsensor.user-access") == *kOSBooleanTrue`.
  - `type` (`a4`) is forwarded directly to `IOUserClient::initWithTask` without restriction (any `type`, e.g. `0`, is accepted).

#### Dispatch Table (`AppleSMCSensorDispatcherUserClient::_methods` @ `0xfffffe0008086908`, `externalMethod` @ `0xfffffe000a0619ac`)

Each entry is a 24-byte `IOExternalMethodDispatch`: `{ fn, scalarIn, structIn, scalarOut, structOut }`:

| Sel | Function & Address | `scalarIn` | `structIn` | `scalarOut` | `structOut` | Layout / Semantics |
|---|---|---|---|---|---|---|
| `0` | `sGetSMCSensorCount` (`0xfffffe000a0615d8`) -> `getTemperatureSensorCount` (`0xfffffe000a0576a0`) | `0` | `0` | `1` | `0` | `scalarOut[0]` (`a3[9]`) = `uint64_t count` (`*((uint32_t *)provider + 158)`). `AppleSMCSensorDispatcher::start` (`0xfffffe000a073c58`) enforces `v34 <= 0x3F` bytes -> max `15` sensors (`60` bytes / 4). |
| `1` | `sGetSMCSensor4CC` (`0xfffffe000a06161c`) -> `getTemperature4CC` (`0xfffffe000a057600`) -> `getTemperature4CCGated` (`0xfffffe000a05765c`) | `0` | `0` | `0` | `60` | `structOut` = `uint32_t keys[15]` (`60` bytes copied from `provider + 176`; bswapped 4CCs from DT `"sensor"` property). |
| `2` | `sGetSMCSensorData` (`0xfffffe000a061678`) -> `getTemperatureData` (`0xfffffe000a0574d4`) -> `getTemperatureDataGated` (`0xfffffe000a057530`) | `0` | `0` | `0` | `60` | `structOut` = `uint32_t values[15]` (`60` bytes copied from `provider + 236`; raw 32-bit values read by `readTemperatureKeysFromSMC` @ `0xfffffe000a056bc0`, error sentinel `-12700`). |
| `3` | `sSetSMCSensorData` (`0xfffffe000a0616d4`) -> `setSMCKeyData` (`0xfffffe000a057574`) -> `writeIOUserClientKeysToSMC` (`0xfffffe000a0572e8`) | `0` | `88` | `0` | `0` | `structIn` = 88-byte `smcKeyWrites` (`uint8_t count` <= 5 at `+0`, followed by `16`-byte entries starting at `+8` with 4CC key at `v6-8`). |
| `4` | `sGetMagnetKey` (`0xfffffe000a06172c`) | `0` | `0` | `1` | `0` | `scalarOut[0]` = magnet state (`uint64_t`). |
| `5` | `sGetPowerPauseKey` (`0xfffffe000a061794`) | `0` | `0` | `1` | `0` | `scalarOut[0]` = power-pause state (`uint64_t`). |
| `6` | `sGetNfcStateKey` (`0xfffffe000a0617fc`) | `0` | `0` | `1` | `0` | `scalarOut[0]` = NFC state (`uint64_t`). |

```c
// Exact C struct layouts for AppleSMCSensorDispatcherUserClient Sel 0..2
// Service match: IOServiceMatching("AppleSMCSensorDispatcher") or IONameMatch("smc-tempsensor")
// Required entitlement: com.apple.private.smcsensor.user-access = true

#define APPLE_SMC_MAX_SENSORS 15

typedef struct {
    uint32_t keys[APPLE_SMC_MAX_SENSORS];   // Sel 1 structOut (60 bytes)
} sensorTemperature4CC;

typedef struct {
    int32_t  temps[APPLE_SMC_MAX_SENSORS];  // Sel 2 structOut (60 bytes); -12700 on SMC read error
} sensorTemperatureData;
```
