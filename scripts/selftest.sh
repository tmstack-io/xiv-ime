#!/bin/sh
# End-to-end check without the game and without touching the user's fcitx5:
#
#   1. the daemon alone, driven over its socket (tests/daemon_test.py)
#   2. the whole chain: a test host types keys inside a headless display, the
#      IME module runs in Wine, the daemon talks to a private fcitx5 + Mozc
#   3. the same chain with the daemon killed in the middle of a composition
#   4. the IME against a program that sits on the daemon's port but is not it
#
# XIVIME_PREFIX must name a scratch Wine prefix (create one with: wineboot -i),
# never the game's. Run it as "make check": that builds what it needs first.
# XIVIME_BUILD names the build directory (default: build).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
build=${XIVIME_BUILD:-$root/build}
prefix=${XIVIME_PREFIX:-}
die() { echo "error: $*" >&2; exit 1; }

[ -n "$prefix" ] || die "set XIVIME_PREFIX to a scratch prefix"
[ -d "$prefix/drive_c/windows/system32" ] || die "not a Wine prefix: $prefix"
[ "$(realpath "$prefix")" != "$(realpath "$HOME/.xlcore/wineprefix" 2>/dev/null)" ] ||
    die "XIVIME_PREFIX is the game's prefix; the self-test needs one of its own"
for file in xivime.ime xivimed imehost.exe; do
    [ -f "$build/$file" ] || die "$build/$file is missing; run: make tools"
done
wine=${XIVIME_WINE:-}
if [ -z "$wine" ]; then
    for candidate in "$HOME"/.xlcore/compatibilitytool/wine/*/bin/wine; do
        [ -x "$candidate" ] && wine=$candidate
    done
fi
[ -n "$wine" ] && [ -x "$wine" ] || die "no wine binary found (set XIVIME_WINE)"
export XIVIME_WINE="$wine" XIVIME_APP=imehost.exe XIVIME_DAEMON=skip XIVIME_IME="$build/xivime.ime"

fail=0
echo "== daemon"
"$here/fcitx-sandbox.sh" python3 "$root/tests/daemon_test.py" "$build/xivimed" 2>/dev/null || fail=1
echo "== daemon while fcitx5 hangs and restarts"
"$here/fcitx-sandbox.sh" python3 "$root/tests/daemon_faults.py" "$build/xivimed" 2>/dev/null || fail=1

"$here/xivime" install >/dev/null
# a module next to the host would be loaded instead of the one just installed
rm -f "${prefix:?}/drive_c/xivime.ime"
cp "$build/imehost.exe" "$prefix/drive_c/imehost.exe"
: > "$prefix/drive_c/xivimed.log"

# run_host <host mode> <log name> [daemon]: one scripted run of the test host
run_host() {
    rm -f "${prefix:?}/drive_c/$2"
    : > "$prefix/drive_c/xivime-run.log"
    WINEPREFIX="$prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" HEADLESS_TIMEOUT=90 \
        "$here/fcitx-sandbox.sh" "$here/headless-run.sh" \
        "$root/tests/selftest-job.sh" "${3:-$build/xivimed}" "$wine" "$prefix/drive_c" "$1" "$2" >/dev/null 2>&1 || true
    cat "$prefix/drive_c/xivime-run.log" >> "$prefix/drive_c/xivimed.log"
    [ -f "$prefix/drive_c/$2" ] || { echo "FAIL the test host did not run"; return 1; }
}

echo "== IME in Wine"
if run_host auto imehost.log; then
    python3 "$root/tests/host_check.py" "$prefix/drive_c/imehost.log" || fail=1
else
    fail=1
fi

echo "== daemon lost while composing"
if run_host auto-daemon-loss imehost-loss.log; then
    python3 "$root/tests/host_check.py" "$prefix/drive_c/imehost-loss.log" daemon-loss || fail=1
else
    fail=1
fi

echo "== another program on the daemon's port"
if run_host auto-daemon-loss imehost-impostor.log "$root/tests/fake_daemon.py"; then
    python3 "$root/tests/host_check.py" "$prefix/drive_c/imehost-impostor.log" impostor \
        "$prefix/drive_c/xivime-run.log" || fail=1
else
    fail=1
fi

[ "$fail" = 0 ] || { echo "--- IME log"; cat "$prefix/drive_c/xivime.log"; echo "--- daemon log"; cat "$prefix/drive_c/xivimed.log"; }
exit "$fail"
