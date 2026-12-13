#!/bin/sh
# Render the templates under home/ into DEST, replacing each @token@ with its value
# from theme/palette.sh or config.sh.
#
# usage: render.sh DEST    (DEST must be an empty or new directory)
set -eu

here=$(cd "$(dirname "$0")" && pwd)
dest=${1:?usage: render.sh DEST}
. "$here/palette.sh"
. "$here/../config.sh"
# "Keyboard layout" in Settings wins over config.sh. Two or three letters only.
_layout=$(cat "${XDG_CONFIG_HOME:-$HOME/.config}/vola/layout" 2>/dev/null) || true
case $_layout in [a-z][a-z] | [a-z][a-z][a-z]) kb_layout=$_layout ;; esac

script=
for t in $tokens kb_layout wifi_if battery; do
	eval "v=\$$t"
	script="$script
s|@$t@|$v|g"
done

cd "$here/../home"
find . -type f | while read -r f; do
	mkdir -p "$dest/$(dirname "$f")"
	sed "$script" "$f" >"$dest/$f"
done

# "Lock screen" in Settings: a picture behind the lock, when the file is there. Not a path with
# a colon: swaylock reads what stands before one as the name of a screen.
_lock=$(cat "${XDG_CONFIG_HOME:-$HOME/.config}/vola/lockimage" 2>/dev/null) || true
case $_lock in
*:*) ;;
/*) [ ! -r "$_lock" ] || printf 'image=%s\nscaling=fill\n' "$_lock" >>"$dest/.config/swaylock/config" ;;
esac

# Lower-case only: wpctl's @DEFAULT_AUDIO_SINK@ is not a token.
if grep -rn '@[a-z][a-z0-9_]*@' "$dest"; then
	echo "render.sh: unknown token above" >&2
	exit 1
fi
