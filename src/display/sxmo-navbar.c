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
#include <wayland-client.h>

#include "wlr-layer-shell-client-protocol.h"

/* Stub for xdg_popup_interface referenced by wlr-layer-shell protocol table */
const struct wl_interface xdg_popup_interface = {
	"xdg_popup", 1, 0, NULL, 0, NULL
};

enum {
	BTN_NONE = -1,
	BTN_BACK = 0,
	BTN_HOME = 1,
	BTN_RECENTS = 2,
	BTN_KEYBOARD = 3,
	BTN_COUNT = 4
};

struct bar_surface {
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;
	uint32_t width;
	uint32_t height;
	uint32_t target_height;
	bool configured;
	bool is_bottom;
	struct navbar_app *app;
};

struct navbar_app {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_touch *touch;

	struct bar_surface top_bar;
	struct bar_surface bottom_bar;

	double ptr_x;
	double ptr_y;
	bool ptr_on_bottom;
	int active_btn;
	int touch_id;
	bool touch_active;
	int64_t highlight_until_ms;
	bool landscape;
	bool top_landscape;
	bool bar_hidden;
	int64_t autohide_at_ms;
	bool peek_tracking;
	double peek_start_y;
	int64_t last_peek_tap_ms;

	bool closed;
};

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int create_shm_file(size_t size)
{
	char tmpl[] = "/tmp/sxmo-navbar-XXXXXX";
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

static void run_cmd_async(const char *cmd)
{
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
		if (!getenv("SWAYSOCK")) {
			/* Fallback: discover Sway IPC socket if not inherited */
			const char *rt = getenv("XDG_RUNTIME_DIR");
			if (!rt)
				rt = "/run/user/1000";
			char wrap[1024];
			snprintf(wrap, sizeof(wrap),
				 "export SWAYSOCK=$(ls %s/sway-ipc.*.sock 2>/dev/null | head -n1); "
				 "export SXMO_WM=${SXMO_WM:-sway}; "
				 "export KEYBOARD=${KEYBOARD:-wvkbd-mobintl}; %s",
				 rt, cmd);
			execl("/bin/sh", "sh", "-c", wrap, (char *)NULL);
		} else {
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		}
		_exit(127);
	}
}

static const char *default_bemenu_opts =
	"--ab #222222 --af #bbbbbb --bdr #005577 --border 3 --cb #222222 --center "
	"--cf #bbbbbb --fb #222222 --fbb #eeeeee --fbf #222222 --ff #bbbbbb "
	"--fixed-height --fn 'Sxmo 30' --hb #005577 --hf #eeeeee --line-height 72 "
	"--list 10 --margin 20 --nb #222222 --nf #bbbbbb --no-overlap --no-spacing "
	"--sb #323232 --scb #005577 --scf #eeeeee --scrollbar autohide --tb #005577 "
	"--tf #eeeeee --wrap";

static void trigger_button(int btn)
{
	switch (btn) {
	case BTN_BACK:
		run_cmd_async(
			"if pgrep -x wofi >/dev/null 2>&1; then "
			"pkill -x wofi; swaymsg mode default >/dev/null 2>&1; "
			"elif pgrep -x bemenu >/dev/null 2>&1; then "
			"pkill -x bemenu; swaymsg mode default >/dev/null 2>&1; "
			"else swaymsg kill >/dev/null 2>&1; fi"
		);
		break;
	case BTN_HOME: {
		char cmd[1024];
		snprintf(cmd, sizeof(cmd),
			 "if pgrep -x wofi >/dev/null 2>&1; then "
			 "pkill -x wofi; swaymsg mode default >/dev/null 2>&1; "
			 "elif pgrep -x bemenu >/dev/null 2>&1; then "
			 "pkill -x bemenu; swaymsg mode default >/dev/null 2>&1; "
			 "else SXMO_MENU=\"${SXMO_MENU:-wofi}\" SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_appmenu.sh >/dev/null 2>&1; fi",
			 default_bemenu_opts);
		run_cmd_async(cmd);
		break;
	}
	case BTN_RECENTS: {
		char cmd[1024];
		snprintf(cmd, sizeof(cmd),
			 "if pgrep -x wofi >/dev/null 2>&1; then "
			 "pkill -x wofi; swaymsg mode default >/dev/null 2>&1; "
			 "elif pgrep -x bemenu >/dev/null 2>&1; then "
			 "pkill -x bemenu; swaymsg mode default >/dev/null 2>&1; "
			 "else SXMO_MENU=\"${SXMO_MENU:-wofi}\" SXMO_BEMENU_PORTRAIT_LINES=10 BEMENU_OPTS=\"%s\" SXMO_WM=\"${SXMO_WM:-sway}\" sxmo_appmenu.sh applications >/dev/null 2>&1; fi",
			 default_bemenu_opts);
		run_cmd_async(cmd);
		break;
	}
	case BTN_KEYBOARD:
		run_cmd_async(
			"if pgrep -x wvkbd-mobintl >/dev/null 2>&1; then "
			"pkill -x wvkbd-mobintl; "
			"else wvkbd-mobintl -H 480 -L 280 --fn 'Sans 20' >/dev/null 2>&1 & fi"
		);
		break;
	default:
		break;
	}
}

