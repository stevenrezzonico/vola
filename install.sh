#!/bin/sh
# Root part: packages, files under /etc and /usr/local, groups, services.
# Idempotent: a second run changes nothing. Settings come from config.sh.
#
# usage: install.sh [--dry-run]
#   --dry-run  prints what would be done and changes nothing
#
# It never touches partitions, the bootloader, the kernel command line or user data.
# Every file it replaces is first copied to /var/backups/vola/<timestamp>/.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
dry=
for arg; do
	case $arg in
	--dry-run) dry=1 ;;
	*) sed -n '2,9p' "$0" >&2; exit 2 ;;
	esac
done
. "$here/config.sh"

say() { echo "==> $*"; }
die() { echo "install.sh: $*" >&2; exit 1; }
run() {
	if [ -n "$dry" ]; then echo "would run: $*"; else "$@"; fi
}
# list FILE...: package names, one per line, comments removed
list() { sed 's/#.*//' "$@" | tr -s ' \t' '\n\n' | sed '/^$/d'; }

[ -f /etc/alpine-release ] || die "this is not Alpine Linux"
[ -n "$dry" ] || [ "$(id -u)" -eq 0 ] || die "run as root, or use --dry-run"
id "$user_name" >/dev/null 2>&1 || die "no login user '$user_name'; make one with adduser, or set user_name in /etc/vola.conf"

# --- repositories: stable main and community only ---------------------------
repos=$(grep -v '^#' /etc/apk/repositories)
echo "$repos" | grep -q '/community$' || die "enable the community repository in /etc/apk/repositories"
! echo "$repos" | grep -Eq '/(edge|testing)' || die "an edge or testing repository is enabled"
apk info -e -q linux-lts || echo "warning: linux-lts is not installed; the design expects it. Not changing the kernel."

# --- packages ---------------------------------------------------------------
say "packages"
hw=$here/packages/hw-$hardware.list
[ -f "$hw" ] || die "no $hw; set hardware in /etc/vola.conf"
lists=$hw
for f in "$here"/packages/*.list; do
	case ${f##*/} in hw-* | never.list) ;; *) lists="$lists $f" ;; esac
done
# shellcheck disable=SC2086 # word lists on purpose, here and below
pkgs=$(list $lists)
never=$(list "$here/packages/never.list")

run apk update -q
missing=
for p in $pkgs; do
	[ -n "$(apk search -e "$p")" ] || missing="$missing $p"
done
[ -z "$missing" ] || die "not in the repositories:$missing"

# shellcheck disable=SC2086
plan=$(apk add --simulate $pkgs)
# Exact package names: "apk info -e" also matches what another package provides
# (pipewire-pulse provides "pulseaudio").
installed=$(apk info)
for n in $never; do
	! echo "$plan" | grep -q "Installing $n (" || die "'$n' would be installed as a dependency; nothing was changed"
	! echo "$installed" | grep -qx "$n" || die "'$n' is installed; the design forbids it"
done
# shellcheck disable=SC2086
run apk add $pkgs

# --- device manager: libinput and wlroots need udev -------------------------
# Each service by name, not "setup-devd udev" once: on a laptop udev was in sysinit without
# udev-trigger, so no driver was loaded at boot (no graphics, no Wi-Fi, no keyboard in the session).
levels=$(rc-update show | awk '{ s = $1; for (i = 3; i <= NF; i++) print s, $i }')
in_level() { echo "$levels" | grep -qx "$1 $2"; }
if ! in_level udev sysinit || ! in_level udev-trigger sysinit || ! in_level udev-settle sysinit ||
		! in_level udev-postmount default || in_level mdev sysinit || in_level hwdrivers sysinit; then
	say "device manager"
	run apk add -q eudev udev-init-scripts udev-init-scripts-openrc
	for s in mdev hwdrivers; do
		! in_level "$s" sysinit || run rc-update del "$s" sysinit
	done
	for s in udev udev-trigger udev-settle; do
		in_level "$s" sysinit || run rc-update add "$s" sysinit
	done
	in_level udev-postmount default || run rc-update add udev-postmount default
	echo "note: the device manager changed. Reboot before you log in to the desktop."
fi

# --- files ------------------------------------------------------------------
say "files"
backup=/var/backups/vola/$(date +%Y%m%d-%H%M%S)
tmp=$(mktemp)
building=
# The packages for the compiler go again however the script ends.
trap 'rm -f "$tmp"; [ -z "$building" ] || apk del -q .vola-build' EXIT

# place DEST MODE: install $tmp at DEST, unless DEST is already identical.
place() {
	if [ -f "$1" ] && cmp -s "$tmp" "$1" && [ "$(stat -c %a "$1")" = "$2" ]; then
		return 0
	fi
	if [ -f "$1" ]; then
		echo "replace $1 (original kept in $backup)"
		run mkdir -p "$backup$(dirname "$1")"
		run cp -p "$1" "$backup$1"
	else
		echo "create $1"
		# uninstall.sh removes what is listed here and restores everything else from a backup.
		[ -n "$dry" ] || { mkdir -p "${backup%/*}" && echo "$1" >>"${backup%/*}/created"; }
	fi
	[ -n "$dry" ] || install -D -m "$2" -o root -g root "$tmp" "$1"
}
# put SRC DEST MODE: render SRC (@user_name@) and place it.
put() {
	sed "s|@user_name@|$user_name|g" "$1" >"$tmp"
	place "$2" "$3"
}

