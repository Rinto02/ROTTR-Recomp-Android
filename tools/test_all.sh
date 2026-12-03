#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
for check in check_env test_native check_repo test_boot; do
  echo "######## $check"
  bash "tools/$check.sh"
done
echo "ALL CHECKS PASSED"
