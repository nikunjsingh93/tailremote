#include "tr_outmode.h"

#include "tr_capture.h"
#include "tr_json.h"
#include "tr_proc.h"
#include "tr_settings.h"
#include "capture/tr_portal_session.h"
#ifdef TAILREMOTE_HAS_X11
#include "tr_x11.h"
#endif

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    MAX_RECORDS     = 8,
    MAX_ADDED       = 16,
    KDE_TIMEOUT_MS  = 4000,
    KDE_MAX_BYTES   = 1024 * 1024,
    KDE_SETTLE_TRIES = 25, /* x 100 ms */
};

static const tr_outmode_t *find_size(const tr_outmode_info_t *info, int32_t w, int32_t h) {
    for (int i = 0; i < info->count; ++i) {
        if (info->modes[i].width == w && info->modes[i].height == h) return &info->modes[i];
    }
    return NULL;
}

/* ---- KDE Plasma ---- */

typedef struct {
    int id;
    bool sideways;
    tr_jv_t *root;
    const tr_jv_t *out;
} kde_t;

static bool kde_session(void) {
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    return desktop && strstr(desktop, "KDE") && tr_proc_find_in_path("kscreen-doctor");
}

static bool kde_open(kde_t *k, const char *id) {
    memset(k, 0, sizeof(*k));
    const char *argv[] = {"kscreen-doctor", "-j", NULL};
    char *buf = NULL;
    size_t len = 0;
    int code = -1;
    if (tr_proc_capture(argv, KDE_TIMEOUT_MS, KDE_MAX_BYTES, false, &buf, &len, &code) == 0 && code == 0) {
        k->root = tr_json_parse(buf, len);
    }
    free(buf);
    const tr_jv_t *outs = tr_jv_get(k->root, "outputs");
    for (size_t i = 0; i < tr_jv_len(outs); ++i) {
        const tr_jv_t *o = tr_jv_at(outs, i);
        const char *name = tr_jv_str(tr_jv_get(o, "name"), "");
        if (strcmp(name, id) != 0 || !tr_jv_bool(tr_jv_get(o, "enabled"), false)) continue;
        int64_t rot = tr_jv_i64(tr_jv_get(o, "rotation"), 1);
        k->id = (int)tr_jv_i64(tr_jv_get(o, "id"), 0);
        k->sideways = rot == 2 || rot == 8;
        k->out = o;
        return true;
    }
    tr_json_free(k->root);
    memset(k, 0, sizeof(*k));
    return false;
}

static tr_outmode_t kde_mode(const kde_t *k, const tr_jv_t *m) {
    const tr_jv_t *size = tr_jv_get(m, "size");
    int32_t w = (int32_t)tr_jv_i64(tr_jv_get(size, "width"), 0);
    int32_t h = (int32_t)tr_jv_i64(tr_jv_get(size, "height"), 0);
    double hz = tr_jv_num(tr_jv_get(m, "refreshRate"), 0.0);
    return (tr_outmode_t){.width = k->sideways ? h : w, .height = k->sideways ? w : h,
                          .mhz = (int32_t)(hz * 1000.0 + 0.5)};
}

static bool kde_info(const char *id, int32_t want_mhz, tr_outmode_info_t *out) {
    memset(out, 0, sizeof(*out));
    kde_t k;
    if (!kde_open(&k, id)) return false;
    const tr_jv_t *modes = tr_jv_get(k.out, "modes");
    const char *cur = tr_jv_str(tr_jv_get(k.out, "currentModeId"), "");
    for (size_t i = 0; i < tr_jv_len(modes); ++i) {
        const tr_jv_t *m = tr_jv_at(modes, i);
        if (strcmp(tr_jv_str(tr_jv_get(m, "id"), ""), cur) == 0) out->cur = kde_mode(&k, m);
    }
    if (want_mhz <= 0) want_mhz = out->cur.mhz;
    for (size_t i = 0; i < tr_jv_len(modes); ++i) {
        tr_outmode_t m = kde_mode(&k, tr_jv_at(modes, i));
        tr_outmode_add(out, m.width, m.height, m.mhz, want_mhz);
        /* KWin can also be given sizes of its own, as long as they fit the panel. */
        if (m.width > out->max_width) out->max_width = m.width;
        if (m.height > out->max_height) out->max_height = m.height;
    }
    tr_outmode_sort(out);
    out->custom = !k.sideways;
    tr_json_free(k.root);
    return out->cur.width > 0;
}

