/* vola-files: the file manager. One window per process, GTK 3; it runs only while it is open.
 *
 * Laid out like the macOS Finder: a toolbar (back, forward, icons or list, search), a
 * sidebar (Favourites, Locations), the folder as icons or as a list with columns, and a
 * path bar at the bottom. The folder's name is the window's title. It has no menu bar of its
 * own: the menus (File, Edit, View, Go) are published on D-Bus (dbusmenu) and shown by
 * the bar at the top of the screen (src/vola-bar.c), which vola-wm tells where to find
 * them (the appmenu protocol).
 *
 * usage: vola-files [FOLDER]    vola-files --test
 *        vola-files --desktop icons PIXELS FOLDER | open FILE... | rename FILE | trash FILE... | folder FOLDER |
 *                             drop FOLDER FILE... | paste FOLDER | look FILE | info FILE | compress FILE...
 *        vola-files --unpack ARCHIVE
 *
 * --desktop is for the bar, which shows ~/Desktop on the background and has no code that
 * deletes, renames or overwrites: each verb does what the same line of this window's menus
 * does, without the window, and leaves.
 * "icons" prints a line "d or f, tab, name, tab, picture" for each file of the folder, the
 * pictures (square PNG files) in ~/.cache/vola/desktop.
 *
 * Files are copied and moved in a thread, never over an existing file without asking;
 * "Move to Trash" is the only way to delete outside the Trash. */
#include <gtk/gtk.h>
#include <gio/gdesktopappinfo.h>
#include <gdk/gdkwayland.h>
#include <glib/gstdio.h>
#include <libdbusmenu-glib/dbusmenu-glib.h>
#include <errno.h>
#include <string.h>

#include "appmenu.h"

enum { COL_ICON, COL_NAME, COL_FILE, COL_DIR, COL_KEY, COL_SMALL, COL_SIZE, COL_TIME, COL_KIND, COL_LABEL, NCOLS };
enum { ICON_PX = 64, SMALL_PX = 20 }; /* in the icon view, in the list */
enum { LABEL_W = 100 }; /* the room for a name under its icon; columns are 30 pixels more apart */

static GtkWidget *window, *view, *list, *views, *side, *pathbar, *status, *search, *back_button, *forward_button, *heading;
static gboolean as_list; /* the list is in use, not the icons; kept in ~/.config/vola/filesview */
static GtkListStore *store;
static GtkTreeModel *shown; /* store, filtered by the search field */
static GFile *dir;
static GList *back, *forward; /* GFile */
static gboolean hidden, busy;
static GCancellable *loading;
static GFileMonitor *dir_monitor, *media_monitor;
static guint reload_timer;
static GHashTable *icons; /* icon name to pixbuf */
static DbusmenuMenuitem *hidden_item;

/* --- files: the part that can lose data ------------------------------------- */

static gboolean is_dir(GFile *f)
{
	return g_file_query_file_type(f, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL) == G_FILE_TYPE_DIRECTORY;
}

/* f is parent, or somewhere under it. */
static gboolean inside(GFile *f, GFile *parent)
{
	return g_file_equal(f, parent) || g_file_has_prefix(f, parent);
}

/* Delete a file, or a folder with all that is in it. Links are deleted, not followed. */
static gboolean delete_tree(GFile *f, GError **error)
{
	if (is_dir(f)) {
		GFileEnumerator *e = g_file_enumerate_children(f, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, error);
		if (!e)
			return FALSE;
		GFile *child;
		gboolean ok = TRUE;
		while (ok && (ok = g_file_enumerator_iterate(e, NULL, &child, NULL, error)) && child)
			ok = delete_tree(child, error);
		g_object_unref(e);
		if (!ok)
			return FALSE;
	}
	return g_file_delete(f, NULL, error);
}

/* Copy a file, or a folder with all that is in it. Only a file may replace one that is there. */
static gboolean copy_tree(GFile *src, GFile *dest, gboolean replace, GError **error)
{
	if (!is_dir(src))
		return g_file_copy(src, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS | (replace ? G_FILE_COPY_OVERWRITE : 0),
			NULL, NULL, NULL, error);
	if (!g_file_make_directory(dest, NULL, error))
		return FALSE;
	GFileEnumerator *e = g_file_enumerate_children(src, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, error);
	if (!e)
		return FALSE;
	GFileInfo *info;
	GFile *child;
	gboolean ok = TRUE;
	while (ok && (ok = g_file_enumerator_iterate(e, &info, &child, NULL, error)) && child) {
		GFile *to = g_file_get_child(dest, g_file_info_get_name(info));
		ok = copy_tree(child, to, FALSE, error);
		g_object_unref(to);
	}
	g_object_unref(e);
	return ok;
}

/* Move; a folder that goes to another disk is copied, and deleted only after the copy is whole. */
static gboolean move_tree(GFile *src, GFile *dest, gboolean replace, GError **error)
{
	GError *e = NULL;
	if (g_file_move(src, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS | (replace ? G_FILE_COPY_OVERWRITE : 0), NULL, NULL, NULL, &e))
		return TRUE;
	if (!g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WOULD_RECURSE)) {
		g_propagate_error(error, e);
		return FALSE;
	}
	g_error_free(e);
	return copy_tree(src, dest, FALSE, error) && delete_tree(src, error);
}

/* "notes.txt" gives "notes copy.txt", then "notes copy 2.txt": the first that is free in folder. */
static GFile *copy_name(GFile *folder, const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot || dot == name)
		dot = name + strlen(name);
	for (int i = 1;; i++) {
		char *number = i > 1 ? g_strdup_printf(" %d", i) : g_strdup("");
		char *try = g_strdup_printf("%.*s copy%s%s", (int)(dot - name), name, number, dot);
		GFile *f = g_file_get_child(folder, try);
		g_free(number);
		g_free(try);
		if (!g_file_query_exists(f, NULL))
			return f;
		g_object_unref(f);
	}
}

/* The clipboard's text as the GTK file managers write it: "copy" or "cut", then one URI
 * a line. Returns the files; *cut says which it was. */
static GList *clip_parse(const char *text, gboolean *cut)
{
	GList *files = NULL;
	char **lines = g_strsplit(text ? text : "", "\n", -1);
	*cut = lines[0] && !strcmp(lines[0], "cut");
	if (lines[0] && (*cut || !strcmp(lines[0], "copy")))
		for (int i = 1; lines[i]; i++)
			if (g_str_has_prefix(lines[i], "file://"))
				files = g_list_append(files, g_file_new_for_uri(g_strstrip(lines[i])));
	g_strfreev(lines);
	return files;
}

/* --- dialogs ---------------------------------------------------------------- */

static void tell(const char *what, const char *detail)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", what);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

/* A question with up to two answers beside Cancel. Returns 1, 2, or 0 for Cancel. */
static int ask(const char *what, const char *detail, const char *one, const char *two)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", what);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", 0);
	if (two)
		gtk_dialog_add_button(GTK_DIALOG(d), two, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(gtk_dialog_add_button(GTK_DIALOG(d), one, 1)), "suggested-action");
	int answer = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	return answer == 1 || answer == 2 ? answer : 0;
}

/* Ask for a name. NULL if cancelled or empty; free the result. */
static char *prompt(const char *what, const char *ok, const char *initial)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(what, GTK_WINDOW(window), GTK_DIALOG_MODAL,
		"Cancel", GTK_RESPONSE_CANCEL, ok, GTK_RESPONSE_OK, NULL);
	GtkWidget *entry = gtk_entry_new(), *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_entry_set_text(GTK_ENTRY(entry), initial);
	gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(entry), 36);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	gtk_container_add(GTK_CONTAINER(box), entry);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	gtk_widget_show_all(d);
	char *name = NULL;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK && gtk_entry_get_text(GTK_ENTRY(entry))[0])
		name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
	gtk_widget_destroy(d);
	if (name && strchr(name, '/')) {
		tell("A name cannot have a slash in it.", NULL);
		g_clear_pointer(&name, g_free);
	}
	return name;
}

/* --- the folder ------------------------------------------------------------- */

static GFile *home_dir(void) { return g_file_new_for_path(g_get_home_dir()); }
static GFile *trash_dir(void)
{
	char *path = g_build_filename(g_get_user_data_dir(), "Trash", "files", NULL);
	GFile *f = g_file_new_for_path(path);
	g_free(path);
	return f;
}
static gboolean in_trash(void)
{
	GFile *t = trash_dir();
	gboolean in = inside(dir, t);
	g_object_unref(t);
	return in;
}

static GdkPixbuf *icon_named(GIcon *icon, int px)
{
	char *name = g_icon_to_string(icon), *key = name ? g_strdup_printf("%d %s", px, name) : NULL;
	g_free(name);
	GdkPixbuf *pix = key ? g_hash_table_lookup(icons, key) : NULL;
	if (!pix && px != ICON_PX) {
		/* The small one is the large one scaled down: at 20 pixels the theme has only line drawings. */
		GdkPixbuf *big = icon_named(icon, ICON_PX);
		pix = big ? gdk_pixbuf_scale_simple(big, px, px, GDK_INTERP_BILINEAR) : NULL;
		if (pix && key)
			g_hash_table_insert(icons, g_strdup(key), pix);
	} else if (!pix) {
		GtkIconTheme *theme = gtk_icon_theme_get_default();
		GtkIconInfo *info = gtk_icon_theme_lookup_by_gicon(theme, icon, px, GTK_ICON_LOOKUP_FORCE_SIZE);
		pix = info ? gtk_icon_info_load_icon(info, NULL) : NULL;
		if (info)
			g_object_unref(info);
		if (!pix)
			pix = gtk_icon_theme_load_icon(theme, "text-x-generic", px, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
		if (pix && key)
			g_hash_table_insert(icons, g_strdup(key), pix);
	}
	g_free(key);
	return pix;
}

/* The icon of a file's kind; a picture gets its own after the folder is read (thumbs_run). */
static GIcon *icon_of(GFileInfo *info, gboolean folder)
{
	static const char *const special[][2] = {
		{"Documents", "folder-documents"}, {"Downloads", "folder-download"}, {"Pictures", "folder-pictures"},
		{"Music", "folder-music"}, {"Videos", "folder-videos"}, {"Desktop", "user-desktop"},
	};
	GIcon *icon = NULL;
	if (folder) {
		const char *names[3] = {"folder", "folder", NULL};
		for (gsize i = 0; i < G_N_ELEMENTS(special); i++)
			if (!strcmp(g_file_info_get_name(info), special[i][0]))
				names[0] = special[i][1];
		icon = g_themed_icon_new_from_names((char **)names, -1);
	} else {
		const char *type = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
		icon = type ? g_content_type_get_icon(type) : g_themed_icon_new("text-x-generic");
	}
	return icon;
}

/* The view in use: the icons or the list. Both show the same rows. */
/* For a name under an icon: a word broken at the line's end gets no hyphen, which is not in the name. */
static PangoAttrList *plain_breaks(void)
{
	PangoAttrList *list = pango_attr_list_new();
	pango_attr_list_insert(list, pango_attr_insert_hyphens_new(FALSE));
	return list;
}

/* A name as the icon view shows it: two lines at most, with the middle left out. */
static char *two_lines(const char *name)
{
	static PangoLayout *l;
	if (!l) {
		l = gtk_widget_create_pango_layout(view, NULL);
		pango_layout_set_width(l, LABEL_W * PANGO_SCALE);
		pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
		PangoAttrList *attrs = plain_breaks();
		pango_layout_set_attributes(l, attrs);
		pango_attr_list_unref(attrs);
	}
	pango_layout_set_text(l, name, -1);
	if (pango_layout_get_line_count(l) <= 2)
		return g_strdup(name);
	glong n = g_utf8_strlen(name, -1), lo = 0, hi = n - 1;
	char *best = NULL;
	while (lo <= hi) { /* the most characters that still fit */
		glong keep = (lo + hi) / 2, head = (keep + 1) / 2;
		char *a = g_utf8_substring(name, 0, head), *b = g_utf8_substring(name, n - (keep - head), n);
		char *cut = g_strconcat(a, "\u2026", b, NULL);
		g_free(a);
		g_free(b);
		pango_layout_set_text(l, cut, -1);
		if (pango_layout_get_line_count(l) <= 2) {
			g_free(best);
			best = cut;
			lo = keep + 1;
		} else {
			g_free(cut);
			hi = keep - 1;
		}
	}
	return best ? best : g_strdup(name);
}

static GtkWidget *current(void) { return as_list ? list : view; }
/* The chosen rows as paths in "shown"; free with g_list_free_full(, (GDestroyNotify)gtk_tree_path_free). */
static GList *selected(void)
{
	if (as_list)
		return gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(list)), NULL);
	return gtk_icon_view_get_selected_items(GTK_ICON_VIEW(view));
}
static void select_all(gboolean all)
{
	GtkTreeSelection *rows = gtk_tree_view_get_selection(GTK_TREE_VIEW(list));
	if (as_list && all)
		gtk_tree_selection_select_all(rows);
	else if (as_list)
		gtk_tree_selection_unselect_all(rows);
	else if (all)
		gtk_icon_view_select_all(GTK_ICON_VIEW(view));
	else
		gtk_icon_view_unselect_all(GTK_ICON_VIEW(view));
}

static void update_status(void)
{
	if (busy)
		return;
	int all = gtk_tree_model_iter_n_children(shown, NULL);
	GList *sel = selected();
	int chosen = (int)g_list_length(sel);
	g_list_free_full(sel, (GDestroyNotify)gtk_tree_path_free);
	char *text = chosen ? g_strdup_printf("%d of %d selected", chosen, all) : g_strdup_printf(all == 1 ? "%d item" : "%d items", all);
	gtk_label_set_text(GTK_LABEL(status), text);
	g_free(text);
}

/* A picture shows itself, not the icon of its kind: scaled in a thread once the folder is
 * read, so a folder of photographs opens as fast as any other and fills in after.
 * shortcut: nothing is kept on disk and only the first THUMBS_MAX pictures of a folder get
 * one (about 5 MB of memory at most); keep them in ~/.cache/thumbnails when a folder of
 * photographs fills in too slowly. */
