mod gtk_ffi;
mod locate;
mod modem;
mod operators;

use std::ffi::{c_int, c_void};
use std::ptr;
use std::sync::mpsc::{self, Receiver, Sender};
use std::thread;
use std::time::Instant;

use gtk_ffi::{
    cstr, GtkApi, GTK_ORIENTATION_HORIZONTAL, GTK_ORIENTATION_VERTICAL, GTK_POLICY_AUTOMATIC,
    GTK_POLICY_NEVER, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION, GTK_WINDOW_TOPLEVEL,
};
use locate::{geolocate_cells, GeoFix};
use modem::{scan_towers, set_rat_mode, set_rf, CellInfo, RatMode, ScanResult};

const CSS: &str = r#"
window {
    background-color: #0d0f12;
    color: #e0e6ed;
    font-family: sans-serif;
}
button {
    background-image: none;
    box-shadow: none;
    text-shadow: none;
    border-radius: 12px;
    font-size: 14px;
    font-weight: 700;
    padding: 10px 8px;
    border: 1px solid #2b3442;
    background-color: #1f2630;
    color: #ffffff;
}
button:active {
    background-color: #2c3645;
}
.card {
    background-color: #181c22;
    border-radius: 18px;
    padding: 16px;
    margin: 6px 12px;
    border: 1px solid #28303d;
}
.cell-card {
    background-color: #14181e;
    border-radius: 14px;
    padding: 12px 14px;
    margin: 5px 12px;
    border: 1px solid #252d3a;
}
.header-title {
    font-size: 21px;
    font-weight: 800;
    color: #ffffff;
}
.close-btn {
    background-color: #2a1d22;
    border-color: #5a2b38;
    color: #ff6b81;
    padding: 8px 14px;
    font-size: 18px;
}
.operator-title {
    font-size: 24px;
    font-weight: 800;
    color: #00e5ff;
}
.sub-text {
    font-size: 14px;
    color: #9bb0c9;
}
.badge-on {
    font-size: 13px;
    font-weight: 700;
    color: #00e676;
}
.badge-off {
    font-size: 13px;
    font-weight: 700;
    color: #8da0b8;
}
.sig-good {
    font-size: 22px;
    font-weight: 800;
    color: #00e676;
}
.sig-mid {
    font-size: 22px;
    font-weight: 800;
    color: #ffab00;
}
.sig-weak {
    font-size: 22px;
    font-weight: 800;
    color: #ff5252;
}
.btn-primary {
    background-color: #0077cc;
    border-color: #1a90e6;
}
.btn-rf-on {
    background-color: #00a152;
    border-color: #00c853;
}
.btn-rf-off {
    background-color: #374151;
    border-color: #4b5563;
}
"#;

enum WorkerMsg {
    ScanDone(ScanResult),
    RfDone(Result<(), String>),
    ModeDone(Result<(), String>),
    LocateDone(Result<GeoFix, String>),
}

struct AppState {
    gtk: GtkApi,
    tx: Sender<WorkerMsg>,
    rx: Receiver<WorkerMsg>,
    busy: bool,
    rf_on: bool,
    rat_mode: RatMode,
    auto_scan: bool,
    last_auto: Instant,
    last_cells: Vec<CellInfo>,

    status_label: *mut c_void,
    rf_badge: *mut c_void,
    serving_op: *mut c_void,
    serving_sig: *mut c_void,
    serving_meta: *mut c_void,
    list_box: *mut c_void,
    scan_btn: *mut c_void,
    mode_btn: *mut c_void,
    locate_btn: *mut c_void,
    auto_btn: *mut c_void,
    rf_btn: *mut c_void,
}

unsafe fn add_class(gtk: &GtkApi, widget: *mut c_void, cls: &str) {
    let ctx = (gtk.gtk_widget_get_style_context)(widget);
    let c = cstr(cls);
    (gtk.gtk_style_context_add_class)(ctx, c.as_ptr());
}

