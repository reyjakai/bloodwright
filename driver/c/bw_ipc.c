// bw_ipc.c — Ultra-fast Native Cross-Platform IPC Client & Daemon Launcher for Bloodwright
// Windows: Winsock2 TCP_NODELAY loopback + detached daemon.js spawn (<3ms per CLI call!)
// Linux:   POSIX AF_UNIX stream socket + setsid daemon.js spawn (<2ms per CLI call!)

#include "bw_ipc.h"
#include "bw_json.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#include <fcntl.h>
typedef SOCKET bw_sock_t;
#define BW_INVALID_SOCK INVALID_SOCKET
static void bw_sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
typedef int bw_sock_t;
#define BW_INVALID_SOCK (-1)
static void bw_sleep_ms(int ms) { usleep((useconds_t)ms * 1000u); }
#endif

static uint8_t *g_resp = NULL;
static size_t   g_resp_len = 0;
static size_t   g_resp_cap = 0;

static void set_resp(const char *data, size_t len) {
    if (len + 1 > g_resp_cap) {
        size_t nc = len + 4096;
        uint8_t *nb = (uint8_t *)realloc(g_resp, nc);
        if (!nb) return;
        g_resp = nb;
        g_resp_cap = nc;
    }
    if (len > 0 && data) memcpy(g_resp, data, len);
    g_resp[len] = '\0';
    g_resp_len = len;
}

static void set_err(const char *msg) {
    set_resp(msg, strlen(msg));
}

int64_t bw_last_response_copy(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0 || !g_resp) return 0;
    size_t n = g_resp_len < out_cap ? g_resp_len : out_cap;
    memcpy(out_buf, g_resp, n);
    return (int64_t)n;
}

