/* vola-dialog: one small window that tells, asks, or takes a line of text or a password.
 * For scripts and for the other programs of Vola. It runs only while its window is open.
 *
 * usage: vola-dialog [--icon NAME] --text HEADING [--detail TEXT] [--button LABEL]...
 *                    [--entry [TEXT] | --secret] [--doas COMMAND [ARGUMENT]...]
 *        vola-dialog --pick TITLE ICON:LABEL...
 *        vola-dialog --test
 *
 *   --pick    a row of pictures, each with a short label under it, to choose one from.
 *             Exit status: which one, 0 for the first; Esc or the close button: how many
 *             there are.
 *   --button  the first one is the main button (Enter); without any: "OK", and with a text
 *             field or --doas: "OK" and "Cancel"
 *   --entry   a line of text, which the main button prints; --secret hides what is typed
 *   --doas    must come last: a password field, and the main button runs the command as
 *             root with it (through doas, which decides). A wrong password asks again.
 *
 * Exit status: which button, 0 for the first; Esc or the close button count as the second
 * button (as the only one when there is one). With --doas and the main button: the status
 * of the command.
 *
 * Examples:
 *   vola-dialog --icon dialog-warning --text "The disk is almost full"
 *   vola-dialog --text "Empty the Trash?" --detail "You cannot undo this." --button Empty --button Cancel
 *   name=$(vola-dialog --text "Name of the new folder" --entry "untitled") || exit
 *   vola-dialog --text "Log in automatically" --doas /usr/local/sbin/autologin on
 *   vola-dialog --pick Screenshot vola-shot-screen:"Entire Screen" vola-shot-area:Selection
 */
#define _GNU_SOURCE
#include <poll.h>
#include <pty.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#include <gtk/gtk.h>

enum { BUTTONS = 4, ICON = 56, WIDTH = 300, PICK = 40 };

struct options {
	const char *icon, *text, *detail, *entry, *buttons[BUTTONS];
	int nbuttons;
	bool field, secret;
	char **command; /* for doas; NULL without --doas */
};

static struct options opt;
static GtkWidget *entry, *error;
static int answer = -1;

/* --- the command line ------------------------------------------------------------ */

/* False for a command line that is not as the usage says. */
static bool parse(int argc, char **argv, struct options *o)
{
	memset(o, 0, sizeof *o);
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
		if (!strcmp(a, "--doas")) {
			if (!value)
				return false;
			o->command = &argv[i + 1];
			o->field = o->secret = true;
			break; /* the rest is the command */
		} else if (!strcmp(a, "--secret")) {
			o->field = o->secret = true;
		} else if (!strcmp(a, "--entry")) {
			o->field = true;
			if (value && strncmp(value, "--", 2))
				o->entry = value, i++;
		} else if (!value) {
			return false;
		} else if (!strcmp(a, "--icon")) {
			o->icon = value, i++;
		} else if (!strcmp(a, "--text")) {
			o->text = value, i++;
		} else if (!strcmp(a, "--detail")) {
			o->detail = value, i++;
		} else if (!strcmp(a, "--button") && o->nbuttons < BUTTONS) {
			o->buttons[o->nbuttons++] = value, i++;
		} else {
			return false;
		}
	}
	if (!o->text)
		return false;
	if (!o->nbuttons) {
		o->buttons[o->nbuttons++] = "OK";
		if (o->field)
			o->buttons[o->nbuttons++] = "Cancel";
	}
	if (!o->icon)
		o->icon = o->command ? "dialog-password" : "dialog-information";
	return true;
}

/* --- a command as root ------------------------------------------------------------- */

/* Run "doas COMMAND" on a terminal of its own and type the password when doas asks for
 * it: doas takes a password from a terminal only. Returns the status of the command;
 * *wrong is set when doas did not accept the password.
 * shortcut: the window waits for the command (30 seconds at most between two outputs).
 * Run long work in the background of the command, or give this a progress line. */
