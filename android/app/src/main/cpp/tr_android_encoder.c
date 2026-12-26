/* The phone's own video encoder (MediaCodec) behind TailRemote's encoder interface. */
#include "tr_android.h"

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define COLOR_FORMAT_SURFACE 0x7F000789
#define FLAG_KEY_FRAME 1u
#define FLAG_CODEC_CONFIG 2u
#define FLAG_END 4u
#define MAX_IN_FLIGHT 3

struct tr_encoder {
    tr_encoder_cfg_t cfg;
    tr_packet_cb on_pkt;
    void *userdata;
    AMediaCodec *codec;
    ANativeWindow *window;
    tr_egl_surface_t surface;
    pthread_t thread;
    bool open;
    atomic_bool stop;
    atomic_bool failed;
    atomic_int in_flight;
    atomic_llong last_out_us;
    bool want_idr;
    int64_t last_pts;
    uint8_t *head; /* parameter sets, sent before every key frame */
    size_t head_len;
    uint8_t *buf;
    size_t buf_cap;
};

static void deliver(tr_encoder_t *e, const uint8_t *data, size_t len, const AMediaCodecBufferInfo *bi) {
    if (bi->flags & FLAG_CODEC_CONFIG) {
        uint8_t *h = malloc(len);
        if (!h) return;
        memcpy(h, data, len);
        free(e->head);
        e->head = h;
        e->head_len = len;
        return;
    }
    tr_encoded_pkt_t p = {.data = data, .size = len, .pts_us = bi->presentationTimeUs,
                          .is_keyframe = (bi->flags & FLAG_KEY_FRAME) != 0};
    p.encode_ms = (double)(tr_now_us() - p.pts_us) / 1000.0;
    if (p.is_keyframe && e->head_len) {
        bool has = len >= e->head_len && memcmp(data, e->head, e->head_len) == 0;
        if (!has) {
            size_t need = e->head_len + len;
            if (need > e->buf_cap) {
                uint8_t *b = realloc(e->buf, need);
                if (!b) return;
                e->buf = b;
                e->buf_cap = need;
            }
            memcpy(e->buf, e->head, e->head_len);
            memcpy(e->buf + e->head_len, data, len);
            p.data = e->buf;
            p.size = need;
        }
    }
    e->on_pkt(&p, e->userdata);
}

static void *output_thread(void *arg) {
    tr_encoder_t *e = arg;
    pthread_setname_np(pthread_self(), "tr-encoder");
    while (!atomic_load(&e->stop)) {
        AMediaCodecBufferInfo bi;
        ssize_t i = AMediaCodec_dequeueOutputBuffer(e->codec, &bi, 100000);
        if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER || i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ||
            i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            continue;
        }
        if (i < 0) {
            TR_LOGE("The video encoder stopped: %zd", i);
            atomic_store(&e->failed, true);
            break;
        }
        size_t cap = 0;
        uint8_t *data = AMediaCodec_getOutputBuffer(e->codec, (size_t)i, &cap);
        if (!(bi.flags & FLAG_CODEC_CONFIG)) {
            if (atomic_load(&e->in_flight) > 0) atomic_fetch_sub(&e->in_flight, 1);
            atomic_store(&e->last_out_us, tr_now_us());
        }
        if (data && bi.size > 0 && !atomic_load(&e->stop)) {
            deliver(e, data + bi.offset, (size_t)bi.size, &bi);
        }
        AMediaCodec_releaseOutputBuffer(e->codec, (size_t)i, false);
        if (bi.flags & FLAG_END) break;
    }
    return NULL;
}

/* 0: everything we would like, 1: without profile and constant bitrate, 2: the bare minimum. */
static AMediaFormat *make_format(const tr_encoder_cfg_t *c, int step) {
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, "mime", c->codec == TR_CODEC_HEVC ? "video/hevc" : "video/avc");
    AMediaFormat_setInt32(f, "width", (int32_t)c->width);
    AMediaFormat_setInt32(f, "height", (int32_t)c->height);
    AMediaFormat_setInt32(f, "color-format", COLOR_FORMAT_SURFACE);
    AMediaFormat_setInt32(f, "bitrate", (int32_t)c->bitrate_bps);
    AMediaFormat_setInt32(f, "frame-rate", (int32_t)c->fps);
    AMediaFormat_setInt32(f, "i-frame-interval", 3600); /* key frames only when asked for */
    if (step < 2) {
        AMediaFormat_setInt32(f, "priority", 0); /* real time */
        AMediaFormat_setInt32(f, "latency", 1);
        AMediaFormat_setInt32(f, "max-bframes", 0);
        AMediaFormat_setInt32(f, "vendor.qti-ext-enc-low-latency.enable", 1);
        AMediaFormat_setInt32(f, "color-standard", 1); /* BT.709, limited range */
        AMediaFormat_setInt32(f, "color-transfer", 3);
        AMediaFormat_setInt32(f, "color-range", 2);
    }
    if (step < 1) {
        AMediaFormat_setInt32(f, "bitrate-mode", 2);
        AMediaFormat_setInt32(f, "operating-rate", (int32_t)c->fps);
        /* Baseline has no reordering, so every browser shows each picture at once. */
        if (c->codec == TR_CODEC_H264) {
            AMediaFormat_setInt32(f, "profile", 1);
            AMediaFormat_setInt32(f, "level", c->width * c->height * c->fps > 130000000u ? 0x8000 : 0x2000);
        }
    }
    return f;
}

