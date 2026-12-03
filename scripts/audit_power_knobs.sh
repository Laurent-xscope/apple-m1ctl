#!/usr/bin/env zsh
set -euo pipefail

echo "============================================================"
echo " M1 (T8103 / MacBookAir10,1) Power & Performance Audit"
echo "============================================================"
echo "Host:   $(sysctl -n hw.model) ($(sysctl -n hw.targettype 2>/dev/null || echo unknown))"
echo "OS:     $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
echo "Kernel: $(uname -v)"
echo "Boot:   $(nvram boot-args 2>/dev/null || sysctl -n kern.bootargs 2>/dev/null || echo 'none')"
echo "SIP:    $(csrutil status 2>/dev/null || echo unknown)"
echo ""

echo "--- [1] XNU Scheduler / Power / Idle Sysctls ---"
for key in \
  kern.sched \
  kern.sched_recommended_cores \
  kern.serverperfmode \
  kern.suspend_cluster_powerdown \
  kern.sched_allow_NO_SMT_threads \
  kern.sched_rt_avoid_cpu0 \
  kern.pervasive_energy \
  kern.pmcallouttimer \
  kern.timer.coalescing_enabled \
  debug.sched \
  debug.noidle \
  debug.batman \
  debug.mcc_debug \
  debug.mcc_clampwaycount \
  debug.iosa.idle_power_off_us \
  debug.iosa.power_down_hyst_us \
  debug.iogpu.dynamic_lwm \
  debug.iogpu.wired_limit \
  debug.lowpri_throttle_enabled \
  machdep.user_idle_level \
  vm.compressor_mode
do
  val=$(sysctl -n "$key" 2>/dev/null || echo "<unavailable>")
  printf "  %-38s = %s\n" "$key" "$val"
done
echo ""

echo "--- [2] pmset Capabilities & Live Thermal/Sysload ---"
pmset -g cap 2>/dev/null || true
pmset -g therm 2>/dev/null || true
pmset -g sysload 2>/dev/null || true
echo ""

echo "--- [3] Darwin Notify States ---"
for n in \
  com.apple.system.lowpowermode \
  com.apple.system.highpowermode \
  com.apple.system.thermalpressurelevel
do
  echo "  $(notifyutil -g "$n" 2>/dev/null || echo "$n: <unavailable>")"
done
echo ""

echo "--- [4] AppleCLPC (RELEASE-Writable & Package Power Targets) ---"
ioreg -l -w 0 -c AppleCLPC 2>/dev/null | grep -E \
  '"#(clpc-analysis-level|clpc-profile-level|clpc-version|cpu-num-cores|cpu-core-mask-cluster-[01])"|"`pkg-(avg-therm|hip|low)-power-target"|"(~pkg-avg-max-power|~pkg-lowpeak-max-power)"' \
  | sed 's/^[[:space:]|]*/  /' || true
echo ""

echo "--- [5] ApplePassthroughPPM & AppleT8103PMGR ---"
ioreg -l -w 0 -c ApplePassthroughPPM 2>/dev/null | grep -E \
  '"(CPMSSupported|BaselineSystemCapability|UseOverrideSystemCapability|OverrideSystemCapability|FullOperationModePowerFraction)"' \
  | sed 's/^[[:space:]|]*/  /' || true
ioreg -l -w 0 -c AppleT8103PMGR 2>/dev/null | grep -E \
  '"AppleARMPerformanceController(DVDPeriodUS1|DVDThresholdUS1|DVDFactor1)"' \
  | sed 's/^[[:space:]|]*/  /' || true
echo ""

echo "--- [6] IOPMrootDomain Supported Features ---"
ioreg -l -w 0 -c IOPMrootDomain 2>/dev/null | grep -E '"Supported Features"' | sed 's/^[[:space:]|]*/  /' || true
