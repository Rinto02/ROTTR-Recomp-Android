#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
package_name="com.rottr.recomp"
log_file="${repo_root}/device-logcat.log"

if command -v adb >/dev/null 2>&1; then
    adb_bin="$(command -v adb)"
elif [[ -n "${ANDROID_SDK_ROOT:-}" && -x "${ANDROID_SDK_ROOT}/platform-tools/adb" ]]; then
    adb_bin="${ANDROID_SDK_ROOT}/platform-tools/adb"
elif [[ -n "${ANDROID_HOME:-}" && -x "${ANDROID_HOME}/platform-tools/adb" ]]; then
    adb_bin="${ANDROID_HOME}/platform-tools/adb"
else
    echo "adb was not found; install Android platform-tools or set ANDROID_SDK_ROOT." >&2
    exit 1
fi

if [[ -n "${ANDROID_SERIAL:-}" ]]; then
    serial="${ANDROID_SERIAL}"
else
    mapfile -t devices < <("${adb_bin}" devices | awk 'NR > 1 && $2 == "device" { print $1 }')
    if [[ "${#devices[@]}" -ne 1 ]]; then
        echo "Expected exactly one connected Android device; found ${#devices[@]}." >&2
        echo "Connect the phone, enable USB debugging, and accept its authorization prompt." >&2
        exit 1
    fi
    serial="${devices[0]}"
fi

pid="$("${adb_bin}" -s "${serial}" shell pidof -s "${package_name}" | tr -d '\r')"
if [[ -z "${pid}" ]]; then
    echo "The app is not running. Launch ${package_name} on the phone, then rerun this script." >&2
    exit 1
fi

"${adb_bin}" -s "${serial}" logcat -d --pid="${pid}" -v threadtime > "${log_file}"
echo "Saved app-process logs to ${log_file}"
echo "Log lines: $(wc -l < "${log_file}")"