static bool kde_run(const char *arg) {
    const char *argv[] = {"kscreen-doctor", arg, NULL};
    int code = -1;
    return tr_proc_capture(argv, KDE_TIMEOUT_MS, KDE_MAX_BYTES, true, NULL, NULL, &code) == 0 && code == 0;
}

/* Id of the mode of this size nearest to mhz, "" if there is none. */
static void kde_find_mode(const kde_t *k, const tr_outmode_t *want, char *out, size_t cap) {
    out[0] = '\0';
    int32_t best = INT32_MAX;
    const tr_jv_t *modes = tr_jv_get(k->out, "modes");
    for (size_t i = 0; i < tr_jv_len(modes); ++i) {
        const tr_jv_t *jm = tr_jv_at(modes, i);
        tr_outmode_t m = kde_mode(k, jm);
        int32_t off = abs(m.mhz - want->mhz);
        if (m.width == want->width && m.height == want->height && off < best) {
            best = off;
            snprintf(out, cap, "%s", tr_jv_str(tr_jv_get(jm, "id"), ""));
        }
    }
}

/* The JSON does not number custom modes, so read "  <index>: <w>x<h>@..." from the listing. */
static bool kde_remove_one(const char *id, const tr_outmode_t *sizes, int count) {
    const char *argv[] = {"kscreen-doctor", "-o", NULL};
    char *buf = NULL;
    int code = -1;
    if (tr_proc_capture(argv, KDE_TIMEOUT_MS, KDE_MAX_BYTES, false, &buf, NULL, &code) != 0 || !buf) {
        free(buf);
        return false;
    }
    bool ours = false, list = false;
    int out_id = -1, found = -1;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && found < 0; line = strtok_r(NULL, "\n", &save)) {
        char text[256];
        size_t n = 0;
        for (const char *p = line; *p && n + 1 < sizeof(text); ++p) {
            if (*p == '\033') {
                while (*p && *p != 'm') ++p;
                if (!*p) break;
            } else if (n > 0 || (*p != ' ' && *p != '\t')) {
                text[n++] = *p;
            }
        }
        text[n] = '\0';
        char name[64];
        int index, mw, mh;
        if (sscanf(text, "Output: %d %63s", &index, name) == 2) {
            ours = strcmp(name, id) == 0;
            out_id = index;
            list = false;
        } else if (strncmp(text, "Custom modes:", 13) == 0) {
            list = true;
        } else if (list && sscanf(text, "%d: %dx%d@", &index, &mw, &mh) == 3) {
            for (int i = 0; ours && i < count; ++i) {
                if (mw == sizes[i].width && mh == sizes[i].height) found = index;
            }
        } else {
            list = false;
        }
    }
    free(buf);
    if (found < 0) return false;
    char arg[96];
    snprintf(arg, sizeof(arg), "output.%d.removeCustomMode.%d", out_id, found);
    return kde_run(arg);
}

/* Only while a normal mode is on: editing the list makes KWin add the mode in use once more,
 * which is also why the same size can be listed several times. */
static void kde_remove_custom(const char *id, const tr_outmode_t *sizes, int count) {
    for (int i = 0; count > 0 && i < 2 * MAX_ADDED && kde_remove_one(id, sizes, count); ++i) {
        usleep(200000);
    }
}

