# `com.apple.driver.AppleH11ANEInterface` (`H11ANEIn` / `H11ANEInUserClient`) Power & Tuning Analysis

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.driver.AppleH11ANEInterface`
- **Platform**: `RELEASE_ARM64_T8103` (macOS 15.7.4 `24G517`)

---

## 1. `H11ANEInUserClient` (`0xfffffe00099fbd34`, `0xfffffe00099fc2b8`)

- `H11ANEInUserClient::start` (`0xfffffe00099fbd34`) sets `IOUserClientEntitlements = false` and registers `H11ANEInUserClient::sMethods` (`0xfffffe0007f34c30`, `50` entries `0..49`) via `IOUserClient2022::dispatchExternalMethod`.
- **All power/throttling/property-override selectors are stubbed out in `RELEASE`**:
  - `H11ANEInUserClient::_ANE_SetPowerManagement` (`0xfffffe00099fa7fc`) -> `H11ANEIn::ANE_SetPowerManagement_gated` (`0xfffffe00099bd378`): unconditionally returns `0xe00002c1` (`kIOReturnNotPrivileged`).
  - `H11ANEInUserClient::_ANE_SetDynamicPowerGating` (`0xfffffe00099fa810`) -> `H11ANEIn::ANE_SetDynamicPowerGating_gated` (`0xfffffe00099bd3e4`): unconditionally returns `0xe00002c1` (`kIOReturnNotPrivileged`).
  - `H11ANEInUserClient::_ANE_SetThrottlingPercentage` (`0xfffffe00099fa888`): unconditionally returns `0xe00002c7` (`kIOReturnUnsupported`).
  - `H11ANEInUserClient::_ANE_SetDriverProperty` (`0xfffffe00099fa848`): unconditionally returns `0xe00002c7` (`kIOReturnUnsupported`).
  - `H11ANEInUserClient::_ANE_PowerOn` (`0xfffffe00099fa708`) / `_ANE_PowerOff` (`0xfffffe00099fa75c`): log message and return `0xe00002c7` (`kIOReturnUnsupported`).

## 2. Conclusion

`AppleH11ANEInterface` has no `RELEASE`-active `setProperties` or `IOUserClient` power/clock/idle-off tuning knobs; ANE DVFS and power gating are governed by `ApplePMGR` / `AppleCLPC` (`ANE` domain) and firmware.
