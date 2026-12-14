/* vola-bar, menus: the lines, their place, drawing, what a line does.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- menus ------------------------------------------------------------------ */

static struct item *item_add(struct level *l, const char *label, enum act act)
{
	static struct item spare;
	struct item *it = l->n < MAXITEM ? &l->items[l->n++] : &spare;
	memset(it, 0, sizeof *it);
	snprintf(it->label, sizeof it->label, "%s", label);
	it->act = act;
	it->enabled = true;
	return it;
}
static void item_run(struct level *l, const char *label, const char *cmd)
{
	struct item *it = item_add(l, label, ACT_RUN);
	snprintf(it->arg, sizeof it->arg, "%s", cmd);
}
static void item_sep(struct level *l)
{
	if (l->n && !l->items[l->n - 1].separator)
		item_add(l, "", ACT_NONE)->separator = true;
}
/* The windows of w's application, the focused one ticked. */
static void item_windows(struct level *l, struct toplevel *w)
{
	for (struct toplevel *u = toplevels; u; u = u->next) {
		if (!same_app(u, w))
			continue;
		char title[96];
		truncate_chars(title, sizeof title, u->title[0] ? u->title : u->app, 44);
		struct item *it = item_add(l, title, ACT_SHOW);
		it->win = u;
		it->checked = u->active;
	}
}

/* Fill the menu of a bar title: 0 Vola, 1 the application, 2 and up the titles after it. */
static void menu_fill(int title, struct level *l)
{
	struct toplevel *w = active_window();
	struct item *it;
	char label[96];
	l->n = 0;
	if (title == 0) {
		item_run(l, "About This Computer", "vola-settings About");
		item_sep(l);
		item_run(l, "System Settings…", "vola-settings");
		item_run(l, "Applications…", cfg.launcher);
		item_sep(l);
		/* The same command as Super+L in wm.conf. */
		item_run(l, "Lock Screen", "swaylock -f && wlopm --off \\* && sleep 1 && wlopm --on \\*");
		snprintf(l->items[l->n - 1].shortcut, sizeof l->items[0].shortcut, "Super+L");
		item_run(l, "Sleep", "doas zzz");
		item_run(l, "Restart…", "session-end restart");
		item_run(l, "Shut Down…", "session-end shutdown");
		item_sep(l);
		item_run(l, "Log Out…", "session-end logout");
	} else if (title >= 2 && titles_dbus) {
		menu_tell(titles[title - 2].id, false);
		l->n = layout_fetch(titles[title - 2].id, l->items);
	} else if (!w) { /* the desktop */
		item_run(l, "New Files Window", "vola-files");
		item_run(l, "New Terminal Window", "foot");
	} else if (title == 1) {
		it = item_add(l, "New Window", ACT_NEW);
		snprintf(it->arg, sizeof it->arg, "%s", w->app);
		item_sep(l);
		snprintf(label, sizeof label, "Hide %.60s", app_name(w));
		item_add(l, label, ACT_HIDE)->win = w;
		item_sep(l);
		snprintf(label, sizeof label, "Quit %.60s", app_name(w));
		item_add(l, label, ACT_CLOSE_ALL)->win = w;
	} else if (title == 2) { /* File */
		it = item_add(l, "New Window", ACT_NEW);
		snprintf(it->arg, sizeof it->arg, "%s", w->app);
		item_sep(l);
		it = item_add(l, "Close Window", ACT_CLOSE);
		it->win = w;
		strcpy(it->shortcut, "Super+Q");
	} else { /* Window */
		it = item_add(l, "Minimize", ACT_MINIMIZE);
		it->win = w;
		strcpy(it->shortcut, "Super+Down");
		it = item_add(l, w->maximized ? "Zoom Back" : "Zoom", ACT_MAXIMIZE);
		it->win = w;
		strcpy(it->shortcut, "Super+Up");
		item_sep(l);
		item_windows(l, w);
	}
}

/* The dock's own setting, in the menu of its first icon and of a right click beside the icons. */
static void item_hiding(struct level *l)
{
	struct item *it = item_add(l, cfg.hide ? "Turn Hiding Off" : "Turn Hiding On", ACT_RUN);
	snprintf(it->arg, sizeof it->arg, "f=~/.config/vola/dockhide; if [ -f $f ]; then rm $f; else echo on > $f; fi; theme-toggle apply");
}

