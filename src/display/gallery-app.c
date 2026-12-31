#define _GNU_SOURCE
#include <dirent.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gtk/gtk.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_PHOTOS 512

struct photo_item {
	char *path;
	char *name;
	time_t mtime;
	bool is_video;
};

struct gallery_app {
	GtkWidget *window;
	GtkWidget *stack;
	GtkWidget *flow;
	GtkWidget *empty_label;
	GtkWidget *viewer_image;
	GtkWidget *viewer_title;

	struct photo_item items[MAX_PHOTOS];
	int count;
	int cur_idx;
};

static bool has_image_ext(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot)
		return false;
	return strcasecmp(dot, ".jpg") == 0 ||
	       strcasecmp(dot, ".jpeg") == 0 ||
	       strcasecmp(dot, ".png") == 0 ||
	       strcasecmp(dot, ".webp") == 0 ||
	       strcasecmp(dot, ".bmp") == 0;
}

static bool has_video_ext(const char *name)
{
	const char *dot = strrchr(name, '.');
	if (!dot)
		return false;
	return strcasecmp(dot, ".mp4") == 0 ||
	       strcasecmp(dot, ".mkv") == 0 ||
	       strcasecmp(dot, ".webm") == 0 ||
	       strcasecmp(dot, ".mov") == 0 ||
	       strcasecmp(dot, ".avi") == 0;
}

static void launch_video_player(const char *path)
{
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			execlp("/usr/local/bin/play-hwvideo", "play-hwvideo", path, NULL);
			execlp("mpv", "mpv", path, NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

static GdkPixbuf *get_video_thumb(const char *path, const char *name)
{
	const char *home = getenv("HOME");
	if (!home)
		home = "/home/user";
	char cdir[512], tpath[1024];
	snprintf(cdir, sizeof(cdir), "%s/.cache/gallery-thumbs", home);
	mkdir(cdir, 0755);
	snprintf(tpath, sizeof(tpath), "%s/%s.jpg", cdir, name);

	struct stat st_vid, st_thm;
	if (stat(tpath, &st_thm) != 0 || (stat(path, &st_vid) == 0 && st_vid.st_mtime > st_thm.st_mtime)) {
		pid_t pid = fork();
		if (pid == 0) {
			execlp("ffmpeg", "ffmpeg", "-y", "-loglevel", "quiet",
			       "-i", path, "-vframes", "1", "-vf", "scale=200:-1",
			       tpath, NULL);
			_exit(127);
		}
		if (pid > 0) {
			waitpid(pid, NULL, 0);
		}
	}
	return gdk_pixbuf_new_from_file_at_scale(tpath, 200, 200, TRUE, NULL);
}

static int cmp_mtime_desc(const void *a, const void *b)
{
	const struct photo_item *pa = a;
	const struct photo_item *pb = b;
	if (pb->mtime > pa->mtime)
		return 1;
	if (pb->mtime < pa->mtime)
		return -1;
	return strcmp(pa->name, pb->name);
}

static void scan_dir(struct gallery_app *app, const char *dir_path)
{
	DIR *d = opendir(dir_path);
	if (!d)
		return;
	struct dirent *ent;
	while ((ent = readdir(d)) != NULL && app->count < MAX_PHOTOS) {
		if (ent->d_name[0] == '.')
			continue;
		bool is_vid = has_video_ext(ent->d_name);
		if (!is_vid && !has_image_ext(ent->d_name))
			continue;
		char full[1024];
		snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
		struct stat st;
		if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		app->items[app->count].path = strdup(full);
		app->items[app->count].name = strdup(ent->d_name);
		app->items[app->count].mtime = st.st_mtime;
		app->items[app->count].is_video = is_vid;
		app->count++;
	}
	closedir(d);
}

static void clear_photos(struct gallery_app *app)
{
	for (int i = 0; i < app->count; i++) {
		free(app->items[i].path);
		free(app->items[i].name);
	}
	app->count = 0;
}

static void show_photo(struct gallery_app *app, int idx)
{
	if (idx < 0 || idx >= app->count)
		return;
	if (app->items[idx].is_video) {
		launch_video_player(app->items[idx].path);
		return;
	}
	app->cur_idx = idx;
	gtk_label_set_text(GTK_LABEL(app->viewer_title), app->items[idx].name);

	int win_w = gtk_widget_get_allocated_width(app->window);
	int win_h = gtk_widget_get_allocated_height(app->window);
	if (win_w < 200)
		win_w = 700;
	if (win_h < 200)
		win_h = 1100;
	int target_w = win_w - 16;
	int target_h = win_h - 150;
	if (target_h < 200)
		target_h = 200;

	GError *err = NULL;
	GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(
		app->items[idx].path, target_w, target_h, TRUE, &err);
	if (err) {
		g_error_free(err);
	}
	if (pb) {
		gtk_image_set_from_pixbuf(GTK_IMAGE(app->viewer_image), pb);
		g_object_unref(pb);
	}
	gtk_stack_set_visible_child_name(GTK_STACK(app->stack), "viewer");
}

static void on_thumb_clicked(GtkButton *btn, gpointer user_data)
{
	struct gallery_app *app = user_data;
	int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "photo-idx"));
	show_photo(app, idx);
}

