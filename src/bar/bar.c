/* vola-bar, the menu bar: its pieces and how they are drawn.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- the bar ---------------------------------------------------------------- */

static struct seg *add(const char *text, int font, const pixman_color_t *colour, int gap)
{
	if (nseg == MAXSEG)
		return &segs[MAXSEG - 1];
	struct seg *s = &segs[nseg++];
	memset(s, 0, sizeof *s);
	snprintf(s->text, sizeof s->text, "%s", text);
	s->font = font;
	s->colour = colour;
	s->gap = gap;
	s->group = group;
	s->title = -1;
	return s;
}

/* Fill segs[]; returns how many of them belong to the left side. */
static int build(void)
{
	char buf[80];
	nseg = group = 0;
	struct toplevel *w = active_window();
	add(I_VOLA, 1, &cfg.text, 20)->title = 0;
	group++;
	truncate_chars(buf, sizeof buf, w ? app_name(w) : "Desktop", 24);
	add(buf, 2, &cfg.text, 20)->title = 1;
	for (int i = 0; i < ntitles; i++) {
		group++;
		add(titles[i].label, 0, &cfg.text, 20)->title = 2 + i;
	}
	int left = nseg;

	group++;
	add(I_BLUETOOTH, 1, bt_connected ? &cfg.text : &cfg.muted, GAP)->cmd = "bt-menu";
	group++;
	if (wired)
		add(I_ETHERNET, 1, &cfg.text, GAP)->cmd = "wifi-menu";
	if (wifi_present)
		add(ssid[0] ? wifi_icons[wifi_level] : I_WIFI_OFF, 1, ssid[0] ? &cfg.text : &cfg.muted, GAP)->cmd = "wifi-menu";
	group++;
	if (volume >= 0)
		add(muted ? I_MUTED : I_VOLUME, 1, muted ? &cfg.muted : &cfg.text, GAP)->volume = true;
	group++;
	if (battery >= 0) {
		snprintf(buf, sizeof buf, "%d%%", battery);
		if (cfg.battery_percent[0] != '0') /* the "Battery percentage" setting; a file without the line shows it */
			add(buf, 0, battery <= 10 ? &cfg.critical : battery <= 20 ? &cfg.warn : &cfg.text, 5);
		add(charging ? I_CHARGING : battery_icons[battery / 10], 1, &cfg.text, GAP);
	}
	group++;
	add(I_CONTROL, 1, &cfg.text, GAP)->control = true;
	group++;
	time_t now = time(NULL);
	struct tm *tm = localtime(&now);
	char date[40], clock[40];
	strftime(date, sizeof date, cfg.date, tm);
	strftime(clock, sizeof clock, cfg.time, tm);
	snprintf(buf, sizeof buf, "%s%s%s", date, date[0] ? "  " : "", clock);
	for (char *p = buf; (p = strstr(p, "   "));) /* "%e" pads a day below ten */
		memmove(p, p + 1, strlen(p));
	add(buf, 0, &cfg.text, 0)->clock = true;
	return left;
}

static struct fcft_font *font_of(const struct seg *s)
{
	return s->font == 1 ? font_icons : s->font == 2 ? font_bold : font_ui;
}

static bool seg_acts(const struct seg *s)
{
	return s->cmd || s->volume || s->clock || s->control || s->title >= 0;
}

/* The item with an action at this x (buffer pixels), as its group number; -1 for none. */
static int group_at(int x)
{
	int s = scale();
	for (int i = 0; i < nseg; i++)
		if (x >= segs[i].x0 - 8 * s && x < segs[i].x1 + 8 * s && seg_acts(&segs[i]))
			return segs[i].group;
	return -1;
}

/* The menu title at this x (logical pixels): 0 Vola, 1 the application, 2 and up; -1 for none. */
static int title_at(int x)
{
	int g = group_at(x * scale());
	for (int i = 0; i < nseg; i++)
		if (segs[i].group == g && segs[i].title >= 0)
			return segs[i].title;
	return -1;
}

static void draw_bar(void)
{
	if (!dirty || !bar.surface || !bar.width)
		return;
	int s = scale();
	if (!load_fonts(s))
		die("a font from bar.conf cannot be loaded");
	int w = bar.width * s, h = HEIGHT * s;
	struct buffer *b = buffer_get(bar.buffers, w, h);
	if (!b)
		return; /* stays dirty; drawn when a buffer comes back */

	int left = build();
	int widths[MAXSEG], right_width = 0;
	for (int i = 0; i < nseg; i++) {
		widths[i] = i ? text_width(font_of(&segs[i]), segs[i].text) : MOON * s;
		if (i >= left)
			right_width += widths[i] + (i < nseg - 1 ? segs[i].gap * s : 0);
	}
	int right_start = w - MARGIN * s - right_width;
	int x = MARGIN * s;
	for (int i = 0; i < nseg; i++) {
		if (i == left)
			x = right_start;
		segs[i].x0 = x;
		segs[i].x1 = x + widths[i];
		x = segs[i].x1 + segs[i].gap * s;
		/* A menu title that would run into the right side is left out. */
		if (i < left && i > 1 && segs[i].x1 + 16 * s > right_start) {
			segs[i].x0 = segs[i].x1 = -100 * s;
			segs[i].title = -1;
		}
	}

	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &cfg.bar_bg);
	/* The item under the pointer, and the title of the open menu, get a tile behind them. */
	bar.hover = pointer_surface == bar.surface ? group_at(pointer_x * s) : -1;
	for (int i = 0; i < nseg; i++) {
		bool lit = (bar.hover >= 0 && segs[i].group == bar.hover) || (menu.open && segs[i].title >= 0 && segs[i].title == menu.title);
		if (!lit || segs[i].x1 < 0)
			continue;
		int x0 = segs[i].x0, x1 = segs[i].x1;
		for (int j = i + 1; j < nseg && segs[j].group == segs[i].group; j++, i++)
			x1 = segs[j].x1;
		rounded(b, x0 - 8 * s, 3 * s, x1 - x0 + 16 * s, h - 6 * s, 5 * s, &cfg.dock_edge);
	}
	for (int i = 0; i < nseg; i++)
		if (segs[i].x1 >= 0)
			draw_text(b->pix, font_of(&segs[i]), segs[i].x0, 0, h, segs[i].text, segs[i].colour);
	moon(b, segs[0].x0, (h - MOON * s) / 2, MOON * s, segs[0].colour);

	/* For tests: where each item is, in logical pixels, so a script can point at it. */
	const char *dump = getenv("VOLA_BAR_DUMP");
	FILE *f = dump ? fopen(dump, "w") : NULL;
	if (f) {
		for (int i = 0; i < nseg; i++)
			fprintf(f, "bar %d %d %s\n", segs[i].x0 / s, segs[i].x1 / s, segs[i].font == 1 ? "icon" : segs[i].text);
		for (int i = 0; i < dock.nshown; i++)
			fprintf(f, "dock %d %d %s\n", dock.apps[dock.shown[i]].x, dock.width, dock.apps[dock.shown[i]].id);
		for (int d = 0; d < menu.depth; d++)
			for (int i = 0; i < menu.level[d].n; i++)
				fprintf(f, "menu %d %d %d %d %d %s\n", d, menu.level[d].x, menu.level[d].y, menu.level[d].w, i,
					menu.level[d].items[i].separator ? "-" : menu.level[d].items[i].label);
		fclose(f);
	}
	show_buffer(bar.surface, b, s);
	dirty = false;
}
