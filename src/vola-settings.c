/* vola-settings: the Settings window (GTK 3). Runs only while it is open.
 *
 * Each setting is one small file in ~/.config/vola that holds the non-default value, or
 * does not exist. theme/palette.sh reads the files; "theme-toggle apply" renders the
 * configuration again and puts it into effect. To add a setting: a line in opts[] below
 * and its file in palette.sh.
 *
 *   vola-settings [PAGE]   PAGE: the start of a page's name, as in "vola-settings sound"
 *   vola-settings --startup   open the applications of "Open at login", then end (autostart)
 *   vola-settings --test   self-check, no window
 */
#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <gtk/gtk.h>

enum kind { CHOICE, FLAG };
enum apply { THEME, NOTIFY, IDLE, NIGHT, NONE };

/* A CHOICE lists "label<TAB>value" lines; def is the value that means "no file".
 * A FLAG is a switch; def is what the file holds when it exists. Most flags are on when
 * the file exists; on_when_absent is for a file that turns something off. */
struct opt {
	const char *page, *label, *file, *def;
	enum kind kind;
	bool on_when_absent;
	const char *choices;
	enum apply apply;
};

static const char ACCENTS[] = "Blue\tblue\nPurple\tpurple\nPink\tpink\nOrange\torange\nGreen\tgreen\nGraphite\tgraphite";
static const char FONTS[] = "Inter\tinter\nNimbus Sans\tnimbus";
static const char SIZES[] = "Small\tsmall\nNormal\tnormal\nLarge\tlarge";
static const char DOCKS[] = "Small\t40\nMedium\t48\nLarge\t64";
static const char HIDES[] = "Always in sight\toff\nHidden until the pointer is at the bottom\ton\nHidden while a window is maximized\tsmart";
static const char DATES[] = "None\tnone\nThu 31 Dec\tdmy\nThu Dec 31\tmdy\n31/12/2026\tdmyn\n12/31/2026\tmdyn\n2026-12-31\tiso";
static const char SEPS[] = "As shown in Date\tdefault\nSlash: 31/12/2026\tslash\nDot: 31.12.2026\tdot\nDash: 31-12-2026\tdash\nSpace: 31 12 2026\tspace";
static const char NIGHTS[] = "Off\toff\nIn the evening and at night (20:00 to 7:00)\tevening\nAlways\talways";
static const char SPEEDS[] = "Slowest\t-1\nSlow\t-0.5\nNormal\t0\nFast\t0.5\nFastest\t1";
static const char LOCKS[] = "1 minute\t60\n2 minutes\t120\n5 minutes\t300\n10 minutes\t600\n30 minutes\t1800\n1 hour\t3600";
static const char OFFS[] = "30 seconds after the lock\t30\n5 minutes after the lock\t300\n15 minutes after the lock\t900\nNever\tnever";
static const char LAYOUTS[] = "As installed\tdefault\nEnglish (US)\tus\nEnglish (UK)\tgb\nGerman\tde\nSwiss\tch\nFrench\tfr\n"
	"Italian\tit\nSpanish\tes\nPortuguese\tpt\nDutch\tnl\nSwedish\tse\nNorwegian\tno\nDanish\tdk\nFinnish\tfi\nPolish\tpl";
static const char SLEEPS[] = "Never\tnever\n15 minutes without use\t900\n30 minutes without use\t1800\n1 hour without use\t3600";
static const char WARMTHS[] = "Mild\t5000\nMedium\t4000\nWarm\t3000";
static const char STAYS[] = "3 seconds\t3\n5 seconds\t5\n10 seconds\t10\nUntil closed\t0";
static const char DELAYS[] = "Short\t250\nMedium\t400\nLong\t600\nVery long\t900";
static const char RATES[] = "Slow\t15\nNormal\t25\nFast\t40\nFastest\t60";
static const char CAPS[] = "Caps Lock\tcaps\nCtrl\tctrl\nEscape\tescape";
static const char SHOTS[] = "Pictures\tpictures\nPictures, in Screenshots\tscreenshots\nDesktop\tdesktop";
static const char CORNERS[] = "Nothing\tnone\nApplication grid\tapps\nSearch\tsearch\nLock screen\tlock";

#define MOUSE "Mouse and keyboard"
#define BAR "Dock and bar"
#define DESK "Desktop"
#define LOCK "Lock screen"
static const struct opt opts[] = {
	{"Appearance", "Dark mode", "mode", "dark", FLAG, false, NULL, THEME},
	{"Appearance", "Accent colour", "accent", "blue", CHOICE, false, ACCENTS, THEME},
	{"Appearance", "Text on accent colour", "accenttext", "auto", CHOICE, false, "Automatic\tauto\nWhite\twhite\nBlack\tblack", THEME},
	{"Appearance", "Background", "wallpaper", "none", CHOICE, false, NULL, THEME}, /* pictures in ~/Pictures/Wallpapers */
	{"Appearance", "Window shadows", "shadows", "no", FLAG, true, NULL, THEME},
	{"Appearance", "Font", "font", "inter", CHOICE, false, FONTS, THEME},
	{"Appearance", "Text size", "size", "normal", CHOICE, false, SIZES, THEME},
	{BAR, "Dock size", "docksize", "48", CHOICE, false, DOCKS, THEME},
	{BAR, "Dock", "dockhide", "off", CHOICE, false, HIDES, THEME},
	{"Displays", "Night light", "nightlight", "off", CHOICE, false, NIGHTS, NIGHT}, /* bin/night-light */
	{"Displays", "Night light warmth", "nightwarmth", "4000", CHOICE, false, WARMTHS, NIGHT},
	{BAR, "12-hour clock", "clock", "12", FLAG, false, NULL, THEME},
	{BAR, "Date", "date", "dmy", CHOICE, false, DATES, THEME},
	{BAR, "Date separator", "datesep", "default", CHOICE, false, SEPS, THEME}, /* the dates made of numbers */
	{BAR, "Battery percentage in the bar", "batterypercent", "no", FLAG, true, NULL, THEME},
	{BAR, "Do not disturb", "dnd", "on", FLAG, false, NULL, NOTIFY},
	{BAR, "Notifications stay for", "notifytime", "5", CHOICE, false, STAYS, NOTIFY},
	{DESK, "Screenshots go to", "shotdir", "pictures", CHOICE, false, SHOTS, NONE}, /* bin/screenshot */
	/* The pointer in a corner of the screen runs it (src/vola-wm.c). */
	{DESK, "Corner, top left", "cornertl", "none", CHOICE, false, CORNERS, THEME},
	{DESK, "Corner, top right", "cornertr", "none", CHOICE, false, CORNERS, THEME},
	{DESK, "Corner, bottom left", "cornerbl", "none", CHOICE, false, CORNERS, THEME},
	{DESK, "Corner, bottom right", "cornerbr", "none", CHOICE, false, CORNERS, THEME},
	{MOUSE, "Pointer speed", "pointer", "0", CHOICE, false, SPEEDS, THEME},
	{MOUSE, "Tap to click", "tap", "no", FLAG, true, NULL, THEME},
	{MOUSE, "Natural scrolling", "natural", "no", FLAG, true, NULL, THEME},
	{MOUSE, "Left-handed mouse", "lefthanded", "yes", FLAG, false, NULL, THEME},
	{MOUSE, "Touchpad off while typing", "typing", "no", FLAG, true, NULL, THEME},
	{MOUSE, "Keyboard layout", "layout", "default", CHOICE, false, LAYOUTS, THEME},
	{MOUSE, "Caps Lock key", "capslock", "caps", CHOICE, false, CAPS, THEME},
	{MOUSE, "A held key repeats after", "repeatdelay", "600", CHOICE, false, DELAYS, THEME},
	{MOUSE, "A held key repeats", "repeatrate", "25", CHOICE, false, RATES, THEME},
	{LOCK, "Lock after", "lock", "300", CHOICE, false, LOCKS, IDLE},
	{LOCK, "Screen off", "screenoff", "30", CHOICE, false, OFFS, IDLE},
	{LOCK, "Sleep", "sleep", "never", CHOICE, false, SLEEPS, IDLE},
	{"About", "Look for updates at login", "updatecheck", "no", FLAG, true, NULL, NONE}, /* bin/vola-update */
	/* "unset" is never chosen, so the file always stays: without one user.sh sets Night. */
	{LOCK, "Picture", "lockimage", "unset", CHOICE, false, NULL, THEME},
};
static const char *const pages[] = {"Appearance", BAR, DESK, "Displays", LOCK, MOUSE, "Sound", "Network", "About"};