static void populate_grid(struct gallery_app *app)
{
	GList *children = gtk_container_get_children(GTK_CONTAINER(app->flow));
	for (GList *l = children; l != NULL; l = l->next)
		gtk_widget_destroy(GTK_WIDGET(l->data));
	g_list_free(children);

	clear_photos(app);
	const char *home = getenv("HOME");
	if (!home)
		home = "/home/user";
	char p1[512], p2[512], p3[512], p4[512];
	snprintf(p1, sizeof(p1), "%s/Pictures", home);
	snprintf(p2, sizeof(p2), "%s/screenshots", home);
	snprintf(p3, sizeof(p3), "%s/DCIM", home);
	snprintf(p4, sizeof(p4), "%s/Videos", home);
	scan_dir(app, p1);
	scan_dir(app, p2);
	scan_dir(app, p3);
	scan_dir(app, p4);

	if (app->count > 1)
		qsort(app->items, (size_t)app->count, sizeof(app->items[0]), cmp_mtime_desc);

	gtk_widget_set_visible(app->empty_label, app->count == 0);

	for (int i = 0; i < app->count; i++) {
		GtkWidget *btn = gtk_button_new();
		gtk_widget_set_valign(btn, GTK_ALIGN_START);
		gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
		g_object_set_data(G_OBJECT(btn), "photo-idx", GINT_TO_POINTER(i));
		g_signal_connect(btn, "clicked", G_CALLBACK(on_thumb_clicked), app);

		GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
		GError *err = NULL;
		GdkPixbuf *thumb = app->items[i].is_video
			? get_video_thumb(app->items[i].path, app->items[i].name)
			: gdk_pixbuf_new_from_file_at_scale(app->items[i].path, 200, 200, TRUE, &err);
		if (err)
			g_error_free(err);

		GtkWidget *img = thumb ? gtk_image_new_from_pixbuf(thumb)
				       : gtk_image_new_from_icon_name(app->items[i].is_video ? "video-x-generic" : "image-x-generic", GTK_ICON_SIZE_DIALOG);
		if (thumb)
			g_object_unref(thumb);

		gtk_widget_set_size_request(img, 200, 200);
		gtk_box_pack_start(GTK_BOX(vbox), img, FALSE, FALSE, 0);

		char lbl_buf[300];
		if (app->items[i].is_video)
			snprintf(lbl_buf, sizeof(lbl_buf), "▶ %s", app->items[i].name);
		else
			snprintf(lbl_buf, sizeof(lbl_buf), "%s", app->items[i].name);
		GtkWidget *lbl = gtk_label_new(lbl_buf);
		gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_MIDDLE);
		gtk_label_set_max_width_chars(GTK_LABEL(lbl), 18);
		gtk_box_pack_start(GTK_BOX(vbox), lbl, FALSE, FALSE, 0);

		gtk_container_add(GTK_CONTAINER(btn), vbox);
		gtk_flow_box_insert(GTK_FLOW_BOX(app->flow), btn, -1);
	}
	gtk_widget_show_all(app->flow);
}

static void on_back_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct gallery_app *app = user_data;
	gtk_stack_set_visible_child_name(GTK_STACK(app->stack), "grid");
}

static void on_prev_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct gallery_app *app = user_data;
	if (app->count <= 0)
		return;
	int prev = (app->cur_idx - 1 + app->count) % app->count;
	show_photo(app, prev);
}

static void on_next_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct gallery_app *app = user_data;
	if (app->count <= 0)
		return;
	int next = (app->cur_idx + 1) % app->count;
	show_photo(app, next);
}

static void on_delete_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	struct gallery_app *app = user_data;
	if (app->cur_idx < 0 || app->cur_idx >= app->count)
		return;
	unlink(app->items[app->cur_idx].path);
	int next_idx = app->cur_idx;
	populate_grid(app);
	if (app->count == 0) {
		gtk_stack_set_visible_child_name(GTK_STACK(app->stack), "grid");
	} else {
		if (next_idx >= app->count)
			next_idx = app->count - 1;
		show_photo(app, next_idx);
	}
}

