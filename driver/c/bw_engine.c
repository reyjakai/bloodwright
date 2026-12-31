// bw_engine.c — Full-Parity Native C Browser Session Manager for Bloodwright
// Implements all 20+ Bloodwright / Playwright-parity operations directly over CDP:
// open, snapshot (ARIA + diff + interactive), click, fill, type (pipelined), press,
// hover, select, text, eval (with circular/BigInt fallback), screenshot (+fullPage),
// back, forward, reload, tabs, newTab, switchTab, closeTab, wait, status, listSessions, close.

#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "bw_engine.h"
#include "bw_runtime_js.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <sys/stat.h>
#else
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define _strdup strdup
#endif

// ============================================================================
// Small Helpers
// ============================================================================

static int parse_ref_num(const char *target) {
    if (!target) return -1;
    const char *p = target;
    if (*p == '@') p++;
    if (*p != 'e') return -1;
    p++;
    if (!isdigit((unsigned char)*p)) return -1;
    int val = 0;
    while (*p) {
        if (!isdigit((unsigned char)*p)) return -1;
        val = val * 10 + (*p - '0');
        if (val > 1000000) return -1;
        p++;
    }
    return (val >= 1) ? val : -1;
}

static int is_plain_css(const char *sel) {
    if (!sel) return 1;
    if (strstr(sel, ">>") || strstr(sel, ":has-text(") || strstr(sel, ":visible")) return 0;
    if (strncmp(sel, "text=", 5) == 0 || strncmp(sel, "role=", 5) == 0 ||
        strncmp(sel, "internal:", 9) == 0 ||
        strncmp(sel, "xpath=", 6) == 0 || strncmp(sel, "css=", 4) == 0 ||
        strncmp(sel, "data-testid=", 12) == 0 || strncmp(sel, "data-test-id=", 13) == 0 ||
        strncmp(sel, "data-test=", 10) == 0 || strncmp(sel, "id=", 3) == 0 ||
        strncmp(sel, "nth=", 4) == 0 || strncmp(sel, "visible=", 8) == 0 ||
        strncmp(sel, "//", 2) == 0 || strncmp(sel, "..", 2) == 0) return 0;
    return 1;
}

static int opt_timeout_eng(const BwEngine *e, const BwJson *params) {
    int def_ms = (e && e->user_cfg.has_timeout) ? e->user_cfg.timeout_ms : 30000;
    const BwJson *t = bw_json_get(params, "timeout");
    if (!t || t->type != BW_J_NUM) return def_ms;
    int64_t v = bw_json_i64(t, def_ms);
    if (v <= 0) return 0; // 0 disables timeout
    if (v > 2147483647LL) return 2147483647;
    return (int)v;
}

static const char *opt_session(const BwJson *params) {
    const char *s = bw_json_str(bw_json_get(params, "session"), NULL);
    return (s && s[0]) ? s : "default";
}

static BwTab *tab_create(const char *target_id) {
    BwTab *t = (BwTab *)calloc(1, sizeof(BwTab));
    if (!t) return NULL;
    t->refcount = 1;
    snprintf(t->target_id, sizeof(t->target_id), "%s", target_id);
    snprintf(t->url, sizeof(t->url), "about:blank");
    return t;
}

static void tab_ref(BwTab *t) {
    if (t) t->refcount++;
}

static void tab_unref(BwTab *t) {
    if (!t) return;
    t->refcount--;
    if (t->refcount <= 0) {
        if (t->has_snap) bw_aria_free(&t->last_snap);
        free(t->oopifs);
        free(t->frame_ctxs);
        free(t->ref_ranges);
        free(t->console_ring);
        free(t->net_ring);
        free(t->dialog_ring);
        free(t);
    }
}

static void tab_push_dialog(BwTab *t, const char *type, const char *msg, const char *def_prompt,
                            const char *url, int accepted, const char *prompt_text, double ts) {
    if (!t) return;
    if (!t->dialog_ring) {
        t->dialog_ring = (BwDialogEntry *)calloc(BW_DIALOG_RING_CAP, sizeof(BwDialogEntry));
        if (!t->dialog_ring) return;
    }
    size_t idx = t->dialog_head;
    BwDialogEntry *de = &t->dialog_ring[idx];
    snprintf(de->type, sizeof(de->type), "%s", type ? type : "");
    snprintf(de->message, sizeof(de->message), "%s", msg ? msg : "");
    snprintf(de->default_prompt, sizeof(de->default_prompt), "%s", def_prompt ? def_prompt : "");
    snprintf(de->url, sizeof(de->url), "%s", url ? url : "");
    de->accepted = accepted ? 1 : 0;
    snprintf(de->prompt_text, sizeof(de->prompt_text), "%s", prompt_text ? prompt_text : "");
    de->ts = ts;
    t->dialog_head = (t->dialog_head + 1) % BW_DIALOG_RING_CAP;
    if (t->dialog_count < BW_DIALOG_RING_CAP) t->dialog_count++;
}

static int bw_glob_match(const char *pat, const char *str) {
    if (!pat || !str) return 0;
    if (strcmp(pat, "*") == 0 || strcmp(pat, "**") == 0) return 1;
    const char *p = pat, *s = str;
    const char *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            while (*p == '*') p++;
            star_p = p;
            star_s = s;
        } else if (*p == '?' || *p == *s) {
            p++; s++;
        } else if (star_p) {
            p = star_p;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return (*p == '\0');
}

static int str_ieq_local(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

static int bw_str_has_ctrl(const char *s, size_t len) {
    if (!s) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return 1;
    }
    return 0;
}

static int bw_is_regular_file(const char *path) {
    if (!path || !path[0]) return 0;
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st) != 0) return 0;
    return ((st.st_mode & _S_IFMT) == _S_IFREG);
#else
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    return S_ISREG(st.st_mode);
#endif
}

static void session_ensure_motion_ev(BwSession *s) {
    if (!s || s->motion_ev[0]) return;
    char hex[16] = {0};
    bw_random_hex(hex, 5);
    snprintf(s->motion_ev, sizeof(s->motion_ev), "_%.10s", hex);
}

static char *bw_dup_with_motion_ev(const char *src, const char *ev_tok) {
    if (!src) return NULL;
    size_t len = strlen(src);
    char *copy = (char *)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, src, len + 1);
    if (ev_tok && strlen(ev_tok) == 11) {
        char *p = copy;
        while ((p = strstr(p, "__BW_MEV_01")) != NULL) {
            memcpy(p, ev_tok, 11);
            p += 11;
        }
    }
    return copy;
}

static const char *const BW_ASSET_PATTERNS[] = {
    "*.png", "*.jpg", "*.jpeg", "*.gif", "*.webp", "*.svg", "*.ico", "*.bmp",
    "*.woff", "*.woff2", "*.ttf", "*.otf", "*.eot",
    "*.mp4", "*.webm", "*.mp3", "*.wav", "*.ogg",
    "*google-analytics*", "*googletagmanager*", "*doubleclick.net*",
    "*connect.facebook.net*", "*hotjar.com*", "*segment.io*", "*mixpanel.com*",
    NULL
};

static int url_matches_asset_patterns(const char *url) {
    if (!url || !url[0]) return 0;
    for (int k = 0; BW_ASSET_PATTERNS[k]; k++) {
        if (bw_glob_match(BW_ASSET_PATTERNS[k], url)) return 1;
    }
    return 0;
}

static int session_needs_fetch(const BwSession *s) {
    if (!s) return 0;
    for (size_t i = 0; i < s->route_count; i++) {
        if (s->routes[i].is_fulfill || s->routes[i].resource_type[0]) return 1;
    }
    return 0;
}

static int tab_find_oopif_by_tid(const BwTab *t, const char *tid);

static int session_apply_routes_to_sid(BwSession *s, BwTab *t, const char *cdp_sid,
                                       int *io_fetch_enabled, int is_oopif, const char *oopif_tid,
                                       int timeout_ms, char *err, size_t err_cap) {
    if (!s || !t || !cdp_sid || !cdp_sid[0] || t->closed || s->cdp.is_blood || s->cdp.disconnected) return 1;
    char sid_copy[128];
    snprintf(sid_copy, sizeof(sid_copy), "%s", cdp_sid);
    int want_fetch = session_needs_fetch(s);

    // When Fetch.enable is active, clear Network.setBlockedURLs so Blink never blocks a URL
    // ahead of Fetch.requestPaused (preserving strict LIFO route precedence, e.g. a fulfill mock
    // overriding an older abort rule or blockAssets!). When Fetch is inactive, use Network.setBlockedURLs
    // directly for 0.00ms zero-IPC blocking.
    BwBuf bp;
    bw_buf_init(&bp, 512);
    int ok = bw_buf_puts(&bp, "{\"urls\":[");
    if (!want_fetch) {
        int first = 1;
        for (size_t i = 0; i < s->route_count && ok; i++) {
            if (!s->routes[i].is_fulfill && !s->routes[i].resource_type[0]) {
                if (!first) ok &= bw_buf_putc(&bp, ',');
                first = 0;
                ok &= bw_buf_put_json_cstr(&bp, s->routes[i].url_pattern);
            }
        }
        if (s->block_assets) {
            for (int k = 0; BW_ASSET_PATTERNS[k] && ok; k++) {
                if (!first) ok &= bw_buf_putc(&bp, ',');
                first = 0;
                ok &= bw_buf_put_json_cstr(&bp, BW_ASSET_PATTERNS[k]);
            }
        }
    }
    ok &= bw_buf_puts(&bp, "]}");
    if (!ok) { bw_buf_free(&bp); snprintf(err, err_cap, "Out of memory"); return 0; }
    BwJson *r = bw_cdp_call(&s->cdp, sid_copy, "Network.setBlockedURLs", bp.data, timeout_ms, err, err_cap);
    bw_buf_free(&bp);
    if (!r) {
        if (t->closed || (is_oopif && tab_find_oopif_by_tid(t, oopif_tid) < 0)) return 1;
        return 0;
    }
    bw_json_free(r);

    // Re-check liveness after CDP pump (Target.targetDestroyed / detachedFromTarget may have fired!)
    if (t->closed || s->cdp.disconnected) return 1;
    int cur_fetch = 0;
    if (is_oopif) {
        int oi = tab_find_oopif_by_tid(t, oopif_tid);
        if (oi < 0) return 1;
        cur_fetch = t->oopifs[oi].fetch_enabled;
    } else {
        cur_fetch = io_fetch_enabled ? *io_fetch_enabled : t->fetch_enabled;
    }

    if (want_fetch && !cur_fetch) {
        BwJson *fr = bw_cdp_call(&s->cdp, sid_copy, "Fetch.enable",
                                 "{\"patterns\":[{\"urlPattern\":\"*\"}]}", timeout_ms, err, err_cap);
        if (!fr) {
            if (t->closed || (is_oopif && tab_find_oopif_by_tid(t, oopif_tid) < 0)) return 1;
            return 0;
        }
        bw_json_free(fr);
        if (t->closed) return 1;
        if (is_oopif) {
            int oi = tab_find_oopif_by_tid(t, oopif_tid);
            if (oi >= 0) t->oopifs[oi].fetch_enabled = 1;
        } else if (io_fetch_enabled) {
            *io_fetch_enabled = 1;
        }
    } else if (!want_fetch && cur_fetch) {
        BwJson *fr = bw_cdp_call(&s->cdp, sid_copy, "Fetch.disable", "{}", timeout_ms, err, err_cap);
        if (!fr) {
            if (t->closed || (is_oopif && tab_find_oopif_by_tid(t, oopif_tid) < 0)) return 1;
            return 0;
        }
        bw_json_free(fr);
        if (t->closed) return 1;
        if (is_oopif) {
            int oi = tab_find_oopif_by_tid(t, oopif_tid);
            if (oi >= 0) t->oopifs[oi].fetch_enabled = 0;
        } else if (io_fetch_enabled) {
            *io_fetch_enabled = 0;
        }
    }
    return 1;
}

static int session_apply_routes_to_tab(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap) {
    if (!s || !t || !t->attached || t->closed || s->cdp.is_blood || s->cdp.disconnected) return 1;
    tab_ref(t);
    int ok = session_apply_routes_to_sid(s, t, t->session_id, &t->fetch_enabled, 0, NULL, timeout_ms, err, err_cap);
    if (ok && !t->closed && t->oopif_count > 0) {
        size_t n_oo = t->oopif_count;
        char (*tids)[128] = (char (*)[128])calloc(n_oo, 128);
        if (tids) {
            for (size_t k = 0; k < n_oo; k++) snprintf(tids[k], 128, "%s", t->oopifs[k].target_id);
            for (size_t k = 0; k < n_oo && ok && !t->closed; k++) {
                int oi = tab_find_oopif_by_tid(t, tids[k]);
                if (oi >= 0 && t->oopifs[oi].attached_ready && t->oopifs[oi].session_id[0]) {
                    char oerr[256] = {0};
                    (void)session_apply_routes_to_sid(s, t, t->oopifs[oi].session_id, NULL, 1, tids[k],
                                                      timeout_ms, oerr, sizeof(oerr));
                }
            }
            free(tids);
        }
    }
    tab_unref(t);
    return ok;
}

static int session_sync_routes_all_tabs(BwSession *s, int timeout_ms, char *err, size_t err_cap) {
    if (!s || s->tab_count == 0) return 1;
    size_t n = s->tab_count;
    BwTab **snap = (BwTab **)malloc(n * sizeof(BwTab *));
    if (!snap) { snprintf(err, err_cap, "Out of memory"); return 0; }
    for (size_t i = 0; i < n; i++) {
        snap[i] = s->tabs[i];
        tab_ref(snap[i]);
    }
    int ok = 1;
    for (size_t i = 0; i < n; i++) {
        if (ok && snap[i] && snap[i]->attached && !snap[i]->closed) {
            if (!session_apply_routes_to_tab(s, snap[i], timeout_ms, err, err_cap)) ok = 0;
        }
    }
    for (size_t i = 0; i < n; i++) tab_unref(snap[i]);
    free(snap);
    return ok;
}

