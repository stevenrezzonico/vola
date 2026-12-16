/* vola-bar, the control centre.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- the control centre -----------------------------------------------------
 * A panel under the bar's switches icon, as macOS has: six round-ended tiles, then a slider
 * for the screen's brightness (where there is a backlight) and one for the volume.
 * A click on a tile's round icon switches the thing; on the Wi-Fi and Bluetooth tiles a
 * click on the text opens that list. It goes after a while, as the calendar does.
 * Nothing runs for it while it is closed: what it shows is read when it opens. */

enum { CC_W = 372, CC_PAD = 12, CC_GAP = 10, CC_TILE_W = (CC_W - 2 * CC_PAD - CC_GAP) / 2, CC_TILE_H = 52, CC_ICON = 32,
	CC_SLIDE_H = 58, CC_X0 = CC_PAD + 46, CC_X1 = CC_W - CC_PAD - 20 };
enum { CC_NONE = -1, CC_WIFI, CC_BT, CC_DARK, CC_DND, CC_NIGHT, CC_SETTINGS, CC_DISPLAY, CC_SOUND };

static struct {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	bool ready, dirty;
	int64_t until;
	int drag; /* the slider held, or CC_NONE */
	int bt; /* Bluetooth: 0 no adapter, 1 off, 2 on */
	char light[64]; /* the backlight's name, for brightnessctl */
	int bright, bright_want; /* percent; -1: no backlight, nothing to set */
} cc = {.drag = CC_NONE, .bright = -1, .bright_want = -1};

static bool cc_open(void)
{
	return cc.surface != NULL;
}

static void cc_hide(void)
{
	if (cc.layer)
		zwlr_layer_surface_v1_destroy(cc.layer);
	if (cc.surface)
		wl_surface_destroy(cc.surface);
	if (pointer_surface == cc.surface)
		pointer_surface = NULL;
	buffer_free(&cc.buffers[0]);
	buffer_free(&cc.buffers[1]);
	cc.layer = NULL, cc.surface = NULL;
	cc.ready = false;
	cc.drag = CC_NONE;
}

static void cc_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	cc.ready = cc.dirty = true;
}
static void cc_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	cc_hide();
}
static const struct zwlr_layer_surface_v1_listener cc_listener = {cc_configure, cc_closed};

/* A file of Settings beside bar.conf holds this word. */
static bool conf_is(const char *name, const char *word)
{
	char path[600], buf[32];
	snprintf(path, sizeof path, "%s%s", cfg.dir, name);
	return read_line(path, buf, sizeof buf) && !strcmp(buf, word);
}

/* Write the word there, or take the file away: Settings keeps only what is not the default. */
static void conf_set(const char *name, const char *word)
{
	char path[600];
	snprintf(path, sizeof path, "%s%s", cfg.dir, name);
	FILE *f = word ? fopen(path, "w") : NULL;
	if (f) {
		fprintf(f, "%s\n", word);
		fclose(f);
	} else if (!word) {
		unlink(path);
	}
}

/* Is the Wi-Fi interface switched on? iwd takes it down when it is powered off. */
static bool wifi_up(void)
{
	char path[96], buf[32];
	snprintf(path, sizeof path, "/sys/class/net/%s/flags", cfg.wifi);
	return wifi_present && read_line(path, buf, sizeof buf) && (strtol(buf, NULL, 16) & 1);
}

/* The backlight's level in percent, or -1 without one. VOLA_BACKLIGHT names another
 * directory pattern, for tests. */
static int backlight(void)
{
	const char *pattern = getenv("VOLA_BACKLIGHT");
	glob_t g;
	int percent = -1;
	if (glob(pattern ? pattern : "/sys/class/backlight/*", 0, NULL, &g) != 0)
		return -1;
	if (g.gl_pathc) {
		char path[300], now[32], most[32];
		snprintf(path, sizeof path, "%s/brightness", g.gl_pathv[0]);
		bool ok = read_line(path, now, sizeof now);
		snprintf(path, sizeof path, "%s/max_brightness", g.gl_pathv[0]);
		if (ok && read_line(path, most, sizeof most) && atol(most) > 0)
			percent = (int)(atol(now) * 100 / atol(most));
	}
	if (percent >= 0)
		snprintf(cc.light, sizeof cc.light, "%s", strrchr(g.gl_pathv[0], '/') + 1);
	globfree(&g);
	return percent < 0 ? -1 : percent > 100 ? 100 : percent;
}