static void on_refresh_clicked(GtkButton *btn, gpointer user_data)
{
	(void)btn;
	populate_grid((struct gallery_app *)user_data);
}

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);

	struct gallery_app app;
	memset(&app, 0, sizeof(app));
	app.cur_idx = -1;

	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css,
		"window { background-color: #111317; color: #f0f2f5; }"
		"button { background: #242933; color: #f0f2f5; border: 1px solid #3a4150; border-radius: 10px; padding: 10px 16px; font-size: 16px; box-shadow: none; }"
		"button:active { background: #2e67b2; }"
		"flowboxchild { padding: 4px; }"
		"label { color: #e6e9ef; font-size: 14px; }",
		-1, NULL);
	gtk_style_context_add_provider_for_screen(
		gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
		GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(app.window), "Gallery");
	gtk_window_set_default_size(GTK_WINDOW(app.window), 720, 1400);
	g_signal_connect(app.window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

	app.stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(app.stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
	gtk_container_add(GTK_CONTAINER(app.window), app.stack);

	/* Grid page */
	GtkWidget *grid_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(header), 10);
	GtkWidget *title = gtk_label_new("Gallery");
	PangoAttrList *attrs = pango_attr_list_new();
	pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
	pango_attr_list_insert(attrs, pango_attr_scale_new(1.3));
	gtk_label_set_attributes(GTK_LABEL(title), attrs);
	pango_attr_list_unref(attrs);
	GtkWidget *refresh_btn = gtk_button_new_with_label("Refresh");
	g_signal_connect(refresh_btn, "clicked", G_CALLBACK(on_refresh_clicked), &app);
	gtk_box_pack_start(GTK_BOX(header), title, FALSE, FALSE, 4);
	gtk_box_pack_end(GTK_BOX(header), refresh_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(grid_page), header, FALSE, FALSE, 0);

	app.empty_label = gtk_label_new("No photos or videos found in ~/Pictures, ~/Videos, or ~/screenshots");
	gtk_widget_set_margin_top(app.empty_label, 40);
	gtk_box_pack_start(GTK_BOX(grid_page), app.empty_label, FALSE, FALSE, 0);

	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	app.flow = gtk_flow_box_new();
	gtk_widget_set_valign(app.flow, GTK_ALIGN_START);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(app.flow), TRUE);
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(app.flow), GTK_SELECTION_NONE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(app.flow), 3);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(app.flow), 3);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(app.flow), 10);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(app.flow), 8);
	gtk_container_add(GTK_CONTAINER(scroll), app.flow);
	gtk_box_pack_start(GTK_BOX(grid_page), scroll, TRUE, TRUE, 0);
	gtk_stack_add_named(GTK_STACK(app.stack), grid_page, "grid");

	/* Viewer page */
	GtkWidget *viewer_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	GtkWidget *vbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(vbar), 10);
	GtkWidget *back_btn = gtk_button_new_with_label("← Back");
	g_signal_connect(back_btn, "clicked", G_CALLBACK(on_back_clicked), &app);
	app.viewer_title = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(app.viewer_title), PANGO_ELLIPSIZE_MIDDLE);
	GtkWidget *del_btn = gtk_button_new_with_label("Delete");
	g_signal_connect(del_btn, "clicked", G_CALLBACK(on_delete_clicked), &app);
	gtk_box_pack_start(GTK_BOX(vbar), back_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(vbar), app.viewer_title, TRUE, TRUE, 4);
	gtk_box_pack_end(GTK_BOX(vbar), del_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(viewer_page), vbar, FALSE, FALSE, 0);

	app.viewer_image = gtk_image_new();
	gtk_box_pack_start(GTK_BOX(viewer_page), app.viewer_image, TRUE, TRUE, 4);

	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(nav), 10);
	GtkWidget *prev_btn = gtk_button_new_with_label("◀ Prev");
	GtkWidget *next_btn = gtk_button_new_with_label("Next ▶");
	g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_prev_clicked), &app);
	g_signal_connect(next_btn, "clicked", G_CALLBACK(on_next_clicked), &app);
	gtk_box_pack_start(GTK_BOX(nav), prev_btn, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(nav), next_btn, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(viewer_page), nav, FALSE, FALSE, 0);
	gtk_stack_add_named(GTK_STACK(app.stack), viewer_page, "viewer");

	populate_grid(&app);
	gtk_widget_show_all(app.window);
	gtk_widget_set_visible(app.empty_label, app.count == 0);
	if (argc > 1 && app.count > 0) {
		for (int i = 0; i < app.count; i++) {
			if (strcmp(app.items[i].path, argv[1]) == 0) {
				show_photo(&app, i);
				break;
			}
		}
	}

	gtk_main();
	clear_photos(&app);
	return 0;
}
