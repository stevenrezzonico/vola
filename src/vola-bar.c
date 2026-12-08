/*
 * vola-bar: the bar and the desktop colour in one small process.
 *
 * One thread, one poll() loop. Left: the launcher button and the open windows.
 * Right: Bluetooth, Wi-Fi, volume, battery, date and time. The settings come from
 * ~/.config/vola/bar.conf, which user.sh renders from the palette.
 *
 * usage: vola-bar [CONFIG]    vola-bar --test
 * SIGUSR1 reads the volume again (the volume keys send it).
 * SIGUSR2 reads everything again (the Wi-Fi, Bluetooth and sound menus send it).
 */
#define _GNU_SOURCE
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <linux/input-event-codes.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>

#include <math.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <png.h>

#include <fcft/fcft.h>
#include <pixman.h>
#include <wayland-client.h>
#include "cursor-shape-v1.h"
#include "single-pixel-buffer-v1.h"
#include "viewporter.h"
#include "wlr-foreign-toplevel-management-unstable-v1.h"
#include "wlr-layer-shell-unstable-v1.h"

/* Logical pixels; multiplied by the output scale when drawing. */
enum { HEIGHT = 28, MARGIN = 16, GAP = 16, ICON_PX = 15, TITLE_MAX = 18, MAXSEG = 96 };

/* Nerd Font code points, the same ones the yambar configuration used. */
#define I_LAUNCHER "\U000F003B"
#define I_WINDOW "\U000F0614"
#define I_BLUETOOTH "\U000F00AF"
#define I_WIFI_OFF "\U000F05AA"
#define I_ETHERNET "\U000F0317"
#define I_VOLUME "\U000F057E"
#define I_MUTED "\U000F0581"
#define I_CHARGING "\U000F0084"

/* Wi-Fi signal in four steps; battery charge in steps of ten, 0 to 100. */
static const char *const wifi_icons[] = {"\U000F091F", "\U000F0922", "\U000F0925", "\U000F0928"};
static const char *const battery_icons[] = {
	"\U000F008E", "\U000F007A", "\U000F007B", "\U000F007C", "\U000F007D", "\U000F007E",
	"\U000F007F", "\U000F0080", "\U000F0081", "\U000F0082", "\U000F0079",
};

static const char *const app_icons[][2] = {
	{"foot", "\U000F018D"}, {"firefox", "\U000F0239"}, {"pcmanfm", "\U000F024B"},
	{"org.xfce.mousepad", "\U000F03EB"}, {"mpv", "\U000F040A"}, {"imv", "\U000F02E9"},
	{"org.pwmt.zathura", "\U000F0226"}, {"galculator", "\U000F00EC"},
	{"network.cycles.wdisplays", "\U000F0379"}, {"vola-settings", "\U000F0493"},
};

static struct {
	char location[8], font[64], icons[64], wifi[32], battery[32], launcher[160];
	char font_size[8], date[32], time[32];
	char wallpaper[512]; /* a picture's path, from the file "wallpaper" beside bar.conf; or empty */
	pixman_color_t bg, surface, border, text, muted, accent, warn, critical;
} cfg;

struct toplevel {
	struct zwlr_foreign_toplevel_handle_v1 *handle;
	char title[128], app[64];
	bool active, minimized, maximized;
	struct toplevel *next;
};

struct output {
	struct wl_output *wl;
	uint32_t name;
	int scale;
	struct wl_surface *bg;
	struct zwlr_layer_surface_v1 *bg_layer;
	struct wp_viewport *bg_viewport;
	struct wl_buffer *bg_buffer;
	struct output *next;
};

struct buffer {
	struct wl_buffer *wl;
	pixman_image_t *pix;
	void *data;
	size_t size;
	int w, h;
	bool busy;
};

/* One piece of text on the bar. Pieces with one group number are one item: an icon and
 * its text. An item with an action lights up under the pointer and takes clicks. */
struct seg {
	char text[80];
	bool icon;
	const pixman_color_t *colour;
	int gap;
	int group;
	const char *cmd;
	struct toplevel *win;
	bool volume;
	int x0, x1;
};

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct zwlr_layer_shell_v1 *shell;
static struct zwlr_foreign_toplevel_manager_v1 *toplevel_manager;
static struct wp_single_pixel_buffer_manager_v1 *pixel_manager;
static struct wp_viewporter *viewporter;
static struct wp_cursor_shape_manager_v1 *cursor_manager;

static struct output *outputs;
static struct toplevel *toplevels;

static struct {
	struct output *out;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	int width; /* logical; 0 until the compositor has configured the surface */
	bool pointer_inside;
	int pointer_x;
	int hover; /* group under the pointer when last drawn, -1 for none */
	int scroll; /* wheel travel not yet turned into a volume step */
} bar;

static struct fcft_font *font_ui, *font_icons;
static int font_scale;

static struct seg segs[MAXSEG];
static int nseg, group;
static bool dirty = true;

static char ssid[64];
static bool wifi_present, wired, bt_connected;
static int wifi_level; /* 0 to 3 */
static int volume = -1, volume_tries; /* -1: not known, nothing shown */
static bool muted;
static int battery = -1;
static bool charging;
static int timer_fd = -1;

/* The menu of a right click on a window's item: fuzzel runs it, we wait for the answer. */
enum act { ACT_SHOW, ACT_NEW, ACT_MINIMIZE, ACT_MAXIMIZE, ACT_CLOSE, ACT_CLOSE_ALL };
static struct {
	int fd; /* fuzzel's answer comes here; -1 while no menu is open */
	pid_t pid;
	char app[64];
	int n;
	struct { enum act act; struct toplevel *win; } item[24];
} menu = {.fd = -1};

static void die(const char *what)
{
	fprintf(stderr, "vola-bar: %s\n", what);
	exit(1);
}

/* --- text ------------------------------------------------------------------ */

/* Next code point of a UTF-8 string; malformed bytes come back as they are. */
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

/* Copy at most max characters (not bytes), with an ellipsis if something was cut. */
static void truncate_chars(char *dst, size_t size, const char *src, int max)
{
	const char *p = src;
	while (*p && max > 0) {
		utf8_next(&p);
		max--;
	}
	size_t n = (size_t)(p - src);
	if (n > size - 4)
		n = size - 4; /* shortcut: may split a character of a title longer than the buffer */
	memcpy(dst, src, n);
	strcpy(dst + n, *p ? "…" : "");
}

/* Draw the string, or only measure it when dst is NULL. Returns the x after it. */
static int draw_text(pixman_image_t *dst, struct fcft_font *font, int x, int height,
		const char *s, const pixman_color_t *colour)
{
	pixman_image_t *fill = dst ? pixman_image_create_solid_fill(colour) : NULL;
	int baseline = (height + font->ascent - font->descent) / 2;
	uint32_t prev = 0;
	while (*s) {
		uint32_t c = utf8_next(&s);
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, c, FCFT_SUBPIXEL_NONE);
		if (!g)
			continue;
		long kx = 0, ky = 0;
		if (prev && fcft_kerning(font, prev, c, &kx, &ky))
			x += (int)kx;
		if (dst && g->is_color_glyph)
			pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, dst, 0, 0, 0, 0,
				x + g->x, baseline - g->y, g->width, g->height);
		else if (dst)
			pixman_image_composite32(PIXMAN_OP_OVER, fill, g->pix, dst, 0, 0, 0, 0,
				x + g->x, baseline - g->y, g->width, g->height);
		x += g->advance.x;
		prev = c;
	}
	if (fill)
		pixman_image_unref(fill);
	return x;
}

