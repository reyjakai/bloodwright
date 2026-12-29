#pragma once

#include "bw_aria.h"
#include "bw_cdp.h"
#include "bw_json.h"
#include <stddef.h>
#include <stdint.h>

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
    BwAriaSnapshot  last_snap;
    int             has_snap;
} BwTab;

typedef struct BwEngine BwEngine;

typedef struct {
    char            name[256];
    BwEngine       *owner;
    BwCdp           cdp;
    int             has_browser_ctx;
    char            browser_ctx_id[128];

    // Selection options used to open this session
    char            opt_engine[32];
    char            opt_exec[4096];
    char            opt_cdp_url[8192];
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
} BwSession;

typedef int (*BwCancelCheckFn)(void *ud, const char *session_name);

struct BwEngine {
    BwSession     **sessions;
    size_t          count;
    size_t          cap;
    char            profile_dir[4096];
    BwCancelCheckFn cancel_cb;
    void           *cancel_ud;
};

void bw_engine_init(BwEngine *e, const char *profile_dir);
void bw_engine_close_all(BwEngine *e);

// Dispatches a session method (`open`, `snapshot`, `click`, `fill`, `type`, `press`,
// `hover`, `select`, `text`, `eval`, `screenshot`, `back`, `forward`, `reload`,
// `tabs`, `newTab`, `switchTab`, `closeTab`, `wait`, `listSessions`, `status`, `close`).
// On success: returns 1, writes JSON result into `out_json` (or leaves empty with *out_has_result=0
// when the method returns JS `undefined`).
// On error: returns 0, writes error message into `err_buf`.
int bw_engine_dispatch(BwEngine *e,
                       const char *method,
                       const BwJson *params,
                       BwBuf *out_json,
                       int *out_has_result,
                       char *err_buf, size_t err_cap);
