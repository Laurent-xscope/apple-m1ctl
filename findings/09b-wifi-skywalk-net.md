# Wi-Fi (`AppleBCMWLANCore` / `IO80211Family`), AWDL (`airportd` / `wifip2pd`), & Skywalk / TCP Network Latency Reverse Engineering Report

- **Platform / Build Target**: macOS `15.7.4` (`24G517`), Darwin `24.6.0` (`RELEASE_ARM64_T8103`)
- **Analyzed Binaries & Provenance**:
  - **`com.apple.driver.AppleBCMWLANCore`** (`/Users/blessed/RE/m1-power-re/_tmp/sub2/com.apple.driver.AppleBCMWLANCore`)
    - Base VA: `0xfffffe00072fdb00` | MD5: `12960d2094d0b734d60b020fae41c444` | SHA-256: `ac602f72aec38795f70e2cb0cb77caf6725c32e6fbed9c4345b390d7f047bb15`
  - **`com.apple.iokit.IO80211Family`** (`/Users/blessed/RE/m1-power-re/_tmp/sub2/com.apple.iokit.IO80211Family`)
    - Base VA: `0xfffffe000779ebc0` | MD5: `d5c7b6c66bbaca17ccee08f8fb0de202` | SHA-256: `30c59b8cc71ac42c6d54906021da46088b59fb919934d3bcad63ab3b5c5434bd`
  - **`com.apple.iokit.IOSkywalkFamily`** (`/Users/blessed/RE/m1-power-re/_tmp/sub2/com.apple.iokit.IOSkywalkFamily`)
    - Base VA: `0xfffffe000796dd60` (`__text`: `0xfffffe000b16c3e0..0xfffffe000b1accb0`) | MD5: `d405aed9e40018b4fc40fe8766ce7649` | SHA-256: `caa62771fdd2f2a06de385ed4612e36ad9191bf98849d875df259b6dad3aa1e1`
  - **`airportd.arm64e`** (`/Users/blessed/RE/m1-power-re/_tmp/sub2/airportd.arm64e`)
    - Base VA: `0x100000000` (filesize `0x19f5f0`) | MD5: `11fa34aa2775f707872913e26e6a38d4` | SHA-256: `4f9df144a495f04769cd9334d46fdcbcdc1631e10834075a712c46d01942ebcc`
  - **`wifip2pd`** (copied from `/usr/libexec/wifip2pd` to `_tmp/sub2/wifip2pd`)
    - Base VA: `0x100000000` (filesize `0xb251e0`) | MD5: `08921b3441553c986f2c931273349732` | SHA-256: `acb423bb217b868934290ebd9b0ecc1bdfac05c0c9632a82e0a08d024b1a27b1`
  - **`kernel.release.t8103`** (copied from `/System/Library/Kernels/kernel.release.t8103` to `_tmp/sub2/kernel.release.t8103`)
    - Base VA: `0xfffffe0007004000` (filesize `0xf718a0`) | MD5: `c8ff854c169f1c8bb74e715874d80f77` | SHA-256: `bca6ebfa4eb05d5497da61220f003e765f0ffa573438e8a36c8883efb55aea8e`

---

## Executive Summary

