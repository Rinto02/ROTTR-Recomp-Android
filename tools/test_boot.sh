#!/usr/bin/env bash
set -u
cd "$(git rev-parse --show-toplevel)"
fail=0
step(){ if eval "$2" >/dev/null 2>&1; then echo "PASS  $1"; else echo "FAIL  $1"; fail=$((fail+1)); fi; }
step "BOOT_OK marker in code"   "grep -rq 'BOOT_OK' --include='*.c' --include='*.cpp' --include='*.h' --include='*.java' --include='*.kt' ."
step "host renderer marker"     "grep -rq 'HOST_RENDER_OK' --include='*.cpp' runtime/src/jni_bridge.cpp"
step "game Present hook"        "grep -q 'rottr_wsi_android_frame_presented' cmake/patch_dxvk.cmake"
step "BOOT_OK only on game frame" "! grep -q 'BOOT_OK' runtime/src/vk/vulkan_renderer.cpp"
step "native entry exists"      "grep -rqE 'JNI_OnLoad|SDL_main|android_main' --include='*.c' --include='*.cpp' --include='*.java' --include='*.kt' ."
step "manifest has activity"    "grep -q '<activity' android/src/main/AndroidManifest.xml"
step "loadLibrary called"       "grep -rq 'System.loadLibrary' android/"
if command -v adb >/dev/null && adb devices | grep -q 'device$'; then
  step "device boot (120s)" "android/run_boot.sh 120 && grep -q BOOT_OK android/out/boot.log"
else
  echo "SKIP  device boot (adb not connected: Settings > Developer options > Wireless debugging, then adb pair / adb connect in Termux)"
fi
echo "== boot: $fail failed"
[ "$fail" -eq 0 ]
