#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

extern "C" {
void hybris_gralloc_initialize(int framebuffer);
int hybris_gralloc_allocate(int width, int height, int format, int usage, const void **handle, uint32_t *stride);
int hybris_gralloc_lock(const void *handle, int usage, int l, int t, int w, int h, void **vaddr);
int hybris_gralloc_unlock(const void *handle);
int hybris_gralloc_release(const void *handle, int was_allocated);
}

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

static void (*g_refbase_ctor)(void *) = nullptr;
static void (*g_incStrong)(void *, const void *) = nullptr;

struct FakeCallback {
    void **vptr;
    uint8_t pad[0x38];
    uint8_t refbase[0x20];
};

static std::atomic<int> g_got_notify{0};
static std::atomic<int> g_got_result{0};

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
    static hidl_string desc{"android.hardware.camera.device@3.2::ICameraDeviceCallback", 57, false};
    invoke_stdfunc_1arg(fn_ptr, &desc);
    ReturnBase r{};
    return r;
}

static ReturnBase cb_processCaptureResult(void *, const hidl_vec<uint8_t> *) {
    g_got_result.fetch_add(1);
    ReturnBase r{};
    return r;
}

static ReturnBase cb_notify(void *, const hidl_vec<uint8_t> *) {
    g_got_notify.fetch_add(1);
    ReturnBase r{};
    return r;
}

static void *cb_vtable_raw[24] = {};
static FakeCallback g_cb;

static void *g_dev = nullptr;
static void *g_session = nullptr;
static uint8_t *g_settings_buf = nullptr;
static uint32_t g_settings_len = 0;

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
        g_settings_buf = new uint8_t[tmpl->mSize];
        memcpy(g_settings_buf, tmpl->mBuffer, tmpl->mSize);
        g_settings_len = tmpl->mSize;
    }
}

static uint32_t g_cfg_status = 999;
static int32_t g_hal_fmt = 0x23;
static uint64_t g_hal_usage = 0x20033;
static void cb_cfg_streams(void *, uint32_t *status, const hidl_vec<HalStream3_4> *hal_cfg) {
    g_cfg_status = status ? *status : 999u;
    if (hal_cfg && hal_cfg->mBuffer && hal_cfg->mSize > 0) {
        const auto &hs = hal_cfg->mBuffer[0];
        g_hal_fmt = hs.overrideFormat;
        g_hal_usage = hs.producerUsage | hs.consumerUsage | 3;
    }
}

