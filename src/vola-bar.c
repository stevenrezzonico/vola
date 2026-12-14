/*
 * vola-bar: the menu bar, the dock, their menus and the desktop picture in one small process.
 *
 * One thread, one poll() loop.
 * - The bar, at the top. Left: the Vola menu, the focused application's name and its menus.
 *   Right: Bluetooth, network, volume, battery, date and time.
 * - The dock, at the bottom centre: the applications kept there and the running ones.
 * - Menus are drawn here. An application that publishes its menu on D-Bus (the dbusmenu
 *   interface; Firefox and Qt do) gets it shown in the bar; any other gets File and Window.
 * The settings come from ~/.config/vola/bar.conf, which user.sh renders from the palette.
 *
 * usage: vola-bar [CONFIG]    vola-bar --test
 * SIGUSR1 reads the volume again (Settings sends it).
 * SIGWINCH reads the volume again and shows the volume panel for a moment (the volume keys).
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
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <linux/input-event-codes.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>

#include <math.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <png.h>

#include <dbus/dbus.h>
#include <fcft/fcft.h>
#include <pixman.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "cursor-shape-v1.h"
#include "single-pixel-buffer-v1.h"
#include "viewporter.h"
#include "wlr-foreign-toplevel-management-unstable-v1.h"
#include "wlr-layer-shell-unstable-v1.h"

/* Logical pixels; multiplied by the output scale when drawing. */
enum {
	HEIGHT = 28, MOON = 18, MARGIN = 14, GAP = 16, ICON_PX = 15, MAXSEG = 48,
	/* the dock: icon gap, padding of the panel, room under the icons for the dot, gap to the
	 * screen edge, and the strip above the panel where an icon's name is shown */
	DOCK_GAP = 6, DOCK_PAD = 6, DOCK_DOT = 9, DOCK_EDGE = 6, DOCK_LABEL = 34, MAXDOCK = 32, DOCK_SEP = 13,
	/* menus */
	ITEM_H = 24, SEP_H = 11, MENU_PAD = 5, MENU_SIDE = 22, MENU_MIN = 190, MENU_MAX = 460,
	MAXITEM = 48, MAXLEVEL = 3, MAXTITLE = 16,
	PICK_MENU = 1001, /* as a menu's title: a list of a status item, hung at its place */
};

/* Nerd Font code points, the same ones the yambar configuration used. */
#define I_VOLA "" /* the Vola menu: no character, moon() draws it, MOON pixels wide */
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

static struct {
	char font[64], icons[64], wifi[32], battery[32], launcher[160];
	char font_size[8], date[32], time[32], dock_size[8], dock_hide[8], battery_percent[8];
	char wallpaper[512]; /* a picture's path, from the file "wallpaper" beside bar.conf; or empty */
	char dir[512]; /* where bar.conf is: the dock's list is beside it */
	pixman_color_t bg, surface, border, text, muted, accent, warn, critical;
	/* made from the above: see-through panels (premultiplied) and the text on the accent */
	pixman_color_t bar_bg, dock_bg, dock_edge, menu_bg, white;
	pixman_color_t on_accent; /* text on the accent colour: a chosen line */
	int dock_icon;
	int hide; /* 1: the dock stays out of sight until the pointer is at the bottom edge; 2: only while a window is maximized */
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
	int w, h; /* logical; 0 until the background is configured */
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
	int font; /* 0 text, 1 icons, 2 bold text */
	const pixman_color_t *colour;
	int gap;
	int group;
	const char *cmd;
	bool volume, clock;
	int title; /* the menu this opens: 0 Vola, 1 the application, 2 and up its menus; -1 none */
	int x0, x1;
};

/* What a menu line does. ACT_DBUS: the application's own item, by its number. */
enum act {
	ACT_NONE, ACT_SHOW, ACT_NEW, ACT_MINIMIZE, ACT_MAXIMIZE, ACT_CLOSE, ACT_CLOSE_ALL,
	ACT_HIDE, ACT_RUN, ACT_PIN, ACT_UNPIN, ACT_DBUS, ACT_DESK, ACT_PICK,
};

struct item {
	char label[96], shortcut[24];
	enum act act;
	int id; /* ACT_DBUS: the item's number in the application's menu; ACT_DESK: what to do, see desk_act() */
	struct toplevel *win;
	char arg[160]; /* ACT_RUN: a shell command; ACT_NEW, ACT_PIN, ACT_UNPIN: an application id; ACT_PICK: the word for the script */
	bool enabled, checked, separator, submenu;
};

/* One open menu: the first is the menu itself, the next ones are submenus. */
struct level {
	struct item items[MAXITEM];
	int n;
	int x, y, w, h; /* on the screen */
	int hover; /* the line under the pointer, -1 for none */
	int from; /* the line of the level before that opened this one */
	struct wl_surface *surface;
	struct wl_subsurface *sub;
	struct buffer buffers[2];
	bool dirty;
};

/* An application the dock knows: what vola-apps found in its .desktop file. */
struct app {
	char id[64], name[64], exec[160];
	pixman_image_t *icon; /* NULL: a letter is drawn */
	uint32_t *pixels;
	bool pinned;
	int x; /* left edge of its icon in the dock, logical */
	int64_t started; /* when a click started it, in milliseconds; 0 once its window is there */
};

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct zwlr_layer_shell_v1 *shell;
static struct zwlr_foreign_toplevel_manager_v1 *toplevel_manager;
static struct wp_single_pixel_buffer_manager_v1 *pixel_manager;
static struct wp_viewporter *viewporter;
static struct wp_cursor_shape_manager_v1 *cursor_manager;
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;

static struct output *outputs;
static struct toplevel *toplevels;

static struct {
	struct output *out;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	int width; /* logical; 0 until the compositor has configured the surface */
	int hover; /* group under the pointer when last drawn, -1 for none */
	int scroll; /* wheel travel not yet turned into a volume step */
} bar;

static struct {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer;
	struct buffer buffers[2];
	int width, asked; /* logical: what the compositor gave, what was asked for */
	int hover; /* index into shown[], -1 for none */
	bool dirty;
	bool up; /* a hiding dock: shown now */
	int press; /* index into shown[] of the icon the left button is held on, -1 for none */
	int press_x; /* where the button went down */
	bool dragged; /* the held icon was moved: letting go is no click */
	int slide; /* how far below its place it is drawn, logical: 0 in sight, dock_h() out of sight */
	int64_t slid; /* when slide last moved, in milliseconds */
	struct wl_surface *edge; /* a hiding dock: an unseen strip along the screen's bottom edge that calls it up */
	struct zwlr_layer_surface_v1 *edge_layer;
	struct wp_viewport *edge_viewport;
	struct wl_buffer *edge_buffer;
	int trash; /* index into apps[] of the Trash, the last icon; its full twin follows it. -1: none */
	bool full; /* the Trash holds something */
	int sep_x; /* the line before the Trash, logical */
	struct app apps[MAXDOCK];
	int napps;
	int shown[MAXDOCK], nshown; /* indices into apps[], in the dock's order */
} dock = {.hover = -1, .trash = -1, .press = -1};

static struct {
	bool open;
	struct wl_surface *surface; /* the whole screen, see-through: it takes every click */
	struct zwlr_layer_surface_v1 *layer;
	struct wp_viewport *viewport;
	struct wl_buffer *clear;
	int w, h; /* the screen; 0 until configured */
	struct level level[MAXLEVEL];
	int depth; /* open levels */
	int title; /* the bar title this menu hangs from, -1 for a dock menu */
	int ax, ay; /* where it hangs: its left top corner, or for a dock menu its bottom centre */
	bool dbus; /* the lines are the application's own */
} menu = {.title = -1};

/* The menus beside the application's name: its own, read over D-Bus, or ours. */
static struct { char label[48]; int id; } titles[MAXTITLE];
static int ntitles;
static bool titles_dbus;
static DBusConnection *bus;
static char menu_service[96], menu_path[160]; /* the focused window's menu, from vola-wm */
static int menu_watch = -1; /* inotify on the file vola-wm writes them to */
static char menu_file[300];

static struct wl_surface *pointer_surface; /* the one of ours the pointer is on, or NULL */
static int pointer_x, pointer_y;

static struct fcft_font *font_ui, *font_icons, *font_bold;
static int font_scale;

static struct seg segs[MAXSEG];
static int nseg, group;
static bool dirty = true;

static char ssid[64];
static bool wifi_present, wired, bt_connected;
static int wifi_level; /* 0 to 3 */
static int volume = -1, volume_tries; /* -1: not known, nothing shown */
static bool vol_dirty; /* the volume was read again: the volume panel is drawn again */
static bool muted;
static int battery = -1;
static bool charging;
static int timer_fd = -1;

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

/* Draw the string in a row that starts at top and is height high, or only measure it
 * when dst is NULL. Returns the x after it. */
static int draw_text(pixman_image_t *dst, struct fcft_font *font, int x, int top, int height,
		const char *s, const pixman_color_t *colour)
{
	pixman_image_t *fill = dst ? pixman_image_create_solid_fill(colour) : NULL;
	int baseline = top + (height + font->ascent - font->descent) / 2;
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

static int text_width(struct fcft_font *font, const char *s)
{
	return draw_text(NULL, font, 0, 0, 0, s, NULL);
}

static bool load_fonts(int scale)
{
	if (scale == font_scale)
		return font_ui && font_icons && font_bold;
	if (font_ui)
		fcft_destroy(font_ui);
	if (font_icons)
		fcft_destroy(font_icons);
	if (font_bold)
		fcft_destroy(font_bold);
	char name[96], attrs[32];
	snprintf(name, sizeof name, "%s:size=%s", cfg.font, cfg.font_size);
	snprintf(attrs, sizeof attrs, "dpi=%d", 96 * scale); /* as the title bars of vola-wm */
	font_ui = fcft_from_name(1, (const char *[]){name}, attrs);
	snprintf(name, sizeof name, "%s:size=%s:weight=bold", cfg.font, cfg.font_size);
	font_bold = fcft_from_name(1, (const char *[]){name}, attrs);
	snprintf(name, sizeof name, "%s:pixelsize=%d", cfg.icons, ICON_PX * scale);
	font_icons = fcft_from_name(1, (const char *[]){name}, NULL);
	font_scale = scale;
	return font_ui && font_icons && font_bold;
}

static int scale(void)
{
	return bar.out ? bar.out->scale : 1;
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
	dirty = vol_dirty = true;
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

/* --- buffers and shapes ---------------------------------------------------- */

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

/* One of a surface's two buffers that the compositor is not reading, of the wanted size;
 * NULL if both are in use. Pixels have an opacity: the panels are see-through. */
static struct buffer *buffer_get(struct buffer pair[2], int w, int h)
{
	struct buffer *b = !pair[0].busy ? &pair[0] : !pair[1].busy ? &pair[1] : NULL;
	if (!b || (b->wl && b->w == w && b->h == h))
		return b;
	buffer_free(b);
	size_t size = (size_t)w * h * 4;
	int fd = memfd_create("vola-bar", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, (off_t)size) < 0)
		die("cannot allocate a picture");
	b->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (b->data == MAP_FAILED)
		die("cannot map a picture");
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	b->wl = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(b->wl, &buffer_listener, b);
	b->pix = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, w, h, b->data, w * 4);
	b->size = size;
	b->w = w;
	b->h = h;
	return b;
}

/* A colour at an opacity in percent, premultiplied as pixman and Wayland want it. */
static pixman_color_t alpha(pixman_color_t c, int percent)
{
	return (pixman_color_t){(uint16_t)(c.red * percent / 100), (uint16_t)(c.green * percent / 100),
		(uint16_t)(c.blue * percent / 100), (uint16_t)(0xffff * percent / 100)};
}

static void fill(struct buffer *b, pixman_op_t op, int x, int y, int w, int h, const pixman_color_t *c)
{
	if (w > 0 && h > 0)
		pixman_image_fill_rectangles(op, b->pix, c, 1,
			&(pixman_rectangle16_t){(int16_t)x, (int16_t)y, (uint16_t)w, (uint16_t)h});
}

/* Put the colour over one pixel that it covers by cover sixteenths. */
static void blend(uint32_t *p, const pixman_color_t *c, int cover)
{
	const uint32_t src[4] = {c->blue >> 8, c->green >> 8, c->red >> 8, c->alpha >> 8};
	uint32_t keep = 255 - src[3] * cover / 16, out = 0;
	for (int i = 0; i < 4; i++) {
		uint32_t v = src[i] * cover / 16 + (*p >> (8 * i) & 255) * keep / 255;
		out |= (v > 255 ? 255 : v) << (8 * i);
	}
	*p = out;
}

/* Is the point inside the moon? A disc with a round bite out of its upper right; the moon
 * fills the square from -1 to 1. */
static bool moon_in(double x, double y)
{
	return (x + 0.05) * (x + 0.05) + y * y <= 0.95 * 0.95
		&& (x - 1.0) * (x - 1.0) + (y + 0.25) * (y + 0.25) > 0.8 * 0.8;
}

