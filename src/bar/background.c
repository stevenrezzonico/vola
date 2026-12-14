/* vola-bar, the background: a picture (PNG, JPEG) or the colours, per screen; the registry.
 * Included by ../vola-bar.c, which has the types and the state. */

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