static bool load_fonts(int scale)
{
	if (scale == font_scale)
		return font_ui && font_icons;
	if (font_ui)
		fcft_destroy(font_ui);
	if (font_icons)
		fcft_destroy(font_icons);
	char name[96], attrs[32];
	snprintf(name, sizeof name, "%s:size=%s", cfg.font, cfg.font_size);
	snprintf(attrs, sizeof attrs, "dpi=%d", 75 * scale); /* 75: what fontconfig assumes, and yambar did */
	font_ui = fcft_from_name(1, (const char *[]){name}, attrs);
	snprintf(name, sizeof name, "%s:pixelsize=%d", cfg.icons, ICON_PX * scale);
	font_icons = fcft_from_name(1, (const char *[]){name}, NULL);
	font_scale = scale;
	return font_ui && font_icons;
}

/* --- what the bar shows ---------------------------------------------------- */

static bool read_line(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	bool ok = fgets(buf, (int)size, f) != NULL;
	fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = 0;
	return ok;
}

static bool command_output(const char *cmd, char *buf, size_t size)
{
	FILE *f = popen(cmd, "r");
	if (!f)
		return false;
	size_t n = fread(buf, 1, size - 1, f);
	buf[n] = 0;
	return pclose(f) == 0;
}

/* One value out of "iwctl station IF show", by its label; empty when the label is absent.
 * "Connected network" is there only while connected. */
static void iwctl_field(char *out, size_t size, const char *text, const char *key)
{
	char clean[2048];
	size_t n = 0;
	for (const char *p = text; *p && n < sizeof clean - 1; p++) {
		if (*p == '\033') { /* colour codes: ESC [ ... letter */
			while (*p && !(*p >= '@' && *p <= '~' && *p != '['))
				p++;
			if (!*p)
				break;
			continue;
		}
		clean[n++] = *p;
	}
	clean[n] = 0;
	out[0] = 0;
	char *v = strstr(clean, key);
	if (!v)
		return;
	v += strlen(key);
	v += strspn(v, " \t");
	size_t len = strcspn(v, "\n");
	char *two = strstr(v, "  "); /* the columns are padded with spaces */
	if (two && (size_t)(two - v) < len)
		len = (size_t)(two - v);
	while (len && v[len - 1] == ' ')
		len--;
	if (len > size - 1)
		len = size - 1;
	memcpy(out, v, len);
	out[len] = 0;
}

/* Signal in dBm to four steps. */
static int rssi_level(int dbm)
{
	return dbm >= -55 ? 3 : dbm >= -67 ? 2 : dbm >= -78 ? 1 : 0;
}

/* True if a file matches the pattern; with value, only if one of them holds that line. */
static bool any_file(const char *pattern, const char *value)
{
	glob_t g;
	char buf[32];
	bool found = false;
	if (glob(pattern, 0, NULL, &g) == 0) {
		for (size_t i = 0; i < g.gl_pathc && !found; i++)
			found = !value || (read_line(g.gl_pathv[i], buf, sizeof buf) && !strcmp(buf, value));
		globfree(&g);
	}
	return found;
}

/* Wi-Fi name and signal, a cable, a Bluetooth device. The sysfs reads cost nothing; iwctl
 * is one short process, started on a kernel link event and once a minute while connected. */
static void update_network(void)
{
	char path[96], buf[4096], rssi[32];
	snprintf(path, sizeof path, "/sys/class/net/%s", cfg.wifi);
	wifi_present = cfg.wifi[0] && access(path, F_OK) == 0;
	ssid[0] = 0;
	if (wifi_present) {
		snprintf(path, sizeof path, "iwctl station %s show 2>/dev/null", cfg.wifi);
		if (command_output(path, buf, sizeof buf)) {
			iwctl_field(ssid, sizeof ssid, buf, "Connected network");
			iwctl_field(rssi, sizeof rssi, buf, "RSSI");
			wifi_level = rssi[0] ? rssi_level(atoi(rssi)) : 3;
		}
	}
	wired = any_file("/sys/class/net/e*/operstate", "up");
	/* shortcut: "connected" only. Whether the adapter is switched on is not shown: rfkill
	 * does not follow bluetoothctl's power switch, and asking BlueZ needs D-Bus. */
	bt_connected = any_file("/sys/class/bluetooth/hci*:*", NULL);
	dirty = true;
}

/* shortcut: the volume is read on the volume keys' signal and once a minute, so a change
 * made elsewhere (pavucontrol, an application) shows up to a minute late. Listen to
 * pipewire if that matters; it costs the pipewire client library in this process. */
static void update_volume(void)
{
	char buf[64];
	float v;
	if (command_output("wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null", buf, sizeof buf) &&
			sscanf(buf, "Volume: %f", &v) == 1) {
		volume = (int)(v * 100 + 0.5f);
		muted = strstr(buf, "MUTED") != NULL;
	} else {
		volume = -1;
	}
	dirty = true;
}

static void update_battery(void)
{
	char path[128], buf[32];
	/* A name under /sys/class/power_supply, or a whole directory (tests use one). */
	const char *dir = cfg.battery[0] == '/' ? "" : "/sys/class/power_supply/";
	battery = -1;
	if (!cfg.battery[0])
		return;
	snprintf(path, sizeof path, "%s%s/capacity", dir, cfg.battery);
	if (!read_line(path, buf, sizeof buf))
		return;
	battery = atoi(buf);
	if (battery > 100)
		battery = 100;
	snprintf(path, sizeof path, "%s%s/status", dir, cfg.battery);
	charging = read_line(path, buf, sizeof buf) && strcmp(buf, "Charging") == 0;
}

/* Wake at the next full minute; every two seconds while the sound server is still starting.
 * Absolute wall-clock time, so the clock is right straight after a resume or a time change. */
static void arm_timer(void)
{
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	struct itimerspec it = {0};
	if (volume < 0 && volume_tries < 15) {
		volume_tries++;
		it.it_value.tv_sec = now.tv_sec + 2;
	} else {
		it.it_value.tv_sec = now.tv_sec - now.tv_sec % 60 + 60;
	}
	timerfd_settime(timer_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL);
}

static void tick(void)
{
	update_volume();
	update_battery();
	if (ssid[0])
		update_network(); /* the signal changes without a link event */
	else
		bt_connected = any_file("/sys/class/bluetooth/hci*:*", NULL);
	dirty = true;
	arm_timer();
}

/* --- layout and drawing ---------------------------------------------------- */

static struct seg *add(const char *text, bool icon, const pixman_color_t *colour, int gap)
{
	if (nseg == MAXSEG)
		return &segs[MAXSEG - 1];
	struct seg *s = &segs[nseg++];
	memset(s, 0, sizeof *s);
	snprintf(s->text, sizeof s->text, "%s", text);
	s->icon = icon;
	s->colour = colour;
	s->gap = gap;
	s->group = group;
	return s;
}

static const char *icon_for(const char *app)
{
	for (size_t i = 0; i < sizeof app_icons / sizeof app_icons[0]; i++)
		if (strcmp(app, app_icons[i][0]) == 0)
			return app_icons[i][1];
	return I_WINDOW;
}

