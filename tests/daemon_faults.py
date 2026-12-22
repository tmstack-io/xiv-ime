#!/usr/bin/env python3
"""What xivimed does when fcitx5 hangs or restarts.

The rule being checked: the IME inside the game must get an answer quickly no
matter what state fcitx5 is in, and input must work again afterwards.

Run it through scripts/fcitx-sandbox.sh; it stops and restarts that sandbox's
fcitx5, never the user's:

    scripts/fcitx-sandbox.sh python3 tests/daemon_faults.py build/xivimed
"""
import os
import signal
import subprocess
import sys
import time

import daemon_test
from daemon_test import FOCUS, HENKAN, RETURN, Client, check

FCITX = "org.fcitx.Fcitx5"


def fcitx_pid():
    out = subprocess.run(
        ["busctl", "--user", "call", "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
         "GetConnectionUnixProcessID", "s", FCITX],
        capture_output=True, text=True)
    return int(out.stdout.split()[1]) if out.returncode == 0 else None


def wait_for(condition, seconds=10):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if condition():
            return True
        time.sleep(0.05)
    return False


def timed(call):
    start = time.perf_counter()
    result = call()
    return result, time.perf_counter() - start


def main():
    daemon = subprocess.Popen([sys.argv[1], "--verbose"])
    endpoint = os.path.join(os.environ["XDG_RUNTIME_DIR"], "xivime", "endpoint")
    restarted = None
    try:
        wait_for(lambda: os.path.exists(endpoint), 5)
        port, token, _ = open(endpoint).read().split()
        pid = fcitx_pid()
        command = open("/proc/%d/cmdline" % pid, "rb").read().decode().split("\0")[:-1]

        c = Client(int(port), token)
        c.hello()
        c.key(HENKAN)
        s = c.type("ka")
        check("composition works before the faults", s.open and s.preedit == "か", repr(s.preedit))

        # ---- fcitx5 hangs ----
        os.kill(pid, signal.SIGSTOP)
        s, took = timed(lambda: c.key(ord("a")))
        check("hung fcitx5: the key is answered within the IME's patience", took < 1.45, "%.2f s" % took)
        check("hung fcitx5: the answer closes the input method",
              not s.handled and not s.open and not s.preedit and not s.commit)
        s, took = timed(lambda: c.key(ord("b")))
        check("hung fcitx5: later keys are answered at once", took < 0.05 and not s.handled, "%.3f s" % took)
        other = Client(int(port), token)
        _, took = timed(other.hello)
        check("hung fcitx5: a new connection is accepted at once", took < 0.05, "%.3f s" % took)
        other.sock.close()

        os.kill(pid, signal.SIGCONT)
        time.sleep(3.2)  # the daemon leaves fcitx5 alone for 3 s after a timeout
        s = c.key(HENKAN)
        check("after the hang: the input method opens again", s.handled and s.open)
        s = c.type("ka")
        check("after the hang: composition starts clean", s.preedit == "か", repr(s.preedit))
        s = c.key(RETURN)
        check("after the hang: Enter commits", s.commit == "か", repr(s.commit))

        # ---- fcitx5 restarts ----
        c.type("ki")
        os.kill(pid, signal.SIGTERM)
        check("fcitx5 stopped", wait_for(lambda: fcitx_pid() is None))
        s, took = timed(lambda: c.key(ord("a")))
        check("no fcitx5: keys are answered at once and not handled",
              took < 0.05 and not s.handled and not s.open and not s.preedit, "%.3f s" % took)
        check("no fcitx5: the daemon does not start one", fcitx_pid() is None)

        restarted = subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        check("fcitx5 started again", wait_for(lambda: fcitx_pid() is not None))
        s = c.request(FOCUS, b"\1")
        check("restarted fcitx5: nothing is left of the old composition", not s.preedit and not s.commit)
        s = c.key(HENKAN)
        check("restarted fcitx5: the input method opens", s.handled and s.open)
        s = c.type("ka")
        check("restarted fcitx5: composition works", s.preedit == "か", repr(s.preedit))
        s = c.key(RETURN)
        check("restarted fcitx5: Enter commits", s.commit == "か", repr(s.commit))
    finally:
        if restarted:
            restarted.terminate()
            restarted.wait(timeout=5)
        daemon.terminate()
        code = daemon.wait(timeout=5)
    check("the daemon stops cleanly on SIGTERM", code == 0, str(code))
    check("endpoint file is removed on exit", not os.path.exists(endpoint))
    return 1 if daemon_test.failures else 0


if __name__ == "__main__":
    sys.exit(main())
