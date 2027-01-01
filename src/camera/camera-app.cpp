#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/keysym.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include "xdg-shell-client-protocol.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <system/window.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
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
#include <sys/wait.h>
#include <thread>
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
static void (*g_free_meta)(void *) = nullptr;
static std::atomic<int> g_af_state{-1};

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
            if (g_free_meta) g_free_meta(nb);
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

static inline void hidl_call1(void *ret, void *a0, void *a1, void *fn) {
    register void *r8 asm("x8") = ret;
    register void *r0 asm("x0") = a0;
    register void *r1 asm("x1") = a1;
    register void *r16 asm("x16") = fn;
    __asm__ __volatile__("blr x16"
        : "+r"(r0), "+r"(r1), "+r"(r8), "+r"(r16)
        :
        : "x2", "x3", "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30", "memory", "cc");
}

static inline void hidl_call2(void *ret, void *a0, void *a1, void *a2, void *fn) {
    register void *r8 asm("x8") = ret;
    register void *r0 asm("x0") = a0;
    register void *r1 asm("x1") = a1;
    register void *r2 asm("x2") = a2;
    register void *r16 asm("x16") = fn;
    __asm__ __volatile__("blr x16"
        : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r8), "+r"(r16)
        :
        : "x3", "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30", "memory", "cc");
}

static inline void hidl_call3(void *ret, void *a0, void *a1, void *a2, void *a3, void *fn) {
    register void *r8 asm("x8") = ret;
    register void *r0 asm("x0") = a0;
    register void *r1 asm("x1") = a1;
    register void *r2 asm("x2") = a2;
    register void *r3 asm("x3") = a3;
    register void *r16 asm("x16") = fn;
    __asm__ __volatile__("blr x16"
        : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r8), "+r"(r16)
        :
        : "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30", "memory", "cc");
}

