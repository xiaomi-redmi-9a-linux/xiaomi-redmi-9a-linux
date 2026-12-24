#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/keysym.h>
#include <algorithm>
#include <cairo/cairo.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <png.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" {
void hybris_gralloc_initialize(int framebuffer);
int hybris_gralloc_allocate(int width, int height, int format, int usage, const void **handle, uint32_t *stride);
int hybris_gralloc_lock(const void *handle, int usage, int l, int t, int w, int h, void **vaddr);
int hybris_gralloc_unlock(const void *handle);
int hybris_gralloc_release(const void *handle, int was_allocated);
}

/* ── Minimal Android HIDL Camera3 ABI types ─────────────────────────────── */

struct hidl_string {
    const char *mBuffer;
    uint32_t mSize;
    bool mOwnsBuffer;
};

template <typename T>
struct hidl_vec {
    T *mBuffer;
    uint32_t mSize;
    bool mOwnsBuffer;
};

struct hidl_handle {
    const void *mHandle;
    bool mOwnsHandle;
};

struct Stream {
    int32_t id;
    int32_t streamType;
    uint32_t width;
    uint32_t height;
    int32_t format;
    uint32_t pad0;
    uint64_t usage;
    uint32_t dataSpace;
    int32_t rotation;
};

struct Stream3_4 {
    Stream v3_2;
    hidl_string physicalCameraId;
    uint32_t bufferSize;
    uint32_t pad0;
};

struct StreamConfiguration3_5 {
    hidl_vec<Stream3_4> streams;
    int32_t operationMode;
    uint32_t pad0;
    hidl_vec<uint8_t> sessionParams;
    uint32_t streamConfigCounter;
    uint32_t pad1;
};

struct HalStream3_4 {
    int32_t id;
    int32_t overrideFormat;
    uint64_t producerUsage;
    uint64_t consumerUsage;
    uint32_t maxBuffers;
    uint32_t overrideDataSpace;
    hidl_string physicalCameraId;
};

struct StreamBuffer {
    int32_t streamId;
    uint32_t pad0;
    uint64_t bufferId;
    hidl_handle buffer;
    int32_t status;
    uint32_t pad1;
    hidl_handle acquireFence;
    hidl_handle releaseFence;
};

struct CaptureRequest {
    uint32_t frameNumber;
    uint32_t pad0;
    uint64_t fmqSettingsSize;
    hidl_vec<uint8_t> settings;
    StreamBuffer inputBuffer;
    hidl_vec<StreamBuffer> outputBuffers;
};

struct CaptureResult3_4 {
    uint32_t frameNumber;
    uint32_t pad0;
    uint64_t fmqResultSize;
    hidl_vec<uint8_t> result;
    hidl_vec<StreamBuffer> outputBuffers;
    StreamBuffer inputBuffer;
    uint32_t partialResult;
    uint32_t pad1;
    uint8_t physicalCameraMetadata[16];
};

struct ReturnBase {
    uint8_t opaque[0x28];
};

struct FakeFuncImpl {
    void **vptr;
    void *ctx;
};
struct FakeFunc {
    uint8_t storage[0x20];
    void *f_ptr;
    uint8_t pad[0x08];
};

static void cb_noop(void *) {}
static void *cb_clone(void *self) { return self; }
static void cb_clone_into(void *self, void *dst) { memcpy(dst, self, sizeof(FakeFuncImpl)); }
static void init_fn(FakeFunc *fn, void **vtable, void *f) {
    vtable[0] = (void *)cb_noop;
    vtable[1] = (void *)cb_noop;
    vtable[2] = (void *)cb_clone;
    vtable[3] = (void *)cb_clone_into;
    vtable[4] = (void *)cb_noop;
    vtable[5] = (void *)cb_noop;
    vtable[6] = f;
    vtable[7] = (void *)cb_noop;
    memset(fn, 0, sizeof(*fn));
    FakeFuncImpl *impl = reinterpret_cast<FakeFuncImpl *>(fn->storage);
    impl->vptr = vtable;
    impl->ctx = nullptr;
    fn->f_ptr = impl;
}

struct FakeCallback {
    void **vptr;
    uint8_t pad[0x38];
    uint8_t refbase[0x20];
};

/* ── Global HIDL symbols & callback state ───────────────────────────────── */

static void (*g_refbase_ctor)(void *) = nullptr;
static void (*g_incStrong)(void *, const void *) = nullptr;
static void *g_getService = nullptr;
static void *g_getDevV3 = nullptr;
static void *g_devOpen = nullptr;
static void *g_constructDefault = nullptr;
static void *g_configStreams35 = nullptr;
static void *g_castSess35 = nullptr;
static void *g_processReq = nullptr;
static void *g_sessClose = nullptr;

// libcamera_metadata.so helpers for AF mode & tap-to-focus trigger
struct camera_metadata_entry_t {
    size_t index;
    uint32_t tag;
    uint8_t type;
    size_t count;
    union {
        uint8_t *u8;
        int32_t *i32;
        float *f;
        int64_t *i64;
        double *d;
        void *r;
    } data;
};
static int (*g_find_meta)(void *, uint32_t, camera_metadata_entry_t *) = nullptr;
static int (*g_update_meta)(void *, size_t, const void *, size_t, camera_metadata_entry_t *) = nullptr;
static int (*g_add_meta)(void *, uint32_t, const void *, size_t) = nullptr;
static void *(*g_alloc_meta)(size_t, size_t) = nullptr;
static int (*g_append_meta)(void *, const void *) = nullptr;
static size_t (*g_get_meta_size)(const void *) = nullptr;
static size_t (*g_get_meta_entry_count)(const void *) = nullptr;
static size_t (*g_get_meta_data_count)(const void *) = nullptr;

static std::atomic<int> g_got_notify{0};
static std::atomic<int> g_got_result{0};
static std::atomic<uint32_t> g_completed_frame{0};
static std::mutex g_cb_mtx;
static std::condition_variable g_cb_cv;

static int cb_ret_false(void *) { return 0; }
static void cb_ret_void(void *) {}

static void invoke_stdfunc_1arg(void *fn_ptr, const void *arg1) {
    void *impl = *(void **)((uint8_t *)fn_ptr + 0x20);
    if (!impl) return;
    void **vptr = *(void ***)impl;
    ((void (*)(void *, const void *))vptr[6])(impl, arg1);
}

static ReturnBase cb_interfaceChain(void *, void *fn_ptr) {
    static hidl_string names[5] = {
        {"android.hardware.camera.device@3.5::ICameraDeviceCallback", 57, false},
        {"android.hardware.camera.device@3.4::ICameraDeviceCallback", 57, false},
        {"android.hardware.camera.device@3.3::ICameraDeviceCallback", 57, false},
        {"android.hardware.camera.device@3.2::ICameraDeviceCallback", 57, false},
        {"android.hidl.base@1.0::IBase", 28, false},
    };
    static hidl_vec<hidl_string> chain{names, 5, false};
    invoke_stdfunc_1arg(fn_ptr, &chain);
    ReturnBase r{};
    return r;
}

static ReturnBase cb_interfaceDescriptor(void *, void *fn_ptr) {
    static hidl_string desc{"android.hardware.camera.device@3.4::ICameraDeviceCallback", 57, false};
    invoke_stdfunc_1arg(fn_ptr, &desc);
    ReturnBase r{};
    return r;
}

static ReturnBase cb_processCaptureResult(void *, const hidl_vec<uint8_t> *) {
    g_got_result.fetch_add(1);
    g_cb_cv.notify_all();
    ReturnBase r{};
    return r;
}

static ReturnBase cb_processCaptureResult34(void *, const hidl_vec<CaptureResult3_4> *results) {
    if (results && results->mBuffer) {
        for (uint32_t i = 0; i < results->mSize; i++) {
            if (results->mBuffer[i].outputBuffers.mSize > 0) {
                g_completed_frame.store(results->mBuffer[i].frameNumber);
                g_got_result.fetch_add(1);
                g_cb_cv.notify_all();
            }
        }
    }
    ReturnBase r{};
    return r;
}