static bool kde_apply(const char *id, const tr_outmode_t *size) {
    kde_t k;
    char mode_id[32] = {0}, arg[128];
    if (!kde_open(&k, id)) return false;
    kde_find_mode(&k, size, mode_id, sizeof(mode_id));
    if (!mode_id[0] && size->custom) {
        snprintf(arg, sizeof(arg), "output.%d.addCustomMode.%d.%d.%d.reduced",
                 k.id, size->width, size->height, size->mhz > 0 ? size->mhz : 60000);
        bool added = kde_run(arg);
        for (int i = 0; added && i < KDE_SETTLE_TRIES && !mode_id[0]; ++i) {
            if (i > 0) usleep(100000);
            tr_json_free(k.root);
            if (!kde_open(&k, id)) return false;
            kde_find_mode(&k, size, mode_id, sizeof(mode_id));
        }
    }
    int out_id = k.id;
    tr_json_free(k.root);
    if (!mode_id[0]) return false;
    snprintf(arg, sizeof(arg), "output.%d.mode.%s", out_id, mode_id);
    if (!kde_run(arg)) return false;
    for (int i = 0; i < KDE_SETTLE_TRIES; ++i) {
        tr_outmode_info_t now;
        if (kde_info(id, 0, &now) && now.cur.width == size->width && now.cur.height == size->height) {
            return true;
        }
        usleep(100000);
    }
    return false;
}

/* ---- backend choice ---- */

typedef enum { BACKEND_NONE, BACKEND_X11, BACKEND_KDE } backend_t;

static backend_t pick_backend(void) {
    if (kde_session() && tr_capture_detect_backend() == TR_CAPTURE_BACKEND_PORTAL) return BACKEND_KDE;
#ifdef TAILREMOTE_HAS_X11
    if (tr_x11_active()) return BACKEND_X11;
#endif
    return BACKEND_NONE;
}

static bool query(backend_t b, const char *id, int32_t want_mhz, tr_outmode_info_t *out) {
    if (b == BACKEND_KDE) return kde_info(id, want_mhz, out);
#ifdef TAILREMOTE_HAS_X11
    if (b == BACKEND_X11) return tr_x11_outmode_info(id, want_mhz, out);
#endif
    return false;
}

/* orig is the monitor's normal mode, which a squeezed desktop keeps using on X11. */
static bool apply(backend_t b, const char *id, const tr_outmode_t *size, const tr_outmode_t *orig) {
    if (b == BACKEND_KDE) return kde_apply(id, size);
#ifdef TAILREMOTE_HAS_X11
    if (b == BACKEND_X11) return tr_x11_outmode_apply(id, size, size->custom ? orig : size);
#endif
    (void)orig;
    return false;
}

/* ---- what we changed ---- */

typedef struct {
    char id[64];
    tr_outmode_t orig;
    tr_outmode_t now;
    tr_outmode_t added[MAX_ADDED]; /* sizes put on KDE's list, to take away again */
    int n_added;
} record_t;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static record_t g_rec[MAX_RECORDS];
static int g_count;
static bool g_loaded;

static bool record_path(char *out, size_t cap) {
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/monitor_restore.json", dir);
    return n > 0 && (size_t)n < cap;
}

static void write_mode(tr_jb_t *jb, const char *key, const tr_outmode_t *m) {
    tr_jb_kv_obj_begin(jb, key);
    tr_jb_kv_int(jb, "width", m->width);
    tr_jb_kv_int(jb, "height", m->height);
    tr_jb_kv_int(jb, "mhz", m->mhz);
    tr_jb_kv_bool(jb, "custom", m->custom);
    tr_jb_obj_end(jb);
}

static tr_outmode_t read_mode(const tr_jv_t *v) {
    return (tr_outmode_t){.width = (int32_t)tr_jv_i64(tr_jv_get(v, "width"), 0),
                          .height = (int32_t)tr_jv_i64(tr_jv_get(v, "height"), 0),
                          .mhz = (int32_t)tr_jv_i64(tr_jv_get(v, "mhz"), 0),
                          .custom = tr_jv_bool(tr_jv_get(v, "custom"), false)};
}