/* The moon, size pixels wide and high, with its corner at x, y (4 x 4 samples). */
static void moon(struct buffer *b, int x, int y, int size, const pixman_color_t *c)
{
	if (x < 0 || y < 0 || x + size > b->w || y + size > b->h)
		return;
	uint32_t *pixels = b->data;
	for (int py = 0; py < size; py++) {
		for (int px = 0; px < size; px++) {
			int inside = 0;
			for (int k = 0; k < 16; k++)
				inside += moon_in((8 * px + 2 * (k & 3) + 1) / (4.0 * size) - 1,
					(8 * py + 2 * (k >> 2) + 1) / (4.0 * size) - 1);
			if (inside)
				blend(&pixels[(y + py) * b->w + x + px], c, inside);
		}
	}
}

/* A filled rectangle with round corners, over what is there. The corner pixels are
 * weighted by how much of each lies inside the circle (4 x 4 samples). */
static void rounded(struct buffer *b, int x, int y, int w, int h, int r, const pixman_color_t *c)
{
	if (x < 0 || y < 0 || x + w > b->w || y + h > b->h || w < 1 || h < 1)
		return;
	r = r > w / 2 ? w / 2 : r;
	r = r > h / 2 ? h / 2 : r;
	fill(b, PIXMAN_OP_OVER, x + r, y, w - 2 * r, h, c);
	fill(b, PIXMAN_OP_OVER, x, y + r, r, h - 2 * r, c);
	fill(b, PIXMAN_OP_OVER, x + w - r, y + r, r, h - 2 * r, c);
	uint32_t *pixels = b->data;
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
			if (!inside)
				continue;
			blend(&pixels[(y + cy) * b->w + x + cx], c, inside);
			blend(&pixels[(y + cy) * b->w + x + w - 1 - cx], c, inside);
			blend(&pixels[(y + h - 1 - cy) * b->w + x + cx], c, inside);
			blend(&pixels[(y + h - 1 - cy) * b->w + x + w - 1 - cx], c, inside);
		}
	}
}

static void show_buffer(struct wl_surface *surface, struct buffer *b, int s)
{
	wl_surface_set_buffer_scale(surface, s);
	wl_surface_attach(surface, b->wl, 0, 0);
	wl_surface_damage_buffer(surface, 0, 0, b->w, b->h);
	wl_surface_commit(surface);
	b->busy = true;
}

/* --- windows and applications ---------------------------------------------- */

/* Windows of one application are one item in the dock. */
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
/* The window an application stands for: the focused one, else the first that is not minimized. */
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
static struct toplevel *active_window(void)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (u->active)
			return u;
	return NULL;
}
/* The first window of the application with this id, or NULL: it is not running. */
static struct toplevel *window_of(const char *id)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (!strcmp(u->app, id))
			return u;
	return NULL;
}

/* An application id that is safe inside a shell command, and so can be looked up and started. */
static bool plain_name(const char *s)
{
	if (!*s || *s == '-')
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr("._-", *s))
			return false;
	return true;
}

/* Start a command that outlives us and leaves no zombie: fork twice. */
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
	return s->cmd || s->volume || s->clock || s->title >= 0;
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

/* --- an application's own menu, over D-Bus ---------------------------------- */

/* A label as the dbusmenu interface gives it: "_" marks the key letter, "__" is one "_". */
static void plain_label(char *out, size_t size, const char *in)
{
	size_t n = 0;
	for (; *in && n < size - 1; in++) {
		if (*in == '_' && in[1] != '_')
			continue;
		if (*in == '_')
			in++;
		out[n++] = *in;
	}
	out[n] = 0;
}

/* One part of a shortcut added to the text: "Control" + "t" gives "Ctrl+T". */
static void shortcut_add(char *out, size_t size, const char *key)
{
	size_t n = strlen(out);
	if (!strcmp(key, "Control"))
		key = "Ctrl";
	snprintf(out + n, size - n, "%s%s", n ? "+" : "", key);
	if (!key[1] && out[0])
		out[strlen(out) - 1] = (char)toupper((unsigned char)key[0]);
}

/* One line from a GetLayout answer: (id, properties, children). False for a hidden one. */
static bool item_parse(DBusMessageIter *line, struct item *it)
{
	memset(it, 0, sizeof *it);
	it->act = ACT_DBUS;
	it->enabled = true;
	bool visible = true;
	if (dbus_message_iter_get_arg_type(line) != DBUS_TYPE_INT32)
		return false;
	dbus_message_iter_get_basic(line, &it->id);
	if (!dbus_message_iter_next(line) || dbus_message_iter_get_arg_type(line) != DBUS_TYPE_ARRAY)
		return false;
	DBusMessageIter props;
	for (dbus_message_iter_recurse(line, &props); dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY;
			dbus_message_iter_next(&props)) {
		DBusMessageIter entry, value;
		const char *key = "", *text = "";
		dbus_message_iter_recurse(&props, &entry);
		if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
			continue;
		dbus_message_iter_get_basic(&entry, &key);
		if (!dbus_message_iter_next(&entry) || dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
			continue;
		dbus_message_iter_recurse(&entry, &value);
		int type = dbus_message_iter_get_arg_type(&value);
		dbus_bool_t flag = TRUE;
		dbus_int32_t number = 0;
		if (type == DBUS_TYPE_STRING)
			dbus_message_iter_get_basic(&value, &text);
		else if (type == DBUS_TYPE_BOOLEAN)
			dbus_message_iter_get_basic(&value, &flag);
		else if (type == DBUS_TYPE_INT32)
			dbus_message_iter_get_basic(&value, &number);
		if (!strcmp(key, "label")) {
			plain_label(it->label, sizeof it->label, text);
		} else if (!strcmp(key, "enabled")) {
			it->enabled = flag;
		} else if (!strcmp(key, "visible")) {
			visible = flag;
		} else if (!strcmp(key, "type")) {
			it->separator = !strcmp(text, "separator");
		} else if (!strcmp(key, "toggle-state")) {
			it->checked = number == 1;
		} else if (!strcmp(key, "children-display")) {
			it->submenu = !strcmp(text, "submenu");
		} else if (!strcmp(key, "shortcut") && type == DBUS_TYPE_ARRAY) { /* the first of them: an array of strings */
			DBusMessageIter combos, keys;
			dbus_message_iter_recurse(&value, &combos);
			if (dbus_message_iter_get_arg_type(&combos) == DBUS_TYPE_ARRAY)
				for (dbus_message_iter_recurse(&combos, &keys); dbus_message_iter_get_arg_type(&keys) == DBUS_TYPE_STRING;
						dbus_message_iter_next(&keys)) {
					dbus_message_iter_get_basic(&keys, &text);
					shortcut_add(it->shortcut, sizeof it->shortcut, text);
				}
		}
	}
	return visible;
}

/* The lines under one item of the focused window's menu (0 is its root), without their
 * own children. Returns how many there are. The application has 400 ms to answer.
 * shortcut: the call blocks; the bar stands still that long if the application hangs. */
static int layout_fetch(int parent, struct item *out)
{
	if (!bus || !menu_service[0])
		return 0;
	DBusMessage *m = dbus_message_new_method_call(menu_service, menu_path, "com.canonical.dbusmenu", "GetLayout");
	if (!m)
		return 0;
	DBusMessageIter args, none;
	dbus_int32_t id = parent, depth = 1;
	dbus_message_iter_init_append(m, &args);
	dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &id);
	dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &depth);
	dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "s", &none);
	dbus_message_iter_close_container(&args, &none);
	DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, m, 400, NULL);
	dbus_message_unref(m);
	if (!r)
		return 0;
	int n = 0;
	DBusMessageIter top, root, kids;
	if (dbus_message_iter_init(r, &top) && dbus_message_iter_next(&top) &&
			dbus_message_iter_get_arg_type(&top) == DBUS_TYPE_STRUCT) {
		dbus_message_iter_recurse(&top, &root);
		if (dbus_message_iter_next(&root) && dbus_message_iter_next(&root) &&
				dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_ARRAY)
			for (dbus_message_iter_recurse(&root, &kids);
					dbus_message_iter_get_arg_type(&kids) == DBUS_TYPE_VARIANT && n < MAXITEM;
					dbus_message_iter_next(&kids)) {
				DBusMessageIter variant, line;
				dbus_message_iter_recurse(&kids, &variant);
				if (dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_STRUCT)
					continue;
				dbus_message_iter_recurse(&variant, &line);
				/* Hidden lines leave separators at the top or side by side: those go too. */
				if (item_parse(&line, &out[n]) && !(out[n].separator && (!n || out[n - 1].separator)))
					n++;
			}
	}
	if (n && out[n - 1].separator)
		n--;
	dbus_message_unref(r);
	return n;
}

/* Tell the application that a menu is about to open (it may fill it only then), or that
 * a line was chosen. */
static void menu_tell(int item, bool chosen)
{
	if (!bus || !menu_service[0])
		return;
	DBusMessage *m = dbus_message_new_method_call(menu_service, menu_path, "com.canonical.dbusmenu",
		chosen ? "Event" : "AboutToShow");
	if (!m)
		return;
	dbus_int32_t id = item, zero = 0;
	dbus_uint32_t now = (dbus_uint32_t)time(NULL);
	const char *what = "clicked";
	DBusMessageIter args, data;
	dbus_message_iter_init_append(m, &args);
	dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &id);
	if (chosen) {
		dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &what);
		dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT, "i", &data);
		dbus_message_iter_append_basic(&data, DBUS_TYPE_INT32, &zero);
		dbus_message_iter_close_container(&args, &data);
		dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &now);
		dbus_message_set_no_reply(m, TRUE);
		dbus_connection_send(bus, m, NULL);
		dbus_connection_flush(bus);
	} else {
		DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, m, 400, NULL);
		if (r)
			dbus_message_unref(r);
	}
	dbus_message_unref(m);
}

/* The titles beside the application's name: its own menus if it publishes them, else
 * File and Window. The desktop has none: its menu is under its name. */
static void titles_update(void)
{
	static struct item got[MAXITEM];
	ntitles = 0;
	int n = layout_fetch(0, got);
	for (int i = 0; i < n && ntitles < MAXTITLE; i++) {
		if (got[i].separator || !got[i].label[0])
			continue;
		snprintf(titles[ntitles].label, sizeof titles[ntitles].label, "%s", got[i].label);
		titles[ntitles++].id = got[i].id;
	}
	titles_dbus = ntitles > 0;
	if (!titles_dbus && active_window()) {
		strcpy(titles[ntitles++].label, "File");
		strcpy(titles[ntitles++].label, "Window");
	}
	dirty = true;
}

/* vola-wm keeps the focused window's menu address in a file: "service path", or an empty line. */
static void menu_address(void)
{
	char line[300] = "";
	menu_service[0] = menu_path[0] = 0;
	read_line(menu_file, line, sizeof line);
	char *path = strchr(line, ' ');
	if (path) {
		*path++ = 0;
		if (dbus_validate_bus_name(line, NULL) && dbus_validate_path(path, NULL) &&
				strlen(line) < sizeof menu_service && strlen(path) < sizeof menu_path) {
			strcpy(menu_service, line);
			strcpy(menu_path, path);
		}
	}
	titles_update();
}

/* The session bus. Firefox publishes its menu only while somebody owns the name of the
 * menu registrar, so the bar takes it; windows are not registered there on Wayland (the
 * compositor is told instead), so a call to it gets an empty answer. */
static int bus_open(void)
{
	int fd = -1;
	bus = dbus_bus_get_private(DBUS_BUS_SESSION, NULL);
	if (!bus)
		return -1;
	dbus_connection_set_exit_on_disconnect(bus, FALSE);
	dbus_bus_request_name(bus, "com.canonical.AppMenu.Registrar", DBUS_NAME_FLAG_DO_NOT_QUEUE, NULL);
	dbus_bus_add_match(bus, "type='signal',interface='com.canonical.dbusmenu',member='LayoutUpdated'", NULL);
	dbus_connection_flush(bus);
	if (!dbus_connection_get_unix_fd(bus, &fd))
		return -1;
	return fd;
}

