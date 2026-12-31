#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_DEVS 128

struct bt_dev {
	char mac[32];
	char name[128];
	char icon[64];
	bool paired;
	bool trusted;
	bool connected;
};

struct bt_app {
	GtkWidget *window;
	GtkWidget *status_title;
	GtkWidget *status_sub;
	GtkWidget *btn_power;
	GtkWidget *btn_scan;
	GtkWidget *list_box;
	bool powered;
	bool scanning;
	struct bt_dev devs[MAX_DEVS];
	int dev_count;
};

static bool run_cmd_out(char *const argv[], char *out, size_t out_sz)
{
	int pfd[2];
	if (pipe(pfd) < 0)
		return false;
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		return false;
	}
	if (pid == 0) {
		dup2(pfd[1], STDOUT_FILENO);
		dup2(pfd[1], STDERR_FILENO);
		close(pfd[0]);
		close(pfd[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(pfd[1]);
	size_t off = 0;
	while (off + 1 < out_sz) {
		ssize_t n = read(pfd[0], out + off, out_sz - 1 - off);
		if (n <= 0)
			break;
		off += (size_t)n;
	}
	out[off] = '\0';
	close(pfd[0]);
	int st = 0;
	waitpid(pid, &st, 0);
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static bool bt_cmd(const char *a1, const char *a2, char *out, size_t out_sz)
{
	char *argv[6];
	int i = 0;
	argv[i++] = "bluetoothctl";
	if (a1) argv[i++] = (char *)a1;
	if (a2) argv[i++] = (char *)a2;
	argv[i] = NULL;
	return run_cmd_out(argv, out, out_sz);
}

static int cmp_dev_desc(const void *a, const void *b)
{
	const struct bt_dev *da = a;
	const struct bt_dev *db = b;
	if (da->connected != db->connected)
		return db->connected - da->connected;
	if (da->paired != db->paired)
		return db->paired - da->paired;
	return strcasecmp(da->name, db->name);
}

static void refresh_ui(struct bt_app *app);

struct async_op {
	struct bt_app *app;
	char mac[32];
	int action; /* 0=scan, 1=pair+trust+connect, 2=connect, 3=disconnect, 4=remove */
};

static gboolean on_op_done(gpointer data)
{
	struct async_op *op = data;
	if (op->action == 0)
		op->app->scanning = false;
	gtk_widget_set_sensitive(op->app->btn_scan, TRUE);
	refresh_ui(op->app);
	free(op);
	return G_SOURCE_REMOVE;
}

static gpointer worker_thread(gpointer data)
{
	struct async_op *op = data;
	char out[2048];
	if (op->action == 0) {
		char *argv[] = {"bluetoothctl", "--timeout", "6", "scan", "on", NULL};
		run_cmd_out(argv, out, sizeof(out));
	} else if (op->action == 1) {
		bt_cmd("pair", op->mac, out, sizeof(out));
		bt_cmd("trust", op->mac, out, sizeof(out));
		bt_cmd("connect", op->mac, out, sizeof(out));
	} else if (op->action == 2) {
		bt_cmd("trust", op->mac, out, sizeof(out));
		bt_cmd("connect", op->mac, out, sizeof(out));
	} else if (op->action == 3) {
		bt_cmd("disconnect", op->mac, out, sizeof(out));
	} else if (op->action == 4) {
		bt_cmd("remove", op->mac, out, sizeof(out));
	}
	g_idle_add(on_op_done, op);
	return NULL;
}

static void start_async_op(struct bt_app *app, const char *mac, int action, const char *msg)
{
	struct async_op *op = calloc(1, sizeof(*op));
	if (!op) return;
	op->app = app;
	if (mac) snprintf(op->mac, sizeof(op->mac), "%s", mac);
	op->action = action;
	if (action == 0)
		app->scanning = true;
	gtk_widget_set_sensitive(app->btn_scan, FALSE);
	gtk_label_set_text(GTK_LABEL(app->status_sub), msg);
	g_thread_unref(g_thread_new("bt-op", worker_thread, op));
}

static void show_device_dialog(struct bt_app *app, const struct bt_dev *dev)
{
	GtkWidget *dlg = gtk_dialog_new_with_buttons(
		dev->name[0] ? dev->name : dev->mac,
		GTK_WINDOW(app->window),
		GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
		"Cancel", GTK_RESPONSE_CANCEL,
		NULL);
	gtk_window_set_default_size(GTK_WINDOW(dlg), 600, -1);

	if (dev->connected) {
		gtk_dialog_add_button(GTK_DIALOG(dlg), "Disconnect", 3);
	} else if (dev->paired) {
		gtk_dialog_add_button(GTK_DIALOG(dlg), "Connect", 2);
	} else {
		gtk_dialog_add_button(GTK_DIALOG(dlg), "Pair & Connect", 1);
	}
	if (dev->paired || dev->trusted)
		gtk_dialog_add_button(GTK_DIALOG(dlg), "Forget", 4);

	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
	gtk_container_set_border_width(GTK_CONTAINER(box), 16);
	gtk_box_set_spacing(GTK_BOX(box), 10);

	char info[256];
	snprintf(info, sizeof(info), "Address: %s\nStatus: %s%s%s",
	         dev->mac,
	         dev->connected ? "Connected" : (dev->paired ? "Paired" : "Not paired"),
	         dev->trusted ? "  •  Trusted" : "",
	         dev->icon[0] ? "" : "");
	GtkWidget *lbl = gtk_label_new(info);
	gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
	gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);

	gtk_widget_show_all(dlg);
	int resp = gtk_dialog_run(GTK_DIALOG(dlg));
	gtk_widget_destroy(dlg);

	if (resp == 1) {
		start_async_op(app, dev->mac, 1, "Pairing & connecting...");
	} else if (resp == 2) {
		start_async_op(app, dev->mac, 2, "Connecting...");
	} else if (resp == 3) {
		start_async_op(app, dev->mac, 3, "Disconnecting...");
	} else if (resp == 4) {
		start_async_op(app, dev->mac, 4, "Removing device...");
	}
}

static void on_dev_clicked(GtkButton *btn, gpointer user_data)
{
	struct bt_app *app = user_data;
	int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "dev-idx"));
	if (idx >= 0 && idx < app->dev_count)
		show_device_dialog(app, &app->devs[idx]);
}

