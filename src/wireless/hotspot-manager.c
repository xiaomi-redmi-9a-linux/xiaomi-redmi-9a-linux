#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct hotspot_app {
	GtkWidget *window;
	GtkWidget *status_title;
	GtkWidget *status_sub;
	GtkWidget *btn_toggle;
	GtkWidget *entry_ssid;
	GtkWidget *entry_psk;
	GtkWidget *combo_chan;
	GtkWidget *clients_label;
	bool active;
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

static void load_config(struct hotspot_app *app)
{
	FILE *fp = fopen("/etc/hostapd/hostapd-ap0.conf", "r");
	if (!fp)
		return;
	char line[256];
	while (fgets(line, sizeof(line), fp)) {
		line[strcspn(line, "\r\n")] = '\0';
		if (strncmp(line, "ssid=", 5) == 0) {
			gtk_entry_set_text(GTK_ENTRY(app->entry_ssid), line + 5);
		} else if (strncmp(line, "wpa_passphrase=", 15) == 0) {
			gtk_entry_set_text(GTK_ENTRY(app->entry_psk), line + 15);
		} else if (strncmp(line, "channel=", 8) == 0) {
			const char *ch = line + 8;
			if (strcmp(ch, "1") == 0) gtk_combo_box_set_active(GTK_COMBO_BOX(app->combo_chan), 0);
			else if (strcmp(ch, "6") == 0) gtk_combo_box_set_active(GTK_COMBO_BOX(app->combo_chan), 1);
			else gtk_combo_box_set_active(GTK_COMBO_BOX(app->combo_chan), 2);
		}
	}
	fclose(fp);
}

static void refresh_ui(struct hotspot_app *app)
{
	char out[2048];
	char *st_argv[] = {"/usr/local/bin/wifi-hotspot", "status", NULL};
	app->active = run_cmd_out(st_argv, out, sizeof(out));

	const char *ssid = gtk_entry_get_text(GTK_ENTRY(app->entry_ssid));
	if (app->active) {
		char sub[256];
		snprintf(sub, sizeof(sub), "SSID: %s  •  ap0 @ 192.168.43.1", ssid && *ssid ? ssid : "Redmi9A-Linux");
		gtk_label_set_text(GTK_LABEL(app->status_title), "Hotspot: Active");
		gtk_label_set_text(GTK_LABEL(app->status_sub), sub);
		gtk_button_set_label(GTK_BUTTON(app->btn_toggle), "Turn Off Hotspot");
	} else {
		gtk_label_set_text(GTK_LABEL(app->status_title), "Hotspot: Off");
		gtk_label_set_text(GTK_LABEL(app->status_sub), "Configure SSID & password below, then tap Turn On");
		gtk_button_set_label(GTK_BUTTON(app->btn_toggle), "Turn On Hotspot");
	}

	/* Read connected stations / DHCP leases */
	if (app->active) {
		char leases[2048] = "";
		FILE *fp = fopen("/var/lib/misc/dnsmasq.leases", "r");
		if (fp) {
			char line[256];
			while (fgets(line, sizeof(line), fp)) {
				unsigned long ts = 0;
				char mac[32], ip[64], host[64];
				if (sscanf(line, "%lu %31s %63s %63s", &ts, mac, ip, host) >= 4) {
					char row[180];
					snprintf(row, sizeof(row), "• %s (%s) — %s\n", host, ip, mac);
					if (strlen(leases) + strlen(row) + 1 < sizeof(leases))
						strcat(leases, row);
				}
			}
			fclose(fp);
		}
		gtk_label_set_text(GTK_LABEL(app->clients_label),
		                   leases[0] ? leases : "No devices connected yet.");
	} else {
		gtk_label_set_text(GTK_LABEL(app->clients_label), "Hotspot is off.");
	}
}

static void on_toggle_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct hotspot_app *app = user_data;
	char out[512];
	char *argv[] = {"doas", "/usr/local/bin/wifi-hotspot", app->active ? "off" : "on", NULL};
	run_cmd_out(argv, out, sizeof(out));
	refresh_ui(app);
}

static void on_save_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct hotspot_app *app = user_data;
	const char *ssid = gtk_entry_get_text(GTK_ENTRY(app->entry_ssid));
	const char *psk = gtk_entry_get_text(GTK_ENTRY(app->entry_psk));
	if (!ssid || !*ssid || !psk || strlen(psk) < 8) {
		gtk_label_set_text(GTK_LABEL(app->status_sub), "Error: SSID required & password must be >= 8 chars");
		return;
	}
	int cidx = gtk_combo_box_get_active(GTK_COMBO_BOX(app->combo_chan));
	const char *chan = (cidx == 0) ? "1" : (cidx == 1 ? "6" : "11");

	char out[512];
	char *argv[] = {"doas", "/usr/local/bin/wifi-hotspot-ctl", (char *)ssid, (char *)psk, (char *)chan, NULL};
	if (run_cmd_out(argv, out, sizeof(out))) {
		if (app->active) {
			char *off_argv[] = {"doas", "/usr/local/bin/wifi-hotspot", "off", NULL};
			char *on_argv[] = {"doas", "/usr/local/bin/wifi-hotspot", "on", NULL};
			run_cmd_out(off_argv, out, sizeof(out));
			run_cmd_out(on_argv, out, sizeof(out));
		}
		refresh_ui(app);
		gtk_label_set_text(GTK_LABEL(app->status_sub), "Saved hotspot settings!");
	}
}

