/*
 * gnss-prop-shim.c — 32-bit Android property & log shim for MediaTek mnld / GNSS HAL
 *
 * Alpine Linux does not run Android's property_service (/dev/__properties__)
 * or logd. Preloading this library into mnld and android.hardware.gnss@2.0-service-mediatek
 * supplies the system properties required for MT6765 (0x6765) GNSS startup.
 *
 * Compile (32-bit ARM EABI):
 *   clang --target=armv7a-linux-androideabi29 -fPIC -O2 -c gnss-prop-shim.c -o gnss-prop-shim.o
 *   arm-linux-gnueabi-ld -shared gnss-prop-shim.o -o libgnss_prop_shim.so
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
        const char *v = getenv("GNSS_PROP_SHIM_DEBUG");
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
        if (my_strcmp(key, "persist.vendor.connsys.chipid") == 0) {
            ret = my_strcpy(value, "0x6765");
        } else if (my_strcmp(key, "vendor.connsys.driver.ready") == 0) {
            ret = my_strcpy(value, "yes");
        } else if (my_strcmp(key, "vendor.service.nvram_init") == 0) {
            ret = my_strcpy(value, "Ready");
        } else if (my_strcmp(key, "persist.vendor.radio.mnl.prop") == 0) {
            ret = my_strcpy(value, "00110011");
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
