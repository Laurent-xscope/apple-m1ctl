---
name: SoC / macOS Compatibility Report
about: Share test results from another Apple Silicon SoC (M1 Pro/Max, M2, M3, M4) or macOS version
title: "[Compat] <SoC / Model> on macOS <version>"
labels: compatibility
assignees: ''
---

### Hardware & OS
- **Mac Model:** (e.g., `MacBookPro18,3`, `Mac14,2`)
- **SoC:** (e.g., M1 Pro `T6000`, M2 `T8112`, M3 `T8122`, M4 `T8132`)
- **macOS Version & Build:** (run `sw_vers`)
- **SIP / AMFI State:** (e.g., SIP off + AMFI off, or SIP off + AMFI on)

### Results
- [ ] `make` builds cleanly
- [ ] `m1ctl status` works
- [ ] `m1ctl power` works
- [ ] `m1ctl pmgr fixed-freq` works
- [ ] `m1ctl pmp dvfs` works
- [ ] `m1ctl clpc ver` / `clpc policy` works
- [ ] `m1ctl smc sensors` works
- [ ] `sudo m1ctl profile high` & `default` work

### Output of `./scripts/audit_power_knobs.sh` or `m1ctl status`
```text
Paste relevant output here
```