/* Windows of one application are one item on the bar. */
static bool same_app(const struct toplevel *a, const struct toplevel *b)
{
	return a == b || (a->app[0] && !strcmp(a->app, b->app));
}
static struct toplevel *app_first(struct toplevel *t)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (same_app(u, t))
			return u;
	return t;
}
static int app_count(const struct toplevel *t)
{
	int n = 0;
	for (struct toplevel *u = toplevels; u; u = u->next)
		n += same_app(u, t);
	return n;
}
/* The window an item stands for: the focused one, else the first that is not minimized. */
static struct toplevel *app_shown(struct toplevel *t)
{
	struct toplevel *open = NULL;
	for (struct toplevel *u = toplevels; u; u = u->next) {
		if (!same_app(u, t))
			continue;
		if (u->active)
			return u;
		if (!open && !u->minimized)
			open = u;
	}
	return open ? open : app_first(t);
}
/* The application's next window after this one, around the end of the list. */
static struct toplevel *app_next(struct toplevel *t)
{
	for (struct toplevel *u = t->next; u; u = u->next)
		if (same_app(u, t))
			return u;
	return app_first(t);
}
static bool is_window(const struct toplevel *t)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (u == t)
			return true;
	return false;
}

/* Fill segs[]; returns how many of them belong to the left side. */
static int build(void)
{
	char buf[80];
	nseg = group = 0;
	add(I_LAUNCHER, true, &cfg.text, 30)->cmd = cfg.launcher;
	/* Room for the right side is kept by stopping well before MAXSEG. */
	for (struct toplevel *t = toplevels; t && nseg < MAXSEG - 16; t = t->next) {
		if (app_first(t) != t)
			continue;
		struct toplevel *w = app_shown(t);
		int n = app_count(t);
		const pixman_color_t *c = w->active ? &cfg.text : &cfg.muted;
		group++;
		add(icon_for(w->app), true, &cfg.text, 6)->win = w;
		truncate_chars(buf, sizeof buf, w->title, TITLE_MAX);
		add(buf, false, c, n > 1 ? 6 : GAP)->win = w;
		if (n > 1) { /* how many windows the item holds */
			snprintf(buf, sizeof buf, "%d", n);
			add(buf, false, &cfg.muted, GAP)->win = w;
		}
	}
	int left = nseg;

	group++;
	add(I_BLUETOOTH, true, bt_connected ? &cfg.accent : &cfg.muted, GAP)->cmd = "bt-menu";
	group++;
	if (wired)
		add(I_ETHERNET, true, &cfg.text, wifi_present ? 10 : GAP)->cmd = "wifi-menu";
	if (wifi_present && ssid[0]) {
		add(wifi_icons[wifi_level], true, &cfg.text, 4)->cmd = "wifi-menu";
		add(ssid, false, &cfg.text, GAP)->cmd = "wifi-menu";
	} else if (wifi_present) {
		add(I_WIFI_OFF, true, &cfg.muted, GAP)->cmd = "wifi-menu";
	}
	group++;
	if (volume >= 0 && muted) {
		add(I_MUTED, true, &cfg.muted, GAP)->volume = true;
	} else if (volume >= 0) {
		add(I_VOLUME, true, &cfg.text, 4)->volume = true;
		snprintf(buf, sizeof buf, "%d%%", volume);
		add(buf, false, &cfg.text, GAP)->volume = true;
	}
	group++;
	if (battery >= 0) {
		add(charging ? I_CHARGING : battery_icons[battery / 10], true, &cfg.text, 4);
		snprintf(buf, sizeof buf, "%d%%", battery);
		add(buf, false, battery <= 10 ? &cfg.critical : battery <= 20 ? &cfg.warn : &cfg.text, GAP);
	}
	segs[nseg - 1].gap += 8;
	group++;
	time_t now = time(NULL);
	struct tm *tm = localtime(&now);
	strftime(buf, sizeof buf, cfg.date, tm);
	add(buf, false, &cfg.muted, 8);
	strftime(buf, sizeof buf, cfg.time, tm);
	add(buf, false, &cfg.text, 0);
	return left;
}

static void buffer_release(void *data, struct wl_buffer *wl)
{
	((struct buffer *)data)->busy = false;
}
static const struct wl_buffer_listener buffer_listener = {buffer_release};

static void buffer_free(struct buffer *b)
{
	if (b->wl) {
		wl_buffer_destroy(b->wl);
		pixman_image_unref(b->pix);
		munmap(b->data, b->size);
	}
	memset(b, 0, sizeof *b);
}

/* A buffer the compositor is not reading, of the wanted size; NULL if both are in use. */
static struct buffer *buffer_get(int w, int h)
{
	struct buffer *b = !bar.buffers[0].busy ? &bar.buffers[0] : !bar.buffers[1].busy ? &bar.buffers[1] : NULL;
	if (!b || (b->wl && b->w == w && b->h == h))
		return b;
	buffer_free(b);
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("vola-bar", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, (off_t)size) < 0)
		die("cannot allocate the bar's picture");
	b->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (b->data == MAP_FAILED)
		die("cannot map the bar's picture");
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	b->pix = pixman_image_create_bits_no_clear(PIXMAN_x8r8g8b8, w, h, b->data, w * 4);
	b->size = size;
	b->w = w;
	b->h = h;
	return b;
}

/* The item with an action at this x (buffer pixels), as its group number; -1 for none. */
static int group_at(int x)
{
	int s = bar.out ? bar.out->scale : 1;
	for (int i = 0; i < nseg; i++)
		if (x >= segs[i].x0 - 6 * s && x < segs[i].x1 + (segs[i].gap > 6 ? 6 : segs[i].gap) * s &&
				(segs[i].cmd || segs[i].win || segs[i].volume))
			return segs[i].group;
	return -1;
}

static uint32_t rgb(const pixman_color_t *c)
{
	return (uint32_t)(c->red >> 8) << 16 | (uint32_t)(c->green >> 8) << 8 | (c->blue >> 8);
}

/* A filled rectangle with round corners, drawn straight on the bar's background colour.
 * The corner pixels are blended by how much of each lies inside the circle (4 x 4 samples). */
static void rounded(struct buffer *b, int x, int y, int w, int h, int r, const pixman_color_t *c)
{
	if (x < 0 || y < 0 || x + w > b->w || y + h > b->h || w < 2 * r || h < 2 * r)
		return;
	pixman_image_fill_rectangles(PIXMAN_OP_SRC, b->pix, c, 2, (pixman_rectangle16_t[]){
		{(int16_t)(x + r), (int16_t)y, (uint16_t)(w - 2 * r), (uint16_t)h},
		{(int16_t)x, (int16_t)(y + r), (uint16_t)w, (uint16_t)(h - 2 * r)}});
	uint32_t fg = rgb(c), bg = rgb(&cfg.surface), *pixels = b->data;
	for (int cy = 0; cy < r; cy++) {
		for (int cx = 0; cx < r; cx++) {
			int inside = 0;
			for (int sy = 0; sy < 4; sy++) {
				for (int sx = 0; sx < 4; sx++) {
					/* distance from the circle's centre, in eighths of a pixel */
					int dx = 8 * (r - cx) - 2 * sx - 1, dy = 8 * (r - cy) - 2 * sy - 1;
					inside += dx * dx + dy * dy <= 64 * r * r;
				}
			}
			uint32_t mixed = 0;
			for (int shift = 0; shift < 24; shift += 8)
				mixed |= (((fg >> shift & 255) * inside + (bg >> shift & 255) * (16 - inside)) / 16) << shift;
			pixels[(y + cy) * b->w + x + cx] = mixed;
			pixels[(y + cy) * b->w + x + w - 1 - cx] = mixed;
			pixels[(y + h - 1 - cy) * b->w + x + cx] = mixed;
			pixels[(y + h - 1 - cy) * b->w + x + w - 1 - cx] = mixed;
		}
	}
}

