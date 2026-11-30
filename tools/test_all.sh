#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
mkdir -p android/out
rc=0
for t in check_env check_repo test_native test_vulkan test_dxvk test_boot; do
  echo "######## $t"
  bash "tools/$t.sh" 2>&1 | tee "android/out/$t.log"
  [ "${PIPESTATUS[0]}" -eq 0 ] || rc=1
done
[ $rc -eq 0 ] && echo "ALL PASS" || echo "SOME FAILED (see android/out/*.log)"
exit $rc
