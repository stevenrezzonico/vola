/*
 * vola-apps: every application as a grid of icons, in a panel in the middle of the screen.
 *
 * Runs only while it is open: the launcher button of the bar starts it, and it ends
 * with a click, Enter or Esc. So it may link librsvg, cairo and pango, which the bar
 * (always running) must not. The entries come from "app-menu --list", the colours and
 * the font from the bar's configuration, the icons from the Vola icon theme and the
 * themes it inherits.
 *
 * usage: vola-apps [CONFIG]    vola-apps --icons    vola-apps --dock PIXELS ID...    vola-apps --search PIXELS
 *        vola-apps --test
 * --icons prints, for each entry, the icon file that would be drawn.
 * --dock is for the dock (src/vola-bar.c), which must not link librsvg: for each application
 * id it prints the id, the name, the command and a PNG of the icon, with tabs between.
 * Mouse: click an icon to start it, a group's name to see only that group, outside the panel to
 * close; the wheel scrolls. Keys: arrows, Page Up, Page Down, Enter, Esc; any other key searches.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <linux/input-event-codes.h>

#include <librsvg/rsvg.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "cursor-shape-v1.h"
#include "wlr-layer-shell-unstable-v1.h"
#include "vola.h"

/* Logical pixels; the output scale is applied when drawing. */
/* HEAD: the search line and the groups, above the grid. PEEK: how much of the next row shows
 * when there is more to scroll to. */
enum { CELL_W = 104, CELL_H = 104, ICON = 56, EDGE = 40, PAD = 18, HEAD = 112, PEEK = 36, CHIP_Y = 62, CHIP_H = 28,
	MAX_COLS = 7, MAX_ROWS = 4, MAX_THEMES = 8 };

/* The groups of app-menu, in the order they are shown. */
static const char *const groups[] = {"Productivity", "Utilities", "Developer Tools", "Internet", "Entertainment", "Games", "Creativity"};
enum { NGROUPS = sizeof groups / sizeof groups[0] };

struct rgb { double r, g, b; };

static struct {
	char font[64], font_size[8];
	struct rgb bg, surface, text, muted;
} cfg;

struct app {
	char *name, *cmd, *icon;
	cairo_surface_t *picture; /* drawn once per scale; NULL with tried set: a letter instead */
	bool tried, hit; /* hit: the name holds what was typed */
	int order; /* the place in the full list */
	int group; /* an index into groups[], or -1 */
};

struct buffer {
	struct wl_buffer *wl;
	void *data;
	size_t size;
	int w, h;
	bool busy;
};

static struct app *apps;
static int napps, nall; /* napps: the entries shown, which come first in apps[]; nall: all */
static char query[64]; /* what was typed in the search field */
static struct xkb_context *xkb;
static struct xkb_state *keys;

static char themes[MAX_THEMES][512]; /* directories, the first one wins */
static int nthemes;

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct wl_keyboard *keyboard;
static struct zwlr_layer_shell_v1 *shell;
static struct wp_cursor_shape_manager_v1 *cursor_manager;
static struct wl_surface *surface;
static struct zwlr_layer_surface_v1 *layer;
static struct buffer buffers[2];

static int width, height; /* logical; 0 until the compositor has configured the surface */
static int scale = 1;
static int cols, rows, grid_x, grid_y, panel_x, panel_y, panel_w, panel_h, view_h; /* set by layout() */
static int scroll, selected = -1; /* scroll: how far down the grid is, in pixels */
static int group = -1; /* the group shown alone, or -1 */
static double chip_x[NGROUPS], chip_w[NGROUPS]; /* where draw() put each group's name; no width: not shown */
static double pointer_x = -1, pointer_y = -1;
static bool pressed, dirty = true;

static void strip_codes(char *exec);

static void die(const char *what)
{
	fprintf(stderr, "vola-apps: %s\n", what);
	exit(1);
}

/* --- entries --------------------------------------------------------------- */

/* One line of "app-menu --list": name, command, icon name, group, with tabs between. */
static bool parse_line(char *line, struct app *a)
{
	line[strcspn(line, "\n")] = 0;
	char *cmd = strchr(line, '\t');
	if (!cmd || cmd == line)
		return false;
	*cmd++ = 0;
	char *icon = strchr(cmd, '\t');
	if (icon)
		*icon++ = 0;
	if (!cmd[0])
		return false;
	char *named = icon ? strchr(icon, '\t') : NULL;
	if (named)
		*named++ = 0;
	*a = (struct app){.name = strdup(line), .cmd = strdup(cmd), .icon = strdup(icon ? icon : ""), .group = -1};
	for (int g = 0; named && g < NGROUPS; g++)
		if (!strcmp(named, groups[g]))
			a->group = g;
	return true;
}

static void load_apps(void)
{
	FILE *f = popen("app-menu --list", "r");
	if (!f)
		die("app-menu did not start");
	char line[2048];
	while (fgets(line, sizeof line, f)) {
		apps = realloc(apps, (napps + 1) * sizeof *apps);
		if (!apps)
			die("out of memory");
		if (parse_line(line, &apps[napps])) {
			apps[napps].order = napps;
			napps++;
		}
	}
	pclose(f);
	nall = napps;
}

/* Does the name hold the text, whatever the case of the letters? */
static bool matches(const char *name, const char *typed)
{
	char *a = g_utf8_casefold(name, -1), *b = g_utf8_casefold(typed, -1);
	bool found = strstr(a, b) != NULL;
	g_free(a);
	g_free(b);
	return found;
}

