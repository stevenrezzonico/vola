#!/bin/sh
# Check the running desktop. Run as the login user while the session is up,
# from a terminal in the session or over SSH. Prints PASS or FAIL per check and
# exits non-zero if any check failed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
. "$here/../config.sh"

# Outside the session (SSH, another tty): borrow the session's environment from the bar.
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
	pid=$(pgrep -u "$(id -u)" -x vola-bar | head -n 1)
	if [ -n "$pid" ]; then
		for v in XDG_RUNTIME_DIR DBUS_SESSION_BUS_ADDRESS WAYLAND_DISPLAY; do
			line=$(tr '\0' '\n' <"/proc/$pid/environ" | grep "^$v=") && export "${line?}"
		done
	fi
fi

failed=0
pass() { echo "PASS  $1"; }
fail() { echo "FAIL  $1: $2"; failed=1; }
# check NAME REASON COMMAND...: PASS if the command succeeds
check() {
	name=$1 reason=$2
	shift 2
	if "$@" >/dev/null 2>&1; then pass "$name"; else fail "$name" "$reason"; fi
}
# Match the command line: busybox "pgrep -x" compares argv[0], which is a full path
# for D-Bus activated services, and the short name is cut at 15 characters.
running() { pgrep -f "(^|/)$1( |\$)" >/dev/null; }
# wait_for NAME: up to 5 s for a process to appear
wait_for() {
	i=0
	until running "$1"; do
		i=$((i + 1))
		[ "$i" -le 10 ] || return 1
		sleep 0.5
	done
}
session_call() { dbus-send --session --print-reply --reply-timeout=5000 --dest="$1" "$2" "$3"; }

check "session bus" "no D-Bus session bus; was vola-wm started by dbus-run-session?" \
	session_call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames
check "runtime directory" "XDG_RUNTIME_DIR is not a directory owned by you" \
	test -d "${XDG_RUNTIME_DIR:-/nonexistent}" -a -O "${XDG_RUNTIME_DIR:-/nonexistent}"

check "pipewire running" "not running" running pipewire
check "wireplumber running" "not running" running wireplumber
check "default audio sink" "wpctl finds no default sink" timeout 5 wpctl inspect @DEFAULT_AUDIO_SINK@

check "Wi-Fi connected" "iwd reports $wifi_if is not connected" \
	sh -c "timeout 5 iwctl station $wifi_if show | grep -Eq 'State +connected'"
check "DNS" "cannot resolve alpinelinux.org" timeout 10 nslookup alpinelinux.org

check "bluetoothd reachable" "org.bluez does not answer on the system bus" \
	dbus-send --system --print-reply --reply-timeout=5000 --dest=org.bluez / org.freedesktop.DBus.ObjectManager.GetManagedObjects

# Class backlight only: without it brightnessctl falls back to a keyboard LED.
if brightness=$(brightnessctl -c backlight get 2>/dev/null); then
	check "brightness writable" "cannot write; is the user in group video?" brightnessctl -c backlight set "$brightness"
else
	fail "brightness readable" "brightnessctl finds no backlight device"
fi

check "zram swap active" "no zram device in /proc/swaps" grep -q zram /proc/swaps

if command -v vainfo >/dev/null; then
	check "VA-API" "vainfo fails; check the VA driver in packages/hw-$hardware.list" vainfo
else
	fail "VA-API" "vainfo missing: doas apk add libva-utils, run again, then doas apk del libva-utils"
fi

# On-demand services: not running at idle, started by their first D-Bus call.
if running mako; then
	fail "mako idle" "already running; it must start only on the first notification"
else
	pass "mako idle"
	notify-send -t 1000 "verify.sh" "testing notification start"
	if wait_for mako; then pass "mako on demand"; else fail "mako on demand" "notify-send did not start it"; fi
	pkill -f '(^|/)mako( |$)'
fi

if running xdg-desktop-portal; then
	fail "portal idle" "already running; it must start only on demand"
else
	pass "portal idle"
	session_call org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1
	if wait_for xdg-desktop-portal; then pass "portal on demand"; else fail "portal on demand" "D-Bus did not start it"; fi
	if session_call org.freedesktop.impl.portal.desktop.wlr /org/freedesktop/portal/desktop org.freedesktop.DBus.Peer.Ping >/dev/null 2>&1; then
		pass "portal backend (wlr) on demand"
	else
		fail "portal backend (wlr) on demand" "xdg-desktop-portal-wlr did not start; is WAYLAND_DISPLAY in the D-Bus activation environment?"
	fi
	pkill -f '/xdg-(desktop-portal|document-portal|permission-store)'
fi

if running Xwayland; then
	fail "Xwayland idle" "running; it must start only when an X11 client connects"
else
	pass "Xwayland idle"
fi

exit $failed
