#define _GNU_SOURCE
#include <va/va_backend.h>
#include <va/va_drmcommon.h>
#include <drm/drm.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <droidmedia/droidmedia.h>
#include <droidmedia/droidmediacodec.h>

#define DRM_FORMAT_YUV420 0x32315559
#define MAX_SURFACES 64
#define MAX_BUFFERS  256
#define MAX_CONTEXTS 16

/* --- Bitstream writer for H.264 SPS/PPS synthesis --- */
typedef struct {
    uint8_t buf[512];
    int bitpos;
} BitWriter;

static void bw_put_bits(BitWriter *bw, uint32_t val, int n) {
    for (int i = n - 1; i >= 0; i--) {
        int byte_idx = bw->bitpos >> 3;
        int bit_idx = 7 - (bw->bitpos & 7);
        if (byte_idx < (int)sizeof(bw->buf)) {
            if (bit_idx == 7) bw->buf[byte_idx] = 0;
            if ((val >> i) & 1) bw->buf[byte_idx] |= (1 << bit_idx);
        }
        bw->bitpos++;
    }
}

static void bw_put_ue(BitWriter *bw, uint32_t val) {
    uint32_t v = val + 1;
    int bits = 0;
    uint32_t t = v;
    while (t) { bits++; t >>= 1; }
    for (int i = 0; i < bits - 1; i++) bw_put_bits(bw, 0, 1);
    bw_put_bits(bw, v, bits);
}

static void bw_put_se(BitWriter *bw, int32_t val) {
    uint32_t u = (val <= 0) ? (uint32_t)(-val * 2) : (uint32_t)(val * 2 - 1);
    bw_put_ue(bw, u);
}

static void bw_rbsp_trailing(BitWriter *bw) {
    bw_put_bits(bw, 1, 1);
    while (bw->bitpos & 7) bw_put_bits(bw, 0, 1);
}

