/*
 * vola-wm: the Wayland compositor of the Vola desktop, on wlroots.
 *
 * It began as tinywl, the example compositor in the wlroots source (CC0), and does
 * what this desktop uses and no more: windows with a title bar of our own, the bar and
 * the menus (layer-shell), the lock screen (session-lock), idle, screenshots, the
 * clipboard tools, display settings, touch screens. No XWayland, no tablets, no
 * input methods.
 *
 * usage: vola-wm [-c CONFIG] [-s STARTUP-COMMAND] [-e EXIT-COMMAND]
 * The configuration is ~/.config/vola/wm.conf, which user.sh renders: "key value"
 * lines, and "bind KEYS ACTION" lines. SIGHUP reads it again.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <linux/input-event-codes.h>

#include <drm_fourcc.h>
#include <fcft/fcft.h>
#include <libinput.h>
#include <pixman.h>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/backend/session.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include "appmenu-protocol.h"

/* Logical pixels. The title bar: 12 px circles at a 20 px pitch, as the labwc theme had. */
enum { TITLE_H = 28, BORDER = 1, GRIP = 6, BUTTON = 20, DOT = 6, MAX_BINDS = 64, MAX_DEVICES = 16 };
/* A window's shadow: how far it reaches, how far it hangs down, and the side of the one
 * small picture all windows share (its middle is stretched). */
enum { SHADOW = 36, SHADOW_DROP = 10, SHADOW_R = 10, SHADOW_C = SHADOW + SHADOW_R, SHADOW_T = 2 * SHADOW_C + 2 };
enum { MOD_MASK = WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO };
enum cursor_mode { PASS, MOVE, RESIZE };
enum part { PART_NONE, PART_SURFACE, PART_TITLE, PART_CLOSE, PART_ICONIFY, PART_MAX, PART_EDGE };

struct bind {
	uint32_t mods;
	xkb_keysym_t sym;
	char action[256]; /* "@close" and the like, or a shell command */
	bool repeat; /* "bindr": runs again and again while the key is held (volume, brightness) */
};

static struct {
	char font[64], font_size[8];
	char menu[128]; /* the command of a right click on the desktop */
	uint32_t surface, border, text, muted, close, iconify, max; /* 0xRRGGBB */
	int radius, gap;
	double pointer_speed;
	bool tap, natural, shadows, left_handed, typing;
	char kb_options[64]; /* xkb options ("ctrl:nocaps"); empty: the environment's */
	int repeat_delay, repeat_rate; /* a held key: milliseconds, then times a second */
	char corners[4][256]; /* hot corners: top left, top right, bottom left, bottom right */
	struct bind binds[MAX_BINDS];
	int nbinds;
} cfg;

struct output {
	struct wl_list link;
	struct wlr_output *wlr;
	struct wlr_scene_output *scene;
	struct wlr_box usable; /* layout coordinates, without the bar's exclusive zone */
	struct wl_list layers[4]; /* struct layer, by zwlr_layer_shell_v1_layer */
	struct wl_listener frame, request_state, destroy;
};

struct layer {
	struct wl_list link;
	struct wlr_layer_surface_v1 *surface;
	struct wlr_scene_layer_surface_v1 *scene;
	struct output *output;
	struct wl_listener map, unmap, commit, destroy, new_popup;
};

/* A window. The frame tree holds the title bar, the border and the surface tree. */
struct view {
	struct wl_list link; /* views: front window first */
	struct wlr_xdg_toplevel *toplevel;
	struct wlr_scene_tree *frame, *content;
	struct wlr_scene_rect *grip, *sides[3]; /* left, right, bottom */
	struct wlr_scene_buffer *title, *shadow[8]; /* shadow: four corners, then top, bottom, left, right */
	struct wlr_foreign_toplevel_handle_v1 *handle;
	struct wlr_xdg_toplevel_decoration_v1 *deco;
	int x, y, w, h; /* the frame's place in the layout; the content's size */
	struct wlr_box saved; /* frame place and content size before maximize, snap or fullscreen */
	bool mapped, decorated, maximized, fullscreen, minimized, active;
	uint32_t tiled; /* enum wlr_edges, for a half-screen window */
	int title_w, title_scale; /* what the title picture was drawn for */
	bool title_active, title_hover;
	struct wl_listener map, unmap, commit, destroy, request_move, request_resize, request_maximize,
		request_fullscreen, request_minimize, set_title, set_app_id;
	struct wl_listener h_activate, h_close, h_minimize, h_maximize;
};

struct popup {
	struct wlr_xdg_popup *popup;
	struct wl_listener commit, destroy;
};

struct keyboard {
	struct wl_list link;
	struct wlr_keyboard *wlr;
	struct wl_listener modifiers, key, destroy;
};

struct lock_surface {
	struct wlr_session_lock_surface_v1 *surface;
	struct wlr_scene_tree *tree;
	struct wl_listener destroy;
};

/* A picture we drew ourselves (a title bar), as a buffer for the scene. */
struct pixels {
	struct wlr_buffer base;
	uint32_t *data;
};

static struct wl_display *display;
static struct wlr_backend *backend;
static struct wlr_session *session;
static struct wlr_renderer *renderer;
static struct wlr_allocator *allocator;
static struct wlr_scene *scene;
static struct wlr_scene_tree *layer_tree[4], *view_tree, *fullscreen_tree, *drag_tree, *lock_tree;
static struct wlr_scene_rect *lock_rect;
static struct wlr_output_layout *layout;
static struct wlr_output_manager_v1 *output_manager;
static struct wlr_cursor *cursor;
static struct wlr_xcursor_manager *cursor_manager;
static struct wlr_seat *seat;
static struct wlr_idle_notifier_v1 *idle;
static struct wlr_idle_inhibit_manager_v1 *idle_inhibit;
static struct wlr_foreign_toplevel_manager_v1 *foreign;
static struct wlr_session_lock_v1 *lock;
static bool locked, has_touch;

static struct wl_list outputs, views, keyboards;
static struct layer *keyboard_layer; /* a menu that holds the keyboard, or NULL */
static struct wlr_input_device *pointers[MAX_DEVICES];
static int npointers;

static enum cursor_mode cursor_mode;
static struct view *grabbed;
static double grab_x, grab_y; /* pointer minus frame position; or the pointer at the start of a resize */
static struct wlr_box grab_box; /* the frame's place and the content's size at the start of a resize */
static uint32_t grab_edges;
static double press_x, press_y; /* layout position of the surface that took a button press */
static struct view *cycling; /* Alt+Tab in progress */
static struct view *hovered; /* the window whose three buttons have the pointer */
static struct wlr_buffer *shadow_tile;
static uint32_t last_title_click;
static struct view *last_title_view;

static struct fcft_font *font;
static int font_scale;
static const char *config_path;

static void arrange(struct output *o);
static void update_focus(void);
static void view_place(struct view *v);
static void menu_publish(void);

/* --- small things ----------------------------------------------------------- */

static void spawn(const char *cmd)
{
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			setsid();
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

static uint32_t utf8_next(const char **s)
{
	const unsigned char *p = (const unsigned char *)*s;
	uint32_t c = *p++;
	int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
	if (more)
		c &= 0x3f >> more;
	while (more-- && (*p & 0xc0) == 0x80)
		c = c << 6 | (*p++ & 0x3f);
	*s = (const char *)p;
	return c;
}

static void colour(uint32_t rgb, float out[4])
{
	out[0] = (rgb >> 16 & 255) / 255.0f;
	out[1] = (rgb >> 8 & 255) / 255.0f;
	out[2] = (rgb & 255) / 255.0f;
	out[3] = 1;
}

static struct output *output_at(double x, double y)
{
	struct wlr_output *w = wlr_output_layout_output_at(layout, x, y);
	struct output *o;
	wl_list_for_each(o, &outputs, link)
		if (o->wlr == w)
			return o;
	return wl_list_empty(&outputs) ? NULL : wl_container_of(outputs.next, o, link);
}

static int max_scale(void)
{
	int s = 1;
	struct output *o;
	wl_list_for_each(o, &outputs, link)
		if (o->wlr->scale > s)
			s = (int)(o->wlr->scale + 0.99f);
	return s;
}

/* --- configuration ---------------------------------------------------------- */

/* "W-S-Left": W Super, A Alt, C Ctrl, S Shift, then a key name of xkbcommon. */
static bool parse_keys(const char *text, struct bind *b)
{
	b->mods = 0;
	while (text[0] && text[1] == '-') {
		switch (text[0]) {
		case 'W': b->mods |= WLR_MODIFIER_LOGO; break;
		case 'A': b->mods |= WLR_MODIFIER_ALT; break;
		case 'C': b->mods |= WLR_MODIFIER_CTRL; break;
		case 'S': b->mods |= WLR_MODIFIER_SHIFT; break;
		default: return false;
		}
		text += 2;
	}
	b->sym = xkb_keysym_to_lower(xkb_keysym_from_name(text, XKB_KEYSYM_CASE_INSENSITIVE));
	return b->sym != XKB_KEY_NoSymbol;
}

static void load_config(void)
{
	cfg.nbinds = 0;
	cfg.surface = 0x2C2C2E, cfg.border = 0x3A3A3C, cfg.text = 0xF5F5F7, cfg.muted = 0x98989D;
	cfg.close = 0xFF453A, cfg.iconify = 0xFFD60A, cfg.max = 0x32D74B;
	cfg.radius = 8, cfg.gap = 8, cfg.pointer_speed = 0, cfg.tap = true, cfg.natural = true, cfg.shadows = true;
	cfg.left_handed = false, cfg.typing = true, cfg.kb_options[0] = 0, cfg.repeat_delay = 600, cfg.repeat_rate = 25;
	memset(cfg.corners, 0, sizeof cfg.corners);
	strcpy(cfg.font, "sans");
	strcpy(cfg.font_size, "11");
	cfg.menu[0] = 0;
	FILE *f = fopen(config_path, "r");
	if (!f) {
		wlr_log(WLR_ERROR, "no %s; run user.sh. Super+Return opens a terminal", config_path);
		parse_keys("W-Return", &cfg.binds[0]);
		strcpy(cfg.binds[0].action, "foot");
		cfg.nbinds = 1;
		return;
	}
	const struct { const char *key; uint32_t *rgb; } colours[] = {
		{"surface", &cfg.surface}, {"border", &cfg.border}, {"text", &cfg.text}, {"muted", &cfg.muted},
		{"close", &cfg.close}, {"iconify", &cfg.iconify}, {"max", &cfg.max},
	};
	char line[512];
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		char *value = strchr(line, ' ');
		if (line[0] == '#' || !value)
			continue;
		*value++ = 0;
		for (size_t i = 0; i < sizeof colours / sizeof colours[0]; i++)
			if (!strcmp(line, colours[i].key))
				*colours[i].rgb = strtoul(value, NULL, 16);
		if (!strcmp(line, "menu"))
			snprintf(cfg.menu, sizeof cfg.menu, "%s", value);
		if (!strcmp(line, "font"))
			snprintf(cfg.font, sizeof cfg.font, "%s", value);
		else if (!strcmp(line, "font_size"))
			snprintf(cfg.font_size, sizeof cfg.font_size, "%s", value);
		else if (!strcmp(line, "radius"))
			cfg.radius = atoi(value);
		else if (!strcmp(line, "gap"))
			cfg.gap = atoi(value);
		else if (!strcmp(line, "pointer_speed"))
			cfg.pointer_speed = atof(value);
		else if (!strcmp(line, "tap"))
			cfg.tap = !strcmp(value, "yes");
		else if (!strcmp(line, "natural"))
			cfg.natural = !strcmp(value, "yes");
		else if (!strcmp(line, "shadows"))
			cfg.shadows = !strcmp(value, "yes");
		else if (!strcmp(line, "left_handed"))
			cfg.left_handed = !strcmp(value, "yes");
		else if (!strcmp(line, "typing"))
			cfg.typing = !strcmp(value, "yes");
		else if (!strcmp(line, "kb_options") && strcmp(value, "none"))
			snprintf(cfg.kb_options, sizeof cfg.kb_options, "%s", value);
		else if (!strcmp(line, "repeat_delay"))
			cfg.repeat_delay = atoi(value);
		else if (!strcmp(line, "repeat_rate"))
			cfg.repeat_rate = atoi(value);
		else if (!strncmp(line, "corner_", 7) && strcmp(value, "none")) {
			static const char *const names[] = {"tl", "tr", "bl", "br"};
			for (int i = 0; i < 4; i++)
				if (!strcmp(line + 7, names[i]))
					snprintf(cfg.corners[i], sizeof cfg.corners[i], "%s", value);
		}
		else if ((!strcmp(line, "bind") || !strcmp(line, "bindr")) && cfg.nbinds < MAX_BINDS) {
			char *action = strchr(value, ' ');
			if (!action)
				continue;
			*action++ = 0;
			struct bind *b = &cfg.binds[cfg.nbinds];
			if (parse_keys(value, b)) {
				snprintf(b->action, sizeof b->action, "%s", action);
				b->repeat = line[4] == 'r';
				cfg.nbinds++;
			} else {
				wlr_log(WLR_ERROR, "wm.conf: no such key: %s", value);
			}
		}
	}
	fclose(f);
	if (cfg.pointer_speed < -1 || cfg.pointer_speed > 1)
		cfg.pointer_speed = 0;
	if (cfg.repeat_delay < 100 || cfg.repeat_delay > 2000)
		cfg.repeat_delay = 600;
	if (cfg.repeat_rate < 1 || cfg.repeat_rate > 100)
		cfg.repeat_rate = 25;
}