int64_t bw_prepare_batch_params(const uint8_t *path, size_t path_len,
                                const uint8_t *session, size_t session_len,
                                int32_t timeout_ms, int32_t has_timeout,
                                int32_t continue_on_err) {
    // Reserve 4 KiB headroom for daemon JSON-RPC envelope (id, method, token, timeout, newline)
    const size_t MAX_SCRIPT = 1048576 - 4096;
    if (!path || path_len == 0) { set_err("Missing script path"); return -1; }
    FILE *f = NULL;
    int close_f = 0;
    if (path_len == 1 && path[0] == '-') {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        f = stdin;
    } else {
        char pbuf[4096];
        if (path_len >= sizeof(pbuf)) { set_err("Script path exceeds maximum length"); return -1; }
        memcpy(pbuf, path, path_len);
        pbuf[path_len] = '\0';
        f = fopen(pbuf, "rb");
        if (!f) { set_err("Failed to open script file"); return -1; }
        close_f = 1;
    }
    size_t cap = 16384, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { if (close_f) fclose(f); set_err("Out of memory"); return -1; }
    char chunk[8192];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (len + got > MAX_SCRIPT) {
            free(buf);
            if (close_f) fclose(f);
            set_err("Batch script exceeds 1 MiB daemon limit");
            return -1;
        }
        if (len + got + 1 > cap) {
            while (len + got + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); if (close_f) fclose(f); set_err("Out of memory"); return -1; }
            buf = nb;
        }
        memcpy(buf + len, chunk, got);
        len += got;
    }
    int read_err = ferror(f);
    if (close_f) fclose(f);
    if (read_err) { free(buf); set_err("Error reading batch script"); return -1; }
    buf[len] = '\0';

    BwJson *parsed = bw_json_parse(buf, len);
    free(buf);
    if (!parsed) {
        set_err("Invalid JSON in batch script");
        return -1;
    }
    if (parsed->type != BW_J_ARR && parsed->type != BW_J_OBJ) {
        bw_json_free(parsed);
        set_err("run script must be a JSON array of steps or object with steps");
        return -1;
    }

    char sess_s[256] = {0};
    if (session && session_len > 0) {
        size_t sl = session_len < sizeof(sess_s) - 1 ? session_len : sizeof(sess_s) - 1;
        memcpy(sess_s, session, sl);
        sess_s[sl] = '\0';
    }

    BwBuf out;
    bw_buf_init(&out, len + 256);
    int ok = 1;
    if (parsed->type == BW_J_ARR) {
        ok &= bw_buf_puts(&out, "{\"steps\":");
        bw_json_serialize(parsed, &out);
        ok &= bw_buf_puts(&out, continue_on_err ? ",\"stopOnError\":false" : ",\"stopOnError\":true");
        if (sess_s[0]) {
            ok &= bw_buf_puts(&out, ",\"session\":");
            ok &= bw_buf_put_json_cstr(&out, sess_s);
        }
        if (has_timeout) {
            ok &= bw_buf_puts(&out, ",\"timeout\":");
            ok &= bw_buf_put_i64(&out, timeout_ms);
        }
        ok &= bw_buf_putc(&out, '}');
    } else {
        ok &= bw_buf_putc(&out, '{');
        int first = 1;
        for (size_t k = 0; k < parsed->u.obj.len; k++) {
            const char *key = parsed->u.obj.pairs[k].key;
            if (sess_s[0] && strcmp(key, "session") == 0) continue;
            if (has_timeout && strcmp(key, "timeout") == 0) continue;
            if (continue_on_err && strcmp(key, "stopOnError") == 0) continue;
            if (!first) ok &= bw_buf_putc(&out, ',');
            first = 0;
            ok &= bw_buf_put_json_cstr(&out, key);
            ok &= bw_buf_putc(&out, ':');
            bw_json_serialize(parsed->u.obj.pairs[k].val, &out);
        }
        if (sess_s[0]) {
            if (!first) ok &= bw_buf_putc(&out, ',');
            first = 0;
            ok &= bw_buf_puts(&out, "\"session\":");
            ok &= bw_buf_put_json_cstr(&out, sess_s);
        }
        if (has_timeout) {
            if (!first) ok &= bw_buf_putc(&out, ',');
            first = 0;
            ok &= bw_buf_puts(&out, "\"timeout\":");
            ok &= bw_buf_put_i64(&out, timeout_ms);
        }
        if (continue_on_err) {
            if (!first) ok &= bw_buf_putc(&out, ',');
            first = 0;
            ok &= bw_buf_puts(&out, "\"stopOnError\":false");
        }
        ok &= bw_buf_putc(&out, '}');
    }
    bw_json_free(parsed);
    if (!ok || !out.data || out.len > MAX_SCRIPT) {
        bw_buf_free(&out);
        set_err(!ok ? "Out of memory serializing batch script" : "Batch script exceeds 1 MiB daemon limit");
        return -1;
    }
    set_resp(out.data, out.len);
    int64_t out_len = (int64_t)out.len;
    bw_buf_free(&out);
    return out_len;
}

int64_t bw_read_text_source(const uint8_t *path, size_t path_len) {
    // Reserve headroom for JSON escaping + daemon RPC envelope
    const size_t MAX_SRC = 524288;
    if (!path || path_len == 0) { set_err("Missing input path"); return -1; }
    FILE *f = NULL;
    int close_f = 0;
    if (path_len == 1 && path[0] == '-') {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        f = stdin;
    } else {
        char pbuf[4096];
        if (path_len >= sizeof(pbuf)) { set_err("Input path exceeds maximum length"); return -1; }
        memcpy(pbuf, path, path_len);
        pbuf[path_len] = '\0';
        f = fopen(pbuf, "rb");
        if (!f) { set_err("Failed to open input file"); return -1; }
        close_f = 1;
    }
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { if (close_f) fclose(f); set_err("Out of memory"); return -1; }
    char chunk[8192];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (len + got > MAX_SRC) {
            free(buf);
            if (close_f) fclose(f);
            set_err("Expression input exceeds 512 KiB limit");
            return -1;
        }
        if (len + got + 1 > cap) {
            while (len + got + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); if (close_f) fclose(f); set_err("Out of memory"); return -1; }
            buf = nb;
        }
        memcpy(buf + len, chunk, got);
        len += got;
    }
    int read_err = ferror(f);
    if (close_f) fclose(f);
    if (read_err) { free(buf); set_err("Error reading expression input"); return -1; }
    // Strip UTF-8 BOM if present (common on Windows PowerShell Set-Content)
    size_t start = 0;
    if (len >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
        start = 3;
    }
    set_resp(buf + start, len - start);
    free(buf);
    return (int64_t)(len - start);
}

