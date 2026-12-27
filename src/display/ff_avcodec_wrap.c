#define _GNU_SOURCE
#include <unistd.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <droidmedia/droidmedia.h>
#include <droidmedia/droidmediacodec.h>

/*
 * Firefox libavcodec.so.62 -> droidmedia (MediaCodec / OMX.MTK.VIDEO.DECODER.*)
 * hardware video decode bridge for MT6765 (Xiaomi Redmi 9A).
 */
static void *real_avc = NULL;
static void *dm_handle = NULL;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_dm_inited = 0;

static bool (*p_dm_init)(void);
static DroidMediaCodec* (*p_dm_create_dec)(DroidMediaCodecDecoderMetaData*);
static void (*p_dm_set_cb)(DroidMediaCodec*, DroidMediaCodecCallbacks*, void*);
static void (*p_dm_set_dcb)(DroidMediaCodec*, DroidMediaCodecDataCallbacks*, void*);
static bool (*p_dm_start)(DroidMediaCodec*);
static void (*p_dm_stop)(DroidMediaCodec*);
static void (*p_dm_destroy)(DroidMediaCodec*);
static void (*p_dm_queue)(DroidMediaCodec*, DroidMediaCodecData*, DroidMediaBufferCallbacks*);
static void (*p_dm_flush)(DroidMediaCodec*);
static void (*p_dm_drain)(DroidMediaCodec*);
static DroidMediaCodecLoopReturn (*p_dm_loop)(DroidMediaCodec*);
static void (*p_dm_get_out)(DroidMediaCodec*, DroidMediaCodecMetaData*, DroidMediaRect*);

static int ensure_dm(void) {
    if (g_dm_inited == 1) return 1;
    if (g_dm_inited == -1) return 0;
    setenv("HYBRIS_LD_LIBRARY_PATH",
           "/system/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/vendor/lib64:/apex/com.android.runtime/lib64/bionic",
           1);
    dm_handle = dlopen("/usr/local/lib/libdroidmedia.so", RTLD_LAZY | RTLD_GLOBAL);
    if (!dm_handle) { g_dm_inited = -1; return 0; }
    p_dm_init = dlsym(dm_handle, "droid_media_init");
    p_dm_create_dec = dlsym(dm_handle, "droid_media_codec_create_decoder");
    p_dm_set_cb = dlsym(dm_handle, "droid_media_codec_set_callbacks");
    p_dm_set_dcb = dlsym(dm_handle, "droid_media_codec_set_data_callbacks");
    p_dm_start = dlsym(dm_handle, "droid_media_codec_start");
    p_dm_stop = dlsym(dm_handle, "droid_media_codec_stop");
    p_dm_destroy = dlsym(dm_handle, "droid_media_codec_destroy");
    p_dm_queue = dlsym(dm_handle, "droid_media_codec_queue");
    p_dm_flush = dlsym(dm_handle, "droid_media_codec_flush");
    p_dm_drain = dlsym(dm_handle, "droid_media_codec_drain");
    p_dm_loop = dlsym(dm_handle, "droid_media_codec_loop");
    p_dm_get_out = dlsym(dm_handle, "droid_media_codec_get_output_info");
    if (!p_dm_init || !p_dm_create_dec || !p_dm_init()) {
        g_dm_inited = -1;
        return 0;
    }
    g_dm_inited = 1;
    return 1;
}

typedef struct DmFrame {
    uint8_t *data;
    size_t size;
    int64_t ts;
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t slice_height;
    struct DmFrame *next;
} DmFrame;

typedef struct DmState {
    AVCodecContext *avctx;
    DroidMediaCodec *codec;
    AVBSFContext *bsf;
    int32_t width;
    int32_t height;
    int32_t stride;
    int32_t slice_height;
    int eos;
    int draining;
    int err;
    int stop_pump;
    int pump_started;
    pthread_t pump_thread;
    pthread_mutex_t q_lock;
    pthread_cond_t q_cond;
    DmFrame *head;
    DmFrame *tail;
} DmState;

#define MAX_STATES 32
static DmState *g_states[MAX_STATES];

static DmState* find_state(AVCodecContext *avctx) {
    for (int i = 0; i < MAX_STATES; i++) {
        if (g_states[i] && g_states[i]->avctx == avctx) return g_states[i];
    }
    return NULL;
}

static void add_state(DmState *s) {
    for (int i = 0; i < MAX_STATES; i++) {
        if (!g_states[i]) { g_states[i] = s; return; }
    }
}

static void del_state(DmState *s) {
    for (int i = 0; i < MAX_STATES; i++) {
        if (g_states[i] == s) { g_states[i] = NULL; return; }
    }
}

