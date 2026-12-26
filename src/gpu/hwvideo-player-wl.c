/*
 * Wayland GTK3 + GStreamer hardware-decoded video player
 * (droidvdec + waylandsink) for Xiaomi Redmi 9A (blossom).
 */
#define _XOPEN_SOURCE 700
#define GST_USE_UNSTABLE_API

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <gdk/gdk.h>
#include <gdk/gdkwayland.h>
#include <glib-unix.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include <gst/wayland/wayland.h>
#include <gtk/gtk.h>

typedef struct {
    const char *file;
    const char *video_url;
    const char *audio_url;
    const char *audio_sink;
    bool has_audio;
    const char *title;
    const char *original;
    const char *video_codec;
    const char *container;
    const char *audio_container;
} PlayerArgs;

typedef struct {
    PlayerArgs args;
    GstElement *pipeline;
    GstElement *vsink;
    GtkWidget *window;
    GtkWidget *video_area;
    GtkWidget *btn_play;
    GtkWidget *pos_label;
    GtkWidget *btn_fs;
    GtkWidget *status;
    bool fullscreen;
    int exit_code;
} AppState;

static void fmt_time(gint64 ns, char *buf, size_t len) {
    if (ns < 0) {
        snprintf(buf, len, "--:--");
        return;
    }
    gint64 secs = ns / GST_SECOND;
    gint64 h = secs / 3600;
    gint64 rem = secs % 3600;
    gint64 m = rem / 60;
    gint64 s = rem % 60;
    if (h > 0) {
        snprintf(buf, len, "%lld:%02lld:%02lld",
                 (long long)h, (long long)m, (long long)s);
    } else {
        snprintf(buf, len, "%02lld:%02lld", (long long)m, (long long)s);
    }
}

static const char *video_chain(const char *codec) {
    if (!codec || !*codec) {
        return "h264parse ! droidvdec";
    }
    if (strcasecmp(codec, "hevc") == 0 || strcasecmp(codec, "h265") == 0) {
        return "h265parse ! droidvdec";
    }
    if (strcasecmp(codec, "vp8") == 0 || strcasecmp(codec, "vp9") == 0) {
        return "droidvdec";
    }
    return "h264parse ! droidvdec";
}

static const char *demux_name(const char *container) {
    if (!container || !*container) {
        return "qtdemux";
    }
    if (strcasecmp(container, "webm") == 0 ||
        strcasecmp(container, "mkv") == 0 ||
        strcasecmp(container, "matroska") == 0) {
        return "matroskademux";
    }
    return "qtdemux";
}

static void print_usage(void) {
    fprintf(stderr,
            "usage: hwvideo-player-wl [--file FILE] [--video-url URL]\n"
            "                         [--audio-url URL] [--audio-sink SINK]\n"
            "                         [--has-audio] [--title TITLE]\n"
            "                         [--original SRC] [--video-codec CODEC]\n"
            "                         [--container EXT] [--audio-container EXT]\n");
}

static int parse_args(int argc, char **argv, PlayerArgs *out) {
    memset(out, 0, sizeof(*out));
    out->title = "Video";
    out->video_codec = "h264";
    out->container = "mp4";

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage();
            return 1;
        } else if (strcmp(a, "--has-audio") == 0) {
            out->has_audio = true;
        } else if (i + 1 < argc) {
            const char *v = argv[++i];
            if (strcmp(a, "--file") == 0) {
                out->file = v;
            } else if (strcmp(a, "--video-url") == 0) {
                out->video_url = v;
            } else if (strcmp(a, "--audio-url") == 0) {
                out->audio_url = v;
            } else if (strcmp(a, "--audio-sink") == 0) {
                out->audio_sink = v;
            } else if (strcmp(a, "--title") == 0) {
                out->title = v;
            } else if (strcmp(a, "--original") == 0) {
                out->original = v;
            } else if (strcmp(a, "--video-codec") == 0) {
                out->video_codec = v;
            } else if (strcmp(a, "--container") == 0) {
                out->container = v;
            } else if (strcmp(a, "--audio-container") == 0) {
                out->audio_container = v;
            } else {
                fprintf(stderr, "hwvideo-player-wl: unrecognized argument: %s\n", a);
                return -1;
            }
        } else {
            fprintf(stderr, "hwvideo-player-wl: missing value or unknown arg: %s\n", a);
            return -1;
        }
    }
    return 0;
}