int32_t bw_write_stdout(const uint8_t *buf, size_t len) {
    if (!buf || len == 0) return 1;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    return (fwrite(buf, 1, len, stdout) == len) ? 1 : 0;
#else
    return (fwrite(buf, 1, len, stdout) == len) ? 1 : 0;
#endif
}

int32_t bw_write_stderr(const uint8_t *buf, size_t len) {
    if (!buf || len == 0) return 1;
    return (fwrite(buf, 1, len, stderr) == len) ? 1 : 0;
}

int32_t bw_default_daemon_dir(uint8_t *out_buf, size_t out_cap) {
    if (!out_buf || out_cap == 0) return 0;
    char tmp[1024];
#ifdef _WIN32
    char td[512];
    DWORD n = GetTempPathA((DWORD)sizeof(td), td);
    if (n == 0 || n >= sizeof(td)) strcpy(td, "C:\\Temp\\");
    while (n > 0 && (td[n - 1] == '\\' || td[n - 1] == '/')) td[--n] = '\0';
    snprintf(tmp, sizeof(tmp), "%s\\bloodwright-user", td);
#else
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) rt = getenv("TMPDIR");
    if (!rt || !rt[0]) rt = "/tmp";
    snprintf(tmp, sizeof(tmp), "%s/bloodwright-%u", rt, (unsigned)getuid());
#endif
    size_t len = strlen(tmp);
    if (len > out_cap) len = out_cap;
    memcpy(out_buf, tmp, len);
    return (int32_t)len;
}

int32_t bw_resolve_path(const uint8_t *in_path, size_t in_len, uint8_t *out_buf, size_t out_cap) {
    if (!in_path || in_len == 0 || !out_buf || out_cap == 0) return 0;
    char src[4096], dst[4096];
    size_t sl = in_len < sizeof(src) - 1 ? in_len : sizeof(src) - 1;
    memcpy(src, in_path, sl);
    src[sl] = '\0';
    dst[0] = '\0';
#ifdef _WIN32
    DWORD n = GetFullPathNameA(src, (DWORD)sizeof(dst), dst, NULL);
    if (n == 0 || n >= sizeof(dst)) {
        strncpy(dst, src, sizeof(dst) - 1);
        dst[sizeof(dst) - 1] = '\0';
    }
#else
    if (src[0] == '/') {
        strncpy(dst, src, sizeof(dst) - 1);
        dst[sizeof(dst) - 1] = '\0';
    } else {
        char cwd[2048];
        if (getcwd(cwd, sizeof(cwd))) snprintf(dst, sizeof(dst), "%s/%s", cwd, src);
        else { strncpy(dst, src, sizeof(dst) - 1); dst[sizeof(dst) - 1] = '\0'; }
    }
#endif
    size_t dl = strlen(dst);
    if (dl > out_cap) dl = out_cap;
    memcpy(out_buf, dst, dl);
    return (int32_t)dl;
}

static int file_exists(const char *p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
    struct stat st;
    return (stat(p, &st) == 0 && S_ISREG(st.st_mode)) ? 1 : 0;
#endif
}

static int find_js_script(const char *script_name, char *out, size_t out_cap) {
    const char *env_override = (strcmp(script_name, "daemon.js") == 0)
        ? getenv("BLOODWRIGHT_DAEMON_JS")
        : getenv("BLOODWRIGHT_CLI_JS");
    if (env_override && env_override[0] && file_exists(env_override)) {
        snprintf(out, out_cap, "%s", env_override);
        return 1;
    }
    char exe[1024];
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) return 0;
    char *sep = strrchr(exe, '\\');
    if (sep) *sep = '\0';
    const char *rels[4] = {
        "%s\\..\\packages\\bloodwright\\%s",
        "%s\\packages\\bloodwright\\%s",
        "%s\\%s",
        "%s\\..\\lib\\node_modules\\bloodwright-core\\%s"
    };
