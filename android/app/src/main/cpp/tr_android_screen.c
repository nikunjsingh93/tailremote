/* The phone's screen as a TailRemote capture source.
 *
 * Android draws the screen into a texture. One thread takes each new picture and hands it to every
 * viewer's encoder, scaled as that viewer needs. Because the last picture stays in the texture, a
 * still screen can be sent again whenever a viewer joins or asks for a key frame. */
#include "tr_android.h"
#include "tr_capture.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_CAPTURES 16
#define IDLE_REPEAT_US 250000 /* a still screen: answers key frame requests and sharpens the picture */
#ifndef EGL_RECORDABLE_ANDROID
#define EGL_RECORDABLE_ANDROID 0x3142
#endif

struct tr_capture {
    tr_frame_cb on_frame;
    void *userdata;
    int fps;
    bool running;
    bool in_callback;
    bool dirty;  /* there is a newer picture than the one sent last */
    bool settle; /* send a picture now, new or not */
    int64_t last_us;
    tr_encoder_t *enc;
};

static struct {
    pthread_mutex_t mu;
    pthread_cond_t wake; /* for the GL thread */
    pthread_cond_t done; /* for threads waiting for it */
    pthread_once_t once;
    bool started;
    jobject wanted;   /* SurfaceTexture to show, or NULL */
    jobject attached; /* the one the GL thread uses now */
    int width, height, hz;
    bool frame_ready;
    bool have_picture;
    tr_capture_t *caps[MAX_CAPTURES];
    tr_egl_surface_t doomed;
} S = {.mu = PTHREAD_MUTEX_INITIALIZER, .once = PTHREAD_ONCE_INIT};

static pthread_t g_gl_thread;
static tr_capture_t *g_current; /* GL thread only */

static EGLDisplay g_dpy = EGL_NO_DISPLAY;
static EGLConfig g_config;
static EGLContext g_ctx = EGL_NO_CONTEXT;
static EGLSurface g_idle = EGL_NO_SURFACE;
static PFNEGLPRESENTATIONTIMEANDROIDPROC g_set_time;
static GLuint g_texture, g_program;
static GLint g_u_matrix;
static float g_matrix[16];
static jmethodID g_m_attach, g_m_detach, g_m_update, g_m_matrix;
static jfloatArray g_matrix_array;

int64_t tr_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

/* ---- drawing ---- */

static GLuint compile(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {0};
        glGetShaderInfoLog(sh, sizeof(log) - 1, NULL, log);
        TR_LOGE("shader: %s", log);
    }
    return sh;
}

static bool gl_init(void) {
    static const EGLint cfg_attr[] = {
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RECORDABLE_ANDROID, 1, EGL_NONE};
    static const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    static const EGLint pb_attr[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLint n = 0;
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, NULL, NULL) ||
        !eglChooseConfig(g_dpy, cfg_attr, &g_config, 1, &n) || n < 1) {
        return false;
    }
    g_ctx = eglCreateContext(g_dpy, g_config, EGL_NO_CONTEXT, ctx_attr);
    g_idle = eglCreatePbufferSurface(g_dpy, g_config, pb_attr);
    if (g_ctx == EGL_NO_CONTEXT || g_idle == EGL_NO_SURFACE ||
        !eglMakeCurrent(g_dpy, g_idle, g_idle, g_ctx)) {
        return false;
    }
    g_set_time = (PFNEGLPRESENTATIONTIMEANDROIDPROC)eglGetProcAddress("eglPresentationTimeANDROID");

    g_program = glCreateProgram();
    glAttachShader(g_program, compile(GL_VERTEX_SHADER,
        "attribute vec2 p; uniform mat4 m; varying highp vec2 uv;"
        "void main(){ gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); uv = (m * vec4(p, 0.0, 1.0)).xy; }"));
    glAttachShader(g_program, compile(GL_FRAGMENT_SHADER,
        "#extension GL_OES_EGL_image_external : require\n"
        "precision mediump float; varying highp vec2 uv; uniform samplerExternalOES t;"
        "void main(){ gl_FragColor = vec4(texture2D(t, uv).rgb, 1.0); }"));
    glBindAttribLocation(g_program, 0, "p");
    glLinkProgram(g_program);
    GLint ok = 0;
    glGetProgramiv(g_program, GL_LINK_STATUS, &ok);
    if (!ok) return false;
    g_u_matrix = glGetUniformLocation(g_program, "m");

    static const GLfloat quad[] = {0, 0, 1, 0, 0, 1, 1, 1};
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    return true;
}