1. **All Modern `AppleBCMWLANCore` / `IO80211Family` Control Planes Are Strictly Entitlement-Gated on `RELEASE`**:
   - On `RELEASE` with SIP enabled, `com.apple.wlan.authentication` is required for `IO80211APIUserClient` (the **only** route to `gSetHandlerTable` indices `>459` and modern AWDL / PM / Game Mode / LLW / LPAS ioctls, which are zeroed out `0x0` in BSD `SIOCSA80211`'s `gSetHandlerTableLegacy`), `AppleBCMWLANCore::setProperties` (`PlatformConfig`), and `APPLE80211_IOC_CARD_SPECIFIC` (`-1` -> `WLC_SET_VAR`).
   - `root` (`euid == 0`) alone **cannot** bypass `AMFIEntitlementGetBool("com.apple.wlan.authentication")` in `IO80211Family` (`isCallingProcessEntitled` checks `AMFIEntitlementGetBool || kernel_task (proc_pid == 0)`) or in `AppleBCMWLANCore` (where `csr_check(16)==0 || csr_check(4)==0` only opens on SIP-disabled / internal configs).
2. **`awdl0` Ping Spikes & Why `ifconfig awdl0 down` Gets Re-Enabled**:
   - `IO80211AWDLPeerManager::initParamsToDefaults` schedules default `16` TU (`16.384 ms`) availability windows + `16` TU extension windows, `110 ms` PSF sync beacons, and a `1024 ms` infra-traffic monitor driving a 16-slot channel sequence onto social channels `6`, `44`, and `149`. Off-channel radio switches stall `en0` TX/RX, producing 20–80 ms RTT jitter spikes.
   - Calling `APPLE80211_IOC_AWDL_OPER_MODE = 2` (`SUSPENDED`) requires `com.apple.wlan.authentication`, arms a hard-coded **`20,000 ms` (20 s) auto-resume timer** in `IO80211Family` (`setAwdlSuspendedMode`), and is overridden by `airportd`'s `startAWDL:error:` (`Force-resuming`).
   - Running `ifconfig awdl0 down` clears `IFF_UP` only temporarily because `sharingd` (which holds `com.apple.wlan.authentication`, `com.apple.wifi.awdl`, and `com.apple.wifip2pd`) maintains discovery/traffic registrations with **`/usr/libexec/wifip2pd`** (`CoreP2P`). When `awdl0`'s link state mismatches desired AWDL-enabled state, `wifip2pd` (`sub_1003ED840`) logs `"Forcing new link state because of mismatch"` and invokes `sub_10004E824` -> `sub_10003DEF4` -> Darwin `ioctl(fd, 0x80206910 /* SIOCSIFFLAGS */, &ifr)` with `IFF_UP | IFF_RUNNING` (`0x41`), immediately bringing `awdl0` back up.
   - **Cleanest `RELEASE`-safe reversible fix**: an event-driven (`AF_ROUTE` / `RTM_IFINFO`) `root` monitor in `m1ctl` that immediately clears `IFF_UP` on `awdl0` via `SIOCSIFFLAGS` whenever `wifip2pd` brings it up (reversing cleanly via `ifconfig awdl0 up` with zero effect on `en0`).
3. **`IOSkywalkFamily` vs XNU Writable Network Sysctls**:
   - `IOSkywalkFamily` exports **no** `sysctl` OIDs; it implements the driver-to-nexus poller/ABFS/TX-submission queueing layer (including 9 `RELEASE`-active `iosk_*` boot-args).
   - `kern.skywalk.flowswitch.*` and `net.inet.tcp.*` live in **XNU (`kernel.release.t8103`)** and are all confirmed writable (`RD|WR|LOCKED|OID2`) on `RELEASE` **except `net.inet.tcp.ack_prioritize`**, which **does not exist** (`unknown oid`).
   - Only **`kern.skywalk.flowswitch.rx_agg_tcp_host=0`** (or `rx_agg_tcp=0`) and **`net.inet.tcp.delayed_ack=0`** genuinely reduce packet-delivery latency directly in software on normal paths; `gso_mtu` (latched only at FlowSwitch attach), `en0.ipfm.queue_limit` (IP fragment reassembly queue only), and `sendspace`/`recvspace` (1 MiB already) do **not** lower RTT/packet latency.

---

## 1. `AppleBCMWLANCore` & `IO80211Family`: Control Surfaces, Entitlements, Ioctls, & Power-Save

### 1.1 UserClient & Control-Plane Entitlement Gates

| Component & Entrypoint | VA | Accepted Types / Selectors | Entitlement / Gate Logic (`RELEASE`) |
|---|---|---|---|
| `AppleBCMWLANCore::newUserClient` | `0xfffffe00094c4d20` | `type == 'Wifi'` (`1466517097`) | Spawns `AppleBCMWLANUserClient`. |
| `AppleBCMWLANUserClient::initWithTask` | `0xfffffe00095bcb2c` | `sMethods` `0xfffffe0007e4ef50` (slots `0..4`, FW mem map) | Requires `com.apple.wlan.userclient`. Not a PM/ioctl knob interface. |
| `AppleBCMWLANCore::isCallingProcessEntitled` | `0xfffffe00094f5ff4` | `(a1, a2)` | When `a2==0`: `csr_check(16)==0 \|\| csr_check(4)==0` OR `AMFIEntitlementGetBool("com.apple.wlan.authentication")`. When `a2==1`: entitlement only. |
| `AppleBCMWLANCore::setProperties` | `0xfffffe00094ed690` (`0x8964` B) | Dict key `PlatformConfig` -> `0xfffffe00094c700c` / `0xfffffe00094ecc24` | Gated by `isCallingProcessEntitled(0, 0)`. 50-key allowlist (`bcom.ps.default`, `bcom.ps.realtime`, `wlan.lowlatency.enable`, `wlan.awdl.params`, `wlan.lpas-allowed`, `wlan.aoac-allowed`, `bcom.roam.*`, `wlan.tx.ring.size`, `wlan.rx.ring.size`, `wlan.dfrts`). |
| `AppleBCMWLANCore::handleCardSpecific` | `0xfffffe000953ac5c` | `APPLE80211_IOC_CARD_SPECIFIC` (`-1`) | `req_val` `1009`/`1013` unentitled log knobs, `1010` unsupported; all others gated by `isCallingProcessEntitled(0, 0)` -> `wlc_ioctl` (`0xfffffe000953bcb0`, WLC `262`/`263` `WLC_GET_VAR`/`WLC_SET_VAR`). |
| `IO80211Family::isCallingProcessEntitled` | `0xfffffe000a9908fc` | Entitlement check helper | Checks `AMFIEntitlementGetBool` OR `kernel_task` (`proc_pid == 0`, verified via `storeProcessNameAndIoctlInformation` passing return value to `proc_name(pid, buf, 255)`). |
| `IO80211SkywalkInterface::newUserClient` | `0xfffffe000a9ccb60` | `type == 0` -> `IO80211APIUserClient`; `type == 'msss'` (`0x6D737373`, role `1`) -> `mDNSOffloadUserClient` | Type `0` calls `IO80211APIUserClient::initWithTask`. |
| `IO80211APIUserClient::initWithTask` | `0xfffffe000aa42ab0` | `externalMethod` `0xfffffe000aa4425c`, 9 `sMethods` (`0xfffffe00081e6958`) | Requires `com.apple.wlan.authentication`. Slot `0` (`extRunDriverCommand`) & slot `6` (`extRunLargeBufferCommand`) -> `_runDriverCommandHelper` (`0xfffffe000aa44684`). Ioctl `376` additionally requires `com.apple.private.wifi.IO80211.get_pmk`. |
| `IO80211VirtualInterface::newUserClient` | `0xfffffe000aa20978` | `types 3/4/5` | Spawns `IO80211AsyncEventUserClient` gated by `com.apple.wifi_{infra,awdl,nan,apsta}.event_monitor`. |
| `IO80211SkywalkInterface::isCommandAllowed` / `dumpUnentitledProcesses` | — | BSD ioctl auditing | Logs unentitled BSD ioctl callers; modern ioctls are disabled in the legacy table regardless. |

**Daemon Entitlements Observed Live (`codesign -d --entitlements -`)**:
- `/usr/libexec/airportd`: `com.apple.wlan.authentication`, `com.apple.security.temporary-exception.iokit-user-client-class` (`IO80211APIUserClient`, `IOUserUserClient`), `com.apple.private.corewifi.internal`, `com.apple.private.wifid.interface.management`, `com.apple.wifip2pd`.
- `/usr/libexec/wifip2pd`: `com.apple.wlan.authentication`, `com.apple.security.iokit-user-client-class` (`IO80211APIUserClient`, `IO80211AsyncEventUserClient`, `IO80211P2PDaemonUserClient`), `com.apple.wifi_awdl.event_monitor`, `com.apple.wifi_nan.event_monitor`, `com.apple.SystemConfiguration.SCPreferences-write-access`.
- `/usr/libexec/sharingd`: `com.apple.wlan.authentication`, `com.apple.wifi.awdl`, `com.apple.wifi.set_power`, `com.apple.wifi.manager-access`, `com.apple.wifip2pd`, `com.apple.private.corewifi`.

### 1.2 `apple80211_ioctl` Dual Dispatch Tables (`SIOCSA80211` vs `IO80211APIUserClient`)

`apple80211RouteExternal` (`0xfffffe000aa6384c`) dispatches SET requests through **two distinct tables** depending on `a4`:
- **`a4 == 0` (BSD socket `SIOCSA80211` `0x802869C8` / `SIOCGA80211` `0xC02869C9`)**: routed via `IO80211SkywalkInterface::performGatedCommandIOCTL` (`0xfffffe000a9cdc68`) or `IO80211VirtualInterface::handleIoctlGated` (`0xfffffe000aa1d310`) into **`gSetHandlerTableLegacy`** (`0xfffffe00081e6ae0`, indices `1..459`) and `gGetHandlerTableLegacy` (`0xfffffe00081ddcf8`, `1..515`). **All modern AWDL (`116..167`, `217`), PM (`392`, `472`, `479`, `496`, `498`, `499`), LLW (`344`), Game Mode (`448`), and SDB (`558`) setters are `0x0` (unwired) in `gSetHandlerTableLegacy`.**
- **`a4 == 1` (`IO80211APIUserClient`)**: routed via `IO80211SkywalkInterface::performGatedCommandIOUC` (`0xfffffe000a9cd3f0`) into **`gSetHandlerTable`** (`0xfffffe00081cf178`, indices `1..561`), strictly gated by `com.apple.wlan.authentication` at UserClient open time.

| ID (Dec / Hex) | Symbol (`gAppleIoucIndexToString` `0xfffffe00081f06c8`) | `gSetHandlerTable` (IOUC) | `gSetHandlerTableLegacy` (`SIOCSA80211`) | Payload / Driver Target & Notes |
|---:|---|---|---|---|
| `-1` (`0xffffffff`) | `APPLE80211_IOC_CARD_SPECIFIC` | `handleCardSpecific` (`0xfffffe000953ac5c`) | Routed to `handleCardSpecific` | `256 B` name+buf (`wlc_ioctl` `262/263`). Requires `com.apple.wlan.authentication` (except log reqs `1009`/`1013`). |
| `5` (`0x005`) | `APPLE80211_IOC_POWERSAVE` | `0xfffffe000a97590c` | `0xfffffe000aa48c5c` | `4 B` (`req_val`). `AppleBCMWLANCore::setPOWERSAVE` (`0xfffffe0009567c08`) -> `configurePM`. |
| `19` (`0x013`) | `APPLE80211_IOC_POWER` | `0xfffffe000a975d18` | `0xfffffe000aa48f70` | Radio/interface power state. |
| `69` (`0x045`) | `APPLE80211_IOC_WOW_PARAMETERS` | Active | Active | CFDictionary (`WOW_WAKE_CONDITIONS`, `WOW_ENABLE_LPAS`). |
| `70` (`0x046`) | `APPLE80211_IOC_WOW_ENABLED` | Active | `0xfffffe000aa4a464` | `4 B` bool WoW master toggle (`airportd` `0x10002337c`). |
| `107` (`0x06b`) | `APPLE80211_IOC_ROAM` | `0xfffffe000a977244` | `0xfffffe000aa4aca8` | CFDictionary (`BSSID` 6-byte trigger). |
| `116` (`0x074`) | `APPLE80211_IOC_AWDL_SYNC_PARAMS` | `0xfffffe000a977348` | **`0x0`** | AWDL sync window/period/extension/channel params (`AppleBCMWLANProximityInterface::setAWDL_SYNC_PARAMS` `0xfffffe0009625070`). |
| `117` (`0x075`) | `APPLE80211_IOC_AWDL_SYNC_ENABLED` | `0xfffffe000a9773cc` | **`0x0`** | **`12 B`** struct. `setAWDL_SYNC_ENABLED` (`0xfffffe0009625910`) -> `doSetSyncState` (`0xfffffe000961f914`, `"awdl"`). |
| `129` (`0x081`) | `APPLE80211_IOC_AWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE` | `0xfffffe000a977940` | **`0x0`** | 16-slot AWDL channel schedule (`0xfffffe000962dcfc`). |
| `134` (`0x086`) | `APPLE80211_IOC_AWDL_SYNC_STATE` | `0xfffffe000a977b3c` | **`0x0`** | AWDL sync state (`setAwdlSyncState`). |
| `136` (`0x088`) | `APPLE80211_IOC_AWDL_PRESENCE_MODE` | `0xfffffe000a977c44` | **`0x0`** | `awdl_presencemode` (`0xfffffe000962c6b0`). |
| `162` (`0x0a2`) | `APPLE80211_IOC_AWDL_CTL` | `0xfffffe000a978158` | **`0x0`** | **`243,872 B`** control blob (`setAwdlCtl`). |
| `163` (`0x0a3`) | `APPLE80211_IOC_AWDL_SOCIAL_TIME_SLOTS` | `0xfffffe000a9782b8` | **`0x0`** | AWDL social time slots. |
| `216` (`0x0d8`) | `APPLE80211_IOC_ROAM_PROFILE` | Active | `0xfffffe000aa4b64c` | `8 B` CFDictionary ptr (`APPLE80211KEY_ROAM_PROF_{2G,5G,6G}`). |
| `217` (`0x0d9`) | `APPLE80211_IOC_AWDL_OPER_MODE` | `0xfffffe000a978cf0` | **`0x0`** | **`8 B`** struct `{u32 ver, u32 mode}`: `0=AUTO, 1=MANUAL, 2=SUSPENDED`. |
| `255` (`0x0ff`) | `APPLE80211_IOC_UCM_PROFILE` | Active | — | `8 B` CFDictionary ptr (`UCM_PROFILE_INDEX` `<10`, `airportd` `0x1000a70b0`). |
| `261` (`0x105`) | `APPLE80211_IOC_POWER_BUDGET` | `0xfffffe000a979d9c` | `0xfffffe000aa4c2d8` | `"tvpm"` power budget (`0xfffffe000956840c`). |
| `265` (`0x109`) | `APPLE80211_IOC_TCP_KEEPALIVE` | Active | — | `4 B` bool (`airportd` `_configureTCPKeepAlive` `0x1000888fc`). |
| `344` (`0x158`) | `APPLE80211_IOC_LLW_PARAMS` | `0xfffffe000a97c104` | **`0x0`** | **`44 B`** struct (`setLLWParams`, Low Latency Wi-Fi). |
| `381` (`0x17d`) | `APPLE80211_IOC_SET_RANGING_FOLLOW_MODE` | Active | — | `8 B` CFDictionary ptr (`APPLE80211KEY_RANGING_FOLLOW_MODE`). |
| `383` (`0x17f`) | `APPLE80211_IOC_SET_PROPERTY` | `0xfffffe000a97cdd8` | `0xfffffe000aa4cbfc` | Driver property injection. |
| `392` (`0x188`) | `APPLE80211_IOC_PM_MODE` | `0xfffffe000a97d188` | **`0x0`** | **`8 B`** struct. `AppleBCMWLANCore::setPM_MODE` (`0xfffffe0009557e28`) -> `configurePM` (`WLC_SET_PM` `0` or `2`). |
| `448` (`0x1c0`) | `APPLE80211_IOC_GAME_MODE_STATE` | `0xfffffe000a97ddd4` | **`0x0`** | **`4 B`** scalar (`setGAME_MODE_STATE`). |
| `469` (`0x1d5`) | Device Feature Flags | Active | — | `8 B` `CFNumberRef` (SInt64) bitmask (`airportd` `applyDeviceFeatureFlag:` `0x10002d6f8`: `QuickDPS=0x400`, `AWDL6E=0x1000`, `P2PForULLRTInfra=0x8000`, `P2P24GHzDwell=0x8000000`, etc.). |
| `472` (`0x1d8`) | `APPLE80211_IOC_BATTERY_POWERSAVE_CONFIG` | `0xfffffe000a97e720` | **`0x0`** | **`4 B`** scalar (`setBATTERY_POWERSAVE_CONFIG` `0xfffffe00095b70ac`). |
| `479` (`0x1df`) | `APPLE80211_IOC_POWER_PROFILE` | `0xfffffe000a97e928` | **`0x0`** | **`4 B`** scalar (`setPOWER_PROFILE` `0xfffffe00095b7370`). |
| `483` (`0x1e3`) | External Power State | Active | — | `8 B` `CFBooleanRef` (`kCFBooleanTrue` on AC vs `False`, `airportd` `0x100022838`). |
| `484` / `488` | APP Reporter / Call Status | Active | — | `8 B` `CFNumber` / CFDictionary (`IO80211InterfaceCallStatus`, `airportd` `configureFaceTimeState:` `0x1000b50dc`). |
| `496` (`0x1f0`) | `APPLE80211_IOC_WOW_LPAS_CONFIG` | `0xfffffe000a97f464` | **`0x0`** | **`16 B`** struct. |
| `498` (`0x1f2`) | `APPLE80211_IOC_WOW_LOW_POWER_MODE` | `0xfffffe000a97f66c` | **`0x0`** | **`4 B`** scalar. |
| `499` (`0x1f3`) | `APPLE80211_IOC_DUAL_POWER_MODE` | `0xfffffe000a97f770` | **`0x0`** | **`12 B`** struct. |
| `507` / `514` | Congestion Control / TrafficEng Params | Active | — | `8 B` `CFBoolean` / `CFNumber` (`WiFiTrafficEngManager` `0x10008e79c`, `0x10008e81c`). |
| `531` / `532` | `APPLE80211_IOC_ROAM_PARAMS` / `ROAM_ADAPTIVE_PARAMS` | `0xfffffe000a980d38` / `0xe3c` | **`0x0`** | Firmware roam threshold/backoff configuration. |
| `558` (`0x22e`) | `APPLE80211_IOC_SDB_ENABLE` | `0xfffffe000a981e20` | **`0x0`** | **`8 B`** struct (Simultaneous Dual-Band toggle). |

### 1.3 `AppleBCMWLANCore` & `airportd` Power-Save, Latency, Coalescing, & Roaming Mechanisms

1. **Broadcom Power-Save, MPC, & FRTS/DFRTS Defaults (`AppleBCMWLANCore`)**:
   - `AppleBCMWLANCore::configurePowerSave` (`0xfffffe00094e0614`): sets `"pm2_md_sleep_ext"=1`, reads `RELEASE`-active boot-arg `"wlan.feature.ps"` into `ivars+6732`, enables `"mpc"=1` (Minimum Power Consumption), `"bcn_li_bcn"=1`, `"pm2_radio_shutoff_dly"=10`, `"pm2_bcn_sleep_ret"=120`, `"sleep_between_ps_resend"=1`, and calls `configureUnAssocFRTS` (`0xfffffe00094a15f4`, `"mpc_threshold"=20`).
   - `set_mpc_state` (`0xfffffe00094dc950`) / `restore_mpc_state` (`0xfffffe00094dcc3c`) toggle firmware `"mpc"`.
   - `AppleBCMWLANNetAdapter::configurePM` (`0xfffffe000944c5c4`, driven by `setPOWERSAVE` `0xfffffe0009567c08` and `setPM_MODE` `0xfffffe0009557e28`) programs Broadcom WLC ioctl `0x56` (`86` = `WLC_SET_PM`, values `0` CAM / awake vs `2` Fast-PS).
   - `AppleBCMWLANPowerStateAdapter` manages Deep Sleep / Fast Return To Sleep: `configureDataSOI` (`0xfffffe00095ea444`), `disableDFRTSAndSetFRTS` (`0xfffffe00095ea50c`, `"pm2_sleep_ret"`), `configureDFRTSLogicAnd` (`0xfffffe00095ea628`, `"pm2_sleep_ret_ext"`), `configureBeaconFRTS` (`0xfffffe00095e9e68`, `"pm2_bcn_sleep_ret"`).
   - `AppleBCMWLANPowerManager` governs `"ops_cfg"` (`configureOpportunisticPowerSave` `0xfffffe000949f16c`), `"nap_enable"` (`configureDigitalNapPowerSave` `0xfffffe000949f414`), `configurePowerSaveForAWDL` (`0xfffffe000949eaf0`), and `setBatterySaveModeConfiguration` (`0xfffffe000949bbd4`).
   - **LPAS / WoW**: `configureLPASMode` (`0xfffffe000958af98`, `"lpas"`), `configureLPASEntry` (`0xfffffe0009589e44`), `configureWoWEntry` (`0xfffffe000958a2b4`). In `airportd` (`sub_100022838`), boot-args `wifi_min_lpas_battery_override`, `wifi_lpas_override`, `wifi_wow_override` override WoW & `WOW_ENABLE_LPAS`, and `airportd` programs ioctl `70` (`WOW_ENABLED`), `69` (`WOW_PARAMETERS`), and `483` (external power state boolean).
   - **`airportd` AC/Battery `psCallback` (`sub_100085A60` at `0x100085a60`) Anomaly**: When `IOPSGetTimeRemainingEstimate()` transitions between AC (`-2`) and Battery, `psCallback` updates the log string (`"disabled"` vs `"max throughput"` at `0x100085c9c..0x100085ca4`), **but sets `valuePtr = 7` unconditionally before the loop (`0x100085c5c: MOV W8, #7`)** and passes `7` to `Apple80211Set(dev, 5, 0, &valuePtr, 4)` (`APPLE80211_IOC_POWERSAVE`) on both AC and Battery! The genuine AC vs Battery differentiation in `airportd` instead comes from:
     1. Ioctl `483` (`sub_100022838`: `kCFBooleanTrue` vs `False` for external power state), and
     2. `updateRoamingProfileConfiguration` (`0x10009b890` -> ioctl `216`), which switches the roam profile on AC vs Battery.

2. **Real-Time Mode, PCIe PTM, TX/RX Coalescing, & Roam Thresholds**:
   - **Real-time & PCIe PTM**: `setWCL_REAL_TIME_MODE` (`0xfffffe00095b3fe4`) toggles `setRealTimeMode` (`0xfffffe0009448d0c`) / `setDefaultMode` (`0xfffffe00094489fc`). `setPTMMode` (`0xfffffe00094d1c54`) configures `"ptm_active"` / `"bus:ptm"`. `setRxLatPrioEnabBitmap` (`0xfffffe00094ea588`) and `changeAggregationPerEDCATID` (`0xfffffe00095b2100`) prioritize low-latency TIDs / A-MPDU aggregation.
   - **Coalescing & Rings**: `requestQueueSizeAndTimeout` (`0xfffffe00094ae9c4`) parses `"wlan.coalesce.qsize"` and `"wlan.coalesce.timeout"`; `fetchAndUpdateRingParameters` (`0xfffffe00094c7458`, ring sizes) is gated on dev-fused / internal CSR checks.
   - **Roaming Profiles**: In `AppleBCMWLANRoamAdapter` (`setROAM_PROFILE_CONFIG` `0xfffffe00094534fc`, `setRoamingProfileV6` `0xfffffe0009452e30`, `setRoamLock` `0xfffffe0009455d4c` `"roam_off"`). In `airportd`:
     - `CWXPCInterfaceContext::__updateRoamingProfileConfigurationWithInterface:` (`0x10009b890`): if `awdlRealTimeInProgress`, selects profile `1` (`__defaultDisabledRoamingProfile_*`, `0x1000e7aec`: `ROAM_PROF_ROAM_TRIGGER = -120 dBm`, `RSSI_LOWER = -128 dBm`, `ROAM_DELTA = 50 dB` (`0x100170c60`), `FULLSCAN_PERIOD = 3000`, `INIT_SCAN_PERIOD = 600`, `MAX_SCAN_PERIOD = 60000`, `ROAM_FLAGS = 0` — effectively suppressing background roam scans during real-time AWDL!).
     - On AC power (`IOPSGetTimeRemainingEstimate() == -2`), `airportd` selects profile `5` / `10` (`__defaultACPowerRoamingProfile_2GHz` `0x1000ec454`, `_5GHz` `0x1000ec804`: `ROAM_PROF_ROAM_TRIGGER = -75 dBm`, `ROAM_DELTA = 16 dB`, `FULLSCAN_PERIOD = 120`, `INIT_SCAN_PERIOD = 20`, `MAX_SCAN_PERIOD = 90`, `ROAM_FLAGS = 98/96`).

---

## 2. `awdl0` Ping-Spike Root Cause & The `sharingd` -> `wifip2pd` -> `airportd` Re-enable Loop

### 2.1 Why `awdl0` Causes 20–80 ms Wi-Fi Ping Spikes

In `IO80211Family`, `IO80211AWDLPeerManager::initParamsToDefaults` (`0xfffffe000a8a7864`, loading constants at `xmmword_FFFFFE00077A17A0`) and `getAwdlSyncParams` (`0xfffffe000a8fe460`) establish AWDL's default TDM schedule:
- **Availability Window (AW) period**: `16` TU (`16.384 ms`)
- **AW length**: `16` TU (`16.384 ms`)
- **Extension length**: `16` TU (`16.384 ms`)
- **PSF synchronization frame period**: `110 ms`
- **Channel sequence**: 16 slots (`+32804 = 16`), cycling onto social channels **`6`** (2.4 GHz), **`44`** (5 GHz), and **`149`** (`0x95`, 5 GHz).
- **Infra monitor timer**: `monitorInfraTraffic` (`0xfffffe000a8a5ee8`) ticks every `1024 ms`; `awdlDutyCycle` (`0xfffffe000a8cf4e4`) aggregates off-infra time slots across the 16-slot schedule.

Whenever `awdl0` is active alongside `en0` on a different channel, the Broadcom single/shared RF chain (or time-sliced front end) hops off `en0`'s infrastructure channel for AW windows, 16-TU extensions, PSF sync frames, and social-channel discovery sweeps. In-flight infra frames queue in firmware/driver TX rings during off-channel intervals, causing periodic **20–80 ms ICMP/UDP RTT spikes** on `en0` even when no AirDrop transfer is visible.

### 2.2 Why Kernel AWDL Suspend (`AWDL_OPER_MODE = 2`) Self-Expires

In `IO80211AWDLPeerManager`:
1. `setAwdlOperatingMode` (`0xfffffe000a8fe0c0`) only exposes `0=AUTO, 1=MANUAL, 2=SUSPENDED` through **`IO80211APIUserClient` (`gSetHandlerTable[217]` = `0xfffffe000a978cf0`, requiring `com.apple.wlan.authentication`)**.
2. `setAwdlSuspendedMode` (`0xfffffe000a8c43f8`) calls `enterQuietMode` (`0xfffffe000a8d27f4`, sending ioctl `117` sync=`0`, disarming infra monitor timer, calling `IO80211InfraInterface::notifyAWDLStateChange(false)`), **and arms a hard-coded `20000 ms` (20 s) kernel timer** to `handleSuspendTimer` (`0xfffffe000a8a2990`) -> `exitAwdlSuspendedMode` (`0xfffffe000a8c564c`).
3. Inside `airportd`:
   - `-[CWXPCInterfaceContext __suspendAWDLWithReason:]` (`0x100093224`) similarly wraps `[AWDLServiceDiscoveryManager suspendAWDLWithError:]` (`0x100092e6c`) in short `dispatch_after` expiry timers (`10.0s` for reasons `1,2,3,5`, `20.0s` for `7,9`, `40.0s` for `8`, no-op for `4,6`).
   - `-[CWXPCInterfaceContext startAWDL:error:]` (`0x1000955a0`) explicitly checks `if ([v9 awdlOperatingMode] == 2)` -> logs `"AWDL currently in suspended mode. Force-resuming for AWDL assisted discovery after disassociating from infra."` and calls `resumeAWDLWithError:`.

### 2.3 Why `ifconfig awdl0 down` Gets Re-Enabled (`sharingd` / `wifip2pd` / `airportd`)

```
[sharingd] (entitled: com.apple.wlan.authentication, com.apple.wifi.awdl, com.apple.wifip2pd)
   │  SDAutoUnlockWiFiManager / SDAirDropAWDLSingleBandManager / NearbyInfo / AirPlay
   │  holds active AWDLTrafficRegistrationConfiguration / discovery assertions
   ▼ (XPC -> com.apple.wifip2pd)
[wifip2pd] (/usr/libexec/wifip2pd, CoreP2P, entitled: com.apple.wlan.authentication, IO80211APIUserClient)
   │  sub_1003F6B50 / sub_1003FC3C0 -> sub_1003ED840:
   │    • calls sub_10029A66C(self, 1) (asserts AWDL enabled)
   │    • compares desired vs actual awdl0 link state:
   │      logs "Forcing new link state because of mismatch"
   │    • calls sub_1000587A0 -> sub_10004E824 -> sub_10003DEF4:
   │      1. getifaddrs() finds awdl0 (AF_LINK, sa_family == 18)
   │      2. flags = (ifa_flags & 0xFFBE) | 0x41  (sets IFF_UP | IFF_RUNNING)
   │      3. Darwin ioctl(sock, 0x80206910 /* SIOCSIFFLAGS */, &ifreq)
   │    • checks IPv6 link-local addresses:
   │      logs "Forcing new IPv6 addresses because of mismatch" -> restores v6
   │    • sub_1003F58AC calls -[... setAWDLEnabled:1] (idle watchdog = 300s in sub_100406490)
   ▼ (WiFiP2PAWDLStateMonitor + CWXPCSubsystem)
[airportd] (0x100080ad0 -> 0x1000811a8 -> 0x100081424)
   │  receives WiFiP2PAWDLState.isEnabled() -> dispatches CWRequest(type=27) -> awdlStarted:
   ▼
[IO80211VirtualInterface::setInterfaceEnable -> AppleBCMWLANProximityInterface::setInterfaceEnable (0xfffffe0009634a90)]
   └─► awdl0 radio windows resume on channels 6 / 44 / 149 -> 20–80 ms en0 spikes return!
```

### 2.4 Cleanest `RELEASE`-Safe Reversible Mechanism (Without Breaking `en0`)

| Candidate Lever | `RELEASE` Feasibility (SIP On) | Persistence vs Self-Reset | Side Effects on `en0` | Verdict |
|---|---|---|---|---|
| `IO80211APIUserClient` `AWDL_OPER_MODE=2` / `AWDL_SYNC_ENABLED=0` | **Blocked** (requires `com.apple.wlan.authentication`) | Self-expires after **`20 s`** (`handleSuspendTimer`) | None | Not usable unentitled; self-reverts every 20s |
| `AppleBCMWLANCore::setProperties` (`wlan.awdl.params`) | **Blocked** (requires `com.apple.wlan.authentication`) | Overwritten by `airportd`/`wifip2pd` | None | Not usable on `RELEASE` |
| One-shot `sudo ifconfig awdl0 down` | Works as `root` (`SIOCSIFFLAGS`) | Reverted within seconds by `wifip2pd` (`sub_1003ED840`) | None | Fails under active `sharingd` assertions |
| **`m1ctl` `PF_ROUTE` (`AF_ROUTE` `RTM_IFINFO`) `IFF_UP` Watcher on `awdl0`** | **100% `RELEASE`-Safe (`root` only)** | **Continuous / zero-polling**: reacts immediately when `wifip2pd` sets `IFF_UP` and clears `IFF_UP` via `ioctl(SIOCSIFFLAGS)` (`0x80206910`) | **Zero impact on `en0`** (`en0` is separate `IO80211SkywalkInterface` / `Infra` role; `awdl0` is virtual interface role `6`) | **Recommended primary lever**. Instant revert: stop watcher + `ifconfig awdl0 up`. Breaks AirDrop/Handoff/Sidecar/Watch-Unlock while active. |

---

## 3. `IOSkywalkFamily` & XNU Writable Network Sysctls

### 3.1 `IOSkywalkFamily` Scope Clarification & Driver-Side Latency Plane

Exhaustive inspection of `com.apple.iokit.IOSkywalkFamily` (`2,190` named functions, `319` strings, `500` imports) proves **`IOSkywalkFamily` registers ZERO `sysctl` OIDs** (`sysctl_register_oid` is not imported or called). `kern.skywalk.flowswitch.*` and `net.inet.tcp.*` live entirely in **XNU (`kernel.release.t8103`)**.

Instead, `IOSkywalkFamily` owns the **driver-to-nexus doorbell, polling, ABFS queue-limit, and TX submission batching plane**:
- **`IOSkywalkNexusDomainProvider` (`0xfffffe000b170a68`)** parses **9 `RELEASE`-active `PE_parse_boot_argn` `iosk_*` boot-args** (defaults in `__data` at `0xfffffe000c42b3c0..0xfffffe000c42b4bc`):
  - `iosk_debug`, `iosk_doorbell_limit` (`0`), `iosk_poll_interval` (`0`), `iosk_abfs_enable` (`0`), `iosk_abfs_min_limit` (`2048`), `iosk_abfs_hysteresis_time` (`1000` ms), `iosk_tx_sub_pkt_threshold` (`112`), `iosk_tx_sub_timeout` (`500`), `iosk_bt_fix_enable` (`1`).
- **`IOSkywalkPacketPoller`**: `setPollerParameters` (`0xfffffe000b18f988`) & `poll_tbl` (`0xfffffe00079702f0`, 6 speed tiers: `10M -> 1000us [2,8]`, `100M -> 1000us [10,40]`, `1G -> 1000us [10,40]`, `10G -> 600us [10,40]`, `25G -> 240us [10,40]`, `40G -> 160us [10,40]`); `pollerEngine` (`0xfffffe000b1abaa4`) uses `(3 * avg + cur) >> 2`.
- **`IOSkywalkPacketQueue`**: `initABFS` (`0xfffffe000b180ca0`) / `packetCompletion` (`0xfffffe000b180e24`) applies adaptive queue-limit backoff/growth with `1000 * 1_000_000` ns hysteresis when `iosk_abfs_enable=1`.
- **`IOUserNetworkTxSubmissionQueue::initWithPool` (`0xfffffe000b194568`)**: configures TX submission batching threshold (`112` packets) and purge timer timeout (`500`).

### 3.2 XNU `kern.skywalk.flowswitch.*` & `net.inet.tcp.*` Decompiled Verification

All OID metadata flags below were verified directly via `CTL_SYSCTL` (`[0,4]` `oidfmt`) on the live `24.6.0 RELEASE_ARM64_T8103` host AND cross-checked against `kernel.release.t8103` (`struct sysctl_oid` definitions and consumer functions):

| Sysctl OID | Live Default (`RELEASE`) | `oidfmt` Flags | Kernel Variable & Handler VAs | Verified Kernel Behavior & Latency vs Throughput Proof |
|---|---|---|---|---|
| `kern.skywalk.flowswitch.rx_agg_tcp` | `16384` | `IU` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c41a8c`, `sysctl_handle_int` (`0xfffffe000789be74`) | **Dynamic per-flow**. `sub_FFFFFE00075A35B8` (`_dlil_get_flowswitch_buffer_size`) allocates 16 KiB RX buffers when `!=0`; `flow_agg.c` (`sub_FFFFFE0007996CA4` `0xfffffe0007996ca4`) caps coalesced TCP payload at `min(rx_agg_tcp, 0xFFFF)` (`v9 + v8 > v6`). Setting **`= 0`** stops software FlowSwitch RX TCP coalescing (LRO) -> **reduces jitter/batching delay**, trades slightly higher per-packet CPU overhead. Default `16384` optimizes **throughput/CPU**. |
| `kern.skywalk.flowswitch.rx_agg_tcp_host` | `2` (`auto`) | `IU` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c41a88`, `sysctl_handle_int` (`0xfffffe000789be74`) | **Dynamic per-packet (`dlil.c` `sub_FFFFFE00079947AC` `0xfffffe00079947ac`)**. `0=off` (bypasses `flow_rx_agg_tcp` -> `sub_FFFFFE000797B28C`), `1=on`, `2=auto` (aggregates only when `nas_ipf_add_count <= nas_ipf_add_os_count` & no custom IP filter `*(ifp+896)==0`). Setting **`= 0`** disables FlowSwitch host-stack TCP RX coalescing cleanly without resizing buffers. |
| `kern.skywalk.flowswitch.gso_mtu` | `16384` | `IU` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c41a3c`, `sysctl_handle_int` (`0xfffffe000789be74`) | **Throughput-only & Attach-time only (`sub_FFFFFE0007976A78` `0xfffffe0007976a78`)**. Read when FlowSwitch attaches to an interface (if no HW TSO `*(v33+1112)+1218 & 0x60`, sets software GSO mode `2` with `gso_mtu` if `0 < gso_mtu <= tx_mtu`). Writing it at runtime **does not update already-attached `en0`** and does **not** reduce small-packet TX latency. |
| `kern.skywalk.flowswitch.en0.ipfm.queue_limit` | `1024` (`awdl0=1024`, `en3/en4=192`) | `IU` `0xc0c00002` (`RD\|WR\|LOCKED\|OID2`) | Dynamically registered at `v6+216` in `sub_FFFFFE0007983C80` (`0xfffffe0007983c80`) | **IP Fragmentation Manager (`ipfm`) only (`sub_FFFFFE00079840EC` `0xfffffe00079840ec`)**. Only caps queued fragmented IP packets (`min(frag_limit >> 1, 1024)`); prunes half of pending fragments when exceeded. **Zero effect** on normal unfragmented MTU packets. |
| `net.inet.tcp.delayed_ack` | `3` | `I` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c3abfc`, handler `0xfffffe00076c2264` (also mirrors to Skywalk/user-TCP block `qword_FFFFFE0007CD7220+0x24`) | **True latency knob (`sub_FFFFFE000773E080` `0xfffffe000773e080`)**. `3` = adaptive stretch-ACK (`dword_FFFFFE0007C3AC98=1`, `tcp_delack_segs=8`, stretches ACKs up to `min(v4, 0xFFFF<<rcv_scale)/4`), `1/2` = classic delayed ACK, **`0` = immediate ACK (`return 0`)**. Eliminates delayed-ACK timer stalls on interactive/small-write TCP streams at the cost of extra ACK packets. |
| `net.inet.tcp.ack_prioritize` | **N/A (`unknown oid`)** | Does not exist | 0 OID matches & 0 string matches in `kernel.release.t8103` | **Myth / obsolete knob**: Absent on Darwin `24.6.0` / macOS `15.7.4`. Do not invoke. |
| `net.inet.tcp.sendspace` / `recvspace` | `1048576` / `1048576` | `IU` `0xc1e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c3b1c0`/`4` (static `370688`/`556032`), handler `0xfffffe000773c694` (`< sb_max`) | **Throughput / BDP sizing only** (live auto-tuning `doautorcvbuf=1`, `autorcvbufmax=16777216`, `autosndbufmax=16777216` already active). Default `1 MiB` already exceeds typical Wi-Fi BDP; raising it risks socket-layer bufferbloat rather than lowering RTT. |
| `net.inet.tcp.l4s` | `0` | `I` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007ca5d84`, handler `0xfffffe00076c2264` (`+0x150`) | **Conditional latency knob (`sub_FFFFFE00077229A0` `0xfffffe00077229a0`)**. `1` forces Accurate-ECN / Prague L4S negotiation (`[tp+376]=2`, `[tp+380]=2`). Only reduces queuing delay across L4S-capable DualQ/CE routers/APs; neutral/no-op on standard RED/FIFO routers. |
| `net.inet.tcp.ecn_initiate_out` / `ecn_negotiate_in` | `1` / `1` | `IU` `0xc0e00002` (`RD\|WR\|LOCKED\|OID2`) | `0xfffffe0007c3aafc`/`b00`, handler `0xfffffe0007722760` | **Already optimal (`1`) on `15.7.4`**. Setting `>=2` walks all `ifnet` structs (`qword_FFFFFE0007C3C040`) and flips per-interface ECN/L4S heuristic bit `0x1000000` (`ifp+192`). |

---

## 4. Actionable `m1ctl` Levers Matrix (`RELEASE`-Verified)

| Lever / Recipe | Exact Mechanism & Verified VAs | Command / Implementation | Gate / Privilege | Effect (Latency vs Throughput vs Power) | Reversibility |
|---|---|---|---|---|---|
| **1. `awdl0` `PF_ROUTE` `IFF_UP` Suppressor** (`m1ctl wifi no-awdl`) | Counteracts `wifip2pd` (`sub_1003ED840` -> `sub_10004E824` `SIOCSIFFLAGS` `0x80206910`) driven by `sharingd`; keeps Broadcom radio on `en0` channel instead of hopping to `6/44/149` every `16 TU` / `110 ms`. | Open `PF_ROUTE` raw socket (`AF_ROUTE`), filter `RTM_IFINFO` for `awdl0` (`ifi_flags & IFF_UP`), issue `ioctl(SIOCSIFFLAGS)` clearing `IFF_UP` (`0x1`). Fallback immediate CLI: `sudo ifconfig awdl0 down`. | **`root` (`RELEASE`, SIP ON)** | **Latency: HIGH WIN** (eliminates 20–80 ms AWDL off-channel RTT spikes on `en0`). **Power**: slight idle saving. Temporarily disables AirDrop/Handoff/Sidecar/Watch-Unlock. | **Instant**: stop helper + `sudo ifconfig awdl0 up` |
| **2. Disable Host-Path FlowSwitch TCP RX Coalescing** | `sub_FFFFFE00079947AC` (`0xfffffe00079947ac`): setting `rx_agg_tcp_host=0` skips `flow_rx_agg_tcp` immediately per packet for host kernel TCP sockets. | `sudo sysctl -w kern.skywalk.flowswitch.rx_agg_tcp_host=0` (or `rx_agg_tcp=0` globally via `sub_FFFFFE0007996CA4`) | **`root` (`RELEASE`)** | **Latency: LOW-MOD WIN** (removes software RX LRO coalescing hold-back/jitter on interactive TCP streams; slightly higher RX CPU). | **Instant**: `sudo sysctl -w kern.skywalk.flowswitch.rx_agg_tcp_host=2` (and `rx_agg_tcp=16384`) |
| **3. Disable TCP Delayed / Stretch ACK** | `sub_FFFFFE000773E080` (`0xfffffe000773e080`): `delayed_ack=0` sends immediate ACKs instead of stretching across up to `8` segs / delayed-ACK timer. | `sudo sysctl -w net.inet.tcp.delayed_ack=0` | **`root` (`RELEASE`)** | **Latency: MOD WIN** on interactive / request-response TCP without `TCP_NODELAY`; adds ~1 pure ACK per small packet (negligible on Wi-Fi/GbE). | **Instant**: `sudo sysctl -w net.inet.tcp.delayed_ack=3` |
| **4. Enable L4S (AccECN / Prague) on L4S Paths** | `sub_FFFFFE00077229A0` (`0xfffffe00077229a0`): `l4s=1` enables ECN++/AccECN (`[tp+376]=2`, `[tp+380]=2`). | `sudo sysctl -w net.inet.tcp.l4s=1` | **`root` (`RELEASE`)** | **Latency: CONDITIONAL WIN** only if bottleneck router/ISP marks CE via L4S DualQ; no-op elsewhere. (`ecn_initiate_out=1`, `ecn_negotiate_in=1` already active). | **Instant**: `sudo sysctl -w net.inet.tcp.l4s=0` |
| **5. `IOSkywalkFamily` Boot-Arg Tuning (`iosk_*`)** | `IOSkywalkNexusDomainProvider` (`0xfffffe000b170a68`): 9 `RELEASE`-active `PE_parse_boot_argn` hooks (`iosk_poll_interval`, `iosk_tx_sub_pkt_threshold=112`, `iosk_tx_sub_timeout=500`, `iosk_abfs_enable=0`). | NVRAM `boot-args` (e.g., testing `iosk_tx_sub_pkt_threshold=16` / `iosk_tx_sub_timeout=100` on `IOSkywalkFamily` driver queues). | **Reboot + `boot-args` (requires Recovery `nvram` on Apple Silicon)** | **Latency (experimental)**: lowers driver TX submission batching threshold (`112` -> smaller) and timer timeout (`500`). | Remove from `boot-args` + reboot |
| **6. Do NOT Use / Dead or Misleading Knobs** | Verified in `kernel.release.t8103` & `IO80211Family` | `net.inet.tcp.ack_prioritize` (`unknown oid`), `gso_mtu` (attach-time throughput), `en0.ipfm.queue_limit` (IP frag queue), `sendspace`/`recvspace` (1 MiB BDP), `SIOCSA80211` for `217/344/392/448` (`0x0` in `gSetHandlerTableLegacy`), `IO80211APIUserClient` / `setProperties("PlatformConfig")` (blocked by `com.apple.wlan.authentication`) | N/A | Zero latency gain or blocked/non-existent on `RELEASE`. | N/A |