static void draw_top_bar(struct bar_surface *bar)
{
	struct navbar_app *app = bar->app;
	if (!bar->configured || !app->shm || bar->width == 0 || bar->height == 0)
		return;

	uint32_t w = bar->width;
	uint32_t h = bar->height;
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

	memset(data, 0, size);
	/* Solid opaque black (#ff000000) in portrait; transparent in landscape */
	if (!app->top_landscape) {
		uint32_t *px = (uint32_t *)data;
		for (size_t i = 0; i < (size_t)w * h; i++)
			px[i] = 0xFF000000u;
	}

	struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
	struct wl_buffer *buf = wl_shm_pool_create_buffer(
		pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	munmap(data, size);
	close(fd);

	wl_buffer_add_listener(buf, &buffer_listener, NULL);
	wl_surface_attach(bar->surface, buf, 0, 0);
	wl_surface_damage_buffer(bar->surface, 0, 0, (int32_t)w, (int32_t)h);
	wl_surface_commit(bar->surface);
	wl_display_flush(app->display);
}

static void draw_bottom_bar(struct bar_surface *bar)
{
	struct navbar_app *app = bar->app;
	if (!bar->configured || !app->shm || bar->width == 0 || bar->height == 0)
		return;

	uint32_t w = bar->width;
	uint32_t h = bar->height;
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

	if (app->bar_hidden || h <= 24) {
		/* Collapsed handle strip: transparent background + subtle pill */
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
		double pw = 140.0;
		double ph = 5.0;
		double px = ((double)w - pw) * 0.5;
		double py = (double)h - ph - 3.0;
		if (py < 1.0)
			py = 1.0;
		cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.38);
		cairo_rectangle(cr, px, py, pw, ph);
		cairo_fill(cr);
	} else {
		/* Dark Android-style nav bar background */
		cairo_set_source_rgba(cr, 0.04, 0.04, 0.04, app->landscape ? 0.88 : 1.0);
		cairo_paint(cr);

		/* Subtle top separator line */
		cairo_set_source_rgba(cr, 0.18, 0.18, 0.20, 1.0);
		cairo_rectangle(cr, 0, 0, (double)w, 1.0);
		cairo_fill(cr);

		double slot_w = (double)w / (double)BTN_COUNT;
		double cy = (double)h * 0.5;
		double r = (h >= 72) ? 15.0 : ((h <= 64) ? 9.0 : 12.0);

		for (int i = 0; i < BTN_COUNT; i++) {
			double cx = slot_w * ((double)i + 0.5);

			if (app->active_btn == i) {
				cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
				cairo_arc(cr, cx, cy, (double)h * 0.38, 0, 2.0 * M_PI);
				cairo_fill(cr);
			}

			cairo_set_source_rgba(cr, 0.90, 0.92, 0.95, 1.0);
			cairo_set_line_width(cr, 2.4);
			cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
			cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);

			if (i == BTN_BACK) {
				/* Left triangle (Android Back) */
				cairo_move_to(cr, cx + r * 0.65, cy - r * 0.95);
				cairo_line_to(cr, cx - r * 0.85, cy);
				cairo_line_to(cr, cx + r * 0.65, cy + r * 0.95);
				cairo_close_path(cr);
				cairo_stroke(cr);
			} else if (i == BTN_HOME) {
				/* Circle (Android Home / Menu) */
				cairo_arc(cr, cx, cy, r * 0.95, 0, 2.0 * M_PI);
				cairo_stroke(cr);
			} else if (i == BTN_RECENTS) {
				/* Rounded square (Android Recents / Apps) */
				double s = r * 1.65;
				cairo_rectangle(cr, cx - s * 0.5, cy - s * 0.5, s, s);
				cairo_stroke(cr);
			} else if (i == BTN_KEYBOARD) {
				/* Compact keyboard glyph */
				double kw = r * 2.2;
				double kh = r * 1.45;
				double kx = cx - kw * 0.5;
				double ky = cy - kh * 0.5;
				cairo_rectangle(cr, kx, ky, kw, kh);
				cairo_stroke(cr);
				/* Key dots */
				for (int c = 0; c < 4; c++) {
					double dx = kx + kw * (0.20 + 0.20 * c);
					cairo_arc(cr, dx, ky + kh * 0.35, 1.4, 0, 2.0 * M_PI);
					cairo_fill(cr);
				}
				/* Spacebar */
				cairo_move_to(cr, kx + kw * 0.25, ky + kh * 0.72);
				cairo_line_to(cr, kx + kw * 0.75, ky + kh * 0.72);
				cairo_stroke(cr);
			}
		}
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
	wl_surface_attach(bar->surface, buf, 0, 0);
	wl_surface_damage_buffer(bar->surface, 0, 0, (int32_t)w, (int32_t)h);
	wl_surface_commit(bar->surface);
	wl_display_flush(app->display);
}

