#!/bin/sh
# The whole install in one script, on a fresh Alpine Linux, as root:
#
#   wget https://raw.githubusercontent.com/stevenrezzonico/vola/main/setup.sh
#   sh setup.sh
#
# It enables the community repository, makes a login user if there is none (it asks for
# the name's password), fetches Vola to /opt/vola, and runs install.sh and user.sh.
# Safe to run again: it then updates /opt/vola and changes only what differs.
#
# usage: setup.sh [USER]    USER: name for a new login user, when there is none (default: vola)
set -eu

die() { echo "setup.sh: $*" >&2; exit 1; }
[ -f /etc/alpine-release ] || die "this is not Alpine Linux"
[ "$(id -u)" -eq 0 ] || die "run as root"
dir=/opt/vola
url=https://github.com/stevenrezzonico/vola

# --- community repository ---------------------------------------------------
repos=/etc/apk/repositories
if ! grep -v '^#' "$repos" | grep -q '/community$'; then
	main=$(grep -v '^#' "$repos" | grep -m 1 '/main$') || die "no main repository in $repos"
	echo "==> enable the community repository"
	backup=/var/backups/vola/$(date +%Y%m%d-%H%M%S)
	mkdir -p "$backup/etc/apk"
	cp -p "$repos" "$backup$repos"
	echo "${main%/main}/community" >>"$repos"
fi

# --- login user -------------------------------------------------------------
if ! awk -F: '$3 >= 1000 && $3 < 60000 { found = 1 } END { exit !found }' /etc/passwd; then
	echo "==> new login user: ${1:-vola}"
	# The script itself may come from a pipe: the password is typed on the terminal.
	adduser -g "" "${1:-vola}" </dev/tty
fi

# --- Vola -------------------------------------------------------------------
apk update -q
apk add -q git
if [ -d "$dir/.git" ]; then
	echo "==> update $dir"
	git -C "$dir" pull -q --ff-only
else
	echo "==> fetch $url to $dir"
	git clone -q "$url" "$dir"
fi
sh "$dir/install.sh"
. "$dir/config.sh"
echo "==> home directory of $user_name"
su "$user_name" -c "sh $dir/user.sh"

cat <<EOF

Done. Type: reboot
Then log in on the first console as $user_name: the desktop starts.
EOF
