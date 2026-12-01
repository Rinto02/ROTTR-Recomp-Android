#!/usr/bin/env bash
# Run INSIDE the proot-distro Ubuntu shell. Installs the tools for tests and
# checks. The APK is built only by GitHub Actions, so no Android SDK/NDK here.
set -euo pipefail

if ! grep -qi '^ID=ubuntu' /etc/os-release; then
    echo "Run this inside Ubuntu (proot-distro login ubuntu)." >&2
    exit 1
fi
SUDO=""
[ "$(id -u)" -ne 0 ] && SUDO="sudo"

$SUDO apt-get update
$SUDO apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build git ca-certificates curl unzip file \
    python3 clang llvm meson glslang-tools \
    gcc-mingw-w64-x86-64 mingw-w64-x86-64-dev mingw-w64-common
if ! command -v gh >/dev/null; then
    $SUDO apt-get install -y gh || echo "WARN: install GitHub CLI (gh) manually."
fi
echo "Setup done. Next: gh auth login   then: bash tools/ubuntu_check.sh all"
