#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "wlr-layer-shell-client-protocol.h"

/* Stub for xdg_popup_interface referenced by wlr-layer-shell protocol table */
const struct wl_interface xdg_popup_interface = {
	"xdg_popup", 1, 0, NULL, 0, NULL
};

enum {
	ICON_CAMERA = 0,
	ICON_GALLERY,
	ICON_MUSIC,
	ICON_VIDEO,
	ICON_RADIO,
	ICON_PPSSPP,
	ICON_RETROARCH,
	ICON_TERMINAL,
	ICON_SETTINGS,
	ICON_BLUETOOTH,
	ICON_POWER,
	ICON_APPS
};

struct app_tile {
	const char *label;
	const char *cmd;
	int icon_kind;
	double r, g, b;
};

static const char *bemenu_opts_str =
	"--ab #222222 --af #bbbbbb --bdr #005577 --border 3 --cb #222222 --center "
	"--cf #bbbbbb --fb #222222 --fbb #eeeeee --fbf #222222 --ff #bbbbbb "
	"--fixed-height --fn 'Sxmo 30' --hb #005577 --hf #eeeeee --line-height 72 "
	"--list 10 --margin 20 --nb #222222 --nf #bbbbbb --no-overlap --no-spacing "
	"--sb #323232 --scb #005577 --scf #eeeeee --scrollbar autohide --tb #005577 "
	"--tf #eeeeee --wrap";

static const struct app_tile tiles[] = {
	{ "Camera",    "/usr/local/bin/camera-app",        ICON_CAMERA,    0.18, 0.52, 0.90 },
	{ "Gallery",   "/usr/local/bin/gallery-app",       ICON_GALLERY,   0.14, 0.62, 0.78 },
	{ "Music",     "amberol",                          ICON_MUSIC,     0.86, 0.28, 0.42 },
	{ "Video",     "/usr/local/bin/play-hwvideo",      ICON_VIDEO,     0.92, 0.44, 0.16 },
	{ "PPSSPP",    "/usr/local/bin/ppsspp",            ICON_PPSSPP,    0.20, 0.45, 0.85 },
	{ "RetroArch", "/usr/local/bin/retroarch",         ICON_RETROARCH, 0.45, 0.34, 0.82 },
	{ "FM Radio",  "/usr/local/bin/fm_radio_gui",      ICON_RADIO,     0.16, 0.66, 0.54 },
	{ "Terminal",  "foot",                             ICON_TERMINAL,  0.22, 0.26, 0.32 },
	{ "System",    "__SYS__",                          ICON_SETTINGS,  0.34, 0.42, 0.52 },
	{ "Bluetooth", "sxmo_bluetoothmenu.sh",            ICON_BLUETOOTH, 0.14, 0.46, 0.86 },
	{ "Power",     "__POWER__",                        ICON_POWER,     0.78, 0.24, 0.26 },
	{ "All Apps",  "__APPS__",                         ICON_APPS,      0.26, 0.58, 0.36 },
};

#define TILE_COUNT ((int)(sizeof(tiles) / sizeof(tiles[0])))

struct launcher_app {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_touch *touch;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;

	uint32_t width;
	uint32_t height;
	bool configured;
	bool closed;

