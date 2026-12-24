#pragma once
/* Glue between the shared TailRemote host code and the Android app. */
#include "tr_encoder.h"

#include <android/log.h>
#include <jni.h>
#include <stdbool.h>
#include <stdint.h>

#define TR_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TailRemote", __VA_ARGS__)
#define TR_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "TailRemote", __VA_ARGS__)

/* tr_android_jni.c */
JNIEnv *tr_jni_env(void); /* attaches the calling thread for the rest of its life */
const char *tr_android_device_type(void);
bool tr_android_accessibility(void);
const char *tr_android_codec_name(tr_codec_t codec); /* "" when the phone has none */

/* tr_android_screen.c */
void tr_screen_attach(jobject surface_texture, int width, int height, int refresh_hz);
void tr_screen_resize(int width, int height, int refresh_hz);
void tr_screen_detach(void);
void tr_screen_pause(void);
void tr_screen_frame_available(void);
int64_t tr_now_us(void);

/* The encoder draws on the screen's GL thread. */
typedef void *tr_egl_surface_t;
tr_egl_surface_t tr_gl_surface_create(void *native_window);
void tr_gl_surface_destroy(tr_egl_surface_t surface);
bool tr_gl_draw(tr_egl_surface_t surface, int width, int height, int64_t pts_us);
/* The encoder in use by the capture whose frame is being handled; stopped together with it. */
void tr_screen_note_encoder(tr_encoder_t *enc);
void tr_screen_forget_encoder(tr_encoder_t *enc);
void tr_encoder_halt(tr_encoder_t *enc);
