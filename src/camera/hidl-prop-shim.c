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
extern int open(const char *pathname, int flags, ...);
extern int close(int fd);
extern int ioctl(int fd, unsigned long request, ...);
extern void *memset(void *s, int c, size_t n);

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

static const struct { const char *k; const char *v; } prop_table[] = {
    { "hwservicemanager.ready", "true" },
    { "ro.vndk.version", "30" },
    { "ro.hardware", "mt6765" },
    { "ro.board.platform", "mt6765" },
    { "vendor.camera.mdp.cz.enable", "1" },
    { "ro.vendor.camera3.zsl.default", "130" },
    { "vendor.camera.mdp.dre.enable", "0" },
    { "persist.vendor.camera3.pipeline.bufnum.min.high_ram.imgo", "6" },
    { "persist.vendor.camera3.pipeline.bufnum.min.low_ram.imgo", "5" },
    { "persist.vendor.camera3.pipeline.bufnum.base.imgo", "4" },
    { "persist.vendor.camera3.pipeline.bufnum.min.high_ram.rrzo", "6" },
    { "persist.vendor.camera3.pipeline.bufnum.min.low_ram.rrzo", "5" },
    { "persist.vendor.camera3.pipeline.bufnum.base.rrzo", "4" },
    { "persist.vendor.camera3.pipeline.bufnum.min.high_ram.lcso", "6" },
    { "persist.vendor.camera3.pipeline.bufnum.min.low_ram.lcso", "5" },
    { "persist.vendor.camera3.pipeline.bufnum.base.lcso", "4" },
    { "persist.vendor.camera3.pipeline.bufnum.min.high_ram.rsso", "6" },
    { "persist.vendor.camera3.pipeline.bufnum.min.low_ram.rsso", "5" },
    { "persist.vendor.camera3.pipeline.bufnum.base.rsso", "4" },
    { "persist.vendor.camera3.pipeline.bufnum.min.high_ram.fdyuv", "5" },
    { "persist.vendor.camera3.pipeline.bufnum.min.low_ram.fdyuv", "5" },
    { "ro.mtk_cam_stereo_camera_support", "1" },
    { "ro.vendor.mtk_camera_app_version", "3" },
};

int __system_property_get(const char *name, char *value) {
    if (!name || !value) return 0;
    int ret = 0;
    value[0] = '\0';
    for (size_t i = 0; i < sizeof(prop_table) / sizeof(prop_table[0]); i++) {
        if (my_strcmp(name, prop_table[i].k) == 0) {
            ret = my_strcpy(value, prop_table[i].v);
            break;
        }
    }
    log_msg("prop", "%s -> %s", name, value);
    return ret;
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

/* Android 16 libcutils checks sys.use_memfd / F_SEAL_FUTURE_WRITE (Linux 5.1+)
 * and can fail __ashmem_open() on 4.19; provide direct /dev/ashmem wrappers. */
#define ASHMEM_SET_NAME_IOCTL      0x41007701UL
#define ASHMEM_SET_SIZE_IOCTL      0x40047703UL
#define ASHMEM_GET_SIZE_IOCTL      0x00007704UL
#define ASHMEM_SET_PROT_MASK_IOCTL 0x40047705UL

int ashmem_valid(int fd) {
    return (fd >= 0 && ioctl(fd, ASHMEM_GET_SIZE_IOCTL) >= 0) ? 1 : 0;
}

int ashmem_create_region(const char *name, size_t size) {
    int fd = open("/dev/ashmem", 02 | 02000000 /* O_RDWR | O_CLOEXEC */);
    if (fd < 0) return -1;
    if (name) {
        char buf[256];
        memset(buf, 0, sizeof(buf));
        for (size_t i = 0; i < sizeof(buf) - 1 && name[i]; i++) buf[i] = name[i];
        ioctl(fd, ASHMEM_SET_NAME_IOCTL, buf);
    }
    if (ioctl(fd, ASHMEM_SET_SIZE_IOCTL, (unsigned long)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int ashmem_set_prot_region(int fd, int prot) {
    return ioctl(fd, ASHMEM_SET_PROT_MASK_IOCTL, (unsigned long)prot);
}

int ashmem_get_size_region(int fd) {
    return ioctl(fd, ASHMEM_GET_SIZE_IOCTL);
}

int ashmem_pin_region(int fd, size_t offset, size_t len) {
    (void)fd; (void)offset; (void)len;
    return 0;
}

int ashmem_unpin_region(int fd, size_t offset, size_t len) {
    (void)fd; (void)offset; (void)len;
    return 0;
}