	int active_idx;
	int touch_id;
	bool touch_active;
	double touch_start_x;
	double touch_start_y;
	double ptr_x;
	double ptr_y;
	bool ptr_inside;
	int64_t highlight_until_ms;
};

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int create_shm_file(size_t size)
{
	char tmpl[] = "/tmp/sxmo-launcher-XXXXXX";
	int fd = mkstemp(tmpl);
	if (fd < 0)
		return -1;
	unlink(tmpl);
	if (ftruncate(fd, (off_t)size) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void buffer_release(void *data, struct wl_buffer *buf)
{
	(void)data;
	wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener buffer_listener = {
	.release = buffer_release,
};

static void launch_tile(int idx)
{
	if (idx < 0 || idx >= TILE_COUNT)
		return;
	char cmd[1024];
	const char *spec = tiles[idx].cmd;
	if (strcmp(spec, "__SYS__") == 0) {
		snprintf(cmd, sizeof(cmd),
			 "SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" "
			 "SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_appmenu.sh sys >/dev/null 2>&1",
			 bemenu_opts_str);
	} else if (strcmp(spec, "__POWER__") == 0) {
		snprintf(cmd, sizeof(cmd),
			 "SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" "
			 "SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_appmenu.sh power >/dev/null 2>&1",
			 bemenu_opts_str);
	} else if (strcmp(spec, "__APPS__") == 0) {
		snprintf(cmd, sizeof(cmd),
			 "SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" "
			 "SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_appmenu.sh applications >/dev/null 2>&1",
			 bemenu_opts_str);
	} else if (strcmp(spec, "sxmo_bluetoothmenu.sh") == 0) {
		snprintf(cmd, sizeof(cmd),
			 "SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" "
			 "SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_bluetoothmenu.sh >/dev/null 2>&1",
			 bemenu_opts_str);
	} else {
		snprintf(cmd, sizeof(cmd), "%s >/dev/null 2>&1", spec);
	}

	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		int devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			dup2(devnull, STDIN_FILENO);
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			if (devnull > STDERR_FILENO)
				close(devnull);
		}
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2.0, 0.0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
	cairo_arc(cr, x + r, y + h - r, r, M_PI / 2.0, M_PI);
	cairo_arc(cr, x + r, y + r, r, M_PI, 3.0 * M_PI / 2.0);
	cairo_close_path(cr);
}

static void draw_tile_icon(cairo_t *cr, int kind, double cx, double cy, double s)
{
	cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.96);
	cairo_set_line_width(cr, 3.0);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

	switch (kind) {
	case ICON_CAMERA:
		rounded_rect(cr, cx - s * 0.42, cy - s * 0.28, s * 0.84, s * 0.60, 6.0);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy + s * 0.02, s * 0.17, 0, 2.0 * M_PI);
		cairo_stroke(cr);
		cairo_rectangle(cr, cx - s * 0.16, cy - s * 0.38, s * 0.32, s * 0.10);
		cairo_fill(cr);
		break;
	case ICON_MUSIC:
		cairo_arc(cr, cx - s * 0.16, cy + s * 0.20, s * 0.11, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, cx + s * 0.18, cy + s * 0.14, s * 0.11, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_move_to(cr, cx - s * 0.06, cy + s * 0.18);
		cairo_line_to(cr, cx - s * 0.06, cy - s * 0.26);
		cairo_line_to(cr, cx + s * 0.28, cy - s * 0.32);
		cairo_line_to(cr, cx + s * 0.28, cy + s * 0.12);
		cairo_stroke(cr);
		break;
	case ICON_VIDEO:
		rounded_rect(cr, cx - s * 0.40, cy - s * 0.32, s * 0.80, s * 0.64, 8.0);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.12, cy - s * 0.16);
		cairo_line_to(cr, cx + s * 0.20, cy);
		cairo_line_to(cr, cx - s * 0.12, cy + s * 0.16);
		cairo_close_path(cr);
		cairo_fill(cr);
		break;
	case ICON_RADIO:
		rounded_rect(cr, cx - s * 0.38, cy - s * 0.16, s * 0.76, s * 0.48, 6.0);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.20, cy - s * 0.16);
		cairo_line_to(cr, cx + s * 0.24, cy - s * 0.38);
		cairo_stroke(cr);
		cairo_arc(cr, cx - s * 0.14, cy + s * 0.08, s * 0.10, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_move_to(cr, cx + s * 0.08, cy + s * 0.02);
		cairo_line_to(cr, cx + s * 0.24, cy + s * 0.02);
		cairo_move_to(cr, cx + s * 0.08, cy + s * 0.14);
		cairo_line_to(cr, cx + s * 0.24, cy + s * 0.14);
		cairo_stroke(cr);
		break;
	case ICON_PPSSPP:
		rounded_rect(cr, cx - s * 0.42, cy - s * 0.24, s * 0.84, s * 0.48, 12.0);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.24, cy);
		cairo_line_to(cr, cx - s * 0.10, cy);
		cairo_move_to(cr, cx - s * 0.17, cy - s * 0.07);
		cairo_line_to(cr, cx - s * 0.17, cy + s * 0.07);
		cairo_stroke(cr);
		cairo_arc(cr, cx + s * 0.20, cy - s * 0.05, 3.0, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, cx + s * 0.14, cy + s * 0.06, 3.0, 0, 2.0 * M_PI);
		cairo_fill(cr);
		break;
	case ICON_RETROARCH:
		cairo_move_to(cr, cx - s * 0.34, cy + s * 0.22);
		cairo_line_to(cr, cx - s * 0.22, cy - s * 0.22);
		cairo_line_to(cr, cx + s * 0.22, cy - s * 0.22);
		cairo_line_to(cr, cx + s * 0.34, cy + s * 0.22);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_arc(cr, cx - s * 0.12, cy - s * 0.02, 3.2, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, cx + s * 0.12, cy - s * 0.02, 3.2, 0, 2.0 * M_PI);
		cairo_fill(cr);
		break;
	case ICON_TERMINAL:
		rounded_rect(cr, cx - s * 0.40, cy - s * 0.30, s * 0.80, s * 0.60, 6.0);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - s * 0.22, cy - s * 0.12);
		cairo_line_to(cr, cx - s * 0.06, cy);
		cairo_line_to(cr, cx - s * 0.22, cy + s * 0.12);
		cairo_move_to(cr, cx + s * 0.02, cy + s * 0.12);
		cairo_line_to(cr, cx + s * 0.22, cy + s * 0.12);
		cairo_stroke(cr);
		break;
	case ICON_GALLERY:
		rounded_rect(cr, cx - s * 0.40, cy - s * 0.32, s * 0.80, s * 0.64, 7.0);
		cairo_stroke(cr);
		cairo_arc(cr, cx - s * 0.16, cy - s * 0.10, s * 0.08, 0, 2.0 * M_PI);
		cairo_fill(cr);
		cairo_move_to(cr, cx - s * 0.32, cy + s * 0.22);
		cairo_line_to(cr, cx - s * 0.08, cy);
		cairo_line_to(cr, cx + s * 0.08, cy + s * 0.14);
		cairo_line_to(cr, cx + s * 0.20, cy + s * 0.04);
		cairo_line_to(cr, cx + s * 0.32, cy + s * 0.22);
		cairo_stroke(cr);
		break;
	case ICON_SETTINGS:
		cairo_arc(cr, cx, cy, s * 0.28, 0, 2.0 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, cx, cy, s * 0.11, 0, 2.0 * M_PI);
		cairo_fill(cr);
		for (int i = 0; i < 6; i++) {
			double a = i * (M_PI / 3.0);
			cairo_move_to(cr, cx + cos(a) * s * 0.28, cy + sin(a) * s * 0.28);
			cairo_line_to(cr, cx + cos(a) * s * 0.39, cy + sin(a) * s * 0.39);
		}
		cairo_stroke(cr);
		break;
	case ICON_BLUETOOTH:
		cairo_move_to(cr, cx, cy - s * 0.34);
		cairo_line_to(cr, cx, cy + s * 0.34);
		cairo_line_to(cr, cx + s * 0.20, cy + s * 0.14);
		cairo_line_to(cr, cx - s * 0.18, cy - s * 0.16);
		cairo_move_to(cr, cx - s * 0.18, cy + s * 0.16);
		cairo_line_to(cr, cx + s * 0.20, cy - s * 0.14);
		cairo_line_to(cr, cx, cy - s * 0.34);
		cairo_stroke(cr);
		break;
	case ICON_POWER:
		cairo_arc(cr, cx, cy + s * 0.04, s * 0.28, -1.0, M_PI + 1.0);
		cairo_stroke(cr);
		cairo_move_to(cr, cx, cy - s * 0.34);
		cairo_line_to(cr, cx, cy + s * 0.02);
		cairo_stroke(cr);
		break;
	case ICON_APPS:
	default:
		for (int r = -1; r <= 1; r++) {
			for (int c = -1; c <= 1; c++) {
				cairo_arc(cr, cx + c * s * 0.22, cy + r * s * 0.22,
					  3.8, 0, 2.0 * M_PI);
				cairo_fill(cr);
			}
		}
		break;
	}
}

