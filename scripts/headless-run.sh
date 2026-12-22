#!/bin/sh
# Run a command inside a throwaway headless sway + Xwayland session, so Wine
# windows never appear on (or take focus from) the real desktop.
# usage: headless-run.sh <command> [args...]
# The session runtime directory is left behind under $XDG_RUNTIME_DIR (small, cleared at logout).
set -eu

rt=$(mktemp -d "${XDG_RUNTIME_DIR:-/tmp}/xivime-headless.XXXXXX")
chmod 700 "$rt"

cmd=""
for a in "$@"; do cmd="$cmd '$(printf %s "$a" | sed "s/'/'\\\\''/g")'"; done
printf '%s\n' "#!/bin/sh" "$cmd > '$rt/out' 2>&1" "echo \$? > '$rt/status'" "swaymsg exit" > "$rt/job.sh"
chmod +x "$rt/job.sh"
printf '%s\n' "xwayland enable" "exec '$rt/job.sh'" > "$rt/config"

env -u DISPLAY -u WAYLAND_DISPLAY -u SWAYSOCK -u HYPRLAND_INSTANCE_SIGNATURE \
    XDG_RUNTIME_DIR="$rt" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
    timeout "${HEADLESS_TIMEOUT:-120}" sway -c "$rt/config" > "$rt/sway.log" 2>&1 || true

if [ ! -f "$rt/out" ]; then
    echo "headless session failed:" >&2
    tail -20 "$rt/sway.log" >&2
    exit 1
fi
cat "$rt/out"
exit "$(cat "$rt/status" 2>/dev/null || echo 1)"
