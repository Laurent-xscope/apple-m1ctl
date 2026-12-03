# `com.apple.driver.ApplePassthroughPPM` Userspace IOKit ABI

Target binary: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.ApplePassthroughPPM`
- Architecture: `arm64e` (mach-o kext slice)
- Image base / `__mh_kext_bundle_header`: `0xfffffe00075abde0` (`__text`: `0xfffffe0009f2c240..0xfffffe0009f77344`)
- SHA-256: `bb7c4e4327b767118668661927404907b45de970cd13e3c739517b0daa35bf9b`
- Class hierarchy: `ApplePassthroughPPM` -> `ApplePPMCPMS` -> `ApplePPM` -> `IOService`

---

## 1. Service Matching, `newUserClient`, `IOServiceOpen` Type, and Entitlements

### Service Matching Name
- **`ApplePassthroughPPM`** (`ApplePassthroughPPM::start` at `0xfffffe0009f49b08` calls `ApplePPM::start` at `0xfffffe0009f36bf4`, which sets `ppm::_ppm0` at `0xfffffe000c36f3a0` and calls `IOService::registerService(0)` via vtable slot `+0x5e0` / index 188).
- `IOServiceMatching("ApplePassthroughPPM")` (or `IOServiceMatching("ApplePPM")`, as `ApplePassthroughPPM` inherits from `ApplePPM` and `ApplePPMUserClient::start` casts the provider with `ApplePPM::metaClass`).

```c
// ApplePassthroughPPM::start (0xfffffe0009f49b08)
__int64 __fastcall ApplePassthroughPPM::start(ApplePassthroughPPM *this, IOService *a2)
{
  v4 = ApplePPM::start(this, a2); // via ApplePPMCPMS/ApplePPM::start
  if ( ((unsigned __int8)v4 & 1) != 0 )
    return 1;
  ...
}

