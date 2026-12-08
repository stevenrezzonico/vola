#!/bin/sh
# Acceptance run, from a fresh install to a measured desktop. Runs inside WSL2 Ubuntu:
#
#   sh vm/accept.sh
#
# reset, install.sh --dry-run (as the user), install.sh twice, user.sh twice, reboot,
# log in on tty1 by keyboard, 60 s idle, measure.sh, verify.sh. Stops the VM at the end.
# In the VM, verify.sh cannot pass brightness, VA-API or Wi-Fi: there is no such hardware.
set -u
here=$(cd "$(dirname "$0")" && pwd)
VM_DIR=${VM_DIR:-$HOME/vola-vm}
vm() { sh "$here/vm.sh" "$@"; }
wait_ssh() {
	i=0
	until vm ssh true 2>/dev/null; do
		i=$((i + 1))
		[ "$i" -le 60 ] || { echo "accept.sh: VM does not answer SSH" >&2; exit 1; }
		sleep 2
	done
}
step() { printf '\n##### %s\n' "$*"; }

# A VM-only login password, generated once and kept outside the repository.
# The tty1 login and the swaylock test need one.
[ -f "$VM_DIR/password" ] || (umask 077 && tr -dc a-z0-9 </dev/urandom | head -c 12 >"$VM_DIR/password")
password=$(cat "$VM_DIR/password")

vm stop 2>/dev/null
while pgrep -x qemu-system-x86 >/dev/null; do sleep 1; done
vm reset
vm run &
wait_ssh
vm push
printf 'tester:%s\n' "$password" | vm ssh chpasswd

step "install.sh --dry-run as the login user: must change nothing"
vm ssh 'state() { apk info | wc -l; rc-update show -v | grep -c "| .*[a-z]"; ls /etc/doas.d | wc -l; id -nG tester; }
before=$(state)
su tester -c "sh /srv/Vola/install.sh --dry-run" >/tmp/dry.log 2>&1; echo "exit $?"
grep -c "would run\|^create\|^replace" /tmp/dry.log | sed "s/$/ planned actions/"
[ "$before" = "$(state)" ] && echo "state unchanged" || echo "STATE CHANGED"'

step "install.sh, first run"
vm ssh 'sh /srv/Vola/install.sh >/tmp/run1.log 2>&1; echo "exit $?"; grep "^==>\|^create\|^replace\|^OK:\|added to runlevel\|^install.sh:" /tmp/run1.log'
step "install.sh, second run: must only print its headings"
vm ssh 'sh /srv/Vola/install.sh; echo "exit $?"'

step "user.sh, first run"
vm ssh 'su tester -c "sh /srv/Vola/user.sh" | uniq -c'
step "user.sh, second run: must print nothing"
vm ssh 'su tester -c "sh /srv/Vola/user.sh"; echo "exit $?"'

step "reboot, log in on tty1, 60 s idle"
vm ssh reboot
sleep 8
wait_ssh
sleep 5 # SSH answers before the tty1 getty does
vm type 'tester\n'
sleep 2
vm type "$password\\n"
sleep 70

step "measure.sh (the SSH session adds sshd-session x2 and sh)"
vm ssh 'sh /srv/Vola/bin/measure.sh; echo "exit $?"'
step "verify.sh"
vm ssh 'su tester -c "sh /srv/Vola/bin/verify.sh"; echo "exit $?"'
step "enabled services"
vm ssh 'rc-update show -v | grep "| .*[a-z]"'

vm stop
wait
