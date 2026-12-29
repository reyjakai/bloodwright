// bw_mcp_daemon.c — 100% Native C MCP Server & Native Daemon Server for Bloodwright
// Zero Node.js dependency! Sub-millisecond Windows ACLs via Advapi32, TCP_NODELAY / AF_UNIX,
// strict MCP 2024-11-05 & 2025-03-26 JSON-RPC 2.0 compliance & security invariants.

#include "bw_cdp.h"
#include "bw_engine.h"
#include "bw_ipc.h"
#include "bw_json.h"

#include <ctype.h>
#include <errno.h>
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
#else
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#define _strdup strdup
#endif

#define BW_APP_VERSION "0.1.0-alpha.3"
#define BW_MAX_LINE_BYTES 1048576
#define BW_MAX_BATCH_SIZE 32

static volatile sig_atomic_t g_stop_requested = 0;

static void on_term_signal(int sig) {
    (void)sig;
    g_stop_requested = 1;
}

// ============================================================================
// MCP Tool Definitions (exact schema match with packages/bloodwright/mcp.js)
// ============================================================================

static const char *MCP_TOOLS_LIST_JSON =
"{\"tools\":["
"{\"name\":\"browser_open\",\"description\":\"Open a URL in a new or existing browser session.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"url\":{\"type\":\"string\",\"maxLength\":8192},"
  "\"engine\":{\"type\":\"string\",\"maxLength\":65536,\"enum\":[\"auto\",\"blood\",\"chromium\"]},"
  "\"waitUntil\":{\"type\":\"string\",\"maxLength\":65536,\"enum\":[\"load\",\"domcontentloaded\",\"commit\"]},"
  "\"executablePath\":{\"type\":\"string\",\"maxLength\":4096},"
  "\"cdpUrl\":{\"type\":\"string\",\"maxLength\":8192},"
  "\"headless\":{\"type\":\"boolean\"},"
  "\"lowMemory\":{\"type\":\"boolean\"},"
  "\"timeout\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647,\"description\":\"Milliseconds; 0 disables the timeout.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"url\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_snapshot\",\"description\":\"Read an ARIA snapshot. Use refs such as @e1 in later actions.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"diff\":{\"type\":\"boolean\",\"description\":\"Return only changes since the last snapshot of this tab.\"},"
  "\"interactive\":{\"type\":\"boolean\",\"description\":\"Show only interactive elements.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_click\",\"description\":\"Click an element.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_fill\",\"description\":\"Replace the value of an input.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"value\":{\"type\":\"string\",\"maxLength\":65536},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"value\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_type\",\"description\":\"Type text into an element one key at a time.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"text\":{\"type\":\"string\",\"maxLength\":65536},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"text\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_press\",\"description\":\"Press a key in a target or in the active page.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"key\":{\"type\":\"string\",\"maxLength\":65536},"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"key\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_hover\",\"description\":\"Hover over an element.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_select\",\"description\":\"Select an option by value.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"value\":{\"type\":\"string\",\"maxLength\":65536},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\",\"value\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_text\",\"description\":\"Read visible text from an element or the page.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_eval\",\"description\":\"Evaluate a JavaScript expression in the active page.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"expression\":{\"type\":\"string\",\"maxLength\":65536},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"expression\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_screenshot\",\"description\":\"Capture the active page as a PNG or save it to a path.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"path\":{\"type\":\"string\",\"maxLength\":4096},"
  "\"fullPage\":{\"type\":\"boolean\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_tabs\",\"description\":\"List tabs in a browser session.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_new_tab\",\"description\":\"Open and activate a new tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"url\":{\"type\":\"string\",\"maxLength\":8192},"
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
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_forward\",\"description\":\"Navigate forward in the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_reload\",\"description\":\"Reload the active tab.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}},"

"{\"name\":\"browser_wait\",\"description\":\"Wait for a duration in milliseconds or until an element is visible.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"target\":{\"anyOf\":[{\"type\":\"string\",\"maxLength\":8192,\"description\":\"A snapshot ref such as @e1, or a Playwright selector.\"},{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647}]},"
  "\"timeout\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":2147483647,\"description\":\"Milliseconds; 0 disables the timeout.\"},"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"required\":[\"target\"],\"additionalProperties\":false}},"