enum { THUMBS_MAX = 300 };
static GPtrArray *thumbs; /* GFile: the pictures of the folder that is being read */
struct thumb { GFile *file; GdkPixbuf *big, *small; GCancellable *stop; };
/* The scaled pictures of the open folder, by address: the folder is read again at each
 * change in it, and must not scale them all again. */
struct kept { GdkPixbuf *big, *small; gint64 time; };
static GHashTable *kept;
static void kept_free(gpointer data)
{
	struct kept *k = data;
	g_object_unref(k->big);
	g_object_unref(k->small);
	g_free(k);
}

static gboolean thumb_show(gpointer data)
{
	struct thumb *t = data;
	GtkTreeModel *m = GTK_TREE_MODEL(store);
	GtkTreeIter it;
	for (gboolean more = !g_cancellable_is_cancelled(t->stop) && gtk_tree_model_get_iter_first(m, &it); more;
		more = gtk_tree_model_iter_next(m, &it)) {
		GFile *f;
		gtk_tree_model_get(m, &it, COL_FILE, &f, -1);
		gboolean same = g_file_equal(f, t->file);
		g_object_unref(f);
		if (same) {
			struct kept *k = g_new(struct kept, 1);
			k->big = g_object_ref(t->big);
			k->small = g_object_ref(t->small);
			gtk_tree_model_get(m, &it, COL_TIME, &k->time, -1);
			g_hash_table_replace(kept, g_file_get_uri(t->file), k);
			gtk_list_store_set(store, &it, COL_ICON, t->big, COL_SMALL, t->small, -1);
			break;
		}
	}
	g_object_unref(t->file);
	g_object_unref(t->big);
	g_object_unref(t->small);
	g_object_unref(t->stop);
	g_free(t);
	return G_SOURCE_REMOVE;
}
static void thumbs_run(GTask *task, gpointer source, gpointer data, GCancellable *stop)
{
	GPtrArray *files = data;
	for (guint i = 0; i < files->len && !g_cancellable_is_cancelled(stop); i++) {
		char *path = g_file_get_path(files->pdata[i]);
		GdkPixbuf *big = path ? gdk_pixbuf_new_from_file_at_scale(path, ICON_PX, ICON_PX, TRUE, NULL) : NULL;
		g_free(path);
		if (!big)
			continue; /* a kind gdk-pixbuf cannot read keeps its icon */
		struct thumb *t = g_new(struct thumb, 1);
		int w = gdk_pixbuf_get_width(big) * SMALL_PX / ICON_PX, h = gdk_pixbuf_get_height(big) * SMALL_PX / ICON_PX;
		t->file = g_object_ref(files->pdata[i]);
		t->big = big;
		t->small = gdk_pixbuf_scale_simple(big, MAX(w, 1), MAX(h, 1), GDK_INTERP_BILINEAR);
		t->stop = g_object_ref(stop);
		g_idle_add(thumb_show, t);
	}
	g_task_return_boolean(task, TRUE);
}

static void files_ready(GObject *source, GAsyncResult *result, gpointer data)
{
	GFileEnumerator *e = G_FILE_ENUMERATOR(source);
	GError *error = NULL;
	GList *infos = g_file_enumerator_next_files_finish(e, result, &error);
	if (error || !infos) { /* the end, an error, or another folder was opened meanwhile */
		if (error && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			tell("This folder cannot be read.", error->message);
		else if (!error)
			update_status();
		if (!error && thumbs && thumbs->len) {
			GTask *task = g_task_new(NULL, loading, NULL, NULL);
			g_task_set_task_data(task, thumbs, (GDestroyNotify)g_ptr_array_unref);
			thumbs = NULL;
			g_task_run_in_thread(task, thumbs_run);
			g_object_unref(task);
		}
		g_clear_error(&error);
		g_object_unref(e);
		return;
	}
	for (GList *l = infos; l; l = l->next) {
		GFileInfo *info = l->data;
		const char *name = g_file_info_get_name(info);
		if (!hidden && (g_file_info_get_is_hidden(info) || name[0] == '.'))
			continue;
		gboolean folder = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
		GFile *f = g_file_enumerator_get_child(e, info);
		char *key = g_utf8_collate_key_for_filename(g_file_info_get_display_name(info), -1);
		const char *type = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
		char *kind = folder ? g_strdup("Folder") : type ? g_content_type_get_description(type) : g_strdup("Document");
		GDateTime *when = g_file_info_get_modification_date_time(info);
		GIcon *icon = icon_of(info, folder);
		gint64 time = when ? g_date_time_to_unix(when) : 0;
		struct kept *k = NULL;
		if (!folder && type && g_str_has_prefix(type, "image/")) {
			char *uri = g_file_get_uri(f);
			k = g_hash_table_lookup(kept, uri);
			g_free(uri);
			if (k && k->time != time)
				k = NULL; /* the picture was changed */
			if (!k && thumbs && g_hash_table_size(kept) + thumbs->len < THUMBS_MAX)
				g_ptr_array_add(thumbs, g_object_ref(f));
		}
		char *label = two_lines(g_file_info_get_display_name(info));
		gtk_list_store_insert_with_values(store, NULL, -1, COL_LABEL, label, COL_ICON, k ? k->big : icon_named(icon, ICON_PX),
			COL_SMALL, k ? k->small : icon_named(icon, SMALL_PX),
			COL_NAME, g_file_info_get_display_name(info), COL_FILE, f, COL_DIR, folder, COL_KEY, key,
			COL_SIZE, folder ? (guint64)0 : (guint64)g_file_info_get_size(info),
			COL_TIME, time, COL_KIND, kind, -1);
		g_free(label);
		if (when)
			g_date_time_unref(when);
		g_object_unref(icon);
		g_free(kind);
		g_free(key);
		g_object_unref(f);
	}
	g_list_free_full(infos, g_object_unref);
	g_file_enumerator_next_files_async(e, 200, G_PRIORITY_DEFAULT, loading, files_ready, NULL);
}

static void enumerate_ready(GObject *source, GAsyncResult *result, gpointer data)
{
	GError *error = NULL;
	GFileEnumerator *e = g_file_enumerate_children_finish(G_FILE(source), result, &error);
	if (!e) {
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			tell("This folder cannot be opened.", error->message);
		g_clear_error(&error);
		return;
	}
	g_file_enumerator_next_files_async(e, 200, G_PRIORITY_DEFAULT, loading, files_ready, NULL);
}

/* Read the folder again. Reading does not block the window: a slow disk fills it bit by bit. */
static void load(void)
{
	if (loading) {
		g_cancellable_cancel(loading);
		g_object_unref(loading);
	}
	loading = g_cancellable_new();
	if (thumbs)
		g_ptr_array_unref(thumbs);
	thumbs = g_ptr_array_new_with_free_func(g_object_unref);
	gtk_list_store_clear(store);
	g_file_enumerate_children_async(dir,
		"standard::name,standard::display-name,standard::type,standard::is-hidden,standard::fast-content-type,"
		"standard::size,time::modified",
		G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT, loading, enumerate_ready, NULL);
}

static gboolean reload_now(gpointer data)
{
	reload_timer = 0;
	if (!busy)
		load();
	return G_SOURCE_REMOVE;
}
/* Something changed in the folder, here or in another program: read it again, once. */
static void reload_soon(void)
{
	if (!reload_timer)
		reload_timer = g_timeout_add(300, reload_now, NULL);
}
/* Only what changes the list: a file that is being written (a download) must not
 * clear the selection again and again. */
static void on_dir_changed(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent event, gpointer data)
{
	if (event == G_FILE_MONITOR_EVENT_CREATED || event == G_FILE_MONITOR_EVENT_DELETED ||
			event == G_FILE_MONITOR_EVENT_RENAMED || event == G_FILE_MONITOR_EVENT_MOVED_IN ||
			event == G_FILE_MONITOR_EVENT_MOVED_OUT)
		reload_soon();
}

static void go(GFile *to, gboolean remember);
static void on_crumb(GtkButton *b, gpointer data)
{
	GFile *f = g_object_get_data(G_OBJECT(b), "file");
	if (!g_file_equal(f, dir))
		go(f, TRUE);
}
/* The path bar at the bottom: a button for each folder from Home, the Trash or the
 * Computer down to this one. */
static void crumbs(void)
{
	GList *old = gtk_container_get_children(GTK_CONTAINER(pathbar)), *parts = NULL;
	for (GList *l = old; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(old);
	GFile *home = home_dir(), *trash = trash_dir();
	for (GFile *f = g_object_ref(dir); f;) {
		parts = g_list_prepend(parts, f);
		f = g_file_equal(f, home) || g_file_equal(f, trash) ? NULL : g_file_get_parent(f);
	}
	for (GList *l = parts; l; l = l->next) {
		GFile *f = l->data;
		char *base = g_file_get_basename(f);
		const char *label = g_file_equal(f, home) ? "Home" : g_file_equal(f, trash) ? "Trash" : !strcmp(base, "/") ? "Computer" : base;
		GtkWidget *b = gtk_button_new_with_label(label);
		gtk_widget_set_focus_on_click(b, FALSE);
		g_object_set_data_full(G_OBJECT(b), "file", f, g_object_unref);
		g_signal_connect(b, "clicked", G_CALLBACK(on_crumb), NULL);
		if (l != parts) {
			GtkWidget *sep = gtk_label_new("\u203a");
			gtk_style_context_add_class(gtk_widget_get_style_context(sep), "vf-sep");
			gtk_box_pack_start(GTK_BOX(pathbar), sep, FALSE, FALSE, 0);
		}
		gtk_box_pack_start(GTK_BOX(pathbar), b, FALSE, FALSE, 0);
		g_free(base);
	}
	g_list_free(parts);
	g_object_unref(home);
	g_object_unref(trash);
	gtk_widget_show_all(pathbar);
}

static void go(GFile *to, gboolean remember)
{
	if (!is_dir(to)) {
		char *path = g_file_get_path(to);
		tell("This folder cannot be opened.", path);
		g_free(path);
		return;
	}
	if (dir && remember) {
		back = g_list_prepend(back, g_object_ref(dir));
		g_list_free_full(g_steal_pointer(&forward), g_object_unref);
	}
	g_set_object(&dir, to);
	g_hash_table_remove_all(kept);
	GFile *home = home_dir(), *trash = trash_dir();
	char *name = g_file_get_basename(dir), *path = g_file_get_path(dir);
	const char *shown_name = g_file_equal(dir, trash) ? "Trash" : g_file_equal(dir, home) ? "Home" : !strcmp(name, "/") ? "Computer" : name;
	gtk_window_set_title(GTK_WINDOW(window), shown_name);
	gtk_label_set_text(GTK_LABEL(heading), shown_name);
	gtk_widget_set_tooltip_text(pathbar, path);
	crumbs();
	gtk_widget_set_sensitive(back_button, back != NULL);
	gtk_widget_set_sensitive(forward_button, forward != NULL);
	gtk_entry_set_text(GTK_ENTRY(search), "");

	/* The sidebar marks the place if it is one of its own. */
	gtk_list_box_unselect_all(GTK_LIST_BOX(side));
	GList *rows = gtk_container_get_children(GTK_CONTAINER(side));
	for (GList *l = rows; l; l = l->next) {
		GFile *f = g_object_get_data(l->data, "file");
		if (f && g_file_equal(f, dir))
			gtk_list_box_select_row(GTK_LIST_BOX(side), l->data);
	}
	g_list_free(rows);

	g_clear_object(&dir_monitor);
	dir_monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (dir_monitor)
		g_signal_connect(dir_monitor, "changed", G_CALLBACK(on_dir_changed), NULL);
	g_object_unref(home);
	g_object_unref(trash);
	g_free(name);
	g_free(path);
	load();
}

/* The files chosen in the window; free with g_list_free_full(, g_object_unref). */
static GList *given; /* --desktop: the files of the command line stand for the chosen rows */
static GList *chosen(void)
{
	if (given)
		return g_list_copy_deep(given, (GCopyFunc)g_object_ref, NULL);
	GList *files = NULL, *sel = selected();
	for (GList *l = sel; l; l = l->next) {
		GtkTreeIter it;
		GFile *f;
		if (!gtk_tree_model_get_iter(shown, &it, l->data))
			continue;
		gtk_tree_model_get(shown, &it, COL_FILE, &f, -1);
		files = g_list_prepend(files, f);
	}
	g_list_free_full(sel, (GDestroyNotify)gtk_tree_path_free);
	return files;
}

/* --- copy, move, trash ------------------------------------------------------ */

/* Without a dest the job deletes src for good; replace then says "and make the folder
 * again, empty", which is how the Trash is emptied. */
struct job { GFile *src, *dest; gboolean replace; };
struct batch { GArray *jobs; gboolean move; char *error; };

static gboolean job_run(struct batch *b, struct job *j, GError **error)
{
	if (j->dest)
		return (b->move ? move_tree : copy_tree)(j->src, j->dest, j->replace, error);
	if (!j->replace)
		return delete_tree(j->src, error);
	if (g_file_query_exists(j->src, NULL) && !delete_tree(j->src, error))
		return FALSE;
	g_mkdir_with_parents(g_file_peek_path(j->src), 0700);
	return TRUE;
}

static void batch_run(GTask *task, gpointer source, gpointer data, GCancellable *c)
{
	struct batch *b = data;
	for (guint i = 0; i < b->jobs->len && !b->error; i++) {
		struct job *j = &g_array_index(b->jobs, struct job, i);
		GError *error = NULL;
		if (!job_run(b, j, &error)) {
			char *name = g_file_get_basename(j->src);
			b->error = g_strdup_printf("%s: %s", name, error->message);
			g_free(name);
			g_clear_error(&error);
		}
	}
	g_task_return_boolean(task, TRUE);
}

static void batch_done(GObject *source, GAsyncResult *result, gpointer data)
{
	struct batch *b = data;
	gboolean deleted = b->jobs->len && !g_array_index(b->jobs, struct job, 0).dest;
	busy = FALSE;
	if (b->error)
		tell(deleted ? "Not everything could be deleted." : b->move ? "Not everything could be moved." : "Not everything could be copied.", b->error);
	for (guint i = 0; i < b->jobs->len; i++) {
		g_object_unref(g_array_index(b->jobs, struct job, i).src);
		g_clear_object(&g_array_index(b->jobs, struct job, i).dest);
	}
	g_array_free(b->jobs, TRUE);
	g_free(b->error);
	g_free(b);
	load();
}

/* Do the jobs on a thread of their own, so the window goes on answering; none: nothing. */
static void batch_start(struct batch *b, const char *doing)
{
	if (!b->jobs->len) {
		g_array_free(b->jobs, TRUE);
		g_free(b);
		return;
	}
	busy = TRUE;
	gtk_label_set_text(GTK_LABEL(status), doing);
	GTask *task = g_task_new(NULL, NULL, batch_done, b);
	g_task_set_task_data(task, b, NULL);
	g_task_run_in_thread(task, batch_run);
	g_object_unref(task);
}

/* Copy or move files into the open folder. What is already there is asked about first,
 * here, so the thread that does the work never has to decide. Takes the list. */
static void transfer(GList *files, gboolean move)
{
	struct batch *b = g_new0(struct batch, 1);
	b->jobs = g_array_new(FALSE, FALSE, sizeof(struct job));
	b->move = move;
	gboolean cancelled = busy;
	for (GList *l = files; l && !cancelled; l = l->next) {
		GFile *src = l->data, *parent = g_file_get_parent(src);
		char *name = g_file_get_basename(src);
		struct job j = {g_object_ref(src), g_file_get_child(dir, name), FALSE};
		gboolean skip = FALSE;
		if (inside(dir, src) && is_dir(src)) {
			tell("A folder cannot go into itself.", name);
			skip = TRUE;
		} else if (parent && g_file_equal(parent, dir)) { /* pasted where it came from */
			skip = move;
			if (!move)
				g_set_object(&j.dest, copy_name(dir, name)), g_object_unref(j.dest);
		} else if (g_file_query_exists(j.dest, NULL)) {
			gboolean files_both = !is_dir(src) && !is_dir(j.dest);
			char *what = g_strdup_printf("\"%s\" is already in this folder.", name);
			int answer = ask(what, files_both ? "Replacing it loses the one that is here." : "A folder is not replaced; it can only be skipped.",
				"Skip", files_both ? "Replace" : NULL);
			g_free(what);
			cancelled = answer == 0;
			skip = answer == 1;
			j.replace = answer == 2;
		}
		if (skip || cancelled) {
			g_object_unref(j.src);
			g_object_unref(j.dest);
		} else {
			g_array_append_val(b->jobs, j);
		}
		g_clear_object(&parent);
		g_free(name);
	}
	g_list_free_full(files, g_object_unref);
	if (cancelled)
		g_array_set_size(b->jobs, 0); /* shortcut: the refs of a cancelled batch are let go by exit; rare and small */
	batch_start(b, move ? "Moving…" : "Copying…");
}

static char *clip_text; /* what this window put on the clipboard */

static void clip_get(GtkClipboard *c, GtkSelectionData *data, guint info, gpointer user)
{
	if (info == 0) {
		gtk_selection_data_set(data, gtk_selection_data_get_target(data), 8, (const guchar *)clip_text, (int)strlen(clip_text));
	} else {
		char **lines = g_strsplit(clip_text, "\n", -1);
		gtk_selection_data_set_uris(data, lines + 1);
		g_strfreev(lines);
	}
}
static void clip_clear(GtkClipboard *c, gpointer user) {}

static void clip_put(gboolean cut)
{
	static const GtkTargetEntry targets[] = {{"x-special/gnome-copied-files", 0, 0}, {"text/uri-list", 0, 1}};
	GList *files = chosen();
	if (!files)
		return;
	GString *text = g_string_new(cut ? "cut" : "copy");
	for (GList *l = files; l; l = l->next) {
		char *uri = g_file_get_uri(l->data);
		g_string_append_printf(text, "\n%s", uri);
		g_free(uri);
	}
	g_list_free_full(files, g_object_unref);
	g_free(clip_text);
	clip_text = g_string_free(text, FALSE);
	gtk_clipboard_set_with_data(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), targets, 2, clip_get, clip_clear, NULL);
}

static void clip_received(GtkClipboard *c, GtkSelectionData *data, gpointer user)
{
	int n = gtk_selection_data_get_length(data);
	if (n <= 0)
		return;
	char *text = g_strndup((const char *)gtk_selection_data_get_data(data), (gsize)n);
	gboolean cut;
	GList *files = clip_parse(text, &cut);
	g_free(text);
	if (files)
		transfer(files, cut);
	if (cut)
		gtk_clipboard_clear(c); /* a second paste must not move them again */
}

/* --- drag and drop ---------------------------------------------------------- */

/* Files dragged out of a window go as addresses; what is dropped on a window goes into its
 * folder. As in the Finder, a drop moves within one disk and copies to another.
 * shortcut: a drop goes into the open folder only, not into a folder under the pointer
 * nor a place in the sidebar; transfer() needs a target folder for that. */
static void drag_get(GtkWidget *w, GdkDragContext *ctx, GtkSelectionData *data, guint info, guint time, gpointer user)
{
	GList *files = chosen();
	GPtrArray *uris = g_ptr_array_new_with_free_func(g_free);
	for (GList *l = files; l; l = l->next)
		g_ptr_array_add(uris, g_file_get_uri(l->data));
	g_ptr_array_add(uris, NULL);
	gtk_selection_data_set_uris(data, (char **)uris->pdata);
	g_ptr_array_unref(uris);
	g_list_free_full(files, g_object_unref);
	g_signal_stop_emission_by_name(w, "drag-data-get"); /* the view's own handler knows only rows */
}
static gboolean drag_drop(GtkWidget *w, GdkDragContext *ctx, int x, int y, guint time, gpointer user)
{
	GdkAtom target = gtk_drag_dest_find_target(w, ctx, NULL);
	if (target == GDK_NONE || busy || in_trash())
		return FALSE;
	gtk_drag_get_data(w, ctx, target, time);
	return TRUE;
}
static char *disk_of(GFile *f)
{
	GFileInfo *info = g_file_query_info(f, G_FILE_ATTRIBUTE_ID_FILESYSTEM, G_FILE_QUERY_INFO_NONE, NULL, NULL);
	char *id = info ? g_strdup(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM)) : NULL;
	g_clear_object(&info);
	return id;
}
/* The list unselects the other rows at a press on one of them, before a drag of them all
 * can start: the selection is held until the button is let go or the drag has ended. */
