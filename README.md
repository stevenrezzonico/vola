# Vola

A very light Wayland desktop to install on top of Alpine Linux (x86_64): a small compositor, a macOS-style menu bar
and dock, a search field and an application grid of its own, with foot, mako, pipewire and iwd.
No display manager, no elogind, no polkit, no NetworkManager.

It is a set of package lists, configuration and four scripts, `setup.sh` (the whole install in one command), `install.sh`, `user.sh` and `uninstall.sh`; there is no
installer ISO. Alpine is the only system it runs on for now. It is developed and tested in a QEMU
virtual machine and has run on one real laptop (a Medion E2227T, 13 December 2026; see [Measured](#measured)). Vola was called Cervino until 8 December 2026.
Differences from the design document are in [docs/DECISIONS.md](docs/DECISIONS.md).

![Desktop with the menu bar, the dock, a file manager and a terminal](docs/screenshots/60-macos-light.png)

| | |
|---|---|
| ![Application grid with its search field](docs/screenshots/38-apps.png) Application grid | ![The Settings window: the Displays page](docs/screenshots/50-settings.png) Settings |
| ![Dark mode, with the menu of a dock icon](docs/screenshots/61-macos-dark.png) Dark mode, and a dock icon's menu | ![Launcher](docs/screenshots/31-start-menu.png) Launcher |
| ![The file manager, with its File menu open in the menu bar](docs/screenshots/64-files-menu.png) Files: its menus are in the menu bar | ![Firefox's File menu in the menu bar](docs/screenshots/62-menu-firefox.png) Firefox's menus in the menu bar |
| ![Green accent colour](docs/screenshots/34-accent-green.png) Accent colour, one of six | ![Background picker over a picture background](docs/screenshots/35-background.png) Background picture |

More in [docs/screenshots](docs/screenshots).

## Install

On a fresh Alpine Linux 3.24 or 3.25 (x86_64, installed to disk with `setup-alpine`, disk mode `sys`), log in as root
(or type `su -` as another user) and run these two commands. The machine needs a network connection.

```
wget https://raw.githubusercontent.com/stevenrezzonico/vola/main/setup.sh
sh setup.sh
```

When it has finished, type `reboot` and log in on the first console as your login user. The desktop starts.

There is no file to edit. `setup.sh`:

- enables Alpine's `community` repository, if it is off;
- makes a login user named `vola`, if the system has no ordinary user, and asks for its password
  (another name: `sh setup.sh <name>`);
- fetches Vola to `/opt/vola` (keep that folder: Settings uses it);
- runs `install.sh` (packages, services, files under `/etc` and `/usr/local`; a few minutes, because it
  compiles Vola's programs) and `user.sh` (the login user's home directory).

Wi-Fi moves from wpa_supplicant to iwd. The networks that `setup-alpine` stored are carried over, so the
computer is online again after the reboot. The router may give it another address than before.

The settings are read from the machine: the login user is the first ordinary account, the keyboard layout
comes from the console keymap, the Wi-Fi interface and the battery are the first ones found. To set one by
hand, write it in `/etc/vola.conf` (the names are in `config.sh`), for example `kb_layout=de`.

`install.sh` stops with nothing changed when a package of `packages/never.list` (elogind, polkit,
NetworkManager, pulseaudio, a display manager and others) is installed or would be pulled in.
The packages a machine's hardware needs are in `packages/hw-<name>.list`; `hardware=<name>` in
`/etc/vola.conf` selects one, then run `install.sh` again. Without it the list of the test VM is used,
which is empty: the desktop works, hardware video decoding does not. There are two lists:
`hw-vm.list`, and `hw-intel-i965.list` for Intel graphics up to Broadwell and the Atom chips Bay Trail
and Cherry Trail. For other hardware copy one and follow its comments (VA-API driver, firmware).

The desktop starts only on the first console (tty1); the others (Ctrl+Alt+F2 and so on) stay plain shells,
which is the way out of a broken session.

### Update

Settings, About, "Look for updates…" asks GitHub for the newest release. When there is one, a terminal
fetches it to `/opt/vola` and installs it (`doas vola-update install`: it asks for your password), and
changes only what differs. Then log out and in. At each login the desktop looks once by itself and tells
you with a notification; "Look for updates at login" in Settings turns that off. Nothing is installed
without your click and your password. A release is made of every push to `main` that passed the checks;
its name is `v0.` and the number of commits. Alpine's own packages are not part of it: "Upgrade…" on
the same page runs `doas apk upgrade -U` in a terminal, with your password.

By hand, as root: `vola-update install`, or `sh /opt/vola/setup.sh`, which takes the newest commit, released or not.

### By hand

The same in single steps, as root: `sh /opt/vola/install.sh --dry-run` prints what the install would do and
changes nothing; `sh /opt/vola/install.sh` installs. As the login user: `sh /opt/vola/user.sh`.
All three scripts are safe to run again.

### Backups and uninstall

`install.sh` copies every file it replaces to `/var/backups/vola/<timestamp>/`; `user.sh` copies to
`~/.vola-backup/<timestamp>/`.

To take Vola off again, as root:

```
sh /opt/vola/uninstall.sh --dry-run
sh /opt/vola/uninstall.sh
```

It removes the files `install.sh` created and puts back the ones it replaced. Packages, services and your home
directory stay; the script prints what is left and the commands for it.

### First things to know

Wi-Fi and Bluetooth: click their icons in the bar. In a terminal: `iwctl station wlan0 scan`, then
`iwctl station wlan0 connect <network>`; `bluetoothctl`. USB sticks mount under `/media/<name>`; unmount with
`doas usb-mount remove <name>` (for example `sdb1`). Suspend: `doas zzz`. Power off: `doas poweroff`. Restart: `doas reboot`.

A touch screen works: a finger on a window of a program that knows touch (Settings, Files, Firefox, the
terminal) is touch there, so a drag scrolls. Anywhere else (the bar, the dock, a title bar, the desktop) one
finger is the pointer with its left button. Not there: a long press as a right click, gestures with more
fingers on the desktop, an on-screen keyboard.

## Key bindings

| Keys | Action |
|---|---|
| Super+Space | Search: a field in the upper middle of the screen. Type a part of an application's name; arrows or Tab choose, Enter starts, Esc or a click beside it closes. The bar draws it (`vola-bar --show search`) |
| The first icon of the dock | Every application as a grid of icons in a panel in the middle of the screen. Click one to start it; click beside the panel or press Esc to close. Type to search by name (Enter starts the first one found, Esc empties the search). A click on a group's name (Utilities, Internet and so on) shows that group alone. Arrows and Enter work too; the wheel or Page Down scrolls |
| Right click on the desktop | As in the Finder: New Folder, Paste, Get Info, Change Wallpaper, Clean Up by Name; on a file, the menu a window of Files has for it. Lock, sleep, restart and the rest are in the Vola menu of the bar |
| Super+Return | Terminal (foot) |
| Super+E | Files (`vola-files`) |
| Super+I | Settings |
| Super+Q | Close window |
| Super+L | Lock (the screen blinks off for a second, see DECISIONS.md) |
| Alt+Tab, Alt+Shift+Tab | Next, previous window: it comes to the front while Alt is held |
| Super+Left, Super+Right | Window on the left or right half of the screen |
| Super+Up | Maximize, and back |
| Super+Down | Minimize |
| Super+F | Fullscreen, and back |
| Super+Tab, Super+Shift+Tab; Super+W; Super+M; Ctrl+Super+F; Super+comma; Ctrl+Super+Q; Super+Shift+3, Super+Shift+4 | The keys of a Mac, with Super for Command: next and previous window, close window, minimize, fullscreen, Settings, lock, screenshot of the screen and of a region |
| Drag a title bar; double click on it | Move the window; maximize, and back |
| The three buttons of a title bar | Red closes, yellow minimizes (the dock's icon brings the window back), green maximizes; under the pointer they show ×, − and + |
| Drag a window's edge or corner | Resize |
| Super and drag with the left button; with the right button | Move the window from anywhere in it; resize it by the nearest corner |
| Print | Screenshot of the screen to `~/Pictures` and onto the clipboard; a notification names the file |
| "Screenshot" in the launcher or the grid | A small window with three pictures: Entire Screen, Selection (drag it out; Esc gives up), In 5 Seconds (the entire screen, after you have opened a menu, for example) |
| Shift+Print | The same for a region that is dragged out (Esc: none) |
| Volume up, down, mute | `wpctl` on the default sink, 5% steps, capped at 100%; a held key keeps stepping. The volume panel shows the new level for a moment |
| Microphone mute | `wpctl` on the default source |
| Brightness up, down | `brightnessctl`, 5% steps; a held key keeps stepping |
| Play/pause, next, previous | `playerctl` on the running player (mpv, Firefox) |

The desktop is laid out like macOS. A menu bar is at the top: the Vola menu, the name of the focused
application in bold, its menus, and at the right the status icons and the date and time. A dock is at the
bottom, in the centre. Both are drawn by `vola-bar`, one process.

| Menu bar | Click |
|---|---|
| The Vola menu (the moon at the far left) | About This Computer, System Settings, Applications, Lock Screen, Sleep, Restart, Shut Down, Log Out. The last three ask first, in a small window |
| The application's name | New Window, Hide, Quit |
| The menus after it | The application's own menus if it publishes them (Files does, and Firefox: File, Edit, View, History, Bookmarks, Tools, Help, with their submenus). For the others: File (New Window, Close Window) and Window (Minimize, Zoom, the list of windows) |
| Bluetooth | Menu of devices (connect, disconnect, pair, power) |
| Wi-Fi or network | Menu of networks (connect, passphrase, disconnect, forget, Wi-Fi off and on) |
| Volume | A small panel with a slider; its icon mutes. The wheel changes the volume; a right click opens the menu of outputs and inputs |

Windows have a soft shadow, stronger under the focused one (none when a window is maximized, takes half the
screen or fills it). With a menu open, move along the bar to open the next one. Esc or a click beside it closes it. The other GTK 3 applications (Mousepad, Galculator, Settings)
do not publish their menus on Wayland, so they keep the menu bar in their window and get File and Window
in the bar.

| Dock | Action |
|---|---|
| The first icon | Application grid |
| Left click on an application | Start it, or bring its window forward; on the focused application: its next window. The icon gets a tile while the button is down, and its dot blinks until the window is there |
| Drag an icon kept in the dock | Moves it to another place among the kept ones; the order is stored |
| Middle click | A new window |
| Right click | Menu: its windows, New Window, Keep in Dock or Remove from Dock, Hide, Quit |
| Right click on the first icon, or beside the icons | Turn Hiding On or Off (the setting "Dock") |
| The Trash, the last icon after a line | Opens the Trash in Files; its picture shows whether something is in it. Right click: Open, Empty Trash |

Files is `vola-files`, a file manager of this repository laid out like the Finder: back and forward, the
two views and a search field at the top, Favourites and Locations at the left (USB sticks appear there
with an eject button), the folder in the middle, and at the bottom the path to it, each part a button.
The folder shows as icons (Ctrl+1) or as a list (Ctrl+2) with name, date, size and kind; a click on a
column's header sorts by it, a second click turns the order. The view is kept for the next window
(`~/.config/vola/filesview`). The window's title is the folder's name. A picture shows itself in place of
an icon. Space shows the chosen file without opening it (the picture, the start of a text, or a large
icon), Ctrl+I its kind, size, place, date, owner and access; a folder's size is added up while the window
is open. Files can be dragged from one window into another, or in from another program: within one disk
they move, to another disk they are copied. Its menus, File, Edit, View and Go, are in the menu
bar. It copies and moves in the background, asks before it replaces a file, and deletes by moving to the
Trash (`~/.local/share/Trash`; Empty Trash is in the File menu). A right click on a file offers Open With:
the applications that open that kind of file. Compress (right click, or the File menu) packs the chosen
files into one zip beside them. Opening a zip, 7z or tar archive unpacks it into a new folder named after
it (also Unpack Archive in the File menu). It runs only while a window is open.

![The file manager in dark mode](docs/screenshots/65-files-dark.png)

![Quick Look on a picture](docs/screenshots/67-files-quicklook.png)

The files of `~/Desktop` are icons on the background of the first screen, from the top right corner down.
A click chooses one, with Shift or Control one more; a drag over the empty desktop pulls a frame open that
chooses what it touches. Two clicks, or Enter, open; a right click has Open, Quick Look, Get Info, Cut, Copy,
Rename, Compress and Move to Trash, as in a window of Files. Space is Quick Look, F2 renames, Delete moves to
the Trash, Control+C, X and V copy, cut and paste, Control+A chooses all, Escape none: the desktop has the
keyboard after a click on it, until a window is clicked or opens. The chosen files can be dragged to another
place of the desktop, which is kept (`~/.config/vola/desktop`; Clean Up by Name forgets it), into a folder on
it, onto the Trash of the dock, and into a window of Files or of another program; files dragged out of
Files land where they are let go. A new file takes the first free place. The bar draws the icons (no
process is added, and the bar grows by about 0.1 MB); `vola-files` is started for a moment to make their
pictures and for every piece of work on a file, so what is there already is asked about as in its window.
Limits: the first screen only; at most 128 files, and no more than the screen has places for (the others
are in Files); a file that is renamed takes a free place; Open With is in Files only; what is copied here
can be pasted here and in Files, not in other programs; a second screen's desktop has no menu.

![Files on the desktop, four of them chosen](docs/screenshots/69-desktop-files.png)

A dot under an icon marks a running application; the name shows over the icon under the pointer. Running
applications that are not kept in the dock are added at its right while they run. The kept ones are listed
in `~/.config/vola/dock`, one application id per line (the name of its `.desktop` file).

![The search field with two applications found](docs/screenshots/70-search.png)

A click on the Wi-Fi or the Bluetooth icon, or a right click on the volume, opens its list as a menu of the
bar: the networks (the one in use is ticked; choosing it disconnects), the paired devices, the outputs and
inputs. `bin/wifi-menu`, `bin/bt-menu` and `bin/sound-menu` give the lines and do what is chosen; Settings
opens the same lists with `vola-bar --show wifi-menu` and so on. A new network's password is asked in a small
window.

The switches icon beside the clock opens the control centre: Wi-Fi, Bluetooth, Dark Mode, Do Not Disturb,
Night Light and Settings as tiles, then the screen's brightness (on a machine with a backlight) and the volume
as sliders. A click on a tile's round icon switches it; on the words Wi-Fi or Bluetooth it opens that list.
`vola-bar --show control` opens it from a key.

A menu opens where the pointer is. A click anywhere outside a menu closes it. The Wi-Fi icon shows the signal
in four steps, the battery icon the charge in ten, and the Bluetooth icon is bright while a device is
connected. The part under the pointer is highlighted. A click on the date and time opens a calendar of
the month: `<` and `>` go a month back and on, a click on the month's name comes back to this month. Its
week starts on Sunday where the date is written with the month first, otherwise on Monday.

![The calendar under the date and time](docs/screenshots/68-calendar.png)

Settings is a window (`vola-settings`, GTK 3; Super+I, System Settings in the Vola menu, or the dock) with a page per
subject. It runs only while it is open. A change takes effect at once, and each setting is one small file
in `~/.config/vola`:

![The Settings window: the Dock and bar page](docs/screenshots/66-settings.png)

| Setting | Choices |
|---|---|
| Dark mode | on, off |
| Accent colour | blue, purple, pink, orange, green, graphite, or "Custom…": any colour, from a colour window |
| Text on accent colour | automatic (dark on a bright colour), white, black |
| Background | colours (four of them running into each other, light or dark with the mode), plain colour, one of Vola's five pictures (Peaks, Dunes, Night, Glow, Ember), a PNG or JPEG from `~/Pictures/Wallpapers`, or one from anywhere through "Choose a file…" (scaled to cover the screen) |
| Window shadows | on or off |
| Font, Text size | Inter or Nimbus Sans; small, normal, large |
| Dock size | small, medium, large (icons of 40, 48, 64 pixels) |
| Dock | always in sight; hidden until the pointer is at the bottom edge of the screen, anywhere along it; or hidden only while a window is maximized, so an empty desktop shows it. In the two hiding ways windows use the whole height. The first two are also in the menu of the dock's first icon |
| 12-hour clock, Date, Date separator | on or off; none, `Thu 31 Dec`, `Thu Dec 31`, `31/12/2026`, `12/31/2026`, `2026-12-31`; for the dates made of numbers a slash, dot, dash or space |
| Time zone | as the system, or a region and a city. The bar follows at once, other programs at the next login (`~/.config/vola/timezone`, exported as `TZ`) |
| Lock after, Screen off | 1 minute to 1 hour; 30 seconds to 15 minutes after the lock, or never |
| Sleep | never, or after 15 minutes, 30 minutes or 1 hour without use |
| Lock screen, Picture | plain colour (light or dark with the mode), or a picture behind the password ring: one of Vola's five, a PNG or JPEG from `~/Pictures/Wallpapers`, or one from anywhere through "Choose a file…" |
| Battery percentage in the bar | on: the charge as a number beside the battery; off: the battery alone |
| Do not disturb | notifications off (critical ones, such as low battery, still show) |
| Notifications stay for | 3, 5 or 10 seconds, or until closed |
| Default browser | the browser that opens links, of those installed (`~/.config/mimeapps.list`) |
| Open at login | a list of the applications, each with a tick: the ticked ones open at every login (`~/.config/vola/startup`) |
| Screenshots go to | `~/Pictures`, `~/Pictures/Screenshots` or `~/Desktop` |
| Corner, top left and the three others | hot corners: nothing, the application grid, the search field or the lock screen when the pointer reaches that corner of a screen |
| Pointer speed | five steps |
| Tap to click, Natural scrolling | each on or off |
| Left-handed mouse, Touchpad off while typing | each on or off |
| Keyboard layout | as installed, or one of 14 layouts |
| Caps Lock key | Caps Lock, Ctrl or Escape |
| A held key repeats after, A held key repeats | four waits (250 to 900 milliseconds); four speeds (15 to 60 times a second) |
| Brightness | a slider, where the machine has a backlight |
| Volume, Mute | a slider and a switch for the default output |
| Log in automatically | no password question on tty1 at the start. Only the first login after a start is automatic: after Log Out the password question comes. The switch opens a window that asks for your password. In a terminal: `doas autologin on` or `off`. Anyone who can switch the computer on then gets your session; the lock after idle time and tty2 still ask |
| Night light | off, from 20:00 to 7:00, or always: warmer colours (`wlsunset`, one small process while it is on) |
| Night light warmth | mild, medium or warm (5000, 4000 or 3000 kelvin) |
| Resolution, Scale | of each display: the sizes it lists; 100, 125, 150 or 200 %. Kept in `~/.config/vola/outputs` and set again at login |
| On or off, Position | with two or more displays: each one on or off, and right of, left of, above or below the first |
| Sound devices, Wi-Fi, Bluetooth | buttons that open those menus |
| About | the installed release of Vola, system, kernel, processor, memory, free disk |
| Updates, Look for updates at login | a button that looks for a newer release now; the switch for the look at each login (see "Update") |
| Alpine's packages | a button that upgrades the system's packages in a terminal (`doas apk upgrade -U`) |

Defaults: tap to click and natural scrolling on; the session locks after 5 minutes idle
and the screen turns off 30 seconds later. Suspend locks first.

## Applications

Installed from `packages/apps.list`; each runs only while it is open. Firefox and Mousepad
start the desktop portal over D-Bus the first time, and its three processes stay
until logout.

| Application | For |
|---|---|
| Firefox | web |
| PCManFM | files (terminal: `lf`) |
| mpv | video and audio |
| imv | images |
| Firefox | PDF (it is the default for PDF files) |
| Mousepad | text (terminal: `micro`) |
| Galculator | calculator |
| htop | processes |
| 7zip, unzip | archives |

More pictures are in [docs/screenshots](docs/screenshots).

## Layout

```
config.sh            site settings
setup.sh             the whole install in one command: repository, user, fetch, install.sh, user.sh
install.sh           root part: packages, services, files under /etc
uninstall.sh         removes what install.sh created, restores what it replaced
wallpapers/          five pictures for the desktop and the lock screen, and make.py, which draws them
user.sh              user part: files under ~/.config
packages/            one list per layer; hw-<name>.list per machine; never.list
system/              files for /etc, mirroring their paths
home/                templates for ~, mirroring their paths
theme/palette.sh     the palette and fonts: the only place a colour is written
theme/render.sh      renders home/ templates and the window buttons from the palette
bin/                 usb-mount, battery-watch, wifi-menu, bt-menu, sound-menu, app-menu, theme-toggle, idle-lock, night-light, screenshot, appimage-sync, vola-update, measure.sh, verify.sh
icons/whitesur.sh    fetches and packs the WhiteSur icon theme (see Icons)
src/                 vola-wm.c: the compositor (on wlroots); vola-bar.c with the parts in bar/: the menu bar, the dock, their menus, the desktop background and the files on it, the lists of Wi-Fi, Bluetooth and sound, the search field, one C program; vola.h: how the bar and the grid read the settings; vola-settings.c: the Settings window (GTK 3); vola-files.c: the file manager (GTK 3); vola-apps.c: the application grid; vola-dialog.c: message, question and password windows, also for scripts (usage at the top of the file); build.sh compiles them
test.sh              self-checks that need no Alpine system
vm/                  the QEMU test VM (see below)
docs/DECISIONS.md    deviations from the design and their reasons
```

To change the look, edit `theme/palette.sh` and run `user.sh` again. "Appearance" in
Settings (`theme-toggle`) switches between the two palettes in that file. Desktop, bar,
menus, launcher and notifications change at once; applications that are already open keep their
colours until they are started again.

## Checking a machine

- `doas sh bin/measure.sh`: idle memory, process count, disk, largest processes,
  what fills the compositor (its own memory or the graphics driver's), forbidden packages. Run it 60 s after login with nothing open.
- `sh bin/verify.sh`: PASS or FAIL for session bus, audio, Wi-Fi, DNS, Bluetooth,
  brightness, zram, VA-API, and on-demand start of mako and the portal.

### Measured

8 December 2026, **QEMU/KVM virtual machine, not a laptop** (2 vCPU, 2 GB RAM, virtio-gpu without GL,
Alpine 3.24.4, `linux-lts`). A plain Alpine `sys` install, then `install.sh` and `user.sh` with the
applications of `packages/apps.list` (`sh vm/accept.sh`). `bin/measure.sh` runs 60 s after a tty1 login:

```
== idle memory (free -m, 'used'; target about 143 MB, acceptable 120-175)
161 MB used of 1972 MB

== resident processes, kernel threads excluded (target about 24)
26
acpid bluetoothd crond dbus-daemonx2 dbus-run-sessio gettyx2 init iwd login ntpd pipewire pipewire-pulse seatd sh sshd sshd-sessionx2 swayidle syslogd udevd udhcpc vola-bar vola-wm wireplumber

== ten largest processes by PSS
  137.7 MB  vola-wm
   10.0 MB  wireplumber
    8.0 MB  vola-bar
    3.7 MB  pipewire
    2.3 MB  sshd-session
    2.2 MB  pipewire-pulse
    2.0 MB  sshd
    2.0 MB  sshd-session
    1.7 MB  udevd
    1.5 MB  bluetoothd

== vola-wm by mapped file, 1 MB and above
   62.9 MB  /usr/lib/libLLVM.so.22.1
   48.6 MB  (not a file)
   12.4 MB  /usr/lib/libgallium-26.1.6.so
    1.9 MB  /usr/lib/libstdc++.so.6.0.34
    1.1 MB  /usr/lib/libwlroots-0.20.so

== disk used by the system (target 1.1-1.4 GB)
/: 1256 MB
/boot: 39 MB
total: 1295 MB

== never-install packages
none present
```

Started alone on the screen with one terminal, `vola-wm` took 117 to 127 MB over four starts and tinywl, the
smallest wlroots compositor there is, 122 MB: what is left is the software renderer, not the compositor.

How to read it:

- **Memory.** The figure moves by about 10 MB from one boot of the test VM to the next (147 to 161 MB on
  13 December 2026); the shadows, the coloured desktop and the Trash cost nothing that shows: the compositor
  and the bar of the day before, measured in the same way, use the same. Of `vola-wm`'s 135 to 138 MB, 75 MB are LLVM and Mesa's software OpenGL (llvmpipe), because the
  VM has no GPU. A laptop GPU driver will give another figure; measure it there. The idle total
  differs between boots of one install (145 to 180 MB seen); within one boot it does not move. The
  cause is not found, and it is in no process.
- **Bar and background.** `vola-bar` (8.0 MB: menu bar, dock, menus and background; it was 6.6 MB before the dock and the D-Bus menus) stands in for yambar and swaybg (8.2 and 2.7 MB).
  A background picture adds about 5 MB to the compositor at 1280x800 (measured with labwc); the plain colour adds nothing.
- **wireplumber** runs without its libcamera monitor: 10 MB in place of 37.3 MB.
- **Processes.** 26 counted. `sshd`, two `sshd-session` and one `sh` belong to the measurement, which
  comes in over SSH; `udhcpc` is the VM's wired network. That leaves 21 for the desktop itself.
- **Disk.** 1295 MB with the applications and the firmware the VM asks for; a laptop's hardware
  list will change it.
- `bin/verify.sh` in the VM: 14 checks pass. Brightness and VA-API fail (no such hardware);
  Wi-Fi fails too: the VM has no Wi-Fi network to join.

### Measured on a laptop

13 December 2026, **Medion E2227T**: Intel Atom x5-Z8300 (Cherry Trail), 2 GB RAM, 64 GB eMMC, 1366x768
touch screen, Intel 7265D Wi-Fi and Bluetooth. Alpine 3.25.0 (`linux-lts`), installed over Wi-Fi with
`setup.sh`, then `hardware=intel-i965`. `bin/measure.sh` over SSH, 70 s after the desktop started:

```
== idle memory (free -m, 'used'; target about 143 MB, acceptable 120-175)
163 MB used of 1897 MB

== resident processes, kernel threads excluded (target about 24)
25
acpid bluetoothd crond dbus-daemonx2 dbus-run-sessio getty init iwd login ntpd pipewire pipewire-pulse seatd sed sh sshd sshd-sessionx2 swayidle syslogd udevd vola-bar vola-wm wireplumber

== ten largest processes by PSS
   50.4 MB  vola-wm
   10.3 MB  wireplumber
    8.1 MB  vola-bar
    3.6 MB  pipewire
```

- **Memory.** 161 and 163 MB over two boots. With a real GPU `vola-wm` takes 50 to 59 MB, against 138 MB
  with the VM's software renderer; the total stays the same because the kernel and its drivers use more.
  With Files, Terminal and Settings open: 209 MB. With Firefox on an empty page: 719 MB.
- **Processes.** 25 counted; `sshd`, two `sshd-session`, `sh` and `sed` belong to the measurement. That
  leaves 20. `setup-alpine` had put three serial gettys on this laptop; `install.sh` takes them out.
- **Disk.** 1524 MB, above the target: 247 MB are firmware packages that `setup-alpine` chose.
- `bin/verify.sh`: 16 of 17 checks pass. The one that fails, VA-API, was checked by hand after
  `hardware=intel-i965`: `vainfo` lists H.264, HEVC, VP8 and JPEG decoding.
- **Checked over SSH:** drivers load at boot, Wi-Fi and DNS come back by themselves after the reboot,
  speaker and microphone are found, the Bluetooth controller is powered, the backlight is writable,
  automatic login starts the desktop, suspend (s2idle, timed wake-up after 30 s) resumes with Wi-Fi and
  the session intact, Firefox shows its window 7 s after the start, dark mode and back.
- **Not checked** (needs a person at the laptop): the list under "Manual checklist" below, the touch
  screen (written after these checks; tried with a virtual one in the test VM), sound from the speaker, the keyboard and touchpad inside the desktop.
- **Open: two starts stopped at "Waiting for uevents to be processed".** It happened on two starts in a
  row, in the step where udev loads the drivers. The cause was not found. Ten later starts passed, four of
  them in the plain setup and three with automatic login on, as in the two that stopped. The way out
  that worked: boot the Alpine installer stick, `mount` the disk on `/mnt`,
  and in `/mnt/etc/runlevels/sysinit` remove `udev`, `udev-trigger` and `udev-settle` and link
  `/etc/init.d/mdev` and `/etc/init.d/hwdrivers` there. The computer then starts to a console with
  Wi-Fi; the desktop does not start in that state.

### Enabled services

After `install.sh` on a fresh `sys` install. "Design" names the part of the design that needs it.

| Service | Runlevel | Needed for |
|---|---|---|
| devfs, dmesg | sysinit | Alpine base: `/dev`, kernel log level |
| udev, udev-trigger, udev-settle | sysinit | Design: eudev, required by libinput and wlroots |
| udev-postmount | default | eudev: saves rules that were generated before `/` was writable |
| bootmisc, hostname, modules, sysctl, seedrng, hwclock, loadkmap | boot | Alpine base |
| swap | boot | Alpine base: the disk swap partition that `setup-disk` made |
| syslog | boot | Alpine base; `usb-mount`, acpid and zzz log through it |
| networking | boot | Design: Ethernet by busybox udhcpc from `/etc/network/interfaces` |
| dbus | default | Design: system bus for iwd and BlueZ |
| seatd | default | Design: seat for the compositor without elogind |
| iwd | default | Design: Wi-Fi |
| bluetooth | default | Design: BlueZ |
| tlp | default | Design: power saving (runs once, leaves no process) |
| acpid | default | Design: lid and power button |
| ntpd | default | Design: busybox ntpd |
| zram-init | default | Design: zstd swap, half of RAM |
| killprocs, mount-ro, savecache | shutdown | Alpine base |
| crond | default | **Not in the design.** Nothing is scheduled. Enabled by `setup-alpine`. |
| sshd | default | **Not in the design.** Chosen in `setup-alpine`; the test VM is driven through it. |

`install.sh` checks each of the four udev services by name and takes `mdev` and `hwdrivers` out of
`sysinit`: with one of them missing no driver is loaded at boot.

### Manual checklist (needs a person at a real laptop)

- [ ] Press Super+L and touch nothing: after a one-second blink the lock screen hides the desktop.
- [ ] Run `swaylock` from a terminal and touch nothing: is the desktop hidden at once? (In the VM
      it stayed readable until the next key press; see Open risks in DECISIONS.md.)
- [ ] Wrong password stays locked; right password unlocks. Keep a second tty logged in as the way out.
- [ ] Close the lid on battery: suspends, and resume shows the lock screen, not the desktop.
- [ ] Volume, mute, microphone-mute and brightness keys work, and the bar follows.
- [ ] Touchpad: tap clicks, two-finger scroll moves content the natural way.
- [ ] Touch screen: a tap in each corner lands under the finger; a tap starts a dock icon and opens a bar
  menu; a finger drags a window by its title bar; a drag in Settings or Firefox scrolls.
- [ ] USB stick (vfat, exfat, ntfs, ext4) appears under `/media`, and `doas usb-mount remove` releases it.
- [ ] Bluetooth headset pairs with `bluetoothctl` and plays audio.
- [ ] Screen sharing works in Firefox (a WebRTC test page).
- [ ] `about:support` in Firefox shows hardware video decoding.
- [ ] Unplug the charger below 15%: a notification appears within two minutes.

## Test VM

The VM runs under QEMU with KVM inside WSL2 Ubuntu. Its disk and SSH key live in
`~/vola-vm` inside WSL, not in this repository.

```
sh vm/vm.sh create      unattended Alpine install into a read-only base image
sh vm/vm.sh reset       back to the fresh install
sh vm/vm.sh run [gui]   boot (keep this running; gui opens a window)
sh vm/vm.sh push        copy the repository to /srv/Vola in the VM
sh vm/vm.sh ssh [cmd]   root shell or command
sh vm/vm.sh type 'tester\n'      type on the VM keyboard
sh vm/vm.sh shot /tmp/s.png      screenshot
sh vm/accept.sh         the whole run: reset, install.sh twice, user.sh twice, reboot, log in, measure, verify
```

The VM has a sound card, a USB controller for hot-plugged test sticks, and
`mac80211_hwsim` for simulated Wi-Fi. It has no battery, backlight, lid or GPU.

## AppImages

Put a `*.AppImage` file into `~/Applications`. It appears in the launcher and in the
right-click application list the next time either opens, and disappears when the file is
deleted. Use letters, digits, spaces and `. _ + -` in the file name.

Many AppImages will not start: they are built for glibc and Alpine uses musl. `gcompat`
covers simple programs only. An AppImage is a downloaded program that runs with all your
rights; `~/Applications` marks every one in it as executable, so put only trusted ones there.

## Icons

The launcher and the file manager use [WhiteSur](https://github.com/vinceliuice/WhiteSur-icon-theme)
(GPL-3.0, by vinceliuice): `WhiteSur-dark` in dark mode, `WhiteSur-light` in light mode, about
100 MB. It is not an Alpine package. `icons/whitesur.sh` fetches one pinned commit from GitHub,
checks it against a checksum and packs it; `install.sh` downloads it once. The icons
that carry Apple's logo are left out. Adwaita stays installed as the fallback.

A few pictures are this repository's own, in `home/.local/share/icons/Vola`, the icon theme
GTK and the launcher are set to; it takes everything else from WhiteSur:

- the file manager, Settings, the image viewer and the application folder, where WhiteSur
  imitates Apple's icons, and Micro, which it lacks;
- the toolbar arrows of the GTK applications (back, forward, up, go), drawn in the text colour.

## Fonts

Inter for the desktop, DejaVu Sans Mono for the terminal. "Font" in Settings switches the
desktop to Nimbus Sans, a free look-alike of Helvetica (`font-urw-base35`).