static int by_hit(const void *a, const void *b)
{
	const struct app *x = a, *y = b;
	return x->hit != y->hit ? y->hit - x->hit : x->order - y->order;
}

/* Show only the entries whose name holds the query, of the chosen group if there is one: they
 * move to the front of apps[], in their old order. With a query the first one is selected, so
 * Enter starts it. */
static void search(void)
{
	napps = 0;
	for (int i = 0; i < nall; i++)
		napps += apps[i].hit = (group < 0 || apps[i].group == group) && matches(apps[i].name, query);
	qsort(apps, (size_t)nall, sizeof *apps, by_hit);
	scroll = 0;
	selected = query[0] && napps ? 0 : -1;
	dirty = true;
}

/* --- icons ----------------------------------------------------------------- */

/* Add an icon theme's directory, then the themes its index.theme inherits. */
static void add_theme(const char *name, int depth)
{
	const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	char bases[2][256];
	if (xdg && xdg[0])
		snprintf(bases[0], sizeof bases[0], "%s/icons", xdg);
	else
		snprintf(bases[0], sizeof bases[0], "%s/.local/share/icons", home ? home : "");
	snprintf(bases[1], sizeof bases[1], "/usr/share/icons");
	for (int b = 0; b < 2; b++) {
		char dir[512], file[600], parents[512] = "";
		snprintf(dir, sizeof dir, "%s/%s", bases[b], name);
		snprintf(file, sizeof file, "%s/index.theme", dir);
		FILE *f = fopen(file, "r");
		if (!f)
			continue;
		bool known = nthemes == MAX_THEMES;
		for (int i = 0; i < nthemes; i++)
			known |= !strcmp(themes[i], dir);
		if (!known) {
			strcpy(themes[nthemes++], dir);
			char line[512];
			while (fgets(line, sizeof line, f))
				if (!strncmp(line, "Inherits=", 9))
					snprintf(parents, sizeof parents, "%s", line + 9);
		}
		fclose(f);
		parents[strcspn(parents, "\r\n")] = 0;
		char *rest = parents;
		for (char *p; depth < 4 && (p = strsep(&rest, ","));)
			if (p[0])
				add_theme(p, depth + 1);
		return;
	}
}

/* The file for an icon name, or for the path a .desktop file gave.
 * shortcut: a fixed list of directories, not the sizes each index.theme declares. It
 * covers WhiteSur (apps/scalable), Adwaita and hicolor (scalable/apps, NxN/apps) and our
 * own theme (apps). Read the index.theme sections if another theme is ever shipped. */
static bool resolve(const char *icon, char *out, size_t size)
{
	static const char *const dirs[] = {
		"apps", "apps/scalable", "scalable/apps", "256x256/apps", "128x128/apps", "96x96/apps",
		"64x64/apps", "48x48/apps", "categories/scalable", "places/scalable", "preferences/scalable",
		"mimes/scalable", "categories/32", "places/64", "places/48", "preferences/32", "scalable/categories",
		"scalable/places",
	};
	static const char *const types[] = {"svg", "png"};
	if (!icon[0])
		return false;
	if (icon[0] == '/') {
		snprintf(out, size, "%s", icon);
		return access(out, R_OK) == 0;
	}
	for (int t = 0; t < nthemes; t++)
		for (size_t d = 0; d < sizeof dirs / sizeof dirs[0]; d++)
			for (int e = 0; e < 2; e++) {
				snprintf(out, size, "%s/%s/%s.%s", themes[t], dirs[d], icon, types[e]);
				if (access(out, R_OK) == 0)
					return true;
			}
	for (int e = 0; e < 3; e++) {
		snprintf(out, size, "/usr/share/pixmaps/%s%s%s", icon, e < 2 ? "." : "", e < 2 ? types[e] : "");
		if (access(out, R_OK) == 0)
			return true;
	}
	return false;
}

/* An SVG or PNG file as a square picture of px pixels; NULL if it cannot be drawn. */
static cairo_surface_t *load_icon(const char *path, int px)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
	cairo_t *cr = cairo_create(s);
	bool ok = false;
	size_t n = strlen(path);
	if (n > 4 && !strcmp(path + n - 4, ".png")) {
		cairo_surface_t *png = cairo_image_surface_create_from_png(path);
		int w = cairo_image_surface_get_width(png), h = cairo_image_surface_get_height(png);
		if (cairo_surface_status(png) == CAIRO_STATUS_SUCCESS && w > 0 && h > 0) {
			double k = (double)px / (w > h ? w : h);
			cairo_translate(cr, (px - w * k) / 2, (px - h * k) / 2);
			cairo_scale(cr, k, k);
			cairo_set_source_surface(cr, png, 0, 0);
			cairo_paint(cr);
			ok = true;
		}
		cairo_surface_destroy(png);
	} else {
		RsvgHandle *svg = rsvg_handle_new_from_file(path, NULL);
		if (svg) {
			RsvgRectangle box = {0, 0, px, px};
			ok = rsvg_handle_render_document(svg, cr, &box, NULL);
			g_object_unref(svg);
		}
	}
	cairo_destroy(cr);
	if (ok)
		return s;
	cairo_surface_destroy(s);
	return NULL;
}

/* ~/.cache/vola/dock, made when missing: the pictures of the dock and of the grid as PNG
 * files, so each is drawn from its SVG only once. user.sh empties it when the icons change. */
