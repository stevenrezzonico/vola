# The palette and fonts: the single source of truth for every themed config.
# Sourced by theme/render.sh. Colours are RRGGBB without '#'; templates add what each tool needs.

bg=1C1C1E        # desktop background, terminal background
surface=2C2C2E   # bar, launcher, notifications, title bars
border=3A3A3C    # borders, inactive elements, separators
text=F5F5F7      # primary text
muted=98989D     # secondary text, inactive titles
accent=0A84FF    # selection, focus, active indicators: the only accent
ok=32D74B        # status only
warn=FFD60A
critical=FF453A

on_accent=FFFFFF  # text on the accent colour (selected rows)
gtk_dark=1        # GTK applications: 1 dark, 0 light
icon_theme=WhiteSur-dark  # WhiteSur with small icons drawn for a dark, or light, background
term_bg=$bg       # terminal background: the desktop colour when dark, white when light

# Settings (src/vola-settings.c, bin/theme-toggle) write these files and run user.sh again.
_conf=${XDG_CONFIG_HOME:-$HOME/.config}/vola
dock_size=48  # the dock's icons, in pixels
case $(cat "$_conf/docksize" 2>/dev/null) in 40) dock_size=40 ;; 64) dock_size=64 ;; esac
dock_hide=0   # 1: the dock shows only while the pointer is at the bottom edge; 2: it hides only while a window is maximized
[ ! -f "$_conf/dockhide" ] || dock_hide=1
[ "$(cat "$_conf/dockhide" 2>/dev/null)" != smart ] || dock_hide=2
pointer_speed=0   # -1 slowest to 1 fastest
case $(cat "$_conf/pointer" 2>/dev/null) in -1) pointer_speed=-1 ;; -0.5) pointer_speed=-0.5 ;; 0.5) pointer_speed=0.5 ;; 1) pointer_speed=1 ;; esac
if [ "$(cat "$_conf/mode" 2>/dev/null)" != dark ]; then
	bg=E5E5EA
	surface=F5F5F7
	border=D1D1D6
	text=1C1C1E
	muted=6E6E73
	accent=007AFF
	ok=34C759
	warn=FF9F0A
	critical=FF3B30
	gtk_dark=0
	term_bg=FFFFFF
	icon_theme=WhiteSur-light
fi
# "Accent colour": a dark and a light value per name; blue is set above. Orange and green
# are too bright for white text, so selected rows get dark text on them.
_dark=$gtk_dark
_accent() { if [ "$_dark" = 1 ]; then accent=$1; else accent=$2; fi; on_accent=${3:-FFFFFF}; }
case $(cat "$_conf/accent" 2>/dev/null) in
purple) _accent BF5AF2 AF52DE ;;
pink) _accent FF375F FF2D55 ;;
orange) _accent FF9F0A FF9500 1C1C1E ;;
green) _accent 30D158 34C759 1C1C1E ;;
graphite) _accent 8E8E93 6E6E73 ;;
*[!0-9A-Fa-f]* | '') ;;
??????)
	# A colour of the owner's own, as six hex digits: the same in both modes. Dark text on a bright one.
	accent=$(cat "$_conf/accent" | tr a-f A-F)
	_g=${accent#??}
	if [ $(((0x${accent%????} * 299 + 0x${_g%??} * 587 + 0x${accent#????} * 114) / 1000)) -gt 150 ]; then
		on_accent=1C1C1E
	else
		on_accent=FFFFFF
	fi
	;;
esac
# "Text on accent colour": white or black, whatever the colour.
case $(cat "$_conf/accenttext" 2>/dev/null) in
white) on_accent=FFFFFF ;;
black) on_accent=1C1C1E ;;
esac

font_ui=Inter
# "Font": Nimbus Sans is a free Helvetica look-alike (font-urw-base35).
[ "$(cat "$_conf/font" 2>/dev/null)" != nimbus ] || font_ui="Nimbus Sans"
font_ui_size=11
font_mono="DejaVu Sans Mono"
font_mono_size=11
# "Text size": bar, menus, GTK applications and the terminal together.
case $(cat "$_conf/size" 2>/dev/null) in
small) font_ui_size=10 font_mono_size=10 ;;
large) font_ui_size=13 font_mono_size=13 ;;
esac

# "Clock" and "Date": strftime formats for the bar.
clock_time=%H:%M
[ "$(cat "$_conf/clock" 2>/dev/null)" != 12 ] || clock_time="%I:%M %p"
# "Date separator" is for the dates made of numbers; without one each keeps its usual sign.
case $(cat "$_conf/datesep" 2>/dev/null) in
slash) _sep=/ ;;
dot) _sep=. ;;
dash) _sep=- ;;
space) _sep=" " ;;
*) _sep= ;;
esac
case $(cat "$_conf/date" 2>/dev/null) in
none) clock_date= ;;
mdy) clock_date="%a %b %e" ;;
dmyn) clock_date="%d${_sep:-/}%m${_sep:-/}%Y" ;;
mdyn) clock_date="%m${_sep:-/}%d${_sep:-/}%Y" ;;
iso) clock_date="%Y${_sep:--}%m${_sep:--}%d" ;;
*) clock_date="%a %e %b" ;;
esac

