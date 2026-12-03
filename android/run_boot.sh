#!/usr/bin/env bash
# Build-free device smoke test: install the debug APK, launch the activity and
# watch logcat for BOOT_OK. Needs an adb-connected device with the owner's own
# game folder already selected in the app.
set -u
cd "$(git rev-parse --show-toplevel)"
LIMIT="${1:-120}"
OUT="android/out/boot.log"
mkdir -p android/out

PKG="com.rottr.recomp"
ACTIVITY="$PKG/.MainActivity"

if ! command -v adb >/dev/null 2>&1; then
    echo "FAIL adb not installed" >&2
    exit 1
fi
if ! adb devices | grep -q 'device$'; then
    echo "FAIL no adb device (enable Wireless debugging and run adb pair/adb connect)" >&2
    exit 1
fi

APK_PATH="${APK_PATH:-}"
if [ -z "$APK_PATH" ]; then
    APK_PATH="$(find android -name '*-debug.apk' -o -name '*-release.apk' 2>/dev/null | head -n1)"
fi
if [ -z "$APK_PATH" ] || [ ! -f "$APK_PATH" ]; then
    echo "FAIL no APK found; pass APK_PATH=/path/to/app-debug.apk (CI artifact rottr-recomp-debug-apk)" >&2
    exit 1
fi

echo "Installing $APK_PATH"
if ! adb install -r "$APK_PATH" > android/out/install.log 2>&1; then
    echo "FAIL adb install (see android/out/install.log)" >&2
    exit 1
fi

adb logcat -c || true
echo "Launching $ACTIVITY, capturing ${LIMIT}s of logcat"
adb shell am force-stop "$PKG" || true
adb shell am start -n "$ACTIVITY" > android/out/launch.log 2>&1
# Cap logcat capture manually so this script does not depend on coreutils timeout.
adb logcat -v time > "$OUT" 2>&1 &
LOGCAT_PID=$!
sleep "$LIMIT"
kill "$LOGCAT_PID" 2>/dev/null || true
wait "$LOGCAT_PID" 2>/dev/null || true

if grep -q 'BOOT_OK' "$OUT"; then
    echo "PASS  BOOT_OK found (game frame presented)"
    grep -m1 'BOOT_OK' "$OUT"
    exit 0
fi
echo "FAIL  BOOT_OK not found in $OUT"
if grep -q 'HOST_RENDER_OK' "$OUT"; then
    echo "NOTE  HOST_RENDER_OK seen: the host renderer presented, but no game frame did"
fi
grep -m5 'BOOT_FAIL' "$OUT" || true
tail -20 "$OUT"
exit 1