/* --- the files ---------------------------------------------------------------- */

static char *conf_path(const char *file)
{
	const char *xdg = g_getenv("XDG_CONFIG_HOME");
	if (xdg && xdg[0])
		return g_build_filename(xdg, "vola", file, NULL);
	return g_build_filename(g_get_home_dir(), ".config", "vola", file, NULL);
}

/* The stored value, or def when there is no file or it is empty. Free the result. */
static char *get_value(const char *file, const char *def)
{
	char *path = conf_path(file), *text = NULL;
	if (g_file_get_contents(path, &text, NULL, NULL))
		g_strstrip(text);
	g_free(path);
	if (text && text[0])
		return text;
	g_free(text);
	return g_strdup(def);
}

/* Store a value; the default is stored as no file. */
static void set_value(const char *file, const char *value, const char *def)
{
	char *path = conf_path(file), *dir = g_path_get_dirname(path);
	if (!strcmp(value, def)) {
		g_unlink(path);
	} else {
		char *text = g_strconcat(value, "\n", NULL);
		g_mkdir_with_parents(dir, 0755);
		g_file_set_contents(path, text, -1, NULL);
		g_free(text);
	}
	g_free(dir);
	g_free(path);
}

static bool flag_get(const struct opt *o)
{
	char *path = conf_path(o->file);
	bool exists = g_file_test(path, G_FILE_TEST_EXISTS);
	g_free(path);
	return exists != o->on_when_absent;
}

static void flag_set(const struct opt *o, bool on)
{
	set_value(o->file, on != o->on_when_absent ? o->def : "", "");
}

/* --- putting a change into effect ------------------------------------------------ */

static GPid applying;
static bool apply_again;
static GtkCssProvider *css;

/* The open window follows a change of mode, accent, font or text size: the files GTK
 * read at start have just been rendered again. */
static void reload_look(void)
{
	char *ini = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "settings.ini", NULL);
	char *sheet = g_build_filename(g_get_user_config_dir(), "gtk-3.0", "gtk.css", NULL);
	GKeyFile *k = g_key_file_new();
	GtkSettings *s = gtk_settings_get_default();
	if (g_key_file_load_from_file(k, ini, G_KEY_FILE_NONE, NULL)) {
		char *font = g_key_file_get_string(k, "Settings", "gtk-font-name", NULL);
		g_object_set(s, "gtk-application-prefer-dark-theme",
			g_key_file_get_boolean(k, "Settings", "gtk-application-prefer-dark-theme", NULL), NULL);
		if (font)
			g_object_set(s, "gtk-font-name", font, NULL);
		g_free(font);
	}
	g_key_file_free(k);
	if (!css) {
		css = gtk_css_provider_new();
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
			GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
	}
	gtk_css_provider_load_from_path(css, sheet, NULL);
	g_free(ini);
	g_free(sheet);
}

static void apply_theme(const char *how);
static void apply_done(GPid pid, gint status, gpointer data)
{
	g_spawn_close_pid(pid);
	applying = 0;
	reload_look();
	if (apply_again) {
		apply_again = false;
		apply_theme("apply");
	}
}

/* One "theme-toggle apply" at a time; changes made while it runs get one more run.
 * how: "apply", or "notify" for what only the notifications read: the bar stays. */
static void apply_theme(const char *how)
{
	char *argv[] = {"theme-toggle", (char *)how, NULL};
	if (applying) {
		apply_again = true;
		return;
	}
	if (g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &applying, NULL))
		g_child_watch_add(applying, apply_done, NULL);
	else
		applying = 0;
}

static void run(const char *command)
{
	char *argv[] = {"sh", "-c", (char *)command, NULL};
	g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

static void apply(const struct opt *o)
{
	if (o->apply == NONE)
		return; /* the file is all: its reader looks at it when it runs */
	if (o->apply == IDLE)
		run("pkill -x swayidle; exec idle-lock >/dev/null 2>&1"); /* the new times */
	else if (o->apply == NIGHT)
		run("pkill -x wlsunset; exec night-light >/dev/null 2>&1");
	else
		apply_theme(o->apply == NOTIFY ? "notify" : "apply");
}

/* --- rows ------------------------------------------------------------------------ */

static GtkWidget *row(GtkWidget *page, const char *label, GtkWidget *control)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24), *text = gtk_label_new(label);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "vs-row"); /* gtk.css: a line of the page's card */
	gtk_widget_set_halign(text, GTK_ALIGN_START);
	gtk_widget_set_hexpand(text, TRUE);
	gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(box), text, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), control, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(page), box, FALSE, FALSE, 0);
	return box;
}

#define CHOOSE "\tchoose" /* the id of "Choose a file…" in a list of pictures: no value has a tab */
#define PICK "\tpick" /* the id of "Custom…" in the list of accent colours */

/* "RRGGBB" for a colour, the form theme/palette.sh takes as an accent colour. Free the result. */
static char *colour_hex(const GdkRGBA *c)
{
	return g_strdup_printf("%02X%02X%02X", (int)(c->red * 255 + 0.5), (int)(c->green * 255 + 0.5), (int)(c->blue * 255 + 0.5));
}

