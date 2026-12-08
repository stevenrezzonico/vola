# Site settings, sourced by install.sh, user.sh and theme/render.sh.
# These are the distro defaults. Change them here before the first run.
# Time zone and console keymap are not here: setup-alpine already set them.

user_name=tester          # login user; must exist
kb_layout=us              # XKB layout
lid_suspend_on_ac=no      # no = Alpine's stock acpid behaviour: lid suspends on battery only
hardware=vm               # selects packages/hw-<hardware>.list
wifi_if=wlan0             # interface the bar shows
battery=BAT0              # name under /sys/class/power_supply

# seat: seatd. video: backlight. audio: sound devices. wheel: doas.
# netdev: iwd's D-Bus policy lets groups wheel and netdev use iwctl.
# BlueZ's policy allows every local user, so it needs no group.
user_groups="seat video audio wheel netdev"