static void on_show_pw_toggled(GtkToggleButton *tb, gpointer user_data)
{
	gtk_entry_set_visibility(GTK_ENTRY(user_data), gtk_toggle_button_get_active(tb));
}

static void on_refresh_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	refresh_ui((struct hotspot_app *)user_data);
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);

	struct hotspot_app app;
	memset(&app, 0, sizeof(app));

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"window, dialog, menu, popover { background-color: #101318; color: #f0f3f7; }"
		"menuitem { background-color: #181d26; color: #f0f3f7; padding: 12px 14px; font-size: 16px; }"
		"menuitem:hover { background-color: #1a73e8; color: #ffffff; }"
		"button { background: #1d222b; color: #f0f3f7; border: 1px solid #303846; border-radius: 12px; padding: 12px 14px; font-size: 16px; box-shadow: none; }"
		"button:active { background: #1a73e8; }"
		".card { background: #181d26; border: 1px solid #2b3342; border-radius: 14px; padding: 14px; }"
		"entry { background: #181d26; color: #ffffff; border: 1px solid #3a4457; border-radius: 10px; padding: 10px; font-size: 16px; }"
		"checkbutton { color: #e8ecf2; font-size: 15px; }"
		"checkbutton check { background: #1d222b; border: 1px solid #4a5568; min-width: 20px; min-height: 20px; }"
		"label { color: #e8ecf2; font-size: 15px; }",
		-1, NULL);
	gtk_style_context_add_provider_for_screen(
		gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
		GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(app.window), "Wi-Fi Hotspot");
	gtk_window_set_default_size(GTK_WINDOW(app.window), 720, 1400);
	g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

	GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(root), 12);
	gtk_container_add(GTK_CONTAINER(app.window), root);

	GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *title = gtk_label_new("Wi-Fi Hotspot");
	PangoAttrList *attrs = pango_attr_list_new();
	pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
	pango_attr_list_insert(attrs, pango_attr_scale_new(1.35));
	gtk_label_set_attributes(GTK_LABEL(title), attrs);
	pango_attr_list_unref(attrs);
	GtkWidget *btn_ref = gtk_button_new_with_label("Refresh");
	g_signal_connect(btn_ref, "clicked", G_CALLBACK(on_refresh_clicked), &app);
	gtk_box_pack_start(GTK_BOX(hdr), title, FALSE, FALSE, 4);
	gtk_box_pack_end(GTK_BOX(hdr), btn_ref, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(root), hdr, FALSE, FALSE, 0);

	/* Status Card */
	GtkWidget *card1 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(card1), "card");
	app.status_title = gtk_label_new("Hotspot");
	gtk_label_set_xalign(GTK_LABEL(app.status_title), 0.0);
	app.status_sub = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(app.status_sub), 0.0);
	app.btn_toggle = gtk_button_new_with_label("Turn On Hotspot");
	g_signal_connect(app.btn_toggle, "clicked", G_CALLBACK(on_toggle_clicked), &app);
	gtk_box_pack_start(GTK_BOX(card1), app.status_title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card1), app.status_sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card1), app.btn_toggle, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(root), card1, FALSE, FALSE, 0);

	/* Config Card */
	GtkWidget *card2 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(card2), "card");
	GtkWidget *lbl_s = gtk_label_new("Hotspot Name (SSID)");
	gtk_label_set_xalign(GTK_LABEL(lbl_s), 0.0);
	app.entry_ssid = gtk_entry_new();
	GtkWidget *lbl_p = gtk_label_new("Password (WPA2-PSK, min 8 chars)");
	gtk_label_set_xalign(GTK_LABEL(lbl_p), 0.0);
	app.entry_psk = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(app.entry_psk), FALSE);
	GtkWidget *show_cb = gtk_check_button_new_with_label("Show password");
	g_signal_connect(show_cb, "toggled", G_CALLBACK(on_show_pw_toggled), app.entry_psk);

	GtkWidget *lbl_c = gtk_label_new("Wi-Fi Channel");
	gtk_label_set_xalign(GTK_LABEL(lbl_c), 0.0);
	app.combo_chan = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app.combo_chan), "Channel 1 (2412 MHz)");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app.combo_chan), "Channel 6 (2437 MHz)");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app.combo_chan), "Channel 11 (2462 MHz)");
	gtk_combo_box_set_active(GTK_COMBO_BOX(app.combo_chan), 2);

	GtkWidget *btn_save = gtk_button_new_with_label("Save Settings");
	g_signal_connect(btn_save, "clicked", G_CALLBACK(on_save_clicked), &app);

	gtk_box_pack_start(GTK_BOX(card2), lbl_s, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), app.entry_ssid, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), lbl_p, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), app.entry_psk, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), show_cb, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), lbl_c, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), app.combo_chan, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card2), btn_save, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(root), card2, FALSE, FALSE, 0);

	/* Connected Clients Card */
	GtkWidget *card3 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(card3), "card");
	GtkWidget *lbl_cl = gtk_label_new("Connected Devices");
	gtk_label_set_xalign(GTK_LABEL(lbl_cl), 0.0);
	app.clients_label = gtk_label_new("Hotspot is off.");
	gtk_label_set_xalign(GTK_LABEL(app.clients_label), 0.0);
	gtk_box_pack_start(GTK_BOX(card3), lbl_cl, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card3), app.clients_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(root), card3, FALSE, FALSE, 0);

	load_config(&app);
	refresh_ui(&app);
	gtk_widget_show_all(app.window);

	gtk_main();
	return 0;
}