/* Which hot corner of the box the point is in: 0 top left, 1 top right, 2 bottom left,
 * 3 bottom right; -1 none. Two pixels: a tablet or a virtual machine may stop short of the last one. */
static int corner_at(const struct wlr_box *b, double x, double y)
{
	bool left = x < b->x + 2, right = x >= b->x + b->width - 2, top = y < b->y + 2, bottom = y >= b->y + b->height - 2;
	return top && left ? 0 : top && right ? 1 : bottom && left ? 2 : bottom && right ? 3 : -1;
}

/* Speed and the side of the buttons for every pointer; tapping, scroll direction and the
 * rest while keys are typed for touchpads. */
static void configure_pointer(struct wlr_input_device *device)
{
	if (!wlr_input_device_is_libinput(device))
		return;
	struct libinput_device *d = wlr_libinput_get_device_handle(device);
	if (libinput_device_config_accel_is_available(d))
		libinput_device_config_accel_set_speed(d, cfg.pointer_speed);
	if (libinput_device_config_left_handed_is_available(d))
		libinput_device_config_left_handed_set(d, cfg.left_handed);
	if (libinput_device_config_dwt_is_available(d))
		libinput_device_config_dwt_set_enabled(d, cfg.typing ? LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);
	if (libinput_device_config_tap_get_finger_count(d) > 0) {
		libinput_device_config_tap_set_enabled(d, cfg.tap ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
		if (libinput_device_config_scroll_has_natural_scroll(d))
			libinput_device_config_scroll_set_natural_scroll_enabled(d, cfg.natural);
	}
}

/* --- title bars ------------------------------------------------------------- */

static void pixels_destroy(struct wlr_buffer *b)
{
	struct pixels *p = wl_container_of(b, p, base);
	wlr_buffer_finish(b);
	free(p->data);
	free(p);
}

static bool pixels_begin(struct wlr_buffer *b, uint32_t flags, void **data, uint32_t *format, size_t *stride)
{
	struct pixels *p = wl_container_of(b, p, base);
	*data = p->data;
	*format = DRM_FORMAT_ARGB8888;
	*stride = (size_t)b->width * 4;
	return true;
}

static void pixels_end(struct wlr_buffer *b) {}

static const struct wlr_buffer_impl pixels_impl = {
	.destroy = pixels_destroy, .begin_data_ptr_access = pixels_begin, .end_data_ptr_access = pixels_end,
};

/* Put a colour over a pixel with the given cover, 0 to 1 (premultiplied ARGB). */
static void blend(uint32_t *px, uint32_t rgb, double cover)
{
	if (cover <= 0)
		return;
	uint32_t a = (uint32_t)((cover > 1 ? 1 : cover) * 255 + 0.5), keep = 255 - a, out = 0;
	uint32_t src[4] = {rgb & 255, rgb >> 8 & 255, rgb >> 16 & 255, 255};
	for (int i = 0; i < 4; i++) {
		uint32_t old = *px >> (i * 8) & 255;
		out |= ((src[i] * a + old * keep + 127) / 255) << (i * 8);
	}
	*px = out;
}

/* A line from one point to another, with round ends. */
static void stroke(uint32_t *data, int w, int h, double x0, double y0, double x1, double y1, double half, uint32_t rgb, double strength)
{
	double dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
	for (int y = (int)(fmin(y0, y1) - half - 1); y <= (int)(fmax(y0, y1) + half + 1); y++)
		for (int x = (int)(fmin(x0, x1) - half - 1); x <= (int)(fmax(x0, x1) + half + 1); x++) {
			if (x < 0 || x >= w || y < 0 || y >= h)
				continue;
			double px = x + 0.5 - x0, py = y + 0.5 - y0, t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
			t = t < 0 ? 0 : t > 1 ? 1 : t;
			double d = sqrt((px - t * dx) * (px - t * dx) + (py - t * dy) * (py - t * dy)), cover = half - d + 0.5;
			blend(&data[y * w + x], rgb, (cover > 1 ? 1 : cover) * strength);
		}
}

/* The shadow of a box with round corners, as one small picture: black, densest under
 * the box, fading to nothing SHADOW pixels out. Every window shows pieces of it. */
static struct wlr_buffer *shadow_make(void)
{
	struct pixels *p = calloc(1, sizeof *p);
	p->data = calloc((size_t)SHADOW_T * SHADOW_T, 4);
	wlr_buffer_init(&p->base, &pixels_impl, SHADOW_T, SHADOW_T);
	for (int y = 0; y < SHADOW_T; y++)
		for (int x = 0; x < SHADOW_T; x++) {
			/* signed distance to the box, whose corners have the radius SHADOW_R; a soft edge:
			 * half dense where the box ends, as a blurred shadow is */
			double cx = x + 0.5, cy = y + 0.5, lo = SHADOW_C, hi = SHADOW_T - SHADOW_C;
			double qx = cx < lo ? lo - cx : cx > hi ? cx - hi : 0, qy = cy < lo ? lo - cy : cy > hi ? cy - hi : 0;
			double in = fmax(fmax(lo - cx, cx - hi), fmax(lo - cy, cy - hi)); /* below zero in the middle */
			double d = sqrt(qx * qx + qy * qy) + fmin(in, 0) - SHADOW_R, t = (SHADOW - d) / (SHADOW + SHADOW_R);
			t = t < 0 ? 0 : t > 1 ? 1 : t;
			p->data[y * SHADOW_T + x] = (uint32_t)(0.32 * t * t * 255 + 0.5) << 24;
		}
	return &p->base;
}

static bool no_input(struct wlr_scene_buffer *b, double *sx, double *sy) { return false; }

/* How much of a pixel lies inside a bar whose two top corners are rounded with radius r. */
static double bar_cover(int x, int y, int w, double r)
{
	double cx = x + 0.5, cy = y + 0.5, ox = cx < r ? r - cx : cx > w - r ? cx - (w - r) : 0;
	if (ox <= 0 || cy >= r)
		return 1;
	return r - sqrt(ox * ox + (r - cy) * (r - cy)) + 0.5;
}

static void draw_text(pixman_image_t *dst, const char *text, int x, int baseline, int max_w, uint32_t rgb)
{
	pixman_color_t c = {(rgb >> 16 & 255) * 257, (rgb >> 8 & 255) * 257, (rgb & 255) * 257, 0xffff};
	pixman_image_t *fill = pixman_image_create_solid_fill(&c);
	int start = x;
	while (*text) {
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, utf8_next(&text), FCFT_SUBPIXEL_NONE);
		if (!g)
			continue;
		if (x + g->advance.x - start > max_w)
			break;
		if (pixman_image_get_format(g->pix) == PIXMAN_a8r8g8b8)
			pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, dst, 0, 0, 0, 0, x + g->x, baseline - g->y, g->width, g->height);
		else
			pixman_image_composite32(PIXMAN_OP_OVER, fill, g->pix, dst, 0, 0, 0, 0, x + g->x, baseline - g->y, g->width, g->height);
		x += g->advance.x;
	}
	pixman_image_unref(fill);
}

static int text_width(const char *text)
{
	int w = 0;
	while (*text) {
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, utf8_next(&text), FCFT_SUBPIXEL_NONE);
		w += g ? g->advance.x : 0;
	}
	return w;
}

static void load_font(int scale)
{
	char name[96], dpi[32];
	snprintf(name, sizeof name, "%s:size=%s:weight=semibold", cfg.font, cfg.font_size); /* titles are a little heavy, as on a Mac */
	snprintf(dpi, sizeof dpi, "dpi=%d", 96 * scale);
	struct fcft_font *f = fcft_from_name(1, (const char *[]){name}, dpi);
	if (!f)
		f = fcft_from_name(1, (const char *[]){"sans:size=11"}, dpi);
	if (font)
		fcft_destroy(font);
	font = f;
	font_scale = scale;
}

static bool own_title(struct view *v);

/* The title bar as a picture: the surface colour with a border line, round top corners
 * unless the window fills the screen, three dots at the left, the title in the middle. */
static void draw_title(struct view *v)
{
	int s = max_scale(), w = (v->w + 2 * BORDER) * s, h = TITLE_H * s;
	if (font_scale != s || !font)
		load_font(s);
	if (w <= 0 || !font)
		return;
	struct pixels *p = calloc(1, sizeof *p);
	p->data = calloc((size_t)w * h, 4);
	wlr_buffer_init(&p->base, &pixels_impl, w, h);
	double r = v->maximized || v->tiled ? 0 : cfg.radius * s;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			uint32_t *px = &p->data[y * w + x];
			blend(px, cfg.border, bar_cover(x, y, w, r));
			/* the same shape, one border width smaller, in the surface colour */
			if (x >= BORDER * s && x < w - BORDER * s && y >= BORDER * s)
				blend(px, cfg.surface, bar_cover(x - BORDER * s, y - BORDER * s, w - 2 * BORDER * s, r > 0 ? r - BORDER * s : 0));
		}
	const uint32_t dots[3] = {cfg.close, cfg.iconify, cfg.max};
	for (int i = 0; i < 3; i++) {
		double cx = (8 + BUTTON * i + BUTTON / 2.0) * s, cy = h / 2.0, rr = DOT * s;
		for (int y = (int)(cy - rr - 1); y <= (int)(cy + rr + 1); y++)
			for (int x = (int)(cx - rr - 1); x <= (int)(cx + rr + 1); x++)
				if (x >= 0 && x < w && y >= 0 && y < h)
					blend(&p->data[y * w + x], v->active || v == hovered ? dots[i] : cfg.border,
						rr - sqrt((x + 0.5 - cx) * (x + 0.5 - cx) + (y + 0.5 - cy) * (y + 0.5 - cy)) + 0.5);
	}
	if (v == hovered) { /* under the pointer the buttons say what they do: close, minimize, zoom */
		double cy = h / 2.0, a = 3 * s, half = 0.6 * s;
		for (int i = 0; i < 3; i++) {
			double cx = (8 + BUTTON * i + BUTTON / 2.0) * s;
			if (i == 0) {
				stroke(p->data, w, h, cx - a * 0.8, cy - a * 0.8, cx + a * 0.8, cy + a * 0.8, half, 0, 0.6);
				stroke(p->data, w, h, cx - a * 0.8, cy + a * 0.8, cx + a * 0.8, cy - a * 0.8, half, 0, 0.6);
			} else {
				stroke(p->data, w, h, cx - a, cy, cx + a, cy, half, 0, 0.6);
				if (i == 2)
					stroke(p->data, w, h, cx, cy - a, cx, cy + a, half, 0, 0.6);
			}
		}
	}
	const char *title = v->toplevel->title ? v->toplevel->title : "";
	if (own_title(v))
		title = "";
	int side = (8 + 3 * BUTTON + 8) * s, room = w - 2 * side, tw = text_width(title);
	if (room > 0) {
		pixman_image_t *img = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, w, h, p->data, w * 4);
		int x = tw <= room ? (w - tw) / 2 : side;
		draw_text(img, title, x, (h + font->ascent - font->descent) / 2, room, v->active ? cfg.text : cfg.muted);
		pixman_image_unref(img);
	}
	wlr_scene_buffer_set_buffer(v->title, &p->base);
	wlr_scene_buffer_set_dest_size(v->title, v->w + 2 * BORDER, TITLE_H);
	wlr_buffer_drop(&p->base);
	v->title_w = v->w, v->title_scale = s, v->title_active = v->active, v->title_hover = v == hovered;
}