static int str_contains_ci_local(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

static BwTab *session_find_tab_by_any_sid(BwSession *s, const char *sid, int *out_oopif_idx) {
    if (out_oopif_idx) *out_oopif_idx = -1;
    if (!s || !sid || !sid[0]) return NULL;
    for (size_t i = 0; i < s->tab_count; i++) {
        BwTab *t = s->tabs[i];
        if (t->session_id[0] && strcmp(t->session_id, sid) == 0) {
            if (out_oopif_idx) *out_oopif_idx = -1;
            return t;
        }
        for (size_t k = 0; k < t->oopif_count; k++) {
            if (t->oopifs[k].session_id[0] && strcmp(t->oopifs[k].session_id, sid) == 0) {
                if (out_oopif_idx) *out_oopif_idx = (int)k;
                return t;
            }
        }
    }
    return NULL;
}

static int tab_find_oopif_by_tid(const BwTab *t, const char *tid) {
    if (!t || !tid || !tid[0]) return -1;
    for (size_t k = 0; k < t->oopif_count; k++) {
        if (strcmp(t->oopifs[k].target_id, tid) == 0) return (int)k;
    }
    return -1;
}

static int tab_upsert_oopif(BwSession *s, BwTab *t, const char *tid, const char *sid,
                            const char *parent_sid, const char *url, const char *title) {
    if (!t || !tid || !tid[0] || !sid || !sid[0]) return -1;
    for (size_t k = 0; k < t->oopif_count; k++) {
        if (strcmp(t->oopifs[k].session_id, sid) == 0 || strcmp(t->oopifs[k].target_id, tid) == 0) {
            BwOopif *oo = &t->oopifs[k];
            if (oo->session_id[0] && strcmp(oo->session_id, sid) != 0) {
                if (s) bw_cdp_fail_session(&s->cdp, oo->session_id, "Frame re-attached");
                oo->attached_ready = 0;
                oo->rt_context_id = 0;
                oo->main_context_id = 0;
                oo->name[0] = '\0';
                oo->url[0] = '\0';
                oo->title[0] = '\0';
            }
            snprintf(oo->target_id, sizeof(oo->target_id), "%s", tid);
            snprintf(oo->session_id, sizeof(oo->session_id), "%s", sid);
            if (parent_sid && parent_sid[0]) snprintf(oo->parent_session_id, sizeof(oo->parent_session_id), "%s", parent_sid);
            if (url && url[0]) snprintf(oo->url, sizeof(oo->url), "%s", url);
            if (title && title[0]) snprintf(oo->title, sizeof(oo->title), "%s", title);
            return (int)k;
        }
    }
    if (t->oopif_count == t->oopif_cap) {
        size_t nc = t->oopif_cap ? t->oopif_cap * 2 : 4;
        BwOopif *no = (BwOopif *)realloc(t->oopifs, nc * sizeof(BwOopif));
        if (!no) return -1;
        t->oopifs = no;
        t->oopif_cap = nc;
    }
    BwOopif *oo = &t->oopifs[t->oopif_count];
    memset(oo, 0, sizeof(*oo));
    snprintf(oo->target_id, sizeof(oo->target_id), "%s", tid);
    snprintf(oo->session_id, sizeof(oo->session_id), "%s", sid);
    if (parent_sid && parent_sid[0]) snprintf(oo->parent_session_id, sizeof(oo->parent_session_id), "%s", parent_sid);
    if (url && url[0]) snprintf(oo->url, sizeof(oo->url), "%s", url);
    if (title && title[0]) snprintf(oo->title, sizeof(oo->title), "%s", title);
    return (int)(t->oopif_count++);
}

static void tab_clear_snap(BwTab *t);

static void tab_remove_oopif_by_sid(BwSession *s, BwTab *t, const char *sid) {
    if (!t || !sid || !sid[0]) return;
    for (size_t k = 0; k < t->oopif_count; k++) {
        if (strcmp(t->oopifs[k].session_id, sid) == 0) {
            bw_cdp_fail_session(&s->cdp, sid, "Frame detached");
            for (size_t j = k + 1; j < t->oopif_count; j++) t->oopifs[j - 1] = t->oopifs[j];
            t->oopif_count--;
            tab_clear_snap(t);
            return;
        }
    }
}

static void tab_set_frame_ctx(BwTab *t, const char *fid, int is_default, int64_t cid) {
    if (!t || !fid || !fid[0] || cid <= 0) return;
    for (size_t i = 0; i < t->frame_ctx_count; i++) {
        if (strcmp(t->frame_ctxs[i].frame_id, fid) == 0) {
            if (is_default) t->frame_ctxs[i].main_context_id = cid;
            else t->frame_ctxs[i].rt_context_id = cid;
            return;
        }
    }
    if (t->frame_ctx_count == t->frame_ctx_cap) {
        size_t nc = t->frame_ctx_cap ? t->frame_ctx_cap * 2 : 8;
        BwFrameCtx *nf = (BwFrameCtx *)realloc(t->frame_ctxs, nc * sizeof(BwFrameCtx));
        if (!nf) return;
        t->frame_ctxs = nf;
        t->frame_ctx_cap = nc;
    }
    BwFrameCtx *fc = &t->frame_ctxs[t->frame_ctx_count++];
    memset(fc, 0, sizeof(*fc));
    snprintf(fc->frame_id, sizeof(fc->frame_id), "%s", fid);
    if (is_default) fc->main_context_id = cid;
    else fc->rt_context_id = cid;
}

static BwFrameCtx *tab_find_frame_ctx(BwTab *t, const char *fid) {
    if (!t || !fid || !fid[0]) return NULL;
    for (size_t i = 0; i < t->frame_ctx_count; i++) {
        if (strcmp(t->frame_ctxs[i].frame_id, fid) == 0) return &t->frame_ctxs[i];
    }
    return NULL;
}

static void push_local_ref_range(BwRefRange **arr, size_t *count, size_t *cap,
                                 int start_ref, int end_ref, int is_oopif,
                                 int is_cross_origin, const char *frame_id) {
    if (end_ref < start_ref) return;
    if (*count == *cap) {
        size_t nc = *cap ? (*cap * 2) : 4;
        BwRefRange *nr = (BwRefRange *)realloc(*arr, nc * sizeof(BwRefRange));
        if (!nr) return;
        *arr = nr;
        *cap = nc;
    }
    BwRefRange *rr = &(*arr)[(*count)++];
    memset(rr, 0, sizeof(*rr));
    rr->start_ref = start_ref;
    rr->end_ref = end_ref;
    rr->is_oopif = is_oopif;
    rr->is_cross_origin = is_cross_origin;
    if (frame_id && frame_id[0]) snprintf(rr->frame_id, sizeof(rr->frame_id), "%s", frame_id);
}

static void tab_push_console(BwTab *t, const char *level, const char *text, double ts) {
    if (!t) return;
    if (!t->console_ring) {
        t->console_ring = (BwConsoleEntry *)calloc(BW_CONSOLE_RING_CAP, sizeof(BwConsoleEntry));
        if (!t->console_ring) return;
    }
    size_t idx = (t->console_head + t->console_count) % BW_CONSOLE_RING_CAP;
    if (t->console_count == BW_CONSOLE_RING_CAP) {
        t->console_head = (t->console_head + 1) % BW_CONSOLE_RING_CAP;
    } else {
        t->console_count++;
    }
    BwConsoleEntry *e = &t->console_ring[idx];
    snprintf(e->level, sizeof(e->level), "%s", (level && level[0]) ? level : "log");
    snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
    e->ts = ts;
}

static BwNetEntry *tab_find_net(BwTab *t, const char *req_id) {
    if (!t || !t->net_ring || !req_id || !req_id[0]) return NULL;
    for (size_t k = t->net_count; k > 0; k--) {
        size_t idx = (t->net_head + k - 1) % BW_NET_RING_CAP;
        if (strcmp(t->net_ring[idx].req_id, req_id) == 0) return &t->net_ring[idx];
    }
    return NULL;
}

static void tab_push_net_req(BwTab *t, const char *req_id, const char *method,
                             const char *url, const char *rtype, double ts) {
    if (!t || !req_id || !req_id[0]) return;
    if (!t->net_ring) {
        t->net_ring = (BwNetEntry *)calloc(BW_NET_RING_CAP, sizeof(BwNetEntry));
        if (!t->net_ring) return;
    }
    size_t idx = (t->net_head + t->net_count) % BW_NET_RING_CAP;
    if (t->net_count == BW_NET_RING_CAP) {
        t->net_head = (t->net_head + 1) % BW_NET_RING_CAP;
    } else {
        t->net_count++;
    }
    BwNetEntry *e = &t->net_ring[idx];
    memset(e, 0, sizeof(*e));
    snprintf(e->req_id, sizeof(e->req_id), "%s", req_id);
    snprintf(e->method, sizeof(e->method), "%s", (method && method[0]) ? method : "GET");
    snprintf(e->url, sizeof(e->url), "%s", url ? url : "");
    snprintf(e->resource_type, sizeof(e->resource_type), "%s", rtype ? rtype : "");
    e->ts = ts;
}

static int session_is_target_closed(const BwSession *s, const char *tid) {
    if (!s || !tid || !tid[0]) return 0;
    for (size_t i = 0; i < s->closed_target_count; i++) {
        if (strcmp(s->closed_targets[i], tid) == 0) return 1;
    }
    return 0;
}

static void session_mark_target_closed(BwSession *s, const char *tid) {
    if (!s || !tid || !tid[0] || session_is_target_closed(s, tid)) return;
    snprintf(s->closed_targets[s->closed_target_idx], 128, "%s", tid);
    s->closed_target_idx = (s->closed_target_idx + 1) % 32;
    if (s->closed_target_count < 32) s->closed_target_count++;
}

static BwTab *session_find_tab_by_target(BwSession *s, const char *tid) {
    if (!s || !tid) return NULL;
    for (size_t i = 0; i < s->tab_count; i++) {
        if (strcmp(s->tabs[i]->target_id, tid) == 0) return s->tabs[i];
    }
    return NULL;
}

static BwTab *session_find_tab_by_sid(BwSession *s, const char *sid) {
    if (!s || !sid) return NULL;
    for (size_t i = 0; i < s->tab_count; i++) {
        if (s->tabs[i]->session_id[0] && strcmp(s->tabs[i]->session_id, sid) == 0) return s->tabs[i];
    }
    return NULL;
}

static int session_tab_index(BwSession *s, const BwTab *t) {
    if (!s || !t) return -1;
    for (size_t i = 0; i < s->tab_count; i++) {
        if (s->tabs[i] == t) return (int)i;
    }
    return -1;
}

static BwTab *session_add_tab(BwSession *s, const char *tid) {
    BwTab *existing = session_find_tab_by_target(s, tid);
    if (existing) return existing;
    if (s->tab_count == s->tab_cap) {
        size_t nc = s->tab_cap ? s->tab_cap * 2 : 8;
        BwTab **nt = (BwTab **)realloc(s->tabs, nc * sizeof(BwTab *));
        if (!nt) return NULL;
        s->tabs = nt;
        s->tab_cap = nc;
    }
    BwTab *t = tab_create(tid);
    if (!t) return NULL;
    s->tabs[s->tab_count++] = t;
    if (!s->active_tab) s->active_tab = t;
    return t;
}

static void session_remove_tab(BwSession *s, const char *tid) {
    for (size_t i = 0; i < s->tab_count; i++) {
        if (strcmp(s->tabs[i]->target_id, tid) == 0) {
            BwTab *dead = s->tabs[i];
            dead->closed = 1;
            if (dead->session_id[0]) {
                bw_cdp_fail_session(&s->cdp, dead->session_id, "Tab was closed");
            }
            for (size_t k = 0; k < dead->oopif_count; k++) {
                if (dead->oopifs[k].session_id[0]) {
                    bw_cdp_fail_session(&s->cdp, dead->oopifs[k].session_id, "Tab was closed");
                }
            }
            for (size_t j = i + 1; j < s->tab_count; j++) s->tabs[j - 1] = s->tabs[j];
            s->tab_count--;
            if (s->active_tab == dead) {
                s->active_tab = s->tab_count ? s->tabs[0] : NULL;
            }
            tab_unref(dead);
            return;
        }
    }
}

static BwTab *session_active_tab(BwSession *s) {
    if (!s) return NULL;
    if (s->active_tab && !s->active_tab->closed) return s->active_tab;
    s->active_tab = s->tab_count ? s->tabs[0] : NULL;
    return s->active_tab;
}

static void tab_clear_snap(BwTab *t) {
    if (!t) return;
    t->ref_range_count = 0;
    if (!t->has_snap) return;
    bw_aria_free(&t->last_snap);
    t->has_snap = 0;
}

// ============================================================================
// CDP Event Callback
// ============================================================================

static void on_cdp_event(void *ud, const char *session_id,
                         const char *method, const BwJson *params) {
    BwSession *s = (BwSession *)ud;
    if (!s || !method) return;

    if (strcmp(method, "Target.attachedToTarget") == 0) {
        const BwJson *ti = bw_json_get(params, "targetInfo");
        const char *type = bw_json_str(bw_json_get(ti, "type"), "");
        const char *tid = bw_json_str(bw_json_get(ti, "targetId"), "");
        const char *csid = bw_json_str(bw_json_get(params, "sessionId"), "");
        const char *turl = bw_json_str(bw_json_get(ti, "url"), "");
        const char *ttitle = bw_json_str(bw_json_get(ti, "title"), "");
        if (strcmp(type, "iframe") == 0 && tid[0] && csid[0] && session_id && session_id[0]) {
            int parent_oi = -1;
            BwTab *owner = session_find_tab_by_any_sid(s, session_id, &parent_oi);
            if (owner) {
                tab_upsert_oopif(s, owner, tid, csid, session_id, turl, ttitle);
                tab_clear_snap(owner);
            }
        }
        return;
    }
    if (strcmp(method, "Target.detachedFromTarget") == 0) {
        const char *dsid = bw_json_str(bw_json_get(params, "sessionId"), "");
        if (dsid[0]) {
            int oi = -1;
            BwTab *owner = session_find_tab_by_any_sid(s, dsid, &oi);
            if (owner && oi >= 0) {
                tab_remove_oopif_by_sid(s, owner, dsid);
            }
        }
        return;
    }

    if (strcmp(method, "Target.targetCreated") == 0 || strcmp(method, "Target.targetInfoChanged") == 0) {
        const BwJson *ti = bw_json_get(params, "targetInfo");
        const char *type = bw_json_str(bw_json_get(ti, "type"), "");
        const char *tid = bw_json_str(bw_json_get(ti, "targetId"), "");
        const char *bcid = bw_json_str(bw_json_get(ti, "browserContextId"), "");
        const char *turl = bw_json_str(bw_json_get(ti, "url"), "");
        const char *ttitle = bw_json_str(bw_json_get(ti, "title"), "");
        if (strcmp(type, "iframe") == 0 && tid[0]) {
            for (size_t i = 0; i < s->tab_count; i++) {
                int oi = tab_find_oopif_by_tid(s->tabs[i], tid);
                if (oi >= 0) {
                    if (turl[0]) snprintf(s->tabs[i]->oopifs[oi].url, sizeof(s->tabs[i]->oopifs[oi].url), "%s", turl);
                    if (ttitle[0]) snprintf(s->tabs[i]->oopifs[oi].title, sizeof(s->tabs[i]->oopifs[oi].title), "%s", ttitle);
                    break;
                }
            }
            return;
        }
        if (strcmp(type, "page") == 0 && tid[0] && !session_is_target_closed(s, tid)) {
            if (!s->pending_browser_ctx && (!s->has_browser_ctx || strcmp(bcid, s->browser_ctx_id) == 0)) {
                BwTab *tab = (strcmp(method, "Target.targetCreated") == 0)
                    ? session_add_tab(s, tid)
                    : session_find_tab_by_target(s, tid);
                if (tab) {
                    if (turl[0]) snprintf(tab->url, sizeof(tab->url), "%s", turl);
                    if (ttitle[0]) snprintf(tab->title, sizeof(tab->title), "%s", ttitle);
                }
            }
        }
        return;
    }
    if (strcmp(method, "Target.targetDestroyed") == 0) {
        const char *tid = bw_json_str(bw_json_get(params, "targetId"), "");
        if (tid[0]) {
            int was_oopif = 0;
            for (size_t i = 0; i < s->tab_count; i++) {
                int oi = tab_find_oopif_by_tid(s->tabs[i], tid);
                if (oi >= 0) {
                    char osid[128];
                    snprintf(osid, sizeof(osid), "%s", s->tabs[i]->oopifs[oi].session_id);
                    tab_remove_oopif_by_sid(s, s->tabs[i], osid);
                    was_oopif = 1;
                    break;
                }
            }
            if (!was_oopif && session_find_tab_by_target(s, tid) != NULL) {
                session_mark_target_closed(s, tid);
                session_remove_tab(s, tid);
            }
        }
        return;
    }

    if (!session_id || !session_id[0]) return;
    int oopif_idx = -1;
    BwTab *t = session_find_tab_by_any_sid(s, session_id, &oopif_idx);
    if (!t) return;

    if (oopif_idx >= 0) {
        BwOopif *oo = &t->oopifs[oopif_idx];
        if (strcmp(method, "Runtime.executionContextCreated") == 0) {
            const BwJson *ctx = bw_json_get(params, "context");
            const BwJson *aux = bw_json_get(ctx, "auxData");
            const char *cname = bw_json_str(bw_json_get(ctx, "name"), "");
            const char *fid = bw_json_str(bw_json_get(aux, "frameId"), "");
            int is_def = bw_json_bool(bw_json_get(aux, "isDefault"), 1);
            int64_t cid = bw_json_i64(bw_json_get(ctx, "id"), 0);
            if (cid > 0 && (!fid[0] || strcmp(fid, oo->target_id) == 0)) {
                if (is_def) oo->main_context_id = cid;
                else if (strcmp(cname, "__bw_rt") == 0) oo->rt_context_id = cid;
            }
            return;
        }
        if (strcmp(method, "Runtime.executionContextDestroyed") == 0) {
            int64_t cid = bw_json_i64(bw_json_get(params, "executionContextId"), 0);
            if (cid > 0 && cid == oo->rt_context_id) oo->rt_context_id = 0;
            if (cid > 0 && cid == oo->main_context_id) oo->main_context_id = 0;
            return;
        }
        if (strcmp(method, "Runtime.executionContextsCleared") == 0) {
            oo->rt_context_id = 0;
            oo->main_context_id = 0;
            return;
        }
        if (strcmp(method, "Page.frameNavigated") == 0) {
            const BwJson *fr = bw_json_get(params, "frame");
            const char *fid = bw_json_str(bw_json_get(fr, "id"), "");
            // In Chromium OOPIFs, parentId is always non-empty; match by frame.id == oo->target_id!
            if (fid[0] && strcmp(fid, oo->target_id) == 0) {
                const char *u = bw_json_str(bw_json_get(fr, "url"), "");
                const char *frag = bw_json_str(bw_json_get(fr, "urlFragment"), "");
                const char *fn = bw_json_str(bw_json_get(fr, "name"), "");
                if (u[0]) snprintf(oo->url, sizeof(oo->url), "%s%s", u, frag);
                if (fn[0]) snprintf(oo->name, sizeof(oo->name), "%s", fn);
                oo->rt_context_id = 0;
                oo->main_context_id = 0;
                tab_clear_snap(t);
            }
            return;
        }
        // Fall through for JS dialogs, Fetch route interception & console errors so OOPIF dialogs/routes/logs work!
        if (strcmp(method, "Page.javascriptDialogOpening") != 0 &&
            strcmp(method, "Fetch.requestPaused") != 0 &&
            strcmp(method, "Runtime.consoleAPICalled") != 0 &&
            strcmp(method, "Runtime.exceptionThrown") != 0) {
            return;
        }
    }

    if (strcmp(method, "Page.javascriptDialogOpening") == 0) {
        // Record dialog in ring buffer and apply configured policy (default Playwright:
        // accept `beforeunload`, dismiss alert/confirm/prompt).
        const char *dtype = bw_json_str(bw_json_get(params, "type"), "");
        const char *dmsg  = bw_json_str(bw_json_get(params, "message"), "");
        const char *ddef  = bw_json_str(bw_json_get(params, "defaultPrompt"), "");
        const char *durl  = bw_json_str(bw_json_get(params, "url"), "");
        int accept = s->dialog_has_policy ? s->dialog_accept : (strcmp(dtype, "beforeunload") == 0 ? 1 : 0);
        const char *ptxt = (s->dialog_has_policy && accept && strcmp(dtype, "prompt") == 0) ? s->dialog_prompt : "";
        tab_push_dialog(t, dtype, dmsg, ddef, durl, accept, ptxt, bw_now_ms());
        BwBuf dp;
        bw_buf_init(&dp, 128);
        int ok = bw_buf_puts(&dp, accept ? "{\"accept\":true" : "{\"accept\":false");
        if (ok && accept && strcmp(dtype, "prompt") == 0 && ptxt[0]) {
            ok &= bw_buf_puts(&dp, ",\"promptText\":");
            ok &= bw_buf_put_json_cstr(&dp, ptxt);
        }
        ok &= bw_buf_putc(&dp, '}');
        char dummy[64];
        const char *payload = (ok && dp.data) ? dp.data : (accept ? "{\"accept\":true}" : "{\"accept\":false}");
        int64_t id = bw_cdp_send_async(&s->cdp, session_id, "Page.handleJavaScriptDialog",
                                       payload, dummy, sizeof(dummy));
        bw_buf_free(&dp);
        if (id > 0) bw_cdp_forget_id(&s->cdp, id);
        return;
    }

    if (strcmp(method, "Fetch.requestPaused") == 0) {
        const char *rid = bw_json_str(bw_json_get(params, "requestId"), "");
        const char *url = bw_json_str(bw_json_get(bw_json_get(params, "request"), "url"), "");
        const char *rtype = bw_json_str(bw_json_get(params, "resourceType"), "");
        if (!rid[0]) return;
        const BwRouteRule *hit = NULL;
        for (size_t i = s->route_count; i > 0; i--) {
            const BwRouteRule *rr = &s->routes[i - 1];
            if (rr->resource_type[0] && !str_ieq_local(rr->resource_type, rtype)) continue;
            if (bw_glob_match(rr->url_pattern, url)) { hit = rr; break; }
        }
        int block_by_asset = (!hit && s->block_assets && url_matches_asset_patterns(url));
        char dummy[64];
        int64_t id = 0;
        int send_oom_fail = 0;
        if (!hit && !block_by_asset) {
            BwBuf fp;
            bw_buf_init(&fp, 128);
            int ok = bw_buf_puts(&fp, "{\"requestId\":") &&
                     bw_buf_put_json_cstr(&fp, rid) &&
                     bw_buf_putc(&fp, '}');
            if (ok && fp.data) id = bw_cdp_send_async(&s->cdp, session_id, "Fetch.continueRequest", fp.data, dummy, sizeof(dummy));
            else send_oom_fail = 1;
            bw_buf_free(&fp);
        } else if (block_by_asset || !hit->is_fulfill) {
            BwBuf fp;
            bw_buf_init(&fp, 160);
            int ok = bw_buf_puts(&fp, "{\"requestId\":") &&
                     bw_buf_put_json_cstr(&fp, rid) &&
                     bw_buf_puts(&fp, ",\"errorReason\":\"BlockedByClient\"}");
            if (ok && fp.data) id = bw_cdp_send_async(&s->cdp, session_id, "Fetch.failRequest", fp.data, dummy, sizeof(dummy));
            else send_oom_fail = 1;
            bw_buf_free(&fp);
        } else {
            char *b64 = NULL;
            size_t b64_len = 0;
            if (hit->body_len > 0) {
                size_t b64_cap = ((hit->body_len + 2) / 3) * 4 + 4;
                b64 = (char *)malloc(b64_cap);
                if (!b64) {
                    send_oom_fail = 1;
                } else {
                    b64_len = bw_base64_encode((const uint8_t *)hit->body, hit->body_len, b64);
                    b64[b64_len] = '\0';
                }
            }
            if (!send_oom_fail) {
                BwBuf fp;
                bw_buf_init(&fp, b64_len + 256);
                int ok = bw_buf_puts(&fp, "{\"requestId\":") &&
                         bw_buf_put_json_cstr(&fp, rid) &&
                         bw_buf_puts(&fp, ",\"responseCode\":") &&
                         bw_buf_put_i64(&fp, hit->status > 0 ? hit->status : 200) &&
                         bw_buf_puts(&fp, ",\"responseHeaders\":[{\"name\":\"Content-Type\",\"value\":") &&
                         bw_buf_put_json_cstr(&fp, hit->content_type[0] ? hit->content_type : "text/plain; charset=utf-8") &&
                         bw_buf_puts(&fp, "}]");
                if (ok && b64) {
                    ok = bw_buf_puts(&fp, ",\"body\":") && bw_buf_put_json_str(&fp, b64, b64_len);
                }
                if (ok) ok = bw_buf_putc(&fp, '}');
                if (ok && fp.data) {
                    id = bw_cdp_send_async(&s->cdp, session_id, "Fetch.fulfillRequest", fp.data, dummy, sizeof(dummy));
                } else {
                    send_oom_fail = 1;
                }
                bw_buf_free(&fp);
            }
            free(b64);
        }
        if (send_oom_fail && strlen(rid) < 128 && !strchr(rid, '"') && !strchr(rid, '\\')) {
            char fallback[256];
            snprintf(fallback, sizeof(fallback), "{\"requestId\":\"%s\",\"errorReason\":\"Failed\"}", rid);
            id = bw_cdp_send_async(&s->cdp, session_id, "Fetch.failRequest", fallback, dummy, sizeof(dummy));
        }
        if (id > 0) bw_cdp_forget_id(&s->cdp, id);
        return;
    }

    if (strcmp(method, "Page.frameNavigated") == 0) {
        const BwJson *fr = bw_json_get(params, "frame");
        const char *parent_id = bw_json_str(bw_json_get(fr, "parentId"), NULL);
        if (!parent_id || !parent_id[0]) {
            const char *fid = bw_json_str(bw_json_get(fr, "id"), "");
            const char *u = bw_json_str(bw_json_get(fr, "url"), "");
            const char *frag = bw_json_str(bw_json_get(fr, "urlFragment"), "");
            const char *lid = bw_json_str(bw_json_get(fr, "loaderId"), "");
            const char *ntype = bw_json_str(bw_json_get(params, "type"), "");
            if (fid[0]) snprintf(t->frame_id, sizeof(t->frame_id), "%s", fid);
            snprintf(t->url, sizeof(t->url), "%s%s", u, frag);
            t->frame_ctx_count = 0;
            tab_clear_snap(t);

            if (s->nav_waiting && strcmp(t->frame_id, s->nav_frame_id) == 0) {
                if (strcmp(ntype, "BackForwardCacheRestore") == 0) {
                    s->nav_done = 1;
                } else if (s->nav_want_commit) {
                    s->nav_seen_commit = 1;
                    if (lid[0]) snprintf(s->nav_last_loader, sizeof(s->nav_last_loader), "%s", lid);
                    if (s->nav_any_match || (s->nav_loader_id[0] && strcmp(lid, s->nav_loader_id) == 0)) {
                        s->nav_done = 1;
                    }
                }
            }
        } else {
            // In-process subframe navigated: invalidate snapshot refs cleanly
            tab_clear_snap(t);
        }
        return;
    }

    if (strcmp(method, "Page.navigatedWithinDocument") == 0) {
        const char *fid = bw_json_str(bw_json_get(params, "frameId"), "");
        const char *u = bw_json_str(bw_json_get(params, "url"), "");
        if (strcmp(fid, t->frame_id) == 0) {
            snprintf(t->url, sizeof(t->url), "%s", u);
            tab_clear_snap(t);
            if (s->nav_waiting && strcmp(fid, s->nav_frame_id) == 0) {
                s->nav_seen_same_doc = 1;
                if (s->nav_any_match || s->nav_expect_same_doc) s->nav_done = 1;
            }
        }
        return;
    }

    if (strcmp(method, "Runtime.executionContextCreated") == 0) {
        const BwJson *ctx = bw_json_get(params, "context");
        const BwJson *aux = bw_json_get(ctx, "auxData");
        const char *cname = bw_json_str(bw_json_get(ctx, "name"), "");
        const char *fid = bw_json_str(bw_json_get(aux, "frameId"), "");
        int is_def = bw_json_bool(bw_json_get(aux, "isDefault"), 1);
        int64_t cid = bw_json_i64(bw_json_get(ctx, "id"), 0);
        if (cid > 0) {
            int is_main = (!fid[0] || (t->frame_id[0] && strcmp(fid, t->frame_id) == 0));
            if (is_main) {
                if (is_def) t->main_context_id = cid;
                else if (strcmp(cname, "__bw_rt") == 0) t->rt_context_id = cid;
            }
            if (fid[0]) {
                if (is_def) tab_set_frame_ctx(t, fid, 1, cid);
                else if (strcmp(cname, "__bw_rt") == 0) tab_set_frame_ctx(t, fid, 0, cid);
            }
        }
        return;
    }

    if (strcmp(method, "Runtime.executionContextDestroyed") == 0) {
        int64_t cid = bw_json_i64(bw_json_get(params, "executionContextId"), 0);
        if (cid > 0 && cid == t->rt_context_id) t->rt_context_id = 0;
        if (cid > 0 && cid == t->main_context_id) t->main_context_id = 0;
        for (size_t i = 0; i < t->frame_ctx_count; ) {
            if (t->frame_ctxs[i].rt_context_id == cid) t->frame_ctxs[i].rt_context_id = 0;
            if (t->frame_ctxs[i].main_context_id == cid) t->frame_ctxs[i].main_context_id = 0;
            if (t->frame_ctxs[i].rt_context_id == 0 && t->frame_ctxs[i].main_context_id == 0) {
                t->frame_ctxs[i] = t->frame_ctxs[t->frame_ctx_count - 1];
                t->frame_ctx_count--;
            } else {
                i++;
            }
        }
        return;
    }

    if (strcmp(method, "Runtime.executionContextsCleared") == 0) {
        t->rt_context_id = 0;
        t->main_context_id = 0;
        t->frame_ctx_count = 0;
        return;
    }

    if (strcmp(method, "Runtime.consoleAPICalled") == 0) {
        const char *ctype = bw_json_str(bw_json_get(params, "type"), "log");
        const BwJson *args = bw_json_get(params, "args");
        BwBuf msg;
        bw_buf_init(&msg, 256);
        if (args && args->type == BW_J_ARR) {
            for (size_t i = 0; i < args->u.arr.len && msg.len < 1000; i++) {
                if (i > 0) bw_buf_putc(&msg, ' ');
                const BwJson *a = args->u.arr.items[i];
                const BwJson *val = bw_json_get(a, "value");
                const char *desc = bw_json_str(bw_json_get(a, "description"), NULL);
                const char *unser = bw_json_str(bw_json_get(a, "unserializableValue"), NULL);
                const char *subt = bw_json_str(bw_json_get(a, "subtype"), NULL);
                if (val && val->type == BW_J_STR) bw_buf_append(&msg, val->u.str.s, val->u.str.len);
                else if (val && val->type != BW_J_NULL) bw_json_serialize(val, &msg);
                else if (subt && strcmp(subt, "null") == 0) bw_buf_puts(&msg, "null");
                else if (unser && unser[0]) bw_buf_puts(&msg, unser);
                else if (desc && desc[0]) bw_buf_puts(&msg, desc);
                else bw_buf_puts(&msg, bw_json_str(bw_json_get(a, "type"), "undefined"));
            }
        }
        tab_push_console(t, ctype, msg.data ? msg.data : "", bw_now_ms());
        bw_buf_free(&msg);
        return;
    }

    if (strcmp(method, "Runtime.exceptionThrown") == 0) {
        const BwJson *det = bw_json_get(params, "exceptionDetails");
        const BwJson *exc = bw_json_get(det, "exception");
        const char *desc = bw_json_str(bw_json_get(exc, "description"), NULL);
        if (!desc || !desc[0]) desc = bw_json_str(bw_json_get(det, "text"), "Uncaught exception");
        tab_push_console(t, "error", desc, bw_now_ms());
        return;
    }

    if (strcmp(method, "Network.requestWillBeSent") == 0) {
        const char *rid = bw_json_str(bw_json_get(params, "requestId"), "");
        const BwJson *req = bw_json_get(params, "request");
        const char *rm = bw_json_str(bw_json_get(req, "method"), "GET");
        const char *ru = bw_json_str(bw_json_get(req, "url"), "");
        const char *rt = bw_json_str(bw_json_get(params, "type"), "");
        if (rid[0] && ru[0] && strncmp(ru, "data:", 5) != 0) {
            tab_push_net_req(t, rid, rm, ru, rt, bw_now_ms());
        }
        return;
    }

    if (strcmp(method, "Network.responseReceived") == 0) {
        const char *rid = bw_json_str(bw_json_get(params, "requestId"), "");
        BwNetEntry *ne = tab_find_net(t, rid);
        if (ne) {
            const BwJson *resp = bw_json_get(params, "response");
            ne->status = (int)bw_json_i64(bw_json_get(resp, "status"), 0);
            snprintf(ne->status_text, sizeof(ne->status_text), "%s",
                     bw_json_str(bw_json_get(resp, "statusText"), ""));
            snprintf(ne->mime_type, sizeof(ne->mime_type), "%s",
                     bw_json_str(bw_json_get(resp, "mimeType"), ""));
        }
        return;
    }

    if (strcmp(method, "Network.loadingFailed") == 0) {
        const char *rid = bw_json_str(bw_json_get(params, "requestId"), "");
        BwNetEntry *ne = tab_find_net(t, rid);
        if (ne) {
            ne->failed = 1;
            snprintf(ne->error_text, sizeof(ne->error_text), "%s",
                     bw_json_str(bw_json_get(params, "errorText"), "Loading failed"));
        }
        return;
    }

    if (strcmp(method, "Page.lifecycleEvent") == 0) {
        const char *fid = bw_json_str(bw_json_get(params, "frameId"), "");
        const char *name = bw_json_str(bw_json_get(params, "name"), "");
        const char *lid = bw_json_str(bw_json_get(params, "loaderId"), "");
        if (s->nav_waiting && strcmp(fid, s->nav_frame_id) == 0) {
            if (lid[0] && strcmp(lid, s->nav_last_loader) != 0) {
                // New loaderId: clear buffered flags from any previous loader to prevent cross-loader poisoning!
                s->nav_seen_load = 0;
                s->nav_seen_dcl = 0;
                s->nav_seen_commit = 0;
                snprintf(s->nav_last_loader, sizeof(s->nav_last_loader), "%s", lid);
            }
            int is_load = (strcmp(name, "load") == 0);
            int is_dcl  = (strcmp(name, "DOMContentLoaded") == 0);
            int is_comm = (strcmp(name, "commit") == 0);
            if (is_load) s->nav_seen_load = 1;
            if (is_dcl)  s->nav_seen_dcl = 1;
            if (is_comm) s->nav_seen_commit = 1;
            int event_ok = is_load || (s->nav_want_dcl && is_dcl) || (s->nav_want_commit && (is_comm || is_dcl));
            if (event_ok) {
                if (s->nav_any_match || (s->nav_loader_id[0] && strcmp(lid, s->nav_loader_id) == 0)) {
                    s->nav_done = 1;
                }
            }
        }
        return;
    }
}

// ============================================================================
// Tab Attachment & Runtime.evaluate Helpers
// ============================================================================

static void nav_reset(BwSession *s, const char *frame_id, const char *wait_until);
static int nav_wait_loop(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap);

static int rem_timeout_ms(double until, int timeout_ms) {
    if (timeout_ms <= 0) return 0;
    double rem = until - bw_now_ms();
    if (rem <= 1.0) return 1;
    double c = ceil(rem);
    return (c > 2147483647.0) ? 2147483647 : (int)c;
}

static int tab_ensure_attached_ex(BwSession *s, BwTab *t, const char *initial_nav_url,
                                  const char *wait_until, int timeout_ms, char *err, size_t err_cap) {
    if (t->attached) return 1;
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    BwBuf p;
    bw_buf_init(&p, 192);
    bw_buf_puts(&p, "{\"targetId\":");
    bw_buf_put_json_cstr(&p, t->target_id);
    bw_buf_puts(&p, ",\"flatten\":true}");
    BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.attachToTarget", p.data,
                            rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&p);
    if (!r) return 0;
    const char *sid = bw_json_str(bw_json_get(r, "sessionId"), "");
    if (!sid[0]) {
        bw_json_free(r);
        snprintf(err, err_cap, "Target.attachToTarget returned no sessionId");
        return 0;
    }
    snprintf(t->session_id, sizeof(t->session_id), "%s", sid);
    bw_json_free(r);

    // Build addScriptToEvaluateOnNewDocument params JSON with per-session random motion event token.
    // Pre-registering __bw_rt in Chromium's browser process avoids per-navigation WS transfer and
    // Page.createIsolatedWorld RTT on the first snapshot/action!
    session_ensure_motion_ev(s);
    char *rt_src = bw_dup_with_motion_ev(BW_RUNTIME_JS, s->motion_ev);
    char *mt_src = bw_dup_with_motion_ev(BW_MOTION_TRACKER_JS, s->motion_ev);
    if (!rt_src || !mt_src) {
        free(rt_src); free(mt_src);
        t->session_id[0] = '\0';
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    BwBuf sp, mp;
    bw_buf_init(&sp, strlen(rt_src) + 96);
    bw_buf_puts(&sp, "{\"source\":");
    bw_buf_put_json_cstr(&sp, rt_src);
    if (!s->cdp.is_blood) bw_buf_puts(&sp, ",\"worldName\":\"__bw_rt\"");
    bw_buf_putc(&sp, '}');

    bw_buf_init(&mp, strlen(mt_src) + 32);
    bw_buf_puts(&mp, "{\"source\":");
    bw_buf_put_json_cstr(&mp, mt_src);
    bw_buf_putc(&mp, '}');
    free(rt_src);
    free(mt_src);

    // Fuse Page.navigate into attach on freshly created managed Chromium/Blood targets (where main frameId == targetId)
    int do_fused_nav = (t->is_fresh_target && (s->cdp.owns_process || s->shared_browser != NULL) &&
                        initial_nav_url && initial_nav_url[0] && strcmp(initial_nav_url, "about:blank") != 0);
    if (do_fused_nav) {
        snprintf(t->frame_id, sizeof(t->frame_id), "%s", t->target_id);
        nav_reset(s, t->frame_id, wait_until);
    }

    // Batch ALL setup commands into ONE single send()/write() syscall and wait for them
    // to finish BEFORE Page.navigate so Network.enable + Runtime.enable + __bw_rt +
    // motion tracker + Target.setAutoAttach (for cross-origin OOPIFs!) are guaranteed active from byte 0!
    int enable_net = !s->cdp.is_blood;
    bw_cdp_batch_begin(&s->cdp);
    int64_t ids[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int n_ids = 0;
    int64_t prev_id = 0;
    prev_id = bw_cdp_send_async(&s->cdp, t->session_id, "Page.enable", "{}", err, err_cap);
    ids[n_ids++] = prev_id;
    prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.setLifecycleEventsEnabled", "{\"enabled\":true}", err, err_cap) : 0;
    ids[n_ids++] = prev_id;
    prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.enable", "{}", err, err_cap) : 0;
    ids[n_ids++] = prev_id;
    if (enable_net) {
        prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Network.enable", "{\"maxTotalBufferSize\":0,\"maxResourceBufferSize\":0}", err, err_cap) : 0;
        ids[n_ids++] = prev_id;
        prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Target.setAutoAttach",
                                              "{\"autoAttach\":true,\"waitForDebuggerOnStart\":false,\"flatten\":true}", err, err_cap) : 0;
        ids[n_ids++] = prev_id;
        prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.addScriptToEvaluateOnNewDocument", mp.data, err, err_cap) : 0;
        ids[n_ids++] = prev_id;
    }
    prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.addScriptToEvaluateOnNewDocument", sp.data, err, err_cap) : 0;
    ids[n_ids++] = prev_id;
    if (!do_fused_nav) {
        prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.getFrameTree", "{}", err, err_cap) : 0;
        ids[n_ids++] = prev_id;
    }
    bw_buf_free(&sp);
    bw_buf_free(&mp);
    int all_ok = 1;
    for (int k = 0; k < n_ids; k++) if (ids[k] <= 0) all_ok = 0;
    if (!all_ok) {
        bw_cdp_batch_abort(&s->cdp);
        for (int k = 0; k < n_ids; k++) if (ids[k] > 0) bw_cdp_forget_id(&s->cdp, ids[k]);
        if (do_fused_nav) s->nav_waiting = 0;
        t->session_id[0] = '\0';
        return 0;
    }
    if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
        for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
        if (do_fused_nav) s->nav_waiting = 0;
        t->session_id[0] = '\0';
        return 0;
    }

    BwJson *r_last = NULL;
    for (int k = 0; k < n_ids; k++) {
        BwJson *rk = bw_cdp_wait_id(&s->cdp, ids[k], rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!rk) {
            for (int j = k + 1; j < n_ids; j++) bw_cdp_forget_id(&s->cdp, ids[j]);
            if (do_fused_nav) s->nav_waiting = 0;
            // Cleanly detach session so a retry doesn't leak a duplicate CDP session
            if (!s->cdp.disconnected && t->session_id[0]) {
                BwBuf dp;
                bw_buf_init(&dp, 192);
                bw_buf_puts(&dp, "{\"sessionId\":");
                bw_buf_put_json_cstr(&dp, t->session_id);
                bw_buf_putc(&dp, '}');
                char dummy[64];
                int64_t did = bw_cdp_send_async(&s->cdp, NULL, "Target.detachFromTarget", dp.data, dummy, sizeof(dummy));
                if (did > 0) bw_cdp_forget_id(&s->cdp, did);
                bw_buf_free(&dp);
            }
            t->session_id[0] = '\0';
            t->rt_context_id = 0;
            return 0;
        }
        if (!do_fused_nav && k == n_ids - 1) r_last = rk;
        else bw_json_free(rk);
    }

    t->attached = 1;
    t->is_fresh_target = 0;
    if ((s->route_count > 0 || s->block_assets) && !s->cdp.is_blood) {
        if (!session_apply_routes_to_tab(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
            if (do_fused_nav) s->nav_waiting = 0;
            return 0;
        }
    }
    if (do_fused_nav) {
        BwBuf np;
        bw_buf_init(&np, strlen(initial_nav_url) + 32);
        bw_buf_puts(&np, "{\"url\":");
        bw_buf_put_json_cstr(&np, initial_nav_url);
        bw_buf_putc(&np, '}');
        r_last = bw_cdp_call(&s->cdp, t->session_id, "Page.navigate", np.data,
                             rem_timeout_ms(until, timeout_ms), err, err_cap);
        bw_buf_free(&np);
        if (!r_last) {
            s->nav_waiting = 0;
            return 0;
        }
        const char *err_text = bw_json_str(bw_json_get(r_last, "errorText"), NULL);
        int is_dl = bw_json_bool(bw_json_get(r_last, "isDownload"), 0);
        const char *lid = bw_json_str(bw_json_get(r_last, "loaderId"), NULL);
        const char *fid = bw_json_str(bw_json_get(r_last, "frameId"), NULL);
        if (fid && fid[0]) {
            snprintf(t->frame_id, sizeof(t->frame_id), "%s", fid);
            snprintf(s->nav_frame_id, sizeof(s->nav_frame_id), "%s", fid);
        }
        if (err_text && err_text[0]) {
            snprintf(err, err_cap, "%s", err_text);
            bw_json_free(r_last);
            s->nav_waiting = 0;
            return 0;
        }
        if (is_dl) {
            snprintf(err, err_cap, "Navigation started a download");
            bw_json_free(r_last);
            s->nav_waiting = 0;
            return 0;
        }
        if (lid && lid[0]) {
            snprintf(s->nav_loader_id, sizeof(s->nav_loader_id), "%s", lid);
            int loader_match = (s->nav_last_loader[0] && strcmp(s->nav_last_loader, lid) == 0);
            if (loader_match && (s->nav_seen_load || (s->nav_want_dcl && s->nav_seen_dcl) ||
                                 (s->nav_want_commit && (s->nav_seen_commit || s->nav_seen_dcl)))) {
                s->nav_done = 1;
            }
        } else {
            s->nav_expect_same_doc = 1;
            if (s->nav_seen_same_doc) s->nav_done = 1;
        }
        bw_json_free(r_last);
        return nav_wait_loop(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap);
    }

    const BwJson *fr = bw_json_get(bw_json_get(r_last, "frameTree"), "frame");
    const char *fid = bw_json_str(bw_json_get(fr, "id"), "");
    const char *u = bw_json_str(bw_json_get(fr, "url"), "about:blank");
    const char *frag = bw_json_str(bw_json_get(fr, "urlFragment"), "");
    snprintf(t->frame_id, sizeof(t->frame_id), "%s", fid);
    snprintf(t->url, sizeof(t->url), "%s%s", u, frag);
    bw_json_free(r_last);
    return 1;
}

static int tab_ensure_attached(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap) {
    return tab_ensure_attached_ex(s, t, NULL, NULL, timeout_ms, err, err_cap);
}

static int check_eval_exception(const BwJson *resp, char *err, size_t err_cap) {
    const BwJson *ex = bw_json_get(resp, "exceptionDetails");
    if (!ex || ex->type == BW_J_NULL) return 0;
    const BwJson *exc = bw_json_get(ex, "exception");
    const char *desc = bw_json_str(bw_json_get(exc, "description"), NULL);
    if (!desc || !desc[0]) {
        const BwJson *val = bw_json_get(exc, "value");
        if (val && val->type == BW_J_STR && val->u.str.s[0]) {
            snprintf(err, err_cap, "%s", val->u.str.s);
            return 1;
        }
        if (val && val->type == BW_J_NUM) {
            snprintf(err, err_cap, "%.15g", val->u.n);
            return 1;
        }
        if (val && val->type == BW_J_BOOL) {
            snprintf(err, err_cap, "%s", val->u.b ? "true" : "false");
            return 1;
        }
        desc = bw_json_str(bw_json_get(ex, "text"), "JavaScript evaluation error");
    }
    snprintf(err, err_cap, "%s", desc);
    return 1;
}

static BwJson *tab_eval_ctx(BwSession *s, BwTab *t, const char *expr,
                            int64_t context_id, int await_promise, int return_by_value,
                            int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return NULL;
    BwBuf p;
    bw_buf_init(&p, strlen(expr) + 128);
    bw_buf_puts(&p, "{\"expression\":");
    bw_buf_put_json_cstr(&p, expr);
    if (context_id > 0) {
        bw_buf_puts(&p, ",\"contextId\":");
        bw_buf_put_i64(&p, context_id);
    }
    bw_buf_puts(&p, await_promise ? ",\"awaitPromise\":true" : ",\"awaitPromise\":false");
    if (return_by_value) bw_buf_puts(&p, ",\"returnByValue\":true");
    bw_buf_putc(&p, '}');
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Runtime.evaluate", p.data, timeout_ms, err, err_cap);
    bw_buf_free(&p);
    if (!r) return NULL;
    if (check_eval_exception(r, err, err_cap)) {
        bw_json_free(r);
        return NULL;
    }
    return r;
}

static BwJson *tab_eval_raw(BwSession *s, BwTab *t, const char *expr,
                            int await_promise, int return_by_value,
                            int timeout_ms, char *err, size_t err_cap) {
    return tab_eval_ctx(s, t, expr, 0, await_promise, return_by_value, timeout_ms, err, err_cap);
}

static void tab_get_title(BwSession *s, BwTab *t, char *out, size_t cap, int timeout_ms) {
    out[0] = '\0';
    char err[256];
    BwJson *r = tab_eval_raw(s, t, "document.title", 0, 1, timeout_ms > 0 ? timeout_ms : 5000, err, sizeof(err));
    if (!r) return;
    const char *v = bw_json_str(bw_json_get(bw_json_get(r, "result"), "value"), "");
    snprintf(out, cap, "%s", v);
    bw_json_free(r);
}

static void write_page_info_json(BwSession *s, BwTab *t, const char *title_opt, BwBuf *out, int timeout_ms) {
    char title[1024];
    if (title_opt) snprintf(title, sizeof(title), "%s", title_opt);
    else if (t->is_fresh_target && strcmp(t->url, "about:blank") == 0) title[0] = '\0';
    else tab_get_title(s, t, title, sizeof(title), timeout_ms);
    int idx = session_tab_index(s, t);
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"url\":");
    bw_buf_put_json_cstr(out, t->url);
    bw_buf_puts(out, ",\"title\":");
    bw_buf_put_json_cstr(out, title);
    bw_buf_puts(out, ",\"tabIndex\":");
    bw_buf_put_i64(out, idx);
    bw_buf_putc(out, '}');
}

// ============================================================================
// Navigation with strict waitUntil ('load' default | 'domcontentloaded' | 'commit')
// ============================================================================

static void nav_reset(BwSession *s, const char *frame_id, const char *wait_until) {
    s->nav_waiting = 1;
    s->nav_done = 0;
    snprintf(s->nav_frame_id, sizeof(s->nav_frame_id), "%s", frame_id);
    s->nav_loader_id[0] = '\0';
    s->nav_last_loader[0] = '\0';
    s->nav_want_dcl = (wait_until && strcmp(wait_until, "domcontentloaded") == 0);
    s->nav_want_commit = (wait_until && strcmp(wait_until, "commit") == 0);
    s->nav_expect_same_doc = 0;
    s->nav_any_match = 0;
    s->nav_seen_load = 0;
    s->nav_seen_dcl = 0;
    s->nav_seen_commit = 0;
    s->nav_seen_same_doc = 0;
}

static int nav_wait_loop(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap) {
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    while (!s->nav_done) {
        if (t && t->closed) {
            s->nav_waiting = 0;
            snprintf(err, err_cap, "Tab was closed");
            return 0;
        }
        if (s->cdp.disconnected) {
            s->nav_waiting = 0;
            snprintf(err, err_cap, "Browser disconnected during navigation");
            return 0;
        }
        if (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud)) {
            s->nav_waiting = 0;
            snprintf(err, err_cap, "Operation cancelled");
            return 0;
        }
        int slice = 25;
        if (timeout_ms > 0) {
            double rem = until - bw_now_ms();
            if (rem <= 0.0) {
                s->nav_waiting = 0;
                snprintf(err, err_cap, "Navigation timed out");
                return 0;
            }
            if (rem < slice) slice = (int)rem + 1;
        }
        bw_cdp_poll(&s->cdp, slice);
    }
    s->nav_waiting = 0;
    return 1;
}

static int tab_goto(BwSession *s, BwTab *t, const char *url, const char *wait_until,
                    int timeout_ms, char *err, size_t err_cap) {
    if (!t->attached && t->is_fresh_target && (s->cdp.owns_process || s->shared_browser != NULL) &&
        url && url[0] && strcmp(url, "about:blank") != 0) {
        tab_clear_snap(t);
        return tab_ensure_attached_ex(s, t, url, wait_until, timeout_ms, err, err_cap);
    }
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;
    tab_clear_snap(t);
    nav_reset(s, t->frame_id, wait_until);

    BwBuf p;
    bw_buf_init(&p, strlen(url) + 32);
    bw_buf_puts(&p, "{\"url\":");
    bw_buf_put_json_cstr(&p, url);
    bw_buf_putc(&p, '}');
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.navigate", p.data, timeout_ms, err, err_cap);
    bw_buf_free(&p);
    if (!r) { s->nav_waiting = 0; return 0; }

    const char *err_text = bw_json_str(bw_json_get(r, "errorText"), NULL);
    int is_dl = bw_json_bool(bw_json_get(r, "isDownload"), 0);
    const char *lid = bw_json_str(bw_json_get(r, "loaderId"), NULL);
    if (err_text && err_text[0]) {
        snprintf(err, err_cap, "%s", err_text);
        bw_json_free(r);
        s->nav_waiting = 0;
        return 0;
    }
    if (is_dl) {
        snprintf(err, err_cap, "Navigation started a download");
        bw_json_free(r);
        s->nav_waiting = 0;
        return 0;
    }

    if (lid && lid[0]) {
        snprintf(s->nav_loader_id, sizeof(s->nav_loader_id), "%s", lid);
        int loader_match = (s->nav_last_loader[0] && strcmp(s->nav_last_loader, lid) == 0);
        if (loader_match && (s->nav_seen_load || (s->nav_want_dcl && s->nav_seen_dcl) ||
                             (s->nav_want_commit && (s->nav_seen_commit || s->nav_seen_dcl)))) {
            s->nav_done = 1;
        }
    } else {
        s->nav_expect_same_doc = 1;
        if (s->nav_seen_same_doc) s->nav_done = 1;
    }
    bw_json_free(r);
    return nav_wait_loop(s, t, timeout_ms, err, err_cap);
}

// ============================================================================
// Keyboard / Chord Engine (100% parity with direct-session.js & direct-press.test.js)
// ============================================================================

typedef struct {
    const char *name;
    int         vk;
    const char *code;
} KeySpec;

static const KeySpec NAMED_KEYS[] = {
    {"Backspace", 8, "Backspace"}, {"Tab", 9, "Tab"}, {"Enter", 13, "Enter"},
    {"Shift", 16, "ShiftLeft"}, {"Control", 17, "ControlLeft"}, {"Alt", 18, "AltLeft"},
    {"Escape", 27, "Escape"}, {" ", 32, "Space"},
    {"PageUp", 33, "PageUp"}, {"PageDown", 34, "PageDown"},
    {"End", 35, "End"}, {"Home", 36, "Home"},
    {"ArrowLeft", 37, "ArrowLeft"}, {"ArrowUp", 38, "ArrowUp"},
    {"ArrowRight", 39, "ArrowRight"}, {"ArrowDown", 40, "ArrowDown"},
    {"Insert", 45, "Insert"}, {"Delete", 46, "Delete"}, {"Meta", 91, "MetaLeft"},
    {NULL, 0, NULL}
};

static const KeySpec PUNCT_KEYS[] = {
    {")", 48, "Digit0"}, {"!", 49, "Digit1"}, {"@", 50, "Digit2"}, {"#", 51, "Digit3"},
    {"$", 52, "Digit4"}, {"%", 53, "Digit5"}, {"^", 54, "Digit6"}, {"&", 55, "Digit7"},
    {"*", 56, "Digit8"}, {"(", 57, "Digit9"},
    {";", 186, "Semicolon"}, {":", 186, "Semicolon"},
    {"=", 187, "Equal"}, {"+", 187, "Equal"},
    {",", 188, "Comma"}, {"<", 188, "Comma"},
    {"-", 189, "Minus"}, {"_", 189, "Minus"},
    {".", 190, "Period"}, {">", 190, "Period"},
    {"/", 191, "Slash"}, {"?", 191, "Slash"},
    {"`", 192, "Backquote"}, {"~", 192, "Backquote"},
    {"[", 219, "BracketLeft"}, {"{", 219, "BracketLeft"},
    {"\\", 220, "Backslash"}, {"|", 220, "Backslash"},
    {"]", 221, "BracketRight"}, {"}", 221, "BracketRight"},
    {"'", 222, "Quote"}, {"\"", 222, "Quote"},
    {NULL, 0, NULL}
};

static int utf8_codepoint_count(const char *s) {
    int count = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        if ((*p & 0xc0) != 0x80) count++;
        p++;
    }
    return count;
}