static void choice_changed(GtkComboBox *combo, gpointer data)
{
	const struct opt *o = data;
	const char *id = gtk_combo_box_get_active_id(combo);
	if (!id)
		return;
	char *now = get_value(o->file, o->def);
	if (!strcmp(id, CHOOSE)) {
		/* A picture from anywhere: it joins the list and is chosen, which calls this again.
		 * No picture, or a name the files of the theme cannot hold: back to what it was. */
		GtkWidget *chooser = gtk_file_chooser_dialog_new("Choose a picture",
			GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(combo))), GTK_FILE_CHOOSER_ACTION_OPEN,
			"Cancel", GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_ACCEPT, NULL);
		gtk_dialog_set_default_response(GTK_DIALOG(chooser), GTK_RESPONSE_ACCEPT);
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), g_get_home_dir()); /* not "Recent" */
		GtkFileFilter *filter = gtk_file_filter_new();
		gtk_file_filter_set_name(filter, "Pictures (PNG, JPEG)");
		gtk_file_filter_add_mime_type(filter, "image/png");
		gtk_file_filter_add_mime_type(filter, "image/jpeg");
		gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);
		/* GTK's own size for this window fills a small screen, and it sets it when the window
		 * is shown: ours comes after. */
		gtk_widget_show(chooser);
		gtk_window_resize(GTK_WINDOW(chooser), 760, 500);
		char *path = gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT ?
			gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser)) : NULL;
		gtk_widget_destroy(chooser);
		if (path && !strpbrk(path, "\t\n:")) {
			char *base = g_path_get_basename(path);
			if (!gtk_combo_box_set_active_id(combo, path)) {
				gtk_combo_box_text_insert(GTK_COMBO_BOX_TEXT(combo), gtk_tree_model_iter_n_children(gtk_combo_box_get_model(combo), NULL) - 1, path, base);
				gtk_combo_box_set_active_id(combo, path);
			}
			g_free(base);
		} else {
			gtk_combo_box_set_active_id(combo, now);
		}
		g_free(path);
	} else if (!strcmp(id, PICK)) {
		/* A colour of the owner's own: it joins the list and is chosen, which calls this again. */
		GtkWidget *chooser = gtk_color_chooser_dialog_new("Accent colour", GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(combo))));
		GdkRGBA colour;
		/* It starts on the accent colour in use: the line "accent RRGGBB" of the rendered bar.conf. */
		char *conf = conf_path("bar.conf"), *text = NULL, *hex = NULL;
		const char *line = g_file_get_contents(conf, &text, NULL, NULL) ? strstr(text, "\naccent ") : NULL;
		char *was = line ? g_strdup_printf("#%.6s", line + 8) : g_strconcat("#", now, NULL);
		g_free(text);
		g_free(conf);
		gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(chooser), FALSE);
		g_object_set(chooser, "show-editor", TRUE, NULL); /* the colour field with its hex entry, not GTK's 45 squares */
		if (gdk_rgba_parse(&colour, was))
			gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(chooser), &colour);
		if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_OK) {
			gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(chooser), &colour);
			hex = colour_hex(&colour);
		}
		gtk_widget_destroy(chooser);
		if (hex && !gtk_combo_box_set_active_id(combo, hex)) {
			char *label = g_strconcat("#", hex, NULL);
			gtk_combo_box_text_insert(GTK_COMBO_BOX_TEXT(combo), gtk_tree_model_iter_n_children(gtk_combo_box_get_model(combo), NULL) - 1, hex, label);
			gtk_combo_box_set_active_id(combo, hex);
			g_free(label);
		} else if (!hex) {
			gtk_combo_box_set_active_id(combo, now);
		}
		g_free(was);
		g_free(hex);
	} else if (strcmp(id, now)) {
		set_value(o->file, id, o->def);
		apply(o);
	}
	g_free(now);
}

static gboolean flag_changed(GtkSwitch *sw, gboolean on, gpointer data)
{
	flag_set(data, on);
	apply(data);
	return FALSE;
}

static int by_name(gconstpointer a, gconstpointer b)
{
	return g_strcmp0(*(char *const *)a, *(char *const *)b);
}

/* "Colours", "Plain colour" and the pictures of a folder and its folders, as choices. */
static void add_pictures(GString *list, const char *dir, int depth)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	GPtrArray *found = g_ptr_array_new_with_free_func(g_free);
	while (d && (name = g_dir_read_name(d)))
		g_ptr_array_add(found, g_build_filename(dir, name, NULL));
	if (d)
		g_dir_close(d);
	g_ptr_array_sort(found, by_name);
	for (guint i = 0; i < found->len; i++) {
		const char *path = found->pdata[i];
		if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
			if (depth < 2)
				add_pictures(list, path, depth + 1);
			continue;
		}
		char *lower = g_ascii_strdown(path, -1), *base = g_path_get_basename(path);
		if ((g_str_has_suffix(lower, ".png") || g_str_has_suffix(lower, ".jpg") || g_str_has_suffix(lower, ".jpeg")) &&
				!strpbrk(path, "\t\n")) {
			char *dot = strrchr(base, '.'); /* "Peaks", not "Peaks.png" */
			if (dot && dot != base)
				*dot = 0;
			g_string_append_printf(list, "\n%s\t%s", base, path);
		}
		g_free(lower);
		g_free(base);
	}
	g_ptr_array_free(found, TRUE);
}

static void add_option(GtkWidget *page, const struct opt *o)
{
	if (o->kind == FLAG) {
		GtkWidget *sw = gtk_switch_new();
		gtk_switch_set_active(GTK_SWITCH(sw), flag_get(o));
		g_signal_connect(sw, "state-set", G_CALLBACK(flag_changed), (gpointer)o);
		row(page, o->label, sw);
		return;
	}
	GtkWidget *combo = gtk_combo_box_text_new();
	GString *pictures = NULL;
	const char *choices = o->choices;
	if (!choices) {
		/* A folder of their own: ~/Pictures also takes the screenshots, which are no backgrounds. */
		char *dir = g_build_filename(g_get_home_dir(), "Pictures", "Wallpapers", NULL);
		/* The desktop draws its colours itself; the lock screen has one colour or a picture. */
		pictures = g_string_new(strcmp(o->file, "lockimage") ? "Colours\tnone\nPlain colour\tplain" : "Plain colour\tnone");
		/* Vola's own pictures first (wallpapers/ of the copy user.sh ran from), then the user's. */
		char *source = get_value("source", ""), *own = g_build_filename(source, "wallpapers", NULL);
		if (source[0])
			add_pictures(pictures, own, 2);
		g_free(source);
		g_free(own);
		add_pictures(pictures, dir, 1);
		g_free(dir);
		choices = pictures->str;
	}
	char **lines = g_strsplit(choices, "\n", -1), *now = get_value(o->file, o->def);
	bool listed = false;
	for (char **l = lines; *l; l++) {
		char *tab = strchr(*l, '\t');
		if (!tab)
			continue;
		*tab = 0;
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), tab + 1, *l);
		listed |= !strcmp(tab + 1, now);
	}
	if (!listed) { /* a value set by hand, or a picture from outside ~/Pictures/Wallpapers: its name */
		char *base = pictures ? g_path_get_basename(now) : g_strconcat(strcmp(o->file, "accent") ? "" : "#", now, NULL);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), now, base);
		g_free(base);
	}
	if (pictures)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), CHOOSE, "Choose a file…");
	if (!strcmp(o->file, "accent"))
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), PICK, "Custom…");
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), now);
	gtk_widget_set_size_request(combo, 240, -1);
	g_signal_connect(combo, "changed", G_CALLBACK(choice_changed), (gpointer)o);
	row(page, o->label, combo);
	g_strfreev(lines);
	g_free(now);
	if (pictures)
		g_string_free(pictures, TRUE);
}