#else
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return 0;
    exe[n] = '\0';
    char *sep = strrchr(exe, '/');
    if (sep) *sep = '\0';
    const char *rels[4] = {
        "%s/../packages/bloodwright/%s",
        "%s/packages/bloodwright/%s",
        "%s/%s",
        "%s/../lib/node_modules/bloodwright-core/%s"
    };
#endif
    for (int i = 0; i < 4; i++) {
        snprintf(out, out_cap, rels[i], exe, script_name);
        if (file_exists(out)) return 1;
    }
    return 0;
}

#ifdef _WIN32
static int read_windows_daemon_meta(const char *dir, int *out_port, char *out_token, size_t tok_cap) {
    char path[4096];
    snprintf(path, sizeof(path), "%s\\daemon.json", dir);
    // Open with FILE_SHARE_DELETE so atomic MoveFileExA replacement by a starting daemon never hits sharing violation!
    HANDLE h = CreateFileA(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[512];
    DWORD got = 0;
    BOOL rok = ReadFile(h, buf, (DWORD)(sizeof(buf) - 1), &got, NULL);
    CloseHandle(h);
    if (!rok || got == 0) return 0;
    buf[got] = '\0';
    const char *pp = strstr(buf, "\"port\"");
    const char *tp = strstr(buf, "\"token\"");
    if (!pp || !tp) return 0;
    pp = strchr(pp, ':');
    if (!pp) return 0;
    *out_port = atoi(pp + 1);
    tp = strchr(tp, ':');
    if (!tp) return 0;
    tp = strchr(tp, '"');
    if (!tp) return 0;
    tp++;
    const char *te = strchr(tp, '"');
    if (!te) return 0;
    size_t tl = (size_t)(te - tp);
    if (tl >= tok_cap) tl = tok_cap - 1;
    memcpy(out_token, tp, tl);
    out_token[tl] = '\0';
    return (*out_port > 0 && *out_port <= 65535 && tl > 0) ? 1 : 0;
}
#endif

#ifdef _WIN32
static void ipc_append_win_arg(char *dst, size_t cap, size_t *pos, const char *arg) {
    if (*pos + 2 >= cap) return;
    if (*pos > 0) dst[(*pos)++] = ' ';
    dst[(*pos)++] = '"';
    size_t bs = 0;
    for (const char *p = arg; *p; p++) {
        if (*p == '\\') { bs++; continue; }
        if (*p == '"') {
            for (size_t i = 0; i < bs * 2 + 1 && *pos + 2 < cap; i++) dst[(*pos)++] = '\\';
            if (*pos + 2 < cap) dst[(*pos)++] = '"';
            bs = 0;
            continue;
        }
        for (size_t i = 0; i < bs && *pos + 2 < cap; i++) dst[(*pos)++] = '\\';
        bs = 0;
        if (*pos + 2 < cap) dst[(*pos)++] = *p;
    }
    for (size_t i = 0; i < bs * 2 && *pos + 2 < cap; i++) dst[(*pos)++] = '\\';
    if (*pos + 1 < cap) dst[(*pos)++] = '"';
    dst[*pos] = '\0';
}
#endif

static int spawn_daemon_detached(const char *daemon_dir, int warm) {
    // Spawn THIS native Bloodwright binary directly with `--serve <daemon_dir> [idle] [--warm]` (zero Node.js!).
    char self[4096];
#ifdef _WIN32
    DWORD sn = GetModuleFileNameA(NULL, self, (DWORD)sizeof(self));
    if (sn == 0 || sn >= sizeof(self)) {
        set_err("Could not resolve bloodwright executable path");
        return 0;
    }
    char cmdline[8400];
    size_t cpos = 0;
    cmdline[0] = '\0';
    ipc_append_win_arg(cmdline, sizeof(cmdline), &cpos, self);
    ipc_append_win_arg(cmdline, sizeof(cmdline), &cpos, "--serve");
    ipc_append_win_arg(cmdline, sizeof(cmdline), &cpos, daemon_dir);
    if (warm & 1) ipc_append_win_arg(cmdline, sizeof(cmdline), &cpos, "--warm");
    if (warm & 2) ipc_append_win_arg(cmdline, sizeof(cmdline), &cpos, "--keep-warm");
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL, FALSE,
                             DETACHED_PROCESS | CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                             NULL, NULL, &si, &pi);
    if (!ok) {
        set_err("Failed to spawn native bloodwright --serve daemon");
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
#else
    ssize_t sn = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (sn <= 0) {
        set_err("Could not resolve /proc/self/exe");
        return 0;
    }
    self[sn] = '\0';
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            close(dn);
        }
        if ((warm & 1) && (warm & 2)) execl(self, self, "--serve", daemon_dir, "--warm", "--keep-warm", (char *)NULL);
        else if (warm & 1) execl(self, self, "--serve", daemon_dir, "--warm", (char *)NULL);
        else if (warm & 2) execl(self, self, "--serve", daemon_dir, "--keep-warm", (char *)NULL);
        else execl(self, self, "--serve", daemon_dir, (char *)NULL);
        _exit(127);
    }
    return 1;