/* Lay the frame out around the content, for the size the client has drawn. */
static void view_decorate(struct view *v, bool redraw)
{
	bool show = v->decorated && !v->fullscreen;
	int top = show ? TITLE_H : 0, b = show ? BORDER : 0;
	struct wlr_box *geo = &v->toplevel->base->geometry;
	wlr_scene_node_set_position(&v->content->node, b - geo->x, top - geo->y);
	wlr_scene_node_set_enabled(&v->title->node, show);
	wlr_scene_node_set_enabled(&v->grip->node, show && !v->maximized);
	for (int i = 0; i < 3; i++)
		wlr_scene_node_set_enabled(&v->sides[i]->node, show);
	bool shade = cfg.shadows && show && !v->maximized && !v->tiled;
	for (int i = 0; i < 8; i++)
		wlr_scene_node_set_enabled(&v->shadow[i]->node, shade);
	if (shade) {
		/* The shared picture in nine pieces, the middle one left out: corners as they are,
		 * the sides stretched. It hangs SHADOW_DROP below the window, as light from above. */
		int fw = v->w + 2 * BORDER, fh = v->h + TITLE_H + BORDER, c = SHADOW_C, t = SHADOW_T, e = SHADOW, r = SHADOW_R, d = SHADOW_DROP;
		int mw = fw - 2 * r > 0 ? fw - 2 * r : 1, mh = fh - 2 * r > 0 ? fh - 2 * r : 1;
		const struct { int sx, sy, sw, sh, x, y, w, h; } part[8] = {
			{0, 0, c, c, -e, -e + d, c, c}, {t - c, 0, c, c, fw - r, -e + d, c, c},
			{0, t - c, c, c, -e, fh - r + d, c, c}, {t - c, t - c, c, c, fw - r, fh - r + d, c, c},
			{c, 0, 2, e, r, -e + d, mw, e}, {c, t - e - d, 2, e + d, r, fh, mw, e + d},
			{0, c, e, 2, -e, r + d, e, mh}, {t - e, c, e, 2, fw, r + d, e, mh},
		};
		for (int i = 0; i < 8; i++) {
			wlr_scene_buffer_set_source_box(v->shadow[i], &(struct wlr_fbox){part[i].sx, part[i].sy, part[i].sw, part[i].sh});
			wlr_scene_buffer_set_dest_size(v->shadow[i], part[i].w, part[i].h);
			wlr_scene_node_set_position(&v->shadow[i]->node, part[i].x, part[i].y);
			wlr_scene_buffer_set_opacity(v->shadow[i], v->active ? 1 : 0.5f);
		}
	}
	if (!show)
		return;
	wlr_scene_rect_set_size(v->grip, v->w + 2 * BORDER + 2 * GRIP, v->h + TITLE_H + BORDER + 2 * GRIP);
	wlr_scene_rect_set_size(v->sides[0], BORDER, v->h);
	wlr_scene_rect_set_size(v->sides[1], BORDER, v->h);
	wlr_scene_rect_set_size(v->sides[2], v->w + 2 * BORDER, BORDER);
	wlr_scene_node_set_position(&v->sides[0]->node, 0, TITLE_H);
	wlr_scene_node_set_position(&v->sides[1]->node, BORDER + v->w, TITLE_H);
	wlr_scene_node_set_position(&v->sides[2]->node, 0, TITLE_H + v->h);
	if (redraw || v->title_w != v->w || v->title_scale != max_scale() || v->title_active != v->active ||
			v->title_hover != (v == hovered))
		draw_title(v);
}

/* --- windows ---------------------------------------------------------------- */

static int frame_top(struct view *v) { return v->decorated && !v->fullscreen ? TITLE_H : 0; }
static int frame_side(struct view *v) { return v->decorated && !v->fullscreen ? BORDER : 0; }

static void view_move(struct view *v, int x, int y)
{
	v->x = x, v->y = y;
	wlr_scene_node_set_position(&v->frame->node, x, y);
}

/* Give the window a frame box: its place, and the content size that fits in it. */
static void view_set_box(struct view *v, struct wlr_box box)
{
	view_move(v, box.x, box.y);
	int w = box.width - 2 * frame_side(v), h = box.height - frame_top(v) - frame_side(v);
	wlr_xdg_toplevel_set_size(v->toplevel, w > 1 ? w : 1, h > 1 ? h : 1);
}

static struct wlr_box view_frame_box(struct view *v)
{
	return (struct wlr_box){v->x, v->y, v->w + 2 * frame_side(v), v->h + frame_top(v) + frame_side(v)};
}

static struct output *view_output(struct view *v)
{
	return output_at(v->x + v->w / 2.0, v->y + v->h / 2.0);
}

static struct view *top_view(void)
{
	struct view *v;
	wl_list_for_each(v, &views, link)
		if (v->mapped && !v->minimized)
			return v;
	return NULL;
}

static void view_set_active(struct view *v, bool active)
{
	if (v->active == active)
		return;
	v->active = active;
	wlr_xdg_toplevel_set_activated(v->toplevel, active);
	wlr_foreign_toplevel_handle_v1_set_activated(v->handle, active);
	view_decorate(v, false);
	menu_publish();
}

/* --- application menus ------------------------------------------------------ */

/* An application may say where its menu is on D-Bus (the appmenu protocol; Firefox and Qt
 * do). The bar shows the focused window's menu, so that window's address is kept in the
 * file $XDG_RUNTIME_DIR/vola-menu, "service path" or an empty line, which the bar watches. */
struct appmenu {
	struct wl_list link;
	struct wlr_surface *surface; /* NULL once the surface is gone */
	struct wl_listener surface_destroy;
	char service[96], path[160];
};
static struct wl_list appmenus;

static void menu_publish(void)
{
	static char last[280] = "?";
	char now[280] = "\n";
	struct view *v;
	struct appmenu *m;
	wl_list_for_each(v, &views, link) {
		if (!v->active)
			continue;
		wl_list_for_each(m, &appmenus, link)
			if (m->surface == v->toplevel->base->surface && m->service[0])
				snprintf(now, sizeof now, "%s %s\n", m->service, m->path);
		break;
	}
	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (!strcmp(now, last) || !dir)
		return;
	char file[256];
	snprintf(file, sizeof file, "%s/vola-menu", dir);
	FILE *f = fopen(file, "w");
	if (!f)
		return;
	fputs(now, f);
	fclose(f);
	strcpy(last, now);
}

/* The window of Files that shows a folder has the folder's name in its toolbar, as the Finder
 * has, so its title bar stays empty. It is the one window that names this menu. */
static bool own_title(struct view *v)
{
	struct appmenu *m;
	wl_list_for_each(m, &appmenus, link)
		if (m->surface == v->toplevel->base->surface && !strcmp(m->path, "/vola/files/menu"))
			return true;
	return false;
}

static void appmenu_set_address(struct wl_client *c, struct wl_resource *r, const char *service, const char *path)
{
	struct appmenu *m = wl_resource_get_user_data(r);
	/* Both go into one line of a file: no blanks, no line breaks. */
	if (strpbrk(service, " \n") || strpbrk(path, " \n"))
		service = path = "";
	snprintf(m->service, sizeof m->service, "%s", service);
	snprintf(m->path, sizeof m->path, "%s", path);
	struct view *v;
	wl_list_for_each(v, &views, link)
		if (v->mapped && !v->minimized && v->toplevel->base->surface == m->surface)
			view_decorate(v, true); /* the title bar again: see own_title */
	menu_publish();
}
static void appmenu_release(struct wl_client *c, struct wl_resource *r)
{
	wl_resource_destroy(r);
}
static const struct org_kde_kwin_appmenu_interface appmenu_impl = {appmenu_set_address, appmenu_release};

static void appmenu_gone(struct wl_resource *r)
{
	struct appmenu *m = wl_resource_get_user_data(r);
	wl_list_remove(&m->link);
	wl_list_remove(&m->surface_destroy.link);
	free(m);
	menu_publish();
}
static void appmenu_surface_destroy(struct wl_listener *listener, void *data)
{
	struct appmenu *m = wl_container_of(listener, m, surface_destroy);
	m->surface = NULL;
	wl_list_remove(&m->surface_destroy.link);
	wl_list_init(&m->surface_destroy.link);
}

static void appmenu_create(struct wl_client *c, struct wl_resource *manager, uint32_t id, struct wl_resource *surface)
{
	struct appmenu *m = calloc(1, sizeof *m);
	struct wl_resource *r = wl_resource_create(c, &org_kde_kwin_appmenu_interface, wl_resource_get_version(manager), id);
	if (!m || !r) {
		free(m);
		wl_client_post_no_memory(c);
		return;
	}
	m->surface = wlr_surface_from_resource(surface);
	m->surface_destroy.notify = appmenu_surface_destroy;
	wl_signal_add(&m->surface->events.destroy, &m->surface_destroy);
	wl_list_insert(&appmenus, &m->link);
	wl_resource_set_implementation(r, &appmenu_impl, m, appmenu_gone);
}
static const struct org_kde_kwin_appmenu_manager_interface appmenu_manager_impl = {appmenu_create, appmenu_release};

static void appmenu_bind(struct wl_client *c, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *r = wl_resource_create(c, &org_kde_kwin_appmenu_manager_interface, (int)version, id);
	if (r)
		wl_resource_set_implementation(r, &appmenu_manager_impl, NULL, NULL);
	else
		wl_client_post_no_memory(c);
}

/* Bring a window to the front and give it the keyboard. */
static void view_focus(struct view *v)
{
	if (!v || !v->mapped)
		return;
	if (v->minimized) {
		v->minimized = false;
		wlr_scene_node_set_enabled(&v->frame->node, true);
		wlr_foreign_toplevel_handle_v1_set_minimized(v->handle, false);
	}
	wlr_scene_node_raise_to_top(&v->frame->node);
	wl_list_remove(&v->link);
	wl_list_insert(&views, &v->link);
	/* A window that comes to the front takes the keys from a surface that has them only
	 * because it was clicked (the desktop's files); not from a menu that asked for them all. */
	if (keyboard_layer && keyboard_layer->surface->current.keyboard_interactive ==
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND)
		keyboard_layer = NULL;
	update_focus();
}

static void view_minimize(struct view *v, bool minimized)
{
	if (!minimized) {
		view_focus(v);
		return;
	}
	v->minimized = true;
	wlr_scene_node_set_enabled(&v->frame->node, false);
	wlr_foreign_toplevel_handle_v1_set_minimized(v->handle, true);
	/* behind the others, so Alt+Tab reaches it last */
	wl_list_remove(&v->link);
	wl_list_insert(views.prev, &v->link);
	update_focus();
}

/* Maximized, half the screen, fullscreen, or back to where it was. */
static void view_place(struct view *v)
{
	struct output *o = view_output(v);
	if (!o)
		return;
	struct wlr_box box, full;
	wlr_output_layout_get_box(layout, o->wlr, &full);
	if (v->fullscreen) {
		box = full;
	} else if (v->maximized) {
		box = o->usable;
	} else if (v->tiled) {
		int half = (o->usable.width - 3 * cfg.gap) / 2;
		box = (struct wlr_box){o->usable.x + cfg.gap, o->usable.y + cfg.gap, half, o->usable.height - 2 * cfg.gap};
		if (v->tiled & WLR_EDGE_RIGHT)
			box.x += half + cfg.gap;
	} else {
		box = (struct wlr_box){v->saved.x, v->saved.y, v->saved.width + 2 * frame_side(v),
			v->saved.height + frame_top(v) + frame_side(v)};
	}
	wlr_xdg_toplevel_set_fullscreen(v->toplevel, v->fullscreen);
	wlr_xdg_toplevel_set_maximized(v->toplevel, v->maximized);
	wlr_xdg_toplevel_set_tiled(v->toplevel, v->tiled ? (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | v->tiled) : 0);
	wlr_foreign_toplevel_handle_v1_set_maximized(v->handle, v->maximized);
	wlr_foreign_toplevel_handle_v1_set_fullscreen(v->handle, v->fullscreen);
	view_set_box(v, box);
	view_decorate(v, true);
}

static void view_set_state(struct view *v, bool maximized, uint32_t tiled, bool fullscreen)
{
	if (!v->maximized && !v->tiled && !v->fullscreen)
		v->saved = (struct wlr_box){v->x, v->y, v->w, v->h};
	v->maximized = maximized, v->tiled = tiled, v->fullscreen = fullscreen;
	if (v->mapped) {
		view_place(v);
		update_focus(); /* above the bar, or back under it */
	}
}

static void view_close(struct view *v)
{
	wlr_xdg_toplevel_send_close(v->toplevel);
}

static void begin_interactive(struct view *v, enum cursor_mode mode, uint32_t edges)
{
	if (v->fullscreen || locked)
		return;
	if ((v->maximized || v->tiled) && mode == RESIZE)
		return;
	grabbed = v;
	cursor_mode = mode;
	grab_x = cursor->x - v->x, grab_y = cursor->y - v->y;
	grab_box.x = (int)cursor->x, grab_box.y = (int)cursor->y; /* for a move: where the press was */
	if (mode == RESIZE) {
		grab_x = cursor->x, grab_y = cursor->y;
		grab_box = (struct wlr_box){v->x, v->y, v->w, v->h};
		grab_edges = edges;
		wlr_xdg_toplevel_set_resizing(v->toplevel, true);
	}
	wlr_seat_pointer_clear_focus(seat);
}

static void end_interactive(void)
{
	if (grabbed && cursor_mode == RESIZE)
		wlr_xdg_toplevel_set_resizing(grabbed->toplevel, false);
	cursor_mode = PASS;
	grabbed = NULL;
}