static gboolean list_dragged;
static gboolean hold(GtkTreeSelection *s, GtkTreeModel *m, GtkTreePath *p, gboolean now, gpointer data) { return FALSE; }
static gboolean list_press(GtkWidget *w, GdkEventButton *e, gpointer data)
{
	GtkTreeSelection *rows = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
	GtkTreePath *path = NULL;
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS && !(e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
		&& e->window == gtk_tree_view_get_bin_window(GTK_TREE_VIEW(w))
		&& gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)e->x, (int)e->y, &path, NULL, NULL, NULL)
		&& gtk_tree_selection_path_is_selected(rows, path) && gtk_tree_selection_count_selected_rows(rows) > 1) {
		list_dragged = FALSE;
		gtk_tree_selection_set_select_function(rows, hold, NULL, NULL);
	}
	if (path)
		gtk_tree_path_free(path);
	return FALSE;
}
static void list_drag_begin(GtkWidget *w, GdkDragContext *ctx, gpointer data) { list_dragged = TRUE; }
static void list_drag_end(GtkWidget *w, GdkDragContext *ctx, gpointer data)
{
	gtk_tree_selection_set_select_function(gtk_tree_view_get_selection(GTK_TREE_VIEW(w)), NULL, NULL, NULL);
}
static gboolean list_release(GtkWidget *w, GdkEventButton *e, gpointer data)
{
	GtkTreeSelection *rows = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
	GtkTreePath *path = NULL;
	if (e->button != 1 || gtk_tree_selection_get_select_function(rows) != hold)
		return FALSE;
	gtk_tree_selection_set_select_function(rows, NULL, NULL, NULL);
	if (!list_dragged && gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)e->x, (int)e->y, &path, NULL, NULL, NULL)) {
		gtk_tree_selection_unselect_all(rows); /* a plain click after all: this row alone */
		gtk_tree_selection_select_path(rows, path);
		gtk_tree_path_free(path);
	}
	return FALSE;
}
struct drop { GList *files; gboolean move; };
static gboolean drop_now(gpointer data) /* after the drag has ended: transfer() may ask */
{
	struct drop *d = data;
	transfer(d->files, d->move);
	g_free(d);
	return G_SOURCE_REMOVE;
}
static void drag_received(GtkWidget *w, GdkDragContext *ctx, int x, int y, GtkSelectionData *data, guint info, guint time, gpointer user)
{
	char **uris = gtk_selection_data_get_uris(data), *here = disk_of(dir);
	struct drop *d = g_new0(struct drop, 1);
	d->move = TRUE;
	for (char **u = uris; u && *u; u++) {
		GFile *f = g_file_new_for_uri(*u);
		char *there = g_file_is_native(f) ? disk_of(f) : NULL;
		if (there) /* a file of this computer that exists; an address of the web is none */
			d->files = g_list_append(d->files, g_object_ref(f));
		d->move &= there && here && !strcmp(there, here);
		g_free(there);
		g_object_unref(f);
	}
	g_strfreev(uris);
	g_free(here);
	gtk_drag_finish(ctx, d->files != NULL, FALSE, time); /* never "delete": a move is done here */
	if (d->files)
		g_idle_add(drop_now, d);
	else
		g_free(d);
}

/* --- a look at a file (Space) and its facts (Ctrl+I) ------------------------ */

static char *time_text(gint64 t)
{
	GDateTime *when = t ? g_date_time_new_from_unix_local(t) : NULL;
	char *text = when ? g_date_time_format(when, "%e %b %Y, %H:%M") : g_strdup("");
	if (when)
		g_date_time_unref(when);
	return text;
}

struct tally { guint64 bytes; guint items; };
/* Add up what is in a folder. A link counts as one item; it is not followed. */
static void tally_tree(GFile *f, GCancellable *stop, struct tally *t)
{
	GFileEnumerator *e = g_file_enumerate_children(f, "standard::name,standard::type,standard::size",
		G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, stop, NULL);
	for (GFileInfo *info; e && (info = g_file_enumerator_next_file(e, stop, NULL)); g_object_unref(info)) {
		t->items++;
		if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
			GFile *child = g_file_enumerator_get_child(e, info);
			tally_tree(child, stop, t);
			g_object_unref(child);
		} else {
			t->bytes += (guint64)g_file_info_get_size(info);
		}
	}
	g_clear_object(&e);
}
static void tally_run(GTask *task, gpointer source, gpointer file, GCancellable *stop)
{
	struct tally *t = g_new0(struct tally, 1);
	tally_tree(file, stop, t);
	g_task_return_pointer(task, t, g_free);
}
static void tally_done(GObject *source, GAsyncResult *result, gpointer label)
{
	struct tally *t = g_task_propagate_pointer(G_TASK(result), NULL); /* NULL: the window was closed */
	if (t) {
		char *size = g_format_size(t->bytes), *text = g_strdup_printf("%s for %u items", size, t->items);
		gtk_label_set_text(label, text);
		g_free(text);
		g_free(size);
	}
	g_free(t);
	g_object_unref(label);
}

#define FACTS "standard::display-name,standard::type,standard::content-type,standard::size,standard::icon,time::modified,owner::user,access::can-write"

/* A small window beside the main one; Esc or Space closes it. */
static gboolean side_key(GtkWidget *w, GdkEventKey *e, gpointer data)
{
	if (e->keyval != GDK_KEY_Escape && e->keyval != GDK_KEY_space)
		return FALSE;
	gtk_widget_destroy(w);
	return TRUE;
}
static GtkWidget *side_window(const char *title, GtkWidget **box)
{
	GtkWidget *w = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(w), title);
	gtk_window_set_transient_for(GTK_WINDOW(w), GTK_WINDOW(window));
	gtk_window_set_destroy_with_parent(GTK_WINDOW(w), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(w), FALSE);
	g_signal_connect(w, "key-press-event", G_CALLBACK(side_key), NULL);
	*box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_style_context_add_class(gtk_widget_get_style_context(*box), "vf-facts");
	gtk_container_add(GTK_CONTAINER(w), *box);
	return w;
}
static char *kind_of(GFileInfo *info)
{
	const char *type = g_file_info_get_content_type(info);
	if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY)
		return g_strdup("Folder");
	return type ? g_content_type_get_description(type) : g_strdup("Document");
}
static GFileInfo *facts_of_chosen(GFile **file)
{
	GList *files = chosen();
	*file = files ? g_object_ref(files->data) : NULL;
	g_list_free_full(files, g_object_unref);
	return *file ? g_file_query_info(*file, FACTS, G_FILE_QUERY_INFO_NONE, NULL, NULL) : NULL;
}

