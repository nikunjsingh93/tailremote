/* What the desktop hosts have and a phone does not: monitor modes, extra displays, desktop portals,
 * Tailscale commands, wake on LAN, self-update and virtual game controllers. */
#include "tr_audio.h"
#include "tr_capture.h"
#include "capture/tr_portal_session.h"
#include "tr_host_internal.h"
#include "tr_outmode.h"
#include "tr_wayland_dnd.h"
#include "util/tr_curl.h"
#include "wol/tr_wol.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>

tr_audio_t *tr_audio_create(tr_audio_pkt_cb cb, void *u) { (void)cb; (void)u; return NULL; }
int tr_audio_start(tr_audio_t *a) { (void)a; return -1; }
void tr_audio_stop(tr_audio_t *a) { (void)a; }
void tr_audio_destroy(tr_audio_t *a) { (void)a; }

tr_capture_backend_t tr_capture_detect_backend(void) { return TR_CAPTURE_BACKEND_NONE; }
void tr_capture_disable_dmabuf(tr_capture_t *c) { (void)c; }
int tr_capture_ensure_headless(int w, int h, int fps, float scale, char *n, size_t cap, bool *created) {
    (void)w; (void)h; (void)fps; (void)scale; (void)n; (void)cap; (void)created;
    return -1;
}
int tr_capture_remove_headless(const char *n) { (void)n; return -1; }
int tr_capture_get_drm_render_idx(const tr_capture_t *c) { (void)c; return 0; }
struct tr_portal_session *tr_capture_get_portal_session(tr_capture_t *c) { (void)c; return NULL; }
void tr_capture_set_show_cursor(tr_capture_t *c, bool show) { (void)c; (void)show; }
bool tr_capture_supports_virtual_display(void) { return false; }
tr_portal_vdisp_caps_t tr_portal_detect_vdisp_caps(void) { return (tr_portal_vdisp_caps_t){false, false}; }

/* Copied.kt watches instead. */
int tr_clipboard_watch(int stop_fd, void (*changed)(void *userdata, int emptied), void *userdata) {
    (void)stop_fd; (void)changed; (void)userdata;
    return -2;
}
int tr_drop_target_probe(double x, double y, const char *id, tr_drop_target_t *out) {
    (void)x; (void)y; (void)id; (void)out;
    return -1;
}
int tr_drop_target_resolve_tracked_window(const char *w, int rx, int ry, int ow, int oh, double *nx,
                                          double *ny, char *d, size_t cap) {
    (void)w; (void)rx; (void)ry; (void)ow; (void)oh; (void)nx; (void)ny; (void)d; (void)cap;
    return -1;
}
tr_wl_dnd_result_t tr_wayland_dnd_drop(double x, double y, const char *id, const char *u, size_t n) {
    (void)x; (void)y; (void)id; (void)u; (void)n;
    return TR_WL_DND_UNAVAILABLE;
}

bool tr_gamepad_available(void) { return false; }
tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn f, void *u) { (void)f; (void)u; return NULL; }
void tr_gamepads_state(tr_gamepads_t *g, int s, const tr_gamepad_state_t *p) { (void)g; (void)s; (void)p; }
void tr_gamepads_release_all(tr_gamepads_t *g) { (void)g; }
void tr_gamepads_close(tr_gamepads_t *g) { (void)g; }
void tr_gamepads_free(tr_gamepads_t *g) { (void)g; }

int tr_omarchy_notify(const char *t, const char *b) { (void)t; (void)b; return 0; }
bool tr_omarchy_read_theme(tr_omarchy_theme_t *out) {
    memset(out, 0, sizeof(*out));
    return false;
}

bool tr_outmode_supported(void) { return false; }
bool tr_outmode_info(const char *id, tr_outmode_info_t *out) { (void)id; (void)out; return false; }
tr_outmode_result_t tr_outmode_set(const char *id, int32_t w, int32_t h) {
    (void)id; (void)w; (void)h;
    return TR_OUTMODE_UNSUPPORTED;
}
tr_outmode_result_t tr_outmode_restore(const char *id) { (void)id; return TR_OUTMODE_UNSUPPORTED; }
bool tr_outmode_changed(const char *id) { (void)id; return false; }
void tr_outmode_restore_all(void) {}

const tr_curl_api_t *tr_curl_get(void) { return NULL; }
size_t tr_curl_write_buf_cb(char *p, size_t s, size_t n, void *u) { (void)p; (void)s; (void)n; (void)u; return 0; }
bool tr_update_fetch(const char *v, const atomic_bool *stop, tr_update_info_t *out) {
    (void)v; (void)stop; (void)out;
    return false;
}
bool tr_update_launch_terminal(const char *v, const char *u, const char *s) { (void)v; (void)u; (void)s; return false; }
void tr_host_handle_peers(tr_host_t *h, tailhttp_conn_t *conn, const tailhttp_req_t *req) {
    (void)h; (void)req;
    tailhttp_send_json(conn, 200, "{\"peers\":[]}", 12, NULL);
}