static const char *cache_dir(void)
{
	static char dir[600];
	const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
	if (dir[0])
		return dir;
	if (cache && cache[0])
		snprintf(dir, sizeof dir - 16, "%s", cache);
	else
		snprintf(dir, sizeof dir - 16, "%s/.cache", home ? home : "");
	mkdir(dir, 0700);
	strcat(dir, "/vola");
	mkdir(dir, 0700);
	strcat(dir, "/dock");
	mkdir(dir, 0700);
	return dir;
}

/* The grid's picture of an icon: from the cache, or drawn now and put there.
 * shortcut: a package that changes its icon keeps the old picture until the icons or the
 * mode change; the dock has the same limit. Add the file's time to the name if that hurts. */
static cairo_surface_t *grid_icon(const char *icon, int px)
{
	char path[1024], out[900] = "";
	cairo_surface_t *s;
	if (icon[0] && !strchr(icon, '/')) { /* a name of the theme, not a file of the application */
		snprintf(out, sizeof out, "%s/grid-%s-%d.png", cache_dir(), icon, px);
		s = cairo_image_surface_create_from_png(out);
		if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS)
			return s;
		cairo_surface_destroy(s);
	}
	s = resolve(icon, path, sizeof path) ? load_icon(path, px) : NULL;
	if (s && out[0])
		cairo_surface_write_to_png(s, out);
	return s;
}

/* --- layout ---------------------------------------------------------------- */

/* The panel for the surface's size, in the middle: as many columns as fit, and as high as all
 * entries need, up to MAX_ROWS rows and a part of the next. Its place is for all entries, so
 * it does not jump during a search. */
static void layout(void)
{
	cols = (width - 2 * EDGE - 2 * PAD) / CELL_W;
	cols = cols < 1 ? 1 : cols > MAX_COLS ? MAX_COLS : cols;
	rows = (height - 2 * EDGE - HEAD - PAD) / CELL_H;
	rows = rows < 1 ? 1 : rows > MAX_ROWS ? MAX_ROWS : rows;
	int all = (nall + cols - 1) / cols;
	if (all <= rows)
		rows = all < 1 ? 1 : all;
	view_h = rows * CELL_H + (all > rows ? PEEK : 0);
	panel_w = cols * CELL_W + 2 * PAD;
	panel_h = HEAD + view_h + (all > rows ? 0 : PAD);
	panel_x = (width - panel_w) / 2;
	panel_y = (height - panel_h) / 2;
	grid_x = panel_x + PAD;
	grid_y = panel_y + HEAD;
}

/* How far the grid can go down: the last row then has PAD under it. */
static int max_scroll(void)
{
	int all = (napps + cols - 1) / cols * CELL_H;
	return all > view_h ? all + PAD - view_h : 0;
}

/* The entry drawn at a point of the surface, or -1. */
static int app_at(double x, double y)
{
	if (x < grid_x || y < grid_y || y >= grid_y + view_h)
		return -1;
	int col = (int)(x - grid_x) / CELL_W, row = (int)(y - grid_y + scroll) / CELL_H;
	int i = row * cols + col;
	return col < cols && i < napps ? i : -1;
}

/* The group whose name is at a point, or -1. */
static int chip_at(double x, double y)
{
	for (int g = 0; g < NGROUPS; g++)
		if (chip_w[g] > 0 && x >= chip_x[g] && x < chip_x[g] + chip_w[g] && y >= panel_y + CHIP_Y && y < panel_y + CHIP_Y + CHIP_H)
			return g;
	return -1;
}

/* --- drawing --------------------------------------------------------------- */

static void buffer_release(void *data, struct wl_buffer *wl)
{
	((struct buffer *)data)->busy = false;
}

static const struct wl_buffer_listener buffer_listener = {buffer_release};

/* A buffer the compositor is not reading, of the given size; NULL if both are in use. */
static struct buffer *buffer_get(int w, int h)
{
	struct buffer *b = !buffers[0].busy ? &buffers[0] : !buffers[1].busy ? &buffers[1] : NULL;
	if (!b || (b->wl && b->w == w && b->h == h))
		return b;
	if (b->wl) {
		wl_buffer_destroy(b->wl);
		munmap(b->data, b->size);
		b->wl = NULL;
	}
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("vola-apps", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0)
		die("no memory for the picture");
	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED)
		die("no memory for the picture");
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	*b = (struct buffer){.data = data, .size = size, .w = w, .h = h};
	b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* Text centred in a box w wide, cut with "…" when it is longer. */
static void text(cairo_t *cr, PangoLayout *p, const char *s, double x, double y, int w, struct rgb c)
{
	pango_layout_set_text(p, s, -1);
	pango_layout_set_width(p, w * PANGO_SCALE);
	cairo_set_source_rgb(cr, c.r, c.g, c.b);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, p);
}

