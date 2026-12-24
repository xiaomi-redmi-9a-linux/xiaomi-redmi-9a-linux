use std::cell::Cell;
use std::env;
use std::rc::Rc;

use gtk::prelude::*;
use gstreamer as gst;
use gstreamer::prelude::*;
use gstreamer_video::prelude::*;

fn fmt_time(ns: Option<gst::ClockTime>) -> String {
    let Some(ns) = ns else { return "--:--".to_string(); };
    let secs = ns.seconds();
    let h = secs / 3600;
    let m = (secs % 3600) / 60;
    let s = secs % 60;
    if h > 0 { format!("{}:{:02}:{:02}", h, m, s) } else { format!("{:02}:{:02}", m, s) }
}

struct Args {
    file: Option<String>,
    video_url: Option<String>,
    audio_url: Option<String>,
    audio_sink: Option<String>,
    has_audio: bool,
    title: String,
    original: Option<String>,
}

fn parse_args() -> Args {
    let mut args = Args { file: None, video_url: None, audio_url: None, audio_sink: None, has_audio: false, title: "HW Video Player (Rust)".to_string(), original: None };
    let mut it = env::args().skip(1);
    while let Some(a) = it.next() {
        match a.as_str() {
            "--file" => args.file = it.next(),
            "--video-url" => args.video_url = it.next(),
            "--audio-url" => args.audio_url = it.next(),
            "--audio-sink" => args.audio_sink = it.next(),
            "--title" => args.title = it.next().unwrap_or_else(|| args.title.clone()),
            "--original" => args.original = it.next(),
            "--has-audio" => args.has_audio = true,
            _ => {}
        }
    }
    args
}

fn build_pipeline(args: &Args) -> Result<gst::Pipeline, String> {
    let sink = args.audio_sink.clone().unwrap_or_default();
    let has_sink = !sink.is_empty();
    let desc = if std::env::var("HWVIDEO_TESTSRC").ok().as_deref() == Some("1") {
        let mut d = String::from("videotestsrc is-live=false num-buffers=300 ! video/x-raw,width=640,height=360,framerate=30/1 ! videoconvert ! xvimagesink name=vsink force-aspect-ratio=true sync=true ");
        if has_sink { d.push_str(&format!("audiotestsrc is-live=false num-buffers=300 ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! {} sync=true", sink)); }
        d
    } else if args.video_url.is_some() {
        let mut d = String::from("souphttpsrc name=vsrc ! qtdemux name=v v.video_0 ! queue ! h264parse ! droidvdec ! videoconvert ! xvimagesink name=vsink force-aspect-ratio=true sync=true ");
        if args.audio_url.is_some() && has_sink {
            d.push_str(&format!("souphttpsrc name=asrc ! qtdemux name=a a.audio_0 ! queue ! decodebin ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! {} sync=true", sink));
        }
        d
    } else {
        let mut d = String::from("filesrc name=fsrc ! qtdemux name=d d.video_0 ! queue ! h264parse ! droidvdec ! videoconvert ! xvimagesink name=vsink force-aspect-ratio=true sync=true ");
        if args.has_audio && has_sink {
            d.push_str(&format!("d.audio_0 ! queue ! decodebin ! audioconvert ! audioresample ! audio/x-raw,rate=48000 ! {} sync=true", sink));
        }
        d
    };
    eprintln!("hwvideo-player-rs: pipeline: {}", desc);
    let pipeline = gst::parse_launch(&desc).map_err(|e| format!("parse_launch failed: {e}"))?.downcast::<gst::Pipeline>().map_err(|_| "not a pipeline".to_string())?;
    if let Some(vurl) = &args.video_url {
        if let Some(src) = pipeline.by_name("vsrc") { src.set_property("location", vurl); }
        if let Some(aurl) = &args.audio_url { if let Some(src) = pipeline.by_name("asrc") { src.set_property("location", aurl); } }
    } else if let Some(file) = &args.file {
        if let Some(src) = pipeline.by_name("fsrc") {
            let abs = std::fs::canonicalize(file).unwrap_or_else(|_| std::path::PathBuf::from(file));
            src.set_property("location", abs.to_string_lossy().to_string());
        }
    }
    Ok(pipeline)
}