static int run_doas(char **command, const char *password, bool *wrong)
{
	int count = 0, fd, status = 0;
	while (command[count])
		count++;
	char **argv = g_new0(char *, count + 2);
	argv[0] = "doas";
	memcpy(argv + 1, command, (size_t)count * sizeof *argv);
	pid_t pid = forkpty(&fd, NULL, NULL, NULL);
	if (pid == 0) {
		execvp("doas", argv);
		_exit(127);
	}
	g_free(argv);
	if (pid < 0)
		return 127;
	char out[2048];
	size_t n = 0;
	bool sent = false;
	for (;;) {
		struct pollfd p = {fd, POLLIN, 0};
		if (poll(&p, 1, 30000) <= 0) {
			kill(pid, SIGTERM);
			break;
		}
		ssize_t got = read(fd, out + n, sizeof out - 1 - n);
		if (got <= 0)
			break; /* the command ended */
		n += (size_t)got;
		out[n] = 0;
		/* Only the question of doas itself, "doas (me@host) password: ": a command that
		 * prints the word must not get the password as its input. */
		const char *asks = sent ? NULL : strstr(out, "doas (");
		if (asks && strstr(asks, ") password: ")) {
			if (write(fd, password, strlen(password)) < 0 || write(fd, "\n", 1) < 0)
				break;
			sent = true;
			n = 0;
		} else if (n > sizeof out / 2) {
			memmove(out, out + n - 64, 64); /* keep the end: a message may be cut in two */
			n = 64;
		}
	}
	out[n] = 0;
	waitpid(pid, &status, 0);
	close(fd);
	*wrong = sent && strstr(out, "Authentication failed") != NULL;
	return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

/* --- the window ------------------------------------------------------------------ */

static void finish(int which)
{
	answer = which;
	gtk_main_quit();
}

static void clicked(GtkButton *button, gpointer which)
{
	int n = GPOINTER_TO_INT(which);
	if (n != 0 || !opt.field) {
		finish(n);
		return;
	}
	const char *typed = gtk_entry_get_text(GTK_ENTRY(entry));
	if (!opt.command) {
		puts(typed);
		finish(0);
		return;
	}
	bool wrong = false;
	char *password = g_strdup(typed);
	int status = run_doas(opt.command, password, &wrong);
	explicit_bzero(password, strlen(password));
	g_free(password);
	gtk_entry_set_text(GTK_ENTRY(entry), "");
	if (!wrong) {
		finish(status);
		return;
	}
	gtk_label_set_text(GTK_LABEL(error), "Wrong password. Try again.");
	gtk_widget_grab_focus(entry);
}

static gboolean key_pressed(GtkWidget *window, GdkEventKey *e, gpointer data)
{
	if (e->keyval != GDK_KEY_Escape)
		return FALSE;
	finish(opt.nbuttons > 1 ? 1 : 0);
	return TRUE;
}

static gboolean closed(GtkWidget *window, GdkEvent *e, gpointer data)
{
	finish(opt.nbuttons > 1 ? 1 : 0);
	return TRUE;
}

static GtkWidget *label(GtkWidget *box, const char *text, const char *class)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 34);
	gtk_label_set_justify(GTK_LABEL(l), GTK_JUSTIFY_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), class); /* gtk.css has the classes */
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	return l;
}

static void build(void)
{
	GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *icon = gtk_image_new_from_icon_name(opt.icon, GTK_ICON_SIZE_DIALOG);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_window_set_title(GTK_WINDOW(window), "");
	gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(window), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_icon_name(GTK_WINDOW(window), opt.icon);
	gtk_widget_set_size_request(box, WIDTH, -1);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "vd-box");
	gtk_image_set_pixel_size(GTK_IMAGE(icon), ICON);
	gtk_box_pack_start(GTK_BOX(box), icon, FALSE, FALSE, 4);
	label(box, opt.text, "vd-text");
	if (opt.detail)
		label(box, opt.detail, "vd-detail");
	if (opt.field) {
		entry = gtk_entry_new();
		gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
		if (opt.entry)
			gtk_entry_set_text(GTK_ENTRY(entry), opt.entry);
		if (opt.secret) {
			gtk_entry_set_visibility(GTK_ENTRY(entry), FALSE);
			gtk_entry_set_input_purpose(GTK_ENTRY(entry), GTK_INPUT_PURPOSE_PASSWORD);
			gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Password");
		}
		gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 4);
		error = label(box, "", "vd-error");
	}
	/* The main button at the right, as in the other windows. */
	gtk_box_set_homogeneous(GTK_BOX(buttons), TRUE);
	for (int i = 0; i < opt.nbuttons; i++) {
		GtkWidget *b = gtk_button_new_with_label(opt.buttons[i]);
		g_signal_connect(b, "clicked", G_CALLBACK(clicked), GINT_TO_POINTER(i));
		gtk_box_pack_end(GTK_BOX(buttons), b, TRUE, TRUE, 0);
		if (i == 0) {
			gtk_style_context_add_class(gtk_widget_get_style_context(b), "suggested-action");
			gtk_widget_set_can_default(b, TRUE);
			gtk_window_set_default(GTK_WINDOW(window), b);
			if (!opt.field)
				gtk_window_set_focus(GTK_WINDOW(window), b);
		}
	}
	gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 6);
	gtk_container_add(GTK_CONTAINER(window), box);
	g_signal_connect(window, "key-press-event", G_CALLBACK(key_pressed), NULL);
	g_signal_connect(window, "delete-event", G_CALLBACK(closed), NULL);
	gtk_widget_show_all(window);
	if (entry)
		gtk_widget_grab_focus(entry);
}