static void draw(void)
{
	if (!dirty || !bar.surface || !bar.width)
		return;
	int s = bar.out->scale;
	if (!load_fonts(s))
		die("a font from bar.conf cannot be loaded");
	int w = bar.width * s, h = HEIGHT * s;
	struct buffer *b = buffer_get(w, h);
	if (!b)
		return; /* stays dirty; drawn when a buffer comes back */

	int left = build();
	int widths[MAXSEG], right_width = 0;
	for (int i = 0; i < nseg; i++) {
		widths[i] = draw_text(NULL, segs[i].icon ? font_icons : font_ui, 0, h, segs[i].text, NULL);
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
	}
	/* Windows that do not fit before the right side are left out, icon and title together. */
	int shown = left;
	for (int i = 1; i < left; i++) {
		if (segs[i].x1 + 8 * s > right_start) {
			for (shown = i; shown > 1 && segs[shown - 1].group == segs[i].group; shown--)
				;
			break;
		}
	}

	pixman_image_fill_rectangles(PIXMAN_OP_SRC, b->pix, &cfg.surface, 1,
		&(pixman_rectangle16_t){0, 0, (uint16_t)w, (uint16_t)h});
	for (int i = shown; i < left; i++) {
		segs[i].x0 = segs[i].x1 = -100 * s;
		segs[i].gap = 0;
	}
	/* The item under the pointer gets a tile behind it. */
	bar.hover = bar.pointer_inside ? group_at(bar.pointer_x * s) : -1;
	if (bar.hover >= 0) {
		int x0 = w, x1 = 0;
		for (int i = 0; i < nseg; i++) {
			if (segs[i].group != bar.hover || segs[i].x1 < 0)
				continue;
			x0 = segs[i].x0 < x0 ? segs[i].x0 : x0;
			x1 = segs[i].x1 > x1 ? segs[i].x1 : x1;
		}
		rounded(b, x0 - 6 * s, 3 * s, x1 - x0 + 12 * s, h - 6 * s, 6 * s, &cfg.border);
	}
	for (int i = 0; i < nseg; i++) {
		if (i >= shown && i < left)
			continue;
		draw_text(b->pix, segs[i].icon ? font_icons : font_ui, segs[i].x0, h, segs[i].text, segs[i].colour);
		/* The focused window: a line under its icon and title. */
		if (segs[i].win && segs[i].win->active && segs[i].icon) {
			int last = i;
			while (last + 1 < left && segs[last + 1].group == segs[i].group)
				last++;
			pixman_image_fill_rectangles(PIXMAN_OP_SRC, b->pix, &cfg.accent, 1,
				&(pixman_rectangle16_t){(int16_t)segs[i].x0, (int16_t)(h - 2 * s),
					(uint16_t)(segs[last].x1 - segs[i].x0), (uint16_t)(2 * s)});
		}
	}

	/* For tests: where each item is, in logical pixels, so a script can point at it. */
	const char *dump = getenv("VOLA_BAR_DUMP");
	FILE *f = dump ? fopen(dump, "w") : NULL;
	if (f) {
		for (int i = 0; i < nseg; i++)
			fprintf(f, "%d %d %d %s\n", segs[i].group, segs[i].x0 / s, segs[i].x1 / s, segs[i].icon ? "icon" : segs[i].text);
		fclose(f);
	}

	wl_surface_set_buffer_scale(bar.surface, s);
	wl_surface_attach(bar.surface, b->wl, 0, 0);
	wl_surface_damage_buffer(bar.surface, 0, 0, w, h);
	wl_surface_commit(bar.surface);
	b->busy = true;
	dirty = false;
}

/* --- clicks ---------------------------------------------------------------- */

/* Where a menu opened from the bar belongs: fuzzel options that put it at the pointer,
 * against the bar. The menu scripts (wifi-menu and the others) pass VOLA_MENU on. */
static void menu_place(bool at_pointer)
{
	char at[96];
	bool right = bar.pointer_x > bar.width / 2;
	snprintf(at, sizeof at, "--anchor=%s-%s --x-margin=%d --y-margin=4", strcmp(cfg.location, "top") ? "bottom" : "top",
		right ? "right" : "left", right ? bar.width - bar.pointer_x : bar.pointer_x);
	unsetenv("VOLA_POINTER");
	if (at_pointer)
		setenv("VOLA_MENU", at, 1);
	else
		unsetenv("VOLA_MENU");
}

/* Start a command that outlives us and leaves no zombie: fork twice. A menu is told
 * where the pointer is; anything else is not, nor are the programs it starts. */
static void spawn(const char *cmd, bool is_menu)
{
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			setsid();
			menu_place(is_menu);
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

/* Run a wpctl command on the default output and show the result at once. */
static void set_volume(const char *what)
{
	char cmd[96];
	snprintf(cmd, sizeof cmd, "wpctl %s >/dev/null 2>&1", what);
	if (system(cmd) == 0)
		update_volume();
}

static void show(struct toplevel *t)
{
	if (t->minimized)
		zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
	zwlr_foreign_toplevel_handle_v1_activate(t->handle, seat);
}

/* An application id that is safe inside a shell command, and so can be started again. */
static bool plain_name(const char *s)
{
	if (!*s || *s == '-')
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr("._-", *s))
			return false;
	return true;
}

/* The right-click menu of a window's item. With several windows it lists them first. */
static void menu_open(struct toplevel *w)
{
	if (menu.fd >= 0)
		return;
	char text[4096] = "", line[160], title[128];
	int n = app_count(w);
	menu.n = 0;
#define ITEM(label, action, window) do { \
		if (menu.n < 24 && strlen(text) + strlen(label) + 2 < sizeof text) { \
			strcat(text, label); strcat(text, "\n"); \
			menu.item[menu.n].act = action; menu.item[menu.n++].win = window; \
		} } while (0)
	if (n > 1)
		for (struct toplevel *u = toplevels; u; u = u->next) {
			if (!same_app(u, w) || menu.n >= 16)
				continue;
			truncate_chars(title, sizeof title, u->title[0] ? u->title : u->app, 40);
			for (char *c = title; *c; c++)
				if (*c == '\n')
					*c = ' ';
			snprintf(line, sizeof line, "%s%s", title, u->active ? "  \u25cf" : "");
			ITEM(line, ACT_SHOW, u);
		}
	if (plain_name(w->app))
		ITEM("New window", ACT_NEW, w);
	ITEM(w->minimized ? "Show" : "Minimize", ACT_MINIMIZE, w);
	ITEM(w->maximized ? "Unmaximize" : "Maximize", ACT_MAXIMIZE, w);
	if (n > 1) {
		ITEM("Close this window", ACT_CLOSE, w);
		ITEM("Close all windows", ACT_CLOSE_ALL, w);
	} else {
		ITEM("Close", ACT_CLOSE, w);
	}