static ReturnBase cb_notify(void *, const hidl_vec<uint8_t> *) {
    g_got_notify.fetch_add(1);
    g_cb_cv.notify_all();
    ReturnBase r{};
    return r;
}

static void *cb_vtable_raw[24] = {};
static FakeCallback g_cb;
static void *g_prov = nullptr;
static void *g_dev = nullptr;
static void *g_session = nullptr;
static void *g_sess35 = nullptr;
static uint8_t *g_settings_buf = nullptr;
static uint32_t g_settings_len = 0;
static uint32_t g_cfg_status = 999;
static int32_t g_hal_fmt = 0x23;
static uint64_t g_hal_usage = 0x20033;

static void set_meta_arr(uint32_t tag, const void *data, size_t count, size_t elem_size) {
    if (!g_settings_buf || !g_find_meta || !g_update_meta) return;
    camera_metadata_entry_t e{};
    if (g_find_meta(g_settings_buf, tag, &e) == 0 && e.count == count) {
        g_update_meta(g_settings_buf, e.index, data, count, nullptr);
    } else if (g_alloc_meta && g_append_meta && g_add_meta && g_get_meta_size) {
        size_t ec = g_get_meta_entry_count(g_settings_buf) + 8;
        size_t dc = g_get_meta_data_count(g_settings_buf) + count * elem_size + 128;
        void *nb = g_alloc_meta(ec, dc);
        if (nb) {
            g_append_meta(nb, g_settings_buf);
            if (g_find_meta(nb, tag, &e) == 0) {
                g_update_meta(nb, e.index, data, count, nullptr);
            } else {
                g_add_meta(nb, tag, data, count);
            }
            size_t nsz = g_get_meta_size(nb);
            delete[] g_settings_buf;
            g_settings_buf = new uint8_t[nsz];
            memcpy(g_settings_buf, nb, nsz);
            g_settings_len = (uint32_t)nsz;
            free(nb);
        }
    }
}

static void set_meta_u8(uint32_t tag, uint8_t val) {
    set_meta_arr(tag, &val, 1, 1);
}

static void set_meta_i32(uint32_t tag, int32_t val) {
    set_meta_arr(tag, &val, 1, 4);
}

static void set_meta_i32_5(uint32_t tag, const int32_t vals[5]) {
    set_meta_arr(tag, vals, 5, 4);
}

static void inc_strong_obj(void *obj) {
    if (!obj || !g_incStrong) return;
    void **vptr = *(void ***)obj;
    int64_t vbase_off = (int64_t)vptr[-3];
    g_incStrong((uint8_t *)obj + vbase_off, obj);
}

static void cb_get_dev(void *, uint32_t *status, void **sp_dev) {
    if (status && *status == 0 && sp_dev && *sp_dev) {
        g_dev = *sp_dev;
        inc_strong_obj(g_dev);
    }
}

static void cb_open(void *, uint32_t *status, void **sp_sess) {
    if (status && *status == 0 && sp_sess && *sp_sess) {
        g_session = *sp_sess;
        inc_strong_obj(g_session);
    }
}

static void cb_default_req(void *, uint32_t *status, const hidl_vec<uint8_t> *tmpl) {
    if (status && *status == 0 && tmpl && tmpl->mBuffer && tmpl->mSize > 0) {
        delete[] g_settings_buf;
        g_settings_buf = new uint8_t[tmpl->mSize];
        memcpy(g_settings_buf, tmpl->mBuffer, tmpl->mSize);
        g_settings_len = tmpl->mSize;
    }
}

static void cb_cfg_streams(void *, uint32_t *status, const hidl_vec<HalStream3_4> *hal_cfg) {
    g_cfg_status = status ? *status : 999u;
    if (hal_cfg && hal_cfg->mBuffer && hal_cfg->mSize > 0) {
        const auto &hs = hal_cfg->mBuffer[0];
        g_hal_fmt = hs.overrideFormat;
        g_hal_usage = hs.producerUsage | hs.consumerUsage | 3;
    }
}

static void cb_process_req(void *, uint32_t *, uint32_t *) {}

static bool init_hidl_globals() {
    void *hyb = dlopen("libhybris-common.so.1", RTLD_LAZY);
    if (!hyb) return false;
    auto android_dlopen = (void *(*)(const char *, int))dlsym(hyb, "android_dlopen");
    auto android_dlsym = (void *(*)(void *, const char *))dlsym(hyb, "android_dlsym");

    android_dlopen("/system/lib64/libc++.so", RTLD_NOW);
    void *utils_mod = android_dlopen("/system/lib64/libutils.so", RTLD_NOW);
    android_dlopen("/system/lib64/libcutils.so", RTLD_NOW);
    void *meta_mod = android_dlopen("/system/lib64/libcamera_metadata.so", RTLD_NOW);
    if (meta_mod) {
        g_find_meta = (int (*)(void *, uint32_t, camera_metadata_entry_t *))android_dlsym(meta_mod, "find_camera_metadata_entry");
        g_update_meta = (int (*)(void *, size_t, const void *, size_t, camera_metadata_entry_t *))android_dlsym(meta_mod, "update_camera_metadata_entry");
        g_add_meta = (int (*)(void *, uint32_t, const void *, size_t))android_dlsym(meta_mod, "add_camera_metadata_entry");
        g_alloc_meta = (void *(*)(size_t, size_t))android_dlsym(meta_mod, "allocate_camera_metadata");
        g_append_meta = (int (*)(void *, const void *))android_dlsym(meta_mod, "append_camera_metadata");
        g_get_meta_size = (size_t (*)(const void *))android_dlsym(meta_mod, "get_camera_metadata_size");
        g_get_meta_entry_count = (size_t (*)(const void *))android_dlsym(meta_mod, "get_camera_metadata_entry_count");
        g_get_meta_data_count = (size_t (*)(const void *))android_dlsym(meta_mod, "get_camera_metadata_data_count");
    }
    void *hidl_mod = android_dlopen("/system/lib64/libhidlbase.so", RTLD_NOW);
    void *prov_mod = android_dlopen("/vendor/lib64/android.hardware.camera.provider@2.4.so", RTLD_NOW);
    void *dev_mod = android_dlopen("/vendor/lib64/android.hardware.camera.device@3.2.so", RTLD_NOW);
    android_dlopen("/vendor/lib64/android.hardware.camera.device@3.3.so", RTLD_NOW);
    android_dlopen("/vendor/lib64/android.hardware.camera.device@3.4.so", RTLD_NOW);
    void *dev35_mod = android_dlopen("/vendor/lib64/android.hardware.camera.device@3.5.so", RTLD_NOW);

    g_refbase_ctor = (void (*)(void *))android_dlsym(utils_mod, "_ZN7android7RefBaseC2Ev");
    g_incStrong = (void (*)(void *, const void *))android_dlsym(utils_mod, "_ZNK7android7RefBase9incStrongEPKv");
    auto configureRpcThreadpool = (void (*)(size_t, bool))android_dlsym(hidl_mod, "_ZN7android8hardware22configureRpcThreadpoolEmb");
    configureRpcThreadpool(4, false);

    g_getService = (void *)android_dlsym(
        prov_mod, "_ZN7android8hardware6camera8provider4V2_415ICameraProvider10getServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEEb");
    g_getDevV3 = (void *)android_dlsym(
        prov_mod, "_ZN7android8hardware6camera8provider4V2_418BpHwCameraProvider29getCameraDeviceInterface_V3_xERKNS0_11hidl_stringENSt3__18functionIFvNS1_6common4V1_06StatusERKNS_2spINS1_6device4V3_213ICameraDeviceEEEEEE");
    g_devOpen = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_216BpHwCameraDevice4openERKNS_2spINS3_21ICameraDeviceCallbackEEENSt3__18functionIFvNS1_6common4V1_06StatusERKNS5_INS3_20ICameraDeviceSessionEEEEEE");
    g_constructDefault = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession31constructDefaultRequestSettingsENS3_15RequestTemplateENSt3__18functionIFvNS1_6common4V1_06StatusERKNS0_8hidl_vecIhEEEEE");
    g_configStreams35 = (void *)android_dlsym(
        dev35_mod, "_ZN7android8hardware6camera6device4V3_523BpHwCameraDeviceSession20configureStreams_3_5ERKNS3_19StreamConfigurationENSt3__18functionIFvNS1_6common4V1_06StatusERKNS2_4V3_422HalStreamConfigurationEEEE");
    g_castSess35 = (void *)android_dlsym(
        dev35_mod, "_ZN7android8hardware6camera6device4V3_520ICameraDeviceSession8castFromERKNS_2spINS2_4V3_220ICameraDeviceSessionEEEb");
    g_processReq = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession21processCaptureRequestERKNS0_8hidl_vecINS3_14CaptureRequestEEERKNS5_INS3_11BufferCacheEEENSt3__18functionIFvNS1_6common4V1_06StatusEjEEE");
    g_sessClose = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession5closeEv");

    cb_vtable_raw[0] = (void *)(intptr_t)0x40;
    for (int i = 3; i < 24; i++) cb_vtable_raw[i] = (void *)cb_ret_false;
    cb_vtable_raw[3 + 1] = (void *)cb_interfaceChain;
    cb_vtable_raw[3 + 3] = (void *)cb_interfaceDescriptor;
    cb_vtable_raw[3 + 11] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 12] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 13] = (void *)cb_processCaptureResult;
    cb_vtable_raw[3 + 14] = (void *)cb_notify;
    cb_vtable_raw[3 + 15] = (void *)cb_processCaptureResult34;
    memset(&g_cb, 0, sizeof(g_cb));
    g_cb.vptr = &cb_vtable_raw[3];
    g_refbase_ctor(g_cb.refbase);

    static uint8_t sso_str[24] = {0};
    sso_str[0] = 20;
    memcpy(&sso_str[1], "internal/0", 11);
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, #0\n" "blr %2\n"
        : : "r"(&g_prov), "r"(sso_str), "r"(g_getService) : "x0", "x1", "x8", "memory", "cc");
    if (!g_prov) return false;

    hybris_gralloc_initialize(0);
    return true;
}

