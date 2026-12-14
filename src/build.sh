#!/bin/sh
# Compile one of our C programs and run its self-test.
#
# usage: build.sh vola-bar|vola-apps|vola-wm|vola-settings|vola-files|vola-dialog OUT
# Needs the packages of packages/build.list (install.sh adds them).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
name=${1:?usage: build.sh vola-bar|vola-apps|vola-wm|vola-settings|vola-files|vola-dialog OUT}
out=${2:?usage: build.sh vola-bar|vola-apps|vola-wm|vola-settings|vola-files|vola-dialog OUT}
wp=/usr/share/wayland-protocols
wlr=/usr/share/wlr-protocols/unstable
# Client code for the Wayland protocols the bar and the grid speak. xdg-shell and tablet are
# not used directly: layer-shell and cursor-shape refer to their types.
client="$wlr/wlr-layer-shell-unstable-v1.xml $wlr/wlr-foreign-toplevel-management-unstable-v1.xml
	$wp/staging/single-pixel-buffer/single-pixel-buffer-v1.xml $wp/staging/cursor-shape/cursor-shape-v1.xml
	$wp/stable/viewporter/viewporter.xml $wp/stable/xdg-shell/xdg-shell.xml $wp/stable/tablet/tablet-v2.xml"
server=
own=
flags=
case $name in
vola-bar) libs="fcft pixman-1 wayland-client libpng libjpeg dbus-1 xkbcommon" ;;
vola-apps) libs="librsvg-2.0 pangocairo wayland-client xkbcommon" ;;
vola-wm)
	# The compositor: wlroots has the protocol code, its headers want these server headers.
	libs="wlroots-0.20 wayland-server xkbcommon fcft pixman-1 libinput"
	client=
	server="$wp/stable/xdg-shell/xdg-shell.xml $wlr/wlr-layer-shell-unstable-v1.xml
		$wlr/wlr-output-power-management-unstable-v1.xml $wp/staging/cursor-shape/cursor-shape-v1.xml"
	own="$here/protocols/appmenu.xml" # not in wlroots: its code is made here too
	flags="-DWLR_USE_UNSTABLE -lm"
	;;
vola-settings)
	# The Settings window: GTK 3, which the file manager and the other applications already bring.
	libs="gtk+-3.0"
	client=
	flags="-Wno-deprecated-declarations"
	;;
vola-files)
	# The file manager: GTK 3; it publishes its menus with libdbusmenu and tells the compositor where.
	libs="gtk+-3.0 dbusmenu-glib-0.4 wayland-client"
	client="$here/protocols/appmenu.xml"
	flags="-Wno-deprecated-declarations"
	;;
vola-dialog)
	# Messages, questions and the password window: GTK 3 again.
	libs="gtk+-3.0"
	client=
	flags="-Wno-deprecated-declarations"
	;;
*) echo "build.sh: no such program: $name" >&2; exit 1 ;;
esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

for xml in $client; do
	proto=$(basename "$xml" .xml)
	wayland-scanner client-header "$xml" "$tmp/$proto.h"
	wayland-scanner private-code "$xml" "$tmp/$proto.c"
done
for xml in $server $own; do
	wayland-scanner server-header "$xml" "$tmp/$(basename "$xml" .xml)-protocol.h"
done
for xml in $own; do
	wayland-scanner private-code "$xml" "$tmp/$(basename "$xml" .xml).c"
done

# shellcheck disable=SC2046,SC2086 # pkg-config prints several words
cc -Os -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -I"$tmp" -o "$tmp/$name" \
	"$here/$name.c" $(ls "$tmp"/*.c 2>/dev/null) $(pkg-config --cflags --libs $libs) $flags -s
"$tmp/$name" --test
cp "$tmp/$name" "$out"