static void view_map(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, map);
	struct wlr_box *geo = &v->toplevel->base->geometry;
	v->mapped = true;
	v->w = geo->width, v->h = geo->height;
	/* A client that draws its own title bar and shadow says so with a geometry inside its
	 * surface, and never asks for decoration. Everything else gets our frame. */
	v->decorated = v->deco || !(geo->x > 0 || geo->y > 0);
	struct output *o = output_at(cursor->x, cursor->y);
	struct wlr_box area = o ? o->usable : (struct wlr_box){0, 0, 1024, 768};
	struct wlr_box frame = view_frame_box(v);
	int n = wl_list_length(&views) % 8;
	int x = area.x + (area.width - frame.width) / 2 + n * 24, y = area.y + (area.height - frame.height) / 2 + n * 24;
	if (v->toplevel->parent && v->toplevel->parent->base->data) {
		struct view *parent;
		wl_list_for_each(parent, &views, link)
			if (parent->toplevel == v->toplevel->parent) {
				x = parent->x + (parent->w - v->w) / 2;
				y = parent->y + (parent->h - v->h) / 2;
			}
	}
	/* inside the free part of the screen where it fits: not under the bar */
	if (x + frame.width > area.x + area.width)
		x = area.x + area.width - frame.width;
	if (y + frame.height > area.y + area.height)
		y = area.y + area.height - frame.height;
	view_move(v, x < area.x ? area.x : x, y < area.y ? area.y : y);
	wl_list_insert(&views, &v->link);
	wlr_scene_node_set_enabled(&v->frame->node, true);
	if (o)
		wlr_foreign_toplevel_handle_v1_output_enter(v->handle, o->wlr);
	if (v->toplevel->requested.fullscreen || v->toplevel->requested.maximized)
		view_set_state(v, v->toplevel->requested.maximized, 0, v->toplevel->requested.fullscreen);
	view_decorate(v, true);
	view_focus(v);
}

static void view_unmap(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, unmap);
	if (v == grabbed)
		end_interactive();
	if (v == cycling)
		cycling = NULL;
	if (v == last_title_view)
		last_title_view = NULL;
	if (v == hovered)
		hovered = NULL;
	v->mapped = false;
	v->active = false;
	menu_publish();
	wl_list_remove(&v->link);
	wl_list_init(&v->link);
	wlr_scene_node_set_enabled(&v->frame->node, false);
	update_focus();
}

static void view_commit(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, commit);
	if (v->toplevel->base->initial_commit) {
		if (v->deco)
			wlr_xdg_toplevel_decoration_v1_set_mode(v->deco, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
		wlr_xdg_toplevel_set_wm_capabilities(v->toplevel, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE |
			WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE);
		wlr_xdg_toplevel_set_size(v->toplevel, 0, 0);
		return;
	}
	if (!v->mapped)
		return;
	struct wlr_box *geo = &v->toplevel->base->geometry;
	v->w = geo->width, v->h = geo->height;
	if (v == grabbed && cursor_mode == RESIZE) {
		/* Pulled by its left or top edge: the opposite edge stays where it was. */
		int x = grab_edges & WLR_EDGE_LEFT ? grab_box.x + grab_box.width - v->w : grab_box.x;
		int y = grab_edges & WLR_EDGE_TOP ? grab_box.y + grab_box.height - v->h : grab_box.y;
		view_move(v, x, y);
	}
	view_decorate(v, false); /* it draws the title again when the width changed; the height is not in it */
}

static void view_destroy(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, destroy);
	struct wl_listener *all[] = {&v->map, &v->unmap, &v->commit, &v->destroy, &v->request_move, &v->request_resize,
		&v->request_maximize, &v->request_fullscreen, &v->request_minimize, &v->set_title, &v->set_app_id,
		&v->h_activate, &v->h_close, &v->h_minimize, &v->h_maximize};
	for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
		wl_list_remove(&all[i]->link);
	wlr_foreign_toplevel_handle_v1_destroy(v->handle);
	v->toplevel->base->data = NULL; /* the decoration object outlives us */
	wlr_scene_node_destroy(&v->frame->node);
	free(v);
}

static void view_request_move(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, request_move);
	struct wlr_xdg_toplevel_move_event *e = data;
	if (v->mapped && wlr_seat_validate_pointer_grab_serial(seat, v->toplevel->base->surface, e->serial))
		begin_interactive(v, MOVE, 0);
}

static void view_request_resize(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, request_resize);
	struct wlr_xdg_toplevel_resize_event *e = data;
	if (v->mapped && wlr_seat_validate_pointer_grab_serial(seat, v->toplevel->base->surface, e->serial))
		begin_interactive(v, RESIZE, e->edges);
}

static void view_request_maximize(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, request_maximize);
	if (v->mapped)
		view_set_state(v, v->toplevel->requested.maximized, 0, v->fullscreen);
	else if (v->toplevel->base->initialized)
		wlr_xdg_surface_schedule_configure(v->toplevel->base);
}

static void view_request_fullscreen(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, request_fullscreen);
	if (v->mapped)
		view_set_state(v, v->maximized, v->tiled, v->toplevel->requested.fullscreen);
	else if (v->toplevel->base->initialized)
		wlr_xdg_surface_schedule_configure(v->toplevel->base);
}

static void view_request_minimize(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, request_minimize);
	if (v->mapped)
		view_minimize(v, v->toplevel->requested.minimized);
}

static void view_set_title(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, set_title);
	wlr_foreign_toplevel_handle_v1_set_title(v->handle, v->toplevel->title ? v->toplevel->title : "");
	if (v->mapped && v->minimized)
		v->title_w = -1; /* out of sight: drawn when it comes back */
	else if (v->mapped)
		view_decorate(v, true);
}

static void view_set_app_id(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, set_app_id);
	wlr_foreign_toplevel_handle_v1_set_app_id(v->handle, v->toplevel->app_id ? v->toplevel->app_id : "");
}

/* What the bar asks for: a click on a window's name. */
static void handle_activate(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, h_activate);
	view_focus(v);
}

static void handle_close(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, h_close);
	view_close(v);
}

static void handle_minimize(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, h_minimize);
	struct wlr_foreign_toplevel_handle_v1_minimized_event *e = data;
	if (v->mapped)
		view_minimize(v, e->minimized);
}

static void handle_maximize(struct wl_listener *listener, void *data)
{
	struct view *v = wl_container_of(listener, v, h_maximize);
	struct wlr_foreign_toplevel_handle_v1_maximized_event *e = data;
	if (v->mapped)
		view_set_state(v, e->maximized, 0, v->fullscreen);
}

static void new_toplevel(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel *t = data;
	struct view *v = calloc(1, sizeof *v);
	float clear[4] = {0, 0, 0, 0}, line[4];
	colour(cfg.border, line);
	v->toplevel = t;
	wl_list_init(&v->link);
	v->frame = wlr_scene_tree_create(view_tree);
	v->frame->node.data = v;
	wlr_scene_node_set_enabled(&v->frame->node, false);
	if (!shadow_tile)
		shadow_tile = shadow_make();
	for (int i = 0; i < 8; i++) { /* under everything else of the window; the pointer goes through */
		v->shadow[i] = wlr_scene_buffer_create(v->frame, shadow_tile);
		v->shadow[i]->point_accepts_input = no_input;
	}
	/* An unseen margin around the frame: where the pointer takes hold to resize. */
	v->grip = wlr_scene_rect_create(v->frame, 0, 0, clear);
	wlr_scene_node_set_position(&v->grip->node, -GRIP, -GRIP);
	for (int i = 0; i < 3; i++)
		v->sides[i] = wlr_scene_rect_create(v->frame, 0, 0, line);
	v->title = wlr_scene_buffer_create(v->frame, NULL);
	v->content = wlr_scene_xdg_surface_create(v->frame, t->base);
	t->base->data = v->content;
	v->handle = wlr_foreign_toplevel_handle_v1_create(foreign);

#define LISTEN(signal, member, fn) (v->member.notify = fn, wl_signal_add(signal, &v->member))
	LISTEN(&t->base->surface->events.map, map, view_map);
	LISTEN(&t->base->surface->events.unmap, unmap, view_unmap);
	LISTEN(&t->base->surface->events.commit, commit, view_commit);
	LISTEN(&t->events.destroy, destroy, view_destroy);
	LISTEN(&t->events.request_move, request_move, view_request_move);
	LISTEN(&t->events.request_resize, request_resize, view_request_resize);
	LISTEN(&t->events.request_maximize, request_maximize, view_request_maximize);
	LISTEN(&t->events.request_fullscreen, request_fullscreen, view_request_fullscreen);
	LISTEN(&t->events.request_minimize, request_minimize, view_request_minimize);
	LISTEN(&t->events.set_title, set_title, view_set_title);
	LISTEN(&t->events.set_app_id, set_app_id, view_set_app_id);
	LISTEN(&v->handle->events.request_activate, h_activate, handle_activate);
	LISTEN(&v->handle->events.request_close, h_close, handle_close);
	LISTEN(&v->handle->events.request_minimize, h_minimize, handle_minimize);
	LISTEN(&v->handle->events.request_maximize, h_maximize, handle_maximize);
#undef LISTEN
}

static struct view *view_from_toplevel(struct wlr_xdg_toplevel *t)
{
	struct wlr_scene_tree *content = t->base->data;
	return content ? content->node.parent->node.data : NULL;
}

/* Title bars are ours: every client that asks is told "server side". */
static void decoration_destroy(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *d = data;
	struct view *v = view_from_toplevel(d->toplevel);
	if (v)
		v->deco = NULL;
	wl_list_remove(&listener[0].link);
	wl_list_remove(&listener[1].link); /* request_mode */
	free(listener);
}

