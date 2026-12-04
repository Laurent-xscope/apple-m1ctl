<div align="center">

<img src="assets/social-preview.png" alt="apple-m1ctl — Apple Silicon M1 (T8103) CPU, Fabric DVFS, Metal VRAM & Kernel Controller" width="100%" />

<br/>

[![Release](https://img.shields.io/github/v/release/Laurent-xscope/apple-m1ctl?style=flat-square&color=38bdf8)](https://github.com/Laurent-xscope/apple-m1ctl/releases)
[![Stars](https://img.shields.io/github/stars/Laurent-xscope/apple-m1ctl?style=flat-square&color=facc15)](https://github.com/Laurent-xscope/apple-m1ctl/stargazers)
[![License: MIT](https://img.shields.io/badge/License-MIT-34d399?style=flat-square)](LICENSE)
[![Platform](https://img.shields.io/badge/macOS-arm64%20(15.x)-0f172a?style=flat-square&logo=apple&logoColor=white)](#prerequisites--system-requirements)
[![SoC](https://img.shields.io/badge/Apple%20Silicon-M1%20(T8103)-818cf8?style=flat-square)](#soc--macos-compatibility)
[![RE Reports](https://img.shields.io/badge/IDA%20Pro%20RE-14%20KEXT%20Reports-c084fc?style=flat-square)](#reverse-engineering-research-findings)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-34d399?style=flat-square)](CONTRIBUTING.md)

<p>
  <strong>Low-level CPU frequency, fabric DVFS, Metal GPU VRAM, and XNU performance controller for Apple Silicon M1 (<code>T8103</code>) on macOS</strong><br/>
  <em>Backed by 14 full IDA Pro 9.5 + Hex-Rays kernelcache reverse-engineering reports.</em>
</p>

<p>
  <a href="#verified-benchmark-gains">Benchmarks</a> ·
  <a href="#quick-start">Quick Start</a> ·
  <a href="#built-in-profiles">Profiles</a> ·
  <a href="#cli-command-reference">CLI Reference</a> ·
  <a href="#architecture">Architecture</a> ·
  <a href="#reverse-engineering-research-findings">RE Findings</a> ·
  <a href="#faq">FAQ</a> ·
  <a href="#risks--security-trade-offs">Risks</a>
</p>

</div>

---

## Why `apple-m1ctl`?

`m1ctl` gives power users, systems engineers, Metal/Local-LLM developers, and macOS security researchers direct, bounds-checked control over Apple's undocumented `ApplePMGR`, `ApplePMP`, `AppleCLPC`, `ApplePPM`, `AppleSMC`, `XNU`, and `IOGPUFamily` interfaces:

- **Eliminate DVFS & Fabric Lag:** Lock `PCPU` / `ECPU` frequencies and pin `SOC` / `DCS` fabric DVFS states to remove burst ramp-up latency (`+94.5%` faster burst, `+57.1%` fabric `memcpy` bandwidth).
- **Kill Jitter & GPU Stutter:** Disable XNU timer coalescing (`-99.5%` wakeup jitter), stop GPU GART wired reclaim stalls (`-96%` spike), and raise Metal `recommendedMaxWorkingSetSize` (`+683 MB` on 8 GB M1 Macs — ideal for Metal, MLX, and `llama.cpp`).
- **Smart AMFI-Aware Fallback:** Ships with an automatic dispatcher (`m1ctl-ent` vs `m1ctl-root`). Works with AMFI disabled for full private entitlements, or falls back cleanly with AMFI enabled — no `SIGKILL` crashes.
- **100% Reversible & Open Research:** One command (`sudo m1ctl profile default`) restores stock Apple behavior, and every single selector, struct, and sysctl is documented across **14 IDA Pro RE reports** in [`findings/`](findings/).

---

## Verified Benchmark Gains

Measured on **Apple M1 (`MacBookAir10,1` / `T8103`, 8 GB unified memory, macOS 15.7.4 `24G517`)**:

| Workload / Metric | Stock (`default`) | `m1ctl profile high` + Safe `boot-args` | Verified Gain |
|---|---:|---:|---|
| **Burst CPU / ramp-up latency** | `6.695 ms` | `3.442 ms` | **`+94.5%`** (~1.95× faster) |
| **Timer wakeup jitter (12 ms sleep)** | `+2.95 ms` overshoot | `+0.014 ms` overshoot | **`-99.5%` jitter** |
| **Memory / Fabric bandwidth (`memcpy` 64 MB)** | `16.09 GB/s` | `25.28 GB/s` | **`+57.1%`** (0 latency regression) |
| **Cold APFS Sequential Read (512 MB)** | `~2.00 GB/s` | `2.45 GB/s` | **`+22.5%`** |
| **Sequential Write (`F_NOCACHE`, 512 MB)** | `1.77 GB/s` | `2.09 GB/s` | **`+18.1%`** |
| **GPU 1 GB Metal Streaming GART Reclaim Spike** | `+1.18 ms` spike | `+0.05 ms` spike | **`-96%` GART stall** |
| **GPU Metal VRAM (`recommendedMaxWorkingSetSize`)** | `5461 MB` | `6144 MB` | **`+683 MB` (`+12.5%`)** |

> **Honest Hardware Note:** Peak sustained clocks (`3204 MHz` P-core, `2064 MHz` E-core, `1278 MHz` GPU) and 7-core vs 8-core GPU masks are hardware-fused in silicon / signed PMP firmware and cannot be overclocked from macOS. `m1ctl` eliminates DVFS ramp-up lag, fabric downclocking, timer coalescing jitter, background daemon contention, and GART reclaim stalls.

---

## Architecture

```mermaid
flowchart LR
    CLI["m1ctl (dispatcher)<br/>inspects kern.bootargs"] -->|AMFI OFF| ENT["m1ctl-ent<br/>private entitlements"]
    CLI -->|AMFI ON| ROOT["m1ctl-root<br/>sudo fallback"]

    ENT --> CLPC["AppleCLPCUserClient<br/>GameMode · Power Targets · XML RPC"]
    ENT --> SMC["AppleSMC / Sensors<br/>Die Temps · Raw 4CC Keys"]
    ENT --> PPM["ApplePPMUserClient<br/>CPMS · Battery Pmax"]

    ENT --> PMGR["ApplePMGR<br/>Fixed Freq PCPU/ECPU/SOC/DCS"]
    ROOT --> PMGR
    ENT --> PMP["ApplePMPUserClient<br/>Fabric DVFS · Temp Target"]
    ROOT --> PMP
    ENT --> XNU["XNU / IOGPUFamily<br/>Timer Coalesce · GART · VRAM"]
    ROOT --> XNU
    ENT --> ISO["PRIO_DARWIN_BG<br/>Pin Noisy Daemons to E-Cores"]
    ROOT --> ISO
```

---

## Prerequisites & System Requirements

Tested on **Apple M1 (`T8103` / `MacBookAir10,1` / `J313AP`)** running **macOS 15.7.4 (`24G517`, `RELEASE_ARM64_T8103`)**. Requires Xcode Command Line Tools (`clang`, `codesign`, `make`).

### 1. Required (macOS Recovery)
Boot into **macOS Recovery** (hold Power button on startup) → **Utilities → Terminal**:
1. **Disable SIP:**
   ```bash
   csrutil disable
   ```
2. **Set Startup Security to Permissive Security** (via *Startup Security Utility* in Recovery) so custom `boot-args` are allowed.

### 2. AMFI Disabled — Recommended for Full Entitlements
Private Apple `IOUserClient` selectors (`CLPC GameMode`, `clpc legend`, `clpc call`, `smc read/sensors`, `ppm status`) require ad-hoc signed private entitlements (`src/entitlements.plist`), which AMFI kills (`SIGKILL`) unless disabled via `boot-args`:

```bash
sudo nvram boot-args="amfi_get_out_of_my_way=1 -v"
```
Then **reboot**.

> **Smart AMFI Fallback:** `bin/m1ctl` is a lightweight dispatcher (`src/m1ctl_dispatch.c`) that inspects `kern.bootargs` at runtime:
> - **AMFI OFF (`amfi_get_out_of_my_way=1`):** runs `bin/m1ctl-ent` (full private entitlements + CLPC/SMC/PPM).
> - **AMFI ON:** automatically falls back to unentitled `bin/m1ctl-root` — **no `zsh: killed`**, and CPU fixed frequency (`ApplePMGR`), `ApplePMP` DVFS, `XNU`/`IOGPU` sysctls, and `isolate` still work via `sudo`!

### 3. Optional Verified Safe `boot-args` (Storage + Kernel Boost)
Tested stable on `RELEASE_ARM64_T8103` (adds APFS speculative read threads, 256 MiB APFS metadata cache, and XNU server limits):

```bash
sudo nvram boot-args="amfi_get_out_of_my_way=1 -v apfs_specread_threads=8 apfs_obj_cache_size=65536 serverperfmode=1"
```

> [!WARNING]
> Do **NOT** blindly stack undocumented `ApplePMGR` / `SOCTuner` hardware feature flags (such as `cpu-fast-pll-relock=1`, `fb-caching=1`, or `wake-perf-boost=1`) unless verified present in your machine's `IODeviceTree` — unsupported PMGR flags can cause an early-boot bootloop.
>
> **Recovery Rollback:** If any `boot-arg` prevents booting, enter **macOS Recovery → Terminal** and run:
> ```bash
> nvram boot-args="amfi_get_out_of_my_way=1 -v"
> ```

---

## Quick Start

### Option A: Homebrew Cask (Recommended — 1-command install & upgrade)
```bash
brew install --cask laurent-xscope/tap/m1ctl

# Upgrade anytime when a new release drops:
brew upgrade --cask m1ctl
# or directly from inside the CLI / TUI:
m1ctl update
```

### Option B: cURL One-Liner (Prebuilt arm64 binary)
```bash
curl -fsSL https://raw.githubusercontent.com/Laurent-xscope/apple-m1ctl/main/install.sh | bash
```

### Option C: Build from Source
```bash
git clone https://github.com/Laurent-xscope/apple-m1ctl.git
cd apple-m1ctl
make install
```

This compiles `bin/m1ctl`, `bin/m1ctl-ent`, and `bin/m1ctl-root` (`-arch arm64 -O2 -Wall -Wextra -Werror`), ad-hoc signs them, and symlinks `m1ctl` into `/opt/homebrew/bin` (or `/usr/local/bin`).

### Interactive TUI (Zero Flags Needed)
Run `m1ctl` with no arguments (or `sudo m1ctl` for full write controls) to open the live native C11 TUI dashboard:
```bash
m1ctl           # Interactive TUI (read-only; press 's' inside to elevate with sudo)
sudo m1ctl      # Interactive TUI with full profile, charge, isolation & fine-tune controls
```
- **Tab `1` (Dashboard):** Live Package/CPU/GPU/ANE/DRAM wattage bars, rolling power sparkline, Peak Die Temp, XNU/IOGPU/CLPC/PMP/SMC status, and keyboard-driven quick actions (`↑`/`↓` + `Enter`).
- **Tab `2` (Power & Sensors):** Full `libIOReport` rail meters, all 12 `AppleSMC` die/chassis temp bars, and `ApplePPM` CPMS snapshot.
- **Tab `3` (Fine-Tune):** Interactive steppers (`←`/`→` + `Enter`) for `PMGR` fixed-freq (`PCPU`/`ECPU`), `CLPC` power targets & policies, and `PMP` die temp target.
- **Auto-Update Banner:** Non-blocking cached check against GitHub Releases (`u` to update, or `m1ctl update --check`).

Verify everything with a read-only CLI check:
```bash
m1ctl status
./scripts/audit_power_knobs.sh
```

---

## Built-in Profiles

Switch profiles anytime — **live, no reboot required**:

```bash
sudo m1ctl profile high      # Max performance & lowest latency
sudo m1ctl profile medium    # Cool idle + snappy burst
sudo m1ctl profile battery   # Max battery saver (no turbo, E-core isolation)
sudo m1ctl profile default   # Restore Apple stock behavior
```

| Profile | CPU (`PCPU` / `ECPU`) | `ApplePMP` (`SOC` / `DCS`) | `CLPC` | `XNU` / `IOGPU` | Background Daemons |
|---|---|---|---|---|---|
| **`high`** | Fixed `3204` / `2064 MHz` | `VMAX` (`[2..2]`, **sleep-safe auto-extend keepalive**) | `GameMode=on`, `sustainable=off`, targets `255 W` | `coalesce=0`, `noidle=1`, `disable_wired_collector=1`, `wired_limit_mb=6144` | Pinned to E-cores (`PRIO_DARWIN_BG`) |
| **`medium`** | Dynamic DVFS | Reset (`[0..2]`, **sleep-safe**) | `GameMode=off`, `sustainable=off`, targets `255 W` | `coalesce=0`, `noidle=0`, IOGPU stock | Pinned to E-cores (`PRIO_DARWIN_BG`) |
| **`battery`** | Dynamic DVFS (no turbo spikes) | Reset (`[0..2]`, **sleep-safe**) | `GameMode=off`, `sustainable=on`, `LPM=6 W`, `Therm=8 W` | `coalesce=1`, `lowpri_throttle=1`, `noidle=0`, IOGPU stock | Pinned to E-cores (`PRIO_DARWIN_BG`) |
| **`default`** | Dynamic DVFS | Reset (`[0..2]`, **sleep-safe**) | `GameMode=off`, `sustainable=off`, targets `255 W` | `coalesce=1`, `lowpri_throttle=0`, `noidle=0`, IOGPU stock | Normal |

---

## CLI Command Reference

### Telemetry & Inspection
```bash
m1ctl status                      # Live sysctls, CLPC targets, PMP DVFS states & SMC temps
m1ctl power [ms]                  # Live libIOReport Energy Model wattage per core/cluster
m1ctl pmp dvfs                    # Hardware ApplePMP DVFS domains (SOC, DCS, DISP)
m1ctl ppm status                  # ApplePassthroughPPM CPMS & Battery Pmax snapshots
m1ctl smc sensors                 # Live AppleSMCSensorDispatcher die/chassis temperatures
m1ctl smc read <4CC>              # Raw 80-byte AppleSMCClient key read
m1ctl clpc ver | legend           # AppleCLPCUserClient API version & IOReportLegend
sudo m1ctl clpc call <method>     # CLPC XML RPC (getVersionInfo|getStatus|getTopology|getDVFMTable|getPerfDomainInfo|listThreadGroups)
m1ctl isolate status              # Check background daemons pinned to E-cores
```

### Fine-Grained Controls (Bounds-Checked & Reversible)
```bash
sudo m1ctl deepsleep [--default]                                  # Reset to cool stock, force 0W hibernate=25, auto-restore profile on wake
sudo m1ctl charge <status|bypass|normal>                          # Native AC bypass charging (AppleSMC CHTE / CH0B)
sudo m1ctl pmgr fixed-freq <SOC|ECPU|DCS|PCPU|ANE|DISP> <mhz|0>   # 0 unlocks dynamic DVFS
sudo m1ctl clpc policy <game|sustainable|hip|tasking> <get|on|off>
sudo m1ctl clpc power-target <therm|hip|lpm> <watts|reset>        # Clamped [4.0, 255.0] W
m1ctl pmp dvfs-set <domain> <min_state> <max_state> [timeout_s]   # Atomic multi-domain pack
m1ctl pmp dvfs-reset
m1ctl pmp temp-target <celsius>                                   # Clamped [60.0, 105.0] C
sudo m1ctl isolate <on|off>                                       # Pin/unpin noisy Apple daemons to E-cores (extra names via /etc/m1ctl-isolate.conf)
```

---

## SoC & macOS Compatibility

| SoC | Codename | Status | Notes |
|---|---|---|---|
| **Apple M1** | `T8103` | Verified | Tested on `MacBookAir10,1` / macOS `15.7.4` (`24G517`) |
| **Apple M1 Pro / Max / Ultra** | `T6000` / `T6001` / `T6002` | Untested | Same generation PMGR/CLPC/IOGPU architecture — [report your test!](https://github.com/Laurent-xscope/apple-m1ctl/issues/new?template=soc_compatibility.md) |
| **Apple M2 / M3 / M4** | `T8112` / `T8122` / `T8132` | Untested | XNU/IOGPU sysctls likely work; PMGR/CLPC selectors may differ — [submit findings!](https://github.com/Laurent-xscope/apple-m1ctl/issues/new?template=soc_compatibility.md) |

> Tested `m1ctl` on another Apple Silicon Mac or macOS version? **[Open a Compatibility Report](https://github.com/Laurent-xscope/apple-m1ctl/issues/new?template=soc_compatibility.md)** to help expand support!

---

## Reverse Engineering Research (`findings/`)

All controls in `m1ctl` are derived from direct static/dynamic reverse engineering of macOS `15.7.4` (`24G517`) ARM64e kernelcache KEXTs and userspace daemons using headless **IDA Pro 9.5 + Hex-Rays**:

| Report | Target Binaries / Subsystems |
|---|---|
| [01-clpc-soctuner.md](findings/01-clpc-soctuner.md) | `AppleT8103CLPCv3`, `AppleT8020SOCTuner`, `ApplePassthroughPPM` |
| [02-pmgr-pmp-smc.md](findings/02-pmgr-pmp-smc.md) | `AppleT8103PMGR`, `ApplePMGR`, `ApplePMP`, `AppleSMC` |
| [03-powerd-thermal.md](findings/03-powerd-thermal.md) | `powerd.arm64e` & `thermalmonitord.arm64e` (High Power Mode, `LifetimeServo`, SMC `'mTPL'`/`'zETM'`) |
| [04-xnu-kernel-knobs.md](findings/04-xnu-kernel-knobs.md) | XNU `sysctl` inventory & live `ioreg`/`pmset` verification |
| [05a-clpc-abi.md](findings/05a-clpc-abi.md) | `AppleCLPCUserClient` ABI (`Sel 0/1/4/5`, XML RPC, SystemPolicy, Q8.24 targets) |
| [05b-pmp-abi.md](findings/05b-pmp-abi.md) | `ApplePMPUserClient` ABI (`_ping`, FastDie/LifetimeServo, DVFS domains & `_setDVFSStates`) |
| [05c-pmgr-abi.md](findings/05c-pmgr-abi.md) | `ApplePMGR::setProperties` (`ApplePMGR%sFixedFreq`, `DVD*` params, safety/asserts) |
| [05d-ppm-abi.md](findings/05d-ppm-abi.md) | `ApplePPMUserClient` (`Sel 20/28/29/30/34/35/39` & CPMS `setPropertiesGated`) |
| [05e-smc-ioreport-abi.md](findings/05e-smc-ioreport-abi.md) | AMFI entitlement canary, `libIOReport.tbd` API, `AppleSMCClient` & `AppleSMCSensorDispatcherUserClient` |
| [06a-nvme-ans3.md](findings/06a-nvme-ans3.md) | `IONVMeFamily` (`AppleANS3NVMeController` / `IONVMeController` boot-args, `debug.NVMe`, firmware walls) |
| [06b-iostorage.md](findings/06b-iostorage.md) | `IOStorageFamily` (`IOBlockStorageDriver`, `WriteCacheState`, priority/throttling) |
| [06c-apfs-vfs.md](findings/06c-apfs-vfs.md) | `apfs.kext` (26 `RELEASE` boot-args, 28 `vfs.generic.apfs.*` sysctls incl. 7 hidden `MASKED`) |
| [07a-agx-g13g.md](findings/07a-agx-g13g.md) | `com.apple.AGXG13G` (`AGXAccelerator::setProperties`, `AGXDeviceUserClient` `Sel 264/265/269`, 7-of-8 core fuse) |
| [07b-iogpu-family.md](findings/07b-iogpu-family.md) | `com.apple.iokit.IOGPUFamily` (8 writable `iogpu.*` sysctls, `iogpu_debug` bitmask, GART wired collector) |

### Repository Layout
- [`src/m1ctl.c`](src/m1ctl.c) — Core C11 controller, styled ANSI CLI & self-updater (zero external dependencies beyond Apple SDK frameworks)
- [`src/m1ctl_tui.c`](src/m1ctl_tui.c) — Native C11 zero-flicker interactive TUI (dashboard, live telemetry, fine-tune controls)
- [`src/m1ctl_dispatch.c`](src/m1ctl_dispatch.c) — Relocatable AMFI-aware launcher (`m1ctl-ent` vs `m1ctl-root`)
- [`src/entitlements.plist`](src/entitlements.plist) — Private Apple IOKit/CLPC/SMC/PMP/PPM entitlements
- [`Casks/m1ctl.rb`](Casks/m1ctl.rb) — Homebrew Cask manifest (prebuilt arm64 + `livecheck` + postflight ad-hoc codesign)
- [`.github/workflows/release.yml`](.github/workflows/release.yml) — Automated `macos-15` arm64 release & Homebrew Tap bump
- [`scripts/audit_power_knobs.sh`](scripts/audit_power_knobs.sh) — Read-only live system audit script

---

## FAQ

<details>
<summary><strong>Can <code>apple-m1ctl</code> overclock my M1 CPU or GPU beyond stock clocks?</strong></summary>

No. Maximum voltage/frequency operating points (`3204 MHz` P-core, `2064 MHz` E-core, `1278 MHz` GPU) and disabled GPU cores are fused in silicon and enforced by signed Apple PMP firmware. What `m1ctl` *does* unlock is eliminating DVFS ramp-up lag, fabric downclocking, timer coalescing overshoot, GART reclaim stalls, and Metal VRAM caps.
</details>

<details>
<summary><strong>Does this help Local LLMs (<code>llama.cpp</code>, MLX, Ollama) or macOS gaming on 8 GB M1 Macs?</strong></summary>

Yes. `profile high` raises `iogpu.wired_limit_mb` from `5461 MB` to `6144 MB` (`+683 MB` Metal VRAM), disables the GART wired collector (`-96%` 1 GB streaming stall), and pins `SOC`/`DCS` fabric DVFS to `VMAX` (`+57.1%` 64 MB `memcpy` bandwidth). Just monitor memory pressure if running heavy desktop apps alongside large models on 8 GB RAM.
</details>

<details>
<summary><strong>Can I use <code>m1ctl</code> without disabling AMFI?</strong></summary>

Yes. If you disable SIP (`csrutil disable`) but keep AMFI enabled, `m1ctl` automatically detects that `amfi_get_out_of_my_way=1` is absent and runs `m1ctl-root`. You still get `ApplePMGR` fixed frequencies, `ApplePMP` fabric DVFS, `XNU` / `IOGPU` sysctls, and E-core daemon isolation via `sudo`. Only entitled `CLPC`, `SMC`, and `PPM` selectors require AMFI off.
</details>

<details>
<summary><strong>How do I completely revert everything back to stock Apple defaults?</strong></summary>

Run `sudo m1ctl profile default` to restore all runtime knobs immediately (or simply reboot — all `m1ctl` runtime changes are volatile). To also remove custom NVRAM `boot-args`, run `sudo nvram -d boot-args` and re-enable SIP in macOS Recovery (`csrutil enable`).
</details>

---

## Risks & Security Trade-offs

Read this before enabling `m1ctl` or modifying `nvram boot-args`:

1. **OS Security Surface (SIP & AMFI Off):**
   - Disabling SIP (`csrutil disable`), setting **Permissive Security**, and booting with `amfi_get_out_of_my_way=1` weakens macOS code-signing and private-entitlement enforcement system-wide.
   - Only run this configuration on a personal/research machine you control — **do not** use it on corporate, shared, or high-security endpoints.
   - If you prefer to keep AMFI enabled, omit `amfi_get_out_of_my_way=1`: `m1ctl` will automatically fall back to `m1ctl-root` (PMGR fixed frequency, PMP DVFS, XNU/IOGPU sysctls, and E-core daemon isolation still work via `sudo`; only entitled CLPC/SMC/PPM selectors are skipped).
2. **Heat, Throttling & Battery Drain (Fanless M1 Air):**
   - `profile high` pins `PCPU=3204 MHz`, `ECPU=2064 MHz`, `SOC/DCS=VMAX`, disables timer coalescing, and sets `debug.noidle=1`. This raises chassis temperature and battery draw.
   - Hardware PMP thermal protections remain enforced in firmware, so you cannot physically burn out the SoC — however, sustained full load on a fanless chassis will still hit hardware thermal limits faster. Use `sudo m1ctl profile medium`, `battery`, or `default` when on battery.
3. **Bootloop Risk from Experimental `boot-args`:**
   - Stick to the verified `boot-args` listed above. Setting untested `ApplePMGR` / `SOCTuner` hardware feature flags that do not exist in your board's `IODeviceTree` can cause an immediate early-boot bootloop.
   - Always keep `-v` in `boot-args` and know the Recovery rollback command (`nvram boot-args="amfi_get_out_of_my_way=1 -v"`).
4. **Memory Pressure on 8 GB Systems:**
   - `apfs_obj_cache_size=65536` adds `~128 MiB` wired metadata cache, `serverperfmode=1` increases kernel wired allocations slightly, and `profile high` raises `iogpu.wired_limit_mb` to `6144 MB` (leaving `2 GB` for macOS). If you run heavy RAM + GPU workloads simultaneously on an 8 GB Mac, switch to `medium` or `default`.
5. **macOS Version & SoC Compatibility:**
   - Undocumented IOKit `IOUserClient` selectors, `ApplePMGR` / `ApplePMP` / `AppleCLPC` properties, and `iogpu.*` sysctls are private Apple internals and may change across macOS updates or non-M1 SoCs (`M2`/`M3`/`M4`). Verified on **Apple M1 (`T8103`) / macOS 15.7.4 (`24G517`)**.

---

## Contributing

Contributions are welcome — especially compatibility reports, IOKit selector diffs on `M1 Pro/Max`, `M2`, `M3`, `M4`, or newer macOS releases! See [CONTRIBUTING.md](CONTRIBUTING.md) and [SECURITY.md](SECURITY.md).

If you found `apple-m1ctl` or the `findings/` reverse-engineering reports useful, consider giving the repo a **Star** so other Apple Silicon researchers and developers can discover it!

---

## License

Licensed under the [MIT License](LICENSE). Provided **AS IS**, without warranty of any kind — you assume all risk when modifying kernel parameters, NVRAM `boot-args`, or hardware power states.