static void draw_text_centered(cairo_t *cr, const char *markup,
			       const char *font_desc, double x, double y, double w)
{
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font_desc);
	pango_layout_set_font_description(layout, desc);
	pango_font_description_free(desc);

	pango_layout_set_markup(layout, markup, -1);
	pango_layout_set_width(layout, (int)(w * PANGO_SCALE));
	pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);

	cairo_save(cr);
	cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.72);
	cairo_move_to(cr, x + 1.5, y + 1.5);
	pango_cairo_show_layout(cr, layout);
	cairo_restore(cr);

	cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.96);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, layout);
	g_object_unref(layout);
}

static void compute_grid(struct launcher_app *app, int *cols, int *rows,
			 double *grid_x, double *grid_y, double *cell_w, double *cell_h)
{
	bool land = (app->width > app->height);
	*cols = land ? 6 : 4;
	*rows = (TILE_COUNT + *cols - 1) / *cols;

	double pad_x = land ? 64.0 : 28.0;
	double top_y = land ? 140.0 : 280.0;
	double avail_w = (double)app->width - 2.0 * pad_x;
	double avail_h = (double)app->height - top_y - (land ? 40.0 : 80.0);

	*cell_w = avail_w / (double)(*cols);
	*cell_h = avail_h / (double)(*rows);
	if (*cell_h > 195.0)
		*cell_h = 195.0;
	*grid_x = pad_x;
	*grid_y = top_y;
}

