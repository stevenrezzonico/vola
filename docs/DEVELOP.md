# Inside Vola

How the repository is laid out, what the installer reads, the test VM, icons and fonts. Back to the [README](../README.md).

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
docs/                USING.md, SETTINGS.md, MEASURED.md and this page; screenshots/
```

To change the look, edit `theme/palette.sh` and run `user.sh` again. "Appearance" in
Settings (`theme-toggle`) switches between the two palettes in that file. Desktop, bar,
menus, application grid and notifications change at once; applications that are already open keep their
colours until they are started again.

## What the installer reads

The install settings are read from the machine: the login user is the first ordinary account, the keyboard layout
comes from the console keymap, the Wi-Fi interface and the battery are the first ones found. To set one by
hand, write it in `/etc/vola.conf` (the names are in `config.sh`), for example `kb_layout=de`.

`install.sh` stops with nothing changed when a package of `packages/never.list` (elogind, polkit,
NetworkManager, pulseaudio, a display manager and others) is installed or would be pulled in.
The packages a machine's hardware needs are in `packages/hw-<name>.list`; `hardware=<name>` in
`/etc/vola.conf` selects one, then run `install.sh` again. Without it the list of the test VM is used,
which is empty: the desktop works, hardware video decoding does not. There are two lists:
`hw-vm.list`, and `hw-intel-i965.list` for Intel graphics up to Broadwell and the Atom chips Bay Trail
and Cherry Trail. For other hardware copy one and follow its comments (VA-API driver, firmware).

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

## Icons

The application grid, the dock and the file manager use [WhiteSur](https://github.com/vinceliuice/WhiteSur-icon-theme)
(GPL-3.0, by vinceliuice): `WhiteSur-dark` in dark mode, `WhiteSur-light` in light mode, about
100 MB. It is not an Alpine package. `icons/whitesur.sh` fetches one pinned commit from GitHub,
checks it against a checksum and packs it; `install.sh` downloads it once. The icons
that carry Apple's logo are left out. Adwaita stays installed as the fallback.

A few pictures are this repository's own, in `home/.local/share/icons/Vola`, the icon theme
GTK and the application grid are set to; it takes everything else from WhiteSur:

- the file manager, Settings, the image viewer and the application folder, where WhiteSur
  imitates Apple's icons, and Micro, which it lacks;
- the toolbar arrows of the GTK applications (back, forward, up, go), drawn in the text colour.

## Fonts

Inter for the desktop, DejaVu Sans Mono for the terminal. "Font" in Settings switches the
desktop to Nimbus Sans, a free look-alike of Helvetica (`font-urw-base35`).
