# 09a — XNU VM Compressor, Jetsam (`memorystatus_control` / `vfs_purge`) & `dasd` Background Activity Reverse Engineering

> **Target Host**: `MacBookAir10,1` (Apple M1, 8 GiB unified RAM, 16 KiB VM pages) running macOS (`xnu-11417.140.69.708.3~1/RELEASE_ARM64_T8103`)
> **Methodology**: Static binary reverse engineering in headless IDA Pro + Mach-O `__TEXT_EXEC` / `__DATA_CONST` / `__DATA` verification against live host `sysctl` telemetry and `codesign` entitlements.
> **Note**: Do **not** cite derived calculations as hard kernel constants; derived MiB values below are explicitly calculated from `16384` bytes/page (`pages / 64 = MiB`) against the live 8 GiB host baseline captured during analysis.

---

## 0. Analyzed Artifacts & Live 8 GiB Host Baseline

| Artifact | Path | Arch / Format | SHA-256 | Base VA | Key Metrics / Notes |
|---|---|---|---|---|---|
| Kernel | `/Users/blessed/RE/m1-power-re/_tmp/sub1/com.apple.kernel` | `arm64` Mach-O (`RELEASE_ARM64_T8103`) | `961ae7b871e1dba221df21dec9392fe5bd00b3e63e3b51e9f60cfd7cda1aea1e` | `__TEXT` `0xfffffe000700c000`<br>`__TEXT_EXEC` `0xfffffe0008720000` | Built-in XNU kernelcache (`__DATA_CONST` `0x7bd4000`, `__DATA` `0xc194000`) |
| Duet Activity Scheduler | `/Users/blessed/RE/m1-power-re/_tmp/sub1/dasd.arm64e` | `arm64e` Mach-O | `789cc1fc89ab40118d90d44eee21adec84c34ce1014bbca84ead43be7529e498` | `0x100000000` | `7996` functions; sandbox `com.apple.dasd`; 28 macOS policies |
| RunningBoard Daemon | `/Users/blessed/RE/m1-power-re/_tmp/sub1/runningboardd.arm64e` | `arm64e` Mach-O | `1026e89f83c23eea63d80a808288f43eec1169d87c87f664066a7f0acb1e2e6b` | `0x100000000` | `5`-function trampoline into `RunningBoard.framework` (`[RBDaemon run]` + `CFRunLoopRun()`) |

### Live 8 GiB M1 Baseline (Observed Host Values)
- **Jetsam & Pressure**: `kern.memorystatus_level: 45` (`45%`), `kern.memorystatus_vm_pressure_level: 1` (`Normal`), `vm.memory_pressure: 0`, `kern.vm_pressure_level_transition_threshold: 30`
- **Purge & Aging**: `kern.memorystatus_purge_on_warning: 2`, `kern.memorystatus_purge_on_urgent: 5`, `kern.memorystatus_purge_on_critical: 8`, `kern.memorystatus.apps_idle_delay_time_ns: 10`, `kern.memorystatus.sysprocs_idle_delay_time_ns: 10`, `vfs.purge_vm_pagers: 1`
- **Background & Donate Queues**:
  - `vm.vm_page_background_mode: 1`, `vm.vm_page_background_exclude_external: 0`, `vm.vm_page_background_target: 19552` (`305.50 MiB`), `vm.vm_page_background_count: 12398` (`193.72 MiB`; `internal=9255`, `external=3143`)
  - `vm.vm_page_donate_mode: 1`, `vm.vm_page_donate_target_high: 61102` (`954.72 MiB`), `vm.vm_page_donate_target_low: 100` (`1.56 MiB`)
- **Compressor & Swap**:
  - `vm.compressor_mode: 4`, `vm.compressor_is_active: 1`, `vm.swap_enabled: 1`, `vm.swapusage: total = 2048.00M used = 797.38M free = 1250.62M (encrypted)`
  - `vm.compressor_input_bytes: 1210236223488` (~`1.10 TiB`), `vm.compressor_compressed_bytes: 528579704192`, `vm.compressor_bytes_used: 1655968128` (`1579.25 MiB` / `1.54 GiB`)
  - `vm.compressor_segment_pages_compressed: 334861` (`5232.20 MiB` logical compressed pages), `vm.vm_ripe_target_age_in_secs: 172800` (`48 h`), `vm.compressor_min_csegs_per_major_compaction: 30`
  - `vm.lz4_compressions: 0`, `vm.lz4_decompressions: 0` (stock Apple Silicon uses hardware `WKDMC`/`WKDMD` exclusively)
  - `vm.vm_page_external_count: 78874` (`1232.41 MiB`), `vm.vm_page_filecache_min: 82510` (`1289.22 MiB`), `vm.vm_page_xpmapped_min: 21601` (`337.52 MiB`), `vm.vm_page_free_target: 4000` (`62.50 MiB`)

---

## 1. XNU Syscalls: `_memorystatus_control`, `_vfs_purge`, `_system_override` & Jetsam

### 1.1 `_sysent` Dispatch Table (`0xfffffe0007cf39e8..`, 24 B/entry)

| Syscall # | Handler | `sy_call` VA | `sy_arg_munge32` VA | `narg` / `arg_bytes` | Privilege / Gate |
|---|---|---|---|---|---|
| `#440` | `_memorystatus_control` | `0xfffffe0008d0fc1c` | `0xfffffe0008953418` | `5` / `20` | `cr_uid == 0` OR `com.apple.private.memorystatus` (+ MACF) |
| `#453` | `_memorystatus_get_level` | `0xfffffe0008d05f64` | `0xfffffe00089533b8` | `1` / `4` | **Unprivileged**; `copyout(&dword_0xc21d998, uaddr, 4)` (`EFAULT` `14` on bad ptr) |
| `#454` | `_system_override` | `0xfffffe0008d8f0a0` | `0xfffffe00089539d0` | `2` / `16` | `priv 1003` (`sub_0x901c888` root / `0x901cbe0` entitlement check) |
| `#455` | `_vfs_purge` | `0xfffffe00089ae768` | `0x0` | `0` / `0` | **`cr_uid == 0` ONLY** (`EPERM` `1` if non-root; **no entitlement bypass**) |

