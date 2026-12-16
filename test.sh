#!/bin/sh
# Self-checks that need no Alpine system: sh test.sh
set -eu
cd "$(dirname "$0")"
fail() { echo "FAIL: $*" >&2; exit 1; }
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT

awk -f wifi-to-iwd.awk /dev/null || fail "syntax: wifi-to-iwd.awk"
for f in setup.sh install.sh uninstall.sh user.sh config.sh theme/*.sh icons/*.sh bin/* vm/*.sh home/.profile system/etc/zzz.d/suspend/* system/etc/local.d/*; do
	sh -n "$f" || fail "syntax: $f"
done

. theme/palette.sh
[ "$(mix 000000 FFFFFF 50)" = 7F7F7F ] || fail "mix midpoint"
[ "$(mix 0A84FF FF453A 0)" = 0A84FF ] || fail "mix 0%"
[ "$(mix 0A84FF FF453A 100)" = FF453A ] || fail "mix 100%"

sh theme/render.sh "$t/out"
! grep -rq '@[a-z][a-z0-9_]*@' "$t/out" || fail "render left a token"
grep -q "^bg $bg\$" "$t/out/.config/vola/bar.conf" || fail "render did not apply bg"
grep -q "^close $critical\$" "$t/out/.config/vola/wm.conf" || fail "title bar: close button colour"
grep -q "^bind W-l swaylock -f " "$t/out/.config/vola/wm.conf" || fail "the lock key"
grep -q "^bind W-Tab @next$" "$t/out/.config/vola/wm.conf" || fail "the Mac keys"
grep -q "^bind A-Tab @next$" "$t/out/.config/vola/wm.conf" || fail "the old keys stay beside the Mac keys"
grep -q "^Inherits=WhiteSur-light," "$t/out/.local/share/icons/Vola/index.theme" || fail "icon theme: light is the default"
mkdir -p "$t/dark/.config/vola" && echo dark >"$t/dark/.config/vola/mode"
HOME=$t/dark XDG_CONFIG_HOME='' sh theme/render.sh "$t/darkout"
grep -q "^bg 1C1C1E$" "$t/darkout/.config/vola/bar.conf" || fail "dark mode did not apply"

# Light mode: the mode file switches the palette.
mkdir -p "$t/home/.config/vola"
echo light >"$t/home/.config/vola/mode"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/light"
grep -q "^bg E5E5EA\$" "$t/light/.config/vola/bar.conf" || fail "light mode did not apply"
grep -q "prefer-dark-theme=0" "$t/light/.config/gtk-3.0/settings.ini" || fail "light mode: GTK"
grep -q "^dock_size 48$" "$t/light/.config/vola/bar.conf" || fail "the dock's icons should default to 48"
grep -q "^dock_hide 0$" "$t/light/.config/vola/bar.conf" || fail "the dock should stay in sight by default"
grep -q "^date %a %e %b$" "$t/light/.config/vola/bar.conf" || fail "the date should default to weekday, day, month"
echo 9 >"$t/home/.config/vola/pointer" # not a speed the menu offers
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/bad"
grep -q "^pointer_speed 0\$" "$t/bad/.config/vola/wm.conf" || fail "pointer speed: unknown value should give 0"
echo -0.5 >"$t/home/.config/vola/pointer"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/slow"
grep -q "^pointer_speed -0.5\$" "$t/slow/.config/vola/wm.conf" || fail "pointer speed: -0.5"

# The other settings: each file changes its line (light mode is still on here).
c=$t/home/.config/vola
echo orange >"$c/accent"
echo large >"$c/size"
echo 12 >"$c/clock"
echo iso >"$c/date"
echo no >"$c/tap"
echo no >"$c/shadows"
echo no >"$c/batterypercent"
echo on >"$c/dnd"
echo on >"$c/dockhide"
echo de >"$c/layout"
echo nimbus >"$c/font"
echo 10 >"$c/notifytime"
echo yes >"$c/lefthanded"
echo no >"$c/typing"
echo ctrl >"$c/capslock"
echo 250 >"$c/repeatdelay"
echo 40 >"$c/repeatrate"
echo lock >"$c/cornertl"
echo apps >"$c/cornerbr"
: >"$t/home/lock pic.png"
echo "$t/home/lock pic.png" >"$c/lockimage"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/set"
s=$t/set/.config
grep -qx "image=$t/home/lock pic.png" "$s/swaylock/config" || fail "lock screen: the picture"
grep -qx "scaling=fill" "$s/swaylock/config" || fail "lock screen: the picture fills the screen"
grep -q "^accent FF9500\$" "$s/vola/bar.conf" || fail "accent: orange, light"
grep -q "^on_accent 1C1C1E\$" "$s/vola/bar.conf" || fail "accent: dark text on orange"
grep -q "^font_size 13\$" "$s/vola/bar.conf" || fail "text size: large"
echo 3a7bd5 >"$c/accent"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/own"
grep -q "^accent 3A7BD5\$" "$t/own/.config/vola/bar.conf" || fail "accent: the owner's own colour"
grep -q "^on_accent FFFFFF\$" "$t/own/.config/vola/bar.conf" || fail "accent: white text on a dark colour"
echo black >"$c/accenttext"
echo 'ff;rm' >"$c/accent"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/own"
grep -q "^accent 007AFF\$" "$t/own/.config/vola/bar.conf" || fail "accent: a value that is no colour is blue"
grep -q "^on_accent 1C1C1E\$" "$t/own/.config/vola/bar.conf" || fail "accent: black text when asked"
rm "$c/accenttext"
echo orange >"$c/accent"
grep -q "^font Nimbus Sans\$" "$s/vola/bar.conf" || fail "font: Nimbus Sans"
grep -q "^time %I:%M %p\$" "$s/vola/bar.conf" || fail "clock: 12 hours"
grep -q "^date %Y-%m-%d\$" "$s/vola/bar.conf" || fail "date: iso"
(d=$(mktemp -d) && mkdir -p "$d/vola" && echo dmyn >"$d/vola/date" && echo dot >"$d/vola/datesep" && XDG_CONFIG_HOME=$d . theme/palette.sh && [ "$clock_date" = "%d.%m.%Y" ] &&
	echo none >"$d/vola/date" && . theme/palette.sh && [ -z "$clock_date" ] && rm -r "$d") || fail "date: separator, and none"
grep -q "^dock_hide 1\$" "$s/vola/bar.conf" || fail "dock: hides"
(d=$(mktemp -d) && mkdir -p "$d/vola" && echo smart >"$d/vola/dockhide" && XDG_CONFIG_HOME=$d . theme/palette.sh && rm -r "$d" && [ "$dock_hide" = 2 ]) || fail "dock: hides while a window is maximized"
grep -q "^battery_percent 0\$" "$s/vola/bar.conf" || fail "battery percentage: off"
grep -q "^battery_percent 1\$" "$t/out/.config/vola/bar.conf" || fail "battery percentage: on without a setting"
mkdir -p "$t/power/AC" "$t/power/hidpp_battery_0" "$t/power/axp288_fuel_gauge"
echo Mains >"$t/power/AC/type"
echo Battery >"$t/power/hidpp_battery_0/type"
echo Device >"$t/power/hidpp_battery_0/scope"
echo Battery >"$t/power/axp288_fuel_gauge/type"
[ "$(VOLA_POWER=$t/power sh -c '. ./config.sh; echo "$battery"')" = axp288_fuel_gauge ] || fail "battery: found by its type, not its name, and not a mouse's"
grep -q "^tap no\$" "$s/vola/wm.conf" || fail "touchpad: tap off"
grep -q "^shadows no\$" "$s/vola/wm.conf" || fail "window shadows: off"
grep -q "^shadows yes\$" "$t/out/.config/vola/wm.conf" || fail "window shadows: on without a setting"
grep -q "^natural yes\$" "$s/vola/wm.conf" || fail "touchpad: natural scrolling stays on"
grep -q "^invisible=1\$" "$s/mako/config" || fail "do not disturb"
grep -q "^default-timeout=10000\$" "$s/mako/config" || fail "notifications stay for 10 seconds"
grep -q "^default-timeout=5000\$" "$t/out/.config/mako/config" || fail "notifications: 5 seconds without a setting"
grep -q "^left_handed yes\$" "$s/vola/wm.conf" && grep -q "^typing no\$" "$s/vola/wm.conf" || fail "left-handed mouse, touchpad while typing"
grep -q "^left_handed no\$" "$t/out/.config/vola/wm.conf" && grep -q "^typing yes\$" "$t/out/.config/vola/wm.conf" || fail "mouse: the defaults"
grep -q "^kb_options ctrl:nocaps\$" "$s/vola/wm.conf" || fail "Caps Lock as Ctrl"
grep -q "^repeat_delay 250\$" "$s/vola/wm.conf" && grep -q "^repeat_rate 40\$" "$s/vola/wm.conf" || fail "key repeat"
grep -qxF 'corner_tl swaylock -f && wlopm --off \* && sleep 1 && wlopm --on \*' "$s/vola/wm.conf" || fail "hot corner: lock, as the lock key has it"
grep -q "^corner_br vola-apps\$" "$s/vola/wm.conf" && grep -q "^corner_tr none\$" "$s/vola/wm.conf" || fail "hot corners: the grid, and none"
grep -q "^XKB_DEFAULT_LAYOUT=de\$" "$s/vola/environment" || fail "keyboard layout: de"
echo 'us;reboot' >"$c/layout" # not a layout name
echo "$t/home/gone.png" >"$c/lockimage" # a picture that was deleted
echo 'reboot' >"$c/cornertl" # values Settings does not offer
echo 7 >"$c/repeatrate"
echo 'grp:x,y' >"$c/capslock"
HOME=$t/home XDG_CONFIG_HOME='' sh theme/render.sh "$t/set2"
! grep -q "^image=" "$t/set2/.config/swaylock/config" || fail "lock screen: a missing picture should give the plain colour"
grep -q "^XKB_DEFAULT_LAYOUT=$(. ./config.sh; echo "$kb_layout")\$" "$t/set2/.config/vola/environment" || fail "keyboard layout: a bad value should give config.sh's"
grep -q "^corner_tl none\$" "$t/set2/.config/vola/wm.conf" && grep -q "^repeat_rate 25\$" "$t/set2/.config/vola/wm.conf" &&
	grep -q "^kb_options none\$" "$t/set2/.config/vola/wm.conf" || fail "corner, key repeat, Caps Lock: a bad value should give the default"

# idle-lock with swayidle stubbed: "Sleep" adds a third timeout, and only a time Settings offers.
mkdir "$t/idle" "$t/idlestub"
printf '#!/bin/sh\necho "$*"\n' >"$t/idlestub/swayidle"
chmod +x "$t/idlestub/swayidle"
idle() { PATH="$t/idlestub:$PATH" XDG_CONFIG_HOME=$t/idle sh bin/idle-lock; }
mkdir "$t/idle/vola"
[ "$(idle)" = '-w timeout 300 swaylock -f timeout 330 wlopm --off "*" resume wlopm --on "*"' ] || fail "idle: lock, then screen off"
echo 1800 >"$t/idle/vola/sleep"
[ "$(idle)" = '-w timeout 300 swaylock -f timeout 1800 pidof zzz >/dev/null || doas zzz timeout 330 wlopm --off "*" resume wlopm --on "*"' ] || fail "idle: sleep after 30 minutes"
echo never >"$t/idle/vola/screenoff"
[ "$(idle)" = '-w timeout 300 swaylock -f timeout 1800 pidof zzz >/dev/null || doas zzz' ] || fail "idle: sleep, screen stays on"
echo '5; reboot' >"$t/idle/vola/sleep"
[ "$(idle)" = '-w timeout 300 swaylock -f' ] || fail "idle: a bad sleep time should give none"

# battery-watch against a fake battery, with notify-send and doas stubbed.
mkdir "$t/bat" "$t/stub"
for c in notify-send doas; do
	printf '#!/bin/sh\necho "%s $*" >>"%s/calls"\n' "$c" "$t" >"$t/stub/$c"
	chmod +x "$t/stub/$c"
done
watch() { # watch CAPACITY STATUS: run one check, print what it called
	echo "$1" >"$t/bat/capacity"
	echo "$2" >"$t/bat/status"
	: >"$t/calls"
	# Output to /dev/null: the watcher's "sleep 120" outlives the kill and would
	# otherwise hold the caller's pipe open.
	PATH="$t/stub:$PATH" sh bin/battery-watch "$t/bat" >/dev/null 2>&1 &
	pid=$!
	sleep 1
	kill "$pid"
	cat "$t/calls"
}
[ -z "$(watch 50 Discharging)" ] || fail "battery 50% should be silent"
watch 15 Discharging | grep -q '^notify-send .*15%' || fail "battery 15% should warn"
[ -z "$(watch 10 Charging)" ] || fail "charging should be silent"
[ "$(watch 5 Discharging)" = "doas zzz" ] || fail "battery 5% should suspend"

# app-menu: hidden entries are left out, terminal programs get a terminal,
# and a file in the first directory replaces the same name in the second.
mkdir "$t/apps1" "$t/apps2"
printf '[Desktop Entry]\nType=Application\nName=Web & Mail\nExec=web %%U\n' >"$t/apps2/web.desktop"
printf '[Desktop Entry]\nType=Application\nName=Top\nExec=htop\nTerminal=true\n' >"$t/apps2/top.desktop"
printf '[Desktop Entry]\nType=Application\nName=Junk\nExec=junk\n' >"$t/apps2/junk.desktop"
printf '[Desktop Entry]\nHidden=true\n' >"$t/apps1/junk.desktop"
# Name, command, icon name, group; "--list" is an old name for the same.
printf 'Icon=globe\nCategories=GTK;Network;Email;\n' >>"$t/apps2/web.desktop"
[ "$(sh bin/app-menu "$t/apps1" "$t/apps2")" = "$(sh bin/app-menu --list "$t/apps1" "$t/apps2")" ] || fail "app-menu without --list"
[ "$(sh bin/app-menu --list "$t/apps1" "$t/apps2")" = "$(printf 'Top\tfoot htop\t\t\nWeb & Mail\tweb\tglobe\tInternet')" ] || fail "app-menu --list"
grep -q "^launcher vola-apps\$" "$t/out/.config/vola/bar.conf" || fail "the launcher button should open the grid"

# appimage-sync: an entry per AppImage, made executable; gone when the file is gone;
# a name with a character the entry could not hold is skipped.
mkdir -p "$t/ai/Applications"
echo '#!/bin/sh' >"$t/ai/Applications/My App-1.2-x86_64.AppImage" # a script: Windows file systems call only those executable
: >"$t/ai/Applications/bad\$name.AppImage"
HOME=$t/ai XDG_DATA_HOME='' sh bin/appimage-sync
e="$t/ai/.local/share/applications/appimage-My_App-1.2-x86_64.AppImage.desktop"
grep -qx 'Name=My App-1.2' "$e" || fail "appimage-sync: name"
grep -qx "Exec=\"$t/ai/Applications/My App-1.2-x86_64.AppImage\"" "$e" || fail "appimage-sync: exec"
[ -x "$t/ai/Applications/My App-1.2-x86_64.AppImage" ] || fail "appimage-sync: not made executable"
[ "$(find "$t/ai/.local/share/applications" -type f | wc -l)" -eq 1 ] || fail "appimage-sync: unsafe name not skipped"
sh bin/app-menu "$t/ai/.local/share/applications" | grep -qF "$(printf 'My App-1.2\t"%s"' "$t/ai/Applications/My App-1.2-x86_64.AppImage")" || fail "app-menu: AppImage entry"
rm "$t/ai/Applications/My App-1.2-x86_64.AppImage"
HOME=$t/ai XDG_DATA_HOME='' sh bin/appimage-sync
[ ! -f "$e" ] || fail "appimage-sync: stale entry kept"

# sound-menu: the outputs and inputs of "wpctl status" become rows; warnings are ignored.
mkdir -p "$t/stub"
cat >"$t/stub/wpctl" <<'EOF'
#!/bin/sh
[ "$1" = status ] || exit 0
echo "W mod.rt: RTKit error" >&2
cat <<'EOS'
PipeWire 'pipewire-0' [1.6.8]
 └─ Clients:
        33. WirePlumber
Audio
 ├─ Devices:
 │      50. Built-in Audio                      [alsa]
 ├─ Sinks:
 │  *   54. Built-in Audio Analog Stereo        [vol: 0.40]
 │      61. HDMI 1                              [vol: 1.00]
 ├─ Sources:
 │  *   55. Built-in Audio Analog Stereo        [vol: 1.00]
 └─ Streams:
Video
 ├─ Sources:
 │      70. Camera
EOS
EOF
chmod +x "$t/stub/wpctl"
[ "$(PATH="$t/stub:$PATH" sh bin/sound-menu)" = "Output		d
Built-in Audio Analog Stereo	54	c
HDMI 1	61
Input		d
Built-in Audio Analog Stereo	55	c
-
Mute Microphone	mic" ] || fail "sound-menu rows"

# vola-update: the newest release is the one with the highest number, not the last in the
# alphabet; a setting turns the look at login off before it waits or asks anyone.
if command -v git >/dev/null; then
	git init -q "$t/rel"
	git -C "$t/rel" -c user.name=t -c user.email=t@example.org commit -q --allow-empty -m one
	for v in v0.9 v0.10 v0.2 other; do git -C "$t/rel" tag "$v"; done
	[ "$(VOLA_URL=$t/rel sh bin/vola-update latest)" = 0.10 ] || fail "vola-update: the newest release"
	[ -z "$(VOLA_URL=$t/none sh bin/vola-update latest)" ] || fail "vola-update: no repository, no release"
fi
mkdir -p "$t/upd/vola"
echo no >"$t/upd/vola/updatecheck"
XDG_CONFIG_HOME=$t/upd VOLA_URL=$t/none timeout 5 sh bin/vola-update login || fail "vola-update: the look at login is off"

# session-end: nothing runs after Cancel; the main button runs the command.
mkdir "$t/end"
printf '#!/bin/sh\necho "$@" >>"%s/end/ran"\n' "$t" >"$t/end/doas"
printf '#!/bin/sh\nexit "$ANSWER"\n' >"$t/end/vola-dialog"
chmod +x "$t/end/doas" "$t/end/vola-dialog"
ANSWER=1 PATH="$t/end:$PATH" sh bin/session-end shutdown
[ ! -e "$t/end/ran" ] || fail "session-end ran after Cancel"
ANSWER=0 PATH="$t/end:$PATH" sh bin/session-end restart
[ "$(cat "$t/end/ran")" = reboot ] || fail "session-end restart should run doas reboot"

# .profile: a private runtime directory, the same one at the next login.
(unset XDG_RUNTIME_DIR; . home/.profile; r=${XDG_RUNTIME_DIR:-}; [ -O "$r" ] && [ "$(stat -c %a "$r")" = 700 ] &&
	unset XDG_RUNTIME_DIR && . home/.profile && [ "$XDG_RUNTIME_DIR" = "$r" ]) </dev/null >/dev/null || fail ".profile: runtime directory"

# autologin on a copy of an inittab: on (twice), off; the other lines and one backup stay.
d=$t/autologin; mkdir "$d"
printf 'tty1::respawn:/sbin/getty 38400 tty1\ntty2::respawn:/sbin/getty 38400 tty2\n' >"$d/inittab"
cp "$d/inittab" "$d/first"
al() { AUTOLOGIN_TAB=$d/inittab AUTOLOGIN_BACKUP=$d/backup sh bin/autologin "$@"; }
[ "$(al status)" = off ] || fail "autologin: off at first"
al on >/dev/null && al on >/dev/null || fail "autologin on"
[ "$(al status)" = on ] || fail "autologin: on after on"
grep -qx 'tty2::respawn:/sbin/getty 38400 tty2' "$d/inittab" || fail "autologin changed tty2"
[ "$(find "$d/backup" -name inittab | wc -l)" -eq 1 ] || fail "autologin: one backup"
al off >/dev/null && cmp -s "$d/inittab" "$d/first" || fail "autologin off gives the first file back"

# usb-mount: a name that is not a kernel name is refused before anything is looked at.
for n in '' ../x SDB1 'sdb1 x' sdb/1; do
	for a in add remove; do
		[ "$(sh bin/usb-mount "$a" "$n" 2>/dev/null; echo $?)" = 2 ] || fail "usb-mount $a '$n' should end with 2"
	done
done

# The Wi-Fi networks of wpa_supplicant as iwd files: passphrase, key, and what is skipped.
mkdir "$t/iwd"
echo kept >"$t/iwd/Old.psk"
cat >"$t/wpa.conf" <<'EOF'
network={
	ssid="Home Net"
	psk=" a\b"c"
}
network={
	ssid="Key_1"
	psk=0123abcd
}
network={
	ssid="Open"
	key_mgmt=NONE
}
network={
	ssid="Odd/Name"
	psk="x"
}
network={
	ssid="Old"
	psk="new"
}
EOF
cat >"$t/want.psk" <<'EOF'
[Security]
Passphrase=\sa\\b"c
EOF
out=$(awk -v dir="$t/iwd" -v dry= -f wifi-to-iwd.awk "$t/wpa.conf")
cmp -s "$t/iwd/Home Net.psk" "$t/want.psk" || fail "Wi-Fi: passphrase"
[ "$(cat "$t/iwd/Key_1.psk")" = "$(printf '[Security]\nPreSharedKey=0123abcd')" ] || fail "Wi-Fi: key"
[ "$(cat "$t/iwd/Old.psk")" = kept ] || fail "Wi-Fi: a file of iwd was replaced"
[ "$(find "$t/iwd" -type f | wc -l)" -eq 3 ] || fail "Wi-Fi: an open or oddly named network was written"
! echo "$out" | grep -q 'b"c\|0123abcd' || fail "Wi-Fi: a passphrase was printed"
awk -v dir="$t/iwd2" -v dry=1 -f wifi-to-iwd.awk "$t/wpa.conf" | grep -qx 'would do: Wi-Fi network "Home Net" goes to iwd' || fail "Wi-Fi: dry run"
[ ! -e "$t/iwd2" ] || fail "Wi-Fi: the dry run wrote"

# uninstall.sh --dry-run on a made-up system: a created file goes, a replaced one comes back
# from the oldest backup, an edited one without a backup stays, and nothing is changed.
r=$t/un b=$t/un/var/backups/vola
mkdir -p "$r/usr/local/bin" "$r/etc/conf.d" "$b/20250101-000000-uninstall/etc" "$b/20260101-000000/etc" "$b/20260201-000000/etc"
: >"$r/usr/local/bin/vola-wm"
echo /usr/local/bin/vola-wm >"$b/created"
echo now >"$r/etc/inittab"
echo wrong >"$b/20250101-000000-uninstall/etc/inittab"
echo first >"$b/20260101-000000/etc/inittab"
echo second >"$b/20260201-000000/etc/inittab"
: >"$r/etc/conf.d/seatd"
out=$(VOLA_ROOT=$r sh uninstall.sh --dry-run)
echo "$out" | grep -qx "remove /usr/local/bin/vola-wm" || fail "uninstall: a created file should go"
echo "$out" | grep -qx "restore /etc/inittab from $b/20260101-000000/" || fail "uninstall: the oldest backup"
! echo "$out" | grep -q "^remove /etc/conf.d/seatd" || fail "uninstall: an edited file without a backup should stay"
[ -f "$r/usr/local/bin/vola-wm" ] && [ "$(cat "$r/etc/inittab")" = now ] && [ -f "$b/created" ] || fail "uninstall: the dry run changed something"

echo "all checks passed"