/* The menu of a right click on a dock icon. */
static void menu_fill_dock(struct app *a, struct level *l)
{
	struct toplevel *w = window_of(a->id);
	struct item *it;
	l->n = 0;
	if (w)
		item_windows(l, w);
	item_sep(l);
	it = item_add(l, a == dock.apps ? "Open" : w ? "New Window" : "Open", ACT_NEW);
	snprintf(it->arg, sizeof it->arg, "%s", a->id);
	if (a == dock.apps) { /* the grid of applications stays; the dock's own setting is here */
		item_sep(l);
		item_hiding(l);
		return;
	}
	if (dock.trash >= 0 && a - dock.apps >= dock.trash && a - dock.apps <= dock.trash + 1) {
		item_sep(l);
		it = item_add(l, "Empty Trash…", ACT_RUN);
		snprintf(it->arg, sizeof it->arg, "vola-files --empty-trash");
		it->enabled = dock.full;
		return;
	}
	item_sep(l);
	it = item_add(l, a->pinned ? "Remove from Dock" : "Keep in Dock", a->pinned ? ACT_UNPIN : ACT_PIN);
	snprintf(it->arg, sizeof it->arg, "%s", a->id);
	if (!w)
		return;
	item_sep(l);
	item_add(l, "Hide", ACT_HIDE)->win = w;
	item_add(l, "Quit", ACT_CLOSE_ALL)->win = w;
}

static int item_h(const struct item *it) { return it->separator ? SEP_H : ITEM_H; }

/* The top of line i inside its level. */
static int item_y(const struct level *l, int i)
{
	int y = MENU_PAD;
	for (int k = 0; k < i; k++)
		y += item_h(&l->items[k]);
	return y;
}

static void level_close(struct level *l)
{
	if (l->sub)
		wl_subsurface_destroy(l->sub);
	if (l->surface)
		wl_surface_destroy(l->surface);
	buffer_free(&l->buffers[0]);
	buffer_free(&l->buffers[1]);
	l->sub = NULL;
	l->surface = NULL;
}

static void menu_close(void)
{
	for (int d = 0; d < MAXLEVEL; d++)
		level_close(&menu.level[d]);
	if (menu.viewport)
		wp_viewport_destroy(menu.viewport);
	if (menu.layer)
		zwlr_layer_surface_v1_destroy(menu.layer);
	if (menu.surface)
		wl_surface_destroy(menu.surface);
	if (pointer_surface == menu.surface)
		pointer_surface = NULL;
	menu.viewport = NULL;
	menu.layer = NULL;
	menu.surface = NULL;
	menu.open = false;
	menu.depth = menu.w = menu.h = 0;
	menu.title = -1;
	dirty = dock.dirty = true;
	if (cfg.hide) /* a hiding dock goes down with its menu, unless the pointer comes back to it */
		dock.up = pointer_surface == dock.surface && dock.surface;
}

/* Size a level by its lines; lines that would not fit on the screen are dropped.
 * shortcut: no scrolling. A menu longer than the screen (a long history) loses its end. */
static void level_size(struct level *l)
{
	int s = scale(), label = 0, keys = 0;
	if (!load_fonts(s))
		return;
	l->h = 2 * MENU_PAD;
	for (int i = 0; i < l->n; i++) {
		if (menu.h && l->h + item_h(&l->items[i]) > menu.h - HEIGHT - 8) {
			l->n = i;
			break;
		}
		l->h += item_h(&l->items[i]);
		int w = text_width(font_ui, l->items[i].label), k = text_width(font_ui, l->items[i].shortcut);
		label = w > label ? w : label;
		keys = k > keys ? k : keys;
	}
	l->w = label / s + (keys ? keys / s + 28 : 0) + 2 * MENU_SIDE + 12;
	l->w = l->w < MENU_MIN ? MENU_MIN : l->w > MENU_MAX ? MENU_MAX : l->w;
	l->hover = -1;
}

/* Put level d where it belongs and give it a surface: the first under its title or over
 * its dock icon, a submenu beside the line it hangs from, all of them inside the screen. */