// Queues keyDown + keyUp for a chord (returns 1 on success and writes 2 CDP ids)
static int queue_key_chord_sid(BwSession *s, const char *cdp_sid, const char *chord,
                               int64_t out_ids[2], char *err, size_t err_cap) {
    if (!chord || !chord[0]) { snprintf(err, err_cap, "Unknown key: "); return 0; }
    int mask = 0;
    char key_buf[64] = {0};

    if (strcmp(chord, "+") == 0) {
        strcpy(key_buf, "+");
    } else {
        // Handle trailing "++" as modifier + "+"
        size_t clen = strlen(chord);
        int trailing_plus = (clen >= 2 && chord[clen - 1] == '+' && chord[clen - 2] == '+');
        char tmp[128];
        if (clen >= sizeof(tmp)) { snprintf(err, err_cap, "Key chord too long"); return 0; }
        memcpy(tmp, chord, clen + 1);
        if (trailing_plus) {
            tmp[clen - 1] = '\0';
            strcpy(key_buf, "+");
        }
        // Split modifiers on '+'
        char *p = tmp;
        for (;;) {
            char *plus = strchr(p, '+');
            if (!plus) {
                if (!trailing_plus) snprintf(key_buf, sizeof(key_buf), "%s", p);
                break;
            }
            *plus = '\0';
            if (strcmp(p, "Alt") == 0) mask |= 1;
            else if (strcmp(p, "Control") == 0) mask |= 2;
#ifdef __APPLE__
            else if (strcmp(p, "ControlOrMeta") == 0) mask |= 4;
#else
            else if (strcmp(p, "ControlOrMeta") == 0) mask |= 2;
#endif
            else if (strcmp(p, "Meta") == 0) mask |= 4;
            else if (strcmp(p, "Shift") == 0) mask |= 8;
            else {
                snprintf(err, err_cap, "Unknown key modifier: %s", p);
                return 0;
            }
            p = plus + 1;
        }
    }

    char val[64];
    char phys_code[32] = {0};
    int phys_vk = 0;
    int force_no_text = 0;
    if (strcmp(key_buf, "Space") == 0) strcpy(val, " ");
    else if (strncmp(key_buf, "Key", 3) == 0 && isupper((unsigned char)key_buf[3]) && key_buf[4] == '\0') {
        char ch = (mask & 8) ? key_buf[3] : (char)tolower((unsigned char)key_buf[3]);
        val[0] = ch; val[1] = '\0';
        snprintf(phys_code, sizeof(phys_code), "%s", key_buf);
        phys_vk = (int)key_buf[3];
    } else if (strncmp(key_buf, "Digit", 5) == 0 && isdigit((unsigned char)key_buf[5]) && key_buf[6] == '\0') {
        static const char SHIFTED_DIGITS[11] = ")!@#$%^&*(";
        int d = key_buf[5] - '0';
        val[0] = (mask & 8) ? SHIFTED_DIGITS[d] : key_buf[5];
        val[1] = '\0';
        snprintf(phys_code, sizeof(phys_code), "%s", key_buf);
        phys_vk = (int)key_buf[5];
    } else if (strcmp(key_buf, "NumpadEnter") == 0) {
        strcpy(val, "Enter"); strcpy(phys_code, "NumpadEnter"); phys_vk = 13;
    } else if (strncmp(key_buf, "Numpad", 6) == 0 && isdigit((unsigned char)key_buf[6]) && key_buf[7] == '\0') {
        // Match Playwright USKeyboardLayout (NumLock off): Numpad0..9 -> navigation keys
        static const char *const NUMPAD_KEYS[10] = {
            "Insert", "End", "ArrowDown", "PageDown", "ArrowLeft",
            "Clear", "ArrowRight", "Home", "ArrowUp", "PageUp"
        };
        static const int NUMPAD_VKS[10] = { 45, 35, 40, 34, 37, 12, 39, 36, 38, 33 };
        int d = key_buf[6] - '0';
        snprintf(val, sizeof(val), "%s", NUMPAD_KEYS[d]);
        snprintf(phys_code, sizeof(phys_code), "%s", key_buf);
        phys_vk = NUMPAD_VKS[d];
        force_no_text = 1;
    } else if (strcmp(key_buf, "NumpadAdd") == 0)      { strcpy(val, "+"); strcpy(phys_code, "NumpadAdd"); phys_vk = 107; }
    else if (strcmp(key_buf, "NumpadSubtract") == 0)   { strcpy(val, "-"); strcpy(phys_code, "NumpadSubtract"); phys_vk = 109; }
    else if (strcmp(key_buf, "NumpadMultiply") == 0)   { strcpy(val, "*"); strcpy(phys_code, "NumpadMultiply"); phys_vk = 106; }
    else if (strcmp(key_buf, "NumpadDivide") == 0)     { strcpy(val, "/"); strcpy(phys_code, "NumpadDivide"); phys_vk = 111; }
    else if (strcmp(key_buf, "NumpadDecimal") == 0)    { strcpy(val, "Delete"); strcpy(phys_code, "NumpadDecimal"); phys_vk = 46; force_no_text = 1; }
    else if ((mask & 8) && strlen(key_buf) == 1 && key_buf[0] >= 'a' && key_buf[0] <= 'z') {
        val[0] = (char)(key_buf[0] - 'a' + 'A');
        val[1] = '\0';
    } else {
        snprintf(val, sizeof(val), "%s", key_buf);
    }

    int is_char = (utf8_codepoint_count(val) == 1);
    int named_vk = phys_vk;
    char key_code[32] = {0};
    if (phys_code[0]) snprintf(key_code, sizeof(key_code), "%s", phys_code);
    for (int i = 0; !named_vk && NAMED_KEYS[i].name; i++) {
        if (strcmp(val, NAMED_KEYS[i].name) == 0) {
            named_vk = NAMED_KEYS[i].vk;
            snprintf(key_code, sizeof(key_code), "%s", NAMED_KEYS[i].code);
            break;
        }
    }
    if (!named_vk && val[0] == 'F' && isdigit((unsigned char)val[1])) {
        int fn = atoi(val + 1);
        if (fn >= 1 && fn <= 12 && ((fn < 10 && val[2] == '\0') || (fn >= 10 && val[3] == '\0'))) {
            named_vk = 111 + fn;
            snprintf(key_code, sizeof(key_code), "%s", val);
        }
    }
    int char_vk = 0;
    if (!named_vk) {
        for (int i = 0; PUNCT_KEYS[i].name; i++) {
            if (strcmp(val, PUNCT_KEYS[i].name) == 0) {
                char_vk = PUNCT_KEYS[i].vk;
                snprintf(key_code, sizeof(key_code), "%s", PUNCT_KEYS[i].code);
                break;
            }
        }
        if (!char_vk && strlen(val) == 1) {
            unsigned char ch = (unsigned char)val[0];
            if (isalpha(ch)) {
                char up = (char)toupper(ch);
                char_vk = (int)up;
                snprintf(key_code, sizeof(key_code), "Key%c", up);
            } else if (isdigit(ch)) {
                char_vk = (int)ch;
                snprintf(key_code, sizeof(key_code), "Digit%c", ch);
            }
        }
    }

    if (!named_vk && !is_char) {
        snprintf(err, err_cap, "Unknown key: %s", key_buf);
        return 0;
    }
    int vk = named_vk ? named_vk : char_vk;
    const char *text = NULL;
    if (!force_no_text && !(mask & 7)) {
        if (is_char) text = val;
        else if (strcmp(val, "Enter") == 0) text = "\r";
    }

    BwBuf pdown, pup;
    bw_buf_init(&pdown, 192);
    bw_buf_init(&pup, 192);

    bw_buf_puts(&pdown, "{\"key\":");
    bw_buf_put_json_cstr(&pdown, val);
    bw_buf_puts(&pdown, ",\"modifiers\":");
    bw_buf_put_i64(&pdown, mask);
    bw_buf_puts(&pdown, ",\"windowsVirtualKeyCode\":");
    bw_buf_put_i64(&pdown, vk);
    if (key_code[0]) {
        bw_buf_puts(&pdown, ",\"code\":");
        bw_buf_put_json_cstr(&pdown, key_code);
    }
    // Copy common prefix to pup
    bw_buf_append(&pup, pdown.data, pdown.len);

    bw_buf_puts(&pdown, text ? ",\"type\":\"keyDown\",\"text\":" : ",\"type\":\"rawKeyDown\"");
    if (text) bw_buf_put_json_cstr(&pdown, text);
    bw_buf_putc(&pdown, '}');

    bw_buf_puts(&pup, ",\"type\":\"keyUp\"}");

    out_ids[0] = bw_cdp_send_async(&s->cdp, cdp_sid, "Input.dispatchKeyEvent", pdown.data, err, err_cap);
    out_ids[1] = out_ids[0] ? bw_cdp_send_async(&s->cdp, cdp_sid, "Input.dispatchKeyEvent", pup.data, err, err_cap) : 0;
    bw_buf_free(&pdown);
    bw_buf_free(&pup);
    if (out_ids[0] > 0 && out_ids[1] <= 0) {
        bw_cdp_forget_id(&s->cdp, out_ids[0]);
        out_ids[0] = 0;
        return 0;
    }
    return (out_ids[0] > 0 && out_ids[1] > 0);
}

static int tab_press_chord_sid(BwSession *s, BwTab *t, const char *cdp_sid, const char *chord, int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;
    const char *sid = (cdp_sid && cdp_sid[0]) ? cdp_sid : t->session_id;
    int64_t ids[2] = {0, 0};
    bw_cdp_batch_begin(&s->cdp);
    if (!queue_key_chord_sid(s, sid, chord, ids, err, err_cap)) {
        bw_cdp_batch_abort(&s->cdp);
        return 0;
    }
    if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
        bw_cdp_forget_id(&s->cdp, ids[0]);
        bw_cdp_forget_id(&s->cdp, ids[1]);
        return 0;
    }
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    BwJson *r1 = bw_cdp_wait_id(&s->cdp, ids[0], rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r1) { bw_cdp_forget_id(&s->cdp, ids[1]); return 0; }
    bw_json_free(r1);
    BwJson *r2 = bw_cdp_wait_id(&s->cdp, ids[1], rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r2) return 0;
    bw_json_free(r2);
    return 1;
}

// Pipelined pressSequentially: batches up to 128 chars (256 CDP msgs) into ONE single send()/write() syscall!
static int tab_type_text_pipelined_sid(BwSession *s, BwTab *t, const char *cdp_sid, const char *text, int timeout_ms, char *err, size_t err_cap) {
    const char *sid = (cdp_sid && cdp_sid[0]) ? cdp_sid : t->session_id;
    const unsigned char *p = (const unsigned char *)text;
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    while (*p) {
        int64_t ids[256];
        int n_ids = 0;
        bw_cdp_batch_begin(&s->cdp);
        while (*p && n_ids < 254) {
            if (*p == '\t') {
                // Match Playwright pressSequentially('\t'): insert literal tab char without moving focus!
                int64_t tid = bw_cdp_send_async(&s->cdp, sid, "Input.insertText",
                                                "{\"text\":\"\\t\"}", err, err_cap);
                if (tid <= 0) {
                    bw_cdp_batch_abort(&s->cdp);
                    for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
                    return 0;
                }
                ids[n_ids++] = tid;
                p++;
                continue;
            }
            char ch_buf[8];
            const char *chord = ch_buf;
            if (*p == '\n') { chord = "Enter"; p++; }
            else {
                int len = 1;
                if ((*p & 0xe0) == 0xc0) len = 2;
                else if ((*p & 0xf0) == 0xe0) len = 3;
                else if ((*p & 0xf8) == 0xf0) len = 4;
                int actual = 0;
                while (actual < len && p[actual]) { ch_buf[actual] = (char)p[actual]; actual++; }
                ch_buf[actual] = '\0';
                p += actual;
            }
            int64_t pair[2];
            if (!queue_key_chord_sid(s, sid, chord, pair, err, err_cap)) {
                bw_cdp_batch_abort(&s->cdp);
                for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
                return 0;
            }
            ids[n_ids++] = pair[0];
            ids[n_ids++] = pair[1];
        }
        if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
            for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
            return 0;
        }
        for (int k = 0; k < n_ids; k++) {
            BwJson *r = bw_cdp_wait_id(&s->cdp, ids[k], rem_timeout_ms(until, timeout_ms), err, err_cap);
            if (!r) {
                for (int j = k + 1; j < n_ids; j++) bw_cdp_forget_id(&s->cdp, ids[j]);
                return 0;
            }
            bw_json_free(r);
        }
    }
    return 1;
}

// ============================================================================
// Cross-Origin Iframe (OOPIF) & Same-Origin Subframe Resolution Engine
// Zero extra RTTs on single-frame pages!
// ============================================================================

typedef struct {
    int  index;
    char id[128];
    char parent_id[128];
    char url[2048];
    char name[256];
    char security_origin[256];
    int  is_main;
    int  is_cross_origin;
    int  is_oopif;
} BwFrameInfo;

typedef struct {
    char session_id[128];
    char frame_id[128];
    int  is_oopif;
    int  is_main;
    int  is_cross_origin;
} BwFrameTarget;

static int frame_ensure_rt_world(BwSession *s, BwTab *t, const BwFrameTarget *ft, int timeout_ms, char *err, size_t err_cap);
static int64_t frame_get_rt_cid(BwTab *t, const BwFrameTarget *ft);

static BwJson *sid_eval_ctx(BwSession *s, const char *cdp_sid, const char *expr,
                            int64_t context_id, int await_promise, int return_by_value,
                            int timeout_ms, char *err, size_t err_cap) {
    BwBuf p;
    bw_buf_init(&p, strlen(expr) + 128);
    bw_buf_puts(&p, "{\"expression\":");
    bw_buf_put_json_cstr(&p, expr);
    if (context_id > 0) {
        bw_buf_puts(&p, ",\"contextId\":");
        bw_buf_put_i64(&p, context_id);
    }
    bw_buf_puts(&p, await_promise ? ",\"awaitPromise\":true" : ",\"awaitPromise\":false");
    if (return_by_value) bw_buf_puts(&p, ",\"returnByValue\":true");
    bw_buf_putc(&p, '}');
    BwJson *r = bw_cdp_call(&s->cdp, cdp_sid, "Runtime.evaluate", p.data, timeout_ms, err, err_cap);
    bw_buf_free(&p);
    if (!r) return NULL;
    if (check_eval_exception(r, err, err_cap)) {
        bw_json_free(r);
        return NULL;
    }
    return r;
}

static int oopif_ensure_ready(BwSession *s, BwTab *t, int oopif_idx, int timeout_ms, char *err, size_t err_cap) {
    if (oopif_idx < 0 || (size_t)oopif_idx >= t->oopif_count) {
        snprintf(err, err_cap, "Frame no longer attached");
        return 0;
    }
    if (t->oopifs[oopif_idx].attached_ready) return 1;
    // Copy session_id locally because CDP calls can pump events that mutate t->oopifs!
    char sid[128], tid[128];
    snprintf(sid, sizeof(sid), "%s", t->oopifs[oopif_idx].session_id);
    snprintf(tid, sizeof(tid), "%s", t->oopifs[oopif_idx].target_id);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    session_ensure_motion_ev(s);
    char *rt_src = bw_dup_with_motion_ev(BW_RUNTIME_JS, s->motion_ev);
    char *mt_src = bw_dup_with_motion_ev(BW_MOTION_TRACKER_JS, s->motion_ev);
    if (!rt_src || !mt_src) {
        free(rt_src); free(mt_src);
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    BwBuf sp, mp;
    bw_buf_init(&sp, strlen(rt_src) + 96);
    bw_buf_puts(&sp, "{\"source\":");
    bw_buf_put_json_cstr(&sp, rt_src);
    if (!s->cdp.is_blood) bw_buf_puts(&sp, ",\"worldName\":\"__bw_rt\"");
    bw_buf_putc(&sp, '}');

    bw_buf_init(&mp, strlen(mt_src) + 32);
    bw_buf_puts(&mp, "{\"source\":");
    bw_buf_put_json_cstr(&mp, mt_src);
    bw_buf_putc(&mp, '}');
    free(rt_src);
    free(mt_src);

    bw_cdp_batch_begin(&s->cdp);
    int64_t ids[7] = {0, 0, 0, 0, 0, 0, 0};
    int n_ids = 0;
    int64_t prev = 0;
    prev = bw_cdp_send_async(&s->cdp, sid, "Page.enable", "{}", err, err_cap);
    ids[n_ids++] = prev;
    prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Runtime.enable", "{}", err, err_cap) : 0;
    ids[n_ids++] = prev;
    if (!s->cdp.is_blood) {
        prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Network.enable", "{\"maxTotalBufferSize\":0,\"maxResourceBufferSize\":0}", err, err_cap) : 0;
        ids[n_ids++] = prev;
    }
    prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Target.setAutoAttach",
                                    "{\"autoAttach\":true,\"waitForDebuggerOnStart\":false,\"flatten\":true}", err, err_cap) : 0;
    ids[n_ids++] = prev;
    prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Page.addScriptToEvaluateOnNewDocument", mp.data, err, err_cap) : 0;
    ids[n_ids++] = prev;
    prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Page.addScriptToEvaluateOnNewDocument", sp.data, err, err_cap) : 0;
    ids[n_ids++] = prev;
    prev = prev ? bw_cdp_send_async(&s->cdp, sid, "Page.getFrameTree", "{}", err, err_cap) : 0;
    ids[n_ids++] = prev;
    bw_buf_free(&sp);
    bw_buf_free(&mp);

    int all_ok = 1;
    for (int k = 0; k < n_ids; k++) if (ids[k] <= 0) all_ok = 0;
    if (!all_ok) {
        bw_cdp_batch_abort(&s->cdp);
        for (int k = 0; k < n_ids; k++) if (ids[k] > 0) bw_cdp_forget_id(&s->cdp, ids[k]);
        return 0;
    }
    if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
        for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
        return 0;
    }
    BwJson *ft = NULL;
    for (int k = 0; k < n_ids; k++) {
        BwJson *rk = bw_cdp_wait_id(&s->cdp, ids[k], rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!rk) {
            for (int j = k + 1; j < n_ids; j++) bw_cdp_forget_id(&s->cdp, ids[j]);
            if (ft) bw_json_free(ft);
            return 0;
        }
        if (k == n_ids - 1) ft = rk;
        else bw_json_free(rk);
    }
    // Re-lookup OOPIF by target_id in case t->oopifs reallocated during wait
    int idx = tab_find_oopif_by_tid(t, tid);
    if (idx < 0) {
        if (ft) bw_json_free(ft);
        snprintf(err, err_cap, "Frame detached while initializing");
        return 0;
    }
    if (ft) {
        const BwJson *fr = bw_json_get(bw_json_get(ft, "frameTree"), "frame");
        const char *u = bw_json_str(bw_json_get(fr, "url"), "");
        const char *fn = bw_json_str(bw_json_get(fr, "name"), "");
        if (u[0]) snprintf(t->oopifs[idx].url, sizeof(t->oopifs[idx].url), "%s", u);
        if (fn[0]) snprintf(t->oopifs[idx].name, sizeof(t->oopifs[idx].name), "%s", fn);
        bw_json_free(ft);
    }
    t->oopifs[idx].attached_ready = 1;
    if ((s->route_count > 0 || s->block_assets) && !s->cdp.is_blood) {
        char rerr[256] = {0};
        (void)session_apply_routes_to_sid(s, t, sid, NULL, 1, tid, rem_timeout_ms(until, timeout_ms), rerr, sizeof(rerr));
    }
    return 1;
}

static int walk_frame_tree_json(const BwTab *t, const BwJson *node, int is_root, int depth,
                                const char *main_origin,
                                BwFrameInfo **list, size_t *count, size_t *cap) {
    if (!node || node->type != BW_J_OBJ || depth > 32) return 1;
    const BwJson *fr = bw_json_get(node, "frame");
    char root_origin[256] = {0};
    if (main_origin && main_origin[0]) snprintf(root_origin, sizeof(root_origin), "%s", main_origin);
    if (fr && fr->type == BW_J_OBJ) {
        const char *fid = bw_json_str(bw_json_get(fr, "id"), "");
        const char *pid = bw_json_str(bw_json_get(fr, "parentId"), "");
        const char *url = bw_json_str(bw_json_get(fr, "url"), "");
        const char *frag = bw_json_str(bw_json_get(fr, "urlFragment"), "");
        const char *name = bw_json_str(bw_json_get(fr, "name"), "");
        const char *orig = bw_json_str(bw_json_get(fr, "securityOrigin"), "");
        if (is_root && orig[0]) snprintf(root_origin, sizeof(root_origin), "%s", orig);
        if (fid[0]) {
            if (*count == *cap) {
                size_t nc = *cap ? (*cap * 2) : 8;
                BwFrameInfo *nl = (BwFrameInfo *)realloc(*list, nc * sizeof(BwFrameInfo));
                if (!nl) return 0;
                *list = nl;
                *cap = nc;
            }
            BwFrameInfo *fi = &(*list)[*count];
            memset(fi, 0, sizeof(*fi));
            fi->index = (int)(*count);
            snprintf(fi->id, sizeof(fi->id), "%s", fid);
            if (pid[0]) snprintf(fi->parent_id, sizeof(fi->parent_id), "%s", pid);
            snprintf(fi->url, sizeof(fi->url), "%s%s", url, frag);
            snprintf(fi->name, sizeof(fi->name), "%s", name);
            if (orig[0]) snprintf(fi->security_origin, sizeof(fi->security_origin), "%s", orig);
            fi->is_main = is_root ? 1 : 0;
            int oi = is_root ? -1 : tab_find_oopif_by_tid(t, fid);
            fi->is_oopif = (oi >= 0) ? 1 : 0;
            int is_data_url = (strncmp(url, "data:", 5) == 0);
            int origin_diff = (!is_root && (is_data_url ||
                               (orig[0] && root_origin[0] && strcmp(orig, root_origin) != 0)));
            fi->is_cross_origin = (oi >= 0 || origin_diff) ? 1 : 0;
            if (oi >= 0 && t->oopifs[oi].url[0] && (!url[0] || strcmp(url, "about:blank") == 0)) {
                snprintf(fi->url, sizeof(fi->url), "%s", t->oopifs[oi].url);
            }
            if (oi >= 0 && !fi->name[0] && t->oopifs[oi].name[0]) {
                snprintf(fi->name, sizeof(fi->name), "%s", t->oopifs[oi].name);
            }
            (*count)++;
        }
    }
    const BwJson *kids = bw_json_get(node, "childFrames");
    if (kids && kids->type == BW_J_ARR) {
        for (size_t i = 0; i < kids->u.arr.len; i++) {
            if (!walk_frame_tree_json(t, kids->u.arr.items[i], 0, depth + 1, root_origin, list, count, cap)) {
                return 0;
            }
        }
    }
    return 1;
}

static int collect_tab_frames(BwSession *s, BwTab *t, int timeout_ms,
                              BwFrameInfo **out_list, size_t *out_count,
                              char *err, size_t err_cap) {
    *out_list = NULL;
    *out_count = 0;
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}

    // Initialize any uninitialized attached OOPIFs (up to 3 passes for nested OOPIFs)
    // so url, HTML name, and nested OOPIFs are always populated even before first snapshot!
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    for (int pass = 0; pass < 3 && t->oopif_count > 0; pass++) {
        size_t n_snap = t->oopif_count;
        char (*tids)[128] = (char (*)[128])calloc(n_snap, 128);
        if (!tids) break;
        size_t todo = 0;
        for (size_t k = 0; k < n_snap; k++) {
            if (!t->oopifs[k].attached_ready) snprintf(tids[todo++], 128, "%s", t->oopifs[k].target_id);
        }
        int any_init = 0;
        for (size_t k = 0; k < todo; k++) {
            int oi = tab_find_oopif_by_tid(t, tids[k]);
            if (oi >= 0 && !t->oopifs[oi].attached_ready) {
                char oerr[256] = {0};
                if (oopif_ensure_ready(s, t, oi, rem_timeout_ms(until, timeout_ms), oerr, sizeof(oerr))) {
                    any_init = 1;
                }
            }
        }
        free(tids);
        while (bw_cdp_poll(&s->cdp, 0) > 0) {}
        if (!any_init) break;
    }

    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.getFrameTree", "{}", rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r) return 0;
    BwFrameInfo *list = NULL;
    size_t count = 0, cap = 0;
    int wok = walk_frame_tree_json(t, bw_json_get(r, "frameTree"), 1, 0, "", &list, &count, &cap);
    bw_json_free(r);
    if (!wok) { free(list); snprintf(err, err_cap, "Out of memory"); return 0; }

    // Append any attached OOPIFs not present in top-level Page.getFrameTree (standard for Chromium OOPIFs!)
    for (size_t k = 0; k < t->oopif_count; k++) {
        int seen = 0;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(list[i].id, t->oopifs[k].target_id) == 0) { seen = 1; break; }
        }
        if (!seen) {
            if (count == cap) {
                size_t nc = cap ? (cap * 2) : 8;
                BwFrameInfo *nl = (BwFrameInfo *)realloc(list, nc * sizeof(BwFrameInfo));
                if (!nl) { free(list); snprintf(err, err_cap, "Out of memory"); return 0; }
                list = nl;
                cap = nc;
            }
            BwFrameInfo *fi = &list[count];
            memset(fi, 0, sizeof(*fi));
            fi->index = (int)count;
            snprintf(fi->id, sizeof(fi->id), "%s", t->oopifs[k].target_id);
            snprintf(fi->url, sizeof(fi->url), "%s", t->oopifs[k].url);
            snprintf(fi->name, sizeof(fi->name), "%s", t->oopifs[k].name);
            fi->is_main = 0;
            fi->is_cross_origin = 1;
            fi->is_oopif = 1;
            count++;
        }
    }
    *out_list = list;
    *out_count = count;
    return 1;
}

static int resolve_iframe_selector_to_fid(BwSession *s, BwTab *t, const char *sel,
                                          int timeout_ms, char *out_fid, size_t fid_cap) {
    out_fid[0] = '\0';
    BwFrameTarget mft;
    memset(&mft, 0, sizeof(mft));
    snprintf(mft.session_id, sizeof(mft.session_id), "%s", t->session_id);
    snprintf(mft.frame_id, sizeof(mft.frame_id), "%s", t->frame_id);
    mft.is_main = 1;
    char dummy[128] = {0};
    int64_t cid = 0;
    if (!s->cdp.is_blood && frame_ensure_rt_world(s, t, &mft, timeout_ms, dummy, sizeof(dummy))) {
        cid = frame_get_rt_cid(t, &mft);
    }
    BwBuf expr;
    bw_buf_init(&expr, strlen(sel) + 64);
    bw_buf_puts(&expr, "document.querySelector(");
    bw_buf_put_json_cstr(&expr, sel);
    bw_buf_putc(&expr, ')');
    BwJson *r = sid_eval_ctx(s, t->session_id, expr.data, cid, 0, 0, timeout_ms, dummy, sizeof(dummy));
    bw_buf_free(&expr);
    if (!r) return 0;
    const char *oid = bw_json_str(bw_json_get(bw_json_get(r, "result"), "objectId"), NULL);
    if (!oid || !oid[0]) { bw_json_free(r); return 0; }
    char oid_copy[256];
    snprintf(oid_copy, sizeof(oid_copy), "%s", oid);
    bw_json_free(r);

    BwBuf dp;
    bw_buf_init(&dp, 300);
    bw_buf_puts(&dp, "{\"objectId\":");
    bw_buf_put_json_cstr(&dp, oid_copy);
    bw_buf_putc(&dp, '}');
    BwJson *dr = bw_cdp_call(&s->cdp, t->session_id, "DOM.describeNode", dp.data, timeout_ms, dummy, sizeof(dummy));
    bw_buf_free(&dp);
    // Fire-and-forget release
    BwBuf rel;
    bw_buf_init(&rel, 300);
    bw_buf_puts(&rel, "{\"objectId\":");
    bw_buf_put_json_cstr(&rel, oid_copy);
    bw_buf_putc(&rel, '}');
    int64_t rid = bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.releaseObject", rel.data, dummy, sizeof(dummy));
    if (rid > 0) bw_cdp_forget_id(&s->cdp, rid);
    bw_buf_free(&rel);

    if (!dr) return 0;
    const char *fid = bw_json_str(bw_json_get(bw_json_get(dr, "node"), "frameId"), NULL);
    if (fid && fid[0]) snprintf(out_fid, fid_cap, "%s", fid);
    bw_json_free(dr);
    return out_fid[0] != '\0';
}

static int resolve_frame_target(BwSession *s, BwTab *t, const char *frame_spec, int ref_num,
                                BwFrameTarget *out, int timeout_ms, char *err, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;

    // Fast path 1: no explicit frame_spec
    if (!frame_spec || !frame_spec[0]) {
        if (ref_num > 0 && t->ref_range_count > 0) {
            for (size_t i = 0; i < t->ref_range_count; i++) {
                if (ref_num >= t->ref_ranges[i].start_ref && ref_num <= t->ref_ranges[i].end_ref) {
                    int is_oopif = t->ref_ranges[i].is_oopif;
                    int is_xo = t->ref_ranges[i].is_cross_origin;
                    char fid[128];
                    snprintf(fid, sizeof(fid), "%s", t->ref_ranges[i].frame_id);
                    if (is_oopif) {
                        int oi = tab_find_oopif_by_tid(t, fid);
                        if (oi < 0) { snprintf(err, err_cap, "Cross-origin frame detached"); return 0; }
                        if (!oopif_ensure_ready(s, t, oi, timeout_ms, err, err_cap)) return 0;
                        // Re-lookup live index by stable frame_id after CDP event pumping!
                        oi = tab_find_oopif_by_tid(t, fid);
                        if (oi < 0) { snprintf(err, err_cap, "Cross-origin frame detached"); return 0; }
                        snprintf(out->session_id, sizeof(out->session_id), "%s", t->oopifs[oi].session_id);
                        snprintf(out->frame_id, sizeof(out->frame_id), "%s", t->oopifs[oi].target_id);
                        out->is_oopif = 1;
                        out->is_main = 0;
                        out->is_cross_origin = 1;
                        return 1;
                    }
                    if (fid[0]) {
                        snprintf(out->session_id, sizeof(out->session_id), "%s", t->session_id);
                        snprintf(out->frame_id, sizeof(out->frame_id), "%s", fid);
                        out->is_oopif = 0;
                        out->is_main = (strcmp(fid, t->frame_id) == 0);
                        out->is_cross_origin = is_xo;
                        return 1;
                    }
                }
            }
        }
        snprintf(out->session_id, sizeof(out->session_id), "%s", t->session_id);
        snprintf(out->frame_id, sizeof(out->frame_id), "%s", t->frame_id);
        out->is_oopif = 0;
        out->is_main = 1;
        out->is_cross_origin = 0;
        return 1;
    }

    // Fast path 2: explicit "main" or "0"
    if (strcmp(frame_spec, "main") == 0 || strcmp(frame_spec, "0") == 0) {
        snprintf(out->session_id, sizeof(out->session_id), "%s", t->session_id);
        snprintf(out->frame_id, sizeof(out->frame_id), "%s", t->frame_id);
        out->is_oopif = 0;
        out->is_main = 1;
        out->is_cross_origin = 0;
        return 1;
    }

    BwFrameInfo *frames = NULL;
    size_t fcount = 0;
    if (!collect_tab_frames(s, t, timeout_ms, &frames, &fcount, err, err_cap)) return 0;

    int match = -1;
    // 1. Numeric index
    int all_dig = 1;
    for (const char *p = frame_spec; *p; p++) if (!isdigit((unsigned char)*p)) { all_dig = 0; break; }
    if (all_dig) {
        long idx = strtol(frame_spec, NULL, 10);
        if (idx >= 0 && (size_t)idx < fcount) match = (int)idx;
    }
    // 2. Exact frame id or frame name
    if (match < 0) {
        for (size_t i = 0; i < fcount; i++) {
            if (strcmp(frames[i].id, frame_spec) == 0 ||
                (frames[i].name[0] && strcmp(frames[i].name, frame_spec) == 0)) {
                match = (int)i;
                break;
            }
        }
    }
    // 3. Case-insensitive substring on name or URL (prefer non-main frames first)
    if (match < 0) {
        for (size_t i = 1; i < fcount; i++) {
            if (str_contains_ci_local(frames[i].name, frame_spec) ||
                str_contains_ci_local(frames[i].url, frame_spec)) {
                match = (int)i;
                break;
            }
        }
    }
    // 4. CSS selector matching an <iframe> element in the main document
    if (match < 0) {
        char sel_fid[128] = {0};
        if (resolve_iframe_selector_to_fid(s, t, frame_spec, timeout_ms, sel_fid, sizeof(sel_fid))) {
            for (size_t i = 0; i < fcount; i++) {
                if (strcmp(frames[i].id, sel_fid) == 0) { match = (int)i; break; }
            }
        }
    }

    if (match < 0) {
        free(frames);
        snprintf(err, err_cap, "No frame matched %s (run `frames` to list available frames)", frame_spec);
        return 0;
    }

    BwFrameInfo chosen = frames[match];
    free(frames);

    if (chosen.is_oopif) {
        int oi = tab_find_oopif_by_tid(t, chosen.id);
        if (oi < 0) { snprintf(err, err_cap, "Cross-origin frame detached"); return 0; }
        if (!oopif_ensure_ready(s, t, oi, timeout_ms, err, err_cap)) return 0;
        oi = tab_find_oopif_by_tid(t, chosen.id);
        if (oi < 0) { snprintf(err, err_cap, "Cross-origin frame detached"); return 0; }
        snprintf(out->session_id, sizeof(out->session_id), "%s", t->oopifs[oi].session_id);
        snprintf(out->frame_id, sizeof(out->frame_id), "%s", t->oopifs[oi].target_id);
        out->is_oopif = 1;
        out->is_main = 0;
        out->is_cross_origin = 1;
        return 1;
    }

    snprintf(out->session_id, sizeof(out->session_id), "%s", t->session_id);
    snprintf(out->frame_id, sizeof(out->frame_id), "%s", chosen.id);
    out->is_oopif = 0;
    out->is_main = chosen.is_main;
    out->is_cross_origin = chosen.is_cross_origin;
    return 1;
}

static int owner_node_is_visible(BwSession *s, const char *sid, int64_t bnid, int timeout_ms) {
    char rp[96], dummy[128] = {0};
    snprintf(rp, sizeof(rp), "{\"backendNodeId\":%lld}", (long long)bnid);
    BwJson *rn = bw_cdp_call(&s->cdp, sid, "DOM.resolveNode", rp, timeout_ms, dummy, sizeof(dummy));
    if (!rn) return 1;
    const char *oid = bw_json_str(bw_json_get(bw_json_get(rn, "object"), "objectId"), "");
    if (!oid[0]) { bw_json_free(rn); return 1; }
    BwBuf cp;
    bw_buf_init(&cp, 256);
    bw_buf_puts(&cp, "{\"objectId\":");
    bw_buf_put_json_cstr(&cp, oid);
    bw_buf_puts(&cp, ",\"functionDeclaration\":\"function(){const s=getComputedStyle(this);return s.visibility!=='hidden'&&s.visibility!=='collapse'&&s.display!=='none';}\",\"returnByValue\":true}");
    BwJson *cr = bw_cdp_call(&s->cdp, sid, "Runtime.callFunctionOn", cp.data, timeout_ms, dummy, sizeof(dummy));
    bw_buf_free(&cp);
    int vis = 1;
    if (cr) {
        vis = bw_json_bool(bw_json_get(bw_json_get(cr, "result"), "value"), 1);
        bw_json_free(cr);
    }
    BwBuf rel;
    bw_buf_init(&rel, 128);
    bw_buf_puts(&rel, "{\"objectId\":");
    bw_buf_put_json_cstr(&rel, oid);
    bw_buf_putc(&rel, '}');
    BwJson *rr = bw_cdp_call(&s->cdp, sid, "Runtime.releaseObject", rel.data, 1000, dummy, sizeof(dummy));
    if (rr) bw_json_free(rr);
    bw_buf_free(&rel);
    bw_json_free(rn);
    return vis;
}

// Translates coordinates inside ANY cross-origin iframe (out-of-process OOPIF OR in-process
// cross-origin / sandboxed iframe) into top-level viewport CSS px via DOM.getFrameOwner +
// DOM.scrollIntoViewIfNeeded + DOM.getBoxModel, and returns the top-level iframe's backendNodeId.
static int frame_offset_to_top(BwSession *s, BwTab *t, const BwFrameTarget *ft,
                               int scroll_into_view, int timeout_ms,
                               double *out_ox, double *out_oy, int64_t *out_top_bnid,
                               char *err, size_t err_cap) {
    *out_ox = 0.0;
    *out_oy = 0.0;
    if (out_top_bnid) *out_top_bnid = 0;
    if (ft->is_main) return 1;
    if (ft->is_oopif) {
        char cur_tid[128];
        snprintf(cur_tid, sizeof(cur_tid), "%s", ft->frame_id);
        int reached_top = 0;
        for (int depth = 0; depth < 16; depth++) {
            int oi = tab_find_oopif_by_tid(t, cur_tid);
            if (oi < 0) { snprintf(err, err_cap, "Cross-origin frame detached"); return 0; }
            char parent_sid[128];
            snprintf(parent_sid, sizeof(parent_sid), "%s", t->oopifs[oi].parent_session_id);
            if (!parent_sid[0]) snprintf(parent_sid, sizeof(parent_sid), "%s", t->session_id);

            BwBuf fp;
            bw_buf_init(&fp, 192);
            bw_buf_puts(&fp, "{\"frameId\":");
            bw_buf_put_json_cstr(&fp, cur_tid);
            bw_buf_putc(&fp, '}');
            BwJson *fo = bw_cdp_call(&s->cdp, parent_sid, "DOM.getFrameOwner", fp.data, timeout_ms, err, err_cap);
            bw_buf_free(&fp);
            if (!fo) return 0;
            int64_t bnid = bw_json_i64(bw_json_get(fo, "backendNodeId"), 0);
            bw_json_free(fo);
            if (bnid <= 0) { snprintf(err, err_cap, "Could not locate cross-origin iframe owner element"); return 0; }

            char bp[96];
            snprintf(bp, sizeof(bp), "{\"backendNodeId\":%lld}", (long long)bnid);
            if (scroll_into_view) {
                char dummy[128] = {0};
                BwJson *sr = bw_cdp_call(&s->cdp, parent_sid, "DOM.scrollIntoViewIfNeeded", bp, timeout_ms, dummy, sizeof(dummy));
                if (sr) bw_json_free(sr);
            } else if (!owner_node_is_visible(s, parent_sid, bnid, timeout_ms)) {
                snprintf(err, err_cap, "Cross-origin iframe is hidden");
                return 0;
            }

            BwJson *bm = bw_cdp_call(&s->cdp, parent_sid, "DOM.getBoxModel", bp, timeout_ms, err, err_cap);
            if (!bm) return 0;
            const BwJson *model = bw_json_get(bm, "model");
            const BwJson *content = bw_json_get(model, "content");
            int64_t mw = bw_json_i64(bw_json_get(model, "width"), 0);
            int64_t mh = bw_json_i64(bw_json_get(model, "height"), 0);
            if (!content || content->type != BW_J_ARR || content->u.arr.len < 2 || mw <= 0 || mh <= 0) {
                bw_json_free(bm);
                snprintf(err, err_cap, "Cross-origin iframe has no visible box model");
                return 0;
            }
            *out_ox += bw_json_f64(content->u.arr.items[0], 0.0);
            *out_oy += bw_json_f64(content->u.arr.items[1], 0.0);
            bw_json_free(bm);

            if (strcmp(parent_sid, t->session_id) == 0) {
                if (out_top_bnid) *out_top_bnid = bnid;
                reached_top = 1;
                break;
            }
            int parent_oi = -1;
            for (size_t k = 0; k < t->oopif_count; k++) {
                if (strcmp(t->oopifs[k].session_id, parent_sid) == 0) { parent_oi = (int)k; break; }
            }
            if (parent_oi < 0) {
                snprintf(err, err_cap, "Parent cross-origin frame detached");
                return 0;
            }
            snprintf(cur_tid, sizeof(cur_tid), "%s", t->oopifs[parent_oi].target_id);
        }
        if (!reached_top) {
            snprintf(err, err_cap, "Cross-origin iframe nesting exceeded maximum depth");
            return 0;
        }
        return 1;
    }

    // In-process cross-origin iframe (shared CDP session): DOM.getBoxModel on t->session_id
    // ALREADY returns top-level viewport CSS coordinates even for deeply nested subframes!
    BwBuf fp;
    bw_buf_init(&fp, 192);
    bw_buf_puts(&fp, "{\"frameId\":");
    bw_buf_put_json_cstr(&fp, ft->frame_id);
    bw_buf_putc(&fp, '}');
    BwJson *fo = bw_cdp_call(&s->cdp, t->session_id, "DOM.getFrameOwner", fp.data, timeout_ms, err, err_cap);
    bw_buf_free(&fp);
    if (!fo) return 0;
    int64_t bnid = bw_json_i64(bw_json_get(fo, "backendNodeId"), 0);
    bw_json_free(fo);
    if (bnid <= 0) { snprintf(err, err_cap, "Could not locate cross-origin iframe owner element"); return 0; }

    char bp[96];
    snprintf(bp, sizeof(bp), "{\"backendNodeId\":%lld}", (long long)bnid);
    if (scroll_into_view) {
        char dummy[128] = {0};
        BwJson *sr = bw_cdp_call(&s->cdp, t->session_id, "DOM.scrollIntoViewIfNeeded", bp, timeout_ms, dummy, sizeof(dummy));
        if (sr) bw_json_free(sr);
    } else if (!owner_node_is_visible(s, t->session_id, bnid, timeout_ms)) {
        snprintf(err, err_cap, "Cross-origin iframe is hidden");
        return 0;
    }

    BwJson *bm = bw_cdp_call(&s->cdp, t->session_id, "DOM.getBoxModel", bp, timeout_ms, err, err_cap);
    if (!bm) return 0;
    const BwJson *model = bw_json_get(bm, "model");
    const BwJson *content = bw_json_get(model, "content");
    int64_t mw = bw_json_i64(bw_json_get(model, "width"), 0);
    int64_t mh = bw_json_i64(bw_json_get(model, "height"), 0);
    if (!content || content->type != BW_J_ARR || content->u.arr.len < 2 || mw <= 0 || mh <= 0) {
        bw_json_free(bm);
        snprintf(err, err_cap, "Cross-origin iframe has no visible box model");
        return 0;
    }
    *out_ox = bw_json_f64(content->u.arr.items[0], 0.0);
    *out_oy = bw_json_f64(content->u.arr.items[1], 0.0);
    bw_json_free(bm);
    if (out_top_bnid) *out_top_bnid = bnid;
    return 1;
}

