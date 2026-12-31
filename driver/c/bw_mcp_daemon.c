// bw_mcp_daemon.c — 100% Native C MCP Server & Native Daemon Server for Bloodwright
// Zero Node.js dependency! Sub-millisecond Windows ACLs via Advapi32, TCP_NODELAY / AF_UNIX,
// strict MCP 2024-11-05 & 2025-03-26 JSON-RPC 2.0 compliance & security invariants.

#include "bw_cdp.h"
#include "bw_engine.h"
#include "bw_ipc.h"
#include "bw_json.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <sddl.h>
#include <sys/stat.h>
typedef CRITICAL_SECTION bw_mutex_t;
typedef CONDITION_VARIABLE bw_cond_t;
static void bw_mu_init(bw_mutex_t *m) { InitializeCriticalSection(m); }
static void bw_mu_destroy(bw_mutex_t *m) { DeleteCriticalSection(m); }
static void bw_mu_lock(bw_mutex_t *m) { EnterCriticalSection(m); }
static void bw_mu_unlock(bw_mutex_t *m) { LeaveCriticalSection(m); }
static void bw_cv_init(bw_cond_t *c) { InitializeConditionVariable(c); }
static void bw_cv_destroy(bw_cond_t *c) { (void)c; }
static void bw_cv_signal(bw_cond_t *c) { WakeConditionVariable(c); }
static void bw_cv_broadcast(bw_cond_t *c) { WakeAllConditionVariable(c); }
static void bw_cv_wait(bw_cond_t *c, bw_mutex_t *m) { SleepConditionVariableCS(c, m, INFINITE); }
static void bw_cv_wait_ms(bw_cond_t *c, bw_mutex_t *m, int ms) { SleepConditionVariableCS(c, m, (DWORD)(ms > 0 ? ms : 1)); }
#else
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#define _strdup strdup
typedef pthread_mutex_t bw_mutex_t;
typedef pthread_cond_t bw_cond_t;
static void bw_mu_init(bw_mutex_t *m) { pthread_mutex_init(m, NULL); }
static void bw_mu_destroy(bw_mutex_t *m) { pthread_mutex_destroy(m); }
static void bw_mu_lock(bw_mutex_t *m) { pthread_mutex_lock(m); }
static void bw_mu_unlock(bw_mutex_t *m) { pthread_mutex_unlock(m); }
static void bw_cv_init(bw_cond_t *c) {
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(c, &cattr);
    pthread_condattr_destroy(&cattr);
#else
    pthread_cond_init(c, NULL);
#endif
}
static void bw_cv_destroy(bw_cond_t *c) { pthread_cond_destroy(c); }
static void bw_cv_signal(bw_cond_t *c) { pthread_cond_signal(c); }
static void bw_cv_broadcast(bw_cond_t *c) { pthread_cond_broadcast(c); }
static void bw_cv_wait(bw_cond_t *c, bw_mutex_t *m) { pthread_cond_wait(c, m); }
static void bw_cv_wait_ms(bw_cond_t *c, bw_mutex_t *m, int ms) {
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
    pthread_cond_timedwait(c, m, &ts);
}
#endif

#define BW_APP_VERSION "0.12.0"
#define BW_MAX_LINE_BYTES 1048576
#define BW_MAX_BATCH_SIZE 32
#define BW_MAX_IN_FLIGHT  16
#define BW_MCP_WORKERS    8
#define BW_MCP_MAX_SESSIONS 64
#define BW_DAEMON_WORKERS 16
#define BW_DAEMON_MAX_SESSIONS 64
#define BW_DAEMON_MAX_IN_FLIGHT 64
#ifdef _WIN32
#define BW_MAX_DAEMON_CLIENTS 62
#else
#define BW_MAX_DAEMON_CLIENTS 64
#endif

static volatile sig_atomic_t g_stop_requested = 0;

static void on_term_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

static int parse_keep_alive_ms_env(int default_ms) {
    const char *v = getenv("BLOODWRIGHT_KEEP_ALIVE_MS");
    if (!v) return default_ms;
    while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
    if (!isdigit((unsigned char)*v)) return default_ms;
    errno = 0;
    char *ep = NULL;
    long long ms = strtoll(v, &ep, 10);
    if (!ep || ep == v || errno == ERANGE || ms < 0) return default_ms;
    while (*ep == ' ' || *ep == '\t' || *ep == '\r' || *ep == '\n') ep++;
    if (*ep != '\0') return default_ms;
    if (ms > 600000) ms = 600000;
    return (int)ms;
}

// ============================================================================
// MCP Tool Definitions (24 native MCP tools: full 20-tool Playwright parity
// plus browser_frames, browser_console, browser_network, and browser_batch)
// ============================================================================

static const char *MCP_TOOLS_LIST_JSON =
"{\"tools\":["
"{\"name\":\"browser_open\",\"description\":\"Open a URL in a new or existing browser session.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"url\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"URL to open (http:, https:, about:blank, or file: inside BLOODWRIGHT_MCP_OUTPUT_DIR / working directory).\"},"
  "\"engine\":{\"type\":\"string\",\"maxLength\":65536,\"enum\":[\"auto\",\"blood\",\"chromium\"],\"description\":\"Browser engine to launch (auto, blood, or chromium).\"},"
  "\"waitUntil\":{\"type\":\"string\",\"maxLength\":65536,\"enum\":[\"load\",\"domcontentloaded\",\"commit\"],\"description\":\"Navigation lifecycle event to wait for before returning.\"},"
  "\"executablePath\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"Explicit path to a browser executable.\"},"
  "\"cdpUrl\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"Existing Chrome DevTools Protocol HTTP or WebSocket endpoint URL to attach to, or 'auto' to attach to a running local Chrome/Edge/Brave with remote debugging enabled (shares signed-in session/cookies).\"},"
  "\"headless\":{\"type\":\"boolean\",\"description\":\"Run the browser without a visible window (default true).\"},"
  "\"lowMemory\":{\"type\":\"boolean\",\"description\":\"Enable low-memory browser flags (default true).\"},"
  "\"blockAssets\":{\"type\":\"boolean\",\"description\":\"Block images, fonts, media, and common analytics/trackers natively in CDP for maximum page-load speed (default false).\"},"
  "\"timeout\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647,\"description\":\"Milliseconds; 0 disables the timeout.\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') in the same round-trip.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"url\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_snapshot\",\"description\":\"Read an ARIA snapshot (including cross-origin iframes with unified @eN refs) as structured JSON ({session, url, title, snapshot, snapshotIsDiff, snapshotChanged, interactive, refsCount}). Use refs such as @e1 in later actions.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"diff\":{\"type\":\"boolean\",\"description\":\"Return only changes since the last snapshot of this tab (inherits previous interactive mode if interactive is omitted).\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"Show only interactive elements (for diff: true, inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_click\",\"description\":\"Click an element (or viewport coordinates x, y). Supports force click for overlay/canvas surfaces and cross-origin frames.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector. Optional when x and y are provided.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"force\":{\"type\":\"boolean\",\"description\":\"Bypass actionability/overlay checks and click element center directly.\"},"
  "\"x\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"description\":\"Viewport X coordinate in CSS pixels (use together with y for coordinate click).\"},"
  "\"y\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"description\":\"Viewport Y coordinate in CSS pixels (use together with x for coordinate click).\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after clicking.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_fill\",\"description\":\"Replace the value of an input.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"value\":{\"type\":\"string\",\"maxLength\":65536,\"description\":\"Value to set on the input, textarea, or editable element.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after filling.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"value\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_type\",\"description\":\"Type text into an element one key at a time.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"text\":{\"type\":\"string\",\"maxLength\":65536,\"description\":\"Text to type sequentially into the target element.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after typing.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"text\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_press\",\"description\":\"Press a key in a target or in the active page.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"key\":{\"type\":\"string\",\"maxLength\":65536,\"description\":\"Key name or chord (e.g. Enter, Tab, ArrowDown, Control+a).\"},"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after pressing.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"key\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_hover\",\"description\":\"Hover over an element (or viewport coordinates x, y).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector. Optional when x and y are provided.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"force\":{\"type\":\"boolean\",\"description\":\"Bypass visibility/overlay checks and hover element center directly.\"},"
  "\"x\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"description\":\"Viewport X coordinate in CSS pixels (use together with y).\"},"
  "\"y\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"description\":\"Viewport Y coordinate in CSS pixels (use together with x).\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after hovering.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_select\",\"description\":\"Select an option by value or label.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"value\":{\"type\":\"string\",\"maxLength\":65536,\"description\":\"Option value attribute or visible label to select.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after selecting.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"value\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_text\",\"description\":\"Read visible text from an element or the page.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_eval\",\"description\":\"Evaluate a JavaScript expression in the active page or a specific same-origin/cross-origin frame.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"expression\":{\"type\":\"string\",\"maxLength\":65536,\"description\":\"JavaScript expression to evaluate.\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"expression\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_screenshot\",\"description\":\"Capture the active page as a PNG or save it to a path. Supports Set-of-Mark ref badge overlays (annotate: true).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"path\":{\"type\":\"string\",\"maxLength\":4096,\"description\":\"Output file path inside BLOODWRIGHT_MCP_OUTPUT_DIR (or current working directory). Omit to return an inline PNG image.\"},"
  "\"fullPage\":{\"type\":\"boolean\",\"description\":\"Capture the full scrollable page instead of only the viewport.\"},"
  "\"annotate\":{\"type\":\"boolean\",\"description\":\"Overlay crisp Set-of-Mark [e1]/[e2] ref badges onto visible interactive elements before capture and remove cleanly afterwards.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_tabs\",\"description\":\"List tabs in a browser session.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_frames\",\"description\":\"List all frames (main, same-origin, and cross-origin OOPIF iframes) in the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_new_tab\",\"description\":\"Open and activate a new tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"url\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"Optional URL to open in the new tab (http:, https:, about:blank, or file: inside BLOODWRIGHT_MCP_OUTPUT_DIR / working directory).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_switch_tab\",\"description\":\"Activate a tab by its zero-based index.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"index\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Zero-based tab index.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"index\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_close_tab\",\"description\":\"Close a tab by index, or close the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"index\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Zero-based tab index.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_back\",\"description\":\"Navigate back in the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after navigating back.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_forward\",\"description\":\"Navigate forward in the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after navigating forward.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_reload\",\"description\":\"Reload the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"snapshot\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"full\",\"diff\"],\"description\":\"Optionally capture and return a fused ARIA snapshot ('full' or 'diff') after reloading.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"When snapshot is set, include only interactive elements (for 'diff', inherits the previous snapshot's interactive mode if omitted).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_wait\",\"description\":\"Wait for a duration in milliseconds or until an element is visible.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"description\":\"Snapshot ref/Playwright selector to wait for, or duration in milliseconds.\",\"anyOf\":[{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647,\"description\":\"Duration to wait in milliseconds.\"}]},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"timeout\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647,\"description\":\"Milliseconds; 0 disables the timeout.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_close\",\"description\":\"Close a browser session and all of its tabs.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_console\",\"description\":\"Read captured browser console messages and uncaught page exceptions from the active tab ring buffer.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"level\":{\"type\":\"string\",\"maxLength\":32,\"enum\":[\"all\",\"error\",\"warning\",\"info\",\"log\",\"debug\"],\"description\":\"Filter messages by console level (default all).\"},"
  "\"clear\":{\"type\":\"boolean\",\"description\":\"Clear the console ring buffer after reading (default false).\"},"
  "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":256,\"description\":\"Maximum number of most-recent entries to return (default 100).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_network\",\"description\":\"Read captured network requests and HTTP responses/failures from the active tab ring buffer.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"filter\":{\"type\":\"string\",\"maxLength\":32,\"enum\":[\"all\",\"errors\",\"4xx\",\"5xx\",\"failed\"],\"description\":\"Filter requests by status or failure (default all).\"},"
  "\"clear\":{\"type\":\"boolean\",\"description\":\"Clear the network ring buffer after reading (default false).\"},"
  "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":256,\"description\":\"Maximum number of most-recent entries to return (default 100).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_route\",\"description\":\"Block or mock network requests natively in CDP (zero-overhead Network.setBlockedURLs for pure abort rules, native C Fetch interception for fulfill mocks and resourceType filters).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"action\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"add\",\"remove\",\"clear\",\"list\"],\"description\":\"Route action (default add when urlPattern is provided, else list).\"},"
  "\"id\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2147483647,\"description\":\"Route ID to remove when action is remove.\"},"
  "\"urlPattern\":{\"type\":\"string\",\"maxLength\":512,\"description\":\"URL glob pattern to match (e.g. '*analytics*', '*/api/users*', '*.png').\"},"
  "\"resourceType\":{\"type\":\"string\",\"maxLength\":32,\"description\":\"Optional CDP resourceType filter (e.g. Image, Font, Script, XHR, Fetch, Stylesheet, Media).\"},"
  "\"mode\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"abort\",\"fulfill\"],\"description\":\"Whether to abort matching requests (default) or fulfill them with a mock response.\"},"
  "\"status\":{\"type\":\"integer\",\"minimum\":100,\"maximum\":599,\"description\":\"HTTP status code for fulfill mode (default 200).\"},"
  "\"contentType\":{\"type\":\"string\",\"maxLength\":128,\"description\":\"Content-Type header for fulfill mode (default text/plain; charset=utf-8).\"},"
  "\"body\":{\"type\":\"string\",\"maxLength\":524288,\"description\":\"Response body string for fulfill mode (max 512 KiB).\"},"
  "\"blockAssets\":{\"type\":\"boolean\",\"description\":\"Enable or disable built-in image/font/media/tracker blocking on this session.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_dialog\",\"description\":\"Inspect captured JavaScript dialogs (alert/confirm/prompt/beforeunload) or configure auto-accept/dismiss/promptText policy.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"action\":{\"type\":\"string\",\"maxLength\":16,\"enum\":[\"list\",\"clear\",\"configure\"],\"description\":\"Dialog action (default configure when accept/reset is given, else list).\"},"
  "\"accept\":{\"type\":\"boolean\",\"description\":\"Auto-accept (true) or dismiss (false) future JavaScript dialogs.\"},"
  "\"promptText\":{\"type\":\"string\",\"maxLength\":512,\"description\":\"Text to supply when accepting prompt() dialogs.\"},"
  "\"reset\":{\"type\":\"boolean\",\"description\":\"Reset to default Playwright policy (accept beforeunload, dismiss alert/confirm/prompt).\"},"
  "\"clear\":{\"type\":\"boolean\",\"description\":\"Clear the dialog ring buffer after reading.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_upload\",\"description\":\"Attach local file(s) inside BLOODWRIGHT_MCP_OUTPUT_DIR (or current working directory) to an <input type='file'> element via CDP DOM.setFileInputFiles.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector matching an <input type='file'>.\"},"
  "\"files\":{\"type\":\"array\",\"maxItems\":64,\"items\":{\"type\":\"string\",\"maxLength\":4096},\"description\":\"Array of file paths inside the allowed MCP directory (empty array clears selection).\"},"
  "\"frame\":{\"type\":\"string\",\"maxLength\":2048,\"description\":\"Optional frame index, id, name, URL substring, or iframe CSS selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"files\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_batch\",\"description\":\"Execute up to 64 browser tool steps sequentially in a single MCP round-trip with full argument and security validation. Inline browser_screenshot steps (without path) are returned as separate MCP image content blocks instead of raw base64 inside the JSON text payload.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"steps\":{\"type\":\"array\",\"minItems\":1,\"maxItems\":64,\"description\":\"Ordered list of {tool, arguments} steps to execute.\",\"items\":{\"type\":\"object\",\"properties\":{"
    "\"tool\":{\"type\":\"string\",\"maxLength\":64,\"description\":\"MCP tool name (e.g. browser_open, browser_click, browser_snapshot). Nested browser_batch is forbidden.\"},"
    "\"arguments\":{\"type\":\"object\",\"description\":\"Arguments object for the tool.\"}"
  "},\"required\":[\"tool\"],\"additionalProperties\":false}},"
  "\"stopOnError\":{\"type\":\"boolean\",\"description\":\"Stop executing remaining steps on the first error (default true).\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session shared by all steps in the batch.\"}"
"},\"required\":[\"steps\"],\"additionalProperties\":false}}"
"]}";

// ============================================================================
// MCP Security & Argument Validation (exact match with packages/bloodwright/mcp.js)
// ============================================================================

static int str_ieq_prefix(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

static int validate_screenshot_path(const char *raw_path, size_t raw_len, const char *root_dir,
                                    char *out_path, size_t out_cap, char *err, size_t err_cap);

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Allows file:///... and file://localhost/... URLs ONLY when their decoded, canonicalized
// filesystem path resolves strictly inside the allowed MCP output directory (no traversal,
// no symlinks/junctions escaping root, no UNC hosts, no directories).
static int validate_file_url_inside_root(const char *val, const char *root_dir) {
    if (!val || !root_dir || !root_dir[0]) return 0;
    if (!str_ieq_prefix(val, "file://")) return 0;
    const char *p = val + 7;
    if (*p == '/') {
        // file:///... (empty host)
    } else if (str_ieq_prefix(p, "localhost/")) {
        p += 9; // points to '/'
    } else {
        return 0; // reject remote / UNC / non-localhost host
    }
    // Truncate at optional ?query or #fragment
    const char *end = p;
    while (*end && *end != '?' && *end != '#') end++;

    char decoded[4096];
    size_t dlen = 0;
    for (const char *s = p; s < end; s++) {
        unsigned char ch;
        if (*s == '%') {
            if (s + 2 >= end) return 0;
            int hi = hex_val(s[1]), lo = hex_val(s[2]);
            if (hi < 0 || lo < 0) return 0;
            ch = (unsigned char)((hi << 4) | lo);
            s += 2;
        } else {
            ch = (unsigned char)*s;
        }
        if (ch < 0x20 || ch == 0x7f) return 0; // reject NUL and control chars
        if (dlen + 1 >= sizeof(decoded)) return 0;
        decoded[dlen++] = (char)ch;
    }
    decoded[dlen] = '\0';
    if (dlen == 0) return 0;

    char fs_path[4096];
#ifdef _WIN32
    // Expect /C:/... on Windows; reject UNC //host/... or drive-less paths
    if (dlen < 4 || decoded[0] != '/' || !isalpha((unsigned char)decoded[1]) ||
        decoded[2] != ':' || (decoded[3] != '/' && decoded[3] != '\\')) {
        return 0;
    }
    size_t flen = dlen - 1;
    for (size_t i = 0; i < flen; i++) {
        char c = decoded[i + 1];
        fs_path[i] = (c == '/') ? '\\' : c;
    }
    fs_path[flen] = '\0';
#else
    if (decoded[0] != '/') return 0;
    memcpy(fs_path, decoded, dlen + 1);
    size_t flen = dlen;
#endif
    char safe_out[4096] = {0};
    char dummy[256] = {0};
    return validate_screenshot_path(fs_path, flen, root_dir, safe_out, sizeof(safe_out), dummy, sizeof(dummy));
}

static int validate_mcp_url(const char *val, size_t val_len, const char *field,
                            int allow_unsafe, const char *output_dir, char *err, size_t err_cap) {
    if (!val || val_len == 0 || !val[0] || memchr(val, '\0', val_len) != NULL) {
        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
        return 0;
    }
    int is_cdp = (strcmp(field, "cdpUrl") == 0);
    if (is_cdp && strcmp(val, "auto") == 0) {
        return 1;
    }
    // Reject any whitespace or ASCII control characters anywhere in URL
    for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
        if (*p <= 0x20 || *p == 0x7f) {
            snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
            return 0;
        }
    }
    const char *colon = strchr(val, ':');
    if (!colon || colon == val || !isalpha((unsigned char)val[0])) {
        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
        return 0;
    }
    for (const char *p = val + 1; p < colon; p++) {
        if (!isalnum((unsigned char)*p) && *p != '+' && *p != '-' && *p != '.') {
            snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
            return 0;
        }
    }
    int is_http = str_ieq_prefix(val, "http://") || str_ieq_prefix(val, "https://");
    int is_ws   = str_ieq_prefix(val, "ws://") || str_ieq_prefix(val, "wss://");
    int is_file = str_ieq_prefix(val, "file:");
    if (is_http || is_ws) {
        const char *auth = strstr(val, "://") + 3;
        const char *auth_end = auth;
        while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') auth_end++;
        if (auth_end == auth) {
            snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
            return 0;
        }
        // Strip optional userinfo@
        const char *at = memchr(auth, '@', (size_t)(auth_end - auth));
        const char *host = at ? at + 1 : auth;
        if (host >= auth_end) {
            snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
            return 0;
        }
        const char *port_p = NULL;
        if (*host == '[') {
            const char *rb = memchr(host, ']', (size_t)(auth_end - host));
            if (!rb || rb == host + 1) {
                snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
                return 0;
            }
            if (rb + 1 < auth_end) {
                if (rb[1] != ':') { snprintf(err, err_cap, "Invalid URL for tool argument: %s", field); return 0; }
                port_p = rb + 2;
            }
        } else {
            const char *c = memchr(host, ':', (size_t)(auth_end - host));
            const char *hend = c ? c : auth_end;
            if (hend == host) { snprintf(err, err_cap, "Invalid URL for tool argument: %s", field); return 0; }
            for (const char *p = host; p < hend; p++) {
                if (!isalnum((unsigned char)*p) && *p != '-' && *p != '.' && *p != '_') {
                    snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
                    return 0;
                }
            }
            if (c) port_p = c + 1;
        }
        if (port_p) {
            if (port_p == auth_end) {
                // empty port like http://example.com:/ is valid in WHATWG URL
            } else {
                long pv = 0;
                for (const char *p = port_p; p < auth_end; p++) {
                    if (!isdigit((unsigned char)*p)) {
                        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
                        return 0;
                    }
                    pv = pv * 10 + (*p - '0');
                    if (pv > 65535) {
                        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
                        return 0;
                    }
                }
            }
        }
    }
    if (allow_unsafe) return 1;
    if (is_http) return 1;
    if (is_cdp) {
        if (is_ws) return 1;
        snprintf(err, err_cap, "URL scheme not allowed for %s: use http:, https:, ws:, wss:, or 'auto'", field);
        return 0;
    }
    if (strcmp(val, "about:blank") == 0) return 1;
    if (is_file) {
        if (validate_file_url_inside_root(val, output_dir)) return 1;
        snprintf(err, err_cap,
                 "URL scheme not allowed for %s: file:// URLs are only allowed for files inside the MCP output directory "
                 "(set BLOODWRIGHT_MCP_OUTPUT_DIR or BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS=1); otherwise use http:, https:, or about:blank",
                 field);
        return 0;
    }
    snprintf(err, err_cap, "URL scheme not allowed for %s: use http:, https:, about:blank, or file: inside the MCP output directory", field);
    return 0;
}

static int path_is_inside(const char *root, const char *cand) {
    size_t rl = strlen(root);
    while (rl > 1 && (root[rl - 1] == '/' || root[rl - 1] == '\\')) rl--;
    size_t cl = strlen(cand);
    if (cl < rl) return 0;
#ifdef _WIN32
    for (size_t i = 0; i < rl; i++) {
        char a = (root[i] == '/') ? '\\' : (char)tolower((unsigned char)root[i]);
        char b = (cand[i] == '/') ? '\\' : (char)tolower((unsigned char)cand[i]);
        if (a != b) return 0;
    }
    if (cl == rl) return 1;
    return (cand[rl] == '\\' || cand[rl] == '/');
#else
    if (memcmp(root, cand, rl) != 0) return 0;
    if (cl == rl) return 1;
    return (cand[rl] == '/');
#endif
}

static int canonicalize_existing_or_parent(const char *path, char *out, size_t cap) {
#ifdef _WIN32
    DWORD raw_attr = GetFileAttributesA(path);
    if (raw_attr != INVALID_FILE_ATTRIBUTES && (raw_attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        // Follow valid reparse targets via CreateFileA below; reject dangling symlinks/junctions!
        HANDLE rh = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (rh == INVALID_HANDLE_VALUE) return 0;
        CloseHandle(rh);
    }
    HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char tmp[4096];
        DWORD n = GetFinalPathNameByHandleA(h, tmp, (DWORD)sizeof(tmp), FILE_NAME_NORMALIZED);
        CloseHandle(h);
        if (n > 0 && n < sizeof(tmp)) {
            const char *p = tmp;
            if (strncmp(p, "\\\\?\\UNC\\", 8) == 0) {
                snprintf(out, cap, "\\\\%s", p + 8);
            } else if (strncmp(p, "\\\\?\\", 4) == 0) {
                snprintf(out, cap, "%s", p + 4);
            } else {
                snprintf(out, cap, "%s", p);
            }
            return 1;
        }
    }
    // Walk up to existing parent
    char parent[4096];
    snprintf(parent, sizeof(parent), "%s", path);
    char *sep = strrchr(parent, '\\');
    char *sep2 = strrchr(parent, '/');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
    if (!sep || sep == parent || (sep == parent + 2 && parent[1] == ':')) {
        DWORD n = GetFullPathNameA(path, (DWORD)cap, out, NULL);
        return (n > 0 && n < cap);
    }
    char base[512];
    snprintf(base, sizeof(base), "%s", sep + 1);
    *sep = '\0';
    char cp[4096];
    if (!canonicalize_existing_or_parent(parent, cp, sizeof(cp))) return 0;
    snprintf(out, cap, "%s\\%s", cp, base);
    return 1;
#else
    char tmp[PATH_MAX];
    if (realpath(path, tmp)) {
        snprintf(out, cap, "%s", tmp);
        return 1;
    }
    if (errno != ENOENT) return 0;
    struct stat lst;
    if (lstat(path, &lst) == 0) return 0; // dangling symlink!
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", path);
    char *sep = strrchr(parent, '/');
    if (!sep) return 0;
    char base[256];
    snprintf(base, sizeof(base), "%s", sep + 1);
    if (sep == parent) {
        snprintf(out, cap, "/%s", base);
        return 1;
    }
    *sep = '\0';
    char cp[PATH_MAX];
    if (!canonicalize_existing_or_parent(parent, cp, sizeof(cp))) return 0;
    snprintf(out, cap, "%s/%s", cp, base);
    return 1;
#endif
}

static int is_win_reserved_device_seg(const char *seg) {
    if (strcmp(seg, "con") == 0 || strcmp(seg, "prn") == 0 ||
        strcmp(seg, "aux") == 0 || strcmp(seg, "nul") == 0) return 1;
    if (strncmp(seg, "com", 3) == 0 || strncmp(seg, "lpt", 3) == 0) {
        const unsigned char *s = (const unsigned char *)(seg + 3);
        // ASCII 1..9
        if (s[0] >= '1' && s[0] <= '9' && s[1] == '\0') return 1;
        // UTF-8 superscripts ¹ (C2 B9), ² (C2 B2), ³ (C2 B3)
        if (s[0] == 0xC2 && (s[1] == 0xB9 || s[1] == 0xB2 || s[1] == 0xB3) && s[2] == '\0') return 1;
    }
    return 0;
}

static int validate_screenshot_path(const char *raw_path, size_t raw_len, const char *root_dir,
                                    char *out_path, size_t out_cap, char *err, size_t err_cap) {
    static const char *MSG = "Screenshot path must be a file inside the MCP output directory";
    if (!raw_path || raw_len == 0 || memchr(raw_path, '\0', raw_len) != NULL) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }
    // Reject trailing directory slash
    if (raw_path[raw_len - 1] == '/' || raw_path[raw_len - 1] == '\\') {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }
    // Check path segments for ".." and Windows invalid chars / reserved names
    const char *p = raw_path;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '/' && *e != '\\') e++;
        size_t sl = (size_t)(e - p);
        if (sl == 2 && p[0] == '.' && p[1] == '.') {
            snprintf(err, err_cap, "%s", MSG);
            return 0;
        }
#ifdef _WIN32
        // Skip drive prefix like "C:" at start of raw_path
        if (!(p == raw_path && sl == 2 && isalpha((unsigned char)p[0]) && p[1] == ':')) {
            if (p[sl - 1] == '.' || p[sl - 1] == ' ') { snprintf(err, err_cap, "%s", MSG); return 0; }
            for (size_t i = 0; i < sl; i++) {
                if (strchr(":<>\"|?*", p[i])) { snprintf(err, err_cap, "%s", MSG); return 0; }
            }
            char seg[64];
            size_t cl = sl < sizeof(seg) - 1 ? sl : sizeof(seg) - 1;
            for (size_t i = 0; i < cl; i++) seg[i] = (char)tolower((unsigned char)p[i]);
            seg[cl] = '\0';
            char *dot = strchr(seg, '.');
            if (dot) *dot = '\0';
            size_t seglen = strlen(seg);
            while (seglen > 0 && seg[seglen - 1] == ' ') seg[--seglen] = '\0';
            if (is_win_reserved_device_seg(seg)) {
                snprintf(err, err_cap, "%s", MSG);
                return 0;
            }
        }
#endif
        p = e;
    }

    // Resolve target against root_dir
    char resolved[4096];
