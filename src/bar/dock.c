/* vola-bar, the dock: its applications and their pictures, the pins, drawing, hiding, the Trash.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- the dock's applications ----------------------------------------------- */

static uint32_t *load_png(FILE *f, int *w, int *h);

static struct app *app_find(const char *id)
{
	for (int i = 0; i < dock.napps; i++)
		if (!strcmp(dock.apps[i].id, id))
			return &dock.apps[i];
	return NULL;
}

/* A new entry, known only by its id until apps_lookup() fills it; NULL if the table is full. */
static struct app *app_add(const char *id)
{
	if (dock.napps == MAXDOCK || !id[0])
		return NULL;
	struct app *a = &dock.apps[dock.napps++];
	memset(a, 0, sizeof *a);
	snprintf(a->id, sizeof a->id, "%s", id);
	snprintf(a->name, sizeof a->name, "%s", id);
	snprintf(a->exec, sizeof a->exec, "%s", plain_name(id) ? id : "");
	return a;
}

/* The pixels of a square PNG file, premultiplied as pixman wants them; NULL if it is none.
 * Free the result. */
static uint32_t *png_square(const char *path, int *size)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	int w = 0, h = 0;
	uint32_t *pixels = load_png(f, &w, &h);
	fclose(f);
	if (!pixels || w < 1 || w != h) {
		free(pixels);
		return NULL;
	}
	for (int i = 0; i < w * h; i++) {
		uint32_t p = pixels[i], al = p >> 24;
		pixels[i] = al << 24 | ((p >> 16 & 255) * al / 255) << 16 | ((p >> 8 & 255) * al / 255) << 8 | (p & 255) * al / 255;
	}
	*size = w;
	return pixels;
}

/* The icon as vola-apps drew it: a square PNG. */
static void app_icon(struct app *a, const char *path)
{
	int w = 0;
	uint32_t *pixels = png_square(path, &w);
	if (!pixels)
		return;
	if (a->icon) {
		pixman_image_unref(a->icon);
		free(a->pixels);
	}
	a->pixels = pixels;
	a->icon = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, w, w, pixels, w * 4);
	pixman_image_set_filter(a->icon, PIXMAN_FILTER_BILINEAR, NULL, 0);
}

/* Name, command and icon of applications, by their ids (plain names, blanks between):
 * vola-apps reads the .desktop files and draws the icons, since it may link librsvg and
 * this process must not. One short run at the start, and one for each application that
 * shows up later; the pictures stay in ~/.cache/vola/dock. */
static void apps_lookup(const char *ids)
{
	char cmd[1200], line[900];
	snprintf(cmd, sizeof cmd, "vola-apps --dock %d %s 2>/dev/null", cfg.dock_icon * scale(), ids);
	FILE *f = popen(cmd, "r");
	if (!f)
		return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		char *field[4] = {line, NULL, NULL, NULL};
		for (int i = 1; i < 4 && field[i - 1]; i++) {
			field[i] = strchr(field[i - 1], '\t');
			if (field[i])
				*field[i]++ = 0;
		}
		struct app *a = app_find(field[0]);
		if (!a || !field[3])
			continue;
		snprintf(a->name, sizeof a->name, "%s", field[1]);
		snprintf(a->exec, sizeof a->exec, "%s", field[2]);
		if (field[3][0])
			app_icon(a, field[3]);
	}
	pclose(f);
}

/* The name to show for a window's application: from its .desktop file when the dock
 * knows it, else its id, else its title. */
static const char *app_name(const struct toplevel *w)
{
	struct app *a = app_find(w->app);
	return a ? a->name : w->app[0] ? w->app : w->title;
}

/* The applications kept in the dock: one id per line in the file "dock" beside bar.conf.
 * Without the file, a first set. The grid of all applications is always the first icon. */
