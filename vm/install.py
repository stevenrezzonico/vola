#!/usr/bin/env python3
"""Unattended Alpine install: boot the ISO in QEMU and drive setup-alpine over the serial console.

usage: install.py ISO DISK PUBKEY ANSWERS
"""
import os
import re
import select
import subprocess
import sys
import time

iso, disk, pubkey, answers = sys.argv[1:5]
text = open(answers).read().replace("@SSHKEY@", open(pubkey).read().strip())
assert "EOF_ANSWERS" not in text

qemu = subprocess.Popen(
    ["qemu-system-x86_64", "-enable-kvm", "-cpu", "host", "-m", "1024", "-smp", "2",
     "-nographic", "-cdrom", iso, "-boot", "d",
     "-drive", f"file={disk},if=virtio,format=qcow2",
     "-nic", "user,model=virtio-net-pci"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
fd = qemu.stdout.fileno()
buf = b""


def wait(pattern, timeout):
    """Echo console output until `pattern` (a regex) appears; return the match."""
    global buf
    end = time.time() + timeout
    while time.time() < end:
        if select.select([fd], [], [], 1)[0]:
            data = os.read(fd, 65536)
            if not data:
                break
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
            buf += data
        m = re.search(pattern, buf)
        if m:
            buf = buf[m.end():]
            return m
    qemu.kill()
    sys.exit(f"\ninstall.py: no {pattern!r} within {timeout}s")


def send(line):
    qemu.stdin.write(line.encode() + b"\n")
    qemu.stdin.flush()


wait(rb"login: ", 180)
send("root")
wait(rb":~# ", 30)
send("cat > /tmp/answers <<'EOF_ANSWERS'\n" + text + "\nEOF_ANSWERS")
wait(rb":~# ", 30)
# The echoed command shows "$?", so only the real result matches the digit.
send("ERASE_DISKS=/dev/vda setup-alpine -e -f /tmp/answers; echo INSTALL_RC=$?")
rc = int(wait(rb"INSTALL_RC=(\d+)", 900).group(1))
send("poweroff")
qemu.wait(120)
sys.exit(rc)
