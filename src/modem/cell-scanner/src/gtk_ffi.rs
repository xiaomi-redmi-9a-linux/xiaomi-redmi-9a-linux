#![allow(non_camel_case_types, dead_code)]

use std::ffi::{c_char, c_int, c_uint, c_ulong, c_void, CString};

const RTLD_LAZY: c_int = 1;
const RTLD_GLOBAL: c_int = 0x100;

extern "C" {
    fn dlopen(filename: *const c_char, flags: c_int) -> *mut c_void;
    fn dlsym(handle: *mut c_void, symbol: *const c_char) -> *mut c_void;
}

pub const GTK_WINDOW_TOPLEVEL: c_int = 0;
pub const GTK_ORIENTATION_HORIZONTAL: c_int = 0;
pub const GTK_ORIENTATION_VERTICAL: c_int = 1;
pub const GTK_POLICY_NEVER: c_int = 2;
pub const GTK_POLICY_AUTOMATIC: c_int = 1;
pub const GTK_STYLE_PROVIDER_PRIORITY_APPLICATION: c_uint = 600;

pub struct GtkApi {
    pub gtk_init: unsafe extern "C" fn(*mut c_int, *mut *mut *mut c_char),
    pub gtk_main: unsafe extern "C" fn(),
    pub gtk_main_quit: unsafe extern "C" fn(),
    pub gtk_window_new: unsafe extern "C" fn(c_int) -> *mut c_void,
    pub gtk_window_set_title: unsafe extern "C" fn(*mut c_void, *const c_char),
    pub gtk_window_set_default_size: unsafe extern "C" fn(*mut c_void, c_int, c_int),
    pub gtk_box_new: unsafe extern "C" fn(c_int, c_int) -> *mut c_void,
    pub gtk_box_pack_start: unsafe extern "C" fn(*mut c_void, *mut c_void, c_int, c_int, c_uint),
    pub gtk_container_add: unsafe extern "C" fn(*mut c_void, *mut c_void),
    pub gtk_container_set_border_width: unsafe extern "C" fn(*mut c_void, c_uint),
    pub gtk_container_foreach:
        unsafe extern "C" fn(*mut c_void, unsafe extern "C" fn(*mut c_void, *mut c_void), *mut c_void),
    pub gtk_widget_destroy: unsafe extern "C" fn(*mut c_void),
    pub gtk_widget_show_all: unsafe extern "C" fn(*mut c_void),
    pub gtk_widget_set_size_request: unsafe extern "C" fn(*mut c_void, c_int, c_int),
    pub gtk_widget_get_style_context: unsafe extern "C" fn(*mut c_void) -> *mut c_void,
    pub gtk_label_new: unsafe extern "C" fn(*const c_char) -> *mut c_void,
    pub gtk_label_set_text: unsafe extern "C" fn(*mut c_void, *const c_char),
    pub gtk_label_set_xalign: unsafe extern "C" fn(*mut c_void, f32),
    pub gtk_label_set_line_wrap: unsafe extern "C" fn(*mut c_void, c_int),
    pub gtk_button_new_with_label: unsafe extern "C" fn(*const c_char) -> *mut c_void,
    pub gtk_button_set_label: unsafe extern "C" fn(*mut c_void, *const c_char),
    pub gtk_scrolled_window_new: unsafe extern "C" fn(*mut c_void, *mut c_void) -> *mut c_void,
    pub gtk_scrolled_window_set_policy: unsafe extern "C" fn(*mut c_void, c_int, c_int),
    pub gtk_css_provider_new: unsafe extern "C" fn() -> *mut c_void,
    pub gtk_css_provider_load_from_data:
        unsafe extern "C" fn(*mut c_void, *const c_char, isize, *mut *mut c_void) -> c_int,
    pub gtk_style_context_add_provider_for_screen:
        unsafe extern "C" fn(*mut c_void, *mut c_void, c_uint),
    pub gtk_style_context_add_class: unsafe extern "C" fn(*mut c_void, *const c_char),
    pub gtk_style_context_remove_class: unsafe extern "C" fn(*mut c_void, *const c_char),
    pub gdk_screen_get_default: unsafe extern "C" fn() -> *mut c_void,
    pub g_signal_connect_data: unsafe extern "C" fn(
        *mut c_void,
        *const c_char,
        *const c_void,
        *mut c_void,
        *mut c_void,
        c_int,
    ) -> c_ulong,
    pub g_timeout_add:
        unsafe extern "C" fn(c_uint, unsafe extern "C" fn(*mut c_void) -> c_int, *mut c_void) -> c_uint,
}