static void pins_load(void)
{
	static const char *const first[] = {"vola-files", "firefox", "foot", "org.xfce.mousepad", "vola-settings"};
	char path[600], line[128], ids[1024] = "vola-apps";
	struct app *a = app_add("vola-apps");
	if (a)
		a->pinned = true;
	snprintf(path, sizeof path, "%sdock", cfg.dir);
	FILE *f = fopen(path, "r");
	for (size_t i = 0; f ? fgets(line, sizeof line, f) != NULL : i < sizeof first / sizeof first[0]; i++) {
		if (f)
			line[strcspn(line, "\n")] = 0;
		else
			strcpy(line, first[i]);
		if (!strcmp(line, "pcmanfm")) /* the file manager up to 13 December 2026 */
			strcpy(line, "vola-files");
		if (!plain_name(line) || app_find(line) || !(a = app_add(line)))
			continue;
		a->pinned = true;
		if (strlen(ids) + strlen(line) + 2 < sizeof ids)
			strcat(strcat(ids, " "), line);
	}
	if (f)
		fclose(f);
	/* The Trash and its picture when full: vola-apps knows the two names. */
	if ((a = app_add("vola-trash")) && app_add("vola-trash-full") && strlen(ids) + 32 < sizeof ids) {
		dock.trash = (int)(a - dock.apps);
		strcat(ids, " vola-trash vola-trash-full");
	}
	apps_lookup(ids);
}

static void pins_save(void)
{
	char path[600];
	snprintf(path, sizeof path, "%sdock", cfg.dir);
	FILE *f = fopen(path, "w");
	if (!f)
		return;
	for (int i = 1; i < dock.napps; i++)
		if (dock.apps[i].pinned)
			fprintf(f, "%s\n", dock.apps[i].id);
	fclose(f);
}

/* --- the dock -------------------------------------------------------------- */

static int dock_panel_h(void) { return DOCK_PAD + cfg.dock_icon + DOCK_DOT; }
static int dock_h(void) { return DOCK_LABEL + dock_panel_h() + DOCK_EDGE; }
/* The dock's surface is wider than its panel by this much on each side, so that the name
 * over the first or last icon has room. */
enum { DOCK_SIDE = 70 };

/* What the dock shows, in order: the kept applications, then the other running ones in
 * the order they were opened. Asks the compositor for another width when that changes. */
static void dock_build(void)
{
	int n = 0;
	for (int i = 0; i < dock.napps; i++)
		if (dock.apps[i].pinned)
			dock.shown[n++] = i;
	for (struct toplevel *t = toplevels; t; t = t->next) {
		if (n >= MAXDOCK - 1)
			break;
		struct app *a = app_find(t->app);
		if (!a && (a = app_add(t->app)) && plain_name(t->app))
			apps_lookup(t->app);
		bool there = !a;
		for (int i = 0; i < n && !there; i++)
			there = &dock.apps[dock.shown[i]] == a;
		if (!there)
			dock.shown[n++] = (int)(a - dock.apps);
	}
	int sep = 0;
	if (dock.trash >= 0 && n < MAXDOCK) { /* last, after a line */
		dock.shown[n++] = dock.trash + dock.full;
		sep = DOCK_SEP;
	}
	dock.nshown = n;
	for (int i = 0; i < n; i++)
		dock.apps[dock.shown[i]].x = DOCK_SIDE + DOCK_PAD + i * (cfg.dock_icon + DOCK_GAP) + (i == n - 1 ? sep : 0);
	dock.sep_x = sep ? dock.apps[dock.shown[n - 1]].x - (DOCK_GAP + DOCK_SEP) / 2 : -1;
	int w = 2 * DOCK_SIDE + 2 * DOCK_PAD + n * cfg.dock_icon + (n - 1) * DOCK_GAP + sep;
	if (dock.layer && w != dock.asked) {
		dock.asked = w;
		zwlr_layer_surface_v1_set_size(dock.layer, (uint32_t)w, (uint32_t)dock_h());
		wl_surface_commit(dock.surface);
	}
	if (dock.hover >= n)
		dock.hover = -1;
	dock.dirty = true;
}

static int64_t now_ms(void);

/* An application started from the dock shows it until its window is there, ten seconds at
 * most: its dot blinks. The loop wakes for this only meanwhile. */
static bool dock_starting(void)
{
	bool any = false;
	for (int i = 0; i < dock.nshown; i++) {
		struct app *a = &dock.apps[dock.shown[i]];
		if (a->started && (window_of(a->id) || now_ms() - a->started > 10000))
			a->started = 0;
		any |= a->started != 0;
	}
	return any;
}