#endif
}

static int64_t try_single_rpc(const char *dir, const char *req_id, const char *method,
                              const char *params_json, int32_t timeout_ms) {
#ifdef _WIN32
    static int wsa_init = 0;
    if (!wsa_init) {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { set_err("WSAStartup failed"); return -2; }
        wsa_init = 1;
    }
    int port = 0;
    char token[128] = {0};
    if (!read_windows_daemon_meta(dir, &port, token, sizeof(token))) return -1;

    bw_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BW_INVALID_SOCK) return -2;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    if (timeout_ms > 0) {
        DWORD tv = (DWORD)timeout_ms;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return -1;
    }
#else
    struct stat dst;
    if (lstat(dir, &dst) != 0) return -1;
    if (!S_ISDIR(dst.st_mode) || dst.st_uid != getuid() || (dst.st_mode & 0077)) {
        set_err("Daemon directory must be a private directory owned by the current user");
        return -2;
    }
    char sock_path[4200];
    snprintf(sock_path, sizeof(sock_path), "%s/daemon.sock", dir);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        set_err("Daemon socket path exceeds AF_UNIX maximum length");
        return -2;
    }
    bw_sock_t s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == BW_INVALID_SOCK) return -2;
    if (timeout_ms > 0) {
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, strlen(sock_path) + 1);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(s);
        return -1;
    }
    const char *token = NULL;
#endif

    // Build JSON-RPC line (enforce daemon 1 MiB line limit cleanly before sending!)
    size_t pl = strlen(params_json);
    size_t cap = pl + strlen(req_id) + strlen(method) + 256;
    if (cap > 1048576) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        set_err("Request exceeds 1 MiB daemon limit");
        return -2;
    }
    char *payload = (char *)malloc(cap);
    if (!payload) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        set_err("Out of memory");
        return -2;
    }
    int n = 0;
#ifdef _WIN32
    if (timeout_ms >= 0) {
        n = snprintf(payload, cap, "{\"id\":\"%s\",\"method\":\"%s\",\"params\":%s,\"token\":\"%s\",\"timeout\":%d}\n",
                     req_id, method, params_json, token, (int)timeout_ms);
    } else {
        n = snprintf(payload, cap, "{\"id\":\"%s\",\"method\":\"%s\",\"params\":%s,\"token\":\"%s\"}\n",
                     req_id, method, params_json, token);
    }
#else
    (void)token;
    if (timeout_ms >= 0) {
        n = snprintf(payload, cap, "{\"id\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeout\":%d}\n",
                     req_id, method, params_json, (int)timeout_ms);
    } else {
        n = snprintf(payload, cap, "{\"id\":\"%s\",\"method\":\"%s\",\"params\":%s}\n",
                     req_id, method, params_json);
    }