static void decoration_mode(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *d = data;
	if (d->toplevel->base->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(d, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void new_decoration(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *d = data;
	struct view *v = view_from_toplevel(d->toplevel);
	struct wl_listener *pair = calloc(2, sizeof *pair);
	if (v)
		v->deco = d;
	pair[0].notify = decoration_destroy;
	wl_signal_add(&d->events.destroy, &pair[0]);
	pair[1].notify = decoration_mode;
	wl_signal_add(&d->events.request_mode, &pair[1]);
	decoration_mode(&pair[1], d);
}

/* --- popups ----------------------------------------------------------------- */

static void popup_commit(struct wl_listener *listener, void *data)
{
	struct popup *p = wl_container_of(listener, p, commit);
	if (!p->popup->base->initial_commit)
		return;
	/* Keep the menu on the screen its window is on. */
	struct wlr_scene_tree *tree = p->popup->base->data;
	int lx = 0, ly = 0;
	if (tree) {
		struct wlr_xdg_popup *root = p->popup;
		struct wlr_scene_tree *root_tree = tree->node.parent;
		for (struct wlr_xdg_surface *up; root->parent && (up = wlr_xdg_surface_try_from_wlr_surface(root->parent)) &&
				up->role == WLR_XDG_SURFACE_ROLE_POPUP; root = up->popup)
			root_tree = ((struct wlr_scene_tree *)up->data)->node.parent;
		wlr_scene_node_coords(&root_tree->node, &lx, &ly);
		struct output *o = output_at(cursor->x, cursor->y);
		if (o) {
			struct wlr_box box;
			wlr_output_layout_get_box(layout, o->wlr, &box);
			box.x -= lx, box.y -= ly;
			wlr_xdg_popup_unconstrain_from_box(p->popup, &box);
		}
	}
	wlr_xdg_surface_schedule_configure(p->popup->base);
}

static void popup_destroy(struct wl_listener *listener, void *data)
{
	struct popup *p = wl_container_of(listener, p, destroy);
	wl_list_remove(&p->commit.link);
	wl_list_remove(&p->destroy.link);
	free(p);
}

static void popup_create(struct wlr_xdg_popup *popup, struct wlr_scene_tree *parent)
{
	struct popup *p = calloc(1, sizeof *p);
	p->popup = popup;
	popup->base->data = parent ? wlr_scene_xdg_surface_create(parent, popup->base) : NULL;
	p->commit.notify = popup_commit;
	wl_signal_add(&popup->base->surface->events.commit, &p->commit);
	p->destroy.notify = popup_destroy;
	wl_signal_add(&popup->events.destroy, &p->destroy);
}

/* A popup of a window or of another popup. Those of the bar come through layer_new_popup. */
static void new_popup(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_popup *popup = data;
	struct wlr_xdg_surface *parent = popup->parent ? wlr_xdg_surface_try_from_wlr_surface(popup->parent) : NULL;
	if (parent)
		popup_create(popup, parent->data);
}

/* --- the bar, the menus, the background (layer-shell) ----------------------- */

static void arrange(struct output *o)
{
	struct wlr_box full, usable;
	if (!o) /* a menu whose screen is gone */
		return;
	wlr_output_layout_get_box(layout, o->wlr, &full);
	if (wlr_box_empty(&full))
		return;
	usable = full;
	/* Those that reserve room first (the bar), then the others. */
	for (int pass = 0; pass < 2; pass++)
		for (int i = 3; i >= 0; i--) {
			struct layer *l;
			wl_list_for_each(l, &o->layers[i], link)
				if (l->surface->initialized && (l->surface->current.exclusive_zone > 0) == (pass == 0))
					wlr_scene_layer_surface_v1_configure(l->scene, &full, &usable);
		}
	if (!wlr_box_equal(&usable, &o->usable)) {
		o->usable = usable;
		struct view *v;
		wl_list_for_each(v, &views, link)
			if ((v->maximized || v->tiled) && !v->fullscreen && view_output(v) == o)
				view_place(v);
	}
}

static void layer_commit(struct wl_listener *listener, void *data)
{
	struct layer *l = wl_container_of(listener, l, commit);
	if (l->output && (l->surface->initial_commit || l->surface->current.committed)) {
		struct wlr_scene_tree *want = layer_tree[l->surface->current.layer];
		if (l->scene->tree->node.parent != want) {
			wlr_scene_node_reparent(&l->scene->tree->node, want);
			wl_list_remove(&l->link);
			wl_list_insert(&l->output->layers[l->surface->current.layer], &l->link);
		}
		arrange(l->output);
		update_focus();
	}
}

static void layer_map(struct wl_listener *listener, void *data)
{
	struct layer *l = wl_container_of(listener, l, map);
	arrange(l->output);
	update_focus();
}

static void layer_unmap(struct wl_listener *listener, void *data)
{
	struct layer *l = wl_container_of(listener, l, unmap);
	if (keyboard_layer == l)
		keyboard_layer = NULL;
	arrange(l->output);
	update_focus();
}

static void layer_destroy(struct wl_listener *listener, void *data)
{
	struct layer *l = wl_container_of(listener, l, destroy);
	struct wl_listener *all[] = {&l->map, &l->unmap, &l->commit, &l->destroy, &l->new_popup};
	for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
		wl_list_remove(&all[i]->link);
	wl_list_remove(&l->link);
	if (keyboard_layer == l)
		keyboard_layer = NULL;
	struct output *o = l->output;
	free(l);
	if (o)
		arrange(o);
	update_focus();
}

static void layer_new_popup(struct wl_listener *listener, void *data)
{
	struct layer *l = wl_container_of(listener, l, new_popup);
	popup_create(data, l->scene->tree);
}

static void new_layer(struct wl_listener *listener, void *data)
{
	struct wlr_layer_surface_v1 *s = data;
	struct output *o = NULL, *each;
	wl_list_for_each(each, &outputs, link)
		if (each->wlr == s->output)
			o = each;
	if (!o)
		o = output_at(cursor->x, cursor->y);
	if (!o) {
		wlr_layer_surface_v1_destroy(s);
		return;
	}
	s->output = o->wlr;
	struct layer *l = calloc(1, sizeof *l);
	l->surface = s;
	l->output = o;
	l->scene = wlr_scene_layer_surface_v1_create(layer_tree[s->pending.layer], s);
	l->scene->tree->node.data = NULL;
	s->data = l;
	wl_list_insert(&o->layers[s->pending.layer], &l->link);
	l->map.notify = layer_map;
	wl_signal_add(&s->surface->events.map, &l->map);
	l->unmap.notify = layer_unmap;
	wl_signal_add(&s->surface->events.unmap, &l->unmap);
	l->commit.notify = layer_commit;
	wl_signal_add(&s->surface->events.commit, &l->commit);
	l->destroy.notify = layer_destroy;
	wl_signal_add(&s->events.destroy, &l->destroy);
	l->new_popup.notify = layer_new_popup;
	wl_signal_add(&s->events.new_popup, &l->new_popup);
}

/* --- keyboard focus --------------------------------------------------------- */

static void keyboard_enter(struct wlr_surface *surface)
{
	if (seat->keyboard_state.focused_surface == surface)
		return;
	struct wlr_keyboard *k = wlr_seat_get_keyboard(seat);
	if (!surface)
		wlr_seat_keyboard_notify_clear_focus(seat);
	else if (k)
		wlr_seat_keyboard_notify_enter(seat, surface, k->keycodes, k->num_keycodes, &k->modifiers);
	else
		wlr_seat_keyboard_notify_enter(seat, surface, NULL, 0, NULL);
}

/* Who gets the keys: the lock screen, else a menu that asked for all of them (the
 * launcher, the grid), else the front window. */
static void update_focus(void)
{
	if (locked) {
		struct wlr_surface *s = NULL;
		if (lock && !wl_list_empty(&lock->surfaces)) {
			struct wlr_session_lock_surface_v1 *ls = wl_container_of(lock->surfaces.next, ls, link);
			s = ls->surface;
		}
		keyboard_enter(s);
		return;
	}
	struct layer *take = NULL;
	struct output *o;
	wl_list_for_each(o, &outputs, link)
		for (int i = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY; i >= ZWLR_LAYER_SHELL_V1_LAYER_TOP && !take; i--) {
			struct layer *l;
			wl_list_for_each(l, &o->layers[i], link)
				if (l->surface->surface->mapped && l->surface->current.keyboard_interactive ==
						ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
					take = l;
					break;
				}
		}
	if (!take && keyboard_layer && keyboard_layer->surface->surface->mapped &&
			keyboard_layer->surface->current.keyboard_interactive)
		take = keyboard_layer;
	keyboard_layer = take;
	struct view *front = cycling ? cycling : top_view(), *v;
	wl_list_for_each(v, &views, link) {
		view_set_active(v, v == front && !take);
		/* A fullscreen window covers the bar only while it is the front window, so that
		 * Alt+Tab away from it shows the other window. */
		struct wlr_scene_tree *want = v->fullscreen && v == front ? fullscreen_tree : view_tree;
		if (v->frame->node.parent != want) {
			wlr_scene_node_reparent(&v->frame->node, want);
			if (front && front != v)
				wlr_scene_node_raise_to_top(&front->frame->node);
		}
	}
	keyboard_enter(take ? take->surface->surface : front ? front->toplevel->base->surface : NULL);
}

/* --- lock screen ------------------------------------------------------------ */

static void lock_surface_destroy(struct wl_listener *listener, void *data)
{
	struct lock_surface *s = wl_container_of(listener, s, destroy);
	wl_list_remove(&s->destroy.link);
	free(s);
	update_focus();
}

static void lock_new_surface(struct wl_listener *listener, void *data)
{
	struct wlr_session_lock_surface_v1 *ls = data;
	struct lock_surface *s = calloc(1, sizeof *s);
	struct wlr_box box;
	wlr_output_layout_get_box(layout, ls->output, &box);
	s->surface = ls;
	s->tree = wlr_scene_subsurface_tree_create(lock_tree, ls->surface);
	wlr_scene_node_set_position(&s->tree->node, box.x, box.y);
	wlr_session_lock_surface_v1_configure(ls, box.width, box.height);
	s->destroy.notify = lock_surface_destroy;
	wl_signal_add(&ls->events.destroy, &s->destroy);
	update_focus();
}

static struct wl_listener lock_new_surface_listener = {.notify = lock_new_surface};
static struct wl_listener lock_unlock_listener, lock_destroy_listener;

static void lock_forget(void)
{
	wl_list_remove(&lock_new_surface_listener.link);
	wl_list_remove(&lock_unlock_listener.link);
	wl_list_remove(&lock_destroy_listener.link);
	lock = NULL;
}

static void lock_unlock(struct wl_listener *listener, void *data)
{
	lock_forget();
	locked = false;
	wlr_scene_node_set_enabled(&lock_tree->node, false);
	update_focus();
}

/* The lock program went away without unlocking (it crashed, or was killed): the screen
 * stays covered and takes no input until another lock program unlocks it. */
static void lock_destroy(struct wl_listener *listener, void *data)
{
	lock_forget();
	update_focus();
}

static void new_lock(struct wl_listener *listener, void *data)
{
	struct wlr_session_lock_v1 *l = data;
	if (lock) {
		wlr_session_lock_v1_destroy(l);
		return;
	}
	lock = l;
	locked = true;
	end_interactive();
	cycling = NULL;
	wlr_scene_node_set_enabled(&lock_tree->node, true);
	wlr_scene_node_raise_to_top(&lock_tree->node);
	wl_signal_add(&l->events.new_surface, &lock_new_surface_listener);
	lock_unlock_listener.notify = lock_unlock;
	wl_signal_add(&l->events.unlock, &lock_unlock_listener);
	lock_destroy_listener.notify = lock_destroy;
	wl_signal_add(&l->events.destroy, &lock_destroy_listener);
	wlr_seat_pointer_clear_focus(seat);
	update_focus();
	wlr_session_lock_v1_send_locked(l);
}

/* --- pointer ---------------------------------------------------------------- */

/* What is under a point of the layout: a surface, or a part of a window's frame. */
static enum part part_at(double lx, double ly, struct view **view, struct wlr_surface **surface,
	double *sx, double *sy, uint32_t *edges)
{
	*view = NULL, *surface = NULL;
	struct wlr_scene_node *node = wlr_scene_node_at(locked ? &lock_tree->node : &scene->tree.node, lx, ly, sx, sy);
	if (!node || node == &lock_rect->node)
		return PART_NONE;
	for (struct wlr_scene_tree *t = node->parent; t; t = t->node.parent)
		if (t->node.data && t->node.parent == view_tree)
			*view = t->node.data;
		else if (t->node.data && t->node.parent == fullscreen_tree)
			*view = t->node.data;
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
		if (ss) {
			*surface = ss->surface;
			return PART_SURFACE;
		}
	}
	struct view *v = *view;
	if (!v)
		return PART_NONE;
	struct wlr_box f = view_frame_box(v);
	double x = lx - f.x, y = ly - f.y;
	*edges = (x < 2 ? WLR_EDGE_LEFT : x >= f.width - 2 ? WLR_EDGE_RIGHT : 0) | (y < 2 ? WLR_EDGE_TOP : y >= f.height - 2 ? WLR_EDGE_BOTTOM : 0);
	if (*edges && !v->maximized && !v->tiled)
		return PART_EDGE;
	if (y < TITLE_H && x >= 8 && x < 8 + 3 * BUTTON)
		return PART_CLOSE + (int)(x - 8) / BUTTON;
	return PART_TITLE;
}

static const char *edge_cursor(uint32_t e)
{
	static const char *const names[] = {[WLR_EDGE_TOP] = "n-resize", [WLR_EDGE_BOTTOM] = "s-resize",
		[WLR_EDGE_LEFT] = "w-resize", [WLR_EDGE_RIGHT] = "e-resize", [WLR_EDGE_TOP | WLR_EDGE_LEFT] = "nw-resize",
		[WLR_EDGE_TOP | WLR_EDGE_RIGHT] = "ne-resize", [WLR_EDGE_BOTTOM | WLR_EDGE_LEFT] = "sw-resize",
		[WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT] = "se-resize"};
	return e < sizeof names / sizeof names[0] && names[e] ? names[e] : "default";
}

static void pointer_moved(uint32_t time)
{
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	wlr_scene_node_set_position(&drag_tree->node, (int)cursor->x, (int)cursor->y);
	/* A hot corner runs once when the pointer comes into it, not while a button is held. */
	static int corner = -1;
	struct wlr_output *under = wlr_output_layout_output_at(layout, cursor->x, cursor->y);
	struct wlr_box screen = {0};
	if (under)
		wlr_output_layout_get_box(layout, under, &screen);
	int now = under ? corner_at(&screen, cursor->x, cursor->y) : -1;
	if (now != corner && now >= 0 && cfg.corners[now][0] && !locked && cursor_mode == PASS && seat->pointer_state.button_count == 0)
		spawn(cfg.corners[now]);
	corner = now;
	if (cursor_mode == MOVE && grabbed) {
		struct view *v = grabbed;
		if (v->maximized || v->tiled) {
			/* A maximized window gets its old size back, under the pointer, once the drag
			 * has gone a little way; a click on its title leaves it as it is. */
			if (fabs(cursor->x - grab_box.x) + fabs(cursor->y - grab_box.y) < 8)
				return;
			double part = grab_x / (v->w + 2.0 * BORDER);
			v->saved.x = (int)(cursor->x - part * (v->saved.width + 2 * BORDER));
			v->saved.y = v->y;
			view_set_state(v, false, 0, false);
			grab_x = cursor->x - v->x, grab_y = cursor->y - v->y;
		}
		view_move(grabbed, (int)(cursor->x - grab_x), (int)(cursor->y - grab_y));
		return;
	}
	if (cursor_mode == RESIZE && grabbed) {
		int dx = (int)(cursor->x - grab_x), dy = (int)(cursor->y - grab_y), w = grab_box.width, h = grab_box.height;
		w += grab_edges & WLR_EDGE_LEFT ? -dx : grab_edges & WLR_EDGE_RIGHT ? dx : 0;
		h += grab_edges & WLR_EDGE_TOP ? -dy : grab_edges & WLR_EDGE_BOTTOM ? dy : 0;
		wlr_xdg_toplevel_set_size(grabbed->toplevel, w < 120 ? 120 : w, h < 60 ? 60 : h);
		return;
	}
	/* While a button is held the surface that took the press keeps the pointer. */
	if (seat->pointer_state.button_count > 0 && seat->pointer_state.focused_surface && !seat->drag) {
		wlr_seat_pointer_notify_motion(seat, time, cursor->x - press_x, cursor->y - press_y);
		return;
	}
	struct view *v;
	struct wlr_surface *surface;
	double sx, sy;
	uint32_t edges = 0;
	enum part part = part_at(cursor->x, cursor->y, &v, &surface, &sx, &sy, &edges);
	struct view *over = part == PART_CLOSE || part == PART_ICONIFY || part == PART_MAX ? v : NULL, *old = hovered;
	if (over != old) {
		hovered = over;
		if (old)
			view_decorate(old, false);
		if (over)
			view_decorate(over, false);
	}
	if (part == PART_SURFACE) {
		press_x = cursor->x - sx, press_y = cursor->y - sy;
		wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(seat, time, sx, sy);
	} else {
		wlr_seat_pointer_clear_focus(seat);
		wlr_cursor_set_xcursor(cursor, cursor_manager, part == PART_EDGE ? edge_cursor(edges) : "default");
	}
}

static struct wl_event_source *finger_timer;

static void cursor_motion(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_motion_event *e = data;
	if (finger_timer)
		wl_event_source_timer_update(finger_timer, 0); /* a mouse moves: the pointer stays */
	wlr_cursor_move(cursor, &e->pointer->base, e->delta_x, e->delta_y);
	pointer_moved(e->time_msec);
}

static void cursor_motion_absolute(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_motion_absolute_event *e = data;
	if (finger_timer)
		wl_event_source_timer_update(finger_timer, 0);
	wlr_cursor_warp_absolute(cursor, &e->pointer->base, e->x, e->y);
	pointer_moved(e->time_msec);
}

/* What a press does before it reaches a window or a menu, for a button and for a finger:
 * the window under it gets the focus, and the keyboard goes where the press went. */
static void pressed(struct view *v, struct wlr_surface *surface)
{
	if (v && !locked)
		view_focus(v);
	/* A click outside a menu that holds the keyboard (the launcher, the desktop menu) closes
	 * it; the click then does what it would have done without the menu. */
	if (keyboard_layer && !locked && keyboard_layer->surface->current.keyboard_interactive ==
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
			!(surface && (wlr_surface_get_root_surface(surface) == keyboard_layer->surface->surface ||
			wlr_xdg_popup_try_from_wlr_surface(surface))))
		wlr_layer_surface_v1_destroy(keyboard_layer->surface);
	/* A click on a menu that takes keys when asked (not the bar) gives it the keyboard. */
	struct wlr_layer_surface_v1 *ls = surface ? wlr_layer_surface_v1_try_from_wlr_surface(surface) : NULL;
	if (ls && ls->current.keyboard_interactive && !locked) {
		keyboard_layer = ls->data;
		update_focus();
	} else if (!ls && keyboard_layer && !locked) {
		keyboard_layer = NULL;
		update_focus();
	}
}

static void cursor_button(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_button_event *e = data;
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	if (e->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		/* Every release reaches the seat, also the one that ends a move: a client that began
		 * the move itself (mpv, a GTK header bar) got the press, and the seat counts it. */
		wlr_seat_pointer_notify_button(seat, e->time_msec, e->button, e->state);
		if (cursor_mode != PASS) {
			end_interactive();
			pointer_moved(e->time_msec);
		}
		return;
	}
	struct view *v;
	struct wlr_surface *surface;
	double sx, sy;
	uint32_t edges = 0;
	enum part part = part_at(cursor->x, cursor->y, &v, &surface, &sx, &sy, &edges);
	struct wlr_keyboard *k = wlr_seat_get_keyboard(seat);
	bool super = k && (wlr_keyboard_get_modifiers(k) & MOD_MASK) == WLR_MODIFIER_LOGO;
	pressed(v, surface);
	/* Super and a drag: left moves the window, right resizes it by the nearest corner. */
	if (v && super && (e->button == BTN_LEFT || e->button == BTN_RIGHT)) {
		struct wlr_box f = view_frame_box(v);
		uint32_t corner = (cursor->x < f.x + f.width / 2.0 ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT) |
			(cursor->y < f.y + f.height / 2.0 ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM);
		begin_interactive(v, e->button == BTN_LEFT ? MOVE : RESIZE, corner);
		return;
	}
	if (part == PART_NONE && !v && e->button == BTN_RIGHT && cfg.menu[0] && !locked) {
		/* where the menu should open: the pointer in the free part of its screen (a menu's
		 * margins count from there, not from under the bar), and that part's size */
		struct output *o = output_at(cursor->x, cursor->y);
		struct wlr_box b = o ? o->usable : (struct wlr_box){0};
		char at[64];
		snprintf(at, sizeof at, "%d %d %d %d", (int)cursor->x - b.x, (int)cursor->y - b.y, b.width, b.height);
		setenv("VOLA_POINTER", at, 1);
		spawn(cfg.menu);
		unsetenv("VOLA_POINTER"); /* for this menu only, not for what a key starts later */
		return;
	}
	if (part == PART_SURFACE || part == PART_NONE || !v) {
		/* Something over this surface went away (a menu that closed) and the pointer has not
		 * moved since: the surface learns where the pointer is before it gets the press. */
		if (part == PART_SURFACE && seat->pointer_state.focused_surface != surface && !seat->pointer_state.button_count) {
			press_x = cursor->x - sx, press_y = cursor->y - sy;
			wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
		}
		wlr_seat_pointer_notify_button(seat, e->time_msec, e->button, e->state);
		return;
	}
	if (e->button != BTN_LEFT)
		return;
	switch (part) {
	case PART_CLOSE: view_close(v); break;
	case PART_ICONIFY: view_minimize(v, true); break;
	case PART_MAX: view_set_state(v, !v->maximized, 0, false); break;
	case PART_EDGE: begin_interactive(v, RESIZE, edges); break;
	default:
		/* twice on the title: fill the screen, or go back */
		if (last_title_view == v && e->time_msec - last_title_click < 500) {
			view_set_state(v, !(v->maximized || v->tiled), 0, false);
			last_title_view = NULL;
		} else {
			last_title_view = v, last_title_click = e->time_msec;
			begin_interactive(v, MOVE, 0);
		}
	}
}

static void cursor_axis(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_axis_event *e = data;
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	wlr_seat_pointer_notify_axis(seat, e->time_msec, e->orientation, e->delta, e->delta_discrete, e->source, e->relative_direction);
}

static void cursor_frame(struct wl_listener *listener, void *data)
{
	wlr_seat_pointer_notify_frame(seat);
}

/* --- touch screens ----------------------------------------------------------
 * A finger on a window whose program understands touch (GTK, Firefox, the terminal) reaches
 * it as touch: a drag scrolls. Anywhere else (the bar, the dock, a title bar, the desktop)
 * one finger is the pointer with its left button, so every part works without touch code
 * of its own. */

enum { MAX_TOUCHES = 10 };
static struct { bool used; int32_t id; double ox, oy; } touches[MAX_TOUCHES]; /* ox, oy: where the touched surface is */
static bool finger_is_pointer;
static int32_t pointer_finger;

/* A while after the finger that was the pointer went up: the pointer leaves what it was on
 * and is not drawn, as if there were none. Else the dock's label, a hover, the volume panel
 * would stay for ever on a computer with a touch screen only. Not at once: a dock that
 * hides is called up by one touch and used by the next. */
static int finger_left(void *data)
{
	if (finger_is_pointer || seat->pointer_state.button_count > 0)
		return 0;
	if (hovered) {
		struct view *old = hovered;
		hovered = NULL;
		view_decorate(old, false);
	}
	wlr_seat_pointer_clear_focus(seat);
	wlr_cursor_unset_image(cursor);
	return 0;
}

static void touch_place(struct wlr_touch *t, double x, double y, double *lx, double *ly)
{
	/* The screen a touch device belongs to: the one it names, else the first. */
	struct output *o, *own = NULL;
	wl_list_for_each(o, &outputs, link)
		if (!own || (t->output_name && !strcmp(t->output_name, o->wlr->name)))
			own = o;
	if (own)
		wlr_cursor_map_input_to_output(cursor, &t->base, own->wlr);
	wlr_cursor_absolute_to_layout_coords(cursor, &t->base, x, y, lx, ly);
}

static void finger_button(uint32_t time, enum wl_pointer_button_state state)
{
	struct wlr_pointer_button_event e = {.time_msec = time, .button = BTN_LEFT, .state = state};
	cursor_button(NULL, &e);
	wlr_seat_pointer_notify_frame(seat);
}

static void touch_down(struct wl_listener *listener, void *data)
{
	struct wlr_touch_down_event *e = data;
	double lx, ly, sx, sy;
	struct view *v;
	struct wlr_surface *surface;
	uint32_t edges = 0;
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	touch_place(e->touch, e->x, e->y, &lx, &ly);
	enum part part = part_at(lx, ly, &v, &surface, &sx, &sy, &edges);
	struct wlr_seat_client *client = part == PART_SURFACE ?
		wlr_seat_client_for_wl_client(seat, wl_resource_get_client(surface->resource)) : NULL;
	int slot = 0;
	while (slot < MAX_TOUCHES && touches[slot].used)
		slot++;
	if (client && !wl_list_empty(&client->touches) && slot < MAX_TOUCHES && !finger_is_pointer) {
		pressed(v, surface);
		touches[slot].used = true, touches[slot].id = e->touch_id;
		touches[slot].ox = lx - sx, touches[slot].oy = ly - sy;
		wlr_seat_touch_notify_down(seat, surface, e->time_msec, e->touch_id, sx, sy);
		return;
	}
	if (finger_is_pointer || wlr_seat_touch_num_points(seat) > 0)
		return; /* a second finger beside the one that is the pointer, or beside touches */
	finger_is_pointer = true, pointer_finger = e->touch_id;
	wlr_cursor_warp_closest(cursor, NULL, lx, ly);
	pointer_moved(e->time_msec);
	finger_button(e->time_msec, WL_POINTER_BUTTON_STATE_PRESSED);
}

static void touch_motion(struct wl_listener *listener, void *data)
{
	struct wlr_touch_motion_event *e = data;
	double lx, ly;
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	touch_place(e->touch, e->x, e->y, &lx, &ly);
	if (finger_is_pointer && e->touch_id == pointer_finger) {
		wlr_cursor_warp_closest(cursor, NULL, lx, ly);
		pointer_moved(e->time_msec);
		wlr_seat_pointer_notify_frame(seat);
		return;
	}
	for (int i = 0; i < MAX_TOUCHES; i++)
		if (touches[i].used && touches[i].id == e->touch_id)
			wlr_seat_touch_notify_motion(seat, e->time_msec, e->touch_id, lx - touches[i].ox, ly - touches[i].oy);
}

/* A finger goes up, or the screen takes the touch back: the same for us. */
static void touch_end(uint32_t time, int32_t id, bool cancelled)
{
	if (finger_is_pointer && id == pointer_finger) {
		finger_is_pointer = false;
		finger_button(time, WL_POINTER_BUTTON_STATE_RELEASED);
		if (!finger_timer)
			finger_timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), finger_left, NULL);
		wl_event_source_timer_update(finger_timer, 3000);
		return;
	}
	for (int i = 0; i < MAX_TOUCHES; i++) {
		if (!touches[i].used || touches[i].id != id)
			continue;
		touches[i].used = false;
		struct wlr_touch_point *p = wlr_seat_touch_get_point(seat, id);
		if (cancelled && p)
			wlr_seat_touch_notify_cancel(seat, p->client);
		else
			wlr_seat_touch_notify_up(seat, time, id);
	}
}