static int hit_tile(struct launcher_app *app, double x, double y)
{
	int cols, rows;
	double gx, gy, cw, ch;
	compute_grid(app, &cols, &rows, &gx, &gy, &cw, &ch);
	if (x < gx || y < gy)
		return -1;
	int c = (int)((x - gx) / cw);
	int r = (int)((y - gy) / ch);
	if (c < 0 || c >= cols || r < 0 || r >= rows)
		return -1;
	int idx = r * cols + c;
	if (idx < 0 || idx >= TILE_COUNT)
		return -1;
	return idx;
}

static void draw_launcher(struct launcher_app *app)
{
	if (!app->configured || !app->shm || app->width == 0 || app->height == 0)
		return;

	uint32_t w = app->width;
	uint32_t h = app->height;
	size_t stride = (size_t)w * 4;
	size_t size = stride * h;

	int fd = create_shm_file(size);
	if (fd < 0)
		return;
	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		close(fd);
		return;
	}

	cairo_surface_t *cs = cairo_image_surface_create_for_data(
		data, CAIRO_FORMAT_ARGB32, (int)w, (int)h, (int)stride);
	cairo_t *cr = cairo_create(cs);

	/* Transparent background so swaybg wallpaper shows through */
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	/* Clock & date at top */
	time_t now = time(NULL);
	struct tm tm_now;
	localtime_r(&now, &tm_now);
	char time_buf[64];
	char date_buf[64];
	strftime(time_buf, sizeof(time_buf), "%I:%M %p", &tm_now);
	strftime(date_buf, sizeof(date_buf), "%a, %d %b %Y", &tm_now);

	bool land = (w > h);
	draw_text_centered(cr, time_buf, land ? "Sans Bold 34" : "Sans Bold 44",
			   0.0, land ? 20.0 : 58.0, (double)w);
	draw_text_centered(cr, date_buf, land ? "Sans 15" : "Sans 18",
			   0.0, land ? 84.0 : 144.0, (double)w);

	/* App icon grid */
	int cols, rows;
	double gx, gy, cw, ch;
	compute_grid(app, &cols, &rows, &gx, &gy, &cw, &ch);

	double icon_sz = land ? 80.0 : 96.0;
	for (int i = 0; i < TILE_COUNT; i++) {
		int r = i / cols;
		int c = i % cols;
		double cx = gx + ((double)c + 0.5) * cw;
		double cy = gy + (double)r * ch + icon_sz * 0.55;

		if (app->active_idx == i) {
			rounded_rect(cr, cx - cw * 0.44, gy + (double)r * ch + 2.0,
				     cw * 0.88, ch - 8.0, 18.0);
			cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16);
			cairo_fill(cr);
		}

		/* Icon squircle */
		rounded_rect(cr, cx - icon_sz * 0.5, cy - icon_sz * 0.5,
			     icon_sz, icon_sz, 24.0);
		cairo_set_source_rgba(cr, tiles[i].r, tiles[i].g, tiles[i].b, 0.92);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.22);
		cairo_set_line_width(cr, 1.5);
		cairo_stroke(cr);

		draw_tile_icon(cr, tiles[i].icon_kind, cx, cy, icon_sz * 0.62);
		draw_text_centered(cr, tiles[i].label, land ? "Sans 13" : "Sans 15",
				   gx + (double)c * cw, cy + icon_sz * 0.5 + 8.0, cw);
	}

	cairo_destroy(cr);
	cairo_surface_destroy(cs);

	struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
	struct wl_buffer *buf = wl_shm_pool_create_buffer(
		pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	munmap(data, size);
	close(fd);

	wl_buffer_add_listener(buf, &buffer_listener, NULL);
	wl_surface_attach(app->surface, buf, 0, 0);
	wl_surface_damage_buffer(app->surface, 0, 0, (int32_t)w, (int32_t)h);
	wl_surface_commit(app->surface);
	wl_display_flush(app->display);
}

