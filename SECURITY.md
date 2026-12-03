# Security Policy

## Scope & Threat Model
`apple-m1ctl` is a low-level research and performance tuning tool for personal Apple Silicon machines. Full functionality requires disabling SIP (`csrutil disable`), setting Permissive Security, and optionally disabling AMFI (`amfi_get_out_of_my_way=1`), which intentionally reduces macOS security boundaries on the host machine.

- **Do not** deploy this configuration on corporate, shared, or production systems.
- **Do not** run untrusted binaries while AMFI or SIP is disabled.

## Reporting Issues
If you discover a safety issue in `m1ctl` (e.g., an out-of-bounds parameter write, an unsafe default, or a `boot-arg` causing bootloops), please open a GitHub Issue or contact the maintainer via GitHub so we can add bounds checks or warnings promptly.