bool tr_tailscale_is_installed(void) { return false; }
bool tr_tailscale_is_trusted_loopback_proxy(const char *ip, uint16_t p, uint16_t s) { (void)ip; (void)p; (void)s; return false; }
bool tr_tailscale_peer_network_path(const tr_ts_status_t *st, const char *ip, char *out, size_t cap) {
    (void)st; (void)ip;
    if (cap) out[0] = '\0';
    return false;
}
int tr_tailscale_query(tr_ts_status_t *out, uint16_t p) {
    (void)p;
    memset(out, 0, sizeof(*out));
    return -1;
}
bool tr_tailscale_serve_is_active(uint16_t p) { (void)p; return false; }
int tr_tailscale_serve_start(uint16_t l, uint16_t p, char *e, size_t cap) { (void)l; (void)p; (void)e; (void)cap; return -1; }
int tr_tailscale_serve_stop(uint16_t p) { (void)p; return 0; }

/* The phone's own addresses, Wi-Fi first and the mobile network left out. */
size_t tr_tailscale_local_ipv4s(char out[][64], size_t max_out) {
    struct ifaddrs *all = NULL;
    size_t n = 0;
    if (!out || getifaddrs(&all) != 0) return 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (struct ifaddrs *i = all; i && n < max_out; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
            if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
            if (strncmp(i->ifa_name, "rmnet", 5) == 0 || strncmp(i->ifa_name, "ccmni", 5) == 0 ||
                strncmp(i->ifa_name, "pdp", 3) == 0 || strncmp(i->ifa_name, "dummy", 5) == 0) continue;
            bool lan = strncmp(i->ifa_name, "wlan", 4) == 0 || strncmp(i->ifa_name, "eth", 3) == 0;
            if (lan != (pass == 0)) continue;
            if (inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out[n], 64)) n++;
        }
    }
    freeifaddrs(all);
    return n;
}

size_t tr_wol_active_lan_interfaces(tr_lan_iface_t *out, size_t cap) { (void)out; (void)cap; return 0; }
bool tr_wol_cache_find_query(const tr_wol_cached_peer_t *e, size_t n, const char *q, tr_wol_cached_peer_t *out) {
    (void)e; (void)n; (void)q; (void)out;
    return false;
}
size_t tr_wol_cache_load(tr_wol_cached_peer_t *out, size_t cap) { (void)out; (void)cap; return 0; }
bool tr_wol_matches_subnet(const tr_lan_iface_t *i, size_t n, const char *s, const char *ip) {
    (void)i; (void)n; (void)s; (void)ip;
    return false;
}
bool tr_wol_normalize_mac(const char *raw, char out[18]) { (void)raw; (void)out; return false; }
size_t tr_wol_probe_online_peers_deadline(const char *const *ids, const char *const *names,
                                          const char *const *dns, size_t n, int64_t deadline,
                                          tr_wol_online_peer_t *out, size_t cap) {
    (void)ids; (void)names; (void)dns; (void)n; (void)deadline; (void)out; (void)cap;
    return 0;
}
size_t tr_wol_resolve_interfaces(const char *q, const tr_wol_cached_peer_t *c, tr_lan_iface_t *out, size_t cap) {
    (void)q; (void)c; (void)out; (void)cap;
    return 0;
}
int tr_wol_send_magic_packet(const char *mac, const char *b, const tr_lan_iface_t *l, size_t n, char *e,
                             size_t cap, int *status) {
    (void)mac; (void)b; (void)l; (void)n;
    snprintf(e, cap, "Not available on Android");
    *status = 501;
    return -1;
}
void tr_wol_wake_interfaces_deadline(const tr_lan_iface_t *i, size_t n, const char *b,
                                     const tr_wol_online_peer_t *p, size_t pn, const char *name,
                                     const tr_lan_iface_t *l, size_t ln, tr_wol_local_send_fn lf,
                                     tr_wol_relay_send_fn rf, void *ctx, int64_t deadline,
                                     tr_wol_wake_result_t *out) {
    (void)i; (void)n; (void)b; (void)p; (void)pn; (void)name; (void)l; (void)ln; (void)lf; (void)rf;
    (void)ctx; (void)deadline;
    memset(out, 0, sizeof(*out));
    out->http_status = 501;
    snprintf(out->error, sizeof(out->error), "Not available on Android");
}
