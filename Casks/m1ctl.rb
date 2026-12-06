cask "m1ctl" do
  version "1.8.0"
  sha256 :no_check # Update with `shasum -a 256 dist/m1ctl-1.8.0-arm64-apple-darwin.tar.gz` on release

  url "https://github.com/Laurent-xscope/apple-m1ctl/releases/download/v#{version}/m1ctl-#{version}-arm64-apple-darwin.tar.gz"
  name "m1ctl"
  desc "Userspace power, thermal, clock, GPU, fan, scheduler, ultra sprint & process boost control for Apple Silicon Macs (M1-M4)"
  homepage "https://github.com/Laurent-xscope/apple-m1ctl"

  depends_on macos: ">= :ventura"
  depends_on arch: :arm64

  binary "m1ctl"
  binary "m1ctl-ent",  target: "#{HOMEBREW_PREFIX}/libexec/m1ctl/m1ctl-ent"
  binary "m1ctl-root", target: "#{HOMEBREW_PREFIX}/libexec/m1ctl/m1ctl-root"

  postflight do
    system_command "/usr/bin/xattr",
                   args: ["-dr", "com.apple.quarantine",
                          "#{staged_path}/m1ctl",
                          "#{staged_path}/m1ctl-ent",
                          "#{staged_path}/m1ctl-root"],
                   must_succeed: false
    system_command "/usr/bin/codesign",
                   args: ["-s", "-", "--force", "#{staged_path}/m1ctl"],
                   must_succeed: true
    system_command "/usr/bin/codesign",
                   args: ["-s", "-", "--force", "#{staged_path}/m1ctl-root"],
                   must_succeed: true
    system_command "/usr/bin/codesign",
                   args: ["-s", "-", "--force", "--preserve-metadata=entitlements",
                          "#{staged_path}/m1ctl-ent"],
                   must_succeed: true
  end

  caveats <<~EOS
    m1ctl has been installed with dual-mode launch:
      • Read telemetry (unprivileged):  m1ctl status
      • Live tuning / interactive TUI:  sudo m1ctl tui
      • Maximum sustained profile:      sudo m1ctl profile high
      • AC-locked ultra sprint profile: sudo m1ctl profile ultra
      • Boost process / command:        sudo m1ctl boost [--ultra] [--pid <pid> | <cmd>]
      • Stackable Extra Tweaks:         sudo m1ctl extra <status|on|off|ui|net|purge>
      • Restore macOS defaults:         sudo m1ctl profile default
  EOS
end
