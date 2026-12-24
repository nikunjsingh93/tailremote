/* Starts and stops the host for the app, and passes the viewer's input to it. */
#include "tr_android.h"
#include "tr_host.h"
#include "tr_host_internal.h"
#include "tr_input.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static JavaVM *g_vm;
static jclass g_native;
static pthread_key_t g_detach;
static jmethodID g_move, g_button, g_wheel, g_magnify, g_key, g_text, g_release, g_viewers, g_clip;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_host_t *g_host;
static char g_avc[128], g_hevc[128], g_type[16] = "phone";
static char g_name[64] = "android";
static atomic_bool g_accessibility;
static pthread_mutex_t g_copied_mu = PTHREAD_MUTEX_INITIALIZER;
static char *g_copied; /* the text last copied on the phone while somebody watched */
static size_t g_copied_len;

static void detach(void *p) {
    (void)p;
    (*g_vm)->DetachCurrentThread(g_vm);
}

JNIEnv *tr_jni_env(void) {
    JNIEnv *env = NULL;
    if ((*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK) return env;
    if ((*g_vm)->AttachCurrentThreadAsDaemon(g_vm, &env, NULL) != JNI_OK) return NULL;
    pthread_setspecific(g_detach, env);
    return env;
}

const char *tr_android_device_type(void) { return g_type; }
bool tr_android_accessibility(void) { return atomic_load(&g_accessibility); }
const char *tr_android_codec_name(tr_codec_t codec) { return codec == TR_CODEC_HEVC ? g_hevc : g_avc; }

/* The phone's name, used for its address (name.local). Android itself only says "localhost". */
int tr_android_gethostname(char *out, size_t cap) {
    snprintf(out, cap, "%s", g_name);
    return 0;
}

static void copy_string(JNIEnv *env, jstring s, char *out, size_t cap) {
    out[0] = '\0';
    if (!s) return;
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    if (!c) return;
    snprintf(out, cap, "%s", c);
    (*env)->ReleaseStringUTFChars(env, s, c);
}

static void check(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
}

/* ---- called by the app ---- */

static jboolean n_start(JNIEnv *env, jclass c, jstring home, jstring web, jstring name, jstring type,
                        jstring token, jint port, jstring avc, jstring hevc) {
    (void)c;
    char dir[512], web_dir[512], tok[65];
    pthread_mutex_lock(&g_mu);
    if (g_host) {
        pthread_mutex_unlock(&g_mu);
        return JNI_TRUE;
    }
    copy_string(env, home, dir, sizeof(dir));
    copy_string(env, web, web_dir, sizeof(web_dir));
    copy_string(env, name, g_name, sizeof(g_name));
    copy_string(env, type, g_type, sizeof(g_type));
    copy_string(env, token, tok, sizeof(tok));
    copy_string(env, avc, g_avc, sizeof(g_avc));
    copy_string(env, hevc, g_hevc, sizeof(g_hevc));
    setenv("HOME", dir, 1);
    setenv("TMPDIR", dir, 1);
    unsetenv("XDG_CONFIG_HOME");

    tr_host_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.port = (uint16_t)port;
    cfg.web_dir = web_dir;
    cfg.direct_mode = true;
    cfg.direct_token = tok;
    cfg.no_serve = true;
    tr_host_t *h = tr_host_create(&cfg);
    if (h) {
        h->cfg.web_dir = NULL; /* copied by now */
        h->cfg.direct_token = NULL;
        if (tr_host_start(h) != 0) {
            tr_host_destroy(h);
            h = NULL;
        }
    }
    g_host = h;
    pthread_mutex_unlock(&g_mu);
    return h ? JNI_TRUE : JNI_FALSE;
}

static void n_stop(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    pthread_mutex_lock(&g_mu);
    tr_host_t *h = g_host;
    g_host = NULL;
    pthread_mutex_unlock(&g_mu);
    if (h) tr_host_destroy(h);
}

/* The Wi-Fi network changed: publish the new address. */
static void n_network_changed(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    pthread_mutex_lock(&g_mu);
    if (g_host) tr_host_sync_direct_mdns(g_host);
    pthread_mutex_unlock(&g_mu);
}

static void n_accessibility(JNIEnv *env, jclass c, jboolean on) {
    (void)env; (void)c;
    atomic_store(&g_accessibility, on == JNI_TRUE);
}

static void n_screen_attach(JNIEnv *env, jclass c, jobject st, jint w, jint h, jint hz) {
    (void)env; (void)c;
    tr_screen_attach(st, w, h, hz);
}

static void n_screen_resize(JNIEnv *env, jclass c, jint w, jint h, jint hz) {
    (void)env; (void)c;
    tr_screen_resize(w, h, hz);
}

/* Sharing ended: viewers are told, so that the page says so instead of showing a frozen picture. */
static void n_screen_detach(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    tr_screen_detach();
    static const char msg[] = "display-configuration-changed";
    tr_session_t *gone[TR_MAX_SESSIONS];
    int n = 0;
    pthread_mutex_lock(&g_mu);
    tr_host_t *h = g_host;
    if (h) {
        pthread_mutex_lock(&h->mu);
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
            tr_session_t *s = h->sessions[i];
            if (!s) continue;
            if (s->rtc) tailrtc_send_datachannel(s->rtc, msg, sizeof(msg) - 1);
            tr_host_detach_session_locked(h, s);
            gone[n++] = s;
        }
        tr_host_refresh_idle_inhibit_locked(h);
        pthread_mutex_unlock(&h->mu);
        if (n) usleep(150000); /* let the message out */
        for (int i = 0; i < n; ++i) tr_host_teardown_session_resources(gone[i]);
        tr_host_sync_sleep_inhibit(h);
    }
    pthread_mutex_unlock(&g_mu);
}

