# Contributing to `apple-m1ctl`

Thanks for your interest in contributing to `apple-m1ctl`!

## High-Value Contributions
1. **SoC & macOS Compatibility Reports:** Testing on `M1 Pro/Max/Ultra`, `M2`, `M3`, `M4`, or newer macOS builds using the [Compatibility Report template](.github/ISSUE_TEMPLATE/soc_compatibility.md).
2. **IOKit / Kernelcache RE Findings:** Verified selector numbers, struct layouts, or `IODeviceTree` / `sysctl` diffs on other Apple Silicon generations.
3. **Safety & Bounds Checks:** Additional validation or graceful error handling when private selectors differ across macOS versions.
4. **Benchmarks:** Reproducible before/after latency, bandwidth, Metal, or storage benchmarks.

## Development Setup
```bash
git clone https://github.com/Laurent-xscope/apple-m1ctl.git
cd apple-m1ctl
make
```
Code compiles with `-O2 -Wall -Wextra -Werror -std=c11 -arch arm64`. Please ensure `make clean && make` passes with zero warnings before opening a PR.

## Pull Request Guidelines
- Keep runtime changes **bounds-checked and reversible** (`m1ctl profile default` must always restore stock state).
- Never add unverified `boot-args` or undocumented hardware flags without explicitly testing reboot stability on target hardware.
- Cite the exact macOS build and binary/KEXT when documenting new reverse-engineering findings.
