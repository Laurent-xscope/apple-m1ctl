# Reverse Engineering Report: `powerd.arm64e` & `thermalmonitord.arm64e` (macOS 15.7.4 / 24G517)

**Target Binaries**
- `/Users/blessed/RE/m1-power-re/_tmp/bins/powerd.arm64e` (SHA-256: `6a32433ae9503f7f73d009a896b1bfe2193ddf1be96de66a9363bb3b58000809`)
- `/Users/blessed/RE/m1-power-re/_tmp/bins/thermalmonitord.arm64e` (SHA-256: `b550fae29a4ac08e951809929eb84524de29ea8752427430a82cec25eb60fb45`)

**Target Hardware Focus**: `MacBookAir10,1` (`J313` / `J313AP`, Apple M1 / T8103)

---

## Executive Summary

1. **High Power Mode Gate & Spoofability on `MacBookAir10,1` (`J313`)**:
   - **`powerd.arm64e` contains NO hardcoded board-id, model, or `SupportedPowerModes` check for High Power Mode.** Instead, `+[PMPowerModeHandler sharedInstance]` (`0x1000195c0`) and `-[PowerModeState initWithType:]` (`0x100019180`) gate both `LowPowerMode` and `HighPowerMode` purely through `IOPMFeatureIsAvailable(CFSTR("HighPowerMode"), CFSTR("AC Power" / "Battery Power"))`, which queries `IOPMrootDomain`'s `"Supported Features"` dictionary (populated externally by kernel/platform PM config).
   - **Spoofing the software toggle state works in userspace, but triggers NO hardware/CLPC effect on `J313` (and no direct CLPC call on any Mac):**
     - Inside `powerd.arm64e`, toggling `HighPowerMode` (`-[PMPowerModeHandler toggleState:withDate:fromSource:forType:]`, `0x10001a714`) **only** updates Darwin notify state (`com.apple.system.highpowermode`), writes `NSUserDefaults` (`com.apple.powerd.highpowermode.state`), and emits CoreAnalytics (`com.apple.powerd.highpowermode.event`). It makes **zero** calls to `AppleCLPC`, `AppleSMC`, or `IOPMrootDomain`.
     - Inside `thermalmonitord.arm64e`, `MitigationController` (`0x1000011f8`) listens for `"com.apple.system.highpowermode"` (`sub_100001760` at `0x100001760`), sets `proModeActive`, writes `(float)proModeActive` into slot `27` (`dword_10009012C` / `flt_1000900C0[27]`), and calls `-[SensorExchangeHelper forceSensorExchangeDataToSMC]`.
     - **Critical `J313AP` limitation**: `thermalmonitord.arm64e` hashes `"J313AP"` (`sub_10000FA80` -> `15603040`) to embedded config `&off_100058068`. Its `generalProductConfig` (`0x100058040`) contains **only** `{"needsLifetimeServo": true}` and omits `usesSMCSensorExchange` (default `false` in `-[CommonProduct initProduct:]`, `0x10000a584`, `byte_1000903C0 = 0`). Therefore, slot `27` is **never registered** to SMC key `'zETM'` on `J313AP` (and even on models with `usesSMCSensorExchange = true`, `thermalmonitord` writes `'zETM'` slot `27` to `AppleSMC` — it makes **no** `AppleCLPC` `IORegistryEntrySetCFProperty` call for High Power Mode, unlike Low Power Mode's `` `pkg-low-power-target ``).
2. **`thermalmonitord.arm64e` Architecture**:
   - **Thermal Pressure (`kOSThermalNotificationPressureLevelName`)**: Not computed in `thermalmonitord`. `-[tm88ed49928dd61a0f64c13b21892a9159 updateAllThermalLoad:]` (`0x10000ab2c`) polls SMC key `"mTPL"` every 1 second via `AppleSMCSensorDispatcher` (`0x10000a1c8`, `0x10000a350`, `0x10000a410`) and forwards non-sentinel changes directly to `notify_set_state` on `kOSThermalNotificationPressureLevelName` (`0x10000d6c4`).
   - **CPU/GPU/Package Throttling & Lifetime Servo**:
     - Low Power Mode (`com.apple.system.lowpowermode`) lowers `AppleCLPC` `` `pkg-low-power-target `` (on `J313AP`, `PackageLowPowerTarget = 4000` mW = `4.0 W`, scaled to Q8.24 fixed point) via `-[MitigationController setPackageLowPowerTarget]` (`0x1000017e4`).
     - `LifetimeServoController` (`0x1000052ec`, `0x100006388`, `0x1000062d8`) updates `LifetimeServoDieTemperatureTargetPropertyKey` on `ApplePMP` (when `updateCPUFastDieTargetPMP = true`, as on `J313AP`) or `AppleDieTempController`, and `LifetimeServoFastDieTemperatureTarget` on `AGXAccelerator` (when `updateGPUFastDieTarget = true`, as on `J313AP`).
   - **Overrides & Bypasses**: Controlled via `SCPreferences` (`"OSThermalStatus.plist"`) and `kern.bootargs` (`"default_tgraph_disabled"`). **Zero CLI arguments** (`start` takes none) and **zero `getenv()` imports**.

---

## Part 1: `powerd.arm64e` Analysis

### 1.1 High Power Mode & Low Power Mode Feature Gates (`Supported Features`)

`powerd` does **not** contain `"SupportedPowerModes"` or any board-id whitelist for power modes. Availability is gated exclusively via `IOPMFeatureIsAvailable` against `CFSTR("LowPowerMode")` and `CFSTR("HighPowerMode")` on `"AC Power"` and `"Battery Power"`:

- **`+[PMPowerModeHandler sharedInstance]` (`powerd.arm64e`, `0x1000195c0`)**:
```c
id __cdecl +[PMPowerModeHandler sharedInstance](id a1, SEL a2) /*0x1000195c0*/
{
  if ( ((IOPMFeatureIsAvailable(a1: CFSTR("LowPowerMode"), a2: CFSTR("AC Power")) & 1) != 0
     || (IOPMFeatureIsAvailable(a1: CFSTR("LowPowerMode"), a2: CFSTR("Battery Power")) & 1) != 0
     || (IOPMFeatureIsAvailable(a1: CFSTR("HighPowerMode"), a2: CFSTR("AC Power")) & 1) != 0
     || (unsigned int)IOPMFeatureIsAvailable(a1: CFSTR("HighPowerMode"), a2: CFSTR("Battery Power")) != 0)
    && qword_100090B08 != -1 )
  {
    sub_100058120();
  }
  return objc_retainAutoreleaseReturnValue((id)qword_100090B00);
}
```

- **`-[PowerModeState initWithType:]` (`powerd.arm64e`, `0x100019180`)**:
  Instantiates state `0` (`LowPowerMode`) and `1` (`HighPowerMode`), stores stream/defaults/analytics names, and caches `_supportedOnAC` and `_supportedOnBattery`:
```c
  if ( a3 == 0 )
  {
    v6 = CFSTR("LowPowerMode");
    v7 = CFSTR("com.apple.powerd.lowpowermode.event");
    v8 = CFSTR("com.apple.powerd.lowpowermode.daily");
    v9 = CFSTR("com.apple.powerd.lowpowermode.state");
    v10 = CFSTR("com.apple.system.lowpowermode");
    goto LABEL_5;
  }
  if ( a3 == 1 )
  {
    v6 = CFSTR("HighPowerMode");
    v7 = CFSTR("com.apple.powerd.highpowermode.event");
    v8 = CFSTR("com.apple.powerd.highpowermode.daily");
    v9 = CFSTR("com.apple.powerd.highpowermode.state");
    v10 = CFSTR("com.apple.system.highpowermode");
    ...
  }
  v4->_supportedOnAC = IOPMFeatureIsAvailable(a1: v4->_preferencesKey, a2: CFSTR("AC Power"));
  IsAvailable = IOPMFeatureIsAvailable(a1: v5->_preferencesKey, a2: CFSTR("Battery Power"));
  v5->_supportedOnBattery = IsAvailable;
```
  If neither `_supportedOnAC` nor `_supportedOnBattery` is non-zero, it logs `"PMH: %@ not supported"` (`0x100019180`).

### 1.2 Preference Encoding & Evaluation (`LowPowerMode` Key = `0 / 1 / 2`)

Both `LowPowerMode` and `HighPowerMode` are packed into the **same** `PMPreferences` integer key `CFSTR("LowPowerMode")` under `"AC Power"` and `"Battery Power"`:

- **`-[PMPowerModeHandler readPreferences]` (`powerd.arm64e`, `0x10001b1b8`)**:
```c
  v3 = (const __CFDictionary *)IOPMCopyPMPreferences(a1: self, a2);
  ...
    Value = (const __CFDictionary *)CFDictionaryGetValue(theDict: v3, key: CFSTR("AC Power"));
    if ( Value != nullptr )
    {
      v6 = (const __CFNumber *)CFDictionaryGetValue(theDict: Value, key: CFSTR("LowPowerMode"));
      if ( v6 != nullptr )
      {
        CFNumberGetValue(number: v6, theType: kCFNumberSInt32Type, &valuePtr);
        v7 = valuePtr;
        if ( valuePtr <= 2 )
        {
          objc_msgSend(-[NSMutableArray objectAtIndexedSubscript:](-[PMPowerModeHandler powerModeState](self), 0),
            "setUserPrefOnAC:", valuePtr & 1);           // 1 => LowPowerMode ON
          objc_msgSend(-[NSMutableArray objectAtIndexedSubscript:](-[PMPowerModeHandler powerModeState](self), 1),
            "setUserPrefOnAC:", (4u >> (v7 & 7)) & 1);   // 2 => HighPowerMode ON
        }
      }
```
  The identical bitmask logic (`valuePtr & 1` for index 0, `(4u >> (v12 & 7)) & 1` for index 1) is repeated for `"Battery Power"` (`0x10001b1b8`). Thus:
  - `0` = Automatic (both OFF)
  - `1` = Low Power Mode ON
  - `2` = High Power Mode ON

### 1.3 XPC `"EnergyMode"` Setter (`com.apple.iokit.powerdxpc`)

- **`sub_1000506A8` (`0x1000506a8`) & `sub_100051914` (`0x100051914`)**: Registers mach XPC service `"com.apple.iokit.powerdxpc"` and dispatches dictionary key `"EnergyMode"` to `sub_100036EEC` (`0x100036eec`).
- **`sub_100036EEC` (`powerd.arm64e`, `0x100036eec`)**:
  Requires entitlement `com.apple.private.iokit.updatemodepreference` (checked via `sub_100049B18` -> `SecTaskCopyValueForEntitlement`), validates `"EnergyMode"` (`"Automatic"` -> `0`, `"LowPowerMode"` -> `1`, `"HighPowerMode"` -> `2`) and `"PowerSource"` (`"AC Power"`, `"Battery Power"`), and persists the value via `IOPMSetPMPreference`:
```c
  if ( (sub_100049B18(a1, a2: CFSTR("com.apple.private.iokit.updatemodepreference")) & 1) != 0 )
  {
    value = xpc_dictionary_get_value(xdict: a2, key: "EnergyMode");
    ...
    if ( CFEqual(cf1: v6, cf2: CFSTR("LowPowerMode")) != 0 )
      v10 = 1;
    else if ( CFEqual(cf1: v6, cf2: CFSTR("HighPowerMode")) != 0 )
      v10 = 2;
    ...
    v16 = IOPMSetPMPreference(a1: CFSTR("LowPowerMode"), a2: v15, a3: v9);
```
  **Important**: `sub_100036EEC` does **not** check `IOPMFeatureIsAvailable("HighPowerMode", ...)`; it only checks the entitlement and writes `LowPowerMode = 2`. Gating happens downstream in `PMPowerModeHandler`.

### 1.4 What `PMPowerModeHandler` Actually Does When High Power Mode Toggles

- **`-[PMPowerModeHandler evaluateToggle]` (`0x10001ac2c`)** calls **`-[PMPowerModeHandler toggleState:withDate:fromSource:forType:]` (`0x10001a714`)**:
```c
  v17 = notify_set_state(token: (int)objc_msgSend(v11, "token"), state64: v7);
  ...
  v21 = notify_post(name: (const char *)objc_msgSend(objc_msgSend(v11, "notificationStream"), "UTF8String"));
  ...
  +[PMPowerModeAnalytics sendAnalyticsEvent:withBatteryLevel:fromSource:withCharger:withDurationInMinutes:forStream:](...);
  ...
  -[PMPowerModeHandler saveDefaults:date:source:forType:](self, v7, a4, a5, v6);
```
- **Xref proof (`search_text` across `powerd.arm64e`)**: `CFSTR("HighPowerMode")` and `"com.apple.system.highpowermode"` have **zero** other code references outside `+[PMPowerModeHandler sharedInstance]` (`0x1000195c0`), `-[PowerModeState initWithType:]` (`0x100019180`), and `sub_100036EEC` (`0x100036eec`). **`powerd` performs no `AppleCLPC`, `AppleSMC`, or `IOPMrootDomain` action for High Power Mode.**

### 1.5 Separate Performance/Thermal Mechanisms in `powerd.arm64e`

`powerd` implements three independent controls that are **not** tied to `HighPowerMode`:

1. **`PerfMode` (`"Restricted"` vs `"Unrestricted"`)**:
   - **`sub_10001F6D4` (`0x10001f6d4`)** & **`sub_10001F900` (`0x10001f900`)**: Tracks `dword_100091360` (`0` = `"Unrestricted"`, `1` = `"Restricted"`) based on `perf-unrestricted` assertions (`dword_100092168` in `sub_10002B838` at `0x10002b838`) and user activity (`xmmword_100090ED8` in `sub_100037F64` at `0x100037f64`).
2. **Silent Running (`'WKTP'` / `'zEPD'`)**:
   - **`sub_10004FB20` (`0x10004fb20`)**: Probes SMC key `0x574B5450` (`'WKTP'`, `1464554576`) via `sub_10004F880` (`0x10004f880` -> `dword_1000910B4 = 1`, `"SR SMCSupportType: Legacy"`) or `0x7A455044` (`'zEPD'`, `2051362884`) via `sub_10004F8DC` (`0x10004f8dc` -> `dword_1000910B4 = 2`, `"SR SMCSupportType: Modern"`).
   - **`sub_10001F334` (`0x10001f334`)** / **`sub_10001F560` (`0x10001f560`)** / **`sub_10001F65C` (`0x10001f65c`)**: On Legacy, sets `IORegistryEntrySetCFProperty(IOPMrootDomain, CFSTR("SilentRunning"), 0)`; on Modern, writes float `(float)a1` to SMC key `'zEPD'` (`2051362884`) via `sub_10004FD44` (`0x10004fd44`) -> `sub_10004FEB8` (`0x10004feb8`, `IOServiceOpen("AppleSMC", type=1)`, scalar selector `0`/`1`, struct selector `2` size `0xA8`).
3. **`IOPMrootDomain` Properties, `pmset` / `com.apple.PowerManagement` Keys & SMC `'BDVT'`**:
   - **`sub_1000353FC` (`0x1000353fc`)**: Reads `IOPMrootDomain` `"Supported Features"`, calls `IOPMSetAggressiveness` (types `2` = disk, `3` = system, `4` = WOL; display via `sub_100034AD4`), and applies `IORegistryEntrySetCFProperty` for keys gated by `IOPMFeatureIsAvailableWithSupportedTable`: `"Display Sleep Uses Dim"`, `"Wake On Modem Ring"`, `"Automatic Restart On Power Loss"`, `"Wake On AC Change"`, `"Sleep On Power Button"`, `"Wake On Clamshell Open"`, `"MobileMotionModule"`, `"GPUSwitch"`, `"Standby Enabled"`, `"Standby Delay"`, `"AutoPowerOff Enabled"`, `"AutoPowerOff Delay"`, `"DarkWakeBackgroundTasks"`, `"SleepServices"`, `"PowerNap"`, `"Hibernate Mode"`, `"Hibernate Free Ratio"`, `"Hibernate Free Time"`, `"Hibernate File"`, `"Hibernate File Min"`.
   - **`sub_100034D68` (`0x100034d68`)**: Applies internal override bitmask `qword_100090DD0`:
```c
      if ( (qword_100090DD0 & 1) != 0 && v15 != nullptr )
        CFDictionarySetValue(theDict: v14, key: CFSTR("Reduce Processor Speed"), value: v15); // 1
      if ( (v17 & 2) != 0 && v16 != nullptr )
      {
        CFDictionarySetValue(theDict: v14, key: CFSTR("Reduce Processor Speed"), value: v16); // 0
        CFDictionarySetValue(theDict: v14, key: CFSTR("Dynamic Power Step"), value: v16);     // 0
      }
      if ( (v17 & 4) != 0 )    CFDictionarySetValue(v14, CFSTR("System Sleep Timer"), v16);   // 0
      if ( (v17 & 8) != 0 )    CFDictionarySetValue(v14, CFSTR("Display Sleep Timer"), v16);  // 0
      if ( (v17 & 0x10) != 0 ) CFDictionarySetValue(v14, CFSTR("Disk Sleep Timer"), v16);     // 0
      if ( (v17 & 0x20) != 0 ) CFDictionarySetValue(v14, CFSTR("Wake On LAN"), v16);          // 0
```
     Bit `0x20` (`32`) is toggled via `sub_1000346B8(32, v24)` inside `sub_10003337C` when `Thermal_Level_Warning` is `100` or `110`. Writes `SCDynamicStore` `"State:/IOKit/PowerManagement/CurrentSettings"`.
   - **`sub_100036124` (`0x100036124`)**: Migrates legacy `/Library/Preferences/SystemConfiguration/com.apple.PowerManagement.plist` (`"ActivePowerProfiles"`, `"Custom Profile"`, `"SystemPowerSettings"`, `"UPSDefaultThresholds"`) to `IOPMSetPMPreferences`. Uses `IOCopyModel` only to enable `"DarkWakeBackgroundTasks"` on `iMac` `14..17` and `Macmini` `7`, and calls `IOPMSetAggressiveness(..., 6, AC ? 2 : 1)`.
   - **`sub_100036C38` (`0x100036c38`)**: Reads `IOPMCopySystemPowerSettings()` keys `"SleepDisabled"`, `"DestroyFVKeyOnStandby"`, `"DarkWake Linger Duration"`, and **`"VAC-T"`** (if `IOPMFeatureIsAvailable("VAC-T", 0)` -> writes 1-byte boolean to SMC key `1111774804` = `0x42445654` = **`'BDVT'`** via `sub_10004F5E0`).
   - **`sub_10003337C` (`0x10003337c`)**: Reads `IOPMrootDomain` `"Power Status"` (`"Thermal_Level_Warning"`, `"CPU_Power_Limits"`, `"Performance_Warning"`), updates `SCDynamicStore` keys `State:/IOKit/Power/{ThermalWarning,CPUPower,PerformanceWarning}`, posts Darwin notifications `com.apple.system.power.{thermal_warning,CPU,performance_warning}`, and creates `/private/var/run/thermal/.thermalpressure` when `Thermal_Level_Warning` is `100`/`110` or `Performance_Warning` is `100`.
   - **Boot-args & Board-ID checks**: `sub_100052FA4` (`0x100052fa4`) checks `IODeviceTree:/options` `"boot-args"` (`sub_100050280`) for `"debug="` (spawns `/usr/sbin/spindump` into `/Library/Logs/IOKit`). `sub_100017D38` (`0x100017d38`) reads `IODeviceTree:/` `"board-id"` solely for a battery cycle-count lookup (`aMacF425bec8`).

### 1.6 Conclusive Determination for `MacBookAir10,1` (`J313`)

- **Can High Power Mode be enabled/spoofed in software?**
  - **Partially in state only, NOT natively via `pmset`/preferences unless `IOPMrootDomain` advertises support:** Calling XPC `"EnergyMode" = "HighPowerMode"` writes `LowPowerMode = 2` to preferences without a board check (`0x100036eec`), **but** `PMPowerModeHandler` (`0x1000195c0`, `0x100019180`, `0x10001ac2c`) refuses to instantiate or toggle `HighPowerMode` unless `IOPMFeatureIsAvailable("HighPowerMode", "AC Power" / "Battery Power")` returns true from `IOPMrootDomain` `"Supported Features"`.
  - Spoofing the Darwin notification `com.apple.system.highpowermode` directly via `notify_set_state` + `notify_post` makes `thermalmonitord`'s `sub_100001760` set `proModeActive = 1` in memory.
- **What actual hardware / CLPC / SMC effect does High Power Mode trigger on `J313`?**
  - **NONE.** Verified across both binaries:
    1. `powerd.arm64e` executes **no** `AppleCLPC` or `AppleSMC` call when `HighPowerMode` toggles (`0x10001a714`).
    2. `thermalmonitord.arm64e` maps `"J313AP"` (`15603040`) to `&off_100058068`, whose `generalProductConfig` (`0x100058040`) omits `usesSMCSensorExchange` (`byte_1000903C0 = 0`), so `'zETM'` slot `27` is **never registered or sent to `AppleSMC`**.
    3. Even on Macs where `usesSMCSensorExchange = true`, `thermalmonitord.arm64e` writes `'zETM'` slot `27` (`(float)proModeActive`) to `AppleSMC` — it never calls `AppleCLPC` for High Power Mode.

---

## Part 2: `thermalmonitord.arm64e` Analysis

### 2.1 Entry, Hardware Dispatch & `J313AP` Embedded Configuration

- **`start` (`thermalmonitord.arm64e`, `0x10000f8c8`)**:
```c
void __noreturn start() /*0x10000f8c8*/
{
  void *v0; // x19
  v0 = objc_autoreleasePoolPush();
  pthread_set_qos_class_self_np(__qos_class: QOS_CLASS_USER_INITIATED, __relative_priority: 0);
  sub_10000EF70();
  objc_autoreleasePoolPop(v0);
  CFRunLoopRun();
  NSLog(format: &CFSTR("main thread exiting").isa);
  exit(a1: 0);
}
```
  No CLI arguments are parsed, and `libSystem.B.dylib` imports contain **no** `getenv` and **no** `_NSGetArgc`/`_NSGetArgv`.

- **Model Resolution (`sub_10000EF70` at `0x10000ef70`, `sub_10000FA80` at `0x10000fa80`)**:
  Calls `MGCopyAnswer("HWModelStr")` via `sub_10000BB6C` (`0x10000bb6c`), replaces `"DEV"` with `"AP"` (setting `byte_10008FAA2 = 1`), and hashes the string in `sub_10000FA80` (alternating `+ c` and `* c`):
  `"J313AP"` -> `74 * 51 + 49 = 3823` -> `3823 * 51 + 65 = 195038` -> `195038 * 80 = 15603040`.
  `sub_10000EF70` selects `&off_100058068` for `15603040` (fallback `"MAC"` -> `&off_10007B1A8`), and `-[ThermalManager createNewProduct:]` (`0x10000d0ac`) instantiates `tm88ed49928dd61a0f64c13b21892a9159` (`0x10000aaf4`).

- **Verified `J313AP` Embedded Dictionary (`0x100058068`, count = 5; keys `0x10002b338`, values `0x10002b360`)**:
  - `"Sensors"` (`0x1000208a0`) -> CFArray `0x10007b2d8` (`11` sensors)
  - `"generalProductConfig"` (`0x1000207c0`) -> NSDictionary `0x100058040` (count = `1`):
    - `"needsLifetimeServo"` (`0x1000208c0`) -> `___kCFBooleanTrue` (`0x100090b50`)
    - Absent (all default `false` via `sub_10000AE48`): `"usesSMCSensorExchange"`, `"skipMitigationController"`, `"needsFastDieControl"`, `"noDisplay"`
  - `"lifetimeServoParams"` (`0x1000208e0`) -> NSDictionary `0x100058018` (count = `5`):
    - `"params"` (`0x10001ea00`) -> `0x100057ff0`
    - `"updateCPUFastDieTargetPMP"` (`0x10001e800`) -> `___kCFBooleanTrue` (`0x100090b50`)
    - `"updateGPUFastDieTarget"` (`0x10001e840`) -> `___kCFBooleanTrue` (`0x100090b50`)
    - `"useRestoreSafePartition"` (`0x10001e7e0`) -> `___kCFBooleanTrue` (`0x100090b50`)
    - `"variant"` (`0x10001e8a0`) -> `0x1000225c8`
  - `"powerSaveParams"` (`0x100020880`) -> NSDictionary `0x10004f918` (count = `1`):
    - `"PackageLowPowerTarget"` (`0x10001d100`) -> CFNumber `0x100022220` = **`4000`** (`4.0 W`)
  - `"powerZoneParams"` (`0x100020800`) -> NSDictionary `0x10004f940` (count = `1`):
    - `"usesPackageControl"` (`0x10001d0e0`) -> `___kCFBooleanTrue` (`0x100090b50`)

### 2.2 Thermal Pressure Calculation (`"mTPL"` -> `kOSThermalNotificationPressureLevelName`)

Every `1.0` second (`CFRunLoopTimerCreate` in `sub_10000EF70`, callback `sub_10000FB50` at `0x10000fb50`):
1. `-[SensorDispatcherHelper readKeysFromSensorDispatcher]` (`0x10000a350`) reads a 60-byte sensor struct from `AppleSMCSensorDispatcher` (`IOConnectCallStructMethod(..., selector=2, ...)`).
2. `-[ThermalManager updateSystemLoad:]` (`0x10000d468`) calls `-[tm88ed49928dd61a0f64c13b21892a9159 updateAllThermalLoad:]` (`0x10000ab2c`):
```c
  v4 = -[SensorDispatcherHelper getValueFromSMCForKey:](
         +[SensorDispatcherHelper sharedInstance](&OBJC_CLASS_$_SensorDispatcherHelper, a3),
         CFSTR("mTPL"));
  if ( (_DWORD)v4 != dword_10008F918 && (_DWORD)v4 != -12700 && (_DWORD)v4 != -1 )
  {
    v21 = v4;
    -[MacNotificationManager updateThermalNotification:](
      self->super.macNotificationManager,
      (int)v4);
    dword_10008F918 = v21;
    NSLog(format: &CFSTR("mTPL = %d").isa, v21);
  }
```
  It also samples SMC keys `"Te3z"`, `"Ts5z"`, `"Ta1z"`, `"Tp2z"`, `"Tp3z"`, `"Tp4z"`, `"Tp5z"`, `"Tp7z"`, `"Tp8z"`, `"Tp9z"`, and `"tGAM"`, then invokes `-[MitigationController setPackageLowPowerTarget]`.
3. **`-[MacNotificationManager init]` (`0x10000d5d8`) & `updateThermalNotification:` (`0x10000d6c4`)**:
```c
void __cdecl -[MacNotificationManager updateThermalNotification:](
        MacNotificationManager *self, SEL a2, unsigned __int64 a3) /*0x10000d6c4*/
{
  if ( notify_set_state(token: self->thermalPressureLevelToken, state64: a3) != 0 )
    NSLog(format: &CFSTR("notify_set_state(thermalStatusToken) failed").isa);
}
```
  (Token registered on `_kOSThermalNotificationPressureLevelName` at `0x10000d5d8`). Thus `thermalmonitord` does not compute thermal pressure locally — it mirrors SMC firmware key `'mTPL'`.

### 2.3 CPU / GPU / CLPC / SMC Throttling Calls

1. **`MitigationController` (`0x1000011f8`)**:
   - Opens `IOAcceleratorES`, `AppleCLPC` (`clpcService`), and `ApplePMGR` (`pmgrService`).
   - Registers Darwin notification handlers (`sub_10000B2B0`) when `powerSaveParams != nil`:
     - **`"com.apple.system.lowpowermode"` -> `sub_1000016C8` (`0x1000016c8`)**: sets `_powerSaveActive = (state64 != 0)`, writes `(float)powerSaveActive` to `dword_100090108` (`flt_1000900C0[18]`), calls `forceSensorExchangeDataToSMC`.
     - **`"com.apple.system.highpowermode"` -> `sub_100001760` (`0x100001760`)**: sets `_proModeActive = (state64 != 0)`, writes `(float)proModeActive` to `dword_10009012C` (`flt_1000900C0[27]`), calls `forceSensorExchangeDataToSMC`.
   - **`-[MitigationController setPackageLowPowerTarget]` (`0x1000017e4`)** (only active caller of `setServiceProperty:key:value:scaleToFixedPoint:` `0x100001924` -> `IORegistryEntrySetCFProperty` `0x100010664` in `MitigationController`):
```c
void __cdecl -[MitigationController setPackageLowPowerTarget](MitigationController *self, SEL a2) /*0x1000017e4*/
{
  __int64 v2; // x4
  int powerSavePackagePowerTarget; // w20

  if ( self->_powerSaveActive )
    powerSavePackagePowerTarget = self->_powerSavePackagePowerTarget;
  else
    powerSavePackagePowerTarget = 65000;
  if ( powerSavePackagePowerTarget != self->_packageLowPowerTarget && self->_powerSavePackagePowerTarget != 255000 )
  {
    LODWORD(v2) = vcvtd_n_s64_f64((double)powerSavePackagePowerTarget / 1000.0, 0x18u);
    -[MitigationController setServiceProperty:key:value:scaleToFixedPoint:](
      self,
      self->clpcService,
      CFSTR("`pkg-low-power-target"),
      v2,
      0);
    self->_packageLowPowerTarget = powerSavePackagePowerTarget;
  }
}
```
     Notice: `setPackageLowPowerTarget` checks `_powerSaveActive` **only** (`_proModeActive` is never consulted). Note `setDieTempControllerProperty:level:scaleToFixedPoint:` (`0x100001868`) has **zero** callers (`xrefs_to` `0x100001868` -> only ObjC method list `0x100013180`).

2. **`SensorExchangeHelper` (`0x10000d754`, `0x10000d9c0`, `0x10000de74`, `0x10000dca8`)**:
   - Initializes SMC groups `zECm`, `zEAO`, `zEWi`, `zETC`, `zETM`, `zETN`, `zEAR`.
   - `registerCLTMSensorIndex:forSMCKey:atSMCIndex:` (`0x10000e174`) for `"zETM"` slots `18, 27, 0, 24, 25` is gated in `0x1000011f8` by `if ( byte_1000903C0 == 1 )` (`usesSMCSensorExchange`). Xrefs to `0x100020820` show 17 other embedded product configs set `usesSMCSensorExchange`, while `J313AP` (`0x100058040`) does not.
   - When updates are pending, opens `"AppleSMC"` (`type=0`) and writes via `IOConnectCallStructMethod(smcPort, selector=2, ..., 0xA8)`.

3. **`LifetimeServoController` (`0x1000052ec`, `0x100006388`, `0x1000062d8`)**:
   - Invoked every 6th tick (`dword_10008F954 == 5`) by `-[ThermalManager updateSystemLoad:]` (`0x10000d468`) -> `-[CommonProduct updateLifetimeServo]` (`0x10000a82c`).
   - `initWithParams:sensorList:` (`0x1000052ec`): opens `"ApplePMP"` (if `updateCPUFastDieTargetPMP = true`) or `"AppleDieTempController"` as `_cpuDieTempCtlService`, and `off_10008F8A0` (`"AGXAccelerator"`, `0x100017c86`) as `_gpuDieTempCtlService` (if `updateGPUFastDieTarget = true`).
   - `updateForTempMax:tempAverage:` (`0x100006388`) writes via `writeToDriverService:key:value:` (`0x1000062d8`) -> `IORegistryEntrySetCFProperty`:
     - `CFSTR("LifetimeServoDieTemperatureTargetPropertyKey")` onto `_cpuDieTempCtlService`
     - `CFSTR("LifetimeServoFastDieTemperatureTarget")` onto `_gpuDieTempCtlService`

### 2.4 Hidden Preferences, Overrides & Boot-Arg / Debug Controls

- **Preference File (`sub_10000EF70` at `0x10000ef70`)**:
  `SCPreferencesCreate(nullptr, CFSTR("OSThermalStatus"), CFSTR("OSThermalStatus.plist"))` (standard `SCPreferences` persistent store in `/Library/Preferences/SystemConfiguration/OSThermalStatus.plist`, inferred from `SCPreferencesCreate` `prefsID`). Live-reloaded via `SCPreferencesSetCallback` (`sub_10000FB08`).
- **Boot-Args (`sub_10000E288` at `0x10000e288` & `sub_10000E574` at `0x10000e574`)**:
  Reads `sysctlbyname("kern.bootargs", ...)`. If `"default_tgraph_disabled"` is present **or** `MGCopyAnswer("InternalBuild")` (`sub_10000B1B4`) is `0`, `tGraphLogFile` is removed and `/var/log/tgraph.csv` logging is disabled; otherwise on internal builds it sets `tGraphLogFile = "/var/log/tgraph.csv"`, `tGraphLogFilePersistentlyEnabled = true`, `forceSkipInfoOnlySensors = true`.
- **Override & Debug Keys in `OSThermalStatus.plist`**:
  - **`sub_10000E574` (`0x10000e574`)**: strips non-persistent overrides on startup unless their `<Key>PersistentlyEnabled` (`*PersistentlyEnabled`) boolean is `kCFBooleanTrue`:
    `OSThermalNotificationLoggingEnabled` (+ `OSThermalNotificationLoggingEnabledPersistentlyEnabled`), `tGraphLogFile` (+ `tGraphLogFilePersistentlyEnabled`), `tGraphTestCaseNumber`, `tGraphTestCaseName`, `forceSkipInfoOnlySensors`.
  - **`sub_10000E96C` (`0x10000e96c`)**: reads `OSThermalNotificationLoggingEnabled`, `tGraphTestCaseNumber`, `tGraphTestCaseName`, `thermalUseRawValues`, `setExpectedSensorMask` (+ `setExpectedSensorMaskPersistentlyEnabled`), `getCurrentSensorSet` -> writes `expectedSensorMaskValue`.
  - **`-[ThermalManager updatePrefs::]` (`0x10000d2a0`) -> `checkForLifetimeServoOverride:key:` (`0x10000d3d0`) -> `-[LifetimeServoController overrideParam:value:]` (`0x100006944`)**:
    Reads integer overrides (requiring `<Key>_PersistentlyEnabled = true` in `OSThermalStatus.plist` to survive daemon restart):
    - `LifetimeServoStateSaveIntervalMinutes`
    - `LifetimeServoDieTempMaxMax` (overrides `tempMax` in `updateForTempMax:tempAverage:`)
    - `LifetimeServoDieTempMaxAverage` (overrides `tempAverage`)
    - `LifetimeServoDieTempTarget` (overrides **both** `_dieTempTargetCPU` and `_dieTempTargetGPU` before writing `ApplePMP`/`AppleDieTempController` and `AGXAccelerator`!)
    - `LifetimeServoIntegratorState_{E,P,G}` (`overrideIS:`)
    - `LifetimeServoInstantaneousAF_{E,P,G}` (`overrideAFi:`)