static void layer_surface_configure(void *data, struct zwlr_layer_surface_v1 *ls,
				    uint32_t serial, uint32_t w, uint32_t h)
{
	struct launcher_app *app = data;
	if (w > 0)
		app->width = w;
	if (h > 0)
		app->height = h;
	app->configured = true;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	draw_launcher(app);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	struct launcher_app *app = data;
	(void)ls;
	app->closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
	.configure = layer_surface_configure,
	.closed = layer_surface_closed,
};

static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
		       struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	struct launcher_app *app = data;
	(void)t; (void)serial; (void)time;
	if (surface != app->surface)
		return;
	app->touch_active = true;
	app->touch_id = id;
	app->touch_start_x = wl_fixed_to_double(x);
	app->touch_start_y = wl_fixed_to_double(y);
	app->highlight_until_ms = 0;
	app->active_idx = hit_tile(app, app->touch_start_x, app->touch_start_y);
	draw_launcher(app);
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
		     int32_t id)
{
	struct launcher_app *app = data;
	(void)t; (void)serial; (void)time; (void)id;
	if (!app->touch_active)
		return;
	int idx = app->active_idx;
	app->touch_active = false;
	if (idx >= 0) {
		app->highlight_until_ms = now_ms() + 120;
		launch_tile(idx);
	} else {
		app->active_idx = -1;
		draw_launcher(app);
	}
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
			 int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	struct launcher_app *app = data;
	(void)t; (void)time;
	if (!app->touch_active || id != app->touch_id)
		return;
	double dx = wl_fixed_to_double(x) - app->touch_start_x;
	double dy = wl_fixed_to_double(y) - app->touch_start_y;
	if (dx * dx + dy * dy > 36.0 * 36.0 && app->active_idx >= 0) {
		app->active_idx = -1;
		draw_launcher(app);
	}
}

static void touch_frame(void *data, struct wl_touch *t) { (void)data; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t)
{
	struct launcher_app *app = data;
	(void)t;
	app->touch_active = false;
	app->active_idx = -1;
	draw_launcher(app);
}

static const struct wl_touch_listener touch_listener = {
	.down = touch_down,
	.up = touch_up,
	.motion = touch_motion,
	.frame = touch_frame,
	.cancel = touch_cancel,
};

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
			  struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
	struct launcher_app *app = data;
	(void)p; (void)serial;
	app->ptr_inside = (surface == app->surface);
	app->ptr_x = wl_fixed_to_double(sx);
	app->ptr_y = wl_fixed_to_double(sy);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
			  struct wl_surface *surface)
{
	struct launcher_app *app = data;
	(void)p; (void)serial; (void)surface;
	app->ptr_inside = false;
	if (app->active_idx >= 0) {
		app->active_idx = -1;
		draw_launcher(app);
	}
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
			   wl_fixed_t sx, wl_fixed_t sy)
{
	struct launcher_app *app = data;
	(void)p; (void)time;
	app->ptr_x = wl_fixed_to_double(sx);
	app->ptr_y = wl_fixed_to_double(sy);
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
			   uint32_t time, uint32_t button, uint32_t state)
{
	struct launcher_app *app = data;
	(void)p; (void)serial; (void)time; (void)button;
	if (!app->ptr_inside)
		return;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		app->active_idx = hit_tile(app, app->ptr_x, app->ptr_y);
		draw_launcher(app);
	} else {
		int idx = hit_tile(app, app->ptr_x, app->ptr_y);
		int prev = app->active_idx;
		app->active_idx = -1;
		draw_launcher(app);
		if (idx >= 0 && idx == prev)
			launch_tile(idx);
	}
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time,
			 uint32_t axis, wl_fixed_t value)
{
	(void)data; (void)p; (void)time; (void)axis; (void)value;
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
	struct launcher_app *app = data;
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
		app->pointer = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(app->pointer, &pointer_listener, app);
	}
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
		app->touch = wl_seat_get_touch(seat);
		wl_touch_add_listener(app->touch, &touch_listener, app);
	}
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{
	(void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

static void registry_global(void *data, struct wl_registry *reg,
			    uint32_t name, const char *iface, uint32_t ver)
{
	struct launcher_app *app = data;
	(void)ver;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
		app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(iface, wl_seat_interface.name) == 0) {
		app->seat = wl_registry_bind(reg, name, &wl_seat_interface, 5);
		wl_seat_add_listener(app->seat, &seat_listener, app);
	}
}

static void registry_global_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

static void ensure_single_instance(void)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char pidpath[256];
	snprintf(pidpath, sizeof(pidpath), "%s/sxmo-launcher.pid",
		 (rt && rt[0]) ? rt : "/tmp");
	FILE *f = fopen(pidpath, "r");
	if (f) {
		long old_pid = 0;
		if (fscanf(f, "%ld", &old_pid) == 1 && old_pid > 1 &&
		    old_pid != (long)getpid()) {
			if (kill((pid_t)old_pid, SIGTERM) == 0) {
				for (int i = 0; i < 10; i++) {
					if (kill((pid_t)old_pid, 0) != 0)
						break;
					usleep(10000);
				}
			}
		}
		fclose(f);
	}
	f = fopen(pidpath, "w");
	if (f) {
		fprintf(f, "%ld\n", (long)getpid());
		fclose(f);
	}
}

