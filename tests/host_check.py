#!/usr/bin/env python3
"""Checks the log of a scripted imehost.exe run (see host/imehost.c).

    host_check.py <imehost.log> [daemon-loss | impostor <daemon output>]
"""
import sys

lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
sections = {"start": []}
current = sections["start"]
for line in lines:
    if line.startswith("--- "):
        current = sections.setdefault(line[4:], [])
    else:
        current.append(line)

failures = 0


def check(what, section, present=(), absent=()):
    global failures
    body = "\n".join(sections.get(section, ["<step missing>"]))
    ok = section in sections and all(p in body for p in present) and not any(a in body for a in absent)
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failures += 1
        print("     after '%s' the application saw:" % section)
        for line in body.splitlines() or ["<nothing>"]:
            print("       " + line)


if len(sys.argv) > 2 and sys.argv[2] == "daemon-loss":
    check("composition works before the loss", "ka typed", ['composition = "か"'])
    check("losing the daemon ends the composition and closes the IME", "Enter while the daemon is gone",
          ["WM_IME_ENDCOMPOSITION", "IMN_SETOPENSTATUS open=0"], ["RESULT"])
    check("the key that hit the loss is not passed on", "Enter while the daemon is gone", [], ["vk=0xd", "WM_CHAR"])
    check("afterwards keys reach the application untouched", "letter after the loss", ["WM_CHAR 'b'"], ["WM_IME"])
    check("the IME does not open without the daemon", "Hankaku/Zenkaku after the loss", [], ["open=1"])
    check("and keys still reach the application", "letter after the failed open", ["WM_CHAR 'c'"], ["WM_IME"])
    sys.exit(1 if failures else 0)

if len(sys.argv) > 3 and sys.argv[2] == "impostor":
    sections["impostor"] = open(sys.argv[3], encoding="utf-8").read().splitlines()
    check("the IME reaches the program on the port", "impostor", ["impostor: hello received"])
    check("and sends it nothing once it fails to prove itself", "impostor", [], ["kept talking"])
    check("the IME stays closed", "Hankaku/Zenkaku: open", [], ["open=1"])
    check("and keys reach the application untouched", "ka typed", ["WM_CHAR 'a'"], ["WM_IME"])
    sys.exit(1 if failures else 0)

check("Wine selected the IME from the registry", "start", ["ime_file=xivime.ime"])
check("TSF is hidden from the application", "start", ["tsf=unavailable"])
check("closed: keys reach the application untouched", "closed: letter", ["WM_CHAR 'a'"], ["WM_IME"])
check("Hankaku/Zenkaku opens the IME", "Hankaku/Zenkaku: open", ["IMN_SETOPENSTATUS open=1"])
check("the first letter starts a composition", "n", ["WM_IME_STARTCOMPOSITION"], ["WM_CHAR"])
check("Mozc's composition reaches the application", "nihongo typed", ['composition = "にほんご"'])
check("Space converts", "Space: convert", ['composition = "日本語"'])
check("the candidate list reaches the application", "Space: candidate list",
      ["IMN_OPENCANDIDATE", "  日本語", "> ニホンゴ"], ["["])
check("Enter commits the selected candidate", "Enter: commit",
      ["IMN_CLOSECANDIDATE", 'RESULT = "ニホンゴ"', "WM_IME_ENDCOMPOSITION"])
check("Enter with nothing composed is an ordinary Enter", "Enter with nothing composed",
      ["WM_KEYDOWN vk=0xd"], ["WM_IME"])
check("outside a text field a letter is a key press, not input", "open, outside the text field: letter",
      ["real key 0x57"], ["WM_IME", "WM_CHAR"])
check("composition works again inside the text field", "ka typed", ['composition = "か"'])
check("the application can cancel the composition", "application cancels the composition",
      ["WM_IME_ENDCOMPOSITION"], ["RESULT"])
check("the cancelled text does not come back", "letter after the cancel", ['composition = "ｎ"'])
check("leaving the text field while composing drops the composition",
      "composing, outside the text field: letter", ["WM_IME_ENDCOMPOSITION"], ["RESULT", "WM_CHAR"])
check("Muhenkan closes the IME outside a text field", "Muhenkan outside the text field: close",
      ["IMN_SETOPENSTATUS open=0"])
check("closed again: keys reach the application untouched", "closed again: letter", ["WM_CHAR 'b'"], ["WM_IME"])
check("Henkan opens the IME", "Henkan: open", ["IMN_SETOPENSTATUS open=1"])
check("Hankaku/Zenkaku closes the IME", "Hankaku/Zenkaku: close", ["IMN_SETOPENSTATUS open=0"])
sys.exit(1 if failures else 0)