static void draw_app(cairo_t *cr, PangoLayout *label, PangoLayout *letter, int i, int x, int y)
{
	struct app *a = &apps[i];
	if (i == selected) {
		rounded(cr, x + 4, y + 2, CELL_W - 8, CELL_H - 4, 12);
		cairo_set_source_rgba(cr, cfg.text.r, cfg.text.g, cfg.text.b, 0.12);
		cairo_fill(cr);
	}
	if (!a->tried) {
		a->tried = true;
		a->picture = grid_icon(a->icon, ICON * scale);
	}
	int ix = x + (CELL_W - ICON) / 2, iy = y + 10;
	if (a->picture) {
		cairo_save(cr);
		cairo_translate(cr, ix, iy);
		cairo_scale(cr, 1.0 / scale, 1.0 / scale);
		cairo_set_source_surface(cr, a->picture, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		/* No icon file: a tile with the first letter of the name. */
		char first[8] = "";
		g_utf8_strncpy(first, a->name, 1);
		rounded(cr, ix + 3, iy + 3, ICON - 6, ICON - 6, 12);
		cairo_set_source_rgb(cr, cfg.surface.r, cfg.surface.g, cfg.surface.b);
		cairo_fill(cr);
		int h;
		pango_layout_set_text(letter, first, -1);
		pango_layout_get_pixel_size(letter, NULL, &h);
		text(cr, letter, first, ix, iy + (ICON - h) / 2.0, ICON, cfg.muted);
	}
	text(cr, label, a->name, x + 4, iy + ICON + 7, CELL_W - 8, cfg.text);
}

static PangoLayout *text_layout(cairo_t *cr, double grow)
{
	PangoLayout *p = pango_cairo_create_layout(cr);
	char name[96];
	snprintf(name, sizeof name, "%s %s", cfg.font, cfg.font_size);
	PangoFontDescription *d = pango_font_description_from_string(name);
	pango_font_description_set_size(d, (int)(pango_font_description_get_size(d) * grow));
	pango_layout_set_font_description(p, d);
	pango_font_description_free(d);
	pango_layout_set_alignment(p, PANGO_ALIGN_CENTER);
	pango_layout_set_ellipsize(p, PANGO_ELLIPSIZE_END);
	return p;
}

static void draw(void)
{
	if (!width || !height)
		return;
	struct buffer *b = buffer_get(width * scale, height * scale);
	if (!b)
		return; /* the compositor has both; its release brings us back here */
	dirty = false;
	cairo_surface_t *target = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, b->w, b->h, b->w * 4);
	cairo_t *cr = cairo_create(target);
	cairo_scale(cr, scale, scale);
	/* Only the panel is drawn: the windows stay in sight around it. It is nearly solid: there
	 * is no blur to be had, and windows showing through fight the labels. */
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	for (int i = 14; i > 0; i--) { /* a soft shadow: rings, each a little darker than the one around it */
		rounded(cr, panel_x - i, panel_y - i + 6, panel_w + 2 * i, panel_h + 2 * i, 24 + i);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.014);
		cairo_fill(cr);
	}
	rounded(cr, panel_x, panel_y, panel_w, panel_h, 24);
	cairo_set_source_rgba(cr, cfg.bg.r, cfg.bg.g, cfg.bg.b, 0.97);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, cfg.text.r, cfg.text.g, cfg.text.b, 0.14);
	cairo_set_line_width(cr, 1);
	cairo_stroke_preserve(cr);
	cairo_clip(cr); /* nothing of the grid outside the round corners */

	PangoLayout *label = text_layout(cr, 1), *letter = text_layout(cr, 2.2), *big = text_layout(cr, 1.7);
	pango_layout_set_alignment(big, PANGO_ALIGN_LEFT);
	/* The search line: a magnifying glass, then what was typed. */
	int tw, th, left = panel_x + PAD + 6;
	cairo_set_source_rgb(cr, cfg.muted.r, cfg.muted.g, cfg.muted.b);
	cairo_set_line_width(cr, 2);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_arc(cr, left + 8, panel_y + 33, 7, 0, 2 * G_PI);
	cairo_move_to(cr, left + 13.5, panel_y + 38.5);
	cairo_line_to(cr, left + 19, panel_y + 44);
	cairo_stroke(cr);
	pango_layout_set_text(big, query[0] ? query : "Applications", -1);
	pango_layout_set_width(big, -1);
	pango_layout_get_pixel_size(big, &tw, &th);
	text(cr, big, query[0] ? query : "Applications", left + 32, panel_y + 36 - th / 2.0, panel_w - 2 * PAD - 44, query[0] ? cfg.text : cfg.muted);
	if (query[0]) { /* where the next letter goes */
		cairo_rectangle(cr, left + 32 + tw + 2, panel_y + 36 - th / 2.0 + 2, 1.5, th - 4);
		cairo_set_source_rgb(cr, cfg.text.r, cfg.text.g, cfg.text.b);
		cairo_fill(cr);
	}
	/* The groups that have an entry: a click shows one alone, a second click all again. */
	bool used[NGROUPS] = {false};
	for (int i = 0; i < nall; i++)
		if (apps[i].group >= 0)
			used[apps[i].group] = true;
	double cx = panel_x + PAD;
	for (int g = 0; g < NGROUPS; g++) {
		chip_w[g] = 0;
		if (!used[g])
			continue;
		pango_layout_set_text(label, groups[g], -1);
		pango_layout_set_width(label, -1);
		pango_layout_get_pixel_size(label, &tw, &th);
		chip_x[g] = cx, chip_w[g] = tw + 22;
		rounded(cr, cx, panel_y + CHIP_Y, chip_w[g], CHIP_H, 7);
		cairo_set_source_rgba(cr, cfg.text.r, cfg.text.g, cfg.text.b, g == group ? 0.26 : 0.09);
		cairo_fill(cr);
		text(cr, label, groups[g], cx, panel_y + CHIP_Y + (CHIP_H - th) / 2.0, (int)chip_w[g], g == group ? cfg.text : cfg.muted);
		cx += chip_w[g] + 10;
	}
	cairo_rectangle(cr, panel_x + PAD, grid_y - 9, panel_w - 2 * PAD, 1);
	cairo_set_source_rgba(cr, cfg.text.r, cfg.text.g, cfg.text.b, 0.12);
	cairo_fill(cr);

	cairo_rectangle(cr, panel_x, grid_y, panel_w, view_h + PAD);
	cairo_clip(cr);
	for (int i = scroll / CELL_H * cols; i < napps && i / cols * CELL_H - scroll < view_h; i++)
		draw_app(cr, label, letter, i, grid_x + i % cols * CELL_W, grid_y + i / cols * CELL_H - scroll);
	if (!napps)
		text(cr, label, "No Results", panel_x, grid_y + view_h / 2.0 - th, panel_w, cfg.muted);
	g_object_unref(big);
	g_object_unref(label);
	g_object_unref(letter);
	cairo_destroy(cr);
	cairo_surface_destroy(target);

	b->busy = true;
	wl_surface_set_buffer_scale(surface, scale);
	wl_surface_attach(surface, b->wl, 0, 0);
	wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surface);
}

