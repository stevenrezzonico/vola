#!/usr/bin/env python3
"""Talk to the QEMU human monitor on a unix socket.

usage: mon.py SOCKET COMMAND...        run monitor commands, print their output
       mon.py --type SOCKET TEXT       type TEXT on the VM keyboard ("\\n" is Enter)
"""
import socket
import sys
import time

KEYS = {" ": "spc", "\n": "ret", "-": "minus", "=": "equal", ".": "dot", ",": "comma",
        "/": "slash", ";": "semicolon", "'": "apostrophe", "\\": "backslash",
        "_": "shift-minus", ":": "shift-semicolon", "!": "shift-1", "$": "shift-4",
        "&": "shift-7", "|": "shift-backslash", ">": "shift-dot", "<": "shift-comma",
        '"': "shift-apostrophe", "*": "shift-8", "(": "shift-9", ")": "shift-0", "~": "shift-grave_accent"}


def key(ch):
    if ch in KEYS:
        return KEYS[ch]
    if ch.isupper():
        return "shift-" + ch.lower()
    if ch.isalnum():
        return ch
    sys.exit(f"mon.py: no key for {ch!r}")


args = sys.argv[1:]
typing = args[0] == "--type"
if typing:
    args = args[1:]
path, commands = args[0], args[1:]
if typing:
    commands = ["sendkey " + key(c) for c in commands[0].replace("\\n", "\n")]

s = socket.socket(socket.AF_UNIX)
s.connect(path)
s.settimeout(0.3)


def read():
    out = b""
    while True:
        try:
            data = s.recv(65536)
        except socket.timeout:
            return out.decode(errors="replace")
        if not data:
            return out.decode(errors="replace")
        out += data


read()  # banner
for c in commands:
    s.sendall(c.encode() + b"\n")
    out = read()
    if typing:
        time.sleep(0.05)
    else:
        # Drop the echoed command line and the next prompt.
        print("\n".join(l for l in out.splitlines()[1:] if not l.startswith("(qemu)")))
