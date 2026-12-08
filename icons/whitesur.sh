#!/bin/sh
# Fetch the WhiteSur icon theme (GPL-3.0, vinceliuice) and pack it: sh icons/whitesur.sh OUT.tar.gz
#
# It is not an Alpine package, so one pinned commit comes from GitHub and is checked against
# a checksum. The archive holds WhiteSur, WhiteSur-dark and WhiteSur-light as the author's
# install.sh (default colour, no options) lays them out; that script needs bash, this one
# does the same steps in POSIX sh. Two differences: the icons that carry Apple's logo are
# left out, and COPYING and AUTHORS are kept in WhiteSur/.
# install.sh unpacks the archive into /usr/share/icons.
set -eu
commit=73d8040da51a9ed74e47c7366e7e9ff437601a5c # tag 2026-09-10
sum=96661649071d8a9664b40d42abea75286175234473106156e9a4b25f54e6cb0c
[ $# -eq 1 ] || { echo "usage: whitesur.sh OUT.tar.gz" >&2; exit 2; }
out=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
die() { echo "whitesur.sh: $*" >&2; exit 1; }

wget -q -O "$work/src.tar.gz" "https://github.com/vinceliuice/WhiteSur-icon-theme/archive/$commit.tar.gz" ||
	die "download failed"
echo "$sum  $work/src.tar.gz" | sha256sum -c - >/dev/null 2>&1 || die "the download does not match its checksum"
tar -xzf "$work/src.tar.gz" -C "$work"
s=$work/WhiteSur-icon-theme-$commit
d=$work/out
a=$d/WhiteSur
k=$d/WhiteSur-dark
l=$d/WhiteSur-light
[ -f "$s/src/index.theme" ] && [ -d "$s/links" ] || die "unexpected layout"

# copy FROM TO NAME...: copy the directories FROM/NAME into TO, merging with what is there
copy() {
	from=$1 to=$2
	shift 2
	mkdir -p "$to"
	for n; do cp -a "$from/$n" "$to/"; done
}
# recolour OLD NEW DIR...: in the pictures (not the links) of these directories
recolour() {
	old=$1 new=$2
	shift 2
	for dir; do
		find "$dir" -maxdepth 1 -type f -name '*.svg' -exec sed -i "s/$old/$new/g" {} +
	done
}

# WhiteSur: everything
mkdir -p "$a"
cp "$s/src/index.theme" "$s/COPYING" "$s/AUTHORS" "$a/"
copy "$s/src" "$a" actions animations apps categories devices emotes emblems mimes places preferences
copy "$s/src/status" "$a/status" 16 22 24 32 symbolic
rm -f "$a/places/scalable/user-trash-dark.svg" "$a/places/scalable/user-trash-full-dark.svg"
copy "$s/links" "$a" actions apps categories devices emotes emblems mimes places status preferences

# WhiteSur-light: dark panel icons, the rest are links to WhiteSur
mkdir -p "$l"
sed 's/WhiteSur/WhiteSur-light/g' "$s/src/index.theme" >"$l/index.theme"
copy "$s/src/status" "$l/status" 16 22 24 32
recolour '#f2f2f2' '#363636' "$l/status/16" "$l/status/22" "$l/status/24" "$l/status/32"
copy "$s/links/status" "$l/status" 16 22 24 32
for n in actions animations apps categories devices emotes emblems mimes places preferences; do
	ln -s "../WhiteSur/$n" "$l/$n"
done
ln -s ../../WhiteSur/status/symbolic "$l/status/symbolic"

# WhiteSur-dark: the small and symbolic icons in a light colour, the rest are links
mkdir -p "$k"
sed 's/WhiteSur/WhiteSur-dark/g' "$s/src/index.theme" >"$k/index.theme"
copy "$s/src" "$k" actions
copy "$s/src/apps" "$k/apps" 16 22 32 symbolic
copy "$s/src/categories" "$k/categories" 22 symbolic
copy "$s/src/emblems" "$k/emblems" symbolic
copy "$s/src/mimes" "$k/mimes" symbolic
copy "$s/src/devices" "$k/devices" 16 22 24 32 symbolic
copy "$s/src/places" "$k/places" 16 22 24 scalable symbolic
copy "$s/src/status" "$k/status" symbolic
mv -f "$k/places/scalable/user-trash-dark.svg" "$k/places/scalable/user-trash.svg"
mv -f "$k/places/scalable/user-trash-full-dark.svg" "$k/places/scalable/user-trash-full.svg"
recolour '#363636' '#dedede' \
	"$k/actions/16" "$k/actions/22" "$k/actions/24" "$k/actions/32" "$k/actions/symbolic" \
	"$k/devices/16" "$k/devices/22" "$k/devices/24" "$k/devices/32" "$k/devices/symbolic" \
	"$k/places/16" "$k/places/22" "$k/places/24" "$k/places/symbolic" \
	"$k/apps/16" "$k/apps/22" "$k/apps/32" "$k/apps/symbolic" \
	"$k/categories/22" "$k/categories/symbolic" \
	"$k/emblems/symbolic" "$k/mimes/symbolic" "$k/status/symbolic"
copy "$s/links/actions" "$k/actions" 16 22 24 32 symbolic
copy "$s/links/devices" "$k/devices" 16 22 24 32 symbolic
copy "$s/links/places" "$k/places" 16 22 24 scalable symbolic
copy "$s/links/apps" "$k/apps" 16 22 32 symbolic
copy "$s/links/categories" "$k/categories" 22 symbolic
copy "$s/links/emblems" "$k/emblems" symbolic
copy "$s/links/mimes" "$k/mimes" symbolic
copy "$s/links/status" "$k/status" symbolic
for n in animations emotes preferences; do
	ln -s "../WhiteSur/$n" "$k/$n"
done
for n in categories/32 emblems/16 emblems/22 emblems/24 mimes/16 mimes/22 mimes/scalable \
	apps/scalable devices/scalable status/16 status/22 status/24 status/32; do
	ln -s "../../WhiteSur/$n" "$k/$n"
done

for t in "$a" "$k" "$l"; do
	for n in actions animations apps categories devices emotes emblems mimes places preferences status; do
		ln -sf "$n" "$t/$n@2x"
	done
done

# Apple's logo: the "start here" and distributor pictures and the Apple folder. Then the
# links that pointed at them.
find "$d" \( -name 'start-here*' -o -name 'distributor-logo*' -o -name 'folder-apple*' \) -exec rm -f {} +
find "$d" -type l | while read -r f; do
	[ -e "$f" ] || rm -f "$f"
done

echo "$commit" >"$a/.vola"
tar -czf "$out" -C "$d" WhiteSur WhiteSur-dark WhiteSur-light