static void level_place(int d)
{
	struct level *l = &menu.level[d];
	if (!menu.w || !l->n)
		return;
	level_size(l);
	if (d == 0 && menu.title >= 0) {
		l->x = menu.ax;
		l->y = menu.ay;
	} else if (d == 0) {
		l->x = menu.ax - l->w / 2; /* over the dock */
		l->y = menu.h - dock_panel_h() - DOCK_EDGE - 6 - l->h;
	} else {
		struct level *p = &menu.level[d - 1];
		l->x = p->x + p->w - 3;
		if (l->x + l->w > menu.w - 4)
			l->x = p->x - l->w + 3;
		l->y = p->y + item_y(p, l->from) - MENU_PAD;
	}
	l->x = l->x + l->w > menu.w - 4 ? menu.w - 4 - l->w : l->x;
	l->x = l->x < 4 ? 4 : l->x;
	l->y = l->y + l->h > menu.h - 4 ? menu.h - 4 - l->h : l->y;
	l->y = l->y < 4 ? 4 : l->y;
	if (!l->surface) {
		l->surface = wl_compositor_create_surface(compositor);
		l->sub = wl_subcompositor_get_subsurface(subcompositor, l->surface, menu.surface);
		wl_subsurface_set_desync(l->sub);
		/* Every click goes to the see-through surface behind, which knows where it is. */
		struct wl_region *none = wl_compositor_create_region(compositor);
		wl_surface_set_input_region(l->surface, none);
		wl_region_destroy(none);
	}
	wl_subsurface_set_position(l->sub, l->x, l->y);
	wl_surface_commit(menu.surface); /* the place takes effect with the parent */
	l->dirty = dirty = true;
}

static void draw_level(struct level *l)
{
	if (!l->dirty || !l->surface)
		return;
	int s = scale(), w = l->w * s, h = l->h * s;
	struct buffer *b = buffer_get(l->buffers, w, h);
	if (!b)
		return;
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	rounded(b, 0, 0, w, h, 9 * s, &cfg.dock_edge);
	rounded(b, s, s, w - 2 * s, h - 2 * s, 8 * s, &cfg.menu_bg);
	int y = MENU_PAD * s;
	for (int i = 0; i < l->n; i++) {
		const struct item *it = &l->items[i];
		int ih = item_h(it) * s;
		if (it->separator) {
			fill(b, PIXMAN_OP_OVER, 12 * s, y + ih / 2, w - 24 * s, s, &cfg.dock_edge);
			y += ih;
			continue;
		}
		bool lit = i == l->hover && it->enabled;
		const pixman_color_t *c = lit ? &cfg.on_accent : it->enabled ? &cfg.text : &cfg.muted;
		if (lit)
			rounded(b, 5 * s, y, w - 10 * s, ih, 5 * s, &cfg.accent);
		if (it->checked)
			draw_text(b->pix, font_ui, 8 * s, y, ih, "✓", c);
		draw_text(b->pix, font_ui, MENU_SIDE * s, y, ih, it->label, c);
		if (it->submenu)
			draw_text(b->pix, font_ui, w - 16 * s, y, ih, "›", c);
		else if (it->shortcut[0])
			draw_text(b->pix, font_ui, w - 14 * s - text_width(font_ui, it->shortcut), y, ih, it->shortcut,
				lit ? &cfg.on_accent : &cfg.muted);
		y += ih;
	}
	show_buffer(l->surface, b, s);
	l->dirty = false;
}

static void draw_menu(void)
{
	for (int d = 0; d < menu.depth; d++)
		draw_level(&menu.level[d]);
}

static void menu_configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(layer, serial);
	menu.w = (int)w;
	menu.h = (int)h;
	static struct wl_buffer *clear;
	if (!clear)
		clear = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager, 0, 0, 0, 0);
	wl_surface_attach(menu.surface, clear, 0, 0);
	wp_viewport_set_destination(menu.viewport, (int32_t)w, (int32_t)h);
	wl_surface_damage_buffer(menu.surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(menu.surface);
	for (int d = 0; d < menu.depth; d++)
		level_place(d);
}
static void menu_closed(void *data, struct zwlr_layer_surface_v1 *layer)
{
	menu_close();
}
static const struct zwlr_layer_surface_v1_listener menu_listener = {menu_configure, menu_closed};

/* Show level 0, which the caller has filled: under a bar title, or over the dock at ax.
 * A see-through surface over the whole screen comes first; it takes every click while
 * the menu is open, so one beside the menu closes it. It costs one pixel of memory. */