// ============================================================================
// Pre-Injected Isolated-World Runtime Helper (works in main, same-origin & OOPIF!)
// ============================================================================

static int64_t frame_get_rt_cid(BwTab *t, const BwFrameTarget *ft) {
    if (ft->is_oopif) {
        int oi = tab_find_oopif_by_tid(t, ft->frame_id);
        return (oi >= 0) ? t->oopifs[oi].rt_context_id : 0;
    }
    if (ft->is_main) return t->rt_context_id;
    BwFrameCtx *fc = tab_find_frame_ctx(t, ft->frame_id);
    return fc ? fc->rt_context_id : 0;
}

static void frame_set_rt_cid(BwTab *t, const BwFrameTarget *ft, int64_t cid) {
    if (ft->is_oopif) {
        int oi = tab_find_oopif_by_tid(t, ft->frame_id);
        if (oi >= 0) t->oopifs[oi].rt_context_id = cid;
        return;
    }
    if (ft->is_main) { t->rt_context_id = cid; return; }
    if (cid > 0) tab_set_frame_ctx(t, ft->frame_id, 0, cid);
    else {
        BwFrameCtx *fc = tab_find_frame_ctx(t, ft->frame_id);
        if (fc) fc->rt_context_id = 0;
    }
}

static int frame_ensure_rt_world(BwSession *s, BwTab *t, const BwFrameTarget *ft, int timeout_ms, char *err, size_t err_cap) {
    if (s->cdp.is_blood) return 1;
    if (frame_get_rt_cid(t, ft) > 0) return 1;
    if (!ft->frame_id[0]) {
        snprintf(err, err_cap, "Frame has no active frameId");
        return 0;
    }
    BwBuf wp;
    bw_buf_init(&wp, 256);
    bw_buf_puts(&wp, "{\"frameId\":");
    bw_buf_put_json_cstr(&wp, ft->frame_id);
    bw_buf_puts(&wp, ",\"worldName\":\"__bw_rt\"}");
    char werr[256] = {0};
    BwJson *wr = bw_cdp_call(&s->cdp, ft->session_id, "Page.createIsolatedWorld", wp.data, timeout_ms, werr, sizeof(werr));
    bw_buf_free(&wp);
    if (!wr) {
        if (!s->cdp.disconnected &&
            (strstr(werr, "wasn't found") || strstr(werr, "Method not found") || strstr(werr, "not implemented"))) {
            return 1;
        }
        snprintf(err, err_cap, "%s", werr[0] ? werr : "Page.createIsolatedWorld failed");
        return 0;
    }
    int64_t cid = bw_json_i64(bw_json_get(wr, "executionContextId"), 0);
    bw_json_free(wr);
    if (cid > 0) frame_set_rt_cid(t, ft, cid);
    return 1;
}

static BwJson *frame_rt_eval_ensure(BwSession *s, BwTab *t, const BwFrameTarget *ft, const char *call_expr,
                                    int await_promise, int timeout_ms, char *err, size_t err_cap) {
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return NULL;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (t->closed) { snprintf(err, err_cap, "Tab was closed"); return NULL; }
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            if (!err[0]) snprintf(err, err_cap, "Timed out");
            return NULL;
        }
        if (!frame_ensure_rt_world(s, t, ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) return NULL;
        int64_t cid = s->cdp.is_blood ? 0 : frame_get_rt_cid(t, ft);
        BwJson *r = sid_eval_ctx(s, ft->session_id, call_expr, cid, await_promise, 1, rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!r && attempt < 2 && !t->closed && !s->cdp.disconnected &&
            (strstr(err, "Cannot find context") || strstr(err, "Execution context was destroyed"))) {
            frame_set_rt_cid(t, ft, 0);
            err[0] = '\0';
            bw_cdp_poll(&s->cdp, 10);
            continue;
        }
        if (!r) return NULL;
        const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
        if (val && bw_json_bool(bw_json_get(val, "__needRt"), 0)) {
            bw_json_free(r);
            session_ensure_motion_ev(s);
            char *rt_src = bw_dup_with_motion_ev(BW_RUNTIME_JS, s->motion_ev);
            if (!rt_src) { snprintf(err, err_cap, "Out of memory"); return NULL; }
            BwBuf fused;
            bw_buf_init(&fused, strlen(rt_src) + strlen(call_expr) + 16);
            int fok = (fused.data != NULL) &&
                      bw_buf_puts(&fused, "((") &&
                      bw_buf_puts(&fused, rt_src) &&
                      bw_buf_puts(&fused, "),(") &&
                      bw_buf_puts(&fused, call_expr) &&
                      bw_buf_puts(&fused, "))");
            free(rt_src);
            if (!fok || !fused.data) {
                bw_buf_free(&fused);
                snprintf(err, err_cap, "Out of memory");
                return NULL;
            }
            r = sid_eval_ctx(s, ft->session_id, fused.data, cid, await_promise, 1, rem_timeout_ms(until, timeout_ms), err, err_cap);
            bw_buf_free(&fused);
            if (!r && attempt < 2 && !t->closed && !s->cdp.disconnected &&
                (strstr(err, "Cannot find context") || strstr(err, "Execution context was destroyed"))) {
                frame_set_rt_cid(t, ft, 0);
                err[0] = '\0';
                bw_cdp_poll(&s->cdp, 10);
                continue;
            }
        }
        return r;
    }
    return NULL;
}

static BwJson *frame_rt_wait(BwSession *s, BwTab *t, const BwFrameTarget *ft, const char *target,
                             const char *fn_name, const char *extra_arg_json,
                             int await_promise, const char *state_label,
                             int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return NULL;
    int ref_num = parse_ref_num(target);
    if (ref_num > 0) {
        if (!t->has_snap || (size_t)ref_num > t->last_snap.ref_count) {
            snprintf(err, err_cap, "Unknown ref: e%d; take a snapshot first", ref_num);
            return NULL;
        }
    }

    int plain = (ref_num <= 0) && is_plain_css(target) &&
                !strchr(target, ' ') && !strchr(target, '\t') && !strchr(target, ',') && !strchr(target, '>');
    int dyn_chunk = (extra_arg_json && strcmp(extra_arg_json, "__CHUNK__") == 0);
    BwBuf expr_prefix;
    bw_buf_init(&expr_prefix, strlen(target) + 128);
    bw_buf_puts(&expr_prefix, "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.");
    bw_buf_puts(&expr_prefix, fn_name);
    bw_buf_putc(&expr_prefix, '(');
    bw_buf_put_i64(&expr_prefix, ref_num > 0 ? ref_num : 0);
    bw_buf_putc(&expr_prefix, ',');
    bw_buf_put_json_cstr(&expr_prefix, ref_num > 0 ? "" : target);
    bw_buf_puts(&expr_prefix, plain ? ",true" : ",false");

    BwBuf expr;
    bw_buf_init(&expr, expr_prefix.len + (extra_arg_json ? strlen(extra_arg_json) : 0) + 64);
    if (!dyn_chunk) {
        bw_buf_append(&expr, expr_prefix.data, expr_prefix.len);
        if (extra_arg_json && extra_arg_json[0]) {
            bw_buf_putc(&expr, ',');
            bw_buf_puts(&expr, extra_arg_json);
        }
        bw_buf_puts(&expr, "):{__needRt:true}");
    }

    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    int wait_ms = 8;
    BwJson *result_val = NULL;
    char last_reason[512] = {0};
    for (;;) {
        if (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud)) {
            snprintf(err, err_cap, "Operation cancelled");
            break;
        }
        int cur_chunk = 0;
        if (dyn_chunk) {
            if (timeout_ms == 0) {
                cur_chunk = 200;
            } else {
                int rem = rem_timeout_ms(until, timeout_ms);
                cur_chunk = (rem > 55) ? ((rem - 40 < 200) ? (rem - 40) : 200) : 0;
            }
            bw_buf_reset(&expr);
            bw_buf_append(&expr, expr_prefix.data, expr_prefix.len);
            bw_buf_putc(&expr, ',');
            bw_buf_put_i64(&expr, cur_chunk);
            bw_buf_puts(&expr, "):{__needRt:true}");
        }
        BwJson *r = frame_rt_eval_ensure(s, t, ft, expr.data, await_promise, rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!r) {
            if (last_reason[0] && timeout_ms > 0 &&
                (bw_now_ms() >= until || strstr(err, "Timed out") != NULL) &&
                !s->cdp.disconnected && !(s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud))) {
                snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_label, last_reason);
            }
            break;
        }
        const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
        if (val && bw_json_bool(bw_json_get(val, "ready"), 0)) {
            result_val = r;
            break;
        }
        const char *rsn = bw_json_str(bw_json_get(val, "reason"), NULL);
        if (rsn && rsn[0]) snprintf(last_reason, sizeof(last_reason), "%s", rsn);
        bw_json_free(r);
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            if (last_reason[0]) snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_label, last_reason);
            else snprintf(err, err_cap, "Timed out waiting for target to be %s", state_label);
            break;
        }
        if (!dyn_chunk || cur_chunk == 0) {
            bw_sleep_ms(wait_ms);
            if (wait_ms < 25) wait_ms *= 2;
        }
    }
    bw_buf_free(&expr_prefix);
    bw_buf_free(&expr);
    return result_val;
}

// ============================================================================
// Session Lifecycle
// ============================================================================

void bw_engine_init_with_cfg(BwEngine *e, const char *profile_dir, const BwUserConfig *cfg) {
    memset(e, 0, sizeof(*e));
    if (profile_dir && profile_dir[0]) {
        snprintf(e->profile_dir, sizeof(e->profile_dir), "%s", profile_dir);
    }
    if (cfg) e->user_cfg = *cfg;
    else bw_load_user_config(&e->user_cfg);
}

void bw_engine_init(BwEngine *e, const char *profile_dir) {
    bw_engine_init_with_cfg(e, profile_dir, NULL);
}

static BwSession *engine_find(BwEngine *e, const char *name) {
    for (size_t i = 0; i < e->count; i++) {
        if (strcmp(e->sessions[i]->name, name) == 0) return e->sessions[i];
    }
    return NULL;
}

static int  bw_shared_pool_claim_sole_shutdown(BwSharedBrowserPool *p, BwSharedBrowser *sb);
static void bw_shared_pool_release(BwSharedBrowserPool *pool, BwSharedBrowser *sb);
static void bw_shared_pool_release_profile(BwSharedBrowserPool *p, const char *sname, const char *dir);

static void session_destroy(BwSession *s) {
    if (!s) return;
    // Fast-path: if we are the sole remaining reference on an ephemeral shared-host browser with
    // keep-alive disabled (or pool shutting down), atomically unlink it under sp_lock and skip the
    // Target.disposeBrowserContext wait — Chrome is about to be torn down cleanly in <20ms!
    // Otherwise (sibling sessions active, keep-alive enabled, or external cdpUrl), dispose ONLY our
    // created browserContext (with a tight 250ms cap on shared hosts since disposeOnDetach:true is set).
    int sole_shared_teardown = 0;
    if (s->shared_pool && s->shared_browser) {
        sole_shared_teardown = bw_shared_pool_claim_sole_shutdown(s->shared_pool, s->shared_browser);
    }
    if (!sole_shared_teardown && !s->cdp.owns_process && s->cdp.connected && !s->cdp.disconnected &&
        s->has_browser_ctx && s->browser_ctx_id[0]) {
        BwBuf p;
        bw_buf_init(&p, 192);
        bw_buf_puts(&p, "{\"browserContextId\":");
        bw_buf_put_json_cstr(&p, s->browser_ctx_id);
        bw_buf_putc(&p, '}');
        char dummy[128];
        int disp_to = s->shared_browser ? 250 : 1000;
        BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.disposeBrowserContext", p.data, disp_to, dummy, sizeof(dummy));
        if (r) bw_json_free(r);
        bw_buf_free(&p);
    }
    bw_cdp_close(&s->cdp);
    if (s->shared_pool && s->shared_browser) {
        bw_shared_pool_release(s->shared_pool, s->shared_browser);
        s->shared_browser = NULL;
        s->shared_pool = NULL;
    }
    if (s->profile_pool && s->claimed_profile_dir[0]) {
        bw_shared_pool_release_profile(s->profile_pool, s->name, s->claimed_profile_dir);
        s->claimed_profile_dir[0] = '\0';
        s->profile_pool = NULL;
    }
    for (size_t i = 0; i < s->route_count; i++) {
        free(s->routes[i].body);
        s->routes[i].body = NULL;
    }
    for (size_t i = 0; i < s->tab_count; i++) tab_unref(s->tabs[i]);
    free(s->tabs);
    free(s);
}

static void bw_warm_pool_nudge(BwWarmPool *pool);

static int engine_retire(BwEngine *e, const char *name) {
    for (size_t i = 0; i < e->count; i++) {
        if (strcmp(e->sessions[i]->name, name) == 0) {
            BwSession *dead = e->sessions[i];
            for (size_t j = i + 1; j < e->count; j++) e->sessions[j - 1] = e->sessions[j];
            e->count--;
            session_destroy(dead);
            if (e->warm_pool) bw_warm_pool_nudge(e->warm_pool);
            return 1;
        }
    }
    return 0;
}

void bw_engine_close_all(BwEngine *e) {
    for (size_t i = 0; i < e->count; i++) session_destroy(e->sessions[i]);
    free(e->sessions);
    e->sessions = NULL;
    e->count = 0;
    e->cap = 0;
}

static BwSession *engine_get_active(BwEngine *e, const char *name, BwTab **out_tab,
                                    char *err, size_t err_cap) {
    BwSession *s = engine_find(e, name);
    if (!s || s->cdp.disconnected) {
        if (s && s->cdp.disconnected) engine_retire(e, name);
        snprintf(err, err_cap, "No open session: %s", name);
        return NULL;
    }
    BwTab *t = session_active_tab(s);
    if (!t) {
        snprintf(err, err_cap, "No open tab in session: %s", name);
        return NULL;
    }
    if (out_tab) {
        tab_ref(t);
        *out_tab = t;
    }
    return s;
}

static BwTab *session_create_tab(BwSession *s, const char *url, int timeout_ms, char *err, size_t err_cap) {
    BwBuf p;
    bw_buf_init(&p, 256);
    bw_buf_puts(&p, "{\"url\":");
    bw_buf_put_json_cstr(&p, (url && url[0]) ? url : "about:blank");
    if (s->has_browser_ctx && s->browser_ctx_id[0]) {
        bw_buf_puts(&p, ",\"browserContextId\":");
        bw_buf_put_json_cstr(&p, s->browser_ctx_id);
    }
    bw_buf_putc(&p, '}');
    BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.createTarget", p.data, timeout_ms, err, err_cap);
    bw_buf_free(&p);
    if (!r) return NULL;
    const char *tid = bw_json_str(bw_json_get(r, "targetId"), "");
    if (!tid[0]) {
        bw_json_free(r);
        snprintf(err, err_cap, "Target.createTarget returned no targetId");
        return NULL;
    }
    BwTab *t = session_add_tab(s, tid);
    if (t) t->is_fresh_target = 1;
    bw_json_free(r);
    return t;
}

// ============================================================================
// Method Implementations
// ============================================================================

static int session_cdp_cancel_cb(void *ud) {
    BwSession *s = (BwSession *)ud;
    if (!s || !s->owner || !s->owner->cancel_cb) return 0;
    return s->owner->cancel_cb(s->owner->cancel_ud, s->name);
}

// ============================================================================
// Pre-Warmed Standby Chrome Pool (--warm / BLOODWRIGHT_WARM=1)
// Keeps 1 headless Chromium pre-launched with an in-memory BrowserContext and
// attached about:blank tab + __bw_rt_v3 registered so first open takes ~10-15ms.
// ============================================================================

struct BwWarmPool {
    char       profile_dir[4096];
    char       engine_hint[32];
    BwSession *standby;
    int        warming;
    int        need_now;
    double     refill_after_ms;
    int        shutdown;
#ifdef _WIN32
    CRITICAL_SECTION   mu;
    CONDITION_VARIABLE cv;
    HANDLE             thread;
#else
    pthread_mutex_t    mu;
    pthread_cond_t     cv;
    pthread_t          thread;
    int                has_thread;
#endif
};

static void bw_warm_pool_nudge(BwWarmPool *pool) {
    if (!pool) return;
#ifdef _WIN32
    EnterCriticalSection(&pool->mu);
    if (!pool->shutdown && !pool->standby && !pool->warming && pool->refill_after_ms > 0.0) {
        pool->need_now = 1;
        pool->refill_after_ms = 0.0;
        WakeAllConditionVariable(&pool->cv);
    }
    LeaveCriticalSection(&pool->mu);
#else
    pthread_mutex_lock(&pool->mu);
    if (!pool->shutdown && !pool->standby && !pool->warming && pool->refill_after_ms > 0.0) {
        pool->need_now = 1;
        pool->refill_after_ms = 0.0;
        pthread_cond_broadcast(&pool->cv);
    }
    pthread_mutex_unlock(&pool->mu);
#endif
}

static int warm_pool_cancel_cb(void *ud) {
    BwWarmPool *p = (BwWarmPool *)ud;
    if (!p) return 0;
#ifdef _WIN32
    EnterCriticalSection(&p->mu);
    int stop = p->shutdown;
    LeaveCriticalSection(&p->mu);
#else
    pthread_mutex_lock(&p->mu);
    int stop = p->shutdown;
    pthread_mutex_unlock(&p->mu);
#endif
    return stop;
}

static int warm_render_blank(BwSession *s, BwTab *t) {
    if (!s || !t || s->cdp.is_blood) return 1;
    // Pre-warm Blink's per-process DirectWrite/FreeType FontCache + LayoutNG + form control
    // theme in standby WITHOUT navigating away from untouched about:blank (zero origin lock,
    // zero leftover DOM nodes, saves ~7-10ms on the very first real HTTP page load!).
    static const char *kWarmRendererJs =
        "(() => {"
        "  try {"
        "    if (typeof OffscreenCanvas === 'function') {"
        "      const c = new OffscreenCanvas(16, 16).getContext('2d');"
        "      if (c) {"
        "        for (const f of ['16px serif','700 24px serif','14px sans-serif','700 14px sans-serif',"
        "'14px monospace','14px system-ui','700 14px system-ui','14px \"Segoe UI\"','700 14px \"Segoe UI\"',"
        "'14px Arial','700 14px Arial','16px \"Times New Roman\"','700 16px \"Times New Roman\"']) {"
        "          c.font = f; c.measureText('Hello World 0123456789');"
        "        }"
        "      }"
        "    }"
        "    if (document && document.body) {"
        "      const d = document.createElement('div');"
        "      d.innerHTML = '<h1>H</h1><p>p<b>b</b><code>c</code></p><form><input value=\"x\"><input type=\"checkbox\"><button>B</button><select><option>O</option></select></form><table><tr><th>H</th><td>D</td></tr></table>';"
        "      document.body.appendChild(d);"
        "      void d.offsetHeight;"
        "      d.remove();"
        "    }"
        "  } catch {}"
        "  return 1;"
        "})()";
    char werr[128] = {0};
    BwJson *wr = tab_eval_raw(s, t, kWarmRendererJs, 0, 1, 5000, werr, sizeof(werr));
    if (!wr || s->cdp.disconnected || t->closed) {
        if (wr) bw_json_free(wr);
        return 0;
    }
    bw_json_free(wr);
    return 1;
}

static BwSession *warm_launch_one(BwWarmPool *pool) {
    BwSession *s = (BwSession *)calloc(1, sizeof(BwSession));
    if (!s) return NULL;
    const char *eng = pool->engine_hint[0] ? pool->engine_hint : "auto";
    snprintf(s->name, sizeof(s->name), "__warm__");
    snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", eng);
    s->opt_exec[0] = '\0';
    s->opt_cdp_url[0] = '\0';
    s->opt_headless = 1;

    char err[512] = {0};
    s->cdp.cancel_cb = warm_pool_cancel_cb;
    s->cdp.cancel_ud = pool;
    if (!bw_cdp_launch(&s->cdp, s->opt_engine, NULL, NULL, 1, 1,
                       pool->profile_dir[0] ? pool->profile_dir : NULL,
                       NULL, NULL, 20000, err, sizeof(err))) {
        free(s);
        return NULL;
    }
    s->cdp.on_event = on_cdp_event;
    s->cdp.event_ud = s;
    s->cdp.cancel_cb = warm_pool_cancel_cb;
    s->cdp.cancel_ud = pool;

    s->pending_browser_ctx = 1;
    bw_cdp_batch_begin(&s->cdp);
    int64_t id_bc   = bw_cdp_send_async(&s->cdp, NULL, "Target.createBrowserContext",
                                        "{\"disposeOnDetach\":true}", err, sizeof(err));
    int64_t id_disc = id_bc ? bw_cdp_send_async(&s->cdp, NULL, "Target.setDiscoverTargets",
                                                "{\"discover\":true}", err, sizeof(err)) : 0;
    if (!id_bc || !id_disc || !bw_cdp_batch_flush(&s->cdp, err, sizeof(err))) {
        bw_cdp_batch_abort(&s->cdp);
        if (id_bc > 0) bw_cdp_forget_id(&s->cdp, id_bc);
        if (id_disc > 0) bw_cdp_forget_id(&s->cdp, id_disc);
        session_destroy(s);
        return NULL;
    }
    BwJson *bc = bw_cdp_wait_id(&s->cdp, id_bc, 15000, err, sizeof(err));
    if (!bc) { bw_cdp_forget_id(&s->cdp, id_disc); session_destroy(s); return NULL; }
    const char *bcid = bw_json_str(bw_json_get(bc, "browserContextId"), "");
    snprintf(s->browser_ctx_id, sizeof(s->browser_ctx_id), "%s", bcid);
    s->has_browser_ctx = (bcid[0] != '\0');
    s->pending_browser_ctx = 0;
    bw_json_free(bc);
    BwJson *dt = bw_cdp_wait_id(&s->cdp, id_disc, 15000, err, sizeof(err));
    if (dt) bw_json_free(dt);
    else { session_destroy(s); return NULL; }

    BwTab *t = session_create_tab(s, "about:blank", 15000, err, sizeof(err));
    if (!t) { session_destroy(s); return NULL; }
    s->active_tab = t;
    if (!tab_ensure_attached(s, t, 15000, err, sizeof(err))) {
        session_destroy(s);
        return NULL;
    }
    if (!warm_render_blank(s, t)) {
        session_destroy(s);
        return NULL;
    }
    return s;
}

#ifdef _WIN32
static DWORD WINAPI warm_pool_thread_main(LPVOID arg)
#else
static void *warm_pool_thread_main(void *arg)
#endif
{
    BwWarmPool *pool = (BwWarmPool *)arg;
    for (;;) {
#ifdef _WIN32
        EnterCriticalSection(&pool->mu);
        for (;;) {
            if (pool->shutdown) break;
            if (pool->standby != NULL) {
                SleepConditionVariableCS(&pool->cv, &pool->mu, INFINITE);
                continue;
            }
            if (!pool->need_now && pool->refill_after_ms > 0.0) {
                double rem = pool->refill_after_ms - bw_now_ms();
                if (rem > 0.0) {
                    DWORD sl = (rem > 5000.0) ? 5000 : (DWORD)ceil(rem);
                    SleepConditionVariableCS(&pool->cv, &pool->mu, sl);
                    continue;
                }
            }
            break;
        }
        if (pool->shutdown) { LeaveCriticalSection(&pool->mu); break; }
        pool->warming = 1;
        pool->need_now = 0;
        pool->refill_after_ms = 0.0;
        LeaveCriticalSection(&pool->mu);
#else
        pthread_mutex_lock(&pool->mu);
        for (;;) {
            if (pool->shutdown) break;
            if (pool->standby != NULL) {
                pthread_cond_wait(&pool->cv, &pool->mu);
                continue;
            }
            if (!pool->need_now && pool->refill_after_ms > 0.0) {
                double rem = pool->refill_after_ms - bw_now_ms();
                if (rem > 0.0) {
                    long ms = (rem > 5000.0) ? 5000 : (long)ceil(rem);
                    struct timespec ts;
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
                    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
                    clock_gettime(CLOCK_REALTIME, &ts);
#endif
                    ts.tv_sec += ms / 1000;
                    ts.tv_nsec += (ms % 1000) * 1000000L;
                    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
                    pthread_cond_timedwait(&pool->cv, &pool->mu, &ts);
                    continue;
                }
            }
            break;
        }
        if (pool->shutdown) { pthread_mutex_unlock(&pool->mu); break; }
        pool->warming = 1;
        pool->need_now = 0;
        pool->refill_after_ms = 0.0;
        pthread_mutex_unlock(&pool->mu);
#endif

        BwSession *s = warm_launch_one(pool);

#ifdef _WIN32
        EnterCriticalSection(&pool->mu);
        pool->warming = 0;
        pool->need_now = 0;
        if (pool->shutdown || pool->standby != NULL) {
            int stop = pool->shutdown;
            LeaveCriticalSection(&pool->mu);
            if (s) session_destroy(s);
            if (stop) break;
            continue;
        }
        if (s) {
            pool->standby = s;
            WakeAllConditionVariable(&pool->cv);
            LeaveCriticalSection(&pool->mu);
        } else {
            WakeAllConditionVariable(&pool->cv);
            // Back off briefly if Chromium failed to launch before retrying
            SleepConditionVariableCS(&pool->cv, &pool->mu, 3000);
            LeaveCriticalSection(&pool->mu);
        }
#else
        pthread_mutex_lock(&pool->mu);
        pool->warming = 0;
        pool->need_now = 0;
        if (pool->shutdown || pool->standby != NULL) {
            int stop = pool->shutdown;
            pthread_mutex_unlock(&pool->mu);
            if (s) session_destroy(s);
            if (stop) break;
            continue;
        }
        if (s) {
            pool->standby = s;
            pthread_cond_broadcast(&pool->cv);
            pthread_mutex_unlock(&pool->mu);
        } else {
            pthread_cond_broadcast(&pool->cv);
            struct timespec ts;
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
            clock_gettime(CLOCK_MONOTONIC, &ts);
#else
            clock_gettime(CLOCK_REALTIME, &ts);
#endif
            ts.tv_sec += 3;
            pthread_cond_timedwait(&pool->cv, &pool->mu, &ts);
            pthread_mutex_unlock(&pool->mu);
        }
#endif
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

BwWarmPool *bw_warm_pool_create(const char *profile_dir, const char *engine_hint) {
    BwWarmPool *pool = (BwWarmPool *)calloc(1, sizeof(BwWarmPool));
    if (!pool) return NULL;
    if (profile_dir && profile_dir[0]) snprintf(pool->profile_dir, sizeof(pool->profile_dir), "%s", profile_dir);
    if (engine_hint && engine_hint[0]) snprintf(pool->engine_hint, sizeof(pool->engine_hint), "%s", engine_hint);
    else snprintf(pool->engine_hint, sizeof(pool->engine_hint), "auto");
#ifdef _WIN32
    InitializeCriticalSection(&pool->mu);
    InitializeConditionVariable(&pool->cv);
    pool->thread = CreateThread(NULL, 0, warm_pool_thread_main, pool, 0, NULL);
    if (!pool->thread) {
        DeleteCriticalSection(&pool->mu);
        free(pool);
        return NULL;
    }
#else
    pthread_mutex_init(&pool->mu, NULL);
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&pool->cv, &cattr);
    pthread_condattr_destroy(&cattr);
#else
    pthread_cond_init(&pool->cv, NULL);
#endif
    if (pthread_create(&pool->thread, NULL, warm_pool_thread_main, pool) != 0) {
        pthread_cond_destroy(&pool->cv);
        pthread_mutex_destroy(&pool->mu);
        free(pool);
        return NULL;
    }
    pool->has_thread = 1;
#endif
    return pool;
}

static int warm_session_matches_engine(const BwSession *s, const char *req_engine) {
    if (!req_engine || !req_engine[0] || strcmp(req_engine, "auto") == 0) return 1;
    if (strcmp(req_engine, "chromium") == 0) return (s->cdp.is_blood == 0);
    if (strcmp(req_engine, "blood") == 0) return (s->cdp.is_blood != 0);
    return 0;
}

static BwSession *bw_warm_pool_take(BwWarmPool *pool, const char *sname, BwEngine *owner,
                                    const char *req_engine, int timeout_ms, int wait_if_empty) {
    if (!pool) return NULL;
    // Ensure requested engine is compatible with the pool's warmed engine hint
    if (req_engine && req_engine[0] && strcmp(req_engine, "auto") != 0) {
        if (strcmp(pool->engine_hint, "auto") != 0 && strcmp(pool->engine_hint, req_engine) != 0) {
            return NULL;
        }
    }

    int wait_cap = (timeout_ms > 0 && timeout_ms < 8000) ? timeout_ms : 8000;
    double until = bw_now_ms() + (double)wait_cap;
    BwSession *s = NULL;

    for (;;) {
        // Check cancellation OUTSIDE pool->mu to avoid nested locking or syscalls under pool->mu
        if (owner && owner->cancel_cb && owner->cancel_cb(owner->cancel_ud, sname)) break;
        double rem = until - bw_now_ms();

#ifdef _WIN32
        EnterCriticalSection(&pool->mu);
        if (pool->shutdown) { LeaveCriticalSection(&pool->mu); break; }
        if (pool->standby) {
            if (!warm_session_matches_engine(pool->standby, req_engine)) {
                LeaveCriticalSection(&pool->mu);
                break;
            }
            s = pool->standby;
            pool->standby = NULL;
            // Defer standby refill by 350ms so spawning a replacement Chrome never steals
            // CPU/disk from the newly claimed session's navigation & action burst!
            pool->need_now = 0;
            pool->refill_after_ms = bw_now_ms() + 350.0;
            WakeAllConditionVariable(&pool->cv);
            LeaveCriticalSection(&pool->mu);
            break;
        }
        if (!wait_if_empty) { LeaveCriticalSection(&pool->mu); break; }
        if (!pool->warming && pool->refill_after_ms > 0.0 && rem > 0.0) {
            pool->need_now = 1;
            pool->refill_after_ms = 0.0;
            WakeAllConditionVariable(&pool->cv);
        }
        if ((!pool->warming && !pool->need_now) || rem <= 0.0) { LeaveCriticalSection(&pool->mu); break; }
        DWORD sl = (rem > 25.0) ? 25 : (DWORD)rem + 1;
        SleepConditionVariableCS(&pool->cv, &pool->mu, sl);
        LeaveCriticalSection(&pool->mu);
#else
        pthread_mutex_lock(&pool->mu);
        if (pool->shutdown) { pthread_mutex_unlock(&pool->mu); break; }
        if (pool->standby) {
            if (!warm_session_matches_engine(pool->standby, req_engine)) {
                pthread_mutex_unlock(&pool->mu);
                break;
            }
            s = pool->standby;
            pool->standby = NULL;
            // Defer standby refill by 350ms so spawning a replacement Chrome never steals
            // CPU/disk from the newly claimed session's navigation & action burst!
            pool->need_now = 0;
            pool->refill_after_ms = bw_now_ms() + 350.0;
            pthread_cond_broadcast(&pool->cv);
            pthread_mutex_unlock(&pool->mu);
            break;
        }
        if (!wait_if_empty) { pthread_mutex_unlock(&pool->mu); break; }
        if (!pool->warming && pool->refill_after_ms > 0.0 && rem > 0.0) {
            pool->need_now = 1;
            pool->refill_after_ms = 0.0;
            pthread_cond_broadcast(&pool->cv);
        }
        if ((!pool->warming && !pool->need_now) || rem <= 0.0) { pthread_mutex_unlock(&pool->mu); break; }
        long ms = (rem > 25.0) ? 25 : (long)rem + 1;
        struct timespec ts;
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
        clock_gettime(CLOCK_MONOTONIC, &ts);
#else
        clock_gettime(CLOCK_REALTIME, &ts);
#endif
        ts.tv_nsec += ms * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += ts.tv_nsec / 1000000000L; ts.tv_nsec %= 1000000000L; }
        pthread_cond_timedwait(&pool->cv, &pool->mu, &ts);
        pthread_mutex_unlock(&pool->mu);
#endif
    }

    if (!s) return NULL;
    // Health-check the standby session before handing it over
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}
    if (s->cdp.disconnected || !s->active_tab || s->active_tab->closed) {
        session_destroy(s);
        return NULL;
    }
    snprintf(s->name, sizeof(s->name), "%s", sname);
    snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", (req_engine && req_engine[0]) ? req_engine : "auto");
    s->owner = owner;
    s->cdp.cancel_cb = session_cdp_cancel_cb;
    s->cdp.cancel_ud = s;
    return s;
}

void bw_warm_pool_destroy(BwWarmPool *pool) {
    if (!pool) return;
#ifdef _WIN32
    EnterCriticalSection(&pool->mu);
    pool->shutdown = 1;
    WakeAllConditionVariable(&pool->cv);
    LeaveCriticalSection(&pool->mu);
    if (pool->thread) {
        WaitForSingleObject(pool->thread, INFINITE);
        CloseHandle(pool->thread);
    }
    if (pool->standby) {
        session_destroy(pool->standby);
        pool->standby = NULL;
    }
    DeleteCriticalSection(&pool->mu);
#else
    pthread_mutex_lock(&pool->mu);
    pool->shutdown = 1;
    pthread_cond_broadcast(&pool->cv);
    pthread_mutex_unlock(&pool->mu);
    if (pool->has_thread) pthread_join(pool->thread, NULL);
    if (pool->standby) {
        session_destroy(pool->standby);
        pool->standby = NULL;
    }
    pthread_cond_destroy(&pool->cv);
    pthread_mutex_destroy(&pool->mu);
#endif
    free(pool);
}

// ============================================================================
// Shared Headless Chromium Host Pool (v0.9.0)
// Multiplexes concurrent ephemeral sessions onto a single Chrome process per
// (executable, lowMemory) key with isolated in-memory BrowserContexts and
// independent per-session WebSockets. Shuts down Chrome cleanly at refcount==0.
// ============================================================================

#define BW_SHARED_STANDBY_CAP 2

struct BwSharedBrowser {
    char       exe_path[4096];
    int        is_blood;
    int        low_memory;
    char       ws_url[8192];
    BwCdp      host_cdp;
    int        refcount;
    int        launching;
    int        failed;
    int        timed_out;
    int        dead;
    double     idle_since_ms;
    char       launch_err[512];
    BwSession *standby_sess[BW_SHARED_STANDBY_CAP]; // pre-connected WS + BrowserContext + attached about:blank tab (shared_browser == NULL while parked)
    int        standby_count;
    int        standby_warming;      // 1 while pool's standby thread is currently building a standby session for this host
    double     standby_retry_after;  // backoff / post-claim grace timestamp
};

typedef struct {
    char session_name[256];
    char dir[4096];
} BwProfileClaim;

struct BwSharedBrowserPool {
    char              profile_dir[4096];
    BwSharedBrowser **items;
    size_t            count;
    size_t            cap;
    BwProfileClaim   *profiles;
    size_t            profile_count;
    size_t            profile_cap;
    int               keep_alive_ms;
    int               shutdown;
    int               has_standby_thread;
#ifdef _WIN32
    CRITICAL_SECTION   mu;
    CONDITION_VARIABLE cv;
    HANDLE             standby_thread;
#else
    pthread_mutex_t    mu;
    pthread_cond_t     cv;
    pthread_t          standby_thread;
#endif
};

