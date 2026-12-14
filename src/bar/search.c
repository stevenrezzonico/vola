/* vola-bar, the search field of Super+Space.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- the search field -------------------------------------------------------
 * Super+Space ("vola-bar --show search"): a field in the upper middle of the screen, and
 * under it the applications whose names hold what was typed. Enter starts the chosen one,
 * the arrows choose, Escape or a click beside it closes. The applications and their
 * pictures come from "vola-apps --search" each time it opens; nothing of it stays in
 * memory when it is closed, the keyboard's layout neither. */

enum { FIND_W = 560, FIND_FIELD = 50, FIND_ROW = 38, FIND_ICON = 26, FIND_ROWS = 7, FIND_PAD = 6, MAXFIND = 400,
	FIND_H = FIND_FIELD + FIND_ROWS * FIND_ROW + FIND_PAD };
#define I_SEARCH "\U000F0349"
struct found { char name[64], cmd[200], picture[220]; };
static struct {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	bool ready, dirty;
	struct fcft_font *font; /* the field's larger letters */
	char query[64];
	struct found *all;
	int n;
	int hits[FIND_ROWS], nhits, chosen;
	int fd; /* the list of applications while it is read, else -1 */
	char *text;
	size_t len;
	int map_fd; /* the keyboard's layout as the compositor gave it; read when the field opens */
	uint32_t map_size;
	struct xkb_state *keys;
	uint32_t held, latched, locked, group;
} find = {.fd = -1, .map_fd = -1};

/* How well a name answers what was typed, whatever the case of the plain letters:
 * 3 it starts with it, 2 one of its words does, 1 it holds it, 0 not at all. */
static int find_rank(const char *name, const char *typed)
{
	size_t n = strlen(typed);
	int best = 0;
	for (const char *p = name; n && *p && best < 2; p++)
		if (!strncasecmp(p, typed, n))
			best = p == name ? 3 : p[-1] == ' ' || p[-1] == '-' ? 2 : 1;
	return best;
}

static int find_panel_h(void)
{
	return FIND_FIELD + (find.nhits ? find.nhits * FIND_ROW + FIND_PAD : 0);
}

/* The rows for what is typed now: the best answers first, each kind in the list's order.
 * Only the panel takes clicks; one beside it reaches the compositor, which closes it. */
static void find_match(void)
{
	find.nhits = find.chosen = 0;
	for (int rank = 3; rank > 0; rank--)
		for (int i = 0; i < find.n && find.nhits < FIND_ROWS; i++)
			if (find_rank(find.all[i].name, find.query) == rank)
				find.hits[find.nhits++] = i;
	find.dirty = true;
	if (!find.surface)
		return;
	struct wl_region *panel = wl_compositor_create_region(compositor);
	wl_region_add(panel, 0, 0, FIND_W, find_panel_h());
	wl_surface_set_input_region(find.surface, panel);
	wl_region_destroy(panel);
}

static void find_hide(void)
{
	if (find.layer)
		zwlr_layer_surface_v1_destroy(find.layer);
	if (find.surface)
		wl_surface_destroy(find.surface);
	if (pointer_surface == find.surface)
		pointer_surface = NULL;
	buffer_free(&find.buffers[0]);
	buffer_free(&find.buffers[1]);
	if (find.font)
		fcft_destroy(find.font);
	if (find.fd >= 0)
		close(find.fd);
	xkb_state_unref(find.keys);
	free(find.all);
	free(find.text);
	find.layer = NULL, find.surface = NULL, find.font = NULL, find.keys = NULL, find.all = NULL, find.text = NULL;
	find.fd = -1;
	find.n = find.nhits = 0;
	find.len = 0;
	find.ready = false;
}

static void find_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	find.ready = find.dirty = true;
}
static void find_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	find_hide();
}
static const struct zwlr_layer_surface_v1_listener find_listener = {find_configure, find_closed};

