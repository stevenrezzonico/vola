/* vola-bar, Wayland: the window list's events, the bar's and the dock's surfaces.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- windows --------------------------------------------------------------- */

static bool windows_dirty; /* since the last "done": something the bar or the dock shows */
static void toplevel_title(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
	struct toplevel *t = data;
	snprintf(t->title, sizeof t->title, "%s", title);
	windows_dirty |= !t->app[0]; /* shown only for a window without an application id */
}
static void toplevel_app_id(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *app)
{
	struct toplevel *t = data;
	snprintf(t->app, sizeof t->app, "%s", app);
	windows_dirty = true;
	/* A message window (src/vola-dialog.c) is no application: no icon in the dock, no name
	 * in the bar. It leaves the list here; toplevel_closed() frees it. */
	for (struct toplevel **p = &toplevels; !strcmp(app, "vola-dialog") && *p; p = &(*p)->next) {
		if (*p == t) {
			*p = t->next;
			break;
		}
	}
}
static void toplevel_output(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
static void toplevel_state(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *states)
{
	struct toplevel *t = data;
	uint32_t *s;
	windows_dirty = true;
	t->active = t->minimized = t->maximized = false;
	wl_array_for_each(s, states) {
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED)
			t->active = true;
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED)
			t->minimized = true;
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED)
			t->maximized = true;
	}
}
/* The windows changed: the dock may have another icon, the bar another name and titles. */
static void windows_changed(void)
{
	if (!bar.surface) /* windows that were open before the bar: bar_create() reads the kept ones first */
		return;
	dock_build();
	if (!titles_dbus && !menu.open)
		titles_update();
	dirty = true;
}
static void toplevel_done(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	if (!windows_dirty)
		return; /* a new title only: terminals and browsers send many */
	windows_dirty = false;
	windows_changed();
}
static void toplevel_closed(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	for (struct toplevel **p = &toplevels; *p; p = &(*p)->next) {
		if (*p == data) {
			*p = (*p)->next;
			break;
		}
	}
	zwlr_foreign_toplevel_handle_v1_destroy(h);
	free(data);
	if (menu.open && !menu.dbus)
		menu_close(); /* its lines may name the window that is gone */
	windows_changed();
}
static void toplevel_parent(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
		struct zwlr_foreign_toplevel_handle_v1 *parent) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
	toplevel_title, toplevel_app_id, toplevel_output, toplevel_output,
	toplevel_state, toplevel_done, toplevel_closed, toplevel_parent,
};

static void manager_toplevel(void *data, struct zwlr_foreign_toplevel_manager_v1 *m,
		struct zwlr_foreign_toplevel_handle_v1 *h)
{
	struct toplevel *t = calloc(1, sizeof *t);
	if (!t)
		die("out of memory");
	t->handle = h;
	struct toplevel **p = &toplevels;
	while (*p)
		p = &(*p)->next; /* in opening order */
	*p = t;
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &toplevel_listener, t);
}
static void manager_finished(void *data, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {manager_toplevel, manager_finished};

/* --- surfaces -------------------------------------------------------------- */

static void bar_create(void);

static void bar_destroy(void)
{
	if (!bar.surface)
		return;
	menu_close();
	if (dock.edge) {
		wp_viewport_destroy(dock.edge_viewport);
		zwlr_layer_surface_v1_destroy(dock.edge_layer);
		wl_surface_destroy(dock.edge);
		dock.edge = NULL;
	}
	if (dock.surface) {
		zwlr_layer_surface_v1_destroy(dock.layer);
		wl_surface_destroy(dock.surface);
		buffer_free(&dock.buffers[0]);
		buffer_free(&dock.buffers[1]);
		dock.surface = NULL;
		dock.layer = NULL;
		dock.width = dock.asked = 0;
	}
	zwlr_layer_surface_v1_destroy(bar.layer);
	wl_surface_destroy(bar.surface);
	buffer_free(&bar.buffers[0]);
	buffer_free(&bar.buffers[1]);
	memset(&bar, 0, sizeof bar);
	pointer_surface = NULL;
	nseg = 0;
}

static void bar_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	bar.width = (int)w;
	dirty = true;
}
static void dock_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	dock.width = (int)w;
	dock.dirty = true;
}
static void bar_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	bar_destroy();
	bar_create();
}
static const struct zwlr_layer_surface_v1_listener bar_listener = {bar_configure, bar_closed};
static const struct zwlr_layer_surface_v1_listener dock_listener = {dock_configure, bar_closed};
static void edge_configure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial, uint32_t w, uint32_t h)
{
	zwlr_layer_surface_v1_ack_configure(l, serial);
	if (!dock.edge_buffer)
		dock.edge_buffer = wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixel_manager, 0, 0, 0, 0);
	wl_surface_attach(dock.edge, dock.edge_buffer, 0, 0);
	wp_viewport_set_destination(dock.edge_viewport, (int32_t)(w ? w : 1), (int32_t)(h ? h : 1));
	wl_surface_commit(dock.edge);
}
static const struct zwlr_layer_surface_v1_listener edge_listener = {edge_configure, bar_closed};