/* Space: the picture, the start of the text, or a large icon, with the main facts under it. */
static void cmd_look(void)
{
	GFile *f;
	GFileInfo *info = facts_of_chosen(&f);
	if (info) {
		gboolean folder = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
		const char *type = g_file_info_get_content_type(info);
		char *path = g_file_get_path(f);
		GtkWidget *box, *w = side_window(g_file_info_get_display_name(info), &box), *what = NULL;
		gtk_window_set_modal(GTK_WINDOW(w), TRUE);
		int pw, ph;
		if (path && type && g_str_has_prefix(type, "image/") && gdk_pixbuf_get_file_info(path, &pw, &ph)) {
			/* shortcut: read here, not in a thread; a very large picture holds the window a moment */
			GdkPixbuf *pix = pw > 720 || ph > 480 ? gdk_pixbuf_new_from_file_at_scale(path, 720, 480, TRUE, NULL)
				: gdk_pixbuf_new_from_file(path, NULL);
			if (pix) {
				what = gtk_image_new_from_pixbuf(pix);
				g_object_unref(pix);
			}
		} else if (!folder && type && g_content_type_is_a(type, "text/plain")) {
			char buf[16384];
			gsize n = 0;
			GFileInputStream *in = g_file_read(f, NULL, NULL);
			if (in && g_input_stream_read_all(G_INPUT_STREAM(in), buf, sizeof buf, &n, NULL, NULL)) {
				char *text = g_utf8_make_valid(buf, (gssize)n);
				GtkWidget *page = gtk_text_view_new();
				gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(page)), text, -1);
				gtk_text_view_set_editable(GTK_TEXT_VIEW(page), FALSE);
				gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(page), FALSE);
				gtk_text_view_set_monospace(GTK_TEXT_VIEW(page), TRUE);
				gtk_text_view_set_left_margin(GTK_TEXT_VIEW(page), 10);
				gtk_text_view_set_top_margin(GTK_TEXT_VIEW(page), 8);
				what = gtk_scrolled_window_new(NULL, NULL);
				gtk_widget_set_size_request(what, 640, 400);
				gtk_container_add(GTK_CONTAINER(what), page);
				g_free(text);
			}
			g_clear_object(&in);
		}
		if (!what) {
			what = gtk_image_new_from_gicon(g_file_info_get_icon(info), GTK_ICON_SIZE_DIALOG);
			gtk_image_set_pixel_size(GTK_IMAGE(what), 128);
		}
		GDateTime *when = g_file_info_get_modification_date_time(info);
		char *kind = kind_of(info), *size = g_format_size((guint64)g_file_info_get_size(info));
		char *date = time_text(when ? g_date_time_to_unix(when) : 0);
		char *line = folder ? g_strdup_printf("%s  ·  %s", kind, date) : g_strdup_printf("%s  ·  %s  ·  %s", kind, size, date);
		GtkWidget *facts = gtk_label_new(line);
		gtk_style_context_add_class(gtk_widget_get_style_context(facts), "dim-label");
		gtk_box_pack_start(GTK_BOX(box), what, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(box), facts, FALSE, FALSE, 0);
		gtk_widget_show_all(w);
		if (when)
			g_date_time_unref(when);
		g_free(line);
		g_free(date);
		g_free(size);
		g_free(kind);
		g_free(path);
		g_object_unref(info);
	}
	g_clear_object(&f);
}

static GtkWidget *fact(GtkWidget *grid, int row, const char *name, const char *value)
{
	GtkWidget *n = gtk_label_new(name), *v = gtk_label_new(value);
	gtk_style_context_add_class(gtk_widget_get_style_context(n), "dim-label");
	gtk_widget_set_halign(n, GTK_ALIGN_END);
	gtk_widget_set_halign(v, GTK_ALIGN_START);
	gtk_label_set_max_width_chars(GTK_LABEL(v), 44);
	gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_MIDDLE);
	gtk_grid_attach(GTK_GRID(grid), n, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, row, 1, 1);
	return v;
}
/* Ctrl+I: what the file is. A folder's size is added up in a thread, and shown when known. */
static void cmd_info(void)
{
	GFile *f;
	GFileInfo *info = facts_of_chosen(&f);
	if (info) {
		gboolean folder = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
		char *title = g_strdup_printf("%s Info", g_file_info_get_display_name(info));
		GtkWidget *box, *w = side_window(title, &box), *grid = gtk_grid_new();
		GtkWidget *icon = gtk_image_new_from_gicon(g_file_info_get_icon(info), GTK_ICON_SIZE_DIALOG);
		GtkWidget *name = gtk_label_new(NULL);
		char *bold = g_markup_printf_escaped("<b>%s</b>", g_file_info_get_display_name(info));
		gtk_label_set_markup(GTK_LABEL(name), bold);
		gtk_label_set_max_width_chars(GTK_LABEL(name), 44);
		gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
		gtk_image_set_pixel_size(GTK_IMAGE(icon), ICON_PX);
		gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
		gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
		GFile *parent = g_file_get_parent(f);
		GDateTime *when = g_file_info_get_modification_date_time(info);
		char *kind = kind_of(info), *size = g_format_size((guint64)g_file_info_get_size(info));
		char *where = parent ? g_file_get_path(parent) : g_strdup("/"), *date = time_text(when ? g_date_time_to_unix(when) : 0);
		const char *owner = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_OWNER_USER);
		fact(grid, 0, "Kind", kind);
		GtkWidget *sized = fact(grid, 1, "Size", folder ? "Calculating…" : size);
		fact(grid, 2, "Where", where);
		fact(grid, 3, "Modified", date);
		fact(grid, 4, "Owner", owner ? owner : "");
		fact(grid, 5, "Access", g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_ACCESS_CAN_WRITE) ? "You can read and write" : "You can only read");
		if (folder) {
			GCancellable *stop = g_cancellable_new();
			GTask *task = g_task_new(NULL, stop, tally_done, g_object_ref(sized));
			g_task_set_task_data(task, g_object_ref(f), g_object_unref);
			g_task_run_in_thread(task, tally_run);
			g_object_unref(task);
			g_signal_connect_swapped(w, "destroy", G_CALLBACK(g_cancellable_cancel), stop);
			g_object_set_data_full(G_OBJECT(w), "stop", stop, g_object_unref);
		}
		gtk_box_pack_start(GTK_BOX(box), icon, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), name, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);
		gtk_widget_show_all(w);
		if (when)
			g_date_time_unref(when);
		g_clear_object(&parent);
		g_free(date);
		g_free(where);
		g_free(size);
		g_free(kind);
		g_free(bold);
		g_free(title);
		g_object_unref(info);
	}
	g_clear_object(&f);
}

/* --- archives, and Open With ------------------------------------------------ */

/* The name an archive unpacks under: "photos.tar.gz" gives "photos". NULL: not an archive
 * this program unpacks. Free the result. */
static char *archive_stem(const char *name)
{
	static const char *const ends[] = {".tar.gz", ".tgz", ".tar.xz", ".txz", ".tar.bz2", ".tbz2", ".tar", ".zip", ".7z"};
	size_t n = strlen(name);
	for (gsize i = 0; i < G_N_ELEMENTS(ends); i++) {
		size_t e = strlen(ends[i]);
		if (n > e && !g_ascii_strcasecmp(name + n - e, ends[i]))
			return g_strndup(name, n - e);
	}
	return NULL;
}

/* "photos.zip", then "photos 2.zip": the first that is free in folder. */
static GFile *free_name(GFile *folder, const char *stem, const char *end)
{
	for (int i = 1;; i++) {
		char *try = i > 1 ? g_strdup_printf("%s %d%s", stem, i, end) : g_strconcat(stem, end, NULL);
		GFile *f = g_file_get_child(folder, try);
		g_free(try);
		if (!g_file_query_exists(f, NULL))
			return f;
		g_object_unref(f);
	}
}

/* 7z or tar on a thread, so the window goes on. The task's data: the folder to run in,
 * then the command. */
static void tool_run(GTask *task, gpointer source, gpointer data, GCancellable *c)
{
	char **v = data, *err = NULL;
	int code = 0;
	if (g_spawn_sync(v[0], v + 1, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, &err, &code, NULL) && !code)
		g_clear_pointer(&err, g_free);
	else if (!err || !err[0])
		g_free(err), err = g_strdup_printf("\"%s\" did not run.", v[1]);
	g_task_return_pointer(task, err, g_free);
}

static void tool_done(GObject *source, GAsyncResult *result, gpointer failed)
{
	char *err = g_task_propagate_pointer(G_TASK(result), NULL);
	busy = FALSE;
	if (err)
		tell(failed, g_strstrip(err));
	g_free(err);
	load();
}

/* Takes v: the folder, the command, NULL. */
static void tool_start(GPtrArray *v, const char *doing, const char *failed)
{
	busy = TRUE;
	gtk_label_set_text(GTK_LABEL(status), doing);
	GTask *task = g_task_new(NULL, NULL, tool_done, (gpointer)failed);
	g_ptr_array_add(v, NULL);
	g_task_set_task_data(task, g_ptr_array_free(v, FALSE), (GDestroyNotify)g_strfreev);
	g_task_run_in_thread(task, tool_run);
	g_object_unref(task);
}

/* The chosen files into one zip beside them: "name.zip" for one, "Archive.zip" for more. */
static void cmd_compress(void)
{
	GList *files = chosen();
	if (files && !busy) {
		char *first = g_file_get_basename(files->data);
		GFile *zip = free_name(dir, files->next ? "Archive" : first, ".zip");
		GPtrArray *v = g_ptr_array_new();
		g_ptr_array_add(v, g_file_get_path(dir));
		for (const char *const *a = (const char *const[]){"7z", "a", "-tzip", "-bso0", "-bsp0", "--", NULL}; *a; a++)
			g_ptr_array_add(v, g_strdup(*a));
		g_ptr_array_add(v, g_file_get_path(zip));
		for (GList *l = files; l; l = l->next) {
			char *name = g_file_get_basename(l->data);
			g_ptr_array_add(v, g_strconcat("./", name, NULL)); /* a name is never a switch or a list of files */
			g_free(name);
		}
		tool_start(v, "Compressing…", "The archive could not be made.");
		g_object_unref(zip);
		g_free(first);
	}
	g_list_free_full(files, g_object_unref);
}

/* Unpack an archive into a new folder beside it, named after it. FALSE: f is no archive. */
static gboolean extract(GFile *f)
{
	char *name = g_file_get_basename(f), *stem = archive_stem(name), *lower = g_ascii_strdown(name, -1);
	if (stem && !busy) {
		GFile *parent = g_file_get_parent(f), *to = free_name(parent, stem, "");
		GError *error = NULL;
		if (!g_file_make_directory(to, NULL, &error)) {
			tell("The archive could not be unpacked.", error->message);
		} else {
			GPtrArray *v = g_ptr_array_new();
			g_ptr_array_add(v, g_file_get_path(parent));
			if (g_str_has_suffix(lower, ".zip") || g_str_has_suffix(lower, ".7z")) {
				for (const char *const *a = (const char *const[]){"7z", "x", "-y", "-bso0", "-bsp0", NULL}; *a; a++)
					g_ptr_array_add(v, g_strdup(*a));
				g_ptr_array_add(v, g_strconcat("-o", g_file_peek_path(to), NULL));
				g_ptr_array_add(v, g_strdup("--"));
				g_ptr_array_add(v, g_file_get_path(f));
			} else {
				g_ptr_array_add(v, g_strdup("tar"));
				g_ptr_array_add(v, g_strdup("-xf"));
				g_ptr_array_add(v, g_file_get_path(f));
				g_ptr_array_add(v, g_strdup("-C"));
				g_ptr_array_add(v, g_file_get_path(to));
			}
			tool_start(v, "Unpacking…", "The archive could not be unpacked.");
		}
		g_clear_error(&error);
		g_object_unref(parent);
		g_object_unref(to);
	}
	g_free(name);
	g_free(lower);
	gboolean known = stem != NULL;
	g_free(stem);
	return known;
}

static void cmd_extract(void)
{
	GList *files = chosen();
	if (files && !extract(files->data))
		tell("This is not an archive Files can unpack.", "It unpacks zip, 7z and tar archives.");
	g_list_free_full(files, g_object_unref);
}

static void open_with(GtkMenuItem *item, gpointer app)
{
	GList *files = chosen();
	GError *error = NULL;
	if (!g_app_info_launch(app, files, NULL, &error))
		tell("The application did not start.", error->message);
	g_clear_error(&error);
	g_list_free_full(files, g_object_unref);
}

/* "Open With" and under it the applications that say they open this kind of file. */
static void add_open_with(GtkWidget *menu)
{
	GFile *f;
	GFileInfo *info = facts_of_chosen(&f);
	const char *type = info && g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY ? g_file_info_get_content_type(info) : NULL;
	GList *apps = type ? g_app_info_get_all_for_type(type) : NULL;
	GtkWidget *sub = NULL;
	for (GList *l = apps; l; l = l->next) {
		/* Not a program for the terminal (micro): GLib knows no terminal to start it in here. */
		if (!g_app_info_should_show(l->data) ||
				(G_IS_DESKTOP_APP_INFO(l->data) && g_desktop_app_info_get_boolean(l->data, "Terminal"))) {
			g_object_unref(l->data);
			continue;
		}
		GtkWidget *item = gtk_menu_item_new_with_label(g_app_info_get_name(l->data));
		g_signal_connect_data(item, "activate", G_CALLBACK(open_with), l->data, (GClosureNotify)(void (*)(void))g_object_unref, 0);
		if (!sub)
			sub = gtk_menu_new();
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), item);
	}
	if (sub) {
		GtkWidget *item = gtk_menu_item_new_with_label("Open With");
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), sub);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
	}
	g_list_free(apps);
	g_clear_object(&info);
	g_clear_object(&f);
}

/* --- the commands of the menus ---------------------------------------------- */

