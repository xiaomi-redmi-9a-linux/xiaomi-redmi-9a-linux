#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_NETS 128

struct wifi_net {
	char ssid[128];
	int rssi;
	bool secured;
	bool saved;
	int net_id;
	bool connected;
};

struct wifi_app {
	GtkWidget *window;
	GtkWidget *status_title;
	GtkWidget *status_sub;
	GtkWidget *btn_disconnect;
	GtkWidget *btn_forget_cur;
	GtkWidget *btn_scan;
	GtkWidget *list_box;
	char cur_ssid[128];
	char cur_ip[64];
	int cur_id;
	struct wifi_net nets[MAX_NETS];
	int net_count;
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

static bool wpa_cmd(const char *a1, const char *a2, const char *a3, const char *a4, char *out, size_t out_sz)
{
	char *argv[10];
	int i = 0;
	argv[i++] = "doas";
	argv[i++] = "/sbin/wpa_cli";
	argv[i++] = "-i";
	argv[i++] = "wlan0";
	if (a1) argv[i++] = (char *)a1;
	if (a2) argv[i++] = (char *)a2;
	if (a3) argv[i++] = (char *)a3;
	if (a4) argv[i++] = (char *)a4;
	argv[i] = NULL;
	return run_cmd_out(argv, out, out_sz);
}

static bool has_static_ip(const char *ssid, char *ip_buf, size_t ip_sz, char *gw_buf, size_t gw_sz)
{
	if (!ssid || !*ssid)
		return false;
	FILE *fp = fopen("/etc/network/wifi-static.conf", "r");
	if (!fp)
		return false;
	char line[512];
	bool found = false;
	while (fgets(line, sizeof(line), fp)) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		char s[128], ip[64], gw[64];
		if (sscanf(line, "%127s %63s %63s", s, ip, gw) >= 3 && strcmp(s, ssid) == 0) {
			if (ip_buf) snprintf(ip_buf, ip_sz, "%s", ip);
			if (gw_buf) snprintf(gw_buf, gw_sz, "%s", gw);
			found = true;
			break;
		}
	}
	fclose(fp);
	return found;
}

static const char *signal_bars(int rssi)
{
	if (rssi >= -55) return "▂▄▆█";
	if (rssi >= -67) return "▂▄▆_";
	if (rssi >= -78) return "▂▄__";
	return "▂___";
}

static int cmp_net_desc(const void *a, const void *b)
{
	const struct wifi_net *na = a;
	const struct wifi_net *nb = b;
	if (na->connected != nb->connected)
		return nb->connected - na->connected;
	if (na->saved != nb->saved)
		return nb->saved - na->saved;
	return nb->rssi - na->rssi;
}

static void refresh_ui(struct wifi_app *app);
static gboolean delayed_refresh(gpointer data);

static void connect_new_network(struct wifi_app *app, const char *ssid, const char *psk,
                                bool secured, const char *static_ip, const char *static_gw)
{
	char out[256];
	if (!wpa_cmd("add_network", NULL, NULL, NULL, out, sizeof(out)))
		return;
	int id = atoi(out);
	if (id < 0)
		return;

	char id_str[16], q_ssid[256], q_psk[256];
	snprintf(id_str, sizeof(id_str), "%d", id);
	snprintf(q_ssid, sizeof(q_ssid), "\"%s\"", ssid);
	wpa_cmd("set_network", id_str, "ssid", q_ssid, out, sizeof(out));

	if (secured && psk && *psk) {
		snprintf(q_psk, sizeof(q_psk), "\"%s\"", psk);
		wpa_cmd("set_network", id_str, "psk", q_psk, out, sizeof(out));
	} else {
		wpa_cmd("set_network", id_str, "key_mgmt", "NONE", out, sizeof(out));
	}

	if (static_ip && *static_ip && static_gw && *static_gw) {
		char ip_cidr[80];
		if (strchr(static_ip, '/'))
			snprintf(ip_cidr, sizeof(ip_cidr), "%s", static_ip);
		else
			snprintf(ip_cidr, sizeof(ip_cidr), "%s/24", static_ip);
		char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "set",
		                (char *)ssid, ip_cidr, (char *)static_gw, "1.1.1.1", NULL};
		run_cmd_out(argv, out, sizeof(out));
	} else {
		char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "del", (char *)ssid, NULL};
		run_cmd_out(argv, out, sizeof(out));
	}

	wpa_cmd("enable_network", id_str, NULL, NULL, out, sizeof(out));
	wpa_cmd("select_network", id_str, NULL, NULL, out, sizeof(out));
	wpa_cmd("save_config", NULL, NULL, NULL, out, sizeof(out));
}

static void on_show_pw_toggled(GtkToggleButton *tb, gpointer user_data)
{
	gtk_entry_set_visibility(GTK_ENTRY(user_data), gtk_toggle_button_get_active(tb));
}

