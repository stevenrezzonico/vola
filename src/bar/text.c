/* vola-bar, text: UTF-8, drawing and measuring with fcft, the fonts.
 * Included by ../vola-bar.c, which has the types and the state. */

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