static void cmd_new_window(void)
{
	char *path = g_file_get_path(dir);
	char *argv[] = {"vola-files", path, NULL};
	g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	g_free(path);
}
static void cmd_terminal(void)
{
	char *path = g_file_get_path(dir), *argv[] = {"foot", NULL};
	g_spawn_async(path, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	g_free(path);
}
static void cmd_new_folder(void)
{
	char *name = prompt("New Folder", "Create", "untitled folder");
	if (!name)
		return;
	GFile *f = g_file_get_child(dir, name);
	GError *error = NULL;
	if (!g_file_make_directory(f, NULL, &error))
		tell("The folder could not be made.", error->message);
	g_clear_error(&error);
	g_object_unref(f);
	g_free(name);
	reload_soon();
}
static void cmd_open(void)
{
	GList *files = chosen();
	for (GList *l = files; l; l = l->next) {
		if (is_dir(l->data)) {
			go(l->data, TRUE);
			break;
		}
		if (extract(l->data)) /* as the Finder: opening an archive unpacks it */
			break;
		char *uri = g_file_get_uri(l->data);
		GError *error = NULL;
		if (!g_app_info_launch_default_for_uri(uri, NULL, &error))
			tell("No application opens this file.", error->message);
		g_clear_error(&error);
		g_free(uri);
	}
	g_list_free_full(files, g_object_unref);
}
static void cmd_rename(void)
{
	GList *files = chosen();
	if (files && !files->next) {
		char *old = g_file_get_basename(files->data), *name = prompt("Rename", "Rename", old);
		GError *error = NULL;
		if (name && strcmp(name, old)) {
			GFile *to = g_file_get_child(dir, name), *done = NULL;
			if (g_file_query_exists(to, NULL))
				tell("That name is taken.", name);
			else if (!(done = g_file_set_display_name(files->data, name, NULL, &error)))
				tell("The name could not be changed.", error->message);
			g_clear_object(&done);
			g_object_unref(to);
		}
		g_clear_error(&error);
		g_free(old);
		g_free(name);
		reload_soon();
	}
	g_list_free_full(files, g_object_unref);
}
/* Move to Trash; in the Trash, and where a disk has no Trash, delete for good after a question. */
static void cmd_trash(void)
{
	GList *files = chosen();
	gboolean forever = in_trash();
	struct batch *b = g_new0(struct batch, 1);
	b->jobs = g_array_new(FALSE, FALSE, sizeof(struct job));
	if (busy || (files && forever && ask("Delete these for good?", "This cannot be undone.", "Delete", NULL) != 1))
		g_list_free_full(g_steal_pointer(&files), g_object_unref);
	for (GList *l = files; l; l = l->next) {
		if (!forever) { /* into the Trash is a rename: done here, at once */
			if (g_file_trash(l->data, NULL, NULL))
				continue;
			char *name = g_file_get_basename(l->data);
			char *what = g_strdup_printf("\"%s\" cannot go to the Trash.", name);
			int answer = ask(what, "Delete it for good? This cannot be undone.", "Delete", NULL);
			g_free(what);
			g_free(name);
			if (answer != 1)
				break;
		}
		struct job j = {g_object_ref(l->data), NULL, FALSE};
		g_array_append_val(b->jobs, j);
	}
	g_list_free_full(files, g_object_unref);
	reload_soon();
	batch_start(b, "Deleting…"); /* a big folder takes its time */
}
static void cmd_empty_trash(void)
{
	if (busy || ask("Empty the Trash?", "Everything in it is deleted for good.", "Empty Trash", NULL) != 1)
		return;
	struct batch *b = g_new0(struct batch, 1);
	b->jobs = g_array_new(FALSE, FALSE, sizeof(struct job));
	for (int i = 0; i < 2; i++) { /* the files, and the notes on where each came from */
		char *path = g_build_filename(g_get_user_data_dir(), "Trash", i ? "info" : "files", NULL);
		struct job j = {g_file_new_for_path(path), NULL, TRUE};
		g_array_append_val(b->jobs, j);
		g_free(path);
	}
	batch_start(b, "Emptying the Trash…");
}
static void cmd_close(void) { gtk_window_close(GTK_WINDOW(window)); }
static void cmd_cut(void) { clip_put(TRUE); }
static void cmd_copy(void) { clip_put(FALSE); }
static void cmd_paste(void)
{
	if (in_trash()) /* as for a drop: things get there with "Move to Trash" only */
		return;
	gtk_clipboard_request_contents(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
		gdk_atom_intern_static_string("x-special/gnome-copied-files"), clip_received, NULL);
}
static void cmd_select_all(void) { select_all(TRUE); }
static void set_view(gboolean to_list)
{
	char *file = g_build_filename(g_get_user_config_dir(), "vola", "filesview", NULL);
	select_all(FALSE);
	as_list = to_list;
	gtk_stack_set_visible_child_name(GTK_STACK(views), as_list ? "list" : "icons");
	if (as_list)
		g_file_set_contents(file, "list\n", -1, NULL);
	else
		g_unlink(file);
	g_free(file);
	gtk_widget_grab_focus(current());
	update_status();
}
static void cmd_icons(void) { set_view(FALSE); }
static void cmd_list(void) { set_view(TRUE); }
static void cmd_hidden(void)
{
	hidden = !hidden;
	if (hidden_item)
		dbusmenu_menuitem_property_set_int(hidden_item, DBUSMENU_MENUITEM_PROP_TOGGLE_STATE, hidden);
	load();
}
static void cmd_reload(void) { load(); }
static void cmd_search(void) { gtk_widget_grab_focus(search); }
static void step(GList **from, GList **to)
{
	if (!*from)
		return;
	GFile *f = (*from)->data;
	*from = g_list_delete_link(*from, *from);
	*to = g_list_prepend(*to, g_object_ref(dir));
	go(f, FALSE);
	g_object_unref(f);
}
static void cmd_back(void) { step(&back, &forward); }
static void cmd_forward(void) { step(&forward, &back); }
static void cmd_up(void)
{
	GFile *parent = g_file_get_parent(dir);
	if (parent)
		go(parent, TRUE);
	g_clear_object(&parent);
}
static void go_take(GFile *f)
{
	go(f, TRUE);
	g_object_unref(f);
}
static void cmd_home(void) { go_take(home_dir()); }
static void cmd_computer(void) { go_take(g_file_new_for_path("/")); }
static void cmd_go_trash(void)
{
	GFile *t = trash_dir();
	char *path = g_file_get_path(t);
	g_mkdir_with_parents(path, 0700);
	g_free(path);
	go_take(t);
}

/* The menus the bar shows, and the keys. A label of NULL is a separator. */
static const struct cmd {
	const char *menu, *label;
	guint key;
	GdkModifierType mods;
	void (*run)(void);
} cmds[] = {
	{"File", "New Window", GDK_KEY_n, GDK_CONTROL_MASK, cmd_new_window},
	{"File", "New Folder", GDK_KEY_n, GDK_CONTROL_MASK | GDK_SHIFT_MASK, cmd_new_folder},
	{"File", "Open Terminal Here", 0, 0, cmd_terminal},
	{"File", NULL, 0, 0, NULL},
	{"File", "Open", GDK_KEY_o, GDK_CONTROL_MASK, cmd_open},
	{"File", "Quick Look", GDK_KEY_space, 0, cmd_look},
	{"File", "Get Info", GDK_KEY_i, GDK_CONTROL_MASK, cmd_info},
	{"File", "Rename…", GDK_KEY_F2, 0, cmd_rename},
	{"File", "Compress", 0, 0, cmd_compress},
	{"File", "Unpack Archive", 0, 0, cmd_extract},
	{"File", "Move to Trash", GDK_KEY_Delete, 0, cmd_trash},
	{"File", "Empty Trash…", 0, 0, cmd_empty_trash},
	{"File", NULL, 0, 0, NULL},
	{"File", "Close Window", GDK_KEY_w, GDK_CONTROL_MASK, cmd_close},
	{"Edit", "Cut", GDK_KEY_x, GDK_CONTROL_MASK, cmd_cut},
	{"Edit", "Copy", GDK_KEY_c, GDK_CONTROL_MASK, cmd_copy},
	{"Edit", "Paste", GDK_KEY_v, GDK_CONTROL_MASK, cmd_paste},
	{"Edit", NULL, 0, 0, NULL},
	{"Edit", "Select All", GDK_KEY_a, GDK_CONTROL_MASK, cmd_select_all},
	{"Edit", "Find", GDK_KEY_f, GDK_CONTROL_MASK, cmd_search},
	{"View", "as Icons", GDK_KEY_1, GDK_CONTROL_MASK, cmd_icons},
	{"View", "as List", GDK_KEY_2, GDK_CONTROL_MASK, cmd_list},
	{"View", NULL, 0, 0, NULL},
	{"View", "Show Hidden Files", GDK_KEY_h, GDK_CONTROL_MASK, cmd_hidden},
	{"View", "Reload", GDK_KEY_r, GDK_CONTROL_MASK, cmd_reload},
	{"Go", "Back", GDK_KEY_Left, GDK_MOD1_MASK, cmd_back},
	{"Go", "Forward", GDK_KEY_Right, GDK_MOD1_MASK, cmd_forward},
	{"Go", "Enclosing Folder", GDK_KEY_Up, GDK_MOD1_MASK, cmd_up},
	{"Go", NULL, 0, 0, NULL},
	{"Go", "Home", GDK_KEY_Home, GDK_MOD1_MASK, cmd_home},
	{"Go", "Computer", 0, 0, cmd_computer},
	{"Go", "Trash", 0, 0, cmd_go_trash},
};

static void item_activated(DbusmenuMenuitem *item, guint time, gpointer run)
{
	if (!busy || run == cmd_close)
		((void (*)(void))run)();
}

/* Publish the menus on the session bus and tell the compositor where they are. */
static void registry_global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	struct org_kde_kwin_appmenu_manager **manager = data;
	if (!strcmp(iface, org_kde_kwin_appmenu_manager_interface.name))
		*manager = wl_registry_bind(r, name, &org_kde_kwin_appmenu_manager_interface, 1);
}
static void registry_remove(void *data, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener registry_listener = {registry_global, registry_remove};

static void publish_menus(void)
{
	static DbusmenuServer *server;
	GdkDisplay *display = gdk_display_get_default();
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (!bus || !GDK_IS_WAYLAND_DISPLAY(display))
		return;
	DbusmenuMenuitem *root = dbusmenu_menuitem_new(), *menu = NULL;
	const char *last = "";
	for (gsize i = 0; i < G_N_ELEMENTS(cmds); i++) {
		const struct cmd *c = &cmds[i];
		if (strcmp(c->menu, last)) {
			menu = dbusmenu_menuitem_new();
			dbusmenu_menuitem_property_set(menu, DBUSMENU_MENUITEM_PROP_LABEL, c->menu);
			dbusmenu_menuitem_property_set(menu, DBUSMENU_MENUITEM_PROP_CHILD_DISPLAY, DBUSMENU_MENUITEM_CHILD_DISPLAY_SUBMENU);
			dbusmenu_menuitem_child_append(root, menu);
			last = c->menu;
		}
		DbusmenuMenuitem *item = dbusmenu_menuitem_new();
		if (!c->label) {
			dbusmenu_menuitem_property_set(item, DBUSMENU_MENUITEM_PROP_TYPE, DBUSMENU_CLIENT_TYPES_SEPARATOR);
		} else {
			dbusmenu_menuitem_property_set(item, DBUSMENU_MENUITEM_PROP_LABEL, c->label);
			g_signal_connect(item, DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED, G_CALLBACK(item_activated), (gpointer)c->run);
		}
		if (c->key) { /* the keys as dbusmenu names them: [["Control", "Shift", "n"]] */
			GVariantBuilder keys;
			g_variant_builder_init(&keys, G_VARIANT_TYPE("as"));
			if (c->mods & GDK_CONTROL_MASK)
				g_variant_builder_add(&keys, "s", "Control");
			if (c->mods & GDK_MOD1_MASK)
				g_variant_builder_add(&keys, "s", "Alt");
			if (c->mods & GDK_SHIFT_MASK)
				g_variant_builder_add(&keys, "s", "Shift");
			g_variant_builder_add(&keys, "s", gdk_keyval_name(c->key));
			GVariant *one = g_variant_builder_end(&keys);
			dbusmenu_menuitem_property_set_variant(item, DBUSMENU_MENUITEM_PROP_SHORTCUT, g_variant_new_array(G_VARIANT_TYPE("as"), &one, 1));
		}
		if (c->run == cmd_hidden) {
			dbusmenu_menuitem_property_set(item, DBUSMENU_MENUITEM_PROP_TOGGLE_TYPE, DBUSMENU_MENUITEM_TOGGLE_CHECK);
			dbusmenu_menuitem_property_set_int(item, DBUSMENU_MENUITEM_PROP_TOGGLE_STATE, hidden);
			hidden_item = item;
		}
		dbusmenu_menuitem_child_append(menu, item);
	}
	server = dbusmenu_server_new("/vola/files/menu");
	dbusmenu_server_set_root(server, root);

	struct wl_display *wl = gdk_wayland_display_get_wl_display(display);
	struct org_kde_kwin_appmenu_manager *manager = NULL;
	struct wl_registry *registry = wl_display_get_registry(wl);
	wl_registry_add_listener(registry, &registry_listener, &manager);
	wl_display_roundtrip(wl);
	wl_registry_destroy(registry);
	struct wl_surface *surface = gdk_wayland_window_get_wl_surface(gtk_widget_get_window(window));
	if (manager && surface) /* any other compositor: the keys and the right click still work */
		org_kde_kwin_appmenu_set_address(org_kde_kwin_appmenu_manager_create(manager, surface),
			g_dbus_connection_get_unique_name(bus), "/vola/files/menu");
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer data)
{
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(window));
	guint key = gdk_keyval_to_lower(e->keyval);
	GdkModifierType mods = e->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_MOD1_MASK);
	if (focus && GTK_IS_EDITABLE(focus)) { /* the search field takes its own keys; Esc leaves it */
		if (key == GDK_KEY_Escape) {
			gtk_entry_set_text(GTK_ENTRY(search), "");
			gtk_widget_grab_focus(current());
			return TRUE;
		}
		return FALSE;
	}
	if (key == GDK_KEY_Escape && gtk_entry_get_text_length(GTK_ENTRY(search))) { /* Esc ends a search from the folder too */
		gtk_entry_set_text(GTK_ENTRY(search), "");
		return TRUE;
	}
	if (busy)
		return FALSE;
	if (key == GDK_KEY_BackSpace && !mods) {
		cmd_up();
		return TRUE;
	}
	for (gsize i = 0; i < G_N_ELEMENTS(cmds); i++)
		if (cmds[i].key && cmds[i].key == key && cmds[i].mods == mods) {
			cmds[i].run();
			return TRUE;
		}
	return FALSE;
}