/* --- input ----------------------------------------------------------------- */

static void quit(void)
{
	wl_display_disconnect(display);
	exit(0);
}

/* Become the application: nothing of this program stays behind. */
static void launch(int i)
{
	wl_display_disconnect(display);
	execl("/bin/sh", "sh", "-c", apps[i].cmd, (char *)NULL);
	_exit(127);
}

static void select_app(int i)
{
	if (i != selected)
		dirty = true;
	selected = i;
}

/* Scroll so far that an entry is wholly in sight. */
static void show(int i)
{
	int top = i / cols * CELL_H;
	if (top < scroll)
		scroll = top;
	if (top + CELL_H > scroll + view_h)
		scroll = top + CELL_H - view_h;
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
	wl_fixed_t x, wl_fixed_t y)
{
	if (cursor_manager) {
		struct wp_cursor_shape_device_v1 *device = wp_cursor_shape_manager_v1_get_pointer(cursor_manager, p);
		wp_cursor_shape_device_v1_set_shape(device, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
		wp_cursor_shape_device_v1_destroy(device);
	}
	pointer_x = wl_fixed_to_double(x);
	pointer_y = wl_fixed_to_double(y);
	select_app(app_at(pointer_x, pointer_y));
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	pointer_x = wl_fixed_to_double(x);
	pointer_y = wl_fixed_to_double(y);
	select_app(app_at(pointer_x, pointer_y));
}

/* Acts on the release, and only after a press of our own: the release of the click that
 * opened us on the bar must not close us. */
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
	uint32_t button, uint32_t state)
{
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		pressed = true;
		return;
	}
	if (!pressed)
		return;
	int i = app_at(pointer_x, pointer_y);
	if (button == BTN_LEFT && i >= 0)
		launch(i);
	int g = chip_at(pointer_x, pointer_y);
	if (button == BTN_LEFT && g >= 0) {
		group = g == group ? -1 : g;
		search();
		return;
	}
	if (pointer_x >= panel_x && pointer_x < panel_x + panel_w && pointer_y >= panel_y && pointer_y < panel_y + panel_h)
		return; /* the panel itself: typing goes to the search line anyway */
	quit();
}

/* The wheel moves the grid; a step of a mouse wheel is a little more than half a row. */
static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value)
{
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL)
		return;
	int to = scroll + (int)(wl_fixed_to_double(value) * 4), last = max_scroll();
	to = to < 0 ? 0 : to > last ? last : to;
	if (to == scroll)
		return;
	scroll = to;
	selected = app_at(pointer_x, pointer_y);
	dirty = true;
}

static void pointer_frame(void *data, struct wl_pointer *p) {}
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t source) {}
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis) {}
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t discrete) {}

static const struct wl_pointer_listener pointer_listener = {
	pointer_enter, pointer_leave, pointer_motion, pointer_button, pointer_axis,
	pointer_frame, pointer_axis_source, pointer_axis_stop, pointer_axis_discrete,
};

/* The layout, to know which letter a key types. */
static void keyboard_keymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	char *map = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (map == MAP_FAILED)
		return;
	if (!xkb)
		xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *keymap = xkb ? xkb_keymap_new_from_string(xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
	munmap(map, size);
	if (!keymap)
		return;
	xkb_state_unref(keys);
	keys = xkb_state_new(keymap);
	xkb_keymap_unref(keymap);
}

/* Add what the key types to the query. False when it types nothing, or with Ctrl, Alt or Super. */
static bool type_key(uint32_t key)
{
	char typed[8];
	if (!keys || xkb_state_mod_name_is_active(keys, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0 ||
			xkb_state_mod_name_is_active(keys, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0 ||
			xkb_state_mod_name_is_active(keys, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)
		return false;
	int n = xkb_state_key_get_utf8(keys, key + 8, typed, sizeof typed);
	if (n < 1 || n >= (int)sizeof typed || (unsigned char)typed[0] < 0x20 || typed[0] == 0x7f ||
			strlen(query) + (size_t)n >= sizeof query || (typed[0] == ' ' && !query[0]))
		return false;
	strcat(query, typed);
	return true;
}

static void keyboard_enter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s,
	struct wl_array *keys) {}
static void keyboard_leave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {}

/* Key codes for the keys that sit in one place on every layout; any other key types into
 * the search field. Esc empties the field first, and closes when it is empty. */
static void keyboard_key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time,
	uint32_t key, uint32_t state)
{
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED)
		return;
	int per_page = cols * rows, step = 0;
	switch (key) {
	case KEY_ESC:
		if (!query[0])
			quit();
		query[0] = 0;
		search();
		return;
	case KEY_BACKSPACE:
		if (query[0]) {
			*g_utf8_find_prev_char(query, query + strlen(query)) = 0;
			search();
		}
		return;
	case KEY_ENTER:
	case KEY_KPENTER:
		if (selected >= 0)
			launch(selected);
		return;
	case KEY_LEFT: step = -1; break;
	case KEY_RIGHT: step = 1; break;
	case KEY_UP: step = -cols; break;
	case KEY_DOWN: step = cols; break;
	case KEY_PAGEUP: step = -per_page; break;
	case KEY_PAGEDOWN: step = per_page; break;
	default:
		if (type_key(key))
			search();
		return;
	}
	if (!napps)
		return;
	int i = selected < 0 ? scroll / CELL_H * cols : selected + step;
	i = i < 0 ? 0 : i >= napps ? napps - 1 : i;
	select_app(i);
	show(i);
	dirty = true;
}

