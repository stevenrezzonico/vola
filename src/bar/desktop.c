/* vola-bar, the desktop: the files of ~/Desktop as icons, choosing, dragging, dropping.
 * Included by ../vola-bar.c, which has the types and the state. */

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