#undef ITEM
	snprintf(menu.app, sizeof menu.app, "%s", w->app);
	int in[2], out[2];
	if (pipe2(in, O_CLOEXEC) < 0)
		return;
	if (pipe2(out, O_CLOEXEC) < 0) {
		close(in[0]), close(in[1]);
		return;
	}
	menu.pid = fork();
	if (menu.pid == 0) {
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		dup2(in[0], 0), dup2(out[1], 1);
		menu_place(true);
		snprintf(line, sizeof line, "exec fuzzel --dmenu --index --hide-prompt --lines %d --width %d $VOLA_MENU", menu.n, n > 1 ? 40 : 18);
		execl("/bin/sh", "sh", "-c", line, (char *)NULL);
		_exit(127);
	}
	close(in[0]), close(out[1]);
	if (menu.pid < 0 || write(in[1], text, strlen(text)) < 0) {
		close(in[1]), close(out[0]);
		return;
	}
	close(in[1]);
	menu.fd = out[0];
}

/* fuzzel has ended: its answer is the number of the chosen line, or nothing. A window
 * may have closed meanwhile, so each one is looked up again. */
static void menu_answer(void)
{
	char buf[16] = "";
	ssize_t got = read(menu.fd, buf, sizeof buf - 1);
	close(menu.fd);
	menu.fd = -1;
	waitpid(menu.pid, NULL, 0);
	int i = got > 0 && isdigit((unsigned char)buf[0]) ? atoi(buf) : -1;
	if (i < 0 || i >= menu.n)
		return;
	struct toplevel *w = menu.item[i].win;
	char cmd[200];
	if (menu.item[i].act == ACT_NEW) {
		/* by its desktop file, as the launcher would; else the id is the command's name */
		snprintf(cmd, sizeof cmd, "gtk-launch %s >/dev/null 2>&1 || exec %s", menu.app, menu.app);
		spawn(cmd, false);
		return;
	}
	if (!is_window(w) || strcmp(w->app, menu.app))
		return;
	switch (menu.item[i].act) {
	case ACT_SHOW: show(w); break;
	case ACT_MINIMIZE:
		if (w->minimized)
			show(w);
		else
			zwlr_foreign_toplevel_handle_v1_set_minimized(w->handle);
		break;
	case ACT_MAXIMIZE:
		if (w->maximized)
			zwlr_foreign_toplevel_handle_v1_unset_maximized(w->handle);
		else
			zwlr_foreign_toplevel_handle_v1_set_maximized(w->handle);
		show(w);
		break;
	case ACT_CLOSE: zwlr_foreign_toplevel_handle_v1_close(w->handle); break;
	case ACT_CLOSE_ALL:
		for (struct toplevel *u = toplevels; u; u = u->next)
			if (same_app(u, w))
				zwlr_foreign_toplevel_handle_v1_close(u->handle);
		break;
	default: break;
	}
}

/* Left: focus a window (the focused one is minimized instead; with several windows of
 * one application, the next of them comes forward), run an item's command, mute.
 * Middle: close a window. Right: a window's menu, the sound menu, an item's own menu;
 * on the launcher button and on the empty bar, the desktop menu. */
static void click(int x, uint32_t button)
{
	int g = group_at(x * bar.out->scale);
	for (int i = 0; i < nseg; i++) {
		struct seg *s = &segs[i];
		if (s->group != g)
			continue;
		if (s->win && button == BTN_MIDDLE) {
			zwlr_foreign_toplevel_handle_v1_close(s->win->handle);
		} else if (s->win && button == BTN_RIGHT) {
			menu_open(s->win);
		} else if (s->win && button == BTN_LEFT && s->win->active && app_count(s->win) > 1) {
			show(app_next(s->win));
		} else if (s->win && button == BTN_LEFT && s->win->active) {
			zwlr_foreign_toplevel_handle_v1_set_minimized(s->win->handle);
		} else if (s->win && button == BTN_LEFT) {
			show(s->win);
		} else if (s->volume && button == BTN_LEFT) {
			set_volume("set-mute @DEFAULT_AUDIO_SINK@ toggle");
		} else if (s->volume && button == BTN_RIGHT) {
			spawn("sound-menu", true);
		} else if (s->cmd == cfg.launcher && button == BTN_LEFT) {
			spawn(s->cmd, false);
		} else if (s->cmd == cfg.launcher && button == BTN_RIGHT) {
			spawn("desktop-menu", true);
		} else if (s->cmd && (button == BTN_LEFT || button == BTN_RIGHT)) {
			spawn(s->cmd, true);
		}
		return;
	}
	if (button == BTN_RIGHT)
		spawn("desktop-menu", true);
}

/* Redraw when the pointer has moved onto another item, or off one. */
static void hover_changed(void)
{
	int now = bar.pointer_inside && bar.out ? group_at(bar.pointer_x * bar.out->scale) : -1;
	if (now != bar.hover)
		dirty = true;
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface,
		wl_fixed_t x, wl_fixed_t y)
{
	bar.pointer_inside = surface == bar.surface;
	bar.pointer_x = wl_fixed_to_int(x);
	/* Without this the pointer keeps the shape of whatever it left, a resize arrow for one. */
	if (cursor_manager) {
		struct wp_cursor_shape_device_v1 *dev = wp_cursor_shape_manager_v1_get_pointer(cursor_manager, p);
		wp_cursor_shape_device_v1_set_shape(dev, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
		wp_cursor_shape_device_v1_destroy(dev);
	}
	bar.scroll = 0;
	hover_changed();
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface)
{
	bar.pointer_inside = false;
	hover_changed();
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	bar.pointer_x = wl_fixed_to_int(x);
	hover_changed();
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
		uint32_t button, uint32_t state)
{
	if (bar.pointer_inside && bar.surface && state == WL_POINTER_BUTTON_STATE_PRESSED)
		click(bar.pointer_x, button);
}
/* The wheel over the volume: one notch (15 units) is 5%. A touchpad sends many small
 * events, so the travel is added up first. */
static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value)
{
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || !bar.pointer_inside || !bar.out)
		return;
	int g = group_at(bar.pointer_x * bar.out->scale);
	bool on_volume = false;
	for (int i = 0; i < nseg; i++)
		on_volume |= segs[i].group == g && segs[i].volume;
	if (!on_volume)
		return;
	bar.scroll += wl_fixed_to_int(value * 4); /* quarter units, so slow travel is not lost */
	while (bar.scroll <= -60) {
		set_volume("set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+");
		bar.scroll += 60;
	}
	while (bar.scroll >= 60) {
		set_volume("set-volume @DEFAULT_AUDIO_SINK@ 5%-");
		bar.scroll -= 60;
	}
}
static void pointer_frame(void *data, struct wl_pointer *p) {}
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t source) {}
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis) {}
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t discrete) {}
static const struct wl_pointer_listener pointer_listener = {
	pointer_enter, pointer_leave, pointer_motion, pointer_button, pointer_axis,
	pointer_frame, pointer_axis_source, pointer_axis_stop, pointer_axis_discrete,
};

/* shortcut: mouse and touchpad only. A touchscreen needs a wl_touch listener here. */
static void seat_capabilities(void *data, struct wl_seat *s, uint32_t caps)
{
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
		pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(pointer, &pointer_listener, NULL);
	} else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer) {
		wl_pointer_destroy(pointer);
		pointer = NULL;
	}
}
static void seat_name(void *data, struct wl_seat *s, const char *name) {}
static const struct wl_seat_listener seat_listener = {seat_capabilities, seat_name};

/* --- windows --------------------------------------------------------------- */

