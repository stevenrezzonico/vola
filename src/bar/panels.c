/* vola-bar, the volume panel and the calendar.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- the volume panel -------------------------------------------------------
 * A small panel under the bar's volume icon: the icon (a click mutes) and a slider.
 * A click on the bar's icon opens it; the volume keys and the wheel show it for a moment. */

enum { VOL_W = 236, VOL_H = 40, VOL_ICON = 40, VOL_END = 18, VOL_TRACK = 6, VOL_KNOB = 16, VOL_SHORT = 1600, VOL_LONG = 5000 };
static struct {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	bool ready, dirty, drag;
	int64_t until; /* when it goes, unless the pointer is on it */
} vol;

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void vol_hide(void)
{
	if (vol.layer)
		zwlr_layer_surface_v1_destroy(vol.layer);
	if (vol.surface)
		wl_surface_destroy(vol.surface);
	if (pointer_surface == vol.surface)
		pointer_surface = NULL;
	buffer_free(&vol.buffers[0]);
	buffer_free(&vol.buffers[1]);
	vol.layer = NULL, vol.surface = NULL;
	vol.ready = vol.drag = false;
}

static void vol_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	vol.ready = vol.dirty = true;
}
static void vol_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	vol_hide();
}
static const struct zwlr_layer_surface_v1_listener vol_listener = {vol_configure, vol_closed};

