#pragma once

#include "bw_aria.h"
#include "bw_cdp.h"
#include "bw_json.h"
#include <stddef.h>
#include <stdint.h>

#define BW_CONSOLE_RING_CAP 256
#define BW_NET_RING_CAP     256
#define BW_DIALOG_RING_CAP  64
#define BW_MAX_ROUTES       32

typedef struct {
    char   type[32];
    char   message[1024];
    char   default_prompt[512];
    char   url[1024];
    int    accepted;
    char   prompt_text[512];
    double ts;
} BwDialogEntry;

typedef struct {
    int    id;
    char   url_pattern[512];
    char   resource_type[32];
    int    is_fulfill;      // 0 = abort, 1 = fulfill
    int    status;
    char   content_type[128];
    char  *body;
    size_t body_len;
} BwRouteRule;

typedef struct {
    char   level[16];
    char   text[1024];
    double ts;
} BwConsoleEntry;

typedef struct {
    char   req_id[64];
    char   method[16];
    char   url[1024];
    char   resource_type[32];
    int    status;
    char   status_text[64];
    char   mime_type[128];
    char   error_text[256];
    int    failed;
    double ts;
} BwNetEntry;

typedef struct {
    char    target_id[128];
    char    session_id[128];
    char    parent_session_id[128];
    char    url[2048];
    char    title[512];
    char    name[256];
    int     attached_ready;
    int     fetch_enabled;
    int64_t rt_context_id;
    int64_t main_context_id;
} BwOopif;

typedef struct {
    char    frame_id[128];
    int64_t main_context_id;
    int64_t rt_context_id;
} BwFrameCtx;

typedef struct {
    int  start_ref;
    int  end_ref;
    int  is_oopif;        // 1 for out-of-process OOPIF, 0 for main / in-process frame
    int  is_cross_origin; // 1 for either OOPIF or in-process cross-origin iframe
    char frame_id[128];   // stable frameId / OOPIF targetId
} BwRefRange;

typedef struct {
    char            target_id[128];
    char            session_id[128];
    char            frame_id[128];
    char            url[8192];
    char            title[2048];
    int             attached;
    int             closed;
    int             refcount;
    int             is_fresh_target;
    int64_t         rt_context_id;
    int64_t         main_context_id;
    BwAriaSnapshot  last_snap;
    int             has_snap;
    int             last_snap_interactive;
    // Cross-origin iframes (OOPIFs) auto-attached via Target.setAutoAttach (0 bytes until first OOPIF)
    BwOopif        *oopifs;
    size_t          oopif_count;
    size_t          oopif_cap;
    // Same-origin subframe execution context cache (0 bytes until first subframe)
    BwFrameCtx     *frame_ctxs;
    size_t          frame_ctx_count;
    size_t          frame_ctx_cap;
    // Snapshot ref -> frame routing ranges (0 bytes when no OOPIF refs present)
    BwRefRange     *ref_ranges;
    size_t          ref_range_count;
    size_t          ref_range_cap;
    // Lazily allocated per-tab console & network ring buffers (0 bytes until first event)
    BwConsoleEntry *console_ring;
    size_t          console_head;
    size_t          console_count;
    BwNetEntry     *net_ring;
    size_t          net_head;
    size_t          net_count;
    BwDialogEntry  *dialog_ring;
    size_t          dialog_head;
    size_t          dialog_count;
    int             fetch_enabled;
} BwTab;

typedef struct BwEngine BwEngine;
typedef struct BwWarmPool BwWarmPool;
typedef struct BwSharedBrowser BwSharedBrowser;
typedef struct BwSharedBrowserPool BwSharedBrowserPool;

