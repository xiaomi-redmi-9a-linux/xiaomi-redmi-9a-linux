/*
 * hidl-prop-shim.c — 32-bit Android WaitForProperty & property shim for HIDL services
 *
 * Alpine Linux does not run Android init's property_service (/dev/__properties__),
 * so 32-bit Android 10 HIDL services (camerahalserver, mtkpower, allocator, omx)
 * spin forever in android::base::WaitForProperty("hwservicemanager.ready", "true").
 * Preloading this library short-circuits WaitForProperty and supplies
 * hwservicemanager.ready=true.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

extern int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
extern int snprintf(char *str, size_t size, const char *fmt, ...);
extern long write(int fd, const void *buf, size_t count);
extern char *getenv(const char *name);

static int debug_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("HIDL_PROP_SHIM_DEBUG");
        cached = (v && v[0] == '1') ? 1 : 0;
    }
    return cached;
}

static void log_msg(const char *tag, const char *fmt, ...) {
    if (!debug_enabled()) return;
    char buf[1024], out[1152];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    int n = snprintf(out, sizeof(out), "[hidl_shim/%s] %s\n", tag, buf);
    if (n > 0) write(2, out, (size_t)(n < (int)sizeof(out) ? n : (int)sizeof(out) - 1));
}

static int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static int my_strcpy(char *dst, const char *src) {
    int n = 0;
    while ((*dst++ = *src++)) n++;
    return n;
}

int __system_property_get(const char *name, char *value) {
    if (!name || !value) return 0;
    if (my_strcmp(name, "hwservicemanager.ready") == 0) {
        return my_strcpy(value, "true");
    }
    if (my_strcmp(name, "ro.vndk.version") == 0) {
        return my_strcpy(value, "29");
    }
    value[0] = '\0';
    return 0;
}

int property_get(const char *key, char *value, const char *default_value) {
    int n = __system_property_get(key, value);
    if (n > 0) return n;
    if (default_value && value) return my_strcpy(value, default_value);
    return 0;
}

/* android::base::WaitForProperty(string const&, string const&, chrono::duration<long long, ratio<1, 1000>>) */
int _ZN7android4base15WaitForPropertyERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_NS1_6chrono8durationIxNS1_5ratioILx1ELx1000EEEEE(
    const void *key, const void *expected, int64_t timeout_ms) {
    (void)key; (void)expected; (void)timeout_ms;
    return 1;
}

/* android::base::WaitForPropertyCreation(string const&, chrono::duration<long long, ratio<1, 1000>>) */
int _ZN7android4base23WaitForPropertyCreationERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEENS1_6chrono8durationIxNS1_5ratioILx1ELx1000EEEEE(
    const void *key, int64_t timeout_ms) {
    (void)key; (void)timeout_ms;
    return 1;
}

/* Alpine Linux has no Android SELinux policy loaded; allow hwservicemanager
 * access checks so HIDL services can register over /dev/hwbinder. */
int selinux_check_access(const char *scon, const char *tcon, const char *tclass, const char *perm, void *aux) {
    (void)scon; (void)tcon; (void)tclass; (void)perm; (void)aux;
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