unsafe fn load_sym<T>(handle: *mut c_void, name: &str) -> T {
    let cname = CString::new(name).unwrap();
    let ptr = dlsym(handle, cname.as_ptr());
    if ptr.is_null() {
        panic!("Missing symbol: {name}");
    }
    std::mem::transmute_copy(&ptr)
}

unsafe fn open_lib(name: &str) -> *mut c_void {
    let cname = CString::new(name).unwrap();
    let h = dlopen(cname.as_ptr(), RTLD_LAZY | RTLD_GLOBAL);
    if h.is_null() {
        panic!("Failed to dlopen {name}");
    }
    h
}

impl GtkApi {
    pub unsafe fn load() -> Self {
        let glib = open_lib("libglib-2.0.so.0");
        let gobj = open_lib("libgobject-2.0.so.0");
        let gdk = open_lib("libgdk-3.so.0");
        let gtk = open_lib("libgtk-3.so.0");

        Self {
            gtk_init: load_sym(gtk, "gtk_init"),
            gtk_main: load_sym(gtk, "gtk_main"),
            gtk_main_quit: load_sym(gtk, "gtk_main_quit"),
            gtk_window_new: load_sym(gtk, "gtk_window_new"),
            gtk_window_set_title: load_sym(gtk, "gtk_window_set_title"),
            gtk_window_set_default_size: load_sym(gtk, "gtk_window_set_default_size"),
            gtk_box_new: load_sym(gtk, "gtk_box_new"),
            gtk_box_pack_start: load_sym(gtk, "gtk_box_pack_start"),
            gtk_container_add: load_sym(gtk, "gtk_container_add"),
            gtk_container_set_border_width: load_sym(gtk, "gtk_container_set_border_width"),
            gtk_container_foreach: load_sym(gtk, "gtk_container_foreach"),
            gtk_widget_destroy: load_sym(gtk, "gtk_widget_destroy"),
            gtk_widget_show_all: load_sym(gtk, "gtk_widget_show_all"),
            gtk_widget_set_size_request: load_sym(gtk, "gtk_widget_set_size_request"),
            gtk_widget_get_style_context: load_sym(gtk, "gtk_widget_get_style_context"),
            gtk_label_new: load_sym(gtk, "gtk_label_new"),
            gtk_label_set_text: load_sym(gtk, "gtk_label_set_text"),
            gtk_label_set_xalign: load_sym(gtk, "gtk_label_set_xalign"),
            gtk_label_set_line_wrap: load_sym(gtk, "gtk_label_set_line_wrap"),
            gtk_button_new_with_label: load_sym(gtk, "gtk_button_new_with_label"),
            gtk_button_set_label: load_sym(gtk, "gtk_button_set_label"),
            gtk_scrolled_window_new: load_sym(gtk, "gtk_scrolled_window_new"),
            gtk_scrolled_window_set_policy: load_sym(gtk, "gtk_scrolled_window_set_policy"),
            gtk_css_provider_new: load_sym(gtk, "gtk_css_provider_new"),
            gtk_css_provider_load_from_data: load_sym(gtk, "gtk_css_provider_load_from_data"),
            gtk_style_context_add_provider_for_screen: load_sym(
                gtk,
                "gtk_style_context_add_provider_for_screen",
            ),
            gtk_style_context_add_class: load_sym(gtk, "gtk_style_context_add_class"),
            gtk_style_context_remove_class: load_sym(gtk, "gtk_style_context_remove_class"),
            gdk_screen_get_default: load_sym(gdk, "gdk_screen_get_default"),
            g_signal_connect_data: load_sym(gobj, "g_signal_connect_data"),
            g_timeout_add: load_sym(glib, "g_timeout_add"),
        }
    }
}

pub fn cstr(s: &str) -> CString {
    CString::new(s).unwrap_or_else(|_| CString::new("").unwrap())
}
