# Using Vola

Keys, the menu bar, the dock, Files, the desktop and the applications. Back to the [README](../README.md).

## First things to know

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
| "Screenshot" in the search field or the grid | A small window with three pictures: Entire Screen, Selection (drag it out; Esc gives up), In 5 Seconds (the entire screen, after you have opened a menu, for example) |
| Shift+Print | The same for a region that is dragged out (Esc: none) |
| Volume up, down, mute | `wpctl` on the default sink, 5% steps, capped at 100%; a held key keeps stepping. The volume panel shows the new level for a moment |
| Microphone mute | `wpctl` on the default source |
| Brightness up, down | `brightnessctl`, 5% steps; a held key keeps stepping |
| Play/pause, next, previous | `playerctl` on the running player (mpv, Firefox) |

## Menu bar and dock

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

## Files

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

![The file manager, a folder as a list](screenshots/files.png)

![Quick Look on a picture](screenshots/files-quicklook.png)

## Files on the desktop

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

![Files on the desktop, four of them chosen](screenshots/desktop-files.png)

## Search, status menus, control centre and calendar

A dot under an icon marks a running application; the name shows over the icon under the pointer. Running
applications that are not kept in the dock are added at its right while they run. The kept ones are listed
in `~/.config/vola/dock`, one application id per line (the name of its `.desktop` file).

![The search field with two applications found](screenshots/search.png)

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

![The calendar under the date and time](screenshots/calendar.png)

## Applications

Installed from `packages/apps.list` and `packages/desktop.list`; each runs only while it is open. Firefox and Mousepad
start the desktop portal over D-Bus the first time, and its three processes stay
until logout.

| Application | For |
|---|---|
| Firefox | web |
| Files (`vola-files`) | files (terminal: `lf`) |
| mpv | video and audio |
| imv | images |
| Firefox | PDF (it is the default for PDF files) |
| Mousepad | text (terminal: `micro`) |
| Galculator | calculator |
| htop | processes |
| 7zip, unzip | archives |

## AppImages

Put a `*.AppImage` file into `~/Applications`. It appears in the application grid, in the search field and in the
right-click application list the next time either opens, and disappears when the file is
deleted. Use letters, digits, spaces and `. _ + -` in the file name.

Many AppImages will not start: they are built for glibc and Alpine uses musl. `gcompat`
covers simple programs only. An AppImage is a downloaded program that runs with all your
rights; `~/Applications` marks every one in it as executable, so put only trusted ones there.