static void on_eos(void *u) {
    DmState *s = (DmState*)u;
    pthread_mutex_lock(&s->q_lock);
    s->eos = 1;
    pthread_cond_broadcast(&s->q_cond);
    pthread_mutex_unlock(&s->q_lock);
}

static void on_err(void *u, int e) {
    DmState *s = (DmState*)u;
    pthread_mutex_lock(&s->q_lock);
    s->err = e ? e : -1;
    pthread_cond_broadcast(&s->q_cond);
    pthread_mutex_unlock(&s->q_lock);
}

static int on_size(void *u, int32_t w, int32_t h) {
    DmState *s = (DmState*)u;
    DroidMediaCodecMetaData info;
    DroidMediaRect crop;
    memset(&info, 0, sizeof(info));
    p_dm_get_out(s->codec, &info, &crop);
    s->width = w > 0 ? w : info.width;
    s->height = h > 0 ? h : info.height;
    s->stride = info.stride > 0 ? info.stride : s->width;
    s->slice_height = info.slice_height > 0 ? info.slice_height : s->height;
    return 0;
}

static void on_data(void *u, DroidMediaCodecData *d) {
    DmState *s = (DmState*)u;
    if (!d || !d->data.data || d->data.size <= 0) return;
    DmFrame *f = malloc(sizeof(DmFrame));
    if (!f) return;
    f->data = malloc(d->data.size);
    if (!f->data) { free(f); return; }
    memcpy(f->data, d->data.data, d->data.size);
    f->size = d->data.size;
    f->ts = d->ts;
    f->width = s->width;
    f->height = s->height;
    f->stride = s->stride > 0 ? s->stride : s->width;
    f->slice_height = s->slice_height > 0 ? s->slice_height : s->height;
    f->next = NULL;
    pthread_mutex_lock(&s->q_lock);
    if (s->tail) s->tail->next = f;
    else s->head = f;
    s->tail = f;
    pthread_cond_signal(&s->q_cond);
    pthread_mutex_unlock(&s->q_lock);
}

static void* pump_worker(void *arg) {
    DmState *s = (DmState*)arg;
    while (!s->stop_pump) {
        DroidMediaCodecLoopReturn lr = p_dm_loop(s->codec);
        if (lr == DROID_MEDIA_CODEC_LOOP_EOS) {
            pthread_mutex_lock(&s->q_lock);
            s->eos = 1;
            pthread_cond_broadcast(&s->q_cond);
            pthread_mutex_unlock(&s->q_lock);
            usleep(10000);
        } else if (lr == DROID_MEDIA_CODEC_LOOP_ERROR) {
            if (!s->stop_pump) {
                pthread_mutex_lock(&s->q_lock);
                s->err = -1;
                pthread_cond_broadcast(&s->q_cond);
                pthread_mutex_unlock(&s->q_lock);
            }
            break;
        }
    }
    return NULL;
}

static const char* codec_mime(enum AVCodecID id) {
    switch (id) {
        case AV_CODEC_ID_H264: return "video/avc";
        case AV_CODEC_ID_HEVC: return "video/hevc";
        case AV_CODEC_ID_VP8:  return "video/x-vnd.on2.vp8";
        case AV_CODEC_ID_VP9:  return "video/x-vnd.on2.vp9";
        default: return NULL;
    }
}

__attribute__((constructor)) static void init_avc(void) {
    real_avc = dlopen("/usr/lib/libavcodec.so.62.28.104", RTLD_LAZY | RTLD_GLOBAL);
}