static bool save_locked(void) {
    char path[PATH_MAX];
    if (!record_path(path, sizeof(path))) return false;
    if (g_count == 0) {
        (void)unlink(path);
        return true;
    }
    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_arr_begin(&jb);
    for (int i = 0; i < g_count; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", g_rec[i].id);
        write_mode(&jb, "original", &g_rec[i].orig);
        write_mode(&jb, "now", &g_rec[i].now);
        tr_jb_kv_arr_begin(&jb, "added");
        for (int j = 0; j < g_rec[i].n_added; ++j) {
            tr_jb_int(&jb, g_rec[i].added[j].width);
            tr_jb_int(&jb, g_rec[i].added[j].height);
        }
        tr_jb_arr_end(&jb);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);
    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    bool ok = json && tr_settings_write_atomic_0600(path, json, len);
    free(json);
    return ok;
}

static void load_locked(void) {
    if (g_loaded) return;
    g_loaded = true;
    char path[PATH_MAX], buf[16384];
    if (!record_path(path, sizeof(path))) return;
    FILE *f = fopen(path, "re");
    if (!f) return;
    size_t len = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    tr_jv_t *root = tr_json_parse(buf, len);
    for (size_t i = 0; i < tr_jv_len(root) && g_count < MAX_RECORDS; ++i) {
        const tr_jv_t *v = tr_jv_at(root, i);
        record_t r;
        memset(&r, 0, sizeof(r));
        snprintf(r.id, sizeof(r.id), "%s", tr_jv_str(tr_jv_get(v, "id"), ""));
        r.orig = read_mode(tr_jv_get(v, "original"));
        r.now = read_mode(tr_jv_get(v, "now"));
        const tr_jv_t *added = tr_jv_get(v, "added");
        for (size_t j = 0; j + 1 < tr_jv_len(added) && r.n_added < MAX_ADDED; j += 2) {
            r.added[r.n_added++] = (tr_outmode_t){
                .width = (int32_t)tr_jv_i64(tr_jv_at(added, j), 0),
                .height = (int32_t)tr_jv_i64(tr_jv_at(added, j + 1), 0)};
        }
        if (r.id[0] && r.orig.width > 0 && r.orig.height > 0) g_rec[g_count++] = r;
    }
    tr_json_free(root);
}

static record_t *record_locked(const char *id) {
    load_locked();
    for (int i = 0; i < g_count; ++i) {
        if (strcmp(g_rec[i].id, id) == 0) return &g_rec[i];
    }
    return NULL;
}

static void forget_locked(record_t *r) {
    *r = g_rec[--g_count];
    (void)save_locked();
}

/* ---- public ---- */

bool tr_outmode_supported(void) {
    return pick_backend() != BACKEND_NONE;
}

bool tr_outmode_info(const char *id, tr_outmode_info_t *out) {
    pthread_mutex_lock(&g_mu);
    const record_t *r = record_locked(id);
    bool ok = query(pick_backend(), id, r ? r->orig.mhz : 0, out);
    /* A desktop someone else squeezed is theirs: offer nothing. */
    if (ok && !r && out->rescaled) {
        out->count = 0;
        out->custom = false;
    }
    pthread_mutex_unlock(&g_mu);
    return ok;
}

/* A squeezed desktop can come out a pixel off. */
static bool same_size(const tr_outmode_t *a, const tr_outmode_t *b) {
    return abs(a->width - b->width) <= 2 && abs(a->height - b->height) <= 2;
}

