#!/bin/sh
# Test VM for Vola. Runs inside WSL2 Ubuntu (needs /dev/kvm, qemu-system-x86, python3).
#
#   sh vm/vm.sh create      fetch and verify the ISO if missing, install Alpine into a read-only base image
#   sh vm/vm.sh reset       throw away the work image; next run starts from the fresh install
#   sh vm/vm.sh run [gui]   boot the work image in the foreground (gui: window with virtio-gpu)
#   sh vm/vm.sh push        copy this repository to /srv/Vola in the running VM
#   sh vm/vm.sh ssh [cmd]   root shell or command in the running VM
#   sh vm/vm.sh stop        power the VM off
#   sh vm/vm.sh mon|type|shot   QEMU monitor: commands, keyboard input, screenshot
#
# State lives in $VM_DIR on the Linux filesystem, not under /mnt/c: qcow2 locking and
# SSH key permissions both fail on the Windows drive.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
VM_DIR=${VM_DIR:-$HOME/vola-vm}
base=$VM_DIR/base.qcow2
work=$VM_DIR/work.qcow2
key=$VM_DIR/key
port=2222
iso_version=3.24.4
iso_sha256=157d353f8e54252cad2d9812a0d56bb7fa2231fc154a110e1d180d7480ef8b4f

reset() {
	[ -f "$base" ] || { echo "no base image: run 'create' first" >&2; exit 1; }
	rm -f "$work"
	qemu-img create -q -f qcow2 -b "$base" -F qcow2 "$work"
}

case ${1:-} in
create)
	iso=$here/alpine-virt-$iso_version-x86_64.iso
	[ -f "$iso" ] || wget -O "$iso" \
		"https://dl-cdn.alpinelinux.org/alpine/v${iso_version%.*}/releases/x86_64/${iso##*/}"
	echo "$iso_sha256  $iso" | sha256sum -c -
	mkdir -p "$VM_DIR"
	[ -f "$key" ] || ssh-keygen -q -t ed25519 -N '' -C vola-vm -f "$key"
	rm -f "$base"
	qemu-img create -q -f qcow2 "$base" 8G
	python3 "$here/install.py" "$iso" "$base" "$key.pub" "$here/answers"
	chmod a-w "$base"
	reset
	;;
reset)
	reset
	;;
run)
	[ -f "$work" ] || reset
	if [ "${2:-}" = gui ]; then display=gtk; else display=none; fi
	# A sound card for pipewire and a USB controller for hot-plugged test sticks.
	exec qemu-system-x86_64 -enable-kvm -cpu host -m 2048 -smp 2 \
		-drive "file=$work,if=virtio,format=qcow2" \
		-nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:$port-:22" \
		-device virtio-vga -display "$display" \
		-audiodev none,id=snd -device intel-hda -device hda-duplex,audiodev=snd \
		-device qemu-xhci \
		-serial "file:$VM_DIR/serial.log" \
		-monitor "unix:$VM_DIR/monitor.sock,server=on,wait=off" \
		-qmp "unix:$VM_DIR/qmp.sock,server=on,wait=off" # for pointer input at a place (input-send-event)
	;;
mon)
	# Send QEMU monitor commands, one per argument: sh vm/vm.sh mon 'info usb'
	shift
	python3 "$here/mon.py" "$VM_DIR/monitor.sock" "$@"
	;;
type)
	# Type text on the VM keyboard; "\n" is Enter: sh vm/vm.sh type 'tester\n'
	python3 "$here/mon.py" --type "$VM_DIR/monitor.sock" "$2"
	;;
shot)
	# Save what the VM screen shows as a PNG: sh vm/vm.sh shot /tmp/screen.png
	python3 "$here/mon.py" "$VM_DIR/monitor.sock" "screendump $2 -f png"
	;;
push)
	# Copy the repository to /srv/Vola in the running VM.
	tar -C "$here/.." --exclude=.git --exclude='*.iso' -cf - . |
		sh "$0" ssh 'rm -rf /srv/Vola && mkdir /srv/Vola && tar -xf - -C /srv/Vola'
	;;
ssh)
	shift
	exec ssh -p "$port" -i "$key" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
		-o LogLevel=ERROR root@127.0.0.1 "$@"
	;;
stop)
	exec sh "$0" ssh poweroff
	;;
*)
	sed -n '2,11p' "$0" >&2
	exit 2
	;;
esac