#endif

    size_t sent = 0;
    while (sent < (size_t)n) {
#ifdef _WIN32
        int w = send(s, payload + sent, (int)((size_t)n - sent), 0);
#else
        ssize_t w = send(s, payload + sent, (size_t)n - sent, 0);
#endif
        if (w <= 0) {
            free(payload);
#ifdef _WIN32
            closesocket(s);
#else
            close(s);
#endif
            set_err("Failed sending request to daemon");
            return -2;
        }
        sent += (size_t)w;
    }
    free(payload);

    // Read until '\n'
    size_t rcap = 65536, rlen = 0;
    char *rbuf = (char *)malloc(rcap);
    if (!rbuf) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        set_err("Out of memory");
        return -2;
    }
    int found_nl = 0;
    while (!found_nl) {
        if (rlen + 8192 > rcap) {
            rcap *= 2;
            char *nb = (char *)realloc(rbuf, rcap);
            if (!nb) { break; }
            rbuf = nb;
        }
#ifdef _WIN32
        int r = recv(s, rbuf + rlen, (int)(rcap - rlen - 1), 0);
#else
        ssize_t r = recv(s, rbuf + rlen, rcap - rlen - 1, 0);
#endif
        if (r <= 0) break;
        for (int i = 0; i < (int)r; i++) {
            if (rbuf[rlen + (size_t)i] == '\n') {
                rlen += (size_t)i;
                found_nl = 1;
                break;
            }
        }
        if (!found_nl) rlen += (size_t)r;
    }
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    if (!found_nl) {
        free(rbuf);
        set_err("Daemon disconnected before responding");
        return -2;
    }
    set_resp(rbuf, rlen);
    free(rbuf);
    return (int64_t)rlen;
}

#ifdef _WIN32
static uint64_t ipc_fnv1a_path_ci(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '/') c = '\\';
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}
#endif