static void sp_lock(BwSharedBrowserPool *p) {
#ifdef _WIN32
    EnterCriticalSection(&p->mu);
#else
    pthread_mutex_lock(&p->mu);
#endif
}

static void sp_unlock(BwSharedBrowserPool *p) {
#ifdef _WIN32
    LeaveCriticalSection(&p->mu);
#else
    pthread_mutex_unlock(&p->mu);
#endif
}

static void sp_broadcast(BwSharedBrowserPool *p) {
#ifdef _WIN32
    WakeAllConditionVariable(&p->cv);
#else
    pthread_cond_broadcast(&p->cv);
#endif
}

static void sp_wait_ms(BwSharedBrowserPool *p, int ms) {
#ifdef _WIN32
    SleepConditionVariableCS(&p->cv, &p->mu, (DWORD)(ms > 0 ? ms : 1));
#else
    struct timespec ts;
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    long add_ms = (ms > 0) ? ms : 1;
    ts.tv_sec += add_ms / 1000;
    ts.tv_nsec += (add_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&p->cv, &p->mu, &ts);
#endif
}

static int sp_path_eq(const char *a, const char *b) {
#ifdef _WIN32
    return _stricmp(a, b) == 0;
#else
    return strcmp(a, b) == 0;
#endif
}

static void sp_unlink_locked(BwSharedBrowserPool *p, BwSharedBrowser *sb) {
    for (size_t i = 0; i < p->count; i++) {
        if (p->items[i] == sb) {
            for (size_t j = i + 1; j < p->count; j++) p->items[j - 1] = p->items[j];
            p->count--;
            return;
        }
    }
}

BwSharedBrowserPool *bw_shared_pool_create(const char *profile_dir) {
    BwSharedBrowserPool *p = (BwSharedBrowserPool *)calloc(1, sizeof(BwSharedBrowserPool));
    if (!p) return NULL;
    if (profile_dir && profile_dir[0]) snprintf(p->profile_dir, sizeof(p->profile_dir), "%s", profile_dir);
#ifdef _WIN32
    InitializeCriticalSection(&p->mu);
    InitializeConditionVariable(&p->cv);
#else
    pthread_mutex_init(&p->mu, NULL);
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&p->cv, &cattr);
    pthread_condattr_destroy(&cattr);
#else
    pthread_cond_init(&p->cv, NULL);
#endif
#endif
    return p;
}

static int shared_host_launch_cancel_cb(void *ud);

static void standby_destroy_fast(BwSession *st) {
    if (!st) return;
    // Host is being torn down immediately (disposeOnDetach:true is set), so skip 1000ms disposeBrowserContext wait!
    st->has_browser_ctx = 0;
    session_destroy(st);
}

typedef struct {
    BwSharedBrowserPool *p;
    BwSharedBrowser     *sb;
} BwStandbyCancelCtx;

static int sp_standby_cancel_cb(void *ud) {
    BwStandbyCancelCtx *ctx = (BwStandbyCancelCtx *)ud;
    if (!ctx || !ctx->p || !ctx->sb) return 0;
    sp_lock(ctx->p);
    int stop = (ctx->p->shutdown || ctx->p->keep_alive_ms <= 0 || ctx->sb->dead || ctx->sb->failed);
    sp_unlock(ctx->p);
    return stop;
}

static BwSession *sp_build_standby_session(BwSharedBrowserPool *p, BwSharedBrowser *sb, const char *ws_url, int low_memory) {
    BwSession *s = (BwSession *)calloc(1, sizeof(BwSession));
    if (!s) return NULL;
    const char *eng = sb->is_blood ? "blood" : "chromium";
    snprintf(s->name, sizeof(s->name), "__standby__");
    snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", eng);
    s->opt_headless = 1;
    BwStandbyCancelCtx cancel_ctx = { p, sb };
    s->cdp.cancel_cb = sp_standby_cancel_cb;
    s->cdp.cancel_ud = &cancel_ctx;

    char err[256] = {0};
    if (!bw_cdp_launch(&s->cdp, eng, NULL, ws_url, 1, low_memory, NULL, NULL, NULL, 5000, err, sizeof(err))) {
        free(s);
        return NULL;
    }
    s->cdp.is_blood = sb->is_blood;
    s->cdp.on_event = on_cdp_event;
    s->cdp.event_ud = s;

    s->pending_browser_ctx = 1;
    bw_cdp_batch_begin(&s->cdp);
    int64_t id_bc   = bw_cdp_send_async(&s->cdp, NULL, "Target.createBrowserContext", "{\"disposeOnDetach\":true}", err, sizeof(err));
    int64_t id_disc = id_bc ? bw_cdp_send_async(&s->cdp, NULL, "Target.setDiscoverTargets", "{\"discover\":true}", err, sizeof(err)) : 0;
    if (!id_bc || !id_disc || !bw_cdp_batch_flush(&s->cdp, err, sizeof(err))) {
        if (!id_bc || !id_disc) bw_cdp_batch_abort(&s->cdp);
        if (id_bc > 0) bw_cdp_forget_id(&s->cdp, id_bc);
        if (id_disc > 0) bw_cdp_forget_id(&s->cdp, id_disc);
        s->cdp.cancel_cb = NULL;
        s->cdp.cancel_ud = NULL;
        session_destroy(s);
        return NULL;
    }
    BwJson *bc = bw_cdp_wait_id(&s->cdp, id_bc, 5000, err, sizeof(err));
    if (!bc) {
        bw_cdp_forget_id(&s->cdp, id_disc);
        s->cdp.cancel_cb = NULL;
        s->cdp.cancel_ud = NULL;
        session_destroy(s);
        return NULL;
    }
    const char *bcid = bw_json_str(bw_json_get(bc, "browserContextId"), "");
    snprintf(s->browser_ctx_id, sizeof(s->browser_ctx_id), "%s", bcid);
    s->has_browser_ctx = (bcid[0] != '\0');
    bw_json_free(bc);
    if (!s->has_browser_ctx) {
        bw_cdp_forget_id(&s->cdp, id_disc);
        s->cdp.cancel_cb = NULL;
        s->cdp.cancel_ud = NULL;
        session_destroy(s);
        return NULL;
    }
    s->pending_browser_ctx = 0;
    BwJson *dt = bw_cdp_wait_id(&s->cdp, id_disc, 5000, err, sizeof(err));
    if (dt) bw_json_free(dt);
    else {
        s->cdp.cancel_cb = NULL;
        s->cdp.cancel_ud = NULL;
        standby_destroy_fast(s);
        return NULL;
    }

    BwTab *t = session_create_tab(s, "about:blank", 5000, err, sizeof(err));
    if (!t) { s->cdp.cancel_cb = NULL; s->cdp.cancel_ud = NULL; standby_destroy_fast(s); return NULL; }
    s->active_tab = t;
    if (!tab_ensure_attached(s, t, 5000, err, sizeof(err))) { s->cdp.cancel_cb = NULL; s->cdp.cancel_ud = NULL; standby_destroy_fast(s); return NULL; }
    if (!warm_render_blank(s, t)) { s->cdp.cancel_cb = NULL; s->cdp.cancel_ud = NULL; standby_destroy_fast(s); return NULL; }
    s->cdp.cancel_cb = NULL;
    s->cdp.cancel_ud = NULL;
    return s;
}

#ifdef _WIN32
static DWORD WINAPI sp_standby_thread_main(LPVOID arg)
#else
static void *sp_standby_thread_main(void *arg)
#endif
{
    BwSharedBrowserPool *p = (BwSharedBrowserPool *)arg;
    for (;;) {
        BwSharedBrowser *target = NULL;
        char ws_url[8192];
        int low_mem = 1;

        sp_lock(p);
        for (;;) {
            if (p->shutdown) break;
            int wait_ms = 500;
            if (p->keep_alive_ms > 0) {
                double now = bw_now_ms();
                for (size_t i = 0; i < p->count; i++) {
                    BwSharedBrowser *it = p->items[i];
                    if (!it || it->dead || it->failed || it->launching) continue;
                    int want_cap = (it->refcount == 0) ? BW_SHARED_STANDBY_CAP : (it->refcount == 1 ? 1 : 0);
                    if (want_cap == 0 || it->standby_count >= want_cap || it->standby_warming) continue;
                    if (!it->ws_url[0]) continue;
                    if (it->standby_retry_after > 0.0 && now < it->standby_retry_after) {
                        double rem = it->standby_retry_after - now;
                        if (rem < (double)wait_ms) wait_ms = (rem > 1.0) ? (int)ceil(rem) : 1;
                        continue;
                    }
                    if (!bw_cdp_host_alive(&it->host_cdp)) continue;
                    it->standby_warming = 1;
                    target = it;
                    snprintf(ws_url, sizeof(ws_url), "%s", it->ws_url);
                    low_mem = it->low_memory;
                    break;
                }
            }
            if (target) break;
            sp_wait_ms(p, wait_ms);
        }
        int stop = p->shutdown;
        sp_unlock(p);
        if (stop || !target) break;

        BwSession *s = sp_build_standby_session(p, target, ws_url, low_mem);

        int free_target = 0;
        BwSession *discard_existing[BW_SHARED_STANDBY_CAP] = {0};
        int discard_n = 0;
        BwSession *discard_new = NULL;
        sp_lock(p);
        target->standby_warming = 0;
        int host_alive = bw_cdp_host_alive(&target->host_cdp);
        if (!host_alive) target->dead = 1;
        if ((target->dead || target->failed || p->shutdown || p->keep_alive_ms <= 0) &&
            target->refcount == 0 && !target->launching) {
            target->dead = 1;
            sp_unlink_locked(p, target);
            for (int k = 0; k < target->standby_count; k++) {
                discard_existing[discard_n++] = target->standby_sess[k];
                target->standby_sess[k] = NULL;
            }
            target->standby_count = 0;
            discard_new = s;
            free_target = 1;
        } else if (!s || s->cdp.disconnected || p->shutdown || p->keep_alive_ms <= 0 || target->dead || target->failed ||
                   target->standby_count >= BW_SHARED_STANDBY_CAP || !host_alive) {
            if ((!s || s->cdp.disconnected) && !p->shutdown && !target->dead) {
                target->standby_retry_after = bw_now_ms() + 1000.0;
            }
            discard_new = s;
        } else {
            target->standby_sess[target->standby_count++] = s;
            target->standby_retry_after = 0.0;
        }
        sp_broadcast(p);
        sp_unlock(p);

        if (free_target) {
            if (discard_new) standby_destroy_fast(discard_new);
            for (int k = 0; k < discard_n; k++) standby_destroy_fast(discard_existing[k]);
            bw_cdp_close(&target->host_cdp);
            free(target);
        } else {
            if (discard_new) standby_destroy_fast(discard_new);
            for (int k = 0; k < discard_n; k++) standby_destroy_fast(discard_existing[k]);
        }
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

void bw_shared_pool_set_keep_alive(BwSharedBrowserPool *p, int keep_alive_ms) {
    if (!p) return;
    if (keep_alive_ms < 0) keep_alive_ms = 0;
    if (keep_alive_ms > 600000) keep_alive_ms = 600000;
    sp_lock(p);
    p->keep_alive_ms = keep_alive_ms;
    if (keep_alive_ms > 0 && !p->has_standby_thread && !p->shutdown) {
#ifdef _WIN32
        p->standby_thread = CreateThread(NULL, 0, sp_standby_thread_main, p, 0, NULL);
        if (p->standby_thread) p->has_standby_thread = 1;
#else
        if (pthread_create(&p->standby_thread, NULL, sp_standby_thread_main, p) == 0) {
            p->has_standby_thread = 1;
        }
#endif
    }
    sp_broadcast(p);
    sp_unlock(p);
    if (keep_alive_ms == 0) {
        bw_shared_pool_reap_idle(p);
    }
}

void bw_shared_pool_reap_idle(BwSharedBrowserPool *p) {
    if (!p) return;
    for (;;) {
        BwSharedBrowser *dead_list[32];
        BwSession *dead_standby[32 * BW_SHARED_STANDBY_CAP];
        size_t dead_n = 0;
        size_t dead_st_n = 0;
        sp_lock(p);
        if (p->count == 0) {
            sp_unlock(p);
            return;
        }
        double now = bw_now_ms();
        for (size_t i = 0; i < p->count && dead_n < 32; ) {
            BwSharedBrowser *it = p->items[i];
            if (it && it->refcount == 0 && !it->launching) {
                int expired = (it->dead || it->failed || p->shutdown || p->keep_alive_ms <= 0 ||
                               (it->idle_since_ms > 0.0 && (now - it->idle_since_ms) >= (double)p->keep_alive_ms) ||
                               !bw_cdp_host_alive(&it->host_cdp));
                if (expired) {
                    it->dead = 1;
                    if (it->standby_warming) {
                        // Warmer thread owns freeing `it` once standby_warming completes
                        i++;
                        continue;
                    }
                    for (int k = 0; k < it->standby_count; k++) {
                        dead_standby[dead_st_n++] = it->standby_sess[k];
                        it->standby_sess[k] = NULL;
                    }
                    it->standby_count = 0;
                    dead_list[dead_n++] = it;
                    for (size_t j = i + 1; j < p->count; j++) p->items[j - 1] = p->items[j];
                    p->count--;
                    continue;
                }
            }
            i++;
        }
        sp_unlock(p);
        for (size_t i = 0; i < dead_st_n; i++) {
            standby_destroy_fast(dead_standby[i]);
        }
        for (size_t i = 0; i < dead_n; i++) {
            bw_cdp_close(&dead_list[i]->host_cdp);
            free(dead_list[i]);
        }
        if (dead_n < 32) break;
    }
}

void bw_shared_pool_begin_shutdown(BwSharedBrowserPool *p) {
    if (!p) return;
    sp_lock(p);
    p->shutdown = 1;
    sp_broadcast(p);
    sp_unlock(p);
}

void bw_shared_pool_destroy(BwSharedBrowserPool *p) {
    if (!p) return;
    sp_lock(p);
    p->shutdown = 1;
    int join_standby = p->has_standby_thread;
    p->has_standby_thread = 0;
    sp_broadcast(p);
    sp_unlock(p);

    if (join_standby) {
#ifdef _WIN32
        if (p->standby_thread) {
            WaitForSingleObject(p->standby_thread, INFINITE);
            CloseHandle(p->standby_thread);
            p->standby_thread = NULL;
        }
#else
        pthread_join(p->standby_thread, NULL);
#endif
    }

    sp_lock(p);
    BwSharedBrowser **left = p->items;
    size_t n = p->count;
    p->items = NULL;
    p->count = 0;
    p->cap = 0;
    free(p->profiles);
    p->profiles = NULL;
    p->profile_count = 0;
    p->profile_cap = 0;
    sp_unlock(p);

    for (size_t i = 0; i < n; i++) {
        if (left[i]) {
            for (int k = 0; k < left[i]->standby_count; k++) {
                if (left[i]->standby_sess[k]) {
                    standby_destroy_fast(left[i]->standby_sess[k]);
                    left[i]->standby_sess[k] = NULL;
                }
            }
            left[i]->standby_count = 0;
            bw_cdp_close(&left[i]->host_cdp);
            free(left[i]);
        }
    }
    free(left);
#ifdef _WIN32
    DeleteCriticalSection(&p->mu);
#else
    pthread_cond_destroy(&p->cv);
    pthread_mutex_destroy(&p->mu);
#endif
    free(p);
}

static int bw_shared_pool_claim_profile(BwSharedBrowserPool *p, const char *sname, const char *dir,
                                        char *owner_out, size_t owner_cap) {
    if (!p || !dir || !dir[0]) return 1;
    sp_lock(p);
    for (size_t i = 0; i < p->profile_count; i++) {
        if (sp_path_eq(p->profiles[i].dir, dir)) {
            if (strcmp(p->profiles[i].session_name, sname) == 0) {
                sp_unlock(p);
                return 1;
            }
            if (owner_out && owner_cap) snprintf(owner_out, owner_cap, "%s", p->profiles[i].session_name);
            sp_unlock(p);
            return 0;
        }
    }
    if (p->profile_count == p->profile_cap) {
        size_t nc = p->profile_cap ? p->profile_cap * 2 : 8;
        BwProfileClaim *np = (BwProfileClaim *)realloc(p->profiles, nc * sizeof(BwProfileClaim));
        if (!np) {
            sp_unlock(p);
            if (owner_out && owner_cap) owner_out[0] = '\0';
            return -1;
        }
        p->profiles = np;
        p->profile_cap = nc;
    }
    snprintf(p->profiles[p->profile_count].session_name, sizeof(p->profiles[p->profile_count].session_name), "%s", sname);
    snprintf(p->profiles[p->profile_count].dir, sizeof(p->profiles[p->profile_count].dir), "%s", dir);
    p->profile_count++;
    sp_unlock(p);
    return 1;
}

static void bw_shared_pool_release_profile(BwSharedBrowserPool *p, const char *sname, const char *dir) {
    if (!p || !dir || !dir[0]) return;
    sp_lock(p);
    for (size_t i = 0; i < p->profile_count; i++) {
        if (sp_path_eq(p->profiles[i].dir, dir) && strcmp(p->profiles[i].session_name, sname) == 0) {
            for (size_t j = i + 1; j < p->profile_count; j++) p->profiles[j - 1] = p->profiles[j];
            p->profile_count--;
            break;
        }
    }
    sp_unlock(p);
}

static void bw_shared_pool_mark_dead(BwSharedBrowserPool *p, BwSharedBrowser *sb) {
    if (!p || !sb) return;
    sp_lock(p);
    sb->dead = 1;
    sp_broadcast(p);
    sp_unlock(p);
}

static int bw_shared_pool_claim_sole_shutdown(BwSharedBrowserPool *p, BwSharedBrowser *sb) {
    if (!p || !sb) return 0;
    int claimed = 0;
    sp_lock(p);
    if (sb->refcount == 1 && !sb->launching && !sb->standby_warming &&
        (p->keep_alive_ms <= 0 || p->shutdown || sb->dead || sb->failed || !bw_cdp_host_alive(&sb->host_cdp))) {
        sb->dead = 1;
        sp_unlink_locked(p, sb);
        claimed = 1;
        sp_broadcast(p);
    }
    sp_unlock(p);
    return claimed;
}

static void bw_shared_pool_release(BwSharedBrowserPool *p, BwSharedBrowser *sb) {
    if (!p || !sb) return;
    int do_free = 0;
    BwSession *dead_standby[BW_SHARED_STANDBY_CAP] = {0};
    int dead_st_n = 0;
    sp_lock(p);
    if (sb->refcount > 0) sb->refcount--;
    if (sb->refcount == 0 && !sb->launching) {
        if (!sb->dead && !sb->failed && !p->shutdown && p->keep_alive_ms > 0 && bw_cdp_host_alive(&sb->host_cdp)) {
            sb->idle_since_ms = bw_now_ms();
            // Clear claim grace delay so idle standby pre-warm starts immediately on close
            if (sb->standby_retry_after > 0.0 && sb->standby_retry_after < sb->idle_since_ms + 100.0) {
                sb->standby_retry_after = 0.0;
            }
        } else if (!sb->standby_warming) {
            sp_unlink_locked(p, sb);
            for (int k = 0; k < sb->standby_count; k++) {
                dead_standby[dead_st_n++] = sb->standby_sess[k];
                sb->standby_sess[k] = NULL;
            }
            sb->standby_count = 0;
            do_free = 1;
        } else {
            sb->dead = 1;
        }
    }
    sp_broadcast(p);
    sp_unlock(p);
    for (int k = 0; k < dead_st_n; k++) standby_destroy_fast(dead_standby[k]);
    if (do_free) {
        bw_cdp_close(&sb->host_cdp);
        free(sb);
    }
}

static int shared_host_launch_cancel_cb(void *ud) {
    BwSharedBrowserPool *p = (BwSharedBrowserPool *)ud;
    if (!p) return 0;
    sp_lock(p);
    int stop = p->shutdown;
    sp_unlock(p);
    return stop;
}

static int bw_shared_pool_has_alive(BwSharedBrowserPool *p, const char *exe_path, int is_blood, int low_memory) {
    if (!p || !exe_path || !exe_path[0]) return 0;
    int hit = 0;
    sp_lock(p);
    for (size_t i = 0; i < p->count; i++) {
        BwSharedBrowser *it = p->items[i];
        if (!it || it->dead || it->failed) continue;
        if (it->is_blood != is_blood || it->low_memory != low_memory || !sp_path_eq(it->exe_path, exe_path)) continue;
        if (it->launching || (bw_cdp_host_alive(&it->host_cdp) && it->ws_url[0])) {
            hit = 1;
            break;
        }
    }
    sp_unlock(p);
    return hit;
}

static BwSharedBrowser *bw_shared_pool_acquire_ex(BwSharedBrowserPool *p,
                                                  BwEngine *owner, const char *sname,
                                                  const char *exe_path, int is_blood, int low_memory,
                                                  int timeout_ms, BwSession **out_standby,
                                                  char *err, size_t err_cap) {
    if (out_standby) *out_standby = NULL;
    if (!p || !exe_path || !exe_path[0]) return NULL;
    double until = (timeout_ms > 0) ? (bw_now_ms() + (double)timeout_ms) : 0.0;

    for (;;) {
        if (owner && owner->cancel_cb && owner->cancel_cb(owner->cancel_ud, sname)) {
            snprintf(err, err_cap, "Operation cancelled");
            return NULL;
        }
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            snprintf(err, err_cap, "Timed out waiting for shared browser");
            return NULL;
        }

        BwSharedBrowser *found = NULL;
        BwSharedBrowser *to_launch = NULL;
        BwSharedBrowser *stale_dispose = NULL;
        BwSession *stale_standby[BW_SHARED_STANDBY_CAP] = {0};
        int stale_st_n = 0;

        sp_lock(p);
        if (p->shutdown) {
            sp_unlock(p);
            snprintf(err, err_cap, "Daemon shutting down");
            return NULL;
        }
        for (size_t i = 0; i < p->count; i++) {
            BwSharedBrowser *it = p->items[i];
            if (!it || it->dead || it->failed) continue;
            if (it->is_blood != is_blood || it->low_memory != low_memory || !sp_path_eq(it->exe_path, exe_path)) continue;
            if (it->launching) {
                it->refcount++;
                found = it;
                break;
            }
            if (bw_cdp_host_alive(&it->host_cdp) && it->ws_url[0]) {
                it->refcount++;
                it->idle_since_ms = 0.0;
                BwSession *st = NULL;
                if (out_standby && it->standby_count > 0) {
                    st = it->standby_sess[0];
                    for (int k = 1; k < it->standby_count; k++) it->standby_sess[k - 1] = it->standby_sess[k];
                    it->standby_sess[--it->standby_count] = NULL;
                    if (p->keep_alive_ms > 0 && it->refcount <= 1) {
                        it->standby_retry_after = bw_now_ms() + 25.0;
                        sp_broadcast(p);
                    }
                }
                sp_unlock(p);
                if (st) {
                    if (!st->cdp.disconnected && st->active_tab && !st->active_tab->closed) {
                        *out_standby = st;
                    } else {
                        session_destroy(st);
                    }
                }
                return it;
            }
            it->dead = 1;
            if (it->refcount == 0 && !it->standby_warming) {
                sp_unlink_locked(p, it);
                for (int k = 0; k < it->standby_count; k++) {
                    stale_standby[stale_st_n++] = it->standby_sess[k];
                    it->standby_sess[k] = NULL;
                }
                it->standby_count = 0;
                stale_dispose = it;
                break;
            }
        }
        if (!found && !stale_dispose) {
            to_launch = (BwSharedBrowser *)calloc(1, sizeof(BwSharedBrowser));
            if (!to_launch) {
                sp_unlock(p);
                snprintf(err, err_cap, "Out of memory");
                return NULL;
            }
            snprintf(to_launch->exe_path, sizeof(to_launch->exe_path), "%s", exe_path);
            to_launch->is_blood = is_blood;
            to_launch->low_memory = low_memory;
            to_launch->launching = 1;
            to_launch->refcount = 1;
            if (p->count == p->cap) {
                size_t nc = p->cap ? p->cap * 2 : 4;
                BwSharedBrowser **ni = (BwSharedBrowser **)realloc(p->items, nc * sizeof(BwSharedBrowser *));
                if (!ni) {
                    free(to_launch);
                    sp_unlock(p);
                    snprintf(err, err_cap, "Out of memory");
                    return NULL;
                }
                p->items = ni;
                p->cap = nc;
            }
            p->items[p->count++] = to_launch;
        }
        sp_unlock(p);

        for (int k = 0; k < stale_st_n; k++) standby_destroy_fast(stale_standby[k]);
        if (stale_dispose) {
            bw_cdp_close(&stale_dispose->host_cdp);
            free(stale_dispose);
            continue;
        }

        if (found) {
            // Coalesce onto in-flight launch without holding pool->mu across cancel checks!
            for (;;) {
                if (owner && owner->cancel_cb && owner->cancel_cb(owner->cancel_ud, sname)) {
                    bw_shared_pool_release(p, found);
                    snprintf(err, err_cap, "Operation cancelled");
                    return NULL;
                }
                if (timeout_ms > 0 && bw_now_ms() >= until) {
                    bw_shared_pool_release(p, found);
                    snprintf(err, err_cap, "Timed out waiting for shared browser");
                    return NULL;
                }
                sp_lock(p);
                if (p->shutdown) {
                    sp_unlock(p);
                    bw_shared_pool_release(p, found);
                    snprintf(err, err_cap, "Daemon shutting down");
                    return NULL;
                }
                if (!found->launching) {
                    int ok = (!found->failed && !found->dead && found->ws_url[0] && bw_cdp_host_alive(&found->host_cdp));
                    int was_to = found->timed_out;
                    char lerr[512];
                    snprintf(lerr, sizeof(lerr), "%s", found->launch_err);
                    sp_unlock(p);
                    if (ok) return found;
                    bw_shared_pool_release(p, found);
                    // If the original launcher only failed due to its own short timeout, retry with OUR budget!
                    if (was_to && (timeout_ms == 0 || bw_now_ms() < until)) break;
                    if (lerr[0]) { snprintf(err, err_cap, "%s", lerr); return NULL; }
                    break; // host died immediately -> retry
                }
                int sl = 25;
                if (timeout_ms > 0) {
                    double rem = until - bw_now_ms();
                    if (rem < 25.0) sl = (rem > 1.0) ? (int)rem : 1;
                }
                sp_wait_ms(p, sl);
                sp_unlock(p);
            }
            continue;
        }

        // We own launching `to_launch` outside pool->mu; cancel immediately on pool shutdown!
        to_launch->host_cdp.cancel_cb = shared_host_launch_cancel_cb;
        to_launch->host_cdp.cancel_ud = p;
        char lerr[512] = {0};
        int rem = rem_timeout_ms(until, timeout_ms);
        if (rem <= 0 && timeout_ms == 0) rem = 20000;
        int lok = bw_cdp_launch_shared_host(&to_launch->host_cdp, to_launch->exe_path,
                                            to_launch->is_blood, to_launch->low_memory,
                                            p->profile_dir[0] ? p->profile_dir : NULL,
                                            rem, to_launch->ws_url, sizeof(to_launch->ws_url),
                                            lerr, sizeof(lerr));
        int do_free = 0;
        sp_lock(p);
        to_launch->launching = 0;
        if (!lok || p->shutdown) {
            to_launch->failed = 1;
            to_launch->dead = 1;
            to_launch->timed_out = (timeout_ms > 0 && bw_now_ms() >= until && !p->shutdown);
            snprintf(to_launch->launch_err, sizeof(to_launch->launch_err), "%s",
                     lerr[0] ? lerr : (p->shutdown ? "Daemon shutting down" : "Shared browser launch failed"));
            if (to_launch->refcount > 0) to_launch->refcount--;
            if (to_launch->refcount == 0) {
                sp_unlink_locked(p, to_launch);
                do_free = 1;
            }
            sp_broadcast(p);
            sp_unlock(p);
            if (do_free) {
                bw_cdp_close(&to_launch->host_cdp);
                free(to_launch);
            }
            snprintf(err, err_cap, "%s", lerr[0] ? lerr : "Shared browser launch failed");
            return NULL;
        }
        sp_broadcast(p);
        sp_unlock(p);
        return to_launch;
    }
}

static int tab_capture_snapshot(BwSession *s, BwTab *t,
                                int diff, int interactive, const char *frame_spec,
                                int timeout_ms,
                                BwBuf *out_text, int *out_is_diff, int *out_changed,
                                int *out_interactive,
                                int64_t *out_refs_count, char *out_title, size_t title_cap,
                                char *err, size_t err_cap);

static int parse_fused_snap_opt(const BwJson *params, int *out_want, int *out_diff, int *out_interactive,
                                char *err, size_t err_cap) {
    *out_want = 0;
    *out_diff = 0;
    *out_interactive = -1; // -1 = unspecified (inherits prior interactive mode when diffing)
    const BwJson *sv = bw_json_get(params, "snapshot");
    if (sv && sv->type != BW_J_NULL) {
        if (sv->type != BW_J_STR) {
            snprintf(err, err_cap, "Invalid snapshot option: use 'full' or 'diff'");
            return 0;
        }
        if (strcmp(sv->u.str.s, "full") == 0) {
            *out_want = 1;
            *out_diff = 0;
        } else if (strcmp(sv->u.str.s, "diff") == 0) {
            *out_want = 1;
            *out_diff = 1;
        } else {
            snprintf(err, err_cap, "Invalid snapshot option: use 'full' or 'diff'");
            return 0;
        }
    }
    const BwJson *iv = bw_json_get(params, "interactive");
    if (iv && iv->type != BW_J_NULL) {
        if (!*out_want) {
            snprintf(err, err_cap, "Invalid option: interactive requires snapshot");
            return 0;
        }
        if (iv->type != BW_J_BOOL) {
            snprintf(err, err_cap, "Invalid interactive option: expected boolean");
            return 0;
        }
        *out_interactive = iv->u.b ? 1 : 0;
    }
    return 1;
}

static int deadline_expired(double until, int timeout_ms, char *err, size_t err_cap) {
    if (timeout_ms > 0 && bw_now_ms() >= until) {
        if (err && err_cap) snprintf(err, err_cap, "Timed out");
        return 1;
    }
    return 0;
}

static int write_page_info_with_fused_snap(BwSession *s, BwTab *t,
                                           int want_snap, int want_diff, int want_interactive,
                                           double until, int timeout_ms, BwBuf *out, char *err, size_t err_cap) {
    if (!want_snap) {
        write_page_info_json(s, t, NULL, out, rem_timeout_ms(until, timeout_ms));
        return 1;
    }
    if (deadline_expired(until, timeout_ms, err, err_cap)) return 0;
    BwBuf stext;
    bw_buf_init(&stext, 4096);
    int is_diff = 0, changed = 1, eff_inter = 0;
    int64_t refs_cnt = 0;
    char title[2048] = {0};
    if (!tab_capture_snapshot(s, t, want_diff, want_interactive, NULL, rem_timeout_ms(until, timeout_ms),
                              &stext, &is_diff, &changed, &eff_inter, &refs_cnt, title, sizeof(title), err, err_cap)) {
        bw_buf_free(&stext);
        return 0;
    }
    if (t->closed) { bw_buf_free(&stext); snprintf(err, err_cap, "Tab was closed"); return 0; }
    int idx = session_tab_index(s, t);
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"url\":");
    bw_buf_put_json_cstr(out, t->url);
    bw_buf_puts(out, ",\"title\":");
    bw_buf_put_json_cstr(out, title);
    bw_buf_puts(out, ",\"tabIndex\":");
    bw_buf_put_i64(out, idx);
    bw_buf_puts(out, ",\"snapshot\":");
    bw_buf_put_json_str(out, stext.data, stext.len);
    bw_buf_puts(out, ",\"snapshotIsDiff\":");
    bw_buf_puts(out, is_diff ? "true" : "false");
    bw_buf_puts(out, ",\"snapshotChanged\":");
    bw_buf_puts(out, changed ? "true" : "false");
    bw_buf_puts(out, ",\"interactive\":");
    bw_buf_puts(out, eff_inter ? "true" : "false");
    bw_buf_puts(out, ",\"refsCount\":");
    bw_buf_put_i64(out, refs_cnt);
    bw_buf_putc(out, '}');
    bw_buf_free(&stext);
    return 1;
}

static void write_action_ok_json(BwSession *s, BwTab *t, BwBuf *out, int *out_has_result) {
    if (s && !s->cdp.disconnected) {
        while (bw_cdp_poll(&s->cdp, 0) > 0) {}
    }
    bw_buf_puts(out, "{\"ok\":true,\"url\":");
    bw_buf_put_json_cstr(out, (t && !t->closed) ? t->url : "");
    bw_buf_putc(out, '}');
    if (out_has_result) *out_has_result = 1;
}

static int write_action_fused_snap(BwSession *s, BwTab *t,
                                   int want_diff, int want_interactive, double until, int timeout_ms,
                                   BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    if (deadline_expired(until, timeout_ms, err, err_cap)) return 0;
    BwBuf stext;
    bw_buf_init(&stext, 4096);
    int is_diff = 0, changed = 1, eff_inter = 0;
    int64_t refs_cnt = 0;
    char title[2048] = {0};
    if (!tab_capture_snapshot(s, t, want_diff, want_interactive, NULL, rem_timeout_ms(until, timeout_ms),
                              &stext, &is_diff, &changed, &eff_inter, &refs_cnt, title, sizeof(title), err, err_cap)) {
        bw_buf_free(&stext);
        return 0;
    }
    bw_buf_puts(out, "{\"ok\":true,\"url\":");
    bw_buf_put_json_cstr(out, t->url);
    bw_buf_puts(out, ",\"title\":");
    bw_buf_put_json_cstr(out, title);
    bw_buf_puts(out, ",\"snapshot\":");
    bw_buf_put_json_str(out, stext.data, stext.len);
    bw_buf_puts(out, ",\"snapshotIsDiff\":");
    bw_buf_puts(out, is_diff ? "true" : "false");
    bw_buf_puts(out, ",\"snapshotChanged\":");
    bw_buf_puts(out, changed ? "true" : "false");
    bw_buf_puts(out, ",\"interactive\":");
    bw_buf_puts(out, eff_inter ? "true" : "false");
    bw_buf_puts(out, ",\"refsCount\":");
    bw_buf_put_i64(out, refs_cnt);
    bw_buf_putc(out, '}');
    bw_buf_free(&stext);
    if (out_has_result) *out_has_result = 1;
    return 1;
}

