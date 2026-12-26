/* Which encoder is chosen when the NVIDIA card is full. The backends here are stand-ins. */
#include "tr_encoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while (0)

extern void tr_encoder_test_reset_runtime(void);

static bool nv_full;       /* another program has the card's memory */
static bool va_h264 = true;
static bool va_hevc;
static bool sw_h264 = true;
static int g_live;         /* encoders that were made and not destroyed */
static int g_ready_asked;

static void *make(bool ok) {
    if (!ok) return NULL;
    g_live++;
    return malloc(1);
}
static void drop(void *ctx) { g_live--; free(ctx); }

#define COMMON(name, tag) \
    int tr_##name##_encode(void *c, const tr_frame_t *f, bool i) { (void)c; (void)f; (void)i; return 0; } \
    int tr_##name##_set_bitrate(void *c, uint32_t b) { (void)c; (void)b; return 0; } \
    const char *tr_##name##_backend_name(const void *c) { (void)c; return tag; } \
    void tr_##name##_destroy(void *c) { drop(c); } \
    void *tr_##name##_create(const tr_encoder_cfg_t *cfg, tr_packet_cb cb, void *u); \
    bool tr_##name##_supports_hevc(void)

COMMON(nvenc, "nvenc");
COMMON(vaapi, "vaapi");
COMMON(sw, "sw");
bool tr_nvenc_hevc_ready(void);
bool tr_nvenc_probe(bool *a, bool *b);
bool tr_vaapi_probe(bool *a, bool *b, char *v, size_t n);
bool tr_sw_probe(bool *a, bool *b, char *v, size_t n);

void *tr_nvenc_create(const tr_encoder_cfg_t *cfg, tr_packet_cb cb, void *u) {
    (void)cfg; (void)cb; (void)u;
    return make(!nv_full);
}
void *tr_vaapi_create(const tr_encoder_cfg_t *cfg, tr_packet_cb cb, void *u) {
    (void)cb; (void)u;
    return make(cfg->codec == TR_CODEC_HEVC ? va_hevc : va_h264);
}
void *tr_sw_create(const tr_encoder_cfg_t *cfg, tr_packet_cb cb, void *u) {
    (void)cb; (void)u;
    return make(cfg->codec == TR_CODEC_H264 && sw_h264);
}
bool tr_nvenc_supports_hevc(void) { return true; } /* seen when the card had room */
bool tr_nvenc_hevc_ready(void) { g_ready_asked++; return !nv_full; }
bool tr_vaapi_supports_hevc(void) { return va_hevc; }
bool tr_sw_supports_hevc(void) { return false; }
bool tr_nvenc_probe(bool *a, bool *b) { *a = *b = !nv_full; return !nv_full; }
bool tr_vaapi_probe(bool *a, bool *b, char *v, size_t n) { (void)v; (void)n; *a = va_h264; *b = va_hevc; return true; }
bool tr_sw_probe(bool *a, bool *b, char *v, size_t n) { (void)v; (void)n; *a = true; *b = false; return true; }

static void on_pkt(const tr_encoded_pkt_t *pkt, void *u) { (void)pkt; (void)u; }

static void expect(tr_codec_t want, const char *backend, tr_codec_t got) {
    tr_encoder_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.codec = want;
    cfg.width = 1920;
    cfg.height = 1080;
    tr_encoder_t *enc = tr_encoder_create(&cfg, on_pkt, NULL);
    if (!backend) {
        CHECK(enc == NULL);
    } else {
        CHECK(enc != NULL);
        CHECK(strcmp(tr_encoder_backend_name(enc), backend) == 0);
        CHECK(tr_encoder_codec(enc) == got);
        CHECK(cfg.codec == want);
        tr_encoder_destroy(enc);
    }
    CHECK(g_live == 0);
}

int main(void) {
    /* Room on the card: HEVC there, and nothing is paused. */
    CHECK(tr_encoder_hevc_ready());
    expect(TR_CODEC_HEVC, "nvenc", TR_CODEC_HEVC);
    CHECK(tr_encoder_hevc_ready());

    /* The card fills up: still capable, but not for a viewer who connects now. */
    nv_full = true;
    CHECK(tr_encoder_supports_hevc());
    CHECK(!tr_encoder_hevc_ready());
    expect(TR_CODEC_H264, "vaapi", TR_CODEC_H264);

    /* It has room again: back to HEVC at once, as nothing failed to start. */
    nv_full = false;
    CHECK(tr_encoder_hevc_ready());

    /* It fills up after HEVC was agreed on: H.264, and the next connection does not try HEVC again. */
    nv_full = true;
    expect(TR_CODEC_HEVC, "vaapi", TR_CODEC_H264);
    nv_full = false;
    int asked = g_ready_asked;
    CHECK(!tr_encoder_hevc_ready());
    CHECK(g_ready_asked == asked);
    CHECK(tr_encoder_supports_hevc());
    tr_encoder_test_reset_runtime();
    CHECK(tr_encoder_hevc_ready());

    /* Another HEVC encoder in the machine is used before H.264. */
    nv_full = true;
    va_hevc = true;
    CHECK(tr_encoder_hevc_ready());
    expect(TR_CODEC_HEVC, "vaapi", TR_CODEC_HEVC);
    va_hevc = false;

    /* No other chip: the processor. Nothing at all: no encoder, and HEVC is not paused for it. */
    va_h264 = false;
    expect(TR_CODEC_HEVC, "sw", TR_CODEC_H264);
    tr_encoder_test_reset_runtime();
    sw_h264 = false;
    expect(TR_CODEC_HEVC, NULL, TR_CODEC_H264);
    nv_full = false;
    CHECK(tr_encoder_hevc_ready());

    puts("test_encoder_fallback passed");
    return 0;
}