static int emit_nalu_annexb(uint8_t *dst, uint8_t nal_header, const uint8_t *rbsp, int rbsp_len) {
    int out = 0;
    dst[out++] = 0x00; dst[out++] = 0x00; dst[out++] = 0x00; dst[out++] = 0x01;
    dst[out++] = nal_header;
    int zeros = 0;
    for (int i = 0; i < rbsp_len; i++) {
        uint8_t b = rbsp[i];
        if (zeros >= 2 && b <= 0x03) {
            dst[out++] = 0x03;
            zeros = 0;
        }
        dst[out++] = b;
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    return out;
}

static int synth_h264_sps_pps(const VAPictureParameterBufferH264 *p, VAProfile prof, uint8_t *dst) {
    BitWriter bw;
    int pos = 0;

    /* SPS */
    memset(&bw, 0, sizeof(bw));
    uint8_t profile_idc = 100; /* High */
    uint8_t constraint = 0;
    if (prof == VAProfileH264ConstrainedBaseline) { profile_idc = 66; constraint = 0xC0; }
    else if (prof == VAProfileH264Main) { profile_idc = 77; }
    bw_put_bits(&bw, profile_idc, 8);
    bw_put_bits(&bw, constraint, 8);
    bw_put_bits(&bw, 41, 8); /* level 4.1 */
    bw_put_ue(&bw, 0); /* seq_parameter_set_id */
    if (profile_idc == 100) {
        bw_put_ue(&bw, p->seq_fields.bits.chroma_format_idc);
        if (p->seq_fields.bits.chroma_format_idc == 3)
            bw_put_bits(&bw, p->seq_fields.bits.residual_colour_transform_flag, 1);
        bw_put_ue(&bw, p->bit_depth_luma_minus8);
        bw_put_ue(&bw, p->bit_depth_chroma_minus8);
        bw_put_bits(&bw, 0, 1); /* qpprime_y_zero_transform_bypass_flag */
        bw_put_bits(&bw, 0, 1); /* seq_scaling_matrix_present_flag */
    }
    bw_put_ue(&bw, p->seq_fields.bits.log2_max_frame_num_minus4);
    bw_put_ue(&bw, p->seq_fields.bits.pic_order_cnt_type);
    if (p->seq_fields.bits.pic_order_cnt_type == 0) {
        bw_put_ue(&bw, p->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4);
    } else if (p->seq_fields.bits.pic_order_cnt_type == 1) {
        bw_put_bits(&bw, p->seq_fields.bits.delta_pic_order_always_zero_flag, 1);
        bw_put_se(&bw, 0);
        bw_put_se(&bw, 0);
        bw_put_ue(&bw, 0);
    }
    bw_put_ue(&bw, p->num_ref_frames);
    bw_put_bits(&bw, p->seq_fields.bits.gaps_in_frame_num_value_allowed_flag, 1);
    bw_put_ue(&bw, p->picture_width_in_mbs_minus1);
    int height_mbs_m1 = p->seq_fields.bits.frame_mbs_only_flag
        ? p->picture_height_in_mbs_minus1
        : ((p->picture_height_in_mbs_minus1 + 1) / 2 - 1);
    bw_put_ue(&bw, height_mbs_m1);
    bw_put_bits(&bw, p->seq_fields.bits.frame_mbs_only_flag, 1);
    if (!p->seq_fields.bits.frame_mbs_only_flag)
        bw_put_bits(&bw, p->seq_fields.bits.mb_adaptive_frame_field_flag, 1);
    bw_put_bits(&bw, p->seq_fields.bits.direct_8x8_inference_flag, 1);
    bw_put_bits(&bw, 0, 1); /* frame_cropping_flag */
    bw_put_bits(&bw, 0, 1); /* vui_parameters_present_flag */
    bw_rbsp_trailing(&bw);
    pos += emit_nalu_annexb(dst + pos, 0x67, bw.buf, bw.bitpos >> 3);

    /* PPS */
    memset(&bw, 0, sizeof(bw));
    bw_put_ue(&bw, 0); /* pic_parameter_set_id */
    bw_put_ue(&bw, 0); /* seq_parameter_set_id */
    bw_put_bits(&bw, p->pic_fields.bits.entropy_coding_mode_flag, 1);
    bw_put_bits(&bw, p->pic_fields.bits.pic_order_present_flag, 1);
    bw_put_ue(&bw, 0); /* num_slice_groups_minus1 */
    bw_put_ue(&bw, 0); /* num_ref_idx_l0_default_active_minus1 */
    bw_put_ue(&bw, 0); /* num_ref_idx_l1_default_active_minus1 */
    bw_put_bits(&bw, p->pic_fields.bits.weighted_pred_flag, 1);
    bw_put_bits(&bw, p->pic_fields.bits.weighted_bipred_idc, 2);
    bw_put_se(&bw, p->pic_init_qp_minus26);
    bw_put_se(&bw, p->pic_init_qs_minus26);
    bw_put_se(&bw, p->chroma_qp_index_offset);
    bw_put_bits(&bw, p->pic_fields.bits.deblocking_filter_control_present_flag, 1);
    bw_put_bits(&bw, p->pic_fields.bits.constrained_intra_pred_flag, 1);
    bw_put_bits(&bw, p->pic_fields.bits.redundant_pic_cnt_present_flag, 1);
    if (p->pic_fields.bits.transform_8x8_mode_flag ||
        p->second_chroma_qp_index_offset != p->chroma_qp_index_offset) {
        bw_put_bits(&bw, p->pic_fields.bits.transform_8x8_mode_flag, 1);
        bw_put_bits(&bw, 0, 1); /* pic_scaling_matrix_present_flag */
        bw_put_se(&bw, p->second_chroma_qp_index_offset);
    }
    bw_rbsp_trailing(&bw);
    pos += emit_nalu_annexb(dst + pos, 0x68, bw.buf, bw.bitpos >> 3);

    return pos;
}

/* --- DroidMedia loader --- */
static void *dm_handle = NULL;
static int dm_inited = 0;
static bool (*p_dm_init)(void);
static DroidMediaCodec* (*p_dm_create_dec)(DroidMediaCodecDecoderMetaData*);
static void (*p_dm_set_cb)(DroidMediaCodec*, DroidMediaCodecCallbacks*, void*);
static void (*p_dm_set_dcb)(DroidMediaCodec*, DroidMediaCodecDataCallbacks*, void*);
static bool (*p_dm_start)(DroidMediaCodec*);
static void (*p_dm_stop)(DroidMediaCodec*);
static void (*p_dm_destroy)(DroidMediaCodec*);
static void (*p_dm_queue)(DroidMediaCodec*, DroidMediaCodecData*, DroidMediaBufferCallbacks*);
static DroidMediaCodecLoopReturn (*p_dm_loop)(DroidMediaCodec*);
static void (*p_dm_get_out)(DroidMediaCodec*, DroidMediaCodecMetaData*, DroidMediaRect*);

static int ensure_dm(void) {
    if (dm_inited == 1) return 1;
    if (dm_inited == -1) return 0;
    setenv("HYBRIS_LD_LIBRARY_PATH",
           "/system/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/vendor/lib64:/apex/com.android.runtime/lib64/bionic",
           1);
    dm_handle = dlopen("/usr/local/lib/libdroidmedia.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!dm_handle) { dm_inited = -1; return 0; }
    p_dm_init = dlsym(dm_handle, "droid_media_init");
    p_dm_create_dec = dlsym(dm_handle, "droid_media_codec_create_decoder");
    p_dm_set_cb = dlsym(dm_handle, "droid_media_codec_set_callbacks");
    p_dm_set_dcb = dlsym(dm_handle, "droid_media_codec_set_data_callbacks");
    p_dm_start = dlsym(dm_handle, "droid_media_codec_start");
    p_dm_stop = dlsym(dm_handle, "droid_media_codec_stop");
    p_dm_destroy = dlsym(dm_handle, "droid_media_codec_destroy");
    p_dm_queue = dlsym(dm_handle, "droid_media_codec_queue");
    p_dm_loop = dlsym(dm_handle, "droid_media_codec_loop");
    p_dm_get_out = dlsym(dm_handle, "droid_media_codec_get_output_info");
    if (!p_dm_init || !p_dm_create_dec || !p_dm_init()) { dm_inited = -1; return 0; }
    dm_inited = 1;
    return 1;
}

typedef struct {
    int used;
    int width, height;
    int pitch;
    int dmabuf_fd;
    uint32_t drm_handle;
    size_t map_size;
    uint8_t *map;
    int ready;
} HybrisSurface;

typedef struct {
    int used;
    VABufferType type;
    unsigned int size;
    unsigned int num_elements;
    void *data;
    int is_image;
    VASurfaceID image_surf;
} HybrisBuffer;

typedef struct DmFrame {
    uint8_t *data;
    size_t size;
    int32_t stride, slice_height;
    struct DmFrame *next;
} DmFrame;

typedef struct {
    int used;
    VAProfile profile;
    int width, height;
    DroidMediaCodec *codec;
    int32_t stride, slice_height;
    int sent_sps_pps;
    int stop_pump, pump_started;
    pthread_t pump_thread;
    pthread_mutex_t q_lock;
    pthread_cond_t q_cond;
    DmFrame *head, *tail;

    /* Current picture staging */
    VASurfaceID curr_surf;
    VAPictureParameterBufferH264 pic_param;
    int has_pic_param;
    uint8_t *slice_buf;
    size_t slice_len;
    size_t slice_cap;
} HybrisContext;

typedef struct {
    int drm_fd;
    int own_drm;
    HybrisSurface surfs[MAX_SURFACES];
    HybrisBuffer bufs[MAX_BUFFERS];
    HybrisContext ctxs[MAX_CONTEXTS];
    pthread_mutex_t lock;
} HybrisDriver;

static void on_eos(void *u) {}
static void on_err(void *u, int e) {}
static int on_size(void *u, int32_t w, int32_t h) {
    HybrisContext *c = (HybrisContext*)u;
    DroidMediaCodecMetaData info;
    DroidMediaRect crop;
    memset(&info, 0, sizeof(info));
    p_dm_get_out(c->codec, &info, &crop);
    c->stride = info.stride > 0 ? info.stride : c->width;
    c->slice_height = info.slice_height > 0 ? info.slice_height : c->height;
    return 0;
}
static void on_data(void *u, DroidMediaCodecData *d) {
    HybrisContext *c = (HybrisContext*)u;
    if (!d || !d->data.data || d->data.size <= 0) return;
    DmFrame *f = malloc(sizeof(DmFrame));
    if (!f) return;
    f->data = malloc(d->data.size);
    if (!f->data) { free(f); return; }
    memcpy(f->data, d->data.data, d->data.size);
    f->size = d->data.size;
    f->stride = c->stride > 0 ? c->stride : c->width;
    f->slice_height = c->slice_height > 0 ? c->slice_height : c->height;
    f->next = NULL;
    pthread_mutex_lock(&c->q_lock);
    if (c->tail) c->tail->next = f; else c->head = f;
    c->tail = f;
    pthread_cond_signal(&c->q_cond);
    pthread_mutex_unlock(&c->q_lock);
}
static void* pump_worker(void *arg) {
    HybrisContext *c = (HybrisContext*)arg;
    while (!c->stop_pump) {
        DroidMediaCodecLoopReturn lr = p_dm_loop(c->codec);
        if (lr == DROID_MEDIA_CODEC_LOOP_EOS) usleep(10000);
        else if (lr == DROID_MEDIA_CODEC_LOOP_ERROR) break;
    }
    return NULL;
}

static VAStatus va_Terminate(VADriverContextP ctx) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    if (drv) {
        if (drv->own_drm && drv->drm_fd >= 0) close(drv->drm_fd);
        free(drv);
        ctx->pDriverData = NULL;
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus va_QueryConfigProfiles(VADriverContextP ctx, VAProfile *p, int *n) {
    p[0] = VAProfileH264ConstrainedBaseline;
    p[1] = VAProfileH264Main;
    p[2] = VAProfileH264High;
    *n = 3;
    return VA_STATUS_SUCCESS;
}
static VAStatus va_QueryConfigEntrypoints(VADriverContextP ctx, VAProfile p, VAEntrypoint *e, int *n) {
    e[0] = VAEntrypointVLD;
    *n = 1;
    return VA_STATUS_SUCCESS;
}
static VAStatus va_GetConfigAttributes(VADriverContextP ctx, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n) {
    for (int i = 0; i < n; i++) {
        if (a[i].type == VAConfigAttribRTFormat) a[i].value = VA_RT_FORMAT_YUV420;
        else if (a[i].type == VAConfigAttribMaxPictureWidth) a[i].value = 1920;
        else if (a[i].type == VAConfigAttribMaxPictureHeight) a[i].value = 1088;
        else a[i].value = VA_ATTRIB_NOT_SUPPORTED;
    }
    return VA_STATUS_SUCCESS;
}
static VAStatus va_CreateConfig(VADriverContextP ctx, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n, VAConfigID *id) {
    *id = (VAConfigID)(p + 1);
    return VA_STATUS_SUCCESS;
}
static VAStatus va_DestroyConfig(VADriverContextP ctx, VAConfigID id) { return VA_STATUS_SUCCESS; }
static VAStatus va_QueryConfigAttributes(VADriverContextP ctx, VAConfigID id, VAProfile *p, VAEntrypoint *e, VAConfigAttrib *a, int *n) {
    *p = (VAProfile)(id - 1); *e = VAEntrypointVLD; *n = 0;
    return VA_STATUS_SUCCESS;
}


static VAStatus va_QuerySurfaceAttributes(VADriverContextP ctx, VAConfigID cfg, VASurfaceAttrib *a, unsigned int *n) {
    if (!a) { *n = 5; return VA_STATUS_SUCCESS; }
    unsigned int cap = *n;
    VASurfaceAttrib list[5] = {
        { .type = VASurfaceAttribPixelFormat, .flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE, .value = { .type = VAGenericValueTypeInteger, .value = { .i = VA_FOURCC_I420 } } },
        { .type = VASurfaceAttribMinWidth,    .flags = VA_SURFACE_ATTRIB_GETTABLE, .value = { .type = VAGenericValueTypeInteger, .value = { .i = 64 } } },
        { .type = VASurfaceAttribMaxWidth,    .flags = VA_SURFACE_ATTRIB_GETTABLE, .value = { .type = VAGenericValueTypeInteger, .value = { .i = 1920 } } },
        { .type = VASurfaceAttribMinHeight,   .flags = VA_SURFACE_ATTRIB_GETTABLE, .value = { .type = VAGenericValueTypeInteger, .value = { .i = 64 } } },
        { .type = VASurfaceAttribMaxHeight,   .flags = VA_SURFACE_ATTRIB_GETTABLE, .value = { .type = VAGenericValueTypeInteger, .value = { .i = 1088 } } },
    };
    unsigned int cnt = cap < 5 ? cap : 5;
    memcpy(a, list, cnt * sizeof(VASurfaceAttrib));
    *n = cnt;
    return VA_STATUS_SUCCESS;
}

static VAStatus va_CreateSurfaces(VADriverContextP ctx, int w, int h, int fmt, int n, VASurfaceID *s) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    pthread_mutex_lock(&drv->lock);
    for (int i = 0; i < n; i++) {
        int slot = -1;
        for (int j = 0; j < MAX_SURFACES; j++) if (!drv->surfs[j].used) { slot = j; break; }
        if (slot < 0) { pthread_mutex_unlock(&drv->lock); return VA_STATUS_ERROR_ALLOCATION_FAILED; }
        HybrisSurface *sf = &drv->surfs[slot];
        memset(sf, 0, sizeof(*sf));
        sf->used = 1;
        sf->width = (w + 1) & ~1;
        sf->height = (h + 1) & ~1;
        sf->pitch = sf->width;
        sf->dmabuf_fd = -1;

        if (drv->drm_fd >= 0) {
            struct drm_mode_create_dumb dumb = { .height = (uint32_t)(sf->height * 3 / 2), .width = (uint32_t)sf->width, .bpp = 8 };
            if (ioctl(drv->drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &dumb) == 0) {
                sf->drm_handle = dumb.handle;
                sf->pitch = dumb.pitch;
                sf->map_size = dumb.size;
                struct drm_prime_handle prime = { .handle = dumb.handle, .flags = DRM_CLOEXEC | DRM_RDWR };
                if (ioctl(drv->drm_fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) == 0) {
                    sf->dmabuf_fd = prime.fd;
                }
                struct drm_mode_map_dumb m = { .handle = dumb.handle };
                if (ioctl(drv->drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &m) == 0) {
                    sf->map = mmap(NULL, dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, drv->drm_fd, m.offset);
                    if (sf->map == MAP_FAILED) sf->map = NULL;
                }
            }
        }
        if (!sf->map) {
            sf->map_size = (size_t)sf->pitch * sf->height * 3 / 2;
            sf->map = calloc(1, sf->map_size);
        }
        s[i] = (VASurfaceID)(slot + 1);
    }
    pthread_mutex_unlock(&drv->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus va_CreateSurfaces2(VADriverContextP ctx, unsigned int fmt, unsigned int w, unsigned int h, VASurfaceID *s, unsigned int n, VASurfaceAttrib *a, unsigned int na) {
    return va_CreateSurfaces(ctx, (int)w, (int)h, (int)fmt, (int)n, s);
}

static VAStatus va_DestroySurfaces(VADriverContextP ctx, VASurfaceID *s, int n) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    pthread_mutex_lock(&drv->lock);
    for (int i = 0; i < n; i++) {
        int idx = (int)s[i] - 1;
        if (idx >= 0 && idx < MAX_SURFACES && drv->surfs[idx].used) {
            HybrisSurface *sf = &drv->surfs[idx];
            if (sf->dmabuf_fd >= 0) {
                if (sf->map) munmap(sf->map, sf->map_size);
                close(sf->dmabuf_fd);
                struct drm_mode_destroy_dumb d = { .handle = sf->drm_handle };
                ioctl(drv->drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
            } else if (sf->map) {
                free(sf->map);
            }
            sf->used = 0;
        }
    }
    pthread_mutex_unlock(&drv->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus va_CreateContext(VADriverContextP ctx, VAConfigID cfg, int w, int h, int f, VASurfaceID *r, int n, VAContextID *id) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    if (!ensure_dm()) return VA_STATUS_ERROR_OPERATION_FAILED;
    pthread_mutex_lock(&drv->lock);
    int slot = -1;
    for (int i = 0; i < MAX_CONTEXTS; i++) if (!drv->ctxs[i].used) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&drv->lock); return VA_STATUS_ERROR_ALLOCATION_FAILED; }

    HybrisContext *c = &drv->ctxs[slot];
    memset(c, 0, sizeof(*c));
    c->used = 1;
    c->profile = (VAProfile)(cfg - 1);
    c->width = w;
    c->height = h;
    c->stride = w;
    c->slice_height = h;
    pthread_mutex_init(&c->q_lock, NULL);
    pthread_cond_init(&c->q_cond, NULL);

    DroidMediaCodecDecoderMetaData md;
    memset(&md, 0, sizeof(md));
    md.parent.type = "video/avc";
    md.parent.width = w;
    md.parent.height = h;
    md.parent.fps = 30;
    md.parent.flags = DROID_MEDIA_CODEC_HW_ONLY | DROID_MEDIA_CODEC_USE_EXTERNAL_LOOP | DROID_MEDIA_CODEC_NO_MEDIA_BUFFER;
    c->codec = p_dm_create_dec(&md);
    if (!c->codec) {
        c->used = 0;
        pthread_mutex_unlock(&drv->lock);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    DroidMediaCodecCallbacks cb = { on_eos, on_err, on_size };
    DroidMediaCodecDataCallbacks dcb = { on_data };
    p_dm_set_cb(c->codec, &cb, c);
    p_dm_set_dcb(c->codec, &dcb, c);
    if (!p_dm_start(c->codec)) {
        p_dm_destroy(c->codec);
        c->used = 0;
        pthread_mutex_unlock(&drv->lock);
        return VA_STATUS_ERROR_OPERATION_FAILED;
    }
    c->pump_started = (pthread_create(&c->pump_thread, NULL, pump_worker, c) == 0);
    *id = (VAContextID)(slot + 1);
    pthread_mutex_unlock(&drv->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus va_DestroyContext(VADriverContextP ctx, VAContextID id) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int idx = (int)id - 1;
    if (idx < 0 || idx >= MAX_CONTEXTS || !drv->ctxs[idx].used) return VA_STATUS_SUCCESS;
    HybrisContext *c = &drv->ctxs[idx];
    c->stop_pump = 1;
    p_dm_stop(c->codec);
    if (c->pump_started) pthread_join(c->pump_thread, NULL);
    p_dm_destroy(c->codec);
    while (c->head) { DmFrame *f = c->head; c->head = f->next; free(f->data); free(f); }
    free(c->slice_buf);
    pthread_cond_destroy(&c->q_cond);
    pthread_mutex_destroy(&c->q_lock);
    c->used = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus va_CreateBuffer(VADriverContextP ctx, VAContextID cid, VABufferType t, unsigned int sz, unsigned int num, void *d, VABufferID *id) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    pthread_mutex_lock(&drv->lock);
    int slot = -1;
    for (int i = 0; i < MAX_BUFFERS; i++) if (!drv->bufs[i].used) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&drv->lock); return VA_STATUS_ERROR_ALLOCATION_FAILED; }
    HybrisBuffer *b = &drv->bufs[slot];
    memset(b, 0, sizeof(*b));
    b->used = 1;
    b->type = t;
    b->size = sz;
    b->num_elements = num;
    size_t total = (size_t)sz * num;
    b->data = malloc(total ? total : 1);
    if (d && total) memcpy(b->data, d, total);
    *id = (VABufferID)(slot + 1);
    pthread_mutex_unlock(&drv->lock);
    return VA_STATUS_SUCCESS;
}
static VAStatus va_BufferSetNumElements(VADriverContextP ctx, VABufferID id, unsigned int n) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int idx = (int)id - 1;
    if (idx >= 0 && idx < MAX_BUFFERS && drv->bufs[idx].used) drv->bufs[idx].num_elements = n;
    return VA_STATUS_SUCCESS;
}
static VAStatus va_MapBuffer(VADriverContextP ctx, VABufferID id, void **p) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int idx = (int)id - 1;
    if (idx < 0 || idx >= MAX_BUFFERS || !drv->bufs[idx].used) return VA_STATUS_ERROR_INVALID_BUFFER;
    HybrisBuffer *b = &drv->bufs[idx];
    if (b->is_image) {
        int sidx = (int)b->image_surf - 1;
        if (sidx >= 0 && sidx < MAX_SURFACES && drv->surfs[sidx].used) {
            *p = drv->surfs[sidx].map;
            return VA_STATUS_SUCCESS;
        }
    }
    *p = b->data;
    return VA_STATUS_SUCCESS;
}
static VAStatus va_UnmapBuffer(VADriverContextP ctx, VABufferID id) { return VA_STATUS_SUCCESS; }
static VAStatus va_DestroyBuffer(VADriverContextP ctx, VABufferID id) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    pthread_mutex_lock(&drv->lock);
    int idx = (int)id - 1;
    if (idx >= 0 && idx < MAX_BUFFERS && drv->bufs[idx].used) {
        if (!drv->bufs[idx].is_image) free(drv->bufs[idx].data);
        drv->bufs[idx].used = 0;
    }
    pthread_mutex_unlock(&drv->lock);
    return VA_STATUS_SUCCESS;
}

