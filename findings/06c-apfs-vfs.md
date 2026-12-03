# APFS (`com.apple.filesystems.apfs`) Performance, Caching, Flush/Barrier & I/O Tuning Knobs

**Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.filesystems.apfs` (`apfs-2332.140.13`, `2026/01/20`, compiled `Jan 20 2026 23:45:11`, IDA imagebase `0xfffffe0007b1b3d0`, SHA-256 `65d7eb97c8d261c8d9d58746351ba4c769a93a168684de3436b61f45f767ad42`)  
**Live Host Cross-Reference**: `MacBookAir10,1` (`Darwin 24.6.0`, `RELEASE_ARM64_T8103`, macOS `15.7.4` `24G517`, `hw.memsize = 8589934592` / 8 GiB, `hw.physicalcpu = 8`, `hw.ncpu = 8`, `kern.bootargs = amfi_get_out_of_my_way=1 -v`)

---

## Executive Summary

1. **Boot-Arg Surface (39 call sites, 26 unique boot-args; `RELEASE` vs. `DEVELOPMENT`)**:
   - `nm -u` confirms `com.apple.filesystems.apfs` imports `_PE_parse_boot_argn` (`0xfffffe000c4e5dc8` `__auth_got` -> kernel `0xFFFFFE0008FEEA4C`), and imports **neither** `_PE_parse_boot_arg_str` nor `_PE_i_can_has_debugger`.
   - All 39 `BL 0xFFFFFE0008FEEA4C` sites are active in `RELEASE`; only `-arv_allow_fv` (`_apfs_filevault_allowed` `0xfffffe000ba5d674`) is additionally gated on `sysctlbyname("kern.development")` (`0xFFFFFE0008D04F0C`).
   - Key `RELEASE` performance/caching/I/O boot-args: `apfs_obj_cache_size`, `apfs_obj_mem_mgr`, `apfs_specread_threads`, `apfs_swcrypto_threads`, `apfs_swcrypto_{sbufcount,lbufcount,sbufsize,lbufsize}`, `apfs_lowspc_inline_unlink_min`, `-apfs_no_bc_defrag`, and `apfs_rangelist_verification`.
2. **Sysctl OIDs (29 defined, 21 visible in `sysctl -a`, 7 `CTLFLAG_MASKED`)**:
   - `_apfs_sysctl__vfs_generic_apfs_fusion_rc_promotion_size_limit_mb_chain` (`0xfffffe00086ee6d0`) registers **1** node (`vfs.generic.apfs`) and **28** leaf OIDs via `_sysctl_register_oid` (`0xFFFFFE0008D0393C`) in `__ZL21external_module_allocv` (`0xfffffe000b9af2c4`).
   - **21** OIDs appear in live `sysctl -a`, and **19** of those appear in `sysctl -aW` on `RELEASE_ARM64_T8103` (`vfs.generic.apfs.allocated` is read-only `0x80c00004`, while `vfs.generic.apfs.proc_free_blocks_threshold` appears in `sysctl -aW` but requires entitlement `com.apple.private.apfs.free-blocks-threshold` inside `_handle_proc_free_blocks_threshold`).
   - **7** additional OIDs (`wbc_bypass`, `oc_dirty_threshold`, `oc_voluntary_flush`, `nx_allow_all_external_mounts`, `authapfs_state`, `alloc_inject_ctl`, `rosp`) carry `CTLFLAG_MASKED` (`0x04000000`), hiding them from `sysctl -a` enumeration while still responding to direct `sysctl vfs.generic.apfs.<name>` queries (except `alloc_inject_ctl` which unconditionally returns `EPERM` = `1`).
   - **5** `sysctlbyname` (`0xFFFFFE0008D04F0C`) calls dynamically size APFS structures from `hw.memsize`, `hw.ncpu`, `hw.physicalcpu`, and gate `kern.development`.
3. **Flush/Barrier, Caching, Prefetch, Crypto, Compression & Space Reclaim**:
   - `F_FULLFSYNC` (`51` -> `_handle_fullfsync` `0xfffffe000ba3b818`) calls `tx_finish(nx, 0x11)`, whereas `F_BARRIERFSYNC` (`85` -> `_handle_barrierfsync` `0xfffffe000ba3c088`) calls `tx_finish(nx, 0x1)`. On the device layer, `_vnode_dev_barrier` (`0xfffffe000b98ece0`) issues `DKIOCSYNCHRONIZE` (`0x80186416`) with `dk_synchronize_t.options = 2` (barrier) when `a2 == 0 && (dev_features & 2) != 0`, or `0` (full cache flush).
   - `F_SPECULATIVE_READ` (`101` -> `_handle_speculative_read` `0xfffffe000ba48330`) checks XNU memory pressure level `< 3` and dispatches 1 MiB chunked `apfs_pagein` preloads to `apfs_specread_worker` threads (`3` by default). `F_RDADVISE` (`44` -> `_handle_rdadvise` `0xfffffe000ba3c130`) prefetches AuthAPFS integrity hashes via `bt_iterate_prefetch` for extents >= 1 MiB.

---

## 1. Boot-Arg Checks (`PE_parse_boot_argn`)

`nm -u` proves `com.apple.filesystems.apfs` imports only `_PE_parse_boot_argn` (`0xfffffe000c4e5dc8`, direct kernel target `0xFFFFFE0008FEEA4C`). It does **not** import `_PE_parse_boot_arg_str` or `_PE_i_can_has_debugger`. All **39** `BL 0xFFFFFE0008FEEA4C` call sites (across **26** unique boot-arg names) are active on `RELEASE`, except `-arv_allow_fv` which additionally requires `kern.development != 0`.

### 1.1 Complete Inventory of All 39 `PE_parse_boot_argn` Call Sites

| Boot-Arg | Function & Call Site VA | Gate (`RELEASE` vs Dev) | Effect / Bounds |
|---|---|---|---|
| `-apfs_no_bc_defrag` | `__ZL21external_module_allocv` (`0xfffffe000b9af108`) | `RELEASE` | Sets `bootarg_disable_bootcache_defrag = 1` (`0xfffffe000c4e5b28`); disables `APFSIOC_BC_OPTIMIZE_INODES` (`_handle_bc_optimize_inodes`, returns `ENOTSUP=45`). |
| `-apfs_flink_panic` | `__ZL21external_module_allocv` (`0xfffffe000b9af148`) | `RELEASE` | Sets `bootarg_firmlink_destitch_panics = 1` (`0xfffffe000c4e5b08`). |
| `apfs_spec_telemetry` / `-apfs_spec_telemetry` | `__ZL21external_module_allocv` (`0xfffffe000b9af184`, `0xfffffe000b9af1b0`) | `RELEASE` | Sets `spec_telem_enablement = 1` (`0xfffffe000c4e5b24`) for speculative download telemetry. |
| `apfs_rangelist_verification` | `__ZL21external_module_allocv` (`0xfffffe000b9af208`) | `RELEASE` | Sets `apfs_rangelist_verification_mode` (`0xfffffe000c4e5b8c`), also exposed via `vfs.generic.apfs.rangelist_verification_mode`. |
| `apfs_swcrypto_threads` | `_internal_module_resources` (`0xfffffe000b9b0b70`) | `RELEASE` | Software crypto threadpool worker count; default `4`, clamped to `[1, 4]` when set. |
| `apfs_ier_log_level` | `_internal_module_resources` (`0xfffffe000b9b0c58`) | `RELEASE` | Parses 4-byte integer for immediate encryption rolling log level. |
| `apfs_corruption_panics` | `_apfs_module_start` (`0xfffffe000b9d64bc`) | `RELEASE` | Sets `apfs_corruption_panics` (`0xfffffe000c4e5c40`). |
| `apfs_lowspc_inline_unlink_min` | `_apfs_module_start` (`0xfffffe000b9d661c`) | `RELEASE` | Sets `apfs_lowspace_min_inline_unlink_blocks_threshold` (`0xfffffe000c4e4620`), clamped `>= 8` blocks; checked in `_apfs_vnop_remove` (`0xfffffe000b9fc868`). |
| `apfs_swcrypto_sbufcount` | `AppleAPFSContainerScheme::start` (`0xfffffe000b9db60c`) | `RELEASE` | Small crypto buffer count; default `64`, clamped `[8, 0x1000000 / sbufsize]`. |
| `apfs_swcrypto_lbufcount` | `AppleAPFSContainerScheme::start` (`0xfffffe000b9db630`) | `RELEASE` | Large crypto buffer count; default `512`, clamped `[8, 0x8000000 / lbufsize]`. |
| `apfs_swcrypto_sbufsize` | `AppleAPFSContainerScheme::start` (`0xfffffe000b9db650`) | `RELEASE` | Small crypto buffer size; default `0x4000` (16 KiB), 16 KiB-aligned, clamped `[0x4000, 0x10000]`. |
| `apfs_swcrypto_lbufsize` | `AppleAPFSContainerScheme::start` (`0xfffffe000b9db670`) | `RELEASE` | Large crypto buffer size; default `0x10000` (64 KiB), 16 KiB-aligned, clamped `[0x10000, 0x100000]`. |
| `-apfs_newvf_enabled` | `AppleAPFSContainer::volumeCreate` (`0xfffffe000b9bf664`), `_handle_unmount_crypto_hint` (`0xfffffe000ba429fc`) | `RELEASE` | Enables new volume-format / `AKSFileSystemKeyServices` `set_last_user` hint path. |
| `-apfs_vm_edtforce` | `AppleAPFSContainer::volumeCreate` (`0xfffffe000b9bffb0`) | `RELEASE` | Forces EDT `/filesystems-props` `"apfs-crypto-disabled"` check during volume creation. |
| `apfs_encryption_rolling_optin` | `AppleAPFSUserClient::methodVolumeCryptoOperation` (`0xfffffe000b9cc1d0`) | `RELEASE` | Reads 4-byte opt-in flag during encryption rolling ioctl/method. |
| `-apfs_pfkur_disable` | `_apfs_vnop_exchange` (`0xfffffe000b9ea404`), `_pfkur_enqueue_upgrade_prot_class` (`0xfffffe000ba06730`), `_is_pfkur_enabled` (`0xfffffe000ba06d58`), `_pfkur_stop` (`0xfffffe000ba06db8`), `_pfkur_start` (`0xfffffe000ba07070`), `_pfkur_debug_enter` (`0xfffffe000ba127fc`), `_pfkur_resume` (`0xfffffe000ba129b4`), `_apfs_vfsop_unmount` (`0xfffffe000ba30ca4`), `_handle_share_range` (`0xfffffe000ba4b8d4`), `_clone_item` (`0xfffffe000ba7c49c`) | `RELEASE` | Disables background protection-class key upgrade rolling (`pfkur`, 10 call sites; `_pfkur_start` / `_pfkur_stop` / `_pfkur_debug_enter` return `78` = `ENOSYS`). |
| `-apfs_kbnh_disable` | `_apfs_vfs_ioctl` (`0xfffffe000ba27ae4`), `_apfs_vfsop_unmount` (`0xfffffe000ba30d48`), `_apfs_kbn_handler_start` (`0xfffffe000ba34e74`) | `RELEASE` | Disables async keybag notification handler thread (`_apfs_kbn_handler_start` returns `45` = `ENOTSUP`). |
| `-arv_allow_fv` | `_apfs_filevault_allowed` (`0xfffffe000ba5d748`) | `kern.development != 0` | Permits FileVault when ARV seal is broken **only** if `sysctlbyname("kern.development") != 0`. |
| `rd`, `rootdev` | `_rootedRamdisk` (`0xfffffe000ba5d7dc`, `0xfffffe000ba5d7f4`) | `RELEASE` | Checks for `md*` RAM-disk root device (`/dev/md?`). |
| `aks_default_class` | `_apfs_mount` (`0xfffffe000ba8f800`), `_er_state_init` (`0xfffffe000baba710`) | `RELEASE` | Overrides default protection class (`[1, 6]`; invalid/unset defaults to `3` = Class C). |
| `-apfs_crypto_leak_panics` | `_crypto_cache_destroy` (`0xfffffe000bac34e0`) | `RELEASE` | Preserves leaked crypto objects on destroy instead of force-freeing. |
| `apfs_obj_cache_size` | `_nx_mount` (`0xfffffe000bac67dc`) | `RELEASE` | Overrides metadata object cache size (in container blocks, rounded up to multiple of `1024`). |
| `apfs_obj_mem_mgr` | `_obj_mem_mgr_init` (`0xfffffe000bacbdbc`) | `RELEASE` | Bitmask controlling Object Memory Manager (`0x1` policy, `0x2` unsupported/cleared, `0x4` init debug log). |
| `apfs_specread_threads` | `_specread_work_queue_init` (`0xfffffe000bafa5e0`) | `RELEASE` | Speculative read worker thread count; default `3`, clamped `[1, 8]` when set. |

### 1.2 Verified Hex-Rays Snippets for Performance/Caching Boot-Args

```c
// _internal_module_resources (0xfffffe000b9b0888, call at 0xfffffe000b9b0b70)
v22 = 0;
v13 = PE_parse_boot_argn("apfs_swcrypto_threads", &v22, 4); // 0xFFFFFE0008FEEA4C
v14 = v22;
if ( v22 >= 4 ) v14 = 4;
if ( v14 <= 1 ) v14 = 1;
if ( v13 == 0 ) v14 = 4;