"{\"name\":\"browser_close\",\"description\":\"Close a browser session and all of its tabs.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{"
  "\"session\":{\"type\":\"string\",\"maxLength\":256,\"description\":\"Named browser session.\"}"
"},\"additionalProperties\":false}}"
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

static int validate_mcp_url(const char *val, const char *field, int allow_unsafe, char *err, size_t err_cap) {
    if (!val || !val[0]) {
        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
        return 0;
    }
    const char *colon = strchr(val, ':');
    if (!colon || colon == val) {
        snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
        return 0;
    }
    // Validate scheme characters per RFC 3986
    if (!isalpha((unsigned char)val[0])) {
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
    if (is_http || is_ws) {
        const char *host = strstr(val, "://") + 3;
        if (!host[0] || host[0] == '/' || host[0] == '?' || host[0] == '#') {
            snprintf(err, err_cap, "Invalid URL for tool argument: %s", field);
            return 0;
        }
    }
    if (allow_unsafe) return 1;
    if (is_http) return 1;
    int is_cdp = (strcmp(field, "cdpUrl") == 0);
    if (is_cdp) {
        if (is_ws) return 1;
        snprintf(err, err_cap, "URL scheme not allowed for %s: use http:, https:, ws:, or wss:", field);
        return 0;
    }
    if (strcmp(val, "about:blank") == 0) return 1;
    snprintf(err, err_cap, "URL scheme not allowed for %s: use http:, https:, or about:blank", field);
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
    HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        char tmp[1024];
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
    char parent[1024];
    snprintf(parent, sizeof(parent), "%s", path);
    char *sep = strrchr(parent, '\\');
    char *sep2 = strrchr(parent, '/');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
    if (!sep || sep == parent || (sep == parent + 2 && parent[1] == ':')) {
        DWORD n = GetFullPathNameA(path, (DWORD)cap, out, NULL);
        return (n > 0 && n < cap);
    }
    char base[256];
    snprintf(base, sizeof(base), "%s", sep + 1);
    *sep = '\0';
    char cp[1024];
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

static int validate_screenshot_path(const char *raw_path, size_t raw_len, const char *root_dir,
                                    char *out_path, size_t out_cap, char *err, size_t err_cap) {
    static const char *MSG = "Screenshot path must be a file inside the MCP output directory";
    if (!raw_path || raw_len == 0 || memchr(raw_path, '\0', raw_len) != NULL) {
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
            if (strcmp(seg, "con") == 0 || strcmp(seg, "prn") == 0 || strcmp(seg, "aux") == 0 ||
                strcmp(seg, "nul") == 0 ||
                (strncmp(seg, "com", 3) == 0 && seg[3] >= '1' && seg[3] <= '9' && seg[4] == '\0') ||
                (strncmp(seg, "lpt", 3) == 0 && seg[3] >= '1' && seg[3] <= '9' && seg[4] == '\0')) {
                snprintf(err, err_cap, "%s", MSG);
                return 0;
            }
        }
#endif
        p = e;
    }

    // Resolve target against root_dir
    char resolved[1024];
#ifdef _WIN32
    char joined[1024];
    int is_abs = (raw_len >= 2 && isalpha((unsigned char)raw_path[0]) && raw_path[1] == ':') ||
                 raw_path[0] == '\\' || raw_path[0] == '/';
    if (is_abs) snprintf(joined, sizeof(joined), "%s", raw_path);
    else snprintf(joined, sizeof(joined), "%s\\%s", root_dir, raw_path);
    DWORD rn = GetFullPathNameA(joined, (DWORD)sizeof(resolved), resolved, NULL);
    if (rn == 0 || rn >= sizeof(resolved)) { snprintf(err, err_cap, "%s", MSG); return 0; }
#else
    char joined[1024];
    if (raw_path[0] == '/') snprintf(joined, sizeof(joined), "%s", raw_path);
    else snprintf(joined, sizeof(joined), "%s/%s", root_dir, raw_path);
    snprintf(resolved, sizeof(resolved), "%s", joined);
#endif

    if (!path_is_inside(root_dir, resolved) || strlen(resolved) == strlen(root_dir)) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }

    char canon_root[1024], parent[1024], canon_parent[1024];
    if (!canonicalize_existing_or_parent(root_dir, canon_root, sizeof(canon_root))) {
        snprintf(err, err_cap, "%s", MSG);
        return 0;
    }
    snprintf(parent, sizeof(parent), "%s", resolved);
    char *sep = strrchr(parent, '/');
    char *sep2 = strrchr(parent, '\\');
    if (sep2 && (!sep || sep2 > sep)) sep = sep2;
    if (!sep) { snprintf(err, err_cap, "%s", MSG); return 0; }
    char base[256];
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

typedef enum { T_STR, T_BOOL, T_INT, T_WAIT_TARGET } ArgKind;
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
    ArgRule     rules[10];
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
        {"timeout", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_snapshot", "snapshot", {
        {"diff", T_BOOL, 0, 0, NULL},
        {"interactive", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_click", "click", {
        {"target", T_STR, 1, 8192, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_fill", "fill", {
        {"target", T_STR, 1, 8192, NULL},
        {"value", T_STR, 1, 65536, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_type", "type", {
        {"target", T_STR, 1, 8192, NULL},
        {"text", T_STR, 1, 65536, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_press", "press", {
        {"key", T_STR, 1, 65536, NULL},
        {"target", T_STR, 0, 8192, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_hover", "hover", {
        {"target", T_STR, 1, 8192, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_select", "select", {
        {"target", T_STR, 1, 8192, NULL},
        {"value", T_STR, 1, 65536, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_text", "text", {
        {"target", T_STR, 0, 8192, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_eval", "eval", {
        {"expression", T_STR, 1, 65536, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_screenshot", "screenshot", {
        {"path", T_STR, 0, 4096, NULL},
        {"fullPage", T_BOOL, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_tabs", "tabs", {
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
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_forward", "forward", {
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_reload", "reload", {
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_wait", "wait", {
        {"target", T_WAIT_TARGET, 1, 8192, NULL},
        {"timeout", T_INT, 0, 0, NULL},
        {"session", T_STR, 0, 256, NULL},
        {NULL, T_STR, 0, 0, NULL}
    }},
    {"browser_close", "close", {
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

static int validate_tool_args(const ToolSpec *spec, const BwJson *args, char *err, size_t err_cap) {
    if (!args || args->type != BW_J_OBJ) {
        snprintf(err, err_cap, "Tool arguments must be an object");
        return 0;
    }
    for (int i = 0; spec->rules[i].name; i++) {
        if (spec->rules[i].required && !bw_json_has(args, spec->rules[i].name)) {
            snprintf(err, err_cap, "Missing required tool argument: %s", spec->rules[i].name);
            return 0;
        }
    }
    for (size_t k = 0; k < args->u.obj.len; k++) {
        const char *key = args->u.obj.pairs[k].key;
        const BwJson *val = args->u.obj.pairs[k].val;
        const ArgRule *rule = NULL;
        for (int i = 0; spec->rules[i].name; i++) {
            if (strcmp(spec->rules[i].name, key) == 0) { rule = &spec->rules[i]; break; }
        }
        if (!rule) {
            snprintf(err, err_cap, "Invalid tool argument: %s", key);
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
        } else if (rule->kind == T_WAIT_TARGET) {
            ok = (val && val->type == BW_J_STR && val->u.str.len <= rule->max_len) ||
                 is_valid_nonneg_int(val, 2147483647LL);
        }
        if (!ok) {
            snprintf(err, err_cap, "Invalid tool argument: %s", key);
            return 0;
        }
    }
    return 1;
}

typedef struct {
    char def_session[256];
    char def_engine[32];
    char def_cdp_url[1024];
    int  has_def_headless;
    int  def_headless;
    int  def_timeout;
    int  allow_unsafe_urls;
    char output_dir[1024];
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
        const char *pv = bw_json_str(bw_json_get(params, "protocolVersion"), "2024-11-05");
        if (strcmp(pv, "2024-11-05") != 0 && strcmp(pv, "2025-03-26") != 0) pv = "2024-11-05";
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
    if (!raw_args) {
        empty_args = bw_json_parse("{}", 2);
        raw_args = empty_args;
    }

    char err[1024] = {0};
    if (!validate_tool_args(spec, raw_args, err, sizeof(err))) {
        if (empty_args) bw_json_free(empty_args);
        write_mcp_tool_err(out, id, err);
        return 1;
    }

    const BwJson *url_v = bw_json_get(raw_args, "url");
    if (url_v && url_v->type == BW_J_STR && !validate_mcp_url(url_v->u.str.s, "url", cfg->allow_unsafe_urls, err, sizeof(err))) {
        if (empty_args) bw_json_free(empty_args);
        write_mcp_tool_err(out, id, err);
        return 1;
    }
    const BwJson *cdp_v = bw_json_get(raw_args, "cdpUrl");
    if (cdp_v && cdp_v->type == BW_J_STR && !validate_mcp_url(cdp_v->u.str.s, "cdpUrl", cfg->allow_unsafe_urls, err, sizeof(err))) {
        if (empty_args) bw_json_free(empty_args);
        write_mcp_tool_err(out, id, err);
        return 1;
    }

    char safe_shot_path[1024] = {0};
    const BwJson *path_v = bw_json_get(raw_args, "path");
    if (path_v && path_v->type == BW_J_STR) {
        if (!validate_screenshot_path(path_v->u.str.s, path_v->u.str.len, cfg->output_dir,
                                      safe_shot_path, sizeof(safe_shot_path), err, sizeof(err))) {
            if (empty_args) bw_json_free(empty_args);
            write_mcp_tool_err(out, id, err);
            return 1;
        }
    }

    // Build effective merged options JSON (defaults + validated args + safe_shot_path)
    BwBuf merged_src;
    bw_buf_init(&merged_src, 512);
    bw_buf_putc(&merged_src, '{');
    int first = 1;
    for (size_t k = 0; k < raw_args->u.obj.len; k++) {
        const char *key = raw_args->u.obj.pairs[k].key;
        if (strcmp(key, "path") == 0 && safe_shot_path[0]) continue;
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
    if (!bw_json_has(raw_args, "session") && cfg->def_session[0]) {
        if (!first) bw_buf_putc(&merged_src, ',');
        first = 0;
        bw_buf_puts(&merged_src, "\"session\":");
        bw_buf_put_json_cstr(&merged_src, cfg->def_session);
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
    if (empty_args) bw_json_free(empty_args);

    BwJson *eff_params = bw_json_parse(merged_src.data, merged_src.len);
    bw_buf_free(&merged_src);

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

    if (strcmp(spec->method, "snapshot") == 0 || strcmp(spec->method, "text") == 0) {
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
        if (b64 && b64->type == BW_J_STR) {
            bw_buf_puts(out, "{\"type\":\"image\",\"mimeType\":\"image/png\",\"data\":");
            bw_buf_put_json_str(out, b64->u.str.s, b64->u.str.len);
            bw_buf_putc(out, '}');
        } else {
            char msg[1100];
            snprintf(msg, sizeof(msg), "Saved screenshot to %s", bw_json_str(pth, ""));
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

static void mcp_write_line(const char *data, size_t len) {
    fwrite(data, 1, len, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static void process_mcp_line(BwEngine *eng, const McpConfig *cfg, const char *line, size_t len) {
    BwJson *parsed = bw_json_parse(line, len);
    BwBuf out;
    bw_buf_init(&out, 1024);

    if (!parsed) {
        write_rpc_error(&out, NULL, -32700, "Parse error");
        mcp_write_line(out.data, out.len);
        bw_buf_free(&out);
        return;
    }

    if (parsed->type == BW_J_ARR) {
        if (parsed->u.arr.len == 0) {
            write_rpc_error(&out, NULL, -32600, "Invalid Request");
            mcp_write_line(out.data, out.len);
        } else if (parsed->u.arr.len > BW_MAX_BATCH_SIZE) {
            write_rpc_error(&out, NULL, -32600, "Batch exceeds 32 requests");
            mcp_write_line(out.data, out.len);
        } else {
            bw_buf_putc(&out, '[');
            int emitted = 0;
            for (size_t i = 0; i < parsed->u.arr.len; i++) {
                BwBuf item;
                bw_buf_init(&item, 512);
                int has_r = 0;
                handle_mcp_request(eng, cfg, parsed->u.arr.items[i], &item, &has_r);
                if (has_r) {
                    if (emitted > 0) bw_buf_putc(&out, ',');
                    bw_buf_append(&out, item.data, item.len);
                    emitted++;
                }
                bw_buf_free(&item);
            }
            bw_buf_putc(&out, ']');
            if (emitted > 0) mcp_write_line(out.data, out.len);
        }
    } else {
        int has_r = 0;
        handle_mcp_request(eng, cfg, parsed, &out, &has_r);
        if (has_r) mcp_write_line(out.data, out.len);
    }

    bw_json_free(parsed);
    bw_buf_free(&out);
}

int32_t bw_run_mcp(const uint8_t *session, size_t session_len,
                   const uint8_t *engine, size_t engine_len,
                   const uint8_t *cdp_url, size_t cdp_len,
                   int32_t headed, int32_t timeout_ms) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    signal(SIGINT, on_term_signal);
    signal(SIGTERM, on_term_signal);

    McpConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (session && session_len) {
        size_t n = session_len < sizeof(cfg.def_session) - 1 ? session_len : sizeof(cfg.def_session) - 1;
        memcpy(cfg.def_session, session, n);
    }
    if (engine && engine_len) {
        size_t n = engine_len < sizeof(cfg.def_engine) - 1 ? engine_len : sizeof(cfg.def_engine) - 1;
        memcpy(cfg.def_engine, engine, n);
    }
    if (cdp_url && cdp_len) {
        size_t n = cdp_len < sizeof(cfg.def_cdp_url) - 1 ? cdp_len : sizeof(cfg.def_cdp_url) - 1;
        memcpy(cfg.def_cdp_url, cdp_url, n);
    }
    if (headed) { cfg.has_def_headless = 1; cfg.def_headless = 0; }
    cfg.def_timeout = timeout_ms;
    const char *allow = getenv("BLOODWRIGHT_MCP_ALLOW_UNSAFE_URLS");
    cfg.allow_unsafe_urls = (allow && strcmp(allow, "1") == 0);

    const char *out_env = getenv("BLOODWRIGHT_MCP_OUTPUT_DIR");
    if (out_env && out_env[0]) {
        uint8_t rb[1024];
        int32_t rn = bw_resolve_path((const uint8_t *)out_env, strlen(out_env), rb, sizeof(rb) - 1);
        if (rn > 0) { memcpy(cfg.output_dir, rb, (size_t)rn); cfg.output_dir[rn] = '\0'; }
    } else {
#ifdef _WIN32
        _getcwd(cfg.output_dir, (int)sizeof(cfg.output_dir));
#else
        if (!getcwd(cfg.output_dir, sizeof(cfg.output_dir))) strcpy(cfg.output_dir, "/tmp");
#endif
    }

    BwEngine eng;
    bw_engine_init(&eng, NULL);

    char *line_buf = (char *)malloc(BW_MAX_LINE_BYTES + 1);
    if (!line_buf) return 1;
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
                        process_mcp_line(&eng, &cfg, line_buf, buffered);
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
                mcp_write_line(eb.data, eb.len);
                bw_buf_free(&eb);
                continue;
            }
            line_buf[buffered++] = (char)b;
        }
    }

    if (buffered > 0 && !discarding && !g_stop_requested) {
        line_buf[buffered] = '\0';
        process_mcp_line(&eng, &cfg, line_buf, buffered);
    }

    free(line_buf);
    bw_engine_close_all(&eng);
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

    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    wchar_t *wpath = (wchar_t *)malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) { LocalFree(new_dacl); return 0; }
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);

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

int32_t bw_run_daemon(const uint8_t *daemon_dir, size_t dir_len, int32_t idle_timeout_ms) {
    signal(SIGINT, on_term_signal);
    signal(SIGTERM, on_term_signal);

    char dir[1024];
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

    char profile_dir[1050], pid_file[1050], meta_file[1050], sock_path[1050];
#ifdef _WIN32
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
    snprintf(profile_dir, sizeof(profile_dir), "%s/profiles", dir);
    snprintf(pid_file, sizeof(pid_file), "%s/daemon.pid", dir);
    snprintf(sock_path, sizeof(sock_path), "%s/daemon.sock", dir);
    meta_file[0] = '\0';
    bw_mkdir_p(dir);
    bw_mkdir_p(profile_dir);
    struct stat st;
    if (lstat(dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077)) {
        fprintf(stderr, "Daemon directory must be a private directory owned by the current user: %s\n", dir);
        return 1;
    }
#endif

    // Check if another daemon PID is already alive
    FILE *pf = fopen(pid_file, "rb");
    if (pf) {
        char pbuf[32] = {0};
        fread(pbuf, 1, sizeof(pbuf) - 1, pf);
        fclose(pf);
        int old_pid = atoi(pbuf);
        if (old_pid > 0 && daemon_pid_alive(old_pid)) {
            fprintf(stderr, "Daemon already running in %s\n", dir);
            return 1;
        }
    }

    cleanup_orphaned_profiles(profile_dir);

    // Bind listening socket
    bw_sock_t srv = BW_BAD_SOCK;
    char token[64] = {0};
    int my_pid = 0;
#ifdef _WIN32
    my_pid = (int)GetCurrentProcessId();
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return 1;
    srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == BW_BAD_SOCK) return 1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 64) != 0) {
        closesocket(srv);
        return 1;
    }
    int alen = sizeof(addr);
    getsockname(srv, (struct sockaddr *)&addr, &alen);
    int port = (int)ntohs(addr.sin_port);
    bw_random_hex(token, 16);

    // Write daemon.pid
    FILE *wp = fopen(pid_file, "wb");
    if (wp) { fprintf(wp, "%d", my_pid); fclose(wp); }

    // Write daemon-<rand>.json, lock ACL to current user only, atomic rename -> daemon.json
    char rnd[17], pending[1080];
    bw_random_hex(rnd, 8);
    snprintf(pending, sizeof(pending), "%s\\daemon-%s.json", dir, rnd);
    FILE *mf = fopen(pending, "wb");
    if (!mf) { closesocket(srv); return 1; }
    fprintf(mf, "{\"port\":%d,\"token\":\"%s\"}", port, token);
    fclose(mf);
    if (!restrict_windows_acl_native(pending, 0)) {
        DeleteFileA(pending);
        closesocket(srv);
        return 1;
    }
    MoveFileExA(pending, meta_file, MOVEFILE_REPLACE_EXISTING);
#else
    my_pid = (int)getpid();
    unlink(sock_path);
    srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return 1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 64) != 0) {
        close(srv);
        return 1;
    }
    chmod(sock_path, 0600);
    int pfd = open(pid_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (pfd >= 0) {
        char ps[32];
        int pn = snprintf(ps, sizeof(ps), "%d", my_pid);
        (void)write(pfd, ps, (size_t)pn);
        close(pfd);
    }
#endif

    BwEngine eng;
    bw_engine_init(&eng, profile_dir);

    double last_activity = bw_now_ms();
    int stopping = 0;

    while (!stopping && !g_stop_requested) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200000; // 200ms tick for idle timeout & signal responsiveness
#ifdef _WIN32
        int sel = select(0, &rfds, NULL, NULL, &tv);
#else
        int sel = select(srv + 1, &rfds, NULL, NULL, &tv);
#endif
        if (sel < 0) {
#ifndef _WIN32
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (sel == 0) {
            if (idle_timeout_ms > 0 && (bw_now_ms() - last_activity) >= (double)idle_timeout_ms) break;
            continue;
        }

        bw_sock_t cli = accept(srv, NULL, NULL);
        if (cli == BW_BAD_SOCK) continue;
        last_activity = bw_now_ms();
#ifdef _WIN32
        int one = 1;
        setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
#endif
        // Read newline-delimited JSON requests from client until EOF or daemonStop
        BwBuf rbuf;
        bw_buf_init(&rbuf, 4096);
        char tmp[8192];
        int cli_open = 1;
        while (cli_open && !stopping && !g_stop_requested) {
#ifdef _WIN32
            int r = recv(cli, tmp, sizeof(tmp), 0);
#else
            ssize_t r = recv(cli, tmp, sizeof(tmp), 0);
#endif
            if (r <= 0) break;
            if (rbuf.len + (size_t)r > BW_MAX_LINE_BYTES) break;
            bw_buf_append(&rbuf, tmp, (size_t)r);

            char *nl;
            while ((nl = (char *)memchr(rbuf.data, '\n', rbuf.len)) != NULL) {
                size_t llen = (size_t)(nl - rbuf.data);
                BwJson *req = bw_json_parse(rbuf.data, llen);
                size_t rem = rbuf.len - (llen + 1);
                if (rem > 0) memmove(rbuf.data, nl + 1, rem);
                rbuf.len = rem;
                rbuf.data[rem] = '\0';

                BwBuf resp;
                bw_buf_init(&resp, 1024);
                const BwJson *id = req ? bw_json_get(req, "id") : NULL;
                const char *method = req ? bw_json_str(bw_json_get(req, "method"), NULL) : NULL;
                const BwJson *params = req ? bw_json_get(req, "params") : NULL;
                int id_ok = (id && (id->type == BW_J_STR || id->type == BW_J_NUM));

                if (!req || req->type != BW_J_OBJ || !id_ok || !method ||
                    (params && params->type != BW_J_OBJ)) {
                    bw_buf_puts(&resp, "{\"id\":");
                    if (id_ok) bw_json_serialize(id, &resp); else bw_buf_puts(&resp, "null");
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Invalid daemon request\"}}\n");
                }
#ifdef _WIN32
                else if (strcmp(bw_json_str(bw_json_get(req, "token"), ""), token) != 0) {
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"error\":{\"message\":\"Unauthorized daemon request\"}}\n");
                }
#endif
                else if (strcmp(method, "daemonStatus") == 0) {
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"result\":{\"running\":true,\"pid\":");
                    bw_buf_put_i64(&resp, my_pid);
                    bw_buf_puts(&resp, "}}\n");
                } else if (strcmp(method, "daemonStop") == 0) {
                    bw_engine_close_all(&eng);
                    bw_buf_puts(&resp, "{\"id\":");
                    bw_json_serialize(id, &resp);
                    bw_buf_puts(&resp, ",\"result\":{\"running\":false}}\n");
                    stopping = 1;
                } else {
                    BwJson *empty_p = NULL;
                    if (!params) { empty_p = bw_json_parse("{}", 2); params = empty_p; }
                    BwBuf res_json;
                    bw_buf_init(&res_json, 4096);
                    int has_res = 0;
                    char err[1024] = {0};
                    int ok = bw_engine_dispatch(&eng, method, params, &res_json, &has_res, err, sizeof(err));
                    if (empty_p) bw_json_free(empty_p);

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
                }

                if (!send_all_sock(cli, resp.data, resp.len)) cli_open = 0;
                bw_buf_free(&resp);
                if (req) bw_json_free(req);
                last_activity = bw_now_ms();
                if (stopping) break;
            }
        }
        bw_buf_free(&rbuf);
#ifdef _WIN32
        closesocket(cli);
#else
        close(cli);
#endif
    }

    bw_engine_close_all(&eng);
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
