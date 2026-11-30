#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
mkdir -p android/out
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
step "vulkaninfo runs"            "vulkaninfo --summary > android/out/vulkaninfo.txt"
step "has a GPU/device"           "grep -qi 'deviceName' android/out/vulkaninfo.txt"
step "apiVersion >= 1.1"          "grep -Ei 'apiVersion' android/out/vulkaninfo.txt | grep -Eq '1\.[1-9]|[2-9]\.'"
echo "== vulkan: $fail failed (device: $(grep -i deviceName android/out/vulkaninfo.txt | head -1))"
[ "$fail" -eq 0 ]