static void cal_hide(void);
static void cc_hide(void);
static bool cc_open(void);
/* Show it for so many milliseconds more, under the bar's volume icon. */
static void vol_show(int ms)
{
	if (volume < 0 || !bar.out || !bar.width || cc_open()) /* the control centre has the slider too */
		return;
	vol.until = now_ms() + ms;
	vol.dirty = true;
	if (vol.surface)
		return;
	cal_hide(); /* the two would lie on each other */
	int centre = bar.width - VOL_W / 2 - 6, s = scale();
	for (int i = 0; i < nseg; i++)
		if (segs[i].volume)
			centre = (segs[i].x0 + segs[i].x1) / 2 / s;
	int right = bar.width - centre - VOL_W / 2;
	vol.surface = wl_compositor_create_surface(compositor);
	vol.layer = zwlr_layer_shell_v1_get_layer_surface(shell, vol.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "volume");
	zwlr_layer_surface_v1_add_listener(vol.layer, &vol_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(vol.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(vol.layer, VOL_W, VOL_H);
	zwlr_layer_surface_v1_set_margin(vol.layer, 6, right < 6 ? 6 : right, 0, 0);
	wl_surface_commit(vol.surface);
}

/* The slider's ends, in logical pixels from the panel's left. */
static int vol_x0(void) { return VOL_ICON + VOL_KNOB / 2; }
static int vol_x1(void) { return VOL_W - VOL_END - VOL_KNOB / 2; }

/* The pointer, held down, is at x: the volume follows. The slider moves at once; wpctl runs
 * once per turn of the main loop (vol_apply), however many motions came in it. */
static int vol_want = -1;
static void vol_drag(int x)
{
	int pct = (x - vol_x0()) * 100 / (vol_x1() - vol_x0());
	pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
	if (pct == volume)
		return;
	volume = vol_want = pct;
	dirty = vol.dirty = true;
}
static void vol_apply(void)
{
	if (vol_want < 0)
		return;
	char cmd[80];
	snprintf(cmd, sizeof cmd, "wpctl set-volume @DEFAULT_AUDIO_SINK@ %d%% >/dev/null 2>&1", vol_want);
	vol_want = -1;
	if (system(cmd) != 0)
		update_volume(); /* it did not take: show what is */
}

/* Called on every turn of the main loop: the panel goes when its time is over. */
static void vol_tick(void)
{
	if (!vol.surface || vol.drag)
		return;
	if (pointer_surface == vol.surface)
		vol.until = now_ms() + 800; /* it stays under the pointer, and a little longer */
	else if (now_ms() >= vol.until)
		vol_hide();
}

static void draw_vol(void)
{
	vol.dirty |= vol_dirty;
	vol_dirty = false;
	if (!vol.surface || !vol.ready || !vol.dirty)
		return;
	int s = scale(), w = VOL_W * s, h = VOL_H * s;
	struct buffer *b = buffer_get(vol.buffers, w, h);
	if (!b || !load_fonts(s))
		return;
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	rounded(b, 0, 0, w, h, 11 * s, &cfg.dock_edge);
	rounded(b, s, s, w - 2 * s, h - 2 * s, 10 * s, &cfg.menu_bg);
	const char *icon = muted ? I_MUTED : I_VOLUME;
	draw_text(b->pix, font_icons, (VOL_ICON * s - text_width(font_icons, icon)) / 2 + 2 * s, 0, h, icon, muted ? &cfg.muted : &cfg.text);
	int x0 = vol_x0() * s, x1 = vol_x1() * s, t = VOL_TRACK * s, k = VOL_KNOB * s;
	int at = x0 + (x1 - x0) * (volume > 100 ? 100 : volume) / 100;
	rounded(b, x0 - t / 2, (h - t) / 2, x1 - x0 + t, t, t / 2, &cfg.dock_edge);
	rounded(b, x0 - t / 2, (h - t) / 2, at - x0 + t, t, t / 2, muted ? &cfg.muted : &cfg.accent);
	rounded(b, at - k / 2, (h - k) / 2, k, k, k / 2, &cfg.muted);
	rounded(b, at - k / 2 + s, (h - k) / 2 + s, k - 2 * s, k - 2 * s, k / 2 - s, &cfg.white);
	show_buffer(vol.surface, b, s);
	vol.dirty = false;
}

/* --- the calendar -----------------------------------------------------------
 * A month under the bar's date and time. A click there opens and closes it; "<" and ">"
 * in its head go a month back and on, a click on the month's name comes back to this
 * month. It goes after a while, as the volume panel does. */

enum { CAL_CELL = 32, CAL_ROW = 28, CAL_PAD = 12, CAL_HEAD = 34, CAL_NAMES = 22,
	CAL_W = 7 * CAL_CELL + 2 * CAL_PAD, CAL_H = 2 * CAL_PAD + CAL_HEAD + CAL_NAMES + 6 * CAL_ROW };
static struct {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	bool ready, dirty;
	int64_t until;
	int month; /* months from this one */
} cal;

/* The month that is "months" after the one of *now: its first day into *first, and how
 * many cells stand before it in a week that starts on Monday, or on Sunday. Returns its days. */
static int cal_month(const struct tm *now, int months, bool sunday, struct tm *first, int *before)
{
	static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	*first = *now;
	first->tm_mday = 1;
	first->tm_mon += months;
	first->tm_hour = 12; /* no change of the clocks moves noon to another day */
	first->tm_isdst = -1;
	mktime(first);
	int year = first->tm_year + 1900;
	*before = (first->tm_wday + (sunday ? 0 : 6)) % 7;
	return first->tm_mon == 1 && year % 4 == 0 && (year % 100 || year % 400 == 0) ? 29 : days[first->tm_mon];
}

/* A week starts on Sunday where the date is written with the month first. */
static bool cal_sunday(void)
{
	return !strncmp(cfg.date, "%a %b", 5) || !strncmp(cfg.date, "%m", 2);
}

static void cal_hide(void)
{
	if (cal.layer)
		zwlr_layer_surface_v1_destroy(cal.layer);
	if (cal.surface)
		wl_surface_destroy(cal.surface);
	if (pointer_surface == cal.surface)
		pointer_surface = NULL;
	buffer_free(&cal.buffers[0]);
	buffer_free(&cal.buffers[1]);
	cal.layer = NULL, cal.surface = NULL;
	cal.ready = false;
}

static void cal_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	cal.ready = cal.dirty = true;
}
static void cal_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	cal_hide();
}
static const struct zwlr_layer_surface_v1_listener cal_listener = {cal_configure, cal_closed};

