# `com.apple.iokit.IOMobileGraphicsFamily` (`AppleCLCD2` / `IOMobileFramebufferLegacy`) Display Perf Analysis

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.iokit.IOMobileGraphicsFamily`
- **Platform**: `RELEASE_ARM64_T8103` (macOS 15.7.4 `24G517`)

---

## 1. `IOMobileFramebufferLegacy::setProperties` (`0xfffffe000afea1e0`)

Accepts only 4 `OSBoolean` keys (no performance/refresh/VSync overrides):
- `"CollectStatistics"`
- `"IOMFBPreserveContents"`
- `"IOMFBSetConsoleMode"`
- `"IOMFBSkipSpinner"`

## 2. Power Savings & `IOMobileFramebufferUserClient` (`0xfffffe000afda214`)

- `IOMobileFramebufferLegacy::enable_disable_video_power_savings` (`0xfffffe000afefdb0`): unconditionally returns `0xe00002c7` (`kIOReturnUnsupported`) on `RELEASE`.
- `IOMobileFramebufferUserClient::externalMethod` (`0xfffffe000afda214`): dispatches `0..92` (`0x5c`) via `g_MethodDescs`. `s_set_parameter` (`0xfffffe000afdb044`) gates param `16` on `com.apple.private.gain-map-access` and param `1` sub-op `3` on `com.apple.private.dfr.brightness-access`. `DispPerfState` in IORegistry is read-only.

## 3. Conclusion

Display frame pacing and panel power gating are managed in `IOMobileGraphicsFamily-DCP` firmware / `WindowServer` with no `RELEASE` `setProperties` performance unlock.
