#!/bin/sh
# User part: render the home/ templates into $HOME. Run as the login user, not root.
# Safe to re-run: unchanged files are skipped, replaced files are backed up first.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" -ne 0 ] || { echo "user.sh: run as the login user, not root" >&2; exit 1; }
. "$here/config.sh"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# The lock screen starts with the Night picture; "Plain colour" in Settings writes "none" here.
mkdir -p "$HOME/.config/vola"
[ -e "$HOME/.config/vola/lockimage" ] || echo "$here/wallpapers/Night.png" >"$HOME/.config/vola/lockimage"
sh "$here/theme/render.sh" "$tmp"

# Settings changes something every few seconds: its backups share one directory, which
# then holds each file as it was before the last change (VOLA_BACKUP=settings, from theme-toggle).
backup=$HOME/.vola-backup/${VOLA_BACKUP:-$(date +%Y%m%d-%H%M%S)}
(cd "$tmp" && find . -type f) | while read -r f; do
	f=${f#./}
	if [ -f "$HOME/$f" ]; then
		cmp -s "$tmp/$f" "$HOME/$f" && continue
		mkdir -p "$backup/$(dirname "$f")"
		cp -p "$HOME/$f" "$backup/$f"
		echo "backed up ~/$f to $backup"
	fi
	mkdir -p "$HOME/$(dirname "$f")"
	cp "$tmp/$f" "$HOME/$f"
	echo "installed ~/$f"
	# The dock's icons are kept as pictures (src/vola-apps.c, --dock): they were drawn for
	# the other icon theme, or from an icon of Vola's own that is new now.
	case $f in .local/share/icons/* | .config/gtk-3.0/settings.ini) rm -rf "${XDG_CACHE_HOME:-$HOME/.cache}/vola/dock" "${XDG_CACHE_HOME:-$HOME/.cache}/vola/desktop" ;; esac
done
mkdir -p "$HOME/Desktop" # its files are the icons on the background (src/vola-bar.c)
mkdir -p "$HOME/Pictures/Wallpapers" # screenshots go to Pictures; Settings lists the pictures of Wallpapers as backgrounds
# theme-toggle runs this script again and needs to know where it is.
mkdir -p "$HOME/.config/vola"
echo "$here" >"$HOME/.config/vola/source"

for g in $user_groups; do
	id -nG | tr ' ' '\n' | grep -qx "$g" ||
		echo "reminder: you are not in group '$g'. install.sh adds it; log out and in afterwards."
done