static int do_open(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    const BwUserConfig *ucfg = &e->user_cfg;

    const char *sname = opt_session(params);
    const char *url = bw_json_str(bw_json_get(params, "url"), NULL);
    if (!url || !url[0]) { snprintf(err, err_cap, "Missing required argument: url"); return 0; }
    const char *engine = bw_json_str(bw_json_get(params, "engine"), NULL);
    if ((!engine || !engine[0]) && ucfg->engine[0]) engine = ucfg->engine;
    const char *exec_p = bw_json_str(bw_json_get(params, "executablePath"), NULL);
    const char *cdp_u  = bw_json_str(bw_json_get(params, "cdpUrl"), NULL);
    if (!cdp_u || !cdp_u[0]) {
        const char *ec = getenv("BLOODWRIGHT_CDP_URL");
        if (ec && ec[0]) cdp_u = ec;
        else if (ucfg->cdp_url[0]) cdp_u = ucfg->cdp_url;
    }
    const char *wait_u = bw_json_str(bw_json_get(params, "waitUntil"), "load");
    const char *param_profile = bw_json_str(bw_json_get(params, "profile"), NULL);
    int has_explicit_profile = (param_profile && param_profile[0]);
    const char *profile = param_profile;
    if (!profile || !profile[0]) {
        if (e->default_profile[0]) profile = e->default_profile;
        else {
            const char *ep = getenv("BLOODWRIGHT_PROFILE");
            if (ep && ep[0]) profile = ep;
            else if (ucfg->profile[0]) profile = ucfg->profile;
        }
    }
    int has_headless   = bw_json_has(params, "headless");
    int headless       = has_headless ? bw_json_bool(bw_json_get(params, "headless"), 1)
                                      : (ucfg->has_headed ? !ucfg->headed : 1);
    int low_mem        = bw_json_bool(bw_json_get(params, "lowMemory"), 1);
    int has_blk_assets = bw_json_has(params, "blockAssets");
    int block_assets   = has_blk_assets ? bw_json_bool(bw_json_get(params, "blockAssets"), 0) : 0;
    int timeout_ms     = opt_timeout_eng(e, params);
    double open_until  = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    const char *prof_eff = (profile && profile[0]) ? profile : "";

    BwSession *s = engine_find(e, sname);
    if (s && s->cdp.disconnected) {
        engine_retire(e, sname);
        s = NULL;
    }
    if (s) {
        // Match session.js selectionOptions relaunch check!
        // Only relaunch on profile if caller explicitly passed a different --profile!
        int changed = 0;
        if (engine && strcmp(engine, s->opt_engine) != 0) changed = 1;
        if (exec_p && strcmp(exec_p, s->opt_exec) != 0) changed = 1;
        if (cdp_u  && strcmp(cdp_u,  s->opt_cdp_url) != 0) changed = 1;
        if (has_explicit_profile && strcmp(prof_eff, s->opt_profile) != 0) changed = 1;
        if (has_headless && headless != s->opt_headless) changed = 1;
        if (changed) {
            engine_retire(e, sname);
            s = NULL;
        }
    }

    // If a shared headless host is already live for this executable, prefer reusing it (~2ms)
    // over consuming/refilling a standalone warm Chrome. Otherwise allow non-blocking warm take
    // when shared_pool is also present so concurrent opens never serialize behind standalone launches!
    if (!s && e->warm_pool && !prof_eff[0] && !exec_p && !cdp_u && headless && low_mem) {
        int shared_already_live = 0;
        if (e->shared_pool) {
            char probe_exe[4096] = {0};
            int probe_blood = 0;
            const char *eng_req = (engine && engine[0]) ? engine : "auto";
            if (bw_discover_browser(eng_req, NULL, 1, probe_exe, sizeof(probe_exe), &probe_blood)) {
                shared_already_live = bw_shared_pool_has_alive(e->shared_pool, probe_exe, probe_blood, low_mem);
            }
        }
        if (!shared_already_live) {
            s = bw_warm_pool_take(e->warm_pool, sname, e, engine, timeout_ms, e->shared_pool == NULL);
            if (s) {
                if (e->count == e->cap) {
                    size_t nc = e->cap ? e->cap * 2 : 8;
                    BwSession **ns = (BwSession **)realloc(e->sessions, nc * sizeof(BwSession *));
                    if (!ns) { session_destroy(s); snprintf(err, err_cap, "Out of memory"); return 0; }
                    e->sessions = ns;
                    e->cap = nc;
                }
                e->sessions[e->count++] = s;
            }
        }
    }

    int newly_attached_external = 0;
    if (!s) {
        // Prevent two concurrent daemon/MCP sessions from colliding on Chrome's SingletonLock
        // or deleting each other's DevToolsActivePort when sharing a persistent profile!
        char claimed_prof_dir[4096] = {0};
        if (prof_eff[0] && (!cdp_u || !cdp_u[0])) {
            char cand_dir[4096] = {0};
            if (!bw_resolve_persistent_profile(prof_eff, cand_dir, sizeof(cand_dir), err, err_cap)) {
                return 0;
            }
            for (size_t i = 0; i < e->count; i++) {
                BwSession *os = e->sessions[i];
                if (!os || strcmp(os->name, sname) == 0 || os->cdp.disconnected ||
                    !os->cdp.owns_process || os->cdp.owns_profile || !os->cdp.profile_dir[0]) continue;
#ifdef _WIN32
                int same_prof = (_stricmp(os->cdp.profile_dir, cand_dir) == 0);
#else
                int same_prof = (strcmp(os->cdp.profile_dir, cand_dir) == 0);
#endif
                if (same_prof) {
                    snprintf(err, err_cap, "Persistent profile is already in use by active session '%s'; close it before opening another session with the same profile", os->name);
                    return 0;
                }
            }
            if (e->shared_pool) {
                char holder[256] = {0};
                int crc = bw_shared_pool_claim_profile(e->shared_pool, sname, cand_dir, holder, sizeof(holder));
                if (crc == 0) {
                    snprintf(err, err_cap, "Persistent profile is already in use by active session '%s'; close it before opening another session with the same profile", holder[0] ? holder : "another session");
                    return 0;
                }
                if (crc < 0) {
                    snprintf(err, err_cap, "Out of memory");
                    return 0;
                }
                snprintf(claimed_prof_dir, sizeof(claimed_prof_dir), "%s", cand_dir);
            }
        }
        s = (BwSession *)calloc(1, sizeof(BwSession));
        if (!s) {
            if (e->shared_pool && claimed_prof_dir[0]) bw_shared_pool_release_profile(e->shared_pool, sname, claimed_prof_dir);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
        snprintf(s->name, sizeof(s->name), "%s", sname);
        if (e->shared_pool && claimed_prof_dir[0]) {
            s->profile_pool = e->shared_pool;
            snprintf(s->claimed_profile_dir, sizeof(s->claimed_profile_dir), "%s", claimed_prof_dir);
        }
        snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", engine ? engine : "auto");
        snprintf(s->opt_exec, sizeof(s->opt_exec), "%s", exec_p ? exec_p : "");
        snprintf(s->opt_cdp_url, sizeof(s->opt_cdp_url), "%s", cdp_u ? cdp_u : "");
        snprintf(s->opt_profile, sizeof(s->opt_profile), "%s", prof_eff);
        s->opt_headless = headless;
        s->owner = e;
        s->cdp.cancel_cb = session_cdp_cancel_cb;
        s->cdp.cancel_ud = s;

        if (e->shared_pool && !prof_eff[0] && (!cdp_u || !cdp_u[0]) && headless) {
            const char *eng_req = (engine && engine[0]) ? engine : "auto";
            if (strcmp(eng_req, "auto") != 0 && strcmp(eng_req, "chromium") != 0 && strcmp(eng_req, "blood") != 0) {
                free(s);
                snprintf(err, err_cap, "Unknown engine: %s (expected auto, chromium, or blood)", eng_req);
                return 0;
            }
            char exe_path[4096] = {0};
            int is_blood = 0;
            if (bw_discover_browser(eng_req, exec_p, 1, exe_path, sizeof(exe_path), &is_blood)) {
                int connected_shared = 0;
                int reused_standby = 0;
                for (int tries = 0; tries < 2 && !connected_shared; tries++) {
                    BwSession *st = NULL;
                    BwSharedBrowser *sb = bw_shared_pool_acquire_ex(
                        e->shared_pool, e, sname, exe_path, is_blood, low_mem,
                        rem_timeout_ms(open_until, timeout_ms), &st, err, err_cap);
                    if (!sb) { free(s); return 0; }
                    if (st) {
                        while (bw_cdp_poll(&st->cdp, 0) > 0) {}
                        if (!st->cdp.disconnected && st->active_tab && !st->active_tab->closed) {
                            free(s);
                            s = st;
                            snprintf(s->name, sizeof(s->name), "%s", sname);
                            snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", engine ? engine : "auto");
                            snprintf(s->opt_exec, sizeof(s->opt_exec), "%s", exec_p ? exec_p : "");
                            snprintf(s->opt_cdp_url, sizeof(s->opt_cdp_url), "%s", cdp_u ? cdp_u : "");
                            snprintf(s->opt_profile, sizeof(s->opt_profile), "%s", prof_eff);
                            s->opt_headless = 1;
                            s->owner = e;
                            s->cdp.cancel_cb = session_cdp_cancel_cb;
                            s->cdp.cancel_ud = s;
                            s->cdp.on_event = on_cdp_event;
                            s->cdp.event_ud = s;
                            s->shared_browser = sb;
                            s->shared_pool = e->shared_pool;
                            connected_shared = 1;
                            reused_standby = 1;
                            break;
                        }
                        session_destroy(st);
                    }
                    char cerr[512] = {0};
                    if (bw_cdp_launch(&s->cdp, sb->is_blood ? "blood" : "chromium", NULL, sb->ws_url, 1, low_mem,
                                      NULL, NULL, NULL, rem_timeout_ms(open_until, timeout_ms),
                                      cerr, sizeof(cerr))) {
                        s->cdp.is_blood = sb->is_blood;
                        s->shared_browser = sb;
                        s->shared_pool = e->shared_pool;
                        connected_shared = 1;
                    } else {
                        int cancelled = (e->cancel_cb && e->cancel_cb(e->cancel_ud, sname));
                        int expired = (timeout_ms > 0 && bw_now_ms() >= open_until);
                        if (!cancelled && !expired) {
                            bw_shared_pool_mark_dead(e->shared_pool, sb);
                        }
                        bw_shared_pool_release(e->shared_pool, sb);
                        if (cancelled || expired || tries == 1) {
                            free(s);
                            snprintf(err, err_cap, "%s",
                                     cancelled ? "Operation cancelled" :
                                     (expired ? "Timed out waiting for shared browser" :
                                      (cerr[0] ? cerr : "Failed to connect to shared browser")));
                            return 0;
                        }
                    }
                }
                if (reused_standby) {
                    if (e->count == e->cap) {
                        size_t nc = e->cap ? e->cap * 2 : 8;
                        BwSession **ns = (BwSession **)realloc(e->sessions, nc * sizeof(BwSession *));
                        if (!ns) { session_destroy(s); snprintf(err, err_cap, "Out of memory"); return 0; }
                        e->sessions = ns;
                        e->cap = nc;
                    }
                    e->sessions[e->count++] = s;
                    goto open_session_ready;
                }
            }
        }
        if (!s->shared_browser) {
            if (!bw_cdp_launch(&s->cdp, s->opt_engine, exec_p, cdp_u, headless, low_mem,
                               e->profile_dir[0] ? e->profile_dir : NULL,
                               prof_eff[0] ? prof_eff : NULL,
                               NULL, rem_timeout_ms(open_until, timeout_ms), err, err_cap)) {
                session_destroy(s);
                return 0;
            }
        }
        s->cdp.on_event = on_cdp_event;
        s->cdp.event_ud = s;

        int is_external_cdp = (cdp_u && cdp_u[0] && !s->shared_browser);
        if ((prof_eff[0] && s->cdp.owns_process) || is_external_cdp) {
            // Persistent profile OR external user browser (cdpUrl): use Chrome's default
            // BrowserContext so signed-in cookies, localStorage, IndexedDB, and SSO sessions are shared!
            BwJson *dt = bw_cdp_call(&s->cdp, NULL, "Target.setDiscoverTargets",
                                     "{\"discover\":true}", timeout_ms, err, err_cap);
            if (!dt) { session_destroy(s); return 0; }
            bw_json_free(dt);
            s->has_browser_ctx = 0;
            s->browser_ctx_id[0] = '\0';
            if (is_external_cdp) newly_attached_external = 1;
        } else {
            // Default ephemeral mode: off-the-record in-memory BrowserContext (matching Playwright newContext()!):
            // Avoids Chromium's ~220ms on-disk SQLite/cache fsync init on first HTTP navigation!
            s->pending_browser_ctx = 1;
            bw_cdp_batch_begin(&s->cdp);
            int64_t id_bc   = bw_cdp_send_async(&s->cdp, NULL, "Target.createBrowserContext",
                                                "{\"disposeOnDetach\":true}", err, err_cap);
            int64_t id_disc = id_bc ? bw_cdp_send_async(&s->cdp, NULL, "Target.setDiscoverTargets",
                                                        "{\"discover\":true}", err, err_cap) : 0;
            if (!id_bc || !id_disc) {
                bw_cdp_batch_abort(&s->cdp);
                if (id_bc > 0) bw_cdp_forget_id(&s->cdp, id_bc);
                if (id_disc > 0) bw_cdp_forget_id(&s->cdp, id_disc);
                session_destroy(s);
                return 0;
            }
            if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
                bw_cdp_forget_id(&s->cdp, id_bc);
                bw_cdp_forget_id(&s->cdp, id_disc);
                session_destroy(s);
                return 0;
            }
            double bc_until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
            BwJson *bc = bw_cdp_wait_id(&s->cdp, id_bc, rem_timeout_ms(bc_until, timeout_ms), err, err_cap);
            if (!bc) { bw_cdp_forget_id(&s->cdp, id_disc); session_destroy(s); return 0; }
            const char *bcid = bw_json_str(bw_json_get(bc, "browserContextId"), "");
            snprintf(s->browser_ctx_id, sizeof(s->browser_ctx_id), "%s", bcid);
            s->has_browser_ctx = (bcid[0] != '\0');
            bw_json_free(bc);
            if (s->shared_browser && !s->has_browser_ctx) {
                bw_cdp_forget_id(&s->cdp, id_disc);
                session_destroy(s);
                snprintf(err, err_cap, "Shared browser failed to create isolated browser context");
                return 0;
            }
            s->pending_browser_ctx = 0;
            BwJson *dt = bw_cdp_wait_id(&s->cdp, id_disc, rem_timeout_ms(bc_until, timeout_ms), err, err_cap);
            if (dt) bw_json_free(dt);
            else { session_destroy(s); return 0; }
        }

        if (e->count == e->cap) {
            size_t nc = e->cap ? e->cap * 2 : 8;
            BwSession **ns = (BwSession **)realloc(e->sessions, nc * sizeof(BwSession *));
            if (!ns) { session_destroy(s); snprintf(err, err_cap, "Out of memory"); return 0; }
            e->sessions = ns;
            e->cap = nc;
        }
        e->sessions[e->count++] = s;
    }

open_session_ready:
    if (has_blk_assets && s->block_assets != block_assets) {
        int prev_blk = s->block_assets;
        s->block_assets = block_assets;
        if (!session_sync_routes_all_tabs(s, rem_timeout_ms(open_until, timeout_ms), err, err_cap)) {
            s->block_assets = prev_blk;
            return 0;
        }
    }

    BwTab *t = NULL;
    if (newly_attached_external) {
        // Never overwrite an existing user tab when first attaching to a running browser via cdpUrl!
        // Reuse an idle blank/newtab tab if present, otherwise open a fresh tab in the shared default context.
        while (bw_cdp_poll(&s->cdp, 0) > 0) {}
        for (size_t ti = 0; ti < s->tab_count; ti++) {
            BwTab *cand = s->tabs[ti];
            if (!cand || cand->closed) continue;
            if (strcmp(cand->url, "about:blank") == 0 || strcmp(cand->url, "chrome://newtab/") == 0 ||
                strcmp(cand->url, "edge://newtab/") == 0 || cand->url[0] == '\0') {
                t = cand;
                s->active_tab = t;
                break;
            }
        }
        if (!t) {
            t = session_create_tab(s, "about:blank", rem_timeout_ms(open_until, timeout_ms), err, err_cap);
            if (!t) return 0;
            s->active_tab = t;
        }
    } else {
        t = session_active_tab(s);
        if (!t) {
            t = session_create_tab(s, "about:blank", rem_timeout_ms(open_until, timeout_ms), err, err_cap);
            if (!t) return 0;
            s->active_tab = t;
        }
    }
    if (!want_snap) t->last_snap_interactive = 0;
    tab_ref(t);
    int ok = tab_goto(s, t, url, wait_u, rem_timeout_ms(open_until, timeout_ms), err, err_cap);
    if (ok) ok = write_page_info_with_fused_snap(s, t, want_snap, want_diff, want_inter, open_until, timeout_ms, out, err, err_cap);
    tab_unref(t);
    return ok;
}

static int do_frames(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    BwFrameInfo *frames = NULL;
    size_t fcount = 0;
    if (!collect_tab_frames(s, t, timeout_ms, &frames, &fcount, err, err_cap)) {
        tab_unref(t);
        return 0;
    }
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"frames\":[");
    for (size_t i = 0; i < fcount; i++) {
        if (i > 0) bw_buf_putc(out, ',');
        bw_buf_puts(out, "{\"index\":");
        bw_buf_put_i64(out, frames[i].index);
        bw_buf_puts(out, ",\"id\":");
        bw_buf_put_json_cstr(out, frames[i].id);
        bw_buf_puts(out, ",\"url\":");
        bw_buf_put_json_cstr(out, frames[i].url);
        bw_buf_puts(out, ",\"name\":");
        bw_buf_put_json_cstr(out, frames[i].name);
        bw_buf_puts(out, ",\"main\":");
        bw_buf_puts(out, frames[i].is_main ? "true" : "false");
        bw_buf_puts(out, ",\"crossOrigin\":");
        bw_buf_puts(out, frames[i].is_cross_origin ? "true}" : "false}");
    }
    bw_buf_puts(out, "]}");
    free(frames);
    tab_unref(t);
    return 1;
}

static int tab_capture_snapshot(BwSession *s, BwTab *t,
                                int diff, int interactive, const char *frame_spec,
                                int timeout_ms,
                                BwBuf *out_text, int *out_is_diff, int *out_changed,
                                int *out_interactive,
                                int64_t *out_refs_count, char *out_title, size_t title_cap,
                                char *err, size_t err_cap) {
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    if (t->closed) { snprintf(err, err_cap, "Tab was closed"); return 0; }
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return 0;
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}
    if (t->closed) { snprintf(err, err_cap, "Tab was closed"); return 0; }
    if (deadline_expired(until, timeout_ms, err, err_cap)) return 0;

    // If interactive was omitted (-1) on a diff snapshot, inherit the tab's prior interactive mode
    // so diffing against an interactive baseline never explodes into the full DOM tree!
    int eff_interactive = (interactive >= 0) ? (interactive ? 1 : 0)
                                             : (diff ? t->last_snap_interactive : 0);

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, -1, &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) return 0;
    if (t->closed) { snprintf(err, err_cap, "Tab was closed"); return 0; }
    if (deadline_expired(until, timeout_ms, err, err_cap)) return 0;

    // Ultra-fast in-page ARIA snapshot (15x faster than Accessibility.getFullAXTree & Playwright!)
    // Skips hidden subtrees in O(1), pierces open Shadow DOM & same-origin iframes in 1 RTT,
    // and stitches visible cross-origin iframes/OOPIFs atomically with unified @eN refs!
    const char *snap_expr = eff_interactive
        ? "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.snap(true,0,0):{__needRt:true}"
        : "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.snap(false,0,0):{__needRt:true}";
    BwJson *sr = frame_rt_eval_ensure(s, t, &ft, snap_expr, 0, rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!sr) return 0;

    const BwJson *val = bw_json_get(bw_json_get(sr, "result"), "value");
    const BwJson *jtext = bw_json_get(val, "text");
    const char *snap_text = (jtext && jtext->type == BW_J_STR) ? jtext->u.str.s : "";
    size_t snap_text_len = (jtext && jtext->type == BW_J_STR) ? jtext->u.str.len : 0;
    const char *snap_title = bw_json_str(bw_json_get(val, "title"), "");
    int64_t total_refs = bw_json_i64(bw_json_get(val, "refsCount"), 0);
    int64_t xorigin_iframes = bw_json_i64(bw_json_get(val, "xoriginIframes"), 0);

    BwBuf combined;
    bw_buf_init(&combined, snap_text_len + 256);
    if (!combined.data || (snap_text_len > 0 && !bw_buf_append(&combined, snap_text, snap_text_len))) {
        bw_buf_free(&combined);
        bw_json_free(sr);
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    char root_title_copy[2048];
    snprintf(root_title_copy, sizeof(root_title_copy), "%s", snap_title);
    bw_json_free(sr);

    // Accumulate ref ranges locally so concurrent CDP events pumping tab_clear_snap(t)
    // can NEVER wipe in-progress ranges or break diff:true!
    BwRefRange *local_ranges = NULL;
    size_t local_range_count = 0, local_range_cap = 0;

    if (frame_spec && frame_spec[0]) {
        int still_ok = !ft.is_oopif || (tab_find_oopif_by_tid(t, ft.frame_id) >= 0);
        if (total_refs > 0 && still_ok) {
            push_local_ref_range(&local_ranges, &local_range_count, &local_range_cap,
                                 1, (int)total_refs, ft.is_oopif, ft.is_cross_origin, ft.frame_id);
        }
    } else if (xorigin_iframes > 0 && !t->closed && !(timeout_ms > 0 && bw_now_ms() >= until)) {
        // Zero extra RTTs on pages without visible cross-origin iframes (skips hidden 0x0 ad/analytics OOPIFs)!
        if (total_refs > 0) {
            push_local_ref_range(&local_ranges, &local_range_count, &local_range_cap,
                                 1, (int)total_refs, 0, 0, t->frame_id);
        }
        BwFrameInfo *frames = NULL;
        size_t fcount = 0;
        char ferr[256] = {0};
        if (collect_tab_frames(s, t, rem_timeout_ms(until, timeout_ms), &frames, &fcount, ferr, sizeof(ferr))) {
            for (size_t i = 1; i < fcount; i++) {
                if (t->closed || (timeout_ms > 0 && bw_now_ms() >= until)) break;
                if (!frames[i].is_cross_origin) continue;
                BwFrameTarget cft;
                memset(&cft, 0, sizeof(cft));
                char oerr[256] = {0};
                if (frames[i].is_oopif) {
                    int oi = tab_find_oopif_by_tid(t, frames[i].id);
                    if (oi < 0 || !oopif_ensure_ready(s, t, oi, rem_timeout_ms(until, timeout_ms), oerr, sizeof(oerr))) continue;
                    oi = tab_find_oopif_by_tid(t, frames[i].id);
                    if (oi < 0) continue;
                    snprintf(cft.session_id, sizeof(cft.session_id), "%s", t->oopifs[oi].session_id);
                    snprintf(cft.frame_id, sizeof(cft.frame_id), "%s", t->oopifs[oi].target_id);
                    cft.is_oopif = 1;
                } else {
                    snprintf(cft.session_id, sizeof(cft.session_id), "%s", t->session_id);
                    snprintf(cft.frame_id, sizeof(cft.frame_id), "%s", frames[i].id);
                    cft.is_oopif = 0;
                }
                cft.is_main = 0;
                cft.is_cross_origin = 1;

                // Skip hidden / 0x0 cross-origin iframes (without scrolling the page!)
                double dummy_ox = 0.0, dummy_oy = 0.0;
                if (!frame_offset_to_top(s, t, &cft, 0, rem_timeout_ms(until, timeout_ms), &dummy_ox, &dummy_oy, NULL, oerr, sizeof(oerr))) {
                    continue;
                }

                char oexpr[160];
                snprintf(oexpr, sizeof(oexpr),
                         "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.snap(%s,%lld,%d):{__needRt:true}",
                         eff_interactive ? "true" : "false", (long long)total_refs, eff_interactive ? 0 : 2);
                BwJson *osr = frame_rt_eval_ensure(s, t, &cft, oexpr, 0, rem_timeout_ms(until, timeout_ms), oerr, sizeof(oerr));
                if (!osr) continue;
                // If an OOPIF detached mid-snap, drop its stale output cleanly!
                if (cft.is_oopif && tab_find_oopif_by_tid(t, frames[i].id) < 0) {
                    bw_json_free(osr);
                    continue;
                }
                const BwJson *oval = bw_json_get(bw_json_get(osr, "result"), "value");
                const BwJson *ojt = bw_json_get(oval, "text");
                const char *otext = (ojt && ojt->type == BW_J_STR) ? ojt->u.str.s : "";
                size_t olen = (ojt && ojt->type == BW_J_STR) ? ojt->u.str.len : 0;
                int64_t new_refs = bw_json_i64(bw_json_get(oval, "refsCount"), total_refs);
                const char *olabel = frames[i].name[0] ? frames[i].name
                                   : (frames[i].url[0] ? frames[i].url : frames[i].id);
                if (olen > 0) {
                    if (combined.len > 0) bw_buf_putc(&combined, '\n');
                    bw_buf_puts(&combined, eff_interactive ? "- iframe " : "  - iframe ");
                    bw_buf_put_json_cstr(&combined, olabel);
                    bw_buf_puts(&combined, " [cross-origin frame=");
                    bw_buf_put_i64(&combined, frames[i].index);
                    bw_buf_puts(&combined, "]\n");
                    if (!bw_buf_append(&combined, otext, olen)) {
                        bw_json_free(osr);
                        free(frames);
                        bw_buf_free(&combined);
                        free(local_ranges);
                        snprintf(err, err_cap, "Out of memory");
                        return 0;
                    }
                }
                if (new_refs > total_refs) {
                    push_local_ref_range(&local_ranges, &local_range_count, &local_range_cap,
                                         (int)(total_refs + 1), (int)new_refs, cft.is_oopif, 1, frames[i].id);
                    total_refs = new_refs;
                }
                bw_json_free(osr);
            }
            free(frames);
        }
    }

    if (t->closed) {
        bw_buf_free(&combined);
        free(local_ranges);
        snprintf(err, err_cap, "Tab was closed");
        return 0;
    }

    BwAriaSnapshot curr;
    memset(&curr, 0, sizeof(curr));
    if (combined.len > 0) {
        size_t nlines = 1;
        for (size_t i = 0; i < combined.len; i++) if (combined.data[i] == '\n') nlines++;
        curr.text_slab = (char *)malloc(combined.len + 1);
        curr.lines = (char **)malloc(nlines * sizeof(char *));
        if (!curr.text_slab || !curr.lines) {
            bw_aria_free(&curr);
            bw_buf_free(&combined);
            free(local_ranges);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
        memcpy(curr.text_slab, combined.data, combined.len);
        curr.text_slab[combined.len] = '\0';
        char *line_start = curr.text_slab;
        for (size_t i = 0; i <= combined.len; i++) {
            if (i == combined.len || curr.text_slab[i] == '\n') {
                curr.text_slab[i] = '\0';
                curr.lines[curr.line_count++] = line_start;
                line_start = curr.text_slab + i + 1;
            }
        }
    }
    curr.ref_count = total_refs > 0 ? (size_t)total_refs : 0;
    if (root_title_copy[0]) curr.root_title = _strdup(root_title_copy);

    int is_diff = (diff && t->has_snap);
    int changed = 1;
    if (is_diff) {
        changed = bw_aria_diff(t->last_snap.lines, t->last_snap.line_count,
                               curr.lines, curr.line_count, out_text);
    } else if (combined.len > 0) {
        if (!bw_buf_append(out_text, combined.data, combined.len)) {
            bw_aria_free(&curr);
            bw_buf_free(&combined);
            free(local_ranges);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
    }
    bw_buf_free(&combined);

    if (out_title && title_cap > 0) {
        if (curr.root_title) snprintf(out_title, title_cap, "%s", curr.root_title);
        else if (!t->closed && !(timeout_ms > 0 && bw_now_ms() >= until)) {
            tab_get_title(s, t, out_title, title_cap, rem_timeout_ms(until, timeout_ms));
        }
    }

    if (t->closed) {
        bw_aria_free(&curr);
        free(local_ranges);
        snprintf(err, err_cap, "Tab was closed");
        return 0;
    }

    // Atomically commit snapshot + ref ranges together
    if (t->has_snap) bw_aria_free(&t->last_snap);
    t->last_snap = curr;
    t->has_snap = 1;
    t->last_snap_interactive = eff_interactive;
    free(t->ref_ranges);
    t->ref_ranges = local_ranges;
    t->ref_range_count = local_range_count;
    t->ref_range_cap = local_range_cap;

    if (out_is_diff) *out_is_diff = is_diff;
    if (out_changed) *out_changed = changed;
    if (out_interactive) *out_interactive = eff_interactive;
    if (out_refs_count) *out_refs_count = (int64_t)t->last_snap.ref_count;
    return 1;
}

static int do_snapshot(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    int diff = bw_json_bool(bw_json_get(params, "diff"), 0);
    const BwJson *iv = bw_json_get(params, "interactive");
    int interactive = (iv && iv->type == BW_J_BOOL) ? (iv->u.b ? 1 : 0) : -1;
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);

    BwBuf text;
    bw_buf_init(&text, 4096);
    int is_diff = 0, changed = 1, eff_inter = 0;
    int64_t refs_cnt = 0;
    char title[2048] = {0};
    if (!tab_capture_snapshot(s, t, diff, interactive, frame_spec, timeout_ms,
                              &text, &is_diff, &changed, &eff_inter, &refs_cnt, title, sizeof(title), err, err_cap)) {
        bw_buf_free(&text);
        tab_unref(t);
        return 0;
    }

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"url\":");
    bw_buf_put_json_cstr(out, t->url);
    bw_buf_puts(out, ",\"title\":");
    bw_buf_put_json_cstr(out, title);
    bw_buf_puts(out, ",\"text\":");
    bw_buf_put_json_str(out, text.data, text.len);
    bw_buf_puts(out, ",\"isDiff\":");
    bw_buf_puts(out, is_diff ? "true" : "false");
    bw_buf_puts(out, ",\"changed\":");
    bw_buf_puts(out, changed ? "true" : "false");
    bw_buf_puts(out, ",\"interactive\":");
    bw_buf_puts(out, eff_inter ? "true" : "false");
    bw_buf_puts(out, ",\"refsCount\":");
    bw_buf_put_i64(out, refs_cnt);
    bw_buf_putc(out, '}');
    bw_buf_free(&text);
    tab_unref(t);
    return 1;
}

static int verify_top_oopif_hit(BwSession *s, BwTab *t, double x, double y,
                                int64_t expected_bnid, const char *expected_fid,
                                const char *verb, int timeout_ms, char *err, size_t err_cap) {
    // 1. Check top-level viewport hit & scroll offset in 1 RTT via __bw_rt_v3.hitAt(x, y):
    //    - Rejects points outside the viewport cleanly.
    //    - Immediately catches non-iframe host overlays (e.g. <div#oo-shield>) without extra CDP calls.
    //    - Provides scrollX/scrollY so DOM.getNodeForLocation receives DOCUMENT (page) coordinates!
    BwFrameTarget mft;
    memset(&mft, 0, sizeof(mft));
    snprintf(mft.session_id, sizeof(mft.session_id), "%s", t->session_id);
    snprintf(mft.frame_id, sizeof(mft.frame_id), "%s", t->frame_id);
    mft.is_main = 1;
    BwBuf hexpr;
    bw_buf_init(&hexpr, 160);
    bw_buf_puts(&hexpr, "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.hitAt(");
    bw_buf_put_f64(&hexpr, x);
    bw_buf_putc(&hexpr, ',');
    bw_buf_put_f64(&hexpr, y);
    bw_buf_puts(&hexpr, "):{__needRt:true}");
    BwJson *hr = frame_rt_eval_ensure(s, t, &mft, hexpr.data, 0, timeout_ms, err, err_cap);
    bw_buf_free(&hexpr);
    if (!hr) return 0;
    const BwJson *val = bw_json_get(bw_json_get(hr, "result"), "value");
    const char *tag = bw_json_str(bw_json_get(val, "tag"), "");
    const char *desc = bw_json_str(bw_json_get(val, "desc"), "unknown element");
    double sx = bw_json_f64(bw_json_get(val, "sx"), 0.0);
    double sy = bw_json_f64(bw_json_get(val, "sy"), 0.0);
    double vw = bw_json_f64(bw_json_get(val, "vw"), 0.0);
    double vh = bw_json_f64(bw_json_get(val, "vh"), 0.0);

    if (vw > 0.0 && vh > 0.0 && (x < 0.0 || y < 0.0 || x >= vw || y >= vh)) {
        snprintf(err, err_cap, "Cannot %s element in cross-origin frame: point (%d, %d) is outside viewport",
                 verb, (int)llround(x), (int)llround(y));
        bw_json_free(hr);
        return 0;
    }
    if (strcmp(tag, "IFRAME") != 0) {
        snprintf(err, err_cap, "Cannot %s element in cross-origin frame: intercepted by %s at (%d, %d)",
                 verb, desc, (int)llround(x), (int)llround(y));
        bw_json_free(hr);
        return 0;
    }
    char desc_copy[256];
    snprintf(desc_copy, sizeof(desc_copy), "%s", desc);
    bw_json_free(hr);

    // 2. Verify the hit <iframe> is THIS exact target iframe (not a different overlapping <iframe>)!
    //    Chromium's DOM.getNodeForLocation expects DOCUMENT (page) coordinates (viewport + scroll).
    //    - For OOPIFs, it returns the owner <iframe>'s backendNodeId (== expected_bnid).
    //    - For in-process cross-origin iframes, it pierces in and returns frameId == expected_fid.
    if (expected_bnid > 0 || (expected_fid && expected_fid[0])) {
        char lp[160];
        snprintf(lp, sizeof(lp), "{\"x\":%lld,\"y\":%lld,\"includeUserAgentShadowDOM\":false,\"ignorePointerEventsNone\":true}",
                 (long long)llround(x + sx), (long long)llround(y + sy));
        char lerr[128] = {0};
        BwJson *lr = bw_cdp_call(&s->cdp, t->session_id, "DOM.getNodeForLocation", lp, timeout_ms, lerr, sizeof(lerr));
        if (lr) {
            int64_t got_bnid = bw_json_i64(bw_json_get(lr, "backendNodeId"), 0);
            const char *got_fid = bw_json_str(bw_json_get(lr, "frameId"), "");
            int matched = (expected_bnid > 0 && got_bnid == expected_bnid) ||
                          (expected_fid && expected_fid[0] && got_fid[0] && strcmp(got_fid, expected_fid) == 0);
            bw_json_free(lr);
            if (matched) return 1;
            snprintf(err, err_cap, "Cannot %s element in cross-origin frame: intercepted by %s at (%d, %d)",
                     verb, desc_copy, (int)llround(x), (int)llround(y));
            return 0;
        }
        snprintf(err, err_cap, "%s", lerr[0] ? lerr : "DOM.getNodeForLocation failed");
        return 0;
    }
    return 1;
}

static int valid_coord_pair(double x, double y, char *err, size_t err_cap) {
    if (!isfinite(x) || !isfinite(y) || fabs(x) > 100000.0 || fabs(y) > 100000.0) {
        snprintf(err, err_cap, "Coordinates out of range (must be finite numbers within [-100000, 100000])");
        return 0;
    }
    return 1;
}

static void build_mouse_ev_json(BwBuf *b, double x, double y, const char *type, int with_btn) {
    bw_buf_puts(b, "{\"x\":");
    bw_buf_put_f64(b, x);
    bw_buf_puts(b, ",\"y\":");
    bw_buf_put_f64(b, y);
    bw_buf_puts(b, ",\"type\":");
    bw_buf_put_json_cstr(b, type);
    if (with_btn) bw_buf_puts(b, ",\"button\":\"left\",\"clickCount\":1");
    bw_buf_putc(b, '}');
}

static int dispatch_mouse_click_xy(BwSession *s, BwTab *t, double x, double y,
                                   int timeout_ms, char *err, size_t err_cap) {
    if (!valid_coord_pair(x, y, err, err_cap)) return 0;
    BwBuf p1, p2, p3;
    bw_buf_init(&p1, 96); bw_buf_init(&p2, 128); bw_buf_init(&p3, 128);
    build_mouse_ev_json(&p1, x, y, "mouseMoved", 0);
    build_mouse_ev_json(&p2, x, y, "mousePressed", 1);
    build_mouse_ev_json(&p3, x, y, "mouseReleased", 1);
    bw_cdp_batch_begin(&s->cdp);
    int64_t id1 = bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p1.data, err, err_cap);
    int64_t id2 = id1 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p2.data, err, err_cap) : 0;
    int64_t id3 = id2 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p3.data, err, err_cap) : 0;
    bw_buf_free(&p1); bw_buf_free(&p2); bw_buf_free(&p3);
    if (!id1 || !id2 || !id3) {
        bw_cdp_batch_abort(&s->cdp);
        if (id1 > 0) bw_cdp_forget_id(&s->cdp, id1);
        if (id2 > 0) bw_cdp_forget_id(&s->cdp, id2);
        if (id3 > 0) bw_cdp_forget_id(&s->cdp, id3);
        return 0;
    }
    if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
        bw_cdp_forget_id(&s->cdp, id1);
        bw_cdp_forget_id(&s->cdp, id2);
        bw_cdp_forget_id(&s->cdp, id3);
        return 0;
    }
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    int64_t mids[3] = { id1, id2, id3 };
    for (int k = 0; k < 3; k++) {
        BwJson *mk = bw_cdp_wait_id(&s->cdp, mids[k], rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!mk) {
            for (int j = k + 1; j < 3; j++) bw_cdp_forget_id(&s->cdp, mids[j]);
            return 0;
        }
        bw_json_free(mk);
    }
    return 1;
}