static void cb_process_req(void *, uint32_t *status, uint32_t *numProcessed) {
    printf("processCaptureRequest: status=%u numProcessed=%u\n",
           status ? *status : 999u, numProcessed ? *numProcessed : 0u);
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *cam_idx = "0";
    const char *out_pgm = nullptr;
    uint32_t width = 640, height = 480;

    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "--camera") == 0) && i + 1 < argc) {
            cam_idx = argv[++i];
        } else if ((strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--output") == 0) && i + 1 < argc) {
            out_pgm = argv[++i];
        } else if ((strcmp(argv[i], "-w") == 0 || strcmp(argv[i], "--width") == 0) && i + 1 < argc) {
            width = (uint32_t)atoi(argv[++i]);
        } else if ((strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--height") == 0) && i + 1 < argc) {
            height = (uint32_t)atoi(argv[++i]);
        }
    }

    void *hyb = dlopen("libhybris-common.so.1", RTLD_LAZY);
    if (!hyb) { fprintf(stderr, "dlopen libhybris-common failed\n"); return 1; }
    auto android_dlopen = (void *(*)(const char *, int))dlsym(hyb, "android_dlopen");
    auto android_dlsym = (void *(*)(void *, const char *))dlsym(hyb, "android_dlsym");

    android_dlopen("/system/lib64/libc++.so", RTLD_NOW);
    void *utils_mod = android_dlopen("/system/lib64/libutils.so", RTLD_NOW);
    android_dlopen("/system/lib64/libcutils.so", RTLD_NOW);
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

    auto getService = (void *)android_dlsym(
        prov_mod, "_ZN7android8hardware6camera8provider4V2_415ICameraProvider10getServiceERKNSt3__112basic_stringIcNS5_11char_traitsIcEENS5_9allocatorIcEEEEb");
    auto getDevV3 = (void *)android_dlsym(
        prov_mod, "_ZN7android8hardware6camera8provider4V2_418BpHwCameraProvider29getCameraDeviceInterface_V3_xERKNS0_11hidl_stringENSt3__18functionIFvNS1_6common4V1_06StatusERKNS_2spINS1_6device4V3_213ICameraDeviceEEEEEE");
    auto devOpen = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_216BpHwCameraDevice4openERKNS_2spINS3_21ICameraDeviceCallbackEEENSt3__18functionIFvNS1_6common4V1_06StatusERKNS5_INS3_20ICameraDeviceSessionEEEEEE");
    auto constructDefault = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession31constructDefaultRequestSettingsENS3_15RequestTemplateENSt3__18functionIFvNS1_6common4V1_06StatusERKNS0_8hidl_vecIhEEEEE");
    auto configStreams35 = (void *)android_dlsym(
        dev35_mod, "_ZN7android8hardware6camera6device4V3_523BpHwCameraDeviceSession20configureStreams_3_5ERKNS3_19StreamConfigurationENSt3__18functionIFvNS1_6common4V1_06StatusERKNS2_4V3_422HalStreamConfigurationEEEE");
    auto castSess35 = (void *)android_dlsym(
        dev35_mod, "_ZN7android8hardware6camera6device4V3_520ICameraDeviceSession8castFromERKNS_2spINS2_4V3_220ICameraDeviceSessionEEEb");
    auto processReq = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession21processCaptureRequestERKNS0_8hidl_vecINS3_14CaptureRequestEEERKNS5_INS3_11BufferCacheEEENSt3__18functionIFvNS1_6common4V1_06StatusEjEEE");
    auto sessClose = (void *)android_dlsym(
        dev_mod, "_ZN7android8hardware6camera6device4V3_223BpHwCameraDeviceSession5closeEv");

    cb_vtable_raw[0] = (void *)(intptr_t)0x40;
    for (int i = 3; i < 24; i++) cb_vtable_raw[i] = (void *)cb_ret_false;
    cb_vtable_raw[3 + 1] = (void *)cb_interfaceChain;
    cb_vtable_raw[3 + 3] = (void *)cb_interfaceDescriptor;
    cb_vtable_raw[3 + 11] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 12] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 13] = (void *)cb_processCaptureResult;
    cb_vtable_raw[3 + 14] = (void *)cb_notify;
    cb_vtable_raw[3 + 15] = (void *)cb_processCaptureResult;
    memset(&g_cb, 0, sizeof(g_cb));
    g_cb.vptr = &cb_vtable_raw[3];
    g_refbase_ctor(g_cb.refbase);

    static uint8_t sso_str[24] = {0};
    sso_str[0] = 20;
    memcpy(&sso_str[1], "internal/0", 11);

    void *prov_ptr = nullptr;
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, #0\n" "blr %2\n"
        : : "r"(&prov_ptr), "r"(sso_str), "r"(getService) : "x0", "x1", "x8", "memory", "cc");
    if (!prov_ptr) { fprintf(stderr, "ICameraProvider::getService failed\n"); return 1; }

    static void *vt1[8], *vt2[8], *vt3[8], *vt4[8], *vt5[8];
    static FakeFunc fn1, fn2, fn3, fn4, fn5;
    static char cam_name_buf[32];
    snprintf(cam_name_buf, sizeof(cam_name_buf), "device@3.5/internal/%s", cam_idx);
    static hidl_string cam_name{cam_name_buf, (uint32_t)strlen(cam_name_buf), false};

    init_fn(&fn1, vt1, (void *)cb_get_dev);
    ReturnBase ret{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
        : : "r"(&ret), "r"(prov_ptr), "r"(&cam_name), "r"(&fn1), "r"(getDevV3) : "x0", "x1", "x2", "x8", "memory", "cc");
    if (!g_dev) { fprintf(stderr, "getCameraDeviceInterface_V3_x(%s) failed\n", cam_name_buf); return 1; }

    void *cb_sp = &g_cb;
    init_fn(&fn2, vt2, (void *)cb_open);
    ReturnBase ret2{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
        : : "r"(&ret2), "r"(g_dev), "r"(&cb_sp), "r"(&fn2), "r"(devOpen) : "x0", "x1", "x2", "x8", "memory", "cc");
    if (!g_session) { fprintf(stderr, "ICameraDevice::open failed\n"); return 1; }

    init_fn(&fn3, vt3, (void *)cb_default_req);
    ReturnBase ret3{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, #1\n" "mov x2, %2\n" "blr %3\n"
        : : "r"(&ret3), "r"(g_session), "r"(&fn3), "r"(constructDefault) : "x0", "x1", "x2", "x8", "memory", "cc");

    struct ReturnSp { uint8_t base[0x28]; void *val; } sess35_ret{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, #0\n" "blr %2\n"
        : : "r"(&sess35_ret), "r"(&g_session), "r"(castSess35) : "x0", "x1", "x8", "memory", "cc");
    void *sess35 = sess35_ret.val;
    if (!sess35) {
        fprintf(stderr, "ICameraDeviceSession@3.5::castFrom failed\n");
        ReturnBase rc{};
        __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n" : : "r"(&rc), "r"(g_session), "r"(sessClose) : "x0", "x8", "memory", "cc");
        return 1;
    }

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
    g_cfg_status = 999;
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "blr %4\n"
        : : "r"(&ret4), "r"(sess35), "r"(&cfg35), "r"(&fn4), "r"(configStreams35) : "x0", "x1", "x2", "x8", "memory", "cc");
    if (g_cfg_status != 0) {
        fprintf(stderr, "configureStreams_3_5 failed: status=%u\n", g_cfg_status);
        ReturnBase rc{};
        __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n" : : "r"(&rc), "r"(g_session), "r"(sessClose) : "x0", "x8", "memory", "cc");
        return 1;
    }

    hybris_gralloc_initialize(0);
    const void *handle = nullptr;
    uint32_t stride = 0;
    if (hybris_gralloc_allocate((int)width, (int)height, g_hal_fmt, (int)g_hal_usage, &handle, &stride) != 0 || !handle) {
        fprintf(stderr, "hybris_gralloc_allocate failed\n");
        ReturnBase rc{};
        __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n" : : "r"(&rc), "r"(g_session), "r"(sessClose) : "x0", "x8", "memory", "cc");
        return 1;
    }

    StreamBuffer out_buf{};
    out_buf.streamId = 0;
    out_buf.bufferId = 1;
    out_buf.buffer.mHandle = handle;
    out_buf.buffer.mOwnsHandle = false;

    CaptureRequest req{};
    req.frameNumber = 1;
    req.fmqSettingsSize = 0;
    req.settings.mBuffer = g_settings_buf;
    req.settings.mSize = g_settings_len;
    req.inputBuffer.streamId = -1;
    req.outputBuffers.mBuffer = &out_buf;
    req.outputBuffers.mSize = 1;

    hidl_vec<CaptureRequest> reqs{&req, 1, false};
    hidl_vec<uint8_t> caches{nullptr, 0, false};

    init_fn(&fn5, vt5, (void *)cb_process_req);
    ReturnBase ret5{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "mov x1, %2\n" "mov x2, %3\n" "mov x3, %4\n" "blr %5\n"
        : : "r"(&ret5), "r"(g_session), "r"(&reqs), "r"(&caches), "r"(&fn5), "r"(processReq) : "x0", "x1", "x2", "x3", "x8", "memory", "cc");

    for (int i = 0; i < 30 && g_got_notify.load() == 0; i++) {
        usleep(100000);
    }
    usleep(200000);

    void *vaddr = nullptr;
    if (hybris_gralloc_lock(handle, 3, 0, 0, (int)width, (int)height, &vaddr) == 0 && vaddr) {
        const uint8_t *p = (const uint8_t *)vaddr;
        uint32_t aligned_h = (height + 63u) & ~63u;
        const uint8_t *uv = p + stride * aligned_h;
        printf("Captured %ux%u (stride=%u) from %s, first 8 Y bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n",
               width, height, stride, cam_name_buf, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        if (out_pgm) {
            FILE *fp = fopen(out_pgm, "wb");
            if (fp) {
                size_t olen = strlen(out_pgm);
                bool is_pgm = (olen >= 4 && strcmp(out_pgm + olen - 4, ".pgm") == 0);
                if (is_pgm) {
                    fprintf(fp, "P5\n%u %u\n255\n", width, height);
                    for (uint32_t y = 0; y < height; y++) {
                        fwrite(p + y * stride, 1, width, fp);
                    }
                } else {
                    fprintf(fp, "P6\n%u %u\n255\n", width, height);
                    uint8_t *row = new uint8_t[width * 3];
                    for (uint32_t y = 0; y < height; y++) {
                        const uint8_t *yp = p + y * stride;
                        const uint8_t *uvp = uv + (y / 2) * stride;
                        for (uint32_t x = 0; x < width; x++) {
                            int Y = yp[x];
                            int V = uvp[x & ~1u];
                            int U = uvp[(x & ~1u) + 1];
                            int c = Y - 16, d = U - 128, e = V - 128;
                            int r = (298 * c + 409 * e + 128) >> 8;
                            int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
                            int b = (298 * c + 516 * d + 128) >> 8;
                            row[x * 3 + 0] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
                            row[x * 3 + 1] = (uint8_t)(g < 0 ? 0 : (g > 255 ? 255 : g));
                            row[x * 3 + 2] = (uint8_t)(b < 0 ? 0 : (b > 255 ? 255 : b));
                        }
                        fwrite(row, 1, width * 3, fp);
                    }
                    delete[] row;
                }
                fclose(fp);
                printf("Saved %s\n", out_pgm);
            }
        }
        hybris_gralloc_unlock(handle);
    }

    ReturnBase ret6{};
    __asm__ __volatile__(
        "mov x8, %0\n" "mov x0, %1\n" "blr %2\n"
        : : "r"(&ret6), "r"(g_session), "r"(sessClose) : "x0", "x8", "memory", "cc");
    hybris_gralloc_release(handle, 1);
    return 0;
}
