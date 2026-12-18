#!/usr/bin/env bash
# Detach a mounted disk image. Finder, Spotlight or the runner's own
# scanners can hold a freshly written volume for a while, so retry while
# hdiutil reports it as busy (exit status 16), with the same schedule as
# hdiutil_retry in macos-dmg.sh: five attempts, 5/10/15/20 s apart. Any
# other error fails at once. hdiutil's own messages go to stderr so a
# failed detach says why.
#
# Usage: macos-detach-dmg.sh MOUNT_POINT
set -eu

mount_dir="${1:?missing mount point}"
max_attempts=5
for ((attempt = 1; attempt <= max_attempts; attempt++)); do
    if hdiutil detach "${mount_dir}" >&2; then
        exit 0
    else
        status=$?
    fi
    if ((status != 16 || attempt == max_attempts)); then
        exit "${status}"
    fi
    delay=$((attempt * 5))
    echo "Volume ${mount_dir} is busy. Retrying detach in ${delay} s (${attempt}/${max_attempts})." >&2
    sleep "${delay}"
done