static void toplevel_title(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
	struct toplevel *t = data;
	snprintf(t->title, sizeof t->title, "%s", title);
}
static void toplevel_app_id(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app)
{
	struct toplevel *t = data;
	snprintf(t->app, sizeof t->app, "%s", app);
}
static void toplevel_output(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void toplevel_state(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states)
{
	struct toplevel *t = data;
	uint32_t *s;
	t->active = t->minimized = t->maximized = false;
	wl_array_for_each(s, states) {
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED)
			t->active = true;
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED)
			t->minimized = true;
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED)
			t->maximized = true;
	}
}
static void toplevel_done(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	dirty = true;
}
static void toplevel_closed(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	for (struct toplevel **p = &toplevels; *p; p = &(*p)->next) {
		if (*p == data) {
			*p = (*p)->next;
			break;
		}
	}
	zwlr_foreign_toplevel_handle_v1_destroy(h);
	free(data);
	nseg = 0; /* no click may reach the freed window before the next draw */
	dirty = true;
}
static void toplevel_parent(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
		struct zwlr_foreign_toplevel_handle_v1 *parent) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
	toplevel_title, toplevel_app_id, toplevel_output, toplevel_output,
	toplevel_state, toplevel_done, toplevel_closed, toplevel_parent,
};

static void manager_toplevel(void *data, struct zwlr_foreign_toplevel_manager_v1 *m,
		struct zwlr_foreign_toplevel_handle_v1 *h)
{
	struct toplevel *t = calloc(1, sizeof *t);
	if (!t)
		die("out of memory");
	t->handle = h;
	struct toplevel **p = &toplevels;
	while (*p)
		p = &(*p)->next; /* in opening order */
	*p = t;
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &toplevel_listener, t);
}
static void manager_finished(void *data, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {manager_toplevel, manager_finished};

/* --- surfaces -------------------------------------------------------------- */

static void bar_create(void);

static void bar_destroy(void)
{
	if (!bar.surface)
		return;
	zwlr_layer_surface_v1_destroy(bar.layer);
	wl_surface_destroy(bar.surface);
	buffer_free(&bar.buffers[0]);
	buffer_free(&bar.buffers[1]);
	memset(&bar, 0, sizeof bar);
	nseg = 0;
}

static void bar_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	bar.width = (int)w;
	dirty = true;
}
static void bar_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	bar_destroy();
	bar_create();
}
static const struct zwlr_layer_surface_v1_listener bar_listener = {bar_configure, bar_closed};

/* The bar goes on the first screen, like yambar. */
static void bar_create(void)
{
	if (bar.surface || !outputs)
		return;
	bool bottom = strcmp(cfg.location, "bottom") == 0;
	bar.out = outputs;
	bar.hover = -1;
	bar.surface = wl_compositor_create_surface(compositor);
	bar.layer = zwlr_layer_shell_v1_get_layer_surface(shell, bar.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "panel");
	zwlr_layer_surface_v1_add_listener(bar.layer, &bar_listener, NULL);
	zwlr_layer_surface_v1_set_size(bar.layer, 0, HEIGHT);
	zwlr_layer_surface_v1_set_anchor(bar.layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
		(bottom ? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM : ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP));
	zwlr_layer_surface_v1_set_exclusive_zone(bar.layer, HEIGHT);
	wl_surface_commit(bar.surface);
}

static void bg_destroy(struct output *o)
{
	if (!o->bg)
		return;
	if (o->bg_buffer)
		wl_buffer_destroy(o->bg_buffer);
	wp_viewport_destroy(o->bg_viewport);
	zwlr_layer_surface_v1_destroy(o->bg_layer);
	wl_surface_destroy(o->bg);
	o->bg = NULL;
	o->bg_buffer = NULL;
}

/* --- the background picture ------------------------------------------------ */

/* A picture larger than this is not loaded: decoded it would need over 96 MB for a moment. */
enum { MAX_PIXELS = 24 * 1000 * 1000 };

struct jpeg_trap {
	struct jpeg_error_mgr mgr;
	jmp_buf jump;
};
/* libjpeg's own handler ends the process: one bad file would take the bar down at every login. */
static void jpeg_error(j_common_ptr c)
{
	longjmp(((struct jpeg_trap *)c->err)->jump, 1);
}
static void jpeg_quiet(j_common_ptr c) {}

/* Decoded to at least want_w x want_h where the file allows: JPEG can halve itself while decoding. */
static uint32_t *load_jpeg(FILE *f, int *w, int *h, int want_w, int want_h)
{
	struct jpeg_decompress_struct c;
	struct jpeg_trap trap;
	uint32_t *volatile pixels = NULL;
	c.err = jpeg_std_error(&trap.mgr);
	trap.mgr.error_exit = jpeg_error;
	trap.mgr.output_message = jpeg_quiet;
	if (setjmp(trap.jump)) {
		jpeg_destroy_decompress(&c);
		free(pixels);
		return NULL;
	}
	jpeg_create_decompress(&c);
	jpeg_stdio_src(&c, f);
	jpeg_read_header(&c, TRUE);
	c.out_color_space = JCS_EXT_BGRA; /* in memory the same as pixman's x8r8g8b8 */
	c.scale_num = 1;
	c.scale_denom = 1;
	while (c.scale_denom < 8 && (int)(c.image_width / (c.scale_denom * 2)) >= want_w &&
			(int)(c.image_height / (c.scale_denom * 2)) >= want_h)
		c.scale_denom *= 2;
	jpeg_start_decompress(&c);
	if ((uint64_t)c.output_width * c.output_height > MAX_PIXELS)
		longjmp(trap.jump, 1);
	pixels = malloc((size_t)c.output_width * c.output_height * 4);
	if (!pixels)
		longjmp(trap.jump, 1);
	while (c.output_scanline < c.output_height) {
		JSAMPROW row = (JSAMPROW)(pixels + (size_t)c.output_scanline * c.output_width);
		jpeg_read_scanlines(&c, &row, 1);
	}
	jpeg_finish_decompress(&c);
	if (trap.mgr.num_warnings) /* a cut-off file decodes to grey: show the plain colour instead */
		longjmp(trap.jump, 1);
	*w = (int)c.output_width;
	*h = (int)c.output_height;
	jpeg_destroy_decompress(&c);
	return pixels;
}

static uint32_t *load_png(FILE *f, int *w, int *h)
{
	png_image image = {.version = PNG_IMAGE_VERSION};
	if (!png_image_begin_read_from_stdio(&image, f))
		return NULL;
	image.format = PNG_FORMAT_BGRA;
	uint32_t *pixels = (uint64_t)image.width * image.height > MAX_PIXELS ? NULL : malloc(PNG_IMAGE_SIZE(image));
	if (!pixels || !png_image_finish_read(&image, NULL, pixels, 0, NULL)) {
		png_image_free(&image);
		free(pixels);
		return NULL;
	}
	*w = (int)image.width;
	*h = (int)image.height;
	return pixels;
}

/* The picture, scaled to cover w x h pixels and cropped at the centre, as a buffer for
 * the compositor; NULL if the file cannot be used. Nothing of it stays in this process:
 * the decoded copy is freed and the buffer's memory is unmapped before it is sent.
 * shortcut: one bilinear pass. A PNG several times larger than the screen comes out a
 * little rough (a JPEG is halved while decoding); resize such a file once by hand. */