/* --- the window ------------------------------------------------------------- */

static void on_activated(GtkIconView *v, GtkTreePath *path, gpointer data) { cmd_open(); }

static void menu_add(GtkWidget *menu, const char *label, void (*run)(void))
{
	GtkWidget *item = label ? gtk_menu_item_new_with_label(label) : gtk_separator_menu_item_new();
	if (run)
		g_signal_connect_swapped(item, "activate", G_CALLBACK(run), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

/* Right click: on a file, what can be done with it; beside them, with the folder. */
static gboolean on_button(GtkWidget *w, GdkEventButton *e, gpointer data)
{
	if (e->button != 3 || busy)
		return FALSE;
	GtkTreePath *path = NULL;
	GtkTreeSelection *rows = gtk_tree_view_get_selection(GTK_TREE_VIEW(list));
	if (w != list)
		path = gtk_icon_view_get_path_at_pos(GTK_ICON_VIEW(view), (int)e->x, (int)e->y);
	else if (e->window != gtk_tree_view_get_bin_window(GTK_TREE_VIEW(list)))
		return FALSE; /* the headers */
	else
		gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(list), (int)e->x, (int)e->y, &path, NULL, NULL, NULL);
	GtkWidget *menu = gtk_menu_new();
	if (path) {
		if (w == list && !gtk_tree_selection_path_is_selected(rows, path)) {
			gtk_tree_selection_unselect_all(rows);
			gtk_tree_selection_select_path(rows, path);
		} else if (w != list && !gtk_icon_view_path_is_selected(GTK_ICON_VIEW(view), path)) {
			gtk_icon_view_unselect_all(GTK_ICON_VIEW(view));
			gtk_icon_view_select_path(GTK_ICON_VIEW(view), path);
		}
		gtk_tree_path_free(path);
		menu_add(menu, "Open", cmd_open);
		add_open_with(menu);
		menu_add(menu, "Quick Look", cmd_look);
		menu_add(menu, "Get Info", cmd_info);
		menu_add(menu, NULL, NULL);
		menu_add(menu, "Cut", cmd_cut);
		menu_add(menu, "Copy", cmd_copy);
		menu_add(menu, "Rename…", cmd_rename);
		menu_add(menu, "Compress", cmd_compress);
		menu_add(menu, NULL, NULL);
		menu_add(menu, in_trash() ? "Delete for Good…" : "Move to Trash", cmd_trash);
	} else {
		select_all(FALSE);
		menu_add(menu, "New Folder", cmd_new_folder);
		menu_add(menu, "Paste", cmd_paste);
		menu_add(menu, NULL, NULL);
		menu_add(menu, "Open Terminal Here", cmd_terminal);
		if (in_trash())
			menu_add(menu, "Empty Trash…", cmd_empty_trash);
	}
	gtk_widget_show_all(menu);
	/* Not "deactivate": that comes before the chosen line runs, and a destroyed menu runs nothing. */
	g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
	return TRUE;
}

/* Rows by the column "by", then by name; folders first (last when the order is turned). */
static gint by_column(GtkTreeModel *m, GtkTreeIter *a, GtkTreeIter *b, gpointer by)
{
	gboolean da, db;
	char *ka, *kb, *sa, *sb;
	guint64 za, zb;
	gint64 ta, tb;
	gtk_tree_model_get(m, a, COL_DIR, &da, COL_KEY, &ka, COL_SIZE, &za, COL_TIME, &ta, COL_KIND, &sa, -1);
	gtk_tree_model_get(m, b, COL_DIR, &db, COL_KEY, &kb, COL_SIZE, &zb, COL_TIME, &tb, COL_KIND, &sb, -1);
	gint order = da != db ? (da ? -1 : 1) : 0;
	if (!order && GPOINTER_TO_INT(by) == COL_SIZE)
		order = za < zb ? -1 : za > zb;
	else if (!order && GPOINTER_TO_INT(by) == COL_TIME)
		order = ta < tb ? -1 : ta > tb;
	else if (!order && GPOINTER_TO_INT(by) == COL_KIND)
		order = g_utf8_collate(sa ? sa : "", sb ? sb : "");
	if (!order)
		order = g_strcmp0(ka, kb);
	g_free(ka);
	g_free(kb);
	g_free(sa);
	g_free(sb);
	return order;
}
/* A click on a column's header: sort by it, and the other way round on the second click. The
 * list shows the filtered rows, which GTK cannot sort by itself, so the store is sorted. */
static void on_header(GtkTreeViewColumn *column, gpointer by)
{
	gint now;
	GtkSortType order;
	gtk_tree_sortable_get_sort_column_id(GTK_TREE_SORTABLE(store), &now, &order);
	order = now == GPOINTER_TO_INT(by) && order == GTK_SORT_ASCENDING ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING;
	gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), GPOINTER_TO_INT(by), order);
	GList *columns = gtk_tree_view_get_columns(GTK_TREE_VIEW(list));
	for (GList *l = columns; l; l = l->next)
		gtk_tree_view_column_set_sort_indicator(l->data, l->data == column);
	g_list_free(columns);
	gtk_tree_view_column_set_sort_order(column, order);
}
static void cell_size(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	gboolean folder;
	guint64 size;
	gtk_tree_model_get(m, it, COL_DIR, &folder, COL_SIZE, &size, -1);
	char *text = folder ? g_strdup("--") : g_format_size(size);
	g_object_set(r, "text", text, NULL);
	g_free(text);
}
static void cell_time(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	gint64 t;
	gtk_tree_model_get(m, it, COL_TIME, &t, -1);
	char *text = time_text(t);
	g_object_set(r, "text", text, NULL);
	g_free(text);
}
/* A column of the list: its header sorts. "draw" fills the cell when the text is not a column. */
static GtkTreeViewColumn *list_column(const char *name, int by, int text_column, GtkTreeCellDataFunc draw, int width)
{
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	GtkCellRenderer *r = gtk_cell_renderer_text_new();
	gtk_tree_view_column_set_title(c, name);
	if (by == COL_NAME) { /* the name has the icon before it and takes the room that is left */
		GtkCellRenderer *icon = gtk_cell_renderer_pixbuf_new();
		g_object_set(icon, "xpad", 4, NULL);
		gtk_tree_view_column_pack_start(c, icon, FALSE);
		gtk_tree_view_column_add_attribute(c, icon, "pixbuf", COL_SMALL);
		gtk_tree_view_column_set_expand(c, TRUE);
		gtk_tree_view_column_set_sort_indicator(c, TRUE);
	}
	g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 5, NULL);
	gtk_tree_view_column_pack_start(c, r, TRUE);
	if (draw)
		gtk_tree_view_column_set_cell_data_func(c, r, draw, NULL, NULL);
	else
		gtk_tree_view_column_add_attribute(c, r, "text", text_column);
	gtk_tree_view_column_set_resizable(c, TRUE);
	gtk_tree_view_column_set_min_width(c, width);
	gtk_tree_view_column_set_clickable(c, TRUE);
	g_signal_connect(c, "clicked", G_CALLBACK(on_header), GINT_TO_POINTER(by));
	gtk_tree_view_append_column(GTK_TREE_VIEW(list), c);
	return c;
}

static char *wanted; /* the search field's text, folded for the comparison */
static gboolean matches(GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	if (!wanted || !wanted[0])
		return TRUE;
	char *name, *a;
	gtk_tree_model_get(m, it, COL_NAME, &name, -1);
	a = g_utf8_casefold(name ? name : "", -1);
	gboolean found = strstr(a, wanted) != NULL;
	g_free(name);
	g_free(a);
	return found;
}
static void on_search(void)
{
	g_free(wanted);
	wanted = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(search)), -1);
	gtk_tree_model_filter_refilter(GTK_TREE_MODEL_FILTER(shown));
	update_status();
}

static void on_place(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
	GFile *f = g_object_get_data(G_OBJECT(row), "file");
	GFile *trash = trash_dir();
	if (f && g_file_equal(f, trash))
		cmd_go_trash();
	else if (f && !g_file_equal(f, dir))
		go(f, TRUE);
	g_object_unref(trash);
}

/* Ejecting waits until all is written to the stick: on a thread, so the window goes on. */
static void eject_run(GTask *task, gpointer source, gpointer name, GCancellable *c)
{
	char *argv[] = {"doas", "usb-mount", "remove", name, NULL}, *err = NULL;
	int code = 0;
	if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &err, &code, NULL) && !code)
		g_clear_pointer(&err, g_free);
	else if (!err || !err[0])
		g_free(err), err = g_strdup("It may be in use.");
	g_task_return_pointer(task, err, g_free);
}

static gboolean ejecting; /* one at a time: a second click must not eject what is already going */
static void eject_done(GObject *source, GAsyncResult *result, gpointer data)
{
	char *err = g_task_propagate_pointer(G_TASK(result), NULL);
	ejecting = FALSE;
	if (err)
		tell("The disk could not be ejected.", err);
	g_free(err);
}

static void on_eject(GtkButton *button, gpointer row)
{
	GFile *f = g_object_get_data(row, "file"), *home = home_dir();
	if (ejecting)
		return;
	ejecting = TRUE;
	if (inside(dir, f))
		go(home, TRUE); /* an open folder would keep the stick busy */
	GTask *task = g_task_new(NULL, NULL, eject_done, NULL);
	g_task_set_task_data(task, g_file_get_basename(f), g_free);
	g_task_run_in_thread(task, eject_run);
	g_object_unref(task);
	g_object_unref(home);
}

static void place_add(const char *label, const char *icon, GFile *f, gboolean eject)
{
	GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *image = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
	gtk_image_set_pixel_size(GTK_IMAGE(image), 18);
	gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);
	GtkWidget *text = gtk_label_new(label);
	gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(text), 0);
	gtk_box_pack_start(GTK_BOX(box), text, TRUE, TRUE, 0);
	if (eject) {
		GtkWidget *button = gtk_button_new_from_icon_name("media-eject-symbolic", GTK_ICON_SIZE_MENU);
		gtk_widget_set_tooltip_text(button, "Eject");
		gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
		g_signal_connect(button, "clicked", G_CALLBACK(on_eject), row);
		gtk_box_pack_end(GTK_BOX(box), button, FALSE, FALSE, 0);
	}
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data_full(G_OBJECT(row), "file", f, g_object_unref);
	gtk_container_add(GTK_CONTAINER(side), row);
}
static void place_head(const char *label)
{
	GtkWidget *row = gtk_list_box_row_new(), *text = gtk_label_new(label);
	gtk_label_set_xalign(GTK_LABEL(text), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(row), "vf-head");
	gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
	gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
	gtk_container_add(GTK_CONTAINER(row), text);
	gtk_container_add(GTK_CONTAINER(side), row);
}

/* The sidebar: the folders of the home directory that exist, then the disks. */
static void places(void)
{
	static const char *const favourites[][2] = {
		{"Applications", "view-app-grid-symbolic"}, {"Desktop", "user-desktop-symbolic"},
		{"Documents", "folder-documents-symbolic"}, {"Downloads", "folder-download-symbolic"},
		{"Pictures", "folder-pictures-symbolic"}, {"Music", "folder-music-symbolic"}, {"Videos", "folder-videos-symbolic"},
	};
	GList *old = gtk_container_get_children(GTK_CONTAINER(side));
	for (GList *l = old; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(old);
	place_head("Favourites");
	place_add("Home", "user-home-symbolic", home_dir(), FALSE);
	for (gsize i = 0; i < G_N_ELEMENTS(favourites); i++) {
		char *path = g_build_filename(g_get_home_dir(), favourites[i][0], NULL);
		if (g_file_test(path, G_FILE_TEST_IS_DIR))
			place_add(favourites[i][0], favourites[i][1], g_file_new_for_path(path), FALSE);
		g_free(path);
	}
	place_head("Locations");
	place_add("Computer", "drive-harddisk-symbolic", g_file_new_for_path("/"), FALSE);
	GDir *media = g_dir_open("/media", 0, NULL); /* USB sticks: bin/usb-mount puts them there */
	for (const char *name; media && (name = g_dir_read_name(media));) {
		char *path = g_build_filename("/media", name, NULL);
		/* only where a stick is mounted: an empty folder left behind is on /media's own disk */
		GStatBuf here, up;
		if (g_stat(path, &here) == 0 && g_stat("/media", &up) == 0 && S_ISDIR(here.st_mode) && here.st_dev != up.st_dev)
			place_add(name, "drive-removable-media-symbolic", g_file_new_for_path(path), TRUE);
		g_free(path);
	}
	if (media)
		g_dir_close(media);
	place_add("Trash", "user-trash-symbolic", trash_dir(), FALSE);
	gtk_widget_show_all(side);
}

static gboolean on_close(GtkWidget *w, GdkEvent *e, gpointer data)
{
	if (busy) /* a copy cut off half way would leave half a file */
		gtk_label_set_text(GTK_LABEL(status), "Still copying: the window closes when it is done.");
	return busy;
}

static GtkWidget *tool_button(const char *icon, const char *tip, void (*run)(void))
{
	GtkWidget *b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	g_signal_connect_swapped(b, "clicked", G_CALLBACK(run), NULL);
	return b;
}

/* Buttons that belong together, in one round shape. */
static GtkWidget *capsule(GtkWidget *a, GtkWidget *b)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "vf-group");
	gtk_container_add(GTK_CONTAINER(box), a);
	if (b)
		gtk_container_add(GTK_CONTAINER(box), b);
	return box;
}

/* The icon view's two cells. A selected file has a grey square behind its picture and the
 * accent colour behind its name only, as in the Finder. */
typedef GtkCellRendererPixbuf VfIcon;
typedef GtkCellRendererPixbufClass VfIconClass;
typedef GtkCellRendererText VfName;
typedef GtkCellRendererTextClass VfNameClass;
G_DEFINE_TYPE(VfIcon, vf_icon, GTK_TYPE_CELL_RENDERER_PIXBUF)
G_DEFINE_TYPE(VfName, vf_name, GTK_TYPE_CELL_RENDERER_TEXT)

