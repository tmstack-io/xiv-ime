#!/bin/sh
# Runs inside the headless display and the private fcitx5 session that
# scripts/selftest.sh sets up: start the daemon, then let the test host type.
#   selftest-job.sh <xivimed> <wine> <drive_c of the prefix> <host mode> <host log name>
# What the daemon prints goes to <drive_c>/xivime-run.log.
set -u
xivimed=$1 wine=$2 drive_c=$3 mode=$4 log=$5

"$xivimed" --verbose 2>>"$drive_c/xivime-run.log" &
daemon=$!
i=0
until [ -s "$XDG_RUNTIME_DIR/xivime/endpoint" ]; do
    i=$((i + 1))
    [ "$i" -lt 50 ] || { echo "xivimed did not start" >&2; exit 1; }
    sleep 0.1
done

# The host asks for the daemon's death by creating a marker file (see host/imehost.c).
marker="$drive_c/xivime-stop-daemon"
(
    while kill -0 "$daemon" 2>/dev/null; do
        if [ -e "$marker" ]; then
            kill -KILL "$daemon"
            rm -f "${marker:?}"
        fi
        sleep 0.05
    done
) &
watcher=$!

# XMODIFIERS=@im=null is what XIVLauncher's "FixIM" sets: X11 input methods stay out of the way
XMODIFIERS=@im=null timeout 60 "$wine" 'C:\imehost.exe' "C:\\$log" "$mode" >/dev/null 2>&1
status=$?
kill "$daemon" "$watcher" 2>/dev/null
wait "$daemon" "$watcher" 2>/dev/null
exit "$status"