/* An icon the user may move: one kept in the dock, but not the grid of applications. */
static bool dock_movable(int i)
{
	return i > 0 && i < dock.nshown && dock.apps[dock.shown[i]].pinned;
}

/* The left button is held on an icon and the pointer moves: past a few pixels the icon
 * follows it, one place at a time, changing places with its neighbour. */
static void dock_build(void);
static void dock_drag(int x)
{
	if (!dock_movable(dock.press))
		return;
	if (abs(x - dock.press_x) > 8)
		dock.dragged = true;
	if (!dock.dragged)
		return;
	for (;;) {
		struct app *a = &dock.apps[dock.shown[dock.press]];
		int to = x < a->x - DOCK_GAP / 2 ? dock.press - 1 : x > a->x + cfg.dock_icon + DOCK_GAP / 2 ? dock.press + 1 : dock.press;
		if (to == dock.press || !dock_movable(to))
			break;
		struct app *b = &dock.apps[dock.shown[to]], tmp = *a;
		*a = *b;
		*b = tmp;
		dock.press = to;
		dock_build();
	}
}

/* The icon at this place of the dock's surface, as an index into shown[]; -1 for none. */
static int dock_at(int x, int y)
{
	if (y < DOCK_LABEL)
		return -1;
	for (int i = 0; i < dock.nshown; i++) {
		int x0 = dock.apps[dock.shown[i]].x;
		if (x >= x0 - DOCK_GAP / 2 && x < x0 + cfg.dock_icon + DOCK_GAP / 2 + 1)
			return i;
	}
	return -1;
}

static void draw_dock(void)
{
	if (!dock.dirty || !dock.surface || !dock.width || dock.width != dock.asked)
		return;
	int s = scale();
	if (!load_fonts(s))
		die("a font from bar.conf cannot be loaded");
	int w = dock.width * s, h = dock_h() * s, icon = cfg.dock_icon * s;
	struct buffer *b = buffer_get(dock.buffers, w, h);
	if (!b)
		return; /* stays dirty; drawn when a buffer comes back */
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	if (dock.slide >= dock_h()) { /* out of sight: the strip along the screen's edge waits for the pointer */
		struct wl_region *edge = wl_compositor_create_region(compositor);
		wl_surface_set_input_region(dock.surface, edge);
		wl_region_destroy(edge);
		show_buffer(dock.surface, b, s);
		dock.dirty = false;
		return;
	}
	int px = DOCK_SIDE * s, py = (DOCK_LABEL + dock.slide) * s, pw = w - 2 * DOCK_SIDE * s, ph = dock_panel_h() * s;
	rounded(b, px, py, pw, ph, 16 * s, &cfg.dock_edge);
	rounded(b, px + s, py + s, pw - 2 * s, ph - 2 * s, 15 * s, &cfg.dock_bg);
	for (int i = 0; i < dock.nshown; i++) {
		struct app *a = &dock.apps[dock.shown[i]];
		int x = a->x * s, y = py + DOCK_PAD * s;
		if (i == dock.press) /* held down: a tile behind it */
			rounded(b, x - 3 * s, y - 3 * s, icon + 6 * s, icon + 6 * s, 12 * s, &cfg.dock_edge);
		if (a->icon) {
			pixman_transform_t t;
			pixman_transform_init_scale(&t, pixman_double_to_fixed((double)pixman_image_get_width(a->icon) / icon),
				pixman_double_to_fixed((double)pixman_image_get_height(a->icon) / icon));
			pixman_image_set_transform(a->icon, &t);
			pixman_image_composite32(PIXMAN_OP_OVER, a->icon, NULL, b->pix, 0, 0, 0, 0, x, y, icon, icon);
		} else { /* no icon in the theme: a tile with the first letter */
			char letter[8] = "";
			const char *p = a->name;
			utf8_next(&p);
			snprintf(letter, sizeof letter, "%.*s", (int)(p - a->name), a->name);
			rounded(b, x + 2 * s, y + 2 * s, icon - 4 * s, icon - 4 * s, 10 * s, &cfg.border);
			draw_text(b->pix, font_bold, x + (icon - text_width(font_bold, letter)) / 2, y, icon, letter, &cfg.text);
		}
		if (window_of(a->id) || (a->started && now_ms() / 300 % 2 == 0)) /* running, or starting: it blinks */
			rounded(b, x + icon / 2 - 2 * s, y + icon + 2 * s, 4 * s, 4 * s, 2 * s, &cfg.text);
	}
	if (dock.sep_x >= 0)
		fill(b, PIXMAN_OP_OVER, dock.sep_x * s, py + (DOCK_PAD + 6) * s, s, icon - 12 * s, &cfg.dock_edge);
	if (dock.hover >= 0 && !menu.open && !dock.slide) { /* the name of the icon under the pointer, above it */
		struct app *a = &dock.apps[dock.shown[dock.hover]];
		int tw = text_width(font_ui, a->name), lw = tw + 24 * s, lh = 26 * s;
		int lx = a->x * s + icon / 2 - lw / 2;
		lx = lx < 0 ? 0 : lx + lw > w ? w - lw : lx;
		if (lw <= w) {
			rounded(b, lx, 2 * s, lw, lh, 7 * s, &cfg.dock_edge);
			rounded(b, lx + s, 3 * s, lw - 2 * s, lh - 2 * s, 6 * s, &cfg.menu_bg);
			draw_text(b->pix, font_ui, lx + 12 * s, 2 * s, lh, a->name, &cfg.text);
		}
	}
	/* Clicks above the panel, where the names are shown, belong to the windows there. */
	struct wl_region *panel = wl_compositor_create_region(compositor);
	wl_region_add(panel, DOCK_SIDE, DOCK_LABEL + dock.slide, dock.width - 2 * DOCK_SIDE, dock_panel_h() + DOCK_EDGE);
	wl_surface_set_input_region(dock.surface, panel);
	wl_region_destroy(panel);
	show_buffer(dock.surface, b, s);
	dock.dirty = false;
}