static int resolve_pointer_coords(BwSession *s, BwTab *t, const BwJson *params,
                                  int is_hover, int timeout_ms,
                                  double *out_x, double *out_y,
                                  char *err, size_t err_cap) {
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    int force = bw_json_bool(bw_json_get(params, "force"), 0);
    int has_t = (target && target[0]);
    int has_x = bw_json_has(params, "x");
    int has_y = bw_json_has(params, "y");
    if (has_x != has_y) {
        snprintf(err, err_cap, "x and y coordinates must both be provided together");
        return 0;
    }
    if (has_t && has_x) {
        snprintf(err, err_cap, "Provide either target or x/y coordinates, not both");
        return 0;
    }
    if (!has_t && !has_x) {
        snprintf(err, err_cap, "Missing target (or x/y coordinates)");
        return 0;
    }
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    if (has_x) {
        const BwJson *jx = bw_json_get(params, "x");
        const BwJson *jy = bw_json_get(params, "y");
        if (!jx || jx->type != BW_J_NUM || !jy || jy->type != BW_J_NUM) {
            snprintf(err, err_cap, "x and y must be numbers");
            return 0;
        }
        double cx = jx->u.n, cy = jy->u.n;
        if (!valid_coord_pair(cx, cy, err, err_cap)) return 0;
        if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return 0;
        if (frame_spec && frame_spec[0]) {
            BwFrameTarget ft;
            if (!resolve_frame_target(s, t, frame_spec, -1, &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) return 0;
            if (!ft.is_main) {
                double ox = 0.0, oy = 0.0;
                if (!frame_offset_to_top(s, t, &ft, 1, rem_timeout_ms(until, timeout_ms), &ox, &oy, NULL, err, err_cap)) return 0;
                cx += ox; cy += oy;
                if (!valid_coord_pair(cx, cy, err, err_cap)) return 0;
            }
        }
        *out_x = cx;
        *out_y = cy;
        return 1;
    }

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(target), &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        return 0;
    }

    const char *prep_args = is_hover ? (force ? "true,true" : "true,false")
                                     : (force ? "false,true" : "false,false");
    const char *state_lbl = force ? "attached" : (is_hover ? "visible" : "enabled");
    const char *verb = is_hover ? "hover" : "click";

    int wait_ms = 12;
    char last_hit_err[512] = {0};
    for (;;) {
        int rem = rem_timeout_ms(until, timeout_ms);
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            if (last_hit_err[0]) snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_lbl, last_hit_err);
            else snprintf(err, err_cap, "Timed out waiting for target to be %s", state_lbl);
            return 0;
        }
        BwJson *r = frame_rt_wait(s, t, &ft, target, "clickPrep", prep_args, 1,
                                  state_lbl, rem, err, err_cap);
        if (!r) {
            if (last_hit_err[0] && timeout_ms > 0 &&
                (bw_now_ms() >= until || strstr(err, "Timed out") != NULL) &&
                !s->cdp.disconnected && !(s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud))) {
                snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_lbl, last_hit_err);
            }
            return 0;
        }
        const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
        double x = bw_json_f64(bw_json_get(val, "x"), 0.0);
        double y = bw_json_f64(bw_json_get(val, "y"), 0.0);
        bw_json_free(r);

        if (!ft.is_cross_origin) {
            if (!valid_coord_pair(x, y, err, err_cap)) return 0;
            *out_x = x; *out_y = y;
            return 1;
        }

        double ox = 0.0, oy = 0.0;
        int64_t top_bnid = 0;
        if (!frame_offset_to_top(s, t, &ft, 1, rem_timeout_ms(until, timeout_ms), &ox, &oy, &top_bnid, err, err_cap)) {
            if (last_hit_err[0] && timeout_ms > 0 &&
                (bw_now_ms() >= until || strstr(err, "Timed out") != NULL) &&
                !s->cdp.disconnected && !(s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud))) {
                snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_lbl, last_hit_err);
            }
            return 0;
        }
        x += ox;
        y += oy;
        if (!valid_coord_pair(x, y, err, err_cap)) return 0;
        if (force) {
            *out_x = x; *out_y = y;
            return 1;
        }
        char hit_err[512] = {0};
        if (verify_top_oopif_hit(s, t, x, y, top_bnid, ft.frame_id, verb, rem_timeout_ms(until, timeout_ms), hit_err, sizeof(hit_err))) {
            *out_x = x; *out_y = y;
            return 1;
        }
        if (hit_err[0] && (!last_hit_err[0] || strstr(hit_err, "intercepted by") != NULL)) {
            snprintf(last_hit_err, sizeof(last_hit_err), "%s", hit_err);
        }
        if (s->cdp.disconnected || (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud))) {
            snprintf(err, err_cap, "%s", hit_err[0] ? hit_err : "Operation cancelled");
            return 0;
        }
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_lbl,
                     last_hit_err[0] ? last_hit_err : hit_err);
            return 0;
        }
        int slp = wait_ms;
        if (timeout_ms > 0) {
            int rem_slp = (int)(until - bw_now_ms());
            if (rem_slp <= 0) {
                snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_lbl,
                         last_hit_err[0] ? last_hit_err : hit_err);
                return 0;
            }
            if (slp > rem_slp) slp = rem_slp;
        }
        bw_sleep_ms(slp);
        if (wait_ms < 25) wait_ms *= 2;
    }
}

static int do_click(BwEngine *e, const BwJson *params, BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    double x = 0.0, y = 0.0;
    if (!resolve_pointer_coords(s, t, params, 0, timeout_ms, &x, &y, err, err_cap)) {
        tab_unref(t);
        return 0;
    }
    int ok = dispatch_mouse_click_xy(s, t, x, y, rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (ok) {
        if (want_snap) ok = write_action_fused_snap(s, t, want_diff, want_inter, until, timeout_ms, out, out_has_result, err, err_cap);
        else write_action_ok_json(s, t, out, out_has_result);
    }
    tab_unref(t);
    return ok;
}

static int do_hover(BwEngine *e, const BwJson *params, BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    double x = 0.0, y = 0.0;
    if (!resolve_pointer_coords(s, t, params, 1, timeout_ms, &x, &y, err, err_cap)) {
        tab_unref(t);
        return 0;
    }
    BwBuf p1;
    bw_buf_init(&p1, 96);
    build_mouse_ev_json(&p1, x, y, "mouseMoved", 0);
    BwJson *m1 = bw_cdp_call(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p1.data,
                             rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&p1);
    if (!m1) { tab_unref(t); return 0; }
    bw_json_free(m1);
    int ok = 1;
    if (want_snap) {
        ok = write_action_fused_snap(s, t, want_diff, want_inter, until, timeout_ms, out, out_has_result, err, err_cap);
    } else {
        write_action_ok_json(s, t, out, out_has_result);
    }
    tab_unref(t);
    return ok;
}

static int do_fill(BwEngine *e, const BwJson *params, BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *value = bw_json_str(bw_json_get(params, "value"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!target || !value) { tab_unref(t); snprintf(err, err_cap, "Missing target or value"); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(target), &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        tab_unref(t);
        return 0;
    }

    BwBuf vj;
    bw_buf_init(&vj, strlen(value) + 16);
    bw_buf_put_json_cstr(&vj, value);
    BwJson *r = frame_rt_wait(s, t, &ft, target, "fillPrep", vj.data, 0, "enabled", rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&vj);
    if (!r) { tab_unref(t); return 0; }
    int direct_set = bw_json_bool(bw_json_get(bw_json_get(bw_json_get(r, "result"), "value"), "directSet"), 0);
    bw_json_free(r);
    int ok = 0;
    if (direct_set) {
        ok = 1;
    } else if (deadline_expired(until, timeout_ms, err, err_cap)) {
        ok = 0;
    } else if (value[0]) {
        BwBuf p;
        bw_buf_init(&p, strlen(value) + 32);
        bw_buf_puts(&p, "{\"text\":");
        bw_buf_put_json_cstr(&p, value);
        bw_buf_putc(&p, '}');
        BwJson *ir = bw_cdp_call(&s->cdp, ft.session_id, "Input.insertText", p.data, rem_timeout_ms(until, timeout_ms), err, err_cap);
        bw_buf_free(&p);
        if (ir) { bw_json_free(ir); ok = 1; }
    } else {
        ok = tab_press_chord_sid(s, t, ft.session_id, "Delete", rem_timeout_ms(until, timeout_ms), err, err_cap);
    }
    if (ok) {
        if (want_snap) ok = write_action_fused_snap(s, t, want_diff, want_inter, until, timeout_ms, out, out_has_result, err, err_cap);
        else write_action_ok_json(s, t, out, out_has_result);
    }
    tab_unref(t);
    return ok;
}

static int do_type(BwEngine *e, const BwJson *params, BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *text = bw_json_str(bw_json_get(params, "text"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!target || !text) { tab_unref(t); snprintf(err, err_cap, "Missing target or text"); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(target), &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        tab_unref(t);
        return 0;
    }

    BwJson *r = frame_rt_wait(s, t, &ft, target, "focusPrep", NULL, 0, "enabled", rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    bw_json_free(r);
    int ok = !deadline_expired(until, timeout_ms, err, err_cap) &&
             tab_type_text_pipelined_sid(s, t, ft.session_id, text, rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (ok) {
        if (want_snap) ok = write_action_fused_snap(s, t, want_diff, want_inter, until, timeout_ms, out, out_has_result, err, err_cap);
        else write_action_ok_json(s, t, out, out_has_result);
    }
    tab_unref(t);
    return ok;
}

static int do_press(BwEngine *e, const BwJson *params, BwBuf *out, int *out_has_result, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *key = bw_json_str(bw_json_get(params, "key"), NULL);
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!key || !key[0]) { tab_unref(t); snprintf(err, err_cap, "Missing key"); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, target ? parse_ref_num(target) : -1, &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        tab_unref(t);
        return 0;
    }

    if (target && target[0]) {
        BwJson *r = frame_rt_wait(s, t, &ft, target, "focusPrep", NULL, 0, "enabled", rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!r) { tab_unref(t); return 0; }
        bw_json_free(r);
    }
    int ok = !deadline_expired(until, timeout_ms, err, err_cap) &&
             tab_press_chord_sid(s, t, ft.session_id, key, rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (ok) {
        if (want_snap) ok = write_action_fused_snap(s, t, want_diff, want_inter, until, timeout_ms, out, out_has_result, err, err_cap);
        else write_action_ok_json(s, t, out, out_has_result);
    }
    tab_unref(t);
    return ok;
}

static int do_select(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *value = bw_json_str(bw_json_get(params, "value"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!target || !value) { tab_unref(t); snprintf(err, err_cap, "Missing target or value"); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(target), &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        tab_unref(t);
        return 0;
    }

    BwBuf vj;
    bw_buf_init(&vj, strlen(value) + 16);
    bw_buf_put_json_cstr(&vj, value);
    BwJson *r = frame_rt_wait(s, t, &ft, target, "selectPrep", vj.data, 0, "enabled", rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&vj);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *sel = bw_json_get(bw_json_get(bw_json_get(r, "result"), "value"), "selected");
    if (!want_snap) {
        bw_json_serialize(sel, out);
        bw_json_free(r);
        tab_unref(t);
        return 1;
    }
    BwBuf sel_buf;
    bw_buf_init(&sel_buf, 64);
    bw_json_serialize(sel, &sel_buf);
    bw_json_free(r);
    if (!sel_buf.data || sel_buf.len == 0) {
        bw_buf_free(&sel_buf);
        tab_unref(t);
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    if (deadline_expired(until, timeout_ms, err, err_cap)) {
        bw_buf_free(&sel_buf);
        tab_unref(t);
        return 0;
    }

    BwBuf stext;
    bw_buf_init(&stext, 4096);
    int is_diff = 0, changed = 1, eff_inter = 0;
    int64_t refs_cnt = 0;
    char title[2048] = {0};
    int ok = tab_capture_snapshot(s, t, want_diff, want_inter, NULL, rem_timeout_ms(until, timeout_ms),
                                  &stext, &is_diff, &changed, &eff_inter, &refs_cnt, title, sizeof(title), err, err_cap);
    if (ok) {
        bw_buf_puts(out, "{\"selected\":");
        bw_buf_append(out, sel_buf.data, sel_buf.len);
        bw_buf_puts(out, ",\"url\":");
        bw_buf_put_json_cstr(out, t->url);
        bw_buf_puts(out, ",\"title\":");
        bw_buf_put_json_cstr(out, title);
        bw_buf_puts(out, ",\"snapshot\":");
        bw_buf_put_json_str(out, stext.data, stext.len);
        bw_buf_puts(out, ",\"snapshotIsDiff\":");
        bw_buf_puts(out, is_diff ? "true" : "false");
        bw_buf_puts(out, ",\"snapshotChanged\":");
        bw_buf_puts(out, changed ? "true" : "false");
        bw_buf_puts(out, ",\"interactive\":");
        bw_buf_puts(out, eff_inter ? "true" : "false");
        bw_buf_puts(out, ",\"refsCount\":");
        bw_buf_put_i64(out, refs_cnt);
        bw_buf_putc(out, '}');
    }
    bw_buf_free(&sel_buf);
    bw_buf_free(&stext);
    tab_unref(t);
    return ok;
}

static int do_text(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!target || !target[0]) target = "body";
    int timeout_ms = opt_timeout_eng(e, params);

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(target), &ft, timeout_ms, err, err_cap)) {
        tab_unref(t);
        return 0;
    }

    BwJson *r = frame_rt_wait(s, t, &ft, target, "textPrep", NULL, 0, "attached", timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *tv = bw_json_get(bw_json_get(bw_json_get(r, "result"), "value"), "text");
    bw_buf_puts(out, "{\"text\":");
    if (tv && tv->type == BW_J_STR) bw_buf_put_json_str(out, tv->u.str.s, tv->u.str.len);
    else bw_buf_puts(out, "\"\"");
    bw_buf_putc(out, '}');
    bw_json_free(r);
    tab_unref(t);
    return 1;
}

static int do_eval(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *expr = bw_json_str(bw_json_get(params, "expression"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!expr) { tab_unref(t); snprintf(err, err_cap, "Missing expression"); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);

    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, -1, &ft, timeout_ms, err, err_cap)) {
        tab_unref(t);
        return 0;
    }
    int64_t eval_cid = 0;
    if (!ft.is_main && !ft.is_oopif) {
        BwFrameCtx *fc = tab_find_frame_ctx(t, ft.frame_id);
        if (fc && fc->main_context_id > 0) eval_cid = fc->main_context_id;
        else {
            // Drain pending Runtime.executionContextCreated events briefly
            for (int tries = 0; tries < 5 && eval_cid == 0; tries++) {
                bw_cdp_poll(&s->cdp, 10);
                fc = tab_find_frame_ctx(t, ft.frame_id);
                if (fc && fc->main_context_id > 0) eval_cid = fc->main_context_id;
            }
            if (eval_cid == 0) {
                tab_unref(t);
                snprintf(err, err_cap, "Frame execution context not ready for frame %s", ft.frame_id);
                return 0;
            }
        }
    }

    // Evaluate STRICTLY ONCE (never re-execute side-effecting expressions!).
    // Primitives return directly in 1 RTT without objectId; objects serialize safely via callFunctionOn.
    BwJson *r = sid_eval_ctx(s, ft.session_id, expr, eval_cid, 1, 0, timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *res = bw_json_get(r, "result");
    const char *oid = bw_json_str(bw_json_get(res, "objectId"), NULL);

    if (!oid || !oid[0]) {
        const BwJson *unser = bw_json_get(res, "unserializableValue");
        const BwJson *val = bw_json_get(res, "value");
        const BwJson *rtype = bw_json_get(res, "type");
        if (unser && unser->type == BW_J_STR) {
            bw_buf_puts(out, "{\"value\":");
            size_t ul = unser->u.str.len;
            if (ul > 1 && unser->u.str.s[ul - 1] == 'n') {
                bw_buf_put_json_str(out, unser->u.str.s, ul - 1);
            } else if (strcmp(unser->u.str.s, "-0") == 0) {
                bw_buf_puts(out, "0");
            } else {
                bw_buf_puts(out, "null");
            }
            bw_buf_putc(out, '}');
        } else if (val) {
            bw_buf_puts(out, "{\"value\":");
            bw_json_serialize(val, out);
            bw_buf_putc(out, '}');
        } else if (rtype && rtype->type == BW_J_STR && strcmp(rtype->u.str.s, "undefined") == 0) {
            bw_buf_puts(out, "{}");
        } else {
            bw_buf_puts(out, "{\"value\":null}");
        }
        bw_json_free(r);
        tab_unref(t);
        return 1;
    }

    char oid_copy[256];
    snprintf(oid_copy, sizeof(oid_copy), "%s", oid);
    bw_json_free(r);

    static const char *SER_FN =
        "function() {"
        "  const ancestors = [];"
        "  const prep = v => (v instanceof Error) ? { name: v.name, message: v.message, stack: v.stack } : v;"
        "  return JSON.stringify(prep(this), function(_, item) {"
        "    if (typeof item === 'bigint') return item.toString();"
        "    if (item instanceof Error) return { name: item.name, message: item.message, stack: item.stack };"
        "    if (!item || typeof item !== 'object') return item;"
        "    while (ancestors.length && ancestors.at(-1) !== this) ancestors.pop();"
        "    if (ancestors.includes(item)) return '[Circular]';"
        "    ancestors.push(item);"
        "    return item;"
        "  });"
        "}";
    BwBuf cp;
    bw_buf_init(&cp, 512);
    bw_buf_puts(&cp, "{\"objectId\":");
    bw_buf_put_json_cstr(&cp, oid_copy);
    bw_buf_puts(&cp, ",\"returnByValue\":true,\"functionDeclaration\":");
    bw_buf_put_json_cstr(&cp, SER_FN);
    bw_buf_putc(&cp, '}');
    BwJson *r3 = bw_cdp_call(&s->cdp, ft.session_id, "Runtime.callFunctionOn", cp.data, timeout_ms, err, err_cap);
    bw_buf_free(&cp);

    // Fire-and-forget releaseObject
    BwBuf rel;
    bw_buf_init(&rel, 300);
    bw_buf_puts(&rel, "{\"objectId\":");
    bw_buf_put_json_cstr(&rel, oid_copy);
    bw_buf_putc(&rel, '}');
    char dummy[64];
    int64_t rid = bw_cdp_send_async(&s->cdp, ft.session_id, "Runtime.releaseObject", rel.data, dummy, sizeof(dummy));
    if (rid > 0) bw_cdp_forget_id(&s->cdp, rid);
    bw_buf_free(&rel);

    if (!r3) { tab_unref(t); return 0; }
    if (check_eval_exception(r3, err, err_cap)) { bw_json_free(r3); tab_unref(t); return 0; }
    const BwJson *jv = bw_json_get(bw_json_get(r3, "result"), "value");
    if (jv && jv->type == BW_J_STR && jv->u.str.len > 0) {
        bw_buf_puts(out, "{\"value\":");
        bw_buf_append(out, jv->u.str.s, jv->u.str.len);
        bw_buf_putc(out, '}');
    } else {
        bw_buf_puts(out, "{}");
    }
    bw_json_free(r3);
    tab_unref(t);
    return 1;
}

static int do_screenshot(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    const char *path = bw_json_str(bw_json_get(params, "path"), NULL);
    int full_page = bw_json_bool(bw_json_get(params, "fullPage"), 0);
    int annotate = bw_json_bool(bw_json_get(params, "annotate"), 0);
    int64_t annotated_refs = 0;

    BwFrameTarget mft;
    memset(&mft, 0, sizeof(mft));
    snprintf(mft.session_id, sizeof(mft.session_id), "%s", t->session_id);
    snprintf(mft.frame_id, sizeof(mft.frame_id), "%s", t->frame_id);
    mft.is_main = 1;
    if (annotate) {
        const char *ann_expr = full_page
            ? "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.annotate(true,true):{__needRt:true}"
            : "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.annotate(true,false):{__needRt:true}";
        BwJson *ar = frame_rt_eval_ensure(s, t, &mft, ann_expr, 0, timeout_ms, err, err_cap);
        if (!ar) { tab_unref(t); return 0; }
        annotated_refs = bw_json_i64(bw_json_get(bw_json_get(bw_json_get(ar, "result"), "value"), "count"), 0);
        bw_json_free(ar);
    }

    BwBuf sp;
    bw_buf_init(&sp, 256);
    bw_buf_puts(&sp, "{\"format\":\"png\"");
    if (full_page) {
        BwJson *lm = bw_cdp_call(&s->cdp, t->session_id, "Page.getLayoutMetrics", "{}", timeout_ms, err, err_cap);
        if (!lm) {
            if (annotate && !t->closed && !s->cdp.disconnected) {
                // Fire-and-forget cleanup (bypasses cancel_cb so overlay is never orphaned!)
                BwBuf cp; bw_buf_init(&cp, 192);
                bw_buf_puts(&cp, "{\"expression\":\"globalThis.__bw_rt_v3&&globalThis.__bw_rt_v3.annotate(false,false)\"");
                if (t->rt_context_id > 0 && !s->cdp.is_blood) { bw_buf_puts(&cp, ",\"contextId\":"); bw_buf_put_i64(&cp, t->rt_context_id); }
                bw_buf_putc(&cp, '}');
                char dummy[64];
                int64_t cid = bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.evaluate", cp.data, dummy, sizeof(dummy));
                if (cid > 0) bw_cdp_forget_id(&s->cdp, cid);
                bw_buf_free(&cp);
            }
            bw_buf_free(&sp); tab_unref(t); return 0;
        }
        const BwJson *cs = bw_json_get(lm, "cssContentSize");
        if (!cs) cs = bw_json_get(lm, "contentSize");
        double w = bw_json_f64(bw_json_get(cs, "width"), 1280.0);
        double h = bw_json_f64(bw_json_get(cs, "height"), 720.0);
        bw_json_free(lm);
        bw_buf_puts(&sp, ",\"clip\":{\"x\":0,\"y\":0,\"width\":");
        bw_buf_put_f64(&sp, w);
        bw_buf_puts(&sp, ",\"height\":");
        bw_buf_put_f64(&sp, h);
        bw_buf_puts(&sp, ",\"scale\":1},\"captureBeyondViewport\":true");
    }
    bw_buf_putc(&sp, '}');
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.captureScreenshot", sp.data, timeout_ms, err, err_cap);
    bw_buf_free(&sp);
    if (annotate && !t->closed && !s->cdp.disconnected) {
        if (r) {
            char cerr[128];
            BwJson *cr = frame_rt_eval_ensure(s, t, &mft, "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.annotate(false,false):{}", 0, 2000, cerr, sizeof(cerr));
            if (cr) bw_json_free(cr);
        } else {
            // Fire-and-forget cleanup when capture failed or was cancelled so overlay is never orphaned
            BwBuf cp; bw_buf_init(&cp, 192);
            bw_buf_puts(&cp, "{\"expression\":\"globalThis.__bw_rt_v3&&globalThis.__bw_rt_v3.annotate(false,false)\"");
            if (t->rt_context_id > 0 && !s->cdp.is_blood) { bw_buf_puts(&cp, ",\"contextId\":"); bw_buf_put_i64(&cp, t->rt_context_id); }
            bw_buf_putc(&cp, '}');
            char dummy[64];
            int64_t cid = bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.evaluate", cp.data, dummy, sizeof(dummy));
            if (cid > 0) bw_cdp_forget_id(&s->cdp, cid);
            bw_buf_free(&cp);
        }
    }
    if (!r) { tab_unref(t); return 0; }

    const BwJson *dv = bw_json_get(r, "data");
    if (!dv || dv->type != BW_J_STR) {
        bw_json_free(r);
        tab_unref(t);
        snprintf(err, err_cap, "Page.captureScreenshot returned no image data");
        return 0;
    }

    if (path && path[0]) {
        // Ensure parent directory exists
        char pdir[4096];
        snprintf(pdir, sizeof(pdir), "%s", path);
        char *sep = strrchr(pdir, '/');
        char *sep2 = strrchr(pdir, '\\');
        if (sep2 && (!sep || sep2 > sep)) sep = sep2;
        if (sep) { *sep = '\0'; bw_mkdir_p(pdir); }

        size_t png_len = 0;
        uint8_t *png = bw_base64_decode(dv->u.str.s, dv->u.str.len, &png_len);
        bw_json_free(r);
        tab_unref(t);
        if (!png) { snprintf(err, err_cap, "Failed to decode PNG data"); return 0; }
        FILE *f = fopen(path, "wb");
        if (!f) {
            free(png);
            snprintf(err, err_cap, "Failed to open screenshot output path: %s", path);
            return 0;
        }
        int wok = (fwrite(png, 1, png_len, f) == png_len);
        fclose(f);
        free(png);
        if (!wok) { snprintf(err, err_cap, "Failed to write screenshot file"); return 0; }

        bw_buf_puts(out, "{\"path\":");
        bw_buf_put_json_cstr(out, path);
        if (annotate) {
            bw_buf_puts(out, ",\"annotatedRefs\":");
            bw_buf_put_i64(out, annotated_refs);
        }
        bw_buf_putc(out, '}');
        return 1;
    }

    bw_buf_puts(out, "{\"base64\":");
    bw_buf_put_json_str(out, dv->u.str.s, dv->u.str.len);
    if (annotate) {
        bw_buf_puts(out, ",\"annotatedRefs\":");
        bw_buf_put_i64(out, annotated_refs);
    }
    bw_buf_putc(out, '}');
    bw_json_free(r);
    tab_unref(t);
    return 1;
}

static int do_history_nav(BwEngine *e, const BwJson *params, int offset, BwBuf *out, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) { tab_unref(t); return 0; }

    BwJson *h = bw_cdp_call(&s->cdp, t->session_id, "Page.getNavigationHistory", "{}", rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!h) { tab_unref(t); return 0; }
    int cur = (int)bw_json_i64(bw_json_get(h, "currentIndex"), 0);
    const BwJson *entries = bw_json_get(h, "entries");
    int want = cur + offset;
    int64_t entry_id = -1;
    if (entries && entries->type == BW_J_ARR && want >= 0 && (size_t)want < entries->u.arr.len) {
        entry_id = bw_json_i64(bw_json_get(entries->u.arr.items[want], "id"), -1);
    }
    bw_json_free(h);

    if (entry_id >= 0) {
        nav_reset(s, t->frame_id, "load");
        s->nav_any_match = 1;
        char p[64];
        snprintf(p, sizeof(p), "{\"entryId\":%lld}", (long long)entry_id);
        BwJson *nr = bw_cdp_call(&s->cdp, t->session_id, "Page.navigateToHistoryEntry", p, rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!nr) { s->nav_waiting = 0; tab_unref(t); return 0; }
        bw_json_free(nr);
        if (!nav_wait_loop(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) { tab_unref(t); return 0; }
    }
    int ok = write_page_info_with_fused_snap(s, t, want_snap, want_diff, want_inter, until, timeout_ms, out, err, err_cap);
    tab_unref(t);
    return ok;
}

static int do_reload(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    int want_snap = 0, want_diff = 0, want_inter = 0;
    if (!parse_fused_snap_opt(params, &want_snap, &want_diff, &want_inter, err, err_cap)) return 0;
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    const char *wait_u = bw_json_str(bw_json_get(params, "waitUntil"), "load");
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) { tab_unref(t); return 0; }

    nav_reset(s, t->frame_id, wait_u);
    s->nav_any_match = 1;
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.reload", "{}", rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r) { s->nav_waiting = 0; tab_unref(t); return 0; }
    bw_json_free(r);
    if (!nav_wait_loop(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) { tab_unref(t); return 0; }
    int ok = write_page_info_with_fused_snap(s, t, want_snap, want_diff, want_inter, until, timeout_ms, out, err, err_cap);
    tab_unref(t);
    return ok;
}

static int do_tabs(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwSession *s = engine_find(e, opt_session(params));
    if (!s || s->cdp.disconnected) { snprintf(err, err_cap, "No open session: %s", opt_session(params)); return 0; }
    // Drain any pending Target.targetCreated / Target.targetInfoChanged events (e.g. window.open popups)
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}
    // Also refresh from Target.getTargets so unattached popup tabs always have current URL & title!
    char dummy[128];
    BwJson *gt = bw_cdp_call(&s->cdp, NULL, "Target.getTargets", "{}", 5000, dummy, sizeof(dummy));
    if (gt) {
        const BwJson *infos = bw_json_get(gt, "targetInfos");
        if (infos && infos->type == BW_J_ARR) {
            for (size_t k = 0; k < infos->u.arr.len; k++) {
                const BwJson *ti = infos->u.arr.items[k];
                if (strcmp(bw_json_str(bw_json_get(ti, "type"), ""), "page") != 0) continue;
                const char *tid = bw_json_str(bw_json_get(ti, "targetId"), "");
                const char *bcid = bw_json_str(bw_json_get(ti, "browserContextId"), "");
                if (!tid[0] || session_is_target_closed(s, tid) ||
                    (s->has_browser_ctx && strcmp(bcid, s->browser_ctx_id) != 0)) continue;
                BwTab *tab = session_add_tab(s, tid);
                if (tab) {
                    const char *tu = bw_json_str(bw_json_get(ti, "url"), "");
                    const char *tt = bw_json_str(bw_json_get(ti, "title"), "");
                    if (tu[0] && !tab->attached) snprintf(tab->url, sizeof(tab->url), "%s", tu);
                    if (tt[0]) snprintf(tab->title, sizeof(tab->title), "%s", tt);
                }
            }
        }
        bw_json_free(gt);
    }

    // Snapshot & refcount tabs BEFORE calling tab_get_title so Target.targetDestroyed cannot UAF!
    size_t snap_n = s->tab_count;
    BwTab **snap = snap_n ? (BwTab **)malloc(snap_n * sizeof(BwTab *)) : NULL;
    if (snap_n && !snap) { snprintf(err, err_cap, "Out of memory"); return 0; }
    for (size_t i = 0; i < snap_n; i++) {
        snap[i] = s->tabs[i];
        tab_ref(snap[i]);
    }

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"tabs\":[");
    size_t emitted = 0;
    for (size_t i = 0; i < snap_n; i++) {
        BwTab *t = snap[i];
        if (t->closed) continue;
        char title[2048] = {0};
        if (t->attached) tab_get_title(s, t, title, sizeof(title), 5000);
        else snprintf(title, sizeof(title), "%s", t->title);
        if (t->closed) continue;
        BwTab *active = session_active_tab(s);
        if (emitted > 0) bw_buf_putc(out, ',');
        bw_buf_puts(out, "{\"url\":");
        bw_buf_put_json_cstr(out, t->url);
        bw_buf_puts(out, ",\"title\":");
        bw_buf_put_json_cstr(out, title);
        bw_buf_puts(out, ",\"tabIndex\":");
        bw_buf_put_i64(out, (int64_t)emitted);
        bw_buf_puts(out, ",\"active\":");
        bw_buf_puts(out, (t == active) ? "true}" : "false}");
        emitted++;
    }
    bw_buf_puts(out, "]}");
    for (size_t i = 0; i < snap_n; i++) tab_unref(snap[i]);
    free(snap);
    return 1;
}

static int do_new_tab(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwSession *s = engine_find(e, opt_session(params));
    if (!s || s->cdp.disconnected) { snprintf(err, err_cap, "No open session: %s", opt_session(params)); return 0; }
    int timeout_ms = opt_timeout_eng(e, params);
    const char *url = bw_json_str(bw_json_get(params, "url"), NULL);

    BwTab *t = session_create_tab(s, "about:blank", timeout_ms, err, err_cap);
    if (!t) return 0;
    s->active_tab = t;
    tab_ref(t);
    int ok = 1;
    if (url && url[0]) ok = tab_goto(s, t, url, "load", timeout_ms, err, err_cap);
    else ok = tab_ensure_attached(s, t, timeout_ms, err, err_cap);
    if (ok && !t->closed) write_page_info_json(s, t, NULL, out, timeout_ms);
    else if (t->closed) { ok = 0; if (!err[0]) snprintf(err, err_cap, "Tab was closed"); }
    tab_unref(t);
    return ok;
}

static int do_switch_tab(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwSession *s = engine_find(e, opt_session(params));
    if (!s || s->cdp.disconnected) { snprintf(err, err_cap, "No open session: %s", opt_session(params)); return 0; }
    int idx = (int)bw_json_i64(bw_json_get(params, "index"), -1);
    if (idx < 0 || (size_t)idx >= s->tab_count) {
        snprintf(err, err_cap, "No tab at index: %d", idx);
        return 0;
    }
    BwTab *t = s->tabs[idx];
    tab_ref(t);
    int timeout_ms = opt_timeout_eng(e, params);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap) || t->closed) {
        if (!err[0]) snprintf(err, err_cap, "Tab was closed");
        tab_unref(t);
        return 0;
    }
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.bringToFront", "{}", timeout_ms, err, err_cap);
    if (!r || t->closed) {
        if (r) bw_json_free(r);
        if (!err[0]) snprintf(err, err_cap, "Tab was closed");
        tab_unref(t);
        return 0;
    }
    bw_json_free(r);
    s->active_tab = t;
    write_page_info_json(s, t, NULL, out, timeout_ms);
    tab_unref(t);
    return 1;
}

static int do_close_tab(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwSession *s = engine_find(e, opt_session(params));
    if (!s || s->cdp.disconnected) { snprintf(err, err_cap, "No open session: %s", opt_session(params)); return 0; }
    int idx = bw_json_has(params, "index")
        ? (int)bw_json_i64(bw_json_get(params, "index"), -1)
        : session_tab_index(s, session_active_tab(s));
    if (idx < 0 || (size_t)idx >= s->tab_count) {
        snprintf(err, err_cap, "No tab at index: %d", idx);
        return 0;
    }
    BwTab *t = s->tabs[idx];
    char tid[128];
    snprintf(tid, sizeof(tid), "%s", t->target_id);
    session_mark_target_closed(s, tid);
    BwBuf p;
    bw_buf_init(&p, 160);
    bw_buf_puts(&p, "{\"targetId\":");
    bw_buf_put_json_cstr(&p, tid);
    bw_buf_putc(&p, '}');
    BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.closeTarget", p.data, 10000, err, err_cap);
    bw_buf_free(&p);
    if (r) bw_json_free(r);
    session_remove_tab(s, tid);
    // Drain any immediate Target.targetDestroyed notification cleanly
    while (bw_cdp_poll(&s->cdp, 2) > 0) {}

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"tabIndex\":");
    bw_buf_put_i64(out, idx);
    bw_buf_putc(out, '}');
    return 1;
}

static int do_wait(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const BwJson *tv = bw_json_get(params, "target");
    if (!tv) { tab_unref(t); snprintf(err, err_cap, "Missing target"); return 0; }
    int has_explicit_to = bw_json_has(params, "timeout");
    int timeout_ms = opt_timeout_eng(e, params);

    int is_ms = 0;
    int64_t ms = 0;
    if (tv->type == BW_J_NUM) {
        is_ms = 1;
        ms = bw_json_i64(tv, -1);
    } else if (tv->type == BW_J_STR && tv->u.str.len > 0) {
        int all_dig = 1;
        for (size_t i = 0; i < tv->u.str.len; i++) {
            if (!isdigit((unsigned char)tv->u.str.s[i])) { all_dig = 0; break; }
        }
        if (all_dig) { is_ms = 1; ms = strtoll(tv->u.str.s, NULL, 10); }
    }

    if (is_ms) {
        if (ms < 0) { tab_unref(t); snprintf(err, err_cap, "Timeout must be non-negative"); return 0; }
        double start = bw_now_ms();
        double target_until = start + (double)ms;
        double limit_until = (has_explicit_to && timeout_ms > 0) ? (start + (double)timeout_ms) : 0.0;
        while (bw_now_ms() < target_until) {
            if (e->cancel_cb && e->cancel_cb(e->cancel_ud, s->name)) {
                tab_unref(t);
                snprintf(err, err_cap, "Operation cancelled");
                return 0;
            }
            if (limit_until > 0.0 && bw_now_ms() >= limit_until) {
                tab_unref(t);
                snprintf(err, err_cap, "Timed out after %dms", timeout_ms);
                return 0;
            }
            double rem = target_until - bw_now_ms();
            if (limit_until > 0.0 && (limit_until - bw_now_ms()) < rem) rem = limit_until - bw_now_ms();
            int sl = (rem > 25.0) ? 25 : (int)rem + 1;
            if (sl < 1) sl = 1;
            bw_cdp_poll(&s->cdp, sl);
            if (s->cdp.disconnected) { tab_unref(t); snprintf(err, err_cap, "Browser disconnected"); return 0; }
        }
        tab_unref(t);
        return 1;
    }

    const char *sel = bw_json_str(tv, NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    if (!sel || !sel[0]) { tab_unref(t); snprintf(err, err_cap, "Invalid wait target"); return 0; }
    BwFrameTarget ft;
    if (!resolve_frame_target(s, t, frame_spec, parse_ref_num(sel), &ft, timeout_ms, err, err_cap)) {
        tab_unref(t);
        return 0;
    }
    BwJson *r = frame_rt_wait(s, t, &ft, sel, "waitPrep", "__CHUNK__", 1, "visible", timeout_ms, err, err_cap);
    tab_unref(t);
    if (!r) return 0;
    bw_json_free(r);
    return 1;
}

static int do_status(BwEngine *e, const BwJson *params, BwBuf *out) {
    const char *sname = opt_session(params);
    BwSession *s = engine_find(e, sname);
    if (s && s->cdp.disconnected) { engine_retire(e, sname); s = NULL; }
    BwTab *t = s ? session_active_tab(s) : NULL;
    if (t) tab_ref(t);
    char title[2048] = {0};
    if (t && t->attached) tab_get_title(s, t, title, sizeof(title), 5000);
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, sname);
    bw_buf_puts(out, ",\"open\":");
    bw_buf_puts(out, s ? "true" : "false");
    bw_buf_puts(out, ",\"tabs\":");
    bw_buf_put_i64(out, s ? (int64_t)s->tab_count : 0);
    if (t && !t->closed) {
        bw_buf_puts(out, ",\"url\":");
        bw_buf_put_json_cstr(out, t->url);
        bw_buf_puts(out, ",\"title\":");
        bw_buf_put_json_cstr(out, title);
        bw_buf_puts(out, ",\"tabIndex\":");
        bw_buf_put_i64(out, session_tab_index(s, t));
    } else {
        bw_buf_puts(out, ",\"url\":null,\"title\":null,\"tabIndex\":null");
    }
    bw_buf_putc(out, '}');
    if (t) tab_unref(t);
    return 1;
}

