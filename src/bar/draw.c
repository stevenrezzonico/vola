/* vola-bar, buffers and shapes: shared-memory buffers, fills, rounded panels, the moon.
 * Included by ../vola-bar.c, which has the types and the state. */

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