#ifdef _WIN32
    char joined[4096];
    int is_abs = (raw_len >= 2 && isalpha((unsigned char)raw_path[0]) && raw_path[1] == ':') ||
                 raw_path[0] == '\\' || raw_path[0] == '/';
    if (is_abs) snprintf(joined, sizeof(joined), "%s", raw_path);
    else snprintf(joined, sizeof(joined), "%s\\%s", root_dir, raw_path);
    DWORD rn = GetFullPathNameA(joined, (DWORD)sizeof(resolved), resolved, NULL);
    if (rn == 0 || rn >= sizeof(resolved)) { snprintf(err, err_cap, "%s", MSG); return 0; }
#else
    char joined[4096];
    if (raw_path[0] == '/') snprintf(joined, sizeof(joined), "%s", raw_path);
    else snprintf(joined, sizeof(joined), "%s/%s", root_dir, raw_path);
    snprintf(resolved, sizeof(resolved), "%s", joined);
#endif

    if (!path_is_inside(root_dir, resolved) || strlen(resolved) == strlen(root_dir)) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }

    char canon_root[4096], parent[4096], canon_parent[4096];
    if (!canonicalize_existing_or_parent(root_dir, canon_root, sizeof(canon_root))) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }
    snprintf(parent, sizeof(parent), "%s", resolved);
    char *sep = strrchr(parent, '/');
    char *sep2 = strrchr(parent, '\\');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
    if (!sep || !sep[1]) { snprintf(err, err_cap, "%s", MSG); return 0; }
    char base[512];
    snprintf(base, sizeof(base), "%s", sep + 1);
    *sep = '\0';
    if (!canonicalize_existing_or_parent(parent, canon_parent, sizeof(canon_parent))) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }
    if (!path_is_inside(canon_root, canon_parent)) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }

#ifdef _WIN32
    snprintf(out_path, out_cap, "%s\\%s", canon_parent, base);
    DWORD attr = GetFileAttributesA(out_path);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            snprintf(err, err_cap, "%s", MSG);
            return 0;
        }
        HANDLE fh = CreateFileA(out_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, 0, NULL);
        if (fh != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION fi;
            if (GetFileInformationByHandle(fh, &fi) && fi.nNumberOfLinks > 1) {
                CloseHandle(fh);
                snprintf(err, err_cap, "%s", MSG);
                return 0;
            }
            CloseHandle(fh);
        }
    }
#else
    snprintf(out_path, out_cap, "%s/%s", canon_parent, base);
    struct stat st;
    if (lstat(out_path, &st) == 0) {
        if (!S_ISREG(st.st_mode) || st.st_nlink > 1) {
            snprintf(err, err_cap, "%s", MSG);
            return 0;
        }
    }
#endif
    return 1;
}

typedef enum { T_STR, T_BOOL, T_INT, T_NUM, T_WAIT_TARGET, T_STR_ARR } ArgKind;
typedef struct {
    const char *name;
    ArgKind     kind;
    int         required;
    size_t      max_len;
    const char *enum_vals; // pipe-separated or NULL
} ArgRule;

typedef struct {
    const char *mcp_name;
    const char *method;
    ArgRule     rules[16];
} ToolSpec;

