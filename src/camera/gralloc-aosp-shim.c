/*
 * gralloc-aosp-shim.c — 32-bit gralloc1.0 -> gralloc0 (gralloc.aosp.so) shim
 *
 * Stock gralloc.mt6765.so (DDK 1.11) fails OpenServicesDevice against the
 * kernel's pvrsrvkm (DDK 1.13). Meanwhile AOSP gralloc.default.so (gralloc0)
 * causes allocator@2.0-impl.so's Gralloc0Hal to reject camera vendor usage
 * 0x80020033 before even calling alloc().
 *
 * Exposing a minimal gralloc1 (module_api_version = 0x0100) device backed by
 * gralloc.aosp.so lets Gralloc1Hal accept format 35 (YCbCr_420_888) and
 * usage 0x80020033 for IGrallocHelper::query().
 */

#include <stdint.h>
#include <stddef.h>

extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);
extern int __android_log_print(int prio, const char *tag, const char *fmt, ...);

#define RTLD_NOW 2
#define HAL_PIXEL_FORMAT_RGBA_8888 1
#define HAL_PIXEL_FORMAT_YCBCR_420_888 35

struct hw_module_t;
struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uint32_t reserved[12];
    int (*close)(struct hw_device_t *device);
};

struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id, struct hw_device_t **device);
};

struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint32_t reserved[32 - 7];
};

struct gralloc_module_t {
    struct hw_module_t common;
    int (*registerBuffer)(const struct gralloc_module_t *module, const void *handle);
    int (*unregisterBuffer)(const struct gralloc_module_t *module, const void *handle);
    int (*lock)(const struct gralloc_module_t *module, const void *handle, int usage,
                int l, int t, int w, int h, void **vaddr);
    int (*unlock)(const struct gralloc_module_t *module, const void *handle);
    int (*perform)(const struct gralloc_module_t *module, int operation, ...);
    int (*lock_ycbcr)(const struct gralloc_module_t *module, const void *handle, int usage,
                      int l, int t, int w, int h, void *ycbcr);
    void *reserved_proc[6];
};

struct alloc_device_t {
    struct hw_device_t common;
    int (*alloc)(struct alloc_device_t *dev, int w, int h, int format, int usage,
                 const void **handle, int *stride);
    int (*free)(struct alloc_device_t *dev, const void *handle);
    void (*dump)(struct alloc_device_t *dev, char *buff, int buff_len);
    void *reserved_proc[7];
};

struct gralloc1_device_t {
    struct hw_device_t common;
    void (*getCapabilities)(struct gralloc1_device_t *dev, uint32_t *outCount, int32_t *outCapabilities);
    void *(*getFunction)(struct gralloc1_device_t *dev, int32_t descriptor);
};

struct desc_t {
    uint32_t w, h;
    int32_t fmt;
    uint64_t p_usage, c_usage;
    uint32_t layers;
};

static struct gralloc_module_t *g_real_mod = NULL;
static struct alloc_device_t *g_real_alloc_dev = NULL;

static int ensure_real(void) {
    if (g_real_alloc_dev) return 0;
    void *h = dlopen("/vendor/lib/hw/gralloc.aosp.so", RTLD_NOW);
    if (!h) return -1;
    g_real_mod = (struct gralloc_module_t *)dlsym(h, "HMI");
    if (!g_real_mod || !g_real_mod->common.methods || !g_real_mod->common.methods->open) return -1;
    struct hw_device_t *dev = NULL;
    if (g_real_mod->common.methods->open(&g_real_mod->common, "gpu0", &dev) != 0 || !dev) return -1;
    g_real_alloc_dev = (struct alloc_device_t *)dev;
    return 0;
}

static int32_t g1_create_desc(struct gralloc1_device_t *dev, uint64_t *outDesc) {
    (void)dev;
    struct desc_t *d = (struct desc_t *)calloc(1, sizeof(*d));
    if (!d) return 6; /* NO_RESOURCES */
    d->layers = 1;
    *outDesc = (uint64_t)(uintptr_t)d;
    return 0;
}

static int32_t g1_destroy_desc(struct gralloc1_device_t *dev, uint64_t desc) {
    (void)dev;
    free((void *)(uintptr_t)desc);
    return 0;
}

static int32_t g1_set_c_usage(struct gralloc1_device_t *dev, uint64_t desc, uint64_t usage) {
    (void)dev;
    ((struct desc_t *)(uintptr_t)desc)->c_usage = usage;
    return 0;
}

static int32_t g1_set_p_usage(struct gralloc1_device_t *dev, uint64_t desc, uint64_t usage) {
    (void)dev;
    ((struct desc_t *)(uintptr_t)desc)->p_usage = usage;
    return 0;
}

static int32_t g1_set_dims(struct gralloc1_device_t *dev, uint64_t desc, uint32_t w, uint32_t h) {
    (void)dev;
    struct desc_t *d = (struct desc_t *)(uintptr_t)desc;
    d->w = w; d->h = h;
    return 0;
}

static int32_t g1_set_fmt(struct gralloc1_device_t *dev, uint64_t desc, int32_t fmt) {
    (void)dev;
    ((struct desc_t *)(uintptr_t)desc)->fmt = fmt;
    return 0;
}