/* What came in on the bus. Returns false when the bus is gone. */
static bool bus_read(void)
{
	dbus_connection_read_write(bus, 0);
	bool changed = false;
	for (DBusMessage *m; (m = dbus_connection_pop_message(bus)); dbus_message_unref(m)) {
		const char *sender = dbus_message_get_sender(m), *path = dbus_message_get_path(m);
		if (dbus_message_is_signal(m, "com.canonical.dbusmenu", "LayoutUpdated")) {
			/* shortcut: compared with the unique name the application gave (Firefox does). One
			 * that gives a well-known name gets its titles read only when it takes the focus. */
			changed |= sender && path && !strcmp(sender, menu_service) && !strcmp(path, menu_path);
		} else if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_METHOD_CALL && !dbus_message_get_no_reply(m)) {
			bool ours = dbus_message_has_interface(m, "com.canonical.AppMenu.Registrar") &&
				(dbus_message_has_member(m, "RegisterWindow") || dbus_message_has_member(m, "UnregisterWindow"));
			DBusMessage *r = ours ? dbus_message_new_method_return(m) :
				dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_METHOD, "vola-bar has no such method");
			if (r) {
				dbus_connection_send(bus, r, NULL);
				dbus_message_unref(r);
			}
		}
	}
	if (changed && !menu.open)
		titles_update();
	if (dbus_connection_get_is_connected(bus))
		return true;
	dbus_connection_close(bus);
	dbus_connection_unref(bus);
	bus = NULL;
	return false;
}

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
/* Show it for so many milliseconds more, under the bar's volume icon. */
static void vol_show(int ms)
{
	if (volume < 0 || !bar.out || !bar.width)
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

/* --- the desktop ------------------------------------------------------------
 * The files of ~/Desktop, as icons on the first screen's background. This process only
 * shows them and says what was done to them: vola-files draws their pictures and does
 * every piece of work on the files (open, rename, trash, take a drop), each in a short
 * run of its own, so no code here can delete or overwrite a file.
 *
 * A click chooses a file, with Shift or Control one more; a drag over the empty desktop
 * pulls a frame open that chooses what it touches. The chosen files can be dragged to
 * another place of the desktop, which is kept (the file "desktop" beside bar.conf), into
 * a folder, onto the Trash, or to another program. While the desktop was the last thing
 * clicked it has the keyboard: Enter opens, Space looks, F2 renames, Delete moves to the
 * Trash, Control+C, X and V copy, cut and paste, Control+A chooses all, Escape none.
 *
 * Each icon is a small surface on the background; its picture is sent once and let go
 * here, so the icons cost this process no memory but their names. A file's name can hold
 * any byte: it never goes through a shell (run()), and what another program drops is
 * taken apart strictly (uri_paths()). */

enum {
	DESK_ICON = 48, DESK_W = 96, DESK_H = 94, DESK_EDGE = 10, DESK_LINE = 16, MAXDESK = 128,
	DESK_TEXT = 64 * 1024, /* the most that is read of a list of files or of a drop */
	DESK_MENU = 1000, /* menu.title of a file's menu: no title of the bar */
	DESK_CELLS = 4096, /* the most places a screen has */
};

struct file {
	char name[256]; /* in ~/Desktop */
	char picture[200]; /* a PNG file of vola-files; empty: none */
	bool folder, chosen, dirty;
	bool kept; /* chosen before the frame was pulled open */
	int col, row; /* its cell: columns from the right edge, rows from the top */
	int x, y; /* its cell's left top corner on the screen, logical */
	struct wl_surface *surface;
	struct wl_subsurface *sub;
};

static struct {
	char dir[400]; /* ~/Desktop */
	int wd; /* its inotify watch; -1: there is no such folder, and no desktop */
	struct output *out; /* the screen whose background has the icons */
	int w, h; /* that screen, logical */
	struct file files[MAXDESK];
	int n;
	int list_fd; /* the answer of "vola-files --desktop icons" that is being read; -1: none */
	bool again; /* the folder changed while that ran */
	char text[DESK_TEXT];
	size_t len;
	int press; /* the file the left button is held on, -1 for none */
	int press_x, press_y;
	uint32_t press_serial;
	int last; /* the file of the last click, for the second one that opens it */
	uint32_t last_time;
	int held; /* the file a drag of ours began on, -1 for none */
	int held_x, held_y; /* from the pointer to the middle of that file's cell */
	bool band; /* the left button is held on the empty desktop: a move pulls the frame open */
	int band_x, band_y; /* where it went down */
	struct wl_surface *band_surface; /* the frame: one see-through pixel, stretched */
	struct wl_subsurface *band_sub;
	struct wp_viewport *band_view;
	struct wl_buffer *band_buffer;
} desk = {.wd = -1, .list_fd = -1, .press = -1, .last = -1, .held = -1};
static uint32_t mods; /* the modifier keys held while the desktop has the keyboard: 1 Shift, 4 Control */

/* A drag over one of our surfaces, a drag of our own, and a drop that is being read. */
static struct {
	struct wl_data_offer *offer; /* the latest one announced */
	bool files; /* it has text/uri-list */
	struct wl_surface *surface; /* ours under the drag, or NULL */
	int x, y;
	uint32_t serial;
	struct wl_data_source *source; /* our own drag, while it lasts */
	struct wl_surface *icon;
	struct wl_data_offer *reading;
	int fd; /* the dropped list comes from here; -1: no drop is being read */
	int64_t until; /* a program that never sends it is not waited for after this */
	int drop_x, drop_y; /* where it was let go */
	char to[660]; /* the folder the drop goes to; empty: the Trash */
	char text[DESK_TEXT];
	size_t len;
} dnd = {.fd = -1};

/* Start a program with these words, apart from this process. No shell reads them.
 * answer: what it prints can be read from the returned descriptor (-1: not started). */
static int run(char *const argv[], bool answer)
{
	int fd[2] = {-1, -1};
	if (answer && pipe2(fd, O_CLOEXEC) < 0)
		return -1;
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			setsid();
			if (answer)
				dup2(fd[1], 1);
			execvp(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
	if (answer) {
		close(fd[1]);
		fcntl(fd[0], F_SETFL, O_NONBLOCK);
	}
	if (pid < 0 && answer) {
		close(fd[0]);
		return -1;
	}
	return fd[0];
}

/* The places for files on a w x h screen: columns counted from the right edge, rows from
 * the top, between the bar and bottom pixels kept free for the dock. A cell's number is
 * col * rows + row, so the numbers run down the first column, then down the next. */
static void desk_grid(int w, int h, int bottom, int *cols, int *rows)
{
	*rows = (h - HEIGHT - bottom - 2 * DESK_EDGE) / DESK_H;
	*cols = (w - 2 * DESK_EDGE) / DESK_W;
	if (*rows < 1 || *cols < 1)
		*rows = *cols = 0;
	while (*cols * *rows > DESK_CELLS)
		--*cols;
}
static void desk_cell(int col, int row, int w, int *x, int *y)
{
	*x = w - DESK_EDGE - (col + 1) * DESK_W;
	*y = HEIGHT + DESK_EDGE + row * DESK_H;
}
/* The cell at a place of the screen; beside the grid, the nearest one. */
static int desk_cell_at(int x, int y, int w, int cols, int rows)
{
	int col = (w - DESK_EDGE - x) / DESK_W, row = (y - HEIGHT - DESK_EDGE) / DESK_H;
	col = col < 0 ? 0 : col >= cols ? cols - 1 : col;
	row = row < 0 ? 0 : row >= rows ? rows - 1 : row;
	return col * rows + row;
}
/* The cell a file gets: the wanted one if it is free, else the first free one; -1 when
 * all are taken. The cell is marked as taken. */
static int cell_take(unsigned char *taken, int cells, int want)
{
	if (want < 0 || want >= cells || taken[want])
		for (want = 0; want < cells && taken[want];)
			want++;
	if (want >= cells)
		return -1;
	taken[want] = 1;
	return want;
}

/* The file at this place of the screen, -1 for none. The cell's side margins are not it. */
static int desk_at(int x, int y)
{
	for (int i = 0; i < desk.n; i++) {
		const struct file *f = &desk.files[i];
		if (x >= f->x + 8 && x < f->x + DESK_W - 8 && y >= f->y && y < f->y + DESK_H)
			return i;
	}
	return -1;
}

/* A file's address as a drag carries it: "file://" and the path, every byte that is not
 * plainly safe as %XX, and the end of a line. Returns its length, 0 if it does not fit. */
static size_t uri_of(char *out, size_t size, const char *dir, const char *name)
{
	size_t n = 0;
	if (size < 16)
		return 0;
	n = (size_t)sprintf(out, "file://");
	for (int part = 0; part < 2; part++) {
		if (part)
			out[n++] = '/';
		for (const unsigned char *p = (const unsigned char *)(part ? name : dir); *p; p++) {
			if (n + 6 > size)
				return 0;
			if (isalnum(*p) || strchr("-._~/", *p))
				out[n++] = (char)*p;
			else
				n += (size_t)sprintf(out + n, "%%%02X", *p);
		}
	}
	strcpy(out + n, "\r\n");
	return n + 2;
}

/* The files of a dropped text/uri-list, as paths. Only a file of this computer counts:
 * "file://", no host or "localhost", a path from the root; anything else is left out.
 * The text is changed: the paths are in it. Returns how many. */
static int uri_paths(char *text, char *paths[], int max)
{
	int n = 0;
	for (char *line = strtok(text, "\r\n"); line && n < max; line = strtok(NULL, "\r\n")) {
		if (strncmp(line, "file://", 7))
			continue;
		char *p = line + 7;
		if (!strncmp(p, "localhost/", 10))
			p += 9;
		if (*p != '/')
			continue;
		char *start = p, *out = p;
		bool good = true;
		for (; *p; p++) {
			if (*p != '%') {
				*out++ = *p;
				continue;
			}
			char hex[3] = {p[1], p[1] ? p[2] : 0, 0};
			int byte = isxdigit((unsigned char)hex[0]) && isxdigit((unsigned char)hex[1]) ? (int)strtol(hex, NULL, 16) : 0;
			if (!byte) { /* a broken code, or the end of all text inside a name */
				good = false;
				break;
			}
			*out++ = (char)byte;
			p += 2;
		}
		*out = 0;
		if (good)
			paths[n++] = start;
	}
	return n;
}

/* The longest start of s that is no wider than max pixels. */
static const char *fits(struct fcft_font *font, const char *s, int max)
{
	int x = 0;
	while (*s) {
		const char *next = s;
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, utf8_next(&next), FCFT_SUBPIXEL_NONE);
		x += g ? g->advance.x : 0;
		if (x > max)
			break;
		s = next;
	}
	return s;
}

/* One line of a file's name, in the middle: white with a shade, so that it reads on any
 * picture; on the accent colour when the file is chosen. */
static void desk_label(struct buffer *b, const char *text, int top, int s, bool chosen)
{
	static const int shade_at[][3] = {{0, 1, 42}, {1, 0, 14}, {-1, 0, 14}, {0, -1, 14}, {0, 2, 14}}; /* x, y, how dark in percent */
	int w = text_width(font_ui, text), x = (b->w - w) / 2;
	if (!text[0])
		return;
	if (chosen) {
		rounded(b, x - 4 * s, top, w + 8 * s, DESK_LINE * s, 4 * s, &cfg.accent);
	} else {
		for (size_t i = 0; i < sizeof shade_at / sizeof shade_at[0]; i++) {
			pixman_color_t shade = alpha((pixman_color_t){0, 0, 0, 0xffff}, shade_at[i][2]);
			draw_text(b->pix, font_ui, x + shade_at[i][0] * s, top + shade_at[i][1] * s, DESK_LINE * s, text, &shade);
		}
	}
	draw_text(b->pix, font_ui, x, top, DESK_LINE * s, text, &cfg.white);
}

/* A file's picture and its name on up to two lines, sent to a surface: one of the
 * background's, or the one that follows the pointer in a drag (dx, dy: where its corner
 * is from the pointer). The picture's memory is let go here once it is sent. */
static void draw_file(const struct file *f, struct wl_surface *surface, int s, bool chosen, int dx, int dy)
{
	struct buffer pair[2] = {0}, *b = buffer_get(pair, DESK_W * s, DESK_H * s);
	int k = DESK_ICON * s, ix = (b->w - k) / 2, iy = 6 * s, size = 0, max = (DESK_W - 8) * s;
	fill(b, PIXMAN_OP_SRC, 0, 0, b->w, b->h, &(pixman_color_t){0});
	if (chosen) {
		pixman_color_t plate = alpha((pixman_color_t){0x8000, 0x8000, 0x8000, 0xffff}, 40);
		rounded(b, ix - 5 * s, iy - 4 * s, k + 10 * s, k + 8 * s, 8 * s, &plate);
	}
	uint32_t *pixels = f->picture[0] ? png_square(f->picture, &size) : NULL;
	if (pixels) {
		pixman_image_t *picture = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, size, size, pixels, size * 4);
		pixman_image_composite32(PIXMAN_OP_OVER, picture, NULL, b->pix, 0, 0, 0, 0, ix + (k - size) / 2, iy + (k - size) / 2, size, size);
		pixman_image_unref(picture);
		free(pixels);
	} else {
		rounded(b, ix + 4 * s, iy, k - 8 * s, k, 6 * s, &cfg.white); /* a sheet of paper */
	}
	/* the name: cut at a blank if the first line has one, and with an ellipsis if it goes on */
	char line[2][sizeof f->name + 4];
	const char *name = f->name, *end = fits(font_ui, name, max);
	if (*end) {
		const char *blank = end;
		while (blank > name && *blank != ' ')
			blank--;
		if (blank > name)
			end = blank;
	}
	snprintf(line[0], sizeof line[0], "%.*s", (int)(end - name), name);
	name = end + (*end == ' ');
	end = fits(font_ui, name, max);
	if (*end)
		end = fits(font_ui, name, max - text_width(font_ui, "…"));
	snprintf(line[1], sizeof line[1], "%.*s%s", (int)(end - name), name, *end ? "…" : "");
	desk_label(b, line[0], iy + k + 6 * s, s, chosen);
	desk_label(b, line[1], iy + k + 6 * s + DESK_LINE * s, s, chosen);
	wl_surface_set_buffer_scale(surface, s);
	wl_surface_attach(surface, b->wl, dx, dy);
	wl_surface_damage_buffer(surface, 0, 0, b->w, b->h);
	wl_surface_commit(surface);
	buffer_free(b); /* the compositor has its copy by now, as with the background's picture */
}

static void draw_desk(void)
{
	if (!desk.out || !load_fonts(desk.out->scale))
		return;
	for (int i = 0; i < desk.n; i++) {
		struct file *f = &desk.files[i];
		if (f->dirty)
			draw_file(f, f->surface, desk.out->scale, f->chosen, 0, 0);
		f->dirty = false;
	}
}