tr_egl_surface_t tr_gl_surface_create(void *native_window) {
    static const EGLint none[] = {EGL_NONE};
    EGLSurface s = eglCreateWindowSurface(g_dpy, g_config, (EGLNativeWindowType)native_window, none);
    return s == EGL_NO_SURFACE ? NULL : (tr_egl_surface_t)s;
}

static void gl_surface_destroy_here(tr_egl_surface_t s) {
    eglMakeCurrent(g_dpy, g_idle, g_idle, g_ctx);
    eglDestroySurface(g_dpy, (EGLSurface)s);
}

void tr_gl_surface_destroy(tr_egl_surface_t s) {
    if (!s) return;
    if (pthread_equal(pthread_self(), g_gl_thread)) {
        gl_surface_destroy_here(s);
        return;
    }
    pthread_mutex_lock(&S.mu);
    while (S.doomed) pthread_cond_wait(&S.done, &S.mu);
    S.doomed = s;
    pthread_cond_signal(&S.wake);
    while (S.doomed == s) pthread_cond_wait(&S.done, &S.mu);
    pthread_mutex_unlock(&S.mu);
}

bool tr_gl_draw(tr_egl_surface_t surface, int width, int height, int64_t pts_us) {
    EGLSurface s = (EGLSurface)surface;
    if (!eglMakeCurrent(g_dpy, s, s, g_ctx)) return false;
    glViewport(0, 0, width, height);
    glUseProgram(g_program);
    glUniformMatrix4fv(g_u_matrix, 1, GL_FALSE, g_matrix);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, g_texture);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (g_set_time) g_set_time(g_dpy, s, (EGLnsecsANDROID)pts_us * 1000);
    return eglSwapBuffers(g_dpy, s) == EGL_TRUE;
}

/* ---- the GL thread ---- */

static bool java_failed(JNIEnv *env) {
    if (!(*env)->ExceptionCheck(env)) return false;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return true;
}

static void switch_texture(JNIEnv *env) { /* S.mu held */
    if (S.attached) {
        (*env)->CallVoidMethod(env, S.attached, g_m_detach); /* also deletes the texture */
        java_failed(env);
        (*env)->DeleteGlobalRef(env, S.attached);
        S.attached = NULL;
    }
    S.have_picture = false;
    if (S.wanted) {
        glGenTextures(1, &g_texture);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, g_texture);
        (*env)->CallVoidMethod(env, S.wanted, g_m_attach, (jint)g_texture);
        java_failed(env);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        S.attached = S.wanted;
        S.frame_ready = true; /* one may have arrived already */
    }
}

static void take_picture(JNIEnv *env) {
    (*env)->CallVoidMethod(env, S.attached, g_m_update);
    if (java_failed(env)) return;
    (*env)->CallVoidMethod(env, S.attached, g_m_matrix, g_matrix_array);
    (*env)->GetFloatArrayRegion(env, g_matrix_array, 0, 16, g_matrix);
}

/* When this capture should send again, given what it has. */
static int64_t due_at(const tr_capture_t *c) {
    if (c->settle || c->last_us == 0) return 0;
    if (!c->dirty) return c->last_us + IDLE_REPEAT_US;
    return c->last_us + 1500000 / c->fps; /* a picture that came too early for this frame rate */
}