static void button_clicked(GtkButton *b, gpointer command)
{
	run(command);
}

static void add_button(GtkWidget *page, const char *label, const char *text, const char *command)
{
	GtkWidget *b = gtk_button_new_with_label(text);
	g_signal_connect(b, "clicked", G_CALLBACK(button_clicked), (gpointer)command);
	row(page, label, b);
}

/* The first line a command prints, or NULL when it fails. Free the result. */
static char *output_of(const char *command)
{
	char *out = NULL;
	int status = 1;
	char *argv[] = {"sh", "-c", (char *)command, NULL};
	if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, &status, NULL) ||
			status != 0 || !out || !out[0]) {
		g_free(out);
		return NULL;
	}
	char *end = strchr(out, '\n');
	if (end)
		*end = 0;
	return out;
}

/* "Volume: 0.40 [MUTED]" from wpctl: the level in percent, -1 when it is not a level. */
static int parse_volume(const char *line, bool *muted)
{
	if (!line || strncmp(line, "Volume: ", 8))
		return -1;
	*muted = strstr(line, "[MUTED]") != NULL;
	return (int)(g_ascii_strtod(line + 8, NULL) * 100 + 0.5);
}

/* The fourth field of "brightnessctl -m": "intel_backlight,backlight,4800,50%,9600". */
static int parse_brightness(const char *line)
{
	char **f = line ? g_strsplit(line, ",", -1) : NULL;
	int percent = f && g_strv_length(f) >= 4 && isdigit((unsigned char)f[3][0]) ? atoi(f[3]) : -1;
	g_strfreev(f);
	return percent;
}

/* One command per slider at a time: a drag asks for many, and the last value is the one
 * that counts. */
static void scale_run(GtkRange *range);
static void scale_done(GPid pid, gint status, gpointer range)
{
	g_spawn_close_pid(pid);
	g_object_set_data(range, "busy", NULL);
	if (g_object_steal_data(range, "again"))
		scale_run(range);
	g_object_unref(range);
}

static void scale_run(GtkRange *range)
{
	const char *format = g_object_get_data(G_OBJECT(range), "format");
	char *command = g_strdup_printf(format, (int)gtk_range_get_value(range));
	char *argv[] = {"sh", "-c", command, NULL};
	GPid pid;
	if (g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, NULL)) {
		g_object_set_data(G_OBJECT(range), "busy", range);
		g_child_watch_add(pid, scale_done, g_object_ref(range));
	}
	g_free(command);
}

static void scale_changed(GtkRange *range, gpointer data)
{
	if (g_object_get_data(G_OBJECT(range), "busy"))
		g_object_set_data(G_OBJECT(range), "again", range);
	else
		scale_run(range);
}

static void add_scale(GtkWidget *page, const char *label, int value, int low, const char *format)
{
	GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, low, 100, 5);
	gtk_range_set_value(GTK_RANGE(scale), value);
	gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
	gtk_widget_set_size_request(scale, 220, -1);
	g_object_set_data(G_OBJECT(scale), "format", (gpointer)format);
	g_signal_connect(scale, "value-changed", G_CALLBACK(scale_changed), NULL);
	row(page, label, scale);
}

static gboolean mute_changed(GtkSwitch *sw, gboolean on, gpointer data)
{
	run(on ? "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1; pkill -USR1 -x vola-bar"
		: "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0; pkill -USR1 -x vola-bar");
	return FALSE;
}

static void add_about(GtkWidget *page, const char *label, char *value)
{
	GtkWidget *text = gtk_label_new(value ? value : "unknown");
	gtk_label_set_selectable(GTK_LABEL(text), TRUE);
	row(page, label, text);
	g_free(value);
}

/* --- displays --------------------------------------------------------------------
 * wlr-randr reads and sets them; this program keeps no Wayland connection of its own.
 * Every change is written to the file "outputs", one line of wlr-randr arguments for each
 * display, and autostart gives the lines back to wlr-randr at the next login. */

enum { OUTPUTS = 4, MODES = 64 };
struct output {
	char name[64];
	bool on;
	int x, y, count, current; /* current: which mode, -1 when none */
	int w[MODES], h[MODES];
	char rate[MODES][16], scale[16]; /* as wlr-randr prints the numbers */
};
static struct output outs[OUTPUTS];
static int nouts;
static const char SCALES[] = "100 %\t1\n125 %\t1.25\n150 %\t1.5\n200 %\t2";
static const char PLACES[] = "Right of %s\tright-of\nLeft of %s\tleft-of\nAbove %s\tabove\nBelow %s\tbelow";

/* What "wlr-randr" prints, into o[]; returns how many displays. Of the modes with the same
 * size only the fastest is kept: the list is for a choice of resolution. */
static int parse_outputs(const char *text, struct output *o, int max)
{
	char **lines = g_strsplit(text ? text : "", "\n", -1);
	int n = 0;
	for (char **l = lines; *l; l++) {
		char *s = *l, *end;
		if (*s && !g_ascii_isspace(*s)) {
			if (n == max)
				break;
			struct output *new = &o[n++];
			memset(new, 0, sizeof *new);
			new->current = -1;
			strcpy(new->scale, "1");
			g_strlcpy(new->name, s, sizeof new->name);
			new->name[strcspn(new->name, " ")] = 0;
			continue;
		}
		if (!n)
			continue;
		struct output *out = &o[n - 1];
		s = g_strstrip(s);
		long w = strtol(s, &end, 10), h = *end == 'x' ? strtol(end + 1, &end, 10) : 0;
		if (w > 0 && h > 0 && g_str_has_prefix(end, " px, ")) {
			const char *rate = end + 5;
			size_t len = strcspn(rate, " ");
			int i = 0;
			while (i < out->count && (out->w[i] != w || out->h[i] != h))
				i++;
			if (i == MODES || len >= sizeof out->rate[0])
				continue;
			bool is_current = strstr(rate, "current") != NULL;
			if (i == out->count) {
				out->w[i] = (int)w, out->h[i] = (int)h, out->count++;
			} else if (!is_current && (out->current == i || g_ascii_strtod(rate, NULL) <= g_ascii_strtod(out->rate[i], NULL))) {
				continue; /* the mode in use, or a faster one, is already there */
			}
			memcpy(out->rate[i], rate, len);
			out->rate[i][len] = 0;
			if (is_current)
				out->current = i;
		} else if (g_str_has_prefix(s, "Enabled: ")) {
			out->on = !strcmp(s + 9, "yes");
		} else if (g_str_has_prefix(s, "Position: ")) {
			out->x = (int)strtol(s + 10, &end, 10);
			out->y = *end == ',' ? (int)strtol(end + 1, NULL, 10) : 0;
		} else if (g_str_has_prefix(s, "Scale: ")) {
			g_ascii_formatd(out->scale, sizeof out->scale, "%g", g_ascii_strtod(s + 7, NULL));
		}
	}
	g_strfreev(lines);
	return n;
}

static char *mode_id(const struct output *o, int i)
{
	return g_strdup_printf("%dx%d@%sHz", o->w[i], o->h[i], o->rate[i]);
}