static int hit_button(struct navbar_app *app, double x)
{
	if (app->bottom_bar.width == 0 || x < 0)
		return BTN_NONE;
	double slot_w = (double)app->bottom_bar.width / (double)BTN_COUNT;
	int idx = (int)(x / slot_w);
	if (idx < 0 || idx >= BTN_COUNT)
		return BTN_NONE;
	return idx;
}

static void set_bottom_hidden(struct navbar_app *app, bool hidden)
{
	struct bar_surface *bar = &app->bottom_bar;
	if (!bar->layer_surface)
		return;
	app->bar_hidden = hidden;
	uint32_t anchor = hidden
		? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
		: (ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	uint32_t w = hidden ? 240 : 0;
	uint32_t h = hidden ? 20 : bar->target_height;
	int32_t ez = app->landscape ? 0 : (int32_t)bar->target_height;
	zwlr_layer_surface_v1_set_anchor(bar->layer_surface, anchor);
	zwlr_layer_surface_v1_set_size(bar->layer_surface, w, h);
	zwlr_layer_surface_v1_set_exclusive_zone(bar->layer_surface, ez);
	wl_surface_commit(bar->surface);
	wl_display_flush(app->display);
}

static void layer_surface_configure(void *data, struct zwlr_layer_surface_v1 *ls,
				    uint32_t serial, uint32_t w, uint32_t h)
{
	struct bar_surface *bar = data;
	struct navbar_app *app = bar->app;
	if (w > 0)
		bar->width = w;
	if (h > 0)
		bar->height = h;
	bar->configured = true;
	zwlr_layer_surface_v1_ack_configure(ls, serial);

	if (bar->width >= 700) {
		bool is_land = (bar->width > 1000);
		if (bar->is_bottom) {
			if (is_land != app->landscape) {
				app->landscape = is_land;
				app->autohide_at_ms = 0;
				set_bottom_hidden(app, is_land);
			}
		} else if (is_land != app->top_landscape) {
			app->top_landscape = is_land;
			uint32_t th = is_land ? 1 : bar->target_height;
			int32_t ez = is_land ? 0 : (int32_t)bar->target_height;
			zwlr_layer_surface_v1_set_size(ls, 0, th);
			zwlr_layer_surface_v1_set_exclusive_zone(ls, ez);
			wl_surface_commit(bar->surface);
			wl_display_flush(app->display);
		}
	}
	if (bar->is_bottom)
		draw_bottom_bar(bar);
	else
		draw_top_bar(bar);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	struct bar_surface *bar = data;
	(void)ls;
	bar->app->closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
	.configure = layer_surface_configure,
	.closed = layer_surface_closed,
};

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
			  struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
	struct navbar_app *app = data;
	(void)p; (void)serial;
	app->ptr_on_bottom = (surface == app->bottom_bar.surface);
	app->ptr_x = wl_fixed_to_double(sx);
	app->ptr_y = wl_fixed_to_double(sy);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
			  struct wl_surface *surface)
{
	struct navbar_app *app = data;
	(void)p; (void)serial; (void)surface;
	app->ptr_on_bottom = false;
	if (app->active_btn != BTN_NONE) {
		app->active_btn = BTN_NONE;
		draw_bottom_bar(&app->bottom_bar);
	}
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
			   wl_fixed_t sx, wl_fixed_t sy)
{
	struct navbar_app *app = data;
	(void)p; (void)time;
	app->ptr_x = wl_fixed_to_double(sx);
	app->ptr_y = wl_fixed_to_double(sy);
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
			   uint32_t time, uint32_t button, uint32_t state)
{
	struct navbar_app *app = data;
	(void)p; (void)serial; (void)time; (void)button;
	if (!app->ptr_on_bottom)
		return;
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		app->active_btn = hit_button(app, app->ptr_x);
		draw_bottom_bar(&app->bottom_bar);
	} else {
		int btn = hit_button(app, app->ptr_x);
		int prev = app->active_btn;
		app->active_btn = BTN_NONE;
		draw_bottom_bar(&app->bottom_bar);
		if (btn != BTN_NONE && btn == prev)
			trigger_button(btn);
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

static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
		       struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	struct navbar_app *app = data;
	(void)t; (void)serial; (void)time;
	if (surface != app->bottom_bar.surface)
		return;
	if (app->bar_hidden) {
		int64_t now = now_ms();
		if (app->last_peek_tap_ms > 0 && (now - app->last_peek_tap_ms) <= 450) {
			app->last_peek_tap_ms = 0;
			app->peek_tracking = false;
			set_bottom_hidden(app, false);
			app->autohide_at_ms = now + 3500;
			return;
		}
		app->last_peek_tap_ms = now;
		app->peek_tracking = true;
		app->touch_id = id;
		app->peek_start_y = wl_fixed_to_double(y);
		return;
	}
	if (app->landscape)
		app->autohide_at_ms = now_ms() + 3500;
	app->touch_active = true;
	app->touch_id = id;
	app->highlight_until_ms = 0;
	app->active_btn = hit_button(app, wl_fixed_to_double(x));
	draw_bottom_bar(&app->bottom_bar);
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
		     int32_t id)
{
	struct navbar_app *app = data;
	(void)t; (void)serial; (void)time; (void)id;
	app->peek_tracking = false;
	if (!app->touch_active)
		return;
	int btn = app->active_btn;
	app->touch_active = false;
	if (btn != BTN_NONE) {
		app->highlight_until_ms = now_ms() + 120;
		trigger_button(btn);
	} else {
		app->active_btn = BTN_NONE;
		app->highlight_until_ms = 0;
		draw_bottom_bar(&app->bottom_bar);
	}
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
			 int32_t id, wl_fixed_t x, wl_fixed_t y)
{
	struct navbar_app *app = data;
	(void)t; (void)time;
	if (app->bar_hidden && app->peek_tracking && id == app->touch_id) {
		if (app->peek_start_y - wl_fixed_to_double(y) >= 8.0) {
			app->peek_tracking = false;
			app->last_peek_tap_ms = 0;
			set_bottom_hidden(app, false);
			app->autohide_at_ms = now_ms() + 3500;
		}
		return;
	}
	if (!app->touch_active || id != app->touch_id)
		return;
	int btn = hit_button(app, wl_fixed_to_double(x));
	if (btn != app->active_btn) {
		app->active_btn = btn;
		draw_bottom_bar(&app->bottom_bar);
	}
}

