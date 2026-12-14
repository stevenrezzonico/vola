#!/bin/sh
# Take Vola off the system: the reverse of install.sh, as far as it can be reversed.
#
# usage: uninstall.sh [--dry-run]
#   --dry-run  prints what would be done and changes nothing
#
# - A file install.sh created (it keeps a list, /var/backups/vola/created) is removed. A
#   file it replaced or edited comes back from the oldest backup under /var/backups/vola,
#   which is the file as it was before Vola.
# - Every file it removes or overwrites is first copied to /var/backups/vola/<timestamp>-uninstall/.
# - Packages, services, groups and the udev device manager stay as they are: the script
#   cannot know which of them were there before. It prints the commands instead.
# - Nothing in a home directory is touched. It prints what user.sh put there.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
dry=
for arg; do
	case $arg in
	--dry-run) dry=1 ;;
	*) sed -n '2,13p' "$0" >&2; exit 2 ;;
	esac
done
. "$here/config.sh"

list() { sed 's/#.*//' "$@" | tr -s ' \t' '\n\n' | sed '/^$/d'; }
run() {
	if [ -n "$dry" ]; then echo "would run: $*"; else "$@"; fi
}
[ -n "$dry" ] || [ "$(id -u)" -eq 0 ] || { echo "uninstall.sh: run as root, or use --dry-run" >&2; exit 1; }

# VOLA_ROOT: a directory to take for /, for test.sh (with --dry-run).
root=${VOLA_ROOT:-}
[ -z "$root" ] || [ -n "$dry" ] || { echo "uninstall.sh: VOLA_ROOT is for --dry-run only" >&2; exit 1; }
backups=$root/var/backups/vola
saved=$backups/$(date +%Y%m%d-%H%M%S)-uninstall
# save FILE: keep the file as it is now, before it is removed or overwritten.
save() {
	[ -f "$root$1" ] || return 0
	run mkdir -p "$saved$(dirname "$1")"
	run cp -p "$root$1" "$saved$1"
}
# undo FILE: a file Vola created goes; any other comes back from its oldest backup.
undo() {
	if grep -qxF "$1" "$backups/created" 2>/dev/null; then
		if [ -e "$root$1" ]; then
			echo "remove $1"
			save "$1"
			run rm -f "$root$1"
		fi
		return 0
	fi
	for d in "$backups"/*/; do # timestamps: the first is the oldest
		case $d in *-uninstall/) continue ;; esac # what an earlier uninstall saved is not an original
		if [ -f "$d${1#/}" ]; then
			cmp -s "$d${1#/}" "$root$1" && return 0
			echo "restore $1 from $d"
			save "$1"
			run cp -p "$d${1#/}" "$root$1"
			return 0
		fi
	done
	if [ -e "$root$1" ] && [ "${2:-}" != keep ]; then
		echo "remove $1"
		save "$1"
		run rm -f "$root$1"
	fi
}

(cd "$here/system" && find . -type f) | while read -r f; do
	undo "/${f#./}"
done
undo /usr/local/sbin/usb-mount
undo /usr/local/sbin/autologin
undo /etc/vola-release
for f in battery-watch wifi-menu bt-menu sound-menu app-menu theme-toggle idle-lock night-light screenshot appimage-sync launcher desktop-menu session-end \
	vola-bar vola-apps vola-wm vola-settings vola-files vola-dialog vola-update; do
	undo "/usr/local/bin/$f"
done
# Files install.sh edited in place: back only when there is a backup, never removed.
for f in /etc/acpi/handler.sh /etc/network/interfaces /etc/conf.d/seatd /etc/conf.d/iwd /etc/inittab; do
	undo "$f" keep
done
run rm -f "$backups/created"
[ -n "$dry" ] || kill -HUP 1 # init reads inittab again
[ -n "$dry" ] || udevadm control --reload 2>/dev/null || true

# Only the icons this repository fetched: its marker file says so.
if [ -f /usr/share/icons/WhiteSur/.vola ]; then
	echo "remove the WhiteSur icons from /usr/share/icons"
	run rm -rf /usr/share/icons/WhiteSur /usr/share/icons/WhiteSur-dark /usr/share/icons/WhiteSur-light
fi

cat <<EOF

Left as they are, because they may have been there before Vola:
  services   rc-update del <name> default   for: seatd iwd bluetooth tlp zram-init (and dbus, acpid, ntpd, local)
  packages   apk del <name>                 the lists are in $here/packages
             $(list "$here"/packages/desktop.list | tr '\n' ' ')
  udev       setup-devd mdev                if the system used mdev before
  backups    $backups

In the home directory of $user_name, user.sh wrote ~/.profile, ~/.config/vola and files under
~/.config and ~/.local/share. What they replaced is in ~/.vola-backup, oldest first.
That ~/.profile starts the desktop only while vola-wm is installed: tty1 is a plain shell again.
EOF