int avcodec_open2(AVCodecContext *avctx, const AVCodec *codec, AVDictionary **options) {
    static int (*real_fn)(AVCodecContext*, const AVCodec*, AVDictionary**) = NULL;
    if (!real_fn) real_fn = dlsym(real_avc, "avcodec_open2");

    int r_open = real_fn(avctx, codec, options);
    if (r_open < 0) return r_open;

    const char *mime = codec_mime(avctx ? avctx->codec_id : AV_CODEC_ID_NONE);
    if (mime && avctx->width > 0 && avctx->height > 0 &&
        avctx->width <= 1920 && avctx->height <= 1088) {
        pthread_mutex_lock(&g_lock);
        int ok = ensure_dm();
        if (ok) {
            AVBSFContext *bsf = NULL;
            if ((avctx->codec_id == AV_CODEC_ID_H264 || avctx->codec_id == AV_CODEC_ID_HEVC) &&
                avctx->extradata_size > 0 && avctx->extradata && avctx->extradata[0] == 1) {
                const char *bname = (avctx->codec_id == AV_CODEC_ID_H264) ? "h264_mp4toannexb" : "hevc_mp4toannexb";
                const AVBitStreamFilter *f = av_bsf_get_by_name(bname);
                if (f && av_bsf_alloc(f, &bsf) == 0) {
                    avcodec_parameters_from_context(bsf->par_in, avctx);
                    bsf->time_base_in = avctx->time_base;
                    if (av_bsf_init(bsf) < 0) {
                        av_bsf_free(&bsf);
                        bsf = NULL;
                    }
                }
            }

            DroidMediaCodecDecoderMetaData md;
            memset(&md, 0, sizeof(md));
            md.parent.type = mime;
            md.parent.width = avctx->width;
            md.parent.height = avctx->height;
            md.parent.fps = 30;
            md.parent.flags = DROID_MEDIA_CODEC_HW_ONLY | DROID_MEDIA_CODEC_USE_EXTERNAL_LOOP | DROID_MEDIA_CODEC_NO_MEDIA_BUFFER;
            if (bsf && bsf->par_out->extradata_size > 0) {
                md.codec_data.data = bsf->par_out->extradata;
                md.codec_data.size = bsf->par_out->extradata_size;
            } else if (!bsf && avctx->extradata_size > 0) {
                md.codec_data.data = avctx->extradata;
                md.codec_data.size = avctx->extradata_size;
            }

            DroidMediaCodec *c = p_dm_create_dec(&md);
            if (c) {
                DmState *s = calloc(1, sizeof(DmState));
                s->avctx = avctx;
                s->codec = c;
                s->bsf = bsf;
                s->width = avctx->width;
                s->height = avctx->height;
                s->stride = avctx->width;
                s->slice_height = avctx->height;
                pthread_mutex_init(&s->q_lock, NULL);
                pthread_cond_init(&s->q_cond, NULL);

                DroidMediaCodecCallbacks cb = { on_eos, on_err, on_size };
                DroidMediaCodecDataCallbacks dcb = { on_data };
                p_dm_set_cb(c, &cb, s);
                p_dm_set_dcb(c, &dcb, s);

                if (p_dm_start(c)) {
                    s->pump_started = (pthread_create(&s->pump_thread, NULL, pump_worker, s) == 0);
                    add_state(s);
                    avctx->pix_fmt = AV_PIX_FMT_YUV420P;
                    avctx->codec = codec ? codec : avcodec_find_decoder(avctx->codec_id);
                    fprintf(stderr, "[DM-AVC] Using MediaCodec HW (%s %dx%d)\n", mime, avctx->width, avctx->height);
                    pthread_mutex_unlock(&g_lock);
                    return 0;
                }
                pthread_cond_destroy(&s->q_cond);
                pthread_mutex_destroy(&s->q_lock);
                p_dm_destroy(c);
                free(s);
            }
            if (bsf) av_bsf_free(&bsf);
        }
        pthread_mutex_unlock(&g_lock);
    }

    return 0;
}

int avcodec_send_packet(AVCodecContext *avctx, const AVPacket *avpkt) {
    static int (*real_fn)(AVCodecContext*, const AVPacket*) = NULL;
    if (!real_fn) real_fn = dlsym(real_avc, "avcodec_send_packet");

    pthread_mutex_lock(&g_lock);
    DmState *s = find_state(avctx);
    pthread_mutex_unlock(&g_lock);
    if (!s) return real_fn(avctx, avpkt);

    if (!avpkt || (!avpkt->data && avpkt->size == 0)) {
        if (!s->draining) {
            s->draining = 1;
            p_dm_drain(s->codec);
        }
        return 0;
    }

    if (s->bsf) {
        AVPacket *pkt_in = av_packet_alloc();
        if (!pkt_in) return AVERROR(ENOMEM);
        if (avpkt->size > 0 && av_new_packet(pkt_in, avpkt->size) == 0) {
            memcpy(pkt_in->data, avpkt->data, avpkt->size);
            pkt_in->pts = avpkt->pts;
            pkt_in->dts = avpkt->dts;
            pkt_in->flags = avpkt->flags;
        }
        int ret = av_bsf_send_packet(s->bsf, pkt_in);
        av_packet_free(&pkt_in);
        if (ret < 0) return ret;
        AVPacket *pkt_out = av_packet_alloc();
        while (av_bsf_receive_packet(s->bsf, pkt_out) == 0) {
            DroidMediaCodecData in;
            memset(&in, 0, sizeof(in));
            in.data.data = pkt_out->data;
            in.data.size = pkt_out->size;
            in.ts = (pkt_out->pts != AV_NOPTS_VALUE) ? pkt_out->pts : pkt_out->dts;
            in.sync = (pkt_out->flags & AV_PKT_FLAG_KEY) != 0;
            p_dm_queue(s->codec, &in, NULL);
            av_packet_unref(pkt_out);
        }
        av_packet_free(&pkt_out);
    } else {
        DroidMediaCodecData in;
        memset(&in, 0, sizeof(in));
        in.data.data = avpkt->data;
        in.data.size = avpkt->size;
        in.ts = (avpkt->pts != AV_NOPTS_VALUE) ? avpkt->pts : avpkt->dts;
        in.sync = (avpkt->flags & AV_PKT_FLAG_KEY) != 0;
        p_dm_queue(s->codec, &in, NULL);
    }

    return 0;
}