static void touch_frame(void *data, struct wl_touch *t) { (void)data; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t)
{
	struct navbar_app *app = data;
	(void)t;
	app->touch_active = false;
	app->active_btn = BTN_NONE;
	draw_bottom_bar(&app->bottom_bar);
}

static const struct wl_touch_listener touch_listener = {
	.down = touch_down,
	.up = touch_up,
	.motion = touch_motion,
	.frame = touch_frame,
	.cancel = touch_cancel,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
	struct navbar_app *app = data;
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
	struct navbar_app *app = data;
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

static int init_bar(struct navbar_app *app, struct bar_surface *bar,
		    uint32_t height, bool is_bottom)
{
	bar->app = app;
	bar->target_height = height;
	bar->height = height;
	bar->is_bottom = is_bottom;
	bar->surface = wl_compositor_create_surface(app->compositor);
	if (!bar->surface)
		return -1;

	bar->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
		app->layer_shell, bar->surface, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
		is_bottom ? "sxmo-navbar" : "sxmo-notch");
	if (!bar->layer_surface)
		return -1;

	uint32_t anchor = (is_bottom ? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
				     : ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP) |
			  ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
			  ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;

	zwlr_layer_surface_v1_set_size(bar->layer_surface, 0, height);
	zwlr_layer_surface_v1_set_anchor(bar->layer_surface, anchor);
	zwlr_layer_surface_v1_set_exclusive_zone(bar->layer_surface, (int32_t)height);
	zwlr_layer_surface_v1_set_keyboard_interactivity(
		bar->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
	zwlr_layer_surface_v1_add_listener(bar->layer_surface, &layer_surface_listener, bar);
	wl_surface_commit(bar->surface);
	return 0;
}

static void ensure_single_instance(void)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char pidpath[256];
	snprintf(pidpath, sizeof(pidpath), "%s/sxmo-navbar.pid",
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

int main(int argc, char **argv)
{
	uint32_t top_h = 58;
	uint32_t bottom_h = 110;
	const char *env_top = getenv("SXMO_NOTCH_HEIGHT");
	const char *env_bot = getenv("SXMO_NAVBAR_HEIGHT");
	if (env_top && atoi(env_top) >= 0)
		top_h = (uint32_t)atoi(env_top);
	if (env_bot && atoi(env_bot) > 0)
		bottom_h = (uint32_t)atoi(env_bot);
	for (int i = 1; i + 1 < argc; i++) {
		if (strcmp(argv[i], "--top-height") == 0)
			top_h = (uint32_t)atoi(argv[++i]);
		else if (strcmp(argv[i], "--bottom-height") == 0)
			bottom_h = (uint32_t)atoi(argv[++i]);
	}

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_DFL;
	sa.sa_flags = SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa, NULL);

	ensure_single_instance();

	struct navbar_app app;
	memset(&app, 0, sizeof(app));
	app.active_btn = BTN_NONE;

	app.display = wl_display_connect(NULL);
	if (!app.display) {
		fprintf(stderr, "sxmo-navbar: cannot connect to Wayland display\n");
		return 1;
	}

	app.registry = wl_display_get_registry(app.display);
	wl_registry_add_listener(app.registry, &registry_listener, &app);
	wl_display_roundtrip(app.display);
	wl_display_roundtrip(app.display);

	if (!app.compositor || !app.shm || !app.layer_shell) {
		fprintf(stderr, "sxmo-navbar: missing Wayland globals\n");
		return 1;
	}

	if (top_h > 0 && init_bar(&app, &app.top_bar, top_h, false) < 0)
		return 1;
	if (bottom_h > 0 && init_bar(&app, &app.bottom_bar, bottom_h, true) < 0)
		return 1;

	wl_display_roundtrip(app.display);

	int wl_fd = wl_display_get_fd(app.display);
	while (!app.closed) {
		if (app.highlight_until_ms > 0 && now_ms() >= app.highlight_until_ms) {
			app.highlight_until_ms = 0;
			if (!app.touch_active && app.active_btn != BTN_NONE) {
				app.active_btn = BTN_NONE;
				draw_bottom_bar(&app.bottom_bar);
			}
		}
		if (app.autohide_at_ms > 0 && now_ms() >= app.autohide_at_ms) {
			app.autohide_at_ms = 0;
			if (app.landscape && !app.touch_active && !app.bar_hidden)
				set_bottom_hidden(&app, true);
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

		int timeout_ms = -1;
		int64_t tnow = now_ms();
		if (app.highlight_until_ms > 0) {
			int64_t rem = app.highlight_until_ms - tnow;
			timeout_ms = (rem > 0) ? (int)rem : 0;
		}
		if (app.autohide_at_ms > 0) {
			int64_t rem = app.autohide_at_ms - tnow;
			int t2 = (rem > 0) ? (int)rem : 0;
			if (timeout_ms < 0 || t2 < timeout_ms)
				timeout_ms = t2;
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
