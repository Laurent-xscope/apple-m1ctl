cask "m1ctl" do
  version "1.4.0"
  sha256 "0d290df85c8830a333dd931c4759ef89816d48a082c8886152f401344f22a8eb"

  url "https://github.com/Laurent-xscope/apple-m1ctl/releases/download/v#{version}/m1ctl-darwin-arm64.tar.gz"
  name "apple-m1ctl"
  desc "Interactive TUI & low-level Apple Silicon M1 (T8103) CPU, Fabric DVFS & kernel controller"
  homepage "https://github.com/Laurent-xscope/apple-m1ctl"

  livecheck do
    url :url
    strategy :github_latest
  end

  depends_on arch: :arm64
  depends_on macos: ">= :sonoma"

  binary "m1ctl"

  postflight do
    system_command "/usr/bin/xattr",
                   args: ["-dr", "com.apple.quarantine", staged_path.to_s],
                   sudo: false
    system_command "/usr/bin/codesign",
                   args: ["--force", "--sign", "-", "#{staged_path}/m1ctl", "#{staged_path}/m1ctl-root"],
                   sudo: false
    system_command "/usr/bin/codesign",
                   args: ["--force", "--sign", "-", "--entitlements", "#{staged_path}/entitlements.plist",
                          "#{staged_path}/m1ctl-ent"],
                   sudo: false
  end

  caveats <<~EOS
    apple-m1ctl controls low-level Apple Silicon PMGR, PMP, CLPC, SMC, and XNU interfaces.

    Quick Start:
      m1ctl                  # Launch interactive TUI dashboard (read-only)
      sudo m1ctl             # Launch interactive TUI with full write controls
      m1ctl status           # Styled CLI telemetry snapshot
      m1ctl update           # Check / upgrade to latest release (or: brew upgrade --cask m1ctl)

    Notes:
      - Requires SIP disabled (csrutil disable) for kernel/IOKit writes.
      - For full private entitlements (CLPC GameMode, SMC sensors/charge bypass, PPM),
        boot with: sudo nvram boot-args="amfi_get_out_of_my_way=1 -v"
      - With AMFI enabled, m1ctl automatically falls back to m1ctl-root (no SIGKILL).
  EOS
end