---

### 1.2 `_memorystatus_control` (`0xfffffe0008d0fc1c`)

**Prototype & `uap` Layout**:
`int memorystatus_control(uint32_t flavor [uap+0x00], int32_t pid [uap+0x08], uint32_t flags [uap+0x10], user_addr_t buffer [uap+0x18], size_t buffersize [uap+0x20])`

#### Privilege, Size & MACF Gates (`0x8d0fc3c..0x8d0fcd8`)
1. **Root / Entitlement Gate**:
   - Reads `cr_uid = *(uint32_t *)(*(uint64_t *)(vfs_context_current() + 8) + 24)`. If `cr_uid == 0`, skips the entitlement check.
   - If `cr_uid != 0`: computes `v8 = (flavor < 0x19) & (0x10C0000u >> flavor)` (unprivileged whitelist bitmask matching flavors `{18, 19, 24}`), checks `current_task() != kernel_task` (`0x7d4f0c8`), and invokes the entitlement vtable slot `[*(off_0x7d45b20) + 0x1B0]` for `"com.apple.private.memorystatus"` (`v11 = (ret == 0)`). If `(v8 | v11) != 1`, returns `EPERM (1)`.
   - **Important `RELEASE` catch**: All three flavors in the unprivileged whitelist (`18`, `19`, `24`) branch to the `EINVAL (22)` stub inside the command switch below, so **no non-root unentitled caller can execute any active flavor** of `memorystatus_control`.
2. **Buffer Cap**:
   - Unless `flavor` is in `{3, 32, 33, 34, 35}`, any `buffersize > 0x10000` (`64 KiB`) fails with `EINVAL (22)`.
3. **MACF Hook**:
   - `sub_0x8ffa660(proc, flavor, pid)` dispatches `mpo_proc_check_memorystatus_control` at `mac_policy_ops + 0x630` (`1584`). Any non-zero MACF return aborts immediately.
4. **Additional Sub-Gates**:
   - **Internal Jetsam Range (`1..9`)**: In `case 2` (`0x8d0d1ec`) and `case 100` (`0x8d10ca0`), setting Jetsam priority `1..9` is silently clamped to `0` (`flags |= 8`) unless the caller holds `"com.apple.private.internal-jetsam-range"`. Priorities `10..20` are unconditionally clamped to `0`.
   - **Pressure Status (`case 4`, `0x8d115f0`)**: Further enforces `priv_check_cred(..., 6000)` (`sub_0x901c888` + `0x901cbe0`) when `cr_uid != 0`.
   - **Default Memlimit Entitlements (`0x8d057ac`)**: `get_task_default_memlimit` queries `"com.apple.developer.kernel.increased-debugging-memory-limit"` (`0xc21d994`) and `"com.apple.developer.kernel.increased-memory-limit"` (`0xc21d990`).

#### Complete Command Switch (`SUB W16, W1, #1; CMP W16, #0x63; B.HI def` at `0x8d0fd10`)

- **Compiled-Out / `EINVAL (22)` Cases on `RELEASE_ARM64_T8103`**:
  - `< 1` or `> 100` (`default`)
  - `5`, `6`
  - `18`, `19`, `20`, `22..34`, `36`, `38..99` (includes process-freeze userland commands such as `SET_PROCESS_IS_FREEZABLE`, `GET_PROCESS_IS_FREEZABLE`, `FREEZE_CONTROL`, etc.)

- **Active Cases**:

| Case | Kernel Target / Handler | Required Args & Structs | Exact Behavior & Errors |
|---|---|---|---|
| `1` | `0x8d10160(..., entry_sz=24)`<br>(`GET_PRIORITY_LIST`) | `pid == 0`: list query (`buffer==0` returns needed bytes); `pid != 0`: `buffersize` `24` (or `128`) | Walks `211` Jetsam bands (`0..210` at `0xc21da30[3*band]`), writes `24`-byte `memorystatus_priority_entry_t` (`+0 pid`, `+4 priority`, `+8 user_data`, `+16 limit_mb`, `+20 state_flags`). `ESRCH (3)` if single `pid` missing. |
| `2` | `0x8d10874` -> `0x8d0d1ec`<br>(`SET_PRIORITY_PROPERTIES`) | `flags <= 1`, `pid != 0`, `buffer != 0`, `buffersize == 16` (`+0 i32 priority`, `+8 u64 user_data`) | `EPERM (1)` if `(p_memstat_dirty & 0x1000) != 0` or `flags != 0 && (p_memstat_dirty & 0x800) == 0`. Maps `-1 -> 180` (`IMPORTANT`), `-2 -> 0 (flags\|=4)`, `1..9 -> 0` without `internal-jetsam-range`, `10..20 -> 0`, `> 210 -> EINVAL (22)`. `EBUSY (16)` if exiting (`p_lflag & 2`) or flag `0x80020`; `EALREADY (37)` if `flags!=0 && (state & 0x80)`. |
| `3` | `0x8d11210`<br>(`GET_JETSAM_SNAPSHOT`) | Exempt from 64 KiB cap. `flags`: `0` (at-last-jetsam, `0xc21edf8`, clears count `0xc21d95c`), `1` (on-demand `nprocs+2`), `2` (at-boot `0xc27e8c0` 200B header only) | Writes `200`-byte snapshot header + `280`-byte per-process entries. Invalid flags return `EINVAL (22)`. |
| `4` | `0x8d115f0`<br>(`GET_PRESSURE_STATUS`) | No buffer; checks `priv 6000` if non-root | Sets syscall `*retval = (dword_0xc222330 != 0)` (`1` if any internal pressure Warning/Urgent/Critical, else `0`). |
| `7` | `0x8d10924` -> `0x8d054d4`<br>(`SET_MEMLIMIT_PROPERTIES`) | `pid != 0`, `buffer != 0`, `buffersize == 16` (`{i32 active_mb, u32 active_attr, i32 inactive_mb, u32 inactive_attr}`); `attrs <= 1` | Updates `proc+1884` (`active_mb`), `proc+1888` (`inactive_mb`), fatal bits `0x4000`/`0x8000` (`+1812`), and applies ledger footprint limit (`0x8d05920` -> `0x87d71c0`). |
| `8` | `0x8d10a88`<br>(`GET_MEMLIMIT_PROPERTIES`) | `pid != 0`, `buffer != 0`, `(buffersize & ~8) == 16` (`16` or `24` B) | Copies out active/inactive MB limits and fatal flags (`attrs`). |
| `9`, `10` | Inline `0x8d0fecc..0x8d0fee8` -> `0x87de0a0` | Ignores `pid`, `flags`, `buffer` | Calls `sub_0x87de0a0(current_task(), flavor==9 ? 1 : 0, 0)`, setting (`9`) or clearing (`10`) bit `4` (`0x10`) in `current_task() + 1252`. Returns `0`. |
| `11`, `12`, `21` | Inline `0x8d0ff14..0x8d0ffcb`<br>(`AGGRESSIVE_JETSAM_LENIENT_MODE_*`) | Ignores `pid`, `buffer` | `11` (`ENABLE`): if `0xc21d9cc == 0`, sets `0xc21d9cc = 1` and `0xc21d9d0 = 1`. `12` (`DISABLE`): clears both to `0`. `21` (`STATUS`): `*retval = (0xc21d9d0 != 0)`. In `memorystatus_jetsam_thread` (`0x8d06370`), when lenient mode `0xc21d9d0 == 1` and aggressive kill reaches band `100` (`FOREGROUND`) after freeing `>= 25` (`0x19`) percentage points of `memorystatus_level`, clears `0xc21d9d0` and stops early. |
| `13` | `0x8d10b8c`<br>(`GET_MEMLIMIT_EXCESS_NP`) | `flags == 0`, `pid != 0`, `buffer != 0`, `buffersize == 8` | Reads ledger physical-footprint excess (`0x87959a4`) into 64-bit buffer. |
| `14`, `15` | `0x8d0fd14` -> `0x8d0cd3c`<br>(`ELEVATED_INACTIVEJETSAMPRIORITY_*`) | `pid != 0` | `14` (`ENABLE`): sets `p_memstat_dirty |= 0x10000`; `15` (`DISABLE`): clears `0x10000`. Fails `EINVAL (22)` if `(p_memstat_dirty & 0x1000) != 0`. Under `0x8d0c4c4`, sets minimum priority floor to band `40` (`0x28`, e.g. `dasd` uses `memorystatus_control(14, getpid(), 1, 0, 0)`). |
| `16`, `17` | `0x8d11658`, `0x8d117fc`<br>(`SET/GET_PROCESS_IS_MANAGED`) | `16`: `flags` (`0` or `1`); `17`: queries `pid` | `16`: if `flags==1`, sets bit `0x800` in `p_memstat_dirty` (and clears bit `0x4`); else clears `0x800` (`"opted in to both Management and ActivityTracking"` log path if managed/dirty bits conflict). `17`: `*retval = (p_memstat_dirty & 0x800) != 0`. |
| `35` | `0x8d10160(..., entry_sz=128)`<br>(`GET_PRIORITY_LIST` v2) | Exempt from 64 KiB cap; `128`-byte entries | Extended priority entry snapshot. |
| `37` | `0x8d118e8`<br>(`GET_JETSAM_KILL_COUNT`) | `band` (`pid` arg) `<= 210` (`0xD2`), `(buffersize & 3) == 0` | Copies up to `72` B (`18` `u32` kill-cause counters at `0xc21ee08 + 64 * band`); if `flags & 1`, atomically (`__swp`) zeroes counters. |
| `100` | `0x8d10ca0`<br>(`GRP_SET_PROPERTIES`) | `buffersize >= 0x38` (`56`-B group header/entries, `*buf == 1`), `flags & 8` OR `flags & 0x10` | `flags & 8`: batch priority set (same `1..9` / `10..20` clamps + `0x8d0c4c4`). `flags & 0x10`: updates coalition/name aging table (`qword_0xc2222e0`, 24-byte slots: 17-char proc name + `u32 <= 1` flag). |

---

### 1.3 `_vfs_purge` (`#455` at `0xfffffe00089ae768`) & `/usr/bin/purge`

1. **Gate**: Immediately checks `cr_uid != 0`; returns `EPERM (1)` if non-root.
2. **UBC File-Cache Flush**: Calls `vfs_iterate(0, 0x89ae7d4, NULL)`. For each mount, `0x89ae7d4` calls `vnode_iterate(mp, flags=130, 0x89ae80c, NULL)`. For every regular file (`v_type == 1` `VREG`) with `v_ubcinfo != NULL`, `0x89ae80c` calls:
   ```c
   ubc_msync(vp, 0, len, NULL, 6); // 0x02 UBC_PUSHALL | 0x04 UBC_INVALIDATE (NO 0x08 UBC_SYNC!)
   ```
   - `UBC_PUSHALL` (`0x02`) pushes both **dirty and precious** UBC pages to backing store (SSD writes), while `UBC_INVALIDATE` (`0x04`) invalidates clean cached pages (`vm_page_external_count`, `1232.41 MiB` on the live host).
3. **VM Pager Purge**: Checks `vfs.purge_vm_pagers` (`0xfffffe000c1a3de8`, init `1`, RW). When non-zero, calls `0x88c8398()`, `0x88a16c4()`, and `0x88a3fbc()`, walking three kernel VM pager lists (`0xc19bcb8`, `0xc19a670`, `0xc19a680`) and invoking `sub_0x886b240(pager, 4)` to discard clean/volatile pager pages.

---

### 1.4 `_system_override` (`#454` at `0xfffffe0008d8f0a0`)