int main(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_DFL;
	sa.sa_flags = SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa, NULL);

	ensure_single_instance();

	struct launcher_app app;
	memset(&app, 0, sizeof(app));
	app.active_idx = -1;

	app.display = wl_display_connect(NULL);
	if (!app.display) {
		fprintf(stderr, "sxmo-launcher: cannot connect to Wayland display\n");
		return 1;
	}

	app.registry = wl_display_get_registry(app.display);
	wl_registry_add_listener(app.registry, &registry_listener, &app);
	wl_display_roundtrip(app.display);
	wl_display_roundtrip(app.display);

	if (!app.compositor || !app.shm || !app.layer_shell) {
		fprintf(stderr, "sxmo-launcher: missing Wayland globals\n");
		return 1;
	}

	app.surface = wl_compositor_create_surface(app.compositor);
	app.layer_surface = zwlr_layer_shell_v1_get_layer_surface(
		app.layer_shell, app.surface, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "sxmo-launcher");

	zwlr_layer_surface_v1_set_size(app.layer_surface, 0, 0);
	zwlr_layer_surface_v1_set_anchor(app.layer_surface,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(app.layer_surface, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(
		app.layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
	zwlr_layer_surface_v1_add_listener(app.layer_surface, &layer_surface_listener, &app);
	wl_surface_commit(app.surface);
	wl_display_roundtrip(app.display);

	int wl_fd = wl_display_get_fd(app.display);
	time_t last_min = time(NULL) / 60;

	while (!app.closed) {
		if (app.highlight_until_ms > 0 && now_ms() >= app.highlight_until_ms) {
			app.highlight_until_ms = 0;
			if (!app.touch_active && app.active_idx >= 0) {
				app.active_idx = -1;
				draw_launcher(&app);
			}
		}

		time_t cur_min = time(NULL) / 60;
		if (cur_min != last_min) {
			last_min = cur_min;
			draw_launcher(&app);
		}

		while (wl_display_prepare_read(app.display) != 0) {
			if (wl_display_dispatch_pending(app.display) < 0) {
				app.closed = true;
				break;
			}
		}
		if (app.closed)
			break;

		if (wl_display_flush(app.display) < 0 && errno != EAGAIN) {
			wl_display_cancel_read(app.display);
			break;
		}

		time_t now_s = time(NULL);
		int sec_to_next_min = 60 - (int)(now_s % 60);
		int timeout_ms = sec_to_next_min * 1000;
		if (app.highlight_until_ms > 0) {
			int64_t rem = app.highlight_until_ms - now_ms();
			int hl_ms = (rem > 0) ? (int)rem : 0;
			if (hl_ms < timeout_ms)
				timeout_ms = hl_ms;
		}

		struct pollfd pfd = { .fd = wl_fd, .events = POLLIN };
		int ret = poll(&pfd, 1, timeout_ms);
		if (ret < 0) {
			wl_display_cancel_read(app.display);
			if (errno == EINTR)
				continue;
			break;
		}
		if (ret > 0 && (pfd.revents & POLLIN)) {
			if (wl_display_read_events(app.display) < 0)
				break;
		} else {
			wl_display_cancel_read(app.display);
		}
		if (wl_display_dispatch_pending(app.display) < 0)
			break;
	}

	return 0;
}
