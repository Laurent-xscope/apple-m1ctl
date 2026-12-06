# `m1ctl` — Apple Silicon Power, Thermal, Clock & Scheduler Control (`v1.8.0`)

`m1ctl` is a zero-dependency C11 userspace CLI + interactive TUI for Apple Silicon Macs (`M1` through `M4`, Base / Pro / Max / Ultra, laptops and desktops). It dynamically discovers your machine's `IODeviceTree` DVFS tables, `ApplePMGR` clock domains, `AppleCLPC` package power limits, `ApplePMP` domains, `AppleSMC` sensors/fans, and `AGX` GPU state via native IOKit, `IOReport`, and `sysctl` — no kernel extensions or external libraries required.

## Highlights in v1.8.0

- **Stackable Extra Tweaks (`m1ctl extra <status|on|off|ui|net|purge>`) & Memory Purge (`m1ctl mem purge`)**: Independent tuning controls that stack cleanly alongside any active profile (`ultra` / `high` / `medium` / `default` / `battery`) using three empirically verified levers:
  1. **Compositor Turbo (`ui`)**: Toggles Accessibility `reduceTransparency` (`com.apple.universalaccess`) to skip `SkyLight` / `WindowServer` Metal Gaussian backdrop blurs and `MPSImage*` desktop-effects passes, and when `com.apple.private.CoreGraphics.debugging` is permitted (`m1ctl-ent`), applies `SLSSetDebugOptions` to disable global window shadows (`0x4000`), server blur passes, and aggressive CA surface retention.
  2. **Low-Latency Net (`net`)**: Sets `kern.skywalk.flowswitch.rx_agg_tcp_host=0` (disables FlowSwitch host-stack TCP RX coalescing) and `net.inet.tcp.delayed_ack=0` (immediate TCP ACKs without delayed/stretch-ACK stalls).
  3. **RAM & Idle VRAM Purge (`purge` / `m1ctl mem purge`)**: Combines root syscall `#455` (`_vfs_purge` clean UBC file-cache & VM pager reclaim) with `AGX` `s_purge_all_vid_memory` (IOKit selector `2`) to purge idle GPU VRAM.
- **TUI `EXTRA TWEAKS`, Scrolling Viewport & Telemetry (`m1ctl tui`)**: Adds a dedicated `EXTRA TWEAKS` section right after `PROFILES`, displays a compact `Extra:[UI]`, `Extra:[NET]`, or `Extra:[UI+NET]` badge in the header, reports `Extra Tweaks` (`ui`, `sls`, `net`, `rx_agg`, `delack`, `free_ram`) in Tab 4 (`PMP & Sysctls`), and adds Dashboard viewport scrolling so all controls remain accessible on 30-row and smaller terminals.
- **Network Sysctl Audit**: `scripts/audit_power_knobs.sh` now also audits `kern.skywalk.flowswitch.rx_agg_tcp_host` and `net.inet.tcp.delayed_ack`.

## Highlights in v1.7.0

- **`profile ultra` (AC-Locked Sprint Mode)**: Builds on `profile high` with 7 coordinated sprint levers (including a `105 °C` thermal ceiling target, burst power/scheduler tuning, and extended XNU/APFS controls). Requires AC power (**AC-only lock**; blocked when running on battery) and performs an **instant unplug downgrade to `profile high`** if AC power is disconnected.
- **Process & Command Boosting (`boost`)**: `sudo m1ctl boost [--ultra] [--pid <pid> | <cmd>]` applies burst tuning scoped to an existing `--pid <pid>` or a wrapped `<cmd>` (with optional `--ultra` sprint mode when on AC).
- **Rainbow Ultra TUI & Extended Telemetry**: `m1ctl tui` adds `Profile: Ultra (Max Burst + 105C + AC Lock)` at the top of the Dashboard and renders both the row (including `[ACTIVE]`) and header `Profile:ULTRA` badge with animated rainbow ANSI cycling, displays clear AC/battery status (`BYPASSED (AC)` / `NORMAL (AC)` / `ON BATTERY`), and surfaces `cluster_pd` (`kern.suspend_cluster_powerdown`) in Tab 4 (`PMP & Sysctls`).
- **Expanded Power-Knob Audit**: `scripts/audit_power_knobs.sh` now also audits `kern.suspend_cluster_powerdown` and `vfs.generic.apfs.unwritten_freeze_threshold`.

## Highlights in v1.6.0