- **Gate**: `priv 1003` (`sub_0x901c888`/`0x901cbe0`); rejects `(flags & 0x7FFFFFFFFFFFFFF8) != 0` with `EINVAL (22)`.
- **Valid `flags` bits**: bit `0` (`1`) refcounts/clears `dword_0xc1a48f0 = 0`; bit `1` (`2`) refcounts/sets `byte_0xc254964 = 1`; bit `2` (`4`) increments `qword_0xc2839f8`; bit `63` (`0x8000000000000000`) immediately cancels/restores state without sleeping; otherwise sleeps in `sub_0x8d8f2e8` (`msleep(..., pri=272, "system_override", timeout_ns)`).

---

### 1.5 Jetsam Pressure Levels & Freeze Internals

- **Available Memory Percentage (`0x887a910`)**: Updates `kern.memorystatus_level` (`0xc21d998`) as `100 * memorystatus_available_pages (0xc1aa674) / (max_mem >> 14)` and sets internal pressure `dword_0xc222330` in `{0=Normal, 1=Warning, 2=Urgent, 3=Critical}` unless suppressed by `dword_0xc222368 != 0` (latched by manual trigger — see §2.3).
- **Pressure Mapping (`kern.memorystatus_vm_pressure_level` handler `0x8d125b0`)**: Reads `0xc222330` and maps `[1..3]` through read-only `__TEXT` table `0xfffffe000702be28 = {2, 2, 4}`:
  - Internal `0` (`Normal`) $\to$ `1` (`NOTE_MEMORYSTATUS_PRESSURE_NORMAL`)
  - Internal `1` (`Warning`) $\to$ `2` (`NOTE_MEMORYSTATUS_PRESSURE_WARN`)
  - Internal `2` (`Urgent`) $\to$ `2` (`NOTE_MEMORYSTATUS_PRESSURE_WARN` — collapsed in userland ABI!)
  - Internal `3` (`Critical`) $\to$ `4` (`NOTE_MEMORYSTATUS_PRESSURE_CRITICAL`)
- **Jetsam Thread (`memorystatus_jetsam_thread` `0x8d06370` & `memorystatus_kill_top_process` `0x8d0a878`)**: Walks the `211` Jetsam priority bands (`0..210`). Aggressive Jetsam stops at band `100` (`FOREGROUND`) early only when lenient mode (`case 11`) recovered `>= 25%` `memorystatus_level`.
- **In-Kernel Freeze State Bits**: Although `memorystatus_control` freeze flavors are compiled out on `RELEASE_ARM64_T8103`, `task+1252` bits `0x1`/`0x2` (cleared under pressure in `0x8d127bc`) and `p_memstat_state (+1812)` bit `0x20` (`"tried to exit while being frozen"` at `0x8cd30e0`) remain in VM/Jetsam paths.

---

## 2. XNU VM Compressor, Pageout & Jetsam Sysctl Audit

`oid_kind` flag breakdown from SDK `<sys/sysctl.h>`: `0x80000000 = CTLFLAG_RD`, `0x40000000 = CTLFLAG_WR` (`0xc0000000 = CTLFLAG_RW`), `0x04000000 = CTLFLAG_MASKED`, `0x01000000 = CTLFLAG_KERN`, `0x00800000 = CTLFLAG_LOCKED`, `0x00400000 = CTLFLAG_OID2`, low nibble `2 = CTLTYPE_INT`, `3 = CTLTYPE_STRING`, `4 = CTLTYPE_QUAD`, `5 = CTLTYPE_STRUCT`.

### 2.1 Live & Effective Sysctls on `RELEASE_ARM64_T8103`