static void behind(cairo_t *cr, GtkWidget *w, const char *colour, double alpha, double x, double y, double wd, double h, double r)
{
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(w), colour, &c))
		return;
	c.alpha = alpha;
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + wd - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + wd - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	gdk_cairo_set_source_rgba(cr, &c);
	cairo_fill(cr);
}
static void vf_icon_render(GtkCellRenderer *r, cairo_t *cr, GtkWidget *w, const GdkRectangle *bg, const GdkRectangle *cell, GtkCellRendererState flags)
{
	int side = ICON_PX + 8;
	if (flags & GTK_CELL_RENDERER_SELECTED)
		behind(cr, w, "theme_fg_color", 0.1, cell->x + (cell->width - side) / 2.0, cell->y + (cell->height - side) / 2.0, side, side, 8);
	GTK_CELL_RENDERER_CLASS(vf_icon_parent_class)->render(r, cr, w, bg, cell, flags & ~GTK_CELL_RENDERER_SELECTED);
}
static void vf_name_render(GtkCellRenderer *r, cairo_t *cr, GtkWidget *w, const GdkRectangle *bg, const GdkRectangle *cell, GtkCellRendererState flags)
{
	GdkRectangle a;
	if (flags & GTK_CELL_RENDERER_SELECTED) {
		gtk_cell_renderer_get_aligned_area(r, w, flags, cell, &a);
		behind(cr, w, "theme_selected_bg_color", 1, a.x - 1, a.y, a.width + 2, a.height, 5);
	}
	GTK_CELL_RENDERER_CLASS(vf_name_parent_class)->render(r, cr, w, bg, cell, flags);
}
static void vf_icon_class_init(VfIconClass *c) { GTK_CELL_RENDERER_CLASS(c)->render = vf_icon_render; }
static void vf_name_class_init(VfNameClass *c) { GTK_CELL_RENDERER_CLASS(c)->render = vf_name_render; }
static void vf_icon_init(VfIcon *r) {}
static void vf_name_init(VfName *r) {}

static const char CSS[] =
	".vf-toolbar { padding: 7px 10px; border-bottom: 1px solid @borders; }"
	".vf-toolbar button { border: none; background: none; box-shadow: none; padding: 5px 9px; border-radius: 7px; }"
	".vf-toolbar button:hover { background: alpha(@theme_fg_color, 0.09); }"
	".vf-toolbar button:disabled { opacity: 0.35; }"
	".vf-group { background: alpha(@theme_fg_color, 0.06); border-radius: 999px; padding: 0 2px; }"
	".vf-group button { border-radius: 999px; }"
	".vf-toolbar entry { border-radius: 999px; }"
	".vf-heading { font-weight: bold; font-size: larger; padding: 0 8px; }"
	".vf-side, .vf-side list { background: shade(@theme_bg_color, 0.965); }"
	".vf-side row { padding: 6px 8px; margin: 0 8px; border-radius: 8px; font-weight: 500; }"
	".vf-side row:selected { background: alpha(@theme_fg_color, 0.11); color: @theme_fg_color; }"
	".vf-side row image { color: @theme_selected_bg_color; -gtk-icon-style: symbolic; }"
	".vf-side row.vf-head { font-size: smaller; font-weight: bold; opacity: 0.5; padding: 12px 8px 3px 8px; }"
	".vf-side row.vf-head:hover { background: none; }"
	".vf-side row:focus { outline: none; }"
	".vf-view:selected { background-color: transparent; color: @theme_selected_fg_color; }"
	".vf-list { padding: 0 6px; outline-width: 0; }"
	".vf-facts { padding: 16px 20px; }"
	".vf-list:selected { background-color: alpha(@theme_selected_bg_color, 0.22); color: @theme_fg_color; }"
	".vf-list header button { font-size: smaller; font-weight: normal; padding: 3px 8px; background: none;"
	"  border: none; border-bottom: 1px solid @borders; box-shadow: none; opacity: 0.7; }"
	".vf-bottom { border-top: 1px solid @borders; padding: 1px 6px; }"
	".vf-path button { border: none; background: none; box-shadow: none; padding: 2px 6px; border-radius: 6px;"
	"  font-size: smaller; min-height: 0; }"
	".vf-path button:hover { background: alpha(@theme_fg_color, 0.09); }"
	".vf-path .vf-sep { opacity: 0.4; font-size: smaller; }"
	".vf-status { font-size: smaller; opacity: 0.6; padding: 4px 6px; }";

static void build(void)
{
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER + 1);

	window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_default_size(GTK_WINDOW(window), 860, 540);
	gtk_window_set_icon_name(GTK_WINDOW(window), "system-file-manager");
	g_signal_connect(window, "delete-event", G_CALLBACK(on_close), NULL);
	g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
	g_signal_connect(window, "key-press-event", G_CALLBACK(on_key), NULL);

	GtkWidget *rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "vf-toolbar");
	back_button = tool_button("go-previous-symbolic", "Back", cmd_back);
	forward_button = tool_button("go-next-symbolic", "Forward", cmd_forward);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 18);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	heading = gtk_label_new(""); /* the folder's name: vola-wm leaves it out of this window's title bar */
	gtk_label_set_xalign(GTK_LABEL(heading), 0);
	gtk_label_set_ellipsize(GTK_LABEL(heading), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(heading), "vf-heading");
	gtk_box_pack_start(GTK_BOX(bar), capsule(back_button, forward_button), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), heading, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), capsule(tool_button("folder-new-symbolic", "New Folder", cmd_new_folder), NULL), FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), capsule(tool_button("view-grid-symbolic", "As icons", cmd_icons),
		tool_button("view-list-symbolic", "As a list", cmd_list)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(rows), bar, FALSE, FALSE, 0);

	GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	GtkWidget *side_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(side_scroll, 190, -1);
	gtk_style_context_add_class(gtk_widget_get_style_context(side_scroll), "vf-side");
	side = gtk_list_box_new();
	g_signal_connect(side, "row-activated", G_CALLBACK(on_place), NULL);
	gtk_container_add(GTK_CONTAINER(side_scroll), side);
	gtk_box_pack_start(GTK_BOX(columns), side_scroll, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(columns), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);

	store = gtk_list_store_new(NCOLS, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_FILE, G_TYPE_BOOLEAN, G_TYPE_STRING,
		GDK_TYPE_PIXBUF, G_TYPE_UINT64, G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING);
	static const int sorts[] = {COL_NAME, COL_SIZE, COL_TIME, COL_KIND};
	for (gsize i = 0; i < G_N_ELEMENTS(sorts); i++)
		gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(store), sorts[i], by_column, GINT_TO_POINTER(sorts[i]), NULL);
	gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(store), COL_NAME, GTK_SORT_ASCENDING);
	shown = gtk_tree_model_filter_new(GTK_TREE_MODEL(store), NULL);
	gtk_tree_model_filter_set_visible_func(GTK_TREE_MODEL_FILTER(shown), matches, NULL, NULL);
	view = gtk_icon_view_new_with_model(shown);
	gtk_style_context_add_class(gtk_widget_get_style_context(view), "vf-view");
	GtkCellRenderer *picture = g_object_new(vf_icon_get_type(), "ypad", 4, NULL);
	GtkCellRenderer *name = g_object_new(vf_name_get_type(), "wrap-mode", PANGO_WRAP_WORD_CHAR, "wrap-width", LABEL_W,
		"alignment", PANGO_ALIGN_CENTER, "xalign", 0.5, "yalign", 0.0, "xpad", 4, NULL);
	PangoAttrList *attrs = plain_breaks();
	g_object_set(name, "attributes", attrs, NULL);
	pango_attr_list_unref(attrs);
	gtk_cell_renderer_set_fixed_size(name, LABEL_W + 8, -1); /* else a folder of short names has narrow columns */
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(view), picture, FALSE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(view), picture, "pixbuf", COL_ICON);
	gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(view), name, FALSE);
	gtk_cell_layout_add_attribute(GTK_CELL_LAYOUT(view), name, "text", COL_LABEL);
	gtk_icon_view_set_selection_mode(GTK_ICON_VIEW(view), GTK_SELECTION_MULTIPLE);
	gtk_icon_view_set_margin(GTK_ICON_VIEW(view), 14);
	gtk_icon_view_set_row_spacing(GTK_ICON_VIEW(view), 14);
	gtk_icon_view_set_column_spacing(GTK_ICON_VIEW(view), 10);
	g_signal_connect(view, "item-activated", G_CALLBACK(on_activated), NULL);
	g_signal_connect(view, "button-press-event", G_CALLBACK(on_button), NULL);
	g_signal_connect(view, "selection-changed", G_CALLBACK(update_status), NULL);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_container_add(GTK_CONTAINER(scroll), view);

	/* The same rows as a list: name, date, size and kind; a click on a header sorts. */
	list = gtk_tree_view_new_with_model(shown);
	gtk_style_context_add_class(gtk_widget_get_style_context(list), "vf-list");
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(list), FALSE); /* Find is the search field */
	gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(list)), GTK_SELECTION_MULTIPLE);
	list_column("Name", COL_NAME, COL_NAME, NULL, 220);
	list_column("Date Modified", COL_TIME, 0, cell_time, 180);
	list_column("Size", COL_SIZE, 0, cell_size, 80);
	list_column("Kind", COL_KIND, COL_KIND, NULL, 130);
	g_signal_connect_swapped(list, "row-activated", G_CALLBACK(cmd_open), NULL);
	g_signal_connect(list, "button-press-event", G_CALLBACK(on_button), NULL);
	g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(list)), "changed", G_CALLBACK(update_status), NULL);
	GtkWidget *list_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_container_add(GTK_CONTAINER(list_scroll), list);

	views = gtk_stack_new();
	static const GtkTargetEntry uris[] = {{"text/uri-list", 0, 0}};
	gtk_icon_view_enable_model_drag_source(GTK_ICON_VIEW(view), GDK_BUTTON1_MASK, uris, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	gtk_tree_view_enable_model_drag_source(GTK_TREE_VIEW(list), GDK_BUTTON1_MASK, uris, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(view, "drag-data-get", G_CALLBACK(drag_get), NULL);
	g_signal_connect(list, "drag-data-get", G_CALLBACK(drag_get), NULL);
	g_signal_connect(list, "button-press-event", G_CALLBACK(list_press), NULL);
	g_signal_connect(list, "button-release-event", G_CALLBACK(list_release), NULL);
	g_signal_connect(list, "drag-begin", G_CALLBACK(list_drag_begin), NULL);
	g_signal_connect(list, "drag-end", G_CALLBACK(list_drag_end), NULL);
	gtk_drag_dest_set(views, GTK_DEST_DEFAULT_MOTION | GTK_DEST_DEFAULT_HIGHLIGHT, uris, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(views, "drag-drop", G_CALLBACK(drag_drop), NULL);
	g_signal_connect(views, "drag-data-received", G_CALLBACK(drag_received), NULL);
	gtk_stack_add_named(GTK_STACK(views), scroll, "icons");
	gtk_stack_add_named(GTK_STACK(views), list_scroll, "list");
	gtk_box_pack_start(GTK_BOX(columns), views, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(rows), columns, TRUE, TRUE, 0);

	/* The bottom row: where this folder is, and how many items it has. */
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(bottom), "vf-bottom");
	pathbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pathbar), "vf-path");
	status = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(status), "vf-status");
	gtk_box_pack_start(GTK_BOX(bottom), pathbar, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bottom), status, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(rows), bottom, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(window), rows);

	places();
	GFile *media = g_file_new_for_path("/media");
	media_monitor = g_file_monitor_directory(media, G_FILE_MONITOR_NONE, NULL, NULL);
	if (media_monitor)
		g_signal_connect(media_monitor, "changed", G_CALLBACK(places), NULL);
	g_object_unref(media);
}

/* --- for the desktop: the bar (src/vola-bar.c) starts these ------------------ */

/* The picture in the middle of a see-through square. Takes the picture. */
static GdkPixbuf *squared(GdkPixbuf *pix, int px)
{
	int w = gdk_pixbuf_get_width(pix), h = gdk_pixbuf_get_height(pix);
	if (w == px && h == px && gdk_pixbuf_get_has_alpha(pix))
		return pix;
	GdkPixbuf *out = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, px, px);
	gdk_pixbuf_fill(out, 0);
	w = MIN(w, px), h = MIN(h, px);
	gdk_pixbuf_copy_area(pix, 0, 0, w, h, out, (px - w) / 2, (px - h) / 2);
	g_object_unref(pix);
	return out;
}

/* The name of the PNG file for a key, in the cache; made by draw() if it is not there.
 * NULL if draw() gave nothing. Free the result. */