# Touchpad: both on unless the setting's file says "no".
touchpad_tap=yes
[ "$(cat "$_conf/tap" 2>/dev/null)" != no ] || touchpad_tap=no
touchpad_natural=yes
[ "$(cat "$_conf/natural" 2>/dev/null)" != no ] || touchpad_natural=no

# "Do not disturb": mako keeps notifications out of sight, except critical ones.
mako_hide=0
[ ! -f "$_conf/dnd" ] || mako_hide=1
# "Notifications stay for": milliseconds, 0 until closed.
mako_timeout=5000
case $(cat "$_conf/notifytime" 2>/dev/null) in 3) mako_timeout=3000 ;; 10) mako_timeout=10000 ;; 0) mako_timeout=0 ;; esac

# Mouse and keyboard: the left-handed mouse, the touchpad that rests while keys are typed,
# what Caps Lock does (options of xkb) and when and how fast a held key repeats.
left_handed=no
[ ! -f "$_conf/lefthanded" ] || left_handed=yes
touchpad_typing=yes
[ "$(cat "$_conf/typing" 2>/dev/null)" != no ] || touchpad_typing=no
kb_options=none
case $(cat "$_conf/capslock" 2>/dev/null) in ctrl) kb_options=ctrl:nocaps ;; escape) kb_options=caps:escape ;; esac
repeat_delay=600
case $(cat "$_conf/repeatdelay" 2>/dev/null) in 250) repeat_delay=250 ;; 400) repeat_delay=400 ;; 900) repeat_delay=900 ;; esac
repeat_rate=25
case $(cat "$_conf/repeatrate" 2>/dev/null) in 15) repeat_rate=15 ;; 40) repeat_rate=40 ;; 60) repeat_rate=60 ;; esac

# Hot corners: the command of each corner of the screen, "none" without one. The values go
# through sed (theme/render.sh): its "&" and backslash are written with a backslash.
_corner() {
	case $(cat "$_conf/$1" 2>/dev/null) in
	apps) echo vola-apps ;;
	search) echo "vola-bar --show search" ;;
	lock) printf '%s\n' 'swaylock -f \&\& wlopm --off \\* \&\& sleep 1 \&\& wlopm --on \\*' ;;
	*) echo none ;;
	esac
}
corner_tl=$(_corner cornertl) corner_tr=$(_corner cornertr) corner_bl=$(_corner cornerbl) corner_br=$(_corner cornerbr)
font_icons="Symbols Nerd Font"   # bar icons only

radius=8   # corner radius: title bars, launcher, notifications
pad=8      # padding step

# mix A B PERCENT: colour PERCENT of the way from A to B.
mix() {
	_g1=${1#??} _g2=${2#??}
	printf '%02X%02X%02X' \
		$(((0x${1%????} * (100 - $3) + 0x${2%????} * $3) / 100)) \
		$(((0x${_g1%??} * (100 - $3) + 0x${_g2%??} * $3) / 100)) \
		$(((0x${1#????} * (100 - $3) + 0x${2#????} * $3) / 100))
}

# Terminal colours the palette has no token for, derived so nothing is picked by hand.
dim=$(mix $border $muted 50)
magenta=$(mix $accent $critical 50)
cyan=$(mix $accent $ok 50)
br_red=$(mix $critical $text 30)
br_green=$(mix $ok $text 30)
br_yellow=$(mix $warn $text 30)
br_blue=$(mix $accent $text 30)
br_magenta=$(mix $magenta $text 30)
br_cyan=$(mix $cyan $text 30)

# The charge as a number beside the battery in the bar: shown unless the setting's file says "no".
battery_percent=1
[ "$(cat "$_conf/batterypercent" 2>/dev/null)" != no ] || battery_percent=0
# Window shadows: on unless the setting's file says "no".
shadows=yes
[ "$(cat "$_conf/shadows" 2>/dev/null)" != no ] || shadows=no
# Every name a template may use as @name@.
tokens="bg surface border text muted accent ok warn critical on_accent gtk_dark term_bg dock_size dock_hide pointer_speed
	font_ui font_ui_size font_mono font_mono_size font_icons icon_theme radius pad
	clock_time clock_date touchpad_tap touchpad_natural shadows battery_percent mako_hide mako_timeout
	left_handed touchpad_typing kb_options repeat_delay repeat_rate corner_tl corner_tr corner_bl corner_br
	dim magenta cyan br_red br_green br_yellow br_blue br_magenta br_cyan"