// ApplePPM::start (0xfffffe0009f36bf4)
__int64 __fastcall ApplePPM::start(ApplePPMSystemCapabilityMonitor **this, IOService *a2)
{
  ppm::_ppm0 = (__int64)this;
  v4 = super::start(this, a2); // IOService::start
  ...
  v6 = this->initLocal(a2);
  ...
  ApplePPMSystemCapabilityMonitor::startSystemCapabilityMonitor(*(this + 21));
  v8 = *(this + 20);
  if ( v8 != nullptr )
    ApplePPMDroopController::startController(v8);
  (*((void (__fastcall **)(ApplePPMSystemCapabilityMonitor **, _QWORD))*this + 188))(this, 0); // registerService(0)
  return 1;
}
```

### `ApplePPM::newUserClient` & `IOServiceOpen` `type` Values Accepted
- **No `newUserClient` override exists** in `ApplePPM` (`__ZTV8ApplePPM` at `0xfffffe000804ae08`), `ApplePPMCPMS` (`__ZTV12ApplePPMCPMS` at `0xfffffe000804bd80`), or `ApplePassthroughPPM` (`__ZTV19ApplePassthroughPPM` at `0xfffffe000804d898`). All `IOService::newUserClient` vtable slots remain inherited from XNU `IOService` (`0xfffffe000c370130` / `0xfffffe000c370138` in `UNDEF`), which instantiates the class specified by the `IOUserClientClass` personality property (`"ApplePPMUserClient"`) and calls `ApplePPMUserClient::initWithTask` followed by `ApplePPMUserClient::start`.
- **`IOServiceOpen` `type` value**: **Any `uint32_t` value is accepted** (typically `0`). `ApplePPMUserClient::initWithTask` (`0xfffffe0009f4bae0`) forwards `type` (`a4` / `W3`) unchanged to `IOUserClient::initWithTask` (vtable `+0x920`), and neither `initWithTask` nor `ApplePPMUserClient::start` inspects or branches on `type`.

```c
// ApplePPMUserClient::initWithTask (0xfffffe0009f4bae0)
bool __fastcall ApplePPMUserClient::initWithTask(
        ApplePPMUserClient *this, task *a2, void *a3, __int64 a4, OSDictionary *a5)
{
  if ( (IOUserClient::initWithTask(this, a2, a3, a4, a5) & 1) != 0 )
  {
    if ( a2 != nullptr )
    {
      *((_QWORD *)this + 27) = a2;                          // +0xd8: fTask
      *((_QWORD *)this + 28) = 0;                           // +0xe0: fProvider (ApplePPM *)
      v7 = OSSet::withCapacity(*((unsigned __int8 *)this + 232)); // +0xe8 = 4 (set in ctor 0xfffffe0009f4a728)
      *((_QWORD *)this + 30) = v7;                          // +0xf0: associated client IDs set
      if ( v7 != 0 )
        return true;
      ...
    }
    return false;
  }
  return false;
}
```

### `ApplePPMUserClient::start` (`0xfffffe0009f4bbc4`) & Entitlement Gates
In the constructor (`0xfffffe0009f4a728` / `0xfffffe0009f4a998`), `ApplePPMUserClient` initializes:
- `*(uint8_t *)(this + 0xe8) = 4;`
- `*(const char **)(this + 0x100) = "com.apple.private.ppm.superclient";`
- `*(const char **)(this + 0x108) = "com.apple.private.ppm.client";`

`ApplePPMUserClient::start` (`0xfffffe0009f4bbc4`) checks:
1. `safeMetaCast(provider, ApplePPM::metaClass)` -> stored at `this + 0xe0` (`*((_QWORD *)this + 28)`). Fails with `"%s::%s:Cast to ApplePPM failed\n"` (`0xfffffe0009f714dc`) if NULL.
2. `IOUserClient::start(this, provider)` (vtable `+0x600`). Fails with `"%s::%s:Super::start failed\n"` (`0xfffffe0009f71434`) if `false`.
3. `IOUserClient::copyClientEntitlement(fTask, "com.apple.private.ppm.superclient")` (`0xfffffe0008f723f0`):
   - If non-NULL (note: value is not compared to `kOSBooleanTrue`; any non-null entitlement object suffices), sets `*((_BYTE *)this + 248) = 1` (`+0xf8`, `fIsSuperClient = true`), releases the object, and returns `true`.
4. Otherwise sets `*((_BYTE *)this + 248) = 0` and checks `copyClientEntitlement(fTask, "com.apple.private.ppm.client")`:
   - Requires non-NULL **and** `v12 == *kOSBooleanTrue` (`0xfffffe000c3707c0`). Otherwise logs `"%s::%s:Pid %d task %p registered without entitlement\n"` (`0xfffffe0009f71484`), releases `v12`, and returns `false`.

```c
// ApplePPMUserClient::start (0xfffffe0009f4bbc4)
bool __fastcall ApplePPMUserClient::start(ApplePPMUserClient *this, IOService *a2)
{
  v4 = OSMetaClassBase::safeMetaCast(a2, ApplePPM::metaClass);
  *((_QWORD *)this + 28) = v4;
  if ( v4 == 0 ) return false;

  v6 = IOUserClient::start(this, a2);
  if ( ((unsigned __int8)v6 & 1) == 0 ) return false;

  v8 = IOUserClient::copyClientEntitlement(*((task **)this + 27), *((const char **)this + 32)); // "com.apple.private.ppm.superclient"
  if ( v8 != 0 )
  {
    *((_BYTE *)this + 248) = 1; // +0xf8: superclient flag
    (*(void (__fastcall **)(__int64))(*(_QWORD *)v8 + 40LL))(v8); // release()
    return true;
  }
  *((_BYTE *)this + 248) = 0;
  PidForTask = getPidForTask(*((task **)this + 27));
  v12 = (OSBoolean *)IOUserClient::copyClientEntitlement(*((task **)this + 27), *((const char **)this + 33)); // "com.apple.private.ppm.client"
  if ( v12 == nullptr ) return false;
  v9 = *kOSBooleanTrue == v12;
  v12->release();
  return v9;
}
```

---

## 2. `externalMethod` Dispatch Table (`sMethods` `0xfffffe000804f298`) & Requested Selectors

`ApplePPMUserClient::externalMethod` (`0xfffffe0009f4ba04`) accepts selectors `0..40` (`0x28`, `41` total entries of `24` bytes each):
- `selector > 0x28` -> returns `kIOReturnUnsupported` (`0xE00002C7` / `3758097095`).
- `arguments == NULL` -> logs `"%s::%s:NULL arguments\n"` and returns `kIOReturnError` (`0xE00002BC` / `3758097084`).
- Otherwise indexes `&ApplePPMUserClient::sMethods[selector]` (`0xfffffe000804f298 + selector * 0x18`) and calls `IOUserClient::externalMethod` (vtable `+0x890`).

```c
// ApplePPMUserClient::externalMethod (0xfffffe0009f4ba04)
__int64 __fastcall ApplePPMUserClient::externalMethod(
        ApplePPMUserClient *this, unsigned int a2, IOExternalMethodArguments *a3,
        IOExternalMethodDispatch *a4, OSObject *a5, void *a6)
{
  if ( a2 > 0x28 )
    return 3758097095LL; // 0xE00002C7 kIOReturnUnsupported
  if ( a3 != nullptr )
    return IOUserClient::externalMethod(this, a2, a3, &sMethods[a2], a5 ? a5 : this, nullptr);
  return 3758097084LL;   // 0xE00002BC kIOReturnError
}
```

### `sMethods` Entries for Requested Selectors

| Selector | Entry VA | Handler (`function`) | Handler VA | `scalarIn` | `structIn` | `scalarOut` | `structOut` | Entitlement Required |
|---:|---|---|---|---|---|---|---|---:|
| `20` | `0xfffffe000804f478` | `ApplePPMUserClient::sSetEnableAutoControl` | `0xfffffe0009f4ae88` | `1` | `0` | `0` | `0` | `superclient` |
| `28` | `0xfffffe000804f538` | `ApplePPMUserClient::sSetPowerBudget` | `0xfffffe0009f4b1f0` | `0` | `17` | `0` | `0` | `superclient` |
| `29` | `0xfffffe000804f550` | `ApplePPMUserClient::sGetClientState` | `0xfffffe0009f4b2a4` | `1` | `0` | `0` | `1552` | `client` (or `superclient`) |
| `30` | `0xfffffe000804f568` | `ApplePPMUserClient::sGetCPMSControlState` | `0xfffffe0009f4b360` | `0` | `0` | `0` | `7104` | **`superclient`** |
| `34` | `0xfffffe000804f5c8` | `ApplePPMUserClient::sGetCPMSBatteryPmaxState` | `0xfffffe0009f4b624` | `0` | `0` | `0` | `264` | **`superclient`** |
| `35` | `0xfffffe000804f5e0` | `ApplePPMUserClient::sSetDetailedThermalBudgets` | `0xfffffe0009f4b6d8` | `0` | `488` | `0` | `0` | `superclient` |
| `39` | `0xfffffe000804f640` | `ApplePPMUserClient::sGetDefaultPowerProfile` | `0xfffffe0009f4b848` | `1` | `0` | `0` | `36` | `client` (or `superclient`) |

> Note: `UserClientArgHelper::UserClientArgHelper` (`0xfffffe0009f4c710`) transparently supports both inline `structureInput`/`structureOutput` (`<= 4096` bytes) and `IOMemoryDescriptor` (`> 4096` bytes, e.g. selector `30` at `7104` bytes), returning `kIOReturnNoMemory` (`0xE00002BD` / `3758097085`) if mapping fails.

---

### Read-Only Selectors (`29`, `30`, `34`, `39`)

#### Selector `29`: `sGetClientState` (`0xfffffe0009f4b2a4` -> `0xfffffe0009f4cfc4` -> `0xfffffe0009f310fc`)
- **Dispatch**: `scalarIn = 1`, `structIn = 0`, `scalarOut = 0`, `structOut = 1552` (`0x610`).
- **Input**: `scalarInput[0]` cast to `uint8_t` (`clientId`), validated as `clientId <= 0x13` (`0..19`) in both `ApplePPMUserClient::getClientState` (`0xfffffe0009f4cfc4`, else `0xE00002C2` `kIOReturnBadArgument`) and `ApplePPMCPMS::getClientState` (`0xfffffe0009f43268`, also checks `(cpmsSupportedMask >> clientId) & 1`, else `0xE00002C7` `kIOReturnUnsupported`).
- **Output (`CPMSPPMClientState`, `1552` bytes)** from `ApplePPMPolicyCPMS::getClientState` (`0xfffffe0009f310fc`):

```c
// Verified against ApplePPMPolicyCPMS::getClientState (0xfffffe0009f310fc)
typedef struct __attribute__((packed)) {
    uint8_t timescale; // 0, 1, or 2
    uint32_t budget;   // mW (0xFFFFFFFF = unset/none)
} CPMSPPMPowerBudgetEntry; // 5 bytes

