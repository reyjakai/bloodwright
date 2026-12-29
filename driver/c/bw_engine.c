// bw_engine.c — Full-Parity Native C Browser Session Manager for Bloodwright
// Implements all 20+ Bloodwright / Playwright-parity operations directly over CDP:
// open, snapshot (ARIA + diff + interactive), click, fill, type (pipelined), press,
// hover, select, text, eval (with circular/BigInt fallback), screenshot (+fullPage),
// back, forward, reload, tabs, newTab, switchTab, closeTab, wait, status, listSessions, close.

#include "bw_engine.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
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

static int opt_timeout(const BwJson *params, int def_ms) {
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
        free(t);
    }
}

static void tab_free(BwTab *t) {
    tab_unref(t);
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
    if (!t || !t->has_snap) return;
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

    if (strcmp(method, "Target.targetCreated") == 0 || strcmp(method, "Target.targetInfoChanged") == 0) {
        const BwJson *ti = bw_json_get(params, "targetInfo");
        const char *type = bw_json_str(bw_json_get(ti, "type"), "");
        const char *tid = bw_json_str(bw_json_get(ti, "targetId"), "");
        const char *bcid = bw_json_str(bw_json_get(ti, "browserContextId"), "");
        const char *turl = bw_json_str(bw_json_get(ti, "url"), "");
        const char *ttitle = bw_json_str(bw_json_get(ti, "title"), "");
        if (strcmp(type, "page") == 0 && tid[0] && !session_is_target_closed(s, tid)) {
            if (!s->has_browser_ctx || strcmp(bcid, s->browser_ctx_id) == 0) {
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
            session_mark_target_closed(s, tid);
            session_remove_tab(s, tid);
        }
        return;
    }

    if (!session_id || !session_id[0]) return;
    BwTab *t = session_find_tab_by_sid(s, session_id);
    if (!t) return;

    if (strcmp(method, "Page.javascriptDialogOpening") == 0) {
        // Match Playwright: accept `beforeunload` ("Leave page"), dismiss alert/confirm/prompt.
        const char *dtype = bw_json_str(bw_json_get(params, "type"), "");
        const char *payload = (strcmp(dtype, "beforeunload") == 0) ? "{\"accept\":true}" : "{\"accept\":false}";
        char dummy[64];
        int64_t id = bw_cdp_send_async(&s->cdp, session_id, "Page.handleJavaScriptDialog",
                                       payload, dummy, sizeof(dummy));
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

    if (strcmp(method, "Page.lifecycleEvent") == 0) {
        const char *fid = bw_json_str(bw_json_get(params, "frameId"), "");
        const char *name = bw_json_str(bw_json_get(params, "name"), "");
        const char *lid = bw_json_str(bw_json_get(params, "loaderId"), "");
        if (s->nav_waiting && strcmp(fid, s->nav_frame_id) == 0) {
            int is_load = (strcmp(name, "load") == 0);
            int is_dcl  = (strcmp(name, "DOMContentLoaded") == 0);
            int is_comm = (strcmp(name, "commit") == 0);
            if (is_load) s->nav_seen_load = 1;
            if (is_dcl)  s->nav_seen_dcl = 1;
            if (is_comm) s->nav_seen_commit = 1;
            if (lid[0]) snprintf(s->nav_last_loader, sizeof(s->nav_last_loader), "%s", lid);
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

static int tab_ensure_attached(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap) {
    if (t->attached) return 1;
    BwBuf p;
    bw_buf_init(&p, 192);
    bw_buf_puts(&p, "{\"targetId\":");
    bw_buf_put_json_cstr(&p, t->target_id);
    bw_buf_puts(&p, ",\"flatten\":true}");
    BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.attachToTarget", p.data, timeout_ms, err, err_cap);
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

    // Pipeline all 3 initial Page setup commands in ONE burst!
    int64_t id1 = bw_cdp_send_async(&s->cdp, t->session_id, "Page.enable", "{}", err, err_cap);
    int64_t id2 = bw_cdp_send_async(&s->cdp, t->session_id, "Page.setLifecycleEventsEnabled", "{\"enabled\":true}", err, err_cap);
    int64_t id3 = bw_cdp_send_async(&s->cdp, t->session_id, "Page.getFrameTree", "{}", err, err_cap);
    if (!id1 || !id2 || !id3) return 0;

    BwJson *r1 = bw_cdp_wait_id(&s->cdp, id1, timeout_ms, err, err_cap);
    BwJson *r2 = bw_cdp_wait_id(&s->cdp, id2, timeout_ms, err, err_cap);
    BwJson *r3 = bw_cdp_wait_id(&s->cdp, id3, timeout_ms, err, err_cap);
    if (r1) bw_json_free(r1);
    if (r2) bw_json_free(r2);
    if (!r3) return 0;

    const BwJson *fr = bw_json_get(bw_json_get(r3, "frameTree"), "frame");
    const char *fid = bw_json_str(bw_json_get(fr, "id"), "");
    const char *u = bw_json_str(bw_json_get(fr, "url"), "about:blank");
    const char *frag = bw_json_str(bw_json_get(fr, "urlFragment"), "");
    snprintf(t->frame_id, sizeof(t->frame_id), "%s", fid);
    snprintf(t->url, sizeof(t->url), "%s%s", u, frag);
    bw_json_free(r3);
    t->attached = 1;
    return 1;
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

static BwJson *tab_eval_raw(BwSession *s, BwTab *t, const char *expr,
                            int await_promise, int return_by_value,
                            int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return NULL;
    BwBuf p;
    bw_buf_init(&p, strlen(expr) + 96);
    bw_buf_puts(&p, "{\"expression\":");
    bw_buf_put_json_cstr(&p, expr);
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
static int queue_key_chord(BwSession *s, BwTab *t, const char *chord,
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

    out_ids[0] = bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchKeyEvent", pdown.data, err, err_cap);
    out_ids[1] = out_ids[0] ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchKeyEvent", pup.data, err, err_cap) : 0;
    bw_buf_free(&pdown);
    bw_buf_free(&pup);
    return (out_ids[0] > 0 && out_ids[1] > 0);
}

static int tab_press_chord(BwSession *s, BwTab *t, const char *chord, int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;
    int64_t ids[2] = {0, 0};
    if (!queue_key_chord(s, t, chord, ids, err, err_cap)) return 0;
    BwJson *r1 = bw_cdp_wait_id(&s->cdp, ids[0], timeout_ms, err, err_cap);
    BwJson *r2 = bw_cdp_wait_id(&s->cdp, ids[1], timeout_ms, err, err_cap);
    int ok = (r1 != NULL && r2 != NULL);
    if (r1) bw_json_free(r1);
    if (r2) bw_json_free(r2);
    return ok;
}

// Pipelined pressSequentially: queues UTF-8 characters in bursts of up to 32 chars (64 CDP msgs)
static int tab_type_text_pipelined(BwSession *s, BwTab *t, const char *text, int timeout_ms, char *err, size_t err_cap) {
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        int64_t ids[64];
        int n_ids = 0;
        while (*p && n_ids < 62) {
            if (*p == '\t') {
                // Match Playwright pressSequentially('\t'): insert literal tab char without moving focus!
                int64_t tid = bw_cdp_send_async(&s->cdp, t->session_id, "Input.insertText",
                                                "{\"text\":\"\\t\"}", err, err_cap);
                if (tid <= 0) {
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
            if (!queue_key_chord(s, t, chord, pair, err, err_cap)) {
                for (int k = 0; k < n_ids; k++) bw_cdp_forget_id(&s->cdp, ids[k]);
                return 0;
            }
            ids[n_ids++] = pair[0];
            ids[n_ids++] = pair[1];
        }
        for (int k = 0; k < n_ids; k++) {
            BwJson *r = bw_cdp_wait_id(&s->cdp, ids[k], timeout_ms, err, err_cap);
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
// Playwright-Compatible Selector Resolver + Single-RTT Element Actions
// ============================================================================

static const char *PW_QUERY_JS =
"function __bwAllRoots(scope) {"
"  const roots = [scope];"
"  const walk = r => {"
"    if (!r) return;"
"    if (r.shadowRoot) { roots.push(r.shadowRoot); walk(r.shadowRoot); }"
"    if (!r.querySelectorAll) return;"
"    for (const el of r.querySelectorAll('*')) {"
"      if (el.shadowRoot) { roots.push(el.shadowRoot); walk(el.shadowRoot); }"
"    }"
"  };"
"  walk(scope);"
"  return roots;"
"}"
"function __bwSplitTop(s, sepCh) {"
"  const out = []; let cur = '', q = '', esc = false, pd = 0, bd = 0;"
"  for (let i = 0; i < s.length; i++) {"
"    const ch = s[i];"
"    if (esc) { cur += ch; esc = false; continue; }"
"    if (ch === '\\\\') { cur += ch; esc = true; continue; }"
"    if (q) { cur += ch; if (ch === q) q = ''; continue; }"
"    if (ch === '\"' || ch === \"'\") { cur += ch; q = ch; continue; }"
"    if (ch === '(') pd++; else if (ch === ')' && pd > 0) pd--;"
"    else if (ch === '[') bd++; else if (ch === ']' && bd > 0) bd--;"
"    if (pd === 0 && bd === 0 && ch === sepCh) { out.push(cur.trim()); cur = ''; continue; }"
"    cur += ch;"
"  }"
"  if (cur.trim()) out.push(cur.trim());"
"  return out;"
"}"
"function __bwSplitDesc(sel) {"
"  const out = []; let cur = '', q = '', esc = false, pd = 0, bd = 0;"
"  const isComb = c => c === '>' || c === '+' || c === '~';"
"  for (let i = 0; i < sel.length; i++) {"
"    const ch = sel[i];"
"    if (esc) { cur += ch; esc = false; continue; }"
"    if (ch === '\\\\') { cur += ch; esc = true; continue; }"
"    if (q) { cur += ch; if (ch === q) q = ''; continue; }"
"    if (ch === '\"' || ch === \"'\") { cur += ch; q = ch; continue; }"
"    if (ch === '(') pd++; else if (ch === ')' && pd > 0) pd--;"
"    else if (ch === '[') bd++; else if (ch === ']' && bd > 0) bd--;"
"    if (pd === 0 && bd === 0 && /\\s/.test(ch)) {"
"      let j = i; while (j < sel.length && /\\s/.test(sel[j])) j++;"
"      const prev = cur.trimEnd();"
"      const lastC = prev ? prev[prev.length - 1] : '';"
"      const nextC = sel[j] || '';"
"      if (prev && nextC && !isComb(lastC) && !isComb(nextC)) {"
"        out.push(prev); cur = ''; i = j - 1; continue;"
"      }"
"      cur += ' '; i = j - 1; continue;"
"    }"
"    cur += ch;"
"  }"
"  if (cur.trim()) out.push(cur.trim());"
"  return out;"
"}"
"function __bwQueryCssDeep(scope, css) {"
"  const out = [], seen = new Set();"
"  const add = el => { if (el && !seen.has(el)) { seen.add(el); out.push(el); } };"
"  const groups = __bwSplitTop(css, ',');"
"  for (const grp of groups) {"
"    const segs = __bwSplitDesc(grp);"
"    if (segs.length <= 1) {"
"      for (const r of __bwAllRoots(scope)) {"
"        for (const el of r.querySelectorAll(grp)) add(el);"
"      }"
"    } else {"
"      let cur = [scope];"
"      for (const seg of segs) {"
"        const nxt = [], nseen = new Set();"
"        for (const sc of cur) {"
"          for (const r of __bwAllRoots(sc)) {"
"            for (const el of r.querySelectorAll(seg)) {"
"              if (!nseen.has(el)) { nseen.add(el); nxt.push(el); }"
"            }"
"          }"
"        }"
"        cur = nxt;"
"      }"
"      for (const el of cur) add(el);"
"    }"
"  }"
"  return out;"
"}"
"function __bwIsVisible(el) {"
"  if (!el || !el.getBoundingClientRect) return false;"
"  const r = el.getBoundingClientRect();"
"  return Boolean(r.width && r.height && getComputedStyle(el).visibility === 'visible');"
"}"
"function __bwIsAriaHidden(el) {"
"  if (!el || el.nodeType !== 1) return true;"
"  const selfCs = getComputedStyle(el);"
"  if (selfCs.visibility === 'hidden' || selfCs.visibility === 'collapse') return true;"
"  let cur = el;"
"  while (cur && cur.nodeType === 1) {"
"    if (cur.getAttribute('aria-hidden') === 'true') return true;"
"    if (getComputedStyle(cur).display === 'none') return true;"
"    cur = cur.parentElement || (cur.getRootNode && cur.getRootNode().host) || null;"
"  }"
"  return false;"
"}"
"function __bwUnescapeStr(s) {"
"  return s.replace(/\\\\([\"'\\\\])/g, '$1');"
"}"
"function __bwQuery(root, raw) {"
"  const norm = s => String(s ?? '').replace(/\\s+/g, ' ').trim();"
"  const splitChain = s => {"
"    const out = []; let cur = '', q = '', esc = false;"
"    for (let i = 0; i < s.length; i++) {"
"      const ch = s[i];"
"      if (esc) { cur += ch; esc = false; continue; }"
"      if (ch === '\\\\') { cur += ch; esc = true; continue; }"
"      if (q) { cur += ch; if (ch === q) q = ''; continue; }"
"      if (ch === '\"' || ch === \"'\") { cur += ch; q = ch; continue; }"
"      if (ch === '>' && s[i + 1] === '>') { out.push(cur.trim()); cur = ''; i++; continue; }"
"      cur += ch;"
"    }"
"    if (cur.trim()) out.push(cur.trim());"
"    return out;"
"  };"
"  const accName = el => {"
"    const rn = el.getRootNode ? el.getRootNode() : document;"
"    const lb = el.getAttribute('aria-labelledby');"
"    if (lb) {"
"      const t = lb.trim().split(/\\s+/).map(id => (rn.getElementById?.(id) || document.getElementById(id))?.textContent || '').join(' ');"
"      if (norm(t)) return norm(t);"
"    }"
"    const al = el.getAttribute('aria-label');"
"    if (al !== null && norm(al)) return norm(al);"
"    if (el.id) {"
"      const lf = (rn.querySelector ? rn.querySelector('label[for=\"' + CSS.escape(el.id) + '\"]') : null)"
"        || document.querySelector('label[for=\"' + CSS.escape(el.id) + '\"]');"
"      if (lf && norm(lf.textContent)) return norm(lf.textContent);"
"    }"
"    const cl = el.closest('label');"
"    if (cl && norm(cl.textContent)) return norm(cl.textContent);"
"    if (el.tagName === 'IMG' || el.tagName === 'AREA') {"
"      const alt = el.getAttribute('alt');"
"      if (alt !== null) return norm(alt);"
"    }"
"    if (el.tagName === 'INPUT' && /^(button|submit|reset)$/i.test(el.type)) {"
"      if (el.value) return norm(el.value);"
"    }"
"    const tc = norm(el.innerText ?? el.textContent ?? '');"
"    if (tc) return tc;"
"    return norm(el.getAttribute('title') || el.getAttribute('placeholder') || '');"
"  };"
"  const elemText = el => {"
"    if (el.tagName === 'INPUT' && /^(button|submit|reset)$/i.test(el.type)) return norm(el.value || '');"
"    return norm(el.innerText ?? el.textContent ?? '');"
"  };"
"  const roleMap = {"
"    button: 'button, [role=\"button\"], input[type=\"button\"], input[type=\"submit\"], input[type=\"reset\"]',"
"    link: 'a[href], area[href], [role=\"link\"]',"
"    textbox: 'input:not([type]), input[type=\"text\"], input[type=\"email\"], input[type=\"url\"], input[type=\"tel\"], input[type=\"password\"], textarea, [role=\"textbox\"]',"
"    searchbox: 'input[type=\"search\"], [role=\"searchbox\"]',"
"    checkbox: 'input[type=\"checkbox\"], [role=\"checkbox\"]',"
"    radio: 'input[type=\"radio\"], [role=\"radio\"]',"
"    combobox: 'select:not([multiple]), [role=\"combobox\"]',"
"    listbox: 'select[multiple], [role=\"listbox\"]',"
"    option: 'option, [role=\"option\"]',"
"    menuitem: '[role=\"menuitem\"]',"
"    tab: '[role=\"tab\"]',"
"    switch: '[role=\"switch\"]',"
"    slider: 'input[type=\"range\"], [role=\"slider\"]',"
"    spinbutton: 'input[type=\"number\"], [role=\"spinbutton\"]',"
"    heading: 'h1, h2, h3, h4, h5, h6, [role=\"heading\"]',"
"    img: 'img, svg[role=\"img\"], [role=\"img\"]',"
"    list: 'ul, ol, [role=\"list\"]',"
"    listitem: 'li, [role=\"listitem\"]',"
"    table: 'table, [role=\"table\"]',"
"    row: 'tr, [role=\"row\"]',"
"    cell: 'td, [role=\"cell\"]',"
"    columnheader: 'th, [role=\"columnheader\"]',"
"    navigation: 'nav, [role=\"navigation\"]',"
"    main: 'main, [role=\"main\"]',"
"    form: 'form, [role=\"form\"]',"
"    region: 'section[aria-label], section[aria-labelledby], [role=\"region\"]',"
"    dialog: 'dialog, [role=\"dialog\"]',"
"    alert: '[role=\"alert\"]',"
"    status: 'output, [role=\"status\"]',"
"    article: 'article, [role=\"article\"]',"
"    banner: 'header, [role=\"banner\"]',"
"    complementary: 'aside, [role=\"complementary\"]',"
"    contentinfo: 'footer, [role=\"contentinfo\"]',"
"    paragraph: 'p, [role=\"paragraph\"]',"
"    separator: 'hr, [role=\"separator\"]',"
"  };"
"  const parseRegex = s => {"
"    const m = /^\\/((?:\\\\.|[^\\/\\n])+)\\/([gimsuy]*)$/.exec(s);"
"    if (!m) return null;"
"    return new RegExp(m[1], m[2].replace(/[gy]/g, ''));"
"  };"
"  const queryCssWithPseudo = (sc, expr) => {"
"    let wantVis = false;"
"    let cleaned = expr.replace(/:visible\\b/g, () => { wantVis = true; return ''; }).trim() || '*';"
"    let els;"
"    if (cleaned.includes(':has-text(')) {"
"      const idx = cleaned.indexOf(':has-text(');"
"      let depth = 0, q = '', end = -1;"
"      for (let i = idx + 10; i < cleaned.length; i++) {"
"        const c = cleaned[i];"
"        if (q) { if (c === q && cleaned[i - 1] !== '\\\\') q = ''; continue; }"
"        if (c === '\"' || c === \"'\") { q = c; continue; }"
"        if (c === '(') depth++;"
"        else if (c === ')') { if (depth === 0) { end = i; break; } depth--; }"
"      }"
"      if (end === -1) return [];"
"      const base = cleaned.slice(0, idx).trim() || '*';"
"      let needle = cleaned.slice(idx + 10, end).trim();"
"      if ((needle.startsWith('\"') && needle.endsWith('\"')) || (needle.startsWith(\"'\") && needle.endsWith(\"'\"))) needle = needle.slice(1, -1);"
"      const nl = norm(needle).toLowerCase();"
"      const rest = cleaned.slice(end + 1).trim();"
"      const matched = __bwQueryCssDeep(sc, base).filter(el => elemText(el).toLowerCase().includes(nl));"
"      els = rest ? matched.flatMap(el => queryCssWithPseudo(el, rest)) : matched;"
"    } else {"
"      els = __bwQueryCssDeep(sc, cleaned);"
"    }"
"    return wantVis ? els.filter(__bwIsVisible) : els;"
"  };"
"  const parts = splitChain(raw);"
"  let scopes = [root];"
"  for (const step of parts) {"
"    if (step === 'internal:control=enter-frame') {"
"      const docs = [];"
"      for (const sc of scopes) {"
"        try { if (sc && sc.contentDocument) docs.push(sc.contentDocument); } catch {}"
"      }"
"      scopes = docs;"
"      continue;"
"    }"
"    if (step.startsWith('nth=')) {"
"      const n = Number(step.slice(4));"
"      const picked = Number.isInteger(n) ? scopes[n < 0 ? scopes.length + n : n] : undefined;"
"      scopes = picked ? [picked] : [];"
"      continue;"
"    }"
"    if (step === 'visible=true' || step === 'visible=false') {"
"      const want = step === 'visible=true';"
"      scopes = scopes.filter(el => __bwIsVisible(el) === want);"
"      continue;"
"    }"
"    const next = [];"
"    const seen = new Set();"
"    const push = el => { if (el && !seen.has(el)) { seen.add(el); next.push(el); } };"
"    for (const sc of scopes) {"
"      if (step.startsWith('xpath=') || step.startsWith('//') || step.startsWith('..')) {"
"        const xp = step.startsWith('xpath=') ? step.slice(6) : step;"
"        const doc = sc.nodeType === 9 ? sc : sc.ownerDocument;"
"        const it = doc.evaluate(xp, sc, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);"
"        for (let i = 0; i < it.snapshotLength; i++) push(it.snapshotItem(i));"
"      } else if (step.startsWith('data-testid=') || step.startsWith('data-test-id=') || step.startsWith('data-test=') || step.startsWith('id=')) {"
"        const eq = step.indexOf('=');"
"        const attr = step.slice(0, eq);"
"        const v = step.slice(eq + 1);"
"        const css = '[' + attr + '=' + JSON.stringify(v) + ']';"
"        for (const el of __bwQueryCssDeep(sc, css)) push(el);"
"      } else if (step.startsWith('text=')) {"
"        let q = step.slice(5).trim();"
"        const re = parseRegex(q);"
"        const exact = !re && ((q.startsWith('\"') && q.endsWith('\"')) || (q.startsWith(\"'\") && q.endsWith(\"'\")));"
"        if (exact) q = __bwUnescapeStr(q.slice(1, -1));"
"        const qn = norm(q), ql = qn.toLowerCase();"
"        const isMatch = t => re ? re.test(t) : (exact ? t === qn : t.toLowerCase().includes(ql));"
"        for (const r of __bwAllRoots(sc)) {"
"          for (const el of r.querySelectorAll('*')) {"
"            if (el.tagName === 'SCRIPT' || el.tagName === 'STYLE') continue;"
"            const t = elemText(el);"
"            if (isMatch(t)) {"
"              let childHit = false;"
"              for (const c of el.children) { if (isMatch(elemText(c))) { childHit = true; break; } }"
"              if (!childHit) push(el);"
"            }"
"          }"
"        }"
"      } else if (step.startsWith('role=') || step.startsWith('internal:role=')) {"
"        const isInternal = step.startsWith('internal:role=');"
"        const body = isInternal ? step.slice(14) : step.slice(5);"
"        const rmRole = /^([a-z]+)/i.exec(body);"
"        if (!rmRole) throw new Error('InvalidSelectorError: ' + step);"
"        const wantRole = rmRole[1].toLowerCase();"
"        const attrStr = body.slice(rmRole[0].length);"
"        const attrList = [];"
"        { let i = 0; while (i < attrStr.length) {"
"            if (attrStr[i] !== '[') throw new Error('InvalidSelectorError: ' + step);"
"            let j = i + 1, q = '', esc = false, inRe = false;"
"            for (; j < attrStr.length; j++) {"
"              const c = attrStr[j];"
"              if (esc) { esc = false; continue; }"
"              if (c === '\\\\') { esc = true; continue; }"
"              if (q) { if (c === q) q = ''; continue; }"
"              if (inRe) { if (c === '/') inRe = false; continue; }"
"              if (c === '\"' || c === \"'\") { q = c; continue; }"
"              if (c === '/') { inRe = true; continue; }"
"              if (c === ']') break;"
"            }"
"            if (j >= attrStr.length) throw new Error('InvalidSelectorError: ' + step);"
"            attrList.push(attrStr.slice(i + 1, j).trim());"
"            i = j + 1;"
"        } }"
"        let nameSpec = null, wantDisabled = null, wantChecked = null, wantPressed = null, wantExpanded = null, wantSelected = null, wantLevel = null, includeHidden = false;"
"        for (const inner of attrList) {"
"          if (/^name\\s*=/.test(inner)) {"
"            const rest = inner.replace(/^name\\s*=\\s*/, '');"
"            const qm = /^(?:\"((?:\\\\.|[^\"])*)\"|'((?:\\\\.|[^'])*)')([is]?)$/.exec(rest);"
"            const rm = !qm ? parseRegex(rest) : null;"
"            if (qm) { const rawVal = __bwUnescapeStr(qm[1] ?? qm[2]); nameSpec = { val: norm(rawVal), ci: qm[3] === 'i', substr: isInternal && qm[3] === 'i' }; }"
"            else if (rm) { nameSpec = { re: rm }; }"
"            else throw new Error('InvalidSelectorError: ' + step);"
"          } else if (/^disabled(?:=(true|false))?$/.test(inner)) { wantDisabled = !inner.endsWith('false'); }"
"          else if (/^checked(?:=(true|false|\"mixed\"|'mixed'|mixed))?$/.test(inner)) {"
"            if (inner.includes('mixed')) wantChecked = 'mixed'; else wantChecked = inner.endsWith('false') ? 'false' : 'true';"
"          } else if (/^pressed(?:=(true|false|\"mixed\"|'mixed'|mixed))?$/.test(inner)) {"
"            if (inner.includes('mixed')) wantPressed = 'mixed'; else wantPressed = inner.endsWith('false') ? 'false' : 'true';"
"          } else if (/^expanded(?:=(true|false))?$/.test(inner)) { wantExpanded = inner.endsWith('false') ? 'false' : 'true'; }"
"          else if (/^selected(?:=(true|false))?$/.test(inner)) { wantSelected = !inner.endsWith('false'); }"
"          else if (/^level=([1-6])$/.test(inner)) { wantLevel = Number(inner.slice(6)); }"
"          else if (/^include-hidden(?:=(true|false))?$/.test(inner)) { includeHidden = !inner.endsWith('false'); }"
"          else throw new Error('InvalidSelectorError: ' + step);"
"        }"
"        const cand = __bwQueryCssDeep(sc, roleMap[wantRole] || ('[role=\"' + wantRole + '\"]'));"
"        for (const el of cand) {"
"          if (!includeHidden && __bwIsAriaHidden(el)) continue;"
"          if (wantDisabled !== null && (el.matches(':disabled') || Boolean(el.closest('[aria-disabled=\"true\"]'))) !== wantDisabled) continue;"
"          if (wantChecked !== null) {"
"            let actual;"
"            if (el.tagName === 'INPUT' && (el.type === 'checkbox' || el.type === 'radio')) actual = el.indeterminate ? 'mixed' : (el.checked ? 'true' : 'false');"
"            else { const ac = el.getAttribute('aria-checked'); actual = (ac === 'true' || ac === 'mixed') ? ac : 'false'; }"
"            if (actual !== wantChecked) continue;"
"          }"
"          if (wantPressed !== null) {"
"            const ap = el.getAttribute('aria-pressed');"
"            const actual = (ap === 'true' || ap === 'mixed') ? ap : 'false';"
"            if (actual !== wantPressed) continue;"
"          }"
"          if (wantExpanded !== null) {"
"            const ae = el.getAttribute('aria-expanded');"
"            if (ae !== wantExpanded) continue;"
"          }"
"          if (wantSelected !== null && (Boolean(el.selected) || el.getAttribute('aria-selected') === 'true') !== wantSelected) continue;"
"          if (wantLevel !== null) {"
"            const lv = Number(el.getAttribute('aria-level')) || (/^H([1-6])$/.test(el.tagName) ? Number(el.tagName[1]) : 0);"
"            if (lv !== wantLevel) continue;"
"          }"
"          if (nameSpec) {"
"            const lbl = accName(el);"
"            if (nameSpec.re) { if (!nameSpec.re.test(lbl)) continue; }"
"            else if (nameSpec.substr) { if (!lbl.toLowerCase().includes(nameSpec.val.toLowerCase())) continue; }"
"            else if (nameSpec.ci) { if (lbl.toLowerCase() !== nameSpec.val.toLowerCase()) continue; }"
"            else { if (lbl !== nameSpec.val) continue; }"
"          }"
"          push(el);"
"        }"
"      } else {"
"        const css = step.startsWith('css=') ? step.slice(4) : step;"
"        for (const el of queryCssWithPseudo(sc, css)) push(el);"
"      }"
"    }"
"    scopes = next;"
"  }"
"  return scopes;"
"}";

// Resolves a target (either @eN ref OR Playwright/CSS selector) and runs `action_body` with `el` bound
// once `el` reaches `state` ("attached" | "visible" | "enabled"). When `await_promise` is non-zero,
// `action_body` executes inside an `async` function (used for 2-rAF click/hover stability checks).
static BwJson *target_eval_wait_ex(BwSession *s, BwTab *t, const char *target,
                                   const char *state, const char *action_body,
                                   int await_promise, int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return NULL;
    int ref_num = parse_ref_num(target);
    int64_t backend_node_id = 0;
    if (ref_num > 0) {
        if (!t->has_snap) {
            snprintf(err, err_cap, "Unknown ref: e%d; take a snapshot first", ref_num);
            return NULL;
        }
        int found = 0;
        for (size_t i = 0; i < t->last_snap.ref_count; i++) {
            if (t->last_snap.refs[i].ref_num == ref_num) {
                backend_node_id = t->last_snap.refs[i].backend_dom_node_id;
                found = 1;
                break;
            }
        }
        if (!found) {
            snprintf(err, err_cap, "Unknown ref: e%d; take a snapshot first", ref_num);
            return NULL;
        }
    }

    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    int wait_ms = 8;

    if (ref_num > 0) {
        // Resolve backendNodeId -> objectId once per ref operation, callFunctionOn loop, then release
        BwBuf rp;
        bw_buf_init(&rp, 64);
        bw_buf_puts(&rp, "{\"backendNodeId\":");
        bw_buf_put_i64(&rp, backend_node_id);
        bw_buf_putc(&rp, '}');
        BwJson *dr = bw_cdp_call(&s->cdp, t->session_id, "DOM.resolveNode", rp.data, timeout_ms, err, err_cap);
        bw_buf_free(&rp);
        if (!dr) return NULL;
        const char *oid = bw_json_str(bw_json_get(bw_json_get(dr, "object"), "objectId"), NULL);
        if (!oid || !oid[0]) {
            bw_json_free(dr);
            snprintf(err, err_cap, "Ref is no longer available: e%d", ref_num);
            return NULL;
        }
        char oid_copy[256];
        snprintf(oid_copy, sizeof(oid_copy), "%s", oid);
        bw_json_free(dr);

        BwBuf fn;
        bw_buf_init(&fn, strlen(action_body) + 512);
        bw_buf_puts(&fn, await_promise
            ? "async function() { const el = this; if (!el || !el.isConnected) return { ready: false }; const state = "
            : "function() { const el = this; if (!el || !el.isConnected) return { ready: false }; const state = ");
        bw_buf_put_json_cstr(&fn, state);
        bw_buf_puts(&fn, "; if (state !== 'attached') { const rect = el.getBoundingClientRect();"
                         " if (!rect.width || !rect.height || getComputedStyle(el).visibility !== 'visible') return { ready: false };"
                         " if (state === 'enabled' && (el.matches(':disabled') || el.closest('[aria-disabled=\"true\"]'))) return { ready: false };"
                         " } ");
        bw_buf_puts(&fn, action_body);
        bw_buf_puts(&fn, " }");

        BwBuf cp;
        bw_buf_init(&cp, fn.len + 320);
        bw_buf_puts(&cp, "{\"objectId\":");
        bw_buf_put_json_cstr(&cp, oid_copy);
        bw_buf_puts(&cp, await_promise ? ",\"awaitPromise\":true,\"returnByValue\":true,\"functionDeclaration\":" : ",\"returnByValue\":true,\"functionDeclaration\":");
        bw_buf_put_json_cstr(&cp, fn.data);
        bw_buf_putc(&cp, '}');
        bw_buf_free(&fn);

        BwJson *result_val = NULL;
        char last_reason[256] = {0};
        for (;;) {
            if (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud)) {
                snprintf(err, err_cap, "Operation cancelled");
                break;
            }
            BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Runtime.callFunctionOn", cp.data, timeout_ms, err, err_cap);
            if (!r) break;
            if (check_eval_exception(r, err, err_cap)) { bw_json_free(r); break; }
            const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
            if (val && bw_json_bool(bw_json_get(val, "ready"), 0)) {
                result_val = r;
                break;
            }
            const char *rsn = bw_json_str(bw_json_get(val, "reason"), NULL);
            if (rsn && rsn[0]) snprintf(last_reason, sizeof(last_reason), "%s", rsn);
            bw_json_free(r);
            if (timeout_ms > 0 && bw_now_ms() >= until) {
                if (last_reason[0]) snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state, last_reason);
                else snprintf(err, err_cap, "Timed out waiting for target to be %s", state);
                break;
            }
            bw_sleep_ms(wait_ms);
            if (wait_ms < 25) wait_ms *= 2;
        }
        bw_buf_free(&cp);

        // Fire-and-forget releaseObject
        BwBuf rel;
        bw_buf_init(&rel, 300);
        bw_buf_puts(&rel, "{\"objectId\":");
        bw_buf_put_json_cstr(&rel, oid_copy);
        bw_buf_putc(&rel, '}');
        char dummy[64];
        int64_t rid = bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.releaseObject", rel.data, dummy, sizeof(dummy));
        if (rid > 0) bw_cdp_forget_id(&s->cdp, rid);
        bw_buf_free(&rel);
        return result_val;
    }

    // Selector path (single-RTT Runtime.evaluate with strict open Shadow DOM piercing!)
    BwBuf expr;
    bw_buf_init(&expr, strlen(action_body) + 12288);
    bw_buf_puts(&expr, await_promise ? "(async () => { " : "(() => { ");
    if (is_plain_css(target) && !strchr(target, ' ') && !strchr(target, '\t') && !strchr(target, ',')) {
        // Fast strict-mode single-compound CSS across BOTH light DOM and open shadow DOM!
        bw_buf_puts(&expr,
            "const __seen = new Set(); const matches = [];"
            "const __add = el => { if (el && !__seen.has(el)) { __seen.add(el); matches.push(el); } };"
            "for (const m of document.querySelectorAll(");
        bw_buf_put_json_cstr(&expr, target);
        bw_buf_puts(&expr,
            ")) __add(m);"
            "const __walk = r => { for (const x of r.querySelectorAll('*')) { if (x.shadowRoot) { for (const m of x.shadowRoot.querySelectorAll(");
        bw_buf_put_json_cstr(&expr, target);
        bw_buf_puts(&expr,
            ")) __add(m); __walk(x.shadowRoot); } } }; __walk(document);");
    } else {
        bw_buf_puts(&expr, PW_QUERY_JS);
        bw_buf_puts(&expr, " const matches = __bwQuery(document, ");
        bw_buf_put_json_cstr(&expr, target);
        bw_buf_puts(&expr, ");");
    }
    bw_buf_puts(&expr, " if (matches.length > 1) throw new Error('CSS selector matched multiple elements');"
                       " const el = matches[0];"
                       " if (!el || !el.isConnected) return { ready: false };"
                       " const state = ");
    bw_buf_put_json_cstr(&expr, state);
    bw_buf_puts(&expr, "; if (state !== 'attached') { const rect = el.getBoundingClientRect();"
                       " if (!rect.width || !rect.height || getComputedStyle(el).visibility !== 'visible') return { ready: false };"
                       " if (state === 'enabled' && (el.matches(':disabled') || el.closest('[aria-disabled=\"true\"]'))) return { ready: false };"
                       " } ");
    bw_buf_puts(&expr, action_body);
    bw_buf_puts(&expr, " })()");

    BwJson *result_val = NULL;
    char last_reason[256] = {0};
    for (;;) {
        if (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud)) {
            snprintf(err, err_cap, "Operation cancelled");
            break;
        }
        BwJson *r = tab_eval_raw(s, t, expr.data, await_promise, 1, timeout_ms, err, err_cap);
        if (!r) break;
        const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
        if (val && bw_json_bool(bw_json_get(val, "ready"), 0)) {
            result_val = r;
            break;
        }
        const char *rsn = bw_json_str(bw_json_get(val, "reason"), NULL);
        if (rsn && rsn[0]) snprintf(last_reason, sizeof(last_reason), "%s", rsn);
        bw_json_free(r);
        if (timeout_ms > 0 && bw_now_ms() >= until) {
            if (last_reason[0]) snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state, last_reason);
            else snprintf(err, err_cap, "Timed out waiting for target to be %s", state);
            break;
        }
        bw_sleep_ms(wait_ms);
        if (wait_ms < 25) wait_ms *= 2;
    }
    bw_buf_free(&expr);
    return result_val;
}

static BwJson *target_eval_wait(BwSession *s, BwTab *t, const char *target,
                                const char *state, const char *action_body,
                                int timeout_ms, char *err, size_t err_cap) {
    return target_eval_wait_ex(s, t, target, state, action_body, 0, timeout_ms, err, err_cap);
}

// ============================================================================
// Session Lifecycle
// ============================================================================

void bw_engine_init(BwEngine *e, const char *profile_dir) {
    memset(e, 0, sizeof(*e));
    if (profile_dir && profile_dir[0]) {
        snprintf(e->profile_dir, sizeof(e->profile_dir), "%s", profile_dir);
    }
}

static BwSession *engine_find(BwEngine *e, const char *name) {
    for (size_t i = 0; i < e->count; i++) {
        if (strcmp(e->sessions[i]->name, name) == 0) return e->sessions[i];
    }
    return NULL;
}

static void session_destroy(BwSession *s) {
    if (!s) return;
    // For external cdpUrl browsers, dispose ONLY our created browserContext and never kill the browser!
    if (!s->cdp.owns_process && s->cdp.connected && !s->cdp.disconnected &&
        s->has_browser_ctx && s->browser_ctx_id[0]) {
        BwBuf p;
        bw_buf_init(&p, 192);
        bw_buf_puts(&p, "{\"browserContextId\":");
        bw_buf_put_json_cstr(&p, s->browser_ctx_id);
        bw_buf_putc(&p, '}');
        char dummy[128];
        BwJson *r = bw_cdp_call(&s->cdp, NULL, "Target.disposeBrowserContext", p.data, 2000, dummy, sizeof(dummy));
        if (r) bw_json_free(r);
        bw_buf_free(&p);
    }
    bw_cdp_close(&s->cdp);
    for (size_t i = 0; i < s->tab_count; i++) tab_unref(s->tabs[i]);
    free(s->tabs);
    free(s);
}

static int engine_retire(BwEngine *e, const char *name) {
    for (size_t i = 0; i < e->count; i++) {
        if (strcmp(e->sessions[i]->name, name) == 0) {
            BwSession *dead = e->sessions[i];
            for (size_t j = i + 1; j < e->count; j++) e->sessions[j - 1] = e->sessions[j];
            e->count--;
            session_destroy(dead);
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

static int do_open(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    const char *sname = opt_session(params);
    const char *url = bw_json_str(bw_json_get(params, "url"), NULL);
    if (!url || !url[0]) { snprintf(err, err_cap, "Missing required argument: url"); return 0; }
    const char *engine = bw_json_str(bw_json_get(params, "engine"), NULL);
    const char *exec_p = bw_json_str(bw_json_get(params, "executablePath"), NULL);
    const char *cdp_u  = bw_json_str(bw_json_get(params, "cdpUrl"), NULL);
    const char *wait_u = bw_json_str(bw_json_get(params, "waitUntil"), "load");
    int has_headless   = bw_json_has(params, "headless");
    int headless       = has_headless ? bw_json_bool(bw_json_get(params, "headless"), 1) : 1;
    int low_mem        = bw_json_bool(bw_json_get(params, "lowMemory"), 1);
    int timeout_ms     = opt_timeout(params, 30000);

    BwSession *s = engine_find(e, sname);
    if (s && s->cdp.disconnected) {
        engine_retire(e, sname);
        s = NULL;
    }
    if (s) {
        // Match session.js selectionOptions relaunch check!
        int changed = 0;
        if (engine && strcmp(engine, s->opt_engine) != 0) changed = 1;
        if (exec_p && strcmp(exec_p, s->opt_exec) != 0) changed = 1;
        if (cdp_u  && strcmp(cdp_u,  s->opt_cdp_url) != 0) changed = 1;
        if (has_headless && headless != s->opt_headless) changed = 1;
        if (changed) {
            engine_retire(e, sname);
            s = NULL;
        }
    }

    if (!s) {
        s = (BwSession *)calloc(1, sizeof(BwSession));
        if (!s) { snprintf(err, err_cap, "Out of memory"); return 0; }
        snprintf(s->name, sizeof(s->name), "%s", sname);
        snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", engine ? engine : "auto");
        snprintf(s->opt_exec, sizeof(s->opt_exec), "%s", exec_p ? exec_p : "");
        snprintf(s->opt_cdp_url, sizeof(s->opt_cdp_url), "%s", cdp_u ? cdp_u : "");
        s->opt_headless = headless;

        if (!bw_cdp_launch(&s->cdp, s->opt_engine, exec_p, cdp_u, headless, low_mem,
                           e->profile_dir[0] ? e->profile_dir : NULL,
                           NULL, timeout_ms, err, err_cap)) {
            free(s);
            return 0;
        }
        s->owner = e;
        s->cdp.on_event = on_cdp_event;
        s->cdp.event_ud = s;
        s->cdp.cancel_cb = session_cdp_cancel_cb;
        s->cdp.cancel_ud = s;

        // Always use an off-the-record in-memory BrowserContext (matching Playwright newContext()!):
        // Avoids Chromium's ~220ms on-disk SQLite/cache fsync init on first HTTP navigation!
        int64_t id_bc   = bw_cdp_send_async(&s->cdp, NULL, "Target.createBrowserContext",
                                            "{\"disposeOnDetach\":true}", err, err_cap);
        int64_t id_disc = id_bc ? bw_cdp_send_async(&s->cdp, NULL, "Target.setDiscoverTargets",
                                                    "{\"discover\":true}", err, err_cap) : 0;
        BwJson *bc = id_bc   ? bw_cdp_wait_id(&s->cdp, id_bc,   timeout_ms, err, err_cap) : NULL;
        BwJson *dt = id_disc ? bw_cdp_wait_id(&s->cdp, id_disc, timeout_ms, err, err_cap) : NULL;
        if (dt) bw_json_free(dt);
        if (!bc) { session_destroy(s); return 0; }
        const char *bcid = bw_json_str(bw_json_get(bc, "browserContextId"), "");
        snprintf(s->browser_ctx_id, sizeof(s->browser_ctx_id), "%s", bcid);
        s->has_browser_ctx = (bcid[0] != '\0');
        bw_json_free(bc);

        if (e->count == e->cap) {
            size_t nc = e->cap ? e->cap * 2 : 8;
            BwSession **ns = (BwSession **)realloc(e->sessions, nc * sizeof(BwSession *));
            if (!ns) { session_destroy(s); snprintf(err, err_cap, "Out of memory"); return 0; }
            e->sessions = ns;
            e->cap = nc;
        }
        e->sessions[e->count++] = s;
    }

    BwTab *t = session_active_tab(s);
    if (!t) {
        t = session_create_tab(s, "about:blank", timeout_ms, err, err_cap);
        if (!t) return 0;
        s->active_tab = t;
    }
    tab_ref(t);
    int ok = tab_goto(s, t, url, wait_u, timeout_ms, err, err_cap);
    if (ok) write_page_info_json(s, t, NULL, out, timeout_ms);
    tab_unref(t);
    return ok;
}

static void collect_child_frames(const BwJson *node, const char *root_id,
                                 char ids[16][128], int *count) {
    if (!node || *count >= 16) return;
    const BwJson *fr = bw_json_get(node, "frame");
    const char *fid = bw_json_str(bw_json_get(fr, "id"), NULL);
    if (fid && fid[0] && (!root_id || strcmp(fid, root_id) != 0)) {
        snprintf(ids[*count], 128, "%s", fid);
        (*count)++;
    }
    const BwJson *kids = bw_json_get(node, "childFrames");
    if (kids && kids->type == BW_J_ARR) {
        for (size_t i = 0; i < kids->u.arr.len && *count < 16; i++) {
            collect_child_frames(kids->u.arr.items[i], root_id, ids, count);
        }
    }
}

static int do_snapshot(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout(params, 30000);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    int diff = bw_json_bool(bw_json_get(params, "diff"), 0);
    int interactive = bw_json_bool(bw_json_get(params, "interactive"), 0);

    // Pipeline main Accessibility.getFullAXTree + Page.getFrameTree in 1 RTT!
    int64_t id_ax = bw_cdp_send_async(&s->cdp, t->session_id, "Accessibility.getFullAXTree", "{}", err, err_cap);
    char ft_err[128] = {0};
    int64_t id_ft = id_ax ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.getFrameTree", "{}", ft_err, sizeof(ft_err)) : 0;
    BwJson *ax = id_ax ? bw_cdp_wait_id(&s->cdp, id_ax, timeout_ms, err, err_cap) : NULL;
    BwJson *ft = id_ft ? bw_cdp_wait_id(&s->cdp, id_ft, timeout_ms, ft_err, sizeof(ft_err)) : NULL;
    if (!ax) { if (ft) bw_json_free(ft); tab_unref(t); return 0; }

    BwAriaSnapshot curr;
    memset(&curr, 0, sizeof(curr));
    bw_aria_format(bw_json_get(ax, "nodes"), interactive, &curr);
    bw_json_free(ax);

    // Merge same-origin child iframe accessibility trees (if any) in parallel!
    if (ft) {
        const BwJson *ftree = bw_json_get(ft, "frameTree");
        const char *root_fid = bw_json_str(bw_json_get(bw_json_get(ftree, "frame"), "id"), NULL);
        char child_fids[16][128];
        int child_count = 0;
        collect_child_frames(ftree, root_fid, child_fids, &child_count);
        bw_json_free(ft);

        if (child_count > 0) {
            int64_t cids[16];
            for (int i = 0; i < child_count; i++) {
                BwBuf p;
                bw_buf_init(&p, 160);
                bw_buf_puts(&p, "{\"frameId\":");
                bw_buf_put_json_cstr(&p, child_fids[i]);
                bw_buf_putc(&p, '}');
                cids[i] = bw_cdp_send_async(&s->cdp, t->session_id, "Accessibility.getFullAXTree", p.data, ft_err, sizeof(ft_err));
                bw_buf_free(&p);
            }
            for (int i = 0; i < child_count; i++) {
                if (cids[i] <= 0) continue;
                BwJson *cax = bw_cdp_wait_id(&s->cdp, cids[i], timeout_ms, ft_err, sizeof(ft_err));
                if (!cax) continue;
                BwAriaSnapshot sub;
                memset(&sub, 0, sizeof(sub));
                if (bw_aria_format_ex(bw_json_get(cax, "nodes"), interactive,
                                      interactive ? 0 : 1, (int32_t)(curr.ref_count + 1), &sub)) {
                    if (sub.line_count > 0) {
                        if (!bw_aria_append(&curr, &sub)) bw_aria_free(&sub);
                    } else bw_aria_free(&sub);
                }
                bw_json_free(cax);
            }
        }
    }

    BwBuf text;
    bw_buf_init(&text, 2048);
    int is_diff = (diff && t->has_snap);
    int changed = 1;
    if (is_diff) {
        changed = bw_aria_diff(t->last_snap.lines, t->last_snap.line_count,
                               curr.lines, curr.line_count, &text);
    } else {
        bw_aria_join(curr.lines, curr.line_count, &text);
    }

    char title[2048];
    if (curr.root_title) snprintf(title, sizeof(title), "%s", curr.root_title);
    else tab_get_title(s, t, title, sizeof(title), timeout_ms);

    if (t->has_snap) bw_aria_free(&t->last_snap);
    t->last_snap = curr;
    t->has_snap = 1;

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
    bw_buf_puts(out, ",\"refsCount\":");
    bw_buf_put_i64(out, (int64_t)t->last_snap.ref_count);
    bw_buf_putc(out, '}');
    bw_buf_free(&text);
    tab_unref(t);
    return 1;
}

static int do_click(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    if (!target || !target[0]) { tab_unref(t); snprintf(err, err_cap, "Missing target"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    static const char *BODY =
        "const __deepHit = (doc, px, py) => {"
        "  let h = doc.elementFromPoint(px, py), g = 0;"
        "  while (h && h.shadowRoot && g++ < 16) {"
        "    const inner = h.shadowRoot.elementFromPoint(px, py);"
        "    if (!inner || inner === h) break;"
        "    h = inner;"
        "  }"
        "  return h;"
        "};"
        "const __containsDeep = (anc, node) => {"
        "  let cur = node;"
        "  while (cur) {"
        "    if (cur === anc) return true;"
        "    cur = cur.parentNode || (cur.getRootNode && cur.getRootNode().host) || null;"
        "  }"
        "  return false;"
        "};"
        "const __raf = w => new Promise(res => (w || window).requestAnimationFrame(() => res()));"
        "let w0 = el.ownerDocument.defaultView;"
        "while (w0 && w0 !== window.top && w0.frameElement) {"
        "  w0.frameElement.scrollIntoView({ block: 'center', inline: 'center' });"
        "  w0 = w0.parent;"
        "}"
        "el.scrollIntoView({ block: 'center', inline: 'center' });"
        "const rw = el.ownerDocument.defaultView || window;"
        "await __raf(rw);"
        "const r1 = el.getBoundingClientRect();"
        "await __raf(rw);"
        "if (!el.isConnected) return { ready: false, reason: 'Element detached' };"
        "const r = el.getBoundingClientRect();"
        "if (!r.width || !r.height) return { ready: false, reason: 'Target has no visible content' };"
        "if (Math.abs(r1.left - r.left) >= 1 || Math.abs(r1.top - r.top) >= 1 || Math.abs(r1.width - r.width) >= 1 || Math.abs(r1.height - r.height) >= 1) {"
        "  return { ready: false, reason: 'Element is not stable' };"
        "}"
        "const lx = r.left + r.width / 2, ly = r.top + r.height / 2;"
        "const hit = __deepHit(el.ownerDocument, lx, ly);"
        "if (hit !== el && !__containsDeep(el, hit)) return { ready: false, reason: 'Cannot click target: another element obscures it' };"
        "let vx = lx, vy = ly, win = el.ownerDocument.defaultView;"
        "while (win && win !== window.top && win.frameElement) {"
        "  const fe = win.frameElement;"
        "  const fr = fe.getBoundingClientRect();"
        "  const cs = fe.ownerDocument.defaultView.getComputedStyle(fe);"
        "  vx += fr.left + (parseFloat(cs.borderLeftWidth) || 0) + (parseFloat(cs.paddingLeft) || 0);"
        "  vy += fr.top + (parseFloat(cs.borderTopWidth) || 0) + (parseFloat(cs.paddingTop) || 0);"
        "  const fhit = __deepHit(fe.ownerDocument, vx, vy);"
        "  if (fhit !== fe && !__containsDeep(fe, fhit)) return { ready: false, reason: 'Cannot click target: another element obscures it' };"
        "  win = win.parent;"
        "}"
        "return { ready: true, x: vx, y: vy };";
    BwJson *r = target_eval_wait_ex(s, t, target, "enabled", BODY, 1, timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
    double x = bw_json_f64(bw_json_get(val, "x"), 0.0);
    double y = bw_json_f64(bw_json_get(val, "y"), 0.0);
    bw_json_free(r);

    // Pipeline mouseMoved + mousePressed + mouseReleased in ONE burst!
    char p1[160], p2[200], p3[200];
    snprintf(p1, sizeof(p1), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mouseMoved\"}", x, y);
    snprintf(p2, sizeof(p2), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mousePressed\",\"button\":\"left\",\"clickCount\":1}", x, y);
    snprintf(p3, sizeof(p3), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mouseReleased\",\"button\":\"left\",\"clickCount\":1}", x, y);
    int64_t id1 = bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p1, err, err_cap);
    int64_t id2 = id1 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p2, err, err_cap) : 0;
    int64_t id3 = id2 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p3, err, err_cap) : 0;
    if (!id1 || !id2 || !id3) { tab_unref(t); return 0; }
    BwJson *m1 = bw_cdp_wait_id(&s->cdp, id1, timeout_ms, err, err_cap);
    BwJson *m2 = bw_cdp_wait_id(&s->cdp, id2, timeout_ms, err, err_cap);
    BwJson *m3 = bw_cdp_wait_id(&s->cdp, id3, timeout_ms, err, err_cap);
    int ok = (m1 && m2 && m3);
    if (m1) bw_json_free(m1);
    if (m2) bw_json_free(m2);
    if (m3) bw_json_free(m3);
    tab_unref(t);
    return ok;
}

static int do_hover(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    if (!target || !target[0]) { tab_unref(t); snprintf(err, err_cap, "Missing target"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    static const char *BODY =
        "const __deepHit = (doc, px, py) => {"
        "  let h = doc.elementFromPoint(px, py), g = 0;"
        "  while (h && h.shadowRoot && g++ < 16) {"
        "    const inner = h.shadowRoot.elementFromPoint(px, py);"
        "    if (!inner || inner === h) break;"
        "    h = inner;"
        "  }"
        "  return h;"
        "};"
        "const __containsDeep = (anc, node) => {"
        "  let cur = node;"
        "  while (cur) {"
        "    if (cur === anc) return true;"
        "    cur = cur.parentNode || (cur.getRootNode && cur.getRootNode().host) || null;"
        "  }"
        "  return false;"
        "};"
        "const __raf = w => new Promise(res => (w || window).requestAnimationFrame(() => res()));"
        "let w0 = el.ownerDocument.defaultView;"
        "while (w0 && w0 !== window.top && w0.frameElement) {"
        "  w0.frameElement.scrollIntoView({ block: 'center', inline: 'center' });"
        "  w0 = w0.parent;"
        "}"
        "el.scrollIntoView({ block: 'center', inline: 'center' });"
        "const rw = el.ownerDocument.defaultView || window;"
        "await __raf(rw);"
        "const r1 = el.getBoundingClientRect();"
        "await __raf(rw);"
        "if (!el.isConnected) return { ready: false, reason: 'Element detached' };"
        "const r = el.getBoundingClientRect();"
        "if (!r.width || !r.height) return { ready: false, reason: 'Target has no visible content' };"
        "if (Math.abs(r1.left - r.left) >= 1 || Math.abs(r1.top - r.top) >= 1 || Math.abs(r1.width - r.width) >= 1 || Math.abs(r1.height - r.height) >= 1) {"
        "  return { ready: false, reason: 'Element is not stable' };"
        "}"
        "const lx = r.left + r.width / 2, ly = r.top + r.height / 2;"
        "const hit = __deepHit(el.ownerDocument, lx, ly);"
        "if (hit !== el && !__containsDeep(el, hit)) return { ready: false, reason: 'Cannot hover target: another element obscures it' };"
        "let vx = lx, vy = ly, win = el.ownerDocument.defaultView;"
        "while (win && win !== window.top && win.frameElement) {"
        "  const fe = win.frameElement;"
        "  const fr = fe.getBoundingClientRect();"
        "  const cs = fe.ownerDocument.defaultView.getComputedStyle(fe);"
        "  vx += fr.left + (parseFloat(cs.borderLeftWidth) || 0) + (parseFloat(cs.paddingLeft) || 0);"
        "  vy += fr.top + (parseFloat(cs.borderTopWidth) || 0) + (parseFloat(cs.paddingTop) || 0);"
        "  const fhit = __deepHit(fe.ownerDocument, vx, vy);"
        "  if (fhit !== fe && !__containsDeep(fe, fhit)) return { ready: false, reason: 'Cannot hover target: another element obscures it' };"
        "  win = win.parent;"
        "}"
        "return { ready: true, x: vx, y: vy };";
    BwJson *r = target_eval_wait_ex(s, t, target, "visible", BODY, 1, timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
    double x = bw_json_f64(bw_json_get(val, "x"), 0.0);
    double y = bw_json_f64(bw_json_get(val, "y"), 0.0);
    bw_json_free(r);

    char p1[160];
    snprintf(p1, sizeof(p1), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mouseMoved\"}", x, y);
    BwJson *m1 = bw_cdp_call(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p1, timeout_ms, err, err_cap);
    tab_unref(t);
    if (!m1) return 0;
    bw_json_free(m1);
    return 1;
}

static int do_fill(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *value = bw_json_str(bw_json_get(params, "value"), NULL);
    if (!target || !value) { tab_unref(t); snprintf(err, err_cap, "Missing target or value"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    BwBuf body;
    bw_buf_init(&body, strlen(value) + 1024);
    bw_buf_puts(&body,
        "const val = ");
    bw_buf_put_json_cstr(&body, value);
    bw_buf_puts(&body,
        "; const isText = el.isContentEditable || el.matches('textarea, input:not([type]), input:is([type=text], [type=search], [type=url], [type=tel], [type=email], [type=password], [type=number])');"
        "const isDirect = !isText && el.matches('input:is([type=date], [type=time], [type=datetime-local], [type=month], [type=week], [type=color], [type=range])');"
        "if (!isText && !isDirect) throw new Error('Target is not an editable text field');"
        "if (el.readOnly) return { ready: false, reason: 'Element is readonly' };"
        "const isNum = el.localName === 'input' && (el.getAttribute('type') || '').toLowerCase() === 'number';"
        "if (isNum && val !== '' && !/^[+-]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][+-]?\\d+)?$/.test(val)) {"
        "  throw new Error('Cannot type text into input[type=number]');"
        "}"
        "el.focus();"
        "if (isDirect || isNum) {"
        "  const win = el.ownerDocument.defaultView || window;"
        "  const desc = Object.getOwnPropertyDescriptor(win.HTMLInputElement.prototype, 'value');"
        "  if (desc && desc.set) desc.set.call(el, val); else el.value = val;"
        "  el.dispatchEvent(new Event('input', { bubbles: true, composed: true }));"
        "  el.dispatchEvent(new Event('change', { bubbles: true }));"
        "  return { ready: true, directSet: true };"
        "}"
        "if (el.isContentEditable) {"
        "  const doc = el.ownerDocument;"
        "  const range = doc.createRange();"
        "  range.selectNodeContents(el);"
        "  const sel = doc.defaultView.getSelection();"
        "  sel.removeAllRanges();"
        "  sel.addRange(range);"
        "} else el.select();"
        "return { ready: true, directSet: false };");
    BwJson *r = target_eval_wait(s, t, target, "enabled", body.data, timeout_ms, err, err_cap);
    bw_buf_free(&body);
    if (!r) { tab_unref(t); return 0; }
    int direct_set = bw_json_bool(bw_json_get(bw_json_get(bw_json_get(r, "result"), "value"), "directSet"), 0);
    bw_json_free(r);
    if (direct_set) { tab_unref(t); return 1; }

    int ok = 0;
    if (value[0]) {
        BwBuf p;
        bw_buf_init(&p, strlen(value) + 32);
        bw_buf_puts(&p, "{\"text\":");
        bw_buf_put_json_cstr(&p, value);
        bw_buf_putc(&p, '}');
        BwJson *ir = bw_cdp_call(&s->cdp, t->session_id, "Input.insertText", p.data, timeout_ms, err, err_cap);
        bw_buf_free(&p);
        if (ir) { bw_json_free(ir); ok = 1; }
    } else {
        ok = tab_press_chord(s, t, "Delete", timeout_ms, err, err_cap);
    }
    tab_unref(t);
    return ok;
}

static int do_type(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *text = bw_json_str(bw_json_get(params, "text"), NULL);
    if (!target || !text) { tab_unref(t); snprintf(err, err_cap, "Missing target or text"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    BwJson *r = target_eval_wait(s, t, target, "enabled", "el.focus(); return { ready: true };",
                                 timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    bw_json_free(r);
    int ok = tab_type_text_pipelined(s, t, text, timeout_ms, err, err_cap);
    tab_unref(t);
    return ok;
}

static int do_press(BwEngine *e, const BwJson *params, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *key = bw_json_str(bw_json_get(params, "key"), NULL);
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    if (!key || !key[0]) { tab_unref(t); snprintf(err, err_cap, "Missing key"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    if (target && target[0]) {
        BwJson *r = target_eval_wait(s, t, target, "enabled", "el.focus(); return { ready: true };",
                                     timeout_ms, err, err_cap);
        if (!r) { tab_unref(t); return 0; }
        bw_json_free(r);
    }
    int ok = tab_press_chord(s, t, key, timeout_ms, err, err_cap);
    tab_unref(t);
    return ok;
}

static int do_select(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    const char *value = bw_json_str(bw_json_get(params, "value"), NULL);
    if (!target || !value) { tab_unref(t); snprintf(err, err_cap, "Missing target or value"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    BwBuf body;
    bw_buf_init(&body, strlen(value) + 640);
    bw_buf_puts(&body,
        "if (el.localName !== 'select') throw new Error('Target is not a select element');"
        "const v = ");
    bw_buf_put_json_cstr(&body, value);
    bw_buf_puts(&body,
        "; const enabledOpts = [...el.options].filter(o => !o.disabled && !o.closest('optgroup')?.disabled);"
        "const option = enabledOpts.find(o => o.value === v) || enabledOpts.find(o => (o.label || o.textContent || '').trim() === v);"
        "if (!option) return { ready: false, reason: 'No enabled option with value or label: ' + v };"
        "el.selectedIndex = option.index;"
        "el.dispatchEvent(new Event('input', { bubbles: true, composed: true }));"
        "el.dispatchEvent(new Event('change', { bubbles: true }));"
        "return { ready: true, selected: [el.value] };");
    BwJson *r = target_eval_wait(s, t, target, "enabled", body.data, timeout_ms, err, err_cap);
    bw_buf_free(&body);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *sel = bw_json_get(bw_json_get(bw_json_get(r, "result"), "value"), "selected");
    bw_json_serialize(sel, out);
    bw_json_free(r);
    tab_unref(t);
    return 1;
}

static int do_text(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    const char *target = bw_json_str(bw_json_get(params, "target"), NULL);
    if (!target || !target[0]) target = "body";
    int timeout_ms = opt_timeout(params, 30000);

    BwJson *r = target_eval_wait(s, t, target, "attached",
                                 "return { ready: true, text: el.innerText ?? el.textContent ?? '' };",
                                 timeout_ms, err, err_cap);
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
    if (!expr) { tab_unref(t); snprintf(err, err_cap, "Missing expression"); return 0; }
    int timeout_ms = opt_timeout(params, 30000);

    // Evaluate STRICTLY ONCE (never re-execute side-effecting expressions!).
    // Primitives return directly in 1 RTT without objectId; objects serialize safely via callFunctionOn.
    BwJson *r = tab_eval_raw(s, t, expr, 1, 0, timeout_ms, err, err_cap);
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
    BwJson *r3 = bw_cdp_call(&s->cdp, t->session_id, "Runtime.callFunctionOn", cp.data, timeout_ms, err, err_cap);
    bw_buf_free(&cp);

    // Fire-and-forget releaseObject
    BwBuf rel;
    bw_buf_init(&rel, 300);
    bw_buf_puts(&rel, "{\"objectId\":");
    bw_buf_put_json_cstr(&rel, oid_copy);
    bw_buf_putc(&rel, '}');
    char dummy[64];
    int64_t rid = bw_cdp_send_async(&s->cdp, t->session_id, "Runtime.releaseObject", rel.data, dummy, sizeof(dummy));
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
    int timeout_ms = opt_timeout(params, 30000);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    const char *path = bw_json_str(bw_json_get(params, "path"), NULL);
    int full_page = bw_json_bool(bw_json_get(params, "fullPage"), 0);

    BwBuf sp;
    bw_buf_init(&sp, 256);
    bw_buf_puts(&sp, "{\"format\":\"png\"");
    if (full_page) {
        BwJson *lm = bw_cdp_call(&s->cdp, t->session_id, "Page.getLayoutMetrics", "{}", timeout_ms, err, err_cap);
        if (!lm) { bw_buf_free(&sp); tab_unref(t); return 0; }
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
        bw_buf_putc(out, '}');
        return 1;
    }

    bw_buf_puts(out, "{\"base64\":");
    bw_buf_put_json_str(out, dv->u.str.s, dv->u.str.len);
    bw_buf_putc(out, '}');
    bw_json_free(r);
    tab_unref(t);
    return 1;
}

static int do_history_nav(BwEngine *e, const BwJson *params, int offset, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout(params, 30000);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    BwJson *h = bw_cdp_call(&s->cdp, t->session_id, "Page.getNavigationHistory", "{}", timeout_ms, err, err_cap);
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
        BwJson *nr = bw_cdp_call(&s->cdp, t->session_id, "Page.navigateToHistoryEntry", p, timeout_ms, err, err_cap);
        if (!nr) { s->nav_waiting = 0; tab_unref(t); return 0; }
        bw_json_free(nr);
        if (!nav_wait_loop(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }
    }
    write_page_info_json(s, t, NULL, out, timeout_ms);
    tab_unref(t);
    return 1;
}

static int do_reload(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout(params, 30000);
    const char *wait_u = bw_json_str(bw_json_get(params, "waitUntil"), "load");
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    nav_reset(s, t->frame_id, wait_u);
    s->nav_any_match = 1;
    BwJson *r = bw_cdp_call(&s->cdp, t->session_id, "Page.reload", "{}", timeout_ms, err, err_cap);
    if (!r) { s->nav_waiting = 0; tab_unref(t); return 0; }
    bw_json_free(r);
    if (!nav_wait_loop(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }
    write_page_info_json(s, t, NULL, out, timeout_ms);
    tab_unref(t);
    return 1;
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
    int timeout_ms = opt_timeout(params, 30000);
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
    int timeout_ms = opt_timeout(params, 30000);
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
    int timeout_ms = opt_timeout(params, 30000);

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
    if (!sel || !sel[0]) { tab_unref(t); snprintf(err, err_cap, "Invalid wait target"); return 0; }
    BwJson *r = target_eval_wait(s, t, sel, "visible", "return { ready: true };", timeout_ms, err, err_cap);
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
    if (strcmp(method, "click") == 0)        { if (out_has_result) *out_has_result = 0; return do_click(e, params, err_buf, err_cap); }
    if (strcmp(method, "hover") == 0)        { if (out_has_result) *out_has_result = 0; return do_hover(e, params, err_buf, err_cap); }
    if (strcmp(method, "fill") == 0)         { if (out_has_result) *out_has_result = 0; return do_fill(e, params, err_buf, err_cap); }
    if (strcmp(method, "type") == 0)         { if (out_has_result) *out_has_result = 0; return do_type(e, params, err_buf, err_cap); }
    if (strcmp(method, "press") == 0)        { if (out_has_result) *out_has_result = 0; return do_press(e, params, err_buf, err_cap); }
    if (strcmp(method, "select") == 0)       return do_select(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "text") == 0)         return do_text(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "eval") == 0)         return do_eval(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "screenshot") == 0)   return do_screenshot(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "back") == 0)         return do_history_nav(e, params, -1, out_json, err_buf, err_cap);
    if (strcmp(method, "forward") == 0)      return do_history_nav(e, params, 1, out_json, err_buf, err_cap);
    if (strcmp(method, "reload") == 0)       return do_reload(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "tabs") == 0)         return do_tabs(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "newTab") == 0)       return do_new_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "switchTab") == 0)    return do_switch_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "closeTab") == 0)     return do_close_tab(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "wait") == 0)         { if (out_has_result) *out_has_result = 0; return do_wait(e, params, err_buf, err_cap); }
    if (strcmp(method, "status") == 0)       return do_status(e, params, out_json);
    if (strcmp(method, "listSessions") == 0) return do_list_sessions(e, out_json);
    if (strcmp(method, "close") == 0)        return do_close(e, params, out_json);

    snprintf(err_buf, err_cap, "Unknown daemon method: %s", method);
    return 0;
}