static void keyboard_modifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
	uint32_t latched, uint32_t locked, uint32_t group)
{
	if (keys)
		xkb_state_update_mask(keys, depressed, latched, locked, 0, 0, group);
}
static void keyboard_repeat(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay) {}

static const struct wl_keyboard_listener keyboard_listener = {
	keyboard_keymap, keyboard_enter, keyboard_leave, keyboard_key, keyboard_modifiers, keyboard_repeat,
};

static void seat_capabilities(void *data, struct wl_seat *s, uint32_t caps)
{
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
		pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(pointer, &pointer_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
		keyboard = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
	}
}

static void seat_name(void *data, struct wl_seat *s, const char *name) {}

static const struct wl_seat_listener seat_listener = {seat_capabilities, seat_name};

/* --- surface --------------------------------------------------------------- */

static void surface_enter(void *data, struct wl_surface *s, struct wl_output *o) {}
static void surface_leave(void *data, struct wl_surface *s, struct wl_output *o) {}

/* shortcut: the scale comes from wl_compositor version 6 (vola-wm has it). An older
 * compositor never sends this and the grid is drawn at scale 1, enlarged by it. */
static void surface_scale(void *data, struct wl_surface *s, int32_t factor)
{
	if (factor == scale || factor < 1)
		return;
	scale = factor;
	for (int i = 0; i < nall; i++) {
		if (apps[i].picture)
			cairo_surface_destroy(apps[i].picture);
		apps[i].picture = NULL;
		apps[i].tried = false;
	}
	dirty = true;
}

static void surface_transform(void *data, struct wl_surface *s, uint32_t transform) {}

static const struct wl_surface_listener surface_listener = {
	surface_enter, surface_leave, surface_scale, surface_transform,
};

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	width = (int)w;
	height = (int)h;
	layout();
	if (scroll > max_scroll())
		scroll = max_scroll();
	dirty = true;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	quit();
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {layer_configure, layer_closed};

static void global_add(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	if (!strcmp(iface, wl_compositor_interface.name)) {
		compositor = wl_registry_bind(r, name, &wl_compositor_interface, version < 6 ? version : 6);
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
		seat = wl_registry_bind(r, name, &wl_seat_interface, version < 5 ? version : 5);
		wl_seat_add_listener(seat, &seat_listener, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
		shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) {
		cursor_manager = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
	}
}

static void global_remove(void *data, struct wl_registry *r, uint32_t name) {}

static const struct wl_registry_listener registry_listener = {global_add, global_remove};

/* --- configuration --------------------------------------------------------- */

static struct rgb colour(const char *hex)
{
	unsigned rgb[3];
	vola_rgb(hex, rgb);
	return (struct rgb){rgb[0] / 255.0, rgb[1] / 255.0, rgb[2] / 255.0};
}

/* The bar's configuration: the grid takes its font and four of its colours. */
static void load_config(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		perror(path);
		die("no configuration; run user.sh");
	}
	char line[256], *value;
	while (vola_conf_next(f, line, sizeof line, &value)) {
		if (!strcmp(line, "font"))
			snprintf(cfg.font, sizeof cfg.font, "%s", value);
		else if (!strcmp(line, "font_size"))
			snprintf(cfg.font_size, sizeof cfg.font_size, "%s", value);
		else if (!strcmp(line, "bg"))
			cfg.bg = colour(value);
		else if (!strcmp(line, "surface"))
			cfg.surface = colour(value);
		else if (!strcmp(line, "text"))
			cfg.text = colour(value);
		else if (!strcmp(line, "muted"))
			cfg.muted = colour(value);
	}
	fclose(f);
	if (!cfg.font[0] || !cfg.font_size[0])
		die("bar.conf names no font");
}