/* --- a row of pictures to choose one from ---------------------------------------- */

static int npicks;

static void picked(GtkButton *button, gpointer which)
{
	finish(GPOINTER_TO_INT(which));
}

static gboolean pick_key(GtkWidget *window, GdkEventKey *e, gpointer data)
{
	if (e->keyval != GDK_KEY_Escape)
		return FALSE;
	finish(npicks);
	return TRUE;
}

static gboolean pick_closed(GtkWidget *window, GdkEvent *e, gpointer data)
{
	finish(npicks);
	return TRUE;
}

static void build_picks(const char *title, int n, char **items)
{
	GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL), *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	npicks = n;
	gtk_window_set_title(GTK_WINDOW(window), title);
	gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(window), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_style_context_add_class(gtk_widget_get_style_context(row), "vd-picks"); /* gtk.css has the classes */
	for (int i = 0; i < n; i++) {
		const char *colon = strchr(items[i], ':');
		char *name = colon ? g_strndup(items[i], colon - items[i]) : g_strdup(items[i]);
		GtkWidget *b = gtk_button_new(), *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
		GtkWidget *picture = gtk_image_new_from_icon_name(name, GTK_ICON_SIZE_DIALOG), *text = gtk_label_new(colon ? colon + 1 : "");
		gtk_image_set_pixel_size(GTK_IMAGE(picture), PICK);
		gtk_box_pack_start(GTK_BOX(column), picture, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(column), text, FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(b), column);
		gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "vd-pick");
		gtk_widget_set_size_request(b, 112, -1);
		g_signal_connect(b, "clicked", G_CALLBACK(picked), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(row), b, FALSE, FALSE, 0);
		g_free(name);
	}
	gtk_container_add(GTK_CONTAINER(window), row);
	g_signal_connect(window, "key-press-event", G_CALLBACK(pick_key), NULL);
	g_signal_connect(window, "delete-event", G_CALLBACK(pick_closed), NULL);
	gtk_widget_show_all(window);
}

/* --- self-check ------------------------------------------------------------------ */

static int self_test(void)
{
	struct options o;
	char *plain[] = {"vola-dialog", "--text", "Done", NULL};
	g_assert_true(parse(3, plain, &o) && o.nbuttons == 1 && !strcmp(o.buttons[0], "OK") && !o.field);
	char *ask[] = {"vola-dialog", "--icon", "user-trash", "--text", "Empty?", "--detail", "No undo.", "--button", "Empty", "--button", "Cancel", NULL};
	g_assert_true(parse(11, ask, &o) && o.nbuttons == 2 && !strcmp(o.buttons[1], "Cancel") && !strcmp(o.icon, "user-trash"));
	char *name[] = {"vola-dialog", "--text", "Name", "--entry", "untitled", NULL};
	g_assert_true(parse(5, name, &o) && o.field && !o.secret && !strcmp(o.entry, "untitled") && o.nbuttons == 2);
	char *empty[] = {"vola-dialog", "--entry", "--text", "Name", NULL};
	g_assert_true(parse(4, empty, &o) && o.field && !o.entry);
	char *root[] = {"vola-dialog", "--text", "Change it", "--doas", "autologin", "--text", NULL};
	g_assert_true(parse(6, root, &o) && o.secret && !strcmp(o.command[0], "autologin") && !strcmp(o.command[1], "--text"));
	g_assert_cmpstr(o.text, ==, "Change it"); /* what follows --doas is the command's */
	char *none[] = {"vola-dialog", "--detail", "x", NULL}, *cut[] = {"vola-dialog", "--text", NULL}, *odd[] = {"vola-dialog", "--text", "a", "--what", "b", NULL};
	g_assert_false(parse(3, none, &o) || parse(2, cut, &o) || parse(5, odd, &o));
	puts("vola-dialog: self-test passed");
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--test"))
		return self_test();
	if (argc > 3 && !strcmp(argv[1], "--pick")) {
		gtk_init(NULL, NULL);
		build_picks(argv[2], argc - 3, argv + 3);
		gtk_main();
		return answer;
	}
	if (!parse(argc, argv, &opt)) {
		fputs("usage: vola-dialog [--icon NAME] --text HEADING [--detail TEXT] [--button LABEL]...\n"
			"                   [--entry [TEXT] | --secret] [--doas COMMAND [ARGUMENT]...]\n"
			"       vola-dialog --pick TITLE ICON:LABEL...\n", stderr);
		return 2;
	}
	gtk_init(NULL, NULL);
	build();
	gtk_main();
	return answer;
}