static void cal_show(void)
{
	if (!bar.out || !bar.width)
		return;
	vol_hide();
	cc_hide();
	cal.until = now_ms() + 2 * VOL_LONG;
	cal.month = 0;
	cal.surface = wl_compositor_create_surface(compositor);
	cal.layer = zwlr_layer_shell_v1_get_layer_surface(shell, cal.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "calendar");
	zwlr_layer_surface_v1_add_listener(cal.layer, &cal_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(cal.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(cal.layer, CAL_W, CAL_H);
	zwlr_layer_surface_v1_set_margin(cal.layer, 6, 6, 0, 0);
	wl_surface_commit(cal.surface);
}

/* A click in the panel, in logical pixels: only its head does something. */
static void cal_click(int x, int y)
{
	if (y < CAL_PAD + CAL_HEAD)
		cal.month = x < CAL_W - CAL_PAD - 2 * CAL_CELL ? 0 : cal.month + (x < CAL_W - CAL_PAD - CAL_CELL ? -1 : 1);
	cal.dirty = true;
}

static void cal_tick(void)
{
	if (!cal.surface)
		return;
	if (pointer_surface == cal.surface)
		cal.until = now_ms() + 800;
	else if (now_ms() >= cal.until)
		cal_hide();
}

static void draw_cal(void)
{
	if (!cal.surface || !cal.ready || !cal.dirty)
		return;
	int s = scale(), w = CAL_W * s, h = CAL_H * s;
	struct buffer *b = buffer_get(cal.buffers, w, h);
	if (!b || !load_fonts(s))
		return;
	time_t t = time(NULL);
	struct tm today = *localtime(&t), first;
	bool sunday = cal_sunday();
	int before, days = cal_month(&today, cal.month, sunday, &first, &before);
	char text[40];
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	rounded(b, 0, 0, w, h, 11 * s, &cfg.dock_edge);
	rounded(b, s, s, w - 2 * s, h - 2 * s, 10 * s, &cfg.menu_bg);
	strftime(text, sizeof text, "%B %Y", &first);
	draw_text(b->pix, font_bold, (CAL_PAD + 6) * s, CAL_PAD * s, CAL_HEAD * s, text, &cfg.text);
	for (int i = 0; i < 2; i++) {
		const char *arrow = i ? ">" : "<";
		int x = (CAL_W - CAL_PAD - (2 - i) * CAL_CELL) * s;
		draw_text(b->pix, font_ui, x + (CAL_CELL * s - text_width(font_ui, arrow)) / 2, CAL_PAD * s, CAL_HEAD * s, arrow, &cfg.text);
	}
	for (int i = 0; i < 7; i++) {
		const char *name = &"Su\0Mo\0Tu\0We\0Th\0Fr\0Sa"[(i + (sunday ? 0 : 1)) % 7 * 3];
		int x = (CAL_PAD + i * CAL_CELL) * s;
		draw_text(b->pix, font_ui, x + (CAL_CELL * s - text_width(font_ui, name)) / 2, (CAL_PAD + CAL_HEAD) * s, CAL_NAMES * s, name, &cfg.muted);
	}
	for (int d = 1; d <= days; d++) {
		int cell = before + d - 1, x = (CAL_PAD + cell % 7 * CAL_CELL) * s;
		int y = (CAL_PAD + CAL_HEAD + CAL_NAMES + cell / 7 * CAL_ROW) * s, r = (CAL_ROW - 4) * s;
		bool is_today = !cal.month && d == today.tm_mday;
		if (is_today)
			rounded(b, x + (CAL_CELL * s - r) / 2, y + 2 * s, r, r, r / 2, &cfg.accent);
		snprintf(text, sizeof text, "%d", d);
		draw_text(b->pix, font_ui, x + (CAL_CELL * s - text_width(font_ui, text)) / 2, y, CAL_ROW * s, text, is_today ? &cfg.on_accent : &cfg.text);
	}
	show_buffer(cal.surface, b, s);
	cal.dirty = false;
}