static void self_test(void)
{
	struct app a;
	char exec[] = "vola-files %U", two[] = "mpv --player-operation-mode=pseudo-gui -- %U", none[] = "foot";
	strip_codes(exec), strip_codes(two), strip_codes(none);
	assert(!strcmp(exec, "vola-files") && !strcmp(two, "mpv --player-operation-mode=pseudo-gui --") && !strcmp(none, "foot"));
	char line[] = "Web & Mail\tweb --new\tfirefox\tInternet\n", bare[] = "Top\tfoot htop\t\n", bad[] = "Nothing\t\t\n";
	assert(parse_line(line, &a) && !strcmp(a.name, "Web & Mail") && !strcmp(a.cmd, "web --new") && !strcmp(a.icon, "firefox"));
	assert(a.group == 3 && !strcmp(groups[3], "Internet"));
	assert(parse_line(bare, &a) && !strcmp(a.cmd, "foot htop") && !a.icon[0] && a.group == -1);
	assert(!parse_line(bad, &a));

	/* 1280 x 800: 7 columns, 4 rows and a part of the fifth; 50 entries need 8 rows. */
	width = 1280, height = 800, napps = nall = 50;
	layout();
	assert(cols == 7 && rows == 4 && view_h == 4 * CELL_H + PEEK && panel_w == 764 && panel_h == HEAD + view_h);
	assert(panel_x == 258 && panel_y == 118 && grid_x == 276 && grid_y == 230 && max_scroll() == 8 * CELL_H + PAD - view_h);
	assert(app_at(276, 230) == 0 && app_at(276 + CELL_W, 230 + CELL_H) == 8 && app_at(275, 230) == -1);
	assert(app_at(276 + 7 * CELL_W, 230) == -1 && app_at(276, 230 + view_h) == -1);
	scroll = CELL_H;
	assert(app_at(276, 230) == 7);
	show(49);
	assert(scroll == max_scroll() - PAD && app_at(276, 230 + view_h - 1) == 49);
	show(0);
	assert(scroll == 0);
	/* Three entries: one row, the panel as wide as before, and nothing to scroll. */
	napps = nall = 3;
	layout();
	assert(cols == 7 && rows == 1 && panel_w == 764 && panel_h == HEAD + CELL_H + PAD && max_scroll() == 0);
	chip_x[1] = 300, chip_w[1] = 80;
	assert(chip_at(300, panel_y + CHIP_Y) == 1 && chip_at(380, panel_y + CHIP_Y) == -1 && chip_at(300, panel_y + CHIP_Y - 1) == -1);
	chip_w[1] = 0;

	/* An icon comes from the first theme that has it; a theme's parents follow it. */
	char dir[] = "/tmp/vola-apps-XXXXXX", path[1024], cmd[512];
	assert(mkdtemp(dir));
	snprintf(cmd, sizeof cmd,
		"cd %s && mkdir -p icons/Vola/apps icons/Other/apps/scalable && "
		"printf '[Icon Theme]\\nInherits=Other,Missing\\n' >icons/Vola/index.theme && "
		"printf '[Icon Theme]\\nInherits=Vola\\n' >icons/Other/index.theme && "
		"touch icons/Vola/apps/own.svg icons/Other/apps/scalable/own.svg icons/Other/apps/scalable/theirs.svg",
		dir);
	assert(system(cmd) == 0);
	setenv("XDG_DATA_HOME", dir, 1);
	add_theme("Vola", 0);
	assert(nthemes == 2);
	assert(resolve("own", path, sizeof path) && strstr(path, "/icons/Vola/apps/own.svg"));
	assert(resolve("theirs", path, sizeof path) && strstr(path, "/icons/Other/apps/scalable/theirs.svg"));
	assert(!resolve("absent", path, sizeof path) && !resolve("", path, sizeof path));
	snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
	assert(system(cmd) == 0);
	/* A search keeps the entries that hold the text, in their order, and selects the first. */
	struct app three[] = {{.name = "Files", .order = 0, .group = 1}, {.name = "Firefox", .order = 1, .group = 3}, {.name = "Été", .order = 2, .group = -1}};
	apps = three, nall = 3;
	strcpy(query, "FI");
	search();
	assert(napps == 2 && selected == 0 && !strcmp(apps[0].name, "Files") && !strcmp(apps[1].name, "Firefox"));
	strcpy(query, "été");
	search();
	assert(napps == 1 && !strcmp(apps[0].name, "Été"));
	strcpy(query, "zz");
	search();
	assert(napps == 0 && selected == -1);
	query[0] = 0;
	search();
	assert(napps == 3 && selected == -1 && !strcmp(apps[2].name, "Été"));
	group = 3; /* one group alone */
	search();
	assert(napps == 1 && !strcmp(apps[0].name, "Firefox"));
	group = -1;
	search();
	assert(napps == 3);
	apps = NULL, napps = nall = 0;
	struct rgb c = colour("0A84FF");
	assert(c.r < 0.04 && c.g > 0.51 && c.g < 0.52 && c.b == 1);
	puts("vola-apps: self-test passed");
}

/* --- for the dock ---------------------------------------------------------- */

/* Take the field codes ("%U" and the like) out of a .desktop file's command. */
static void strip_codes(char *exec)
{
	for (char *p; (p = strchr(exec, '%'));) {
		char *end = p[1] ? p + 2 : p + 1;
		while (p > exec && p[-1] == ' ')
			p--;
		memmove(p, end, strlen(end) + 1);
	}
}

/* Name, command and icon name from the application's .desktop file; the user's own
 * directory first. Each is left as it is when the file does not say. */
static void desktop_entry(const char *id, char *name, char *exec, char *icon, size_t size)
{
	const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	char path[2][700];
	if (xdg && xdg[0])
		snprintf(path[0], sizeof path[0], "%s/applications/%s.desktop", xdg, id);
	else
		snprintf(path[0], sizeof path[0], "%s/.local/share/applications/%s.desktop", home ? home : "", id);
	snprintf(path[1], sizeof path[1], "/usr/share/applications/%s.desktop", id);
	for (int i = 0; i < 2; i++) {
		FILE *f = fopen(path[i], "r");
		if (!f)
			continue;
		char line[1024];
		bool main_group = false, terminal = false;
		while (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\r\n")] = 0;
			if (line[0] == '[')
				main_group = !strcmp(line, "[Desktop Entry]");
			else if (!main_group)
				continue;
			else if (!strncmp(line, "Name=", 5) && !name[0])
				snprintf(name, size, "%s", line + 5);
			else if (!strncmp(line, "Exec=", 5) && !exec[0])
				snprintf(exec, size, "%s", line + 5);
			else if (!strncmp(line, "Icon=", 5) && !icon[0])
				snprintf(icon, size, "%s", line + 5);
			else if (!strcmp(line, "Terminal=true"))
				terminal = true;
		}
		fclose(f);
		strip_codes(exec);
		if (terminal && exec[0] && strlen(exec) + 6 < size) {
			memmove(exec + 5, exec, strlen(exec) + 1);
			memcpy(exec, "foot ", 5);
		}
		return;
	}
}