/* Where a slider's tile begins, from the panel's top; -1 when it is not shown. */
static int cc_slider_y(int which)
{
	int y = CC_PAD + 3 * (CC_TILE_H + CC_GAP);
	if (which == CC_DISPLAY)
		return cc.bright >= 0 ? y : -1;
	if (cc.bright >= 0)
		y += CC_SLIDE_H + CC_GAP;
	return volume >= 0 ? y : -1;
}

static int cc_height(void)
{
	int sliders = (cc.bright >= 0) + (volume >= 0);
	return CC_PAD + 3 * (CC_TILE_H + CC_GAP) + sliders * (CC_SLIDE_H + CC_GAP) - CC_GAP + CC_PAD;
}

/* What is at a point of the panel (logical pixels): a tile, a slider, or CC_NONE. *icon:
 * the point is on the round icon at the tile's or slider's left. */
static int cc_hit(int x, int y, bool *icon)
{
	*icon = false;
	for (int i = 0; i < 6; i++) {
		int tx = CC_PAD + i % 2 * (CC_TILE_W + CC_GAP), ty = CC_PAD + i / 2 * (CC_TILE_H + CC_GAP);
		if (x >= tx && x < tx + CC_TILE_W && y >= ty && y < ty + CC_TILE_H) {
			*icon = x < tx + 10 + CC_ICON + 5;
			return i;
		}
	}
	for (int which = CC_DISPLAY; which <= CC_SOUND; which++) {
		int sy = cc_slider_y(which);
		if (sy >= 0 && x >= CC_PAD && x < CC_W - CC_PAD && y >= sy && y < sy + CC_SLIDE_H) {
			*icon = x < CC_X0 - 12;
			return which;
		}
	}
	return CC_NONE;
}

/* shortcut: one bluetoothctl at each opening and after a switch, up to a second if bluetoothd
 * does not answer; ask BlueZ on the system bus instead if that second is ever felt. */
static void cc_bluetooth(void)
{
	char buf[2048];
	if (!command_output("timeout 1 bluetoothctl show 2>/dev/null", buf, sizeof buf) || !strstr(buf, "Powered:"))
		cc.bt = 0;
	else
		cc.bt = strstr(buf, "Powered: yes") ? 2 : 1;
	cc.dirty = true;
}

