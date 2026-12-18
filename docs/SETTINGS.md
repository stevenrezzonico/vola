# Settings

Every setting of the Settings window. Back to the [README](../README.md).

Settings is a window (`vola-settings`, GTK 3; Super+I, System Settings in the Vola menu, or the dock) with a page per
subject. It runs only while it is open. A change takes effect at once, and each setting is one small file
in `~/.config/vola`:

![The Settings window: the Appearance page](screenshots/settings-appearance.png)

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
| Updates, Look for updates at login | a button that looks for a newer release now; the switch for the look at each login (see [Update](../README.md#update)) |
| Alpine's packages | a button that upgrades the system's packages in a terminal (`doas apk upgrade -U`) |

Defaults: tap to click and natural scrolling on; the session locks after 5 minutes idle
and the screen turns off 30 seconds later. Suspend locks first.
