# Vola

**A light, good-looking desktop for Alpine Linux.** A menu bar, a dock, a file manager and a Settings
window that feel familiar from the first minute, on about 160 MB of memory.

![The Vola desktop: the menu bar, the dock, the file manager, a terminal and files on the desktop](docs/screenshots/desktop-light.png)

Vola turns a plain Alpine Linux install (x86_64) into a complete Wayland desktop with one script. It is
made for small and old computers: the compositor, the bar and dock, the file manager, the application
grid and Settings are small C programs of this repository, and each application runs only while it is open.

| 163 MB | 20 processes | 1.3 GB | 2 lines |
|:---:|:---:|:---:|:---:|
| memory in use at idle, on a laptop with an Atom processor and 2 GB | the whole desktop at idle, on the same laptop | on disk in the test VM, applications included (1.5 GB on the laptop) | to type for the whole install: fetch `setup.sh`, run it |

These are measured, not estimated: the listings and how to read them are in
[docs/MEASURED.md](docs/MEASURED.md).

## Why Vola

- **Light.** Vola's own compositor, `vola-wm`, takes 50 to 59 MB on a real GPU. One process of 8 MB
  (measured again in the test VM on 16 December 2026), `vola-bar`, draws the menu bar, the dock, every menu, the background, the files on the desktop, the
  search field and the control centre. Files, Settings and the application grid run only while they are
  open. With Files, a terminal and Settings open the laptop used 209 MB.
- **Familiar.** The focused application's menus are in the menu bar at the top, also those of Firefox.
  The dock shows what runs. Files is laid out like the Finder, with Quick Look on the space bar, and the
  files of `~/Desktop` are icons on the background. The keys of a Mac work, with Super for Command.
- **Complete.** A Settings window with nine pages, a control centre, menus for Wi-Fi, Bluetooth and
  sound, a search field, hot corners, dark mode, six accent colours, a night light, a lock screen,
  screenshots, USB sticks that mount themselves, and touch screen support (tried with a virtual touch
  screen so far, not yet by hand on the laptop).
- **Plain underneath.** Alpine's stable `main` and `community` packages only (the icon theme is the one
  exception). No display manager, no elogind, no polkit, no NetworkManager: seatd, iwd, PipeWire and
  busybox do the work, and the list of enabled services fits on one screen.
- **A careful installer.** Every script is safe to run again. `--dry-run` prints what would happen and
  changes nothing. Every replaced file is copied to a backup first, and `uninstall.sh` puts it back.
- **Updates you decide on.** Settings tells you about a new release; nothing is installed without your
  click and your password.

## A look around

| | |
|---|---|
| ![Dark mode, with the menu of a dock icon](docs/screenshots/desktop-dark.png) **Dark mode**, switched from Settings or the control centre. A right click on a dock icon lists its windows. | ![The control centre](docs/screenshots/control-centre.png) **Control centre**: Wi-Fi, Bluetooth, dark mode, do not disturb, night light, volume and brightness. |
| ![The file manager with its File menu open in the menu bar](docs/screenshots/files-menu.png) **Files** puts its menus in the menu bar. It copies in the background, has a Trash, and packs and unpacks archives. | ![Quick Look on a picture](docs/screenshots/files-quicklook.png) **Quick Look**: press Space on a file to see it without opening it. |
| ![The search field with two applications found](docs/screenshots/search.png) **Search**: Super+Space, a few letters, Enter. | ![The application grid](docs/screenshots/apps.png) **Application grid**: everything installed, by group, from the first icon of the dock. |
| ![The Settings window: the Desktop page](docs/screenshots/settings-desktop.png) **Settings**: a change takes effect at once. Each setting is one small file. | ![Purple accent colour in Settings](docs/screenshots/accent.png) **Accent colour**: six of them, or any colour of your own. |
| ![Firefox's File menu in the menu bar](docs/screenshots/firefox-menu.png) **Firefox** with its menus in the menu bar. | ![A picture as the background](docs/screenshots/wallpaper.png) **Backgrounds**: five pictures come with Vola; any PNG or JPEG of yours works too. |
| ![Files on the desktop, four of them chosen](docs/screenshots/desktop-files.png) **Files on the desktop**: choose, drag, rename, drop on the Trash. | ![The calendar under the date and time](docs/screenshots/calendar.png) **Calendar** under the clock. |

All pictures are in [docs/screenshots](docs/screenshots). They show the test VM at 1280x800.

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

On a real computer, name its hardware list for hardware video decoding: `hardware=<name>` in
`/etc/vola.conf`, see [what the installer reads](docs/DEVELOP.md#what-the-installer-reads).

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

## Good to know

Vola is young. It is developed and tested in a QEMU virtual machine and has run on one real laptop, a
Medion E2227T (Atom x5-Z8300, 2 GB RAM), on 13 December 2026.

- It runs on Alpine Linux 3.24 and 3.25, x86_64, and nowhere else for now.
- There is no installer ISO: you install Alpine first, then Vola on top.
- On that laptop two starts in a row stopped while udev loaded the drivers; ten later starts passed and
  the cause was not found. [docs/MEASURED.md](docs/MEASURED.md#measured-on-a-laptop) has the way out.
- Many AppImages will not start, because Alpine uses musl and they are built for glibc.
- A touch screen has no long press as a right click, no gestures with more fingers and no on-screen
  keyboard.
- Firefox is the heavy part: on an empty page the laptop used 719 MB.

## Documentation

| Page | What is in it |
|---|---|
| [docs/USING.md](docs/USING.md) | key bindings, the menu bar, the dock, Files, the desktop, the applications, AppImages |
| [docs/SETTINGS.md](docs/SETTINGS.md) | every setting and its choices |
| [docs/MEASURED.md](docs/MEASURED.md) | memory, processes and disk as measured, the enabled services, the manual checklist |
| [docs/DEVELOP.md](docs/DEVELOP.md) | the layout of the repository, what the installer reads, the test VM, icons and fonts |
| [docs/DECISIONS.md](docs/DECISIONS.md) | every difference from the design document, with its reason |

## Credits and licence

Vola is under the [MIT licence](LICENSE). The icons are
[WhiteSur](https://github.com/vinceliuice/WhiteSur-icon-theme) by vinceliuice (GPL-3.0), fetched at
install time; the font is Inter. The compositor began from tinywl, the example compositor of wlroots.
