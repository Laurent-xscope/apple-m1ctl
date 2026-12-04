#!/usr/bin/env bash
set -euo pipefail

REPO="Laurent-xscope/apple-m1ctl"
ARCHIVE="m1ctl-darwin-arm64.tar.gz"

if [ "$(uname -s)" != "Darwin" ] || [ "$(uname -m)" != "arm64" ]; then
  echo "error: apple-m1ctl requires macOS on Apple Silicon (arm64)." >&2
  exit 1
fi

echo "• Fetching latest release for ${REPO}..."
TAG=$(curl -fsSL -H "Accept: application/vnd.github+json" \
  "https://api.github.com/repos/${REPO}/releases/latest" \
  | sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' \
  | head -n 1)

if [ -z "${TAG}" ]; then
  echo "error: failed to resolve latest release tag from GitHub." >&2
  exit 1
fi

URL="https://github.com/${REPO}/releases/download/${TAG}/${ARCHIVE}"
TMPDIR_DL=$(mktemp -d)
trap 'rm -rf "${TMPDIR_DL}"' EXIT

echo "• Downloading ${TAG} (${ARCHIVE})..."
curl -fsSL "${URL}" -o "${TMPDIR_DL}/${ARCHIVE}"
tar -xzf "${TMPDIR_DL}/${ARCHIVE}" -C "${TMPDIR_DL}"

if [ -d "/opt/homebrew/bin" ] && [ -w "/opt/homebrew/bin" ]; then
  BIN_DIR="/opt/homebrew/bin"
  LIB_DIR="/opt/homebrew/opt/m1ctl/libexec"
elif [ -d "/usr/local/bin" ] && [ -w "/usr/local/bin" ]; then
  BIN_DIR="/usr/local/bin"
  LIB_DIR="/usr/local/opt/m1ctl/libexec"
else
  BIN_DIR="${HOME}/.local/bin"
  LIB_DIR="${HOME}/.local/lib/m1ctl"
fi

mkdir -p "${BIN_DIR}" "${LIB_DIR}"
cp -f "${TMPDIR_DL}/m1ctl" "${TMPDIR_DL}/m1ctl-ent" "${TMPDIR_DL}/m1ctl-root" "${TMPDIR_DL}/entitlements.plist" "${LIB_DIR}/"
chmod +x "${LIB_DIR}/m1ctl" "${LIB_DIR}/m1ctl-ent" "${LIB_DIR}/m1ctl-root"

xattr -dr com.apple.quarantine "${LIB_DIR}" 2>/dev/null || true
codesign --force --sign - "${LIB_DIR}/m1ctl" "${LIB_DIR}/m1ctl-root" >/dev/null 2>&1 || true
codesign --force --sign - --entitlements "${LIB_DIR}/entitlements.plist" "${LIB_DIR}/m1ctl-ent" >/dev/null 2>&1 || true

ln -sf "${LIB_DIR}/m1ctl" "${BIN_DIR}/m1ctl"

echo "✓ Installed apple-m1ctl ${TAG} -> ${BIN_DIR}/m1ctl"
echo ""
echo "  Run interactive TUI:  sudo m1ctl"
echo "  Check live status:    m1ctl status"
echo "  Update anytime:       m1ctl update"