static VAStatus va_BeginPicture(VADriverContextP ctx, VAContextID cid, VASurfaceID s) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int cidx = (int)cid - 1;
    if (cidx < 0 || cidx >= MAX_CONTEXTS || !drv->ctxs[cidx].used) return VA_STATUS_ERROR_INVALID_CONTEXT;
    HybrisContext *c = &drv->ctxs[cidx];
    c->curr_surf = s;
    c->slice_len = 0;
    c->has_pic_param = 0;
    return VA_STATUS_SUCCESS;
}

static VAStatus va_RenderPicture(VADriverContextP ctx, VAContextID cid, VABufferID *bufs, int n) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int cidx = (int)cid - 1;
    if (cidx < 0 || cidx >= MAX_CONTEXTS || !drv->ctxs[cidx].used) return VA_STATUS_ERROR_INVALID_CONTEXT;
    HybrisContext *c = &drv->ctxs[cidx];

    for (int i = 0; i < n; i++) {
        int bidx = (int)bufs[i] - 1;
        if (bidx < 0 || bidx >= MAX_BUFFERS || !drv->bufs[bidx].used) continue;
        HybrisBuffer *b = &drv->bufs[bidx];
        if (b->type == VAPictureParameterBufferType && b->size >= sizeof(VAPictureParameterBufferH264)) {
            memcpy(&c->pic_param, b->data, sizeof(VAPictureParameterBufferH264));
            c->has_pic_param = 1;
        } else if (b->type == VASliceDataBufferType && b->size > 0) {
            size_t total = (size_t)b->size * b->num_elements;
            if (c->slice_len + 4 + total > c->slice_cap) {
                c->slice_cap = (c->slice_len + 4 + total) * 2;
                c->slice_buf = realloc(c->slice_buf, c->slice_cap);
            }
            c->slice_buf[c->slice_len++] = 0x00;
            c->slice_buf[c->slice_len++] = 0x00;
            c->slice_buf[c->slice_len++] = 0x00;
            c->slice_buf[c->slice_len++] = 0x01;
            memcpy(c->slice_buf + c->slice_len, b->data, total);
            c->slice_len += total;
        }
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus va_EndPicture(VADriverContextP ctx, VAContextID cid) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int cidx = (int)cid - 1;
    if (cidx < 0 || cidx >= MAX_CONTEXTS || !drv->ctxs[cidx].used) return VA_STATUS_ERROR_INVALID_CONTEXT;
    HybrisContext *c = &drv->ctxs[cidx];

    uint8_t sps_pps[512];
    int sp_len = 0;
    if (!c->sent_sps_pps && c->has_pic_param) {
        sp_len = synth_h264_sps_pps(&c->pic_param, c->profile, sps_pps);
        c->sent_sps_pps = 1;
    }

    size_t pkt_len = (size_t)sp_len + c->slice_len;
    uint8_t *pkt = malloc(pkt_len);
    if (!pkt) return VA_STATUS_ERROR_ALLOCATION_FAILED;
    if (sp_len) memcpy(pkt, sps_pps, sp_len);
    if (c->slice_len) memcpy(pkt + sp_len, c->slice_buf, c->slice_len);

    DroidMediaCodecData in;
    memset(&in, 0, sizeof(in));
    in.data.data = pkt;
    in.data.size = pkt_len;
    in.ts = 0;
    in.sync = (sp_len > 0);
    p_dm_queue(c->codec, &in, NULL);
    free(pkt);

    /* Wait briefly for a decoded frame and copy into target surface */
    pthread_mutex_lock(&c->q_lock);
    if (!c->head) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50000000; /* 50ms */
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&c->q_cond, &c->q_lock, &ts);
    }
    DmFrame *f = c->head;
    if (f) {
        c->head = f->next;
        if (!c->head) c->tail = NULL;
    }
    pthread_mutex_unlock(&c->q_lock);

    if (f) {
        int sidx = (int)c->curr_surf - 1;
        if (sidx >= 0 && sidx < MAX_SURFACES && drv->surfs[sidx].used && drv->surfs[sidx].map) {
            HybrisSurface *sf = &drv->surfs[sidx];
            int w = sf->width, h = sf->height;
            int st = f->stride, sh = f->slice_height;
            const uint8_t *sy = f->data;
            const uint8_t *su = sy + (size_t)st * sh;
            const uint8_t *sv = su + (size_t)(st / 2) * (sh / 2);
            uint8_t *dy = sf->map;
            uint8_t *du = dy + (size_t)sf->pitch * h;
            uint8_t *dv = du + (size_t)(sf->pitch / 2) * (h / 2);
            if ((size_t)st * sh + (size_t)(st / 2) * (sh / 2) * 2 <= f->size) {
                for (int y = 0; y < h; y++) memcpy(dy + y * sf->pitch, sy + y * st, w);
                for (int y = 0; y < h / 2; y++) {
                    memcpy(du + y * (sf->pitch / 2), su + y * (st / 2), w / 2);
                    memcpy(dv + y * (sf->pitch / 2), sv + y * (st / 2), w / 2);
                }
            }
            sf->ready = 1;
        }
        free(f->data);
        free(f);
    }
    return VA_STATUS_SUCCESS;
}

