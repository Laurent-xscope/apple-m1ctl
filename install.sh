#!/usr/bin/env bash
set -euo pipefail

REPO="${M1CTL_REPO:-Laurent-xscope/apple-m1ctl}"
PREFIX="${PREFIX:-/usr/local}"
BIN_DIR="${PREFIX}/bin"
LIBEXEC_DIR="${PREFIX}/libexec/m1ctl"

if [ "$(uname -s)" != "Darwin" ] || [ "$(uname -m)" != "arm64" ]; then
    echo "error: m1ctl requires macOS on Apple Silicon (arm64)." >&2
    exit 1
fi

echo "==> Checking latest release for ${REPO}..."
API_URL="https://api.github.com/repos/${REPO}/releases/latest"
RELEASE_JSON="$(curl -fsSL "$API_URL")"
TAG="$(printf '%s' "$RELEASE_JSON" | awk -F'"' '/"tag_name":/{print $4; exit}')"
ASSET_URL="$(printf '%s' "$RELEASE_JSON" | awk -F'"' '/"browser_download_url":.*arm64-apple-darwin\.tar\.gz"/{print $4; exit}')"
SHA_URL="$(printf '%s' "$RELEASE_JSON" | awk -F'"' '/"browser_download_url":.*arm64-apple-darwin\.tar\.gz\.sha256"/{print $4; exit}')"

if [ -z "$TAG" ] || [ -z "$ASSET_URL" ]; then
    echo "error: failed to locate arm64 release tarball in ${REPO}." >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

TARBALL="${TMP_DIR}/m1ctl.tar.gz"
echo "==> Downloading m1ctl ${TAG}..."
curl -fsSL "$ASSET_URL" -o "$TARBALL"

if [ -n "$SHA_URL" ]; then
    SHA_FILE="${TMP_DIR}/m1ctl.tar.gz.sha256"
    curl -fsSL "$SHA_URL" -o "$SHA_FILE"
    EXPECTED_SHA="$(awk '{print $1; exit}' "$SHA_FILE")"
    ACTUAL_SHA="$(shasum -a 256 "$TARBALL" | awk '{print $1}')"
    if [ -z "$EXPECTED_SHA" ] || [ "$EXPECTED_SHA" != "$ACTUAL_SHA" ]; then
        echo "error: SHA-256 verification failed! expected=$EXPECTED_SHA actual=$ACTUAL_SHA" >&2
        exit 1
    fi
    echo "==> SHA-256 verified (${ACTUAL_SHA})"
else
    echo "warning: no .sha256 release asset published for ${TAG}; skipping checksum verification." >&2
fi

tar -xzf "$TARBALL" -C "$TMP_DIR"

NEED_SUDO=""
if [ ! -w "$BIN_DIR" ] 2>/dev/null || [ ! -w "$(dirname "$LIBEXEC_DIR")" ] 2>/dev/null; then
    NEED_SUDO="sudo"
fi

echo "==> Installing to ${PREFIX}..."
$NEED_SUDO mkdir -p "$BIN_DIR" "$LIBEXEC_DIR"
$NEED_SUDO install -m 0755 "${TMP_DIR}/m1ctl-ent" "$LIBEXEC_DIR/m1ctl-ent"
$NEED_SUDO install -m 0755 "${TMP_DIR}/m1ctl-root" "$LIBEXEC_DIR/m1ctl-root"
$NEED_SUDO install -m 0755 "${TMP_DIR}/m1ctl" "$BIN_DIR/m1ctl"
$NEED_SUDO xattr -dr com.apple.quarantine "$BIN_DIR/m1ctl" "$LIBEXEC_DIR/m1ctl-ent" "$LIBEXEC_DIR/m1ctl-root" 2>/dev/null || true

$NEED_SUDO codesign -s - --force "$LIBEXEC_DIR/m1ctl-root"
$NEED_SUDO codesign -s - --force "$BIN_DIR/m1ctl"
$NEED_SUDO codesign -s - --force --preserve-metadata=entitlements "$LIBEXEC_DIR/m1ctl-ent"

echo ""
echo "Installed m1ctl ${TAG} -> ${BIN_DIR}/m1ctl"
echo "Run:  m1ctl status"
echo "TUI:  sudo m1ctl tui"