int avcodec_receive_frame(AVCodecContext *avctx, AVFrame *frame) {
    static int (*real_fn)(AVCodecContext*, AVFrame*) = NULL;
    if (!real_fn) real_fn = dlsym(real_avc, "avcodec_receive_frame");

    pthread_mutex_lock(&g_lock);
    DmState *s = find_state(avctx);
    pthread_mutex_unlock(&g_lock);
    if (!s) return real_fn(avctx, frame);

    pthread_mutex_lock(&s->q_lock);
    if (!s->head && s->draining && !s->eos && !s->err) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        while (!s->head && !s->eos && !s->err) {
            if (pthread_cond_timedwait(&s->q_cond, &s->q_lock, &ts) == ETIMEDOUT)
                break;
        }
    }
    DmFrame *f = s->head;
    if (f) {
        s->head = f->next;
        if (!s->head) s->tail = NULL;
    }
    int eos = s->eos;
    int draining = s->draining;
    int err = s->err;
    pthread_mutex_unlock(&s->q_lock);

    if (f) {
        av_frame_unref(frame);
        frame->format = AV_PIX_FMT_YUV420P;
        frame->width = f->width;
        frame->height = f->height;
        frame->pts = f->ts;
        avctx->width = f->width;
        avctx->height = f->height;
        avctx->pix_fmt = AV_PIX_FMT_YUV420P;

        if (av_frame_get_buffer(frame, 32) < 0) {
            free(f->data);
            free(f);
            return AVERROR(ENOMEM);
        }

        int w = f->width, h = f->height;
        int st = f->stride, sh = f->slice_height;
        const uint8_t *src_y = f->data;
        const uint8_t *src_u = src_y + (size_t)st * sh;
        const uint8_t *src_v = src_u + (size_t)(st / 2) * (sh / 2);

        if ((size_t)st * sh + (size_t)(st / 2) * (sh / 2) * 2 <= f->size) {
            for (int y = 0; y < h; y++)
                memcpy(frame->data[0] + y * frame->linesize[0], src_y + y * st, w);
            for (int y = 0; y < h / 2; y++) {
                memcpy(frame->data[1] + y * frame->linesize[1], src_u + y * (st / 2), w / 2);
                memcpy(frame->data[2] + y * frame->linesize[2], src_v + y * (st / 2), w / 2);
            }
        }
        free(f->data);
        free(f);
        return 0;
    }

    if (err) return AVERROR_EXTERNAL;
    return (eos || draining) ? AVERROR_EOF : AVERROR(EAGAIN);
}

void avcodec_flush_buffers(AVCodecContext *avctx) {
    static void (*real_fn)(AVCodecContext*) = NULL;
    if (!real_fn) real_fn = dlsym(real_avc, "avcodec_flush_buffers");
    pthread_mutex_lock(&g_lock);
    DmState *s = find_state(avctx);
    pthread_mutex_unlock(&g_lock);
    if (!s) { real_fn(avctx); return; }
    if (s->bsf) av_bsf_flush(s->bsf);
    p_dm_flush(s->codec);
    s->eos = 0;
    s->draining = 0;
    pthread_mutex_lock(&s->q_lock);
    while (s->head) {
        DmFrame *f = s->head;
        s->head = f->next;
        free(f->data);
        free(f);
    }
    s->tail = NULL;
    pthread_mutex_unlock(&s->q_lock);
}

void avcodec_free_context(AVCodecContext **avctx) {
    static void (*real_fn)(AVCodecContext**) = NULL;
    if (!real_fn) real_fn = dlsym(real_avc, "avcodec_free_context");
    if (avctx && *avctx) {
        pthread_mutex_lock(&g_lock);
        DmState *s = find_state(*avctx);
        if (s) del_state(s);
        pthread_mutex_unlock(&g_lock);
        if (s) {
            s->stop_pump = 1;
            p_dm_stop(s->codec);
            if (s->pump_started) pthread_join(s->pump_thread, NULL);
            p_dm_destroy(s->codec);
            if (s->bsf) av_bsf_free(&s->bsf);
            while (s->head) {
                DmFrame *f = s->head;
                s->head = f->next;
                free(f->data);
                free(f);
            }
            pthread_cond_destroy(&s->q_cond);
            pthread_mutex_destroy(&s->q_lock);
            free(s);
        }
    }
    real_fn(avctx);
}
