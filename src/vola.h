/* vola.h: what the programs of Vola share, so that each part reads the session's settings
 * in the same way. The bar (vola-bar.c) and the application grid (vola-apps.c) include it.
 *
 * The settings are in ~/.config/vola (or under XDG_CONFIG_HOME): bar.conf, written by
 * theme/render.sh, holds one "key value" per line: the font, the colours as RRGGBB, the
 * dock. Lines that start with # are comments. */
#ifndef VOLA_H
#define VOLA_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The path of bar.conf: the one given, or the session's own. */
static inline void vola_conf_path(char *out, size_t size, const char *given)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (given)
		snprintf(out, size, "%s", given);
	else if (xdg && xdg[0])
		snprintf(out, size, "%s/vola/bar.conf", xdg);
	else
		snprintf(out, size, "%s/.config/vola/bar.conf", home ? home : "");
}

/* The next "key value" line of an open file: the key in line, its value in *value. */
static inline int vola_conf_next(FILE *f, char *line, int size, char **value)
{
	while (fgets(line, size, f)) {
		line[strcspn(line, "\n")] = 0;
		*value = strchr(line, ' ');
		if (line[0] == '#' || !*value)
			continue;
		*(*value)++ = 0;
		return 1;
	}
	return 0;
}

/* A colour written RRGGBB: red, green and blue, each 0 to 255. */
static inline void vola_rgb(const char *hex, unsigned rgb[3])
{
	unsigned long v = strtoul(hex, NULL, 16);
	rgb[0] = v >> 16 & 255, rgb[1] = v >> 8 & 255, rgb[2] = v & 255;
}

#endif