/* A hiding dock comes up and goes down in about a fifth of a second. The loop wakes
 * for this only while the dock is on its way. */
static bool dock_hides(void)
{
	if (cfg.hide != 2)
		return cfg.hide;
	for (struct toplevel *t = toplevels; t; t = t->next)
		if (t->maximized && !t->minimized)
			return true;
	return false; /* an empty desktop, or small windows only: the dock is in sight */
}
static bool dock_sliding(void)
{
	return dock.surface && dock.slide != (dock_hides() && !dock.up ? dock_h() : 0);
}
static void dock_slide(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	int64_t now = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
	if (dock_sliding()) {
		int to = dock_hides() && !dock.up ? dock_h() : 0, step = (int)((now - dock.slid) * dock_h() / 180);
		if (now - dock.slid > 60)
			step = 4; /* the first step after a rest */
		if (step < 1)
			return; /* too soon: keep the time, so that small waits add up */
		dock.slide = dock.slide < to ? (dock.slide + step > to ? to : dock.slide + step) : (dock.slide - step < to ? to : dock.slide - step);
		dock.dirty = true;
	}
	dock.slid = now;
}

/* Is something in the Trash? Looked at when the folder changes; the watch is set again
 * each time, since Empty Trash removes the folder and makes a new one. */
static void trash_look(void)
{
	const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	char path[600];
	if (data && data[0])
		snprintf(path, sizeof path, "%s/Trash", data);
	else
		snprintf(path, sizeof path, "%s/.local/share/Trash", home ? home : "");
	strcat(path, "/files");
	for (char *p = path + 1; (p = strchr(p, '/')); p++) { /* on a new home the folder is not there yet, and a watch needs it */
		*p = 0;
		mkdir(path, 0700);
		*p = '/';
	}
	mkdir(path, 0700);
	*strrchr(path, '/') = 0;
	if (menu_watch >= 0)
		inotify_add_watch(menu_watch, path, IN_CREATE | IN_MOVED_TO | IN_DELETE);
	strcat(path, "/files");
	if (menu_watch >= 0)
		inotify_add_watch(menu_watch, path, IN_CREATE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM);
	bool full = false;
	DIR *d = opendir(path);
	for (struct dirent *e; d && !full && (e = readdir(d));)
		full = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
	if (d)
		closedir(d);
	if (full != dock.full) {
		dock.full = full;
		if (dock.napps)
			dock_build();
	}
}