| Sysctl | `oid_kind` | Global (`arg1`) & Handler VA | Live Host Value | Live Kernel Behavior & Exact Mechanism |
|---|---|---|---|---|
| `vm.vm_page_background_mode` | `0xc0e00002` (`RW`) | `0xc21d660` (init `1`), `sysctl_handle_int` `0x8d03e74` | `1` | Checked in `0x8877bf8` (`vm_pageout_scan`), `0x888ce4c`, `0x888efec`, `0x888f8b4`. Setting `0` disables background-queue (`0xc1e2c40`) victim prioritization, shifting eviction onto foreground active/inactive pages. |
| `vm.vm_page_background_exclude_external` | `0xc0e00002` (`RW`) | `0xc21d664`, `0x8d03e74` | `0` | Excludes external (file-backed) pages from the background page queue when `1`. |
| `vm.vm_page_background_target` | `0xc0e00002` (`RW`) | `0xc21d668` (boot `min(5% pages, 50000)`), `0x8d03e74` | `19552` (`305.50 MiB`) | When `mode != 0 && background_count (0xc21d66c) > background_target`, `vm_pageout_scan` (`0x8877bf8`) pulls background-tagged pages first. Lowering drains bg pages faster; raising holds more inactive bg pages in RAM. |
| `vm.vm_page_donate_mode` | `0xc0e00002` (`RW`) | `0xc21d554` (init `1`), `0x8d03e74` | `1` | Enables donate tagging (`bits 4..5 = 2` in `0x888f8b4` for tasks with `task+1616 != 0`) and hysteresis queue `0xc1e2c00`. |
| `vm.vm_page_donate_target_high` | `0xc0e00002` (`RW`) | `0xc21d558` (`max_mem >> 17`), `0x8d03e74` | `61102` (`954.72 MiB`) | `0x888ce4c` latches `byte_0xc1e3808 = 1` when donate count exceeds `high`. |
| `vm.vm_page_donate_target_low` | `0xc0e00002` (`RW`) | `0xc21d55c`, `0x8d03e74` | `100` (`1.56 MiB`) | While `mode != 0 && byte_0xc1e3808 == 1`, `vm_pageout_scan` (`0x8877bf8`) drains `0xc1e2c00` **ahead of** `background` queue until count drops `< low`. |
| `vm.compressor_min_csegs_per_major_compaction` | `0xc0e00002` (`RW`) | `0xc1aa208` (init `30`), `0x8d03e74` | `30` | **Floor-clamped** (`max(val, 30)`) in `0x8828098` & `0x88299d8`. Writes `< 30` have no effect below `30`; raising (`> 30`) batches more segments before running major segment compaction. |
| `vm.vm_ripe_target_age_in_secs` *(exact name)* | `0xc0e00002` (`RW`) | `0xc1aa20c` (init `172800` = 48h), `0x8d03e74` | `172800` | Read in `0x8829354` (skips `MAJORQ` csegs younger than `ripe_age`) & `0x882aa7c` (triggers `AGEQ` swapout once oldest cseg age `>= ripe_age`). Raising reduces opportunistic NAND swapout when free pages exist; lowering accelerates SSD swapout. |
| `kern.memorystatus_purge_on_warning` | `0xc0e00002` (`RW`) | `0xc242c64` (init `2`), `0x8d03e74` | `2` | Passed as priority bin count (`0..7` across 3 purgeable groups) to `sub_0x8884a88(val, 1)` during `vm_pageout_scan` (`0x8877bf8`) when internal pressure `== 1` (`Warning`), and in `0x8d12610`. |
| `kern.memorystatus_purge_on_urgent` | `0xc0e00002` (`RW`) | `0xc242c68` (init `5`), `0x8d03e74` | `5` | Same mechanism when internal pressure `== 2` (`Urgent`). |
| `kern.memorystatus_purge_on_critical` | `0xc0e00002` (`RW`) | `0xc242c60` (init `8`), `0x8d03e74` | `8` | Same mechanism when internal pressure `>= 3` (`Critical`). |
| `kern.memorystatus.apps_idle_delay_time_ns` | `0xc0600002` (`RW`, **no `CTLFLAG_LOCKED`**) | Handler `0x8d053c4` | `10` | **UNITS TRAP**: Handler multiplies written `u32` directly by `dword_0xc194000` (`24,000,000` ticks/s)! Value `10` = **`10` seconds** (NOT 10 ns!). Feeds `0x8d0cba0` (`/5` normal, `/2` or `/1` on relaunch flags) & `0x8d0bec0` idle demotion timers. |
| `kern.memorystatus.sysprocs_idle_delay_time_ns` | `0xc0e00002` (`RW`) | Handler `0x8d052b4` | `10` | **Same UNITS TRAP**: value `10` = `10` seconds (`* 24,000,000` ticks/s) for system process idle aging. |
| `kern.vm_pressure_level_transition_threshold` | `0xc0e00002` (`RW`) | `0xc1aa6c0` (init `30`), `0x8d03e74` | `30` | Loaded at `0x887a9e8` inside `sub_0x887a910` (`memorystatus` pressure level evaluator) alongside `memorystatus_level` (`%`) and compressed segment counts. |
| `kern.memorypressure_manual_trigger` | `0x44e00002` (`WR\|MASKED`) | Handler `0x8d12610` | `0` *(hidden from `sysctl -a`)* | Encodes `(op_mode << 16) \| pressure_mask` (`op_mode` `1..6`; `pressure_mask` in `{1=Normal, 2=Warning, 4=Critical}`, `3` returns `EINVAL`). **LATCH TRAP**: writing `2` or `4` sets `dword_0xc222368 = 1`, **freezing automatic `sub_0x887a910` pressure updates** until reset by `0x10001` (`Normal`). `op_mode=4` (`0x40002`/`0x40004`) drains purgeable objects (`sub_0x88849c8`); `op_mode=2` (`0x20002`/`0x20004`) loops `sub_0x8d127bc(0)` notifying `vm_pressure` listeners. |
| `vfs.purge_vm_pagers` | `0xc0e00002` (`RW`) | `0xc1a3de8` (init `1`), `0x8d03e74` | `1` | Gates the 3 VM pager-list purges inside `_vfs_purge` (`0x89ae768`). |

### 2.2 Inert, Dead (`xref=0`), Gated, or Read-Only Sysctls (Traps)

| Sysctl | `oid_kind` | Global (`arg1`) / Handler VA | Live Host Value | Why Writes Do Nothing (or Only Read Metrics) |
|---|---|---|---|---|
| `vm.compressor_eval_period_in_msecs` | `0xc0e00002` | `0xc1aa210` (init `250`) | `250` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** *(Explicitly supersedes earlier note in `findings/08c-xnu-sched-vm-iosa.md` assuming active eval gating: `RELEASE_ARM64_T8103` has zero code reads of all 6 timing/thrashing OIDs below.)* |
| `vm.compressor_sample_min_in_msecs` | `0xc0e00002` | `0xc1aa214` (init `500`) | `500` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** |
| `vm.compressor_sample_max_in_msecs` | `0xc0e00002` | `0xc1aa218` (init `10000`) | `10000` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** |
| `vm.compressor_thrashing_threshold_per_10msecs` | `0xc0e00002` | `0xc1aa21c` (init `50`) | `50` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** |
| `vm.compressor_thrashing_min_per_10msecs` | `0xc0e00002` | `0xc1aa220` (init `20`) | `20` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** |
| `vm.compressor_timing_enabled` | `0xc0e00002` | `0xc21d550` | `0` | **`0` xrefs in `__TEXT_EXEC` — DEAD.** |
| `vm.lz4_threshold`, `vm.wkdm_reeval_threshold`, `vm.lz4_max_*`, `vm.lz4_run_*`, `vm.lz4_profitable_bytes` | `0xc0e00002` | `0xc1aa62c..0xc1aa648` | `12288`, `1536`, `0`, `-1`, `0`, `-1`, `0`, `0` | **GATED DEAD ON STOCK BOOT**: Read only inside `0x8836c68` when `dword_0xc19a598 == 2` (`-vm_compressor_hybrid` boot-arg checked in `0x8836ff4`). On stock boot (`0xc19a598 == 0`), Apple Silicon runs hardware `__asm { WKDMC X1, X0 }` unconditionally (`vm.lz4_compressions: 0` over `1.21 TB` input). |
| `vm.darkwake_mode` | `0xc0e00002` | `arg1=0`, hnd `0x8d01f4c` | `0` | **NO-OP WRITE TRAP**: `0x8d01f4c` passes `ldrsw x1, [0xc21d93c]` by **value** into `sysctl_io_number` (`0x8d03bc4`) using stack `&tmp`, rejects `>= 2` with `EINVAL (22)` (`"Error: Invalid value passed to darkwake sysctl. Acceptable: 0 or 1."`), and returns `0` **without storing `tmp` back to `0xc21d93c`**. |
| `vm.memory_pressure` | `0x80e00002` (`RO`) | `0xc242c5c`, `0x8d03e74` | `0` | Read-only legacy indicator (`0` `__TEXT_EXEC` ADRP+offset xrefs observed). |
| `vm.compressor_mode`, `vm.compressor_is_active`, `vm.swap_enabled`, `vm.compressor_swapout_target_age`, `kern.memorystatus_level` | `0x80e00002` (`RO`) | `0xc1aa204`, `0xc21d4c0`, `0xc243018`, `0xc21d4c4`, `0xc21d998` | `4`, `1`, `1`, `0`, `45` | Read-only kernel state/telemetry (`EPERM`/rejected on write). |
| `kern.memorystatus_vm_pressure_level` | `0x84e00002` (`RO\|MASKED`) | `arg1=0`, hnd `0x8d125b0` | `1` | Read-only mapped pressure (`1=Normal, 2=Warning|Urgent, 4=Critical`). |