/* The file "outputs" for these displays. The lines of old that are for a display which is
 * not connected now are kept: it gets its settings again when it comes back. */
static char *outputs_file(const struct output *o, int n, const char *old)
{
	GString *out = g_string_new(NULL);
	char **lines = g_strsplit(old ? old : "", "\n", -1);
	for (char **l = lines; *l; l++) {
		bool connected = false;
		for (int i = 0; i < n; i++) {
			char *start = g_strdup_printf("--output %s ", o[i].name);
			connected |= g_str_has_prefix(*l, start);
			g_free(start);
		}
		if (!connected && g_str_has_prefix(*l, "--output "))
			g_string_append_printf(out, "%s\n", *l);
	}
	g_strfreev(lines);
	for (int i = 0; i < n; i++) {
		if (!o[i].on || o[i].current < 0) {
			g_string_append_printf(out, "--output %s --off\n", o[i].name);
			continue;
		}
		char *mode = mode_id(&o[i], o[i].current);
		g_string_append_printf(out, "--output %s --on --mode %s --pos %d,%d --scale %s\n", o[i].name, mode, o[i].x, o[i].y, o[i].scale);
		g_free(mode);
	}
	return g_string_free(out, FALSE);
}

static char *randr(const char *args)
{
	char *command = g_strconcat("wlr-randr ", args, NULL), *out = NULL;
	char *argv[] = {"sh", "-c", command, NULL};
	g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, NULL, NULL);
	g_free(command);
	return out;
}

/* Give one display the arguments, then write down how all displays are now.
 * shortcut: no "keep this?" question with a timer; only modes the display lists are offered.
 * Add the question if a display ever goes dark on a listed mode. */
static void display_set(int i, const char *args)
{
	char *quoted = g_shell_quote(outs[i].name), *all = g_strdup_printf("--output %s %s", quoted, args);
	g_free(randr(all));
	g_free(all);
	g_free(quoted);
	struct output *now = g_new0(struct output, OUTPUTS);
	char *text = randr(""), *path = conf_path("outputs"), *old = NULL, *dir = g_path_get_dirname(path);
	int n = parse_outputs(text, now, OUTPUTS);
	if (n) {
		g_file_get_contents(path, &old, NULL, NULL);
		char *file = outputs_file(now, n, old);
		g_mkdir_with_parents(dir, 0755);
		g_file_set_contents(path, file, -1, NULL);
		g_free(file);
	}
	g_free(now);
	g_free(text);
	g_free(path);
	g_free(old);
	g_free(dir);
}

static void display_changed(GtkComboBox *combo, gpointer data)
{
	const char *id = gtk_combo_box_get_active_id(combo), *what = g_object_get_data(G_OBJECT(combo), "what");
	if (!id)
		return;
	char *args = !strcmp(what, "place") ? g_strdup_printf("--%s %s", id, outs[0].name) : g_strdup_printf("--%s %s", what, id);
	display_set(GPOINTER_TO_INT(data), args);
	g_free(args);
}

static gboolean display_switched(GtkSwitch *sw, gboolean on, gpointer data)
{
	display_set(GPOINTER_TO_INT(data), on ? "--on" : "--off");
	return FALSE;
}

static void display_combo(GtkWidget *page, int i, const char *label, const char *what, const char *choices, const char *now)
{
	GtkWidget *combo = gtk_combo_box_text_new();
	char **lines = g_strsplit(choices, "\n", -1);
	for (char **l = lines; *l; l++) {
		char *tab = strchr(*l, '\t');
		if (tab) {
			*tab = 0;
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), tab + 1, *l);
		}
	}
	g_strfreev(lines);
	if (now && !gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), now)) { /* set by hand: shown as it is */
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), now, now);
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), now);
	}
	gtk_widget_set_size_request(combo, 240, -1);
	g_object_set_data(G_OBJECT(combo), "what", (gpointer)what);
	g_signal_connect(combo, "changed", G_CALLBACK(display_changed), GINT_TO_POINTER(i));
	char *text = nouts > 1 ? g_strdup_printf("%s: %s", outs[i].name, label) : g_strdup(label);
	row(page, text, combo);
	g_free(text);
}

/* Resolution and scale of each display; with two or more, also on or off and where it is. */
static void add_displays(GtkWidget *page)
{
	char *text = randr("");
	nouts = parse_outputs(text, outs, OUTPUTS);
	g_free(text);
	for (int i = 0; i < nouts; i++) {
		struct output *o = &outs[i];
		GString *modes = g_string_new(NULL);
		bool listed[MODES] = {false};
		for (int k = 0; k < o->count; k++) { /* the largest first */
			int m = -1;
			for (int j = 0; j < o->count; j++)
				if (!listed[j] && (m < 0 || o->w[j] > o->w[m] || (o->w[j] == o->w[m] && o->h[j] > o->h[m])))
					m = j;
			listed[m] = true;
			char *id = mode_id(o, m);
			g_string_append_printf(modes, "%d x %d\t%s\n", o->w[m], o->h[m], id);
			g_free(id);
		}
		char *mode = o->current >= 0 ? mode_id(o, o->current) : NULL;
		if (nouts > 1) {
			GtkWidget *sw = gtk_switch_new();
			gtk_switch_set_active(GTK_SWITCH(sw), o->on);
			g_signal_connect(sw, "state-set", G_CALLBACK(display_switched), GINT_TO_POINTER(i));
			row(page, o->name, sw);
		}
		display_combo(page, i, "Resolution", "mode", modes->str, mode);
		display_combo(page, i, "Scale", "scale", SCALES, o->scale);
		if (i > 0) {
			const char *first = outs[0].name;
			char *places = g_strdup_printf(PLACES, first, first, first, first);
			const char *place = o->x > outs[0].x ? "right-of" : o->x < outs[0].x ? "left-of" : o->y < outs[0].y ? "above" : o->y > outs[0].y ? "below" : NULL;
			display_combo(page, i, "Position", "place", places, place);
			g_free(places);
		}
		g_free(mode);
		g_string_free(modes, TRUE);
	}
}

/* --- automatic login -------------------------------------------------------------
 * /usr/local/sbin/autologin (bin/autologin) changes /etc/inittab, as root. The switch
 * opens vola-dialog, which takes the password for doas; no rule lets it pass without one. */

static gboolean login_switched(GtkSwitch *sw, gboolean on, gpointer data);

static bool login_is_on(void)
{
	char *state = output_of("/usr/local/sbin/autologin status");
	bool on = state && !strcmp(state, "on");
	g_free(state);
	return on;
}

/* The password window closed: the switch shows what is true now (the password may have been wrong). */
static void login_done(GPid pid, gint status, gpointer sw)
{
	g_spawn_close_pid(pid);
	g_signal_handlers_block_by_func(sw, login_switched, NULL);
	gtk_switch_set_active(GTK_SWITCH(sw), login_is_on());
	g_signal_handlers_unblock_by_func(sw, login_switched, NULL);
	gtk_widget_set_sensitive(GTK_WIDGET(sw), TRUE);
}