static void touch_up(struct wl_listener *listener, void *data)
{
	struct wlr_touch_up_event *e = data;
	touch_end(e->time_msec, e->touch_id, false);
}

static void touch_cancel(struct wl_listener *listener, void *data)
{
	struct wlr_touch_cancel_event *e = data;
	touch_end(e->time_msec, e->touch_id, true);
}

static void touch_frame(struct wl_listener *listener, void *data)
{
	wlr_seat_touch_notify_frame(seat);
}

static void request_cursor(struct wl_listener *listener, void *data)
{
	struct wlr_seat_pointer_request_set_cursor_event *e = data;
	if (cursor_mode == PASS && seat->pointer_state.focused_client == e->seat_client)
		wlr_cursor_set_surface(cursor, e->surface, e->hotspot_x, e->hotspot_y);
}

static void request_shape(struct wl_listener *listener, void *data)
{
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *e = data;
	if (cursor_mode == PASS && seat->pointer_state.focused_client == e->seat_client)
		wlr_cursor_set_xcursor(cursor, cursor_manager, wlr_cursor_shape_v1_name(e->shape));
}

static void pointer_focus_change(struct wl_listener *listener, void *data)
{
	struct wlr_seat_pointer_focus_change_event *e = data;
	if (!e->new_surface)
		wlr_cursor_set_xcursor(cursor, cursor_manager, "default");
}

/* --- clipboard, drag and drop ----------------------------------------------- */

static void request_set_selection(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_set_selection_event *e = data;
	wlr_seat_set_selection(seat, e->source, e->serial);
}

static void request_set_primary_selection(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_set_primary_selection_event *e = data;
	wlr_seat_set_primary_selection(seat, e->source, e->serial);
}

static void request_start_drag(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_start_drag_event *e = data;
	if (wlr_seat_validate_pointer_grab_serial(seat, e->origin, e->serial))
		wlr_seat_start_pointer_drag(seat, e->drag, e->serial);
	else
		wlr_data_source_destroy(e->drag->source);
}

static void start_drag(struct wl_listener *listener, void *data)
{
	struct wlr_drag *drag = data;
	if (drag->icon)
		wlr_scene_drag_icon_create(drag_tree, drag->icon);
	wlr_scene_node_set_position(&drag_tree->node, (int)cursor->x, (int)cursor->y);
}