- **Universal Apple Silicon Topology Discovery**: Dynamically reads `IODeviceTree` (`perf-domains`, `voltage-states*-sram`), multi-die `ApplePMGR` services, `hw.memsize`-scaled GPU wired limits, `~pkg-avg-max-power`-scaled CLPC targets, `builtin-battery` detection, and active cooling fans (`FNum` / `ApplePMPThermal`).
- **AGX GPU Control (`gpu`)**: Live `AGXAccelerator` utilization & VRAM telemetry, `gpu purge` (idle VRAM purge), `gpu pstate <max|default>` (`AGXDeviceUserClient` Sel 269 via `com.apple.developer.metal.performance-state-assertion`, held by keepalive during `profile high`), and `gpu wired <MB|auto>`.
- **Active Cooling Fan Control (`fan`)**: Read fan RPMs and set `fan auto` or `fan <rpm>` via `AppleSMC` (`F<n>Md` / `F<n>Tg`) on actively cooled Macs.
- **CLPC Task-Group Limits (`clpc tg-list` / `tg-limit`)**: Inspect and manage `AppleCLPC` task-group power limits.
- **XNU / APFS Low-Latency Levers**: Tunes `kern.ulock_adaptive_spin_usecs`, `kern.wq_stalled_window_usecs`, `kern.wq_reduce_pool_window_usecs`, `kern.ipc.throttle_best_effort`, and `vfs.generic.apfs.oc_dirty_threshold` in `profile high` / `medium` (and cleanly restores defaults in `profile default` / `battery`).
- **Hardened Daemon & TUI**: Fixed keepalive PID discovery (`proc_pidpath`), `IOReport` DTL channel filtering, monotonic `CLOCK_UPTIME_RAW` TUI timers, full CSI escape draining, `_NSGetExecutablePath` sudo re-exec, and `-fstack-protector-strong -D_FORTIFY_SOURCE=2`.

## Quick Start

```bash
# Build from source
make all

# Read telemetry (unprivileged)
./bin/m1ctl status
./bin/m1ctl gpu status
./bin/m1ctl fan status
./bin/m1ctl power 500
./bin/m1ctl smc sensors

# Interactive TUI dashboard
sudo ./bin/m1ctl tui

# Apply profiles
sudo ./bin/m1ctl profile ultra    # AC-locked max burst (7 sprint levers + 105C; auto-downgrades to high on unplug)
sudo ./bin/m1ctl profile high     # Max clocks, AGX P-State, keepalive, low-latency XNU sysctls
sudo ./bin/m1ctl profile medium   # Balanced performance + low-jitter sysctls
sudo ./bin/m1ctl profile default  # Restore macOS defaults & stop keepalive
sudo ./bin/m1ctl profile battery  # Eco power-saving limits

# Boost a running PID or command
sudo ./bin/m1ctl boost --pid <pid>
sudo ./bin/m1ctl boost --ultra -- <cmd>

# Stackable Extra Tweaks & Memory Purge
sudo ./bin/m1ctl extra status
sudo ./bin/m1ctl extra on            # Compositor Turbo + Low-Latency Net
sudo ./bin/m1ctl extra off
sudo ./bin/m1ctl mem purge           # Flush clean UBC/VM RAM + idle AGX VRAM
```

## CLI Reference

