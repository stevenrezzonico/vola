# Checking and measuring a machine

The tools, what they printed in the test VM and on a laptop, the enabled services and the checks that need a person. Back to the [README](../README.md).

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