static tr_outmode_result_t restore_locked(backend_t b, record_t *r, bool only_ours) {
    tr_outmode_info_t info;
    if (!query(b, r->id, r->orig.mhz, &info)) return TR_OUTMODE_FAILED;
    bool ours = same_size(&info.cur, &r->now);
    bool there = same_size(&info.cur, &r->orig) && info.rescaled == r->orig.custom;
    if (!there && (ours || !only_ours)) {
        if (!apply(b, r->id, &r->orig, &r->orig)) return TR_OUTMODE_FAILED;
        fprintf(stderr, "[display] %s back to %dx%d\n", r->id, r->orig.width, r->orig.height);
    }
    if (b == BACKEND_KDE) kde_remove_custom(r->id, r->added, r->n_added);
    forget_locked(r);
    return TR_OUTMODE_OK;
}

tr_outmode_result_t tr_outmode_set(const char *id, int32_t width, int32_t height) {
    if (!id || !id[0] || strlen(id) >= sizeof(g_rec[0].id)) return TR_OUTMODE_UNSUPPORTED;
    pthread_mutex_lock(&g_mu);
    tr_outmode_result_t rc = TR_OUTMODE_UNSUPPORTED;
    backend_t b = pick_backend();
    record_t *r = record_locked(id);
    tr_outmode_info_t info;
    if (b == BACKEND_NONE || !query(b, id, r ? r->orig.mhz : 0, &info) || (!r && info.rescaled)) goto out;
    if (r && width == r->orig.width && height == r->orig.height) {
        rc = restore_locked(b, r, false);
        goto out;
    }
    if (width == info.cur.width && height == info.cur.height) {
        rc = TR_OUTMODE_OK;
        goto out;
    }
    const tr_outmode_t *listed = find_size(&info, width, height);
    tr_outmode_t want = {.width = width, .height = height, .custom = true,
                         .mhz = r ? r->orig.mhz : info.cur.mhz};
    if (listed) {
        want = *listed;
    } else if (!info.custom || width < TR_OUTMODE_MIN_W || height < TR_OUTMODE_MIN_H || (width & 1) || (height & 1) ||
               width > info.max_width || height > info.max_height) {
        goto out;
    }
    bool fresh = r == NULL;
    if (fresh && g_count >= MAX_RECORDS) goto out;
    if (fresh) {
        r = &g_rec[g_count++];
        memset(r, 0, sizeof(*r));
        snprintf(r->id, sizeof(r->id), "%s", id);
        r->orig = info.cur;
    }
    const tr_outmode_t before = r->now;
    rc = TR_OUTMODE_FAILED;
    r->now = want;
    if (b == BACKEND_KDE && !listed) {
        if (r->n_added >= MAX_ADDED) goto undo;
        r->added[r->n_added++] = want;
    }
    /* On disk first: without a way back, leave the monitor alone. */
    if (save_locked() && apply(b, id, &want, &r->orig)) {
        rc = TR_OUTMODE_OK;
        fprintf(stderr, "[display] %s to %dx%d\n", id, width, height);
        goto out;
    }
    if (fresh && b == BACKEND_KDE) kde_remove_custom(id, r->added, r->n_added);
undo:
    r->now = before; /* keeps any size already added on record, to be tidied later */
    if (fresh) g_count--;
    (void)save_locked();
out:
    pthread_mutex_unlock(&g_mu);
    return rc;
}

tr_outmode_result_t tr_outmode_restore(const char *id) {
    pthread_mutex_lock(&g_mu);
    record_t *r = record_locked(id);
    tr_outmode_result_t rc = r ? restore_locked(pick_backend(), r, false) : TR_OUTMODE_OK;
    pthread_mutex_unlock(&g_mu);
    return rc;
}

bool tr_outmode_changed(const char *id) {
    pthread_mutex_lock(&g_mu);
    load_locked();
    bool yes = id ? record_locked(id) != NULL : g_count > 0;
    pthread_mutex_unlock(&g_mu);
    return yes;
}

void tr_outmode_restore_all(void) {
    pthread_mutex_lock(&g_mu);
    load_locked();
    if (g_count > 0) {
        backend_t b = pick_backend();
        for (int i = g_count - 1; i >= 0; --i) (void)restore_locked(b, &g_rec[i], true);
    }
    pthread_mutex_unlock(&g_mu);
}