| Command | Description |
|---|---|
| `m1ctl status` | Full system, CPU domain, XNU/APFS, GPU, fan, CLPC, PMP, SMC & keepalive snapshot |
| `m1ctl tui` | Interactive ANSI/VT100 live dashboard (`[1-4]` views, scrollable controls + `EXTRA TWEAKS`, rainbow `ULTRA` UI) |
| `m1ctl profile <ultra\|high\|medium\|default\|battery>` | Apply or restore coordinated power, clock, GPU, and scheduler profile (`ultra` is AC-locked) |
| `m1ctl extra <status\|on\|off\|ui\|net\|purge>` | Inspect or toggle stackable Extra Tweaks (Compositor Turbo UI, Skywalk+TCP low-latency net, RAM+VRAM purge) |
| `m1ctl mem purge` | Purge clean UBC/VM page cache (`_vfs_purge`) and idle AGX VRAM |
| `m1ctl boost [--ultra] [--pid <pid> \| <cmd>]` | Boost an existing process PID or run a command under elevated performance (`--ultra` on AC) |
| `m1ctl gpu <status\|purge\|pstate\|wired>` | Inspect AGX stats, purge idle VRAM, toggle P-State, or set wired limit |
| `m1ctl fan <status\|auto\|rpm>` | Inspect fans or set manual RPM / auto curve on active-cooled Macs |
| `m1ctl pmgr <list\|fixed-freq>` | List `ApplePMGR` domains or lock CPU domain frequency (`0` = Auto) |
| `m1ctl clpc <status\|game\|sustainable\|power-target\|tg-list\|tg-limit>` | Inspect/tune `AppleCLPC` modes, power targets, and task-group limits |
| `m1ctl pmp <status\|temp-target\|dvfs-set\|dvfs-reset\|fast-die>` | Inspect/tune `ApplePMP` DVFS floors/ceilings and thermal ceiling |
| `m1ctl smc <sensors\|charge\|temp-read\|raw>` | Read SMC thermal sensors, toggle AC charge bypass (`CHTE`/`CH0B`), or inspect keys |
| `m1ctl ppm <status\|op-mode\|cap>` | Inspect/tune `ApplePPM` system power caps and operating mode |
| `m1ctl power [ms]` | Sample `IOReport` Energy Model rails + `AppleSMC` `PSTR`/`PDTR` power |
| `m1ctl isolate <on\|off\|status>` | Throttle/restore non-essential background daemons via `taskpolicy` |
| `m1ctl deepsleep [restore]` | Drop to ultra-low-power state (optionally restore on wake) |
| `m1ctl update [--check]` | Check or self-update from GitHub Releases |

## Reverse-Engineering Findings (`findings/`)

All IOKit selectors, entitlements, struct layouts, and sysctl gates used (or intentionally excluded) by `m1ctl` are documented in `findings/`:

| Report | Subsystem | Key Takeaways |
|---|---|---|
| `01`–`03` | `AppleSMC`, `ApplePMGR`, `AppleCLPC`, `ApplePMP` | SMC key decoding, `FixedFreq` CPU-only gating, CLPC `ExternalMethod` power targets, PMP DVFS bounds |
| `04`–`06` | `ApplePPM`, `IOGPU`, `IOPMrootDomain` | PPM sys-cap limits, `debug.iogpu.*` memory limits, sleep/wake & charge bypass (`CHTE`/`CH0B`) |
| `07a`–`07b` | `AGXAcceleratorG13G`, `AppleARMIIC` / `CoreAnalytics` | AGX Sel 269 `performanceStateControl` entitlement bypass, `AGX` power/util telemetry |
| `08a` | `AppleT8103MemCacheController` / `AppleMCCUserClient` | `debug.mcc_clampwaycount=-1` already optimal; MCC UserClient gated behind `com.apple.private.mcc.datacollection-access` |
| `08b` | `AppleH11ANEInterface` (`H11ANEIn`) | `_ANE_SetPowerManagement`, `_ANE_SetThrottlingPercentage`, `_ANE_PowerOn/Off` stubbed (`0xe00002c1`/`0xe00002c7`) on `RELEASE` |
| `08c` | `com.apple.kernel` (XNU Sched / VM / IOSA / APFS) | Verified safe `ulock_adaptive_spin_usecs`, `wq_*_window_usecs`, `ipc.throttle_best_effort`, `apfs.oc_dirty_threshold`; excluded unsafe `debug.*` |
| `08d` | `IOMobileFramebuffer` (`CLCD2`) | `enable_disable_video_power_savings` stubbed (`0xe00002c7`) on `RELEASE`; `s_set_parameter` requires `IOMobileFramebuffer` privs |
| `09a` | `com.apple.kernel` (`vm_compressor`, `memorystatus`), `dasd`, `runningboardd` | Live VM background/donate/purge sysctls, `dasd` `pausedParameters` churn suppression, `vfs_purge`, and dead `vm.compressor_*` / `vm.lz4_*` traps |
| `09b` | `AppleBCMWLANCore`, `IO80211Family`, `IOSkywalkFamily`, `airportd`, `wifip2pd` | `awdl0` `16 TU` channel-hop root cause + `PF_ROUTE` `IFF_UP` guard, `rx_agg_tcp_host=0`, `delayed_ack=0`, `l4s=1`, Broadcom PM/roam gates |
| `09c` | `SkyLight`, `WindowServer`, `AppleMobileDispH13G-DCP` | Accessibility `reduceTransparency` compositor/MPS blur bypass (~25–60 MB VRAM), `SLSSetDebugOptions` entitlement gate, DCP `RELEASE` stubs |