static void cc_show(void)
{
	if (!bar.out || !bar.width)
		return;
	vol_hide();
	cal_hide();
	cc_bluetooth();
	cc.bright = backlight();
	cc.until = now_ms() + 2 * VOL_LONG;
	int centre = bar.width - CC_W / 2 - 6, s = scale();
	for (int i = 0; i < nseg; i++)
		if (segs[i].control)
			centre = (segs[i].x0 + segs[i].x1) / 2 / s;
	int right = bar.width - centre - CC_W / 2;
	cc.surface = wl_compositor_create_surface(compositor);
	cc.layer = zwlr_layer_shell_v1_get_layer_surface(shell, cc.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "control");
	zwlr_layer_surface_v1_add_listener(cc.layer, &cc_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(cc.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(cc.layer, CC_W, cc_height());
	zwlr_layer_surface_v1_set_margin(cc.layer, 6, right < 6 ? 6 : right, 0, 0);
	wl_surface_commit(cc.surface);
}

/* The pointer, held down on a slider, is at x. The slider moves at once; the command runs
 * once per turn of the main loop (vol_apply, cc_apply). */
static void cc_drag(int x)
{
	int pct = (x - CC_X0) * 100 / (CC_X1 - CC_X0);
	pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
	if (cc.drag == CC_SOUND && pct != volume) {
		volume = vol_want = pct;
		dirty = cc.dirty = true;
	} else if (cc.drag == CC_DISPLAY && pct != cc.bright) {
		cc.bright = cc.bright_want = pct < 1 ? 1 : pct; /* never a black screen */
		cc.dirty = true;
	}
}

static void cc_apply(void)
{
	if (cc.bright_want < 0)
		return;
	char cmd[160];
	/* the backlight that was read, not the one brightnessctl would choose */
	snprintf(cmd, sizeof cmd, "brightnessctl -q %s%s set %d%% >/dev/null 2>&1",
		plain_name(cc.light) ? "-d " : "", plain_name(cc.light) ? cc.light : "", cc.bright_want);
	cc.bright_want = -1;
	if (system(cmd) != 0)
		cc.bright = backlight();
}

static void cc_click(int x, int y)
{
	bool icon;
	switch (cc_hit(x, y, &icon)) {
	case CC_WIFI:
		if (icon && wifi_present) {
			spawn(wifi_up() ? "wifi-menu off" : "wifi-menu on"); /* it tells the bar when it is done */
		} else {
			cc_hide();
			pick_open("wifi-menu");
		}
		break;
	case CC_BT:
		if (icon && cc.bt) {
			spawn(cc.bt == 2 ? "bt-menu off" : "bt-menu on"); /* it tells the bar when it is done: cc_bluetooth() */
		} else {
			cc_hide();
			pick_open("bt-menu");
		}
		break;
	case CC_DARK:
		spawn("theme-toggle"); /* it starts the bar again: the panel goes */
		break;
	case CC_DND:
		conf_set("dnd", conf_is("dnd", "on") ? NULL : "on");
		spawn("theme-toggle notify"); /* the bar stays: only mako reads it */
		break;
	case CC_NIGHT:
		conf_set("nightlight", conf_is("nightlight", "evening") || conf_is("nightlight", "always") ? NULL : "always");
		spawn("pkill -x wlsunset; exec night-light >/dev/null 2>&1");
		break;
	case CC_SETTINGS:
		cc_hide();
		spawn("vola-settings");
		return;
	case CC_DISPLAY:
		cc.drag = CC_DISPLAY;
		cc_drag(x);
		break;
	case CC_SOUND:
		if (icon) {
			set_volume("set-mute @DEFAULT_AUDIO_SINK@ toggle");
		} else {
			cc.drag = CC_SOUND;
			cc_drag(x);
		}
		break;
	}
	cc.dirty = true;
}

static void cc_toggle(void)
{
	if (cc.surface)
		cc_hide();
	else
		cc_show();
}

static void cc_tick(void)
{
	if (!cc.surface || cc.drag != CC_NONE)
		return;
	if (pointer_surface == cc.surface)
		cc.until = now_ms() + 1500;
	else if (now_ms() >= cc.until)
		cc_hide();
}

/* The text cut with "…" until it is no wider than the room (buffer pixels). */
static void cc_fit(char *out, size_t size, struct fcft_font *font, const char *text, int room)
{
	int n = 0;
	for (const char *p = text; *p; n++)
		utf8_next(&p);
	do
		truncate_chars(out, size, text, n);
	while (text_width(font, out) > room && n-- > 1);
}

static void cc_tile(struct buffer *b, int s, int i, const char *icon, const char *title, const char *sub, bool on)
{
	int x = (CC_PAD + i % 2 * (CC_TILE_W + CC_GAP)) * s, y = (CC_PAD + i / 2 * (CC_TILE_H + CC_GAP)) * s;
	int w = CC_TILE_W * s, h = CC_TILE_H * s, r = CC_ICON * s, ix = x + 10 * s, iy = y + (h - r) / 2;
	pixman_color_t off = alpha(cfg.muted, 38);
	char text[96];
	rounded(b, x, y, w, h, h / 2, &cfg.dock_edge);
	rounded(b, ix, iy, r, r, r / 2, on ? &cfg.accent : &off);
	draw_text(b->pix, font_icons, ix + (r - text_width(font_icons, icon)) / 2, iy, r, icon, on ? &cfg.on_accent : &cfg.text);
	int tx = ix + r + 9 * s, room = x + w - 12 * s - tx;
	cc_fit(text, sizeof text, font_bold, title, room);
	draw_text(b->pix, font_bold, tx, y + (sub ? 8 * s : 0), sub ? 18 * s : h, text, &cfg.text);
	if (sub) {
		cc_fit(text, sizeof text, font_ui, sub, room);
		draw_text(b->pix, font_ui, tx, y + 26 * s, 18 * s, text, &cfg.muted);
	}
}

static void cc_slider(struct buffer *b, int s, int top, const char *icon, const char *label, int pct, bool grey)
{
	int x = CC_PAD * s, y = top * s, w = (CC_W - 2 * CC_PAD) * s, h = CC_SLIDE_H * s;
	rounded(b, x, y, w, h, 18 * s, &cfg.dock_edge);
	draw_text(b->pix, font_bold, x + 16 * s, y + 6 * s, 20 * s, label, &cfg.text);
	draw_text(b->pix, font_icons, x + 15 * s, y + 28 * s, 22 * s, icon, grey ? &cfg.muted : &cfg.text);
	int x0 = CC_X0 * s, x1 = CC_X1 * s, t = VOL_TRACK * s, k = VOL_KNOB * s, cy = y + 39 * s;
	int at = x0 + (x1 - x0) * (pct > 100 ? 100 : pct) / 100;
	pixman_color_t track = alpha(cfg.muted, 38);
	rounded(b, x0 - t / 2, cy - t / 2, x1 - x0 + t, t, t / 2, &track);
	rounded(b, x0 - t / 2, cy - t / 2, at - x0 + t, t, t / 2, grey ? &cfg.muted : &cfg.accent);
	rounded(b, at - k / 2, cy - k / 2, k, k, k / 2, &cfg.muted);
	rounded(b, at - k / 2 + s, cy - k / 2 + s, k - 2 * s, k - 2 * s, k / 2 - s, &cfg.white);
}

/* Before draw_bar and draw_vol in the main loop: they clear the two marks read here. */
static void draw_cc(void)
{
	cc.dirty |= dirty || vol_dirty; /* the network or the volume was read again */
	if (!cc.surface || !cc.ready || !cc.dirty)
		return;
	int s = scale(), w = CC_W * s, h = cc_height() * s;
	struct buffer *b = buffer_get(cc.buffers, w, h);
	if (!b || !load_fonts(s))
		return;
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	rounded(b, 0, 0, w, h, 23 * s, &cfg.dock_edge);
	rounded(b, s, s, w - 2 * s, h - 2 * s, 22 * s, &cfg.menu_bg);
	bool up = wifi_up(), night = conf_is("nightlight", "evening") || conf_is("nightlight", "always");
	bool quiet = conf_is("dnd", "on"), dark = conf_is("mode", "dark");
	cc_tile(b, s, CC_WIFI, ssid[0] ? wifi_icons[wifi_level] : I_WIFI_OFF, "Wi-Fi",
		!wifi_present ? (wired ? "Cable" : "No adapter") : ssid[0] ? ssid : up ? "Not connected" : "Off", up);
	cc_tile(b, s, CC_BT, I_BLUETOOTH, "Bluetooth", bt_connected ? "Connected" : cc.bt == 2 ? "On" : cc.bt ? "Off" : "No adapter", cc.bt == 2);
	cc_tile(b, s, CC_DARK, I_DARK, "Dark Mode", dark ? "On" : "Off", dark);
	cc_tile(b, s, CC_DND, I_QUIET, "Do Not Disturb", quiet ? "On" : "Off", quiet);
	cc_tile(b, s, CC_NIGHT, I_NIGHT, "Night Light", night ? (conf_is("nightlight", "evening") ? "In the evening" : "On") : "Off", night);
	cc_tile(b, s, CC_SETTINGS, I_SETTINGS, "Settings", NULL, false);
	if (cc_slider_y(CC_DISPLAY) >= 0)
		cc_slider(b, s, cc_slider_y(CC_DISPLAY), I_BRIGHT, "Display", cc.bright, false);
	if (cc_slider_y(CC_SOUND) >= 0)
		cc_slider(b, s, cc_slider_y(CC_SOUND), muted ? I_MUTED : I_VOLUME, "Sound", volume, muted);
	show_buffer(cc.surface, b, s);
	cc.dirty = false;
}