static const ToolSpec TOOL_SPECS[] = {
    {"browser_open", "open", {
        {"url", T_STR, 1, 8192, NULL},
        {"engine", T_STR, 0, 65536, "auto|blood|chromium"},
        {"waitUntil", T_STR, 0, 65536, "load|domcontentloaded|commit"},
        {"executablePath", T_STR, 0, 4096, NULL},
        {"cdpUrl", T_STR, 0, 8192, NULL},
        {"headless", T_BOOL, 0, 0, NULL},
        {"lowMemory", T_BOOL, 0, 0, NULL},
        {"blockAssets", T_BOOL, 0, 0, NULL},
        {"timeout", T_INT, 0, 0, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_snapshot", "snapshot", {
        {"diff", T_BOOL, 0, 0, NULL},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_click", "click", {
        {"target", T_STR, 0, 8192, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"force", T_BOOL, 0, 0, NULL},
        {"x", T_NUM, 0, 0, NULL},
        {"y", T_NUM, 0, 0, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_fill", "fill", {
        {"target", T_STR, 1, 8192, NULL},
        {"value", T_STR, 1, 65536, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_type", "type", {
        {"target", T_STR, 1, 8192, NULL},
        {"text", T_STR, 1, 65536, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_press", "press", {
        {"key", T_STR, 1, 65536, NULL},
        {"target", T_STR, 0, 8192, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_hover", "hover", {
        {"target", T_STR, 0, 8192, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"force", T_BOOL, 0, 0, NULL},
        {"x", T_NUM, 0, 0, NULL},
        {"y", T_NUM, 0, 0, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_select", "select", {
        {"target", T_STR, 1, 8192, NULL},
        {"value", T_STR, 1, 65536, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_text", "text", {
        {"target", T_STR, 0, 8192, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_eval", "eval", {
        {"expression", T_STR, 1, 65536, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_screenshot", "screenshot", {
        {"path", T_STR, 0, 4096, NULL},
        {"fullPage", T_BOOL, 0, 0, NULL},
        {"annotate", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_tabs", "tabs", {
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_frames", "frames", {
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_new_tab", "newTab", {
        {"url", T_STR, 0, 8192, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_switch_tab", "switchTab", {
        {"index", T_INT, 1, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_close_tab", "closeTab", {
        {"index", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_back", "back", {
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_forward", "forward", {
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_reload", "reload", {
        {"snapshot", T_STR, 0, 16, "full|diff"},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_wait", "wait", {
        {"target", T_WAIT_TARGET, 1, 8192, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"timeout", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_close", "close", {
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_console", "console", {
        {"level", T_STR, 0, 32, "all|error|warning|info|log|debug"},
        {"clear", T_BOOL, 0, 0, NULL},
        {"limit", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_network", "network", {
        {"filter", T_STR, 0, 32, "all|errors|4xx|5xx|failed"},
        {"clear", T_BOOL, 0, 0, NULL},
        {"limit", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_route", "route", {
        {"action", T_STR, 0, 16, "add|remove|clear|list"},
        {"id", T_INT, 0, 0, NULL},
        {"urlPattern", T_STR, 0, 512, NULL},
        {"resourceType", T_STR, 0, 32, NULL},
        {"mode", T_STR, 0, 16, "abort|fulfill"},
        {"status", T_INT, 0, 0, NULL},
        {"contentType", T_STR, 0, 128, NULL},
        {"body", T_STR, 0, 524288, NULL},
        {"blockAssets", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_dialog", "dialog", {
        {"action", T_STR, 0, 16, "list|clear|configure"},
        {"accept", T_BOOL, 0, 0, NULL},
        {"promptText", T_STR, 0, 512, NULL},
        {"reset", T_BOOL, 0, 0, NULL},
        {"clear", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_upload", "upload", {
        {"target", T_STR, 1, 8192, NULL},
        {"files", T_STR_ARR, 1, 4096, NULL},
        {"frame", T_STR, 0, 2048, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {NULL, NULL, {{NULL, T_STR, 0, 0, NULL}}}
};

static int in_pipe_enum(const char *val, const char *list) {
    size_t vl = strlen(val);
    const char *p = list;
    while (*p) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (len == vl && memcmp(val, p, vl) == 0) return 1;
        if (!bar) break;
        p = bar + 1;
    }
    return 0;
}

static int is_valid_nonneg_int(const BwJson *v, int64_t max_val) {
    if (!v || v->type != BW_J_NUM) return 0;
    double d = v->u.n;
    if (d < 0.0 || d > (double)max_val) return 0;
    int64_t iv = (int64_t)d;
    return ((double)iv == d);
}

static int obj_has_duplicate_keys(const BwJson *obj) {
    if (!obj || obj->type != BW_J_OBJ) return 0;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        for (size_t j = i + 1; j < obj->u.obj.len; j++) {
            if (strcmp(obj->u.obj.pairs[i].key, obj->u.obj.pairs[j].key) == 0) return 1;
        }
    }
    return 0;
}

static int spec_has_rule(const ToolSpec *spec, const char *name) {
    for (int i = 0; spec->rules[i].name; i++) {
        if (strcmp(spec->rules[i].name, name) == 0) return 1;
    }
    return 0;
}

static const char *hint_for_unknown_arg(const ToolSpec *spec, const char *key) {
    if ((strcmp(key, "selector") == 0 || strcmp(key, "ref") == 0 || strcmp(key, "element") == 0 ||
         strcmp(key, "locator") == 0 || strcmp(key, "css") == 0) && spec_has_rule(spec, "target")) {
        return "target";
    }
    if (strcmp(key, "text") == 0 && spec_has_rule(spec, "value")) return "value";
    if (strcmp(key, "value") == 0 && spec_has_rule(spec, "text")) return "text";
    if ((strcmp(key, "script") == 0 || strcmp(key, "code") == 0 || strcmp(key, "fn") == 0 ||
         strcmp(key, "function") == 0 || strcmp(key, "js") == 0) && spec_has_rule(spec, "expression")) {
        return "expression";
    }
    if ((strcmp(key, "file") == 0 || strcmp(key, "filename") == 0 || strcmp(key, "output") == 0 ||
         strcmp(key, "outputPath") == 0)) {
        if (spec_has_rule(spec, "path")) return "path";
        if (spec_has_rule(spec, "files")) return "files";
    }
    if (strcmp(key, "full_page") == 0 && spec_has_rule(spec, "fullPage")) return "fullPage";
    if ((strcmp(key, "tab") == 0 || strcmp(key, "tabIndex") == 0) && spec_has_rule(spec, "index")) return "index";
    if ((strcmp(key, "ms") == 0 || strcmp(key, "duration") == 0 || strcmp(key, "delay") == 0) &&
        strcmp(spec->method, "wait") == 0) {
        return "target";
    }
    if ((strcmp(key, "cdp_url") == 0 || strcmp(key, "wsEndpoint") == 0 || strcmp(key, "browserURL") == 0) &&
        spec_has_rule(spec, "cdpUrl")) {
        return "cdpUrl";
    }
    if (strcmp(key, "wait_until") == 0 && spec_has_rule(spec, "waitUntil")) return "waitUntil";
    if ((strcmp(key, "pattern") == 0 || strcmp(key, "url") == 0) && spec_has_rule(spec, "urlPattern")) return "urlPattern";
    return NULL;
}

static void format_allowed_args(const ToolSpec *spec, char *buf, size_t cap) {
    size_t pos = 0;
    buf[0] = '\0';
    for (int i = 0; spec->rules[i].name; i++) {
        int n = snprintf(buf + pos, cap - pos, "%s%s", i > 0 ? ", " : "", spec->rules[i].name);
        if (n <= 0 || pos + (size_t)n >= cap) break;
        pos += (size_t)n;
    }
}

static int validate_tool_args(const ToolSpec *spec, const BwJson *args, char *err, size_t err_cap) {
    if (!args || args->type != BW_J_OBJ) {
        snprintf(err, err_cap, "Tool arguments must be an object");
        return 0;
    }
    if (obj_has_duplicate_keys(args)) {
        snprintf(err, err_cap, "Duplicate tool argument keys are not allowed");
        return 0;
    }
    for (size_t k = 0; k < args->u.obj.len; k++) {
        const char *key = args->u.obj.pairs[k].key;
        const BwJson *val = args->u.obj.pairs[k].val;
        const ArgRule *rule = NULL;
        for (int i = 0; spec->rules[i].name; i++) {
            if (strcmp(spec->rules[i].name, key) == 0) { rule = &spec->rules[i]; break; }
        }
        if (!rule) {
            char allowed[512];
            format_allowed_args(spec, allowed, sizeof(allowed));
            if (strcmp(key, "profile") == 0 && strcmp(spec->method, "open") == 0) {
                snprintf(err, err_cap,
                         "Invalid tool argument: profile (cannot be set per tool call; start the MCP server with --profile <name|dir>, BLOODWRIGHT_PROFILE, or use cdpUrl: \"auto\". Allowed arguments: %s)",
                         allowed);
            } else {
                const char *hint = hint_for_unknown_arg(spec, key);
                if (hint) {
                    snprintf(err, err_cap, "Invalid tool argument: %s (did you mean \"%s\"? Allowed arguments: %s)",
                             key, hint, allowed);
                } else {
                    snprintf(err, err_cap, "Invalid tool argument: %s (allowed arguments: %s)", key, allowed);
                }
            }
            return 0;
        }
        int ok = 0;
        if (rule->kind == T_STR) {
            ok = (val && val->type == BW_J_STR && val->u.str.len <= rule->max_len &&
                  (!rule->enum_vals || in_pipe_enum(val->u.str.s, rule->enum_vals)));
        } else if (rule->kind == T_BOOL) {
            ok = (val && val->type == BW_J_BOOL);
        } else if (rule->kind == T_INT) {
            ok = is_valid_nonneg_int(val, 2147483647LL);
        } else if (rule->kind == T_NUM) {
            ok = (val && val->type == BW_J_NUM && isfinite(val->u.n) && val->u.n >= -100000.0 && val->u.n <= 100000.0);
        } else if (rule->kind == T_WAIT_TARGET) {
            ok = (val && val->type == BW_J_STR && val->u.str.len <= rule->max_len) ||
                 is_valid_nonneg_int(val, 2147483647LL);
        } else if (rule->kind == T_STR_ARR) {
            ok = (val && val->type == BW_J_ARR && val->u.arr.len <= 64);
            if (ok) {
                for (size_t j = 0; j < val->u.arr.len; j++) {
                    const BwJson *it = val->u.arr.items[j];
                    if (!it || it->type != BW_J_STR || it->u.str.len == 0 || it->u.str.len > rule->max_len) {
                        ok = 0;
                        break;
                    }
                }
            }
        }
        if (!ok) {
            if (rule->kind == T_STR && rule->enum_vals) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected one of: %s)", key, rule->enum_vals);
            } else if (rule->kind == T_STR) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected string, max %zu chars)", key, rule->max_len);
            } else if (rule->kind == T_BOOL) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected boolean)", key);
            } else if (rule->kind == T_INT) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected non-negative integer)", key);
            } else if (rule->kind == T_NUM) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected finite number in -100000..100000)", key);
            } else if (rule->kind == T_WAIT_TARGET) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected selector/ref string or non-negative integer ms)", key);
            } else if (rule->kind == T_STR_ARR) {
                snprintf(err, err_cap, "Invalid tool argument: %s (expected array of 0..64 non-empty file path strings)", key);
            } else {
                snprintf(err, err_cap, "Invalid tool argument: %s", key);
            }
            return 0;
        }
    }
    for (int i = 0; spec->rules[i].name; i++) {
        if (spec->rules[i].required && !bw_json_has(args, spec->rules[i].name)) {
            snprintf(err, err_cap, "Missing required tool argument: %s", spec->rules[i].name);
            return 0;
        }
    }
    return 1;
}

typedef struct {
    char def_session[256];
    char def_engine[32];
    char def_cdp_url[8192];
    char def_profile[1024];
    int  has_def_headless;
    int  def_headless;
    int  def_timeout;
    int  allow_unsafe_urls;
    char output_dir[4096];
} McpConfig;

static void write_rpc_error(BwBuf *out, const BwJson *id, int code, const char *msg) {
    bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (id && (id->type == BW_J_STR || id->type == BW_J_NUM)) bw_json_serialize(id, out);
    else bw_buf_puts(out, "null");
    bw_buf_puts(out, ",\"error\":{\"code\":");
    bw_buf_put_i64(out, code);
    bw_buf_puts(out, ",\"message\":");
    bw_buf_put_json_cstr(out, msg);
    bw_buf_puts(out, "}}");
}

static void write_mcp_tool_err(BwBuf *out, const BwJson *id, const char *msg) {
    bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    bw_json_serialize(id, out);
    bw_buf_puts(out, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
    bw_buf_put_json_cstr(out, msg);
    bw_buf_puts(out, "}],\"isError\":true}}");
}

static int build_validated_mcp_params(const ToolSpec *spec, const BwJson *raw_args,
                                      const McpConfig *cfg, const char *forced_session,
                                      BwJson **out_eff, char *err, size_t err_cap) {
    *out_eff = NULL;
    if (!validate_tool_args(spec, raw_args, err, err_cap)) return 0;

    // Enforce target-or-(x,y) requirement for click / hover (mutually exclusive!)
    if (strcmp(spec->method, "click") == 0 || strcmp(spec->method, "hover") == 0) {
        int has_t = bw_json_has(raw_args, "target");
        int has_x = bw_json_has(raw_args, "x");
        int has_y = bw_json_has(raw_args, "y");
        if (has_x != has_y) {
            snprintf(err, err_cap, "Invalid tool arguments: x and y must both be provided together");
            return 0;
        }
        if (has_t && has_x) {
            snprintf(err, err_cap, "Invalid tool arguments: provide either target or x/y coordinates, not both");
            return 0;
        }
        if (!has_t && !(has_x && has_y)) {
            snprintf(err, err_cap, "Missing required tool argument: target (or x and y)");
            return 0;
        }
    }

    // Enforce interactive requires snapshot on fused-snapshot actions
    if (strcmp(spec->method, "snapshot") != 0 &&
        bw_json_has(raw_args, "interactive") && !bw_json_has(raw_args, "snapshot")) {
        snprintf(err, err_cap, "Invalid tool arguments: interactive requires snapshot");
        return 0;
    }

    // Enforce extra bounds for console/network limit (1..256)
    if (strcmp(spec->method, "console") == 0 || strcmp(spec->method, "network") == 0) {
        const BwJson *lim = bw_json_get(raw_args, "limit");
        if (lim) {
            int64_t lv = bw_json_i64(lim, -1);
            if (lv < 1 || lv > 256) {
                snprintf(err, err_cap, "Invalid tool argument: limit");
                return 0;
            }
        }
    }

    // Enforce extra bounds & control-char rejection for browser_route
    if (strcmp(spec->method, "route") == 0) {
        const BwJson *rid = bw_json_get(raw_args, "id");
        if (rid && bw_json_i64(rid, 0) < 1) {
            snprintf(err, err_cap, "Invalid tool argument: id (must be >= 1)");
            return 0;
        }
        const BwJson *rst = bw_json_get(raw_args, "status");
        if (rst) {
            int64_t sv = bw_json_i64(rst, -1);
            if (sv < 100 || sv > 599) {
                snprintf(err, err_cap, "Invalid tool argument: status (must be 100..599)");
                return 0;
            }
        }
        const char *hdr_fields[3] = { "urlPattern", "resourceType", "contentType" };
        for (int fi = 0; fi < 3; fi++) {
            const BwJson *fv = bw_json_get(raw_args, hdr_fields[fi]);
            if (fv && fv->type == BW_J_STR) {
                for (size_t ci = 0; ci < fv->u.str.len; ci++) {
                    unsigned char ch = (unsigned char)fv->u.str.s[ci];
                    if (ch < 0x20 || ch == 0x7f) {
                        snprintf(err, err_cap, "Invalid tool argument: %s (control characters not allowed)", hdr_fields[fi]);
                        return 0;
                    }
                }
            }
        }
    }

    const BwJson *url_v = bw_json_get(raw_args, "url");
    if (url_v && url_v->type == BW_J_STR &&
        !validate_mcp_url(url_v->u.str.s, url_v->u.str.len, "url", cfg->allow_unsafe_urls, cfg->output_dir, err, err_cap)) {
        return 0;
    }
    const BwJson *cdp_v = bw_json_get(raw_args, "cdpUrl");
    if (cdp_v && cdp_v->type == BW_J_STR &&
        !validate_mcp_url(cdp_v->u.str.s, cdp_v->u.str.len, "cdpUrl", cfg->allow_unsafe_urls, cfg->output_dir, err, err_cap)) {
        return 0;
    }

    char safe_shot_path[4096] = {0};
    const BwJson *path_v = bw_json_get(raw_args, "path");
    if (path_v && path_v->type == BW_J_STR) {
        if (!validate_screenshot_path(path_v->u.str.s, path_v->u.str.len, cfg->output_dir,
                                      safe_shot_path, sizeof(safe_shot_path), err, err_cap)) {
            return 0;
        }
    }

    // Strict path containment for browser_upload files (prevents reading arbitrary host files via MCP)
    BwBuf safe_upload_files;
    bw_buf_init(&safe_upload_files, 0);
    int has_safe_files = 0;
    if (strcmp(spec->method, "upload") == 0) {
        const BwJson *fv = bw_json_get(raw_args, "files");
        if (fv && fv->type == BW_J_ARR) {
            bw_buf_init(&safe_upload_files, 256);
            bw_buf_putc(&safe_upload_files, '[');
            for (size_t j = 0; j < fv->u.arr.len; j++) {
                const BwJson *it = fv->u.arr.items[j];
                char spath[4096] = {0};
                if (!validate_screenshot_path(it->u.str.s, it->u.str.len, cfg->output_dir,
                                              spath, sizeof(spath), err, err_cap)) {
                    bw_buf_free(&safe_upload_files);
                    snprintf(err, err_cap, "Upload file path must be inside the MCP output directory");
                    return 0;
                }
#ifdef _WIN32
                struct _stat64 ust;
                int is_reg = (_stat64(spath, &ust) == 0 && ((ust.st_mode & _S_IFMT) == _S_IFREG));
#else
                struct stat ust;
                int is_reg = (stat(spath, &ust) == 0 && S_ISREG(ust.st_mode));
#endif
                if (!is_reg) {
                    bw_buf_free(&safe_upload_files);
                    snprintf(err, err_cap, "Upload file does not exist or is not a regular file");
                    return 0;
                }
                if (j > 0) bw_buf_putc(&safe_upload_files, ',');
                bw_buf_put_json_cstr(&safe_upload_files, spath);
            }
            bw_buf_putc(&safe_upload_files, ']');
            has_safe_files = 1;
        }
    }

    const char *arg_sess = bw_json_str(bw_json_get(raw_args, "session"), "");
    if (forced_session && forced_session[0] && arg_sess[0] && strcmp(arg_sess, forced_session) != 0) {
        bw_buf_free(&safe_upload_files);
        snprintf(err, err_cap, "Batch steps cannot switch sessions");
        return 0;
    }

    BwBuf merged_src;
    bw_buf_init(&merged_src, 512);
    bw_buf_putc(&merged_src, '{');
    int first = 1;
    for (size_t k = 0; k < raw_args->u.obj.len; k++) {
        const char *key = raw_args->u.obj.pairs[k].key;
        if (strcmp(key, "path") == 0 && safe_shot_path[0]) continue;
        if (strcmp(key, "files") == 0 && has_safe_files) continue;
        // Always omit raw "session" keys here and emit a single validated session below
        if (strcmp(key, "session") == 0) continue;
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_put_json_cstr(&merged_src, key);
        bw_buf_putc(&merged_src, ':');
        bw_json_serialize(raw_args->u.obj.pairs[k].val, &merged_src);
    }
    if (safe_shot_path[0]) {
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_puts(&merged_src, "\"path\":");
        bw_buf_put_json_cstr(&merged_src, safe_shot_path);
    }
    if (has_safe_files) {
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_puts(&merged_src, "\"files\":");
        bw_buf_append(&merged_src, safe_upload_files.data, safe_upload_files.len);
        bw_buf_free(&safe_upload_files);
    }
    const char *final_sess = arg_sess[0] ? arg_sess :
        ((forced_session && forced_session[0]) ? forced_session : cfg->def_session);
    if (final_sess && final_sess[0]) {
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_puts(&merged_src, "\"session\":");
        bw_buf_put_json_cstr(&merged_src, final_sess);
    }
    if (!bw_json_has(raw_args, "timeout") && cfg->def_timeout >= 0) {
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_puts(&merged_src, "\"timeout\":");
        bw_buf_put_i64(&merged_src, cfg->def_timeout);
    }
    if (strcmp(spec->method, "open") == 0) {
        if (!bw_json_has(raw_args, "engine") && cfg->def_engine[0]) {
            if (!first) bw_buf_putc(&merged_src, ',');
            first = 0;
            bw_buf_puts(&merged_src, "\"engine\":");
            bw_buf_put_json_cstr(&merged_src, cfg->def_engine);
        }
        if (!bw_json_has(raw_args, "headless") && cfg->has_def_headless) {
            if (!first) bw_buf_putc(&merged_src, ',');
            first = 0;
            bw_buf_puts(&merged_src, cfg->def_headless ? "\"headless\":true" : "\"headless\":false");
        }
        if (!bw_json_has(raw_args, "cdpUrl") && cfg->def_cdp_url[0]) {
            if (!first) bw_buf_putc(&merged_src, ',');
            first = 0;
            bw_buf_puts(&merged_src, "\"cdpUrl\":");
            bw_buf_put_json_cstr(&merged_src, cfg->def_cdp_url);
        }
    }
    bw_buf_putc(&merged_src, '}');

    *out_eff = bw_json_parse(merged_src.data, merged_src.len);
    bw_buf_free(&merged_src);
    if (!*out_eff) {
        snprintf(err, err_cap, "Out of memory");
        return 0;
    }
    return 1;
}

// Formats engine do_snapshot JSON into the canonical MCP snapshot envelope matching
// browser_open / browser_click fused snapshots:
// {session, url, title, snapshot, snapshotIsDiff, snapshotChanged, interactive, refsCount}
static void write_mcp_snapshot_envelope(const BwJson *rj, BwBuf *out) {
    const BwJson *sess = bw_json_get(rj, "session");
    const BwJson *url  = bw_json_get(rj, "url");
    const BwJson *tit  = bw_json_get(rj, "title");
    const BwJson *txt  = bw_json_get(rj, "text");
    int is_diff        = bw_json_bool(bw_json_get(rj, "isDiff"), 0);
    int changed        = bw_json_bool(bw_json_get(rj, "changed"), 1);
    int interactive    = bw_json_bool(bw_json_get(rj, "interactive"), 0);
    int64_t refs_cnt   = bw_json_i64(bw_json_get(rj, "refsCount"), 0);

    bw_buf_puts(out, "{\"session\":");
    bw_buf_put_json_cstr(out, (sess && sess->type == BW_J_STR) ? sess->u.str.s : "default");
    bw_buf_puts(out, ",\"url\":");
    bw_buf_put_json_cstr(out, (url && url->type == BW_J_STR) ? url->u.str.s : "");
    bw_buf_puts(out, ",\"title\":");
    bw_buf_put_json_cstr(out, (tit && tit->type == BW_J_STR) ? tit->u.str.s : "");
    bw_buf_puts(out, ",\"snapshot\":");
    if (txt && txt->type == BW_J_STR) bw_buf_put_json_str(out, txt->u.str.s, txt->u.str.len);
    else bw_buf_puts(out, "\"\"");
    bw_buf_puts(out, ",\"snapshotIsDiff\":");
    bw_buf_puts(out, is_diff ? "true" : "false");
    bw_buf_puts(out, ",\"snapshotChanged\":");
    bw_buf_puts(out, changed ? "true" : "false");
    bw_buf_puts(out, ",\"interactive\":");
    bw_buf_puts(out, interactive ? "true" : "false");
    bw_buf_puts(out, ",\"refsCount\":");
    bw_buf_put_i64(out, refs_cnt);
    bw_buf_putc(out, '}');
}

static size_t base64_decoded_size(const char *s, size_t len) {
    if (!s || len == 0) return 0;
    size_t pad = 0;
    if (len >= 1 && s[len - 1] == '=') pad++;
    if (len >= 2 && s[len - 2] == '=') pad++;
    return (len / 4) * 3 >= pad ? ((len / 4) * 3 - pad) : 0;
}

static int handle_mcp_batch(BwEngine *eng, const McpConfig *cfg, const BwJson *id,
                            const BwJson *raw_args, BwBuf *out) {
    if (!raw_args || raw_args->type != BW_J_OBJ) {
        write_mcp_tool_err(out, id, "Tool arguments must be an object");
        return 1;
    }
    if (obj_has_duplicate_keys(raw_args)) {
        write_mcp_tool_err(out, id, "Duplicate tool argument keys are not allowed");
        return 1;
    }
    for (size_t k = 0; k < raw_args->u.obj.len; k++) {
        const char *key = raw_args->u.obj.pairs[k].key;
        const BwJson *val = raw_args->u.obj.pairs[k].val;
        if (strcmp(key, "steps") == 0) {
            if (!val || val->type != BW_J_ARR || val->u.arr.len == 0 || val->u.arr.len > 64) {
                write_mcp_tool_err(out, id, "Invalid tool argument: steps (must be array of 1..64 items)");
                return 1;
            }
        } else if (strcmp(key, "stopOnError") == 0) {
            if (!val || val->type != BW_J_BOOL) {
                write_mcp_tool_err(out, id, "Invalid tool argument: stopOnError (expected boolean)");
                return 1;
            }
        } else if (strcmp(key, "session") == 0) {
            if (!val || val->type != BW_J_STR || val->u.str.len > 256) {
                write_mcp_tool_err(out, id, "Invalid tool argument: session (expected string, max 256 chars)");
                return 1;
            }
        } else {
            char em[384];
            if (strcmp(key, "actions") == 0 || strcmp(key, "commands") == 0) {
                snprintf(em, sizeof(em), "Invalid tool argument: %s (did you mean \"steps\"? Allowed arguments: steps, stopOnError, session)", key);
            } else {
                snprintf(em, sizeof(em), "Invalid tool argument: %s (allowed arguments: steps, stopOnError, session)", key);
            }
            write_mcp_tool_err(out, id, em);
            return 1;
        }
    }

    const BwJson *steps = bw_json_get(raw_args, "steps");
    if (!steps || steps->type != BW_J_ARR || steps->u.arr.len == 0) {
        write_mcp_tool_err(out, id, "Missing required tool argument: steps");
        return 1;
    }
    int stop_on_err = bw_json_bool(bw_json_get(raw_args, "stopOnError"), 1);
    const char *batch_sess = bw_json_str(bw_json_get(raw_args, "session"), NULL);
    if (!batch_sess || !batch_sess[0]) batch_sess = cfg->def_session[0] ? cfg->def_session : "default";

    // Pre-validate EVERY step's schema, URL allowlist, and screenshot path BEFORE executing any step!
    const ToolSpec *step_specs[64];
    BwJson *step_params[64];
    size_t nsteps = steps->u.arr.len;
    memset(step_params, 0, sizeof(step_params));

    char err[1024] = {0};
    for (size_t i = 0; i < nsteps; i++) {
        const BwJson *st = steps->u.arr.items[i];
        if (!st || st->type != BW_J_OBJ) {
            snprintf(err, sizeof(err), "Invalid batch step %zu: must be an object", i);
            goto pre_err;
        }
        if (obj_has_duplicate_keys(st)) {
            snprintf(err, sizeof(err), "Duplicate keys in batch step %zu", i);
            goto pre_err;
        }
        for (size_t k = 0; k < st->u.obj.len; k++) {
            const char *sk = st->u.obj.pairs[k].key;
            if (strcmp(sk, "tool") != 0 && strcmp(sk, "arguments") != 0) {
                if (strcmp(sk, "args") == 0 || strcmp(sk, "params") == 0) {
                    snprintf(err, sizeof(err), "Invalid batch step %zu field: %s (did you mean \"arguments\"? Allowed fields: tool, arguments)", i, sk);
                } else if (strcmp(sk, "name") == 0 || strcmp(sk, "method") == 0) {
                    snprintf(err, sizeof(err), "Invalid batch step %zu field: %s (did you mean \"tool\"? Allowed fields: tool, arguments)", i, sk);
                } else {
                    snprintf(err, sizeof(err), "Invalid batch step %zu field: %s (allowed fields: tool, arguments)", i, sk);
                }
                goto pre_err;
            }
        }
        const char *st_tool = bw_json_str(bw_json_get(st, "tool"), NULL);
        if (!st_tool || !st_tool[0]) {
            snprintf(err, sizeof(err), "Batch step %zu missing required field: tool", i);
            goto pre_err;
        }
        if (strcmp(st_tool, "browser_batch") == 0) {
            snprintf(err, sizeof(err), "Nested browser_batch is forbidden at step %zu", i);
            goto pre_err;
        }
        const ToolSpec *sp = NULL;
        for (int j = 0; TOOL_SPECS[j].mcp_name; j++) {
            if (strcmp(TOOL_SPECS[j].mcp_name, st_tool) == 0) { sp = &TOOL_SPECS[j]; break; }
        }
        if (!sp) {
            snprintf(err, sizeof(err), "Unknown tool at batch step %zu: %s", i, st_tool);
            goto pre_err;
        }
        step_specs[i] = sp;
        const BwJson *st_args = bw_json_get(st, "arguments");
        BwJson *empty_a = NULL;
        if (!st_args || st_args->type == BW_J_NULL) {
            empty_a = bw_json_parse("{}", 2);
            st_args = empty_a;
        }
        int vok = build_validated_mcp_params(sp, st_args, cfg, batch_sess, &step_params[i], err, sizeof(err));
        if (empty_a) bw_json_free(empty_a);
        if (!vok) goto pre_err;
    }

    // Execute validated steps sequentially on eng
    BwBuf payload;
    bw_buf_init(&payload, 2048);
    BwBuf res_arr;
    bw_buf_init(&res_arr, 2048);
    bw_buf_putc(&res_arr, '[');

    char *batch_imgs[64];
    size_t batch_img_lens[64];
    size_t batch_img_count = 0;
    memset(batch_imgs, 0, sizeof(batch_imgs));
    memset(batch_img_lens, 0, sizeof(batch_img_lens));

    size_t completed = 0;
    int all_ok = 1;
    for (size_t i = 0; i < nsteps; i++) {
        if (eng->cancel_cb && eng->cancel_cb(eng->cancel_ud, batch_sess)) {
            all_ok = 0;
            if (i > 0) bw_buf_putc(&res_arr, ',');
            bw_buf_puts(&res_arr, "{\"index\":");
            bw_buf_put_i64(&res_arr, (int64_t)i);
            bw_buf_puts(&res_arr, ",\"tool\":");
            bw_buf_put_json_cstr(&res_arr, step_specs[i]->mcp_name);
            bw_buf_puts(&res_arr, ",\"ok\":false,\"error\":\"Operation cancelled\"}");
            break;
        }
        BwBuf step_out;
        bw_buf_init(&step_out, 1024);
        int has_res = 0;
        err[0] = '\0';
        int sok = bw_engine_dispatch(eng, step_specs[i]->method, step_params[i],
                                     &step_out, &has_res, err, sizeof(err));
        if (i > 0) bw_buf_putc(&res_arr, ',');
        bw_buf_puts(&res_arr, "{\"index\":");
        bw_buf_put_i64(&res_arr, (int64_t)i);
        bw_buf_puts(&res_arr, ",\"tool\":");
        bw_buf_put_json_cstr(&res_arr, step_specs[i]->mcp_name);
        bw_buf_puts(&res_arr, ",\"ok\":");
        bw_buf_puts(&res_arr, sok ? "true" : "false");
        if (sok) {
            completed++;
            bw_buf_puts(&res_arr, ",\"result\":");
            if (strcmp(step_specs[i]->method, "screenshot") == 0 && has_res && step_out.len > 0) {
                BwJson *sj = bw_json_parse(step_out.data, step_out.len);
                const BwJson *b64 = bw_json_get(sj, "base64");
                const BwJson *aref = bw_json_get(sj, "annotatedRefs");
                if (b64 && b64->type == BW_J_STR && batch_img_count < 64) {
                    // Emit inline screenshot as a separate MCP image content block instead of
                    // dumping hundreds of KB of raw base64 into the JSON text payload!
                    char *copy = (char *)malloc(b64->u.str.len + 1);
                    if (copy) {
                        memcpy(copy, b64->u.str.s, b64->u.str.len);
                        copy[b64->u.str.len] = '\0';
                        size_t content_idx = 1 + batch_img_count;
                        batch_imgs[batch_img_count] = copy;
                        batch_img_lens[batch_img_count] = b64->u.str.len;
                        batch_img_count++;
                        bw_buf_puts(&res_arr, "{\"mimeType\":\"image/png\",\"imageContentIndex\":");
                        bw_buf_put_i64(&res_arr, (int64_t)content_idx);
                        bw_buf_puts(&res_arr, ",\"bytes\":");
                        bw_buf_put_i64(&res_arr, (int64_t)base64_decoded_size(b64->u.str.s, b64->u.str.len));
                        if (aref && aref->type == BW_J_NUM) {
                            bw_buf_puts(&res_arr, ",\"annotatedRefs\":");
                            bw_buf_put_i64(&res_arr, bw_json_i64(aref, 0));
                        }
                        bw_buf_putc(&res_arr, '}');
                    } else {
                        bw_buf_puts(&res_arr, "{\"mimeType\":\"image/png\",\"error\":\"Out of memory\"}");
                    }
                } else {
                    bw_buf_append(&res_arr, step_out.data, step_out.len);
                }
                bw_json_free(sj);
            } else if (strcmp(step_specs[i]->method, "snapshot") == 0 && has_res && step_out.len > 0) {
                BwJson *sj = bw_json_parse(step_out.data, step_out.len);
                if (sj) {
                    write_mcp_snapshot_envelope(sj, &res_arr);
                    bw_json_free(sj);
                } else {
                    bw_buf_append(&res_arr, step_out.data, step_out.len);
                }
            } else if (has_res && step_out.len > 0) {
                bw_buf_append(&res_arr, step_out.data, step_out.len);
            } else {
                bw_buf_puts(&res_arr, "\"OK\"");
            }
        } else {
            all_ok = 0;
            bw_buf_puts(&res_arr, ",\"error\":");
            bw_buf_put_json_cstr(&res_arr, err[0] ? err : "Tool execution failed");
        }
        bw_buf_putc(&res_arr, '}');
        bw_buf_free(&step_out);
        if (!sok && stop_on_err) break;
    }
    bw_buf_putc(&res_arr, ']');

    for (size_t i = 0; i < nsteps; i++) {
        if (step_params[i]) bw_json_free(step_params[i]);
    }

    bw_buf_puts(&payload, "{\"ok\":");
    bw_buf_puts(&payload, all_ok ? "true" : "false");
    bw_buf_puts(&payload, ",\"completed\":");
    bw_buf_put_i64(&payload, (int64_t)completed);
    bw_buf_puts(&payload, ",\"total\":");
    bw_buf_put_i64(&payload, (int64_t)nsteps);
    bw_buf_puts(&payload, ",\"results\":");
    bw_buf_append(&payload, res_arr.data, res_arr.len);
    bw_buf_putc(&payload, '}');
    bw_buf_free(&res_arr);

    bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    bw_json_serialize(id, out);
    bw_buf_puts(out, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
    bw_buf_put_json_str(out, payload.data, payload.len);
    bw_buf_putc(out, '}');
    for (size_t k = 0; k < batch_img_count; k++) {
        bw_buf_puts(out, ",{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":");
        bw_buf_put_json_str(out, batch_imgs[k], batch_img_lens[k]);
        bw_buf_putc(out, '}');
        free(batch_imgs[k]);
    }
    bw_buf_puts(out, all_ok ? "]}}" : "],\"isError\":true}}");
    bw_buf_free(&payload);
    return 1;

pre_err:
    for (size_t i = 0; i < nsteps; i++) {
        if (step_params[i]) bw_json_free(step_params[i]);
    }
    write_mcp_tool_err(out, id, err);
    return 1;
}

static int handle_mcp_request(BwEngine *eng, const McpConfig *cfg, const BwJson *req,
                              BwBuf *out, int *out_has_reply) {
    *out_has_reply = 1;
    if (!req || req->type != BW_J_OBJ) {
        write_rpc_error(out, NULL, -32600, "Invalid Request");
        return 1;
    }
    const char *jrpc = bw_json_str(bw_json_get(req, "jsonrpc"), NULL);
    const char *method = bw_json_str(bw_json_get(req, "method"), NULL);
    int has_id = bw_json_has(req, "id");
    const BwJson *id = bw_json_get(req, "id");
    if (!jrpc || strcmp(jrpc, "2.0") != 0 || !method ||
        (has_id && (!id || (id->type != BW_J_STR && id->type != BW_J_NUM)))) {
        write_rpc_error(out, NULL, -32600, "Invalid Request");
        return 1;
    }
    if (!has_id) {
        *out_has_reply = 0; // JSON-RPC notification -> no response
        return 1;
    }

    const BwJson *params = bw_json_get(req, "params");

    if (strcmp(method, "initialize") == 0) {
        const char *pv = bw_json_str(bw_json_get(params, "protocolVersion"), "2025-11-25");
        if (strcmp(pv, "2024-11-05") != 0 && strcmp(pv, "2025-03-26") != 0 &&
            strcmp(pv, "2025-06-18") != 0 && strcmp(pv, "2025-11-25") != 0) {
            pv = "2025-11-25";
        }
        bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
        bw_json_serialize(id, out);
        bw_buf_puts(out, ",\"result\":{\"protocolVersion\":");
        bw_buf_put_json_cstr(out, pv);
        bw_buf_puts(out, ",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"bloodwright\",\"version\":\"" BW_APP_VERSION "\"}}}");
        return 1;
    }
    if (strcmp(method, "notifications/initialized") == 0 || strcmp(method, "ping") == 0) {
        bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
        bw_json_serialize(id, out);
        bw_buf_puts(out, ",\"result\":{}}");
        return 1;
    }
    if (strcmp(method, "tools/list") == 0) {
        bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
        bw_json_serialize(id, out);
        bw_buf_puts(out, ",\"result\":");
        bw_buf_puts(out, MCP_TOOLS_LIST_JSON);
        bw_buf_putc(out, '}');
        return 1;
    }
    if (strcmp(method, "tools/call") != 0) {
        write_rpc_error(out, id, -32601, "Method not found");
        return 1;
    }

    // tools/call
    const char *tname = bw_json_str(bw_json_get(params, "name"), NULL);
    if (tname && strcmp(tname, "browser_batch") == 0) {
        const BwJson *raw_args = bw_json_get(params, "arguments");
        BwJson *empty_args = NULL;
        if (!raw_args || raw_args->type == BW_J_NULL) {
            empty_args = bw_json_parse("{}", 2);
            raw_args = empty_args;
        }
        int r = handle_mcp_batch(eng, cfg, id, raw_args, out);
        if (empty_args) bw_json_free(empty_args);
        return r;
    }

    const ToolSpec *spec = NULL;
    if (tname) {
        for (int i = 0; TOOL_SPECS[i].mcp_name; i++) {
            if (strcmp(TOOL_SPECS[i].mcp_name, tname) == 0) { spec = &TOOL_SPECS[i]; break; }
        }
    }
    if (!spec) {
        char em[256];
        snprintf(em, sizeof(em), "Unknown tool: %s", tname ? tname : "(missing name)");
        write_mcp_tool_err(out, id, em);
        return 1;
    }

    const BwJson *raw_args = bw_json_get(params, "arguments");
    BwJson *empty_args = NULL;
    if (!raw_args || raw_args->type == BW_J_NULL) {
        empty_args = bw_json_parse("{}", 2);
        raw_args = empty_args;
    }

    char err[1024] = {0};
    BwJson *eff_params = NULL;
    int vok = build_validated_mcp_params(spec, raw_args, cfg, NULL, &eff_params, err, sizeof(err));
    if (empty_args) bw_json_free(empty_args);
    if (!vok) {
        write_mcp_tool_err(out, id, err);
        return 1;
    }

    BwBuf res_json;
    bw_buf_init(&res_json, 4096);
    int has_res = 0;
    int ok = bw_engine_dispatch(eng, spec->method, eff_params, &res_json, &has_res, err, sizeof(err));
    bw_json_free(eff_params);

    if (!ok) {
        bw_buf_free(&res_json);
        write_mcp_tool_err(out, id, err[0] ? err : "Tool execution failed");
        return 1;
    }

    bw_buf_puts(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    bw_json_serialize(id, out);
    bw_buf_puts(out, ",\"result\":{\"content\":[");

    if (strcmp(spec->method, "snapshot") == 0) {
        BwJson *rj = bw_json_parse(res_json.data, res_json.len);
        BwBuf env;
        bw_buf_init(&env, res_json.len + 128);
        if (rj) write_mcp_snapshot_envelope(rj, &env);
        else bw_buf_append(&env, res_json.data, res_json.len);
        bw_buf_puts(out, "{\"type\":\"text\",\"text\":");
        bw_buf_put_json_str(out, env.data, env.len);
        bw_buf_putc(out, '}');
        bw_buf_free(&env);
        bw_json_free(rj);
    } else if (strcmp(spec->method, "text") == 0) {
        BwJson *rj = bw_json_parse(res_json.data, res_json.len);
        const BwJson *tv = bw_json_get(rj, "text");
        bw_buf_puts(out, "{\"type\":\"text\",\"text\":");
        if (tv && tv->type == BW_J_STR) bw_buf_put_json_str(out, tv->u.str.s, tv->u.str.len);
        else bw_buf_puts(out, "\"\"");
        bw_buf_putc(out, '}');
        bw_json_free(rj);
    } else if (strcmp(spec->method, "screenshot") == 0) {
        BwJson *rj = bw_json_parse(res_json.data, res_json.len);
        const BwJson *b64 = bw_json_get(rj, "base64");
        const BwJson *pth = bw_json_get(rj, "path");
        const BwJson *aref = bw_json_get(rj, "annotatedRefs");
        if (b64 && b64->type == BW_J_STR) {
            bw_buf_puts(out, "{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":");
            bw_buf_put_json_str(out, b64->u.str.s, b64->u.str.len);
            bw_buf_putc(out, '}');
            if (aref && aref->type == BW_J_NUM) {
                char amsg[96];
                snprintf(amsg, sizeof(amsg), "Annotated %lld interactive refs", (long long)bw_json_i64(aref, 0));
                bw_buf_puts(out, ",{\"type\":\"text\",\"text\":");
                bw_buf_put_json_cstr(out, amsg);
                bw_buf_putc(out, '}');
            }
        } else {
            char msg[4300];
            if (aref && aref->type == BW_J_NUM) {
                snprintf(msg, sizeof(msg), "Saved screenshot to %s (annotated %lld refs)",
                         bw_json_str(pth, ""), (long long)bw_json_i64(aref, 0));
            } else {
                snprintf(msg, sizeof(msg), "Saved screenshot to %s", bw_json_str(pth, ""));
            }
            bw_buf_puts(out, "{\"type\":\"text\",\"text\":");
            bw_buf_put_json_cstr(out, msg);
            bw_buf_putc(out, '}');
        }
        bw_json_free(rj);
    } else if (!has_res) {
        bw_buf_puts(out, "{\"type\":\"text\",\"text\":\"OK\"}");
    } else {
        bw_buf_puts(out, "{\"type\":\"text\",\"text\":");
        bw_buf_put_json_str(out, res_json.data, res_json.len);
        bw_buf_putc(out, '}');
    }

    bw_buf_puts(out, "]}}");
    bw_buf_free(&res_json);
    return 1;
}

// ============================================================================
// Concurrent MCP Runtime (4-worker pool with per-session serialization,
// notifications/cancelled, close interrupts wait, clean stdin EOF drain)
// ============================================================================

typedef struct {
    char  **slots;
    size_t  total;
    size_t  remaining;
} McpBatch;

struct McpRuntime;

typedef struct {
    char               name[256];
    BwEngine           eng;
    int                busy;
    int                active_is_wait;
    int                abort_close;
    int                cancel_req;
    char               active_req_id[128];
    struct McpRuntime *rt;
} McpSessionSlot;

typedef struct McpWork {
    BwJson         *req;        // owned single request JSON object (for tools/call)
    McpBatch       *batch;      // optional shared batch aggregator
    size_t          batch_slot;
    int             is_close;
    int             is_wait;
    int             cancelled;
    char            sess_name[256];
    char            req_id_key[128];
    struct McpWork *next;
} McpWork;

typedef struct McpRuntime {
    McpConfig            cfg;
    BwUserConfig         user_cfg;
    bw_mutex_t           mu;
    bw_mutex_t           out_mu;
    bw_cond_t            cv;
    McpWork             *q_head;
    McpWork             *q_tail;
    int                  in_flight;
    int                  eof;
    int                  shutdown;
    int                  keep_alive_ms;
    int                  reaper_active;
    McpSessionSlot      *sessions[BW_MCP_MAX_SESSIONS];
    int                  session_count;
    BwWarmPool          *warm_pool;
    BwSharedBrowserPool *shared_pool;
} McpRuntime;

static void mcp_write_line_sync(McpRuntime *rt, const char *data, size_t len) {
    bw_mu_lock(&rt->out_mu);
    fwrite(data, 1, len, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    bw_mu_unlock(&rt->out_mu);
}

static int mcp_slot_cancel_check(void *ud, const char *session_name) {
    (void)session_name;
    McpSessionSlot *slot = (McpSessionSlot *)ud;
    if (!slot || !slot->rt) return 0;
    McpRuntime *rt = slot->rt;
    bw_mu_lock(&rt->mu);
    int aborted = (rt->shutdown || g_stop_requested || slot->abort_close || slot->cancel_req);
    bw_mu_unlock(&rt->mu);
    return aborted;
}

// Caller MUST hold rt->mu!
static int mcp_has_queued_for_session_locked(McpRuntime *rt, const char *sname) {
    for (McpWork *w = rt->q_head; w; w = w->next) {
        if (strcmp(w->sess_name, sname) == 0) return 1;
    }
    return 0;
}

// Caller MUST hold rt->mu! Reclaims any idle, closed session slots to prevent slot exhaustion.
static void mcp_reclaim_idle_slots_locked(McpRuntime *rt) {
    for (int i = 0; i < rt->session_count; ) {
        McpSessionSlot *s = rt->sessions[i];
        if (!s->busy && s->eng.count == 0 && !mcp_has_queued_for_session_locked(rt, s->name)) {
            bw_engine_close_all(&s->eng);
            free(s);
            for (int j = i + 1; j < rt->session_count; j++) rt->sessions[j - 1] = rt->sessions[j];
            rt->session_count--;
        } else {
            i++;
        }
    }
}

// Caller MUST hold rt->mu!
static McpSessionSlot *mcp_get_or_create_slot_locked(McpRuntime *rt, const char *sname) {
    for (int i = 0; i < rt->session_count; i++) {
        if (strcmp(rt->sessions[i]->name, sname) == 0) return rt->sessions[i];
    }
    if (rt->session_count >= BW_MCP_MAX_SESSIONS) {
        mcp_reclaim_idle_slots_locked(rt);
        if (rt->session_count >= BW_MCP_MAX_SESSIONS) return NULL;
    }
    McpSessionSlot *slot = (McpSessionSlot *)calloc(1, sizeof(McpSessionSlot));
    if (!slot) return NULL;
    snprintf(slot->name, sizeof(slot->name), "%s", sname);
    slot->rt = rt;
    bw_engine_init_with_cfg(&slot->eng, NULL, &rt->user_cfg);
    if (rt->cfg.def_profile[0]) {
        snprintf(slot->eng.default_profile, sizeof(slot->eng.default_profile), "%s", rt->cfg.def_profile);
    }
    slot->eng.cancel_cb = mcp_slot_cancel_check;
    slot->eng.cancel_ud = slot;
    slot->eng.warm_pool = rt->warm_pool;
    slot->eng.shared_pool = rt->shared_pool;
    rt->sessions[rt->session_count++] = slot;
    return slot;
}

static void serialize_id_key(const BwJson *id, char *out, size_t cap) {
    out[0] = '\0';
    if (!id || (id->type != BW_J_STR && id->type != BW_J_NUM)) return;
    BwBuf b;
    bw_buf_init(&b, 64);
    bw_json_serialize(id, &b);
    if (b.data) snprintf(out, cap, "%.*s", (int)b.len, b.data);
    bw_buf_free(&b);
}

static void mcp_batch_complete_slot(McpRuntime *rt, McpBatch *b, size_t slot, const char *data, size_t len) {
    char *copy = NULL;
    if (data && len > 0) {
        copy = (char *)malloc(len + 1);
        if (copy) { memcpy(copy, data, len); copy[len] = '\0'; }
    }
    int emit_now = 0;
    bw_mu_lock(&rt->mu);
    b->slots[slot] = copy;
    b->remaining--;
    if (b->remaining == 0) emit_now = 1;
    bw_mu_unlock(&rt->mu);

    if (emit_now) {
        BwBuf out;
        bw_buf_init(&out, 1024);
        bw_buf_putc(&out, '[');
        int emitted = 0;
        for (size_t i = 0; i < b->total; i++) {
            if (b->slots[i]) {
                if (emitted > 0) bw_buf_putc(&out, ',');
                bw_buf_puts(&out, b->slots[i]);
                emitted++;
                free(b->slots[i]);
            }
        }
        bw_buf_putc(&out, ']');
        if (emitted > 0) mcp_write_line_sync(rt, out.data, out.len);
        bw_buf_free(&out);
        free(b->slots);
        free(b);
    }
}

static int is_instant_mcp_request(const BwJson *req) {
    if (!req || req->type != BW_J_OBJ) return 1;
    const char *jrpc = bw_json_str(bw_json_get(req, "jsonrpc"), NULL);
    const char *method = bw_json_str(bw_json_get(req, "method"), NULL);
    int has_id = bw_json_has(req, "id");
    const BwJson *id = bw_json_get(req, "id");
    if (!jrpc || strcmp(jrpc, "2.0") != 0 || !method ||
        (has_id && (!id || (id->type != BW_J_STR && id->type != BW_J_NUM)))) return 1;
    if (!has_id) return 1;
    return (strcmp(method, "tools/call") != 0);
}

static void handle_mcp_cancel_notification(McpRuntime *rt, const BwJson *req) {
    const BwJson *params = bw_json_get(req, "params");
    const BwJson *rid = bw_json_get(params, "requestId");
    char key[128];
    serialize_id_key(rid, key, sizeof(key));
    if (!key[0]) return;
    bw_mu_lock(&rt->mu);
    for (int i = 0; i < rt->session_count; i++) {
        if (rt->sessions[i]->busy && strcmp(rt->sessions[i]->active_req_id, key) == 0) {
            rt->sessions[i]->cancel_req = 1;
        }
    }
    for (McpWork *w = rt->q_head; w; w = w->next) {
        if (strcmp(w->req_id_key, key) == 0) w->cancelled = 1;
    }
    bw_cv_broadcast(&rt->cv);
    bw_mu_unlock(&rt->mu);
}

static void submit_single_mcp_req(McpRuntime *rt, const BwJson *req, McpBatch *batch, size_t batch_slot) {
    if (is_instant_mcp_request(req)) {
        if (req && req->type == BW_J_OBJ && !bw_json_has(req, "id")) {
            const char *m = bw_json_str(bw_json_get(req, "method"), "");
            if (strcmp(m, "notifications/cancelled") == 0) {
                handle_mcp_cancel_notification(rt, req);
            }
        }
        BwBuf out;
        bw_buf_init(&out, 512);
        int has_r = 0;
        handle_mcp_request(NULL, &rt->cfg, req, &out, &has_r);
        if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, has_r ? out.data : NULL, has_r ? out.len : 0);
        else if (has_r) mcp_write_line_sync(rt, out.data, out.len);
        bw_buf_free(&out);
        return;
    }

    // Async tools/call: serialize standalone copy so worker owns it safely
    BwBuf ser;
    bw_buf_init(&ser, 512);
    bw_json_serialize(req, &ser);
    BwJson *cloned = bw_json_parse(ser.data, ser.len);
    bw_buf_free(&ser);
    if (!cloned) {
        BwBuf eb;
        bw_buf_init(&eb, 192);
        write_rpc_error(&eb, bw_json_get(req, "id"), -32603, "Out of memory");
        if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, eb.data, eb.len);
        else mcp_write_line_sync(rt, eb.data, eb.len);
        bw_buf_free(&eb);
        return;
    }

    const BwJson *params = bw_json_get(req, "params");
    const char *tname = bw_json_str(bw_json_get(params, "name"), "");
    int is_close = (strcmp(tname, "browser_close") == 0);
    int is_wait  = (strcmp(tname, "browser_wait") == 0);
    const char *sname = bw_json_str(bw_json_get(bw_json_get(params, "arguments"), "session"), NULL);
    if (!sname || !sname[0]) sname = rt->cfg.def_session[0] ? rt->cfg.def_session : "default";

    McpWork *w = (McpWork *)calloc(1, sizeof(McpWork));
    if (!w) {
        bw_json_free(cloned);
        BwBuf eb;
        bw_buf_init(&eb, 192);
        write_rpc_error(&eb, bw_json_get(req, "id"), -32603, "Out of memory");
        if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, eb.data, eb.len);
        else mcp_write_line_sync(rt, eb.data, eb.len);
        bw_buf_free(&eb);
        return;
    }
    w->req = cloned;
    w->batch = batch;
    w->batch_slot = batch_slot;
    w->is_close = is_close;
    w->is_wait = is_wait;
    snprintf(w->sess_name, sizeof(w->sess_name), "%s", sname);
    serialize_id_key(bw_json_get(req, "id"), w->req_id_key, sizeof(w->req_id_key));

    bw_mu_lock(&rt->mu);
    if (rt->in_flight >= BW_MAX_IN_FLIGHT) {
        bw_mu_unlock(&rt->mu);
        bw_json_free(cloned);
        free(w);
        BwBuf eb;
        bw_buf_init(&eb, 192);
        write_rpc_error(&eb, bw_json_get(req, "id"), -32000, "Too many concurrent requests");
        if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, eb.data, eb.len);
        else mcp_write_line_sync(rt, eb.data, eb.len);
        bw_buf_free(&eb);
        return;
    }

    // Prevent two concurrent MCP sessions from colliding on Chrome's SingletonLock
    // when a persistent profile is configured on the server (via --profile, env, or config.json).
    if (strcmp(tname, "browser_open") == 0 || strcmp(tname, "browser_batch") == 0) {
        const char *prof = rt->cfg.def_profile[0] ? rt->cfg.def_profile : getenv("BLOODWRIGHT_PROFILE");
        if (prof && prof[0]) {
            for (int i = 0; i < rt->session_count; i++) {
                if (strcmp(rt->sessions[i]->name, sname) != 0 &&
                    (rt->sessions[i]->busy || rt->sessions[i]->eng.count > 0 ||
                     mcp_has_queued_for_session_locked(rt, rt->sessions[i]->name))) {
                    bw_mu_unlock(&rt->mu);
                    bw_json_free(cloned);
                    free(w);
                    BwBuf eb;
                    bw_buf_init(&eb, 256);
                    write_mcp_tool_err(&eb, bw_json_get(req, "id"),
                        "Persistent profile is already in use by another active session; close it before opening a second session");
                    if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, eb.data, eb.len);
                    else mcp_write_line_sync(rt, eb.data, eb.len);
                    bw_buf_free(&eb);
                    return;
                }
            }
        }
    }

    McpSessionSlot *slot = mcp_get_or_create_slot_locked(rt, sname);
    if (!slot) {
        bw_mu_unlock(&rt->mu);
        bw_json_free(cloned);
        free(w);
        BwBuf eb;
        bw_buf_init(&eb, 192);
        write_mcp_tool_err(&eb, bw_json_get(req, "id"), "Too many active sessions");
        if (batch) mcp_batch_complete_slot(rt, batch, batch_slot, eb.data, eb.len);
        else mcp_write_line_sync(rt, eb.data, eb.len);
        bw_buf_free(&eb);
        return;
    }
    // Only interrupt an active browser_wait when NO earlier queued ops are ahead of browser_close!
    // Never abort an in-flight browser_open or pipelined browser_eval ahead of browser_close.
    if (is_close && slot->busy && slot->active_is_wait && !mcp_has_queued_for_session_locked(rt, sname)) {
        slot->abort_close = 1;
    }

    if (rt->q_tail) { rt->q_tail->next = w; rt->q_tail = w; }
    else { rt->q_head = rt->q_tail = w; }
    rt->in_flight++;
    bw_cv_broadcast(&rt->cv);
    bw_mu_unlock(&rt->mu);
}

static void process_mcp_line_rt(McpRuntime *rt, const char *line, size_t len) {
    BwJson *parsed = bw_json_parse(line, len);
    if (!parsed) {
        BwBuf out;
        bw_buf_init(&out, 128);
        write_rpc_error(&out, NULL, -32700, "Parse error");
        mcp_write_line_sync(rt, out.data, out.len);
        bw_buf_free(&out);
        return;
    }

    if (parsed->type == BW_J_ARR) {
        if (parsed->u.arr.len == 0) {
            BwBuf out;
            bw_buf_init(&out, 128);
            write_rpc_error(&out, NULL, -32600, "Invalid Request");
            mcp_write_line_sync(rt, out.data, out.len);
            bw_buf_free(&out);
        } else if (parsed->u.arr.len > BW_MAX_BATCH_SIZE) {
            BwBuf out;
            bw_buf_init(&out, 128);
            write_rpc_error(&out, NULL, -32600, "Batch exceeds 32 requests");
            mcp_write_line_sync(rt, out.data, out.len);
            bw_buf_free(&out);
        } else {
            McpBatch *b = (McpBatch *)calloc(1, sizeof(McpBatch));
            char **sl = b ? (char **)calloc(parsed->u.arr.len, sizeof(char *)) : NULL;
            if (!b || !sl) {
                free(sl); free(b);
                BwBuf out;
                bw_buf_init(&out, 128);
                write_rpc_error(&out, NULL, -32603, "Out of memory");
                mcp_write_line_sync(rt, out.data, out.len);
                bw_buf_free(&out);
            } else {
                b->total = parsed->u.arr.len;
                b->remaining = parsed->u.arr.len;
                b->slots = sl;
                for (size_t i = 0; i < parsed->u.arr.len; i++) {
                    submit_single_mcp_req(rt, parsed->u.arr.items[i], b, i);
                }
            }
        }
    } else {
        submit_single_mcp_req(rt, parsed, NULL, 0);
    }

    bw_json_free(parsed);
}

#ifdef _WIN32
static DWORD WINAPI mcp_worker_main(LPVOID arg)
#else
static void *mcp_worker_main(void *arg)
#endif
{
    McpRuntime *rt = (McpRuntime *)arg;
    for (;;) {
        bw_mu_lock(&rt->mu);
        McpWork *w = NULL;
        McpSessionSlot *slot = NULL;
        for (;;) {
            // Find the earliest queued item whose session slot is currently free!
            McpWork *prev = NULL, *cur = rt->q_head;
            while (cur) {
                McpSessionSlot *s = mcp_get_or_create_slot_locked(rt, cur->sess_name);
                if (s && !s->busy) {
                    if (prev) prev->next = cur->next;
                    else rt->q_head = cur->next;
                    if (rt->q_tail == cur) rt->q_tail = prev;
                    cur->next = NULL;
                    w = cur;
                    slot = s;
                    slot->busy = 1;
                    slot->active_is_wait = w->is_wait;
                    slot->cancel_req = 0;
                    slot->abort_close = 0;
                    snprintf(slot->active_req_id, sizeof(slot->active_req_id), "%s", w->req_id_key);
                    break;
                }
                prev = cur;
                cur = cur->next;
            }
            if (w) break;
            if ((rt->eof && !rt->q_head) || rt->shutdown || g_stop_requested) {
                bw_mu_unlock(&rt->mu);
                goto done;
            }
            if (rt->keep_alive_ms > 0 && rt->shared_pool && !rt->reaper_active) {
                rt->reaper_active = 1;
                bw_cv_wait_ms(&rt->cv, &rt->mu, 500);
                rt->reaper_active = 0;
                bw_mu_unlock(&rt->mu);
                bw_shared_pool_reap_idle(rt->shared_pool);
                bw_mu_lock(&rt->mu);
            } else {
                bw_cv_wait(&rt->cv, &rt->mu);
            }
        }
        int was_cancelled = w->cancelled;
        bw_mu_unlock(&rt->mu);

        BwBuf out;
        bw_buf_init(&out, 1024);
        int has_r = 0;
        if (was_cancelled) {
            write_mcp_tool_err(&out, bw_json_get(w->req, "id"), "Operation cancelled");
            has_r = 1;
        } else {
            handle_mcp_request(&slot->eng, &rt->cfg, w->req, &out, &has_r);
        }
        if (w->batch) mcp_batch_complete_slot(rt, w->batch, w->batch_slot, has_r ? out.data : NULL, has_r ? out.len : 0);
        else if (has_r) mcp_write_line_sync(rt, out.data, out.len);
        bw_buf_free(&out);
        bw_json_free(w->req);
        free(w);

        // Immediately release disconnected sessions so shared-host refcounts, persistent profile claims,
        // and session slots never leak after a browser crash!
        if (slot->eng.count > 0 && slot->eng.sessions[0] && slot->eng.sessions[0]->cdp.disconnected) {
            bw_engine_close_all(&slot->eng);
        }

        bw_mu_lock(&rt->mu);
        slot->busy = 0;
        slot->active_is_wait = 0;
        slot->abort_close = 0;
        slot->cancel_req = 0;
        slot->active_req_id[0] = '\0';
        rt->in_flight--;
        if (slot->eng.count == 0) mcp_reclaim_idle_slots_locked(rt);
        bw_cv_broadcast(&rt->cv);
        bw_mu_unlock(&rt->mu);
    }
done:
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

int32_t bw_run_mcp(const uint8_t *session, size_t session_len,
                   const uint8_t *engine, size_t engine_len,
                   const uint8_t *cdp_url, size_t cdp_len,
                   const uint8_t *profile, size_t profile_len,
                   int32_t headed, int32_t timeout_ms, int32_t warm) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    signal(SIGINT, on_term_signal);
    signal(SIGTERM, on_term_signal);

    McpRuntime *rt = (McpRuntime *)calloc(1, sizeof(McpRuntime));
    if (!rt) return 1;
    bw_mu_init(&rt->mu);
    bw_mu_init(&rt->out_mu);
    bw_cv_init(&rt->cv);

    if (session && session_len) {
        size_t n = session_len < sizeof(rt->cfg.def_session) - 1 ? session_len : sizeof(rt->cfg.def_session) - 1;
        memcpy(rt->cfg.def_session, session, n);
    }
    if (engine && engine_len) {
        size_t n = engine_len < sizeof(rt->cfg.def_engine) - 1 ? engine_len : sizeof(rt->cfg.def_engine) - 1;
        memcpy(rt->cfg.def_engine, engine, n);
    }
    if (cdp_url && cdp_len) {
        size_t n = cdp_len < sizeof(rt->cfg.def_cdp_url) - 1 ? cdp_len : sizeof(rt->cfg.def_cdp_url) - 1;
        memcpy(rt->cfg.def_cdp_url, cdp_url, n);
    }
    if (profile && profile_len) {
        size_t n = profile_len < sizeof(rt->cfg.def_profile) - 1 ? profile_len : sizeof(rt->cfg.def_profile) - 1;
        memcpy(rt->cfg.def_profile, profile, n);
    }
    if (headed) { rt->cfg.has_def_headless = 1; rt->cfg.def_headless = 0; }
    rt->cfg.def_timeout = timeout_ms;
    const char *allow = getenv("BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS");
    rt->cfg.allow_unsafe_urls = (allow && strcmp(allow, "1") == 0);

    const char *out_env = getenv("BLOODWRIGHT_MCP_OUTPUT_DIR");
    if (out_env && out_env[0]) {
        uint8_t rb[4096];
        int32_t rn = bw_resolve_path((const uint8_t *)out_env, strlen(out_env), rb, sizeof(rb) - 1);
        if (rn > 0) { memcpy(rt->cfg.output_dir, rb, (size_t)rn); rt->cfg.output_dir[rn] = '\0'; }
    } else {
#ifdef _WIN32
        _getcwd(rt->cfg.output_dir, (int)sizeof(rt->cfg.output_dir));
#else
        if (!getcwd(rt->cfg.output_dir, sizeof(rt->cfg.output_dir))) strcpy(rt->cfg.output_dir, "/tmp");
#endif
    }

    const char *env_warm = getenv("BLOODWRIGHT_WARM");
    const char *env_prof = getenv("BLOODWRIGHT_PROFILE");
    const char *env_cdp  = getenv("BLOODWRIGHT_CDP_URL");
    BwUserConfig mcp_ucfg;
    bw_load_user_config(&mcp_ucfg);
    rt->user_cfg = mcp_ucfg;
    if (!rt->cfg.def_cdp_url[0] && env_cdp && env_cdp[0]) {
        snprintf(rt->cfg.def_cdp_url, sizeof(rt->cfg.def_cdp_url), "%s", env_cdp);
    } else if (!rt->cfg.def_cdp_url[0] && mcp_ucfg.cdp_url[0]) {
        snprintf(rt->cfg.def_cdp_url, sizeof(rt->cfg.def_cdp_url), "%s", mcp_ucfg.cdp_url);
    }
    if (!rt->cfg.def_profile[0] && env_prof && env_prof[0]) {
        snprintf(rt->cfg.def_profile, sizeof(rt->cfg.def_profile), "%s", env_prof);
    } else if (!rt->cfg.def_profile[0] && mcp_ucfg.profile[0]) {
        snprintf(rt->cfg.def_profile, sizeof(rt->cfg.def_profile), "%s", mcp_ucfg.profile);
    }
    int has_any_prof = (rt->cfg.def_profile[0] != '\0');
    int cfg_headed = (mcp_ucfg.has_headed && mcp_ucfg.headed);
    int enable_warm = ((warm & 1) != 0) || (env_warm && strcmp(env_warm, "1") == 0);
    int enable_keep_warm = enable_warm || ((warm & 2) != 0);
    bw_async_rmdir_start();
    rt->shared_pool = bw_shared_pool_create(NULL);
    if (rt->shared_pool) {
        int ka_ms = parse_keep_alive_ms_env(enable_keep_warm ? 30000 : 0);
        rt->keep_alive_ms = ka_ms;
        if (ka_ms > 0) bw_shared_pool_set_keep_alive(rt->shared_pool, ka_ms);
    }
    if (enable_warm && !headed && !cfg_headed && !rt->cfg.def_cdp_url[0] && !has_any_prof) {
        rt->warm_pool = bw_warm_pool_create(NULL, rt->cfg.def_engine[0] ? rt->cfg.def_engine : "auto");
    }

#ifdef _WIN32
    HANDLE workers[BW_MCP_WORKERS] = {0};
    for (int i = 0; i < BW_MCP_WORKERS; i++) {
        workers[i] = CreateThread(NULL, 0, mcp_worker_main, rt, 0, NULL);
    }
#else
    pthread_t workers[BW_MCP_WORKERS];
    int workers_started = 0;
    for (int i = 0; i < BW_MCP_WORKERS; i++) {
        if (pthread_create(&workers[i], NULL, mcp_worker_main, rt) == 0) workers_started++;
    }
#endif

    char *line_buf = (char *)malloc(BW_MAX_LINE_BYTES + 1);
    if (!line_buf) {
        bw_mu_lock(&rt->mu); rt->shutdown = 1; bw_cv_broadcast(&rt->cv); bw_mu_unlock(&rt->mu);
#ifdef _WIN32
        for (int i = 0; i < BW_MCP_WORKERS; i++) if (workers[i]) { WaitForSingleObject(workers[i], INFINITE); CloseHandle(workers[i]); }
#else
        for (int i = 0; i < workers_started; i++) pthread_join(workers[i], NULL);
#endif
        if (rt->warm_pool) { bw_warm_pool_destroy(rt->warm_pool); rt->warm_pool = NULL; }
        if (rt->shared_pool) { bw_shared_pool_destroy(rt->shared_pool); rt->shared_pool = NULL; }
        bw_async_rmdir_drain_and_stop();
        bw_mu_destroy(&rt->mu); bw_mu_destroy(&rt->out_mu); bw_cv_destroy(&rt->cv);
        free(rt);
        return 1;
    }
    size_t buffered = 0;
    int discarding = 0;
    int after_cr = 0;

    char chunk[16384];
    while (!g_stop_requested) {
#ifdef _WIN32
        int n = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        ssize_t n = read(STDIN_FILENO, chunk, sizeof(chunk));
#endif
        if (n < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (n == 0) break;

        for (intptr_t i = 0; i < (intptr_t)n; i++) {
            unsigned char b = (unsigned char)chunk[i];
            if (b == '\r' || b == '\n') {
                if (!(after_cr && b == '\n')) {
                    if (!discarding) {
                        line_buf[buffered] = '\0';
                        process_mcp_line_rt(rt, line_buf, buffered);
                    }
                    buffered = 0;
                    discarding = 0;
                }
                after_cr = (b == '\r');
                continue;
            }
            after_cr = 0;
            if (discarding) continue;
            if (buffered + 1 > BW_MAX_LINE_BYTES) {
                discarding = 1;
                buffered = 0;
                BwBuf eb;
                bw_buf_init(&eb, 128);
                write_rpc_error(&eb, NULL, -32600, "JSON-RPC line exceeds 1 MiB");
                mcp_write_line_sync(rt, eb.data, eb.len);
                bw_buf_free(&eb);
                continue;
            }
            line_buf[buffered++] = (char)b;
        }
    }

    if (buffered > 0 && !discarding && !g_stop_requested) {
        line_buf[buffered] = '\0';
        process_mcp_line_rt(rt, line_buf, buffered);
    }

    free(line_buf);
    if (g_stop_requested && rt->shared_pool) {
        bw_shared_pool_begin_shutdown(rt->shared_pool);
    }
    bw_mu_lock(&rt->mu);
    // On normal stdin EOF, drain all queued/in-flight requests cleanly (do NOT abort them!).
    // Only set shutdown=1 on explicit SIGINT/SIGTERM.
    rt->eof = 1;
    if (g_stop_requested) {
        rt->shutdown = 1;
    }
    bw_cv_broadcast(&rt->cv);
    bw_mu_unlock(&rt->mu);

#ifdef _WIN32
    for (int i = 0; i < BW_MCP_WORKERS; i++) {
        if (workers[i]) { WaitForSingleObject(workers[i], INFINITE); CloseHandle(workers[i]); }
    }
#else
    for (int i = 0; i < workers_started; i++) {
        pthread_join(workers[i], NULL);
    }
#endif
    // Mark shared_pool shutting down before closing remaining sessions so keep-alive sessions
    // take the instant sole-teardown path instead of waiting on disposeBrowserContext!
    if (rt->shared_pool) bw_shared_pool_begin_shutdown(rt->shared_pool);
    for (int i = 0; i < rt->session_count; i++) {
        bw_engine_close_all(&rt->sessions[i]->eng);
        free(rt->sessions[i]);
    }
    if (rt->warm_pool) {
        bw_warm_pool_destroy(rt->warm_pool);
        rt->warm_pool = NULL;
    }
    if (rt->shared_pool) {
        bw_shared_pool_destroy(rt->shared_pool);
        rt->shared_pool = NULL;
    }
    bw_async_rmdir_drain_and_stop();
    bw_mu_destroy(&rt->mu);
    bw_mu_destroy(&rt->out_mu);
    bw_cv_destroy(&rt->cv);
    free(rt);
    return 0;
}

// ============================================================================
// Native Daemon Server (Win32 Advapi32 ACL + TCP_NODELAY; Linux AF_UNIX 0600)
// ============================================================================

#ifdef _WIN32
// Locks a Windows file or directory to ONLY the current user SID with PROTECTED_DACL (~0.2ms!)
static int restrict_windows_acl_native(const char *path, int is_dir) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    DWORD needed = 0;
    GetTokenInformation(tok, TokenUser, NULL, 0, &needed);
    TOKEN_USER *tu = (TOKEN_USER *)malloc(needed);
    if (!tu) { CloseHandle(tok); return 0; }
    if (!GetTokenInformation(tok, TokenUser, tu, needed, &needed)) {
        free(tu);
        CloseHandle(tok);
        return 0;
    }
    CloseHandle(tok);

    EXPLICIT_ACCESSW ea;
    memset(&ea, 0, sizeof(ea));
    ea.grfAccessPermissions = FILE_ALL_ACCESS;
    ea.grfAccessMode = SET_ACCESS;
    ea.grfInheritance = is_dir ? (CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE) : NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = (LPWCH)tu->User.Sid;

    PACL new_dacl = NULL;
    DWORD rc = SetEntriesInAclW(1, &ea, NULL, &new_dacl);
    free(tu);
    if (rc != ERROR_SUCCESS) return 0;

    int wlen = MultiByteToWideChar(CP_ACP, 0, path, -1, NULL, 0);
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) { LocalFree(new_dacl); return 0; }
    MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, wlen);

    rc = SetNamedSecurityInfoW(wpath, SE_FILE_OBJECT,
                               DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                               NULL, NULL, new_dacl, NULL);
    free(wpath);
    LocalFree(new_dacl);
    return (rc == ERROR_SUCCESS);
}
#endif

static int daemon_pid_alive(int pid) {
    if (pid <= 0) return 0;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return 0;
    DWORD code = 0;
    int alive = (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE);
    CloseHandle(h);
    return alive;
#else
    return (kill((pid_t)pid, 0) == 0 || errno == EPERM);
#endif
}

static void cleanup_orphaned_profiles(const char *profile_dir) {
#ifdef _WIN32
    char pat[1050];
    snprintf(pat, sizeof(pat), "%s\\chromium-*", profile_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        int pid = 0;
        if (sscanf(fd.cFileName, "chromium-%d-", &pid) == 1 && !daemon_pid_alive(pid)) {
            char full[1050];
            snprintf(full, sizeof(full), "%s\\%s", profile_dir, fd.cFileName);
            bw_rmdir_rf(full);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(profile_dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        int pid = 0;
        if (sscanf(e->d_name, "chromium-%d-", &pid) == 1 && !daemon_pid_alive(pid)) {
            char full[1050];
            snprintf(full, sizeof(full), "%s/%s", profile_dir, e->d_name);
            bw_rmdir_rf(full);
        }
    }
    closedir(d);
#endif
}

static int send_all_sock(bw_sock_t s, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int w = send(s, buf + sent, (int)(len - sent), 0);
#else
        ssize_t w = send(s, buf + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (w <= 0) return 0;
        sent += (size_t)w;
    }
    return 1;
}

typedef struct DaemonClientConn {
    bw_sock_t  sock;
    bw_mutex_t write_mu;
    BwBuf      rbuf;         // main-loop thread only
    int        disconnected; // guarded by rt->mu
    int        refcount;     // guarded by rt->mu; closed & freed at 0
} DaemonClientConn;

struct DaemonRuntime;

typedef struct DaemonSessionSlot {
    char                  name[256];
    BwEngine              eng;
    int                   busy;            // guarded by rt->mu
    int                   is_open;         // guarded by rt->mu
    DaemonClientConn     *active_conn;     // guarded by rt->mu (borrowed while busy)
    double                active_deadline; // guarded by rt->mu
    struct DaemonRuntime *rt;
} DaemonSessionSlot;

typedef struct DaemonWork {
    DaemonClientConn  *conn;        // holds 1 ref
    BwJson            *req;         // owned
    char               method[64];
    char               sess_name[256];
    int                is_list_sessions;
    double             deadline_ms; // 0 = no timeout
    struct DaemonWork *next;
} DaemonWork;

typedef struct DaemonRuntime {
    char                 profile_dir[4200];
    BwUserConfig         user_cfg;
    bw_mutex_t           mu;
    bw_cond_t            cv;
    DaemonWork          *q_head;
    DaemonWork          *q_tail;
    int                  in_flight;
    int                  shutdown;
    double               last_activity;
    DaemonSessionSlot   *sessions[BW_DAEMON_MAX_SESSIONS];
    int                  session_count;
    BwWarmPool          *warm_pool;
    BwSharedBrowserPool *shared_pool;
} DaemonRuntime;

static void daemon_conn_unref(DaemonRuntime *rt, DaemonClientConn *conn) {
    if (!conn) return;
    int do_free = 0;
    bw_mu_lock(&rt->mu);
    conn->refcount--;
    if (conn->refcount <= 0) do_free = 1;
    bw_mu_unlock(&rt->mu);
    if (do_free) {
        if (conn->sock != BW_BAD_SOCK) {
#ifdef _WIN32
            closesocket(conn->sock);
#else
            close(conn->sock);
#endif
            conn->sock = BW_BAD_SOCK;
        }
        bw_mu_destroy(&conn->write_mu);
        free(conn);
    }
}

static int daemon_conn_send(DaemonRuntime *rt, DaemonClientConn *conn, const char *data, size_t len) {
    bw_mu_lock(&rt->mu);
    int disc = conn->disconnected;
    bw_mu_unlock(&rt->mu);
    if (disc) return 0;
    bw_mu_lock(&conn->write_mu);
    int ok = send_all_sock(conn->sock, data, len);
    bw_mu_unlock(&conn->write_mu);
    if (!ok) {
        bw_mu_lock(&rt->mu);
        conn->disconnected = 1;
        bw_mu_unlock(&rt->mu);
    }
    return ok;
}

static int daemon_slot_cancel_check(void *ud, const char *session_name) {
    (void)session_name;
    DaemonSessionSlot *slot = (DaemonSessionSlot *)ud;
    if (!slot || !slot->rt) return 0;
    DaemonRuntime *rt = slot->rt;
    bw_mu_lock(&rt->mu);
    int cancelled = (rt->shutdown || g_stop_requested ||
                     (slot->active_conn && slot->active_conn->disconnected));
    double dl = slot->active_deadline;
    bw_mu_unlock(&rt->mu);
    if (cancelled) return 1;
    if (dl > 0.0 && bw_now_ms() >= dl) return 1;
    return 0;
}

// Caller MUST hold rt->mu!
static int daemon_has_queued_for_session_locked(DaemonRuntime *rt, const char *sname) {
    for (DaemonWork *w = rt->q_head; w; w = w->next) {
        if (!w->is_list_sessions && strcmp(w->sess_name, sname) == 0) return 1;
    }
    return 0;
}

// Caller MUST hold rt->mu!
static void daemon_reclaim_idle_slots_locked(DaemonRuntime *rt) {
    for (int i = 0; i < rt->session_count; ) {
        DaemonSessionSlot *s = rt->sessions[i];
        if (!s->busy && !s->is_open && s->eng.count == 0 && !daemon_has_queued_for_session_locked(rt, s->name)) {
            bw_engine_close_all(&s->eng);
            free(s);
            for (int j = i + 1; j < rt->session_count; j++) rt->sessions[j - 1] = rt->sessions[j];
            rt->session_count--;
        } else {
            i++;
        }
    }
}

// Caller MUST hold rt->mu!
static DaemonSessionSlot *daemon_get_or_create_slot_locked(DaemonRuntime *rt, const char *sname) {
    for (int i = 0; i < rt->session_count; i++) {
        if (strcmp(rt->sessions[i]->name, sname) == 0) return rt->sessions[i];
    }
    if (rt->session_count >= BW_DAEMON_MAX_SESSIONS) {
        daemon_reclaim_idle_slots_locked(rt);
        if (rt->session_count >= BW_DAEMON_MAX_SESSIONS) return NULL;
    }
    DaemonSessionSlot *slot = (DaemonSessionSlot *)calloc(1, sizeof(DaemonSessionSlot));
    if (!slot) return NULL;
    snprintf(slot->name, sizeof(slot->name), "%s", sname);
    slot->rt = rt;
    bw_engine_init_with_cfg(&slot->eng, rt->profile_dir, &rt->user_cfg);
    slot->eng.cancel_cb = daemon_slot_cancel_check;
    slot->eng.cancel_ud = slot;
    slot->eng.warm_pool = rt->warm_pool;
    slot->eng.shared_pool = rt->shared_pool;
    rt->sessions[rt->session_count++] = slot;
    return slot;
}

static void daemon_exec_list_sessions(DaemonRuntime *rt, const BwJson *id, DaemonClientConn *conn) {
    char names[BW_DAEMON_MAX_SESSIONS][256];
    int ncount = 0;
    DaemonSessionSlot *to_probe[BW_DAEMON_MAX_SESSIONS];
    int probe_alive[BW_DAEMON_MAX_SESSIONS];
    int pcount = 0;

    // Single lock pass: record busy open sessions and pin idle open slots (busy=1) so
    // concurrent reclamation cannot shift indices or free them while probing outside rt->mu!
    bw_mu_lock(&rt->mu);
    for (int i = 0; i < rt->session_count; i++) {
        DaemonSessionSlot *s = rt->sessions[i];
        if (!s->is_open) continue;
        if (s->busy) {
            if (ncount < BW_DAEMON_MAX_SESSIONS) {
                snprintf(names[ncount++], sizeof(names[0]), "%s", s->name);
            }
        } else if (pcount < BW_DAEMON_MAX_SESSIONS) {
            s->busy = 1;
            to_probe[pcount++] = s;
        }
    }
    bw_mu_unlock(&rt->mu);

    for (int k = 0; k < pcount; k++) {
        DaemonSessionSlot *s = to_probe[k];
        int alive = 0;
        if (s->eng.count > 0 && s->eng.sessions[0]) {
            while (bw_cdp_poll(&s->eng.sessions[0]->cdp, 0) > 0) {}
            if (s->eng.sessions[0]->cdp.disconnected) {
                bw_engine_close_all(&s->eng);
            } else {
                alive = 1;
            }
        }
        probe_alive[k] = alive;
    }

    if (pcount > 0) {
        bw_mu_lock(&rt->mu);
        for (int k = 0; k < pcount; k++) {
            DaemonSessionSlot *s = to_probe[k];
            s->is_open = probe_alive[k];
            s->busy = 0;
            if (probe_alive[k] && ncount < BW_DAEMON_MAX_SESSIONS) {
                snprintf(names[ncount++], sizeof(names[0]), "%s", s->name);
            }
        }
        daemon_reclaim_idle_slots_locked(rt);
        bw_cv_broadcast(&rt->cv);
        bw_mu_unlock(&rt->mu);
    }

    BwBuf resp;
    bw_buf_init(&resp, 512);
    bw_buf_puts(&resp, "{\"id\":");
    bw_json_serialize(id, &resp);
    bw_buf_puts(&resp, ",\"result\":[");
    for (int i = 0; i < ncount; i++) {
        if (i > 0) bw_buf_putc(&resp, ',');
        bw_buf_put_json_cstr(&resp, names[i]);
    }
    bw_buf_puts(&resp, "]}\n");
    daemon_conn_send(rt, conn, resp.data, resp.len);
    bw_buf_free(&resp);
}

#ifdef _WIN32
static DWORD WINAPI daemon_worker_main(LPVOID arg)
#else
static void *daemon_worker_main(void *arg)
#endif
{
    DaemonRuntime *rt = (DaemonRuntime *)arg;
    for (;;) {
        bw_mu_lock(&rt->mu);
        DaemonWork *w = NULL;
        DaemonSessionSlot *slot = NULL;
        for (;;) {
            if (rt->shutdown || g_stop_requested) {
                bw_mu_unlock(&rt->mu);
                goto done;
            }
            DaemonWork *prev = NULL, *cur = rt->q_head;
            while (cur) {
                if (cur->is_list_sessions) {
                    if (prev) prev->next = cur->next;
                    else rt->q_head = cur->next;
                    if (rt->q_tail == cur) rt->q_tail = prev;
                    cur->next = NULL;
                    w = cur;
                    slot = NULL;
                    break;
                }
                DaemonSessionSlot *s = daemon_get_or_create_slot_locked(rt, cur->sess_name);
                if (!s) {
                    // Slot table full: dequeue and return error immediately rather than starving
                    if (prev) prev->next = cur->next;
                    else rt->q_head = cur->next;
                    if (rt->q_tail == cur) rt->q_tail = prev;
                    cur->next = NULL;
                    w = cur;
                    slot = NULL;
                    break;
                }
                if (!s->busy) {
                    if (prev) prev->next = cur->next;
                    else rt->q_head = cur->next;
                    if (rt->q_tail == cur) rt->q_tail = prev;
                    cur->next = NULL;
                    w = cur;
                    slot = s;
                    slot->busy = 1;
                    slot->active_conn = w->conn;
                    slot->active_deadline = w->deadline_ms;
                    break;
                }
                prev = cur;
                cur = cur->next;
            }
            if (w) break;
            bw_cv_wait(&rt->cv, &rt->mu);
        }
        bw_mu_unlock(&rt->mu);

        const BwJson *id = bw_json_get(w->req, "id");
        if (w->is_list_sessions) {
            daemon_exec_list_sessions(rt, id, w->conn);
        } else if (!slot) {
            BwBuf resp;
            bw_buf_init(&resp, 256);
            bw_buf_puts(&resp, "{\"id\":");
            bw_json_serialize(id, &resp);
            bw_buf_puts(&resp, ",\"error\":{\"message\":\"Too many active sessions\"}}\n");
            daemon_conn_send(rt, w->conn, resp.data, resp.len);
            bw_buf_free(&resp);
        } else {
            const BwJson *params = bw_json_get(w->req, "params");
            BwJson *empty_p = NULL;
            if (!params) { empty_p = bw_json_parse("{}", 2); params = empty_p; }
            BwBuf res_json;
            bw_buf_init(&res_json, 4096);
            int has_res = 0;
            char err[1024] = {0};
            int ok = bw_engine_dispatch(&slot->eng, w->method, params, &res_json, &has_res, err, sizeof(err));
            if (empty_p) bw_json_free(empty_p);

            // Immediately close disconnected sessions so shared-host refcounts, persistent profile claims,
            // and session slots never leak after a browser crash!
            if (slot->eng.count > 0 && slot->eng.sessions[0] && slot->eng.sessions[0]->cdp.disconnected) {
                bw_engine_close_all(&slot->eng);
            }
            int now_open = (slot->eng.count > 0 && slot->eng.sessions[0] && !slot->eng.sessions[0]->cdp.disconnected);

            BwBuf resp;
            bw_buf_init(&resp, res_json.len + 256);
            bw_buf_puts(&resp, "{\"id\":");
            bw_json_serialize(id, &resp);
            if (ok) {
                bw_buf_puts(&resp, ",\"result\":");
                if (has_res && res_json.len > 0) bw_buf_append(&resp, res_json.data, res_json.len);
                else bw_buf_puts(&resp, "null");
                bw_buf_puts(&resp, "}\n");
            } else {
                bw_buf_puts(&resp, ",\"error\":{\"message\":");
                bw_buf_put_json_cstr(&resp, err[0] ? err : "Daemon error");
                bw_buf_puts(&resp, "}}\n");
            }
            bw_buf_free(&res_json);

            daemon_conn_send(rt, w->conn, resp.data, resp.len);
            bw_buf_free(&resp);

            bw_mu_lock(&rt->mu);
            slot->is_open = now_open;
            slot->busy = 0;
            slot->active_conn = NULL;
            slot->active_deadline = 0.0;
            if (!now_open && slot->eng.count == 0) daemon_reclaim_idle_slots_locked(rt);
            bw_mu_unlock(&rt->mu);
        }

        daemon_conn_unref(rt, w->conn);
        bw_json_free(w->req);
        free(w);

        bw_mu_lock(&rt->mu);
        rt->in_flight--;
        rt->last_activity = bw_now_ms();
        bw_cv_broadcast(&rt->cv);
        bw_mu_unlock(&rt->mu);
    }
done:
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int acquire_daemon_claim(const char *dir, const char *pid_file, int my_pid) {
    char lock_dir[4300], owner[64], cand[4350], cand_own[4450];
    char rnd[17];
    bw_random_hex(rnd, 8);
    snprintf(owner, sizeof(owner), "%d-%s", my_pid, rnd);
#ifdef _WIN32
    snprintf(lock_dir, sizeof(lock_dir), "%s\\daemon.claim", dir);
    snprintf(cand, sizeof(cand), "%s\\daemon.claim-%s", dir, owner);
    snprintf(cand_own, sizeof(cand_own), "%s\\%s", cand, owner);
    if (_mkdir(cand) != 0) return 0;
    _mkdir(cand_own);
#else
    snprintf(lock_dir, sizeof(lock_dir), "%s/daemon.claim", dir);
    snprintf(cand, sizeof(cand), "%s/daemon.claim-%s", dir, owner);
    snprintf(cand_own, sizeof(cand_own), "%s/%s", cand, owner);
    if (mkdir(cand, 0700) != 0) return 0;
    mkdir(cand_own, 0700);
#endif

    double deadline = bw_now_ms() + 3000.0;
    int claimed = 0;
    while (bw_now_ms() < deadline) {
        if (rename(cand, lock_dir) == 0) { claimed = 1; break; }
        // Recover stale lock WITHOUT TOCTOU: only rmdir dead owner subdirs, then atomic rmdir(lock_dir)
#ifdef _WIN32
        char pat[4350];
        snprintf(pat, sizeof(pat), "%s\\*", lock_dir);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            int any_live = 0;
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                int opid = atoi(fd.cFileName);
                if (opid > 0 && daemon_pid_alive(opid)) { any_live = 1; break; }
                char dead_own[4450];
                snprintf(dead_own, sizeof(dead_own), "%s\\%s", lock_dir, fd.cFileName);
                _rmdir(dead_own);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
            if (!any_live) _rmdir(lock_dir);
        }
#else
        DIR *d = opendir(lock_dir);
        if (d) {
            int any_live = 0;
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
                int opid = atoi(e->d_name);
                if (opid > 0 && daemon_pid_alive(opid)) { any_live = 1; break; }
                char dead_own[4450];
                snprintf(dead_own, sizeof(dead_own), "%s/%s", lock_dir, e->d_name);
                rmdir(dead_own);
            }
            closedir(d);
            if (!any_live) rmdir(lock_dir);
        }
#endif
        bw_sleep_ms(15);
    }
    if (!claimed) {
        bw_rmdir_rf(cand);
        return 0;
    }

    int ok = 1;
    FILE *pf = fopen(pid_file, "rb");
    if (pf) {
        char pbuf[32] = {0};
        fread(pbuf, 1, sizeof(pbuf) - 1, pf);
        fclose(pf);
        int old_pid = atoi(pbuf);
        if (old_pid > 0 && daemon_pid_alive(old_pid)) ok = 0;
    }
    if (ok) {
#ifdef _WIN32
        FILE *wp = fopen(pid_file, "wb");
        if (wp) { fprintf(wp, "%d", my_pid); fclose(wp); }
        else ok = 0;
#else
        int pfd = open(pid_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (pfd >= 0) {
            char ps[32];
            int pn = snprintf(ps, sizeof(ps), "%d", my_pid);
            (void)write(pfd, ps, (size_t)pn);
            close(pfd);
        } else ok = 0;
#endif
    }
    // Release ONLY our own lock atomically
    char my_own[4450];
#ifdef _WIN32
    snprintf(my_own, sizeof(my_own), "%s\\%s", lock_dir, owner);
    _rmdir(my_own);
    _rmdir(lock_dir);
#else
    snprintf(my_own, sizeof(my_own), "%s/%s", lock_dir, owner);
    rmdir(my_own);
    rmdir(lock_dir);
#endif
    return ok;
}

static void daemon_sock_cloexec(bw_sock_t s) {
    if (s == BW_BAD_SOCK) return;
#ifdef _WIN32
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
#else
    int fl = fcntl(s, F_GETFD);
    if (fl >= 0) fcntl(s, F_SETFD, fl | FD_CLOEXEC);
#endif
}

int32_t bw_run_daemon(const uint8_t *daemon_dir, size_t dir_len, int32_t idle_timeout_ms, int32_t warm) {
    signal(SIGINT, on_term_signal);
    signal(SIGTERM, on_term_signal);

    char dir[4096];
    if (daemon_dir && dir_len > 0) {
        size_t n = dir_len < sizeof(dir) - 1 ? dir_len : sizeof(dir) - 1;
        memcpy(dir, daemon_dir, n);
        dir[n] = '\0';
    } else {
        int32_t dn = bw_default_daemon_dir((uint8_t *)dir, sizeof(dir) - 1);
        if (dn <= 0) return 1;
        dir[dn] = '\0';
    }
    if (idle_timeout_ms < 0) idle_timeout_ms = 900000;

    char profile_dir[4200], pid_file[4200], meta_file[4200], sock_path[4200];
    int my_pid = 0;
#ifdef _WIN32
    my_pid = (int)GetCurrentProcessId();
    snprintf(profile_dir, sizeof(profile_dir), "%s\\profiles", dir);
    snprintf(pid_file, sizeof(pid_file), "%s\\daemon.pid", dir);
    snprintf(meta_file, sizeof(meta_file), "%s\\daemon.json", dir);
    sock_path[0] = '\0';
    bw_mkdir_p(dir);
    bw_mkdir_p(profile_dir);
    if (!restrict_windows_acl_native(dir, 1) || !restrict_windows_acl_native(profile_dir, 1)) {
        fprintf(stderr, "Failed to restrict Windows ACL on daemon directory\n");
        return 1;
    }
#else
    my_pid = (int)getpid();
    snprintf(profile_dir, sizeof(profile_dir), "%s/profiles", dir);
    snprintf(pid_file, sizeof(pid_file), "%s/daemon.pid", dir);
    snprintf(sock_path, sizeof(sock_path), "%s/daemon.sock", dir);
    meta_file[0] = '\0';
    bw_mkdir_p(dir);
    bw_mkdir_p(profile_dir);
    struct stat st, pst;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077) ||
        lstat(profile_dir, &pst) != 0 || !S_ISDIR(pst.st_mode) || pst.st_uid != getuid() || (pst.st_mode & 0077)) {
        fprintf(stderr, "Daemon directory must be a private directory owned by the current user: %s\n", dir);
        return 1;
    }
#endif

    if (!acquire_daemon_claim(dir, pid_file, my_pid)) {
        fprintf(stderr, "Daemon already running in %s\n", dir);
        return 1;
    }

    cleanup_orphaned_profiles(profile_dir);

    // Bind listening socket
    bw_sock_t srv = BW_BAD_SOCK;
    char token[64] = {0};
#ifdef _WIN32
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { DeleteFileA(pid_file); return 1; }
    srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == BW_BAD_SOCK) { DeleteFileA(pid_file); return 1; }
    daemon_sock_cloexec(srv);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 64) != 0) {
        closesocket(srv);
        DeleteFileA(pid_file);
        return 1;
    }
    int alen = sizeof(addr);
    getsockname(srv, (struct sockaddr *)&addr, &alen);
    int port = (int)ntohs(addr.sin_port);
    bw_random_hex(token, 16);

    char rnd[17], pending[4300];
    bw_random_hex(rnd, 8);
    snprintf(pending, sizeof(pending), "%s\\daemon-%s.json", dir, rnd);
    FILE *mf = fopen(pending, "wb");
    if (!mf) { closesocket(srv); DeleteFileA(pid_file); return 1; }
    fprintf(mf, "{\"port\":%d,\"token\":\"%s\"}", port, token);
    fclose(mf);
    if (!restrict_windows_acl_native(pending, 0)) {
        DeleteFileA(pending);
        closesocket(srv);
        DeleteFileA(pid_file);
        return 1;
    }
    BOOL moved = FALSE;
    for (int tries = 0; tries < 10 && !moved; tries++) {
        moved = MoveFileExA(pending, meta_file, MOVEFILE_REPLACE_EXISTING);
        if (!moved) bw_sleep_ms(10);
    }
    if (!moved) {
        DeleteFileA(pending);
        closesocket(srv);
        DeleteFileA(pid_file);
        return 1;
    }
    // Signal any waiting CLI spawner immediately (<0.1ms wakeup, zero polling!)
    {
        uint64_t h = 14695981039346656037ULL;
        for (const unsigned char *p = (const unsigned char *)dir; *p; p++) {
            unsigned char c = *p;
            if (c == '/') c = '\\';
            if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
            h ^= c;
            h *= 1099511628211ULL;
        }
        char ev_name[96];
        snprintf(ev_name, sizeof(ev_name), "Local\\bloodwright-ready-%016llx", (unsigned long long)h);
        HANDLE ready_ev = OpenEventA(EVENT_MODIFY_STATE, FALSE, ev_name);
        if (ready_ev) { SetEvent(ready_ev); CloseHandle(ready_ev); }
    }
#else
    unlink(sock_path);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "Daemon socket path exceeds AF_UNIX maximum length: %s\n", sock_path);
        unlink(pid_file);
        return 1;
    }
    srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) { unlink(pid_file); return 1; }
    daemon_sock_cloexec(srv);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 64) != 0) {
        close(srv);
        unlink(pid_file);
        return 1;
    }
    chmod(sock_path, 0600);