static bool encoder_open(tr_encoder_t *e) {
    const char *name = tr_android_codec_name(e->cfg.codec);
    for (int step = 0; step < 3; ++step) {
        e->codec = name[0] ? AMediaCodec_createCodecByName(name)
                           : AMediaCodec_createEncoderByType(e->cfg.codec == TR_CODEC_HEVC ? "video/hevc"
                                                                                           : "video/avc");
        if (!e->codec) return false;
        AMediaFormat *f = make_format(&e->cfg, step);
        media_status_t rc = AMediaCodec_configure(e->codec, f, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
        AMediaFormat_delete(f);
        if (rc == AMEDIA_OK && AMediaCodec_createInputSurface(e->codec, &e->window) == AMEDIA_OK) {
            if (AMediaCodec_start(e->codec) == AMEDIA_OK) {
                e->surface = tr_gl_surface_create(e->window);
                if (e->surface) {
                    TR_LOGI("Encoder %s %ux%u %u fps (setup %d)", name, e->cfg.width, e->cfg.height,
                            e->cfg.fps, step);
                    break;
                }
                AMediaCodec_stop(e->codec);
            }
            ANativeWindow_release(e->window);
            e->window = NULL;
        }
        AMediaCodec_delete(e->codec);
        e->codec = NULL;
    }
    if (!e->codec) return false;
    atomic_store(&e->stop, false);
    atomic_store(&e->failed, false);
    atomic_store(&e->in_flight, 0);
    atomic_store(&e->last_out_us, tr_now_us());
    e->want_idr = true;
    if (pthread_create(&e->thread, NULL, output_thread, e) != 0) {
        tr_gl_surface_destroy(e->surface);
        AMediaCodec_stop(e->codec);
        ANativeWindow_release(e->window);
        AMediaCodec_delete(e->codec);
        e->codec = NULL;
        e->window = NULL;
        e->surface = NULL;
        return false;
    }
    e->open = true;
    return true;
}

void tr_encoder_halt(tr_encoder_t *e) {
    if (!e || !e->open) return;
    e->open = false;
    atomic_store(&e->stop, true);
    AMediaCodec_signalEndOfInputStream(e->codec); /* wakes the output thread */
    pthread_join(e->thread, NULL);
    tr_gl_surface_destroy(e->surface);
    AMediaCodec_stop(e->codec);
    ANativeWindow_release(e->window);
    AMediaCodec_delete(e->codec);
    e->surface = NULL;
    e->window = NULL;
    e->codec = NULL;
}

tr_encoder_t *tr_encoder_create(const tr_encoder_cfg_t *cfg, tr_packet_cb on_pkt, void *userdata) {
    if (!cfg || !on_pkt) return NULL;
    tr_encoder_t *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->cfg = *cfg;
    if (e->cfg.fps == 0) e->cfg.fps = 60;
    e->on_pkt = on_pkt;
    e->userdata = userdata;
    if (!encoder_open(e)) {
        free(e);
        return NULL;
    }
    tr_screen_note_encoder(e);
    return e;
}

int tr_encoder_encode(tr_encoder_t *e, const tr_frame_t *frame, bool force_idr) {
    if (!e || !frame) return -1;
    if (force_idr) e->want_idr = true;
    if (e->open && atomic_load(&e->failed)) tr_encoder_halt(e);
    if (!e->open) {
        if (!encoder_open(e)) return -1;
        tr_screen_note_encoder(e);
    }
    /* Never queue pictures behind a busy encoder: that would only add delay. */
    int64_t now = tr_now_us();
    if (atomic_load(&e->in_flight) >= MAX_IN_FLIGHT) {
        if (now - atomic_load(&e->last_out_us) < 200000) return 0;
        atomic_store(&e->in_flight, 0);
    }
    if (e->want_idr) {
        AMediaFormat *f = AMediaFormat_new();
        AMediaFormat_setInt32(f, "request-sync", 0);
        AMediaCodec_setParameters(e->codec, f);
        AMediaFormat_delete(f);
        e->want_idr = false;
    }
    int64_t pts = frame->pts_us > e->last_pts ? frame->pts_us : e->last_pts + 1;
    e->last_pts = pts;
    atomic_fetch_add(&e->in_flight, 1);
    if (!tr_gl_draw(e->surface, (int)e->cfg.width, (int)e->cfg.height, pts)) {
        atomic_fetch_sub(&e->in_flight, 1);
        return -1;
    }
    return 0;
}

int tr_encoder_set_bitrate(tr_encoder_t *e, uint32_t bitrate_bps) {
    if (!e) return -1;
    e->cfg.bitrate_bps = bitrate_bps;
    if (!e->open) return 0;
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setInt32(f, "video-bitrate", (int32_t)bitrate_bps);
    media_status_t rc = AMediaCodec_setParameters(e->codec, f);
    AMediaFormat_delete(f);
    return rc == AMEDIA_OK ? 0 : -1;
}

const char *tr_encoder_backend_name(const tr_encoder_t *e) {
    const char *n = e ? tr_android_codec_name(e->cfg.codec) : "";
    return n[0] ? n : "mediacodec";
}

tr_codec_t tr_encoder_codec(const tr_encoder_t *e) { return e ? e->cfg.codec : TR_CODEC_H264; }

bool tr_encoder_supports_hevc(void) { return tr_android_codec_name(TR_CODEC_HEVC)[0] != '\0'; }

bool tr_encoder_hevc_ready(void) { return tr_encoder_supports_hevc(); }

void tr_encoder_destroy(tr_encoder_t *e) {
    if (!e) return;
    tr_screen_forget_encoder(e);
    tr_encoder_halt(e);
    free(e->head);
    free(e->buf);
    free(e);
}