/* ── Camera Session wrapper ─────────────────────────────────────────────── */

__attribute__((optimize("O3")))
static void convert_nv21_to_bgra(const uint8_t *p, uint32_t stride, uint32_t width, uint32_t height,
                                 int cam_idx, uint8_t *bgra_out) {
    uint32_t aligned_h = (height + 63u) & ~63u;
    const uint8_t *uv = p + stride * aligned_h;
    const uint32_t rw = height;
    uint32_t *dst32 = (uint32_t *)bgra_out;

    auto clamp8 = [](int v) -> uint32_t {
        return (uint32_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
    };

    for (uint32_t y = 0; y < height; y += 2) {
        const uint8_t *yp0 = p + y * stride;
        const uint8_t *yp1 = yp0 + stride;
        const uint8_t *uvp = uv + (y >> 1) * stride;
        for (uint32_t x = 0; x < width; x += 2) {
            int V = uvp[x] - 128;
            int U = uvp[x + 1] - 128;
            int cr = 409 * V + 128;
            int cg = -100 * U - 208 * V + 128;
            int cb = 516 * U + 128;

            int c00 = 298 * (yp0[x] - 16);
            int c01 = 298 * (yp0[x + 1] - 16);
            int c10 = 298 * (yp1[x] - 16);
            int c11 = 298 * (yp1[x + 1] - 16);

            uint32_t px00 = 0xFF000000u | (clamp8((c00 + cr) >> 8) << 16) | (clamp8((c00 + cg) >> 8) << 8) | clamp8((c00 + cb) >> 8);
            uint32_t px01 = 0xFF000000u | (clamp8((c01 + cr) >> 8) << 16) | (clamp8((c01 + cg) >> 8) << 8) | clamp8((c01 + cb) >> 8);
            uint32_t px10 = 0xFF000000u | (clamp8((c10 + cr) >> 8) << 16) | (clamp8((c10 + cg) >> 8) << 8) | clamp8((c10 + cb) >> 8);
            uint32_t px11 = 0xFF000000u | (clamp8((c11 + cr) >> 8) << 16) | (clamp8((c11 + cg) >> 8) << 8) | clamp8((c11 + cb) >> 8);

            if (cam_idx == 0) {
                uint32_t rx = height - 1 - y;
                dst32[(size_t)x * rw + rx] = px00;
                dst32[(size_t)(x + 1) * rw + rx] = px01;
                dst32[(size_t)x * rw + (rx - 1)] = px10;
                dst32[(size_t)(x + 1) * rw + (rx - 1)] = px11;
            } else {
                uint32_t ry = width - 1 - x;
                dst32[(size_t)ry * rw + y] = px00;
                dst32[(size_t)(ry - 1) * rw + y] = px01;
                dst32[(size_t)ry * rw + (y + 1)] = px10;
                dst32[(size_t)(ry - 1) * rw + (y + 1)] = px11;
            }
        }
    }
}

struct CameraSession {
    static constexpr int kBufCount = 3;
    int cam_idx = 0;
    uint32_t width = 640;
    uint32_t height = 480;
    uint32_t stride = 640;
    uint32_t frame_num = 0;
    const void *handles[kBufCount] = {};
    bool active = false;

    bool open(int idx, uint32_t w = 640, uint32_t h = 480) {
        close();
        cam_idx = idx;
        width = w;
        height = h;
        g_dev = nullptr;
        g_session = nullptr;
        g_sess35 = nullptr;
        g_cfg_status = 999;

        static void *vt1[8], *vt2[8], *vt3[8], *vt4[8];
        static FakeFunc fn1, fn2, fn3, fn4;
        char cam_name_buf[32];
        snprintf(cam_name_buf, sizeof(cam_name_buf), "device@3.5/internal/%d", idx);
        hidl_string cam_name{cam_name_buf, (uint32_t)strlen(cam_name_buf), false};

        init_fn(&fn1, vt1, (void *)cb_get_dev);
        ReturnBase ret{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
            : : "r"(&ret), "r"(g_prov), "r"(&cam_name), "r"(&fn1), "r"(g_getDevV3) : "x0", "x1", "x2", "x8", "memory", "cc");
        if (!g_dev) return false;

        void *cb_sp = &g_cb;
        init_fn(&fn2, vt2, (void *)cb_open);
        ReturnBase ret2{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
            : : "r"(&ret2), "r"(g_dev), "r"(&cb_sp), "r"(&fn2), "r"(g_devOpen) : "x0", "x1", "x2", "x8", "memory", "cc");
        if (!g_session) return false;

        init_fn(&fn3, vt3, (void *)cb_default_req);
        ReturnBase ret3{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, #1\n" "mov x2, %2\n" "blr %3\n"
            : : "r"(&ret3), "r"(g_session), "r"(&fn3), "r"(g_constructDefault) : "x0", "x1", "x2", "x8", "memory", "cc");

        struct ReturnSp { uint8_t base[0x28]; void *val; } sess35_ret{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, #0\n" "blr %2\n"
            : : "r"(&sess35_ret), "r"(&g_session), "r"(g_castSess35) : "x0", "x1", "x8", "memory", "cc");
        g_sess35 = sess35_ret.val;
        if (!g_sess35) { close(); return false; }

        Stream3_4 st34{};
        st34.v3_2.id = 0;
        st34.v3_2.streamType = 0;
        st34.v3_2.width = width;
        st34.v3_2.height = height;
        st34.v3_2.format = 0x23;
        st34.v3_2.usage = 3;
        st34.physicalCameraId.mBuffer = "";
        st34.physicalCameraId.mSize = 0;

        StreamConfiguration3_5 cfg35{};
        cfg35.streams.mBuffer = &st34;
        cfg35.streams.mSize = 1;
        cfg35.operationMode = 0;
        cfg35.streamConfigCounter = 1;

        init_fn(&fn4, vt4, (void *)cb_cfg_streams);
        ReturnBase ret4{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
            : : "r"(&ret4), "r"(g_sess35), "r"(&cfg35), "r"(&fn4), "r"(g_configStreams35) : "x0", "x1", "x2", "x8", "memory", "cc");
        if (g_cfg_status != 0) { close(); return false; }

        for (int i = 0; i < kBufCount; i++) {
            uint32_t s = 0;
            if (hybris_gralloc_allocate((int)width, (int)height, g_hal_fmt, (int)g_hal_usage, &handles[i], &s) != 0 || !handles[i]) {
                close();
                return false;
            }
            stride = s;
        }
        frame_num = 0;
        g_completed_frame.store(0);
        if (cam_idx == 0) {
            set_meta_u8(0x10007, 4); // ANDROID_CONTROL_AF_MODE = CONTINUOUS_PICTURE
            set_meta_u8(0x10009, 0); // ANDROID_CONTROL_AF_TRIGGER = IDLE
        }
        active = true;
        submit_next(); // prime 2-deep pipeline
        return true;
    }

    void submit_next() {
        if (!active) return;
        int idx = (int)(frame_num % kBufCount);
        frame_num++;

        StreamBuffer out_buf{};
        out_buf.streamId = 0;
        out_buf.bufferId = (uint64_t)(idx + 1);
        out_buf.buffer.mHandle = (frame_num <= (uint32_t)kBufCount) ? handles[idx] : nullptr;
        out_buf.buffer.mOwnsHandle = false;

        CaptureRequest req{};
        req.frameNumber = frame_num;
        req.fmqSettingsSize = 0;
        req.settings.mBuffer = g_settings_buf;
        req.settings.mSize = g_settings_len;
        req.inputBuffer.streamId = -1;
        req.outputBuffers.mBuffer = &out_buf;
        req.outputBuffers.mSize = 1;

        hidl_vec<CaptureRequest> reqs{&req, 1, false};
        hidl_vec<uint8_t> caches{nullptr, 0, false};

        static void *vt5[8];
        static FakeFunc fn5;
        init_fn(&fn5, vt5, (void *)cb_process_req);
        ReturnBase ret5{};
        __asm__ __volatile__(
            "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "mov x3, %4\n" "blr %5\n"
            : : "r"(&ret5), "r"(g_session), "r"(&reqs), "r"(&caches), "r"(&fn5), "r"(g_processReq) : "x0", "x1", "x2", "x3", "x8", "memory", "cc");
    }

    // Pipelined capture: submits next request before waiting/converting current frame
    bool capture_frame_bgra(std::vector<uint8_t> &bgra_out) {
        if (!active || frame_num == 0) return false;
        uint32_t wait_fn = frame_num;
        int idx = (int)((wait_fn - 1) % kBufCount);

        submit_next();

        {
            std::unique_lock<std::mutex> lk(g_cb_mtx);
            g_cb_cv.wait_for(lk, std::chrono::milliseconds(500), [&] {
                return g_completed_frame.load() >= wait_fn;
            });
        }

        void *vaddr = nullptr;
        if (hybris_gralloc_lock(handles[idx], 3, 0, 0, (int)width, (int)height, &vaddr) != 0 || !vaddr) {
            return false;
        }

        const uint8_t *p = (const uint8_t *)vaddr;
        bgra_out.resize((size_t)height * width * 4);
        convert_nv21_to_bgra(p, stride, width, height, cam_idx, bgra_out.data());

        hybris_gralloc_unlock(handles[idx]);
        return true;
    }

    void close() {
        if (active && frame_num > 0) {
            uint32_t last_fn = frame_num;
            std::unique_lock<std::mutex> lk(g_cb_mtx);
            g_cb_cv.wait_for(lk, std::chrono::milliseconds(150), [&] {
                return g_completed_frame.load() >= last_fn;
            });
        }
        if (g_session) {
            ReturnBase rc{};
            __asm__ __volatile__(
                "mov x8, %0\n" "mov x0, %1\n" "blr %2\n"
                : : "r"(&rc), "r"(g_session), "r"(g_sessClose) : "x0", "x8", "memory", "cc");
            g_session = nullptr;
            g_sess35 = nullptr;
            usleep(100000);
        }
        for (int i = 0; i < kBufCount; i++) {
            if (handles[i]) {
                hybris_gralloc_release(handles[i], 1);
                handles[i] = nullptr;
            }
        }
        active = false;
    }
};

/* ── PNG Saver ──────────────────────────────────────────────────────────── */

static bool save_png_bgra(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_write_struct(&png, &info);
        fclose(fp);
        return false;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    std::vector<uint8_t> row(w * 3);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = bgra + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; x++) {
            row[x * 3 + 0] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 0];
        }
        png_write_row(png, row.data());
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    fclose(fp);
    return true;
}