#endif

    DaemonRuntime *rt = (DaemonRuntime *)calloc(1, sizeof(DaemonRuntime));
    if (!rt) {
#ifdef _WIN32
        closesocket(srv);
        DeleteFileA(meta_file);
        DeleteFileA(pid_file);
#else
        close(srv);
        unlink(sock_path);
        unlink(pid_file);
#endif
        return 1;
    }
    snprintf(rt->profile_dir, sizeof(rt->profile_dir), "%s", profile_dir);
    bw_mu_init(&rt->mu);
    bw_cv_init(&rt->cv);
    rt->last_activity = bw_now_ms();
    bw_async_rmdir_start();
    rt->shared_pool = bw_shared_pool_create(profile_dir);

    BwUserConfig daemon_ucfg;
    bw_load_user_config(&daemon_ucfg);
    rt->user_cfg = daemon_ucfg;
    const char *env_warm = getenv("BLOODWRIGHT_WARM");
    const char *env_prof = getenv("BLOODWRIGHT_PROFILE");
    int has_any_prof = (env_prof && env_prof[0]) || (daemon_ucfg.profile[0] != '\0');
    int cfg_headed = (daemon_ucfg.has_headed && daemon_ucfg.headed);
    int enable_warm = ((warm & 1) != 0) || (env_warm && strcmp(env_warm, "1") == 0);
    int enable_keep_warm = enable_warm || ((warm & 2) != 0);
    int daemon_keep_alive_ms = 0;
    if (rt->shared_pool) {
        daemon_keep_alive_ms = parse_keep_alive_ms_env(enable_keep_warm ? 30000 : 0);
        if (daemon_keep_alive_ms > 0) bw_shared_pool_set_keep_alive(rt->shared_pool, daemon_keep_alive_ms);
    }
    if (enable_warm && !has_any_prof && !cfg_headed) {
        rt->warm_pool = bw_warm_pool_create(profile_dir, "auto");
    }