int64_t bw_daemon_call(const uint8_t *daemon_dir, size_t dir_len,
                       const uint8_t *req_id, size_t id_len,
                       const uint8_t *method, size_t method_len,
                       const uint8_t *params_json, size_t params_len,
                       int32_t timeout_ms,
                       int32_t auto_start) {
    char dir[4096], idb[128], meth[64];
    size_t dl = dir_len < sizeof(dir) - 1 ? dir_len : sizeof(dir) - 1;
    size_t il = id_len < sizeof(idb) - 1 ? id_len : sizeof(idb) - 1;
    size_t ml = method_len < sizeof(meth) - 1 ? method_len : sizeof(meth) - 1;
    memcpy(dir, daemon_dir, dl); dir[dl] = '\0';
    memcpy(idb, req_id, il);     idb[il] = '\0';
    memcpy(meth, method, ml);    meth[ml] = '\0';

    if (params_len + id_len + method_len + 256 > 1048576) {
        set_err("Request exceeds 1 MiB daemon limit");
        return -2;
    }

    char *pjson = (char *)malloc(params_len + 1);
    if (!pjson) { set_err("Out of memory"); return -2; }
    memcpy(pjson, params_json, params_len);
    pjson[params_len] = '\0';

    int64_t r = try_single_rpc(dir, idb, meth, pjson, timeout_ms);
    if (r != -1 || !auto_start) {
        free(pjson);
        return r;
    }

#ifdef _WIN32
    // Pre-create manual-reset Named Event so daemon wakes us in <0.1ms (zero 15.6ms polling!)
    // Do NOT unconditionally ResetEvent an already-existing event (a sibling daemon may have signaled it!).
    char ev_name[96];
    snprintf(ev_name, sizeof(ev_name), "Local\\bloodwright-ready-%016llx",
             (unsigned long long)ipc_fnv1a_path_ci(dir));
    HANDLE ready_ev = CreateEventA(NULL, TRUE, FALSE, ev_name);
    DWORD ev_err = GetLastError();
    if (ready_ev && ev_err != ERROR_ALREADY_EXISTS) ResetEvent(ready_ev);
#endif

    // auto_start: 0 = no auto-start, 1 = normal daemon, 2 = --warm, 3 = --keep-warm, 4 = --warm --keep-warm
    const char *env_warm = getenv("BLOODWRIGHT_WARM");
    int warm_flag = 0;
    if (auto_start == 2 || auto_start == 4 || (env_warm && strcmp(env_warm, "1") == 0)) warm_flag |= 1;
    if (auto_start == 3 || auto_start == 4) warm_flag |= 2;
    if (!spawn_daemon_detached(dir, warm_flag)) {
#ifdef _WIN32
        if (ready_ev) CloseHandle(ready_ev);
#endif
        free(pjson);
        return -2;
    }

#ifdef _WIN32
    int ready = 0;
    if (ready_ev) {
        // Wait in short 50ms slices on ready_ev so concurrent cold-starts never stall 5000ms on a lost signal,
        // and propagate hard RPC errors (r == -2) immediately without double-dispatching!
        ULONGLONG wait_until = GetTickCount64() + 10000ULL;
        while (GetTickCount64() < wait_until) {
            DWORD wr = WaitForSingleObject(ready_ev, 50);
            r = try_single_rpc(dir, idb, meth, pjson, timeout_ms);
            if (r != -1) {
                CloseHandle(ready_ev);
                free(pjson);
                return r;
            }
            if (wr == WAIT_OBJECT_0) {
                // Event was signaled (possibly stale from prior daemon); reset once and brief backoff
                ResetEvent(ready_ev);
                bw_sleep_ms(5);
            }
        }
        CloseHandle(ready_ev);
    } else {
        for (int i = 0; i < 400; i++) {
            bw_sleep_ms(5);
            int64_t st = try_single_rpc(dir, "boot", "daemonStatus", "{}", 1000);
            if (st >= 0) { ready = 1; break; }
        }
    }
#else
    // Fast 5ms polling until daemon answers daemonStatus
    int max_iters = 2000; // up to 10s
    int ready = 0;
    for (int i = 0; i < max_iters; i++) {
        bw_sleep_ms(5);
        int64_t st = try_single_rpc(dir, "boot", "daemonStatus", "{}", 1000);
        if (st >= 0) { ready = 1; break; }
    }
#endif
    if (!ready) {
        free(pjson);
        set_err("Daemon did not start in time");
        return -2;
    }

    r = try_single_rpc(dir, idb, meth, pjson, timeout_ms);
    free(pjson);
    return r;
}

int32_t bw_exec_passthrough(const uint8_t *args_nul_sep, size_t args_len) {
    char script[1024];
    if (!find_js_script("cli.js", script, sizeof(script))) {
        fprintf(stderr, "bloodwright: could not locate cli.js\n");
        return 1;
    }
#ifdef _WIN32
    // Build quoted Windows command line: node "<cli.js>" arg1 arg2 ...
    size_t cap = args_len * 2 + 2048;
    char *cmd = (char *)malloc(cap);
    if (!cmd) return 1;
    size_t pos = (size_t)snprintf(cmd, cap, "node \"%s\"", script);
    size_t i = 0;
    while (i < args_len) {
        const char *a = (const char *)(args_nul_sep + i);
        size_t al = strlen(a);
        if (pos + al * 2 + 8 < cap) {
            cmd[pos++] = ' ';
            cmd[pos++] = '"';
            for (size_t k = 0; k < al; k++) {
                if (a[k] == '"') cmd[pos++] = '\\';
                cmd[pos++] = a[k];
            }
            cmd[pos++] = '"';
            cmd[pos] = '\0';
        }
        i += al + 1;
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) return 1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int32_t)code;
#else
    const char *argv[128];
    int argc = 0;
    argv[argc++] = "node";
    argv[argc++] = script;
    size_t i = 0;
    while (i < args_len && argc < 126) {
        const char *a = (const char *)(args_nul_sep + i);
        argv[argc++] = a;
        i += strlen(a) + 1;
    }
    argv[argc] = NULL;
    execvp("node", (char *const *)argv);
    return 127;
#endif
}