static int32_t g1_set_layers(struct gralloc1_device_t *dev, uint64_t desc, uint32_t layers) {
    (void)dev;
    ((struct desc_t *)(uintptr_t)desc)->layers = layers;
    return 0;
}

static int32_t g1_allocate(struct gralloc1_device_t *dev, uint32_t numDescs, const uint64_t *descs,
                           const void **outHandles) {
    (void)dev;
    if (ensure_real() != 0) return 6;
    for (uint32_t i = 0; i < numDescs; i++) {
        struct desc_t *d = (struct desc_t *)(uintptr_t)descs[i];
        int fmt = (d->fmt == HAL_PIXEL_FORMAT_YCBCR_420_888) ? HAL_PIXEL_FORMAT_RGBA_8888 : d->fmt;
        int stride = 0;
        int r = g_real_alloc_dev->alloc(g_real_alloc_dev, (int)d->w, (int)d->h, fmt, 0x33, &outHandles[i], &stride);
        __android_log_print(4, "gralloc_shim", "g1_allocate(%ux%u fmt=0x%x->0x%x) -> %d handle=%p stride=%d",
                            d->w, d->h, d->fmt, fmt, r, outHandles[i], stride);
        if (r != 0) return 6;
    }
    return 0;
}

static int32_t g1_release(struct gralloc1_device_t *dev, const void *handle) {
    (void)dev;
    if (ensure_real() != 0) return 0;
    return g_real_alloc_dev->free(g_real_alloc_dev, handle);
}

static void g1_dump(struct gralloc1_device_t *dev, uint32_t *outSize, char *outBuffer) {
    (void)dev; (void)outBuffer;
    if (outSize) *outSize = 0;
}

static int32_t g1_get_stride(struct gralloc1_device_t *dev, const void *handle, uint32_t *outStride) {
    (void)dev; (void)handle;
    if (outStride) *outStride = 640;
    return 0;
}

static int32_t g1_retain(struct gralloc1_device_t *dev, const void *handle) {
    (void)dev;
    return (ensure_real() == 0 && g_real_mod->registerBuffer) ? g_real_mod->registerBuffer(g_real_mod, handle) : 0;
}

static int32_t g1_lock(struct gralloc1_device_t *dev, const void *handle, uint64_t p_usage, uint64_t c_usage,
                       const void *rect, void **outData, int32_t acquireFence) {
    (void)dev; (void)acquireFence;
    const int *r = (const int *)rect;
    int l = r ? r[0] : 0, t = r ? r[1] : 0, w = r ? r[2] : 640, h = r ? r[3] : 480;
    return (ensure_real() == 0 && g_real_mod->lock) ? g_real_mod->lock(g_real_mod, handle, (int)(p_usage | c_usage), l, t, w, h, outData) : 0;
}

static int32_t g1_unlock(struct gralloc1_device_t *dev, const void *handle, int32_t *outReleaseFence) {
    (void)dev;
    if (outReleaseFence) *outReleaseFence = -1;
    return (ensure_real() == 0 && g_real_mod->unlock) ? g_real_mod->unlock(g_real_mod, handle) : 0;
}

static int32_t g1_get_dims(struct gralloc1_device_t *dev, const void *h, uint32_t *w, uint32_t *h2) {
    (void)dev; (void)h;
    if (w) *w = 640;
    if (h2) *h2 = 480;
    return 0;
}

static int32_t g1_get_fmt(struct gralloc1_device_t *dev, const void *h, int32_t *fmt) {
    (void)dev; (void)h;
    if (fmt) *fmt = HAL_PIXEL_FORMAT_YCBCR_420_888;
    return 0;
}

static int32_t g1_get_num_flex(struct gralloc1_device_t *dev, const void *h, uint32_t *n) {
    (void)dev; (void)h;
    if (n) *n = 3;
    return 0;
}

static int32_t g1_get_transport(struct gralloc1_device_t *dev, const void *h, uint32_t *nf, uint32_t *ni) {
    (void)dev;
    const int *p = (const int *)h;
    if (nf) *nf = p ? (uint32_t)p[1] : 1;
    if (ni) *ni = p ? (uint32_t)p[2] : 0;
    return 0;
}

static int32_t g1_import(struct gralloc1_device_t *dev, const void *raw, const void **out) {
    (void)dev;
    if (out) *out = raw;
    return g1_retain(dev, raw);
}

static int32_t g1_validate(struct gralloc1_device_t *dev, const void *h, const void *d, uint32_t s) {
    (void)dev; (void)h; (void)d; (void)s;
    return 0;
}

