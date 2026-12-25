/*
 * modem-prop-shim.c — 32-bit Android property & log shim for MediaTek ccci_mdinit / gsm0710muxd / mtkfusionrild
 */

#include <stdarg.h>
#include <stddef.h>

extern int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
extern int snprintf(char *str, size_t size, const char *fmt, ...);
extern long write(int fd, const void *buf, size_t count);
extern char *getenv(const char *name);

static int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static int my_strcpy(char *dst, const char *src) {
    int n = 0;
    while ((*dst++ = *src++)) n++;
    return n;
}

static int debug_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("MODEM_PROP_SHIM_DEBUG");
        cached = (v && v[0] == '1') ? 1 : 0;
    }
    return cached;
}

static void log_msg(const char *tag, const char *fmt, ...) {
    if (!debug_enabled()) return;
    char buf[1024];
    char out[1152];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    int n = snprintf(out, sizeof(out), "[%s] %s\n", tag, buf);
    if (n > 0) {
        if ((size_t)n >= sizeof(out)) n = sizeof(out) - 1;
        write(2, out, (size_t)n);
    }
}

int property_get(const char *key, char *value, const char *default_value) {
    int ret = 0;
    if (key && value) {
        if (my_strcmp(key, "ro.vendor.mtk_md1_support") == 0) {
            ret = my_strcpy(value, "9");
        } else if (my_strcmp(key, "ro.vendor.mtk_ril_mode") == 0) {
            ret = my_strcpy(value, "c6m_1rild");
        } else if (my_strcmp(key, "ro.vendor.mtk_rild_read_imsi") == 0) {
            ret = my_strcpy(value, "1");
        } else if (my_strcmp(key, "init.svc.vendor.ccci_fsd") == 0) {
            ret = my_strcpy(value, "running");
        } else if (my_strcmp(key, "init.svc.vendor.gsm0710muxd") == 0) {
            ret = my_strcpy(value, "running");
        } else if (my_strcmp(key, "vendor.ril.active.md") == 0) {
            ret = my_strcpy(value, "9");
        } else if (my_strcmp(key, "ro.build.type") == 0) {
            ret = my_strcpy(value, "user");
        } else if (my_strcmp(key, "vendor.service.nvram_init") == 0) {
            ret = my_strcpy(value, "Ready");
        } else if (default_value) {
            ret = my_strcpy(value, default_value);
        } else {
            value[0] = '\0';
        }
    }
    log_msg("prop_get", "%s -> %s", key ? key : "(null)", value ? value : "(null)");
    return ret;
}

int property_set(const char *key, const char *value) {
    log_msg("prop_set", "%s = %s", key ? key : "(null)", value ? value : "(null)");
    return 0;
}

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    (void)prio;
    if (!debug_enabled()) return 0;
    char buf[1024];
    int n = vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    log_msg(tag ? tag : "?", "%s", buf);
    return n;
}

int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    if (!debug_enabled()) return 0;
    va_list ap;
    va_start(ap, fmt);
    int n = __android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return n;
}

int __android_log_write(int prio, const char *tag, const char *msg) {
    (void)prio;
    log_msg(tag ? tag : "?", "%s", msg ? msg : "");
    return 0;
}