// _specread_work_queue_init (0xfffffe000bafa448, call at 0xfffffe000bafa5e0)
v4 = PE_parse_boot_argn("apfs_specread_threads", &v13, 4); // 0xFFFFFE0008FEEA4C
v5 = v13;
if ( v13 >= 8 ) v5 = 8;
if ( v5 <= 1 ) v5 = 1;
if ( v4 == 0 ) v5 = 3;

// _obj_mem_mgr_init (0xfffffe000bacbc50, call at 0xfffffe000bacbdbc)
sysctlbyname("hw.memsize", &v10, &v9, 0, 0); // 0xFFFFFE0008D04F0C
if ( HIDWORD(v5) >= 0x7D ) v6 = 0x280000000LL; // >= 500 GiB -> cap at 10 GiB
else v6 = v5 / 0x32;                           // 2% of RAM (~163.8 MiB on 8 GiB M1)
PE_parse_boot_argn("apfs_obj_mem_mgr", &v11, 4);
if ( (v11 & 2) != 0 ) { v11 &= ~2u; /* policy not yet supported */ }

// AppleAPFSContainerScheme::start (0xfffffe000b9db490, calls at 0xfffffe000b9db60c..670)
if ( !PE_parse_boot_argn("apfs_swcrypto_sbufcount", &sbufcount, 4) ) sbufcount = 64;
if ( !PE_parse_boot_argn("apfs_swcrypto_lbufcount", &lbufcount, 4) ) lbufcount = 512;
if ( !PE_parse_boot_argn("apfs_swcrypto_sbufsize",  &sbufsize,  4) ) sbufsize  = 0x4000;
if ( !PE_parse_boot_argn("apfs_swcrypto_lbufsize",  &lbufsize,  4) ) lbufsize  = 0x10000;
```

---

## 2. Sysctl OIDs Registered & Read (`sysctl_register_oid` / `sysctlbyname`)

### 2.1 Registered OIDs (`vfs.generic.apfs.*`) vs. Live `MacBookAir10,1` State

In `__ZL21external_module_allocv` (`0xfffffe000b9af0c4`, loop at `0xfffffe000b9af2b8`), APFS walks the linked list rooted at `_apfs_sysctl__vfs_generic_apfs_fusion_rc_promotion_size_limit_mb_chain` (`0xfffffe00086ee6d0`) and calls `_sysctl_register_oid` (`0xFFFFFE0008D0393C`, `0xfffffe000b9af2c4`) for all **29** OIDs (`_apfs_module_stop` `0xfffffe000b9d66d8` unregisters the same chain via `_sysctl_unregister_oid` `0xFFFFFE0008D03A30`).

Flags decoded from XNU `<sys/sysctl.h>`: `CTLFLAG_RD = 0x80000000`, `CTLFLAG_WR = 0x40000000`, `CTLFLAG_RW = 0xC0000000`, `CTLFLAG_MASKED = 0x04000000`, `CTLFLAG_LOCKED = 0x00800000`, `CTLFLAG_OID2 = 0x00400000`, `CTLTYPE_NODE = 1`, `CTLTYPE_INT = 2`, `CTLTYPE_QUAD = 4`.

| Sysctl Name (`vfs.generic.apfs.*`) | OID VA / Symbol | `oid_kind` | Binary Default (`arg1`) | Handler / Validation | Live `sysctl -a` / `-aW` / Direct Value | Description |
|---|---|---|---|---|---|---|
| *(node)* `vfs.generic.apfs` | `0xfffffe000c4e4680` `_sysctl__vfs_generic_apfs` | `0xc0400001` (`RW\|NODE`) | `_sysctl__vfs_generic_apfs_children` | `0x0` | Node | `"APFS file system"` |
| `allocated` | `0xfffffe000c4e46e0` | `0x80c00004` (`RD\|LOCKED\|QUAD`) | `_apfs_allocated_mem_total` (`0`) | `_sysctl_handle_quad` | `-a`: `72701191` (`-aW`: No, RO) | `"APFS Memory allocated"` |
| `wbc_bypass` | `0xfffffe000c4e4740` | `0xc4400002` (`RW\|MASKED\|INT`) | `_apfs_wbc_bypass` (`0`) | `_sysctl_handle_int` | Hidden in `-a`/`-aW` (`MASKED`); direct: `0` | `"Bypass APFS Writeback Cache"` |
| `oc_dirty_threshold` | `0xfffffe000c4e47a0` | `0xc4400002` (`RW\|MASKED\|INT`) | `_nx_oc_flush_threshold` (`0`) | `_sysctl_handle_int` | Hidden in `-a`/`-aW` (`MASKED`); direct: `0` | `"Object Cache Dirty Threshold"` |
| `oc_voluntary_flush` | `0xfffffe000c4e4800` | `0xc4400002` (`RW\|MASKED\|INT`) | `_nx_oc_voluntary_flush` (`0`) | `_sysctl_handle_int` | Hidden in `-a`/`-aW` (`MASKED`); direct: `0` | `"Number of Object Cache entries to flush"` |
| `nx_allow_all_external_mounts` | `0xfffffe000c4e4860` | `0xc4400002` (`RW\|MASKED\|INT`) | `_nx_allow_all_external_mounts` (`0`) | `_sysctl_handle_int` | Hidden in `-a`/`-aW` (`MASKED`); direct: `0` | `"Allow all external mounts"` |
| `rangelist_verification_mode` | `0xfffffe000c4e48c0` | `0xc0400002` (`RW\|INT`) | `_apfs_rangelist_verification_mode` (`0`) | `_sysctl_handle_int` | `-a`: `0` (`-aW`: Yes) | `"Controls APFS range list verification"` |
| `authapfs_state` | `0xfffffe000c4e4920` | `0x84400002` (`RD\|MASKED\|INT`) | `_authapfs_state` (`3`) | `_sysctl_handle_int` | Hidden in `-a`/`-aW` (`MASKED`); direct: `3` | `"AuthAPFS hash validation state"` |
| `alloc_inject_ctl` | `0xfffffe000c4e4980` | `0x44400002` (`WR\|MASKED\|INT`) | `0x0` | `_handle_alloc_inject_ctl` (`0xfffffe000ba5acd0`: returns `1` / `EPERM`) | Hidden in `-a`/`-aW`; direct: empty (`EPERM`) | `"APFS space allocation failure injection"` |
| `proc_free_blocks_threshold` | `0xfffffe000c4e49e0` | `0x40400002` (`WR\|INT`) | `_proc_free_blocks_threshold` (`8096`) | `_handle_proc_free_blocks_threshold` (`0xfffffe000ba5acdc`: write requires entitlement `com.apple.private.apfs.free-blocks-threshold` & val `>= 4000`) | `-a`: `8096` (`-aW`: Yes, entitlement-gated) | `"Root container free space threshold below which normal processes cannot write"` |
| `unwritten_freeze_threshold` | `0xfffffe000c4e4a40` | `0xc0400004` (`RW\|QUAD`) | `_apfs_unwritten_freeze_threshold` (`4294967296` = 4 GiB) | `_sysctl_handle_quad` | `-a`: `4294967296` (`-aW`: Yes) | `"Send freeze/thaw notificaiton if flushing more bytes then the threshold"` |
| `rosp` | `0xfffffe000c4e4aa0` | `0x84400002` (`RD\|MASKED\|INT`) | `_apfs_rosp_state` (dynamic) | `_apfs_check_rosp` (`0xfffffe000ba5ad94`: calls `apfs_get_rosv_state(0)`) | Hidden in `-a`/`-aW` (`MASKED`); direct: `2` | `"Is System Partition Read-only?"` |
| `fusion_wbc_backoff_wmk_low` | `0xfffffe000c4e4b28` | `0xc0400002` (`RW\|INT`) | `60` | `_setter_fusion_wbc_backoff_wmk_low` (`0xfffffe000ba5aec0`: `<= 100 && > reenable`) | `-a`: `60` (`-aW`: Yes) | `"APFS Fusion WBC high watermark for incoming low priority IO"` |
| `fusion_wbc_backoff_wmk_med` | `0xfffffe000c4e4b90` | `0xc0400002` (`RW\|INT`) | `95` | `_setter_fusion_wbc_backoff_wmk_med` (`0xfffffe000ba5af40`: `<= 100 && > reenable`) | `-a`: `95` (`-aW`: Yes) | `"APFS Fusion WBC high watermark for incoming madium priority IO"` |
| `fusion_wbc_backoff_wmk_reenable` | `0xfffffe000c4e4bf0` | `0xc0400002` (`RW\|INT`) | `25` | `_setter_fusion_wbc_backoff_wmk_reenable` (`0xfffffe000ba5afc0`: `<= 99 && < low`) | `-a`: `25` (`-aW`: Yes) | `"APFS Fusion WBC low watermark to reenable incoming IO after backoff"` |
| `fusion_wbc_elevator_wmk` | `0xfffffe000c4e4c50` | `0xc0400002` (`RW\|INT`) | `0` | `_setter_fusion_wbc_elevator_wmk` (`0xfffffe000ba5b040`: `<= 100`) | `-a`: `0` (`-aW`: Yes) | `"APFS Fusion WBC high watermark for starting an elevator"` |
| `fusion_promoter_queue_limit` | `0xfffffe000c4e4cb0` | `0xc0400002` (`RW\|INT`) | `1000` | `_setter_fusion_promoter_queue_limit` (`0xfffffe000ba5b0b4`: `>= 20`) | `-a`: `1000` (`-aW`: Yes) | `"APFS Fusion promoter queue limit"` |
| `fusion_promoter_throttle` | `0xfffffe000c4e4d10` | `0xc0400002` (`RW\|INT`) | `100` | `_setter_fusion_promoter_throttle` (`0xfffffe000ba5b128`: `<= 1000`) | `-a`: `100` (`-aW`: Yes) | `"APFS Fusion promoter throttle amount"` |
| `fusion_elevator_throttle` | `0xfffffe000c4e4d70` | `0xc0400002` (`RW\|INT`) | `100` | `_setter_fusion_elevator_throttle` (`0xfffffe000ba5b19c`: `<= 1000`) | `-a`: `100` (`-aW`: Yes) | `"APFS Fusion elevator throttle amount"` |
| `fusion_slow_io_threshold` | `0xfffffe000c4e4dd0` | `0xc0400002` (`RW\|INT`) | `10240` | `_setter_fusion_slow_io_threshold` (`0xfffffe000ba5b210`: `>= 0x5000` = `20480`) | `-a`: `10240` (`-aW`: Yes) | `"APFS Fusion slow IO threshold"` |
| `fusion_swapfile_backoff` | `0xfffffe000c4e4e30` | `0xc0400002` (`RW\|INT`) | `4` | `_setter_fusion_swapfile_backoff` (`0xfffffe000ba5b284`: `[3, 8]`) | `-a`: `4` (`-aW`: Yes) | `"APFS Fusion swapfile backoff theshold"` |
| `fusion_paranoia_level` | `0xfffffe000c4e4e90` | `0xc0400002` (`RW\|INT`) | `0` | `_setter_fusion_paranoia_level` (`0xfffffe000ba5b2fc`: unconstrained) | `-a`: `0` (`-aW`: Yes) | `"APFS Fusion runtime checks paranoia level"` |
| `fusion_verbosity_flags` | `0xfffffe000c4e4ef0` | `0xc0400002` (`RW\|INT`) | `0` | `_setter_fusion_verbosity_flags` (`0xfffffe000ba5b350`: unconstrained) | `-a`: `0` (`-aW`: Yes) | `"APFS Fusion debug messages verbosity flags"` |
| `fusion_wbc_buffersize` | `0xfffffe000c4e4f50` | `0xc0c00004` (`RW\|LOCKED\|QUAD`) | `16777216` (16 MiB) | `_sysctl_handle_quad` | `-a`: `16777216` (`-aW`: Yes) | `"APFS Fusion WBC Elevator buffer size"` |
| `fusion_rc_promotion_threshold_mult` | `0xfffffe000c4e4fc8` | `0xc0400002` (`RW\|INT`) | `4` | `_setter_fusion_rc_promotion_threshold_mult` (`0xfffffe000ba5b3a4`: `<= 100`, calls `updateFusionPromotionThreshold`) | `-a`: `4` (`-aW`: Yes) | `"APFS Fusion RC Promotion Threshold Multiplier"` |
| `fusion_lc_rc_promotion_threshold_mult` | `0xfffffe000c4e5028` | `0xc0400002` (`RW\|INT`) | `8` | `_setter_fusion_lc_rc_promotion_threshold_mult` (`0xfffffe000ba5b418`: calls `updateFusionPromotionThreshold`) | `-a`: `8` (`-aW`: Yes) | `"APFS Fusion Low-Capacity RC Promotion Threshold Multiplier"` |
| `fusion_w2rc_filled_ratio_threshold` | `0xfffffe000c4e5088` | `0xc0400002` (`RW\|INT`) | `50` | `_setter_fusion_w2rc_filled_ratio_threshold` (`0xfffffe000ba5b490`: `[1, 99]`) | `-a`: `50` (`-aW`: Yes) | `"APFS Fusion W2RC filled ratio, percent"` |
| `fusion_rc_flags` | `0xfffffe000c4e50e8` | `0xc0400002` (`RW\|INT`) | `0` | `_setter_fusion_rc_flags` (`0xfffffe000ba5b508`: unconstrained) | `-a`: `0` (`-aW`: Yes) | `"APFS Fusion RC flags"` |
| `fusion_rc_promotion_size_limit_mb` | `0xfffffe000c4e5148` | `0xc0400002` (`RW\|INT`) | `4096` (4 GiB) | `_setter_fusion_rc_promotion_size_limit_mb` (`0xfffffe000ba5b55c`: `!= 0`) | `-a`: `4096` (`-aW`: Yes) | `"APFS Fusion RC Promotion size limit, MiB"` |

### 2.2 `sysctlbyname` Reads Inside APFS (`0xFFFFFE0008D04F0C`)

All **5** `BL 0xFFFFFE0008D04F0C` (`_sysctlbyname`) call sites:
1. `_internal_module_resources` (`0xfffffe000b9b0a2c`): reads `"hw.ncpu"` -> `num_jhash_locks = 2 * ncpu` (`16` on M1; fallback `4` CPUs / `8` locks).
2. `_apfs_module_start` (`0xfffffe000b9d64e0`): reads `"hw.physicalcpu"` -> if `hw.physicalcpu >= 9`, raises `_apfs_max_origins_per_ino` (`0xfffffe000c4e5198`, default `8`) to `hw.physicalcpu` (unchanged at `8` on M1).
3. `_apfs_filevault_allowed` (`0xfffffe000ba5d728`): reads `"kern.development"` before checking `-arv_allow_fv`.
4. `_nx_mount` (`0xfffffe000bac6684`): reads `"hw.memsize"` (fallback `512 MiB`) to size the container metadata object cache.
5. `_obj_mem_mgr_init` (`0xfffffe000bacbd20`): reads `"hw.memsize"` to compute `apfs_mem_max = (hw.memsize >= 500 GiB) ? 10 GiB : hw.memsize / 50`.

---

## 3. Caching, Flush/Barrier, Prefetch & Background I/O Mechanisms

### 3.1 Metadata Object Cache & Object Memory Manager (`nx_mount`, `obj_cache_gc`, `oc_*`)

- **Cache Sizing (`_nx_mount` `0xfffffe000bac5f6c`)**:
  - When `hw.memsize >= 768 MiB` (`v178 >> 28 >= 3`) on non-graft mounts, computes `cache_blocks = (hw.memsize / 57) / fs_blocksize`, clamped at a minimum of `4096` blocks and rounded up to `1024`-block boundaries, then capped at `0x8000` (`32768`) blocks for 4 KiB block size (`~128 MiB` on large RAM systems; on 8 GiB M1 with 4 KiB blocks: `8589934592 / 57 / 4096 = 36792` -> capped to `32768` blocks = `128 MiB`, hash table size `8192` buckets). Overrideable via boot-arg `apfs_obj_cache_size`.
- **Cache Flushing (`_obj_cache_flush_needed_count` `0xfffffe000baceec0`, `_tx_leave` `0xfffffe000baf29a4`)**:
  - Controlled by the masked sysctls `vfs.generic.apfs.oc_dirty_threshold` (`_nx_oc_flush_threshold`, default `0`) and `vfs.generic.apfs.oc_voluntary_flush` (`_nx_oc_voluntary_flush`, default `0`):
  ```c
  // _obj_cache_flush_needed_count (0xfffffe000baceec0)
  v8 = nx_oc_flush_threshold;
  if ( nx_oc_flush_threshold < 1 || nx_oc_flush_threshold >= cache_size ) {
      v8 = cache_size / 3;
      if ( *(uint32_t *)(nx_dev + 1292) == 0 ) // solidstate == 0 (HDD)
          v8 = cache_size >> 5;               // 1/32 instead of 1/3
  }
  // _tx_leave (0xfffffe000baf29a4): auto-closes transaction if dirty+pending >= v10
  if ( nx_oc_flush_threshold < 1 || nx_oc_flush_threshold >= cache_size )
      v10 = solidstate ? 1024 : 256;
  ```
- **Cache Eviction / GC (`_obj_cache_gc` `0xfffffe000baccfb4`)**:
  - Registered with XNU buffer-cache GC via `_fs_buffer_cache_gc_register(obj_cache_gc, obj_cache)` in `_nx_mount` (`0xfffffe000bac6f80` area / `0xFFFFFE0008965394`).
  - Periodic GC (`a1 == 0`) only evicts objects unused for `>= 30s` (`v5 = 30`), capped at `max(200|128|16, count - max_count)`; memory-pressure GC (`a1 != 0`) sets age threshold `0` and evicts down to `cache_min = 128`.
- **Object Memory Manager (`_handle_obj_mem_mgr_ctl` `0xfffffe000ba50534`)**:
  - `ioctl` `3254798968` (`0xC2004A78`) exposes OMM telemetry/control, gated on entitlement `"com.apple.private.apfs.omm.ctl"`.

### 3.2 Flush, Write-Barrier & `F_FULLFSYNC` / `F_BARRIERFSYNC` Paths

- **`apfs_vnop_ioctl` (`0xfffffe000ba38d54`)**:
  - `case 51` (`'3'`, `F_FULLFSYNC`) -> `_handle_fullfsync` (`0xfffffe000ba3b818`): flushes dirty data (`apfs_fsync_internal(apfs, vp, 1)`), then calls `tx_finish(nx, 17)` (`0x11`: `TX_FINISH_WAIT | TX_FINISH_FULL_BARRIER`).
  - `case 85` (`'U'`, `F_BARRIERFSYNC`) -> `_handle_barrierfsync` (`0xfffffe000ba3c088`): flushes dirty data (`apfs_fsync_internal(apfs, vp, 1)`), then calls `tx_finish(nx, 1)` (`0x1`: `TX_FINISH_WAIT` without `0x10`).
- **Transaction Barrier & Device Cache Flush (`_tx_barrier_internal` `0xfffffe000baef184`, `_vnode_dev_barrier` `0xfffffe000b98ece0`)**:
  - `_tx_barrier_internal` receives `a2 = flags & 0x10` (`0x10` for `F_FULLFSYNC`, `0` for `F_BARRIERFSYNC` / normal tx finish) and invokes the device vtable barrier callback (`dev_ops + 64`).
  - `_vnode_dev_barrier(dev, a2)` flushes pending device buffers (`_vnode_dev_flush_buf` `0xfffffe000b98ee40`) and issues `VNOP_IOCTL(*dev, 0x80186416 /* DKIOCSYNCHRONIZE */, &dk_synchronize, 0, ctx)`:
  ```c
  // _vnode_dev_barrier (0xfffffe000b98ece0)
  if ( a2 == 0 && (a1[160] & 2) != 0 ) // dev_features bit 1 -> barrier-only supported
      options = 2;                     // barrier synchronize
  else
      options = 0;                     // full cache flush to media
  // dk_synchronize_t: offset=0, length=0, options=options
  VNOP_IOCTL(*a1, 2149082134LL /* DKIOCSYNCHRONIZE */, v16, 0, ctx);
  ```
  - `AppleAPFSContainerScheme::start` (`0xfffffe000b9db490`) also inspects parent `IOMedia` `"IOStorageFeatures"` (`"Unmap"`, `"Priority"`, `"Barrier"`) to populate device capability bits.
- **Unwritten Range Zero-Out & Freeze Notification (`_apfs_flush_allocated_unwritten_ranges` `0xfffffe000b9f24bc`)**:
  - On `fsync`, if total zeroed unwritten bytes `> vfs.generic.apfs.unwritten_freeze_threshold` (`4 GiB` default), emits `sendIONotification(..., 0xE0074006)` before zeroing and `0xE0074007` on completion.

### 3.3 Prefetch, Read-Ahead & Speculative Read

- **`F_SPECULATIVE_READ` (`101` -> `_handle_speculative_read` `0xfffffe000ba48330`)**:
  - Rejects directories/non-regular files, dataless/compressed-ineligible flags, or high memory pressure (`MEMORY[0xFFFFFE000887B1F4](0, &level) == 0 && level > 2`).
  - Enqueues work to `_specread_active_queue` serviced by `apfs_specread_worker` threads (`_specread_do_work` `0xfffffe000bafa9d4`; default `3` threads, tunable via `apfs_specread_threads`), which page-in up to `1 MiB` (`0x100000`) chunks per iteration via `_apfs_pagein(pl, 3)` while memory pressure remains `< 3`.
- **`F_RDADVISE` (`44` -> `_handle_rdadvise` `0xfffffe000ba3c130`)**:
  - For AuthAPFS sealed files (`authapfs_state & 2`), walks gaps >= `1 MiB` (`0x100000`) and prefetches integrity hashes via `_bt_iterate_prefetch` (`0xfffffe000bab1864`), then issues `advisory_read` (`0xFFFFFE00089763F0`) on the vnode.
- **`_apfs_pagein` (`0xfffffe000b9f3a04`)**:
  - Automatically prefetches AuthAPFS integrity hashes via `_bt_iterate_prefetch` for the faulted pagein window before `upl` mapping/I/O.
- **VFS I/O Attributes (`_handle_mount` `0xfffffe000ba2a3a4`)**:
  - Calls `vfs_init_io_attributes` (`0xFFFFFE00089C02BC`), raises `ioattr.devblocksize` to APFS block size if larger, and commits via `vfs_setioattr` (`0xFFFFFE00089C0334`). Also sets `MNT_NOATIME` (`0x100000`) on Data volumes paired with a System volume in a volume group.

### 3.4 Crypto, Compression, Defrag & Background Space Reclaim

- **Crypto Pools & Threadpool**:
  - Software crypto worker pool (`_internal_module_resources` `0xfffffe000b9b0888`): `apfs_swcrypto_threads` (`4` workers named `apfs_swcrypto_worker`, range `[1, 4]`).
  - Container scheme crypto buffer pools (`AppleAPFSContainerScheme::start` `0xfffffe000b9db490`): small buffers `64 x 16 KiB`, large buffers `512 x 64 KiB` (all 4 tunable via `apfs_swcrypto_*`).
  - Background protection-class key upgrade rolling (`_pfkur_*` `0xfffffe000ba06d28..0ba12980`): toggled off via `-apfs_pfkur_disable`; woken up when low-disk notifications include bit `0x4000` (`_apfs_lowdisk_check_volume` `0xfffffe000b9a9794`).
- **Compression (`decmpfs`)**:
  - Uses XNU `decmpfs_*` (`_decmpfs_pagein_compressed`, `_decmpfs_read_compressed`, `_decmpfs_decompress_file`) across `apfs_vnop_open`, `apfs_vnop_read`, `apfs_vnop_pagein`, and `specread_do_work`. Userland/tooling can mark files compressed via `ioctl` `'P'` (`80` -> `_handle_make_compressed` `0xfffffe000ba4e188`, setting `UF_COMPRESSED` `0x20`).
- **Defragmentation**:
  - Container/volume persistent defrag toggles via `ioctl`: `0x20004A17` (`_handle_set_container_defrag` `0xfffffe000ba408e8`) and `0x20004A18` (`_handle_set_apfs_defrag` `0xfffffe000ba40a5c`), plus `AppleAPFSUserClient` methods (`methodVolumeSetDefrag`, `methodContainerSetDefrag`, `methodDefragContainer`).
  - When volume defrag is enabled (`*(uint64_t*)(vol_sb + 40) & 4`), `_apfs_should_scan_for_fragmentation` (`0xfffffe000b99a6e8`) triggers fragmentation scans during `_apfs_vnop_read` and `_prepare_write_and_lock`.
  - BootCache optimization (`0xC0204A2E` -> `_handle_bc_optimize_inodes` `0xfffffe000ba46a40`) is disabled on SSDs for raw HDD boot-file defrag (`"%s BootCache inode optimization is not supported on SSDs"`) and gated globally by `-apfs_no_bc_defrag`.
- **Background Space Reclaim, Free-Extent Cache & Trim**:
  - `_spaceman_free_extent_cache_setup` (`0xfffffe000ba9ceb0`) sizes per-device free-extent cache hash/tables from device block count (`min(blocks >> 18, 65408) + 128`).
  - `_spaceman_manage_free_queues` (`0xfffffe000bae5cb0`) drains the 3 spaceman free queues (`0`, `1`, `2`) whenever `spaceman_fq_over_threshold` triggers or entries exceed transaction-age threshold `*(uint16_t*)(spaceman + 1016)`, calling `_spaceman_free_completed` and `_spaceman_trim_free_extent_callback` (`0xfffffe000bae7cf8`) / `_spaceman_trim_free_extent_flush` (`0xfffffe000bae7c38` -> device unmap/trim callback `dev_ops + 72` / `+ 80`).
  - Low-space write throttling uses `vfs.generic.apfs.proc_free_blocks_threshold` (`8096` default) in `_get_padding_for_volume` (`0xfffffe000ba71f78`, adjusting padding by `proc_free_blocks_threshold - 4000` when modified).

---

## 4. Cross-Reference with Live XNU VFS, I/O Throttling & VM Sysctls (`RELEASE_ARM64_T8103`)

Read-only host verification (`sysctl -a` and `sysctl -aW` filtered for `apfs|vfs|lowpri|nvn|disk|iosched|vm.compressor`):

| Sysctl Key | Live Value | Writable (`sysctl -aW`) | Role & Interaction with APFS |
|---|---|---|---|
| `vfs.generic.always_do_fullfsync` | `0` | **Yes** | XNU VFS global override forcing `F_FULLFSYNC` (`_handle_fullfsync`, `tx_finish(nx, 0x11)`) instead of standard `fsync` (`VNOP_FSYNC`). |
| `vfs.generic.sync_timeout` | `5` | **Yes** | XNU VFS unmount/sync stall timeout (seconds). |
| `vfs.generic.xattr_doubleagent_enabled` | `1` | **Yes** | Enables DoubleAgent userland xattr parsing in VFS. |
| `vfs.purge_vm_pagers` | `1` | **Yes** | VFS VM pager purge control (interacts with `obj_cache_gc` and `ubc` pressure). |
| `debug.lowpri_throttle_enabled` | `0` | **Yes** | Master switch for XNU background/low-priority I/O throttling (`throttle_lowpri_io` imported by APFS). Currently `0` on `MacBookAir10,1`. |
| `debug.lowpri_throttle_max_iosize` | `131072` | **Yes** | Max I/O size (128 KiB) for throttled low-priority I/Os. |
| `debug.lowpri_throttle_tier{1,2,3}_window_msecs` | `25` / `100` / `500` | **Yes** | Tiered I/O throttle observation windows (ms). |
| `debug.lowpri_throttle_tier{1,2,3}_io_period_msecs` | `40` / `85` / `200` | **Yes** | Rotational/non-SSD low-priority throttle periods (ms). |
| `debug.lowpri_throttle_tier{1,2,3}_io_period_ssd_msecs` | `5` / `15` / `25` | **Yes** | SSD low-priority throttle periods (ms). |
| `vm.compressor_mode` | `4` | No | Active VM memory compressor mode (swap/backing files reside on `/System/Volumes/VM` APFS volume). |
| `vm.compressor_min_csegs_per_major_compaction` | `30` | **Yes** | VM compressor major compaction threshold. |
| `vm.compressor_eval_period_in_msecs` | `250` | **Yes** | VM compressor evaluation interval (ms). |
| `vm.compressor_sample_min_in_msecs` / `max` | `500` / `10000` | **Yes** | VM compressor sampling bounds (ms). |
| `vm.compressor_thrashing_threshold_per_10msecs` / `min` | `50` / `20` | **Yes** | VM compressor thrashing detection thresholds. |
| `kern.apfsprebootuuid` | `E59FECFA-EFB0-4D82-B47C-5E964ED501CE` | No | Active APFS Preboot volume UUID (published by XNU). |