fn main() {
    gtk::init().expect("gtk init");
    gst::init().expect("gst init");
    let args = parse_args();
    if args.file.is_none() && args.video_url.is_none() { eprintln!("hwvideo-player-rs: missing --file or --video-url"); std::process::exit(2); }
    let pipeline = match build_pipeline(&args) { Ok(p) => p, Err(e) => { eprintln!("hwvideo-player-rs: {e}"); std::process::exit(2); } };

    let window = gtk::Window::new(gtk::WindowType::Toplevel);
    window.set_title(&args.title);
    window.set_default_size(720, 480);
    let vbox = gtk::Box::new(gtk::Orientation::Vertical, 4);
    window.add(&vbox);

    let video_area = gtk::DrawingArea::new();
    video_area.set_hexpand(true); video_area.set_vexpand(true); video_area.set_size_request(320, 240);
    video_area.add_events(gdk::EventMask::BUTTON_PRESS_MASK);
    vbox.pack_start(&video_area, true, true, 0);

    let controls = gtk::Box::new(gtk::Orientation::Horizontal, 6);
    controls.set_margin_start(6); controls.set_margin_end(6); controls.set_margin_bottom(6);
    vbox.pack_start(&controls, false, false, 0);

    let btn_play = gtk::Button::with_label("Pause");
    let btn_back = gtk::Button::with_label("-10s");
    let btn_fwd = gtk::Button::with_label("+10s");
    let pos_label = gtk::Label::new(Some("00:00 / --:--"));
    let adjustment = gtk::Adjustment::new(0.0, 0.0, 1000.0, 1.0, 10.0, 0.0);
    let scale = gtk::Scale::new(gtk::Orientation::Horizontal, Some(&adjustment));
    scale.set_draw_value(false); scale.set_hexpand(true);
    let btn_fs = gtk::Button::with_label("Fullscreen");
    let btn_mpv = gtk::Button::with_label("Open in mpv");
    let btn_quit = gtk::Button::with_label("Quit");

    // MTK droidvdec/OMX seek is unreliable on this stack (accepted but no frames
    // resume). Keep the UI honest; mpv is the default for seekable playback.
    btn_back.set_sensitive(false);
    btn_fwd.set_sensitive(false);
    scale.set_sensitive(false);
    btn_back.set_tooltip_text(Some("Seek is not supported by MTK hw decode on this device"));
    btn_fwd.set_tooltip_text(Some("Seek is not supported by MTK hw decode on this device"));
    scale.set_tooltip_text(Some("Seek is not supported by MTK hw decode on this device"));
    btn_mpv.set_tooltip_text(Some("Open this video in mpv for reliable seeking"));

    controls.pack_start(&btn_play, false, false, 0);
    controls.pack_start(&btn_back, false, false, 0);
    controls.pack_start(&btn_fwd, false, false, 0);
    controls.pack_start(&pos_label, false, false, 4);
    controls.pack_start(&scale, true, true, 0);
    controls.pack_start(&btn_mpv, false, false, 0);
    controls.pack_start(&btn_fs, false, false, 0);
    controls.pack_start(&btn_quit, false, false, 0);

    let status = gtk::Label::new(Some("GPU hw decode (no reliable seek). Use mpv for seeking."));
    status.set_xalign(0.0); status.set_margin_start(6); status.set_margin_end(6);
    vbox.pack_start(&status, false, false, 0);

    window.show_all(); window.realize(); video_area.realize();

    // Embed xvimagesink into the drawing area (X11).
    #[link(name = "gdk-3")]
    extern "C" { fn gdk_x11_window_get_xid(window: *mut std::ffi::c_void) -> u64; }
    let set_overlay = {
        let pipeline = pipeline.clone();
        move |area: &gtk::DrawingArea| {
            if let Some(sink) = pipeline.by_name("vsink") {
                if let Ok(overlay) = sink.dynamic_cast::<gstreamer_video::VideoOverlay>() {
                    if let Some(gdk_window) = area.window() {
                        unsafe {
                            let ptr = gdk_window.as_ptr() as *mut std::ffi::c_void;
                            let xid = gdk_x11_window_get_xid(ptr);
                            if xid != 0 { overlay.set_window_handle(xid as usize); }
                        }
                    }
                    let alloc = area.allocation();
                    let _ = overlay.set_render_rectangle(alloc.x(), alloc.y(), alloc.width(), alloc.height());
                    overlay.expose();
                }
            }
        }
    };
    // DrawingArea is already realized (we called realize() above), so connect_realize
    // would be too late. Set handle now and also on future realize/size changes.
    set_overlay(&video_area);
    let set_overlay_r = { let pipeline = pipeline.clone(); move |area: &gtk::DrawingArea| {
        if let Some(sink) = pipeline.by_name("vsink") {
            if let Ok(overlay) = sink.dynamic_cast::<gstreamer_video::VideoOverlay>() {
                if let Some(gdk_window) = area.window() {
                    unsafe { let ptr = gdk_window.as_ptr() as *mut std::ffi::c_void; let xid = gdk_x11_window_get_xid(ptr); if xid != 0 { overlay.set_window_handle(xid as usize); } }
                }
                let alloc = area.allocation();
                let _ = overlay.set_render_rectangle(alloc.x(), alloc.y(), alloc.width(), alloc.height());
                overlay.expose();
            }
        }
    }};
    video_area.connect_realize(move |area| set_overlay_r(area));

    let pipeline = Rc::new(pipeline);
    let duration: Rc<Cell<u64>> = Rc::new(Cell::new(u64::MAX));
    let last_pos: Rc<Cell<u64>> = Rc::new(Cell::new(0));
    let seeking: Rc<Cell<bool>> = Rc::new(Cell::new(false));
    let fullscreen: Rc<Cell<bool>> = Rc::new(Cell::new(false));

    if pipeline.set_state(gst::State::Playing).is_err() { eprintln!("hwvideo-player-rs: failed to start playback"); std::process::exit(1); }

    let p = pipeline.clone(); let b = btn_play.clone(); let status_c = status.clone();
    btn_play.connect_clicked(move |_| {
        let (_, state, _) = p.state(gst::ClockTime::NONE);
        if state == gst::State::Playing { let _ = p.set_state(gst::State::Paused); b.set_label("Play"); status_c.set_text("Paused"); }
        else { let _ = p.set_state(gst::State::Playing); b.set_label("Pause"); status_c.set_text(""); }
    });

    let do_seek = {
        let p = pipeline.clone(); let duration = duration.clone(); let last_pos = last_pos.clone(); let status = status.clone();
        Rc::new(move |delta_secs: i64| {
            let pos_ns = p.query_position::<gst::ClockTime>().map(|t| t.nseconds()).unwrap_or_else(|| last_pos.get());
            let mut target = pos_ns as i64 + delta_secs * 1_000_000_000i64;
            if target < 0 { target = 0; }
            let dur = duration.get();
            if dur > 0 && dur != u64::MAX { let max = dur.saturating_sub(1_000_000_000); if (target as u64) > max { target = max as i64; } }
            let t = gst::ClockTime::from_nseconds(target as u64);
            let ok = p.seek_simple(gst::SeekFlags::FLUSH | gst::SeekFlags::KEY_UNIT, t).is_ok()
                || p.seek_simple(gst::SeekFlags::FLUSH | gst::SeekFlags::ACCURATE, t).is_ok()
                || p.seek_simple(gst::SeekFlags::FLUSH, t).is_ok()
                || p.seek_simple(gst::SeekFlags::KEY_UNIT, t).is_ok();
            eprintln!("hwvideo-player-rs: seek delta={} target={}ns ok={}", delta_secs, target, ok);
            if ok { status.set_text(&format!("Seek to {}", fmt_time(Some(t)))); } else { status.set_text("Seek failed (decoder/stream may not support seek)"); }
        })
    };
    let status_seek = status.clone();
    btn_back.connect_clicked(move |_| { status_seek.set_text("Seek unsupported on MTK hw decode; use \"Open in mpv\"."); });
    let status_seek = status.clone();
    btn_fwd.connect_clicked(move |_| { status_seek.set_text("Seek unsupported on MTK hw decode; use \"Open in mpv\"."); });
    let _ = do_seek; // keep helper (may be useful if hw seek becomes viable)

    let p = pipeline.clone(); btn_quit.connect_clicked(move |_| { let _ = p.set_state(gst::State::Null); gtk::main_quit(); });

    // "Open in mpv" fallback for reliable seeking.
    let original = args.original.clone().or_else(|| args.file.clone()).or_else(|| args.video_url.clone());
    let p = pipeline.clone(); let status_mpv = status.clone();
    btn_mpv.connect_clicked(move |_| {
        let Some(src) = original.clone() else { status_mpv.set_text("No source available to open in mpv"); return; };
        let _ = p.set_state(gst::State::Null);
        // Run play-hwvideo with GPU disabled so it takes the mpv path.
        let mut cmd = std::process::Command::new("/usr/local/bin/play-hwvideo");
        cmd.arg(&src).env("HWVIDEO_FORCE_GPU", "0");
        cmd.stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        match cmd.spawn() {
            Ok(_) => gtk::main_quit(),
            Err(e) => { eprintln!("hwvideo-player-rs: failed to launch mpv fallback: {e}"); status_mpv.set_text("Failed to launch mpv fallback"); }
        }
    });

    let win = window.clone(); let fs = fullscreen.clone(); let btn_fs_c = btn_fs.clone();
    btn_fs.connect_clicked(move |_| {
        if fs.get() { win.unfullscreen(); btn_fs_c.set_label("Fullscreen"); fs.set(false); }
        else { win.fullscreen(); btn_fs_c.set_label("Unfullscreen"); fs.set(true); }
    });

    let seeking_c = seeking.clone(); scale.connect_button_press_event(move |_, _| { seeking_c.set(true); glib::Propagation::Proceed });
    let seeking_c = seeking.clone(); let p = pipeline.clone(); let duration_c = duration.clone(); let adj = adjustment.clone();
    scale.connect_button_release_event(move |_, _| {
        seeking_c.set(false);
        let dur = duration_c.get();
        if dur > 0 && dur != u64::MAX { let v = adj.value(); let target = ((v / 1000.0) * (dur as f64)) as u64; let t = gst::ClockTime::from_nseconds(target); let _ = p.seek_simple(gst::SeekFlags::FLUSH | gst::SeekFlags::KEY_UNIT, t).is_ok() || p.seek_simple(gst::SeekFlags::FLUSH, t).is_ok(); }
        glib::Propagation::Proceed
    });

    let p = pipeline.clone(); let b = btn_play.clone(); let status_c = status.clone(); let win2 = window.clone(); let fs2 = fullscreen.clone(); let btn_fs2 = btn_fs.clone();
    video_area.connect_button_press_event(move |_, ev| {
        if ev.event_type() == gdk::EventType::DoubleButtonPress {
            if fs2.get() { win2.unfullscreen(); btn_fs2.set_label("Fullscreen"); fs2.set(false); } else { win2.fullscreen(); btn_fs2.set_label("Unfullscreen"); fs2.set(true); }
            return glib::Propagation::Stop;
        }
        let (_, state, _) = p.state(gst::ClockTime::NONE);
        if state == gst::State::Playing { let _ = p.set_state(gst::State::Paused); b.set_label("Play"); status_c.set_text("Paused"); }
        else { let _ = p.set_state(gst::State::Playing); b.set_label("Pause"); status_c.set_text(""); }
        glib::Propagation::Stop
    });

    let p = pipeline.clone(); let bplay = btn_play.clone(); let status_k = status.clone(); let win_k = window.clone(); let fs_k = fullscreen.clone(); let btn_fs_k = btn_fs.clone();
    window.connect_key_press_event(move |_, ev| {
        use gdk::keys::constants as keys;
        match ev.keyval() {
            keys::space | keys::p | keys::P => { let (_, state, _) = p.state(gst::ClockTime::NONE); if state == gst::State::Playing { let _ = p.set_state(gst::State::Paused); bplay.set_label("Play"); status_k.set_text("Paused"); } else { let _ = p.set_state(gst::State::Playing); bplay.set_label("Pause"); status_k.set_text("GPU hw decode (no reliable seek). Use mpv for seeking."); } }
            keys::Left | keys::Right | keys::Up | keys::Down => { status_k.set_text("Seek unsupported on MTK hw decode; use \"Open in mpv\"."); }
            keys::f | keys::F11 => { if fs_k.get() { win_k.unfullscreen(); btn_fs_k.set_label("Fullscreen"); fs_k.set(false); } else { win_k.fullscreen(); btn_fs_k.set_label("Unfullscreen"); fs_k.set(true); } }
            keys::q | keys::Escape => { let _ = p.set_state(gst::State::Null); gtk::main_quit(); }
            _ => {}
        }
        glib::Propagation::Proceed
    });

    let p = pipeline.clone(); let duration_c = duration.clone(); let last_pos_c = last_pos.clone(); let seeking_c = seeking.clone(); let pos_label_c = pos_label.clone(); let adj_c = adjustment.clone(); let video_area_c = video_area.clone(); let pipeline_c = pipeline.clone();
    glib::timeout_add_local(std::time::Duration::from_millis(500), move || {
        if let Some(dur) = p.query_duration::<gst::ClockTime>() { duration_c.set(dur.nseconds()); }
        if let Some(pos) = p.query_position::<gst::ClockTime>() {
            last_pos_c.set(pos.nseconds());
            let dur = duration_c.get();
            if dur > 0 && dur != u64::MAX && !seeking_c.get() { adj_c.set_value((pos.nseconds() as f64 / dur as f64) * 1000.0); }
            let dur_t = if dur == 0 || dur == u64::MAX { None } else { Some(gst::ClockTime::from_nseconds(dur)) };
            pos_label_c.set_text(&format!("{} / {}", fmt_time(Some(pos)), fmt_time(dur_t)));
        }
        if let Some(sink) = pipeline_c.by_name("vsink") {
            if let Ok(overlay) = sink.dynamic_cast::<gstreamer_video::VideoOverlay>() {
                let alloc = video_area_c.allocation();
                let _ = overlay.set_render_rectangle(alloc.x(), alloc.y(), alloc.width(), alloc.height());
                overlay.expose();
            }
        }
        glib::ControlFlow::Continue
    });

    let bus = pipeline.bus().expect("bus");
    let p_bus = pipeline.clone(); let status_bus = status.clone(); let btn_bus = btn_play.clone();
    let _watch = bus.add_watch_local(move |_, msg| {
        use gst::MessageView;
        match msg.view() {
            MessageView::Error(err) => { eprintln!("hwvideo-player-rs: gst error: {} ({:?})", err.error(), err.debug()); status_bus.set_text(&format!("Error: {}", err.error())); let _ = p_bus.set_state(gst::State::Null); gtk::main_quit(); }
            MessageView::Eos(_) => { status_bus.set_text("End of stream"); let _ = p_bus.set_state(gst::State::Ready); btn_bus.set_label("Play"); }
            MessageView::StateChanged(sc) => { use gstreamer::prelude::Cast; if sc.src().map(|s| s.as_ptr() == (p_bus.as_ref() as &gst::Pipeline).upcast_ref::<gst::Object>().as_ptr()).unwrap_or(false) && sc.current() == gst::State::Playing { status_bus.set_text(""); } }
            _ => {}
        }
        glib::ControlFlow::Continue
    }).expect("watch");

    let p2 = pipeline.clone();
    window.connect_delete_event(move |_, _| { let _ = p2.set_state(gst::State::Null); gtk::main_quit(); glib::Propagation::Proceed });

    gtk::main();
}