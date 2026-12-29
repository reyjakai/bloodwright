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
#else
#include <pthread.h>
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
        free(t->console_ring);
        free(t->net_ring);
        free(t);
    }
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

    if (strcmp(method, "Runtime.executionContextCreated") == 0) {
        const BwJson *ctx = bw_json_get(params, "context");
        const BwJson *aux = bw_json_get(ctx, "auxData");
        const char *cname = bw_json_str(bw_json_get(ctx, "name"), "");
        const char *fid = bw_json_str(bw_json_get(aux, "frameId"), "");
        int is_def = bw_json_bool(bw_json_get(aux, "isDefault"), 1);
        int64_t cid = bw_json_i64(bw_json_get(ctx, "id"), 0);
        if (!is_def && cid > 0 && strcmp(cname, "__bw_rt") == 0 &&
            t->frame_id[0] && (!fid[0] || strcmp(fid, t->frame_id) == 0)) {
            t->rt_context_id = cid;
        }
        return;
    }

    if (strcmp(method, "Runtime.executionContextDestroyed") == 0) {
        int64_t cid = bw_json_i64(bw_json_get(params, "executionContextId"), 0);
        if (cid > 0 && cid == t->rt_context_id) t->rt_context_id = 0;
        return;
    }

    if (strcmp(method, "Runtime.executionContextsCleared") == 0) {
        t->rt_context_id = 0;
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
    return (rem > 1.0) ? (int)rem : 1;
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

    // Build addScriptToEvaluateOnNewDocument params JSON (dedicated isolated world on Chromium!)
    BwBuf sp;
    bw_buf_init(&sp, strlen(BW_RUNTIME_JS) + 96);
    bw_buf_puts(&sp, "{\"source\":");
    bw_buf_put_json_cstr(&sp, BW_RUNTIME_JS);
    if (!s->cdp.is_blood) bw_buf_puts(&sp, ",\"worldName\":\"__bw_rt\"");
    bw_buf_putc(&sp, '}');

    // Only fuse Page.navigate into attach on freshly created Chromium targets (where main frameId == targetId)
    int do_fused_nav = (t->is_fresh_target && s->cdp.owns_process && !s->cdp.is_blood &&
                        initial_nav_url && initial_nav_url[0] && strcmp(initial_nav_url, "about:blank") != 0);
    if (do_fused_nav) {
        snprintf(t->frame_id, sizeof(t->frame_id), "%s", t->target_id);
        nav_reset(s, t->frame_id, wait_until);
    }

    // Batch ALL setup commands into ONE single send()/write() syscall and wait for them
    // to finish BEFORE Page.navigate so Network.enable + Runtime.enable + __bw_rt are
    // guaranteed active from byte 0 even on sub-millisecond localhost responses!
    int enable_net = !s->cdp.is_blood;
    bw_cdp_batch_begin(&s->cdp);
    int64_t ids[6] = {0, 0, 0, 0, 0, 0};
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
    }
    prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.addScriptToEvaluateOnNewDocument", sp.data, err, err_cap) : 0;
    ids[n_ids++] = prev_id;
    if (!do_fused_nav) {
        prev_id = prev_id ? bw_cdp_send_async(&s->cdp, t->session_id, "Page.getFrameTree", "{}", err, err_cap) : 0;
        ids[n_ids++] = prev_id;
    }
    bw_buf_free(&sp);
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
    if (!t->attached && t->is_fresh_target && s->cdp.owns_process && !s->cdp.is_blood &&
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
    if (out_ids[0] > 0 && out_ids[1] <= 0) {
        bw_cdp_forget_id(&s->cdp, out_ids[0]);
        out_ids[0] = 0;
        return 0;
    }
    return (out_ids[0] > 0 && out_ids[1] > 0);
}

