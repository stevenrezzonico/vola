#!/bin/sh
# Runs inside the VM as the login user: start vola-wm on a headless output, open a
# terminal, the launcher and a notification, and save screenshots to /tmp/demo.png
# (with launcher) and /tmp/demo-windows.png (without).
# Shows the palette applied without needing a seat, a GPU or a keyboard.
set -eu

cat >/tmp/demo-inner.sh <<'EOF'
sleep 3
foot sh -c '
	printf "\n  Vola palette\n\n  "
	for c in 0 1 2 3 4 5 6 7; do printf "\033[4%sm    " $c; done
	printf "\033[0m\n  "
	for c in 0 1 2 3 4 5 6 7; do printf "\033[10%sm    " $c; done
	printf "\033[0m\n\n  "
	for c in 1 2 3 4 5 6 7; do printf "\033[3%smcolour%s " $c $c; done
	printf "\033[0m\n\n  \033[90mdim text\033[0m  normal text  \033[1mbold text\033[0m\n"
	sleep 30' &
sleep 1
foot --title "second window" sh -c 'echo; echo "  the window behind is inactive"; sleep 30' &
sleep 2
notify-send "Battery low" "15% remaining"
notify-send -u critical "Critical" "Urgent notifications get this border"
sleep 1
grim /tmp/demo-windows.png
vola-bar --show search
sleep 3
grim /tmp/demo.png
pkill -x vola-wm
EOF

XDG_RUNTIME_DIR=$(mktemp -d)
export XDG_RUNTIME_DIR
WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
	dbus-run-session vola-wm -s 'sh /tmp/demo-inner.sh' >/tmp/demo-wm.log 2>&1 || true
ls -l /tmp/demo.png