static void band_end(void)
{
	desk.band = false;
	if (!desk.band_surface)
		return;
	wp_viewport_destroy(desk.band_view);
	wl_subsurface_destroy(desk.band_sub);
	wl_surface_destroy(desk.band_surface);
	wl_buffer_destroy(desk.band_buffer);
	desk.band_surface = NULL;
	if (desk.out && desk.out->bg)
		wl_surface_commit(desk.out->bg);
}

/* The grid of the screen with the files. */
static void desk_now(int *cols, int *rows)
{
	desk_grid(desk.w, desk.h, cfg.hide ? 0 : dock_panel_h() + DOCK_EDGE + 4, cols, rows);
}

/* Keep where the files are: a line "column row name" for each. more: files that are about
 * to arrive (paths), which get the cell at and the ones after it if those are free. */
static void desk_save(char *more[], int nmore, int at)
{
	char path[600];
	unsigned char taken[DESK_CELLS] = {0};
	int cols, rows;
	desk_now(&cols, &rows);
	snprintf(path, sizeof path, "%sdesktop", cfg.dir);
	FILE *f = rows ? fopen(path, "w") : NULL;
	if (!f)
		return;
	for (int i = 0; i < desk.n; i++) {
		fprintf(f, "%d %d %s\n", desk.files[i].col, desk.files[i].row, desk.files[i].name);
		taken[desk.files[i].col * rows + desk.files[i].row] = 1;
	}
	for (int i = 0; i < nmore; i++) {
		const char *name = strrchr(more[i], '/');
		int cell = name && name[1] && !strchr(name, '\n') ? cell_take(taken, cols * rows, at + i) : -1;
		if (cell >= 0)
			fprintf(f, "%d %d %s\n", cell / rows, cell % rows, name + 1);
	}
	fclose(f);
}

static void desk_clear(void)
{
	for (int i = 0; i < desk.n; i++) {
		wl_subsurface_destroy(desk.files[i].sub);
		wl_surface_destroy(desk.files[i].surface);
	}
	desk.n = 0;
	desk.press = desk.last = desk.held = -1;
	band_end();
}

/* Ask vola-files for the folder's files and their pictures. It is not waited for: the
 * answer is read as it comes (desk_read()), and the bar goes on meanwhile. */
static void desk_list(void)
{
	if (desk.list_fd >= 0) {
		desk.again = true;
		return;
	}
	char pixels[16];
	snprintf(pixels, sizeof pixels, "%d", DESK_ICON * (desk.out ? desk.out->scale : 1));
	desk.list_fd = run((char *[]){"vola-files", "--desktop", "icons", pixels, desk.dir, NULL}, true);
	desk.len = 0;
	desk.again = false;
}

static int by_name(const void *a, const void *b)
{
	const char *x = *(char *const *)a + 2, *y = *(char *const *)b + 2;
	size_t nx = strcspn(x, "\t"), ny = strcspn(y, "\t");
	int order = strncasecmp(x, y, nx < ny ? nx : ny);
	return order ? order : nx != ny ? (nx < ny ? -1 : 1) : strncmp(x, y, nx);
}

/* The answer is complete: lines "d or f, tab, name, tab, picture". Put the files on the
 * screen: one that was given a place has it, the others fill the free places in the order
 * of their names. A file that was chosen stays chosen. */
static void desk_fill(void)
{
	char *lines[MAXDESK];
	int n = 0;
	for (char *line = desk.text, *end; n < MAXDESK && (end = strchr(line, '\n')); line = end + 1) {
		*end = 0;
		if ((line[0] == 'd' || line[0] == 'f') && line[1] == '\t' && line[2] && line[2] != '\t' && strchr(line + 2, '\t'))
			lines[n++] = line;
	}
	qsort(lines, (size_t)n, sizeof lines[0], by_name);
	bool chosen[MAXDESK] = {false};
	for (int i = 0; i < n; i++)
		for (int k = 0; k < desk.n; k++)
			chosen[i] |= desk.files[k].chosen && strlen(desk.files[k].name) == strcspn(lines[i] + 2, "\t") &&
				!strncmp(desk.files[k].name, lines[i] + 2, strlen(desk.files[k].name));
	desk_clear();
	if (!desk.out || !desk.out->bg || !subcompositor)
		return;
	int cols, rows, want[MAXDESK];
	unsigned char taken[DESK_CELLS] = {0};
	char path[600], line[400];
	desk_now(&cols, &rows);
	for (int i = 0; i < n; i++)
		want[i] = -1;
	snprintf(path, sizeof path, "%sdesktop", cfg.dir);
	FILE *places = fopen(path, "r");
	while (places && fgets(line, sizeof line, places)) {
		int col = -1, row = -1, at = 0;
		if (sscanf(line, "%d %d%n", &col, &row, &at) < 2 || line[at] != ' ' || col < 0 || row < 0 || col >= cols || row >= rows)
			continue;
		const char *name = line + at + 1;
		size_t len = strcspn(name, "\n");
		for (int i = 0; i < n && !taken[col * rows + row]; i++)
			if (want[i] < 0 && len == strcspn(lines[i] + 2, "\t") && !strncmp(name, lines[i] + 2, len)) {
				want[i] = col * rows + row;
				taken[want[i]] = 1;
			}
	}
	if (places)
		fclose(places);
	for (int i = 0; i < n; i++) {
		struct file *f = &desk.files[desk.n];
		char *name = lines[i] + 2, *picture = strchr(name, '\t');
		*picture++ = 0;
		int cell = strlen(name) >= sizeof f->name ? -1 : want[i] >= 0 ? want[i] : cell_take(taken, cols * rows, -1);
		if (cell < 0)
			continue;
		f->col = cell / rows;
		f->row = cell % rows;
		desk_cell(f->col, f->row, desk.w, &f->x, &f->y); /* shortcut: a file the screen has no room for, or past the first MAXDESK, is not shown; it is in Files */
		strcpy(f->name, name);
		snprintf(f->picture, sizeof f->picture, "%s", strlen(picture) < sizeof f->picture ? picture : "");
		f->folder = lines[i][0] == 'd';
		f->chosen = chosen[i];
		f->dirty = true;
		f->surface = wl_compositor_create_surface(compositor);
		f->sub = wl_subcompositor_get_subsurface(subcompositor, f->surface, desk.out->bg);
		wl_subsurface_set_desync(f->sub);
		/* Every click goes to the background behind, which knows where the files are. */
		struct wl_region *none = wl_compositor_create_region(compositor);
		wl_surface_set_input_region(f->surface, none);
		wl_region_destroy(none);
		wl_subsurface_set_position(f->sub, f->x, f->y);
		desk.n++;
	}
	wl_surface_commit(desk.out->bg); /* the places take effect with the parent */
}

static void desk_read(void)
{
	ssize_t n;
	while ((n = read(desk.list_fd, desk.text + desk.len, sizeof desk.text - 1 - desk.len)) > 0)
		desk.len += (size_t)n;
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	/* the end; or the text is full, and the line that was cut is left out */
	close(desk.list_fd);
	desk.list_fd = -1;
	desk.text[desk.len] = 0;
	desk_fill();
	if (desk.again)
		desk_list();
}

/* The icons go on the first screen's background, which from then on takes the clicks
 * itself: an empty region would send them to the compositor. */
static void desk_place(void)
{
	struct output *o = outputs;
	if (desk.wd < 0 || !o || !o->bg || !o->w)
		return;
	if (desk.out != o) {
		desk_clear();
		desk.out = o;
		wl_surface_set_input_region(o->bg, NULL);
		if (zwlr_layer_shell_v1_get_version(shell) >= 4) /* a click on the desktop gives it the keys */
			zwlr_layer_surface_v1_set_keyboard_interactivity(o->bg_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	}
	if (desk.w != o->w || desk.h != o->h)
		desk_clear(); /* their cells are of the old size */
	desk.w = o->w;
	desk.h = o->h;
	desk_list();
}

static void desk_init(void)
{
	const char *home = getenv("HOME");
	snprintf(desk.dir, sizeof desk.dir, "%s/Desktop", home ? home : "");
	mkdir(desk.dir, 0755); /* user.sh makes it; without it the desktop would have no menu */
	if (menu_watch >= 0)
		desk.wd = inotify_add_watch(menu_watch, desk.dir, IN_ONLYDIR | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE);
}

/* Choose this file alone; -1: none. */
static void desk_choose(int only)
{
	for (int i = 0; i < desk.n; i++) {
		struct file *f = &desk.files[i];
		f->dirty |= f->chosen != (i == only);
		f->chosen = i == only;
	}
}

/* Have vola-files do this to the chosen files: "open", "rename", "trash", or "drop"
 * with the folder they go into. */
static void desk_run(const char *verb, const char *to)
{
	char *argv[MAXDESK + 6] = {"vola-files", "--desktop", (char *)verb};
	int n = 3, first;
	if (to)
		argv[n++] = (char *)to;
	first = n;
	for (int i = 0; i < desk.n; i++)
		if (desk.files[i].chosen && asprintf(&argv[n], "%s/%s", desk.dir, desk.files[i].name) > 0)
			n++;
	argv[n] = NULL;
	if (n > first)
		run(argv, false);
	while (n > first)
		free(argv[--n]);
}

/* Put the chosen files on the clipboard as Files does, so that its Paste takes them: the
 * word "copy" or "cut" and their addresses. wl-copy holds them (a process of 0.1 MB, until
 * something else is copied), as it holds a screenshot. */
static void desk_copy(bool cut)
{
	enum { MOST = 100 * 1024 }; /* one word of a command line holds no more */
	char *text = malloc(MOST + 2200);
	if (!text)
		return;
	strcpy(text, cut ? "cut\n" : "copy\n");
	size_t len = strlen(text), start = len;
	for (int i = 0; i < desk.n && len < MOST; i++)
		if (desk.files[i].chosen)
			len += uri_of(text + len, 2200, desk.dir, desk.files[i].name);
	if (len > start)
		run((char *[]){"wl-copy", "-t", "x-special/gnome-copied-files", "--", text, NULL}, false);
	free(text);
}

/* A line of the desktop's menus, or its key. */
enum {
	DESK_OPEN, DESK_RENAME, DESK_TRASH, DESK_LOOK, DESK_INFO, DESK_COMPRESS, /* these are words for vola-files */
	DESK_CUT, DESK_COPY, DESK_PASTE, DESK_FOLDER, DESK_LINE_UP,
};
static void desk_act(int what)
{
	static const char *const verbs[] = {"open", "rename", "trash", "look", "info", "compress"};
	char path[600];
	int chosen = 0;
	for (int i = 0; i < desk.n; i++)
		chosen += desk.files[i].chosen;
	snprintf(path, sizeof path, "%sdesktop", cfg.dir);
	if (what == DESK_CUT || what == DESK_COPY) {
		desk_copy(what == DESK_CUT);
	} else if (what == DESK_PASTE || what == DESK_FOLDER) {
		run((char *[]){"vola-files", "--desktop", what == DESK_PASTE ? "paste" : "folder", desk.dir, NULL}, false);
	} else if (what == DESK_INFO && !chosen) { /* beside the files: the desktop itself */
		run((char *[]){"vola-files", "--desktop", "info", desk.dir, NULL}, false);
	} else if (what == DESK_LINE_UP) { /* forget the places: the files line up by name again */
		unlink(path);
		desk_list();
	} else if (chosen == 1 || (what != DESK_RENAME && what != DESK_LOOK && what != DESK_INFO)) {
		desk_run(verbs[what], NULL);
	}
}

/* A key, while the desktop has the keyboard. */
static void desk_key(uint32_t key)
{
	int chosen = 0;
	for (int i = 0; i < desk.n; i++)
		chosen += desk.files[i].chosen;
	if (key == KEY_DELETE)
		desk_act(DESK_TRASH);
	else if (key == KEY_ENTER || key == KEY_KPENTER)
		desk_act(DESK_OPEN);
	else if (key == KEY_F2)
		desk_act(DESK_RENAME);
	else if (key == KEY_SPACE && chosen)
		desk_act(DESK_LOOK);
	else if ((key == KEY_C || key == KEY_X) && (mods & 4))
		desk_act(key == KEY_C ? DESK_COPY : DESK_CUT);
	else if (key == KEY_V && (mods & 4))
		desk_act(DESK_PASTE);
	else if (key == KEY_ESC)
		desk_choose(-1);
	else if (key == KEY_A && (mods & 4))
		for (int i = 0; i < desk.n; i++) {
			desk.files[i].dirty |= !desk.files[i].chosen;
			desk.files[i].chosen = true;
		}
}

/* The chosen files were let go on the desktop itself: the held one goes to the cell under
 * it and the others keep their distance from it; one whose cell is taken, or off the
 * screen, gets the first free cell. */
static void desk_move(int x, int y)
{
	int cols, rows;
	unsigned char taken[DESK_CELLS] = {0};
	desk_now(&cols, &rows);
	if (desk.held < 0 || desk.held >= desk.n || !rows)
		return;
	for (int i = 0; i < desk.n; i++)
		if (!desk.files[i].chosen)
			taken[desk.files[i].col * rows + desk.files[i].row] = 1;
	int to = desk_cell_at(x + desk.held_x, y + desk.held_y, desk.w, cols, rows);
	int by_col = to / rows - desk.files[desk.held].col, by_row = to % rows - desk.files[desk.held].row;
	for (int i = 0; i < desk.n; i++) {
		struct file *f = &desk.files[i];
		int col = f->col + by_col, row = f->row + by_row;
		int cell = f->chosen ? cell_take(taken, cols * rows, col >= 0 && col < cols && row >= 0 && row < rows ? col * rows + row : -1) : -1;
		if (cell < 0)
			continue;
		f->col = cell / rows;
		f->row = cell % rows;
		desk_cell(f->col, f->row, desk.w, &f->x, &f->y);
		wl_subsurface_set_position(f->sub, f->x, f->y);
	}
	wl_surface_commit(desk.out->bg);
	desk_save(NULL, 0, 0);
}

/* The frame that a drag over the empty desktop pulls open, from where the button went down
 * to the pointer: the files it touches are chosen, with those that were chosen before
 * when Shift or Control was held. */
static void desk_band(void)
{
	int x0 = desk.band_x < pointer_x ? desk.band_x : pointer_x, x1 = desk.band_x + pointer_x - x0;
	int y0 = desk.band_y < pointer_y ? desk.band_y : pointer_y, y1 = desk.band_y + pointer_y - y0;
	for (int i = 0; i < desk.n; i++) {
		struct file *f = &desk.files[i];
		bool in = f->kept || (f->x + 8 < x1 && f->x + DESK_W - 8 > x0 && f->y < y1 && f->y + DESK_H > y0);
		f->dirty |= in != f->chosen;
		f->chosen = in;
	}
	if (!desk.band_surface) {
		desk.band_surface = wl_compositor_create_surface(compositor);
		desk.band_sub = wl_subcompositor_get_subsurface(subcompositor, desk.band_surface, desk.out->bg);
		wl_subsurface_set_desync(desk.band_sub);
		struct wl_region *none = wl_compositor_create_region(compositor);
		wl_surface_set_input_region(desk.band_surface, none);
		wl_region_destroy(none);
		desk.band_view = wp_viewporter_get_viewport(viewporter, desk.band_surface);
		/* the accent colour at 30%, premultiplied */
		desk.band_buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager,
			(uint32_t)(cfg.accent.red * 0x10001ull * 30 / 100), (uint32_t)(cfg.accent.green * 0x10001ull * 30 / 100),
			(uint32_t)(cfg.accent.blue * 0x10001ull * 30 / 100), (uint32_t)(0xffffffffull * 30 / 100));
	}
	wl_subsurface_set_position(desk.band_sub, x0, y0);
	wp_viewport_set_destination(desk.band_view, x1 - x0 + 1, y1 - y0 + 1);
	wl_surface_attach(desk.band_surface, desk.band_buffer, 0, 0);
	wl_surface_damage_buffer(desk.band_surface, 0, 0, 1, 1);
	wl_surface_commit(desk.band_surface);
	wl_surface_commit(desk.out->bg); /* the place takes effect with the parent */
}