static GstElement *build_pipeline(const PlayerArgs *args) {
    const char *sink = (args->audio_sink && *args->audio_sink) ? args->audio_sink : NULL;
    const char *vdec = video_chain(args->video_codec);
    const char *vdemux = demux_name(args->container);
    const char *testsrc = getenv("HWVIDEO_TESTSRC");

    GString *desc = g_string_new(NULL);
    if (testsrc && strcmp(testsrc, "1") == 0) {
        g_string_append(desc,
                        "videotestsrc is-live=false num-buffers=300 ! "
                        "video/x-raw,width=640,height=360,framerate=30/1 ! "
                        "videoconvert ! waylandsink name=vsink force-aspect-ratio=true sync=true ");
        if (sink) {
            g_string_append_printf(desc,
                                   "audiotestsrc is-live=false num-buffers=300 ! "
                                   "audioconvert ! audioresample ! audio/x-raw,rate=48000 ! %s sync=true",
                                   sink);
        }
    } else if (args->video_url) {
        g_string_append_printf(desc,
                               "souphttpsrc name=vsrc ! %s name=v v.video_0 ! queue ! "
                               "%s ! videoconvert ! "
                               "waylandsink name=vsink force-aspect-ratio=true sync=true ",
                               vdemux, vdec);
        if (args->audio_url && sink) {
            const char *ademux = demux_name(args->audio_container ? args->audio_container : args->container);
            g_string_append_printf(desc,
                                   "souphttpsrc name=asrc ! %s name=a a.audio_0 ! queue ! "
                                   "decodebin ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! %s sync=true",
                                   ademux, sink);
        }
    } else {
        g_string_append_printf(desc,
                               "filesrc name=fsrc ! %s name=d d.video_0 ! queue ! "
                               "%s ! videoconvert ! "
                               "waylandsink name=vsink force-aspect-ratio=true sync=true ",
                               vdemux, vdec);
        if (args->has_audio && sink) {
            g_string_append_printf(desc,
                                   "d.audio_0 ! queue ! decodebin ! audioconvert ! "
                                   "audioresample ! audio/x-raw,rate=48000 ! %s sync=true",
                                   sink);
        }
    }

    GError *err = NULL;
    GstElement *pipeline = gst_parse_launch(desc->str, &err);
    g_string_free(desc, TRUE);
    if (!pipeline) {
        fprintf(stderr, "hwvideo-player-wl: parse_launch failed: %s\n",
                err ? err->message : "unknown error");
        if (err) {
            g_error_free(err);
        }
        return NULL;
    }
    if (err) {
        g_error_free(err);
    }

    if (args->video_url) {
        GstElement *vsrc = gst_bin_get_by_name(GST_BIN(pipeline), "vsrc");
        if (vsrc) {
            g_object_set(vsrc, "location", args->video_url, NULL);
            gst_object_unref(vsrc);
        }
        if (args->audio_url) {
            GstElement *asrc = gst_bin_get_by_name(GST_BIN(pipeline), "asrc");
            if (asrc) {
                g_object_set(asrc, "location", args->audio_url, NULL);
                gst_object_unref(asrc);
            }
        }
    } else if (args->file) {
        GstElement *fsrc = gst_bin_get_by_name(GST_BIN(pipeline), "fsrc");
        if (fsrc) {
            char resolved[PATH_MAX];
            const char *loc = realpath(args->file, resolved) ? resolved : args->file;
            g_object_set(fsrc, "location", loc, NULL);
            gst_object_unref(fsrc);
        }
    }

    return pipeline;
}

static void apply_overlay(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    AppState *app = (AppState *)user_data;
    if (!app->vsink) {
        return;
    }

    GdkWindow *gdk_win = gtk_widget_get_window(app->video_area);
    if (gdk_win && GDK_IS_WAYLAND_WINDOW(gdk_win)) {
        struct wl_surface *wl_surf = gdk_wayland_window_get_wl_surface(gdk_win);
        if (wl_surf) {
            gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(app->vsink), (guintptr)wl_surf);
        }
    }

    GtkAllocation alloc;
    gtk_widget_get_allocation(app->video_area, &alloc);
    gst_video_overlay_set_render_rectangle(GST_VIDEO_OVERLAY(app->vsink),
                                           alloc.x, alloc.y, alloc.width, alloc.height);
    gst_video_overlay_expose(GST_VIDEO_OVERLAY(app->vsink));
}

static void on_size_allocate(GtkWidget *widget, GdkRectangle *allocation, gpointer user_data) {
    (void)allocation;
    apply_overlay(widget, user_data);
}