(cd "$here/system" && find . -type f) | while read -r f; do
	f=${f#./}
	case $f in etc/zzz.d/* | etc/local.d/*) mode=755 ;; *) mode=644 ;; esac
	put "$here/system/$f" "/$f" "$mode"
done
put "$here/bin/usb-mount" /usr/local/sbin/usb-mount 755
put "$here/bin/autologin" /usr/local/sbin/autologin 755
for f in battery-watch wifi-menu bt-menu sound-menu app-menu theme-toggle idle-lock night-light screenshot appimage-sync session-end vola-update; do
	put "$here/bin/$f" "/usr/local/bin/$f" 755
done
# The installed release, for Settings and vola-update: "0." and the number of commits, which
# is the name of the release GitHub makes of the same commit. No file when this copy is no
# git checkout.
if commits=$(git -C "$here" rev-list --count HEAD 2>/dev/null); then
	echo "0.$commits" >"$tmp"
	place /etc/vola-release 644
fi
# fuzzel drew the search field and the lists of the status items until 14 December 2026;
# the bar draws them now (docs/DECISIONS.md).
if apk info -e fuzzel >/dev/null 2>&1; then
	echo "remove fuzzel"
	run apk del -q fuzzel
fi
for f in launcher desktop-menu; do # they started fuzzel
	[ ! -e "/usr/local/bin/$f" ] || { echo "remove /usr/local/bin/$f"; run rm -f "/usr/local/bin/$f"; }
done
# The compositor, the bar and the application grid are C programs of our own (src/).
# They are compiled here, and the compiler removed again.
compile=
for p in vola-bar vola-apps vola-wm vola-settings vola-files vola-dialog; do
	b=/usr/local/bin/$p
	# Its self-test fails when a library it was linked to is gone (a new Alpine release).
	# Its parts: for the bar the files of src/bar, for the bar and the grid src/vola.h.
	case $p in vola-bar) parts="$here/src/vola.h $here/src/bar" ;; vola-apps) parts="$here/src/vola.h" ;; *) parts= ;; esac
	# shellcheck disable=SC2086 # two paths
	if [ -f "$b" ] && [ ! "$here/src/$p.c" -nt "$b" ] && [ ! "$here/src/build.sh" -nt "$b" ] &&
		{ [ -z "$parts" ] || [ -z "$(find $parts -type f -newer "$b" 2>/dev/null)" ]; } &&
		[ ! "$here/protocols/appmenu.xml" -nt "$b" ] && "$b" --test >/dev/null 2>&1; then
		: # compiled by an earlier run, source unchanged
	else
		compile="$compile $p"
	fi
done
if [ -n "$compile" ]; then
	echo "compile$compile"
	build=$(list "$here/src/build.list")
	for p in $build; do
		[ -n "$(apk search -e "$p")" ] || die "not in the repositories: $p"
	done
	# shellcheck disable=SC2086
	plan=$(apk add --simulate $build)
	for n in $never; do
		! echo "$plan" | grep -q "Installing $n (" || die "'$n' would be installed to compile$compile; nothing was changed"
	done
	if [ -z "$dry" ]; then
		# shellcheck disable=SC2086
		building=1
		apk add -q --virtual .vola-build $build
		for p in $compile; do
			sh "$here/src/build.sh" "$p" "$tmp" || die "$p did not compile"
			place "/usr/local/bin/$p" 755
			touch "/usr/local/bin/$p" # one that came out the same is not replaced: without this it would stay older than its source
		done
		apk del -q .vola-build
		building=
	fi
fi
# WhiteSur icons (GPL-3.0) are not an Alpine package.
# icons/whitesur.sh fetches one pinned, checksummed commit from GitHub. Unpacked beside the old tree and then swapped, so a failure changes nothing.
i=/usr/share/icons
want=$(sed -n 's|^commit=||p' "$here/icons/whitesur.sh" | cut -c1-40)
if [ "$(cat $i/WhiteSur/.vola 2>/dev/null)" != "$want" ]; then
	pack=
	if [ -n "$dry" ]; then
		echo "would download the WhiteSur icons from GitHub and install them in $i"
	else
		echo "download the WhiteSur icons from GitHub; install $i/WhiteSur"
		pack=$(mktemp)
		sh "$here/icons/whitesur.sh" "$pack" || { rm -f "$pack"; die "the WhiteSur icons could not be fetched; nothing was changed"; }
	fi
	if [ -z "$dry" ]; then
		rm -rf $i/.vola-new
		mkdir -p $i/.vola-new
		tar -xzf "$pack" -C $i/.vola-new || die "$pack did not unpack"
		[ "$(cat $i/.vola-new/WhiteSur/.vola)" = "$want" ] || die "$pack holds another version of the icons"
		rm -rf $i/WhiteSur $i/WhiteSur-dark $i/WhiteSur-light
		mv $i/.vola-new/WhiteSur $i/.vola-new/WhiteSur-dark $i/.vola-new/WhiteSur-light $i/
		rmdir $i/.vola-new
		rm -f "$pack"
	fi
fi
[ -n "$dry" ] || udevadm control --reload 2>/dev/null || true # no udevd running yet: rules load at boot

# Lid: the stock acpid handler suspends on lid close only on battery.
handler=/etc/acpi/handler.sh
stock='power-supply-ac || suspend'
always='suspend # Vola: lid_suspend_on_ac=yes'
if [ -f "$handler" ]; then
	if [ "$lid_suspend_on_ac" = yes ]; then
		sed "s/^\t$stock\$/\t$always/" "$handler" >"$tmp"
	else
		sed "s/^\t$always\$/\t$stock/" "$handler" >"$tmp"
	fi
	place "$handler" "$(stat -c %a "$handler")"
fi

# Wi-Fi belongs to iwd alone: drop wireless stanzas from /etc/network/interfaces
# and the wpa_supplicant service that setup-alpine enables for them.
# The networks that wpa_supplicant knows go to iwd first, so Wi-Fi comes back by itself after
# the reboot. The passphrase is copied on this computer only and never printed.
# shortcut: a network name with other characters than letters, digits, space, - and _ is
# skipped (iwd wants its file name hex-encoded); connect that one once with iwctl.
wpa=${VOLA_WPA:-/etc/wpa_supplicant/wpa_supplicant.conf}
iwd_dir=${VOLA_IWD:-/var/lib/iwd}
if [ -f "$wpa" ]; then
	[ -n "$dry" ] || (umask 077 && mkdir -p "$iwd_dir")
	(umask 077 && awk -v dir="$iwd_dir" -v dry="$dry" -f "$here/wifi-to-iwd.awk" "$wpa")
fi
interfaces=/etc/network/interfaces
if grep -Eq '^(auto|iface|allow-hotplug)[[:space:]]+wl' "$interfaces"; then
	awk 'BEGIN { RS = ""; ORS = "\n\n" } !/(^|\n)(auto|iface|allow-hotplug)[ \t]+wl/' "$interfaces" >"$tmp"
	place "$interfaces" "$(stat -c %a "$interfaces")"
	echo "note: Wi-Fi moved to iwd. A network not carried over: iwctl station $wifi_if connect <network>"
fi
# Runlevel by runlevel: "rc-update -a del" fails for each runlevel the service is not in,
# and that ended this script on a computer with Wi-Fi.
for level in $(rc-update show | awk '$1 == "wpa_supplicant" { for (i = 3; i <= NF; i++) print $i }'); do
	run rc-update del wpa_supplicant "$level"
done

# Fewer resident processes (owner's decision, 3 December 2026):
# seatd and iwd each pipe their log through a logger process of their own.
for svc in seatd iwd; do
	conf=/etc/conf.d/$svc
	[ -f "$conf" ] || continue
	{ grep -v '^error_logger=' "$conf"; echo 'error_logger=""'; } >"$tmp"
	place "$conf" "$(stat -c %a "$conf")"
done
# Keep the gettys on tty1 (the session) and tty2 (the way out of a broken session).
# tty0 is the console in front: a getty there (setup-alpine left one on aarch64) takes the
# keys from the one on tty1.
# A serial getty stays only where the kernel command line names that port as a console:
# setup-alpine put three on a laptop that has no serial plug.
serial=$(tr ' ' '\n' </proc/cmdline | sed -n 's/^console=\(ttyS[0-9]*\).*/\1/p' | tr '\n' '|')
sed 's/^tty[03-6]::respawn:/#&/' /etc/inittab |
	awk -F: -v keep="|$serial" '/^ttyS[0-9]+::respawn:/ && !index(keep, "|" $1 "|") { $0 = "#" $0 } { print }' >"$tmp"
if ! cmp -s "$tmp" /etc/inittab; then
	place /etc/inittab "$(stat -c %a /etc/inittab)"
	run kill -HUP 1 # init reads inittab again
fi

# Now too, not only from the next start; programs started after this get it.
run sh /etc/local.d/vola-memory.start

# --- groups -----------------------------------------------------------------
say "groups"
for g in $user_groups; do
	id -nG "$user_name" | tr ' ' '\n' | grep -qx "$g" || run addgroup "$user_name" "$g"
done

# --- services ---------------------------------------------------------------
say "services"
for s in dbus seatd iwd bluetooth tlp acpid ntpd zram-init local; do
	rc-update show default | awk '{print $1}' | grep -qx "$s" || run rc-update add "$s" default
done

say "done"
echo "Reboot, log in on tty1 as $user_name, and run: sh $here/user.sh"