static void n_screen_pause(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    tr_screen_pause();
}

static void n_frame_available(JNIEnv *env, jclass c) {
    (void)env; (void)c;
    tr_screen_frame_available();
}

static void set_copied(char *text, size_t len) {
    pthread_mutex_lock(&g_copied_mu);
    free(g_copied);
    g_copied = text;
    g_copied_len = len;
    pthread_mutex_unlock(&g_copied_mu);
}

/* Something was copied on the phone. No text: it is not text, or it is a secret. */
static void n_copied(JNIEnv *env, jclass c, jbyteArray utf8) {
    (void)c;
    size_t len = (size_t)(*env)->GetArrayLength(env, utf8);
    if (len > 1000000) return;
    char *text = malloc(len + 1);
    if (!text) return;
    (*env)->GetByteArrayRegion(env, utf8, 0, (jsize)len, (jbyte *)text);
    text[len] = '\0';

    set_copied(text, len);
    pthread_mutex_lock(&g_mu);
    if (g_host) tr_host_clipboard_send(g_host, text, len);
    pthread_mutex_unlock(&g_mu);
}

static const JNINativeMethod k_methods[] = {
    {"start", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
              "ILjava/lang/String;Ljava/lang/String;)Z", (void *)n_start},
    {"stop", "()V", (void *)n_stop},
    {"networkChanged", "()V", (void *)n_network_changed},
    {"accessibility", "(Z)V", (void *)n_accessibility},
    {"screenAttach", "(Landroid/graphics/SurfaceTexture;III)V", (void *)n_screen_attach},
    {"screenResize", "(III)V", (void *)n_screen_resize},
    {"screenDetach", "()V", (void *)n_screen_detach},
    {"screenPause", "()V", (void *)n_screen_pause},
    {"frameAvailable", "()V", (void *)n_frame_available},
    {"copied", "([B)V", (void *)n_copied},
};

__attribute__((visibility("default"))) jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_vm = vm;
    JNIEnv *env = NULL;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    pthread_key_create(&g_detach, detach);
    jclass c = (*env)->FindClass(env, "io/github/nikunjsingh93/tailremote/Native");
    if (!c) return JNI_ERR;
    g_native = (*env)->NewGlobalRef(env, c);
    g_move = (*env)->GetStaticMethodID(env, c, "onMove", "(FF)V");
    g_button = (*env)->GetStaticMethodID(env, c, "onButton", "(IZ)V");
    g_wheel = (*env)->GetStaticMethodID(env, c, "onWheel", "(FF)V");
    g_magnify = (*env)->GetStaticMethodID(env, c, "onMagnify", "(IZFFF)V");
    g_key = (*env)->GetStaticMethodID(env, c, "onKey", "(Ljava/lang/String;ZI)V");
    g_text = (*env)->GetStaticMethodID(env, c, "onText", "([B)V");
    g_release = (*env)->GetStaticMethodID(env, c, "onRelease", "()V");
    g_viewers = (*env)->GetStaticMethodID(env, c, "onViewers", "(Z)V");
    g_clip = (*env)->GetStaticMethodID(env, c, "onClipboard", "([B)Z");
    if ((*env)->ExceptionCheck(env)) return JNI_ERR;
    if ((*env)->RegisterNatives(env, c, k_methods, sizeof(k_methods) / sizeof(k_methods[0])) != JNI_OK) {
        return JNI_ERR;
    }
    return JNI_VERSION_1_6;
}

/* ---- called by the shared host code ---- */

struct tr_input {
    double x, y;
};