static int do_list_sessions(BwEngine *e, BwBuf *out) {
    bw_buf_putc(out, '[');
    int first = 1;
    for (size_t i = 0; i < e->count; i++) {
        if (e->sessions[i]->cdp.disconnected) continue;
        if (!first) bw_buf_putc(out, ',');
        first = 0;
        bw_buf_put_json_cstr(out, e->sessions[i]->name);
    }
    bw_buf_putc(out, ']');
    return 1;
}

static int do_console(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}

    const char *level = bw_json_str(bw_json_get(params, "level"), "all");
    int clear = bw_json_bool(bw_json_get(params, "clear"), 0);
    int64_t limit = bw_json_i64(bw_json_get(params, "limit"), 100);
    if (limit < 1) limit = 1;
    if (limit > BW_CONSOLE_RING_CAP) limit = BW_CONSOLE_RING_CAP;

    size_t match_idx[BW_CONSOLE_RING_CAP];
    size_t mcount = 0;
    if (t->console_ring && t->console_count > 0) {
        size_t start = (t->console_count == BW_CONSOLE_RING_CAP) ? t->console_head : 0;
        for (size_t i = 0; i < t->console_count; i++) {
            size_t idx = (start + i) % BW_CONSOLE_RING_CAP;
            const BwConsoleEntry *ce = &t->console_ring[idx];
            if (strcmp(level, "all") == 0 || strcmp(level, ce->level) == 0 ||
                (strcmp(level, "warn") == 0 && strcmp(ce->level, "warning") == 0)) {
                match_idx[mcount++] = idx;
            }
        }
    }
    size_t emit_from = (mcount > (size_t)limit) ? (mcount - (size_t)limit) : 0;
    size_t emitted = mcount - emit_from;

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"count\":");
    bw_buf_put_i64(out, (int64_t)emitted);
    bw_buf_puts(out, ",\"messages\":[");
    for (size_t i = emit_from; i < mcount; i++) {
        const BwConsoleEntry *ce = &t->console_ring[match_idx[i]];
        if (i > emit_from) bw_buf_putc(out, ',');
        bw_buf_puts(out, "{\"level\":");
        bw_buf_put_json_cstr(out, ce->level);
        bw_buf_puts(out, ",\"text\":");
        bw_buf_put_json_cstr(out, ce->text);
        bw_buf_puts(out, ",\"timestamp\":");
        bw_buf_put_f64(out, ce->ts);
        bw_buf_putc(out, '}');
    }
    bw_buf_puts(out, "]}");

    if (clear) {
        t->console_head = 0;
        t->console_count = 0;
    }
    tab_unref(t);
    return 1;
}

static int do_network(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}

    const char *filter = bw_json_str(bw_json_get(params, "filter"), "all");
    int clear = bw_json_bool(bw_json_get(params, "clear"), 0);
    int64_t limit = bw_json_i64(bw_json_get(params, "limit"), 100);
    if (limit < 1) limit = 1;
    if (limit > BW_NET_RING_CAP) limit = BW_NET_RING_CAP;

    size_t match_idx[BW_NET_RING_CAP];
    size_t mcount = 0;
    if (t->net_ring && t->net_count > 0) {
        size_t start = (t->net_count == BW_NET_RING_CAP) ? t->net_head : 0;
        for (size_t i = 0; i < t->net_count; i++) {
            size_t idx = (start + i) % BW_NET_RING_CAP;
            const BwNetEntry *ne = &t->net_ring[idx];
            int keep = 0;
            if (strcmp(filter, "all") == 0) keep = 1;
            else if (strcmp(filter, "errors") == 0) keep = (ne->failed || ne->status >= 400);
            else if (strcmp(filter, "4xx") == 0) keep = (ne->status >= 400 && ne->status < 500);
            else if (strcmp(filter, "5xx") == 0) keep = (ne->status >= 500);
            else if (strcmp(filter, "failed") == 0) keep = (ne->failed != 0);
            if (keep) match_idx[mcount++] = idx;
        }
    }
    size_t emit_from = (mcount > (size_t)limit) ? (mcount - (size_t)limit) : 0;
    size_t emitted = mcount - emit_from;

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"count\":");
    bw_buf_put_i64(out, (int64_t)emitted);
    bw_buf_puts(out, ",\"requests\":[");
    for (size_t i = emit_from; i < mcount; i++) {
        const BwNetEntry *ne = &t->net_ring[match_idx[i]];
        if (i > emit_from) bw_buf_putc(out, ',');
        bw_buf_puts(out, "{\"method\":");
        bw_buf_put_json_cstr(out, ne->method);
        bw_buf_puts(out, ",\"url\":");
        bw_buf_put_json_cstr(out, ne->url);
        bw_buf_puts(out, ",\"resourceType\":");
        bw_buf_put_json_cstr(out, ne->resource_type);
        bw_buf_puts(out, ",\"status\":");
        bw_buf_put_i64(out, ne->status);
        bw_buf_puts(out, ",\"statusText\":");
        bw_buf_put_json_cstr(out, ne->status_text);
        bw_buf_puts(out, ",\"mimeType\":");
        bw_buf_put_json_cstr(out, ne->mime_type);
        bw_buf_puts(out, ",\"failed\":");
        bw_buf_puts(out, ne->failed ? "true" : "false");
        if (ne->error_text[0]) {
            bw_buf_puts(out, ",\"errorText\":");
            bw_buf_put_json_cstr(out, ne->error_text);
        }
        bw_buf_puts(out, ",\"timestamp\":");
        bw_buf_put_f64(out, ne->ts);
        bw_buf_putc(out, '}');
    }
    bw_buf_puts(out, "]}");

    if (clear) {
        t->net_head = 0;
        t->net_count = 0;
    }
    tab_unref(t);
    return 1;
}

static void write_routes_json(const BwSession *s, BwBuf *out, int added_id) {
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    if (added_id > 0) {
        bw_buf_puts(out, ",\"id\":");
        bw_buf_put_i64(out, added_id);
    }
    bw_buf_puts(out, ",\"count\":");
    bw_buf_put_i64(out, (int64_t)s->route_count);
    bw_buf_puts(out, ",\"blockAssets\":");
    bw_buf_puts(out, s->block_assets ? "true" : "false");
    bw_buf_puts(out, ",\"routes\":[");
    for (size_t i = 0; i < s->route_count; i++) {
        const BwRouteRule *rr = &s->routes[i];
        if (i > 0) bw_buf_putc(out, ',');
        bw_buf_puts(out, "{\"id\":");
        bw_buf_put_i64(out, rr->id);
        bw_buf_puts(out, ",\"urlPattern\":");
        bw_buf_put_json_cstr(out, rr->url_pattern);
        bw_buf_puts(out, ",\"mode\":");
        bw_buf_put_json_cstr(out, rr->is_fulfill ? "fulfill" : "abort");
        if (rr->resource_type[0]) {
            bw_buf_puts(out, ",\"resourceType\":");
            bw_buf_put_json_cstr(out, rr->resource_type);
        }
        if (rr->is_fulfill) {
            bw_buf_puts(out, ",\"status\":");
            bw_buf_put_i64(out, rr->status);
            bw_buf_puts(out, ",\"contentType\":");
            bw_buf_put_json_cstr(out, rr->content_type);
        }
        bw_buf_putc(out, '}');
    }
    bw_buf_puts(out, "]}");
}

static int do_route(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    const BwJson *jpat = bw_json_get(params, "urlPattern");
    const char *pat = (jpat && jpat->type == BW_J_STR) ? jpat->u.str.s : NULL;
    size_t pat_len = (jpat && jpat->type == BW_J_STR) ? jpat->u.str.len : 0;
    if (pat && bw_str_has_ctrl(pat, pat_len)) {
        tab_unref(t);
        snprintf(err, err_cap, "Invalid urlPattern: control characters are not allowed");
        return 0;
    }
    const BwJson *jrtype = bw_json_get(params, "resourceType");
    const char *rtype = (jrtype && jrtype->type == BW_J_STR) ? jrtype->u.str.s : "";
    size_t rtype_len = (jrtype && jrtype->type == BW_J_STR) ? jrtype->u.str.len : 0;
    if (rtype_len > 0 && bw_str_has_ctrl(rtype, rtype_len)) {
        tab_unref(t);
        snprintf(err, err_cap, "Invalid resourceType: control characters are not allowed");
        return 0;
    }
    const BwJson *jctype = bw_json_get(params, "contentType");
    const char *ctype = (jctype && jctype->type == BW_J_STR) ? jctype->u.str.s : "text/plain; charset=utf-8";
    size_t ctype_len = (jctype && jctype->type == BW_J_STR) ? jctype->u.str.len : strlen(ctype);
    if (bw_str_has_ctrl(ctype, ctype_len)) {
        tab_unref(t);
        snprintf(err, err_cap, "Invalid contentType: CR/LF and control characters are not allowed");
        return 0;
    }

    const char *action = bw_json_str(bw_json_get(params, "action"), (pat && pat[0]) ? "add" : "list");
    int has_blk = bw_json_has(params, "blockAssets");
    int new_blk = has_blk ? bw_json_bool(bw_json_get(params, "blockAssets"), 0) : s->block_assets;
    int prev_blk = s->block_assets;

    int added_id = 0;
    if (strcmp(action, "add") == 0) {
        if (!pat || !pat[0]) {
            tab_unref(t);
            snprintf(err, err_cap, "route add requires urlPattern");
            return 0;
        }
        if (s->route_count >= BW_MAX_ROUTES) {
            tab_unref(t);
            snprintf(err, err_cap, "Maximum of %d active routes reached", BW_MAX_ROUTES);
            return 0;
        }
        int has_mode = bw_json_has(params, "mode");
        int has_body = bw_json_has(params, "body");
        int has_status = bw_json_has(params, "status");
        int has_ctype = bw_json_has(params, "contentType");
        const char *mode = bw_json_str(bw_json_get(params, "mode"),
                                       (has_body || has_status || has_ctype) ? "fulfill" : "abort");
        int is_fulfill = (strcmp(mode, "fulfill") == 0);
        if (!is_fulfill && strcmp(mode, "abort") != 0) {
            tab_unref(t);
            snprintf(err, err_cap, "Invalid route mode: use 'abort' or 'fulfill'");
            return 0;
        }
        if (!is_fulfill && has_mode && (has_body || has_status || has_ctype)) {
            tab_unref(t);
            snprintf(err, err_cap, "body, status, and contentType are only valid when mode is 'fulfill'");
            return 0;
        }
        int status = (int)bw_json_i64(bw_json_get(params, "status"), 200);
        if (status < 100 || status > 599) {
            tab_unref(t);
            snprintf(err, err_cap, "Invalid route status: must be 100..599");
            return 0;
        }
        const BwJson *jbody = bw_json_get(params, "body");
        const char *body_s = (jbody && jbody->type == BW_J_STR) ? jbody->u.str.s : "";
        size_t body_l = (jbody && jbody->type == BW_J_STR) ? jbody->u.str.len : 0;
        if (body_l > 524288) {
            tab_unref(t);
            snprintf(err, err_cap, "Route fulfill body exceeds 512 KiB limit");
            return 0;
        }
        char *body_copy = NULL;
        if (is_fulfill && body_l > 0) {
            body_copy = (char *)malloc(body_l + 1);
            if (!body_copy) { tab_unref(t); snprintf(err, err_cap, "Out of memory"); return 0; }
            memcpy(body_copy, body_s, body_l);
            body_copy[body_l] = '\0';
        }
        // Commit transactionally; roll back on CDP sync failure
        BwRouteRule *rr = &s->routes[s->route_count];
        memset(rr, 0, sizeof(*rr));
        rr->id = ++s->next_route_id;
        snprintf(rr->url_pattern, sizeof(rr->url_pattern), "%s", pat);
        snprintf(rr->resource_type, sizeof(rr->resource_type), "%s", rtype);
        rr->is_fulfill = is_fulfill;
        rr->status = status;
        snprintf(rr->content_type, sizeof(rr->content_type), "%s", ctype);
        rr->body = body_copy;
        rr->body_len = is_fulfill ? body_l : 0;
        s->route_count++;
        s->block_assets = new_blk;
        added_id = rr->id;
        if (!session_sync_routes_all_tabs(s, timeout_ms, err, err_cap)) {
            s->route_count--;
            free(rr->body);
            memset(rr, 0, sizeof(*rr));
            s->block_assets = prev_blk;
            tab_unref(t);
            return 0;
        }
    } else if (strcmp(action, "remove") == 0) {
        int rem_id = (int)bw_json_i64(bw_json_get(params, "id"), 0);
        if (rem_id <= 0 && (!pat || !pat[0])) {
            tab_unref(t);
            snprintf(err, err_cap, "route remove requires id >= 1 or urlPattern");
            return 0;
        }
        BwRouteRule backup[BW_MAX_ROUTES];
        size_t backup_count = s->route_count;
        memcpy(backup, s->routes, backup_count * sizeof(BwRouteRule));
        BwRouteRule removed[BW_MAX_ROUTES];
        size_t rem_count = 0;
        size_t dst = 0;
        for (size_t i = 0; i < s->route_count; i++) {
            int match = (rem_id > 0 && s->routes[i].id == rem_id) ||
                        (pat && pat[0] && strcmp(s->routes[i].url_pattern, pat) == 0);
            if (match) removed[rem_count++] = s->routes[i];
            else s->routes[dst++] = s->routes[i];
        }
        s->route_count = dst;
        s->block_assets = new_blk;
        if (!session_sync_routes_all_tabs(s, timeout_ms, err, err_cap)) {
            memcpy(s->routes, backup, backup_count * sizeof(BwRouteRule));
            s->route_count = backup_count;
            s->block_assets = prev_blk;
            tab_unref(t);
            return 0;
        }
        for (size_t i = 0; i < rem_count; i++) free(removed[i].body);
    } else if (strcmp(action, "clear") == 0) {
        BwRouteRule backup[BW_MAX_ROUTES];
        size_t backup_count = s->route_count;
        memcpy(backup, s->routes, backup_count * sizeof(BwRouteRule));
        s->route_count = 0;
        s->block_assets = has_blk ? new_blk : 0;
        if (!session_sync_routes_all_tabs(s, timeout_ms, err, err_cap)) {
            memcpy(s->routes, backup, backup_count * sizeof(BwRouteRule));
            s->route_count = backup_count;
            s->block_assets = prev_blk;
            tab_unref(t);
            return 0;
        }
        for (size_t i = 0; i < backup_count; i++) free(backup[i].body);
    } else if (strcmp(action, "list") == 0) {
        if (has_blk && new_blk != prev_blk) {
            s->block_assets = new_blk;
            if (!session_sync_routes_all_tabs(s, timeout_ms, err, err_cap)) {
                s->block_assets = prev_blk;
                tab_unref(t);
                return 0;
            }
        }
    } else {
        tab_unref(t);
        snprintf(err, err_cap, "Invalid route action: use add, remove, clear, or list");
        return 0;
    }

    write_routes_json(s, out, added_id);
    tab_unref(t);
    return 1;
}

static int do_dialog(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }
    while (bw_cdp_poll(&s->cdp, 0) > 0) {}

    int has_accept = bw_json_has(params, "accept");
    int has_prompt = bw_json_has(params, "promptText");
    int has_reset = bw_json_bool(bw_json_get(params, "reset"), 0);
    if (has_reset && (has_accept || has_prompt)) {
        tab_unref(t);
        snprintf(err, err_cap, "dialog reset cannot be combined with accept or promptText");
        return 0;
    }
    const char *action = bw_json_str(bw_json_get(params, "action"),
                                     (has_accept || has_prompt || has_reset) ? "configure" : "list");
    int clear = bw_json_bool(bw_json_get(params, "clear"), 0) || (strcmp(action, "clear") == 0);

    if (strcmp(action, "configure") == 0) {
        if (has_reset) {
            s->dialog_has_policy = 0;
            s->dialog_accept = 0;
            s->dialog_prompt[0] = '\0';
        } else {
            s->dialog_has_policy = 1;
            s->dialog_accept = bw_json_bool(bw_json_get(params, "accept"), 1);
            const char *pt = bw_json_str(bw_json_get(params, "promptText"), "");
            snprintf(s->dialog_prompt, sizeof(s->dialog_prompt), "%s", pt);
        }
    } else if (strcmp(action, "list") == 0 || strcmp(action, "clear") == 0) {
        if (has_accept || has_prompt || has_reset) {
            tab_unref(t);
            snprintf(err, err_cap, "accept, promptText, and reset are only valid for dialog configure");
            return 0;
        }
    } else {
        tab_unref(t);
        snprintf(err, err_cap, "Invalid dialog action: use list, clear, or configure");
        return 0;
    }

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, s->name);
    bw_buf_puts(out, ",\"policy\":{\"custom\":");
    bw_buf_puts(out, s->dialog_has_policy ? "true" : "false");
    bw_buf_puts(out, ",\"accept\":");
    bw_buf_puts(out, s->dialog_accept ? "true" : "false");
    bw_buf_puts(out, ",\"promptText\":");
    bw_buf_put_json_cstr(out, s->dialog_prompt);
    bw_buf_puts(out, "},\"count\":");
    bw_buf_put_i64(out, (int64_t)t->dialog_count);
    bw_buf_puts(out, ",\"dialogs\":[");
    if (t->dialog_ring && t->dialog_count > 0) {
        size_t start = (t->dialog_head + BW_DIALOG_RING_CAP - t->dialog_count) % BW_DIALOG_RING_CAP;
        for (size_t i = 0; i < t->dialog_count; i++) {
            const BwDialogEntry *de = &t->dialog_ring[(start + i) % BW_DIALOG_RING_CAP];
            if (i > 0) bw_buf_putc(out, ',');
            bw_buf_puts(out, "{\"type\":");
            bw_buf_put_json_cstr(out, de->type);
            bw_buf_puts(out, ",\"message\":");
            bw_buf_put_json_cstr(out, de->message);
            if (de->default_prompt[0]) {
                bw_buf_puts(out, ",\"defaultPrompt\":");
                bw_buf_put_json_cstr(out, de->default_prompt);
            }
            bw_buf_puts(out, ",\"url\":");
            bw_buf_put_json_cstr(out, de->url);
            bw_buf_puts(out, ",\"accepted\":");
            bw_buf_puts(out, de->accepted ? "true" : "false");
            if (de->prompt_text[0]) {
                bw_buf_puts(out, ",\"promptText\":");
                bw_buf_put_json_cstr(out, de->prompt_text);
            }
            bw_buf_puts(out, ",\"timestamp\":");
            bw_buf_put_f64(out, de->ts);
            bw_buf_putc(out, '}');
        }
    }
    bw_buf_puts(out, "]}");

    if (clear) {
        t->dialog_head = 0;
        t->dialog_count = 0;
    }
    tab_unref(t);
    return 1;
}

static int do_upload(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout_eng(e, params);
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) { tab_unref(t); return 0; }

    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *frame_spec = bw_json_str(bw_json_get(params, "frame"), NULL);
    const BwJson *files = bw_json_get(params, "files");
    if (!target || !target[0]) { tab_unref(t); snprintf(err, err_cap, "upload requires target"); return 0; }
    if (!files || files->type != BW_J_ARR || files->u.arr.len > 64) {
        tab_unref(t);
        snprintf(err, err_cap, "upload requires files array (0..64 paths)");
        return 0;
    }

    // Validate every path exists and is a regular file (empty array clears file input, matching Playwright)
    BwBuf files_json;
    bw_buf_init(&files_json, 256);
    bw_buf_putc(&files_json, '[');
    for (size_t i = 0; i < files->u.arr.len; i++) {
        const BwJson *fi = files->u.arr.items[i];
        if (!fi || fi->type != BW_J_STR || fi->u.str.len == 0 || !fi->u.str.s[0] ||
            memchr(fi->u.str.s, '\0', fi->u.str.len) != NULL) {
            bw_buf_free(&files_json); tab_unref(t);
            snprintf(err, err_cap, "upload files[%zu] must be a non-empty file path", i);
            return 0;
        }
        if (!bw_is_regular_file(fi->u.str.s)) {
            bw_buf_free(&files_json); tab_unref(t);
            snprintf(err, err_cap, "Upload file does not exist or is not a regular file");
            return 0;
        }
        if (i > 0) bw_buf_putc(&files_json, ',');
        bw_buf_put_json_str(&files_json, fi->u.str.s, fi->u.str.len);
    }
    bw_buf_putc(&files_json, ']');

    BwFrameTarget ft;
    int ref_num = parse_ref_num(target);
    if (!resolve_frame_target(s, t, frame_spec, ref_num, &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        bw_buf_free(&files_json); tab_unref(t);
        return 0;
    }

    // Ensure __bw_rt_v3 is installed in target frame and get remote objectId of <input type="file">
    if (!frame_ensure_rt_world(s, t, &ft, rem_timeout_ms(until, timeout_ms), err, err_cap)) {
        bw_buf_free(&files_json); tab_unref(t);
        return 0;
    }
    int64_t ctx_id = s->cdp.is_blood ? 0 : frame_get_rt_cid(t, &ft);
    BwBuf call_part;
    bw_buf_init(&call_part, strlen(target) + 96);
    int cok = (call_part.data != NULL) &&
              bw_buf_puts(&call_part, "globalThis.__bw_rt_v3.resolveFileInput(") &&
              bw_buf_put_i64(&call_part, ref_num) &&
              bw_buf_putc(&call_part, ',') &&
              bw_buf_put_json_cstr(&call_part, target) &&
              bw_buf_putc(&call_part, ',') &&
              bw_buf_puts(&call_part, is_plain_css(target) ? "true)" : "false)");
    if (!cok || !call_part.data) {
        bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t);
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    // Single-RTT fast path: if __bw_rt_v3 already exists (pre-injected by addScriptToEvaluateOnNewDocument),
    // call resolveFileInput directly; only fall back to fused injection if __bw_rt_v3 is missing!
    BwBuf probe;
    bw_buf_init(&probe, call_part.len + 48);
    int pok = (probe.data != NULL) &&
              bw_buf_puts(&probe, "globalThis.__bw_rt_v3?") &&
              bw_buf_append(&probe, call_part.data, call_part.len) &&
              bw_buf_puts(&probe, ":null");
    if (!pok || !probe.data) {
        bw_buf_free(&probe); bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t);
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    BwJson *er = sid_eval_ctx(s, ft.session_id, probe.data, ctx_id, 0, 0, rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&probe);
    if (!er) { bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t); return 0; }
    if (!bw_json_str(bw_json_get(bw_json_get(er, "result"), "objectId"), "")[0]) {
        bw_json_free(er);
        session_ensure_motion_ev(s);
        char *rt_src = bw_dup_with_motion_ev(BW_RUNTIME_JS, s->motion_ev);
        if (!rt_src) { bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t); snprintf(err, err_cap, "Out of memory"); return 0; }
        BwBuf fused;
        bw_buf_init(&fused, strlen(rt_src) + call_part.len + 16);
        int fok = (fused.data != NULL) &&
                  bw_buf_puts(&fused, "((") &&
                  bw_buf_puts(&fused, rt_src) &&
                  bw_buf_puts(&fused, "),(") &&
                  bw_buf_append(&fused, call_part.data, call_part.len) &&
                  bw_buf_puts(&fused, "))");
        free(rt_src);
        if (!fok || !fused.data) {
            bw_buf_free(&fused); bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
        er = sid_eval_ctx(s, ft.session_id, fused.data, ctx_id, 0, 0, rem_timeout_ms(until, timeout_ms), err, err_cap);
        bw_buf_free(&fused);
        if (!er) { bw_buf_free(&call_part); bw_buf_free(&files_json); tab_unref(t); return 0; }
    }
    bw_buf_free(&call_part);
    const char *oid = bw_json_str(bw_json_get(bw_json_get(er, "result"), "objectId"), "");
    if (!oid[0]) {
        bw_json_free(er); bw_buf_free(&files_json); tab_unref(t);
        snprintf(err, err_cap, "Failed to resolve file input element");
        return 0;
    }

    BwBuf sp;
    bw_buf_init(&sp, files_json.len + strlen(oid) + 64);
    bw_buf_puts(&sp, "{\"objectId\":");
    bw_buf_put_json_cstr(&sp, oid);
    bw_buf_puts(&sp, ",\"files\":");
    bw_buf_append(&sp, files_json.data, files_json.len);
    bw_buf_putc(&sp, '}');
    bw_buf_free(&files_json);

    BwJson *sr = bw_cdp_call(&s->cdp, ft.session_id, "DOM.setFileInputFiles", sp.data,
                             rem_timeout_ms(until, timeout_ms), err, err_cap);
    bw_buf_free(&sp);
    // Always release remote objectId
    char dummy[64];
    BwBuf rp;
    bw_buf_init(&rp, strlen(oid) + 32);
    bw_buf_puts(&rp, "{\"objectId\":");
    bw_buf_put_json_cstr(&rp, oid);
    bw_buf_putc(&rp, '}');
    int64_t rid = bw_cdp_send_async(&s->cdp, ft.session_id, "Runtime.releaseObject", rp.data, dummy, sizeof(dummy));
    if (rid > 0) bw_cdp_forget_id(&s->cdp, rid);
    bw_buf_free(&rp);
    bw_json_free(er);
    tab_unref(t);
    if (!sr) return 0;
    bw_json_free(sr);

    bw_buf_puts(out, "{\"ok\":true,\"files\":");
    bw_buf_put_i64(out, (int64_t)files->u.arr.len);
    bw_buf_putc(out, '}');
    return 1;
}

static const char *normalize_batch_method(const char *raw) {
    if (!raw || !raw[0]) return NULL;
    if (strncmp(raw, "browser_", 8) == 0) raw += 8;
    if (strcmp(raw, "new_tab") == 0) return "newTab";
    if (strcmp(raw, "switch_tab") == 0) return "switchTab";
    if (strcmp(raw, "close_tab") == 0) return "closeTab";
    return raw;
}

static int do_batch(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    const BwJson *steps = bw_json_get(params, "steps");
    if (!steps || steps->type != BW_J_ARR || steps->u.arr.len == 0) {
        snprintf(err, err_cap, "batch requires a non-empty steps array");
        return 0;
    }
    if (steps->u.arr.len > 64) {
        snprintf(err, err_cap, "batch exceeds maximum of 64 steps");
        return 0;
    }
    const char *def_sess = bw_json_str(bw_json_get(params, "session"), NULL);
    int has_def_to = bw_json_has(params, "timeout");
    int def_to = opt_timeout_eng(e, params);
    int stop_on_err = bw_json_bool(bw_json_get(params, "stopOnError"), 1);

    // Pre-validate every step BEFORE executing step 0 so malformed steps never leave partial side effects
    const char *step_meths[64];
    const BwJson *step_objs[64];
    int step_has_nested[64];
    size_t nsteps = steps->u.arr.len;
    for (size_t i = 0; i < nsteps; i++) {
        const BwJson *st = steps->u.arr.items[i];
        if (!st || st->type != BW_J_OBJ) {
            snprintf(err, err_cap, "batch step %zu must be an object", i);
            return 0;
        }
        const char *raw_m = bw_json_str(bw_json_get(st, "method"), NULL);
        if (!raw_m) raw_m = bw_json_str(bw_json_get(st, "tool"), NULL);
        if (!raw_m) raw_m = bw_json_str(bw_json_get(st, "action"), NULL);
        const char *meth = normalize_batch_method(raw_m);
        if (!meth || strcmp(meth, "batch") == 0 || strcmp(meth, "listSessions") == 0 ||
            strcmp(meth, "daemonStart") == 0 || strcmp(meth, "daemonStop") == 0 || strcmp(meth, "daemonStatus") == 0) {
            snprintf(err, err_cap, "Invalid or forbidden batch step method at index %zu", i);
            return 0;
        }
        const BwJson *sp = bw_json_get(st, "params");
        if (!sp) sp = bw_json_get(st, "arguments");
        if (sp && sp->type != BW_J_OBJ && sp->type != BW_J_NULL) {
            snprintf(err, err_cap, "batch step %zu params must be an object", i);
            return 0;
        }
        const char *st_sess = bw_json_str(bw_json_get((sp && sp->type == BW_J_OBJ) ? sp : st, "session"), NULL);
        if (st_sess && st_sess[0]) {
            const char *want_s = (def_sess && def_sess[0]) ? def_sess : "default";
            if (strcmp(st_sess, want_s) != 0) {
                snprintf(err, err_cap, "batch step %zu session '%s' does not match batch session '%s'", i, st_sess, want_s);
                return 0;
            }
        }
        step_meths[i] = meth;
        if (sp && sp->type == BW_J_OBJ) {
            step_objs[i] = sp;
            step_has_nested[i] = 1;
        } else if (sp && sp->type == BW_J_NULL) {
            step_objs[i] = NULL;
            step_has_nested[i] = 1;
        } else {
            step_objs[i] = st;
            step_has_nested[i] = 0;
        }
    }

    // Zero-copy stack values for inherited session / timeout (zero JSON re-serialize/re-parse!)
    BwJson sess_val, to_val;
    memset(&sess_val, 0, sizeof(sess_val));
    memset(&to_val, 0, sizeof(to_val));
    if (def_sess && def_sess[0]) {
        sess_val.type = BW_J_STR;
        sess_val.u.str.s = (char *)def_sess;
        sess_val.u.str.len = strlen(def_sess);
    }
    if (has_def_to) {
        to_val.type = BW_J_NUM;
        to_val.u.n = (double)def_to;
    }

    BwBuf results_arr;
    bw_buf_init(&results_arr, 2048);
    bw_buf_putc(&results_arr, '[');

    size_t completed = 0;
    int all_ok = 1;
    for (size_t i = 0; i < nsteps; i++) {
        if (e->cancel_cb && e->cancel_cb(e->cancel_ud, def_sess ? def_sess : "default")) {
            bw_buf_free(&results_arr);
            snprintf(err, err_cap, "Operation cancelled");
            return 0;
        }
        const char *meth = step_meths[i];
        const BwJson *src_obj = step_objs[i];
        int has_nested = step_has_nested[i];

        // Zero-copy merged BwJson view borrowing existing pairs directly
        size_t max_pairs = (src_obj ? src_obj->u.obj.len : 0) + 2;
        BwJsonKV stack_pairs[32];
        BwJsonKV *pairs = (max_pairs <= 32) ? stack_pairs : (BwJsonKV *)malloc(max_pairs * sizeof(BwJsonKV));
        if (!pairs) {
            bw_buf_free(&results_arr);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
        size_t plen = 0;
        int step_has_sess = 0, step_has_to = 0;
        if (src_obj) {
            for (size_t k = 0; k < src_obj->u.obj.len; k++) {
                const char *key = src_obj->u.obj.pairs[k].key;
                if (!has_nested && (strcmp(key, "method") == 0 || strcmp(key, "tool") == 0 ||
                                    strcmp(key, "action") == 0 || strcmp(key, "params") == 0 || strcmp(key, "arguments") == 0)) {
                    continue;
                }
                if (strcmp(key, "session") == 0) step_has_sess = 1;
                if (strcmp(key, "timeout") == 0) step_has_to = 1;
                pairs[plen++] = src_obj->u.obj.pairs[k];
            }
        }
        if (!step_has_sess && def_sess && def_sess[0]) {
            pairs[plen].key = (char *)"session";
            pairs[plen].val = &sess_val;
            plen++;
        }
        if (!step_has_to && has_def_to) {
            pairs[plen].key = (char *)"timeout";
            pairs[plen].val = &to_val;
            plen++;
        }
        BwJson eff;
        memset(&eff, 0, sizeof(eff));
        eff.type = BW_J_OBJ;
        eff.u.obj.pairs = pairs;
        eff.u.obj.len = plen;
        eff.u.obj.cap = max_pairs;

        BwBuf step_out;
        bw_buf_init(&step_out, 512);
        int has_res = 0;
        char serr[1024] = {0};
        int sok = bw_engine_dispatch(e, meth, &eff, &step_out, &has_res, serr, sizeof(serr));
        if (pairs != stack_pairs) free(pairs);

        if (i > 0) bw_buf_putc(&results_arr, ',');
        bw_buf_puts(&results_arr, "{\"index\":");
        bw_buf_put_i64(&results_arr, (int64_t)i);
        bw_buf_puts(&results_arr, ",\"method\":");
        bw_buf_put_json_cstr(&results_arr, meth);
        bw_buf_puts(&results_arr, ",\"ok\":");
        bw_buf_puts(&results_arr, sok ? "true" : "false");
        if (sok) {
            completed++;
            bw_buf_puts(&results_arr, ",\"result\":");
            if (has_res && step_out.len > 0) bw_buf_append(&results_arr, step_out.data, step_out.len);
            else bw_buf_puts(&results_arr, "null");
        } else {
            all_ok = 0;
            bw_buf_puts(&results_arr, ",\"error\":");
            bw_buf_put_json_cstr(&results_arr, serr[0] ? serr : "Step failed");
        }
        bw_buf_putc(&results_arr, '}');
        bw_buf_free(&step_out);

        if (!sok && stop_on_err) break;
    }
    bw_buf_putc(&results_arr, ']');

    bw_buf_puts(out, "{\"ok\":");
    bw_buf_puts(out, all_ok ? "true" : "false");
    bw_buf_puts(out, ",\"completed\":");
    bw_buf_put_i64(out, (int64_t)completed);
    bw_buf_puts(out, ",\"total\":");
    bw_buf_put_i64(out, (int64_t)steps->u.arr.len);
    bw_buf_puts(out, ",\"results\":");
    bw_buf_append(out, results_arr.data, results_arr.len);
    bw_buf_putc(out, '}');
    bw_buf_free(&results_arr);
    return 1;
}

static int do_close(BwEngine *e, const BwJson *params, BwBuf *out) {
    const char *sname = opt_session(params);
    int closed = engine_retire(e, sname);
    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, sname);
    bw_buf_puts(out, ",\"closed\":");
    bw_buf_puts(out, closed ? "true}" : "false}");
    return 1;
}

// ============================================================================
// Public Dispatcher
// ============================================================================

int bw_engine_dispatch(BwEngine *e,
                       const char *method,
                       const BwJson *params,
                       BwBuf *out_json,
                       int *out_has_result,
                       char *err_buf, size_t err_cap) {
    if (out_has_result) *out_has_result = 1;
    if (err_buf && err_cap) err_buf[0] = '\0';

    if (strcmp(method, "open") == 0)         return do_open(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "snapshot") == 0)     return do_snapshot(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "click") == 0)        { if (out_has_result) *out_has_result = 0; return do_click(e, params, out_json, out_has_result, err_buf, err_cap); }
    if (strcmp(method, "hover") == 0)        { if (out_has_result) *out_has_result = 0; return do_hover(e, params, out_json, out_has_result, err_buf, err_cap); }
    if (strcmp(method, "fill") == 0)         { if (out_has_result) *out_has_result = 0; return do_fill(e, params, out_json, out_has_result, err_buf, err_cap); }
    if (strcmp(method, "type") == 0)         { if (out_has_result) *out_has_result = 0; return do_type(e, params, out_json, out_has_result, err_buf, err_cap); }
    if (strcmp(method, "press") == 0)        { if (out_has_result) *out_has_result = 0; return do_press(e, params, out_json, out_has_result, err_buf, err_cap); }
    if (strcmp(method, "select") == 0)       return do_select(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "text") == 0)         return do_text(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "eval") == 0)         return do_eval(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "screenshot") == 0)   return do_screenshot(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "back") == 0)         return do_history_nav(e, params, -1, out_json, err_buf, err_cap);
    if (strcmp(method, "forward") == 0)      return do_history_nav(e, params, 1, out_json, err_buf, err_cap);
    if (strcmp(method, "reload") == 0)       return do_reload(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "tabs") == 0)         return do_tabs(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "frames") == 0)       return do_frames(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "newTab") == 0)       return do_new_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "switchTab") == 0)    return do_switch_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "closeTab") == 0)     return do_close_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "wait") == 0)         { if (out_has_result) *out_has_result = 0; return do_wait(e, params, err_buf, err_cap); }
    if (strcmp(method, "console") == 0)      return do_console(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "network") == 0)      return do_network(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "route") == 0)        return do_route(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "dialog") == 0)       return do_dialog(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "upload") == 0)       return do_upload(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "batch") == 0)        return do_batch(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "status") == 0)       return do_status(e, params, out_json);
    if (strcmp(method, "listSessions") == 0) return do_list_sessions(e, out_json);
    if (strcmp(method, "close") == 0)        return do_close(e, params, out_json);

    snprintf(err_buf, err_cap, "Unknown daemon method: %s", method);
    return 0;
}
