# XNU Scheduler, Lock, Workqueue, VM, IOSA & TCP Sysctl Audit (`RELEASE_ARM64_T8103`)

- **Target**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.kernel` + live `sysctl -aW` / `sysctl -d` on `MacBookAir10,1` (macOS 15.7.4 `24G517`)

---

## 1. Safe, Bounded & Reversible Performance Sysctls (Adopted in `m1ctl`)

| Sysctl | Stock Default | `high` Target | `battery` / `default` | Effect & Safety |
|---|---|---|---|---|
| `kern.ulock_adaptive_spin_usecs` | `20` | `80` | `20` | `os_unfair_lock` / `pthread_mutex` adaptive spin window (us) before Mach `thread_block`. Cuts context-switch overhead under short lock contention; bounded & 100% reversible. |
| `kern.wq_stalled_window_usecs` | `200` | `50` | `200` | GCD workqueue stalled-thread check window (us). Faster worker thread wakeup on bursty parallel queues. |
| `kern.wq_reduce_pool_window_usecs` | `5000000` (5 s) | `30000000` (30 s) | `5000000` | Keeps warm GCD worker threads alive longer before tearing down, avoiding thread-spawn jitter. |
| `kern.ipc.throttle_best_effort` | `0` | `0` | `1` (`battery`) / `0` (`default`) | Throttles best-effort background socket traffic in `battery` mode; unthrottled in `high`/`default`. |
| `vfs.generic.apfs.oc_dirty_threshold` | `0` (auto `cache/3`) | `16384` (on `>= 8 GB` RAM) | `0` (auto) | `CTLFLAG_MASKED` APFS Object Cache dirty threshold; reduces premature metadata flush stalls during burst filesystem writes (`0` restores auto). |

---

## 2. Knobs Inspected & Excluded from Automatic Profiles (Risk / Side Effects)

- **`debug.iosa.idle_power_off_us` (`1000`), `debug.iosa.power_down_hyst_us` (`0`)**: Display/ISP IOSA pipeline power-gating debug knobs; undocumented outside AppleSPU/IOSA bringup.
- **`debug.sched` (`2`), `debug.batman` (`3`), `kern.suspend_cluster_powerdown` (`0`)**: Undocumented scheduler/battery/cluster debug flags; mutating risks cluster power-gating or scheduler regressions.
- **`vm.lz4_threshold` (`12288`), `vm.wkdm_reeval_threshold` (`1536`), `vm.prefault_nb_pages` (`73700`), `vm.compressor_eval_period_in_msecs` (`250`)**: Already tuned for Apple Silicon 16 KiB pages and WKdm/LZ4 compressor; changing thresholds can increase swap CPU or memory pressure on 8 GB systems.
- **`vm.global_user_wire_limit` / `vm.user_wire_limit` (`6270652252` = ~5980 MiB)**: Automatically coordinated with `hw.memsize`; leave untouched unless explicitly raising user mlock limits.
- **`net.inet.tcp.delayed_ack` (`3`)**: Standard RFC 1122/2581 delayed ACK mode (`3` = auto/piggyback); forcing `0` increases ACK packet rate unnecessarily.