static void toggle_play(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    AppState *app = (AppState *)user_data;
    GstState st = GST_STATE_NULL;
    gst_element_get_state(app->pipeline, &st, NULL, 0);
    if (st == GST_STATE_PLAYING) {
        gst_element_set_state(app->pipeline, GST_STATE_PAUSED);
        gtk_button_set_label(GTK_BUTTON(app->btn_play), "Play");
        gtk_label_set_text(GTK_LABEL(app->status), "Paused");
    } else {
        gst_element_set_state(app->pipeline, GST_STATE_PLAYING);
        gtk_button_set_label(GTK_BUTTON(app->btn_play), "Pause");
        gtk_label_set_text(GTK_LABEL(app->status), "");
    }
}

static void on_quit(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    AppState *app = (AppState *)user_data;
    if (app->pipeline) {
        gst_element_set_state(app->pipeline, GST_STATE_NULL);
    }
    if (gtk_main_level() > 0) {
        gtk_main_quit();
    }
}

static gboolean on_unix_signal(gpointer user_data) {
    on_quit(NULL, user_data);
    return G_SOURCE_REMOVE;
}

static void on_fs(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    AppState *app = (AppState *)user_data;
    if (app->fullscreen) {
        gtk_window_unfullscreen(GTK_WINDOW(app->window));
        gtk_button_set_label(GTK_BUTTON(app->btn_fs), "Fullscreen");
        app->fullscreen = false;
    } else {
        gtk_window_fullscreen(GTK_WINDOW(app->window));
        gtk_button_set_label(GTK_BUTTON(app->btn_fs), "Unfullscreen");
        app->fullscreen = true;
    }
}

static void on_mpv(GtkWidget *widget, gpointer user_data) {
    (void)widget;
    AppState *app = (AppState *)user_data;
    const char *src = app->args.original ? app->args.original
                                         : (app->args.file ? app->args.file : app->args.video_url);
    if (!src) {
        return;
    }

    gst_element_set_state(app->pipeline, GST_STATE_NULL);

    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        setenv("HWVIDEO_FORCE_GPU", "0", 1);
        char *const argv_exec[] = {"/usr/local/bin/play-hwvideo", (char *)src, NULL};
        execv("/usr/local/bin/play-hwvideo", argv_exec);
        _exit(127);
    }

    if (gtk_main_level() > 0) {
        gtk_main_quit();
    }
}

static gboolean on_area_press(GtkWidget *widget, GdkEventButton *ev, gpointer user_data) {
    (void)widget;
    if (ev->type == GDK_2BUTTON_PRESS) {
        on_fs(NULL, user_data);
    } else if (ev->type == GDK_BUTTON_PRESS) {
        toggle_play(NULL, user_data);
    }
    return TRUE;
}

static void on_bus_msg(GstBus *bus, GstMessage *msg, gpointer user_data) {
    (void)bus;
    AppState *app = (AppState *)user_data;
    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_ERROR: {
            GError *err = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &err, &dbg);
            fprintf(stderr, "hwvideo-player-wl: GstError: %s (%s)\n",
                    err ? err->message : "unknown", dbg ? dbg : "");
            if (err) {
                g_error_free(err);
            }
            g_free(dbg);
            app->exit_code = 1;
            gst_element_set_state(app->pipeline, GST_STATE_NULL);
            if (gtk_main_level() > 0) {
                gtk_main_quit();
            }
            break;
        }
        case GST_MESSAGE_EOS:
            gst_element_set_state(app->pipeline, GST_STATE_NULL);
            if (gtk_main_level() > 0) {
                gtk_main_quit();
            }
            break;
        default:
            break;
    }
}