/* The layout the compositor sent, made ready to turn keys into letters. */
static void find_keys(void)
{
	if (find.map_fd < 0 || !find.map_size)
		return;
	char *map = mmap(NULL, find.map_size, PROT_READ, MAP_PRIVATE, find.map_fd, 0);
	if (map == MAP_FAILED)
		return;
	struct xkb_context *xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *keymap = xkb ? xkb_keymap_new_from_buffer(xkb, map, strnlen(map, find.map_size),
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
	munmap(map, find.map_size);
	if (keymap) {
		find.keys = xkb_state_new(keymap);
		if (find.keys)
			xkb_state_update_mask(find.keys, find.held, find.latched, find.locked, 0, 0, find.group);
	}
	xkb_keymap_unref(keymap);
	xkb_context_unref(xkb);
}

static void find_show(void)
{
	if (find.surface) { /* the key again closes it */
		find_hide();
		return;
	}
	if (!bar.out || !outputs)
		return;
	menu_close();
	vol_hide();
	cal_hide();
	int s = scale();
	char name[96], attrs[32], px[16];
	snprintf(name, sizeof name, "%s:size=15", cfg.font);
	snprintf(attrs, sizeof attrs, "dpi=%d", 96 * s);
	find.font = fcft_from_name(1, (const char *[]){name}, attrs);
	find.all = calloc(MAXFIND, sizeof *find.all);
	if (!find.font || !find.all) {
		find_hide();
		return;
	}
	find_keys();
	find.query[0] = 0;
	snprintf(px, sizeof px, "%d", FIND_ICON * s);
	find.fd = run((char *[]){"vola-apps", "--search", px, NULL}, true);
	find.surface = wl_compositor_create_surface(compositor);
	find.layer = zwlr_layer_shell_v1_get_layer_surface(shell, find.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "search");
	zwlr_layer_surface_v1_add_listener(find.layer, &find_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(find.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
	zwlr_layer_surface_v1_set_size(find.layer, FIND_W, FIND_H);
	zwlr_layer_surface_v1_set_margin(find.layer, outputs->h > 500 ? outputs->h / 5 : 60, 0, 0, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(find.layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	find_match();
	wl_surface_commit(find.surface);
}

/* Lines of "vola-apps --search": name, command, picture, with tabs between. */
static int find_parse(char *text, struct found *all, int max)
{
	int n = 0;
	for (char *line = text, *end; line && *line && n < max; line = end) {
		if ((end = strchr(line, '\n')))
			*end++ = 0;
		char *cmd = strchr(line, '\t'), *picture = cmd ? strchr(cmd + 1, '\t') : NULL;
		if (!cmd || cmd == line || !picture)
			continue;
		*cmd++ = *picture++ = 0;
		if (!*cmd || strlen(cmd) >= sizeof all[n].cmd) /* half a command is not started */
			continue;
		snprintf(all[n].name, sizeof all[n].name, "%s", line);
		strcpy(all[n].cmd, cmd);
		snprintf(all[n].picture, sizeof all[n].picture, "%s", strlen(picture) < sizeof all[n].picture ? picture : "");
		n++;
	}
	return n;
}

static void find_read(void)
{
	enum { MOST = 256 * 1024 };
	char *more = find.len + 4096 < MOST ? realloc(find.text, find.len + 4097) : NULL;
	ssize_t n = -1;
	if (more) {
		find.text = more;
		n = read(find.fd, find.text + find.len, 4096);
		if (n > 0) {
			find.len += (size_t)n;
			return;
		}
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
	}
	close(find.fd);
	find.fd = -1;
	if (find.text && find.all) {
		find.text[find.len] = 0;
		find.n = find_parse(find.text, find.all, MAXFIND);
	}
	free(find.text);
	find.text = NULL;
	find.len = 0;
	find_match();
}

static void find_start(void)
{
	if (find.nhits) {
		char cmd[sizeof find.all->cmd];
		strcpy(cmd, find.all[find.hits[find.chosen]].cmd);
		find_hide();
		spawn(cmd);
	}
}

static void find_key(uint32_t key)
{
	if (!find.keys) { /* no layout: the field can still be closed */
		if (key == KEY_ESC)
			find_hide();
		return;
	}
	xkb_keysym_t sym = xkb_state_key_get_one_sym(find.keys, key + 8);
	size_t len = strlen(find.query);
	char typed[8];
	if (sym == XKB_KEY_Escape) {
		find_hide();
		return;
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		find_start();
		return;
	} else if (sym == XKB_KEY_Down || sym == XKB_KEY_Tab) {
		find.chosen += find.chosen + 1 < find.nhits;
	} else if (sym == XKB_KEY_Up || sym == XKB_KEY_ISO_Left_Tab) {
		find.chosen -= find.chosen > 0;
	} else if (sym == XKB_KEY_BackSpace) {
		while (len && (find.query[--len] & 0xc0) == 0x80) /* the whole letter, not its last byte */
			;
		find.query[len] = 0;
		find_match();
	} else if (!xkb_state_mod_name_is_active(find.keys, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) &&
			!xkb_state_mod_name_is_active(find.keys, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) &&
			!xkb_state_mod_name_is_active(find.keys, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE)) {
		int n = xkb_state_key_get_utf8(find.keys, key + 8, typed, sizeof typed);
		if (n < 1 || n >= (int)sizeof typed || (unsigned char)typed[0] < 0x20 || typed[0] == 0x7f ||
				len + (size_t)n >= sizeof find.query || (!len && typed[0] == ' '))
			return;
		strcpy(find.query + len, typed);
		find_match();
	}
	find.dirty = true;
}

/* The row at this place of the panel, -1 for none. */
static int find_at(int x, int y)
{
	int row = y >= FIND_FIELD ? (y - FIND_FIELD) / FIND_ROW : -1;
	return x >= 0 && x < FIND_W && row >= 0 && row < find.nhits ? row : -1;
}

static void draw_find(void)
{
	if (!find.surface || !find.ready || !find.dirty)
		return;
	int s = scale(), w = FIND_W * s, h = FIND_H * s, ph = find_panel_h() * s;
	struct buffer *b = buffer_get(find.buffers, w, h);
	if (!b || !load_fonts(s))
		return;
	fill(b, PIXMAN_OP_SRC, 0, 0, w, h, &(pixman_color_t){0, 0, 0, 0});
	rounded(b, 0, 0, w, ph, 13 * s, &cfg.dock_edge);
	rounded(b, s, s, w - 2 * s, ph - 2 * s, 12 * s, &cfg.menu_bg);
	int x = draw_text(b->pix, font_icons, 17 * s, 0, FIND_FIELD * s, I_SEARCH, &cfg.muted) + 11 * s;
	if (find.query[0])
		x = draw_text(b->pix, find.font, x, 0, FIND_FIELD * s, find.query, &cfg.text);
	else
		draw_text(b->pix, find.font, x, 0, FIND_FIELD * s, "Search", &cfg.muted);
	fill(b, PIXMAN_OP_OVER, find.query[0] ? x + s : x - 3 * s, (FIND_FIELD - 22) / 2 * s, s < 2 ? 2 : s, 22 * s, &cfg.accent); /* where typing goes */
	if (find.nhits)
		fill(b, PIXMAN_OP_OVER, 12 * s, (FIND_FIELD - 1) * s, w - 24 * s, s, &cfg.dock_edge);
	for (int i = 0; i < find.nhits; i++) {
		const struct found *f = &find.all[find.hits[i]];
		int y = (FIND_FIELD + 3 + i * FIND_ROW) * s, rh = FIND_ROW * s, k = FIND_ICON * s, size = 0;
		bool lit = i == find.chosen;
		if (lit)
			rounded(b, 6 * s, y, w - 12 * s, rh, 7 * s, &cfg.accent);
		uint32_t *pixels = f->picture[0] ? png_square(f->picture, &size) : NULL;
		if (pixels && size <= rh) {
			pixman_image_t *picture = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, size, size, pixels, size * 4);
			pixman_image_composite32(PIXMAN_OP_OVER, picture, NULL, b->pix, 0, 0, 0, 0, 16 * s + (k - size) / 2, y + (rh - size) / 2, size, size);
			pixman_image_unref(picture);
		}
		free(pixels);
		draw_text(b->pix, font_ui, (16 + FIND_ICON + 12) * s, y, rh, f->name, lit ? &cfg.on_accent : &cfg.text);
	}
	show_buffer(find.surface, b, s);
	find.dirty = false;
}