/* Our files leave on a drag: the pointer carries the picture of the held one, and the
 * program it is let go over gets the addresses of all the chosen ones. */
static void source_target(void *data, struct wl_data_source *src, const char *mime) {}
static void source_send(void *data, struct wl_data_source *src, const char *mime, int32_t fd)
{
	char uri[2100];
	/* shortcut: a reader that does not read stops the list at what a pipe holds (64 KB), so
	 * that it cannot hold up the bar; that is far more than a screen of files. */
	fcntl(fd, F_SETFL, O_NONBLOCK);
	for (int i = 0; i < desk.n; i++) {
		size_t n = desk.files[i].chosen ? uri_of(uri, sizeof uri, desk.dir, desk.files[i].name) : 0;
		if (n && write(fd, uri, n) < 0)
			break;
	}
	close(fd);
}
static void source_end(void *data, struct wl_data_source *src)
{
	wl_data_source_destroy(src);
	if (dnd.source == src) {
		wl_surface_destroy(dnd.icon);
		dnd.source = NULL;
		dnd.icon = NULL;
	}
}
static void source_dropped(void *data, struct wl_data_source *src) {}
static void source_action(void *data, struct wl_data_source *src, uint32_t action) {}
static const struct wl_data_source_listener source_listener = {
	source_target, source_send, source_end, source_dropped, source_end, source_action,
};

static void desk_drag(void)
{
	const struct file *f = &desk.files[desk.press];
	if (!data_device || dnd.source || !load_fonts(desk.out->scale))
		return;
	dnd.source = wl_data_device_manager_create_data_source(data_manager);
	wl_data_source_add_listener(dnd.source, &source_listener, NULL);
	wl_data_source_offer(dnd.source, "text/uri-list");
	wl_data_source_set_actions(dnd.source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
	dnd.icon = wl_compositor_create_surface(compositor);
	wl_data_device_start_drag(data_device, dnd.source, desk.out->bg, dnd.icon, desk.press_serial);
	draw_file(f, dnd.icon, desk.out->scale, false, f->x - desk.press_x, f->y - desk.press_y);
	desk.held = desk.press;
	desk.held_x = f->x - desk.press_x + DESK_W / 2;
	desk.held_y = f->y - desk.press_y + DESK_H / 2;
	desk.press = -1;
}

/* Where a drop at the drag's place would go: a folder's path; "" for the Trash in the
 * dock; NULL where nothing takes files. */
static const char *drop_target(void)
{
	static char to[660];
	int i;
	if (dnd.surface && dnd.surface == dock.surface && dock.trash >= 0 && !dock.slide && (i = dock_at(dnd.x, dnd.y)) >= 0)
		return dock.shown[i] == dock.trash || dock.shown[i] == dock.trash + 1 ? "" : NULL;
	if (!dnd.surface || !desk.out || dnd.surface != desk.out->bg)
		return NULL;
	i = desk_at(dnd.x, dnd.y);
	/* on a folder it goes in; not into one of the folders that are being dragged */
	if (i >= 0 && desk.files[i].folder && !(dnd.source && desk.files[i].chosen))
		snprintf(to, sizeof to, "%s/%s", desk.dir, desk.files[i].name);
	else
		strcpy(to, desk.dir);
	return to;
}

/* Tell the dragging program whether a drop here would be taken. vola-files decides later
 * between moving and copying, as its window does: moved on one disk, copied from another. */
static void drop_answer(void)
{
	if (!dnd.offer)
		return;
	bool take = dnd.files && drop_target();
	wl_data_offer_accept(dnd.offer, dnd.serial, take ? "text/uri-list" : NULL);
	wl_data_offer_set_actions(dnd.offer, take ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE : 0,
		take ? WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE : 0);
}

static void offer_mime(void *data, struct wl_data_offer *offer, const char *mime)
{
	if (offer == dnd.offer && !strcmp(mime, "text/uri-list"))
		dnd.files = true;
}
static void offer_actions(void *data, struct wl_data_offer *offer, uint32_t actions) {}
static void offer_action(void *data, struct wl_data_offer *offer, uint32_t action) {}
static const struct wl_data_offer_listener offer_listener = {offer_mime, offer_actions, offer_action};

static void offer_drop(void)
{
	if (dnd.offer)
		wl_data_offer_destroy(dnd.offer);
	dnd.offer = NULL;
	dnd.files = false;
}
static void device_offer(void *data, struct wl_data_device *dev, struct wl_data_offer *offer)
{
	offer_drop();
	dnd.offer = offer;
	wl_data_offer_add_listener(offer, &offer_listener, NULL);
}
static void device_enter(void *data, struct wl_data_device *dev, uint32_t serial, struct wl_surface *surface,
		wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer)
{
	dnd.surface = surface;
	dnd.serial = serial;
	dnd.x = wl_fixed_to_int(x);
	dnd.y = wl_fixed_to_int(y);
	drop_answer();
}
static void device_leave(void *data, struct wl_data_device *dev)
{
	dnd.surface = NULL;
	offer_drop();
}
static void device_motion(void *data, struct wl_data_device *dev, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	dnd.x = wl_fixed_to_int(x);
	dnd.y = wl_fixed_to_int(y);
	drop_answer();
}
/* Let go over the desktop, a folder on it, or the Trash. Our own files are known, and go
 * at once (on the desktop itself, to their new places); another program's list is asked
 * for and read as it comes (drop_read()). */
static void device_drop(void *data, struct wl_data_device *dev)
{
	const char *to = drop_target();
	int fd[2];
	if (!dnd.offer || !dnd.files || !to) {
		offer_drop();
	} else if (dnd.source) {
		if (strcmp(to, desk.dir))
			desk_run(to[0] ? "drop" : "trash", to[0] ? to : NULL);
		else
			desk_move(dnd.x, dnd.y);
		wl_data_offer_finish(dnd.offer);
		offer_drop();
	} else if (dnd.fd >= 0 || pipe2(fd, O_CLOEXEC) < 0) {
		offer_drop(); /* one drop at a time */
	} else {
		wl_data_offer_receive(dnd.offer, "text/uri-list", fd[1]);
		close(fd[1]);
		fcntl(fd[0], F_SETFL, O_NONBLOCK);
		dnd.fd = fd[0];
		dnd.reading = dnd.offer;
		dnd.offer = NULL;
		dnd.len = 0;
		dnd.until = now_ms() + 3000;
		dnd.drop_x = dnd.x;
		dnd.drop_y = dnd.y;
		snprintf(dnd.to, sizeof dnd.to, "%s", to);
	}
}
/* What is on the clipboard is not for us. */
static void device_selection(void *data, struct wl_data_device *dev, struct wl_data_offer *offer)
{
	if (offer && offer == dnd.offer)
		offer_drop();
	else if (offer)
		wl_data_offer_destroy(offer);
}
static const struct wl_data_device_listener device_listener = {
	device_offer, device_enter, device_leave, device_motion, device_drop, device_selection,
};

/* The dropped list, as far as it has come; at its end vola-files gets the files. A list
 * that does not end in time, or does not fit, is dropped. */
static void drop_read(void)
{
	ssize_t n = 0;
	bool late = now_ms() > dnd.until;
	while (!late && dnd.len < sizeof dnd.text - 1 && (n = read(dnd.fd, dnd.text + dnd.len, sizeof dnd.text - 1 - dnd.len)) > 0)
		dnd.len += (size_t)n;
	if (!late && n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	close(dnd.fd);
	dnd.fd = -1;
	dnd.text[dnd.len] = 0;
	char *argv[260] = {"vola-files", "--desktop", dnd.to[0] ? "drop" : "trash"};
	int first = 3;
	if (dnd.to[0])
		argv[first++] = dnd.to;
	int files = late || n != 0 ? 0 : uri_paths(dnd.text, argv + first, 256 - first);
	argv[first + files] = NULL;
	int cols, rows;
	desk_now(&cols, &rows);
	if (files && rows && !strcmp(dnd.to, desk.dir)) /* they get the place they were let go at */
		desk_save(argv + first, files, desk_cell_at(dnd.drop_x, dnd.drop_y, desk.w, cols, rows));
	if (files) {
		run(argv, false);
		wl_data_offer_finish(dnd.reading);
	}
	wl_data_offer_destroy(dnd.reading);
	dnd.reading = NULL;
}

/* The desktop. Left click: choose a file, with Shift or Control one more or one less;
 * twice: open it. Held and moved: drag it, with the other chosen ones; beside the files,
 * pull the frame open. Right click: the file's menu, or beside the files the desktop's. */
static void click_desk(uint32_t button, uint32_t serial, uint32_t time)
{
	int i = desk_at(pointer_x, pointer_y);
	bool more = mods & 5;
	if (button != BTN_LEFT && button != BTN_RIGHT)
		return;
	if (button == BTN_LEFT && more && i >= 0) {
		desk.files[i].chosen ^= true;
		desk.files[i].dirty = true;
		desk.last = -1;
		return;
	}
	/* a click on one of several chosen files keeps them all, for the drag or the menu */
	if (i >= 0 ? !desk.files[i].chosen : !(more && button == BTN_LEFT))
		desk_choose(i);
	if (button == BTN_RIGHT) {
		/* the lines of the same menus in a window of Files (src/vola-files.c, on_button()) */
		struct level *l = &menu.level[0];
		struct item *it;
		int chosen = 0;
		for (int k = 0; k < desk.n; k++)
			chosen += desk.files[k].chosen;
		l->n = 0;
		if (i >= 0) {
			item_add(l, "Open", ACT_DESK)->id = DESK_OPEN;
			(it = item_add(l, "Quick Look", ACT_DESK))->id = DESK_LOOK;
			it->enabled = chosen == 1;
			(it = item_add(l, "Get Info", ACT_DESK))->id = DESK_INFO;
			it->enabled = chosen == 1;
			item_sep(l);
			item_add(l, "Cut", ACT_DESK)->id = DESK_CUT;
			item_add(l, "Copy", ACT_DESK)->id = DESK_COPY;
			(it = item_add(l, "Rename…", ACT_DESK))->id = DESK_RENAME;
			it->enabled = chosen == 1;
			item_add(l, "Compress", ACT_DESK)->id = DESK_COMPRESS;
			item_sep(l);
			item_add(l, "Move to Trash", ACT_DESK)->id = DESK_TRASH;
		} else {
			item_add(l, "New Folder", ACT_DESK)->id = DESK_FOLDER;
			item_add(l, "Paste", ACT_DESK)->id = DESK_PASTE;
			item_sep(l);
			item_add(l, "Get Info", ACT_DESK)->id = DESK_INFO;
			item_run(l, "Change Wallpaper…", "vola-settings Appearance");
			item_sep(l);
			item_add(l, "Clean Up by Name", ACT_DESK)->id = DESK_LINE_UP;
		}
		menu.dbus = false;
		menu_show(DESK_MENU, pointer_x, pointer_y);
	} else if (i >= 0 && i == desk.last && time - desk.last_time < 400) {
		desk_run("open", NULL);
		desk.last = -1;
	} else {
		desk.press = desk.last = i;
		desk.press_x = pointer_x;
		desk.press_y = pointer_y;
		desk.press_serial = serial;
		desk.last_time = time;
		desk.band = i < 0;
		desk.band_x = pointer_x;
		desk.band_y = pointer_y;
		for (int k = 0; k < desk.n; k++)
			desk.files[k].kept = desk.files[k].chosen;
	}
}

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

/* --- clicks ---------------------------------------------------------------- */

/* The bar. Left click: a title's menu, an item's command, the volume panel. Right click on
 * the volume: the sound menu. */
static void click_bar(uint32_t button)
{
	int g = group_at(pointer_x * scale());
	for (int i = 0; i < nseg; i++) {
		struct seg *s = &segs[i];
		if (s->group != g)
			continue;
		if (s->title >= 0 && button == BTN_LEFT)
			menu_title(s->title);
		else if (s->volume && button == BTN_LEFT && vol.surface)
			vol_hide();
		else if (s->volume && button == BTN_LEFT)
			vol_show(VOL_LONG);
		else if (s->volume && button == BTN_RIGHT)
			pick_open("sound-menu");
		else if (s->clock && button == BTN_LEFT && cal.surface)
			cal_hide();
		else if (s->clock && button == BTN_LEFT)
			cal_show();
		else if (s->cmd && (button == BTN_LEFT || button == BTN_RIGHT))
			pick_open(s->cmd);
		return;
	}
}

/* The dock. Left click: start the application, or bring its window forward; on the
 * focused application, its next window. Middle click: another window. Right click: its menu. */
static void click_dock(uint32_t button)
{
	int i = dock_at(pointer_x, pointer_y);
	if (i < 0 && button == BTN_RIGHT && !dock.slide) { /* beside the icons, on the line before the Trash */
		menu.level[0].n = 0;
		item_hiding(&menu.level[0]);
		menu.dbus = false;
		menu_show(-1, (bar.width - dock.width) / 2 + pointer_x, -1);
	}
	if (i < 0 || dock.slide)
		return;
	struct app *a = &dock.apps[dock.shown[i]];
	struct toplevel *w = window_of(a->id);
	if (button == BTN_RIGHT) {
		menu_fill_dock(a, &menu.level[0]);
		menu.dbus = false;
		/* over the icon: the dock is centred on the bar's screen */
		menu_show(-1, (bar.width - dock.width) / 2 + a->x + cfg.dock_icon / 2, -1);
	} else if (button == BTN_MIDDLE || !w || a == dock.apps) {
		struct item it = {.act = ACT_NEW};
		if (!w && a != dock.apps && (dock.trash < 0 || a - dock.apps < dock.trash))
			a->started = now_ms();
		snprintf(it.arg, sizeof it.arg, "%s", a->id);
		act(&it);
	} else if (button == BTN_LEFT) {
		w = app_shown(w);
		show(w->active && app_count(w) > 1 ? app_next(w) : w);
	}
}

/* Redraw what the pointer's move changes: the tile under it on the bar, the name over a
 * dock icon, the lit line of a menu. */
static void pointer_moved(void)
{
	int now = pointer_surface == bar.surface && bar.surface ? group_at(pointer_x * scale()) : -1;
	if (now != bar.hover)
		dirty = true;
	/* A hiding dock is up while the pointer is on it, and while its menu is open. */
	bool up = dock.surface && (pointer_surface == dock.surface || (dock.edge && pointer_surface == dock.edge) ||
		(menu.open && menu.title < 0));
	if (cfg.hide && up != dock.up) {
		dock.up = up;
		dock.dirty = true;
	}
	now = pointer_surface == dock.surface && dock.surface && !dock.slide ? dock_at(pointer_x, pointer_y) : -1;
	if (now != dock.hover) {
		dock.hover = now;
		dock.dirty = true;
	}
	if (menu.open && pointer_surface == menu.surface)
		menu_motion();
	if (find.surface && pointer_surface == find.surface && find_at(pointer_x, pointer_y) >= 0 &&
			find_at(pointer_x, pointer_y) != find.chosen) {
		find.chosen = find_at(pointer_x, pointer_y);
		find.dirty = true;
	}
	if (vol.drag && pointer_surface == vol.surface)
		vol_drag(pointer_x);
	if (dock.press >= 0 && pointer_surface == dock.surface)
		dock_drag(pointer_x);
	if (desk.press >= 0 && desk.out && pointer_surface == desk.out->bg &&
			(abs(pointer_x - desk.press_x) > 6 || abs(pointer_y - desk.press_y) > 6))
		desk_drag();
	if (desk.band && desk.out && pointer_surface == desk.out->bg)
		desk_band();
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface,
		wl_fixed_t x, wl_fixed_t y)
{
	pointer_surface = surface;
	pointer_x = wl_fixed_to_int(x);
	pointer_y = wl_fixed_to_int(y);
	/* Without this the pointer keeps the shape of whatever it left, a resize arrow for one. */
	if (cursor_manager) {
		struct wp_cursor_shape_device_v1 *dev = wp_cursor_shape_manager_v1_get_pointer(cursor_manager, p);
		wp_cursor_shape_device_v1_set_shape(dev, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
		wp_cursor_shape_device_v1_destroy(dev);
	}
	bar.scroll = 0;
	pointer_moved();
}
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *surface)
{
	pointer_surface = NULL;
	pointer_moved();
}
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	pointer_x = wl_fixed_to_int(x);
	pointer_y = wl_fixed_to_int(y);
	pointer_moved();
}
static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
		uint32_t button, uint32_t state)
{
	if (state != WL_POINTER_BUTTON_STATE_PRESSED)
		vol.drag = false;
	if (state != WL_POINTER_BUTTON_STATE_PRESSED && button == BTN_LEFT) {
		desk.press = -1;
		band_end();
	}
	/* The dock's left click happens when the button comes up on the icon it went down on:
	 * meanwhile the icon shows that it is held, and may be dragged to another place. */
	if (state != WL_POINTER_BUTTON_STATE_PRESSED && button == BTN_LEFT && dock.press >= 0) {
		bool click = !dock.dragged && pointer_surface == dock.surface && dock_at(pointer_x, pointer_y) == dock.press;
		if (dock.dragged)
			pins_save();
		dock.press = -1;
		dock.dragged = false;
		dock.dirty = true;
		if (click)
			click_dock(BTN_LEFT);
	}
	if (state != WL_POINTER_BUTTON_STATE_PRESSED || !pointer_surface)
		return;
	if (pointer_surface == vol.surface && vol.surface) {
		if (pointer_x < VOL_ICON) {
			set_volume("set-mute @DEFAULT_AUDIO_SINK@ toggle");
		} else {
			vol.drag = true;
			vol_drag(pointer_x);
		}
	} else if (pointer_surface == cal.surface && cal.surface)
		cal_click(pointer_x, pointer_y);
	else if (pointer_surface == find.surface && find.surface) {
		if (button == BTN_LEFT && find_at(pointer_x, pointer_y) >= 0)
			find_start();
	}
	else if (pointer_surface == menu.surface)
		click_menu();
	else if (pointer_surface == bar.surface)
		click_bar(button);
	else if (pointer_surface == dock.surface && button == BTN_LEFT && !dock.slide && dock_at(pointer_x, pointer_y) >= 0) {
		dock.press = dock_at(pointer_x, pointer_y);
		dock.press_x = pointer_x;
		dock.dirty = true;
	} else if (pointer_surface == dock.surface)
		click_dock(button);
	else if (desk.out && pointer_surface == desk.out->bg)
		click_desk(button, serial, time);
}
/* The wheel over the volume: one notch (15 units) is 5%. A touchpad sends many small
 * events, so the travel is added up first. */
