#!/usr/bin/env bash
set -euo pipefail

echo "=== Apple Silicon Power & Scheduling Audit ==="
echo "Host: $(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo unknown) | macOS $(sw_vers -productVersion)"
echo "Boot args: $(sysctl -n kern.bootargs 2>/dev/null || echo none)"
echo ""

echo "--- 1. XNU / IOGPU / APFS / Net Sysctls ---"
for key in \
    kern.timer.coalescing_enabled \
    kern.sched_rt_avoid_cpu0 \
    kern.suspend_cluster_powerdown \
    kern.ulock_adaptive_spin_usecs \
    kern.wq_stalled_window_usecs \
    kern.wq_reduce_pool_window_usecs \
    kern.ipc.throttle_best_effort \
    vfs.generic.apfs.oc_dirty_threshold \
    vfs.generic.apfs.unwritten_freeze_threshold \
    kern.skywalk.flowswitch.rx_agg_tcp_host \
    net.inet.tcp.delayed_ack \
    debug.lowpri_throttle_enabled \
    debug.noidle \
    debug.iogpu.disable_collector \
    debug.iogpu.wired_limit \
    debug.iogpu.wired_lwm \
    debug.mcc_clampwaycount; do
    val=$(sysctl -n "$key" 2>/dev/null || echo "N/A")
    printf "  %-44s = %s\n" "$key" "$val"
done
echo ""

echo "--- 2. AppleCLPC Current Targets & Modes ---"
ioreg -r -c AppleCLPC -d 2 2>/dev/null | grep -E "CLPC|PowerTarget|GameMode|Sustainable|~pkg-avg-max-power" | head -n 30 || true
echo ""

echo "--- 3. ApplePMGR Fixed Frequencies & Active Domains ---"
ioreg -r -c ApplePMGR -d 2 2>/dev/null | grep -E "FixedFreq|voltage-states|perf-domains" | head -n 30 || true
echo ""

echo "--- 4. AGX / GPU PerformanceStatistics ---"
ioreg -r -c AGXAccelerator -d 2 2>/dev/null | grep -E "PerformanceStatistics|Device Utilization|In use system memory|Alloc system memory" | head -n 20 || true
echo ""

echo "--- 5. Power & Thermal Assertions ---"
pmset -g assertions 2>/dev/null | head -n 25 || true
echo ""
pmset -g therm 2>/dev/null || true