typedef struct __attribute__((packed)) {
    uint8_t clientId;
    uint8_t numTimescales; // 0..3
    CPMSPPMPowerBudgetEntry entries[3];
} CPMSPPMPowerBudget; // 17 bytes

typedef struct {
    uint8_t clientId;
    uint8_t _pad[3];
    uint32_t budget;
    uint64_t details; // 8-byte key/tag (e.g. 'smcpower', 'TSRR')
} DetailedThermalBudget; // 16 bytes

typedef struct {
    DetailedThermalBudget budgets[8];
    uint32_t count;
    uint32_t _pad;
} DetailedThermalBudgetsForClient; // 136 bytes

typedef struct __attribute__((packed)) {
    uint8_t  rawCurveData[64]; // +0x00..+0x3f
    uint8_t  clientId;         // +0x40
    uint64_t paramA;           // +0x41
    uint32_t activeFlag;       // +0x49
} ApplePPMCPMSDecisionTreeCurve; // 77 bytes

typedef struct {
    uint64_t timestampNs;                      // +0x000 (0)
    uint8_t  clientDescriptionTail[208];       // +0x008 (8..215): ClientEntity+952..1159
    CPMSPPMPowerBudget requestedBudget;        // +0x0d8 (216..232, 17B)
    CPMSPPMPowerBudget grantedBudget;          // +0x0e9 (233..249, 17B)
    uint8_t  _pad0[2];                         // +0x0fa (250..251)
    uint8_t  budgetAckMeta[24];                // +0x0fc (252..275): ClientEntity+924..947
    uint32_t minUpdateIntervalMs;              // +0x114 (276..279): ClientEntity+1164
    uint8_t  isRegistered;                     // +0x118 (280): ClientEntity+0
    uint8_t  flag1160;                         // +0x119 (281): ClientEntity+1160
    uint8_t  _pad1[2];                         // +0x11a (282..283)
    uint32_t minPowerByTimescale[3];           // +0x11c (284..295): ClientEntity+520..531
    uint32_t maxPowerByTimescale[3];           // +0x128 (296..307): ClientEntity+532..543
    uint32_t thermalScalarBudget;              // +0x134 (308..311): shimDetailedThermalBudgetsToScalar
    DetailedThermalBudgetsForClient thermal0;  // +0x138 (312..447, 136B): ClientEntity+616
    DetailedThermalBudgetsForClient thermal1;  // +0x1c0 (448..583, 136B): ClientEntity+752
    uint8_t  effectiveMaxTimescale;            // +0x248 (584): (flags&1) ? 3 : ClientEntity+1172
    uint8_t  _pad2[3];                         // +0x249 (585..587)
    uint32_t stat544[3];                       // +0x24c (588..599): ClientEntity+544
    uint32_t stat580[3];                       // +0x258 (600..611): ClientEntity+580
    ApplePPMCPMSDecisionTreeCurve curves[8];   // +0x264 (612..1227, 8*77 = 616B)
    uint8_t  laneFlagsA[8];                    // +0x4cc (1228..1235)
    uint8_t  laneFlagsB[8];                    // +0x4d4 (1236..1243)
    uint32_t activeCurveMask;                  // +0x4dc (1244..1247)
    uint8_t  flag8;                            // +0x4e0 (1248)
    uint8_t  flag265;                          // +0x4e1 (1249)
    uint8_t  flag28;                           // +0x4e2 (1250)
    uint8_t  _pad3;                            // +0x4e3 (1251)
    uint32_t field24;                          // +0x4e4 (1252..1255)
    uint32_t field280;                         // +0x4e8 (1256..1259)
    uint32_t _pad4;                            // +0x4ec (1260..1263)
    uint8_t  vec200[16];                       // +0x4f0 (1264..1279)
    uint8_t  vec232[16];                       // +0x500 (1280..1295)
    uint32_t flagsA;                           // +0x510 (1296..1299): ORed 10-bit flags
    int32_t  powerMilliA[6];                   // +0x514 (1300..1323): float*1000.0f
    uint32_t _pad5;                            // +0x52c (1324..1327)
    uint8_t  vec456_488[32];                   // +0x530 (1328..1359)
    uint32_t flagsB;                           // +0x550 (1360..1363): ORed 10-bit flags
    int32_t  powerMilliB[6];                   // +0x554 (1364..1387): float*1000.0f
    uint8_t  block32[68];                      // +0x56c (1388..1455): ClientEntity+32..99
    uint8_t  block100[68];                     // +0x5b0 (1456..1523): ClientEntity+100..167
    uint32_t stat592[3];                       // +0x5f4 (1524..1535): ClientEntity+592
    uint32_t stat604[3];                       // +0x5fc (1536..1547): ClientEntity+604
    uint32_t _pad6;                            // +0x60c (1548..1551) -> total 1552B
} CPMSPPMClientState; // sizeof == 1552 (0x610)
```

---

#### Selector `30`: `sGetCPMSControlState` (`0xfffffe0009f4b360` -> `0xfffffe0009f4d078` -> `0xfffffe0009f436e8`)
- **Dispatch**: `scalarIn = 0`, `structIn = 0`, `scalarOut = 0`, `structOut = 7104` (`0x1bc0` = `8 * 888`).
- **Entitlement**: **Requires `com.apple.private.ppm.superclient`** (`*((_BYTE *)this + 248) == 1` checked at `0xfffffe0009f4d078`, else returns `0xE00002C1` `kIOReturnNotPrivileged`).
- **Note**: `sGetCPMSControlState` passes a local stack `uint32_t v9 = 0` (`stateSnapshotCount`) to `getCPMSControlState` (`0xfffffe0009f436e8`) and discards it without copying to scalar output; userspace determines valid entries by checking `snapshot[i].timestampNs != 0`.
- **Output**: `CPMSPPMControlState snapshots[8]` (`8 * 888 = 7104` bytes): 2 groups of up to 4 snapshots (4 ring-buffer snapshots + 4 min/max extreme snapshots).

```c
// Verified against ApplePPMCPMS::takeControlStateSnapshot (0xfffffe0009f42294)
// and ApplePPMCPMS::getCPMSControlState (0xfffffe0009f436e8)
typedef struct {
    uint64_t timestampNs;                     // +0x000 (0): 0 => unused slot
    float    inputPowers[7];                  // +0x008 (8..35): v61 unpacked 7 floats
    uint32_t policyField392;                  // +0x024 (36..39)
    uint64_t field27064;                      // +0x028 (40..47): *(this+27064) (float + u32)
    float    policyFloat528;                  // +0x030 (48..51)
    float    policyFloat544;                  // +0x034 (52..55)
    struct {
        CPMSPPMPowerBudget requested;         // +0x00 (17B)
        CPMSPPMPowerBudget granted;           // +0x11 (17B)
    } clientBudgets[20];                      // +0x038 (56..735): 20 * 34 = 680B
    int32_t  measuredSystemLoadMilli[2];      // +0x2e0 (736..743): *(this+168) vtable+552/+560 * 1000
    uint32_t pmuPowerData[6];                 // +0x2e8 (744..767): batteryPowerConsumptionPMUToUse fields
    uint8_t  snapshotVersion;                 // +0x300 (768): always 2
    uint8_t  _pad0[3];                        // +0x301 (769..771)
    uint32_t sysCap[3];                       // +0x304 (772..783): effective sysCap[0..2]
    uint32_t operationMode;                   // +0x310 (784..787): *(this+16160)
    uint32_t _pad1;                           // +0x314 (788..791)
    uint32_t overrideFlags;                   // +0x318 (792..795): ApplePPMCPMS::getOverrideFlags()
    uint8_t  policyFlag472;                   // +0x31c (796)
    uint8_t  _pad2[3];                        // +0x31d (797..799)
    float    fullOpModePowerFraction;         // +0x320 (800..803): *(this+16172)
    uint64_t policyField328;                  // +0x324 (804..811)
    uint64_t policyField336;                  // +0x32c (812..819)
    uint8_t  vec9616[16];                     // +0x334 (820..835)
    float    laneEfforts[8];                  // +0x344 (836..867): policy vtable+328(0..7)
    uint32_t extraField;                      // +0x364 (868..871): *(this+26944/26948)
    uint64_t field26980;                      // +0x368 (872..879)
    uint8_t  field26992;                      // +0x370 (880)
    uint8_t  _pad3[7];                        // +0x371 (881..887) -> total 888B
} CPMSPPMControlState; // sizeof == 888 (0x378), 8 * 888 = 7104 bytes
```

---

#### Selector `34`: `sGetCPMSBatteryPmaxState` (`0xfffffe0009f4b624` -> `0xfffffe0009f4d150` -> `0xfffffe0009f43818` -> `0xfffffe0009f52184`)
- **Dispatch**: `scalarIn = 0`, `structIn = 0`, `scalarOut = 0`, `structOut = 264` (`0x108`).
- **Entitlement**: **Requires `com.apple.private.ppm.superclient`** (`*((_BYTE *)this + 248) == 1` checked at `0xfffffe0009f4d150`, else returns `0xE00002C1` `kIOReturnNotPrivileged`).
- **Output (`CPMSPPMBatteryPmaxData`, `264` bytes)** from `ApplePPMCPMSSystemCapabilityMonitor::getCPMSBatteryPmaxState` (`0xfffffe0009f52184`):

```c
// Verified against ApplePPMCPMSSystemCapabilityMonitor::getCPMSBatteryPmaxState (0xfffffe0009f52184)
typedef struct {
    uint64_t timestampNs;        // +0x000 (0)
    uint32_t battModelIdOrFlags; // +0x008 (8): **(uint32_t**)(battModel+42096)
    uint8_t  stateByte1113;      // +0x00c (12)
    uint8_t  stateByte1114;      // +0x00d (13)
    uint8_t  _pad0[2];           // +0x00e (14..15)
    float    powersMilliA[4];    // +0x010 (16..31): * 1000.0f
    float    powersMilliB[4];    // +0x020 (32..47): * 1000.0f
    float    powersMilliC[4];    // +0x030 (48..63): * 1000.0f
    float    powersMilliD[4];    // +0x040 (64..79): * 1000.0f
    float    powersMilliE[2];    // +0x050 (80..87): * 1000.0f
    uint32_t field41412;         // +0x058 (88..91)
    float    battMilliF[4];      // +0x05c (92..107): * 1000.0f
    float    battMilliG[2];      // +0x06c (108..115): * 1000.0f
    float    percentField;       // +0x074 (116..119): * 100.0f
    uint64_t field41432;         // +0x078 (120..127)
    uint8_t  flag41448;          // +0x080 (128)
    uint8_t  flag41456;          // +0x081 (129)
    uint8_t  flag41440;          // +0x082 (130)
    uint8_t  _pad1;              // +0x083 (131)
    uint32_t field41452;         // +0x084 (132..135)
    uint32_t rev41472[2];        // +0x088 (136..143)
    uint64_t field42244;         // +0x090 (144..151)
    uint8_t  vtable16Result;     // +0x098 (152)
    uint32_t field42252;         // +0x099 (153..156) (packed/unaligned)
    uint8_t  flag42256;          // +0x09d (157)
    uint8_t  _pad2[2];           // +0x09e (158..159)
    float    pmaxMilliA[4];      // +0x0a0 (160..175): * 1000.0f
    float    pmaxMilliB;         // +0x0b0 (176..179): * 1000.0f
    float    rawFloats[4];       // +0x0b4 (180..195)
    uint32_t field42196;         // +0x0c4 (196..199)
    float    pmaxMilliC[10];     // +0x0c8 (200..235): * 1000.0f (scattered offsets)
    float    negMonitorInts[3];  // +0x0ec (236..247): (float)-*(int*)(monitor+528..536)
    float    scaledPair[2];      // +0x0f8 (248..255): [0]*1000.0f, [1]*100.0f
    uint8_t  flag42257;          // +0x100 (256)
    uint8_t  _pad3[7];           // +0x101 (257..263) -> total 264B
} CPMSPPMBatteryPmaxData; // sizeof == 264 (0x108)
```

---

#### Selector `39`: `sGetDefaultPowerProfile` (`0xfffffe0009f4b848` -> `0xfffffe0009f4d730` -> `0xfffffe0009f43e50` -> `0xfffffe0009f320e0` -> `0xfffffe0009f55b10`)
- **Dispatch**: `scalarIn = 1`, `structIn = 0`, `scalarOut = 0`, `structOut = 36` (`0x24`).
- **Input**: `scalarInput[0]` cast to `uint8_t` (`clientId`).
  - `ApplePPMUserClient::getDefaultPowerProfile` (`0xfffffe0009f4d730`) checks `provider->isClientRegistered(clientId)` (`0xfffffe0009f3be2c`), returning `0xE0000001` (`3758096385`) if unregistered.
  - `ApplePPMCPMS::getDefaultPowerProfile` (`0xfffffe0009f43e50`) checks `clientId <= 0x13 && ((cpmsSupportedMask >> clientId) & 1)` (else `0xE00002C7` `kIOReturnUnsupported`).
  - `ApplePPMPolicyCPMS::getDefaultPowerProfile` (`0xfffffe0009f320e0`) checks `clientId < 0x14` (else `0xE00002C2`).
- **Output (`CPMSPPMPowerProfile`, `36` bytes)**:

```c
// Verified against ApplePPMPolicyCPMS::getDefaultPowerProfile (0xfffffe0009f320e0)
// and ApplePPMPredictiveClient::getDefaultPowerProfile (0xfffffe0009f55b10)
typedef struct {
    uint8_t  clientId;        // +0x00 (0): set to clientId; bytes 1..3 padding
    uint8_t  _pad[3];         // +0x01..0x03
    uint32_t powerLevels[4];  // +0x04..0x13 (4..19): PredictiveClient+208..223
    uint32_t budgetLevels[4]; // +0x14..0x23 (20..35): PredictiveClient+240..255
} CPMSPPMPowerProfile; // sizeof == 36 (0x24)
```

---

### Superclient Write Selectors (`20`, `28`, `35`)

#### Selector `20`: `sSetEnableAutoControl` (`0xfffffe0009f4ae88` -> `0xfffffe0009f4c664` -> `0xfffffe0009f36708`)
- **Dispatch**: `scalarIn = 1`, `structIn = 0`, `scalarOut = 0`, `structOut = 0`.
- **Entitlement**: `com.apple.private.ppm.superclient` (`*((_BYTE *)this + 248) == 1`, else `0xE00002C1` `kIOReturnNotPrivileged`).
- **Input**: `scalarInput[0]` (`uint64_t`); converted via `*a3[4] != 0` (`bool enable`).
- **Behavior**:
  - `ApplePPM::setEnableAutoControl` (`0xfffffe0009f36708`) writes `*((_BYTE *)this + 9016) = enable`.
  - If `enable != 0`, triggers `fPolicyInputInterruptSource->interruptOccurred(0, 0, 0)` (`*((_QWORD *)this + 22)` vtable `+504`), immediately running policy evaluation and updating clients.
  - When `enable == 0`, `ApplePPM::runPolicyAndUpdateClients` (`0xfffffe0009f39858`) returns early without updating client budgets.
- **Bounds checks**: None beyond `checkScalarInputCount == 1`; any non-zero `uint64_t` enables.
- **Panic / operational risks**:
  - `ApplePPM::setEnableAutoControl` does **not** null-check `*((_QWORD *)this + 22)` (`fPolicyInputInterruptSource`, allocated in `ApplePPM::initLocal` at `0xfffffe0009f36cf8`); if called with `enable != 0` on an instance where it is `NULL`, it dereferences `NULL` (kernel panic).
  - **Persistence**: `ApplePPMUserClient::stop` / `cleanUpPPMUserClient` (`0xfffffe0009f4bd0c` / `0xfffffe0009f4d8d4`) does **not** re-enable auto-control on client close. Leaving auto-control disabled halts PPM policy updates system-wide.
- **Reset value**: `scalarInput[0] = 1` (default initialized in `ApplePPM::initLocal` as `(ppm_flags & 0x200000000) == 0`).

```c
// ApplePPM::setEnableAutoControl (0xfffffe0009f36708)
__int64 __fastcall ApplePPM::setEnableAutoControl(ApplePPM *this, int a2)
{
  *((_BYTE *)this + 9016) = a2;
  if ( a2 != 0 )
    (*((void (__fastcall **)(_QWORD, _QWORD, _QWORD, _QWORD))(**((_QWORD **)this + 22) + 504LL)))(
      *((_QWORD *)this + 22), 0, 0, 0);
  return 0;
}
```

---

#### Selector `28`: `sSetPowerBudget` (`0xfffffe0009f4b1f0` -> `0xfffffe0009f4ce90` -> `0xfffffe0009f42a6c`)
- **Dispatch**: `scalarIn = 0`, `structIn = 17` (`sizeof(CPMSPPMPowerBudget)`), `scalarOut = 0`, `structOut = 0`.
- **Entitlement**: `com.apple.private.ppm.superclient` (`*((_BYTE *)this + 248) == 1`, else `0xE00002C1` `kIOReturnNotPrivileged`).
- **Input C Struct (`CPMSPPMPowerBudget`, `17` bytes, packed)**:
  - `+0x00`: `uint8_t clientId`
  - `+0x01`: `uint8_t numTimescales`
  - `+0x02..+0x10`: `CPMSPPMPowerBudgetEntry entries[3]` (each `5` bytes: `uint8_t timescale`, `uint32_t budget` unaligned).
- **Bounds checks** (`ApplePPMUserClient::setPowerBudget` `0xfffffe0009f4ce90` + `ApplePPMCPMS::setPowerBudget` `0xfffffe0009f42a6c`):
  1. `clientId <= 0x13` (`0..19`), else `kIOReturnBadArgument` (`0xE00002C2`).
  2. `numTimescales <= 3`, else `kIOReturnBadArgument` (`0xE00002C2`).
  3. For `i = 0 .. numTimescales - 1`: `entries[i].timescale < 3` (`0`, `1`, or `2` unsigned), else `kIOReturnBadArgument` (`0xE00002C2`).
  4. `provider->isClientRegistered(clientId)` (`0xfffffe0009f3be2c`), else `0xE0000001` (`3758096385`).
  5. `numTimescales != 0`, else `kIOReturnBadArgument` (`0xE00002C2`).
  6. In `ApplePPMCPMS::setPowerBudget` (`0xfffffe0009f42a6c`): if `clientId == 16` (`IOPort`) and `*(uint8_t *)(this + 27073) == 1`, requires `numTimescales == 1` and `(int8_t)entries[0].timescale == 2`, else logs and returns `0xE00002C2`.
- **Panic / operational risks**:
  - In `ApplePPMCPMS::setPowerBudget` (`0xfffffe0009f42a6c`): if `*(this + 11112 + 24 * clientId + 8) != 0` (a kernel client adapter is attached for `clientId`), it calls `ApplePPMCPMS::updateKernelClientLegacyPPMAdapter(this, budget, NULL)` (`0xfffffe0009f4105c`). For `clientId` other than `2`, `7`, or `16` (with flag), `updateKernelClientLegacyPPMAdapter` calls `ApplePPMKernelClient::getEntityForClientId(..., clientId)`. If that returns `NULL`, it triggers **`panic("REQUIRE failed: entity")`** at `0xfffffe0009f705ec` (`ApplePPMCPMS.cpp:1381`).
  - For non-kernel clients, `forceTransientGrantedBudgetUpdate` (`0xfffffe0009f31078`) overwrites `ClientEntity+905` (the cached granted budget) and `constructAndSendBudgetMessage` (`0xfffffe0009f41c9c`) broadcasts message `0xE0824007` (`3766649095`) to clients.
- **Reset value**: `budget = 0xFFFFFFFF` (`UINT32_MAX` / `-1`) is the "no budget / unset" sentinel in `ClientEntity::reset` (`0xfffffe0009f2fbec`), `updateKernelClientLegacyPPMAdapter` (`0xfffffe0009f4105c`), and `assembleReasonBasedKernelBudgetStruct` (`0xfffffe0009f5859c`). Note that calling `setPowerBudget` does not automatically revert when the userclient closes; either send `0xFFFFFFFF` for the affected timescales or trigger a policy update (`setEnableAutoControl(1)`).

---

#### Selector `35`: `sSetDetailedThermalBudgets` (`0xfffffe0009f4b6d8` -> `0xfffffe0009f4d4b8` -> `0xfffffe0009f42c24` -> `0xfffffe0009f42cf0`)
- **Dispatch**: `scalarIn = 0`, `structIn = 488` (`sizeof(DetailedThermalBudgets)`), `scalarOut = 0`, `structOut = 0`.
- **Entitlement**: `com.apple.private.ppm.superclient` (`*((_BYTE *)this + 248) == 1`, else `0xE00002C1` `kIOReturnNotPrivileged`).
- **Input C Struct (`DetailedThermalBudgets`, `488` bytes)**:
  ```c
  // Verified against ApplePPMUserClient::setDetailedThermalBudgets (0xfffffe0009f4d4b8)
  // and ApplePPMPolicyCPMS::setDetailedThermalPowerBudgets (0xfffffe0009f30a98)
  typedef struct {
      uint8_t  clientId; // +0x00: 0..19
      uint8_t  _pad[3];  // +0x01..0x03
      uint32_t budget;   // +0x04: mW (0xFFFFFFFF = unset/remove cap)
      uint64_t details;  // +0x08: 8-byte key (e.g. 'TSRR', 'TSFR', 'TSBR', 'TSLR', 'smcpower', 'camfloor', '0-VA-OPU')
  } DetailedThermalBudget; // 16 bytes

  typedef struct {
      DetailedThermalBudget entries[30]; // +0x000..0x1df (480 bytes)
      uint32_t count;                    // +0x1e0 (480): 1..30
      uint32_t _pad;                     // +0x1e4 (484): alignment padding to 488 bytes
  } DetailedThermalBudgets; // sizeof == 488 (0x1e8)
  ```
- **Bounds checks** (`ApplePPMUserClient::setDetailedThermalBudgets` `0xfffffe0009f4d4b8`):
  1. `1 <= count && count < 31` (`1..30`), else `kIOReturnBadArgument` (`0xE00002C2`).
  2. For each `i` in `0 .. count - 1`:
     - `entries[i].clientId <= 0x13` (`0..19`), else `kIOReturnBadArgument` (`0xE00002C2`). (Note: even though `ApplePPMPolicyCPMS::setDetailedThermalPowerBudgets` at `0xfffffe0009f30a98` checks `clientId != 0xFF` as a skip sentinel, `ApplePPMUserClient::setDetailedThermalBudgets` rejects `0xFF`.)
     - `entries[i].details` (`uint64_t`) byte scan from MSB (`bit 56`) down to LSB (`bit 0`): once a non-zero byte is seen, no lower byte may be `0x00`, else `kIOReturnBadArgument` (`0xE00002C2`). (Allows big-endian multi-char tags like `'TSRR'` with leading zero MSBs, or full 8-byte tags like `'smcpower'`, but rejects embedded/trailing NULs after a non-zero MSB.)
  3. Table capacity in `ApplePPMPolicyCPMS::setDetailedThermalPowerBudget` (`0xfffffe0009f30858`):
     - Global table (`policy + 24528`) holds at most **30** unique `(clientId, details)` pairs; a 31st unique pair logs `"error, index out of range\n"` and causes `setDetailedThermalPowerBudgets` to return `0xE00002BE` (`3758097086` / `kIOReturnNoSpace`).
     - Per-client table (`ClientEntity::setThermalPowerBudget` `0xfffffe0009f30a08`) holds at most **8** unique `details` keys per `clientId`; a 9th is silently ignored.
- **Panic / operational risks**:
  - `ApplePPMPolicyCPMS::setDetailedThermalPowerBudgets` (`0xfffffe0009f30a98`) has `panic("count %u of %u")` (`0xfffffe0009f6a990`) if `count >= 31` and `panic("REQUIRE failed: budgets")` (`0xfffffe0009f6a9d4`) if `budgets == NULL`, though `ApplePPMUserClient::setDetailedThermalBudgets` guards both before dispatching.
  - Because `setDetailedThermalPowerBudgetsGated` (`0xfffffe0009f42cf0`) immediately calls `ApplePPMCPMS::resolveAndUpdateClientBudgets(this, 255)` (`0xfffffe0009f416a0`), **any registered kernel client missing an entity in `ApplePPMKernelClient`** for a `clientId` that receives a resolved budget update hits `updateKernelClientLegacyPPMAdapter` -> **`panic("REQUIRE failed: entity")`** (`0xfffffe0009f705ec`).
  - Entries added to the global `(clientId, details)` table (capacity 30) and per-client table (capacity 8) are **never removed** (slots cannot be deleted, only updated in-place by matching `(clientId, details)`). Sending 30 distinct `(clientId, details)` pairs permanently exhausts the table until reboot.
- **Reset value**: Send the same `(clientId, details)` key with `budget = 0xFFFFFFFF` (`UINT32_MAX`), which `shimDetailedThermalBudgetsToScalar` (`0xfffffe0009f58498`) and `assembleReasonBasedKernelBudgetStruct` (`0xfffffe0009f5859c`) treat as "no thermal cap / unset" (initial `ClientEntity::reset` state is `0` count / `0xFFFFFFFF` scalar).

---

## 3. `ApplePPMCPMS::setPropertiesGated` (`0xfffffe0009f44e54`) Property Type Expectations

`ApplePPMCPMS::setPropertiesGated` (`0xfffffe0009f44e54`) first validates that the argument is an `OSDictionary` (`OSMetaClassBase::safeMetaCast(a2, OSDictionary::metaClass)`), iterates its own `OSNumber` table (`unk_FFFFFE000804C8E8`, 132 entries) and `OSArray` table (`unk_FFFFFE000804D128`, 12 entries), signals policy input change if flagged, and delegates the same dictionary to `ApplePPM::setProperties` (`0xfffffe0009f3a9c8`) -> `ApplePPM::setPropertiesGated` (`0xfffffe0009f3aa7c`).

| Property Key | Expected IOKit Type | Exact Handling & Encoding |
|---|---|---|
| `UseOverrideSystemCapability` | **`OSNumber`** (32-bit unsigned) | **Handled in `ApplePPM::setPropertiesGated` (`0xfffffe0009f3aa7c`)**, table `unk_FFFFFE000804B978` (ID `0x1C` = `28`). Cast via `safeMetaCast(val, OSNumber::metaClass)` — **`OSBoolean` (`<true/>`/`<false/>`) is NOT an `OSNumber` and is silently ignored**. Reads `unsigned32BitValue() != 0` into `*(uint8_t *)(this + 9137)` (`0x23b1`), stores 32-bit `OSNumber` property, and triggers policy interrupt (`vtable +504`). Default in `initLocal`: `0x10000` (if `ppm_flags & 0x1000000000` or `ppm_power` boot-arg present) or `0`. |
| `OverrideSystemCapability` | **`OSArray`** of **`OSNumber`** (32-bit unsigned) | **Handled in BOTH**: (1) `ApplePPMCPMS::setPropertiesGated` (`0xfffffe0009f44e54`), table `unk_FFFFFE000804D128` (ID `5`): `safeMetaCast(val, OSArray::metaClass)` -> `unpackOSArray(arr, (int *)(this + 26968), 3u, 0)` (`0xfffffe0009f5831c`) unpacks up to **3** `OSNumber` elements (`unsigned32BitValue()`) into `int32_t[3]` at `this + 26968` (`0x6958`), stores property, and calls `ApplePPM::signalPolicyInputChange`. (2) `ApplePPM::setPropertiesGated` (`0xfffffe0009f3aa7c`), table `unk_FFFFFE000804BD38` (ID `5`): `PowerLevelProfile::initWithOSArray(this + 9096, arr)` (`0xfffffe0009f3b3a8`) reads `arr[0]` (`OSNumber::unsigned32BitValue()`) into `*(uint32_t *)(this + 9096)`. Non-`OSNumber` array elements are skipped. Default in `initLocal`: `[0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF]` (or `[ppm_power, ppm_power, ppm_power]`). |
| `OverrideOperationMode` | **`OSNumber`** (32-bit unsigned, **Q16.16 fixed-point**) | **Handled in `ApplePPMCPMS::setPropertiesGated` (`0xfffffe0009f44e54`)**, table `unk_FFFFFE000804C8E8` (ID `0x45` = `69`, string `0xfffffe00075b3855`). Cast via `safeMetaCast(val, OSNumber::metaClass)`. Converts `unsigned32BitValue()` from **16.16 fixed-point** (`v23 = (uint32_t)(int)(vcvtd_n_f64_u32(val, 16) + 0.5)`, i.e. raw `mode << 16`). Validated against `v25 = *(uint32_t *)(this + 16160)` (`currentOperationMode`): if `v25 == 0`, only `v23 == 0` is accepted; if `v25 == 2`, `1 <= v23 <= 2` is required; otherwise logs `"%s::%s:bad mode override %d\n"` (`0xfffffe0009f70c7c`) and returns `kIOReturnError` (`0xE00002BC`). **On `ApplePassthroughPPM`, `defaultOperationMode()` (`0xfffffe0009f49dcc`) returns `0`, so any non-zero `OverrideOperationMode` is rejected with `0xE00002BC`.** |

```c
// Excerpt from ApplePPMCPMS::setPropertiesGated (0xfffffe0009f44e54)
case 0x45u: // "OverrideOperationMode" (Q16.16 OSNumber)
  v23 = (ApplePPMCPMS *)(unsigned int)(int)(vcvtd_n_f64_u32(
                                              (*(unsigned int (__fastcall **)(__int64))(*(_QWORD *)v11 + 360LL))(v11),
                                              0x10u) + 0.5);
  v25 = *((_DWORD *)this + 4040); // +16160: current operationMode (0 on ApplePassthroughPPM)
  if ( 3 <= v25 || v25 <= 1 )
  {
    if ( v25 != 0 || (_DWORD)v23 != 0 )
      return 3758097084LL; // 0xE00002BC kIOReturnError (logs "bad mode override %d")
  }
  else if ( 2 < (unsigned int)v23 || (unsigned int)v23 < 1 )
  {
    return 3758097084LL;
  }
  *((_DWORD *)this + 4041) = (_DWORD)v23; // +16164: overrideOperationMode
  v44 = 1;
  ...

// OSArray loop in ApplePPMCPMS::setPropertiesGated (0xfffffe0009f44e54)
if ( v36 == 5 ) // "OverrideSystemCapability"
{
  unpackOSArray(v34, (int *)(this + 26968), 3u, 0);
  v44 = 1;
}

// Excerpt from ApplePPM::setPropertiesGated (0xfffffe0009f3aa7c)
case 0x1Cu: // "UseOverrideSystemCapability" (OSNumber)
  *((_BYTE *)this + 9137) = (*(unsigned int (__fastcall **)(__int64))(*(_QWORD *)v11 + 360LL))(v11) != 0;
  v39 = 1;
  break;
...
if ( v34 == 5 ) // "OverrideSystemCapability" (OSArray)
{
  PowerLevelProfile::initWithOSArray((PowerLevelProfile *)(this + 9096), v33);
  v39 = 1;
}
```