static bool load_png_bgra(const char *path, std::vector<uint8_t> &bgra, uint32_t &w, uint32_t &h) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_read_struct(&png, &info, nullptr);
        fclose(fp);
        return false;
    }
    png_init_io(png, fp);
    png_read_info(png, info);
    w = png_get_image_width(png, info);
    h = png_get_image_height(png, info);
    png_byte ct = png_get_color_type(png, info);
    png_byte bd = png_get_bit_depth(png, info);
    if (bd == 16) png_set_strip_16(png);
    if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ct == PNG_COLOR_TYPE_RGB || ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    png_set_bgr(png);
    png_read_update_info(png, info);
    bgra.resize((size_t)w * h * 4);
    std::vector<png_bytep> rows(h);
    for (uint32_t y = 0; y < h; y++) rows[y] = bgra.data() + (size_t)y * w * 4;
    png_read_image(png, rows.data());
    png_destroy_read_struct(&png, &info, nullptr);
    fclose(fp);
    return true;
}

static std::vector<std::string> list_photos() {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/home/user";
    std::string dir = std::string(home) + "/Pictures";
    std::vector<std::string> out;
    DIR *d = opendir(dir.c_str());
    if (!d) return out;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr) {
        std::string n = ent->d_name;
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".png") == 0) {
            out.push_back(dir + "/" + n);
        }
    }
    closedir(d);
    std::sort(out.begin(), out.end(), std::greater<std::string>());
    return out;
}

static std::string make_photo_path(std::string &short_name) {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/home/user";
    std::string dir = std::string(home) + "/Pictures";
    mkdir(dir.c_str(), 0755);
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char fname[64];
    snprintf(fname, sizeof(fname), "IMG_%04d%02d%02d_%02d%02d%02d.png",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    short_name = fname;
    return dir + "/" + fname;
}

static void set_torch_led(bool on) {
    FILE *fp = fopen("/sys/class/leds/torch-light0/brightness", "w");
    if (fp) {
        fprintf(fp, "%d\n", on ? 100 : 0);
        fclose(fp);
    }
}

struct TouchPinch {
    int fd = -1;
    int cur_slot = 0;
    struct Slot {
        int id = -1;
        int x = 0, y = 0;
    } slots[10];
    bool pinching = false;
    double start_dist = 0.0;
    double start_zoom = 1.0;

    void open_ts() {
        for (int i = 0; i < 6; i++) {
            char p[32];
            snprintf(p, sizeof(p), "/dev/input/event%d", i);
            int f = ::open(p, O_RDONLY | O_NONBLOCK);
            if (f < 0) continue;
            char name[128] = {};
            ioctl(f, EVIOCGNAME(sizeof(name)), name);
            if (strstr(name, "Touch") || strstr(name, "touch") || strstr(name, "NVT")) {
                fd = f;
                return;
            }
            ::close(f);
        }
    }

    void close_ts() {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    bool poll_zoom(double &zoom_factor, int max_y) {
        if (fd < 0) return false;
        bool changed = false;
        struct input_event ev;
        while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_ABS) {
                if (ev.code == ABS_MT_SLOT && ev.value >= 0 && ev.value < 10) {
                    cur_slot = ev.value;
                } else if (ev.code == ABS_MT_TRACKING_ID) {
                    slots[cur_slot].id = ev.value;
                } else if (ev.code == ABS_MT_POSITION_X) {
                    slots[cur_slot].x = ev.value;
                } else if (ev.code == ABS_MT_POSITION_Y) {
                    slots[cur_slot].y = ev.value;
                }
            } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                int a = -1, b = -1;
                for (int i = 0; i < 10; i++) {
                    if (slots[i].id >= 0) {
                        if (a < 0) a = i;
                        else { b = i; break; }
                    }
                }
                if (a >= 0 && b >= 0 && slots[a].y < max_y && slots[b].y < max_y) {
                    double d = std::hypot((double)(slots[b].x - slots[a].x), (double)(slots[b].y - slots[a].y));
                    if (!pinching && d > 20.0) {
                        pinching = true;
                        start_dist = d;
                        start_zoom = zoom_factor;
                    } else if (pinching && start_dist > 20.0) {
                        double nz = start_zoom * (d / start_dist);
                        if (nz < 1.0) nz = 1.0;
                        if (nz > 6.0) nz = 6.0;
                        zoom_factor = nz;
                        changed = true;
                    }
                } else {
                    pinching = false;
                }
            }
        }
        return changed;
    }
};