static char *cached_picture(const char *cache, char kind, const char *key, int px, GdkPixbuf *(*draw)(gpointer, int), gpointer what)
{
	char *sum = g_compute_checksum_for_string(G_CHECKSUM_MD5, key, -1);
	char *name = g_strdup_printf("%c-%s.png", kind, sum), *path = g_build_filename(cache, name, NULL);
	g_free(sum);
	g_free(name);
	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		GdkPixbuf *pix = draw(what, px);
		if (pix)
			pix = squared(pix, px);
		if (!pix || !gdk_pixbuf_save(pix, path, "png", NULL, NULL))
			g_clear_pointer(&path, g_free);
		g_clear_object(&pix);
	}
	return path;
}
static GdkPixbuf *draw_thumb(gpointer path, int px)
{
	return gdk_pixbuf_new_from_file_at_scale(path, px, px, TRUE, NULL);
}
static GdkPixbuf *draw_kind(gpointer icon, int px)
{
	GtkIconTheme *theme = gtk_icon_theme_get_default();
	GtkIconInfo *info = gtk_icon_theme_lookup_by_gicon(theme, icon, px, GTK_ICON_LOOKUP_FORCE_SIZE);
	GdkPixbuf *pix = info ? gtk_icon_info_load_icon(info, NULL) : NULL;
	g_clear_object(&info);
	return pix ? pix : gtk_icon_theme_load_icon(theme, "text-x-generic", px, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
}

static int desktop_icons(int px, const char *folder)
{
	char *cache = g_build_filename(g_get_user_cache_dir(), "vola", "desktop", NULL), *theme = NULL;
	GFile *d = g_file_new_for_path(folder);
	GFileEnumerator *e = g_file_enumerate_children(d, "standard::name,standard::type,standard::is-hidden,"
		"standard::fast-content-type,standard::size,time::modified", G_FILE_QUERY_INFO_NONE, NULL, NULL);
	GHashTable *used = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_mkdir_with_parents(cache, 0700);
	g_object_get(gtk_settings_get_default(), "gtk-icon-theme-name", &theme, NULL);
	px = CLAMP(px, 16, 512);
	for (GFileInfo *info; e && (info = g_file_enumerator_next_file(e, NULL, NULL)); g_object_unref(info)) {
		const char *name = g_file_info_get_name(info);
		const char *type = g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
		gboolean folder_too = g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
		if (g_file_info_get_is_hidden(info) || strpbrk(name, "\t\n")) /* a line of the answer cannot hold it */
			continue;
		char *picture = NULL;
		if (!folder_too && type && g_str_has_prefix(type, "image/")) {
			char *path = g_build_filename(folder, name, NULL);
			char *key = g_strdup_printf("%d %s %" G_GUINT64_FORMAT " %" G_GOFFSET_FORMAT, px, path,
				g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_TIME_MODIFIED), g_file_info_get_size(info));
			picture = cached_picture(cache, 't', key, px, draw_thumb, path);
			if (picture)
				g_hash_table_add(used, g_path_get_basename(picture));
			g_free(key);
			g_free(path);
		}
		if (!picture) { /* the picture of its kind: one file for all of a kind */
			GIcon *icon = icon_of(info, folder_too);
			char *text = g_icon_to_string(icon), *key = g_strdup_printf("%d %s %s", px, theme ? theme : "", text ? text : "");
			picture = cached_picture(cache, 'k', key, px, draw_kind, icon);
			g_free(key);
			g_free(text);
			g_object_unref(icon);
		}
		g_print("%c\t%s\t%s\n", folder_too ? 'd' : 'f', name, picture ? picture : "");
		g_free(picture);
	}
	/* The small pictures of files that are gone, or changed, go. */
	GDir *old = g_dir_open(cache, 0, NULL);
	for (const char *name; old && (name = g_dir_read_name(old));) {
		if (name[0] != 't' || g_hash_table_contains(used, name))
			continue;
		char *path = g_build_filename(cache, name, NULL);
		g_unlink(path);
		g_free(path);
	}
	if (old)
		g_dir_close(old);
	g_hash_table_destroy(used);
	g_clear_object(&e);
	g_object_unref(d);
	g_free(theme);
	g_free(cache);
	return 0;
}

/* Start this program again with one argument, or two. */
static void again(const char *one, const char *two)
{
	const char *argv[] = {"vola-files", one, two, NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

/* open, rename, trash: what Open, Rename and Move to Trash do in the window, on files given by name. */
static int desktop_verb(int argc, char **argv)
{
	const char *verb = argv[2];
	if (!strcmp(verb, "icons"))
		return argc == 5 ? desktop_icons(atoi(argv[3]), argv[4]) : 2;
	if (!strcmp(verb, "folder") && argc == 4) { /* a new folder in this one, after asking for its name */
		char *name = prompt("New Folder", "Create", "untitled folder"), *path = name ? g_build_filename(argv[3], name, NULL) : NULL;
		if (path && g_mkdir(path, 0777) < 0)
			tell("The folder could not be made.", g_strerror(errno));
		g_free(path);
		g_free(name);
		return 0;
	}
	for (int i = 3; i < argc; i++) {
		GFile *f = g_file_new_for_commandline_arg(argv[i]);
		char *name = g_file_get_basename(f), *stem = archive_stem(name);
		GError *error = NULL;
		if (!strcmp(verb, "open") && is_dir(f)) {
			again(g_file_peek_path(f), NULL);
		} else if (!strcmp(verb, "open") && stem) { /* as in the window: opening an archive unpacks it */
			again("--unpack", g_file_peek_path(f));
		} else if (!strcmp(verb, "open")) {
			char *uri = g_file_get_uri(f);
			if (!g_app_info_launch_default_for_uri(uri, NULL, &error))
				tell("No application opens this file.", error->message);
			g_free(uri);
		} else if (!strcmp(verb, "rename") && i == 3) {
			char *new = prompt("Rename", "Rename", name);
			GFile *parent = g_file_get_parent(f), *to = new && parent ? g_file_get_child(parent, new) : NULL, *done = NULL;
			if (to && strcmp(new, name) && g_file_query_exists(to, NULL))
				tell("That name is taken.", new);
			else if (to && strcmp(new, name) && !(done = g_file_set_display_name(f, new, NULL, &error)))
				tell("The name could not be changed.", error->message);
			g_clear_object(&done);
			g_clear_object(&to);
			g_clear_object(&parent);
			g_free(new);
		} else if (!strcmp(verb, "trash") && !g_file_trash(f, NULL, NULL)) {
			char *what = g_strdup_printf("\"%s\" cannot go to the Trash.", name);
			if (ask(what, "Delete it for good? This cannot be undone.", "Delete", NULL) == 1 && !delete_tree(f, &error))
				tell("It could not be deleted.", error->message);
			g_free(what);
		}
		g_clear_error(&error);
		g_free(stem);
		g_free(name);
		g_object_unref(f);
	}
	return 0;
}

static void self_test(void)
{
	gboolean cut;
	GList *files = clip_parse("cut\nfile:///tmp/a%20b\nfile:///tmp/c\nhttp://x/y", &cut);
	char *path = g_file_get_path(files->data);
	g_assert(cut && g_list_length(files) == 2 && !strcmp(path, "/tmp/a b"));
	g_free(path);
	g_list_free_full(files, g_object_unref);
	g_assert(!clip_parse("file:///tmp/a", &cut) && !cut && !clip_parse(NULL, &cut));

	/* a tree copied, a file not replaced unasked, a tree moved and deleted */
	char *tmp = g_dir_make_tmp("vola-files-XXXXXX", NULL), *p;
	g_assert(tmp);
	GFile *root = g_file_new_for_path(tmp), *a = g_file_get_child(root, "a"), *b = g_file_get_child(root, "b");
	GFile *deep = g_file_resolve_relative_path(a, "in/deep"), *note = g_file_get_child(deep, "note.txt");
	GFile *copied = g_file_resolve_relative_path(b, "in/deep/note.txt"), *c = g_file_get_child(root, "c");
	GError *error = NULL;
	g_assert(g_file_make_directory_with_parents(deep, NULL, NULL));
	g_assert(g_file_replace_contents(note, "one", 3, NULL, FALSE, 0, NULL, NULL, NULL));
	g_assert(inside(deep, a) && inside(a, a) && !inside(a, deep));
	g_assert(copy_tree(a, b, FALSE, NULL) && g_file_query_exists(copied, NULL));
	g_assert(!copy_tree(a, b, FALSE, &error) && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS));
	g_clear_error(&error);
	g_assert(g_file_replace_contents(note, "two", 3, NULL, FALSE, 0, NULL, NULL, NULL));
	g_assert(!copy_tree(note, copied, FALSE, NULL) && copy_tree(note, copied, TRUE, NULL));
	g_assert(g_file_load_contents(copied, NULL, &p, NULL, NULL, NULL) && !strcmp(p, "two"));
	g_free(p);
	g_assert(move_tree(b, c, FALSE, NULL) && !g_file_query_exists(b, NULL) && is_dir(c));
	GFile *name = copy_name(deep, "note.txt"), *bare = copy_name(deep, "none");
	p = g_file_get_basename(name);
	g_assert(!strcmp(p, "note copy.txt"));
	g_free(p);
	g_assert(g_file_copy(note, name, 0, NULL, NULL, NULL, NULL));
	g_object_unref(name);
	name = copy_name(deep, "note.txt");
	p = g_file_get_basename(name);
	g_assert(!strcmp(p, "note copy 2.txt"));
	g_free(p);
	p = g_file_get_basename(bare);
	g_assert(!strcmp(p, "none copy"));
	g_free(p);
	char *stem = archive_stem("Photos.TAR.gz"), *zip = archive_stem("a.zip");
	GFile *one = free_name(deep, "fresh", ".zip"), *two = free_name(deep, "note", ".txt");
	g_assert(!strcmp(stem, "Photos") && !strcmp(zip, "a") && !archive_stem("notes.txt") && !archive_stem(".zip"));
	p = g_file_get_basename(two);
	g_assert(!strcmp(p, "note 2.txt") && !g_file_query_exists(one, NULL));
	g_free(p);
	g_free(stem);
	g_free(zip);
	g_object_unref(one);
	g_object_unref(two);
	struct tally sum = {0, 0}; /* a, c, two times in and deep, three files of three bytes */
	tally_tree(root, NULL, &sum);
	g_assert(sum.bytes == 9 && sum.items == 9);
	char *never = time_text(0), *once = time_text(86400 * 365);
	g_assert(!never[0] && strstr(once, "1971"));
	g_free(never);
	g_free(once);
	struct batch plain = {0}; /* emptying, as for the Trash: the folder stays, with nothing in it */
	struct job empty = {c, NULL, TRUE};
	struct tally left = {0, 0};
	g_assert(job_run(&plain, &empty, NULL) && is_dir(c));
	tally_tree(c, NULL, &left);
	g_assert(left.items == 0);
	g_assert(delete_tree(root, NULL) && !g_file_query_exists(root, NULL));
	g_free(tmp);
	g_print("vola-files: self-test passed\n");
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--test")) {
		self_test();
		return 0;
	}
	g_set_prgname("vola-files"); /* the window's application id: the dock finds vola-files.desktop by it */
	gtk_init(&argc, &argv);
	icons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	kept = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, kept_free);
	static const char *const plain[] = {"icons", "open", "rename", "trash", "folder", NULL};
	if (argc > 2 && !strcmp(argv[1], "--desktop") && g_strv_contains(plain, argv[2]))
		return desktop_verb(argc, argv);
	build();
	if (argc > 1 && !strcmp(argv[1], "--empty-trash")) { /* from the dock's menu: ask, empty, leave */
		cmd_empty_trash();
		return 0;
	}
	if (argc > 3 && !strcmp(argv[1], "--desktop")) {
		/* The verbs that need this window's code, with the window out of sight. drop: files
		 * let go on the desktop, or on a folder there, are moved on one disk and copied from
		 * another, as a drop on the window; what is there already is asked about. */
		const char *verb = argv[2];
		gboolean into = !strcmp(verb, "drop") || !strcmp(verb, "paste"); /* the first name is the folder */
		struct drop d = {NULL, TRUE};
		GFile *first = g_file_new_for_commandline_arg(argv[3]);
		dir = into ? first : g_file_get_parent(first);
		char *here = dir ? disk_of(dir) : NULL;
		for (int i = into ? 4 : 3; i < argc && here; i++) {
			GFile *f = g_file_new_for_commandline_arg(argv[i]);
			char *there = disk_of(f);
			if (there)
				d.files = g_list_append(d.files, g_object_ref(f));
			d.move &= there && !strcmp(there, here);
			g_free(there);
			g_object_unref(f);
		}
		g_free(here);
		given = into ? NULL : d.files;
		if (!strcmp(verb, "drop") && d.files && is_dir(dir)) {
			transfer(d.files, d.move);
		} else if (!strcmp(verb, "paste") && is_dir(dir)) {
			/* Wayland shows the clipboard to the window that has the keyboard, and this run has
			 * none: wl-paste reads it. After a cut it is emptied, as clip_received() does. */
			char *read[] = {"wl-paste", "-n", "-t", "x-special/gnome-copied-files", NULL}, *text = NULL;
			gboolean cut = FALSE;
			if (g_spawn_sync(NULL, read, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &text, NULL, NULL, NULL) && text) {
				GList *files = clip_parse(text, &cut);
				if (files)
					transfer(files, cut);
				if (cut)
					g_spawn_command_line_async("wl-copy -c", NULL);
			}
			g_free(text);
		} else if (given && !strcmp(verb, "look")) {
			cmd_look();
		} else if (given && !strcmp(verb, "info")) {
			cmd_info();
		} else if (given && !strcmp(verb, "compress")) {
			cmd_compress();
		}
		/* until the work is done and the window that shows a file is closed */
		for (gboolean more = TRUE; more;) {
			GList *all = gtk_window_list_toplevels();
			more = busy;
			for (GList *l = all; l; l = l->next)
				more |= l->data != (gpointer)window && gtk_widget_get_visible(l->data);
			g_list_free(all);
			if (more)
				gtk_main_iteration();
		}
		return 0;
	}
	gboolean unpack = argc > 2 && !strcmp(argv[1], "--unpack");
	if (unpack)
		argv[1] = argv[2];
	GFile *start = argc > 1 && !strcmp(argv[1], "--trash") ? trash_dir() :
		argc > 1 ? g_file_new_for_commandline_arg(argv[1]) : home_dir();
	GFile *archive = unpack ? g_object_ref(start) : NULL;
	if (argc > 1 && !strcmp(argv[1], "--trash"))
		g_file_make_directory_with_parents(start, NULL, NULL);
	if (!is_dir(start)) { /* a file: show the folder it is in */
		GFile *parent = g_file_get_parent(start);
		g_object_unref(start);
		start = parent && is_dir(parent) ? parent : home_dir();
	}
	gtk_widget_show_all(window);
	char *kept = g_build_filename(g_get_user_config_dir(), "vola", "filesview", NULL);
	as_list = g_file_test(kept, G_FILE_TEST_EXISTS);
	g_free(kept);
	gtk_stack_set_visible_child_name(GTK_STACK(views), as_list ? "list" : "icons");
	go(start, FALSE);
	if (archive)
		extract(archive);
	gtk_widget_grab_focus(current());
	publish_menus();
	gtk_main();
	return 0;
}