tr_input_t *tr_input_create(void) { return calloc(1, sizeof(tr_input_t)); }
tr_input_t *tr_input_create_for_display(const char *id) { (void)id; return tr_input_create(); }
void tr_input_destroy(tr_input_t *in) { free(in); }
void tr_input_set_output(tr_input_t *in, const char *id) { (void)in; (void)id; }
void tr_input_set_portal_session(tr_input_t *in, struct tr_portal_session *p) { (void)in; (void)p; }
void tr_input_set_idle_inhibit(tr_input_t *in, bool active) { (void)in; (void)active; }
void tr_input_mouse_move_rel(tr_input_t *in, double dx, double dy) { (void)in; (void)dx; (void)dy; }

#define CALL(method, ...)                                                   \
    do {                                                                    \
        JNIEnv *env = tr_jni_env();                                         \
        if (!env) break;                                                    \
        (*env)->CallStaticVoidMethod(env, g_native, method, ##__VA_ARGS__); \
        check(env);                                                         \
    } while (0)

void tr_input_mouse_move(tr_input_t *in, double x, double y) {
    if (!in) return;
    in->x = x;
    in->y = y;
    CALL(g_move, (jdouble)x, (jdouble)y);
}

void tr_input_mouse_button(tr_input_t *in, uint32_t button, bool down) {
    if (in && button <= 4) CALL(g_button, (jint)button, (jboolean)down);
}

void tr_input_mouse_wheel(tr_input_t *in, double dx, double dy) {
    if (!in || !isfinite(dx) || !isfinite(dy)) return;
    CALL(g_wheel, (jdouble)fmax(-10000, fmin(10000, dx)), (jdouble)fmax(-10000, fmin(10000, dy)));
}

void tr_input_magnify(tr_input_t *in, tr_magnify_phase_t phase, bool has_pos, double x, double y,
                      double amount) {
    if (in) CALL(g_magnify, (jint)phase, (jboolean)has_pos, (jdouble)x, (jdouble)y, (jdouble)amount);
}

void tr_input_key(tr_input_t *in, const char *code, bool down, uint8_t mods) {
    if (!in || !code) return;
    for (const char *p = code; *p; ++p) {
        if ((unsigned char)*p >= 0x80) return;
    }
    JNIEnv *env = tr_jni_env();
    jstring s = env ? (*env)->NewStringUTF(env, code) : NULL;
    if (!s) return;
    (*env)->CallStaticVoidMethod(env, g_native, g_key, s, (jboolean)down, (jint)mods);
    check(env);
    (*env)->DeleteLocalRef(env, s);
}

static jbyteArray to_bytes(JNIEnv *env, const void *data, size_t len) {
    jbyteArray a = (*env)->NewByteArray(env, (jsize)len);
    if (a) (*env)->SetByteArrayRegion(env, a, 0, (jsize)len, data);
    return a;
}

void tr_input_text(tr_input_t *in, const char *text) {
    JNIEnv *env = tr_jni_env();
    jbyteArray a = in && text && env ? to_bytes(env, text, strlen(text)) : NULL;
    if (!a) return;
    (*env)->CallStaticVoidMethod(env, g_native, g_text, a);
    check(env);
    (*env)->DeleteLocalRef(env, a);
}

void tr_input_release_all(tr_input_t *in) {
    if (in) CALL(g_release);
}

/* What Copied.kt last sent. Android does not let this read the clipboard itself. */
int tr_clipboard_read(char *mime, size_t cap, uint8_t **data, size_t *len) {
    int rc = -1;
    pthread_mutex_lock(&g_copied_mu);
    if (g_copied && (*data = malloc(g_copied_len + 1)) != NULL) {
        memcpy(*data, g_copied, g_copied_len + 1);
        *len = g_copied_len;
        snprintf(mime, cap, "text/plain;charset=utf-8");
        rc = 0;
    }
    pthread_mutex_unlock(&g_copied_mu);
    return rc;
}

int tr_clipboard_write(const char *mime, const uint8_t *data, size_t len) {
    if (!mime || !data || strncmp(mime, "text/plain", 10) != 0 || len > 1000000) return -1;
    JNIEnv *env = tr_jni_env();
    jbyteArray a = env ? to_bytes(env, data, len) : NULL;
    if (!a) return -1;
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_native, g_clip, a);
    check(env);
    (*env)->DeleteLocalRef(env, a);
    return ok ? 0 : -1;
}

/* Someone is watching: keep the screen on and drawing. Nobody is: let it rest. */
void tr_sleep_inhibit_init(tr_sleep_inhibit_t *inh) {
    inh->pid = 0;
    inh->pipe_fd = -1;
}

void tr_sleep_inhibit_set(tr_sleep_inhibit_t *inh, bool active) {
    if ((inh->pid != 0) == active) return;
    inh->pid = active ? 1 : 0;
    if (!active) set_copied(NULL, 0);
    CALL(g_viewers, (jboolean)active);
}
