#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
echo "== desktop host environment"
for tool in git cmake ctest c++ python3; do
  command -v "$tool" >/dev/null 2>&1 || { echo "FAIL: required tool missing: $tool" >&2; exit 1; }
  echo "PASS: $tool ($(command -v "$tool"))"
done
echo "Architecture: $(uname -m)"
df -h .