unsafe fn remove_class(gtk: &GtkApi, widget: *mut c_void, cls: &str) {
    let ctx = (gtk.gtk_widget_get_style_context)(widget);
    let c = cstr(cls);
    (gtk.gtk_style_context_remove_class)(ctx, c.as_ptr());
}

unsafe fn set_label(gtk: &GtkApi, label: *mut c_void, text: &str) {
    let c = cstr(text);
    (gtk.gtk_label_set_text)(label, c.as_ptr());
}

unsafe fn set_btn_label(gtk: &GtkApi, btn: *mut c_void, text: &str) {
    let c = cstr(text);
    (gtk.gtk_button_set_label)(btn, c.as_ptr());
}

unsafe extern "C" fn destroy_child(widget: *mut c_void, data: *mut c_void) {
    let gtk = &*(data as *const GtkApi);
    (gtk.gtk_widget_destroy)(widget);
}

fn fmt_hex_dec(hex: &str) -> String {
    if hex == "-" || hex.is_empty() {
        return "-".to_string();
    }
    match u64::from_str_radix(hex, 16) {
        Ok(dec) => format!("{dec} (0x{hex})"),
        Err(_) => hex.to_string(),
    }
}

fn format_dbm(dbm: Option<i32>) -> (String, &'static str) {
    match dbm {
        Some(v) if v >= -85 => (format!("{v} dBm"), "sig-good"),
        Some(v) if v >= -100 => (format!("{v} dBm"), "sig-mid"),
        Some(v) => (format!("{v} dBm"), "sig-weak"),
        None => ("-- dBm".to_string(), "badge-off"),
    }
}

unsafe fn trigger_scan(state: &mut AppState) {
    if state.busy {
        return;
    }
    state.busy = true;
    set_btn_label(&state.gtk, state.scan_btn, "Scanning...");
    let tx = state.tx.clone();
    thread::spawn(move || {
        let res = scan_towers();
        let _ = tx.send(WorkerMsg::ScanDone(res));
    });
}

unsafe fn update_ui(state: &mut AppState, res: ScanResult) {
    state.rf_on = res.rf_on;
    state.rat_mode = res.rat_mode;
    state.last_cells = res.cells.clone();
    set_btn_label(&state.gtk, state.mode_btn, res.rat_mode.label());
    set_label(&state.gtk, state.status_label, &res.status_note);

    if res.rf_on {
        set_label(&state.gtk, state.rf_badge, "● RF ON");
        remove_class(&state.gtk, state.rf_badge, "badge-off");
        add_class(&state.gtk, state.rf_badge, "badge-on");
        set_btn_label(&state.gtk, state.rf_btn, "RF: ON");
        remove_class(&state.gtk, state.rf_btn, "btn-rf-off");
        add_class(&state.gtk, state.rf_btn, "btn-rf-on");
    } else {
        set_label(&state.gtk, state.rf_badge, "○ RF OFF");
        remove_class(&state.gtk, state.rf_badge, "badge-on");
        add_class(&state.gtk, state.rf_badge, "badge-off");
        set_btn_label(&state.gtk, state.rf_btn, "RF: OFF");
        remove_class(&state.gtk, state.rf_btn, "btn-rf-on");
        add_class(&state.gtk, state.rf_btn, "btn-rf-off");
    }

    if let Some(first) = res.cells.first() {
        set_label(&state.gtk, state.serving_op, &first.operator);
        let (sig_txt, sig_cls) = format_dbm(first.dbm);
        set_label(&state.gtk, state.serving_sig, &sig_txt);
        for c in ["sig-good", "sig-mid", "sig-weak", "badge-off"] {
            remove_class(&state.gtk, state.serving_sig, c);
        }
        add_class(&state.gtk, state.serving_sig, sig_cls);
        let meta = format!(
            "{}  |  CID: {}  |  LAC: {}",
            first.rat,
            fmt_hex_dec(&first.cid),
            fmt_hex_dec(&first.lac)
        );
        set_label(&state.gtk, state.serving_meta, &meta);
    } else {
        set_label(&state.gtk, state.serving_op, "No Cell Tower");
        set_label(&state.gtk, state.serving_sig, "-- dBm");
        for c in ["sig-good", "sig-mid", "sig-weak"] {
            remove_class(&state.gtk, state.serving_sig, c);
        }
        add_class(&state.gtk, state.serving_sig, "badge-off");
        set_label(
            &state.gtk,
            state.serving_meta,
            if res.rf_on {
                "Waiting for tower broadcast..."
            } else {
                "Turn RF ON to scan nearby towers"
            },
        );
    }

    (state.gtk.gtk_container_foreach)(
        state.list_box,
        destroy_child,
        &state.gtk as *const GtkApi as *mut c_void,
    );

    for (idx, cell) in res.cells.iter().enumerate() {
        add_cell_card(&state.gtk, state.list_box, idx, cell);
    }
    (state.gtk.gtk_widget_show_all)(state.list_box);
}