*(Note: `vm.swapfileprefix` has `kind=0xc1e00003`, `arg1=0xc1aa224`, `arg2=1023`, `hnd=0x8d0420c` — `RW` 1024-byte string `"/System/Volumes/VM/swapfile"`.)*

---

## 3. `dasd.arm64e` (Duet Activity Scheduler) & `runningboardd.arm64e`

### 3.1 Daemon Architecture & Privilege Footprint
- **Sandbox & Elevation**: Profile `com.apple.dasd`. Self-elevates priority/inactive protection at launch via `memorystatus_control(14, getpid(), 1, 0, 0)` (minimum Jetsam floor band `40`).
- **Entitlements (`codesign -d --entitlements`)**: Holds `com.apple.private.memorystatus`, `com.apple.private.darkwake`, `com.apple.private.kernel.override-cpumon`, `com.apple.rootless.storage.duet`, `com.apple.private.tcc.allow`, etc.
- **`runningboardd.arm64e`**: Thin `5`-function Mach-O executable launching `[RBDaemon run]` from `RunningBoard.framework` followed by `CFRunLoopRun()`. All assertion/Jetsam policy logic resides in `RunningBoard.framework` (`shared_cache`).

### 3.2 All 28 Active macOS Policies (`+[_DASPolicyManager initializeAllPolicies]` `0x100060540`)
Policy decisions map to numeric scores: **`0` (`CanProceed`)**, **`33` (`MustNotProceed`)**, **`67` (`MayProceed`)**, **`100` (`AbsolutelyMustNotProceed`)**, **`200` (`AbsolutelyMustProceed`)**.

Registered macOS policy classes in `0x100060540`:
`_DASBatteryLevelPolicy`, `_DASChargeRatePolicy`, `_DASThermalPolicy`, `_DASRequiresPluggedInPolicy`, `_DASPowerNapPolicy`, `_DASNetworkQualityPolicy`, `_DASNetworkPolicy`, `_DASDataBudgetPolicy`, `_DASDeviceActivityPolicy`, `_DASAppResumeInactivityPolicy`, `_DASApplicationPolicy`, `_DASBootTimePolicy`, `_DASCallInProgressPolicy`, `_DASCPUUsagePolicy`, `_DASDefaultPairedPolicy`, `_DASDiskUsagePolicy`, `_DASEnergyBudgetPolicy`, `_DASFileProtectionPolicy`, `_DASGroupPolicy`, `_DASLowPowerModePolicy`, `_DASMemoryPressurePolicy`, `_DASPhotosPolicy`, `_DASSleepWakePolicy`, `_DASInCarPolicy`, `_DASBackupPolicy`, `_DASWatchSyncPolicy`, `_DASConsoleModePolicy`, `_DASLimitsPolicy`.

*(Dead code note: `_DASSwapPredictionManager` at `0x100080194..0x100087208` calls `memorystatus_control(100, 0, 16, ...)` and `(3, 0, 128, ...)` internally, but is unreferenced by `-[_DASDaemon start]`. `_DASCustomSystemConstraintsPolicy` is omitted from the 28 registered policies.)*

### 3.3 Exact Activity Dispatch Gate (`-[_DASDaemon shouldActivity:runWithActivities:atDate:]` `0x10009daa8`)

Execution evaluates in strict sequence:
1. Already-running check.
2. Timewise eligibility window (`startAfter` / `startBefore`).
3. **`pausedParametersApplyToActivity:` (`0x10009c488`)** — **evaluated BEFORE all 28 policies**. If matched, short-circuits to deny immediately without disturbing XPC connections or BGSystemTask registrations.
4. **`scoreForActivity:withState:response:` (`0x10005b9a4`)** — aggregates all 28 policies.

### 3.4 Key Resource/Power Gates & Suppression Levers

