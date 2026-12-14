/* vola-bar, windows and applications: the list the compositor sends, grouped by application; starting commands.
 * Included by ../vola-bar.c, which has the types and the state. */

/* --- windows and applications ---------------------------------------------- */

/* Windows of one application are one item in the dock. */
static bool same_app(const struct toplevel *a, const struct toplevel *b)
{
	return a == b || (a->app[0] && !strcmp(a->app, b->app));
}
static struct toplevel *app_first(struct toplevel *t)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (same_app(u, t))
			return u;
	return t;
}
static int app_count(const struct toplevel *t)
{
	int n = 0;
	for (struct toplevel *u = toplevels; u; u = u->next)
		n += same_app(u, t);
	return n;
}
/* The window an application stands for: the focused one, else the first that is not minimized. */
static struct toplevel *app_shown(struct toplevel *t)
{
	struct toplevel *open = NULL;
	for (struct toplevel *u = toplevels; u; u = u->next) {
		if (!same_app(u, t))
			continue;
		if (u->active)
			return u;
		if (!open && !u->minimized)
			open = u;
	}
	return open ? open : app_first(t);
}
/* The application's next window after this one, around the end of the list. */
static struct toplevel *app_next(struct toplevel *t)
{
	for (struct toplevel *u = t->next; u; u = u->next)
		if (same_app(u, t))
			return u;
	return app_first(t);
}
static bool is_window(const struct toplevel *t)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (u == t)
			return true;
	return false;
}
static struct toplevel *active_window(void)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (u->active)
			return u;
	return NULL;
}
/* The first window of the application with this id, or NULL: it is not running. */
static struct toplevel *window_of(const char *id)
{
	for (struct toplevel *u = toplevels; u; u = u->next)
		if (!strcmp(u->app, id))
			return u;
	return NULL;
}

/* An application id that is safe inside a shell command, and so can be looked up and started. */
static bool plain_name(const char *s)
{
	if (!*s || *s == '-')
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && !strchr("._-", *s))
			return false;
	return true;
}

/* Start a command that outlives us and leaves no zombie: fork twice. */
static void spawn(const char *cmd)
{
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			setsid();
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

/* Run a wpctl command on the default output and show the result at once. */
static void set_volume(const char *what)
{
	char cmd[96];
	snprintf(cmd, sizeof cmd, "wpctl %s >/dev/null 2>&1", what);
	if (system(cmd) == 0)
		update_volume();
}

static void show(struct toplevel *t)
{
	if (t->minimized)
		zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
	zwlr_foreign_toplevel_handle_v1_activate(t->handle, seat);
}
