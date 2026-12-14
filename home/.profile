# Vola session start. No display manager, no elogind.

# mkrundir creates a private runtime directory and prints its path.
[ -n "${XDG_RUNTIME_DIR:-}" ] || { XDG_RUNTIME_DIR=$(mkrundir) && export XDG_RUNTIME_DIR; }

# "Time zone" in Settings: a zone's name such as Europe/Zurich. Without the file the
# system's zone holds (setup-timezone).
_tz=$(cat "$HOME/.config/vola/timezone" 2>/dev/null) || true
case $_tz in '' | /* | *..* | *[!A-Za-z0-9_+/-]*) ;; *) export TZ="$_tz" ;; esac

# tty1 only: other ttys stay plain shells, which is also the way out of a broken session.
# Without the compositor (uninstall.sh was run) tty1 is a plain shell too.
if [ "$(tty)" = /dev/tty1 ] && [ -z "${WAYLAND_DISPLAY:-}" ] && command -v vola-wm >/dev/null; then
	# The keyboard layout and what GTK must not start. vola-wm runs autostart when it is
	# up and shutdown when it ends.
	set -a
	. "$HOME/.config/vola/environment"
	set +a
	exec dbus-run-session vola-wm -s "sh $HOME/.config/vola/autostart" -e "sh $HOME/.config/vola/shutdown"
fi
# Any other console, for a person at it (not "su -l NAME -c COMMAND"). This was /etc/motd,
# which root saw too.
if [ -t 0 ] && [ -t 1 ]; then
	echo "Vola. The desktop starts when you log in on the first console."
	echo "Super+Space opens the launcher; a right click on the desktop opens the menu."
fi