static void menu_show(int title, int ax, int ay)
{
	struct level *l = &menu.level[0];
	for (int d = 1; d < MAXLEVEL; d++)
		level_close(&menu.level[d]);
	if (!l->n || !pixel_manager || !viewporter || !subcompositor || !bar.out) {
		menu_close();
		return;
	}
	menu.open = true;
	menu.depth = 1;
	menu.title = title;
	menu.ax = ax;
	menu.ay = ay;
	dirty = dock.dirty = true;
	if (menu.surface) {
		level_place(0);
		return;
	}
	menu.surface = wl_compositor_create_surface(compositor);
	menu.layer = zwlr_layer_shell_v1_get_layer_surface(shell, menu.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "menu");
	zwlr_layer_surface_v1_add_listener(menu.layer, &menu_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(menu.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
	zwlr_layer_surface_v1_set_exclusive_zone(menu.layer, -1);
	menu.viewport = wp_viewporter_get_viewport(viewporter, menu.surface);
	wl_surface_commit(menu.surface);
}

/* Open the menu of a bar title, or close it if it is the open one. */
static void menu_title(int title)
{
	if (menu.open && menu.title == title) {
		menu_close();
		return;
	}
	int x = 0;
	for (int i = 0; i < nseg; i++)
		if (segs[i].title == title)
			x = segs[i].x0 / scale() - 10;
	menu_fill(title, &menu.level[0]);
	menu.dbus = title >= 2 && titles_dbus;
	menu_show(title, x, HEIGHT);
}

/* The level and the line at this place of the screen; -1 beside every menu. A place on a
 * menu's edge or on a separator gives the level and line -1. */
static int level_at(int x, int y, int *line)
{
	for (int d = menu.depth - 1; d >= 0; d--) {
		const struct level *l = &menu.level[d];
		if (x < l->x || x >= l->x + l->w || y < l->y || y >= l->y + l->h)
			continue;
		*line = -1;
		for (int i = 0, top = l->y + MENU_PAD; i < l->n; top += item_h(&l->items[i]), i++)
			if (y >= top && y < top + item_h(&l->items[i]) && !l->items[i].separator)
				*line = i;
		return d;
	}
	return -1;
}

static void menu_motion(void)
{
	int line = -1, d = level_at(pointer_x, pointer_y, &line);
	if (d < 0) { /* along the bar, the menu follows the pointer from title to title */
		int t = menu.title >= 0 && pointer_y < HEIGHT ? title_at(pointer_x) : -1;
		if (t >= 0 && t != menu.title)
			menu_title(t);
		return;
	}
	struct level *l = &menu.level[d];
	if (l->hover == line)
		return;
	l->hover = line;
	l->dirty = true;
	/* An open submenu stays only while its own line is the one under the pointer. */
	if (menu.depth > d + 1 && menu.level[d + 1].from != line) {
		for (int k = d + 1; k < menu.depth; k++)
			level_close(&menu.level[k]);
		menu.depth = d + 1;
	}
	if (line >= 0 && l->items[line].submenu && l->items[line].enabled && menu.depth == d + 1 && d + 1 < MAXLEVEL) {
		struct level *sub = &menu.level[d + 1];
		menu_tell(l->items[line].id, false);
		sub->n = layout_fetch(l->items[line].id, sub->items);
		if (!sub->n)
			return;
		sub->from = line;
		menu.depth = d + 2;
		level_place(d + 1);
	}
}

/* --- the lists of the status items ----------------------------------------------
 * wifi-menu, bt-menu and sound-menu (bin/) know iwctl, bluetoothctl and wpctl; the bar
 * draws. Run without a word, a script prints its lines: "label TAB word TAB marks", where
 * the marks are c for a tick and d for grey, and "-" alone is a separator. The word of
 * the chosen line is the script's argument when it runs again; what it prints then is the
 * next list, and nothing ends it. Never through a shell: a network's name is in the word. */
static int run(char *const argv[], bool answer);
static const char *const pick_scripts[] = {"wifi-menu", "bt-menu", "sound-menu"};
static struct {
	int fd; /* the script's answer while it is read, else -1 */
	const char *script;
	int x; /* where the list hangs from the bar */
	size_t len;
	char text[8192];
} pick = {.fd = -1};

static void pick_run(const char *word)
{
	char w[160];
	snprintf(w, sizeof w, "%s", word ? word : "");
	if (pick.fd >= 0)
		close(pick.fd);
	pick.len = 0;
	pick.fd = run((char *[]){(char *)pick.script, word ? w : NULL, NULL}, true);
}

/* Open a script's list under its icon; one that is not ours is not run. */
static void pick_open(const char *script)
{
	for (size_t i = 0; i < sizeof pick_scripts / sizeof *pick_scripts; i++) {
		if (strcmp(script, pick_scripts[i]))
			continue;
		pick.script = pick_scripts[i];
		pick.x = bar.width - 240;
		for (int k = 0; k < nseg; k++)
			if (i == 2 ? segs[k].volume : segs[k].cmd && !strcmp(segs[k].cmd, script))
				pick.x = segs[k].x0 / scale() - 10;
		pick_run(NULL);
		return;
	}
}

/* The lines of text as a menu's items. */
static void pick_parse(char *text, struct level *l)
{
	l->n = 0;
	for (char *line = text, *end; line && *line; line = end) {
		if ((end = strchr(line, '\n')))
			*end++ = 0;
		if (!strcmp(line, "-")) {
			item_sep(l);
			continue;
		}
		char *word = strchr(line, '\t'), *marks = NULL;
		if (word) {
			*word++ = 0;
			if ((marks = strchr(word, '\t')))
				*marks++ = 0;
		}
		if (!*line)
			continue;
		struct item *it = item_add(l, line, ACT_PICK);
		snprintf(it->arg, sizeof it->arg, "%s", word ? word : "");
		it->checked = marks && strchr(marks, 'c');
		it->enabled = it->arg[0] && !(marks && strchr(marks, 'd'));
	}
}

static void menu_show(int title, int ax, int ay);
static void pick_read(void)
{
	ssize_t n = read(pick.fd, pick.text + pick.len, sizeof pick.text - 1 - pick.len);
	if (n > 0 && (pick.len += (size_t)n) < sizeof pick.text - 1)
		return;
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	close(pick.fd);
	pick.fd = -1;
	pick.text[pick.len] = 0;
	if (menu.open || !pick.len) /* nothing to show, or another menu was opened meanwhile */
		return;
	pick_parse(pick.text, &menu.level[0]);
	menu.dbus = false;
	menu_show(PICK_MENU, pick.x, HEIGHT);
}

/* Do what a menu line says. Windows may have closed since the menu opened. */
static void desk_act(int what);
static void act(const struct item *it)
{
	struct toplevel *w = is_window(it->win) ? it->win : NULL;
	struct app *a = app_find(it->arg);
	switch (it->act) {
	case ACT_DBUS: menu_tell(it->id, true); break;
	case ACT_DESK: desk_act(it->id); break;
	case ACT_PICK: pick_run(it->arg); break;
	case ACT_RUN: spawn(it->arg); break;
	case ACT_NEW:
		if (a == dock.apps)
			spawn(cfg.launcher);
		else if (a ? a->exec[0] : plain_name(it->arg))
			spawn(a ? a->exec : it->arg);
		break;
	case ACT_PIN:
	case ACT_UNPIN:
		if (a) {
			a->pinned = it->act == ACT_PIN;
			pins_save();
			dock_build();
		}
		break;
	case ACT_SHOW:
		if (w)
			show(w);
		break;
	case ACT_MINIMIZE:
		if (w)
			zwlr_foreign_toplevel_handle_v1_set_minimized(w->handle);
		break;
	case ACT_MAXIMIZE:
		if (w && w->maximized)
			zwlr_foreign_toplevel_handle_v1_unset_maximized(w->handle);
		else if (w)
			zwlr_foreign_toplevel_handle_v1_set_maximized(w->handle);
		break;
	case ACT_CLOSE:
		if (w)
			zwlr_foreign_toplevel_handle_v1_close(w->handle);
		break;
	case ACT_HIDE:
	case ACT_CLOSE_ALL:
		for (struct toplevel *u = toplevels; w && u; u = u->next) {
			if (!same_app(u, w))
				continue;
			if (it->act == ACT_HIDE)
				zwlr_foreign_toplevel_handle_v1_set_minimized(u->handle);
			else
				zwlr_foreign_toplevel_handle_v1_close(u->handle);
		}
		break;
	default: break;
	}
}

/* A click while a menu is open: on a line, it is done; anywhere else, the menu closes. */
static void click_menu(void)
{
	int line = -1, d = level_at(pointer_x, pointer_y, &line);
	if (d >= 0 && line < 0)
		return;
	if (d >= 0 && (!menu.level[d].items[line].enabled || menu.level[d].items[line].submenu))
		return;
	struct item chosen = {0};
	if (d >= 0)
		chosen = menu.level[d].items[line];
	menu_close();
	act(&chosen);
}
