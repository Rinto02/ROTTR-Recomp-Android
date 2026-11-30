#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel 2>/dev/null || echo .)"
pass=0; fail=0
ok(){ echo "PASS  $1"; pass=$((pass+1)); }
bad(){ echo "FAIL  $1"; fail=$((fail+1)); }
chk(){ if eval "$2" >/dev/null 2>&1; then ok "$1"; else bad "$1"; fi; }
chk "running in Termux"   '[ -n "${TERMUX_VERSION:-}" ] || [ -d /data/data/com.termux ]'
chk "arch aarch64"        'uname -m | grep -q aarch64'
for t in git cmake ninja clang python3 make pkg-config curl unzip jq; do chk "tool: $t" "command -v $t"; done
chk "clang targets android" 'clang -dumpmachine | grep -qi android'
chk "git identity"        'git config user.email'
chk "git remote origin"   'git remote get-url origin'
chk "disk >= 5GB free"    '[ "$(df -k . | awk "NR==2{print \$4}")" -ge 5000000 ]'
chk "requirements file"   '[ -f tools/termux_requirements.txt ]'
echo "== env: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