static gboolean login_switched(GtkSwitch *sw, gboolean on, gpointer data)
{
	char *argv[] = {"vola-dialog", "--text", on ? "Log in automatically" : "Ask for the password at the start",
		"--detail", on ? "From the next start this computer opens your desktop without a password. Type your password to allow it."
			: "Type your password to allow this change.",
		"--doas", "/usr/local/sbin/autologin", on ? "on" : "off", NULL};
	GPid pid;
	if (g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, NULL)) {
		gtk_widget_set_sensitive(GTK_WIDGET(sw), FALSE);
		g_child_watch_add(pid, login_done, sw);
	}
	return FALSE;
}

/* --- time zone --------------------------------------------------------------------
 * The file "timezone" holds a zone's name (Europe/Zurich): .profile exports it as TZ at
 * login, and the bar reads it at once. No file: the system's zone. */

#define ZONES "/usr/share/zoneinfo"
static GtkWidget *zone_city;

/* The zones under dir, as "label<TAB>Region/City" lines: sorted, folders gone into. */
static void zone_list(GString *out, const char *dir, const char *prefix)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	GPtrArray *found = g_ptr_array_new_with_free_func(g_free);
	while (d && (name = g_dir_read_name(d)))
		g_ptr_array_add(found, g_strdup(name));
	if (d)
		g_dir_close(d);
	g_ptr_array_sort(found, by_name);
	for (guint i = 0; i < found->len; i++) {
		char *path = g_build_filename(dir, found->pdata[i], NULL), *id = g_strconcat(prefix, "/", found->pdata[i], NULL);
		if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
			zone_list(out, path, id);
		} else {
			char *label = g_strdelimit(g_strdup(strchr(id, '/') + 1), "_", ' '); /* "Argentina/Buenos Aires" */
			g_string_append_printf(out, "%s\t%s\n", label, id);
			g_free(label);
		}
		g_free(path);
		g_free(id);
	}
	g_ptr_array_free(found, TRUE);
}

static void zone_city_changed(GtkComboBox *combo, gpointer data)
{
	const char *id = gtk_combo_box_get_active_id(combo);
	if (id) {
		set_value("timezone", id, "");
		apply_theme("apply");
	}
}

/* The cities of the chosen region; "As the system" has none and removes the file. */
static void zone_region_changed(GtkComboBox *combo, gpointer data)
{
	const char *region = gtk_combo_box_get_active_id(combo);
	g_signal_handlers_block_by_func(zone_city, zone_city_changed, NULL);
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(zone_city));
	if (region && region[0]) {
		char *dir = g_build_filename(ZONES, region, NULL);
		GString *list = g_string_new(NULL);
		zone_list(list, dir, region);
		char **lines = g_strsplit(list->str, "\n", -1);
		for (char **l = lines; *l; l++) {
			char *tab = strchr(*l, '\t');
			if (tab) {
				*tab = 0;
				gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(zone_city), tab + 1, *l);
			}
		}
		g_strfreev(lines);
		g_string_free(list, TRUE);
		g_free(dir);
	} else if (!data) { /* not while the row is made */
		set_value("timezone", "", "");
		apply_theme("apply");
	}
	gtk_widget_set_sensitive(zone_city, region && region[0]);
	g_signal_handlers_unblock_by_func(zone_city, zone_city_changed, NULL);
}

static void add_zone(GtkWidget *page)
{
	static const char *const regions[] = {"Africa", "America", "Antarctica", "Asia", "Atlantic", "Australia", "Europe", "Indian", "Pacific"};
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6), *region = gtk_combo_box_text_new();
	char *now = get_value("timezone", ""), *slash = strchr(now, '/');
	zone_city = gtk_combo_box_text_new();
	g_signal_connect(zone_city, "changed", G_CALLBACK(zone_city_changed), NULL);
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(region), "", "As the system");
	for (gsize i = 0; i < G_N_ELEMENTS(regions); i++) {
		char *dir = g_build_filename(ZONES, regions[i], NULL);
		if (g_file_test(dir, G_FILE_TEST_IS_DIR))
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(region), regions[i], regions[i]);
		g_free(dir);
	}
	if (slash)
		*slash = 0;
	if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(region), now))
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(region), "");
	zone_region_changed(GTK_COMBO_BOX(region), region); /* fills the cities, changes nothing */
	if (slash) {
		*slash = '/';
		g_signal_handlers_block_by_func(zone_city, zone_city_changed, NULL);
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(zone_city), now);
		g_signal_handlers_unblock_by_func(zone_city, zone_city_changed, NULL);
	}
	g_signal_connect(region, "changed", G_CALLBACK(zone_region_changed), NULL);
	gtk_widget_set_size_request(zone_city, 200, -1);
	gtk_box_pack_start(GTK_BOX(box), region, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), zone_city, FALSE, FALSE, 0);
	row(page, "Time zone", box);
	g_free(now);
}

/* --- applications -----------------------------------------------------------------
 * "Default browser" is GIO's: it writes ~/.config/mimeapps.list. "Open at login" is the
 * file "startup", one application's id (firefox.desktop) per line; autostart runs
 * "vola-settings --startup" when the file is there. */

static const char *const WEB[] = {"x-scheme-handler/http", "x-scheme-handler/https", "text/html"};

static void browser_changed(GtkComboBox *combo, gpointer data)
{
	const char *id = gtk_combo_box_get_active_id(combo);
	GList *all = g_app_info_get_all_for_type(WEB[0]);
	for (GList *l = all; id && l; l = l->next)
		if (!g_strcmp0(g_app_info_get_id(l->data), id))
			for (gsize i = 0; i < G_N_ELEMENTS(WEB); i++)
				g_app_info_set_as_default_for_type(l->data, WEB[i], NULL);
	g_list_free_full(all, g_object_unref);
}

static void add_browser(GtkWidget *page)
{
	GList *all = g_app_info_get_all_for_type(WEB[0]);
	GAppInfo *now = g_app_info_get_default_for_type(WEB[0], FALSE);
	if (all) { /* no row without a browser */
		GtkWidget *combo = gtk_combo_box_text_new();
		for (GList *l = all; l; l = l->next)
			if (g_app_info_get_id(l->data))
				gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), g_app_info_get_id(l->data), g_app_info_get_name(l->data));
		if (now)
			gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), g_app_info_get_id(now));
		gtk_widget_set_size_request(combo, 240, -1);
		g_signal_connect(combo, "changed", G_CALLBACK(browser_changed), NULL);
		row(page, "Default browser", combo);
	}
	if (now)
		g_object_unref(now);
	g_list_free_full(all, g_object_unref);
}

/* The lines of text with the line id added, or taken out when it is there. Free the result. */
static char *list_toggle(const char *text, const char *id)
{
	char **lines = g_strsplit(text, "\n", -1);
	GString *out = g_string_new(NULL);
	bool had = false;
	for (char **l = lines; *l; l++) {
		if (!strcmp(*l, id))
			had = true;
		else if ((*l)[0])
			g_string_append_printf(out, "%s\n", *l);
	}
	if (!had)
		g_string_append_printf(out, "%s\n", id);
	g_strfreev(lines);
	return g_string_free(out, FALSE);
}

