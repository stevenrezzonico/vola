/*
 * vola-bar: the menu bar, the dock, their menus, the desktop with its files, the lists of
 * Wi-Fi, Bluetooth and sound, and the search field, in one small process.
 *
 * One thread, one poll() loop.
 * - The bar, at the top. Left: the Vola menu, the focused application's name and its menus.
 *   Right: Bluetooth, network, volume, battery, date and time.
 * - The dock, at the bottom centre: the applications kept there and the running ones.
 * - Menus are drawn here. An application that publishes its menu on D-Bus (the dbusmenu
 *   interface; Firefox and Qt do) gets it shown in the bar; any other gets File and Window.
 * The settings come from ~/.config/vola/bar.conf, which user.sh renders from the palette.
 *
 * This file has the types, the state and main(); the parts are in bar/, see the list of
 * includes below. vola.h is shared with the application grid.
 *
 * usage: vola-bar [CONFIG]    vola-bar --test
 *        vola-bar --show search|wifi-menu|bt-menu|sound-menu    tell the bar that runs to show it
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
#include "vola.h"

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
#define I_CONTROL "\U000F062E" /* the control centre: sliders */
#define I_DARK "\U000F0594"
#define I_QUIET "\U000F009B"
#define I_NIGHT "\U000F059B"
#define I_SETTINGS "\U000F0493"
#define I_BRIGHT "\U000F00E0"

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
	bool volume, clock, control;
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

/* The parts, in the order they build on each other. They are one program and one unit for
 * the compiler: each file is a part to read, not a module with an interface. */
#include "bar/text.c"
#include "bar/status.c"
#include "bar/draw.c"
#include "bar/windows.c"
#include "bar/dock.c"
#include "bar/bar.c"
#include "bar/appmenu.c"
#include "bar/menus.c"
#include "bar/panels.c"
#include "bar/control.c"
#include "bar/desktop.c"
#include "bar/search.c"
#include "bar/input.c"
#include "bar/wayland.c"
#include "bar/background.c"
#include "bar/config.c"
#include "bar/test.c"

/* The other programs of Vola talk to the bar through a socket in the session's own
 * directory: "vola-bar --show WORD" sends one word, the bar that runs shows that. Words:
 * "search", "control" and the names in pick_scripts[]. Returns the bar's end of it; -1 when another bar runs. */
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
	const char *run = getenv("XDG_RUNTIME_DIR");
	if (argc > 1 && !strcmp(argv[1], "--show")) {
		door(run, argc > 2 ? argv[2] : "");
		return 0;
	}
	int door_fd = door(run, NULL);
	if (door_fd == -1)
		return 0; /* one bar for a session */
	vola_conf_path(path, sizeof path, argc > 1 ? argv[1] : NULL);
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
		draw_cc();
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
		if (cc.surface && cc.drag == CC_NONE && pointer_surface != cc.surface && wait != 12) {
			int left = cc.until > now ? (int)(cc.until - now) + 1 : 1;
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
		cc_tick();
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
		cc_apply();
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
					if (cc.surface)
						cc_bluetooth();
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
			if (strcmp(scratch, "control"))
				cc_hide();
			if (!strcmp(scratch, "search"))
				find_show();
			else if (!strcmp(scratch, "control"))
				cc_toggle();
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
