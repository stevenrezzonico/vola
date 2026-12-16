/* vola-bar, the self-test: vola-bar --test.
 * Included by ../vola-bar.c, which has the types and the state. */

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

	{ /* the control centre: six tiles, then the sliders that are there */
		bool icon;
		volume = 50, cc.bright = -1;
		assert(cc_slider_y(CC_DISPLAY) == -1 && cc_slider_y(CC_SOUND) == CC_PAD + 3 * (CC_TILE_H + CC_GAP));
		assert(cc_height() == cc_slider_y(CC_SOUND) + CC_SLIDE_H + CC_PAD);
		assert(cc_hit(CC_PAD + 20, CC_PAD + 20, &icon) == CC_WIFI && icon);
		assert(cc_hit(CC_PAD + CC_TILE_W - 5, CC_PAD + 20, &icon) == CC_WIFI && !icon);
		assert(cc_hit(CC_PAD + CC_TILE_W + 3, CC_PAD + 20, &icon) == CC_NONE); /* between two tiles */
		assert(cc_hit(CC_W - CC_PAD - 5, CC_PAD + 2 * (CC_TILE_H + CC_GAP) + 5, &icon) == CC_SETTINGS);
		assert(cc_hit(CC_X0, cc_slider_y(CC_SOUND) + 30, &icon) == CC_SOUND && !icon);
		assert(cc_hit(CC_PAD + 20, cc_slider_y(CC_SOUND) + 30, &icon) == CC_SOUND && icon);
		cc.bright = 40;
		assert(cc_slider_y(CC_DISPLAY) < cc_slider_y(CC_SOUND) && cc_hit(CC_X0, cc_slider_y(CC_DISPLAY) + 30, &icon) == CC_DISPLAY);
		cc.drag = CC_DISPLAY;
		cc_drag(0); /* the far left: dim, not black */
		assert(cc.bright == 1 && cc.bright_want == 1);
		cc.drag = CC_SOUND;
		cc_drag(CC_X1);
		assert(volume == 100 && vol_want == 100);
		volume = -1, vol_want = -1, cc.bright = cc.bright_want = -1, cc.drag = CC_NONE, dirty = true;
		assert(cc_height() == 2 * CC_PAD + 3 * CC_TILE_H + 2 * CC_GAP);
	}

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