unsafe fn add_cell_card(gtk: &GtkApi, list_box: *mut c_void, idx: usize, cell: &CellInfo) {
    let card = (gtk.gtk_box_new)(GTK_ORIENTATION_VERTICAL, 4);
    add_class(gtk, card, "cell-card");

    let top = (gtk.gtk_box_new)(GTK_ORIENTATION_HORIZONTAL, 8);
    let role = if idx == 0 { "Serving" } else { "Neighbor" };
    let title_str = format!("[{role}] {}", cell.operator);
    let title_lbl = (gtk.gtk_label_new)(cstr(&title_str).as_ptr());
    (gtk.gtk_label_set_xalign)(title_lbl, 0.0);
    (gtk.gtk_box_pack_start)(top, title_lbl, 1, 1, 0);

    let (sig_txt, sig_cls) = format_dbm(cell.dbm);
    let sig_lbl = (gtk.gtk_label_new)(cstr(&sig_txt).as_ptr());
    add_class(gtk, sig_lbl, sig_cls);
    (gtk.gtk_box_pack_start)(top, sig_lbl, 0, 0, 0);
    (gtk.gtk_box_pack_start)(card, top, 0, 0, 0);

    let detail = format!(
        "{}  |  MCC: {}  MNC: {:02}\nCID: {}  |  LAC: {}",
        cell.rat,
        cell.mcc,
        cell.mnc,
        fmt_hex_dec(&cell.cid),
        fmt_hex_dec(&cell.lac)
    );
    let detail_lbl = (gtk.gtk_label_new)(cstr(&detail).as_ptr());
    (gtk.gtk_label_set_xalign)(detail_lbl, 0.0);
    (gtk.gtk_label_set_line_wrap)(detail_lbl, 1);
    add_class(gtk, detail_lbl, "sub-text");
    (gtk.gtk_box_pack_start)(card, detail_lbl, 0, 0, 0);

    (gtk.gtk_box_pack_start)(list_box, card, 0, 0, 0);
}

unsafe extern "C" fn on_close(_w: *mut c_void, data: *mut c_void) {
    let state = &*(data as *mut AppState);
    (state.gtk.gtk_main_quit)();
    std::process::exit(0);
}

unsafe extern "C" fn on_scan_clicked(_w: *mut c_void, data: *mut c_void) {
    let state = &mut *(data as *mut AppState);
    trigger_scan(state);
}

unsafe extern "C" fn on_auto_clicked(_w: *mut c_void, data: *mut c_void) {
    let state = &mut *(data as *mut AppState);
    state.auto_scan = !state.auto_scan;
    if state.auto_scan {
        set_btn_label(&state.gtk, state.auto_btn, "Auto: ON");
        add_class(&state.gtk, state.auto_btn, "btn-primary");
        state.last_auto = Instant::now();
        trigger_scan(state);
    } else {
        set_btn_label(&state.gtk, state.auto_btn, "Auto: OFF");
        remove_class(&state.gtk, state.auto_btn, "btn-primary");
    }
}

