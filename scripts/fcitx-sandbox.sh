#!/bin/sh
# Run a command against a private fcitx5 + Mozc: its own D-Bus session bus,
# its own home directory, no display. Nothing typed here reaches the user's
# fcitx5 or Mozc's learning data.
#
#   fcitx-sandbox.sh <command> [args...]
#
# The command sees DBUS_SESSION_BUS_ADDRESS of the private bus.
set -eu

[ $# -ge 1 ] || { echo "usage: $0 <command> [args...]" >&2; exit 2; }

box=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/xivime-fcitx.XXXXXX")
mkdir -p "$box/home/.config/fcitx5" "$box/run"
chmod 700 "$box/run"

cat > "$box/home/.config/fcitx5/profile" <<'EOF'
[Groups/0]
Name=Default
Default Layout=jp
DefaultIM=mozc

[Groups/0/Items/0]
Name=keyboard-jp
Layout=

[Groups/0/Items/1]
Name=mozc
Layout=

[GroupOrder]
0=Default
EOF

cat > "$box/home/.config/fcitx5/config" <<'EOF'
[Hotkey/TriggerKeys]
0=Zenkaku_Hankaku

[Hotkey/ActivateKeys]
0=Henkan

[Hotkey/DeactivateKeys]
0=Muhenkan

[Behavior]
ActiveByDefault=False
EOF

cat > "$box/job.sh" <<'EOF'
#!/bin/sh
fcitx5 --disable=wayland,waylandim,xcb,xim,ibusfrontend,fcitx4frontend,classicui,kimpanel,notificationitem,notifications,clipboard \
    >"$XIVIME_BOX/fcitx5.log" 2>&1 &
fcitx=$!
i=0
until busctl --user status org.fcitx.Fcitx5 >/dev/null 2>&1; do
    i=$((i + 1))
    [ "$i" -lt 100 ] || { echo "fcitx5 did not start; see $XIVIME_BOX/fcitx5.log" >&2; kill "$fcitx" 2>/dev/null; exit 1; }
    sleep 0.1
done
"$@"
status=$?
kill "$fcitx" 2>/dev/null
wait "$fcitx" 2>/dev/null
exit "$status"
EOF
chmod +x "$box/job.sh"

status=0
env -u DISPLAY -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS -u XMODIFIERS \
    HOME="$box/home" XDG_CONFIG_HOME="$box/home/.config" XDG_DATA_HOME="$box/home/.local/share" \
    XDG_CACHE_HOME="$box/home/.cache" XDG_RUNTIME_DIR="$box/run" XIVIME_BOX="$box" \
    dbus-run-session -- "$box/job.sh" "$@" || status=$?

# Mozc's conversion server outlives fcitx5; stop the one that belongs to this sandbox.
for pid in $(pgrep -x mozc_server 2>/dev/null || true); do
    if tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | grep -qx "HOME=$box/home"; then kill "$pid" 2>/dev/null || true; fi
done
exit "$status"