static bool list_has(const char *text, const char *id)
{
	char *hay = g_strconcat("\n", text, "\n", NULL), *needle = g_strconcat("\n", id, "\n", NULL);
	bool has = strstr(hay, needle) != NULL;
	g_free(hay);
	g_free(needle);
	return has;
}

/* The file "startup" as it is, "" without one. Free the result. */
static char *startup_list(void)
{
	char *path = conf_path("startup"), *text = NULL;
	g_file_get_contents(path, &text, NULL, NULL);
	g_free(path);
	return text ? text : g_strdup("");
}

/* "None", the one application's name, or "3 applications". */
static void startup_label(GtkWidget *button)
{
	char *text = startup_list(), **lines = g_strsplit(g_strchomp(text), "\n", -1);
	guint n = text[0] ? g_strv_length(lines) : 0;
	char *label = n == 0 ? g_strdup("None") : g_strdup_printf("%u applications", n);
	if (n == 1) {
		GList *all = g_app_info_get_all();
		for (GList *l = all; l; l = l->next)
			if (!g_strcmp0(g_app_info_get_id(l->data), lines[0])) {
				g_free(label);
				label = g_strdup(g_app_info_get_name(l->data));
				break;
			}
		g_list_free_full(all, g_object_unref);
	}
	gtk_button_set_label(GTK_BUTTON(button), label);
	g_free(label);
	g_strfreev(lines);
	g_free(text);
}

static void startup_toggled(GtkCheckMenuItem *item, gpointer button)
{
	char *text = startup_list(), *next = list_toggle(text, g_object_get_data(G_OBJECT(item), "id"));
	set_value("startup", g_strchomp(next), ""); /* no application: no file */
	g_free(text);
	g_free(next);
	startup_label(button);
}

static int by_app_name(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate(g_app_info_get_name((GAppInfo *)a), g_app_info_get_name((GAppInfo *)b));
}

/* A button that opens the list of applications, each with a tick. */
static void add_startup(GtkWidget *page)
{
	GtkWidget *button = gtk_menu_button_new(), *menu = gtk_menu_new();
	GList *all = g_list_sort(g_app_info_get_all(), by_app_name);
	char *text = startup_list();
	for (GList *l = all; l; l = l->next) {
		const char *id = g_app_info_get_id(l->data);
		if (!id || !g_app_info_should_show(l->data))
			continue;
		GtkWidget *item = gtk_check_menu_item_new_with_label(g_app_info_get_name(l->data));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), list_has(text, id));
		g_object_set_data_full(G_OBJECT(item), "id", g_strdup(id), g_free);
		g_signal_connect(item, "toggled", G_CALLBACK(startup_toggled), button);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
	}
	gtk_widget_show_all(menu);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(button), menu);
	gtk_widget_set_size_request(button, 240, -1);
	startup_label(button);
	row(page, "Open at login", button);
	g_list_free_full(all, g_object_unref);
	g_free(text);
}

/* An entry's command without its field codes ("micro %F"), in foot: GIO knows no terminal
 * of ours for an entry with Terminal=true. Free the result. */
static char *terminal_command(const char *exec)
{
	GString *out = g_string_new("foot ");
	for (const char *c = exec; *c; c++) {
		if (*c == '%' && c[1])
			c++;
		else
			g_string_append_c(out, *c);
	}
	return g_string_free(out, FALSE);
}

/* "vola-settings --startup": every application of the file is opened; no window of ours. */
static int startup_run(void)
{
	char *text = startup_list();
	GList *all = g_app_info_get_all();
	for (GList *l = all; l; l = l->next) {
		if (!g_app_info_get_id(l->data) || !list_has(text, g_app_info_get_id(l->data)))
			continue;
		if (G_IS_DESKTOP_APP_INFO(l->data) && g_desktop_app_info_get_boolean(l->data, "Terminal") && g_app_info_get_commandline(l->data)) {
			char *command = terminal_command(g_app_info_get_commandline(l->data));
			g_spawn_command_line_async(command, NULL);
			g_free(command);
		} else {
			g_app_info_launch(l->data, NULL, NULL, NULL);
		}
	}
	g_list_free_full(all, g_object_unref);
	g_free(text);
	return 0;
}

/* What a page has besides the settings in opts[]. */
static void add_extras(GtkWidget *page, const char *name)
{
	if (!strcmp(name, DESK)) {
		add_browser(page);
		add_startup(page);
	}
	if (!strcmp(name, BAR) && g_file_test(ZONES "/Europe", G_FILE_TEST_IS_DIR)) /* the package tzdata */
		add_zone(page);
	if (!strcmp(name, LOCK) && g_file_test("/usr/local/sbin/autologin", G_FILE_TEST_EXISTS)) {
		GtkWidget *sw = gtk_switch_new();
		gtk_switch_set_active(GTK_SWITCH(sw), login_is_on());
		g_signal_connect(sw, "state-set", G_CALLBACK(login_switched), NULL);
		row(page, "Log in automatically", sw);
	}
	if (!strcmp(name, "Displays")) {
		char *line = output_of("brightnessctl -m");
		int percent = parse_brightness(line);
		if (percent >= 0) /* only where there is a backlight */
			add_scale(page, "Brightness", percent, 5, "brightnessctl -q set %d%%");
		g_free(line);
		add_displays(page);
	} else if (!strcmp(name, "Sound")) {
		char *line = output_of("wpctl get-volume @DEFAULT_AUDIO_SINK@");
		bool muted = false;
		int level = parse_volume(line, &muted);
		g_free(line);
		if (level >= 0) {
			GtkWidget *sw = gtk_switch_new();
			add_scale(page, "Volume", level, 0, "wpctl set-volume @DEFAULT_AUDIO_SINK@ %d%%; pkill -USR1 -x vola-bar");
			gtk_switch_set_active(GTK_SWITCH(sw), muted);
			g_signal_connect(sw, "state-set", G_CALLBACK(mute_changed), NULL);
			row(page, "Mute", sw);
		}
		add_button(page, "Output, input and microphone", "Devices…", "vola-bar --show sound-menu");
	} else if (!strcmp(name, "Network")) {
		add_button(page, "Wi-Fi networks", "Wi-Fi…", "vola-bar --show wifi-menu");
		add_button(page, "Bluetooth devices", "Bluetooth…", "vola-bar --show bt-menu");
	} else if (!strcmp(name, "About")) {
		add_about(page, "Desktop", output_of("echo \"Vola $(cat /etc/vola-release 2>/dev/null)\""));
		add_about(page, "System", output_of(". /etc/os-release && echo \"$PRETTY_NAME\""));
		add_about(page, "Kernel", output_of("uname -r"));
		add_about(page, "Processor", output_of("awk -F': ' '/^model name/ { print $2; exit }' /proc/cpuinfo"));
		add_about(page, "Memory", output_of("awk '/^MemTotal/ { printf \"%.1f GB\\n\", $2 / 1048576 }' /proc/meminfo"));
		add_about(page, "Disk, free", output_of("df -h / | awk 'NR == 2 { print $4 \" of \" $2 }'"));
		add_button(page, "Updates", "Look for updates…", "vola-update");
		/* -U: with an old list of packages there is nothing to upgrade. */
		add_button(page, "Alpine's packages", "Upgrade…",
			"foot sh -c 'doas apk upgrade -U; echo; echo \"Press Enter to close.\"; read -r _'");
	}
}