#ifdef _WIN32
    HANDLE dworkers[BW_DAEMON_WORKERS] = {0};
    int dworkers_started = 0;
    for (int i = 0; i < BW_DAEMON_WORKERS; i++) {
        dworkers[i] = CreateThread(NULL, 0, daemon_worker_main, rt, 0, NULL);
        if (dworkers[i]) dworkers_started++;
    }
#else
    pthread_t dworkers[BW_DAEMON_WORKERS];
    int dworkers_started = 0;
    for (int i = 0; i < BW_DAEMON_WORKERS; i++) {
        if (pthread_create(&dworkers[i], NULL, daemon_worker_main, rt) == 0) dworkers_started++;
    }
#endif
    if (dworkers_started == 0) {
        if (rt->warm_pool) bw_warm_pool_destroy(rt->warm_pool);
        if (rt->shared_pool) bw_shared_pool_destroy(rt->shared_pool);
        bw_async_rmdir_drain_and_stop();
        bw_mu_destroy(&rt->mu);
        bw_cv_destroy(&rt->cv);
        free(rt);
#ifdef _WIN32
        closesocket(srv);
        DeleteFileA(meta_file);
        DeleteFileA(pid_file);
#else
        close(srv);
        unlink(sock_path);
        unlink(pid_file);
#endif
        fprintf(stderr, "Failed to start daemon worker threads\n");
        return 1;
    }

    DaemonClientConn *clients[BW_MAX_DAEMON_CLIENTS];
    memset(clients, 0, sizeof(clients));

    int stopping = 0;
    double last_reap_ms = 0.0;
    DaemonClientConn *stop_conn = NULL;
    BwBuf stop_resp;
    bw_buf_init(&stop_resp, 128);

    while (!stopping && !g_stop_requested) {
#ifdef _WIN32
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        for (int i = 0; i < BW_MAX_DAEMON_CLIENTS; i++) {
            if (clients[i]) FD_SET(clients[i]->sock, &rfds);
        }
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        int sel = select(0, &rfds, NULL, NULL, &tv);
        if (sel < 0) break;
        if (sel == 0) {
            if (daemon_keep_alive_ms > 0 && rt->shared_pool) {
                double now = bw_now_ms();
                if (now - last_reap_ms >= 500.0) {
                    last_reap_ms = now;
                    bw_shared_pool_reap_idle(rt->shared_pool);
                }
            }
            if (idle_timeout_ms > 0) {
                bw_mu_lock(&rt->mu);
                int idle_now = (rt->in_flight == 0 && !rt->q_head &&
                                (bw_now_ms() - rt->last_activity) >= (double)idle_timeout_ms);
                bw_mu_unlock(&rt->mu);
                if (idle_now) break;
            }
            continue;
        }
        int srv_ready = FD_ISSET(srv, &rfds);
#else
        struct pollfd pfds[1 + BW_MAX_DAEMON_CLIENTS];
        int map_slot[1 + BW_MAX_DAEMON_CLIENTS];
        nfds_t nf = 0;
        pfds[nf].fd = srv; pfds[nf].events = POLLIN; pfds[nf].revents = 0; map_slot[nf] = -1; nf++;
        for (int i = 0; i < BW_MAX_DAEMON_CLIENTS; i++) {
            if (clients[i]) {
                pfds[nf].fd = clients[i]->sock;
                pfds[nf].events = POLLIN;
                pfds[nf].revents = 0;
                map_slot[nf] = i;
                nf++;
            }
        }
        int sel = poll(pfds, nf, 100);
        if (sel < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (sel == 0) {
            if (daemon_keep_alive_ms > 0 && rt->shared_pool) {
                double now = bw_now_ms();
                if (now - last_reap_ms >= 500.0) {
                    last_reap_ms = now;
                    bw_shared_pool_reap_idle(rt->shared_pool);
                }
            }
            if (idle_timeout_ms > 0) {
                bw_mu_lock(&rt->mu);
                int idle_now = (rt->in_flight == 0 && !rt->q_head &&
                                (bw_now_ms() - rt->last_activity) >= (double)idle_timeout_ms);
                bw_mu_unlock(&rt->mu);
                if (idle_now) break;
            }
            continue;
        }
        int srv_ready = (pfds[0].revents & POLLIN) != 0;
#endif

        // Accept new client (non-blocking w.r.t. other clients!)
        if (srv_ready) {
            bw_sock_t cli = accept(srv, NULL, NULL);
            if (cli != BW_BAD_SOCK) {
                daemon_sock_cloexec(cli);
                bw_mu_lock(&rt->mu);
                rt->last_activity = bw_now_ms();
                bw_mu_unlock(&rt->mu);
#ifdef _WIN32
                int one = 1;
                setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
                DWORD snd_to = 5000;
                setsockopt(cli, SOL_SOCKET, SO_SNDTIMEO, (const char *)&snd_to, sizeof(snd_to));
#else
                struct timeval stv = {5, 0};
                setsockopt(cli, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
#endif
                int slot = -1;
                for (int i = 0; i < BW_MAX_DAEMON_CLIENTS; i++) {
                    if (!clients[i]) { slot = i; break; }
                }
                DaemonClientConn *conn = (slot >= 0) ? (DaemonClientConn *)calloc(1, sizeof(DaemonClientConn)) : NULL;
                if (conn) {
                    conn->sock = cli;
                    conn->refcount = 1;
                    bw_mu_init(&conn->write_mu);
                    bw_buf_init(&conn->rbuf, 4096);
                    clients[slot] = conn;
                } else {
#ifdef _WIN32
                    closesocket(cli);
#else
                    close(cli);
#endif
                }
            }
        }

        // Service readable clients (NEVER blocks on bw_engine_dispatch!)
        for (int i = 0; i < BW_MAX_DAEMON_CLIENTS && !stopping && !g_stop_requested; i++) {
            DaemonClientConn *conn = clients[i];
            if (!conn) continue;
#ifdef _WIN32
            if (!FD_ISSET(conn->sock, &rfds)) continue;
#else
            int c_ready = 0;
            for (nfds_t k = 1; k < nf; k++) {
                if (map_slot[k] == i && (pfds[k].revents & (POLLIN | POLLHUP | POLLERR))) { c_ready = 1; break; }
            }
            if (!c_ready) continue;
#endif
            char tmp[8192];
#ifdef _WIN32
            int r = recv(conn->sock, tmp, sizeof(tmp), 0);
#else
            ssize_t r = recv(conn->sock, tmp, sizeof(tmp), 0);
#endif
            if (r <= 0 || conn->rbuf.len + (size_t)r > BW_MAX_LINE_BYTES) {
                bw_buf_free(&conn->rbuf);
                clients[i] = NULL;
                bw_mu_lock(&rt->mu);
                conn->disconnected = 1;
                bw_mu_unlock(&rt->mu);
                daemon_conn_unref(rt, conn);
                continue;
            }
            bw_buf_append(&conn->rbuf, tmp, (size_t)r);

            char *nl;
            while ((nl = (char *)memchr(conn->rbuf.data, '\n', conn->rbuf.len)) != NULL) {
                size_t llen = (size_t)(nl - conn->rbuf.data);
                BwJson *req = bw_json_parse(conn->rbuf.data, llen);
                size_t rem = conn->rbuf.len - (llen + 1);
                if (rem > 0) memmove(conn->rbuf.data, nl + 1, rem);
                conn->rbuf.len = rem;
                conn->rbuf.data[rem] = '\0';

                const BwJson *id = req ? bw_json_get(req, "id") : NULL;
                const char *method = req ? bw_json_str(bw_json_get(req, "method"), NULL) : NULL;
                const BwJson *params = req ? bw_json_get(req, "params") : NULL;
                int id_ok = (id && (id->type == BW_J_STR || id->type == BW_J_NUM));

                if (!req || req->type != BW_J_OBJ || !id_ok || !method ||
                    (params && params->type != BW_J_OBJ)) {
                    BwBuf resp;
                    bw_buf_init(&resp, 256);
                    bw_buf_puts(&resp, "{\"id\":");
                    if (id_ok) bw_json_serialize(id, &resp); else bw_buf_puts(&resp, "null");
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Invalid daemon request\"}}\n");
                    int wok = daemon_conn_send(rt, conn, resp.data, resp.len);
                    bw_buf_free(&resp);
                    if (req) bw_json_free(req);
                    if (!wok) {
                        bw_buf_free(&conn->rbuf);
                        clients[i] = NULL;
                        daemon_conn_unref(rt, conn);
                        break;
                    }
                    continue;
                }
#ifdef _WIN32
                if (strcmp(bw_json_str(bw_json_get(req, "token"), ""), token) != 0) {
                    BwBuf resp;
                    bw_buf_init(&resp, 256);
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Unauthorized daemon request\"}}\n");
                    int wok = daemon_conn_send(rt, conn, resp.data, resp.len);
                    bw_buf_free(&resp);
                    bw_json_free(req);
                    if (!wok) {
                        bw_buf_free(&conn->rbuf);
                        clients[i] = NULL;
                        daemon_conn_unref(rt, conn);
                        break;
                    }
                    continue;
                }
#endif
                if (strcmp(method, "daemonStatus") == 0) {
                    BwBuf resp;
                    bw_buf_init(&resp, 256);
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"result\":{\"running\":true,\"pid\":");
                    bw_buf_put_i64(&resp, my_pid);
                    bw_buf_puts(&resp, "}}\n");
                    int wok = daemon_conn_send(rt, conn, resp.data, resp.len);
                    bw_buf_free(&resp);
                    bw_json_free(req);
                    bw_mu_lock(&rt->mu);
                    rt->last_activity = bw_now_ms();
                    bw_mu_unlock(&rt->mu);
                    if (!wok) {
                        bw_buf_free(&conn->rbuf);
                        clients[i] = NULL;
                        daemon_conn_unref(rt, conn);
                        break;
                    }
                    continue;
                }
                if (strcmp(method, "daemonStop") == 0) {
                    bw_buf_puts(&stop_resp, "{\"id\":");
                    bw_json_serialize(id, &stop_resp);
                    bw_buf_puts(&stop_resp, ",\"result\":{\"running\":false}}\n");
                    bw_mu_lock(&rt->mu);
                    conn->refcount++;
                    bw_mu_unlock(&rt->mu);
                    stop_conn = conn;
                    bw_json_free(req);
                    stopping = 1;
                    break;
                }

                // Dispatch session work concurrently to the daemon worker pool!
                DaemonWork *w = (DaemonWork *)calloc(1, sizeof(DaemonWork));
                if (!w) {
                    BwBuf resp;
                    bw_buf_init(&resp, 256);
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Out of memory\"}}\n");
                    int wok = daemon_conn_send(rt, conn, resp.data, resp.len);
                    bw_buf_free(&resp);
                    bw_json_free(req);
                    if (!wok) {
                        bw_buf_free(&conn->rbuf);
                        clients[i] = NULL;
                        daemon_conn_unref(rt, conn);
                        break;
                    }
                    continue;
                }
                w->conn = conn;
                w->req = req;
                snprintf(w->method, sizeof(w->method), "%s", method);
                w->is_list_sessions = (strcmp(method, "listSessions") == 0);
                const char *sname = params ? bw_json_str(bw_json_get(params, "session"), NULL) : NULL;
                snprintf(w->sess_name, sizeof(w->sess_name), "%s", (sname && sname[0]) ? sname : "default");
                int64_t req_to = bw_json_i64(bw_json_get(req, "timeout"), 0);
                w->deadline_ms = (req_to > 0) ? (bw_now_ms() + (double)req_to) : 0.0;

                bw_mu_lock(&rt->mu);
                if (rt->in_flight >= BW_DAEMON_MAX_IN_FLIGHT) {
                    bw_mu_unlock(&rt->mu);
                    BwBuf resp;
                    bw_buf_init(&resp, 256);
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Too many concurrent daemon requests\"}}\n");
                    int wok = daemon_conn_send(rt, conn, resp.data, resp.len);
                    bw_buf_free(&resp);
                    bw_json_free(req);
                    free(w);
                    if (!wok) {
                        bw_buf_free(&conn->rbuf);
                        clients[i] = NULL;
                        daemon_conn_unref(rt, conn);
                        break;
                    }
                    continue;
                }
                conn->refcount++;
                if (rt->q_tail) { rt->q_tail->next = w; rt->q_tail = w; }
                else { rt->q_head = rt->q_tail = w; }
                rt->in_flight++;
                rt->last_activity = bw_now_ms();
                bw_cv_broadcast(&rt->cv);
                bw_mu_unlock(&rt->mu);
            }
        }
    }

    // Signal shutdown to all workers & abort any in-flight shared Chrome launches immediately
    if (rt->shared_pool) bw_shared_pool_begin_shutdown(rt->shared_pool);
    bw_mu_lock(&rt->mu);
    rt->shutdown = 1;
    bw_cv_broadcast(&rt->cv);
    bw_mu_unlock(&rt->mu);