static gboolean tick(gpointer user_data) {
    AppState *app = (AppState *)user_data;
    gint64 pos = -1;
    gint64 dur = -1;
    if (gst_element_query_position(app->pipeline, GST_FORMAT_TIME, &pos)) {
        if (!gst_element_query_duration(app->pipeline, GST_FORMAT_TIME, &dur)) {
            dur = -1;
        }
        char pbuf[32], dbuf[32], text[80];
        fmt_time(pos, pbuf, sizeof(pbuf));
        fmt_time(dur, dbuf, sizeof(dbuf));
        snprintf(text, sizeof(text), "%s / %s", pbuf, dbuf);
        gtk_label_set_text(GTK_LABEL(app->pos_label), text);
    }
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv) {
    AppState app;
    memset(&app, 0, sizeof(app));

    int parse_rc = parse_args(argc, argv, &app.args);
    if (parse_rc != 0) {
        return parse_rc > 0 ? 0 : 2;
    }

    const char *testsrc = getenv("HWVIDEO_TESTSRC");
    if (!app.args.file && !app.args.video_url && !(testsrc && strcmp(testsrc, "1") == 0)) {
        fprintf(stderr, "hwvideo-player-wl: missing --file or --video-url\n");
        return 2;
    }

    gtk_init(&argc, &argv);
    gst_init(&argc, &argv);

    app.pipeline = build_pipeline(&app.args);
    if (!app.pipeline) {
        return 1;
    }
    app.vsink = gst_bin_get_by_name(GST_BIN(app.pipeline), "vsink");

    GdkDisplay *display = gdk_display_get_default();
    if (display && app.vsink && GDK_IS_WAYLAND_DISPLAY(display)) {
        struct wl_display *wl_dpy = gdk_wayland_display_get_wl_display(display);
        if (wl_dpy) {
            GstContext *ctx = gst_wl_display_handle_context_new(wl_dpy);
            if (ctx) {
                gst_element_set_context(app.vsink, ctx);
                gst_context_unref(ctx);
            }
        }
    }

    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), app.args.title);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 720, 480);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(app.window), vbox);

    app.video_area = gtk_drawing_area_new();
    gtk_widget_set_hexpand(app.video_area, TRUE);
    gtk_widget_set_vexpand(app.video_area, TRUE);
    gtk_widget_set_size_request(app.video_area, 320, 240);
    gtk_widget_add_events(app.video_area, GDK_BUTTON_PRESS_MASK);
    gtk_box_pack_start(GTK_BOX(vbox), app.video_area, TRUE, TRUE, 0);

    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(controls, 6);
    gtk_widget_set_margin_end(controls, 6);
    gtk_widget_set_margin_bottom(controls, 6);
    gtk_box_pack_start(GTK_BOX(vbox), controls, FALSE, FALSE, 0);

    app.btn_play = gtk_button_new_with_label("Pause");
    app.pos_label = gtk_label_new("00:00 / --:--");
    GtkWidget *btn_mpv = gtk_button_new_with_label("Open in mpv");
    app.btn_fs = gtk_button_new_with_label("Fullscreen");
    GtkWidget *btn_quit = gtk_button_new_with_label("Quit");

    gtk_box_pack_start(GTK_BOX(controls), app.btn_play, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls), app.pos_label, TRUE, TRUE, 4);
    gtk_box_pack_start(GTK_BOX(controls), btn_mpv, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls), app.btn_fs, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls), btn_quit, FALSE, FALSE, 0);

    app.status = gtk_label_new("GPU hw decode (waylandsink). Use mpv for seeking.");
    gtk_label_set_xalign(GTK_LABEL(app.status), 0.0f);
    gtk_widget_set_margin_start(app.status, 6);
    gtk_widget_set_margin_end(app.status, 6);
    gtk_box_pack_start(GTK_BOX(vbox), app.status, FALSE, FALSE, 0);

    gtk_widget_show_all(app.window);
    gtk_widget_realize(app.window);
    gtk_widget_realize(app.video_area);

    apply_overlay(app.video_area, &app);
    g_signal_connect(app.video_area, "realize", G_CALLBACK(apply_overlay), &app);
    g_signal_connect(app.video_area, "size-allocate", G_CALLBACK(on_size_allocate), &app);
    g_signal_connect(app.btn_play, "clicked", G_CALLBACK(toggle_play), &app);
    g_signal_connect(btn_quit, "clicked", G_CALLBACK(on_quit), &app);
    g_signal_connect(app.window, "destroy", G_CALLBACK(on_quit), &app);
    g_signal_connect(app.btn_fs, "clicked", G_CALLBACK(on_fs), &app);
    g_signal_connect(btn_mpv, "clicked", G_CALLBACK(on_mpv), &app);
    g_signal_connect(app.video_area, "button-press-event", G_CALLBACK(on_area_press), &app);

    GstBus *bus = gst_element_get_bus(app.pipeline);
    gst_bus_add_signal_watch(bus);
    g_signal_connect(bus, "message", G_CALLBACK(on_bus_msg), &app);
    gst_object_unref(bus);

    guint timer_id = g_timeout_add(500, tick, &app);
    g_unix_signal_add(SIGTERM, on_unix_signal, &app);
    g_unix_signal_add(SIGINT, on_unix_signal, &app);

    if (gst_element_set_state(app.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "hwvideo-player-wl: failed to start playback\n");
        g_source_remove(timer_id);
        gst_element_set_state(app.pipeline, GST_STATE_NULL);
        if (app.vsink) {
            gst_object_unref(app.vsink);
        }
        gst_object_unref(app.pipeline);
        return 1;
    }

    gtk_main();

    g_source_remove(timer_id);
    gst_element_set_state(app.pipeline, GST_STATE_NULL);
    if (app.vsink) {
        gst_object_unref(app.vsink);
    }
    gst_object_unref(app.pipeline);
    return app.exit_code;
}
