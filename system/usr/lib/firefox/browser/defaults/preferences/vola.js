// Installed by Vola (install.sh). Firefox publishes its menu on D-Bus, and the bar
// (src/vola-bar.c) shows it at the top of the screen instead of the window.
pref("widget.gtk.global-menu.enabled", true);
pref("widget.gtk.global-menu.wayland.enabled", true);
// The compositor draws Firefox's title bar, so it has the same three buttons and the same
// shadow as every other window. "Title bar" in Firefox's Customize page turns this back.
pref("browser.tabs.inTitlebar", 0);
// Less height for Firefox's own bars: on a 768 pixel screen they took 114 pixels, now about 70.
// Both are defaults: Customize ("Density") and View, Toolbars change them.
pref("browser.uidensity", 1);
pref("browser.toolbars.bookmarks.visibility", "never");