static inline void hidl_call0(void *ret, void *a0, void *fn) {
    register void *r8 asm("x8") = ret;
    register void *r0 asm("x0") = a0;
    register void *r16 asm("x16") = fn;
    __asm__ __volatile__("blr x16"
        : "+r"(r0), "+r"(r8), "+r"(r16)
        :
        : "x1", "x2", "x3", "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30", "memory", "cc");
}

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
        g_free_meta = (void (*)(void *))android_dlsym(meta_mod, "free_camera_metadata");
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
    hidl_call1(&g_prov, sso_str, nullptr, g_getService);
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
        hidl_call2(&ret, g_prov, &cam_name, &fn1, g_getDevV3);
        if (!g_dev) return false;

        void *cb_sp = &g_cb;
        init_fn(&fn2, vt2, (void *)cb_open);
        ReturnBase ret2{};
        hidl_call2(&ret2, g_dev, &cb_sp, &fn2, g_devOpen);
        if (!g_session) return false;

        init_fn(&fn3, vt3, (void *)cb_default_req);
        ReturnBase ret3{};
        hidl_call2(&ret3, g_session, (void *)(uintptr_t)1, &fn3, g_constructDefault);

        struct ReturnSp { uint8_t base[0x28]; void *val; } sess35_ret{};
        hidl_call1(&sess35_ret, &g_session, nullptr, g_castSess35);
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
        hidl_call2(&ret4, g_sess35, &cfg35, &fn4, g_configStreams35);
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
        hidl_call3(&ret5, g_session, &reqs, &caches, &fn5, g_processReq);
    }

    // Pipelined capture: submits next request before waiting
    int wait_frame_index() {
        if (!active || frame_num == 0) return -1;
        uint32_t wait_fn = frame_num;
        int idx = (int)((wait_fn - 1) % kBufCount);

        submit_next();

        {
            std::unique_lock<std::mutex> lk(g_cb_mtx);
            g_cb_cv.wait_for(lk, std::chrono::milliseconds(500), [&] {
                return g_completed_frame.load() >= wait_fn;
            });
        }
        return idx;
    }

    bool lock_and_convert_bgra(int idx, std::vector<uint8_t> &bgra_out) {
        if (idx < 0 || idx >= kBufCount || !handles[idx]) return false;
        void *vaddr_buf[8] = {nullptr};
        if (hybris_gralloc_lock(handles[idx], 3, 0, 0, (int)width, (int)height, vaddr_buf) != 0 || !vaddr_buf[0]) {
            return false;
        }
        const uint8_t *p = (const uint8_t *)vaddr_buf[0];
        bgra_out.resize((size_t)height * width * 4);
        convert_nv21_to_bgra(p, stride, width, height, cam_idx, bgra_out.data());
        hybris_gralloc_unlock(handles[idx]);
        return true;
    }

    // Pipelined capture: submits next request before waiting/converting current frame
    bool capture_frame_bgra(std::vector<uint8_t> &bgra_out) {
        int idx = wait_frame_index();
        if (idx < 0) return false;
        return lock_and_convert_bgra(idx, bgra_out);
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
            hidl_call0(&rc, g_session, g_sessClose);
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

static std::string make_video_path(std::string &short_name) {
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/home/user";
    std::string dir = std::string(home) + "/Videos";
    mkdir(dir.c_str(), 0755);
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char fname[64];
    snprintf(fname, sizeof(fname), "VID_%04d%02d%02d_%02d%02d%02d.mp4",
             tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    short_name = fname;
    return dir + "/" + fname;
}

struct VideoRecorder {
    bool active = false;
    uint32_t rec_w = 0, rec_h = 0;
    time_t start_time = 0;
    std::string short_name;
    pid_t pid = -1;
    int pipe_fd = -1;
    std::mutex mtx;
    std::condition_variable cv;
    std::vector<std::vector<uint8_t>> queue;
    bool stopping = false;
    std::thread writer;

    bool start(uint32_t w, uint32_t h) {
        if (active) return false;
        std::string full_path = make_video_path(short_name);
        int pfd[2];
        if (pipe(pfd) < 0) return false;
        pid_t child = fork();
        if (child < 0) {
            close(pfd[0]); close(pfd[1]);
            return false;
        }
        if (child == 0) {
            dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
            close(pfd[1]);
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            char sz[32];
            snprintf(sz, sizeof(sz), "%ux%u", w, h);
            execlp("ffmpeg", "ffmpeg",
                   "-y", "-use_wallclock_as_timestamps", "1",
                   "-f", "rawvideo", "-pix_fmt", "bgr0", "-s", sz, "-i", "-",
                   "-f", "pulse", "-thread_queue_size", "64", "-i", "default",
                   "-c:v", "libx264", "-preset", "ultrafast", "-tune", "zerolatency",
                   "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "96k",
                   "-shortest", "-movflags", "+faststart",
                   full_path.c_str(), nullptr);
            _exit(127);
        }
        close(pfd[0]);
        signal(SIGPIPE, SIG_IGN);
        pipe_fd = pfd[1];
        pid = child;
        rec_w = w;
        rec_h = h;
        start_time = time(nullptr);
        stopping = false;
        queue.clear();
        active = true;
        writer = std::thread([this]() {
            while (true) {
                std::vector<uint8_t> frm;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    cv.wait(lk, [&]() { return stopping || !queue.empty(); });
                    if (stopping && queue.empty()) break;
                    frm = std::move(queue.front());
                    queue.erase(queue.begin());
                }
                size_t off = 0;
                while (off < frm.size() && pipe_fd >= 0) {
                    ssize_t r = write(pipe_fd, frm.data() + off, frm.size() - off);
                    if (r > 0) off += (size_t)r;
                    else break;
                }
            }
        });
        return true;
    }

    void push_frame(const uint8_t *bgra, uint32_t w, uint32_t h) {
        if (!active || w != rec_w || h != rec_h) return;
        std::lock_guard<std::mutex> lk(mtx);
        if (queue.size() < 4) {
            queue.emplace_back(bgra, bgra + (size_t)w * h * 4);
            cv.notify_one();
        }
    }

    void stop() {
        if (!active) return;
        {
            std::lock_guard<std::mutex> lk(mtx);
            stopping = true;
        }
        cv.notify_all();
        if (writer.joinable()) writer.join();
        if (pipe_fd >= 0) { close(pipe_fd); pipe_fd = -1; }
        if (pid > 0) {
            waitpid(pid, nullptr, 0);
            pid = -1;
        }
        active = false;
    }
};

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

/* ── Display Backend (X11 MIT-SHM + Wayland wl_shm/xdg_shell) ───────────── */

enum AppKey {
    APP_KEY_NONE = 0,
    APP_KEY_ESC,
    APP_KEY_SPACE,
    APP_KEY_LEFT,
    APP_KEY_RIGHT,
    APP_KEY_C,
    APP_KEY_G,
    APP_KEY_F,
    APP_KEY_PLUS,
    APP_KEY_MINUS,
};

struct UiEvent {
    enum Type { QUIT, RESIZE, TAP, KEY } type;
    int x = 0, y = 0;
    int w = 0, h = 0;
    AppKey key = APP_KEY_NONE;
};

struct DisplayBackend {
    bool use_wayland = false;
    int w = 720, h = 1540;
    cairo_surface_t *csurf = nullptr;
    cairo_t *cr = nullptr;

    /* X11 state */
    Display *xdpy = nullptr;
    Window xwin = 0;
    Atom x_wm_delete = 0;
    XShmSegmentInfo xshminfo{};
    XImage *ximg = nullptr;
    GC xgc = nullptr;

    /* Wayland state */
    wl_display *wdpy = nullptr;
    wl_registry *wreg = nullptr;
    wl_compositor *wcomp = nullptr;
    wl_shm *wshm = nullptr;
    xdg_wm_base *wm_base = nullptr;
    wl_seat *wseat = nullptr;
    wl_pointer *wptr = nullptr;
    wl_touch *wtouch = nullptr;
    wl_keyboard *wkbd = nullptr;
    wl_surface *wsurf = nullptr;
    xdg_surface *xs = nullptr;
    xdg_toplevel *xt = nullptr;
    wl_buffer *wbuf = nullptr;
    uint8_t *wshm_data = nullptr;
    size_t wshm_size = 0;
    int wstride = 0;
    bool wconfigured = false;
    int ptr_x = 0, ptr_y = 0;
    int touch_x = 0, touch_y = 0;
    std::vector<UiEvent> pending;

    /* Wayland EGL zero-copy state */
    bool use_egl = false;
    wl_egl_window *egl_win = nullptr;
    EGLDisplay edpy = EGL_NO_DISPLAY;
    EGLContext ectx = EGL_NO_CONTEXT;
    EGLSurface esurf = EGL_NO_SURFACE;
    PFNEGLCREATEIMAGEKHRPROC pCreateImage = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC pDestroyImage = nullptr;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC pImageTarget = nullptr;
    GLuint prog_ext = 0, prog_ui = 0;
    GLint ext_pos = -1, ext_uv = -1, ext_tex = -1;
    GLint ui_pos = -1, ui_uv = -1, ui_tex = -1;
    GLuint tex_ext = 0, tex_ui = 0;
    bool ui_tex_allocated = false;
    int ui_tex_w = 0, ui_tex_h = 0;
    EGLImageKHR cam_imgs[4] = { EGL_NO_IMAGE_KHR, EGL_NO_IMAGE_KHR, EGL_NO_IMAGE_KHR, EGL_NO_IMAGE_KHR };
    const void *cam_handles[4] = { nullptr, nullptr, nullptr, nullptr };
    ANativeWindowBuffer cam_anwb[4]{};

    static void noop_anwb_ref(struct android_native_base_t *b) { (void)b; }

    static GLuint compile_gl_prog(const char *vs_src, const char *fs_src) {
        auto comp = [](GLenum type, const char *src) -> GLuint {
            GLuint s = glCreateShader(type);
            glShaderSource(s, 1, &src, nullptr);
            glCompileShader(s);
            GLint ok = 0;
            glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
            if (!ok) { glDeleteShader(s); return 0; }
            return s;
        };
        GLuint vs = comp(GL_VERTEX_SHADER, vs_src);
        GLuint fs = comp(GL_FRAGMENT_SHADER, fs_src);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return 0;
        }
        GLuint p = glCreateProgram();
        glAttachShader(p, vs);
        glAttachShader(p, fs);
        glLinkProgram(p);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(p); return 0; }
        return p;
    }

    bool init_egl() {
        edpy = eglGetDisplay((EGLNativeDisplayType)wdpy);
        if (edpy == EGL_NO_DISPLAY) return false;
        EGLint maj = 0, min = 0;
        if (!eglInitialize(edpy, &maj, &min)) { edpy = EGL_NO_DISPLAY; return false; }

        EGLint cfg_attr[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLConfig cfg = nullptr;
        EGLint ncfg = 0;
        if (!eglChooseConfig(edpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
            eglTerminate(edpy); edpy = EGL_NO_DISPLAY; return false;
        }
        EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        ectx = eglCreateContext(edpy, cfg, EGL_NO_CONTEXT, ctx_attr);
        if (ectx == EGL_NO_CONTEXT) { eglTerminate(edpy); edpy = EGL_NO_DISPLAY; return false; }

        egl_win = wl_egl_window_create(wsurf, w, h);
        if (!egl_win) { eglDestroyContext(edpy, ectx); ectx = EGL_NO_CONTEXT; eglTerminate(edpy); edpy = EGL_NO_DISPLAY; return false; }
        esurf = eglCreateWindowSurface(edpy, cfg, (EGLNativeWindowType)egl_win, nullptr);
        if (esurf == EGL_NO_SURFACE || !eglMakeCurrent(edpy, esurf, esurf, ectx)) {
            if (esurf != EGL_NO_SURFACE) eglDestroySurface(edpy, esurf);
            esurf = EGL_NO_SURFACE;
            wl_egl_window_destroy(egl_win); egl_win = nullptr;
            eglDestroyContext(edpy, ectx); ectx = EGL_NO_CONTEXT;
            eglTerminate(edpy); edpy = EGL_NO_DISPLAY;
            return false;
        }
        eglSwapInterval(edpy, 0);

        pCreateImage = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
        pDestroyImage = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
        pImageTarget = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
        if (!pCreateImage || !pDestroyImage || !pImageTarget) return false;

        const char *vs_src =
            "attribute vec2 a_pos;\n"
            "attribute vec2 a_uv;\n"
            "varying vec2 v_uv;\n"
            "void main() { gl_Position = vec4(a_pos, 0.0, 1.0); v_uv = a_uv; }\n";
        const char *fs_ext =
            "#extension GL_OES_EGL_image_external : require\n"
            "precision mediump float;\n"
            "varying vec2 v_uv;\n"
            "uniform samplerExternalOES u_tex;\n"
            "void main() { gl_FragColor = vec4(texture2D(u_tex, v_uv).rgb, 1.0); }\n";
        const char *fs_ui =
            "precision mediump float;\n"
            "varying vec2 v_uv;\n"
            "uniform sampler2D u_tex;\n"
            "void main() { gl_FragColor = texture2D(u_tex, v_uv).bgra; }\n";

        prog_ext = compile_gl_prog(vs_src, fs_ext);
        prog_ui = compile_gl_prog(vs_src, fs_ui);
        if (!prog_ext || !prog_ui) return false;

        ext_pos = glGetAttribLocation(prog_ext, "a_pos");
        ext_uv  = glGetAttribLocation(prog_ext, "a_uv");
        ext_tex = glGetUniformLocation(prog_ext, "u_tex");
        ui_pos  = glGetAttribLocation(prog_ui, "a_pos");
        ui_uv   = glGetAttribLocation(prog_ui, "a_uv");
        ui_tex  = glGetUniformLocation(prog_ui, "u_tex");

        glGenTextures(1, &tex_ext);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex_ext);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        glGenTextures(1, &tex_ui);
        glBindTexture(GL_TEXTURE_2D, tex_ui);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        use_egl = true;
        return true;
    }

    void invalidate_cam_images() {
        if (!use_egl || !pDestroyImage || edpy == EGL_NO_DISPLAY) return;
        for (int i = 0; i < 4; i++) {
            if (cam_imgs[i] != EGL_NO_IMAGE_KHR) {
                pDestroyImage(edpy, cam_imgs[i]);
                cam_imgs[i] = EGL_NO_IMAGE_KHR;
            }
            cam_handles[i] = nullptr;
        }
    }

    void upload_ui_texture() {
        if (!wshm_data) return;
        glBindTexture(GL_TEXTURE_2D, tex_ui);
        if (!ui_tex_allocated || ui_tex_w != w || ui_tex_h != h) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, wshm_data);
            ui_tex_allocated = true;
            ui_tex_w = w;
            ui_tex_h = h;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, wshm_data);
        }
    }

    void draw_ui_overlay(bool upload_ui) {
        if (upload_ui) upload_ui_texture();
        const float verts[] = {
            -1.0f,  1.0f, 0.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 0.0f,
            -1.0f, -1.0f, 0.0f, 1.0f,
             1.0f, -1.0f, 1.0f, 1.0f,
        };
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(prog_ui);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex_ui);
        glUniform1i(ui_tex, 0);
        glEnableVertexAttribArray((GLuint)ui_pos);
        glEnableVertexAttribArray((GLuint)ui_uv);
        glVertexAttribPointer((GLuint)ui_pos, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts);
        glVertexAttribPointer((GLuint)ui_uv,  2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray((GLuint)ui_pos);
        glDisableVertexAttribArray((GLuint)ui_uv);
        glDisable(GL_BLEND);
    }

    bool present_egl_camera(int slot_idx, const void *handle, int buf_w, int buf_h,
                            uint32_t buf_stride, int fmt, uint64_t usage, int cam_idx,
                            double zoom, int dst_x, int dst_y, int dst_w, int dst_h, bool upload_ui) {
        if (!use_egl || !handle || slot_idx < 0 || slot_idx >= 4) return false;
        if (cam_handles[slot_idx] != handle) {
            if (cam_imgs[slot_idx] != EGL_NO_IMAGE_KHR) {
                pDestroyImage(edpy, cam_imgs[slot_idx]);
                cam_imgs[slot_idx] = EGL_NO_IMAGE_KHR;
            }
            ANativeWindowBuffer &anwb = cam_anwb[slot_idx];
            memset(&anwb, 0, sizeof(anwb));
            anwb.common.magic = ANDROID_NATIVE_BUFFER_MAGIC;
            anwb.common.version = sizeof(ANativeWindowBuffer);
            anwb.common.incRef = noop_anwb_ref;
            anwb.common.decRef = noop_anwb_ref;
            anwb.width = buf_w;
            anwb.height = buf_h;
            anwb.stride = (int)buf_stride;
            anwb.format = fmt;
            anwb.usage = (int)usage;
            anwb.handle = (buffer_handle_t)handle;
            cam_imgs[slot_idx] = pCreateImage(edpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                              (EGLClientBuffer)&anwb, nullptr);
            if (cam_imgs[slot_idx] == EGL_NO_IMAGE_KHR) return false;
            cam_handles[slot_idx] = handle;
        }

        glViewport(0, 0, w, h);
        glClearColor(0.04f, 0.04f, 0.05f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        float x0 = 2.0f * dst_x / w - 1.0f;
        float x1 = 2.0f * (dst_x + dst_w) / w - 1.0f;
        float y0 = 1.0f - 2.0f * dst_y / h;
        float y1 = 1.0f - 2.0f * (dst_y + dst_h) / h;

        float z = (zoom > 1.0) ? (float)zoom : 1.0f;
        auto zuv = [z](float c) -> float { return 0.5f + (c - 0.5f) / z; };

        float u_tl, v_tl, u_tr, v_tr, u_bl, v_bl, u_br, v_br;
        if (cam_idx == 0) {
            u_tl = zuv(0.0f); v_tl = zuv(1.0f);
            u_tr = zuv(0.0f); v_tr = zuv(0.0f);
            u_bl = zuv(1.0f); v_bl = zuv(1.0f);
            u_br = zuv(1.0f); v_br = zuv(0.0f);
        } else {
            u_tl = zuv(1.0f); v_tl = zuv(0.0f);
            u_tr = zuv(1.0f); v_tr = zuv(1.0f);
            u_bl = zuv(0.0f); v_bl = zuv(0.0f);
            u_br = zuv(0.0f); v_br = zuv(1.0f);
        }

        const float verts[] = {
            x0, y0, u_tl, v_tl,
            x1, y0, u_tr, v_tr,
            x0, y1, u_bl, v_bl,
            x1, y1, u_br, v_br,
        };
        glUseProgram(prog_ext);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex_ext);
        pImageTarget(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)cam_imgs[slot_idx]);
        glUniform1i(ext_tex, 0);
        glEnableVertexAttribArray((GLuint)ext_pos);
        glEnableVertexAttribArray((GLuint)ext_uv);
        glVertexAttribPointer((GLuint)ext_pos, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts);
        glVertexAttribPointer((GLuint)ext_uv,  2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray((GLuint)ext_pos);
        glDisableVertexAttribArray((GLuint)ext_uv);

        draw_ui_overlay(upload_ui);
        eglSwapBuffers(edpy, esurf);
        return true;
    }

    static void xdg_wm_ping(void *, xdg_wm_base *b, uint32_t serial) {
        xdg_wm_base_pong(b, serial);
    }
    static void xdg_surf_cfg(void *data, xdg_surface *s, uint32_t serial) {
        auto *b = (DisplayBackend *)data;
        xdg_surface_ack_configure(s, serial);
        b->wconfigured = true;
    }
    static void xdg_top_cfg(void *data, xdg_toplevel *, int32_t width, int32_t height, wl_array *) {
        auto *b = (DisplayBackend *)data;
        if (width > 100 && height > 100 && (width != b->w || height != b->h)) {
            UiEvent ev;
            ev.type = UiEvent::RESIZE;
            ev.w = width;
            ev.h = height;
            b->pending.push_back(ev);
        }
    }
    static void xdg_top_close(void *data, xdg_toplevel *) {
        auto *b = (DisplayBackend *)data;
        UiEvent ev;
        ev.type = UiEvent::QUIT;
        b->pending.push_back(ev);
    }
    static void xdg_top_bounds(void *, xdg_toplevel *, int32_t, int32_t) {}
    static void xdg_top_caps(void *, xdg_toplevel *, wl_array *) {}
    static void ptr_enter(void *, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t, wl_fixed_t) {}
    static void ptr_leave(void *, wl_pointer *, uint32_t, wl_surface *) {}
    static void ptr_motion(void *data, wl_pointer *, uint32_t, wl_fixed_t sx, wl_fixed_t sy) {
        auto *b = (DisplayBackend *)data;
        b->ptr_x = wl_fixed_to_int(sx);
        b->ptr_y = wl_fixed_to_int(sy);
    }
    static void ptr_button(void *data, wl_pointer *, uint32_t, uint32_t, uint32_t btn, uint32_t state) {
        auto *b = (DisplayBackend *)data;
        if (btn == 0x110 && state == WL_POINTER_BUTTON_STATE_PRESSED) {
            UiEvent ev;
            ev.type = UiEvent::TAP;
            ev.x = b->ptr_x;
            ev.y = b->ptr_y;
            b->pending.push_back(ev);
        }
    }
    static void ptr_axis(void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {}
    static void ptr_frame(void *, wl_pointer *) {}
    static void ptr_axis_source(void *, wl_pointer *, uint32_t) {}
    static void ptr_axis_stop(void *, wl_pointer *, uint32_t, uint32_t) {}
    static void ptr_axis_discrete(void *, wl_pointer *, uint32_t, int32_t) {}
    static void touch_down(void *data, wl_touch *, uint32_t, uint32_t, wl_surface *, int32_t id, wl_fixed_t x, wl_fixed_t y) {
        auto *b = (DisplayBackend *)data;
        if (id == 0) {
            b->touch_x = wl_fixed_to_int(x);
            b->touch_y = wl_fixed_to_int(y);
            UiEvent ev;
            ev.type = UiEvent::TAP;
            ev.x = b->touch_x;
            ev.y = b->touch_y;
            b->pending.push_back(ev);
        }
    }
    static void touch_up(void *, wl_touch *, uint32_t, uint32_t, int32_t) {}
    static void touch_motion(void *, wl_touch *, uint32_t, int32_t, wl_fixed_t, wl_fixed_t) {}
    static void touch_frame(void *, wl_touch *) {}
    static void touch_cancel(void *, wl_touch *) {}
    static void touch_shape(void *, wl_touch *, int32_t, wl_fixed_t, wl_fixed_t) {}
    static void touch_orientation(void *, wl_touch *, int32_t, wl_fixed_t) {}
    static void kbd_keymap(void *, wl_keyboard *, uint32_t, int32_t fd, uint32_t) { close(fd); }
    static void kbd_enter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}
    static void kbd_leave(void *, wl_keyboard *, uint32_t, wl_surface *) {}
    static void kbd_key(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
        auto *b = (DisplayBackend *)data;
        UiEvent ev;
        ev.type = UiEvent::KEY;
        switch (key) {
            case 1: case 16: ev.key = APP_KEY_ESC; break;       /* KEY_ESC, KEY_Q */
            case 57: case 28: ev.key = APP_KEY_SPACE; break;    /* KEY_SPACE, KEY_ENTER */
            case 105: ev.key = APP_KEY_LEFT; break;             /* KEY_LEFT */
            case 106: ev.key = APP_KEY_RIGHT; break;            /* KEY_RIGHT */
            case 46: ev.key = APP_KEY_C; break;                 /* KEY_C */
            case 34: ev.key = APP_KEY_G; break;                 /* KEY_G */
            case 33: ev.key = APP_KEY_F; break;                 /* KEY_F */
            case 13: case 78: ev.key = APP_KEY_PLUS; break;     /* KEY_EQUAL, KEY_KPPLUS */
            case 12: case 74: ev.key = APP_KEY_MINUS; break;    /* KEY_MINUS, KEY_KPMINUS */
            default: return;
        }
        b->pending.push_back(ev);
    }
    static void kbd_modifiers(void *, wl_keyboard *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
    static void kbd_repeat(void *, wl_keyboard *, int32_t, int32_t) {}

    static void seat_caps(void *data, wl_seat *seat, uint32_t caps) {
        auto *b = (DisplayBackend *)data;
        static const wl_pointer_listener pl = { ptr_enter, ptr_leave, ptr_motion, ptr_button, ptr_axis, ptr_frame, ptr_axis_source, ptr_axis_stop, ptr_axis_discrete };
        static const wl_touch_listener tl = { touch_down, touch_up, touch_motion, touch_frame, touch_cancel, touch_shape, touch_orientation };
        static const wl_keyboard_listener kl = { kbd_keymap, kbd_enter, kbd_leave, kbd_key, kbd_modifiers, kbd_repeat };
        if ((caps & WL_SEAT_CAPABILITY_POINTER) && !b->wptr) {
            b->wptr = wl_seat_get_pointer(seat);
            wl_pointer_add_listener(b->wptr, &pl, b);
        }
        if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !b->wtouch) {
            b->wtouch = wl_seat_get_touch(seat);
            wl_touch_add_listener(b->wtouch, &tl, b);
        }
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !b->wkbd) {
            b->wkbd = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(b->wkbd, &kl, b);
        }
    }
    static void seat_name(void *, wl_seat *, const char *) {}

    static void reg_global(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
        auto *b = (DisplayBackend *)data;
        static const xdg_wm_base_listener wml = { xdg_wm_ping };
        static const wl_seat_listener sl = { seat_caps, seat_name };
        if (strcmp(iface, wl_compositor_interface.name) == 0) {
            b->wcomp = (wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4u));
        } else if (strcmp(iface, wl_shm_interface.name) == 0) {
            b->wshm = (wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
        } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
            b->wm_base = (xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
            xdg_wm_base_add_listener(b->wm_base, &wml, b);
        } else if (strcmp(iface, wl_seat_interface.name) == 0) {
            b->wseat = (wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, std::min(ver, 5u));
            wl_seat_add_listener(b->wseat, &sl, b);
        }
    }
    static void reg_remove(void *, wl_registry *, uint32_t) {}

    bool alloc_buffer(int nw, int nh) {
        if (cr) { cairo_destroy(cr); cr = nullptr; }
        if (csurf) { cairo_surface_destroy(csurf); csurf = nullptr; }
        w = nw;
        h = nh;
        if (!use_wayland) {
            if (ximg) {
                XShmDetach(xdpy, &xshminfo);
                XSync(xdpy, False);
                shmdt(xshminfo.shmaddr);
                XDestroyImage(ximg);
                ximg = nullptr;
            }
            int screen = DefaultScreen(xdpy);
            ximg = XShmCreateImage(xdpy, DefaultVisual(xdpy, screen), DefaultDepth(xdpy, screen),
                                   ZPixmap, nullptr, &xshminfo, (unsigned)w, (unsigned)h);
            xshminfo.shmid = shmget(IPC_PRIVATE, (size_t)ximg->bytes_per_line * h, IPC_CREAT | 0666);
            xshminfo.shmaddr = ximg->data = (char *)shmat(xshminfo.shmid, nullptr, 0);
            xshminfo.readOnly = False;
            XShmAttach(xdpy, &xshminfo);
            XSync(xdpy, False);
            shmctl(xshminfo.shmid, IPC_RMID, nullptr);
            csurf = cairo_image_surface_create_for_data(
                (unsigned char *)ximg->data, CAIRO_FORMAT_RGB24, w, h, ximg->bytes_per_line);
            cr = cairo_create(csurf);
            return true;
        } else if (use_egl) {
            if (wshm_data) { free(wshm_data); wshm_data = nullptr; }
            wstride = w * 4;
            wshm_size = (size_t)wstride * (size_t)h;
            wshm_data = (uint8_t *)calloc(1, wshm_size);
            if (!wshm_data) return false;
            if (egl_win) wl_egl_window_resize(egl_win, w, h, 0, 0);
            ui_tex_allocated = false;
            csurf = cairo_image_surface_create_for_data(
                wshm_data, CAIRO_FORMAT_ARGB32, w, h, wstride);
            cr = cairo_create(csurf);
            return true;
        } else {
            if (wbuf) { wl_buffer_destroy(wbuf); wbuf = nullptr; }
            if (wshm_data) { munmap(wshm_data, wshm_size); wshm_data = nullptr; }
            wstride = w * 4;
            wshm_size = (size_t)wstride * (size_t)h;
            int fd = memfd_create("camera-app-shm", MFD_CLOEXEC);
            if (fd < 0 || ftruncate(fd, (off_t)wshm_size) < 0) {
                if (fd >= 0) close(fd);
                return false;
            }
            wshm_data = (uint8_t *)mmap(nullptr, wshm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (wshm_data == MAP_FAILED) { wshm_data = nullptr; close(fd); return false; }
            wl_shm_pool *pool = wl_shm_create_pool(wshm, fd, (int32_t)wshm_size);
            wbuf = wl_shm_pool_create_buffer(pool, 0, w, h, wstride, WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            csurf = cairo_image_surface_create_for_data(
                wshm_data, CAIRO_FORMAT_RGB24, w, h, wstride);
            cr = cairo_create(csurf);
            return true;
        }
    }

    bool init() {
        const char *disp = getenv("DISPLAY");
        const char *wdisp = getenv("WAYLAND_DISPLAY");
        if (wdisp && *wdisp && (!disp || !*disp)) {
            use_wayland = true;
        } else if (disp && *disp) {
            xdpy = XOpenDisplay(nullptr);
            if (!xdpy && wdisp && *wdisp) use_wayland = true;
        } else if (wdisp && *wdisp) {
            use_wayland = true;
        }

        if (!use_wayland) {
            if (!xdpy) {
                fprintf(stderr, "Cannot open X11 display.\n");
                return false;
            }
            int screen = DefaultScreen(xdpy);
            w = DisplayWidth(xdpy, screen);
            h = DisplayHeight(xdpy, screen);
            if (w <= 0) w = 720;
            if (h <= 0) h = 1540;
            xwin = XCreateSimpleWindow(xdpy, RootWindow(xdpy, screen), 0, 0,
                                       (unsigned)w, (unsigned)h, 0,
                                       BlackPixel(xdpy, screen), BlackPixel(xdpy, screen));
            XStoreName(xdpy, xwin, "Camera");
            XSelectInput(xdpy, xwin, ExposureMask | ButtonPressMask | KeyPressMask | StructureNotifyMask);
            XMapRaised(xdpy, xwin);
            x_wm_delete = XInternAtom(xdpy, "WM_DELETE_WINDOW", False);
            XSetWMProtocols(xdpy, xwin, &x_wm_delete, 1);
            xgc = XCreateGC(xdpy, xwin, 0, nullptr);
            return alloc_buffer(w, h);
        }

        wdpy = wl_display_connect(nullptr);
        if (!wdpy) {
            fprintf(stderr, "Cannot open Wayland display.\n");
            return false;
        }
        static const wl_registry_listener rl = { reg_global, reg_remove };
        wreg = wl_display_get_registry(wdpy);
        wl_registry_add_listener(wreg, &rl, this);
        wl_display_roundtrip(wdpy);
        if (!wcomp || !wshm || !wm_base) {
            fprintf(stderr, "Missing Wayland globals (compositor/shm/xdg_wm_base).\n");
            return false;
        }
        wsurf = wl_compositor_create_surface(wcomp);
        xs = xdg_wm_base_get_xdg_surface(wm_base, wsurf);
        static const xdg_surface_listener xsl = { xdg_surf_cfg };
        xdg_surface_add_listener(xs, &xsl, this);
        xt = xdg_surface_get_toplevel(xs);
        static const xdg_toplevel_listener xtl = { xdg_top_cfg, xdg_top_close, xdg_top_bounds, xdg_top_caps };
        xdg_toplevel_add_listener(xt, &xtl, this);
        xdg_toplevel_set_title(xt, "Camera");
        xdg_toplevel_set_app_id(xt, "camera-app");
        wl_surface_commit(wsurf);
        while (!wconfigured) wl_display_dispatch(wdpy);
        if (!pending.empty()) {
            for (const auto &ev : pending) {
                if (ev.type == UiEvent::RESIZE) { w = ev.w; h = ev.h; }
            }
            pending.clear();
        }
        if (w <= 100 || h <= 100) { w = 480; h = 1020; }
        init_egl();
        return alloc_buffer(w, h);
    }

    void poll_events(std::vector<UiEvent> &out) {
        out.clear();
        if (!use_wayland) {
            while (XPending(xdpy)) {
                XEvent ev;
                XNextEvent(xdpy, &ev);
                if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == x_wm_delete) {
                    out.push_back({UiEvent::QUIT, 0, 0, 0, 0, APP_KEY_NONE});
                } else if (ev.type == ConfigureNotify &&
                           (ev.xconfigure.width != w || ev.xconfigure.height != h) &&
                           ev.xconfigure.width > 100 && ev.xconfigure.height > 100) {
                    out.push_back({UiEvent::RESIZE, 0, 0, ev.xconfigure.width, ev.xconfigure.height, APP_KEY_NONE});
                } else if (ev.type == KeyPress) {
                    KeySym ks = XLookupKeysym(&ev.xkey, 0);
                    AppKey ak = APP_KEY_NONE;
                    if (ks == XK_Escape || ks == XK_q || ks == XK_Q) ak = APP_KEY_ESC;
                    else if (ks == XK_space || ks == XK_Return) ak = APP_KEY_SPACE;
                    else if (ks == XK_Left) ak = APP_KEY_LEFT;
                    else if (ks == XK_Right) ak = APP_KEY_RIGHT;
                    else if (ks == XK_c || ks == XK_C) ak = APP_KEY_C;
                    else if (ks == XK_g || ks == XK_G) ak = APP_KEY_G;
                    else if (ks == XK_f || ks == XK_F) ak = APP_KEY_F;
                    else if (ks == XK_plus || ks == XK_equal) ak = APP_KEY_PLUS;
                    else if (ks == XK_minus) ak = APP_KEY_MINUS;
                    if (ak != APP_KEY_NONE) out.push_back({UiEvent::KEY, 0, 0, 0, 0, ak});
                } else if (ev.type == ButtonPress && ev.xbutton.button == Button1) {
                    out.push_back({UiEvent::TAP, ev.xbutton.x, ev.xbutton.y, 0, 0, APP_KEY_NONE});
                }
            }
            return;
        }
        wl_display_dispatch_pending(wdpy);
        wl_display_flush(wdpy);
        struct pollfd pfd = { wl_display_get_fd(wdpy), POLLIN, 0 };
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
            wl_display_dispatch(wdpy);
        }
        out.swap(pending);
    }

    void present(int x, int y, int pw, int ph) {
        if (!use_wayland) {
            XShmPutImage(xdpy, xwin, xgc, ximg, x, y, x, y, (unsigned)pw, (unsigned)ph, False);
            XFlush(xdpy);
            return;
        }
        if (use_egl) {
            glViewport(0, 0, w, h);
            glClearColor(0.04f, 0.04f, 0.05f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            draw_ui_overlay(true);
            eglSwapBuffers(edpy, esurf);
            return;
        }
        wl_surface_attach(wsurf, wbuf, 0, 0);
        wl_surface_damage_buffer(wsurf, x, y, pw, ph);
        wl_surface_commit(wsurf);
        wl_display_flush(wdpy);
    }

    void destroy() {
        if (cr) { cairo_destroy(cr); cr = nullptr; }
        if (csurf) { cairo_surface_destroy(csurf); csurf = nullptr; }
        if (!use_wayland) {
            if (ximg) {
                XShmDetach(xdpy, &xshminfo);
                shmdt(xshminfo.shmaddr);
                XDestroyImage(ximg);
            }
            if (xgc) XFreeGC(xdpy, xgc);
            if (xwin) XDestroyWindow(xdpy, xwin);
            if (xdpy) XCloseDisplay(xdpy);
        } else {
            if (use_egl) {
                invalidate_cam_images();
                if (tex_ext) glDeleteTextures(1, &tex_ext);
                if (tex_ui) glDeleteTextures(1, &tex_ui);
                if (prog_ext) glDeleteProgram(prog_ext);
                if (prog_ui) glDeleteProgram(prog_ui);
                if (edpy != EGL_NO_DISPLAY) {
                    eglMakeCurrent(edpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
                    if (esurf != EGL_NO_SURFACE) eglDestroySurface(edpy, esurf);
                    if (ectx != EGL_NO_CONTEXT) eglDestroyContext(edpy, ectx);
                    eglTerminate(edpy);
                }
                if (egl_win) wl_egl_window_destroy(egl_win);
                if (wshm_data) { free(wshm_data); wshm_data = nullptr; }
            }
            if (wbuf) wl_buffer_destroy(wbuf);
            if (wshm_data) munmap(wshm_data, wshm_size);
            if (xt) xdg_toplevel_destroy(xt);
            if (xs) xdg_surface_destroy(xs);
            if (wsurf) wl_surface_destroy(wsurf);
            if (wptr) wl_pointer_destroy(wptr);
            if (wtouch) wl_touch_destroy(wtouch);
            if (wkbd) wl_keyboard_destroy(wkbd);
            if (wseat) wl_seat_destroy(wseat);
            if (wm_base) xdg_wm_base_destroy(wm_base);
            if (wshm) wl_shm_destroy(wshm);
            if (wcomp) wl_compositor_destroy(wcomp);
            if (wreg) wl_registry_destroy(wreg);
            if (wdpy) wl_display_disconnect(wdpy);
        }
    }
};

/* ── Main UI + Display Loop ─────────────────────────────────────────────── */

int main() {
    if (!init_hidl_globals()) {
        fprintf(stderr, "Failed to initialize Android camera HIDL.\n");
        return 1;
    }

    DisplayBackend ui;
    if (!ui.init()) return 1;
    int &win_w = ui.w;
    int &win_h = ui.h;
    cairo_surface_t *&csurf = ui.csurf;
    cairo_t *&cr = ui.cr;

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
    bool video_mode = false;
    VideoRecorder vrec;

    double zoom_factor = 1.0;
    int focus_x = 0, focus_y = 0, focus_frames = 0;
    int af_trigger_pending = 0;
    int af_relock_frames = 0;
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

    std::vector<UiEvent> events;
    while (running) {
        bool do_capture = false;
        bool do_flip = false;

        ui.poll_events(events);
        for (const auto &ev : events) {
            if (ev.type == UiEvent::QUIT) {
                running = false;
            } else if (ev.type == UiEvent::RESIZE) {
                ui_dirty = true;
                ui.alloc_buffer(ev.w, ev.h);
            } else if (ev.type == UiEvent::KEY) {
                ui_dirty = true;
                AppKey ak = ev.key;
                if (viewing_photo) {
                    if (ak == APP_KEY_ESC) viewing_photo = false;
                    else if (ak == APP_KEY_LEFT) load_gallery_item(gallery_idx - 1);
                    else if (ak == APP_KEY_RIGHT) load_gallery_item(gallery_idx + 1);
                } else {
                    if (ak == APP_KEY_ESC) running = false;
                    else if (ak == APP_KEY_SPACE) {
                        if (timer_sec > 0 && timer_rem == 0) {
                            timer_rem = timer_sec;
                            timer_last_tick = time(nullptr);
                        } else {
                            do_capture = true;
                        }
                    } else if (ak == APP_KEY_C) do_flip = true;
                    else if (ak == APP_KEY_G) show_grid = !show_grid;
                    else if (ak == APP_KEY_F) {
                        if (cur_cam == 0) {
                            flash_mode = (flash_mode + 1) % 3;
                            set_torch_led(flash_mode == 2);
                            const char *fn[3] = {"Flash: Off", "Flash: On Shot", "Flash: Torch"};
                            toast_msg = fn[flash_mode];
                            toast_frames = 25;
                        }
                    } else if (ak == APP_KEY_PLUS) {
                        zoom_factor = std::min(6.0, zoom_factor + 0.5);
                    } else if (ak == APP_KEY_MINUS) {
                        zoom_factor = std::max(1.0, zoom_factor - 0.5);
                    }
                }
            } else if (ev.type == UiEvent::TAP) {
                ui_dirty = true;
                int bx = ev.x, by = ev.y;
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
                    int cy = bar_y + bar_h / 2 + 12;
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
                        } else if (!vrec.active) {
                            hd_mode = !hd_mode;
                            ui.invalidate_cam_images();
                            cam.open(cur_cam, hd_mode ? 1280 : 640, hd_mode ? 720 : 480);
                            apply_all_settings();
                            toast_msg = hd_mode ? "Resolution: HD 720p" : "Resolution: VGA 480p";
                            toast_frames = 25;
                        }
                    // Mode toggle pill (PHOTO | VIDEO) at top of bottom bar
                    } else if (!vrec.active && by >= bar_y + 4 && by <= bar_y + 46 && bx >= win_w / 2 - 100 && bx <= win_w / 2 + 100) {
                        video_mode = !video_mode;
                        toast_msg = video_mode ? "Mode: Video" : "Mode: Photo";
                        toast_frames = 20;
                    // Zoom pills just above bottom bar
                    } else if (by >= bar_y - 60 && by < bar_y) {
                        int z_x0 = win_w / 2 - 120;
                        if (bx >= z_x0 && bx < z_x0 + 80) zoom_factor = 1.0;
                        else if (bx >= z_x0 + 80 && bx < z_x0 + 160) zoom_factor = 2.0;
                        else if (bx >= z_x0 + 160 && bx < z_x0 + 240) zoom_factor = 4.0;
                    } else if (!vrec.active && std::hypot(bx - cx_thumb, by - cy) <= 55) {
                        gallery_files = list_photos();
                        if (!gallery_files.empty()) {
                            load_gallery_item(0);
                            viewing_photo = true;
                        }
                    } else if (std::hypot(bx - cx_shutter, by - cy) <= 72) {
                        if (video_mode) {
                            if (vrec.active) {
                                std::string saved = vrec.short_name;
                                vrec.stop();
                                toast_msg = "Saved " + saved;
                                toast_frames = 45;
                            } else {
                                uint32_t rw = cam.height, rh = cam.width;
                                if (zoom_factor > 1.01) {
                                    rw = (uint32_t)(rw / zoom_factor) & ~1u;
                                    rh = (uint32_t)(rh / zoom_factor) & ~1u;
                                }
                                if (vrec.start(rw, rh)) {
                                    toast_msg = "Recording Video...";
                                    toast_frames = 25;
                                } else {
                                    toast_msg = "Video Record Failed";
                                    toast_frames = 35;
                                }
                            }
                        } else if (timer_sec > 0 && timer_rem == 0) {
                            timer_rem = timer_sec;
                            timer_last_tick = time(nullptr);
                        } else {
                            do_capture = true;
                        }
                    } else if (!vrec.active && std::hypot(bx - cx_flip, by - cy) <= 60) {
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

            ui.present(0, 0, win_w, win_h);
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
                vrec.stop();
    set_torch_led(false);
            }
            cur_cam = 1 - cur_cam;
            zoom_factor = 1.0;
            ui.invalidate_cam_images();
            cam.open(cur_cam, hd_mode ? 1280 : 640, hd_mode ? 720 : 480);
            apply_all_settings();
            toast_msg = (cur_cam == 0) ? "Rear Camera" : "Front Camera";
            toast_frames = 25;
        }

        if (af_trigger_pending == 1) {
            set_meta_u8(0x10007, 1); // AF_MODE_AUTO for active tap-to-focus scan
            set_meta_u8(0x10009, 1); // AF_TRIGGER_START
            af_trigger_pending = 2;
            af_relock_frames = 90;
        } else if (af_trigger_pending == 2) {
            set_meta_u8(0x10009, 0); // AF_TRIGGER_IDLE
            af_trigger_pending = 0;
        } else if (af_trigger_pending == 3) {
            set_meta_u8(0x10009, 0); // AF_TRIGGER_IDLE
            af_trigger_pending = 0;
        } else if (af_relock_frames > 0) {
            af_relock_frames--;
            if (af_relock_frames == 0 && cur_cam == 0) {
                int32_t reset_reg[5] = {0, 0, 0, 0, 0};
                set_meta_i32_5(0x10008, reset_reg); // reset AF_REGIONS
                set_meta_i32_5(0x10004, reset_reg); // reset AE_REGIONS
                set_meta_u8(0x10009, 2); // AF_TRIGGER_CANCEL
                set_meta_u8(0x10007, 4); // resume CONTINUOUS_PICTURE
                af_trigger_pending = 3;
            }
        }

        int slot_idx = cam.active ? cam.wait_frame_index() : -1;
        bool need_cpu_bgra = (!ui.use_egl || vrec.active || do_capture);
        if (slot_idx >= 0 && (!need_cpu_bgra || cam.lock_and_convert_bgra(slot_idx, frame_bgra))) {
            const uint32_t fw = cam.height; // 480
            const uint32_t fh = cam.width;  // 640

            // Apply centered digital zoom crop if zoom_factor > 1.0
            std::vector<uint8_t> zoomed_bgra;
            const uint8_t *disp_ptr = frame_bgra.data();
            uint32_t disp_w = fw, disp_h = fh;
            if (zoom_factor > 1.01) {
                disp_w = (uint32_t)(fw / zoom_factor) & ~1u;
                disp_h = (uint32_t)(fh / zoom_factor) & ~1u;
                if (need_cpu_bgra) {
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
            }

            if (vrec.active) {
                vrec.push_frame(disp_ptr, disp_w, disp_h);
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
                    vrec.stop();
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
            bool redraw_bars = ui_dirty || vrec.active || toast_frames > 0 || flash_frames > 0 || focus_frames > 0 || timer_rem > 0;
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

            if (ui.use_egl) {
                if (redraw_bars || show_grid || timer_rem > 0 || flash_frames > 0 || focus_frames > 0) {
                    cairo_save(cr);
                    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
                    cairo_rectangle(cr, dst_x, dst_y, dst_w, dst_h);
                    cairo_fill(cr);
                    cairo_restore(cr);
                }
            } else {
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
            }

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
                if (ui.use_egl) {
                    bool overlay_dirty = (show_grid || timer_rem > 0 || flash_frames > 0 || focus_frames > 0);
                    ui.present_egl_camera(slot_idx, cam.handles[slot_idx], (int)cam.width, (int)cam.height,
                                          cam.stride, g_hal_fmt, g_hal_usage, cam.cam_idx, zoom_factor,
                                          dst_x, dst_y, dst_w, dst_h, overlay_dirty);
                } else {
                    ui.present(dst_x, dst_y, dst_w, dst_h);
                }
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

            // Recording indicator badge
            if (vrec.active) {
                int sec = (int)(time(nullptr) - vrec.start_time);
                char rbuf[32];
                snprintf(rbuf, sizeof(rbuf), "REC %02d:%02d", sec / 60, sec % 60);
                cairo_set_source_rgba(cr, 0.75, 0.1, 0.1, 0.9);
                cairo_rectangle(cr, 18, top_h + sub_h + 14, 148, 36);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
                cairo_set_font_size(cr, 18);
                cairo_move_to(cr, 34, top_h + sub_h + 38);
                cairo_show_text(cr, rbuf);
            }

            // Bottom control bar
            int bar_y = win_h - bar_h;
            cairo_set_source_rgba(cr, 0.05, 0.05, 0.06, 0.95);
            cairo_rectangle(cr, 0, bar_y, win_w, bar_h);
            cairo_fill(cr);

            // Mode toggle pill (PHOTO | VIDEO)
            {
                int mx = win_w / 2 - 90, my = bar_y + 8;
                cairo_set_source_rgba(cr, 0.14, 0.14, 0.17, 0.95);
                cairo_rectangle(cr, mx, my, 180, 30);
                cairo_fill(cr);
                cairo_set_font_size(cr, 15);
                cairo_set_source_rgb(cr, !video_mode ? 1.0 : 0.55, !video_mode ? 0.85 : 0.55, !video_mode ? 0.2 : 0.6);
                cairo_move_to(cr, mx + 18, my + 21);
                cairo_show_text(cr, "PHOTO");
                cairo_set_source_rgb(cr, video_mode ? 1.0 : 0.55, video_mode ? 0.25 : 0.55, video_mode ? 0.25 : 0.6);
                cairo_move_to(cr, mx + 106, my + 21);
                cairo_show_text(cr, "VIDEO");
            }

            int cy = bar_y + bar_h / 2 + 12;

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

            // Center: Android-style Shutter / Video Record button
            int cx_shutter = win_w / 2;
            cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
            cairo_set_line_width(cr, 5.0);
            cairo_arc(cr, cx_shutter, cy, 56, 0, 2 * M_PI);
            cairo_stroke(cr);
            if (video_mode) {
                cairo_set_source_rgb(cr, 0.92, 0.16, 0.16);
                if (vrec.active) {
                    cairo_rectangle(cr, cx_shutter - 22, cy - 22, 44, 44);
                    cairo_fill(cr);
                } else {
                    cairo_arc(cr, cx_shutter, cy, 46, 0, 2 * M_PI);
                    cairo_fill(cr);
                }
            } else {
                cairo_set_source_rgb(cr, flash_frames > 0 ? 0.7 : 0.96, flash_frames > 0 ? 0.7 : 0.96, flash_frames > 0 ? 0.7 : 0.98);
                cairo_arc(cr, cx_shutter, cy, 46, 0, 2 * M_PI);
                cairo_fill(cr);
            }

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

            if (ui.use_egl) {
                ui.present_egl_camera(slot_idx, cam.handles[slot_idx], (int)cam.width, (int)cam.height,
                                      cam.stride, g_hal_fmt, g_hal_usage, cam.cam_idx, zoom_factor,
                                      dst_x, dst_y, dst_w, dst_h, true);
            } else {
                ui.present(0, 0, win_w, win_h);
            }
        } else {
            usleep(30000);
        }
    }

    vrec.stop();
    set_torch_led(false);
    pinch.close_ts();
    cam.close();
    ui.destroy();
    return 0;
}
