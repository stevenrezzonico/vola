/* vola-bar, input: clicks, the pointer, the keyboard, the seat.
 * Included by ../vola-bar.c, which has the types and the state. */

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
		if (!s->control)
			cc_hide(); /* one thing hangs from the bar at a time */
		if (s->title >= 0 && button == BTN_LEFT)
			menu_title(s->title);
		else if (s->volume && button == BTN_LEFT && vol.surface)
			vol_hide();
		else if (s->volume && button == BTN_LEFT)
			vol_show(VOL_LONG);
		else if (s->volume && button == BTN_RIGHT)
			pick_open("sound-menu");
		else if (s->control && button == BTN_LEFT)
			cc_toggle();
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
	if (cc.drag != CC_NONE && pointer_surface == cc.surface)
		cc_drag(pointer_x);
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
	if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
		vol.drag = false;
		cc.drag = CC_NONE;
	}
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
	} else if (pointer_surface == cc.surface && cc.surface) {
		if (button == BTN_LEFT)
			cc_click(pointer_x, pointer_y);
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