static void *gl_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "tr-screen");
    JNIEnv *env = tr_jni_env();
    bool ok = gl_init();
    if (!ok) TR_LOGE("Could not start graphics: 0x%x", eglGetError());

    pthread_mutex_lock(&S.mu);
    for (;;) {
        if (S.doomed) {
            gl_surface_destroy_here(S.doomed);
            S.doomed = NULL;
            pthread_cond_broadcast(&S.done);
        }
        if (S.wanted != S.attached) {
            if (ok) {
                switch_texture(env);
            } else {
                if (S.wanted) (*env)->DeleteGlobalRef(env, S.wanted);
                S.wanted = NULL;
            }
            pthread_cond_broadcast(&S.done);
        }
        bool fresh = false;
        if (S.attached && S.frame_ready) {
            S.frame_ready = false;
            take_picture(env);
            S.have_picture = fresh = true;
        }

        int64_t next = INT64_MAX;
        bool worked = false;
        for (int i = 0; i < MAX_CAPTURES && S.attached && S.have_picture; ++i) {
            tr_capture_t *c = S.caps[i];
            if (!c || !c->running) continue;
            int64_t now = tr_now_us();
            if (fresh) c->dirty = true;
            bool send = now >= due_at(c) || (fresh && now - c->last_us >= 800000 / c->fps);
            if (send) {
                c->dirty = c->settle = false;
                c->last_us = now;
                c->in_callback = true;
                tr_frame_t f;
                memset(&f, 0, sizeof(f));
                f.width = (uint32_t)S.width;
                f.height = (uint32_t)S.height;
                f.dmabuf_fd = -1;
                f.pts_us = now;
                f.is_settle = !fresh;
                pthread_mutex_unlock(&S.mu);
                g_current = c;
                c->on_frame(&f, c->userdata);
                g_current = NULL;
                pthread_mutex_lock(&S.mu);
                c->in_callback = false;
                pthread_cond_broadcast(&S.done);
                worked = true;
            }
            if (c == S.caps[i] && c->running) {
                int64_t at = due_at(c);
                if (at < next) next = at;
            }
        }
        if (S.doomed || S.wanted != S.attached || S.frame_ready) continue;
        if (next == INT64_MAX) {
            pthread_cond_wait(&S.wake, &S.mu);
        } else if (!worked || next > tr_now_us()) {
            struct timespec ts = {.tv_sec = next / 1000000, .tv_nsec = (next % 1000000) * 1000};
            pthread_cond_timedwait(&S.wake, &S.mu, &ts);
        }
    }
    return NULL;
}

static void start_once(void) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&S.wake, &a);
    pthread_cond_init(&S.done, &a);
    pthread_condattr_destroy(&a);

    JNIEnv *env = tr_jni_env();
    jclass c = (*env)->FindClass(env, "android/graphics/SurfaceTexture");
    g_m_attach = (*env)->GetMethodID(env, c, "attachToGLContext", "(I)V");
    g_m_detach = (*env)->GetMethodID(env, c, "detachFromGLContext", "()V");
    g_m_update = (*env)->GetMethodID(env, c, "updateTexImage", "()V");
    g_m_matrix = (*env)->GetMethodID(env, c, "getTransformMatrix", "([F)V");
    jfloatArray arr = (*env)->NewFloatArray(env, 16);
    g_matrix_array = (*env)->NewGlobalRef(env, arr);
    pthread_create(&g_gl_thread, NULL, gl_thread, NULL);
}

void tr_screen_attach(jobject surface_texture, int width, int height, int refresh_hz) {
    pthread_once(&S.once, start_once);
    jobject ref = (*tr_jni_env())->NewGlobalRef(tr_jni_env(), surface_texture);
    pthread_mutex_lock(&S.mu);
    S.width = width;
    S.height = height;
    S.hz = refresh_hz;
    S.wanted = ref;
    pthread_cond_signal(&S.wake);
    while (S.wanted == ref && S.attached != ref) pthread_cond_wait(&S.done, &S.mu);
    pthread_mutex_unlock(&S.mu);
}

void tr_screen_resize(int width, int height, int refresh_hz) {
    pthread_mutex_lock(&S.mu);
    S.width = width;
    S.height = height;
    S.hz = refresh_hz;
    pthread_mutex_unlock(&S.mu);
}