/* One line per id: id, name, command, PNG file (empty if the theme has no icon). The
 * pictures are kept in ~/.cache/vola/dock and drawn only once. */
/* --search: every application with its command and a PNG of its icon, px pixels wide, for
 * the bar's search field. The pictures are kept as the grid's are. */
static int search_entries(int px)
{
	if (px < 16 || px > 512)
		return 2;
	add_theme("Vola", 0);
	load_apps();
	for (int i = 0; i < napps; i++) {
		char flat[200], file[1024], out[900] = "";
		snprintf(flat, sizeof flat, "%s", apps[i].icon);
		for (char *p = flat; *p; p++) /* an AppImage names a file, not an icon of the theme */
			if (*p == '/')
				*p = '_';
		if (flat[0])
			snprintf(out, sizeof out, "%s/grid-%s-%d.png", cache_dir(), flat, px);
		if (out[0] && access(out, R_OK) != 0) {
			cairo_surface_t *s = resolve(apps[i].icon, file, sizeof file) ? load_icon(file, px) : NULL;
			if (!s || cairo_surface_write_to_png(s, out) != CAIRO_STATUS_SUCCESS)
				out[0] = 0;
		}
		printf("%s\t%s\t%s\n", apps[i].name, apps[i].cmd, out);
	}
	return 0;
}

static int dock_entries(int px, int n, char **ids)
{
	const char *dir = cache_dir();
	if (px < 16 || px > 512)
		return 2;
	add_theme("Vola", 0);
	for (int i = 0; i < n; i++) {
		char name[160] = "", exec[160] = "", icon[160] = "", file[1024], out[800];
		const char *id = ids[i];
		if (strchr(id, '/') || strchr(id, '\t'))
			continue;
		if (!strcmp(id, "vola-apps")) { /* the grid itself has no .desktop file */
			strcpy(name, "Applications");
			strcpy(exec, "vola-apps");
			strcpy(icon, "view-app-grid");
		} else if (!strncmp(id, "vola-trash", 10)) { /* nor has the Trash, empty or full */
			strcpy(name, "Trash");
			strcpy(exec, "vola-files --trash");
			strcpy(icon, id[10] ? "user-trash-full" : "user-trash");
		} else {
			desktop_entry(id, name, exec, icon, sizeof name);
		}
		snprintf(out, sizeof out, "%s/%s-%d.png", dir, id, px);
		if (access(out, R_OK) != 0) {
			cairo_surface_t *s = resolve(icon[0] ? icon : id, file, sizeof file) ? load_icon(file, px) : NULL;
			if (!s || cairo_surface_write_to_png(s, out) != CAIRO_STATUS_SUCCESS)
				out[0] = 0;
		}
		printf("%s\t%s\t%s\t%s\n", id, name[0] ? name : id, exec[0] ? exec : id, out);
	}
	return 0;
}

/* One grid at a time: a second click on the button while the first grid is still
 * starting must not put another one behind it. The lock ends with this process, and
 * the application it becomes does not get it. */
static bool alone(void)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char path[512];
	snprintf(path, sizeof path, "%s/vola-apps.lock", dir ? dir : "/tmp");
	int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	return fd < 0 || flock(fd, LOCK_EX | LOCK_NB) == 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		self_test();
		return 0;
	}
	if (argc > 3 && !strcmp(argv[1], "--dock"))
		return dock_entries(atoi(argv[2]), argc - 3, argv + 3);
	if (argc > 2 && !strcmp(argv[1], "--search"))
		return search_entries(atoi(argv[2]));
	bool icons = argc > 1 && !strcmp(argv[1], "--icons");
	if (!icons && !alone())
		return 0;
	add_theme("Vola", 0);
	load_apps();
	if (icons) {
		for (int i = 0; i < napps; i++) {
			char path[1024];
			bool found = resolve(apps[i].icon, path, sizeof path);
			printf("%s\t%s\t%s\n", apps[i].name, apps[i].icon, found ? path : "(none: a letter is drawn)");
		}
		return 0;
	}
	if (!napps)
		die("app-menu --list gave no application");
	char path[512];
	vola_conf_path(path, sizeof path, argc > 1 ? argv[1] : NULL);
	load_config(path);

	display = wl_display_connect(NULL);
	if (!display)
		die("no Wayland display");
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!compositor || !shm || !shell)
		die("the compositor lacks wl_compositor, wl_shm or layer-shell");

	surface = wl_compositor_create_surface(compositor);
	wl_surface_add_listener(surface, &surface_listener, NULL);
	/* Above everything, the bar too, on the output the compositor picks (the one in use). */
	layer = zwlr_layer_shell_v1_get_layer_surface(shell, surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "apps");
	zwlr_layer_surface_v1_add_listener(layer, &layer_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(layer, -1);
	zwlr_layer_surface_v1_set_keyboard_interactivity(layer, 1);
	wl_surface_commit(surface);

	do {
		if (dirty)
			draw();
	} while (wl_display_dispatch(display) >= 0);
	return 0;
}