/* --- keyboard --------------------------------------------------------------- */

static void cycle(int step)
{
	struct view *v = cycling ? cycling : top_view();
	if (!v)
		return;
	for (int tries = wl_list_length(&views); tries > 0; tries--) {
		struct wl_list *next = step > 0 ? v->link.next : v->link.prev;
		if (next == &views)
			next = step > 0 ? views.next : views.prev;
		v = wl_container_of(next, v, link);
		if (v->mapped)
			break;
	}
	/* Shown in front while Alt is held; it takes its place in the order when Alt goes up. */
	cycling = v;
	if (v->minimized)
		wlr_scene_node_set_enabled(&v->frame->node, true);
	wlr_scene_node_raise_to_top(&v->frame->node);
	update_focus();
}

static void cycle_end(void)
{
	struct view *v = cycling, *each;
	cycling = NULL;
	/* windows passed over while minimized go back out of sight */
	wl_list_for_each(each, &views, link)
		if (each->mapped && each->minimized && each != v)
			wlr_scene_node_set_enabled(&each->frame->node, false);
	if (v)
		view_focus(v);
}

static void run_action(const char *action)
{
	struct view *v = top_view();
	if (action[0] != '@')
		spawn(action);
	else if (!strcmp(action, "@exit"))
		wl_display_terminate(display);
	else if (!strcmp(action, "@next"))
		cycle(1);
	else if (!strcmp(action, "@previous"))
		cycle(-1);
	else if (!v)
		return;
	else if (!strcmp(action, "@close"))
		view_close(v);
	else if (!strcmp(action, "@maximize"))
		view_set_state(v, !v->maximized, 0, false);
	else if (!strcmp(action, "@fullscreen"))
		view_set_state(v, v->maximized, v->tiled, !v->fullscreen);
	else if (!strcmp(action, "@minimize"))
		view_minimize(v, true);
	else if (!strcmp(action, "@left"))
		view_set_state(v, false, v->tiled == WLR_EDGE_LEFT ? 0 : WLR_EDGE_LEFT, false);
	else if (!strcmp(action, "@right"))
		view_set_state(v, false, v->tiled == WLR_EDGE_RIGHT ? 0 : WLR_EDGE_RIGHT, false);
}

static void key_modifiers(struct wl_listener *listener, void *data)
{
	struct keyboard *k = wl_container_of(listener, k, modifiers);
	wlr_seat_set_keyboard(seat, k->wlr);
	wlr_seat_keyboard_notify_modifiers(seat, &k->wlr->modifiers);
	if (cycling && !(wlr_keyboard_get_modifiers(k->wlr) & (WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)))
		cycle_end();
}

/* A "bindr" binding whose key is still down: its action runs again, about eight times a second. */
static struct wl_event_source *repeat_timer;
static char repeat_action[256];

static int repeat_fire(void *data)
{
	if (!repeat_action[0] || locked)
		return 0;
	run_action(repeat_action);
	wl_event_source_timer_update(repeat_timer, 120);
	return 0;
}

static void key_press(struct wl_listener *listener, void *data)
{
	struct keyboard *k = wl_container_of(listener, k, key);
	struct wlr_keyboard_key_event *e = data;
	wlr_idle_notifier_v1_notify_activity(idle, seat);
	bool handled = false;
	repeat_action[0] = 0; /* any key, down or up, ends a repeat */
	if (repeat_timer)
		wl_event_source_timer_update(repeat_timer, 0);
	if (e->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		uint32_t code = e->keycode + 8, mods = wlr_keyboard_get_modifiers(k->wlr) & MOD_MASK;
		const xkb_keysym_t *syms, *plain;
		int n = xkb_state_key_get_syms(k->wlr->xkb_state, code, &syms);
		/* the key without Shift and the like, so that "W-S-Left" and "A-S-Tab" match */
		int nplain = xkb_keymap_key_get_syms_by_level(k->wlr->keymap, code,
			xkb_state_key_get_layout(k->wlr->xkb_state, code), 0, &plain);
		for (int i = 0; i < n && !handled; i++)
			if (syms[i] >= XKB_KEY_XF86Switch_VT_1 && syms[i] <= XKB_KEY_XF86Switch_VT_12 && session) {
				wlr_session_change_vt(session, syms[i] - XKB_KEY_XF86Switch_VT_1 + 1);
				handled = true;
			}
		/* Esc closes an open menu of the bar. The menu does not hold the keyboard (the window
		 * it belongs to must stay the focused one), so the compositor closes it. */
		for (int i = 0; i < n && !handled && !locked; i++)
			if (syms[i] == XKB_KEY_Escape) {
				struct output *o;
				struct layer *l, *next;
				wl_list_for_each(o, &outputs, link)
					wl_list_for_each_safe(l, next, &o->layers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY], link)
						if (l->surface->surface->mapped && !strcmp(l->surface->namespace, "menu")) {
							wlr_layer_surface_v1_destroy(l->surface);
							handled = true;
						}
			}
		for (int b = 0; b < cfg.nbinds && !handled && !locked; b++) {
			if (cfg.binds[b].mods != mods)
				continue;
			for (int i = 0; i < n + nplain && !handled; i++)
				if (xkb_keysym_to_lower(i < n ? syms[i] : plain[i - n]) == cfg.binds[b].sym) {
					run_action(cfg.binds[b].action);
					handled = true;
					if (cfg.binds[b].repeat) {
						if (!repeat_timer)
							repeat_timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), repeat_fire, NULL);
						snprintf(repeat_action, sizeof repeat_action, "%s", cfg.binds[b].action);
						wl_event_source_timer_update(repeat_timer, 400);
					}
				}
		}
	}
	if (!handled) {
		wlr_seat_set_keyboard(seat, k->wlr);
		wlr_seat_keyboard_notify_key(seat, e->time_msec, e->keycode, e->state);
	}
}

static void keyboard_destroy(struct wl_listener *listener, void *data)
{
	struct keyboard *k = wl_container_of(listener, k, destroy);
	wl_list_remove(&k->modifiers.link);
	wl_list_remove(&k->key.link);
	wl_list_remove(&k->destroy.link);
	wl_list_remove(&k->link);
	free(k);
}

static void pointer_gone(struct wl_listener *listener, void *data)
{
	for (int i = 0; i < npointers; i++)
		if (pointers[i] == data)
			pointers[i] = pointers[--npointers];
	wl_list_remove(&listener->link);
	free(listener);
}

/* The layout comes from XKB_DEFAULT_LAYOUT in the environment; the options (what Caps Lock
 * does) and the repeat of a held key from wm.conf. */