static void on_power_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct bt_app *app = user_data;
	char out[256];
	bt_cmd("power", app->powered ? "off" : "on", out, sizeof(out));
	refresh_ui(app);
}

static void on_scan_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct bt_app *app = user_data;
	if (!app->powered) {
		char out[256];
		bt_cmd("power", "on", out, sizeof(out));
	}
	start_async_op(app, NULL, 0, "Scanning for Bluetooth devices (6s)...");
}

static void refresh_ui(struct bt_app *app)
{
	char buf[8192];
	app->powered = false;

	if (bt_cmd("show", NULL, buf, sizeof(buf))) {
		if (strstr(buf, "Powered: yes"))
			app->powered = true;
	}

	gtk_button_set_label(GTK_BUTTON(app->btn_power), app->powered ? "Turn Off" : "Turn On");
	gtk_label_set_text(GTK_LABEL(app->status_title),
	                   app->powered ? "Bluetooth: On (MT6631)" : "Bluetooth: Off");
	if (!app->scanning) {
		gtk_label_set_text(GTK_LABEL(app->status_sub),
		                   app->powered ? "Tap Scan to discover nearby devices" : "Turn on Bluetooth to scan and connect");
	}

	app->dev_count = 0;
	if (app->powered && bt_cmd("devices", NULL, buf, sizeof(buf))) {
		char *line = strtok(buf, "\n");
		while (line && app->dev_count < MAX_DEVS) {
			char mac[32] = "", name[128] = "";
			if (sscanf(line, "Device %31s %127[^\n]", mac, name) >= 1 && mac[0]) {
				struct bt_dev *d = &app->devs[app->dev_count++];
				memset(d, 0, sizeof(*d));
				snprintf(d->mac, sizeof(d->mac), "%s", mac);
				snprintf(d->name, sizeof(d->name), "%s", name[0] ? name : mac);
			}
			line = strtok(NULL, "\n");
		}
	}

	for (int i = 0; i < app->dev_count; i++) {
		char info[2048];
		if (bt_cmd("info", app->devs[i].mac, info, sizeof(info))) {
			app->devs[i].paired = strstr(info, "Paired: yes") != NULL;
			app->devs[i].trusted = strstr(info, "Trusted: yes") != NULL;
			app->devs[i].connected = strstr(info, "Connected: yes") != NULL;
			char *ic = strstr(info, "Icon: ");
			if (ic) {
				sscanf(ic + 6, "%63s", app->devs[i].icon);
			}
		}
	}

	if (app->dev_count > 1)
		qsort(app->devs, (size_t)app->dev_count, sizeof(app->devs[0]), cmp_dev_desc);

	GList *children = gtk_container_get_children(GTK_CONTAINER(app->list_box));
	for (GList *l = children; l != NULL; l = l->next)
		gtk_widget_destroy(GTK_WIDGET(l->data));
	g_list_free(children);

	for (int i = 0; i < app->dev_count; i++) {
		struct bt_dev *d = &app->devs[i];
		GtkWidget *btn = gtk_button_new();
		g_object_set_data(G_OBJECT(btn), "dev-idx", GINT_TO_POINTER(i));
		g_signal_connect(btn, "clicked", G_CALLBACK(on_dev_clicked), app);

		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		GtkWidget *lbl_name = gtk_label_new(d->name);
		gtk_label_set_xalign(GTK_LABEL(lbl_name), 0.0);

		char meta[160];
		snprintf(meta, sizeof(meta), "%s  •  %s",
		         d->mac,
		         d->connected ? "Connected" : (d->paired ? "Paired" : "Available"));
		GtkWidget *lbl_meta = gtk_label_new(meta);
		gtk_label_set_xalign(GTK_LABEL(lbl_meta), 0.0);
		gtk_box_pack_start(GTK_BOX(left), lbl_name, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(left), lbl_meta, FALSE, FALSE, 0);

		const char *tag = strstr(d->icon, "audio") ? "Audio" : (d->connected ? "Active" : "");
		GtkWidget *lbl_tag = gtk_label_new(tag);
		gtk_box_pack_start(GTK_BOX(row), left, TRUE, TRUE, 0);
		gtk_box_pack_end(GTK_BOX(row), lbl_tag, FALSE, FALSE, 4);
		gtk_container_add(GTK_CONTAINER(btn), row);
		gtk_box_pack_start(GTK_BOX(app->list_box), btn, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(app->list_box);
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);

	struct bt_app app;
	memset(&app, 0, sizeof(app));

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"window, dialog, messagedialog { background-color: #101318; color: #f0f3f7; }"
		"button { background: #1d222b; color: #f0f3f7; border: 1px solid #303846; border-radius: 12px; padding: 12px 14px; font-size: 16px; box-shadow: none; }"
		"button:active { background: #1a73e8; }"
		".card { background: #181d26; border: 1px solid #2b3342; border-radius: 14px; padding: 14px; }"
		"label { color: #e8ecf2; font-size: 15px; }",
		-1, NULL);
	gtk_style_context_add_provider_for_screen(
		gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
		GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(app.window), "Bluetooth");
	gtk_window_set_default_size(GTK_WINDOW(app.window), 720, 1400);
	g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

	GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_container_set_border_width(GTK_CONTAINER(root), 12);
	gtk_container_add(GTK_CONTAINER(app.window), root);

	GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *title = gtk_label_new("Bluetooth");
	PangoAttrList *attrs = pango_attr_list_new();
	pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
	pango_attr_list_insert(attrs, pango_attr_scale_new(1.35));
	gtk_label_set_attributes(GTK_LABEL(title), attrs);
	pango_attr_list_unref(attrs);
	app.btn_scan = gtk_button_new_with_label("Scan");
	g_signal_connect(app.btn_scan, "clicked", G_CALLBACK(on_scan_clicked), &app);
	gtk_box_pack_start(GTK_BOX(hdr), title, FALSE, FALSE, 4);
	gtk_box_pack_end(GTK_BOX(hdr), app.btn_scan, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(root), hdr, FALSE, FALSE, 0);

	GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(card), "card");
	app.status_title = gtk_label_new("Checking Bluetooth...");
	gtk_label_set_xalign(GTK_LABEL(app.status_title), 0.0);
	app.status_sub = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(app.status_sub), 0.0);
	app.btn_power = gtk_button_new_with_label("Turn On");
	g_signal_connect(app.btn_power, "clicked", G_CALLBACK(on_power_clicked), &app);
	gtk_box_pack_start(GTK_BOX(card), app.status_title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card), app.status_sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card), app.btn_power, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(root), card, FALSE, FALSE, 0);

	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	app.list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_add(GTK_CONTAINER(scroll), app.list_box);
	gtk_box_pack_start(GTK_BOX(root), scroll, TRUE, TRUE, 0);

	gtk_widget_show_all(app.window);
	refresh_ui(&app);

	gtk_main();
	return 0;
}