static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t value)
{
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || pointer_surface != bar.surface || !bar.surface)
		return;
	int g = group_at(pointer_x * scale());
	bool on_volume = false;
	for (int i = 0; i < nseg; i++)
		on_volume |= segs[i].group == g && segs[i].volume;
	if (!on_volume)
		return;
	bar.scroll += wl_fixed_to_int(value * 4); /* quarter units, so slow travel is not lost */
	while (bar.scroll <= -60) {
		set_volume("set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+");
		vol_show(VOL_SHORT);
		bar.scroll += 60;
	}
	while (bar.scroll >= 60) {
		set_volume("set-volume @DEFAULT_AUDIO_SINK@ 5%-");
		vol_show(VOL_SHORT);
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

/* The keyboard comes only to the desktop's files, after a click on the desktop. The keys
 * are told by their numbers and the two modifiers by their fixed bits, so the keymap is
 * not read: xkbcommon is not needed for six keys. */
static void keyboard_keymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
	if (find.map_fd >= 0)
		close(find.map_fd);
	find.map_fd = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? fd : -1;
	find.map_size = size;
	if (find.map_fd < 0)
		close(fd);
}
static void keyboard_enter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *surface, struct wl_array *keys) {}
static void keyboard_leave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *surface)
{
	mods = 0;
}
static void keyboard_key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
	if (state == WL_KEYBOARD_KEY_STATE_PRESSED && find.surface)
		find_key(key);
	else if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
		desk_key(key);
}
static void keyboard_modifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t held, uint32_t latched,
		uint32_t locked, uint32_t group)
{
	mods = held;
	find.held = held, find.latched = latched, find.locked = locked, find.group = group;
	if (find.keys)
		xkb_state_update_mask(find.keys, held, latched, locked, 0, 0, group);
}
static void keyboard_repeat(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay) {}
static const struct wl_keyboard_listener keyboard_listener = {
	keyboard_keymap, keyboard_enter, keyboard_leave, keyboard_key, keyboard_modifiers, keyboard_repeat,
};

/* shortcut: mouse and touchpad only. A touchscreen needs a wl_touch listener here. */
static void seat_capabilities(void *data, struct wl_seat *s, uint32_t caps)
{
	static struct wl_keyboard *keyboard;
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
		keyboard = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
	} else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard) {
		wl_keyboard_destroy(keyboard);
		keyboard = NULL;
	}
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

static bool windows_dirty; /* since the last "done": something the bar or the dock shows */
static void toplevel_title(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
	struct toplevel *t = data;
	snprintf(t->title, sizeof t->title, "%s", title);
	windows_dirty |= !t->app[0]; /* shown only for a window without an application id */
}
static void toplevel_app_id(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app)
{
	struct toplevel *t = data;
	snprintf(t->app, sizeof t->app, "%s", app);
	windows_dirty = true;
	/* A message window (src/vola-dialog.c) is no application: no icon in the dock, no name
	 * in the bar. It leaves the list here; toplevel_closed() frees it. */
	for (struct toplevel **p = &toplevels; !strcmp(app, "vola-dialog") && *p; p = &(*p)->next) {
		if (*p == t) {
			*p = t->next;
			break;
		}
	}
}
static void toplevel_output(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void toplevel_state(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states)
{
	struct toplevel *t = data;
	uint32_t *s;
	windows_dirty = true;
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
/* The windows changed: the dock may have another icon, the bar another name and titles. */
static void windows_changed(void)
{
	if (!bar.surface) /* windows that were open before the bar: bar_create() reads the kept ones first */
		return;
	dock_build();
	if (!titles_dbus && !menu.open)
		titles_update();
	dirty = true;
}
static void toplevel_done(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	if (!windows_dirty)
		return; /* a new title only: terminals and browsers send many */
	windows_dirty = false;
	windows_changed();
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
	if (menu.open && !menu.dbus)
		menu_close(); /* its lines may name the window that is gone */
	windows_changed();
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
	menu_close();
	if (dock.edge) {
		wp_viewport_destroy(dock.edge_viewport);
		zwlr_layer_surface_v1_destroy(dock.edge_layer);
		wl_surface_destroy(dock.edge);
		dock.edge = NULL;
	}
	if (dock.surface) {
		zwlr_layer_surface_v1_destroy(dock.layer);
		wl_surface_destroy(dock.surface);
		buffer_free(&dock.buffers[0]);
		buffer_free(&dock.buffers[1]);
		dock.surface = NULL;
		dock.layer = NULL;
		dock.width = dock.asked = 0;
	}
	zwlr_layer_surface_v1_destroy(bar.layer);
	wl_surface_destroy(bar.surface);
	buffer_free(&bar.buffers[0]);
	buffer_free(&bar.buffers[1]);
	memset(&bar, 0, sizeof bar);
	pointer_surface = NULL;
	nseg = 0;
}

static void bar_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	bar.width = (int)w;
	dirty = true;
}
static void dock_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	dock.width = (int)w;
	dock.dirty = true;
}
static void bar_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	bar_destroy();
	bar_create();
}
static const struct zwlr_layer_surface_v1_listener bar_listener = {bar_configure, bar_closed};
static const struct zwlr_layer_surface_v1_listener dock_listener = {dock_configure, bar_closed};
static void edge_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	if (!dock.edge_buffer)
		dock.edge_buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager, 0, 0, 0, 0);
	wl_surface_attach(dock.edge, dock.edge_buffer, 0, 0);
	wp_viewport_set_destination(dock.edge_viewport, (int32_t)(w ? w : 1), (int32_t)(h ? h : 1));
	wl_surface_commit(dock.edge);
}
static const struct zwlr_layer_surface_v1_listener edge_listener = {edge_configure, bar_closed};