static VAStatus va_SyncSurface(VADriverContextP ctx, VASurfaceID s) { return VA_STATUS_SUCCESS; }
static VAStatus va_QuerySurfaceStatus(VADriverContextP ctx, VASurfaceID s, VASurfaceStatus *st) { *st = VASurfaceReady; return VA_STATUS_SUCCESS; }
static VAStatus va_PutSurface(VADriverContextP ctx, VASurfaceID s, void *d, short sx, short sy, unsigned short sw, unsigned short sh, short dx, short dy, unsigned short dw, unsigned short dh, VARectangle *c, unsigned int nc, unsigned int f) { return VA_STATUS_ERROR_UNIMPLEMENTED; }

static VAStatus va_QueryImageFormats(VADriverContextP ctx, VAImageFormat *f, int *n) {
    f[0].fourcc = VA_FOURCC_I420; f[0].byte_order = VA_LSB_FIRST; f[0].bits_per_pixel = 12;
    *n = 1;
    return VA_STATUS_SUCCESS;
}
static VAStatus va_CreateImage(VADriverContextP ctx, VAImageFormat *f, int w, int h, VAImage *img) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int pitch = (w + 1) & ~1;
    int hh = (h + 1) & ~1;
    size_t sz = (size_t)pitch * hh * 3 / 2;
    VABufferID bid = 0;
    if (va_CreateBuffer(ctx, 0, VAImageBufferType, sz, 1, NULL, &bid) != VA_STATUS_SUCCESS)
        return VA_STATUS_ERROR_ALLOCATION_FAILED;
    memset(img, 0, sizeof(*img));
    img->image_id = (VAImageID)bid;
    img->format = *f;
    img->buf = bid;
    img->width = w; img->height = h;
    img->data_size = sz;
    img->num_planes = 3;
    img->pitches[0] = pitch; img->pitches[1] = pitch / 2; img->pitches[2] = pitch / 2;
    img->offsets[0] = 0;
    img->offsets[1] = pitch * hh;
    img->offsets[2] = img->offsets[1] + (pitch / 2) * (hh / 2);
    return VA_STATUS_SUCCESS;
}
static VAStatus va_DeriveImage(VADriverContextP ctx, VASurfaceID s, VAImage *img) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int sidx = (int)s - 1;
    if (sidx < 0 || sidx >= MAX_SURFACES || !drv->surfs[sidx].used) return VA_STATUS_ERROR_INVALID_SURFACE;
    HybrisSurface *sf = &drv->surfs[sidx];
    VABufferID bid = 0;
    pthread_mutex_lock(&drv->lock);
    int slot = -1;
    for (int i = 0; i < MAX_BUFFERS; i++) if (!drv->bufs[i].used) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&drv->lock); return VA_STATUS_ERROR_ALLOCATION_FAILED; }
    HybrisBuffer *b = &drv->bufs[slot];
    memset(b, 0, sizeof(*b));
    b->used = 1; b->is_image = 1; b->image_surf = s;
    bid = (VABufferID)(slot + 1);
    pthread_mutex_unlock(&drv->lock);

    memset(img, 0, sizeof(*img));
    img->image_id = (VAImageID)bid;
    img->format.fourcc = VA_FOURCC_I420;
    img->format.byte_order = VA_LSB_FIRST;
    img->format.bits_per_pixel = 12;
    img->buf = bid;
    img->width = sf->width;
    img->height = sf->height;
    img->data_size = sf->map_size;
    img->num_planes = 3;
    img->pitches[0] = sf->pitch;
    img->pitches[1] = sf->pitch / 2;
    img->pitches[2] = sf->pitch / 2;
    img->offsets[0] = 0;
    img->offsets[1] = sf->pitch * sf->height;
    img->offsets[2] = img->offsets[1] + (sf->pitch / 2) * (sf->height / 2);
    return VA_STATUS_SUCCESS;
}
static VAStatus va_DestroyImage(VADriverContextP ctx, VAImageID img) {
    return va_DestroyBuffer(ctx, (VABufferID)img);
}
static VAStatus va_SetImagePalette(VADriverContextP ctx, VAImageID img, unsigned char *p) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_GetImage(VADriverContextP ctx, VASurfaceID s, int x, int y, unsigned int w, unsigned int h, VAImageID img) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    int sidx = (int)s - 1, bidx = (int)img - 1;
    if (sidx < 0 || sidx >= MAX_SURFACES || !drv->surfs[sidx].used) return VA_STATUS_ERROR_INVALID_SURFACE;
    if (bidx < 0 || bidx >= MAX_BUFFERS || !drv->bufs[bidx].used) return VA_STATUS_ERROR_INVALID_IMAGE;
    HybrisSurface *sf = &drv->surfs[sidx];
    size_t cp = sf->map_size < drv->bufs[bidx].size ? sf->map_size : drv->bufs[bidx].size;
    if (sf->map && drv->bufs[bidx].data) memcpy(drv->bufs[bidx].data, sf->map, cp);
    return VA_STATUS_SUCCESS;
}
static VAStatus va_PutImage(VADriverContextP ctx, VASurfaceID s, VAImageID img, int sx, int sy, unsigned int sw, unsigned int sh, int dx, int dy, unsigned int dw, unsigned int dh) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_QuerySubpictureFormats(VADriverContextP ctx, VAImageFormat *f, unsigned int *fl, unsigned int *n) { *n = 0; return VA_STATUS_SUCCESS; }
static VAStatus va_CreateSubpicture(VADriverContextP ctx, VAImageID img, VASubpictureID *sp) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_DestroySubpicture(VADriverContextP ctx, VASubpictureID sp) { return VA_STATUS_SUCCESS; }
static VAStatus va_SetSubpictureImage(VADriverContextP ctx, VASubpictureID sp, VAImageID img) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_SetSubpictureChromakey(VADriverContextP ctx, VASubpictureID sp, unsigned int min, unsigned int max, unsigned int mask) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_SetSubpictureGlobalAlpha(VADriverContextP ctx, VASubpictureID sp, float alpha) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_AssociateSubpicture(VADriverContextP ctx, VASubpictureID sp, VASurfaceID *s, int n, short sx, short sy, unsigned short sw, unsigned short sh, short dx, short dy, unsigned short dw, unsigned short dh, unsigned int f) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_DeassociateSubpicture(VADriverContextP ctx, VASubpictureID sp, VASurfaceID *s, int n) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_QueryDisplayAttributes(VADriverContextP ctx, VADisplayAttribute *a, int *n) { *n = 0; return VA_STATUS_SUCCESS; }
static VAStatus va_GetDisplayAttributes(VADriverContextP ctx, VADisplayAttribute *a, int n) { return VA_STATUS_SUCCESS; }
static VAStatus va_SetDisplayAttributes(VADriverContextP ctx, VADisplayAttribute *a, int n) { return VA_STATUS_SUCCESS; }
static VAStatus va_LockSurface(VADriverContextP ctx, VASurfaceID s, unsigned int *f, unsigned int *ls, unsigned int *bo, unsigned int *p, unsigned int *u, unsigned int *v, unsigned int *bh, unsigned int *x, void **b) { return VA_STATUS_ERROR_UNIMPLEMENTED; }
static VAStatus va_UnlockSurface(VADriverContextP ctx, VASurfaceID s) { return VA_STATUS_SUCCESS; }
static VAStatus va_BufferInfo(VADriverContextP ctx, VABufferID b, VABufferType *t, unsigned int *s, unsigned int *n) { return VA_STATUS_ERROR_UNIMPLEMENTED; }