static void show_connect_dialog(struct wifi_app *app, const struct wifi_net *net)
{
	GtkWidget *dlg = gtk_dialog_new_with_buttons(
		net->ssid, GTK_WINDOW(app->window),
		GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
		"Cancel", GTK_RESPONSE_CANCEL,
		"Connect", GTK_RESPONSE_ACCEPT,
		NULL);
	gtk_window_set_default_size(GTK_WINDOW(dlg), 620, -1);

	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
	gtk_container_set_border_width(GTK_CONTAINER(box), 16);
	gtk_box_set_spacing(GTK_BOX(box), 12);

	char info[128];
	snprintf(info, sizeof(info), "%s  •  %s (%d dBm)",
	         net->ssid, net->secured ? "WPA/WPA2" : "Open", net->rssi);
	GtkWidget *lbl = gtk_label_new(info);
	gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);

	GtkWidget *pw_entry = NULL;
	if (net->secured && !net->saved) {
		pw_entry = gtk_entry_new();
		gtk_entry_set_placeholder_text(GTK_ENTRY(pw_entry), "Wi-Fi Password");
		gtk_entry_set_visibility(GTK_ENTRY(pw_entry), FALSE);
		gtk_box_pack_start(GTK_BOX(box), pw_entry, FALSE, FALSE, 0);

		GtkWidget *show_cb = gtk_check_button_new_with_label("Show password");
		g_signal_connect(show_cb, "toggled", G_CALLBACK(on_show_pw_toggled), pw_entry);
		gtk_box_pack_start(GTK_BOX(box), show_cb, FALSE, FALSE, 0);
	}

	GtkWidget *ip_entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(ip_entry), "Optional Static IP (e.g. 192.168.1.81/24)");
	GtkWidget *gw_entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(gw_entry), "Optional Gateway (e.g. 192.168.1.1)");

	char ex_ip[64] = "", ex_gw[64] = "";
	if (has_static_ip(net->ssid, ex_ip, sizeof(ex_ip), ex_gw, sizeof(ex_gw))) {
		gtk_entry_set_text(GTK_ENTRY(ip_entry), ex_ip);
		gtk_entry_set_text(GTK_ENTRY(gw_entry), ex_gw);
	}
	gtk_box_pack_start(GTK_BOX(box), ip_entry, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gw_entry, FALSE, FALSE, 0);

	if (net->saved) {
		GtkWidget *forget_btn = gtk_button_new_with_label("Forget Network");
		gtk_dialog_add_action_widget(GTK_DIALOG(dlg), forget_btn, 100);
	}

	gtk_widget_show_all(dlg);
	int resp = gtk_dialog_run(GTK_DIALOG(dlg));

	if (resp == GTK_RESPONSE_ACCEPT) {
		const char *ip_txt = gtk_entry_get_text(GTK_ENTRY(ip_entry));
		const char *gw_txt = gtk_entry_get_text(GTK_ENTRY(gw_entry));
		if (net->saved) {
			char out[256], id_str[16];
			snprintf(id_str, sizeof(id_str), "%d", net->net_id);
			if (ip_txt && *ip_txt && gw_txt && *gw_txt) {
				char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "set",
				                (char *)net->ssid, (char *)ip_txt, (char *)gw_txt, "1.1.1.1", NULL};
				run_cmd_out(argv, out, sizeof(out));
			} else {
				char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "del", (char *)net->ssid, NULL};
				run_cmd_out(argv, out, sizeof(out));
			}
			wpa_cmd("select_network", id_str, NULL, NULL, out, sizeof(out));
		} else {
			const char *psk = pw_entry ? gtk_entry_get_text(GTK_ENTRY(pw_entry)) : "";
			connect_new_network(app, net->ssid, psk, net->secured, ip_txt, gw_txt);
		}
		g_timeout_add(1500, delayed_refresh, app);
	} else if (resp == 100 && net->saved) {
		char out[256], id_str[16];
		snprintf(id_str, sizeof(id_str), "%d", net->net_id);
		wpa_cmd("remove_network", id_str, NULL, NULL, out, sizeof(out));
		wpa_cmd("save_config", NULL, NULL, NULL, out, sizeof(out));
		char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "del", (char *)net->ssid, NULL};
		run_cmd_out(argv, out, sizeof(out));
		refresh_ui(app);
	}
	gtk_widget_destroy(dlg);
}

static void on_net_clicked(GtkButton *btn, gpointer user_data)
{
	struct wifi_app *app = user_data;
	int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "net-idx"));
	if (idx >= 0 && idx < app->net_count)
		show_connect_dialog(app, &app->nets[idx]);
}

static void on_disconnect_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct wifi_app *app = user_data;
	char out[128];
	wpa_cmd("disconnect", NULL, NULL, NULL, out, sizeof(out));
	refresh_ui(app);
}