#ifdef _WIN32
    for (int i = 0; i < BW_DAEMON_WORKERS; i++) {
        if (dworkers[i]) { WaitForSingleObject(dworkers[i], INFINITE); CloseHandle(dworkers[i]); }
    }
#else
    for (int i = 0; i < dworkers_started; i++) {
        pthread_join(dworkers[i], NULL);
    }
#endif

    // Discard any unstarted queued work items cleanly
    while (rt->q_head) {
        DaemonWork *w = rt->q_head;
        rt->q_head = w->next;
        daemon_conn_unref(rt, w->conn);
        bw_json_free(w->req);
        free(w);
    }
    rt->q_tail = NULL;

    // Close all active sessions BEFORE destroying warm_pool & shared_pool!
    for (int i = 0; i < rt->session_count; i++) {
        bw_engine_close_all(&rt->sessions[i]->eng);
        free(rt->sessions[i]);
    }
    rt->session_count = 0;
    if (rt->warm_pool) {
        bw_warm_pool_destroy(rt->warm_pool);
        rt->warm_pool = NULL;
    }
    if (rt->shared_pool) {
        bw_shared_pool_destroy(rt->shared_pool);
        rt->shared_pool = NULL;
    }
    bw_async_rmdir_drain_and_stop();

    // Reply to daemonStop AFTER all browsers, pools & ephemeral profile cleanups are done!
    if (stop_conn) {
        if (stop_resp.len > 0) daemon_conn_send(rt, stop_conn, stop_resp.data, stop_resp.len);
        daemon_conn_unref(rt, stop_conn);
        stop_conn = NULL;
    }
    bw_buf_free(&stop_resp);

    for (int i = 0; i < BW_MAX_DAEMON_CLIENTS; i++) {
        if (clients[i]) {
            bw_buf_free(&clients[i]->rbuf);
            daemon_conn_unref(rt, clients[i]);
            clients[i] = NULL;
        }
    }

    bw_mu_destroy(&rt->mu);
    bw_cv_destroy(&rt->cv);
    free(rt);
#ifdef _WIN32
    closesocket(srv);
    DeleteFileA(meta_file);
    DeleteFileA(pid_file);
#else
    close(srv);
    unlink(sock_path);
    unlink(pid_file);
#endif
    return 0;
}