unsafe extern "C" fn on_mode_clicked(_w: *mut c_void, data: *mut c_void) {
    let state = &mut *(data as *mut AppState);
    if state.busy {
        return;
    }
    let next = state.rat_mode.next();
    state.rat_mode = next;
    state.busy = true;
    set_btn_label(&state.gtk, state.mode_btn, next.label());
    set_label(
        &state.gtk,
        state.status_label,
        &format!("Switching to {}...", next.label()),
    );
    let tx = state.tx.clone();
    thread::spawn(move || {
        let r = set_rat_mode(next);
        if r.is_ok() {
            thread::sleep(std::time::Duration::from_millis(2500));
        }
        let _ = tx.send(WorkerMsg::ModeDone(r));
    });
}

unsafe extern "C" fn on_locate_clicked(_w: *mut c_void, data: *mut c_void) {
    let state = &mut *(data as *mut AppState);
    if state.busy {
        return;
    }
    if state.last_cells.is_empty() {
        set_label(&state.gtk, state.status_label, "Scan a tower first before locating.");
        return;
    }
    state.busy = true;
    set_btn_label(&state.gtk, state.locate_btn, "...");
    set_label(&state.gtk, state.status_label, "Querying BeaconDB...");
    let cells = state.last_cells.clone();
    let tx = state.tx.clone();
    thread::spawn(move || {
        let r = geolocate_cells(&cells);
        let _ = tx.send(WorkerMsg::LocateDone(r));
    });
}

unsafe extern "C" fn on_rf_clicked(_w: *mut c_void, data: *mut c_void) {
    let state = &mut *(data as *mut AppState);
    if state.busy {
        return;
    }
    let target = !state.rf_on;
    state.busy = true;
    set_label(
        &state.gtk,
        state.status_label,
        if target {
            "Starting modem & enabling RF..."
        } else {
            "Disabling RF..."
        },
    );
    let tx = state.tx.clone();
    thread::spawn(move || {
        let r = set_rf(target);
        if r.is_ok() && target {
            thread::sleep(std::time::Duration::from_millis(1800));
        }
        let _ = tx.send(WorkerMsg::RfDone(r));
    });
}

unsafe extern "C" fn on_tick(data: *mut c_void) -> c_int {
    let state = &mut *(data as *mut AppState);
    while let Ok(msg) = state.rx.try_recv() {
        match msg {
            WorkerMsg::ScanDone(res) => {
                state.busy = false;
                set_btn_label(&state.gtk, state.scan_btn, "Scan");
                update_ui(state, res);
            }
            WorkerMsg::RfDone(res) | WorkerMsg::ModeDone(res) => {
                state.busy = false;
                if let Err(e) = res {
                    set_label(&state.gtk, state.status_label, &e);
                } else {
                    trigger_scan(state);
                }
            }
            WorkerMsg::LocateDone(res) => {
                state.busy = false;
                set_btn_label(&state.gtk, state.locate_btn, "Locate");
                match res {
                    Ok(fix) => {
                        let txt = format!(
                            "Approx: {:.5}, {:.5} (±{:.0} m)",
                            fix.lat, fix.lng, fix.accuracy_m
                        );
                        set_label(&state.gtk, state.status_label, &txt);
                    }
                    Err(e) => {
                        set_label(&state.gtk, state.status_label, &e);
                    }
                }
            }
        }
    }
    if state.auto_scan && !state.busy && state.last_auto.elapsed().as_secs() >= 3 {
        state.last_auto = Instant::now();
        trigger_scan(state);
    }
    1
}

