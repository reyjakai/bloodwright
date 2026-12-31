#pragma once

#include "bw_json.h"
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
typedef SOCKET bw_sock_t;
#define BW_BAD_SOCK INVALID_SOCKET
#else
typedef int bw_sock_t;
#define BW_BAD_SOCK (-1)
#endif

typedef enum {
    BW_CDP_NONE = 0,
    BW_CDP_WS,
    BW_CDP_PIPE
} BwCdpTransport;

typedef void (*BwCdpEventCb)(void *userdata, const char *session_id,
                             const char *method, const BwJson *params);
typedef int (*BwCdpCancelCb)(void *userdata);

typedef struct {
    int64_t id;
    char    session_id[128];
    BwJson *result;    // owned; NULL until arrived
    char   *error_msg; // owned if CDP returned error
    int     done;
} BwCdpPending;

typedef struct {
    BwCdpTransport transport;
    int            connected;
    int            disconnected;

    // WebSocket transport
    bw_sock_t      sock;
    BwBuf          rx_raw;
    size_t         rx_off;
    BwBuf          rx_msg;
    BwBuf          ws_frag;
    BwBuf          tx_msg;
    BwBuf          tx_batch;
    int            batch_depth;
    int            ws_frag_op;

    // Pipe transport (Linux --remote-debugging-pipe: fd 3 write, fd 4 read)
    int            pipe_wfd;
    int            pipe_rfd;

    // Spawned browser process (optional; NULL/0 when attached via cdpUrl)
    int            owns_process;
    int            owns_profile;
    int            is_blood;
    char           profile_dir[4096];
#ifdef _WIN32
    HANDLE         proc_handle;
    HANDLE         job_handle;
    HANDLE         iocp_handle;
    int            job_assigned;
    FILETIME       proc_create_time;
    int            has_create_time;
    DWORD          pid;
#else
    int            pid;
#endif

    // RPC multiplexing
    int64_t        next_id;
    BwCdpPending  *pending;
    size_t         pending_len;
    size_t         pending_cap;

    // Event & cancellation callbacks
    BwCdpEventCb   on_event;
    void          *event_ud;
    BwCdpCancelCb  cancel_cb;
    void          *cancel_ud;
} BwCdp;

// Timing helpers
double bw_now_ms(void);
void   bw_sleep_ms(int ms);
void   bw_random_hex(char *out, size_t n_bytes);
void   bw_mkdir_p(const char *path);
void   bw_rmdir_rf(const char *path);

// Bounded background ephemeral profile directory cleanup (opt-in for daemon/MCP; drained cleanly on shutdown)
void   bw_async_rmdir_start(void);
void   bw_async_rmdir_drain_and_stop(void);

// User config loaded from %APPDATA%\bloodwright\config.json or ~/.config/bloodwright/config.json
typedef struct {
    char browser_path[4096];
    char profile[1024];
    char engine[32];
    char cdp_url[8192];
    int  has_headed;
    int  headed;
    int  has_timeout;
    int  timeout_ms;
} BwUserConfig;

void bw_load_user_config(BwUserConfig *out);
int  bw_resolve_persistent_profile(const char *spec, char *out_dir, size_t out_cap,
                                   char *err_buf, size_t err_cap);

// Browser binary discovery (matches launcher.js + skips chrome-headless-shell when headed!)
int bw_discover_browser(const char *engine, const char *exec_override, int headless,
                        char *out_path, size_t out_cap, int *out_is_blood);

// Launch local browser OR attach to cdp_url (ws:// or http://).
// Precondition: `c` MUST be zero-initialized (e.g. via calloc/memset); any pre-set
// `c->cancel_cb` / `c->cancel_ud` is preserved across initialization so launch can be cancelled.
int bw_cdp_launch(BwCdp *c,
                  const char *engine,
                  const char *exec_override,
                  const char *cdp_url,
                  int headless,
                  int low_memory,
                  const char *profile_root,
                  const char *persistent_profile,
                  const char *initial_url,
                  int timeout_ms,
                  char *err_buf, size_t err_cap);

// Launch a shared headless Chromium or Blood Browser host process that exposes a loopback
// WebSocket endpoint for multiple concurrent BwSession clients (each connecting its own WS +
// BrowserContext). Pool teardown shuts down the process group cleanly once all sessions release it.
int bw_cdp_launch_shared_host(BwCdp *host,
                              const char *exe,
                              int is_blood,
                              int low_memory,
                              const char *profile_root,
                              int timeout_ms,
                              char *out_ws_url, size_t ws_cap,
                              char *err_buf, size_t err_cap);

// Returns 1 if the owned browser process is still running, 0 otherwise.
int bw_cdp_host_alive(BwCdp *host);

void bw_cdp_close(BwCdp *c);

// Batch multiple bw_cdp_send_async calls into a single send()/write() syscall.
void bw_cdp_batch_begin(BwCdp *c);
int  bw_cdp_batch_flush(BwCdp *c, char *err_buf, size_t err_cap);
void bw_cdp_batch_abort(BwCdp *c);

// Pipelined async send: queues command and returns its id (>0), or 0 on error.
int64_t bw_cdp_send_async(BwCdp *c, const char *session_id,
                          const char *method, const char *params_json,
                          char *err_buf, size_t err_cap);

// Wait for a previously queued id. Returns owned BwJson* (result object) on success,
// or NULL with err_buf filled on error/timeout/disconnect.
BwJson *bw_cdp_wait_id(BwCdp *c, int64_t id, int timeout_ms,
                       char *err_buf, size_t err_cap);

// Discard/forget a pending id (for fire-and-forget commands like Runtime.releaseObject).
void bw_cdp_forget_id(BwCdp *c, int64_t id);

// Immediately fails all pending CDP requests belonging to `session_id` (e.g. when Target.targetDestroyed fires).
void bw_cdp_fail_session(BwCdp *c, const char *session_id, const char *reason);

// Convenience synchronous send + wait.
BwJson *bw_cdp_call(BwCdp *c, const char *session_id,
                    const char *method, const char *params_json,
                    int timeout_ms, char *err_buf, size_t err_cap);

// Poll for incoming CDP messages/events for up to timeout_ms. Returns 1 if any message
// was processed, 0 on timeout, -1 on disconnect/error.
int bw_cdp_poll(BwCdp *c, int timeout_ms);