static struct wl_buffer *picture(int w, int h)
{
	FILE *f = fopen(cfg.wallpaper, "rb");
	if (!f)
		return NULL;
	int first = fgetc(f), pw = 0, ph = 0;
	rewind(f);
	uint32_t *pixels = first == 0xff ? load_jpeg(f, &pw, &ph, w, h) : first == 0x89 ? load_png(f, &pw, &ph) : NULL;
	fclose(f);
	if (!pixels || pw < 1 || ph < 1) {
		free(pixels);
		return NULL;
	}
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("vola-bar-picture", MFD_CLOEXEC);
	void *data = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	struct wl_buffer *buffer = NULL;
	if (data != MAP_FAILED) {
		pixman_image_t *src = pixman_image_create_bits_no_clear(PIXMAN_x8r8g8b8, pw, ph, pixels, pw * 4);
		pixman_image_t *dst = pixman_image_create_bits_no_clear(PIXMAN_x8r8g8b8, w, h, data, w * 4);
		double scale = fmax((double)w / pw, (double)h / ph);
		struct pixman_f_transform ft;
		pixman_transform_t t;
		pixman_f_transform_init_scale(&ft, 1 / scale, 1 / scale);
		pixman_f_transform_translate(&ft, NULL, (pw - w / scale) / 2, (ph - h / scale) / 2);
		pixman_transform_from_pixman_f_transform(&t, &ft);
		pixman_image_set_transform(src, &t);
		pixman_image_set_filter(src, PIXMAN_FILTER_BILINEAR, NULL, 0);
		pixman_image_set_repeat(src, PIXMAN_REPEAT_PAD);
		pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0, 0, 0, w, h);
		pixman_image_unref(src);
		pixman_image_unref(dst);
		munmap(data, size);
		struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
		buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
		wl_shm_pool_destroy(pool);
	}
	if (fd >= 0)
		close(fd);
	free(pixels);
	return buffer;
}

/* The desktop: the chosen picture, or else the colour as one pixel stretched by the
 * compositor, which costs no memory at all. */
static void bg_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	struct output *o = data;
	zwlr_layer_surface_v1_ack_configure(l, serial);
	struct wl_buffer *pic = cfg.wallpaper[0] && w && h && w * o->scale <= 16384 && h * o->scale <= 16384 ?
		picture((int)w * o->scale, (int)h * o->scale) : NULL;
	if (!pic && !o->bg_buffer)
		o->bg_buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager,
			cfg.bg.red * 0x10001u, cfg.bg.green * 0x10001u, cfg.bg.blue * 0x10001u, 0xffffffffu);
	wl_surface_attach(o->bg, pic ? pic : o->bg_buffer, 0, 0);
	wl_surface_damage_buffer(o->bg, 0, 0, INT32_MAX, INT32_MAX);
	wp_viewport_set_destination(o->bg_viewport, (int32_t)w, (int32_t)h);
	wl_surface_commit(o->bg);
	if (pic)
		wl_buffer_destroy(pic); /* the compositor has its copy by now, as with swaybg */
}
static void bg_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	bg_destroy(data);
}
static const struct zwlr_layer_surface_v1_listener bg_listener = {bg_configure, bg_closed};

static void bg_create(struct output *o)
{
	/* shortcut: no desktop colour without these two protocols (wlroots 0.17 and later have
	 * them). Fall back to a full-size shm buffer if another compositor is ever used. */
	if (o->bg || !pixel_manager || !viewporter)
		return;
	o->bg = wl_compositor_create_surface(compositor);
	struct wl_region *none = wl_compositor_create_region(compositor);
	wl_surface_set_input_region(o->bg, none); /* clicks on the desktop go to the compositor: a right click opens the menu */
	wl_region_destroy(none);
	o->bg_viewport = wp_viewporter_get_viewport(viewporter, o->bg);
	o->bg_layer = zwlr_layer_shell_v1_get_layer_surface(shell, o->bg, o->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "wallpaper");
	zwlr_layer_surface_v1_add_listener(o->bg_layer, &bg_listener, o);
	zwlr_layer_surface_v1_set_anchor(o->bg_layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
	zwlr_layer_surface_v1_set_exclusive_zone(o->bg_layer, -1);
	wl_surface_commit(o->bg);
}

static void output_geometry(void *data, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph,
		int32_t subpixel, const char *make, const char *model, int32_t transform) {}
static void output_mode(void *data, struct wl_output *w, uint32_t flags, int32_t width, int32_t height, int32_t refresh) {}
static void output_done(void *data, struct wl_output *w)
{
	dirty = true;
}
/* shortcut: whole-number scales only. A fractional scale is drawn at the next whole
 * number and scaled down by the compositor; add wp_fractional_scale if text looks soft. */
static void output_scale(void *data, struct wl_output *w, int32_t scale)
{
	((struct output *)data)->scale = scale;
}
static void output_name(void *data, struct wl_output *w, const char *name) {}
static const struct wl_output_listener output_listener = {
	output_geometry, output_mode, output_done, output_scale, output_name, output_name,
};

/* --- registry -------------------------------------------------------------- */

static bool started; /* the first roundtrip is over: every global is known */

static void global_add(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
#define MIN(a, b) ((a) < (b) ? (a) : (b))
	if (!strcmp(iface, wl_compositor_interface.name)) {
		compositor = wl_registry_bind(r, name, &wl_compositor_interface, MIN(version, 4));
	} else if (!strcmp(iface, wl_shm_interface.name)) {
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
		seat = wl_registry_bind(r, name, &wl_seat_interface, MIN(version, 5));
		wl_seat_add_listener(seat, &seat_listener, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
		shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, MIN(version, 4));
	} else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
		toplevel_manager = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface, MIN(version, 3));
		zwlr_foreign_toplevel_manager_v1_add_listener(toplevel_manager, &manager_listener, NULL);
	} else if (!strcmp(iface, wp_single_pixel_buffer_manager_v1_interface.name)) {
		pixel_manager = wl_registry_bind(r, name, &wp_single_pixel_buffer_manager_v1_interface, 1);
	} else if (!strcmp(iface, wp_viewporter_interface.name)) {
		viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	} else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) {
		cursor_manager = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
	} else if (!strcmp(iface, wl_output_interface.name)) {
		struct output *o = calloc(1, sizeof *o);
		if (!o)
			die("out of memory");
		o->wl = wl_registry_bind(r, name, &wl_output_interface, MIN(version, 4));
		o->name = name;
		o->scale = 1;
		wl_output_add_listener(o->wl, &output_listener, o);
		struct output **p = &outputs;
		while (*p)
			p = &(*p)->next;
		*p = o;
		if (started) { /* a screen plugged in later */
			bg_create(o);
			bar_create();
		}
	}
#undef MIN
}

static void global_remove(void *data, struct wl_registry *r, uint32_t name)
{
	for (struct output **p = &outputs; *p; p = &(*p)->next) {
		struct output *o = *p;
		if (o->name != name)
			continue;
		*p = o->next;
		bg_destroy(o);
		if (bar.out == o)
			bar_destroy();
		wl_output_destroy(o->wl);
		free(o);
		bar_create();
		return;
	}
}
static const struct wl_registry_listener registry_listener = {global_add, global_remove};

/* --- configuration --------------------------------------------------------- */

static pixman_color_t colour(const char *hex)
{
	unsigned long v = strtoul(hex, NULL, 16);
	return (pixman_color_t){(v >> 16 & 255) * 257, (v >> 8 & 255) * 257, (v & 255) * 257, 0xffff};
}