/* The bar and the dock go on the first screen. The bar keeps its strip at the top; the
 * dock keeps its panel's height at the bottom, and is above the windows so that the
 * name over an icon shows. */
static void bar_create(void)
{
	if (bar.surface || !outputs)
		return;
	bar.out = outputs;
	bar.hover = -1;
	bar.surface = wl_compositor_create_surface(compositor);
	bar.layer = zwlr_layer_shell_v1_get_layer_surface(shell, bar.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "panel");
	zwlr_layer_surface_v1_add_listener(bar.layer, &bar_listener, NULL);
	zwlr_layer_surface_v1_set_size(bar.layer, 0, HEIGHT);
	zwlr_layer_surface_v1_set_anchor(bar.layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
	zwlr_layer_surface_v1_set_exclusive_zone(bar.layer, HEIGHT);
	wl_surface_commit(bar.surface);

	dock.surface = wl_compositor_create_surface(compositor);
	dock.layer = zwlr_layer_shell_v1_get_layer_surface(shell, dock.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock");
	zwlr_layer_surface_v1_add_listener(dock.layer, &dock_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(dock.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
	zwlr_layer_surface_v1_set_exclusive_zone(dock.layer, cfg.hide ? 0 : dock_panel_h() + DOCK_EDGE + 4);
	dock.up = false;
	dock.asked = 0;
	dock.slide = dock_hides() ? dock_h() : 0;
	if (cfg.hide && pixel_manager && viewporter) { /* the whole bottom edge calls the dock up, as wide as the screen */
		dock.edge = wl_compositor_create_surface(compositor);
		dock.edge_viewport = wp_viewporter_get_viewport(viewporter, dock.edge);
		dock.edge_layer = zwlr_layer_shell_v1_get_layer_surface(shell, dock.edge, bar.out->wl,
			ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock-edge");
		zwlr_layer_surface_v1_add_listener(dock.edge_layer, &edge_listener, NULL);
		zwlr_layer_surface_v1_set_size(dock.edge_layer, 0, 2);
		zwlr_layer_surface_v1_set_anchor(dock.edge_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
		wl_surface_commit(dock.edge);
	}
	if (!dock.napps)
		pins_load();
	dock_build(); /* sets the size and commits */
}

static void bg_destroy(struct output *o)
{
	if (!o->bg)
		return;
	if (desk.out == o) {
		desk_clear();
		desk.out = NULL;
	}
	if (pointer_surface == o->bg)
		pointer_surface = NULL;
	if (o->bg_buffer)
		wl_buffer_destroy(o->bg_buffer);
	wp_viewport_destroy(o->bg_viewport);
	zwlr_layer_surface_v1_destroy(o->bg_layer);
	wl_surface_destroy(o->bg);
	o->bg = NULL;
	o->bg_buffer = NULL;
	o->w = o->h = 0;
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

/* The desktop without a picture: four colours, one in each corner, running into each
 * other. Drawn small (250 KB) and stretched by the compositor, whatever the screen's size,
 * with a little noise against bands; unmapped here once it is sent. */
static struct wl_buffer *gradient(void)
{
	enum { GW = 320, GH = 200 };
	static const uint8_t light[4][3] = {{0x9C, 0xC2, 0xF2}, {0xC4, 0xB2, 0xF0}, {0xF2, 0xC0, 0xD6}, {0xF8, 0xDC, 0xB8}};
	static const uint8_t dark[4][3] = {{0x14, 0x28, 0x52}, {0x34, 0x22, 0x62}, {0x4C, 0x20, 0x4E}, {0x1C, 0x18, 0x2C}};
	const uint8_t (*c)[3] = cfg.bg.red + cfg.bg.green + cfg.bg.blue < 3 * 0x8000 ? dark : light;
	size_t size = GW * GH * 4;
	int fd = memfd_create("vola-bar-desktop", MFD_CLOEXEC);
	uint32_t *data = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	struct wl_buffer *buffer = NULL;
	uint32_t seed = 1;
	if (data != MAP_FAILED) {
		for (int y = 0; y < GH; y++)
			for (int x = 0; x < GW; x++) {
				double u = x / (GW - 1.0), v = y / (GH - 1.0);
				u = u * u * (3 - 2 * u), v = v * v * (3 - 2 * v); /* slow at the corners, quick in the middle */
				uint32_t px = 0xff;
				seed = seed * 1103515245u + 12345u;
				double noise = (seed >> 16 & 255) / 255.0; /* in place of the usual half, before rounding down */
				for (int k = 0; k < 3; k++)
					px = px << 8 | (uint32_t)((c[0][k] * (1 - u) + c[1][k] * u) * (1 - v) + (c[2][k] * (1 - u) + c[3][k] * u) * v + noise);
				data[y * GW + x] = px;
			}
		munmap(data, size);
		struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
		buffer = wl_shm_pool_create_buffer(pool, 0, GW, GH, GW * 4, WL_SHM_FORMAT_XRGB8888);
		wl_shm_pool_destroy(pool);
	}
	if (fd >= 0)
		close(fd);
	return buffer;
}

/* The desktop: the chosen picture; without one, the colours above; with "plain" in the
 * file, the one colour as one pixel stretched by the compositor. */
static void bg_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	struct output *o = data;
	zwlr_layer_surface_v1_ack_configure(l, serial);
	bool plain = !strcmp(cfg.wallpaper, "plain");
	struct wl_buffer *pic = cfg.wallpaper[0] && !plain && w && h && w * o->scale <= 16384 && h * o->scale <= 16384 ?
		picture((int)w * o->scale, (int)h * o->scale) : NULL;
	if (!pic && !plain)
		pic = gradient();
	if (!pic && !o->bg_buffer)
		o->bg_buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager,
			cfg.bg.red * 0x10001u, cfg.bg.green * 0x10001u, cfg.bg.blue * 0x10001u, 0xffffffffu);
	wl_surface_attach(o->bg, pic ? pic : o->bg_buffer, 0, 0);
	wl_surface_damage_buffer(o->bg, 0, 0, INT32_MAX, INT32_MAX);
	wp_viewport_set_destination(o->bg_viewport, (int32_t)w, (int32_t)h);
	o->w = (int)w;
	o->h = (int)h;
	if (o == outputs)
		desk_place(); /* before the commit, which also makes the background take clicks */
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
	wl_surface_set_input_region(o->bg, none); /* a second screen's background takes no clicks; the one with the files does, see desk_place() */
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

static bool started; /* the first roundtrips are over: every global is known */

static void global_add(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
#define MIN(a, b) ((a) < (b) ? (a) : (b))
	if (!strcmp(iface, wl_compositor_interface.name)) {
		compositor = wl_registry_bind(r, name, &wl_compositor_interface, MIN(version, 4));
	} else if (!strcmp(iface, wl_subcompositor_interface.name)) {
		subcompositor = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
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
	} else if (!strcmp(iface, wl_data_device_manager_interface.name) && version >= 3) {
		data_manager = wl_registry_bind(r, name, &wl_data_device_manager_interface, 3);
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
		desk_place();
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
	cfg.on_accent = (pixman_color_t){0xffff, 0xffff, 0xffff, 0xffff}; /* a file without the line */
	const struct { const char *key; char *text; size_t size; pixman_color_t *colour; } keys[] = {
		{"font", cfg.font, sizeof cfg.font, NULL},
		{"font_size", cfg.font_size, sizeof cfg.font_size, NULL},
		{"icons", cfg.icons, sizeof cfg.icons, NULL},
		{"wifi", cfg.wifi, sizeof cfg.wifi, NULL},
		{"battery", cfg.battery, sizeof cfg.battery, NULL},
		{"launcher", cfg.launcher, sizeof cfg.launcher, NULL},
		{"dock_size", cfg.dock_size, sizeof cfg.dock_size, NULL},
		{"dock_hide", cfg.dock_hide, sizeof cfg.dock_hide, NULL},
		{"battery_percent", cfg.battery_percent, sizeof cfg.battery_percent, NULL},
		{"bg", NULL, 0, &cfg.bg}, {"surface", NULL, 0, &cfg.surface}, {"text", NULL, 0, &cfg.text},
		{"muted", NULL, 0, &cfg.muted}, {"accent", NULL, 0, &cfg.accent}, {"on_accent", NULL, 0, &cfg.on_accent},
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
	 * template renderer could not carry that. The dock's list is there too. */
	char beside[600];
	const char *slash = strrchr(path, '/');
	snprintf(cfg.dir, sizeof cfg.dir, "%.*s", slash ? (int)(slash - path + 1) : 0, path);
	snprintf(beside, sizeof beside, "%swallpaper", cfg.dir);
	if (!read_line(beside, cfg.wallpaper, sizeof cfg.wallpaper))
		cfg.wallpaper[0] = 0;
	if (!cfg.time[0])
		strcpy(cfg.time, "%H:%M");
	/* "Time zone" in Settings. .profile exports it at login; this is for a change since. */
	char zone[64];
	snprintf(beside, sizeof beside, "%stimezone", cfg.dir);
	if (read_line(beside, zone, sizeof zone) && zone[0] && zone[0] != '/' && !strstr(zone, "..") &&
			strspn(zone, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+-/") == strlen(zone)) {
		setenv("TZ", zone, 1);
	} else {
		unsetenv("TZ"); /* "As the system", chosen after a login that had a zone */
	}
	tzset();
	if (!cfg.launcher[0])
		strcpy(cfg.launcher, "vola-apps");
	cfg.dock_icon = atoi(cfg.dock_size);
	cfg.hide = cfg.dock_hide[0] == '1' ? 1 : cfg.dock_hide[0] == '2' ? 2 : 0;
	if (cfg.dock_icon < 32 || cfg.dock_icon > 96)
		cfg.dock_icon = 48;
	/* The wallpaper shows a little through the bar, more through the dock, hardly through a menu. */
	cfg.bar_bg = alpha(cfg.surface, 82);
	cfg.dock_bg = alpha(cfg.surface, 50);
	cfg.dock_edge = alpha(cfg.border, 75);
	cfg.menu_bg = alpha(cfg.surface, 96);
	cfg.white = (pixman_color_t){0xffff, 0xffff, 0xffff, 0xffff};
}

static void self_test(void)
{
	{ /* the search field: what a name is worth, and the list it reads */
		assert(find_rank("Firefox", "fire") == 3 && find_rank("Mozilla Firefox", "FIRE") == 2);
		assert(find_rank("Firefox", "fox") == 1 && find_rank("Firefox", "") == 0 && find_rank("Files", "x") == 0);
		static struct found all[3];
		char text[] = "Files\tvola-files\t/c/files.png\nno command\t\t\nTerminal\tfoot\t\nbroken line\nFour\t4\t\n";
		assert(find_parse(text, all, 3) == 3 && !strcmp(all[0].cmd, "vola-files") && !strcmp(all[0].picture, "/c/files.png"));
		assert(!strcmp(all[1].name, "Terminal") && !all[1].picture[0] && !strcmp(all[2].name, "Four"));
	}
	{ /* a script's lines: label, word, marks; a network may be named anything */
		static struct level l;
		char text[] = "Wi-Fi\t\td\nHome $(reboot)\tjoin:Home $(reboot)\tc\n-\n-\nScan Again\tscan\n\nno word\n";
		pick_parse(text, &l);
		assert(l.n == 5 && !l.items[0].enabled && l.items[1].checked && l.items[1].enabled);
		assert(!strcmp(l.items[1].arg, "join:Home $(reboot)") && l.items[1].act == ACT_PICK);
		assert(l.items[2].separator && !strcmp(l.items[3].arg, "scan") && !l.items[3].checked);
		assert(!l.items[4].enabled);
	}
	/* the desktop: the first file at the top right under the bar, the next under it, then a column to the left */
	int cx = 0, cy = 0, cols = 0, rows = 0;
	desk_grid(1280, 800, 70, &cols, &rows);
	assert(cols == 13 && rows == 7);
	desk_cell(0, 0, 1280, &cx, &cy);
	assert(cx == 1280 - DESK_EDGE - DESK_W && cy == HEIGHT + DESK_EDGE);
	desk_cell(cols - 1, rows - 1, 1280, &cx, &cy);
	assert(cx >= DESK_EDGE && cy + DESK_H <= 800 - 70);
	assert(desk_cell_at(cx + 5, cy + 5, 1280, cols, rows) == cols * rows - 1 && desk_cell_at(1279, 0, 1280, cols, rows) == 0);
	assert(desk_cell_at(0, 799, 1280, cols, rows) == cols * rows - 1 && desk_cell_at(1100, 140, 1280, cols, rows) == rows + 1);
	desk_grid(1280, 100, 70, &cols, &rows);
	assert(!cols && !rows);
	desk_grid(100000, 100000, 0, &cols, &rows);
	assert(cols * rows <= DESK_CELLS && rows > 0);
	/* a file gets the cell it wants, the first free one when that is taken, none on a full screen */
	unsigned char cells[4] = {1, 0, 0, 0};
	assert(cell_take(cells, 4, 2) == 2 && cell_take(cells, 4, 2) == 1 && cell_take(cells, 4, -1) == 3 && cell_take(cells, 4, 9) == -1);
	desk.n = 2;
	desk.files[0].x = 100, desk.files[0].y = 50, desk.files[1].x = 100, desk.files[1].y = 50 + DESK_H;
	assert(desk_at(140, 60) == 0 && desk_at(140, 50 + DESK_H) == 1 && desk_at(102, 60) == -1 && desk_at(300, 60) == -1);
	desk.n = 0;
	/* a file's address and back, with a name made to break out of it */
	char uri[200], *paths[4];
	assert(uri_of(uri, sizeof uri, "/home/a b", "x'$(rm -rf ~)\n%41é") && !strcmp(uri, "file:///home/a%20b/x%27%24%28rm%20-rf%20~%29%0A%2541%C3%A9\r\n"));
	assert(uri_paths(uri, paths, 4) == 1 && !strcmp(paths[0], "/home/a b/x'$(rm -rf ~)\n%41é"));
	assert(!uri_of(uri, 20, "/home/somebody", "a long name"));
	char list[] = "# a note\r\nfile:///tmp/a%20b\r\nhttp://example.org/x\r\nfile://other/tmp/c\r\nfile://localhost/tmp/d\n"
		"file:///tmp/%00x\r\nfile:///tmp/%zz\r\nfile:relative\r\nfile:///tmp/e%4\r\n";
	assert(uri_paths(list, paths, 4) == 2 && !strcmp(paths[0], "/tmp/a b") && !strcmp(paths[1], "/tmp/d"));
	char many[] = "file:///a\nfile:///b\nfile:///c\n";
	assert(uri_paths(many, paths, 2) == 2);
	/* the moon: full at the left and the centre, bitten at the upper right, empty in the corners */
	assert(moon_in(0, 0) && moon_in(-0.9, 0) && moon_in(0, 0.9) && !moon_in(0.7, -0.25) && !moon_in(0.9, 0.9));
	const char *s = "aé…\u2618";
	assert(utf8_next(&s) == 'a' && utf8_next(&s) == 0xe9 && utf8_next(&s) == 0x2026 && utf8_next(&s) == 0x2618 && !*s);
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
	/* two terminals and a browser: a click on the focused terminal's icon goes to the other terminal */
	static struct toplevel w3 = {.app = "foot", .active = true}, w2 = {.app = "firefox", .next = &w3},
		w1 = {.app = "foot", .minimized = true, .next = &w2}, lone = {.app = ""};
	toplevels = &w1;
	assert(app_first(&w3) == &w1 && app_first(&w2) == &w2 && app_count(&w1) == 2 && app_count(&w2) == 1);
	assert(app_shown(&w1) == &w3 && app_next(&w3) == &w1 && app_next(&w1) == &w3 && app_next(&w2) == &w2);
	assert(active_window() == &w3 && window_of("firefox") == &w2 && !window_of("mpv"));
	w3.active = false;
	assert(app_shown(&w1) == &w3 && is_window(&w2) && !is_window(&lone) && app_count(&lone) == 0 && !active_window());
	assert(plain_name("org.xfce.mousepad") && !plain_name("a;b") && !plain_name("") && !plain_name("-x"));

	/* the dock: the kept applications first, then the running ones that are not kept, each once */
	cfg.dock_icon = 48;
	app_add("vola-apps")->pinned = true;
	app_add("firefox")->pinned = true;
	dock_build();
	assert(dock.nshown == 3 && !strcmp(dock.apps[dock.shown[2]].id, "foot") && !strcmp(app_name(&w2), "firefox"));
	int x1 = dock.apps[dock.shown[1]].x;
	assert(dock_at(x1 + 5, DOCK_LABEL + 10) == 1 && dock_at(x1 + 5, 3) == -1 && dock_at(2, DOCK_LABEL + 10) == -1);
	toplevels = NULL;
	dock_build();
	assert(dock.nshown == 2);
	dock.napps = dock.nshown = 0;

	/* menus: labels and shortcuts as dbusmenu gives them, and where a line is */
	plain_label(buf, sizeof buf, "_File");
	assert(!strcmp(buf, "File"));
	plain_label(buf, sizeof buf, "a__b_c");
	assert(!strcmp(buf, "a_bc"));
	buf[0] = 0;
	shortcut_add(buf, sizeof buf, "Control");
	shortcut_add(buf, sizeof buf, "Shift");
	shortcut_add(buf, sizeof buf, "t");
	assert(!strcmp(buf, "Ctrl+Shift+T"));
	static struct level l;
	item_add(&l, "One", ACT_RUN);
	item_sep(&l);
	item_sep(&l);
	item_add(&l, "Two", ACT_RUN);
	assert(l.n == 3 && item_y(&l, 2) == MENU_PAD + ITEM_H + SEP_H);
	menu.level[0] = l;
	menu.level[0].x = 100, menu.level[0].y = 28, menu.level[0].w = 200, menu.level[0].h = 2 * MENU_PAD + 2 * ITEM_H + SEP_H;
	menu.depth = 1;
	int line = 7;
	assert(level_at(150, 28 + MENU_PAD + 2, &line) == 0 && line == 0);
	assert(level_at(150, 28 + MENU_PAD + ITEM_H + 2, &line) == 0 && line == -1); /* the separator */
	assert(level_at(150, 28 + MENU_PAD + ITEM_H + SEP_H + 2, &line) == 0 && line == 2);
	assert(level_at(90, 40, &line) == -1);
	menu.depth = 0;

	struct tm day = {.tm_year = 126, .tm_mon = 11, .tm_mday = 14}, first; /* 14 December 2026 */
	int before;
	assert(cal_month(&day, 0, false, &first, &before) == 31 && before == 1); /* the first is a Tuesday */
	assert(cal_month(&day, 0, true, &first, &before) == 31 && before == 2);
	assert(cal_month(&day, 14, false, &first, &before) == 29 && first.tm_year == 128 && first.tm_mon == 1);
	assert(cal_month(&day, -12, false, &first, &before) == 31 && first.tm_year == 125 && first.tm_mon == 11);

	pixman_color_t c = colour("0A84FF"), half = alpha(c, 50);
	assert(c.red == 0x0a0a && c.green == 0x8484 && c.blue == 0xffff);
	assert(half.alpha == 0x7fff && half.blue == 0x7fff);
	uint32_t pixel = 0xff000000;
	blend(&pixel, &(pixman_color_t){0xffff, 0xffff, 0xffff, 0xffff}, 16);
	assert(pixel == 0xffffffff);
	pixel = 0xff000000;
	blend(&pixel, &(pixman_color_t){0xffff, 0xffff, 0xffff, 0xffff}, 0);
	assert(pixel == 0xff000000);
	puts("vola-bar: self-test passed");
}

/* The other programs of Vola talk to the bar through a socket in the session's own
 * directory: "vola-bar --show WORD" sends one word, the bar that runs shows that. Words:
 * "search" and the names in pick_scripts[]. Returns the bar's end of it; -1 when another bar runs. */
static int door(const char *dir, const char *word)
{
	struct sockaddr_un at = {.sun_family = AF_UNIX};
	if (!dir || (size_t)snprintf(at.sun_path, sizeof at.sun_path, "%s/vola-bar", dir) >= sizeof at.sun_path)
		return -2;
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -2;
	bool there = connect(fd, (struct sockaddr *)&at, sizeof at) == 0;
	if (word || there) { /* send the word; or say that a bar is there already */
		if (word && (!there || send(fd, word, strlen(word), 0) < 0))
			fprintf(stderr, "vola-bar: no bar is running\n");
		close(fd);
		return -1;
	}
	unlink(at.sun_path); /* left by a bar that is gone */
	if (bind(fd, (struct sockaddr *)&at, sizeof at) < 0) {
		close(fd);
		return -2;
	}
	return fd;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		self_test();
		return 0;
	}
	char path[512];
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME"), *run = getenv("XDG_RUNTIME_DIR");
	if (argc > 1 && !strcmp(argv[1], "--show")) {
		door(run, argc > 2 ? argv[2] : "");
		return 0;
	}
	int door_fd = door(run, NULL);
	if (door_fd == -1)
		return 0; /* one bar for a session */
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
	sigaddset(&mask, SIGWINCH);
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
	wl_display_roundtrip(display); /* the screens' scales: the dock's icons are drawn for them */
	if (!compositor || !shm || !shell)
		die("the compositor lacks wl_compositor, wl_shm or layer-shell");
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	started = true;
	for (struct output *o = outputs; o; o = o->next)
		bg_create(o);
	bar_create();
	/* The focused window's menu: vola-wm writes where it is, the session bus has it. */
	int bus_fd = bus_open();
	snprintf(menu_file, sizeof menu_file, "%s/vola-menu", run ? run : "");
	menu_watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	int menu_wd = -1;
	if (menu_watch >= 0 && (menu_wd = inotify_add_watch(menu_watch, menu_file, IN_CLOSE_WRITE)) < 0) {
		close(menu_watch);
		menu_watch = -1;
	}
	menu_address();
	trash_look();
	desk_init();
	if (data_manager && seat) {
		data_device = wl_data_device_manager_get_data_device(data_manager, seat);
		wl_data_device_add_listener(data_device, &device_listener, NULL);
	}
	update_network();
	update_volume();
	update_battery();
	if (!ssid[0])
		bt_connected = any_file("/sys/class/bluetooth/hci*:*", NULL);
	dirty = true;
	arm_timer();

	struct pollfd fds[] = {
		{wl_display_get_fd(display), POLLIN, 0}, {timer_fd, POLLIN, 0},
		{signal_fd, POLLIN, 0}, {link_fd, POLLIN, 0}, {menu_watch, POLLIN, 0}, {bus_fd, POLLIN, 0},
		{-1, POLLIN, 0}, {-1, POLLIN, 0}, /* the desktop's files, a drop: only while one is read */
		{-1, POLLIN, 0}, {door_fd, POLLIN, 0}, /* a status item's list while it is read; words from other programs */
		{-1, POLLIN, 0}, /* the applications for the search field */
	};
	for (;;) {
		while (wl_display_prepare_read(display) != 0)
			wl_display_dispatch_pending(display);
		draw_bar();
		draw_dock();
		draw_menu();
		draw_vol();
		draw_cal();
		draw_find();
		draw_desk();
		if (wl_display_flush(display) < 0 && errno != EAGAIN)
			break;
		/* Wake only for what moves: the sliding dock, the blinking dot of an application
		 * that starts (every 300 ms), the end of the volume panel's time. */
		static int blink = -1;
		bool starting = dock_starting();
		int64_t now = now_ms();
		int wait = dock_sliding() ? 12 : starting ? (int)(300 - now % 300) : -1;
		if (vol.surface && !vol.drag && pointer_surface != vol.surface && wait != 12) {
			int left = vol.until > now ? (int)(vol.until - now) + 1 : 1;
			wait = wait < 0 || left < wait ? left : wait;
		}
		if (cal.surface && pointer_surface != cal.surface && wait != 12) {
			int left = cal.until > now ? (int)(cal.until - now) + 1 : 1;
			wait = wait < 0 || left < wait ? left : wait;
		}
		if (dnd.fd >= 0) /* a drop that never comes is given up */
			wait = wait < 0 || wait > 500 ? 500 : wait;
		fds[6].fd = desk.list_fd;
		fds[7].fd = dnd.fd;
		fds[8].fd = pick.fd;
		fds[10].fd = find.fd;
		if (poll(fds, 11, wait) < 0 && errno != EINTR)
			break;
		int phase = starting ? (int)(now_ms() / 300 % 2) : -1;
		if (phase != blink) { /* the dot goes on or off, or the last one stopped */
			blink = phase;
			dock.dirty = true;
		}
		dock_slide();
		vol_tick();
		cal_tick();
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
		vol_apply();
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
				if (info.ssi_signo == SIGWINCH)
					vol_show(VOL_SHORT); /* a volume key */
				if (info.ssi_signo == SIGUSR2) {
					update_battery();
					update_network();
				}
			}
		}
		if (fds[3].revents & POLLIN) {
			while (recv(link_fd, scratch, sizeof scratch, 0) > 0)
				;
			update_network();
		}
		if (fds[4].revents & POLLIN) {
			bool menu_changed = false, trash_changed = false, desk_changed = false;
			for (ssize_t n; (n = read(menu_watch, scratch, sizeof scratch)) > 0;)
				for (char *e = scratch; e < scratch + n; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len) {
					if (((struct inotify_event *)e)->wd == menu_wd)
						menu_changed = true;
					else if (((struct inotify_event *)e)->wd == desk.wd)
						desk_changed = true;
					else
						trash_changed = true;
				}
			if (menu_changed)
				menu_address();
			if (trash_changed)
				trash_look();
			if (desk_changed)
				desk_place();
		}
		if (fds[6].revents && desk.list_fd >= 0)
			desk_read();
		if (dnd.fd >= 0 && (fds[7].revents || now_ms() > dnd.until))
			drop_read();
		if (fds[8].revents && pick.fd >= 0)
			pick_read();
		if (fds[9].revents & POLLIN) {
			ssize_t n = recv(door_fd, scratch, 63, 0);
			scratch[n > 0 ? n : 0] = 0;
			if (!strcmp(scratch, "search"))
				find_show();
			else
				pick_open(scratch);
		}
		if (fds[10].revents && find.fd >= 0)
			find_read();
		if (fds[5].revents && bus && !bus_read())
			fds[5].fd = -1; /* the session bus is gone: poll skips it */
	}
	return 0;
}