static int32_t g1_get_bs(struct gralloc1_device_t *dev, const void *h, uint64_t *bs) {
    (void)dev; (void)h;
    if (bs) *bs = (uint64_t)(uintptr_t)h;
    return 0;
}
static int32_t g1_get_usage(struct gralloc1_device_t *dev, const void *h, uint64_t *u) {
    (void)dev; (void)h;
    if (u) *u = 0x33;
    return 0;
}
static int32_t g1_get_layers(struct gralloc1_device_t *dev, const void *h, uint32_t *n) {
    (void)dev; (void)h;
    if (n) *n = 1;
    return 0;
}
static int32_t g1_lock_flex(struct gralloc1_device_t *dev, const void *h, uint64_t pu, uint64_t cu,
                            const void *rect, void *outLayout, int32_t fence) {
    (void)dev; (void)h; (void)pu; (void)cu; (void)rect; (void)outLayout; (void)fence;
    return 7; /* UNSUPPORTED */
}

static void g1_get_caps(struct gralloc1_device_t *dev, uint32_t *outCount, int32_t *outCaps) {
    (void)dev; (void)outCaps;
    if (outCount) *outCount = 0;
}

static void *g1_get_func(struct gralloc1_device_t *dev, int32_t func) {
    (void)dev;
    __android_log_print(4, "gralloc_shim", "get_func(%d)", func);
    switch (func) {
        case 1: return (void *)g1_dump;
        case 2: return (void *)g1_create_desc;
        case 3: return (void *)g1_destroy_desc;
        case 4: return (void *)g1_set_c_usage;
        case 5: return (void *)g1_set_dims;
        case 6: return (void *)g1_set_fmt;
        case 7: return (void *)g1_set_p_usage;
        case 8: return (void *)g1_get_bs;
        case 9: return (void *)g1_get_usage;
        case 10: return (void *)g1_get_dims;
        case 11: return (void *)g1_get_fmt;
        case 12: return (void *)g1_get_usage;
        case 13: return (void *)g1_get_stride;
        case 14: return (void *)g1_allocate;
        case 15: return (void *)g1_retain;
        case 16: return (void *)g1_release;
        case 17: return (void *)g1_get_num_flex;
        case 18: return (void *)g1_lock;
        case 19: return (void *)g1_lock_flex;
        case 20: return (void *)g1_unlock;
        case 21: return (void *)g1_set_layers;
        case 22: return (void *)g1_get_layers;
        case 23: return (void *)g1_validate;
        case 24: return (void *)g1_get_transport;
        case 25: return (void *)g1_import;
        default: return NULL;
    }
}

static int g1_close(struct hw_device_t *device) {
    free(device);
    return 0;
}

static int shim_open(const struct hw_module_t *module, const char *id, struct hw_device_t **device) {
    __android_log_print(4, "gralloc_shim", "shim_open(%s)", id ? id : "null");
    if (ensure_real() != 0) return -1;
    struct gralloc1_device_t *g1 = (struct gralloc1_device_t *)calloc(1, sizeof(*g1));
    if (!g1) return -1;
    g1->common.tag = 0x48574454; /* 'HWDT' */
    g1->common.version = 0x0100;
    g1->common.module = (struct hw_module_t *)module;
    g1->common.close = g1_close;
    g1->getCapabilities = g1_get_caps;
    g1->getFunction = g1_get_func;
    *device = &g1->common;
    return 0;
}

static int shim_reg(const struct gralloc_module_t *m, const void *h) {
    (void)m;
    return (ensure_real() == 0 && g_real_mod->registerBuffer) ? g_real_mod->registerBuffer(g_real_mod, h) : -1;
}
static int shim_unreg(const struct gralloc_module_t *m, const void *h) {
    (void)m;
    return (ensure_real() == 0 && g_real_mod->unregisterBuffer) ? g_real_mod->unregisterBuffer(g_real_mod, h) : -1;
}
static int shim_lock(const struct gralloc_module_t *m, const void *h, int u, int l, int t, int w, int h2, void **va) {
    (void)m;
    return (ensure_real() == 0 && g_real_mod->lock) ? g_real_mod->lock(g_real_mod, h, u, l, t, w, h2, va) : -1;
}
static int shim_unlock(const struct gralloc_module_t *m, const void *h) {
    (void)m;
    return (ensure_real() == 0 && g_real_mod->unlock) ? g_real_mod->unlock(g_real_mod, h) : -1;
}
static int shim_perform(const struct gralloc_module_t *m, int op, ...) {
    (void)m; (void)op;
    return -38; /* -ENOSYS */
}
static int shim_lock_ycbcr(const struct gralloc_module_t *m, const void *h, int u, int l, int t, int w, int h2, void *yc) {
    (void)m;
    return (ensure_real() == 0 && g_real_mod->lock_ycbcr) ? g_real_mod->lock_ycbcr(g_real_mod, h, u, l, t, w, h2, yc) : -1;
}

static struct hw_module_methods_t g_methods = {
    .open = shim_open,
};

struct gralloc_module_t HMI = {
    .common = {
        .tag = 0x48574d54,
        .module_api_version = 0x0100,
        .hal_api_version = 0x0000,
        .id = "gralloc",
        .name = "Blossom Gralloc1 AOSP Shim",
        .author = "xiaomi-redmi-9a-linux",
        .methods = &g_methods,
    },
    .registerBuffer = shim_reg,
    .unregisterBuffer = shim_unreg,
    .lock = shim_lock,
    .unlock = shim_unlock,
    .perform = shim_perform,
    .lock_ycbcr = shim_lock_ycbcr,
};
