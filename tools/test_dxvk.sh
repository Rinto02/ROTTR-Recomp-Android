#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
# DXVK sources are not vendored; fall back to the owner's extracted copy.
if [ -z "${DXVK_DIR:-}" ]; then
  if [ -d third_party/dxvk ]; then DXVK_DIR="third_party/dxvk"
  else DXVK_DIR="$HOME/storage/downloads/dxvk-3.2"; fi
fi
fail=0; skip=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
opt(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "SKIP  $1 (not installed)"; skip=$((skip+1)); fi; }
step "DXVK sources/dlls available" "[ -d '$DXVK_DIR' ] && find '$DXVK_DIR' \\( -iname 'd3d11*' -o -iname 'dxgi*' \\) | grep -q ."
opt  "box64 present"               "command -v box64 || ls \$PREFIX/glibc/bin/box64"
opt  "wine present"                "command -v wine || ls ~/.xow64* ~/termux-box 2>/dev/null"
opt  "termux-x11 present"          "command -v termux-x11"
echo "== dxvk: $fail failed, $skip skipped (DXVK_DIR=$DXVK_DIR)"
[ "$fail" -eq 0 ]