/* --- self-check ------------------------------------------------------------------ */

static int self_test(void)
{
	char *tmp = g_dir_make_tmp("vola-settings-XXXXXX", NULL), *v, *path;
	g_assert_nonnull(tmp);
	g_setenv("XDG_CONFIG_HOME", tmp, TRUE);
	v = get_value("accent", "blue");
	g_assert_cmpstr(v, ==, "blue");
	g_free(v);
	set_value("accent", "green", "blue");
	v = get_value("accent", "blue");
	g_assert_cmpstr(v, ==, "green");
	g_free(v);
	path = conf_path("accent");
	set_value("accent", "blue", "blue"); /* the default is no file */
	g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
	g_free(path);
	struct output two[2];
	g_assert_cmpint(parse_outputs("eDP-1 \"A panel\"\n  Enabled: yes\n  Modes:\n    1920x1080 px, 60.000000 Hz (preferred, current)\n"
		"    1920x1080 px, 48.000000 Hz\n    1280x720 px, 59.900000 Hz\n    1280x720 px, 60.000000 Hz\n  Position: 0,0\n"
		"  Scale: 1.500000\nHDMI-A-1 \"B\"\n  Enabled: no\n  Modes:\n    800x600 px, 60.317001 Hz\n", two, 2), ==, 2);
	g_assert_cmpint(two[0].count, ==, 2);
	g_assert_cmpstr(two[0].rate[1], ==, "60.000000"); /* the fastest of a size */
	v = outputs_file(two, 2, "--output DP-3 --off\n--output eDP-1 --off\n");
	g_assert_cmpstr(v, ==, "--output DP-3 --off\n--output eDP-1 --on --mode 1920x1080@60.000000Hz --pos 0,0 --scale 1.5\n--output HDMI-A-1 --off\n");
	g_free(v);
	const struct opt *dark = NULL, *tap = NULL;
	for (size_t i = 0; i < G_N_ELEMENTS(opts); i++) {
		if (!strcmp(opts[i].file, "mode"))
			dark = &opts[i];
		if (!strcmp(opts[i].file, "tap"))
			tap = &opts[i];
		/* every page named in opts[] exists, and every choice list holds its default */
		bool known = false;
		for (size_t p = 0; p < G_N_ELEMENTS(pages); p++)
			known |= !strcmp(pages[p], opts[i].page);
		g_assert_true(known);
		if (opts[i].kind == CHOICE && opts[i].choices) {
			char *needle = g_strdup_printf("\t%s\n", opts[i].def), *hay = g_strconcat(opts[i].choices, "\n", NULL);
			g_assert_nonnull(strstr(hay, needle));
			g_free(needle);
			g_free(hay);
		}
	}
	g_assert_true(dark && tap && !flag_get(dark) && flag_get(tap));
	flag_set(dark, true);
	flag_set(tap, false);
	v = get_value("mode", "light");
	g_assert_cmpstr(v, ==, "dark");
	g_free(v);
	v = get_value("tap", "yes");
	g_assert_cmpstr(v, ==, "no");
	g_free(v);
	g_assert_true(flag_get(dark) && !flag_get(tap));
	flag_set(dark, false);
	flag_set(tap, true);
	g_assert_true(!flag_get(dark) && flag_get(tap));
	v = list_toggle("a.desktop\nb.desktop\n", "c.desktop");
	g_assert_cmpstr(v, ==, "a.desktop\nb.desktop\nc.desktop\n");
	g_assert_true(list_has(v, "b.desktop") && !list_has(v, "b"));
	g_free(v);
	v = list_toggle("a.desktop\nb.desktop\n", "a.desktop");
	g_assert_cmpstr(v, ==, "b.desktop\n");
	g_free(v);
	v = terminal_command("micro %F");
	g_assert_cmpstr(v, ==, "foot micro ");
	g_free(v);
	v = list_toggle("", "a.desktop");
	g_assert_cmpstr(v, ==, "a.desktop\n");
	g_free(v);
	bool muted = false;
	g_assert_cmpint(parse_volume("Volume: 0.40", &muted), ==, 40);
	g_assert_false(muted);
	g_assert_cmpint(parse_volume("Volume: 1.00 [MUTED]", &muted), ==, 100);
	g_assert_true(muted);
	g_assert_cmpint(parse_volume("no sink", &muted), ==, -1);
	g_assert_cmpint(parse_brightness("intel_backlight,backlight,4800,50%,9600"), ==, 50);
	g_assert_cmpint(parse_brightness(NULL), ==, -1);
	path = g_build_filename(tmp, "vola", NULL);
	g_rmdir(path);
	g_rmdir(tmp);
	g_free(path);
	g_free(tmp);
	puts("vola-settings: self-test passed");
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--test"))
		return self_test();
	if (argc > 1 && !strcmp(argv[1], "--startup"))
		return startup_run();
	gtk_init(&argc, &argv);

	GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	GtkWidget *stack = gtk_stack_new(), *sidebar = gtk_stack_sidebar_new();
	gtk_window_set_title(GTK_WINDOW(window), "Settings");
	gtk_window_set_default_size(GTK_WINDOW(window), 720, 480);
	gtk_window_set_icon_name(GTK_WINDOW(window), "vola-settings");
	g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
	gtk_stack_sidebar_set_stack(GTK_STACK_SIDEBAR(sidebar), GTK_STACK(stack));
	gtk_widget_set_size_request(sidebar, 190, -1);
	gtk_box_pack_start(GTK_BOX(box), sidebar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), stack, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(window), box);

	for (size_t p = 0; p < G_N_ELEMENTS(pages); p++) {
		/* The page's name, then its settings as the lines of one card. */
		GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		GtkWidget *name = gtk_label_new(pages[p]);
		gtk_widget_set_halign(name, GTK_ALIGN_START);
		gtk_style_context_add_class(gtk_widget_get_style_context(name), "vs-title");
		gtk_style_context_add_class(gtk_widget_get_style_context(page), "vs-card");
		gtk_container_set_border_width(GTK_CONTAINER(outer), 24);
		gtk_box_pack_start(GTK_BOX(outer), name, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(outer), page, FALSE, FALSE, 0);
		bool facts = !strcmp(pages[p], "About"); /* its facts come before its switch */
		if (facts)
			add_extras(page, pages[p]);
		for (size_t i = 0; i < G_N_ELEMENTS(opts); i++)
			if (!strcmp(opts[i].page, pages[p]))
				add_option(page, &opts[i]);
		if (!facts)
			add_extras(page, pages[p]);
		gtk_stack_add_titled(GTK_STACK(stack), outer, pages[p], pages[p]);
	}
	gtk_widget_show_all(window);
	if (argc > 1)
		for (size_t p = 0; p < G_N_ELEMENTS(pages); p++)
			if (!g_ascii_strncasecmp(pages[p], argv[1], strlen(argv[1]))) {
				gtk_stack_set_visible_child_name(GTK_STACK(stack), pages[p]);
				break;
			}
	gtk_main();
	return 0;
}