static void configure_keyboard(struct wlr_keyboard *keyboard)
{
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_rule_names names = {.options = cfg.kb_options[0] ? cfg.kb_options : NULL};
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (!keymap) {
		struct xkb_rule_names us = {.layout = "us"};
		keymap = xkb_keymap_new_from_names(context, &us, XKB_KEYMAP_COMPILE_NO_FLAGS);
	}
	wlr_keyboard_set_keymap(keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	wlr_keyboard_set_repeat_info(keyboard, cfg.repeat_rate, cfg.repeat_delay);
}

static void new_input(struct wl_listener *listener, void *data)
{
	struct wlr_input_device *device = data;
	if (device->type == WLR_INPUT_DEVICE_KEYBOARD) {
		struct keyboard *k = calloc(1, sizeof *k);
		k->wlr = wlr_keyboard_from_input_device(device);
		configure_keyboard(k->wlr);
		k->modifiers.notify = key_modifiers;
		wl_signal_add(&k->wlr->events.modifiers, &k->modifiers);
		k->key.notify = key_press;
		wl_signal_add(&k->wlr->events.key, &k->key);
		k->destroy.notify = keyboard_destroy;
		wl_signal_add(&device->events.destroy, &k->destroy);
		wlr_seat_set_keyboard(seat, k->wlr);
		wl_list_insert(&keyboards, &k->link);
	} else if (device->type == WLR_INPUT_DEVICE_POINTER) {
		wlr_cursor_attach_input_device(cursor, device);
		configure_pointer(device);
		if (npointers < MAX_DEVICES) {
			struct wl_listener *gone = calloc(1, sizeof *gone);
			pointers[npointers++] = device;
			gone->notify = pointer_gone;
			wl_signal_add(&device->events.destroy, gone);
		}
	} else if (device->type == WLR_INPUT_DEVICE_TOUCH) {
		wlr_cursor_attach_input_device(cursor, device);
		has_touch = true; /* stays: a program asks for touch once, when it starts */
	}
	wlr_seat_set_capabilities(seat, WL_SEAT_CAPABILITY_POINTER | (wl_list_empty(&keyboards) ? 0 : WL_SEAT_CAPABILITY_KEYBOARD) |
		(has_touch ? WL_SEAT_CAPABILITY_TOUCH : 0));
}

/* --- screens ---------------------------------------------------------------- */

/* The screens changed place, size or number: tell the scene, the menus, the lock
 * screen and the display settings program. */
static void layout_changed(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = wlr_output_configuration_v1_create();
	struct wlr_box all;
	struct output *o;
	wl_list_for_each(o, &outputs, link) {
		struct wlr_output_configuration_head_v1 *head = wlr_output_configuration_head_v1_create(config, o->wlr);
		struct wlr_box box;
		wlr_output_layout_get_box(layout, o->wlr, &box);
		head->state.enabled = o->wlr->enabled && !wlr_box_empty(&box);
		head->state.x = box.x, head->state.y = box.y;
		if (wlr_box_empty(&box))
			continue;
		wlr_scene_output_set_position(o->scene, box.x, box.y);
		arrange(o);
	}
	wlr_output_manager_v1_set_configuration(output_manager, config);
	wlr_output_layout_get_box(layout, NULL, &all);
	wlr_scene_node_set_position(&lock_rect->node, all.x, all.y);
	wlr_scene_rect_set_size(lock_rect, all.width, all.height);
	struct view *v;
	wl_list_for_each(v, &views, link) {
		if (!v->mapped)
			continue;
		/* A smaller screen (a new mode or scale): a free window comes back onto it, the
		 * title bar first. */
		struct output *at = view_output(v);
		if (at && !v->maximized && !v->tiled && !v->fullscreen && !v->minimized) {
			struct wlr_box f = view_frame_box(v), area = at->usable;
			int x = f.x + f.width > area.x + area.width ? area.x + area.width - f.width : f.x;
			int y = f.y + f.height > area.y + area.height ? area.y + area.height - f.height : f.y;
			x = x < area.x ? area.x : x, y = y < area.y ? area.y : y;
			if (x != f.x || y != f.y)
				view_move(v, x, y);
		}
		view_decorate(v, false);
	}
}

static void output_frame(struct wl_listener *listener, void *data)
{
	struct output *o = wl_container_of(listener, o, frame);
	struct timespec now;
	wlr_scene_output_commit(o->scene, NULL);
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(o->scene, &now);
}

static void output_request_state(struct wl_listener *listener, void *data)
{
	struct output *o = wl_container_of(listener, o, request_state);
	const struct wlr_output_event_request_state *e = data;
	wlr_output_commit_state(o->wlr, e->state);
	layout_changed(NULL, NULL);
}

static void output_destroy(struct wl_listener *listener, void *data)
{
	struct output *o = wl_container_of(listener, o, destroy);
	for (int i = 0; i < 4; i++) {
		struct layer *l, *tmp;
		wl_list_for_each_safe(l, tmp, &o->layers[i], link) {
			l->output = NULL;
			wl_list_remove(&l->link);
			wl_list_init(&l->link);
			wlr_layer_surface_v1_destroy(l->surface);
		}
	}
	wl_list_remove(&o->frame.link);
	wl_list_remove(&o->request_state.link);
	wl_list_remove(&o->destroy.link);
	wl_list_remove(&o->link);
	wlr_output_layout_remove(layout, o->wlr);
	free(o);
}

static void new_output(struct wl_listener *listener, void *data)
{
	struct wlr_output *w = data;
	wlr_output_init_render(w, allocator, renderer);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	struct wlr_output_mode *mode = wlr_output_preferred_mode(w);
	if (mode)
		wlr_output_state_set_mode(&state, mode);
	wlr_output_commit_state(w, &state);
	wlr_output_state_finish(&state);

	struct output *o = calloc(1, sizeof *o);
	o->wlr = w;
	for (int i = 0; i < 4; i++)
		wl_list_init(&o->layers[i]);
	o->frame.notify = output_frame;
	wl_signal_add(&w->events.frame, &o->frame);
	o->request_state.notify = output_request_state;
	wl_signal_add(&w->events.request_state, &o->request_state);
	o->destroy.notify = output_destroy;
	wl_signal_add(&w->events.destroy, &o->destroy);
	wl_list_insert(&outputs, &o->link);
	o->scene = wlr_scene_output_create(scene, w);
	wlr_output_layout_add_auto(layout, w);
}

/* wlr-randr (Settings runs it) or another display settings program asks for modes, places, scales. */
static void output_config(struct wlr_output_configuration_v1 *config, bool test)
{
	bool ok = true;
	struct wlr_output_configuration_head_v1 *head;
	wl_list_for_each(head, &config->heads, link) {
		struct wlr_output *w = head->state.output;
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_head_v1_state_apply(&head->state, &state);
		ok &= test ? wlr_output_test_state(w, &state) : wlr_output_commit_state(w, &state);
		wlr_output_state_finish(&state);
		if (test)
			continue;
		if (head->state.enabled)
			wlr_output_layout_add(layout, w, head->state.x, head->state.y);
		else
			wlr_output_layout_remove(layout, w);
	}
	if (ok)
		wlr_output_configuration_v1_send_succeeded(config);
	else
		wlr_output_configuration_v1_send_failed(config);
	wlr_output_configuration_v1_destroy(config);
	if (!test)
		layout_changed(NULL, NULL);
}

static void output_apply(struct wl_listener *listener, void *data) { output_config(data, false); }
static void output_test(struct wl_listener *listener, void *data) { output_config(data, true); }

/* Screen off and on (wlopm; the idle timer uses it). */
static void output_power(struct wl_listener *listener, void *data)
{
	struct wlr_output_power_v1_set_mode_event *e = data;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, e->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
	wlr_output_commit_state(e->output, &state);
	wlr_output_state_finish(&state);
}

/* --- the rest --------------------------------------------------------------- */

/* A video player asks that the screen stay on: the idle timer stops while any does. */
static void inhibitor_changed(struct wl_listener *listener, void *data)
{
	wlr_idle_notifier_v1_set_inhibited(idle, !wl_list_empty(&idle_inhibit->inhibitors));
}

static void inhibitor_destroy(struct wl_listener *listener, void *data)
{
	/* still in the list while this runs */
	wlr_idle_notifier_v1_set_inhibited(idle, wl_list_length(&idle_inhibit->inhibitors) > 1);
	wl_list_remove(&listener->link);
	free(listener);
}

static void new_inhibitor(struct wl_listener *listener, void *data)
{
	struct wlr_idle_inhibitor_v1 *i = data;
	struct wl_listener *gone = calloc(1, sizeof *gone);
	gone->notify = inhibitor_destroy;
	wl_signal_add(&i->events.destroy, gone);
	inhibitor_changed(listener, NULL);
}

/* A program asks that its window come to the front (a link opened from another one). */
static void request_activate(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_activation_v1_request_activate_event *e = data;
	struct wlr_xdg_toplevel *t = wlr_xdg_toplevel_try_from_wlr_surface(e->surface);
	struct view *v = t ? view_from_toplevel(t) : NULL;
	if (v && v->mapped && !locked)
		view_focus(v);
}

static int on_signal(int number, void *data)
{
	if (number != SIGHUP) {
		wl_display_terminate(display);
		return 0;
	}
	char options[sizeof cfg.kb_options];
	int delay = cfg.repeat_delay, rate = cfg.repeat_rate;
	strcpy(options, cfg.kb_options);
	load_config();
	if (font)
		fcft_destroy(font);
	font = NULL;
	for (int i = 0; i < npointers; i++)
		configure_pointer(pointers[i]);
	/* Only at a change: a new keymap forgets which keys are held and that Caps Lock is on. */
	struct keyboard *k;
	if (strcmp(options, cfg.kb_options) || delay != cfg.repeat_delay || rate != cfg.repeat_rate)
		wl_list_for_each(k, &keyboards, link)
			configure_keyboard(k->wlr);
	float line[4];
	colour(cfg.border, line);
	struct view *v;
	wl_list_for_each(v, &views, link) {
		for (int i = 0; i < 3; i++)
			wlr_scene_rect_set_color(v->sides[i], line);
		view_decorate(v, true);
	}
	return 0;
}

/* Listeners that live as long as the compositor. wlroots wants every one removed before
 * the object it listens to is destroyed, so main() takes them off again at the end. */
static struct wl_listener forever[48];
static int nforever;
#define ON(signal, fn) (assert(nforever < 48), forever[nforever].notify = fn, wl_signal_add(signal, &forever[nforever++]))

int main(int argc, char **argv)
{
	const char *startup = NULL, *at_exit = NULL;
	static char path[512];
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (xdg && xdg[0])
		snprintf(path, sizeof path, "%s/vola/wm.conf", xdg);
	else
		snprintf(path, sizeof path, "%s/.config/vola/wm.conf", home ? home : "");
	config_path = path;
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		struct bind b;
		assert(parse_keys("W-S-Left", &b) && b.mods == (WLR_MODIFIER_LOGO | WLR_MODIFIER_SHIFT) && b.sym == XKB_KEY_Left);
		assert(parse_keys("A-Tab", &b) && b.mods == WLR_MODIFIER_ALT && b.sym == XKB_KEY_Tab);
		assert(parse_keys("XF86AudioMute", &b) && b.mods == 0 && b.sym == XKB_KEY_XF86AudioMute);
		assert(parse_keys("W-q", &b) && b.sym == XKB_KEY_q && !parse_keys("W-nosuchkey", &b) && !parse_keys("X-q", &b));
		const char *s = "a\xc3\xa9\xe2\x82\xac";
		assert(utf8_next(&s) == 'a' && utf8_next(&s) == 0xe9 && utf8_next(&s) == 0x20ac && !*s);
		uint32_t px = 0;
		blend(&px, 0x102030, 1);
		assert(px == 0xff102030);
		struct wlr_box screen = {.x = 1280, .y = 0, .width = 800, .height = 600};
		assert(corner_at(&screen, 1280, 0) == 0 && corner_at(&screen, 2079.5, 0.2) == 1 && corner_at(&screen, 1280.9, 599) == 2 &&
			corner_at(&screen, 2079, 599.9) == 3 && corner_at(&screen, 1500, 0) == -1 && corner_at(&screen, 1282, 2) == -1);
		assert(bar_cover(50, 0, 100, 8) == 1 && bar_cover(0, 0, 100, 8) <= 0 && bar_cover(0, 0, 100, 0) == 1);
		return 0;
	}
	for (int c; (c = getopt(argc, argv, "c:s:e:")) != -1;) {
		if (c == 'c')
			config_path = optarg;
		else if (c == 's')
			startup = optarg;
		else if (c == 'e')
			at_exit = optarg;
		else
			return fprintf(stderr, "usage: vola-wm [-c CONFIG] [-s STARTUP-COMMAND] [-e EXIT-COMMAND]\n"), 2;
	}
	wlr_log_init(WLR_ERROR, NULL);
	load_config();
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);

	display = wl_display_create();
	struct wl_event_loop *loop = wl_display_get_event_loop(display);
	wl_event_loop_add_signal(loop, SIGTERM, on_signal, NULL);
	wl_event_loop_add_signal(loop, SIGINT, on_signal, NULL);
	wl_event_loop_add_signal(loop, SIGHUP, on_signal, NULL);
	backend = wlr_backend_autocreate(loop, &session);
	if (!backend)
		return fprintf(stderr, "vola-wm: no screen or no seat (is seatd running?)\n"), 1;
	renderer = wlr_renderer_autocreate(backend);
	if (!renderer)
		return fprintf(stderr, "vola-wm: no renderer\n"), 1;
	wlr_renderer_init_wl_display(renderer, display);
	allocator = wlr_allocator_autocreate(backend, renderer);
	if (!allocator)
		return fprintf(stderr, "vola-wm: no buffer allocator\n"), 1;

	wl_list_init(&outputs);
	wl_list_init(&views);
	wl_list_init(&keyboards);
	wl_list_init(&appmenus);
	wlr_compositor_create(display, 6, renderer);
	wlr_subcompositor_create(display);
	wlr_data_device_manager_create(display);
	wlr_primary_selection_v1_device_manager_create(display);
	wlr_data_control_manager_v1_create(display);
	wlr_ext_data_control_manager_v1_create(display, 1);
	wlr_viewporter_create(display);
	wlr_single_pixel_buffer_manager_v1_create(display);
	wlr_fractional_scale_manager_v1_create(display, 1);
	wlr_presentation_create(display, backend, 2);
	wlr_screencopy_manager_v1_create(display);
	wlr_ext_image_copy_capture_manager_v1_create(display, 1);
	wlr_ext_output_image_capture_source_manager_v1_create(display, 1);

	layout = wlr_output_layout_create(display);
	wlr_xdg_output_manager_v1_create(display, layout);
	ON(&layout->events.change, layout_changed);
	ON(&backend->events.new_output, new_output);
	output_manager = wlr_output_manager_v1_create(display);
	ON(&output_manager->events.apply, output_apply);
	ON(&output_manager->events.test, output_test);
	ON(&wlr_output_power_manager_v1_create(display)->events.set_mode, output_power);

	/* Back to front: background, things below windows, windows, the bar and menus, a
	 * fullscreen window, the launcher grid, what is being dragged, the lock screen. */
	scene = wlr_scene_create();
	/* The colours of a screen, for "Night light" (wlsunset). */
	wlr_scene_set_gamma_control_manager_v1(scene, wlr_gamma_control_manager_v1_create(display));
	layer_tree[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND] = wlr_scene_tree_create(&scene->tree);
	layer_tree[ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM] = wlr_scene_tree_create(&scene->tree);
	view_tree = wlr_scene_tree_create(&scene->tree);
	layer_tree[ZWLR_LAYER_SHELL_V1_LAYER_TOP] = wlr_scene_tree_create(&scene->tree);
	fullscreen_tree = wlr_scene_tree_create(&scene->tree);
	layer_tree[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY] = wlr_scene_tree_create(&scene->tree);
	drag_tree = wlr_scene_tree_create(&scene->tree);
	lock_tree = wlr_scene_tree_create(&scene->tree);
	lock_rect = wlr_scene_rect_create(lock_tree, 0, 0, (float[4]){0, 0, 0, 1});
	wlr_scene_node_set_enabled(&lock_tree->node, false);

	struct wlr_xdg_shell *xdg_shell = wlr_xdg_shell_create(display, 6);
	ON(&xdg_shell->events.new_toplevel, new_toplevel);
	ON(&xdg_shell->events.new_popup, new_popup);
	ON(&wlr_layer_shell_v1_create(display, 4)->events.new_surface, new_layer);
	ON(&wlr_xdg_decoration_manager_v1_create(display)->events.new_toplevel_decoration, new_decoration);
	wlr_server_decoration_manager_set_default_mode(wlr_server_decoration_manager_create(display),
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	foreign = wlr_foreign_toplevel_manager_v1_create(display);
	wl_global_create(display, &org_kde_kwin_appmenu_manager_interface, 2, NULL, appmenu_bind);
	menu_publish(); /* the file exists before the bar starts and looks for it */
	ON(&wlr_session_lock_manager_v1_create(display)->events.new_lock, new_lock);
	idle = wlr_idle_notifier_v1_create(display);
	idle_inhibit = wlr_idle_inhibit_v1_create(display);
	ON(&idle_inhibit->events.new_inhibitor, new_inhibitor);
	ON(&wlr_xdg_activation_v1_create(display)->events.request_activate, request_activate);

	cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(cursor, layout);
	cursor_manager = wlr_xcursor_manager_create(NULL, 24);
	ON(&cursor->events.motion, cursor_motion);
	ON(&cursor->events.motion_absolute, cursor_motion_absolute);
	ON(&cursor->events.button, cursor_button);
	ON(&cursor->events.axis, cursor_axis);
	ON(&cursor->events.frame, cursor_frame);
	ON(&cursor->events.touch_down, touch_down);
	ON(&cursor->events.touch_motion, touch_motion);
	ON(&cursor->events.touch_up, touch_up);
	ON(&cursor->events.touch_cancel, touch_cancel);
	ON(&cursor->events.touch_frame, touch_frame);
	ON(&wlr_cursor_shape_manager_v1_create(display, 1)->events.request_set_shape, request_shape);

	seat = wlr_seat_create(display, "seat0");
	ON(&backend->events.new_input, new_input);
	ON(&seat->events.request_set_cursor, request_cursor);
	ON(&seat->pointer_state.events.focus_change, pointer_focus_change);
	ON(&seat->events.request_set_selection, request_set_selection);
	ON(&seat->events.request_set_primary_selection, request_set_primary_selection);
	ON(&seat->events.request_start_drag, request_start_drag);
	ON(&seat->events.start_drag, start_drag);

	const char *socket = wl_display_add_socket_auto(display);
	if (!socket || !wlr_backend_start(backend))
		return fprintf(stderr, "vola-wm: the backend did not start\n"), 1;
	setenv("WAYLAND_DISPLAY", socket, true);
	wlr_cursor_set_xcursor(cursor, cursor_manager, "default");
	if (startup)
		spawn(startup);
	wl_display_run(display);
	wl_display_destroy_clients(display);
	while (nforever > 0)
		wl_list_remove(&forever[--nforever].link);
	wlr_scene_node_destroy(&scene->tree.node);
	wlr_xcursor_manager_destroy(cursor_manager);
	wlr_cursor_destroy(cursor);
	wlr_allocator_destroy(allocator);
	wlr_renderer_destroy(renderer);
	wlr_backend_destroy(backend);
	wl_display_destroy(display);
	/* what the startup command left running (the sound server) */
	if (at_exit && system(at_exit)) {}
	return 0;
}