void tr_screen_detach(void) {
    pthread_mutex_lock(&S.mu);
    if (S.wanted || S.attached) {
        S.wanted = NULL;
        pthread_cond_signal(&S.wake);
        while (!S.wanted && S.attached) pthread_cond_wait(&S.done, &S.mu);
    }
    pthread_mutex_unlock(&S.mu);
}

/* Nobody is watching: forget the picture, so that the next viewer never starts on an old one. */
void tr_screen_pause(void) {
    pthread_mutex_lock(&S.mu);
    S.have_picture = S.frame_ready = false;
    pthread_mutex_unlock(&S.mu);
}

void tr_screen_frame_available(void) {
    pthread_mutex_lock(&S.mu);
    S.frame_ready = true;
    pthread_cond_signal(&S.wake);
    pthread_mutex_unlock(&S.mu);
}

void tr_screen_note_encoder(tr_encoder_t *enc) {
    if (g_current) {
        pthread_mutex_lock(&S.mu);
        g_current->enc = enc;
        pthread_mutex_unlock(&S.mu);
    }
}

void tr_screen_forget_encoder(tr_encoder_t *enc) {
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < MAX_CAPTURES; ++i) {
        if (S.caps[i] && S.caps[i]->enc == enc) S.caps[i]->enc = NULL;
    }
    pthread_mutex_unlock(&S.mu);
}

/* ---- the capture interface used by the shared host code ---- */

int tr_capture_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out < 1) return 0;
    pthread_mutex_lock(&S.mu);
    bool on = S.wanted != NULL;
    int w = S.width, h = S.height, hz = S.hz;
    pthread_mutex_unlock(&S.mu);
    if (!on) return 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->id, sizeof(out->id), "screen");
    snprintf(out->name, sizeof(out->name), "Screen");
    out->width = w;
    out->height = h;
    out->refresh_hz = hz;
    out->scale = 1.0f;
    out->primary = true;
    return 1;
}

tr_capture_t *tr_capture_create(const char *display_id, int target_fps, tr_frame_cb on_frame,
                                void *userdata) {
    (void)display_id;
    tr_capture_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->on_frame = on_frame;
    c->userdata = userdata;
    c->fps = target_fps > 0 ? target_fps : 60;
    return c;
}

int tr_capture_start(tr_capture_t *c) {
    if (!c) return -1;
    int rc = -1;
    pthread_mutex_lock(&S.mu);
    for (int i = 0; i < MAX_CAPTURES && S.wanted; ++i) {
        if (S.caps[i]) continue;
        S.caps[i] = c;
        c->running = c->settle = true;
        pthread_cond_signal(&S.wake);
        rc = 0;
        break;
    }
    pthread_mutex_unlock(&S.mu);
    return rc;
}

void tr_capture_stop(tr_capture_t *c) {
    if (!c) return;
    pthread_mutex_lock(&S.mu);
    c->running = false;
    while (c->in_callback) pthread_cond_wait(&S.done, &S.mu);
    for (int i = 0; i < MAX_CAPTURES; ++i) {
        if (S.caps[i] == c) S.caps[i] = NULL;
    }
    tr_encoder_t *enc = c->enc;
    c->enc = NULL;
    pthread_mutex_unlock(&S.mu);
    /* No packet may arrive after this returns: the connection it would use goes away next. */
    if (enc) tr_encoder_halt(enc);
}

void tr_capture_destroy(tr_capture_t *c) {
    if (!c) return;
    tr_capture_stop(c);
    free(c);
}

void tr_capture_set_fps(tr_capture_t *c, int fps) {
    if (!c || fps <= 0) return;
    pthread_mutex_lock(&S.mu);
    c->fps = fps;
    pthread_mutex_unlock(&S.mu);
}

void tr_capture_request_settle(tr_capture_t *c) {
    if (!c) return;
    pthread_mutex_lock(&S.mu);
    c->settle = true;
    pthread_cond_signal(&S.wake);
    pthread_mutex_unlock(&S.mu);
}