static void on_forget_cur_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct wifi_app *app = user_data;
	if (app->cur_id >= 0) {
		char out[128], id_str[16];
		snprintf(id_str, sizeof(id_str), "%d", app->cur_id);
		wpa_cmd("remove_network", id_str, NULL, NULL, out, sizeof(out));
		wpa_cmd("save_config", NULL, NULL, NULL, out, sizeof(out));
		char *argv[] = {"doas", "/usr/local/bin/wifi-static-ctl", "del", app->cur_ssid, NULL};
		run_cmd_out(argv, out, sizeof(out));
		refresh_ui(app);
	}
}

static gboolean delayed_refresh(gpointer data)
{
	refresh_ui((struct wifi_app *)data);
	return G_SOURCE_REMOVE;
}

static void on_scan_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct wifi_app *app = user_data;
	char out[128];
	wpa_cmd("scan", NULL, NULL, NULL, out, sizeof(out));
	gtk_label_set_text(GTK_LABEL(app->status_sub), "Scanning nearby networks...");
	g_timeout_add(1800, delayed_refresh, app);
}

static void refresh_ui(struct wifi_app *app)
{
	char buf[8192];
	app->cur_ssid[0] = '\0';
	app->cur_ip[0] = '\0';
	app->cur_id = -1;

	if (wpa_cmd("status", NULL, NULL, NULL, buf, sizeof(buf))) {
		char *line = strtok(buf, "\n");
		while (line) {
			if (strncmp(line, "ssid=", 5) == 0)
				snprintf(app->cur_ssid, sizeof(app->cur_ssid), "%s", line + 5);
			else if (strncmp(line, "id=", 3) == 0)
				app->cur_id = atoi(line + 3);
			line = strtok(NULL, "\n");
		}
	}

	char *ip_argv[] = {"ip", "-4", "-o", "addr", "show", "dev", "wlan0", NULL};
	if (run_cmd_out(ip_argv, buf, sizeof(buf))) {
		char *inet = strstr(buf, "inet ");
		if (inet) {
			inet += 5;
			char *sp = strchr(inet, ' ');
			if (sp) *sp = '\0';
			snprintf(app->cur_ip, sizeof(app->cur_ip), "%s", inet);
		}
	}

	if (app->cur_ssid[0]) {
		char title[192], sub[256], ip_cfg[64];
		bool is_static = has_static_ip(app->cur_ssid, ip_cfg, sizeof(ip_cfg), NULL, 0);
		snprintf(title, sizeof(title), "Connected: %s", app->cur_ssid);
		snprintf(sub, sizeof(sub), "IP: %s  •  %s",
		         app->cur_ip[0] ? app->cur_ip : "Acquiring...",
		         is_static ? "Smart Static IP" : "DHCP");
		gtk_label_set_text(GTK_LABEL(app->status_title), title);
		gtk_label_set_text(GTK_LABEL(app->status_sub), sub);
		gtk_widget_set_sensitive(app->btn_disconnect, TRUE);
		gtk_widget_set_sensitive(app->btn_forget_cur, app->cur_id >= 0);
	} else {
		gtk_label_set_text(GTK_LABEL(app->status_title), "Not Connected");
		gtk_label_set_text(GTK_LABEL(app->status_sub), "Tap Scan or select a Wi-Fi network below");
		gtk_widget_set_sensitive(app->btn_disconnect, FALSE);
		gtk_widget_set_sensitive(app->btn_forget_cur, FALSE);
	}

	/* Parse saved networks */
	char saved_ssids[64][128];
	int saved_ids[64];
	int saved_cnt = 0;
	if (wpa_cmd("list_networks", NULL, NULL, NULL, buf, sizeof(buf))) {
		char *line = strtok(buf, "\n");
		while (line && saved_cnt < 64) {
			int nid = -1;
			char s[128] = "";
			if (sscanf(line, "%d\t%127[^\t]", &nid, s) == 2 && nid >= 0) {
				saved_ids[saved_cnt] = nid;
				snprintf(saved_ssids[saved_cnt], 128, "%s", s);
				saved_cnt++;
			}
			line = strtok(NULL, "\n");
		}
	}

	/* Parse scan results */
	app->net_count = 0;
	if (wpa_cmd("scan_results", NULL, NULL, NULL, buf, sizeof(buf))) {
		char *line = strtok(buf, "\n");
		while (line && app->net_count < MAX_NETS) {
			char bssid[32], flags[128], ssid[128] = "";
			int freq = 0, rssi = -100;
			if (sscanf(line, "%31s\t%d\t%d\t%127s\t%127[^\n]", bssid, &freq, &rssi, flags, ssid) >= 5 && ssid[0]) {
				int existing = -1;
				for (int i = 0; i < app->net_count; i++) {
					if (strcmp(app->nets[i].ssid, ssid) == 0) { existing = i; break; }
				}
				if (existing >= 0) {
					if (rssi > app->nets[existing].rssi)
						app->nets[existing].rssi = rssi;
				} else {
					struct wifi_net *n = &app->nets[app->net_count++];
					memset(n, 0, sizeof(*n));
					snprintf(n->ssid, sizeof(n->ssid), "%s", ssid);
					n->rssi = rssi;
					n->secured = (strstr(flags, "WPA") || strstr(flags, "WEP") || strstr(flags, "SAE"));
					n->net_id = -1;
					n->connected = (strcmp(ssid, app->cur_ssid) == 0);
					for (int k = 0; k < saved_cnt; k++) {
						if (strcmp(saved_ssids[k], ssid) == 0) {
							n->saved = true;
							n->net_id = saved_ids[k];
							break;
						}
					}
				}
			}
			line = strtok(NULL, "\n");
		}
	}

	if (app->net_count > 1)
		qsort(app->nets, (size_t)app->net_count, sizeof(app->nets[0]), cmp_net_desc);

	GList *children = gtk_container_get_children(GTK_CONTAINER(app->list_box));
	for (GList *l = children; l != NULL; l = l->next)
		gtk_widget_destroy(GTK_WIDGET(l->data));
	g_list_free(children);

	for (int i = 0; i < app->net_count; i++) {
		struct wifi_net *n = &app->nets[i];
		GtkWidget *btn = gtk_button_new();
		g_object_set_data(G_OBJECT(btn), "net-idx", GINT_TO_POINTER(i));
		g_signal_connect(btn, "clicked", G_CALLBACK(on_net_clicked), app);

		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		GtkWidget *lbl_ssid = gtk_label_new(n->ssid);
		gtk_label_set_xalign(GTK_LABEL(lbl_ssid), 0.0);
		char meta[128];
		snprintf(meta, sizeof(meta), "%s%s%s",
		         n->secured ? "WPA/WPA2" : "Open",
		         n->saved ? "  •  Saved" : "",
		         n->connected ? "  •  Connected" : "");
		GtkWidget *lbl_meta = gtk_label_new(meta);
		gtk_label_set_xalign(GTK_LABEL(lbl_meta), 0.0);
		gtk_box_pack_start(GTK_BOX(left), lbl_ssid, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(left), lbl_meta, FALSE, FALSE, 0);

		char sig[32];
		snprintf(sig, sizeof(sig), "%s %d", signal_bars(n->rssi), n->rssi);
		GtkWidget *lbl_sig = gtk_label_new(sig);
		gtk_box_pack_start(GTK_BOX(row), left, TRUE, TRUE, 0);
		gtk_box_pack_end(GTK_BOX(row), lbl_sig, FALSE, FALSE, 4);
		gtk_container_add(GTK_CONTAINER(btn), row);
		gtk_box_pack_start(GTK_BOX(app->list_box), btn, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(app->list_box);
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);

	struct wifi_app app;
	memset(&app, 0, sizeof(app));
	app.cur_id = -1;

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"window, dialog, messagedialog { background-color: #101318; color: #f0f3f7; }"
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
	gtk_window_set_title(GTK_WINDOW(app.window), "Wi-Fi");
	gtk_window_set_default_size(GTK_WINDOW(app.window), 720, 1400);
	g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

	GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_container_set_border_width(GTK_CONTAINER(root), 12);
	gtk_container_add(GTK_CONTAINER(app.window), root);

	GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *title = gtk_label_new("Wi-Fi Networks");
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
	app.status_title = gtk_label_new("Checking Wi-Fi...");
	gtk_label_set_xalign(GTK_LABEL(app.status_title), 0.0);
	app.status_sub = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(app.status_sub), 0.0);
	GtkWidget *card_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	app.btn_disconnect = gtk_button_new_with_label("Disconnect");
	app.btn_forget_cur = gtk_button_new_with_label("Forget");
	g_signal_connect(app.btn_disconnect, "clicked", G_CALLBACK(on_disconnect_clicked), &app);
	g_signal_connect(app.btn_forget_cur, "clicked", G_CALLBACK(on_forget_cur_clicked), &app);
	gtk_box_pack_start(GTK_BOX(card_btns), app.btn_disconnect, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(card_btns), app.btn_forget_cur, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(card), app.status_title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card), app.status_sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(card), card_btns, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(root), card, FALSE, FALSE, 0);

	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	app.list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_add(GTK_CONTAINER(scroll), app.list_box);
	gtk_box_pack_start(GTK_BOX(root), scroll, TRUE, TRUE, 0);

	gtk_widget_show_all(app.window);
	refresh_ui(&app);
	/* Trigger a background scan on launch */
	on_scan_clicked(NULL, &app);

	gtk_main();
	return 0;
}
