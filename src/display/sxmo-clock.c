#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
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

struct clock_app {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;

	uint32_t width;
	uint32_t height;
	int scale;
	bool configured;
	bool closed;
};

static void registry_global(void *data, struct wl_registry *reg,
			    uint32_t name, const char *iface, uint32_t ver)
{
	struct clock_app *app = data;
	(void)ver;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
		app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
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

static void layer_surface_configure(void *data, struct zwlr_layer_surface_v1 *ls,
				    uint32_t serial, uint32_t w, uint32_t h)
{
	struct clock_app *app = data;
	if (w > 0)
		app->width = w;
	if (h > 0)
		app->height = h;
	app->configured = true;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	struct clock_app *app = data;
	(void)ls;
	app->closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
	.configure = layer_surface_configure,
	.closed = layer_surface_closed,
};

static void buffer_release(void *data, struct wl_buffer *buf)
{
	(void)data;
	wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener buffer_listener = {
	.release = buffer_release,
};

static void draw_text_centered(cairo_t *cr, const char *markup,
			       const char *font_desc, int w, int y)
{
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font_desc);
	pango_layout_set_font_description(layout, desc);
	pango_font_description_free(desc);

	pango_layout_set_markup(layout, markup, -1);
	pango_layout_set_width(layout, w * PANGO_SCALE);
	pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);

	/* Subtle dark shadow for readability over any wallpaper */
	cairo_save(cr);
	cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.65);
	cairo_move_to(cr, 2.0, y + 2.0);
	pango_cairo_show_layout(cr, layout);
	cairo_restore(cr);

	cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.95);
	cairo_move_to(cr, 0.0, y);
	pango_cairo_show_layout(cr, layout);

	g_object_unref(layout);
}

static void render_frame(struct clock_app *app)
{
	int px_w = (int)app->width * app->scale;
	int px_h = (int)app->height * app->scale;
	int stride = px_w * 4;
	size_t size = (size_t)stride * (size_t)px_h;

	int fd = memfd_create("sxmo-clock", MFD_CLOEXEC);
	if (fd < 0)
		return;
	if (ftruncate(fd, (off_t)size) < 0) {
		close(fd);
		return;
	}

	uint8_t *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		close(fd);
		return;
	}

	cairo_surface_t *cs = cairo_image_surface_create_for_data(
		data, CAIRO_FORMAT_ARGB32, px_w, px_h, stride);
	cairo_t *cr = cairo_create(cs);

	/* Clear transparent */
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

	cairo_scale(cr, app->scale, app->scale);

	time_t now = time(NULL);
	struct tm tm_now;
	localtime_r(&now, &tm_now);

	char time_buf[64];
	char date_buf[64];
	strftime(time_buf, sizeof(time_buf), "%I:%M %p", &tm_now);
	strftime(date_buf, sizeof(date_buf), "%a, %d %b %Y", &tm_now);

	char markup_time[128];
	snprintf(markup_time, sizeof(markup_time), "<b>%s</b>", time_buf);

	draw_text_centered(cr, markup_time, "Sans 42", (int)app->width, 28);
	draw_text_centered(cr, date_buf, "Sans 15", (int)app->width, 102);

	cairo_destroy(cr);
	cairo_surface_destroy(cs);
	munmap(data, size);

	struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
	struct wl_buffer *buf = wl_shm_pool_create_buffer(
		pool, 0, px_w, px_h, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);

	wl_buffer_add_listener(buf, &buffer_listener, NULL);
	wl_surface_set_buffer_scale(app->surface, app->scale);
	wl_surface_attach(app->surface, buf, 0, 0);
	wl_surface_damage_buffer(app->surface, 0, 0, px_w, px_h);
	wl_surface_commit(app->surface);
	wl_display_flush(app->display);
}

int main(void)
{
	struct clock_app app = {
		.width = 360,
		.height = 160,
		.scale = 2,
	};

	app.display = wl_display_connect(NULL);
	if (!app.display) {
		fprintf(stderr, "sxmo-clock: failed to connect to Wayland display\n");
		return 1;
	}

	app.registry = wl_display_get_registry(app.display);
	wl_registry_add_listener(app.registry, &registry_listener, &app);
	wl_display_roundtrip(app.display);

	if (!app.compositor || !app.shm || !app.layer_shell) {
		fprintf(stderr, "sxmo-clock: missing required Wayland globals\n");
		return 1;
	}

	app.surface = wl_compositor_create_surface(app.compositor);

	/* Empty input region so touches pass straight through to Sway/lisgd */
	struct wl_region *empty = wl_compositor_create_region(app.compositor);
	wl_surface_set_input_region(app.surface, empty);
	wl_region_destroy(empty);

	app.layer_surface = zwlr_layer_shell_v1_get_layer_surface(
		app.layer_shell, app.surface, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "sxmo-clock");
	zwlr_layer_surface_v1_set_size(app.layer_surface, app.width, app.height);
	zwlr_layer_surface_v1_set_anchor(
		app.layer_surface,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_margin(app.layer_surface, 48, 0, 0, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(app.layer_surface, 0);
	zwlr_layer_surface_v1_add_listener(app.layer_surface, &layer_surface_listener, &app);

	wl_surface_commit(app.surface);
	wl_display_roundtrip(app.display);

	if (app.configured)
		render_frame(&app);

	int wl_fd = wl_display_get_fd(app.display);
	int last_min = -1;

	while (!app.closed) {
		time_t now = time(NULL);
		struct tm tm_now;
		localtime_r(&now, &tm_now);
		if (tm_now.tm_min != last_min) {
			last_min = tm_now.tm_min;
			render_frame(&app);
		}

		int ms_to_next_min = (60 - tm_now.tm_sec) * 1000 + 50;
		struct pollfd pfd = { .fd = wl_fd, .events = POLLIN };
		int ret = poll(&pfd, 1, ms_to_next_min);
		if (ret < 0 && errno != EINTR)
			break;
		if (ret > 0 && (pfd.revents & POLLIN)) {
			if (wl_display_dispatch(app.display) < 0)
				break;
		}
		wl_display_flush(app.display);
	}

	return 0;
}