typedef struct {
    char            name[256];
    BwEngine       *owner;
    BwCdp           cdp;
    BwSharedBrowser     *shared_browser;
    BwSharedBrowserPool *shared_pool;
    BwSharedBrowserPool *profile_pool;
    char                 claimed_profile_dir[4096];
    int             has_browser_ctx;
    int             pending_browser_ctx;
    char            browser_ctx_id[128];

    // Selection options used to open this session
    char            opt_engine[32];
    char            opt_exec[4096];
    char            opt_cdp_url[8192];
    char            opt_profile[1024];
    int             opt_headless;

    BwTab         **tabs;
    size_t          tab_count;
    size_t          tab_cap;
    BwTab          *active_tab;

    // Recently closed targetIds (prevents ghost tab resurrection in immediate browser_tabs)
    char            closed_targets[32][128];
    size_t          closed_target_idx;
    size_t          closed_target_count;

    // Navigation wait state (active during goto/reload/back/forward)
    int             nav_waiting;
    int             nav_done;
    char            nav_frame_id[128];
    char            nav_loader_id[128];
    int             nav_want_dcl;
    int             nav_want_commit;
    int             nav_expect_same_doc;
    int             nav_any_match;
    // Buffered events while waiting for Page.navigate reply
    int             nav_seen_load;
    int             nav_seen_dcl;
    int             nav_seen_commit;
    int             nav_seen_same_doc;
    char            nav_last_loader[128];

    // Native dialog auto-handling policy (default: accept beforeunload, dismiss alert/confirm/prompt)
    int             dialog_has_policy;
    int             dialog_accept;
    char            dialog_prompt[512];

    // Native request interception / route mocking table (0 bytes body unless fulfill rule added)
    BwRouteRule     routes[BW_MAX_ROUTES];
    size_t          route_count;
    int             next_route_id;
    int             block_assets;
    // Per-session 11-char random event token replacing "__BW_MEV_01" in motion/runtime scripts
    char            motion_ev[16];
} BwSession;

typedef int (*BwCancelCheckFn)(void *ud, const char *session_name);

struct BwEngine {
    BwSession     **sessions;
    size_t          count;
    size_t          cap;
    char            profile_dir[4096];
    char            default_profile[1024]; // optional trusted persistent profile (e.g. from mcp --profile or config.json)
    BwUserConfig    user_cfg;              // loaded once at engine init (zero per-open disk I/O)
    BwCancelCheckFn cancel_cb;
    void           *cancel_ud;
    BwWarmPool     *warm_pool;    // optional shared standby browser pool (--warm / BLOODWRIGHT_WARM=1)
    BwSharedBrowserPool *shared_pool; // shared headless Chromium host pool across concurrent sessions
};

void bw_engine_init(BwEngine *e, const char *profile_dir);
void bw_engine_init_with_cfg(BwEngine *e, const char *profile_dir, const BwUserConfig *cfg);
void bw_engine_close_all(BwEngine *e);

// Optional shared standby Chromium pool (1 pre-launched headless browser ready for ~10ms open).
BwWarmPool *bw_warm_pool_create(const char *profile_dir, const char *engine_hint);
void        bw_warm_pool_destroy(BwWarmPool *pool);

// Shared headless Chromium host pool: multiplexes concurrent ephemeral sessions onto 1 Chrome process
// with isolated in-memory BrowserContexts and independent per-session WebSocket connections.
BwSharedBrowserPool *bw_shared_pool_create(const char *profile_dir);
void                 bw_shared_pool_set_keep_alive(BwSharedBrowserPool *pool, int keep_alive_ms);
void                 bw_shared_pool_reap_idle(BwSharedBrowserPool *pool);
void                 bw_shared_pool_begin_shutdown(BwSharedBrowserPool *pool);
void                 bw_shared_pool_destroy(BwSharedBrowserPool *pool);

// Dispatches a session method (`open`, `snapshot`, `click`, `fill`, `type`, `press`,
// `hover`, `select`, `text`, `eval`, `screenshot`, `back`, `forward`, `reload`,
// `tabs`, `newTab`, `switchTab`, `closeTab`, `wait`, `console`, `network`, `batch`,
// `status`, `listSessions`, `close`).
// On success: returns 1, writes JSON result into `out_json` (or leaves empty with *out_has_result=0
// when the method returns JS `undefined`).
// On error: returns 0, writes error message into `err_buf`.
int bw_engine_dispatch(BwEngine *e,
                       const char *method,
                       const BwJson *params,
                       BwBuf *out_json,
                       int *out_has_result,
                       char *err_buf, size_t err_cap);