/* ── Main UI + X11/MIT-SHM loop ─────────────────────────────────────────── */

int main() {
    if (!init_hidl_globals()) {
        fprintf(stderr, "Failed to initialize Android camera HIDL.\n");
        return 1;
    }

    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        fprintf(stderr, "Cannot open X11 display.\n");
        return 1;
    }
    int screen = DefaultScreen(dpy);
    int win_w = DisplayWidth(dpy, screen);
    int win_h = DisplayHeight(dpy, screen);
    if (win_w <= 0) win_w = 720;
    if (win_h <= 0) win_h = 1540;

    Window win = XCreateSimpleWindow(dpy, RootWindow(dpy, screen), 0, 0,
                                     (unsigned)win_w, (unsigned)win_h, 0,
                                     BlackPixel(dpy, screen), BlackPixel(dpy, screen));
    XStoreName(dpy, win, "Camera");
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask);
    XMapRaised(dpy, win);

    Atom wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);

    XShmSegmentInfo shminfo{};
    XImage *ximg = XShmCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen),
                                   ZPixmap, nullptr, &shminfo, (unsigned)win_w, (unsigned)win_h);
    shminfo.shmid = shmget(IPC_PRIVATE, (size_t)ximg->bytes_per_line * win_h, IPC_CREAT | 0666);
    shminfo.shmaddr = ximg->data = (char *)shmat(shminfo.shmid, nullptr, 0);
    shminfo.readOnly = False;
    XShmAttach(dpy, &shminfo);
    XSync(dpy, False);
    shmctl(shminfo.shmid, IPC_RMID, nullptr);

    GC gc = XCreateGC(dpy, win, 0, nullptr);
    cairo_surface_t *csurf = cairo_image_surface_create_for_data(
        (unsigned char *)ximg->data, CAIRO_FORMAT_RGB24, win_w, win_h, ximg->bytes_per_line);
    cairo_t *cr = cairo_create(csurf);

    CameraSession cam;
    int cur_cam = 0;
    cam.open(cur_cam, 640, 480);

    TouchPinch pinch;
    pinch.open_ts();

    std::vector<uint8_t> frame_bgra;
    std::vector<uint8_t> thumb_bgra;
    uint32_t thumb_w = 0, thumb_h = 0;
    std::string last_photo_name;
    std::vector<std::string> gallery_files;
    int gallery_idx = 0;
    bool viewing_photo = false;

    // Camera feature states
    int flash_mode = 0; // 0=OFF, 1=FLASH (on shot), 2=TORCH
    int timer_sec = 0;  // 0, 3, 10
    int timer_rem = 0;
    time_t timer_last_tick = 0;
    bool show_grid = false;
    int scene_mode = 0; // 0=AUTO, 1=HDR(18), 2=NIGHT(6)
    int ev_comp = 0;    // -4..+4 (step 0.5 EV)
    int awb_idx = 0;    // 0=Auto(1), 1=Day(5), 2=Cloud(6), 3=Fluo(3), 4=Tung(2)
    bool hd_mode = false; // false=640x480, true=1280x720

    double zoom_factor = 1.0;
    int focus_x = 0, focus_y = 0, focus_frames = 0;
    int af_trigger_pending = 0;
    int photo_count = 0;
    std::string toast_msg;
    int toast_frames = 0;
    int flash_frames = 0;
    bool ui_dirty = true;
    bool running = true;

    auto apply_all_settings = [&]() {
        if (cur_cam == 0) {
            set_meta_u8(0x10007, 4); // AF CONTINUOUS_PICTURE
        }
        set_meta_i32(0x10001, ev_comp); // AE_EXPOSURE_COMPENSATION
        const uint8_t awb_vals[5] = {1, 5, 6, 3, 2};
        set_meta_u8(0x1000b, awb_vals[awb_idx]); // AWB_MODE
        if (scene_mode == 0) {
            set_meta_u8(0x1000f, 1); // CONTROL_MODE = AUTO
            set_meta_u8(0x10010, 0); // SCENE_MODE = DISABLED
        } else {
            set_meta_u8(0x1000f, 2); // CONTROL_MODE = USE_SCENE_MODE
            set_meta_u8(0x10010, scene_mode == 1 ? 18 : 6); // HDR / NIGHT
        }
    };

    auto load_gallery_item = [&](int idx) {
        if (gallery_files.empty()) {
            viewing_photo = false;
            return;
        }
        if (idx < 0) idx = (int)gallery_files.size() - 1;
        if (idx >= (int)gallery_files.size()) idx = 0;
        gallery_idx = idx;
        if (load_png_bgra(gallery_files[gallery_idx].c_str(), thumb_bgra, thumb_w, thumb_h)) {
            size_t sl = gallery_files[gallery_idx].rfind('/');
            last_photo_name = (sl != std::string::npos) ? gallery_files[gallery_idx].substr(sl + 1) : gallery_files[gallery_idx];
        }
    };

    while (running) {
        bool do_capture = false;
        bool do_flip = false;

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_delete) {
                running = false;
            } else if (ev.type == ConfigureNotify &&
                       (ev.xconfigure.width != win_w || ev.xconfigure.height != win_h) &&
                       ev.xconfigure.width > 100 && ev.xconfigure.height > 100) {
                ui_dirty = true;
                win_w = ev.xconfigure.width;
                win_h = ev.xconfigure.height;
                cairo_destroy(cr);
                cairo_surface_destroy(csurf);
                XShmDetach(dpy, &shminfo);
                XSync(dpy, False);
                shmdt(shminfo.shmaddr);
                XDestroyImage(ximg);
                ximg = XShmCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen),
                                       ZPixmap, nullptr, &shminfo, (unsigned)win_w, (unsigned)win_h);
                shminfo.shmid = shmget(IPC_PRIVATE, (size_t)ximg->bytes_per_line * win_h, IPC_CREAT | 0666);
                shminfo.shmaddr = ximg->data = (char *)shmat(shminfo.shmid, nullptr, 0);
                shminfo.readOnly = False;
                XShmAttach(dpy, &shminfo);
                XSync(dpy, False);
                shmctl(shminfo.shmid, IPC_RMID, nullptr);
                csurf = cairo_image_surface_create_for_data(
                    (unsigned char *)ximg->data, CAIRO_FORMAT_RGB24, win_w, win_h, ximg->bytes_per_line);
                cr = cairo_create(csurf);
            } else if (ev.type == KeyPress) {
                ui_dirty = true;
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                if (viewing_photo) {
                    if (ks == XK_Escape || ks == XK_q || ks == XK_Q) viewing_photo = false;
                    else if (ks == XK_Left) load_gallery_item(gallery_idx - 1);
                    else if (ks == XK_Right) load_gallery_item(gallery_idx + 1);
                } else {
                    if (ks == XK_Escape || ks == XK_q || ks == XK_Q) running = false;
                    else if (ks == XK_space || ks == XK_Return) {
                        if (timer_sec > 0 && timer_rem == 0) {
                            timer_rem = timer_sec;
                            timer_last_tick = time(nullptr);
                        } else {
                            do_capture = true;
                        }
                    } else if (ks == XK_c || ks == XK_C) do_flip = true;
                    else if (ks == XK_g || ks == XK_G) show_grid = !show_grid;
                    else if (ks == XK_f || ks == XK_F) {
                        if (cur_cam == 0) {
                            flash_mode = (flash_mode + 1) % 3;
                            set_torch_led(flash_mode == 2);
                            const char *fn[3] = {"Flash: Off", "Flash: On Shot", "Flash: Torch"};
                            toast_msg = fn[flash_mode];
                            toast_frames = 25;
                        }
                    } else if (ks == XK_plus || ks == XK_equal) {
                        zoom_factor = std::min(6.0, zoom_factor + 0.5);
                    } else if (ks == XK_minus) {
                        zoom_factor = std::max(1.0, zoom_factor - 0.5);
                    }
                }
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button1) {
                ui_dirty = true;
                int bx = ev.xbutton.x, by = ev.xbutton.y;
                if (viewing_photo) {
                    int bar_y = win_h - 110;
                    if (by >= bar_y) {
                        if (bx < win_w / 4) {
                            load_gallery_item(gallery_idx - 1);
                        } else if (bx < win_w / 2) {
                            load_gallery_item(gallery_idx + 1);
                        } else if (bx < (win_w * 3) / 4) {
                            if (!gallery_files.empty()) {
                                unlink(gallery_files[gallery_idx].c_str());
                                gallery_files.erase(gallery_files.begin() + gallery_idx);
                                load_gallery_item(gallery_idx);
                            }
                        } else {
                            viewing_photo = false;
                        }
                    } else {
                        viewing_photo = false;
                    }
                } else {
                    int top_h = 84;
                    int sub_h = 54;
                    int bar_h = 220;
                    int bar_y = win_h - bar_h;
                    int cy = bar_y + bar_h / 2;
                    int cx_thumb = 130;
                    int cx_shutter = win_w / 2;
                    int cx_flip = win_w - 130;
                    // Top bar: Close (X), Flash, Timer, Grid, Scene
                    if (by <= top_h) {
                        if (bx >= win_w - 90) {
                            running = false;
                        } else if (cur_cam == 0 && bx >= win_w - 180 && bx < win_w - 90) {
                            flash_mode = (flash_mode + 1) % 3;
                            set_torch_led(flash_mode == 2);
                            const char *fn[3] = {"Flash: Off", "Flash: On Shot", "Flash: Torch"};
                            toast_msg = fn[flash_mode];
                            toast_frames = 25;
                        } else if (bx >= win_w - 270 && bx < win_w - 180) {
                            timer_sec = (timer_sec == 0) ? 3 : (timer_sec == 3 ? 10 : 0);
                            toast_msg = timer_sec == 0 ? "Timer: Off" : (timer_sec == 3 ? "Timer: 3s" : "Timer: 10s");
                            toast_frames = 25;
                        } else if (bx >= win_w - 360 && bx < win_w - 270) {
                            show_grid = !show_grid;
                        } else if (bx >= win_w - 450 && bx < win_w - 360) {
                            scene_mode = (scene_mode + 1) % 3;
                            apply_all_settings();
                            const char *sn[3] = {"Scene: Auto", "Scene: HDR", "Scene: Night"};
                            toast_msg = sn[scene_mode];
                            toast_frames = 25;
                        }
                    // Secondary quick bar: EV-, EV+, AWB, RES
                    } else if (by > top_h && by <= top_h + sub_h) {
                        if (bx < 120) {
                            ev_comp = std::max(-4, ev_comp - 1);
                            apply_all_settings();
                        } else if (bx < 240) {
                            ev_comp = std::min(4, ev_comp + 1);
                            apply_all_settings();
                        } else if (bx < 460) {
                            awb_idx = (awb_idx + 1) % 5;
                            apply_all_settings();
                        } else {
                            hd_mode = !hd_mode;
                            cam.open(cur_cam, hd_mode ? 1280 : 640, hd_mode ? 720 : 480);
                            apply_all_settings();
                            toast_msg = hd_mode ? "Resolution: HD 720p" : "Resolution: VGA 480p";
                            toast_frames = 25;
                        }
                    // Zoom pills just above bottom bar
                    } else if (by >= bar_y - 60 && by < bar_y) {
                        int z_x0 = win_w / 2 - 120;
                        if (bx >= z_x0 && bx < z_x0 + 80) zoom_factor = 1.0;
                        else if (bx >= z_x0 + 80 && bx < z_x0 + 160) zoom_factor = 2.0;
                        else if (bx >= z_x0 + 160 && bx < z_x0 + 240) zoom_factor = 4.0;
                    } else if (std::hypot(bx - cx_thumb, by - cy) <= 55) {
                        gallery_files = list_photos();
                        if (!gallery_files.empty()) {
                            load_gallery_item(0);
                            viewing_photo = true;
                        }
                    } else if (std::hypot(bx - cx_shutter, by - cy) <= 72) {
                        if (timer_sec > 0 && timer_rem == 0) {
                            timer_rem = timer_sec;
                            timer_last_tick = time(nullptr);
                        } else {
                            do_capture = true;
                        }
                    } else if (std::hypot(bx - cx_flip, by - cy) <= 60) {
                        do_flip = true;
                    } else if (cur_cam == 0 && by > top_h + sub_h && by < bar_y - 60 && !pinch.pinching) {
                        focus_x = bx;
                        focus_y = by;
                        focus_frames = 35;
                        // Map screen tap -> activeArraySize (4208x3120, rotated 90 deg CW in portrait)
                        double nx = std::max(0.0, std::min(1.0, (double)bx / win_w));
                        double ny = std::max(0.0, std::min(1.0, (double)(by - (top_h + sub_h)) / (bar_y - 60 - (top_h + sub_h))));
                        int32_t sx = (int32_t)(ny * 4208.0);
                        int32_t sy = (int32_t)((1.0 - nx) * 3120.0);
                        int32_t box = 320;
                        int32_t reg[5] = {
                            std::max(0, sx - box), std::max(0, sy - box),
                            std::min(4208, sx + box), std::min(3120, sy + box), 1000
                        };
                        set_meta_i32_5(0x10008, reg); // ANDROID_CONTROL_AF_REGIONS
                        set_meta_i32_5(0x10004, reg); // ANDROID_CONTROL_AE_REGIONS
                        af_trigger_pending = 1;
                    }
                }
            }
        }

        if (!running) break;

        if (!viewing_photo && pinch.poll_zoom(zoom_factor, win_h - 220)) {
            char zbuf[32];
            snprintf(zbuf, sizeof(zbuf), "Zoom: %.1fx", zoom_factor);
            toast_msg = zbuf;
            toast_frames = 20;
        }

        if (viewing_photo && !thumb_bgra.empty()) {
            cairo_set_source_rgb(cr, 0.02, 0.02, 0.03);
            cairo_paint(cr);
            int top_h = 84;
            int bar_y = win_h - 110;
            double scale = std::min((double)win_w / thumb_w, (double)(bar_y - top_h) / thumb_h);
            int dst_w = (int)(thumb_w * scale);
            int dst_h = (int)(thumb_h * scale);
            int dst_x = (win_w - dst_w) / 2;
            int dst_y = top_h + ((bar_y - top_h) - dst_h) / 2;
            cairo_surface_t *psurf = cairo_image_surface_create_for_data(
                thumb_bgra.data(), CAIRO_FORMAT_RGB24, (int)thumb_w, (int)thumb_h, (int)(thumb_w * 4));
            cairo_save(cr);
            cairo_translate(cr, dst_x, dst_y);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, psurf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
            cairo_surface_destroy(psurf);

            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 20);
            cairo_set_source_rgb(cr, 0.95, 0.95, 0.97);
            cairo_move_to(cr, 24, 52);
            char hdr[160];
            snprintf(hdr, sizeof(hdr), "%s (%d/%zu)", last_photo_name.c_str(), gallery_idx + 1, gallery_files.size());
            cairo_show_text(cr, hdr);

            cairo_set_source_rgba(cr, 0.08, 0.08, 0.1, 0.95);
            cairo_rectangle(cr, 0, bar_y, win_w, 110);
            cairo_fill(cr);
            const char *gbtns[4] = {"< Prev", "Next >", "Delete", "Back"};
            for (int gi = 0; gi < 4; gi++) {
                int gx = gi * (win_w / 4) + 12;
                int gw = (win_w / 4) - 24;
                cairo_set_source_rgb(cr, gi == 2 ? 0.55 : 0.2, gi == 2 ? 0.18 : 0.2, gi == 2 ? 0.18 : 0.24);
                cairo_rectangle(cr, gx, bar_y + 22, gw, 64);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 0.95, 0.95, 0.97);
                cairo_move_to(cr, gx + 24, bar_y + 62);
                cairo_show_text(cr, gbtns[gi]);
            }

            XShmPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned)win_w, (unsigned)win_h, False);
            XFlush(dpy);
            usleep(30000);
            continue;
        }

        if (timer_rem > 0) {
            time_t now = time(nullptr);
            if (now > timer_last_tick) {
                timer_last_tick = now;
                timer_rem--;
                if (timer_rem == 0) do_capture = true;
            }
        }

        if (do_flip) {
            if (flash_mode != 0) {
                flash_mode = 0;
                set_torch_led(false);
            }
            cur_cam = 1 - cur_cam;
            zoom_factor = 1.0;
            cam.open(cur_cam, hd_mode ? 1280 : 640, hd_mode ? 720 : 480);
            apply_all_settings();
            toast_msg = (cur_cam == 0) ? "Rear Camera" : "Front Camera";
            toast_frames = 25;
        }

        if (af_trigger_pending == 1) {
            set_meta_u8(0x10007, 4); // CONTINUOUS_PICTURE
            set_meta_u8(0x10009, 1); // AF_TRIGGER_START
            af_trigger_pending = 2;
        } else if (af_trigger_pending == 2) {
            set_meta_u8(0x10009, 0); // AF_TRIGGER_IDLE
            af_trigger_pending = 0;
        }

        if (cam.active && cam.capture_frame_bgra(frame_bgra)) {
            const uint32_t fw = cam.height; // 480
            const uint32_t fh = cam.width;  // 640

            // Apply centered digital zoom crop if zoom_factor > 1.0
            std::vector<uint8_t> zoomed_bgra;
            const uint8_t *disp_ptr = frame_bgra.data();
            uint32_t disp_w = fw, disp_h = fh;
            if (zoom_factor > 1.01) {
                disp_w = (uint32_t)(fw / zoom_factor) & ~1u;
                disp_h = (uint32_t)(fh / zoom_factor) & ~1u;
                uint32_t ox = (fw - disp_w) / 2;
                uint32_t oy = (fh - disp_h) / 2;
                zoomed_bgra.resize((size_t)disp_w * disp_h * 4);
                for (uint32_t y = 0; y < disp_h; y++) {
                    memcpy(zoomed_bgra.data() + (size_t)y * disp_w * 4,
                           frame_bgra.data() + ((size_t)(oy + y) * fw + ox) * 4,
                           (size_t)disp_w * 4);
                }
                disp_ptr = zoomed_bgra.data();
            }

            if (do_capture) {
                if (cur_cam == 0 && flash_mode == 1) {
                    set_torch_led(true);
                    usleep(120000);
                    cam.capture_frame_bgra(frame_bgra);
                    if (zoom_factor > 1.01) {
                        uint32_t ox = (fw - disp_w) / 2;
                        uint32_t oy = (fh - disp_h) / 2;
                        for (uint32_t y = 0; y < disp_h; y++) {
                            memcpy(zoomed_bgra.data() + (size_t)y * disp_w * 4,
                                   frame_bgra.data() + ((size_t)(oy + y) * fw + ox) * 4,
                                   (size_t)disp_w * 4);
                        }
                    }
                    set_torch_led(false);
                }
                std::string short_name;
                std::string full_path = make_photo_path(short_name);
                if (save_png_bgra(full_path.c_str(), disp_ptr, disp_w, disp_h)) {
                    photo_count++;
                    thumb_bgra.assign(disp_ptr, disp_ptr + (size_t)disp_w * disp_h * 4);
                    thumb_w = disp_w;
                    thumb_h = disp_h;
                    last_photo_name = short_name;
                    toast_msg = "Saved " + short_name;
                    toast_frames = 45;
                    flash_frames = 3;
                }
            }

            // Clear background only when UI bars need redraw
            bool redraw_bars = ui_dirty || toast_frames > 0 || flash_frames > 0 || focus_frames > 0 || timer_rem > 0;
            if (redraw_bars) {
                cairo_set_source_rgb(cr, 0.04, 0.04, 0.05);
                cairo_paint(cr);
            }

            // Draw scaled viewfinder into top/center area (above bottom bar)
            int top_h = 84;
            int sub_h = 54;
            int bar_h = 220;
            int avail_h = win_h - (top_h + sub_h) - bar_h;
            double scale = std::min((double)win_w / disp_w, (double)avail_h / disp_h);
            int dst_w = (int)(disp_w * scale);
            int dst_h = (int)(disp_h * scale);
            int dst_x = (win_w - dst_w) / 2;
            int dst_y = top_h + sub_h + (avail_h - dst_h) / 2;

            cairo_surface_t *fsurf = cairo_image_surface_create_for_data(
                (unsigned char *)disp_ptr, CAIRO_FORMAT_RGB24, (int)disp_w, (int)disp_h, (int)(disp_w * 4));
            cairo_save(cr);
            cairo_translate(cr, dst_x, dst_y);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, fsurf, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
            cairo_paint(cr);
            cairo_restore(cr);
            cairo_surface_destroy(fsurf);

            if (show_grid) {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.32);
                cairo_set_line_width(cr, 1.5);
                for (int gi = 1; gi <= 2; gi++) {
                    double gx = dst_x + dst_w * (gi / 3.0);
                    double gy = dst_y + dst_h * (gi / 3.0);
                    cairo_move_to(cr, gx, dst_y); cairo_line_to(cr, gx, dst_y + dst_h);
                    cairo_move_to(cr, dst_x, gy); cairo_line_to(cr, dst_x + dst_w, gy);
                }
                cairo_stroke(cr);
            }

            if (timer_rem > 0) {
                char tbuf[8];
                snprintf(tbuf, sizeof(tbuf), "%d", timer_rem);
                cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, 120);
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.9);
                cairo_move_to(cr, win_w / 2 - 36, dst_y + dst_h / 2 + 40);
                cairo_show_text(cr, tbuf);
            }

            if (flash_frames > 0) {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.65);
                cairo_rectangle(cr, dst_x, dst_y, dst_w, dst_h);
                cairo_fill(cr);
                flash_frames--;
            }

            if (focus_frames > 0) {
                double r = 42.0 + (focus_frames > 28 ? (focus_frames - 28) * 2.0 : 0.0);
                if (focus_frames > 18) cairo_set_source_rgba(cr, 1.0, 0.9, 0.2, 0.95);
                else cairo_set_source_rgba(cr, 0.25, 0.95, 0.4, 0.95);
                cairo_set_line_width(cr, 3.0);
                cairo_arc(cr, focus_x, focus_y, r, 0, 2 * M_PI);
                cairo_stroke(cr);
                focus_frames--;
            }

            if (!redraw_bars) {
                XShmPutImage(dpy, win, gc, ximg, dst_x, dst_y, dst_x, dst_y, (unsigned)dst_w, (unsigned)dst_h, False);
                XFlush(dpy);
                continue;
            }
            ui_dirty = (toast_frames > 0 || flash_frames > 0 || focus_frames > 0 || timer_rem > 0);

            // Top bar
            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.8);
            cairo_rectangle(cr, 0, 0, win_w, top_h);
            cairo_fill(cr);

            cairo_select_font_face(cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 24);
            cairo_set_source_rgb(cr, 0.95, 0.95, 0.97);
            cairo_move_to(cr, 20, 50);
            cairo_show_text(cr, cur_cam == 0 ? "Rear 13MP" : "Front 5MP");

            // Top bar pills: Scene (win_w-450), Grid (win_w-360), Timer (win_w-270), Flash (win_w-180), Close (win_w-90)
            auto draw_top_pill = [&](int cx, const char *lbl, bool lit) {
                cairo_set_source_rgba(cr, lit ? 0.95 : 0.22, lit ? 0.78 : 0.22, lit ? 0.15 : 0.25, 0.9);
                cairo_arc(cr, cx, 42, 26, 0, 2 * M_PI);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, lit ? 0.05 : 0.95, lit ? 0.05 : 0.95, lit ? 0.05 : 0.95);
                cairo_set_font_size(cr, 14);
                cairo_move_to(cr, cx - (int)strlen(lbl) * 4 - 2, 47);
                cairo_show_text(cr, lbl);
            };
            const char *slabels[3] = {"AUTO", "HDR", "NGT"};
            draw_top_pill(win_w - 405, slabels[scene_mode], scene_mode != 0);
            draw_top_pill(win_w - 315, "GRID", show_grid);
            const char *tlabels[3] = {"TMR", "3s", "10s"};
            draw_top_pill(win_w - 225, tlabels[timer_sec == 0 ? 0 : (timer_sec == 3 ? 1 : 2)], timer_sec != 0);
            if (cur_cam == 0) {
                const char *flabels[3] = {"OFF", "FL", "TOR"};
                draw_top_pill(win_w - 135, flabels[flash_mode], flash_mode != 0);
            }

            // Close button (top-right)
            cairo_set_source_rgba(cr, 0.25, 0.25, 0.28, 0.85);
            cairo_arc(cr, win_w - 45, 42, 26, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_set_line_width(cr, 3.0);
            cairo_move_to(cr, win_w - 55, 32); cairo_line_to(cr, win_w - 35, 52);
            cairo_move_to(cr, win_w - 35, 32); cairo_line_to(cr, win_w - 55, 52);
            cairo_stroke(cr);

            // Secondary quick bar: EV- / EV+ / AWB / RES
            cairo_set_source_rgba(cr, 0.06, 0.06, 0.08, 0.85);
            cairo_rectangle(cr, 0, top_h, win_w, sub_h);
            cairo_fill(cr);
            cairo_set_font_size(cr, 17);
            cairo_set_source_rgb(cr, 0.9, 0.9, 0.95);
            char evbuf[32];
            snprintf(evbuf, sizeof(evbuf), "EV-   %+.1f   EV+", ev_comp * 0.5);
            cairo_move_to(cr, 24, top_h + 34);
            cairo_show_text(cr, evbuf);
            const char *awb_names[5] = {"AWB:Auto", "AWB:Day", "AWB:Cloud", "AWB:Fluo", "AWB:Tung"};
            cairo_move_to(cr, 260, top_h + 34);
            cairo_show_text(cr, awb_names[awb_idx]);
            cairo_move_to(cr, 500, top_h + 34);
            cairo_show_text(cr, hd_mode ? "RES:720p" : "RES:480p");

            // Zoom pills (1x / 2x / 4x) just above bottom bar
            {
                int z_x0 = win_w / 2 - 120;
                int z_y = win_h - bar_h - 46;
                const char *zlabels[3] = {"1x", "2x", "4x"};
                const double zvals[3] = {1.0, 2.0, 4.0};
                for (int zi = 0; zi < 3; zi++) {
                    bool active = std::fabs(zoom_factor - zvals[zi]) < 0.1;
                    cairo_set_source_rgba(cr, active ? 0.95 : 0.15, active ? 0.95 : 0.15, active ? 0.95 : 0.18, 0.85);
                    cairo_arc(cr, z_x0 + zi * 80 + 40, z_y + 18, 22, 0, 2 * M_PI);
                    cairo_fill(cr);
                    cairo_set_source_rgb(cr, active ? 0.05 : 0.95, active ? 0.05 : 0.95, active ? 0.05 : 0.95);
                    cairo_set_font_size(cr, 16);
                    cairo_move_to(cr, z_x0 + zi * 80 + 30, z_y + 24);
                    cairo_show_text(cr, zlabels[zi]);
                }
            }

            // Toast pill
            if (toast_frames > 0) {
                int tw = 440, th = 50, tx = (win_w - tw) / 2, ty = win_h - bar_h - 74;
                cairo_set_source_rgba(cr, 0.08, 0.12, 0.08, 0.9);
                cairo_rectangle(cr, tx, ty, tw, th);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 0.3, 0.85, 0.4);
                cairo_set_line_width(cr, 2.0);
                cairo_rectangle(cr, tx, ty, tw, th);
                cairo_stroke(cr);
                cairo_set_source_rgb(cr, 0.95, 0.98, 0.95);
                cairo_set_font_size(cr, 20);
                cairo_move_to(cr, tx + 20, ty + 32);
                cairo_show_text(cr, toast_msg.c_str());
                toast_frames--;
            }

            // Bottom control bar
            int bar_y = win_h - bar_h;
            cairo_set_source_rgba(cr, 0.05, 0.05, 0.06, 0.95);
            cairo_rectangle(cr, 0, bar_y, win_w, bar_h);
            cairo_fill(cr);

            int cy = bar_y + bar_h / 2;

            // Left: Thumbnail circle
            int cx_thumb = 130;
            cairo_save(cr);
            cairo_arc(cr, cx_thumb, cy, 44, 0, 2 * M_PI);
            cairo_clip(cr);
            if (!thumb_bgra.empty() && thumb_w > 0 && thumb_h > 0) {
                cairo_surface_t *tsurf = cairo_image_surface_create_for_data(
                    thumb_bgra.data(), CAIRO_FORMAT_RGB24, (int)thumb_w, (int)thumb_h, (int)(thumb_w * 4));
                double ts = 88.0 / std::min(thumb_w, thumb_h);
                cairo_translate(cr, cx_thumb - (thumb_w * ts) / 2.0, cy - (thumb_h * ts) / 2.0);
                cairo_scale(cr, ts, ts);
                cairo_set_source_surface(cr, tsurf, 0, 0);
                cairo_paint(cr);
                cairo_surface_destroy(tsurf);
            } else {
                cairo_set_source_rgb(cr, 0.16, 0.16, 0.18);
                cairo_paint(cr);
            }
            cairo_restore(cr);
            cairo_set_source_rgb(cr, thumb_bgra.empty() ? 0.5 : 0.95, thumb_bgra.empty() ? 0.5 : 0.95, thumb_bgra.empty() ? 0.55 : 1.0);
            cairo_set_line_width(cr, thumb_bgra.empty() ? 2.5 : 3.5);
            cairo_arc(cr, cx_thumb, cy, 44, 0, 2 * M_PI);
            cairo_stroke(cr);

            // Center: Android-style Shutter button
            int cx_shutter = win_w / 2;
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_set_line_width(cr, 5.0);
            cairo_arc(cr, cx_shutter, cy, 58, 0, 2 * M_PI);
            cairo_stroke(cr);
            cairo_set_source_rgb(cr, flash_frames > 0 ? 0.7 : 0.96, flash_frames > 0 ? 0.7 : 0.96, flash_frames > 0 ? 0.7 : 0.98);
            cairo_arc(cr, cx_shutter, cy, 48, 0, 2 * M_PI);
            cairo_fill(cr);

            // Right: Switch Camera button
            int cx_flip = win_w - 130;
            cairo_set_source_rgb(cr, 0.18, 0.18, 0.21);
            cairo_arc(cr, cx_flip, cy, 44, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 0.95, 0.95, 0.95);
            cairo_set_line_width(cr, 3.5);
            cairo_arc(cr, cx_flip, cy, 20, 0.3, M_PI - 0.3);
            cairo_stroke(cr);
            cairo_arc(cr, cx_flip, cy, 20, M_PI + 0.3, 2 * M_PI - 0.3);
            cairo_stroke(cr);
            cairo_set_font_size(cr, 16);
            cairo_move_to(cr, cx_flip - 16, cy + 68);
            cairo_show_text(cr, "Flip");

            XShmPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, (unsigned)win_w, (unsigned)win_h, False);
            XFlush(dpy);
        } else {
            usleep(30000);
        }
    }

    set_torch_led(false);
    pinch.close_ts();
    cam.close();
    cairo_destroy(cr);
    cairo_surface_destroy(csurf);
    XShmDetach(dpy, &shminfo);
    shmdt(shminfo.shmaddr);
    XDestroyImage(ximg);
    XFreeGC(dpy, gc);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