static int tab_press_chord(BwSession *s, BwTab *t, const char *chord, int timeout_ms, char *err, size_t err_cap) {
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) return 0;
    int64_t ids[2] = {0, 0};
    bw_cdp_batch_begin(&s->cdp);
    if (!queue_key_chord(s, t, chord, ids, err, err_cap)) {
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
static int tab_type_text_pipelined(BwSession *s, BwTab *t, const char *text, int timeout_ms, char *err, size_t err_cap) {
    const unsigned char *p = (const unsigned char *)text;
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    while (*p) {
        int64_t ids[256];
        int n_ids = 0;
        bw_cdp_batch_begin(&s->cdp);
        while (*p && n_ids < 254) {
            if (*p == '\t') {
                // Match Playwright pressSequentially('\t'): insert literal tab char without moving focus!
                int64_t tid = bw_cdp_send_async(&s->cdp, t->session_id, "Input.insertText",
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
            if (!queue_key_chord(s, t, chord, pair, err, err_cap)) {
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
// Pre-Injected Isolated-World Runtime Helper (invisible to page scripts!)
// ============================================================================

static int tab_ensure_rt_world(BwSession *s, BwTab *t, int timeout_ms, char *err, size_t err_cap) {
    if (s->cdp.is_blood) return 1; // blood-browser fallback uses main world
    if (t->rt_context_id > 0) return 1;
    if (!t->frame_id[0]) {
        snprintf(err, err_cap, "Tab has no active main frame");
        return 0;
    }
    BwBuf wp;
    bw_buf_init(&wp, 256);
    bw_buf_puts(&wp, "{\"frameId\":");
    bw_buf_put_json_cstr(&wp, t->frame_id);
    bw_buf_puts(&wp, ",\"worldName\":\"__bw_rt\"}");
    char werr[256] = {0};
    BwJson *wr = bw_cdp_call(&s->cdp, t->session_id, "Page.createIsolatedWorld", wp.data, timeout_ms, werr, sizeof(werr));
    bw_buf_free(&wp);
    if (!wr) {
        // Only fall back to main world if the target browser engine lacks Page.createIsolatedWorld
        if (!s->cdp.disconnected &&
            (strstr(werr, "wasn't found") || strstr(werr, "Method not found") || strstr(werr, "not implemented"))) {
            return 1;
        }
        snprintf(err, err_cap, "%s", werr[0] ? werr : "Page.createIsolatedWorld failed");
        return 0;
    }
    int64_t cid = bw_json_i64(bw_json_get(wr, "executionContextId"), 0);
    bw_json_free(wr);
    if (cid > 0) t->rt_context_id = cid;
    return 1;
}

static BwJson *tab_rt_eval_ensure(BwSession *s, BwTab *t, const char *call_expr,
                                  int await_promise, int timeout_ms, char *err, size_t err_cap) {
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    if (!tab_ensure_attached(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return NULL;
    if (!tab_ensure_rt_world(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return NULL;
    int64_t cid = s->cdp.is_blood ? 0 : t->rt_context_id;
    BwJson *r = tab_eval_ctx(s, t, call_expr, cid, await_promise, 1, rem_timeout_ms(until, timeout_ms), err, err_cap);
    if (!r && cid > 0 && strstr(err, "Cannot find context")) {
        // Navigation raced with cached contextId: refresh isolated world once and retry!
        t->rt_context_id = 0;
        err[0] = '\0';
        if (!tab_ensure_rt_world(s, t, rem_timeout_ms(until, timeout_ms), err, err_cap)) return NULL;
        cid = t->rt_context_id;
        r = tab_eval_ctx(s, t, call_expr, cid, await_promise, 1, rem_timeout_ms(until, timeout_ms), err, err_cap);
    }
    if (!r) return NULL;
    const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
    if (val && bw_json_bool(bw_json_get(val, "__needRt"), 0)) {
        bw_json_free(r);
        // Pre-loaded external cdpUrl tab or about:blank before nav: inject BW_RUNTIME_JS into isolated world!
        BwJson *inj = tab_eval_ctx(s, t, BW_RUNTIME_JS, cid, 0, 0, rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!inj) return NULL;
        bw_json_free(inj);
        r = tab_eval_ctx(s, t, call_expr, cid, await_promise, 1, rem_timeout_ms(until, timeout_ms), err, err_cap);
    }
    return r;
}

static BwJson *tab_rt_wait(BwSession *s, BwTab *t, const char *target,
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
    BwBuf expr;
    bw_buf_init(&expr, strlen(target) + (extra_arg_json ? strlen(extra_arg_json) : 0) + 128);
    bw_buf_puts(&expr, "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.");
    bw_buf_puts(&expr, fn_name);
    bw_buf_putc(&expr, '(');
    bw_buf_put_i64(&expr, ref_num > 0 ? ref_num : 0);
    bw_buf_putc(&expr, ',');
    bw_buf_put_json_cstr(&expr, ref_num > 0 ? "" : target);
    bw_buf_puts(&expr, plain ? ",true" : ",false");
    if (extra_arg_json && extra_arg_json[0]) {
        bw_buf_putc(&expr, ',');
        bw_buf_puts(&expr, extra_arg_json);
    }
    bw_buf_puts(&expr, "):{__needRt:true}");

    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    int wait_ms = 8;
    BwJson *result_val = NULL;
    char last_reason[256] = {0};
    for (;;) {
        if (s->cdp.cancel_cb && s->cdp.cancel_cb(s->cdp.cancel_ud)) {
            snprintf(err, err_cap, "Operation cancelled");
            break;
        }
        BwJson *r = tab_rt_eval_ensure(s, t, expr.data, await_promise, timeout_ms, err, err_cap);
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
            if (last_reason[0]) snprintf(err, err_cap, "Timed out waiting for target to be %s: %s", state_label, last_reason);
            else snprintf(err, err_cap, "Timed out waiting for target to be %s", state_label);
            break;
        }
        bw_sleep_ms(wait_ms);
        if (wait_ms < 25) wait_ms *= 2;
    }
    bw_buf_free(&expr);
    return result_val;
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
                       NULL, 20000, err, sizeof(err))) {
        free(s);
        return NULL;
    }
    s->cdp.on_event = on_cdp_event;
    s->cdp.event_ud = s;
    s->cdp.cancel_cb = warm_pool_cancel_cb;
    s->cdp.cancel_ud = pool;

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
    BwJson *dt = bw_cdp_wait_id(&s->cdp, id_disc, 15000, err, sizeof(err));
    if (dt) bw_json_free(dt);
    else { bw_json_free(bc); session_destroy(s); return NULL; }
    const char *bcid = bw_json_str(bw_json_get(bc, "browserContextId"), "");
    snprintf(s->browser_ctx_id, sizeof(s->browser_ctx_id), "%s", bcid);
    s->has_browser_ctx = (bcid[0] != '\0');
    bw_json_free(bc);

    BwTab *t = session_create_tab(s, "about:blank", 15000, err, sizeof(err));
    if (!t) { session_destroy(s); return NULL; }
    s->active_tab = t;
    if (!tab_ensure_attached(s, t, 15000, err, sizeof(err))) {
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
        while (!pool->shutdown && pool->standby != NULL) {
            SleepConditionVariableCS(&pool->cv, &pool->mu, INFINITE);
        }
        if (pool->shutdown) { LeaveCriticalSection(&pool->mu); break; }
        pool->warming = 1;
        LeaveCriticalSection(&pool->mu);
#else
        pthread_mutex_lock(&pool->mu);
        while (!pool->shutdown && pool->standby != NULL) {
            pthread_cond_wait(&pool->cv, &pool->mu);
        }
        if (pool->shutdown) { pthread_mutex_unlock(&pool->mu); break; }
        pool->warming = 1;
        pthread_mutex_unlock(&pool->mu);
#endif

        BwSession *s = warm_launch_one(pool);

#ifdef _WIN32
        EnterCriticalSection(&pool->mu);
        pool->warming = 0;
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
            clock_gettime(CLOCK_REALTIME, &ts);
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
    pthread_cond_init(&pool->cv, NULL);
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
                                    const char *req_engine, int timeout_ms) {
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
            WakeAllConditionVariable(&pool->cv);
            LeaveCriticalSection(&pool->mu);
            break;
        }
        if (!pool->warming || rem <= 0.0) { LeaveCriticalSection(&pool->mu); break; }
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
            pthread_cond_broadcast(&pool->cv);
            pthread_mutex_unlock(&pool->mu);
            break;
        }
        if (!pool->warming || rem <= 0.0) { pthread_mutex_unlock(&pool->mu); break; }
        long ms = (rem > 25.0) ? 25 : (long)rem + 1;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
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

    if (!s && e->warm_pool && !exec_p && !cdp_u && headless && low_mem) {
        s = bw_warm_pool_take(e->warm_pool, sname, e, engine, timeout_ms);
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

    if (!s) {
        s = (BwSession *)calloc(1, sizeof(BwSession));
        if (!s) { snprintf(err, err_cap, "Out of memory"); return 0; }
        snprintf(s->name, sizeof(s->name), "%s", sname);
        snprintf(s->opt_engine, sizeof(s->opt_engine), "%s", engine ? engine : "auto");
        snprintf(s->opt_exec, sizeof(s->opt_exec), "%s", exec_p ? exec_p : "");
        snprintf(s->opt_cdp_url, sizeof(s->opt_cdp_url), "%s", cdp_u ? cdp_u : "");
        s->opt_headless = headless;
        s->owner = e;
        s->cdp.cancel_cb = session_cdp_cancel_cb;
        s->cdp.cancel_ud = s;

        if (!bw_cdp_launch(&s->cdp, s->opt_engine, exec_p, cdp_u, headless, low_mem,
                           e->profile_dir[0] ? e->profile_dir : NULL,
                           NULL, timeout_ms, err, err_cap)) {
            free(s);
            return 0;
        }
        s->cdp.on_event = on_cdp_event;
        s->cdp.event_ud = s;

        // Always use an off-the-record in-memory BrowserContext (matching Playwright newContext()!):
        // Avoids Chromium's ~220ms on-disk SQLite/cache fsync init on first HTTP navigation!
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
        BwJson *dt = bw_cdp_wait_id(&s->cdp, id_disc, rem_timeout_ms(bc_until, timeout_ms), err, err_cap);
        if (dt) bw_json_free(dt);
        else { bw_json_free(bc); session_destroy(s); return 0; }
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

static int do_snapshot(BwEngine *e, const BwJson *params, BwBuf *out, char *err, size_t err_cap) {
    BwTab *t = NULL;
    BwSession *s = engine_get_active(e, opt_session(params), &t, err, err_cap);
    if (!s) return 0;
    int timeout_ms = opt_timeout(params, 30000);
    if (!tab_ensure_attached(s, t, timeout_ms, err, err_cap)) { tab_unref(t); return 0; }

    int diff = bw_json_bool(bw_json_get(params, "diff"), 0);
    int interactive = bw_json_bool(bw_json_get(params, "interactive"), 0);

    // Ultra-fast in-page ARIA snapshot (15x faster than Accessibility.getFullAXTree & Playwright!)
    // Skips hidden subtrees in O(1), pierces open Shadow DOM & same-origin iframes in 1 RTT!
    const char *snap_expr = interactive
        ? "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.snap(true):{__needRt:true}"
        : "globalThis.__bw_rt_v3?globalThis.__bw_rt_v3.snap(false):{__needRt:true}";
    BwJson *sr = tab_rt_eval_ensure(s, t, snap_expr, 0, timeout_ms, err, err_cap);
    if (!sr) { tab_unref(t); return 0; }

    const BwJson *val = bw_json_get(bw_json_get(sr, "result"), "value");
    const BwJson *jtext = bw_json_get(val, "text");
    const char *snap_text = (jtext && jtext->type == BW_J_STR) ? jtext->u.str.s : "";
    size_t snap_text_len = (jtext && jtext->type == BW_J_STR) ? jtext->u.str.len : 0;
    const char *snap_title = bw_json_str(bw_json_get(val, "title"), "");
    int64_t refs_cnt = bw_json_i64(bw_json_get(val, "refsCount"), 0);

    BwAriaSnapshot curr;
    memset(&curr, 0, sizeof(curr));
    if (snap_text_len > 0) {
        size_t nlines = 1;
        for (size_t i = 0; i < snap_text_len; i++) if (snap_text[i] == '\n') nlines++;
        curr.text_slab = (char *)malloc(snap_text_len + 1);
        curr.lines = (char **)malloc(nlines * sizeof(char *));
        if (!curr.text_slab || !curr.lines) {
            bw_aria_free(&curr);
            bw_json_free(sr);
            tab_unref(t);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }
        memcpy(curr.text_slab, snap_text, snap_text_len);
        curr.text_slab[snap_text_len] = '\0';
        char *line_start = curr.text_slab;
        for (size_t i = 0; i <= snap_text_len; i++) {
            if (i == snap_text_len || curr.text_slab[i] == '\n') {
                curr.text_slab[i] = '\0';
                curr.lines[curr.line_count++] = line_start;
                line_start = curr.text_slab + i + 1;
            }
        }
    }
    curr.ref_count = refs_cnt > 0 ? (size_t)refs_cnt : 0;
    if (snap_title && snap_title[0]) curr.root_title = _strdup(snap_title);

    BwBuf text;
    bw_buf_init(&text, snap_text_len + 64);
    int is_diff = (diff && t->has_snap);
    int changed = 1;
    if (is_diff) {
        changed = bw_aria_diff(t->last_snap.lines, t->last_snap.line_count,
                               curr.lines, curr.line_count, &text);
    } else if (snap_text_len > 0) {
        bw_buf_append(&text, snap_text, snap_text_len);
    }
    bw_json_free(sr);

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

    BwJson *r = tab_rt_wait(s, t, target, "clickPrep", "false", 1, "enabled", timeout_ms, err, err_cap);
    if (!r) { tab_unref(t); return 0; }
    const BwJson *val = bw_json_get(bw_json_get(r, "result"), "value");
    double x = bw_json_f64(bw_json_get(val, "x"), 0.0);
    double y = bw_json_f64(bw_json_get(val, "y"), 0.0);
    bw_json_free(r);

    // Batch mouseMoved + mousePressed + mouseReleased into ONE single send()/write() syscall!
    char p1[160], p2[200], p3[200];
    snprintf(p1, sizeof(p1), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mouseMoved\"}", x, y);
    snprintf(p2, sizeof(p2), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mousePressed\",\"button\":\"left\",\"clickCount\":1}", x, y);
    snprintf(p3, sizeof(p3), "{\"x\":%.2f,\"y\":%.2f,\"type\":\"mouseReleased\",\"button\":\"left\",\"clickCount\":1}", x, y);
    bw_cdp_batch_begin(&s->cdp);
    int64_t id1 = bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p1, err, err_cap);
    int64_t id2 = id1 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p2, err, err_cap) : 0;
    int64_t id3 = id2 ? bw_cdp_send_async(&s->cdp, t->session_id, "Input.dispatchMouseEvent", p3, err, err_cap) : 0;
    if (!id1 || !id2 || !id3) {
        bw_cdp_batch_abort(&s->cdp);
        if (id1 > 0) bw_cdp_forget_id(&s->cdp, id1);
        if (id2 > 0) bw_cdp_forget_id(&s->cdp, id2);
        if (id3 > 0) bw_cdp_forget_id(&s->cdp, id3);
        tab_unref(t);
        return 0;
    }
    if (!bw_cdp_batch_flush(&s->cdp, err, err_cap)) {
        bw_cdp_forget_id(&s->cdp, id1);
        bw_cdp_forget_id(&s->cdp, id2);
        bw_cdp_forget_id(&s->cdp, id3);
        tab_unref(t);
        return 0;
    }
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    int64_t mids[3] = { id1, id2, id3 };
    int ok = 1;
    for (int k = 0; k < 3; k++) {
        BwJson *mk = bw_cdp_wait_id(&s->cdp, mids[k], rem_timeout_ms(until, timeout_ms), err, err_cap);
        if (!mk) {
            for (int j = k + 1; j < 3; j++) bw_cdp_forget_id(&s->cdp, mids[j]);
            ok = 0;
            break;
        }
        bw_json_free(mk);
    }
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

    BwJson *r = tab_rt_wait(s, t, target, "clickPrep", "true", 1, "visible", timeout_ms, err, err_cap);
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

    BwBuf vj;
    bw_buf_init(&vj, strlen(value) + 16);
    bw_buf_put_json_cstr(&vj, value);
    BwJson *r = tab_rt_wait(s, t, target, "fillPrep", vj.data, 0, "enabled", timeout_ms, err, err_cap);
    bw_buf_free(&vj);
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

    BwJson *r = tab_rt_wait(s, t, target, "focusPrep", NULL, 0, "enabled", timeout_ms, err, err_cap);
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
        BwJson *r = tab_rt_wait(s, t, target, "focusPrep", NULL, 0, "enabled", timeout_ms, err, err_cap);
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

    BwBuf vj;
    bw_buf_init(&vj, strlen(value) + 16);
    bw_buf_put_json_cstr(&vj, value);
    BwJson *r = tab_rt_wait(s, t, target, "selectPrep", vj.data, 0, "enabled", timeout_ms, err, err_cap);
    bw_buf_free(&vj);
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

    BwJson *r = tab_rt_wait(s, t, target, "textPrep", NULL, 0, "attached", timeout_ms, err, err_cap);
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
    BwJson *r = tab_rt_wait(s, t, sel, "waitPrep", NULL, 0, "visible", timeout_ms, err, err_cap);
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
    int def_to = opt_timeout(params, 30000);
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
        if (!meth || strcmp(meth, "batch") == 0 ||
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

        // Merge step params with inherited session/timeout (or flat keys if no nested params/arguments)
        BwBuf psrc;
        bw_buf_init(&psrc, 512);
        bw_buf_putc(&psrc, '{');
        int first = 1;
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
                if (!first) bw_buf_putc(&psrc, ',');
                first = 0;
                bw_buf_put_json_cstr(&psrc, key);
                bw_buf_putc(&psrc, ':');
                bw_json_serialize(src_obj->u.obj.pairs[k].val, &psrc);
            }
        }
        if (!step_has_sess && def_sess && def_sess[0]) {
            if (!first) bw_buf_putc(&psrc, ',');
            first = 0;
            bw_buf_puts(&psrc, "\"session\":");
            bw_buf_put_json_cstr(&psrc, def_sess);
        }
        if (!step_has_to && has_def_to) {
            if (!first) bw_buf_putc(&psrc, ',');
            first = 0;
            bw_buf_puts(&psrc, "\"timeout\":");
            bw_buf_put_i64(&psrc, def_to);
        }
        bw_buf_putc(&psrc, '}');

        BwJson *eff = bw_json_parse(psrc.data, psrc.len);
        bw_buf_free(&psrc);
        if (!eff) {
            bw_buf_free(&results_arr);
            snprintf(err, err_cap, "Out of memory");
            return 0;
        }

        BwBuf step_out;
        bw_buf_init(&step_out, 512);
        int has_res = 0;
        char serr[1024] = {0};
        int sok = bw_engine_dispatch(e, meth, eff, &step_out, &has_res, serr, sizeof(serr));
        bw_json_free(eff);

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
    if (strcmp(method, "console") == 0)      return do_console(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "network") == 0)      return do_network(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "batch") == 0)        return do_batch(e, params, out_json, err_buf, err_cap);
    if (strcmp(method, "status") == 0)       return do_status(e, params, out_json);
    if (strcmp(method, "listSessions") == 0) return do_list_sessions(e, out_json);
    if (strcmp(method, "close") == 0)        return do_close(e, params, out_json);

    snprintf(err_buf, err_cap, "Unknown daemon method: %s", method);
    return 0;
}