static VAStatus va_ExportSurfaceHandle(VADriverContextP ctx, VASurfaceID s, uint32_t mem_type, uint32_t flags, void *descriptor) {
    HybrisDriver *drv = (HybrisDriver*)ctx->pDriverData;
    if (mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2) return VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE;
    int sidx = (int)s - 1;
    if (sidx < 0 || sidx >= MAX_SURFACES || !drv->surfs[sidx].used) return VA_STATUS_ERROR_INVALID_SURFACE;
    HybrisSurface *sf = &drv->surfs[sidx];
    if (sf->dmabuf_fd < 0) return VA_STATUS_ERROR_OPERATION_FAILED;

    VADRMPRIMESurfaceDescriptor *desc = (VADRMPRIMESurfaceDescriptor*)descriptor;
    memset(desc, 0, sizeof(*desc));
    desc->fourcc = VA_FOURCC_I420;
    desc->width = sf->width;
    desc->height = sf->height;
    desc->num_objects = 1;
    desc->objects[0].fd = dup(sf->dmabuf_fd);
    desc->objects[0].size = (uint32_t)sf->map_size;
    desc->objects[0].drm_format_modifier = 0; /* DRM_FORMAT_MOD_LINEAR */
    desc->num_layers = 1;
    desc->layers[0].drm_format = DRM_FORMAT_YUV420;
    desc->layers[0].num_planes = 3;
    desc->layers[0].object_index[0] = 0;
    desc->layers[0].offset[0] = 0;
    desc->layers[0].pitch[0] = sf->pitch;
    desc->layers[0].object_index[1] = 0;
    desc->layers[0].offset[1] = sf->pitch * sf->height;
    desc->layers[0].pitch[1] = sf->pitch / 2;
    desc->layers[0].object_index[2] = 0;
    desc->layers[0].offset[2] = desc->layers[0].offset[1] + (sf->pitch / 2) * (sf->height / 2);
    desc->layers[0].pitch[2] = sf->pitch / 2;
    return VA_STATUS_SUCCESS;
}