/* The bar and the dock go on the first screen. The bar keeps its strip at the top; the
 * dock keeps its panel's height at the bottom, and is above the windows so that the
 * name over an icon shows. */
static void bar_create(void)
{
	if (bar.surface || !outputs)
		return;
	bar.out = outputs;
	bar.hover = -1;
	bar.surface = wl_compositor_create_surface(compositor);
	bar.layer = zwlr_layer_shell_v1_get_layer_surface(shell, bar.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "panel");
	zwlr_layer_surface_v1_add_listener(bar.layer, &bar_listener, NULL);
	zwlr_layer_surface_v1_set_size(bar.layer, 0, HEIGHT);
	zwlr_layer_surface_v1_set_anchor(bar.layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
	zwlr_layer_surface_v1_set_exclusive_zone(bar.layer, HEIGHT);
	wl_surface_commit(bar.surface);

	dock.surface = wl_compositor_create_surface(compositor);
	dock.layer = zwlr_layer_shell_v1_get_layer_surface(shell, dock.surface, bar.out->wl,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock");
	zwlr_layer_surface_v1_add_listener(dock.layer, &dock_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(dock.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
	zwlr_layer_surface_v1_set_exclusive_zone(dock.layer, cfg.hide ? 0 : dock_panel_h() + DOCK_EDGE + 4);
	dock.up = false;
	dock.asked = 0;
	dock.slide = dock_hides() ? dock_h() : 0;
	if (cfg.hide && pixel_manager && viewporter) { /* the whole bottom edge calls the dock up, as wide as the screen */
		dock.edge = wl_compositor_create_surface(compositor);
		dock.edge_viewport = wp_viewporter_get_viewport(viewporter, dock.edge);
		dock.edge_layer = zwlr_layer_shell_v1_get_layer_surface(shell, dock.edge, bar.out->wl,
			ZWLR_LAYER_SHELL_V1_LAYER_TOP, "dock-edge");
		zwlr_layer_surface_v1_add_listener(dock.edge_layer, &edge_listener, NULL);
		zwlr_layer_surface_v1_set_size(dock.edge_layer, 0, 2);
		zwlr_layer_surface_v1_set_anchor(dock.edge_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
		wl_surface_commit(dock.edge);
	}
	if (!dock.napps)
		pins_load();
	dock_build(); /* sets the size and commits */
}

static void bg_destroy(struct output *o)
{
	if (!o->bg)
		return;
	if (desk.out == o) {
		desk_clear();
		desk.out = NULL;
	}
	if (pointer_surface == o->bg)
		pointer_surface = NULL;
	if (o->bg_buffer)
		wl_buffer_destroy(o->bg_buffer);
	wp_viewport_destroy(o->bg_viewport);
	zwlr_layer_surface_v1_destroy(o->bg_layer);
	wl_surface_destroy(o->bg);
	o->bg = NULL;
	o->bg_buffer = NULL;
	o->w = o->h = 0;
}
