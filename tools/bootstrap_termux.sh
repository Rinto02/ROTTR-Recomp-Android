#!/usr/bin/env bash
# Replays tools/termux_requirements.txt in Termux. Safe to run repeatedly.
set -u
cd "$(git rev-parse --show-toplevel)" || exit 1

REQ=tools/termux_requirements.txt
[ -f "$REQ" ] || { echo "missing $REQ"; exit 1; }

if ! command -v pkg >/dev/null 2>&1; then
    echo "pkg not found: this script only runs in Termux" >&2
    exit 1
fi

# Repositories first: x11/glibc/tur provide termux-x11, glibc-runner and friends.
pkg install -y x11-repo tur-repo glibc-repo || echo "WARN: repository install failed, continuing"

while IFS='|' read -r tool source version date; do
    case "$tool" in ''|\#*) continue ;; esac
    tool="$(echo "$tool" | xargs)"
    source="$(echo "$source" | xargs)"
    if command -v "$tool" >/dev/null 2>&1; then
        echo "SKIP  $tool already present"
        continue
    fi
    cmd="${source#pkg }"
    # Only pkg installs are replayed; manual/script installs are documented only.
    if [ "$source" != "$cmd" ] && [ "${cmd#install}" != "$cmd" ]; then
        echo "RUN   pkg install -y $cmd"
        pkg install -y $cmd || echo "FAIL  $tool ($cmd)"
    else
        echo "SKIP  $tool has no replayable pkg source: $source"
    fi
done < "$REQ"

echo "== bootstrap done; verify with bash tools/check_env.sh"