| Policy / Mechanism | Exact Symbols / Addresses | Observed Behavior & Traps |
|---|---|---|
| **`testingDefaults` `pausedParameters`** *(Best Clean Lever)* | `loadTestingDefaults` `0x10009039c`<br>`pausedParametersApplyToActivity:` `0x10009c488` | Reads `com.apple.dasd.testingDefaults` user defaults with **NO `os_variant_has_internal_diagnostics` / `isInternalBuild` guard**. Expects key `"pausedParameters"` containing `"validUntil"` as a future `CFAbsoluteTime` (`+[NSDate dateWithTimeIntervalSinceReferenceDate:]` — expired entries **self-delete**!). Supports `"anyTypes"` (`"maintenance"`, `"background"`, `"utility"`, `"intensive"`, `"network"`, `"plugin"`, `"inactivity"`, `"fastpass"`, `"icpl"`, `"userinitiated"`), `"allTypes"`, `"activities"`, `"exceptTypes"`. Requires `launchctl kickstart -k system/com.apple.dasd`. |
| **`deviceInUse` Override** | `_DASDeviceActivityPolicy` `0x10003f310..0x10003fb9c` | Reads `com.apple.duetactivityscheduler` boolean `"deviceInUse"`. When `YES`, sets `_considerAlwaysActive`, forcing `33` (`MustNotProceed`) on every activity requiring device inactivity (e.g. heavy indexing/maintenance). Requires `dasd` restart. |
| **`console_mode_changed` Notification** | `_DASConsoleModePolicy` `0x10002d3c0..0x10002d964` | Registers `notify_register_dispatch("com.apple.system.console_mode_changed", ...)`. Any non-zero notify state forces denial for `< UserInitiated` activities unless `relatedApplications` matches the focal/front app. Does **not** require `dasd` restart if caller sets notify state (subject to `notifyd` state persistence/permissions). |
| **Low Power Mode (`AC` Trap)** | `_DASLowPowerModePolicy` `0x100028e28` | **TRAP**: Explicitly returns unenforced (`CanProceed`/`MayProceed`) whenever `pluginStatus == YES && batteryLevel >= 30`. Low Power Mode in macOS does **not** throttle `dasd` maintenance when plugged in! |
| **Memory Pressure (`Critical`-Only Trap)** | `_DASMemoryPressurePolicy` `0x100047098..0x100047708` | Polls `kern.memorystatus_vm_pressure_level` every `15 s` (`0x37E11D600` ns) and returns `33` (`MustNotProceed`) **only when `(level & 4) != 0` (`Critical`)** — Warning (`2`) and Urgent (`2`) do **not** block `dasd` scheduling! |
| **Thermal Policy** | `_DASThermalPolicy` `0x100051818..0x100052374` | Returns `100` (`AbsolutelyMustNotProceed`) at thermal pressure `level >= 3` (`Trapping >= 40` / `Sleeping >= 50`). |
| **Sysdiagnose Notification** *(Avoid)* | `"com.apple.sysdiagnose.sysdiagnoseStarted"` | One-shot suspend of currently active tasks `< UserInitiated || isIntensive`; does not block future dispatches and triggers external sysdiagnose listeners. |
| **XPC Client Gate** | `_DASDaemonClient` `0x1000bccd8`, `0x1000bcae0`, `0x1000b8114`, `0x1000b79b0` | `pauseWithParameters:`, `enterTestModeWithParameters:`, and `disableAppRefreshForApps:` reject `_restricted != 0` (require `com.apple.duet.activityscheduler.allow`). `updateSystemConstraintsWithParameters:` (`0x1000b79b0`) omits the `_restricted` check, but targets `_DASCustomSystemConstraintsPolicy` which is inactive on macOS. |

---

## 4. Actionable `m1ctl` Levers Matrix (8 GiB Apple M1)

### 4.1 Safe / Clean Operational Levers

| Lever | Exact Syscall / Sysctl / Command Recipe | Privilege / Entitlement | Expected 8 GiB Effect (RAM / Latency / Power / SSD) |
|---|---|---|---|
| **Suppress opportunistic `dasd` background churn (`pausedParameters`)** | Write future `CFAbsoluteTime` (`python3 -c 'import time; print(time.time()-978307200+86400)'`) + `"anyTypes": ["maintenance", "utility", "intensive"]` into `com.apple.dasd.testingDefaults` `"pausedParameters"` (e.g. `/Library/Preferences/com.apple.dasd.testingDefaults.plist`), then `sudo launchctl kickstart -k system/com.apple.dasd` | `root` (writes `/Library/Preferences` + kickstarts daemon; **no private Apple entitlement needed**) | Immediately halts scheduled Spotlight/Photos/Time-Machine/CTS maintenance & CPU-intensive background launches in `0x10009c488` while keeping `XPC` / `BGSystemTask` / `runningboardd` IPC healthy; reduces background swap growth and wattage on battery & AC (note LPM alone ignores AC `>= 30%`). Reversible by deleting key + kickstarting `dasd`. |
| **Force `dasd` `deviceInUse` (`requiresDeviceInactivity` block)** | `sudo defaults write /Library/Preferences/com.apple.duetactivityscheduler.plist deviceInUse -bool YES && sudo launchctl kickstart -k system/com.apple.dasd` | `root` | Blocks all inactivity-gated tasks (`33 MNP`) in `_DASDeviceActivityPolicy` (`0x10003f310`) without suppressing active user-initiated transfers. Reversible via `defaults delete` + kickstart. |
| **Reduce opportunistic NAND swapout on 8 GiB M1** | `sudo sysctl -w vm.vm_ripe_target_age_in_secs=604800` *(7 days vs default `172800` / 48 h; note exact OID name)* | `root` | Prevents `AGEQ` swapout (`0x882aa7c`) and `MAJORQ` skipping (`0x8829354`) driven purely by idle segment age; keeps compressed pages (`~1.54 GiB` holding `~5.11 GiB` on live host) in RAM until actual free-page scarcity hits. Reduces SSD wear; reversible instantaneously. |
| **Read pressure / headroom cleanly without privilege** | Syscall `#453` (`memorystatus_get_level(&pct)`) + `sysctl -n kern.memorystatus_vm_pressure_level` | **Unprivileged** | Zero overhead read of `0xc21d998` (`45%` live) and mapped pressure `{1, 2, 4}` for `m1ctl` telemetry dashboards. |
| **Protect latency-critical daemon from low-band idle Jetsam** | `memorystatus_control(14, pid, 1, 0, 0)` (`ELEVATED_INACTIVEJETSAMPRIORITY_ENABLE`) | `root` OR `com.apple.private.memorystatus` | Pins inactive Jetsam minimum floor to band `40` (`0x28`), matching `dasd`'s own self-protection against idle Jetsam under swap pressure. |