__attribute__((visibility("default")))
VAStatus __vaDriverInit_1_23(VADriverContextP ctx) {
    HybrisDriver *drv = calloc(1, sizeof(HybrisDriver));
    pthread_mutex_init(&drv->lock, NULL);
    drv->drm_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    drv->own_drm = (drv->drm_fd >= 0);
    ctx->pDriverData = drv;

    ctx->version_major = 1;
    ctx->version_minor = 23;
    ctx->max_profiles = 8;
    ctx->max_entrypoints = 2;
    ctx->max_attributes = 8;
    ctx->max_image_formats = 4;
    ctx->max_subpic_formats = 1;
    ctx->max_display_attributes = 1;
    ctx->str_vendor = "Hybris DroidMedia VA-API";

    struct VADriverVTable *v = ctx->vtable;
    memset(v, 0, sizeof(*v));
    v->vaTerminate = va_Terminate;
    v->vaQueryConfigProfiles = va_QueryConfigProfiles;
    v->vaQueryConfigEntrypoints = va_QueryConfigEntrypoints;
    v->vaGetConfigAttributes = va_GetConfigAttributes;
    v->vaCreateConfig = va_CreateConfig;
    v->vaDestroyConfig = va_DestroyConfig;
    v->vaQueryConfigAttributes = va_QueryConfigAttributes;
    v->vaQuerySurfaceAttributes = va_QuerySurfaceAttributes;
    v->vaCreateSurfaces = va_CreateSurfaces;
    v->vaCreateSurfaces2 = va_CreateSurfaces2;
    v->vaDestroySurfaces = va_DestroySurfaces;
    v->vaCreateContext = va_CreateContext;
    v->vaDestroyContext = va_DestroyContext;
    v->vaCreateBuffer = va_CreateBuffer;
    v->vaBufferSetNumElements = va_BufferSetNumElements;
    v->vaMapBuffer = va_MapBuffer;
    v->vaUnmapBuffer = va_UnmapBuffer;
    v->vaDestroyBuffer = va_DestroyBuffer;
    v->vaBeginPicture = va_BeginPicture;
    v->vaRenderPicture = va_RenderPicture;
    v->vaEndPicture = va_EndPicture;
    v->vaSyncSurface = va_SyncSurface;
    v->vaQuerySurfaceStatus = va_QuerySurfaceStatus;
    v->vaPutSurface = va_PutSurface;
    v->vaQueryImageFormats = va_QueryImageFormats;
    v->vaCreateImage = va_CreateImage;
    v->vaDeriveImage = va_DeriveImage;
    v->vaDestroyImage = va_DestroyImage;
    v->vaSetImagePalette = va_SetImagePalette;
    v->vaGetImage = va_GetImage;
    v->vaPutImage = va_PutImage;
    v->vaQuerySubpictureFormats = va_QuerySubpictureFormats;
    v->vaCreateSubpicture = va_CreateSubpicture;
    v->vaDestroySubpicture = va_DestroySubpicture;
    v->vaSetSubpictureImage = va_SetSubpictureImage;
    v->vaSetSubpictureChromakey = va_SetSubpictureChromakey;
    v->vaSetSubpictureGlobalAlpha = va_SetSubpictureGlobalAlpha;
    v->vaAssociateSubpicture = va_AssociateSubpicture;
    v->vaDeassociateSubpicture = va_DeassociateSubpicture;
    v->vaQueryDisplayAttributes = va_QueryDisplayAttributes;
    v->vaGetDisplayAttributes = va_GetDisplayAttributes;
    v->vaSetDisplayAttributes = va_SetDisplayAttributes;
    v->vaLockSurface = va_LockSurface;
    v->vaUnlockSurface = va_UnlockSurface;
    v->vaBufferInfo = va_BufferInfo;
    v->vaExportSurfaceHandle = va_ExportSurfaceHandle;
    return VA_STATUS_SUCCESS;
}
