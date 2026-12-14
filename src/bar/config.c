/* vola-bar, configuration: bar.conf and the files beside it.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- configuration --------------------------------------------------------- */

static pixman_color_t colour(const char *hex)
{
	unsigned rgb[3];
	vola_rgb(hex, rgb);
	return (pixman_color_t){rgb[0] * 257, rgb[1] * 257, rgb[2] * 257, 0xffff};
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
	char line[256], *value;
	while (vola_conf_next(f, line, sizeof line, &value)) {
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