fn main() {
    unsafe {
        let gtk = GtkApi::load();
        let mut argc = 0;
        (gtk.gtk_init)(&mut argc, ptr::null_mut());

        let provider = (gtk.gtk_css_provider_new)();
        let css_c = cstr(CSS);
        (gtk.gtk_css_provider_load_from_data)(provider, css_c.as_ptr(), -1, ptr::null_mut());
        let screen = (gtk.gdk_screen_get_default)();
        (gtk.gtk_style_context_add_provider_for_screen)(
            screen,
            provider,
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION,
        );

        let win = (gtk.gtk_window_new)(GTK_WINDOW_TOPLEVEL);
        (gtk.gtk_window_set_title)(win, cstr("Cell Tower Scanner").as_ptr());
        (gtk.gtk_window_set_default_size)(win, 720, 1480);

        let root = (gtk.gtk_box_new)(GTK_ORIENTATION_VERTICAL, 6);
        (gtk.gtk_container_set_border_width)(root, 8);
        (gtk.gtk_container_add)(win, root);

        // Header
        let header = (gtk.gtk_box_new)(GTK_ORIENTATION_HORIZONTAL, 8);
        let title = (gtk.gtk_label_new)(cstr("Cell Tower Scanner").as_ptr());
        (gtk.gtk_label_set_xalign)(title, 0.0);
        add_class(&gtk, title, "header-title");
        (gtk.gtk_box_pack_start)(header, title, 1, 1, 8);

        let close_btn = (gtk.gtk_button_new_with_label)(cstr("✕").as_ptr());
        add_class(&gtk, close_btn, "close-btn");
        (gtk.gtk_box_pack_start)(header, close_btn, 0, 0, 4);
        (gtk.gtk_box_pack_start)(root, header, 0, 0, 4);

        // Status card
        let status_card = (gtk.gtk_box_new)(GTK_ORIENTATION_HORIZONTAL, 8);
        add_class(&gtk, status_card, "card");
        let status_label = (gtk.gtk_label_new)(cstr("Checking modem...").as_ptr());
        (gtk.gtk_label_set_xalign)(status_label, 0.0);
        (gtk.gtk_label_set_line_wrap)(status_label, 1);
        add_class(&gtk, status_label, "sub-text");
        (gtk.gtk_box_pack_start)(status_card, status_label, 1, 1, 0);

        let rf_badge = (gtk.gtk_label_new)(cstr("○ RF OFF").as_ptr());
        add_class(&gtk, rf_badge, "badge-off");
        (gtk.gtk_box_pack_start)(status_card, rf_badge, 0, 0, 0);
        (gtk.gtk_box_pack_start)(root, status_card, 0, 0, 2);

        // Serving tower card
        let serv_card = (gtk.gtk_box_new)(GTK_ORIENTATION_VERTICAL, 6);
        add_class(&gtk, serv_card, "card");
        let serv_top = (gtk.gtk_box_new)(GTK_ORIENTATION_HORIZONTAL, 8);
        let serving_op = (gtk.gtk_label_new)(cstr("No Cell Tower").as_ptr());
        (gtk.gtk_label_set_xalign)(serving_op, 0.0);
        (gtk.gtk_label_set_line_wrap)(serving_op, 1);
        add_class(&gtk, serving_op, "operator-title");
        (gtk.gtk_box_pack_start)(serv_top, serving_op, 1, 1, 0);

        let serving_sig = (gtk.gtk_label_new)(cstr("-- dBm").as_ptr());
        add_class(&gtk, serving_sig, "badge-off");
        (gtk.gtk_box_pack_start)(serv_top, serving_sig, 0, 0, 0);
        (gtk.gtk_box_pack_start)(serv_card, serv_top, 0, 0, 0);

        let serving_meta = (gtk.gtk_label_new)(cstr("Tap Scan or RF: ON").as_ptr());
        (gtk.gtk_label_set_xalign)(serving_meta, 0.0);
        (gtk.gtk_label_set_line_wrap)(serving_meta, 1);
        add_class(&gtk, serving_meta, "sub-text");
        (gtk.gtk_box_pack_start)(serv_card, serving_meta, 0, 0, 0);
        (gtk.gtk_box_pack_start)(root, serv_card, 0, 0, 2);

        // Scrolled list of visible cells
        let scrolled = (gtk.gtk_scrolled_window_new)(ptr::null_mut(), ptr::null_mut());
        (gtk.gtk_scrolled_window_set_policy)(scrolled, GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        let list_box = (gtk.gtk_box_new)(GTK_ORIENTATION_VERTICAL, 4);
        (gtk.gtk_container_add)(scrolled, list_box);
        (gtk.gtk_box_pack_start)(root, scrolled, 1, 1, 4);

        // Bottom controls
        let bar = (gtk.gtk_box_new)(GTK_ORIENTATION_HORIZONTAL, 6);
        let scan_btn = (gtk.gtk_button_new_with_label)(cstr("Scan").as_ptr());
        add_class(&gtk, scan_btn, "btn-primary");
        (gtk.gtk_widget_set_size_request)(scan_btn, -1, 56);
        (gtk.gtk_box_pack_start)(bar, scan_btn, 1, 1, 2);

        let mode_btn = (gtk.gtk_button_new_with_label)(cstr("Mode: Auto").as_ptr());
        (gtk.gtk_widget_set_size_request)(mode_btn, -1, 56);
        (gtk.gtk_box_pack_start)(bar, mode_btn, 1, 1, 2);

        let locate_btn = (gtk.gtk_button_new_with_label)(cstr("Locate").as_ptr());
        (gtk.gtk_widget_set_size_request)(locate_btn, -1, 56);
        (gtk.gtk_box_pack_start)(bar, locate_btn, 1, 1, 2);

        let auto_btn = (gtk.gtk_button_new_with_label)(cstr("Auto: OFF").as_ptr());
        (gtk.gtk_widget_set_size_request)(auto_btn, -1, 56);
        (gtk.gtk_box_pack_start)(bar, auto_btn, 1, 1, 2);

        let rf_btn = (gtk.gtk_button_new_with_label)(cstr("RF: OFF").as_ptr());
        add_class(&gtk, rf_btn, "btn-rf-off");
        (gtk.gtk_widget_set_size_request)(rf_btn, -1, 56);
        (gtk.gtk_box_pack_start)(bar, rf_btn, 1, 1, 2);
        (gtk.gtk_box_pack_start)(root, bar, 0, 0, 6);

        let (tx, rx) = mpsc::channel();
        let state = Box::into_raw(Box::new(AppState {
            gtk,
            tx,
            rx,
            busy: false,
            rf_on: false,
            rat_mode: RatMode::Auto,
            auto_scan: false,
            last_auto: Instant::now(),
            last_cells: Vec::new(),
            status_label,
            rf_badge,
            serving_op,
            serving_sig,
            serving_meta,
            list_box,
            scan_btn,
            mode_btn,
            locate_btn,
            auto_btn,
            rf_btn,
        }));

        let s_ref = &mut *state;
        (s_ref.gtk.g_signal_connect_data)(
            win,
            cstr("destroy").as_ptr(),
            on_close as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            close_btn,
            cstr("clicked").as_ptr(),
            on_close as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            scan_btn,
            cstr("clicked").as_ptr(),
            on_scan_clicked as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            mode_btn,
            cstr("clicked").as_ptr(),
            on_mode_clicked as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            locate_btn,
            cstr("clicked").as_ptr(),
            on_locate_clicked as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            auto_btn,
            cstr("clicked").as_ptr(),
            on_auto_clicked as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_signal_connect_data)(
            rf_btn,
            cstr("clicked").as_ptr(),
            on_rf_clicked as *const c_void,
            state as *mut c_void,
            ptr::null_mut(),
            0,
        );
        (s_ref.gtk.g_timeout_add)(100, on_tick, state as *mut c_void);

        (s_ref.gtk.gtk_widget_show_all)(win);
        trigger_scan(s_ref);
        (s_ref.gtk.gtk_main)();
    }
}