static void load_config(const char *path)
{
	const struct { const char *key; char *text; size_t size; pixman_color_t *colour; } keys[] = {
		{"location", cfg.location, sizeof cfg.location, NULL},
		{"font", cfg.font, sizeof cfg.font, NULL},
		{"font_size", cfg.font_size, sizeof cfg.font_size, NULL},
		{"icons", cfg.icons, sizeof cfg.icons, NULL},
		{"wifi", cfg.wifi, sizeof cfg.wifi, NULL},
		{"battery", cfg.battery, sizeof cfg.battery, NULL},
		{"launcher", cfg.launcher, sizeof cfg.launcher, NULL},
		{"bg", NULL, 0, &cfg.bg}, {"surface", NULL, 0, &cfg.surface}, {"text", NULL, 0, &cfg.text},
		{"muted", NULL, 0, &cfg.muted}, {"accent", NULL, 0, &cfg.accent},
		{"warn", NULL, 0, &cfg.warn}, {"critical", NULL, 0, &cfg.critical},
		{"border", NULL, 0, &cfg.border},
		{"date", cfg.date, sizeof cfg.date, NULL}, {"time", cfg.time, sizeof cfg.time, NULL},
	};
	FILE *f = fopen(path, "r");
	if (!f) {
		perror(path);
		die("no configuration; run user.sh");
	}
	char line[256];
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		char *value = strchr(line, ' ');
		if (line[0] == '#' || !value)
			continue;
		*value++ = 0;
		for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
			if (strcmp(line, keys[i].key))
				continue;
			if (keys[i].colour)
				*keys[i].colour = colour(value);
			else
				snprintf(keys[i].text, keys[i].size, "%s", value);
		}
	}
	fclose(f);
	if (!cfg.font[0] || !cfg.icons[0] || !cfg.font_size[0])
		die("bar.conf names no font");
	/* The picture's path has a file of its own: any character may be in it, and the
	 * template renderer could not carry that. */
	char beside[600];
	const char *slash = strrchr(path, '/');
	snprintf(beside, sizeof beside, "%.*swallpaper", slash ? (int)(slash - path + 1) : 0, path);
	if (!read_line(beside, cfg.wallpaper, sizeof cfg.wallpaper))
		cfg.wallpaper[0] = 0;
	if (!cfg.date[0])
		strcpy(cfg.date, "%d/%m/%Y");
	if (!cfg.time[0])
		strcpy(cfg.time, "%H:%M");
}

static void self_test(void)
{
	const char *s = "aé…" I_WINDOW;
	assert(utf8_next(&s) == 'a' && utf8_next(&s) == 0xe9 && utf8_next(&s) == 0x2026 && utf8_next(&s) == 0xF0614 && !*s);
	char buf[32];
	truncate_chars(buf, sizeof buf, "été indien", 3);
	assert(!strcmp(buf, "été…"));
	truncate_chars(buf, sizeof buf, "abc", 3);
	assert(!strcmp(buf, "abc"));
	truncate_chars(buf, 8, "abcdefghij", 9);
	assert(strlen(buf) < 8);
	iwctl_field(buf, sizeof buf, "  Scanning   no\n\033[1m  Connected network\033[0m     Casa Rossi          \n  Frequency  5180\n  RSSI   -61 dBm   \n", "Connected network");
	assert(!strcmp(buf, "Casa Rossi"));
	iwctl_field(buf, sizeof buf, "  RSSI   -61 dBm   \n", "RSSI");
	assert(atoi(buf) == -61 && rssi_level(-61) == 2 && rssi_level(-90) == 0 && rssi_level(-40) == 3);
	iwctl_field(buf, sizeof buf, "  State   disconnected\n", "Connected network");
	assert(!buf[0]);
	/* two terminals and a browser: two items, and a click on the focused terminal's item
	 * goes to the other terminal */
	static struct toplevel w3 = {.app = "foot", .active = true}, w2 = {.app = "firefox", .next = &w3},
		w1 = {.app = "foot", .minimized = true, .next = &w2}, lone = {.app = ""};
	toplevels = &w1;
	assert(app_first(&w3) == &w1 && app_first(&w2) == &w2 && app_count(&w1) == 2 && app_count(&w2) == 1);
	assert(app_shown(&w1) == &w3 && app_next(&w3) == &w1 && app_next(&w1) == &w3 && app_next(&w2) == &w2);
	w3.active = false;
	assert(app_shown(&w1) == &w3 && is_window(&w2) && !is_window(&lone) && app_count(&lone) == 0);
	assert(plain_name("org.xfce.mousepad") && !plain_name("a;b") && !plain_name("") && !plain_name("-x"));
	toplevels = NULL;
	pixman_color_t c = colour("0A84FF");
	assert(c.red == 0x0a0a && c.green == 0x8484 && c.blue == 0xffff);
	puts("vola-bar: self-test passed");
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		self_test();
		return 0;
	}
	char path[512];
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (argc > 1)
		snprintf(path, sizeof path, "%s", argv[1]);
	else if (xdg && xdg[0])
		snprintf(path, sizeof path, "%s/vola/bar.conf", xdg);
	else
		snprintf(path, sizeof path, "%s/.config/vola/bar.conf", home ? home : "");
	load_config(path);

	/* Before anything is started: children must not get these from us blocked, see spawn(). */
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	sigaddset(&mask, SIGUSR2);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	int signal_fd = signalfd(-1, &mask, SFD_CLOEXEC);
	timer_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
	/* Link changes from the kernel: no polling for Wi-Fi. */
	int link_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
	struct sockaddr_nl addr = {.nl_family = AF_NETLINK, .nl_groups = RTMGRP_LINK};
	if (link_fd >= 0)
		bind(link_fd, (struct sockaddr *)&addr, sizeof addr);

	display = wl_display_connect(NULL);
	if (!display)
		die("no Wayland display; start it from the session's autostart");
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!compositor || !shm || !shell)
		die("the compositor lacks wl_compositor, wl_shm or layer-shell");
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	started = true;
	for (struct output *o = outputs; o; o = o->next)
		bg_create(o);
	bar_create();
	update_network();
	tick();

	struct pollfd fds[] = {
		{wl_display_get_fd(display), POLLIN, 0}, {timer_fd, POLLIN, 0},
		{signal_fd, POLLIN, 0}, {link_fd, POLLIN, 0}, {-1, POLLIN, 0},
	};
	for (;;) {
		while (wl_display_prepare_read(display) != 0)
			wl_display_dispatch_pending(display);
		draw();
		if (wl_display_flush(display) < 0 && errno != EAGAIN)
			break;
		fds[4].fd = menu.fd; /* -1 while no menu is open: poll skips it */
		fds[4].revents = 0;
		if (poll(fds, 5, -1) < 0 && errno != EINTR)
			break;
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(display) < 0)
				break;
		} else {
			wl_display_cancel_read(display);
			if (fds[0].revents & (POLLERR | POLLHUP))
				break; /* the compositor is gone */
		}
		if (wl_display_dispatch_pending(display) < 0)
			break;
		char scratch[4096];
		if (fds[1].revents & POLLIN) {
			if (read(timer_fd, scratch, 8) < 0 && errno != ECANCELED && errno != EAGAIN)
				break;
			tick();
		}
		if (fds[2].revents & POLLIN) {
			struct signalfd_siginfo info;
			if (read(signal_fd, &info, sizeof info) > 0) {
				update_volume();
				if (info.ssi_signo == SIGUSR2) {
					update_battery();
					update_network();
				}
			}
		}
		if (fds[4].revents && menu.fd >= 0)
			menu_answer();
		if (fds[3].revents & POLLIN) {
			while (recv(link_fd, scratch, sizeof scratch, 0) > 0)
				;
			update_network();
		}
	}
	return 0;
}
