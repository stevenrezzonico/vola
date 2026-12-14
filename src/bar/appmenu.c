/* vola-bar, an application's own menu, read over D-Bus.
 * Included by ../vola-bar.c, which has the types and the state. */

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