### 4.2 Conditional / Tradeoff-Heavy Levers

| Lever | Exact Recipe | Privilege / Entitlement | Effect & Quantified Tradeoff on 8 GiB M1 |
|---|---|---|---|
| **Manual page-cache + VM-pager purge** | Syscall `#455` `_vfs_purge()` (or `/usr/bin/purge` as `root`); verify `vfs.purge_vm_pagers=1` | **`root` ONLY** (`EPERM` for non-root even with entitlements) | Reclaims clean external file cache (`vm.vm_page_external_count` = `1232.41 MiB` live; realistic net free gain typically **~300–1,000 MiB** depending on active/wired/xpmapped share `337.52 MiB`) and clean pager objects. **Cost**: `UBC_PUSHALL` triggers SSD writes for dirty/precious pages and causes immediate cold-cache disk re-fault latency spikes right after purge. Use sparingly before heavy ML/build runs, never in a tight loop. |
| **Adjust `background` / `donate` pageout queues** | `sudo sysctl -w vm.vm_page_background_target=4096` (`64 MiB` vs `305.50 MiB` live) or adjust `vm.vm_page_donate_target_high` | `root` | Forces `vm_pageout_scan` (`0x8877bf8`) to evict/compress background-tagged pages sooner (`12398` = `193.72 MiB` live), preserving foreground memory at the cost of higher background app reload/compression CPU. **Never** set `background_mode=0` or `donate_mode=0`. |
| **Tune app/sysproc idle aging window** | `sudo sysctl -w kern.memorystatus.apps_idle_delay_time_ns=5` *(5 seconds — NOT nanoseconds!)* | `root` *(note `apps_idle_delay_time_ns` lacks `CTLFLAG_LOCKED`)* | Halves delay before idle background apps drop to lower Jetsam priority bands and become candidates for faster Jetsam/background reclaim (`0x8d0cba0`). Too low (`0`/`1`) risks killing paused background utilities prematurely. |
| **Batch compressor major compaction** | `sudo sysctl -w vm.compressor_min_csegs_per_major_compaction=60` | `root` *(clamped `>= 30`)* | Slightly defers major segment defragmentation (`0x8828098`, `0x88299d8`), saving small CPU bursts at the cost of minor compressor RAM fragmentation (`~50–150 MiB`). Lowering `< 30` is clamped to `30`. |
| **Aggressively lower purge thresholds** | `sudo sysctl -w kern.memorystatus_purge_on_warning=4 kern.memorystatus_purge_on_urgent=7` | `root` | Increases purgeable volatile object reclamation (`0x8884a88` bins `0..7`) at `Warning`/`Urgent` pressure before Jetsam kills start; frees cached purgeable buffers inside apps/caches (~tens to low hundreds of MiB). |

### 4.3 Risky, Trap, Panic-Prone, or Dead Levers (Do **NOT** Ship in `m1ctl`)

| Lever / Knob | Why It Fails, Traps, or Risks System Instability / Data Loss |
|---|---|
| **`kern.memorypressure_manual_trigger` (`2` / `4`)** | **Kernel State Latch Trap**: Writing Warning (`2`) or Critical (`4`) sets `dword_0xc222368 = 1` in `0x8d12610`, **disabling automatic `sub_0x887a910` VM pressure recalculation** until manually cleared with `0x10001`. Also triggers `sub_0x8d127bc(0)` pressure notifications (`op_mode=2`) or forced purgeable drains (`op_mode=4`), breaking normal OS memory-pressure hysteresis. |
| **Disabling `vm.vm_page_background_mode=0` or `vm.vm_page_donate_mode=0`** | Starves `vm_pageout_scan`'s background (`0xc1e2c40`) and donate (`0xc1e2c00`) victim queues, forcing foreground active/working-set pages into compression/swap and degrading interactive UI latency. |
| **`memorystatus_control` freeze flavors (`18, 19, 20, 22..34, 36, 38..99`)** | **Dead on `RELEASE_ARM64_T8103`**: All compile to `EINVAL (22)` in `_memorystatus_control` (`0x8d0fd10`). Also note the unprivileged whitelist `{18, 19, 24}` all hit `EINVAL`. |
| **Aggressive `memorystatus_control(2/100)` priority demotions to band `<= 0` or `>= 100`** | Demoting system daemons (`WindowServer`, `launchd` helpers, `dasd`, audio/XPC services) risks `SIGKILL` Jetsam loops, WindowServer crashes, or IPC storms; bands `1..9` require `com.apple.private.internal-jetsam-range` anyway and `10..20` clamp to `0`. |
| **`vm.compressor_eval_period_in_msecs` & `vm.compressor_*_msecs` / `thrashing_*` / `timing_enabled`** | **Dead Sysctls (`0` `__TEXT_EXEC` xrefs)**: Writing succeeds cleanly (`sysctl_handle_int`) with **zero runtime effect** on stock `RELEASE_ARM64_T8103`. |
| **`vm.lz4_threshold` / `vm.wkdm_reeval_threshold` / `vm.lz4_*`** | **Dead Without `-vm_compressor_hybrid` Boot-Arg**: Stock M1 uses hardware `WKDMC` exclusively (`0xc19a598 == 0`). Mutating `vm.lz4_*` alters unused variables only. |
| **`vm.darkwake_mode`** | **No-Op Write Handler (`0x8d01f4c`)**: Validates `0`/`1`, discards input without writing `0xc21d93c`, returns `0`. |
| **`notify_post("com.apple.sysdiagnose.sysdiagnoseStarted")`** | Only pauses currently running `< UserInitiated || isIntensive` tasks once and emits side-effects to sysdiagnose observers; use `dasd` `pausedParameters` instead. |
| **`dasd` Low Power Mode when plugged in** | `_DASLowPowerModePolicy` (`0x100028e28`) explicitly ignores LPM whenever AC is connected and battery `>= 30%`. |
