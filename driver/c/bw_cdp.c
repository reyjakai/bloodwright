// bw_cdp.c — Native Cross-Platform Browser Launcher & Multiplexed CDP Transport
// Windows: Win32 Job Object + stderr DevTools URL + Winsock2 TCP_NODELAY RFC 6455 WebSocket
// Linux:   POSIX process group + PR_SET_PDEATHSIG + --remote-debugging-pipe (fd 3/4) + WS fallback

#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "bw_cdp.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <direct.h>
#include <io.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#define _strdup strdup
#endif

// ============================================================================
// Timing, Random, Filesystem Helpers
// ============================================================================

#ifdef _WIN32
static INIT_ONCE g_qpc_once = INIT_ONCE_STATIC_INIT;
static LARGE_INTEGER g_qpc_freq = {0};
static BOOL CALLBACK init_qpc_freq(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    QueryPerformanceFrequency(&g_qpc_freq);
    return TRUE;
}

static INIT_ONCE g_launch_cs_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_win_launch_cs;
static BOOL CALLBACK init_launch_cs(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_win_launch_cs);
    return TRUE;
}
#endif

double bw_now_ms(void) {
#ifdef _WIN32
    InitOnceExecuteOnce(&g_qpc_once, init_qpc_freq, NULL, NULL);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)g_qpc_freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

void bw_sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

// Cryptographically secure OS random bytes (BCryptGenRandom on Windows, /dev/urandom on POSIX)
static int bw_csprng_bytes(uint8_t *out, size_t n) {
    if (!out || n == 0) return 1;
#ifdef _WIN32
    if (BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) return 1;
    return 0;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return 0;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, out + got, n - got);
        if (r <= 0) { close(fd); return 0; }
        got += (size_t)r;
    }
    close(fd);
    return 1;
#endif
}

static uint32_t bw_rand_u32(void) {
    uint32_t v = 0;
    if (bw_csprng_bytes((uint8_t *)&v, sizeof(v))) return v;
    // Unreachable fallback if OS CSPRNG unavailable
    return (uint32_t)time(NULL) ^ (uint32_t)(uintptr_t)&v;
}

void bw_random_hex(char *out, size_t n_bytes) {
    static const char hex[] = "0123456789abcdef";
    uint8_t *raw = (uint8_t *)malloc(n_bytes ? n_bytes : 1);
    if (!raw || !bw_csprng_bytes(raw, n_bytes)) {
        free(raw);
        for (size_t i = 0; i < n_bytes; i++) {
            uint8_t b = (uint8_t)(bw_rand_u32() & 0xff);
            out[i * 2]     = hex[b >> 4];
            out[i * 2 + 1] = hex[b & 0xf];
        }
        out[n_bytes * 2] = '\0';
        return;
    }
    for (size_t i = 0; i < n_bytes; i++) {
        out[i * 2]     = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xf];
    }
    out[n_bytes * 2] = '\0';
    free(raw);
}

void bw_mkdir_p(const char *path) {
    char tmp[4096];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
#ifdef _WIN32
            if (i == 2 && tmp[1] == ':') continue;
#endif
            char ch = tmp[i];
            tmp[i] = '\0';
#ifdef _WIN32
            _mkdir(tmp);
#else
            mkdir(tmp, 0700);
#endif
            tmp[i] = ch;
        }
    }
#ifdef _WIN32
    _mkdir(tmp);
#else
    mkdir(tmp, 0700);
#endif
}

void bw_rmdir_rf(const char *path) {
    if (!path || !path[0]) return;
#ifdef _WIN32
    char pattern[4200];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            char sub[4200];
            snprintf(sub, sizeof(sub), "%s\\%s", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                bw_rmdir_rf(sub);
            } else {
                SetFileAttributesA(sub, FILE_ATTRIBUTE_NORMAL);
                DeleteFileA(sub);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(path);
#else
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            char sub[1050];
            snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
            struct stat st;
            if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode)) {
                bw_rmdir_rf(sub);
            } else {
                unlink(sub);
            }
        }
        closedir(d);
    }
    rmdir(path);
#endif
}

// ============================================================================
// Browser Discovery
// ============================================================================

static int is_exec_file(const char *p) {
    if (!p || !p[0]) return 0;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(p);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
#else
    struct stat st;
    return (stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0) ? 1 : 0;
#endif
}

static int find_in_path(const char *name, char *out, size_t cap) {
    if (!name || !name[0]) return 0;
    if (strchr(name, '/') || strchr(name, '\\')) {
        if (is_exec_file(name)) { snprintf(out, cap, "%s", name); return 1; }
        return 0;
    }
    const char *path_env = getenv("PATH");
    if (!path_env) return 0;
#ifdef _WIN32
    char sep = ';';
#else
    char sep = ':';
#endif
    const char *p = path_env;
    while (*p) {
        const char *e = strchr(p, sep);
        size_t dl = e ? (size_t)(e - p) : strlen(p);
        if (dl > 0 && dl + strlen(name) + 8 < cap) {
            char cand[1024];
            memcpy(cand, p, dl);
            cand[dl] = '\0';
            while (dl > 0 && (cand[dl - 1] == '/' || cand[dl - 1] == '\\')) cand[--dl] = '\0';
#ifdef _WIN32
            snprintf(out, cap, "%s\\%s", cand, name);
            if (is_exec_file(out)) return 1;
            if (!strstr(name, ".exe")) {
                snprintf(out, cap, "%s\\%s.exe", cand, name);
                if (is_exec_file(out)) return 1;
            }
#else
            snprintf(out, cap, "%s/%s", cand, name);
            if (is_exec_file(out)) return 1;
#endif
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static int find_t3_headless_shell(char *out, size_t cap) {
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
    if (!home) return 0;
    char base[1024];
    snprintf(base, sizeof(base), "%s\\.t3\\tools\\chrome-headless-shell\\win64\\*", home);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(base, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.') {
            char cand[1024];
            snprintf(cand, sizeof(cand), "%s\\.t3\\tools\\chrome-headless-shell\\win64\\%s\\chrome-headless-shell.exe",
                     home, fd.cFileName);
            if (is_exec_file(cand)) { snprintf(out, cap, "%s", cand); found = 1; }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
#else
    const char *home = getenv("HOME");
    if (!home) return 0;
    char base[1024];
    snprintf(base, sizeof(base), "%s/.t3/tools/chrome-headless-shell/linux64", home);
    DIR *d = opendir(base);
    if (!d) return 0;
    int found = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char cand[1024];
        snprintf(cand, sizeof(cand), "%s/%s/chrome-headless-shell", base, e->d_name);
        if (is_exec_file(cand)) { snprintf(out, cap, "%s", cand); found = 1; }
    }
    closedir(d);
    return found;
#endif
}

static int find_blood_browser(char *out, size_t cap) {
    if (find_in_path("blood-browser", out, cap)) return 1;
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
    if (home) {
        char cand[1024];
        snprintf(cand, sizeof(cand), "%s\\.local\\bin\\blood-browser.exe", home);
        if (is_exec_file(cand)) { snprintf(out, cap, "%s", cand); return 1; }
    }
#else
    const char *home = getenv("HOME");
    if (home) {
        char cand[1024];
        snprintf(cand, sizeof(cand), "%s/.local/bin/blood-browser", home);
        if (is_exec_file(cand)) { snprintf(out, cap, "%s", cand); return 1; }
    }
#endif
    return 0;
}

static int find_playwright_browser(int headless, char *out, size_t cap) {
    char best_name[256] = {0};
    char best_path[1024] = {0};
    int best_is_hs = -1;
#ifdef _WIN32
    const char *la = getenv("LOCALAPPDATA");
    if (!la || !la[0]) return 0;
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s\\ms-playwright\\chromium*", la);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        int is_hs_dir = (strncmp(fd.cFileName, "chromium_headless_shell", 23) == 0);
        if (!headless && is_hs_dir) continue;
        char cand[1024];
        if (is_hs_dir) {
            snprintf(cand, sizeof(cand), "%s\\ms-playwright\\%s\\chrome-win\\headless_shell.exe", la, fd.cFileName);
            if (!is_exec_file(cand))
                snprintf(cand, sizeof(cand), "%s\\ms-playwright\\%s\\chrome-headless-shell-win64\\chrome-headless-shell.exe", la, fd.cFileName);
        } else {
            snprintf(cand, sizeof(cand), "%s\\ms-playwright\\%s\\chrome-win\\chrome.exe", la, fd.cFileName);
            if (!is_exec_file(cand))
                snprintf(cand, sizeof(cand), "%s\\ms-playwright\\%s\\chrome-win64\\chrome.exe", la, fd.cFileName);
        }
        if (is_exec_file(cand)) {
            int prefer = (!best_path[0]) ||
                         (headless && is_hs_dir > best_is_hs) ||
                         (is_hs_dir == best_is_hs && strcmp(fd.cFileName, best_name) > 0);
            if (prefer) {
                snprintf(best_name, sizeof(best_name), "%s", fd.cFileName);
                snprintf(best_path, sizeof(best_path), "%s", cand);
                best_is_hs = is_hs_dir;
            }
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;
    char base[1024];
    snprintf(base, sizeof(base), "%s/.cache/ms-playwright", home);
    DIR *d = opendir(base);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "chromium", 8) != 0) continue;
        int is_hs_dir = (strncmp(e->d_name, "chromium_headless_shell", 23) == 0);
        if (!headless && is_hs_dir) continue;
        char cand[1024];
        if (is_hs_dir) {
            snprintf(cand, sizeof(cand), "%s/%s/chrome-linux/headless_shell", base, e->d_name);
            if (!is_exec_file(cand))
                snprintf(cand, sizeof(cand), "%s/%s/chrome-headless-shell-linux64/chrome-headless-shell", base, e->d_name);
        } else {
            snprintf(cand, sizeof(cand), "%s/%s/chrome-linux/chrome", base, e->d_name);
            if (!is_exec_file(cand))
                snprintf(cand, sizeof(cand), "%s/%s/chrome-linux64/chrome", base, e->d_name);
        }
        if (is_exec_file(cand)) {
            int prefer = (!best_path[0]) ||
                         (headless && is_hs_dir > best_is_hs) ||
                         (is_hs_dir == best_is_hs && strcmp(e->d_name, best_name) > 0);
            if (prefer) {
                snprintf(best_name, sizeof(best_name), "%s", e->d_name);
                snprintf(best_path, sizeof(best_path), "%s", cand);
                best_is_hs = is_hs_dir;
            }
        }
    }
    closedir(d);
#endif
    if (!best_path[0]) return 0;
    snprintf(out, cap, "%s", best_path);
    return 1;
}

static int find_chromium_browser(int headless, char *out, size_t cap) {
#ifdef _WIN32
    // Prefer chrome-headless-shell ONLY when headless (cannot open a GUI window when --headed!).
    const char *paths[] = {
        "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe",
        "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
        "C:\\Program Files\\BraveSoftware\\Brave-Browser\\Application\\brave.exe",
        NULL
    };
    if (headless && find_t3_headless_shell(out, cap)) return 1;
    for (int i = 0; paths[i]; i++) {
        if (is_exec_file(paths[i])) { snprintf(out, cap, "%s", paths[i]); return 1; }
    }
    const char *la = getenv("LOCALAPPDATA");
    if (la) {
        char c1[1024];
        snprintf(c1, sizeof(c1), "%s\\Google\\Chrome\\Application\\chrome.exe", la);
        if (is_exec_file(c1)) { snprintf(out, cap, "%s", c1); return 1; }
        snprintf(c1, sizeof(c1), "%s\\Microsoft\\Edge\\Application\\msedge.exe", la);
        if (is_exec_file(c1)) { snprintf(out, cap, "%s", c1); return 1; }
    }
    if (headless && find_in_path("chrome-headless-shell", out, cap)) return 1;
    const char *names[] = { "chrome", "msedge", "chromium", "brave", NULL };
    for (int i = 0; names[i]; i++) {
        if (find_in_path(names[i], out, cap)) return 1;
    }
    if (find_playwright_browser(headless, out, cap)) return 1;
#else
    if (headless && find_t3_headless_shell(out, cap)) return 1;
    if (headless && find_in_path("chrome-headless-shell", out, cap)) return 1;
    const char *names[] = {
        "google-chrome", "google-chrome-stable",
        "chromium", "chromium-browser", "brave-browser", "microsoft-edge", NULL
    };
    for (int i = 0; names[i]; i++) {
        if (find_in_path(names[i], out, cap)) return 1;
    }
    const char *paths[] = {
        "/usr/bin/google-chrome", "/usr/bin/google-chrome-stable",
        "/usr/bin/chromium", "/usr/bin/chromium-browser",
        "/usr/bin/brave-browser", "/usr/bin/microsoft-edge", NULL
    };
    for (int i = 0; paths[i]; i++) {
        if (is_exec_file(paths[i])) { snprintf(out, cap, "%s", paths[i]); return 1; }
    }
    if (find_playwright_browser(headless, out, cap)) return 1;
#endif
    return 0;
}

#ifdef _WIN32
// Reads Windows User-scope environment variable from HKCU\Environment when an already-open
// terminal / IDE process did not inherit a newly set user-scope variable.
static int read_win_user_env(const char *name, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    DWORD sz = (DWORD)cap;
    LSTATUS st = RegGetValueA(HKEY_CURRENT_USER, "Environment", name,
                              RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, out, &sz);
    return (st == ERROR_SUCCESS && out[0] != '\0') ? 1 : 0;
}

static int restrict_profile_dir_private(const char *path) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    DWORD needed = 0;
    GetTokenInformation(tok, TokenUser, NULL, 0, &needed);
    TOKEN_USER *tu = (TOKEN_USER *)malloc(needed);
    if (!tu) { CloseHandle(tok); return 0; }
    if (!GetTokenInformation(tok, TokenUser, tu, needed, &needed)) {
        free(tu); CloseHandle(tok); return 0;
    }
    CloseHandle(tok);

    EXPLICIT_ACCESSW eas[3];
    memset(eas, 0, sizeof(eas));
    ULONG n_ea = 0;
    eas[n_ea].grfAccessPermissions = FILE_ALL_ACCESS;
    eas[n_ea].grfAccessMode = SET_ACCESS;
    eas[n_ea].grfInheritance = CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE;
    eas[n_ea].Trustee.TrusteeForm = TRUSTEE_IS_SID;
    eas[n_ea].Trustee.TrusteeType = TRUSTEE_IS_USER;
    eas[n_ea].Trustee.ptstrName = (LPWCH)tu->User.Sid;
    n_ea++;

    // Preserve NT AUTHORITY\SYSTEM and BUILTIN\Administrators alongside owner
    PSID sys_sid = NULL, adm_sid = NULL;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt_auth, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &sys_sid)) {
        eas[n_ea].grfAccessPermissions = FILE_ALL_ACCESS;
        eas[n_ea].grfAccessMode = SET_ACCESS;
        eas[n_ea].grfInheritance = CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE;
        eas[n_ea].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        eas[n_ea].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        eas[n_ea].Trustee.ptstrName = (LPWCH)sys_sid;
        n_ea++;
    }
    if (AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adm_sid)) {
        eas[n_ea].grfAccessPermissions = FILE_ALL_ACCESS;
        eas[n_ea].grfAccessMode = SET_ACCESS;
        eas[n_ea].grfInheritance = CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE;
        eas[n_ea].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        eas[n_ea].Trustee.TrusteeType = TRUSTEE_IS_ALIAS;
        eas[n_ea].Trustee.ptstrName = (LPWCH)adm_sid;
        n_ea++;
    }

    PACL new_dacl = NULL;
    DWORD rc = SetEntriesInAclW(n_ea, eas, NULL, &new_dacl);
    free(tu);
    if (sys_sid) FreeSid(sys_sid);
    if (adm_sid) FreeSid(adm_sid);
    if (rc != ERROR_SUCCESS) return 0;

    int wlen = MultiByteToWideChar(CP_ACP, 0, path, -1, NULL, 0);
    if (wlen <= 0) { LocalFree(new_dacl); return 0; }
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
#else
static int restrict_profile_dir_private(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
    return (chmod(path, 0700) == 0);
}
#endif

void bw_load_user_config(BwUserConfig *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    char cfg_path[4096] = {0};
    const char *env_cfg = getenv("BLOODWRIGHT_CONFIG");
    if (env_cfg && env_cfg[0]) {
        snprintf(cfg_path, sizeof(cfg_path), "%s", env_cfg);
    } else {
#ifdef _WIN32
        const char *ad = getenv("APPDATA");
        if (ad && ad[0]) snprintf(cfg_path, sizeof(cfg_path), "%s\\bloodwright\\config.json", ad);
#else
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && xdg[0]) snprintf(cfg_path, sizeof(cfg_path), "%s/bloodwright/config.json", xdg);
        else if (home && home[0]) snprintf(cfg_path, sizeof(cfg_path), "%s/.config/bloodwright/config.json", home);
#endif
    }
    if (!cfg_path[0]) return;
    FILE *f = fopen(cfg_path, "rb");
    if (!f) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return;
    buf[n] = '\0';
    BwJson *j = bw_json_parse(buf, n);
    if (!j || j->type != BW_J_OBJ) { if (j) bw_json_free(j); return; }
    const char *bp = bw_json_str(bw_json_get(j, "browserPath"), NULL);
    if (!bp) bp = bw_json_str(bw_json_get(j, "executablePath"), NULL);
    if (bp && bp[0]) snprintf(out->browser_path, sizeof(out->browser_path), "%s", bp);
    const char *pr = bw_json_str(bw_json_get(j, "profile"), NULL);
    if (pr && pr[0]) snprintf(out->profile, sizeof(out->profile), "%s", pr);
    const char *eng = bw_json_str(bw_json_get(j, "engine"), NULL);
    if (eng && eng[0]) snprintf(out->engine, sizeof(out->engine), "%s", eng);
    const char *cu = bw_json_str(bw_json_get(j, "cdpUrl"), NULL);
    if (cu && cu[0]) snprintf(out->cdp_url, sizeof(out->cdp_url), "%s", cu);
    if (bw_json_has(j, "headed")) {
        out->has_headed = 1;
        out->headed = bw_json_bool(bw_json_get(j, "headed"), 0);
    }
    const BwJson *to = bw_json_get(j, "timeout");
    if (to && to->type == BW_J_NUM) {
        int64_t tv = bw_json_i64(to, -1);
        if (tv >= 0 && tv <= 2147483647LL) {
            out->has_timeout = 1;
            out->timeout_ms = (int)tv;
        }
    }
    bw_json_free(j);
}

static int is_reserved_profile_name(const char *spec) {
    size_t sl = strlen(spec);
    if (sl == 0 || spec[sl - 1] == '.' || spec[sl - 1] == ' ') return 1;
    char low[64];
    size_t cl = sl < sizeof(low) - 1 ? sl : sizeof(low) - 1;
    for (size_t i = 0; i < cl; i++) low[i] = (char)tolower((unsigned char)spec[i]);
    low[cl] = '\0';
    char *dot = strchr(low, '.');
    if (dot) *dot = '\0';
    if (strcmp(low, "con") == 0 || strcmp(low, "prn") == 0 ||
        strcmp(low, "aux") == 0 || strcmp(low, "nul") == 0) return 1;
    if ((strncmp(low, "com", 3) == 0 || strncmp(low, "lpt", 3) == 0) &&
        low[3] >= '1' && low[3] <= '9' && low[4] == '\0') return 1;
    return 0;
}

int bw_resolve_persistent_profile(const char *spec, char *out_dir, size_t out_cap,
                                  char *err_buf, size_t err_cap) {
    if (!spec || !spec[0] || !out_dir || out_cap == 0) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Invalid profile specification");
        return 0;
    }
    if (strcmp(spec, ".") == 0 || strcmp(spec, "..") == 0 ||
        strcmp(spec, "/") == 0 || strcmp(spec, "\\") == 0) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Refusing to use '%s' as a persistent profile directory", spec);
        return 0;
    }
    int is_path = (strchr(spec, '/') != NULL || strchr(spec, '\\') != NULL ||
                   spec[0] == '.' || (isalpha((unsigned char)spec[0]) && spec[1] == ':'));
    int n = 0;
    if (!is_path) {
        // Named profile: strict safe characters only [A-Za-z0-9._-] and non-reserved
        for (const char *p = spec; *p; p++) {
            if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "Invalid profile name: %s (use alphanumeric, '.', '_', '-', or a directory path)", spec);
                return 0;
            }
        }
        if (is_reserved_profile_name(spec)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Invalid or reserved profile name: %s", spec);
            return 0;
        }
#ifdef _WIN32
        const char *la = getenv("LOCALAPPDATA");
        if (!la || !la[0]) la = getenv("USERPROFILE");
        if (!la || !la[0]) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Cannot resolve profile root (LOCALAPPDATA unset)");
            return 0;
        }
        n = snprintf(out_dir, out_cap, "%s\\bloodwright\\profiles\\%s", la, spec);
#else
        const char *xdg = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");
        if (xdg && xdg[0]) n = snprintf(out_dir, out_cap, "%s/bloodwright/profiles/%s", xdg, spec);
        else if (home && home[0]) n = snprintf(out_dir, out_cap, "%s/.local/share/bloodwright/profiles/%s", home, spec);
        else {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Cannot resolve profile root (HOME unset)");
            return 0;
        }
#endif
        if (n <= 0 || (size_t)n >= out_cap) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Profile path exceeds maximum length");
            return 0;
        }
    } else {
#ifdef _WIN32
        DWORD wn = GetFullPathNameA(spec, (DWORD)out_cap, out_dir, NULL);
        if (wn == 0 || wn >= out_cap) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to resolve profile directory: %s", spec);
            return 0;
        }
        // Strip trailing separators (preserving bare drive root "X:\") so GetFileAttributesA
        // inspects the symlink/junction itself instead of following it to the target!
        size_t dl = strlen(out_dir);
        while (dl > 3 && (out_dir[dl - 1] == '\\' || out_dir[dl - 1] == '/')) {
            out_dir[--dl] = '\0';
        }
        // Reject bare drive root like "C:\"
        if (dl <= 3 && isalpha((unsigned char)out_dir[0]) && out_dir[1] == ':') {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Refusing to use drive root as persistent profile directory: %s", out_dir);
            return 0;
        }
#else
        if (spec[0] == '/') {
            n = snprintf(out_dir, out_cap, "%s", spec);
        } else {
            char cwd[2048];
            if (!getcwd(cwd, sizeof(cwd))) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to resolve current working directory");
                return 0;
            }
            n = snprintf(out_dir, out_cap, "%s/%s", cwd, spec);
        }
        if (n <= 0 || (size_t)n >= out_cap) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Profile path exceeds maximum length");
            return 0;
        }
        // Strip trailing '/' (preserving root "/") so lstat inspects the symlink itself
        // and "///" collapses cleanly to "/"!
        size_t dl = strlen(out_dir);
        while (dl > 1 && out_dir[dl - 1] == '/') {
            out_dir[--dl] = '\0';
        }
        if (strcmp(out_dir, "/") == 0) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Refusing to use '/' as persistent profile directory");
            return 0;
        }
#endif
    }

    // Verify existing target is a real non-symlink directory, and ONLY apply restrictive ACL/chmod
    // on newly created directories or Bloodwright-managed named profiles (never clobber user dirs!).
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(out_dir);
    int existed = (attr != INVALID_FILE_ATTRIBUTES);
    if (existed) {
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Profile path must be a non-symlink directory: %s", out_dir);
            return 0;
        }
    } else {
        bw_mkdir_p(out_dir);
        attr = GetFileAttributesA(out_dir);
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to create profile directory: %s", out_dir);
            return 0;
        }
    }
    if (!existed || !is_path) {
        if (!restrict_profile_dir_private(out_dir)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to restrict ACL on profile directory: %s", out_dir);
            return 0;
        }
    }
#else
    struct stat st;
    int existed = (lstat(out_dir, &st) == 0);
    if (existed) {
        if (!S_ISDIR(st.st_mode)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Profile path must be a non-symlink directory: %s", out_dir);
            return 0;
        }
        if (st.st_uid != getuid()) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Profile directory must be owned by the current user: %s", out_dir);
            return 0;
        }
    } else {
        bw_mkdir_p(out_dir);
        if (lstat(out_dir, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to create private profile directory: %s", out_dir);
            return 0;
        }
    }
    if (!existed || !is_path) {
        if (!restrict_profile_dir_private(out_dir)) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Failed to set private permissions on profile directory: %s", out_dir);
            return 0;
        }
    }
#endif
    return 1;
}

static int str_contains_ci_cdp(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) k++;
        if (k == nl) return 1;
    }
    return 0;
}

static int path_is_blood_browser(const char *p) {
    return str_contains_ci_cdp(p, "blood-browser");
}

static int path_is_headless_shell(const char *p) {
    return (str_contains_ci_cdp(p, "chrome-headless-shell") || str_contains_ci_cdp(p, "headless_shell"));
}

int bw_discover_browser(const char *engine, const char *exec_override, int headless,
                        char *out_path, size_t out_cap, int *out_is_blood) {
    if (out_is_blood) *out_is_blood = 0;
    const char *eng = (engine && engine[0]) ? engine : "auto";
    if (strcmp(eng, "auto") != 0 && strcmp(eng, "chromium") != 0 && strcmp(eng, "blood") != 0) {
        return 0;
    }
    if (exec_override && exec_override[0]) {
        if (is_exec_file(exec_override) || find_in_path(exec_override, out_path, out_cap)) {
            if (is_exec_file(exec_override)) snprintf(out_path, out_cap, "%s", exec_override);
            if (out_is_blood) *out_is_blood = path_is_blood_browser(out_path);
            return 1;
        }
        return 0;
    }
    const char *envp = getenv("BLOODWRIGHT_BROWSER_PATH");
    char reg_env[4096] = {0};
#ifdef _WIN32
    if (!envp || !envp[0]) {
        if (read_win_user_env("BLOODWRIGHT_BROWSER_PATH", reg_env, sizeof(reg_env))) {
            envp = reg_env;
        }
    }
#endif
    if (envp && envp[0]) {
        char cand[4096] = {0};
        if (is_exec_file(envp)) snprintf(cand, sizeof(cand), "%s", envp);
        else if (!find_in_path(envp, cand, sizeof(cand))) cand[0] = '\0';
        // If headed mode is requested and BLOODWRIGHT_BROWSER_PATH points to headless-shell,
        // skip it and fall through to a real GUI Chromium binary!
        if (cand[0] && (headless || !path_is_headless_shell(cand))) {
            snprintf(out_path, out_cap, "%s", cand);
            if (out_is_blood) *out_is_blood = path_is_blood_browser(out_path);
            return 1;
        }
    }
    // User config file (~/.config/bloodwright/config.json or %APPDATA%\bloodwright\config.json)
    BwUserConfig ucfg;
    bw_load_user_config(&ucfg);
    if (ucfg.browser_path[0]) {
        char cand[4096] = {0};
        if (is_exec_file(ucfg.browser_path)) snprintf(cand, sizeof(cand), "%s", ucfg.browser_path);
        else if (!find_in_path(ucfg.browser_path, cand, sizeof(cand))) cand[0] = '\0';
        if (cand[0] && (headless || !path_is_headless_shell(cand))) {
            snprintf(out_path, out_cap, "%s", cand);
            if (out_is_blood) *out_is_blood = path_is_blood_browser(out_path);
            return 1;
        }
    }
    if (strcmp(eng, "blood") == 0) {
        if (find_blood_browser(out_path, out_cap)) {
            if (out_is_blood) *out_is_blood = 1;
            return 1;
        }
        return 0;
    }
    if (find_chromium_browser(headless, out_path, out_cap)) {
        if (out_is_blood) *out_is_blood = 0;
        return 1;
    }
    if (strcmp(eng, "auto") == 0 && find_blood_browser(out_path, out_cap)) {
        if (out_is_blood) *out_is_blood = 1;
        return 1;
    }
    return 0;
}

// ============================================================================
// Socket & RFC 6455 WebSocket Client
// ============================================================================

#ifdef _WIN32
static INIT_ONCE g_wsa_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_wsa_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    return TRUE;
}
#endif

static void wsa_ensure(void) {
#ifdef _WIN32
    InitOnceExecuteOnce(&g_wsa_once, init_wsa_cb, NULL, NULL);
#endif
}

static void sock_close(bw_sock_t s) {
    if (s == BW_BAD_SOCK) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static void sock_set_cloexec(bw_sock_t s) {
    if (s == BW_BAD_SOCK) return;
#ifdef _WIN32
    SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
#else
    int fl = fcntl(s, F_GETFD);
    if (fl >= 0) fcntl(s, F_SETFD, fl | FD_CLOEXEC);
#endif
}

static bw_sock_t tcp_connect_host(const char *host, int port, int timeout_ms) {
    wsa_ensure();
    // Fast-path 127.0.0.1 loopback (skips getaddrinfo DNS/hosts lookup overhead!)
    if (strcmp(host, "127.0.0.1") == 0) {
        bw_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == BW_BAD_SOCK) return BW_BAD_SOCK;
        sock_set_cloexec(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
        if (timeout_ms > 0) {
#ifdef _WIN32
            DWORD tv = (DWORD)timeout_ms;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
#else
            struct timeval tv;
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
        }
        struct sockaddr_in sin;
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons((uint16_t)port);
        sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (struct sockaddr *)&sin, sizeof(sin)) == 0) return s;
        sock_close(s);
        return BW_BAD_SOCK;
    }

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    if (getaddrinfo(host, port_s, &hints, &res) != 0 || !res) return BW_BAD_SOCK;

    bw_sock_t s = BW_BAD_SOCK;
    for (struct addrinfo *rp = res; rp; rp = rp->ai_next) {
        s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == BW_BAD_SOCK) continue;
        sock_set_cloexec(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
        if (timeout_ms > 0) {
#ifdef _WIN32
            DWORD tv = (DWORD)timeout_ms;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
#else
            struct timeval tv;
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
        }
        if (connect(s, rp->ai_addr, (int)rp->ai_addrlen) == 0) break;
        sock_close(s);
        s = BW_BAD_SOCK;
    }
    freeaddrinfo(res);
    return s;
}

static int sock_send_all(bw_sock_t s, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        int n = send(s, (const char *)(buf + sent), (int)(len - sent), 0);
        if (n <= 0) return 0;
#else
        ssize_t n = send(s, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
#endif
        sent += (size_t)n;
    }
    return 1;
}

static int parse_url_parts(const char *url, char *scheme, size_t sc,
                           char *host, size_t hc, int *port,
                           char *path, size_t pc) {
    const char *sep = strstr(url, "://");
    if (!sep) return 0;
    size_t sl = (size_t)(sep - url);
    if (sl >= sc) return 0;
    memcpy(scheme, url, sl);
    scheme[sl] = '\0';
    for (size_t i = 0; i < sl; i++) scheme[i] = (char)tolower((unsigned char)scheme[i]);

    const char *p = sep + 3;
    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : p + strlen(p);
    if (slash) snprintf(path, pc, "%s", slash);
    else snprintf(path, pc, "/");

    if (*p == '[') {
        const char *rb = strchr(p, ']');
        if (!rb || rb > host_end) return 0;
        size_t hl = (size_t)(rb - (p + 1));
        if (hl >= hc) return 0;
        memcpy(host, p + 1, hl);
        host[hl] = '\0';
        if (rb + 1 < host_end && rb[1] == ':') *port = atoi(rb + 2);
        else *port = (strcmp(scheme, "https") == 0 || strcmp(scheme, "wss") == 0) ? 443 : 80;
    } else {
        const char *colon = memchr(p, ':', (size_t)(host_end - p));
        size_t hl = colon ? (size_t)(colon - p) : (size_t)(host_end - p);
        if (hl == 0 || hl >= hc) return 0;
        memcpy(host, p, hl);
        host[hl] = '\0';
        if (colon) *port = atoi(colon + 1);
        else *port = (strcmp(scheme, "https") == 0 || strcmp(scheme, "wss") == 0) ? 443 : 80;
    }
    return (*port > 0 && *port <= 65535);
}

static int decode_chunked_body(const char *in, size_t in_len, BwBuf *out) {
    size_t pos = 0;
    while (pos < in_len) {
        // Parse hex chunk size
        size_t line_end = pos;
        while (line_end + 1 < in_len && !(in[line_end] == '\r' && in[line_end + 1] == '\n')) line_end++;
        if (line_end + 1 >= in_len) return 0;
        size_t chunk_sz = 0;
        int any = 0;
        for (size_t i = pos; i < line_end; i++) {
            char c = in[i];
            if (c == ';') break;
            if (c == ' ' || c == '\t') continue;
            int d = -1;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
            else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
            else return 0;
            chunk_sz = (chunk_sz << 4) | (size_t)d;
            any = 1;
            if (chunk_sz > 65536) return 0;
        }
        if (!any) return 0;
        pos = line_end + 2;
        if (chunk_sz == 0) return 1;
        if (pos + chunk_sz + 2 > in_len) return 0;
        if (out->len + chunk_sz > 65536) return 0;
        bw_buf_append(out, in + pos, chunk_sz);
        pos += chunk_sz + 2;
    }
    return 1;
}

static int str_contains_ci(const char *hay, size_t hlen, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return 0;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t k = 0;
        while (k < nlen && tolower((unsigned char)hay[i + k]) == tolower((unsigned char)needle[k])) k++;
        if (k == nlen) return 1;
    }
    return 0;
}

static int host_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

static int64_t parse_content_length_hdr(const char *hdr, size_t hlen) {
    const char *p = hdr;
    const char *end = hdr + hlen;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        size_t llen = eol ? (size_t)(eol - p) : (size_t)(end - p);
        if (llen >= 15) {
            static const char kCL[] = "content-length:";
            int match = 1;
            for (int i = 0; i < 15; i++) {
                if (tolower((unsigned char)p[i]) != kCL[i]) { match = 0; break; }
            }
            if (match) {
                const char *v = p + 15;
                while (v < p + llen && (*v == ' ' || *v == '\t')) v++;
                int64_t val = 0;
                int any = 0;
                while (v < p + llen && isdigit((unsigned char)*v)) {
                    val = val * 10 + (*v - '0');
                    any = 1;
                    if (val > 1000000) return val;
                    v++;
                }
                if (any) return val;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return -1;
}

static int resolve_http_cdp_url(const char *http_url, char *out_ws, size_t out_cap,
                                int timeout_ms, char *err_buf, size_t err_cap) {
    char scheme[16], host[256], path[512];
    int port = 0;
    if (!parse_url_parts(http_url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path))) {
        snprintf(err_buf, err_cap, "Invalid CDP URL: %s", http_url);
        return 0;
    }
    if (strcmp(scheme, "https") == 0) {
        snprintf(err_buf, err_cap, "TLS https:// cdpUrl is not supported by native driver; use http:// or ws://");
        return 0;
    }
    bw_sock_t s = tcp_connect_host(host, port, timeout_ms);
    if (s == BW_BAD_SOCK) {
        snprintf(err_buf, err_cap, "Failed to connect to CDP endpoint %s:%d", host, port);
        return 0;
    }
    // Preserve custom base path prefix if present
    char ver_path[600];
    size_t plen = strlen(path);
    while (plen > 0 && path[plen - 1] == '/') plen--;
    if (plen == 0) snprintf(ver_path, sizeof(ver_path), "/json/version");
    else snprintf(ver_path, sizeof(ver_path), "%.*s/json/version", (int)plen, path);

    char req[1024];
    int rn = snprintf(req, sizeof(req),
                      "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n",
                      ver_path, host, port);
    if (!sock_send_all(s, (const uint8_t *)req, (size_t)rn)) {
        sock_close(s);
        snprintf(err_buf, err_cap, "Failed sending /json/version request");
        return 0;
    }
    BwBuf resp;
    bw_buf_init(&resp, 4096);
    char chunk[2048];
    int oversized = 0;
    int headers_parsed = 0;
    int is_chunked = 0;
    int64_t content_len = -1;
    size_t body_offset = 0;
    for (;;) {
#ifdef _WIN32
        int n = recv(s, chunk, sizeof(chunk), 0);
#else
        ssize_t n = recv(s, chunk, sizeof(chunk), 0);
#endif
        if (n <= 0) break;
        if (resp.len + (size_t)n > 81920) { oversized = 1; break; }
        bw_buf_append(&resp, chunk, (size_t)n);

        // Stop immediately once HTTP body is complete (Chromium DevTools ignores Connection: close!)
        if (!headers_parsed) {
            char *he = strstr(resp.data, "\r\n\r\n");
            if (he) {
                headers_parsed = 1;
                size_t hl = (size_t)(he - resp.data);
                body_offset = hl + 4;
                is_chunked = (str_contains_ci(resp.data, hl, "transfer-encoding:") &&
                              str_contains_ci(resp.data, hl, "chunked"));
                content_len = parse_content_length_hdr(resp.data, hl);
                if (content_len > 65536) { oversized = 1; break; }
            }
        }
        if (headers_parsed) {
            size_t got_body = resp.len - body_offset;
            if (content_len >= 0 && (int64_t)got_body >= content_len) break;
            if (is_chunked) {
                const char *bp = resp.data + body_offset;
                if ((got_body >= 5 && memcmp(bp + got_body - 5, "0\r\n\r\n", 5) == 0) &&
                    (got_body == 5 || (got_body >= 7 && memcmp(bp + got_body - 7, "\r\n0\r\n\r\n", 7) == 0))) {
                    break;
                }
            }
        }
    }
    sock_close(s);
    if (oversized || resp.len == 0 || !resp.data) {
        bw_buf_free(&resp);
        snprintf(err_buf, err_cap, oversized ? "CDP /json/version response exceeds 64 KiB limit" : "Empty CDP /json/version response");
        return 0;
    }
    char *hdr_end = strstr(resp.data, "\r\n\r\n");
    if (!hdr_end || (strncmp(resp.data, "HTTP/1.1 200", 12) != 0 && strncmp(resp.data, "HTTP/1.0 200", 12) != 0)) {
        bw_buf_free(&resp);
        snprintf(err_buf, err_cap, "CDP /json/version returned non-200 HTTP response");
        return 0;
    }
    size_t hlen = (size_t)(hdr_end - resp.data);
    const char *raw_body = hdr_end + 4;
    size_t raw_blen = resp.len - (size_t)(raw_body - resp.data);

    BwBuf decoded;
    bw_buf_init(&decoded, 1024);
    const char *body = raw_body;
    size_t blen = raw_blen;
    if (str_contains_ci(resp.data, hlen, "transfer-encoding:") && str_contains_ci(resp.data, hlen, "chunked")) {
        if (!decode_chunked_body(raw_body, raw_blen, &decoded)) {
            bw_buf_free(&decoded);
            bw_buf_free(&resp);
            snprintf(err_buf, err_cap, "Invalid chunked CDP /json/version body");
            return 0;
        }
        body = decoded.data;
        blen = decoded.len;
    }
    if (blen > 65536) {
        bw_buf_free(&decoded);
        bw_buf_free(&resp);
        snprintf(err_buf, err_cap, "CDP /json/version body exceeds 64 KiB");
        return 0;
    }

    int ok = 0;
    BwJson *j = bw_json_parse(body, blen);
    if (j) {
        const char *ws = bw_json_str(bw_json_get(j, "webSocketDebuggerUrl"), NULL);
        if (ws && ws[0]) {
            // Authority (SSRF) verification: returned WS URL must match requested host & port!
            char ws_sc[16], ws_host[256], ws_path[512];
            int ws_port = 0;
            if (parse_url_parts(ws, ws_sc, sizeof(ws_sc), ws_host, sizeof(ws_host), &ws_port, ws_path, sizeof(ws_path)) &&
                (strcmp(ws_sc, "ws") == 0 || strcmp(ws_sc, "wss") == 0) &&
                host_eq_ci(ws_host, host) && ws_port == port) {
                snprintf(out_ws, out_cap, "%s", ws);
                ok = 1;
            } else {
                snprintf(err_buf, err_cap, "CDP webSocketDebuggerUrl authority does not match %s:%d", host, port);
            }
        } else {
            snprintf(err_buf, err_cap, "CDP /json/version missing webSocketDebuggerUrl");
        }
        bw_json_free(j);
    } else {
        snprintf(err_buf, err_cap, "Invalid JSON in CDP /json/version response");
    }
    bw_buf_free(&decoded);
    bw_buf_free(&resp);
    return ok;
}

static int verify_ws_upgrade_headers(const char *hdr, size_t hdr_len, const char *expected_accept) {
    if (hdr_len < 12 || strncmp(hdr, "HTTP/1.1 101", 12) != 0) return 0;
    const char *p = strstr(hdr, "\r\n");
    if (!p || (size_t)(p - hdr) >= hdr_len) return 0;
    p += 2;
    const char *end = hdr + hdr_len;
    int got_accept = 0, got_upgrade = 0, got_conn = 0;
    size_t exp_len = strlen(expected_accept);
    while (p < end) {
        const char *nl = strstr(p, "\r\n");
        const char *lend = (nl && nl <= end) ? nl : end;
        if (lend == p) break;
        const char *colon = (const char *)memchr(p, ':', (size_t)(lend - p));
        if (colon) {
            size_t nlen = (size_t)(colon - p);
            const char *v = colon + 1;
            while (v < lend && (*v == ' ' || *v == '\t')) v++;
            const char *vend = lend;
            while (vend > v && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
            size_t vlen = (size_t)(vend - v);
            if (nlen == 20 && str_contains_ci(p, nlen, "sec-websocket-accept")) {
                // Base64 is strictly CASE-SENSITIVE per RFC 6455 §4.1!
                if (vlen == exp_len && memcmp(v, expected_accept, exp_len) == 0) got_accept = 1;
            } else if (nlen == 7 && str_contains_ci(p, nlen, "upgrade")) {
                if (str_contains_ci(v, vlen, "websocket")) got_upgrade = 1;
            } else if (nlen == 10 && str_contains_ci(p, nlen, "connection")) {
                if (str_contains_ci(v, vlen, "upgrade")) got_conn = 1;
            }
        }
        if (!nl || nl >= end) break;
        p = nl + 2;
    }
    return got_accept && got_upgrade && got_conn;
}

static int ws_connect_url(BwCdp *c, const char *ws_url, int timeout_ms, char *err_buf, size_t err_cap) {
    char scheme[16], host[256], path[8192];
    int port = 0;
    if (!parse_url_parts(ws_url, scheme, sizeof(scheme), host, sizeof(host), &port, path, sizeof(path))) {
        snprintf(err_buf, err_cap, "Invalid WebSocket URL: %s", ws_url);
        return 0;
    }
    if (strcmp(scheme, "wss") == 0) {
        snprintf(err_buf, err_cap, "TLS wss:// cdpUrl is not supported by native driver; use ws://");
        return 0;
    }
    bw_sock_t s = tcp_connect_host(host, port, timeout_ms);
    if (s == BW_BAD_SOCK) {
        snprintf(err_buf, err_cap, "Failed to connect to CDP WebSocket %s:%d", host, port);
        return 0;
    }
    uint8_t nonce[16];
    for (int i = 0; i < 16; i++) nonce[i] = (uint8_t)(bw_rand_u32() & 0xff);
    char key_b64[32];
    bw_base64_encode(nonce, 16, key_b64);

    // Compute expected RFC 6455 Sec-WebSocket-Accept
    char acc_in[128];
    snprintf(acc_in, sizeof(acc_in), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key_b64);
    uint8_t sha[20];
    bw_sha1((const uint8_t *)acc_in, strlen(acc_in), sha);
    char expected_accept[40];
    bw_base64_encode(sha, 20, expected_accept);

    BwBuf req;
    bw_buf_init(&req, strlen(path) + 512);
    bw_buf_puts(&req, "GET ");
    bw_buf_puts(&req, path);
    bw_buf_puts(&req, " HTTP/1.1\r\nHost: ");
    bw_buf_puts(&req, host);
    bw_buf_putc(&req, ':');
    bw_buf_put_i64(&req, port);
    bw_buf_puts(&req, "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ");
    bw_buf_puts(&req, key_b64);
    bw_buf_puts(&req, "\r\nSec-WebSocket-Version: 13\r\n\r\n");
    int sent_ok = sock_send_all(s, (const uint8_t *)req.data, req.len);
    bw_buf_free(&req);
    if (!sent_ok) {
        sock_close(s);
        snprintf(err_buf, err_cap, "WebSocket handshake send failed");
        return 0;
    }

    // Read HTTP 101 response header; preserve any trailing WebSocket frame bytes in rx_raw!
    BwBuf hdr;
    bw_buf_init(&hdr, 1024);
    char *end = NULL;
    char tmp[1024];
    double until = bw_now_ms() + (timeout_ms > 0 ? timeout_ms : 10000);
    while (!end && bw_now_ms() < until) {
#ifdef _WIN32
        int n = recv(s, tmp, sizeof(tmp), 0);
#else
        ssize_t n = recv(s, tmp, sizeof(tmp), 0);
#endif
        if (n <= 0) break;
        bw_buf_append(&hdr, tmp, (size_t)n);
        end = strstr(hdr.data, "\r\n\r\n");
        if (hdr.len > 16384) break;
    }
    if (!end || !verify_ws_upgrade_headers(hdr.data, (size_t)(end - hdr.data), expected_accept)) {
        bw_buf_free(&hdr);
        sock_close(s);
        snprintf(err_buf, err_cap, "CDP WebSocket upgrade failed");
        return 0;
    }
    size_t hdr_bytes = (size_t)(end + 4 - hdr.data);
    bw_buf_init(&c->rx_raw, 65536);
    c->rx_off = 0;
    bw_buf_init(&c->rx_msg, 8192);
    bw_buf_init(&c->ws_frag, 65536);
    bw_buf_init(&c->tx_msg, 1024);
    if (hdr.len > hdr_bytes) {
        bw_buf_append(&c->rx_raw, hdr.data + hdr_bytes, hdr.len - hdr_bytes);
    }
    bw_buf_free(&hdr);

    // Clear blocking timeouts; we use select/poll for clean per-call timeouts.
#ifdef _WIN32
    DWORD zero = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&zero, sizeof(zero));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&zero, sizeof(zero));
#else
    struct timeval tv = {0, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
    c->transport = BW_CDP_WS;
    c->sock = s;
    c->connected = 1;
    c->disconnected = 0;
    return 1;
}

static int ws_append_masked_frame(BwBuf *dst, uint8_t opcode, const uint8_t *payload, size_t len) {
    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[hlen++] = (uint8_t)(0x80 | (opcode & 0x0f));
    if (len <= 125) {
        hdr[hlen++] = (uint8_t)(0x80 | len);
    } else if (len <= 65535) {
        hdr[hlen++] = 0x80 | 126;
        hdr[hlen++] = (uint8_t)((len >> 8) & 0xff);
        hdr[hlen++] = (uint8_t)(len & 0xff);
    } else {
        hdr[hlen++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) hdr[hlen++] = (uint8_t)(((uint64_t)len >> (i * 8)) & 0xff);
    }
    uint32_t m = bw_rand_u32();
    uint8_t mask[4] = { (uint8_t)(m), (uint8_t)(m >> 8), (uint8_t)(m >> 16), (uint8_t)(m >> 24) };
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;

    if (!bw_buf_reserve(dst, hlen + len)) return 0;
    memcpy(dst->data + dst->len, hdr, hlen);
    uint8_t *out = (uint8_t *)(dst->data + dst->len + hlen);
    // 64-bit word XOR masking (8x faster than byte loop)
    uint64_t m64 = 0;
    memcpy(&m64, mask, 4);
    memcpy(((uint8_t *)&m64) + 4, mask, 4);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t v;
        memcpy(&v, payload + i, 8);
        v ^= m64;
        memcpy(out + i, &v, 8);
    }
    for (; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
    dst->len += hlen + len;
    dst->data[dst->len] = '\0';
    return 1;
}

static int ws_send_frame(BwCdp *c, uint8_t opcode, const uint8_t *payload, size_t len) {
    if (!c->tx_batch.data) {
        bw_buf_init(&c->tx_batch, 4096);
        if (!c->tx_batch.data) return 0;
    }
    if (c->batch_depth > 0 && opcode == 1) {
        return ws_append_masked_frame(&c->tx_batch, opcode, payload, len);
    }
    size_t prev_len = c->tx_batch.len;
    if (!ws_append_masked_frame(&c->tx_batch, opcode, payload, len)) {
        c->tx_batch.len = prev_len;
        if (c->tx_batch.data) c->tx_batch.data[prev_len] = '\0';
        return 0;
    }
    int ok = sock_send_all(c->sock, (const uint8_t *)(c->tx_batch.data + prev_len), c->tx_batch.len - prev_len);
    c->tx_batch.len = prev_len;
    c->tx_batch.data[prev_len] = '\0';
    return ok;
}

void bw_cdp_batch_begin(BwCdp *c) {
    if (!c) return;
    if (!c->tx_batch.data) bw_buf_init(&c->tx_batch, 4096);
    c->batch_depth++;
}

void bw_cdp_batch_abort(BwCdp *c) {
    if (!c) return;
    if (c->batch_depth > 0) c->batch_depth--;
    if (c->batch_depth == 0) bw_buf_reset(&c->tx_batch);
}

int bw_cdp_batch_flush(BwCdp *c, char *err_buf, size_t err_cap) {
    if (!c) return 0;
    if (c->batch_depth > 0) c->batch_depth--;
    if (c->batch_depth > 0 || c->tx_batch.len == 0) return 1;
    int ok = 1;
    if (c->transport == BW_CDP_WS) {
        ok = sock_send_all(c->sock, (const uint8_t *)c->tx_batch.data, c->tx_batch.len);
    }
#ifndef _WIN32
    else if (c->transport == BW_CDP_PIPE) {
        size_t sent = 0;
        while (sent < c->tx_batch.len) {
            ssize_t w = write(c->pipe_wfd, c->tx_batch.data + sent, c->tx_batch.len - sent);
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = 0;
                break;
            }
            if (w == 0) { ok = 0; break; }
            sent += (size_t)w;
        }
    }
#endif
    bw_buf_reset(&c->tx_batch);
    if (!ok) {
        c->disconnected = 1;
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "CDP batch send failed");
    }
    return ok;
}

// ============================================================================
// Incoming CDP Message Dispatch
// ============================================================================

static void handle_cdp_json_msg(BwCdp *c, const char *msg, size_t len) {
    BwJson *j = bw_json_parse(msg, len);
    if (!j) return;
    const BwJson *idv = bw_json_get(j, "id");
    if (idv && idv->type == BW_J_NUM) {
        int64_t id = bw_json_i64(idv, -1);
        for (size_t i = 0; i < c->pending_len; i++) {
            if (c->pending[i].id == id) {
                if (c->pending[i].done) {
                    bw_json_free(j);
                    return;
                }
                const BwJson *err = bw_json_get(j, "error");
                if (err && err->type == BW_J_OBJ) {
                    const char *em = bw_json_str(bw_json_get(err, "message"), "CDP protocol error");
                    c->pending[i].error_msg = _strdup(em);
                } else {
                    // Steal ownership of `result` (and its backing slab arena) from `j`
                    if (j->type == BW_J_OBJ) {
                        for (size_t k = 0; k < j->u.obj.len; k++) {
                            if (strcmp(j->u.obj.pairs[k].key, "result") == 0 && j->u.obj.pairs[k].val) {
                                BwJson *res = j->u.obj.pairs[k].val;
                                res->arena = j->arena;
                                j->arena = NULL;
                                c->pending[i].result = res;
                                j->u.obj.pairs[k].val = NULL;
                                break;
                            }
                        }
                    }
                    if (!c->pending[i].result) {
                        // Empty object fallback
                        c->pending[i].result = bw_json_parse("{}", 2);
                    }
                }
                c->pending[i].done = 1;
                bw_json_free(j);
                return;
            }
        }
        bw_json_free(j);
        return;
    }
    const char *method = bw_json_str(bw_json_get(j, "method"), NULL);
    if (method && c->on_event) {
        const char *sid = bw_json_str(bw_json_get(j, "sessionId"), NULL);
        const BwJson *params = bw_json_get(j, "params");
        c->on_event(c->event_ud, sid, method, params);
    }
    bw_json_free(j);
}

#define BW_WS_MAX_FRAME_BYTES (64ULL * 1024ULL * 1024ULL)

static void compact_rx_raw(BwCdp *c) {
    if (c->rx_off == 0) return;
    if (c->rx_off >= c->rx_raw.len) {
        c->rx_raw.len = 0;
        c->rx_off = 0;
        if (c->rx_raw.data) c->rx_raw.data[0] = '\0';
        return;
    }
    size_t rem = c->rx_raw.len - c->rx_off;
    memmove(c->rx_raw.data, c->rx_raw.data + c->rx_off, rem);
    c->rx_raw.len = rem;
    c->rx_raw.data[rem] = '\0';
    c->rx_off = 0;
}

static void shrink_rx_msg_if_large(BwCdp *c) {
    if (c->rx_msg.cap > (1u << 20)) {
        bw_buf_free(&c->rx_msg);
        bw_buf_init(&c->rx_msg, 8192);
    }
}

static int drain_ws_frames(BwCdp *c) {
    int processed = 0;
    while (!c->disconnected && c->rx_off <= c->rx_raw.len && (c->rx_raw.len - c->rx_off) >= 2) {
        size_t avail = c->rx_raw.len - c->rx_off;
        const uint8_t *b = (const uint8_t *)(c->rx_raw.data + c->rx_off);
        int fin = (b[0] & 0x80) != 0;
        int opcode = b[0] & 0x0f;
        int masked = (b[1] & 0x80) != 0;
        uint64_t plen = b[1] & 0x7f;
        size_t pos = 2;
        if (plen == 126) {
            if (avail < 4) break;
            plen = ((uint64_t)b[2] << 8) | b[3];
            pos = 4;
        } else if (plen == 127) {
            if (avail < 10) break;
            // RFC 6455: most significant bit MUST be 0
            if (b[2] & 0x80) { compact_rx_raw(c); shrink_rx_msg_if_large(c); c->disconnected = 1; return -1; }
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | b[2 + i];
            pos = 10;
        }
        if (masked) pos += 4;
        if (plen > BW_WS_MAX_FRAME_BYTES) { compact_rx_raw(c); shrink_rx_msg_if_large(c); c->disconnected = 1; return -1; }
        if (avail < pos || (uint64_t)(avail - pos) < plen) break;

        if (!c->rx_msg.data) bw_buf_init(&c->rx_msg, plen > 8192 ? (size_t)plen + 1 : 8192);
        else bw_buf_reset(&c->rx_msg);
        if (!c->rx_msg.data || (plen > 0 && !bw_buf_append(&c->rx_msg, (const char *)(b + pos), (size_t)plen))) {
            compact_rx_raw(c);
            shrink_rx_msg_if_large(c);
            c->disconnected = 1;
            return -1;
        }
        if (masked && plen > 0) {
            const uint8_t *mk = b + pos - 4;
            uint8_t *dst = (uint8_t *)c->rx_msg.data;
            for (size_t i = 0; i < (size_t)plen; i++) dst[i] ^= mk[i & 3];
        }
        c->rx_off += pos + (size_t)plen;

        if (opcode == 8) { // Close
            compact_rx_raw(c);
            shrink_rx_msg_if_large(c);
            c->disconnected = 1;
            return -1;
        } else if (opcode == 9) { // Ping -> Pong
            if (!ws_send_frame(c, 10, (const uint8_t *)c->rx_msg.data, (size_t)plen)) {
                compact_rx_raw(c);
                shrink_rx_msg_if_large(c);
                c->disconnected = 1;
                return -1;
            }
        } else if (opcode == 10) { // Pong
            // ignore
        } else if (opcode == 1 || opcode == 2) { // Text / Binary
            if (fin && c->ws_frag.len == 0) {
                handle_cdp_json_msg(c, c->rx_msg.data, (size_t)plen);
                processed++;
            } else {
                bw_buf_reset(&c->ws_frag);
                c->ws_frag_op = opcode;
                if (plen > 0 && !bw_buf_append(&c->ws_frag, c->rx_msg.data, (size_t)plen)) {
                    compact_rx_raw(c);
                    shrink_rx_msg_if_large(c);
                    c->disconnected = 1;
                    return -1;
                }
                if (fin) {
                    handle_cdp_json_msg(c, c->ws_frag.data, c->ws_frag.len);
                    bw_buf_reset(&c->ws_frag);
                    processed++;
                }
            }
        } else if (opcode == 0) { // Continuation
            if ((uint64_t)c->ws_frag.len + plen > BW_WS_MAX_FRAME_BYTES ||
                (plen > 0 && !bw_buf_append(&c->ws_frag, c->rx_msg.data, (size_t)plen))) {
                compact_rx_raw(c);
                shrink_rx_msg_if_large(c);
                c->disconnected = 1;
                return -1;
            }
            if (fin) {
                handle_cdp_json_msg(c, c->ws_frag.data, c->ws_frag.len);
                bw_buf_reset(&c->ws_frag);
                processed++;
            }
        }
    }
    compact_rx_raw(c);
    shrink_rx_msg_if_large(c);
    return processed;
}

#ifndef _WIN32
static int drain_pipe_msgs(BwCdp *c) {
    int processed = 0;
    while (!c->disconnected && c->rx_off < c->rx_raw.len) {
        size_t avail = c->rx_raw.len - c->rx_off;
        const char *base = c->rx_raw.data + c->rx_off;
        const char *nul = (const char *)memchr(base, '\0', avail);
        if (!nul) break;
        size_t mlen = (size_t)(nul - base);
        if (mlen > 0) {
            if (!c->rx_msg.data) bw_buf_init(&c->rx_msg, mlen > 8192 ? mlen + 1 : 8192);
            else bw_buf_reset(&c->rx_msg);
            if (!c->rx_msg.data || !bw_buf_append(&c->rx_msg, base, mlen)) {
                compact_rx_raw(c);
                shrink_rx_msg_if_large(c);
                c->disconnected = 1;
                return -1;
            }
            c->rx_off += mlen + 1;
            handle_cdp_json_msg(c, c->rx_msg.data, mlen);
            processed++;
        } else {
            c->rx_off += 1;
        }
    }
    compact_rx_raw(c);
    shrink_rx_msg_if_large(c);
    return processed;
}
#endif

int bw_cdp_poll(BwCdp *c, int timeout_ms) {
    if (!c || !c->connected || c->disconnected) return -1;
    if (c->transport == BW_CDP_WS) {
        int pre = drain_ws_frames(c);
        if (pre != 0) return pre;

#ifdef _WIN32
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(c->sock, &rfds);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int sel = select(0, &rfds, NULL, NULL, timeout_ms >= 0 ? &tv : NULL);
#else
        struct pollfd pfd;
        pfd.fd = c->sock;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int sel = poll(&pfd, 1, timeout_ms);
#endif
        if (sel < 0) {
#ifndef _WIN32
            if (errno == EINTR) return 0;
#endif
            c->disconnected = 1;
            return -1;
        }
        if (sel == 0) return 0;

        char tmp[65536];
#ifdef _WIN32
        int n = recv(c->sock, tmp, sizeof(tmp), 0);
#else
        ssize_t n = recv(c->sock, tmp, sizeof(tmp), 0);
#endif
        if (n <= 0) {
            c->disconnected = 1;
            return -1;
        }
        if (!bw_buf_append(&c->rx_raw, tmp, (size_t)n)) {
            c->disconnected = 1;
            return -1;
        }
        int p = drain_ws_frames(c);
        return (p < 0) ? -1 : 1;
    }
#ifndef _WIN32
    if (c->transport == BW_CDP_PIPE) {
        int pre = drain_pipe_msgs(c);
        if (pre != 0) return pre;

        struct pollfd pfd;
        pfd.fd = c->pipe_rfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int sel = poll(&pfd, 1, timeout_ms);
        if (sel < 0) {
            if (errno == EINTR) return 0;
            c->disconnected = 1;
            return -1;
        }
        if (sel == 0) return 0;
        if (pfd.revents & (POLLERR | POLLNVAL)) { c->disconnected = 1; return -1; }
        char tmp[65536];
        ssize_t n = read(c->pipe_rfd, tmp, sizeof(tmp));
        if (n <= 0) {
            c->disconnected = 1;
            return -1;
        }
        if (!bw_buf_append(&c->rx_raw, tmp, (size_t)n)) {
            c->disconnected = 1;
            return -1;
        }
        int p = drain_pipe_msgs(c);
        return (p < 0) ? -1 : 1;
    }
#endif
    return -1;
}

// ============================================================================
// Browser Launch (Windows Job Object + WS; Linux Pipe or WS)
// ============================================================================

static int env_truthy(const char *name) {
    const char *v = getenv(name);
    return (v && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0));
}

// Matches launcher.js sensitiveEnv regex:
// /(?:^|_)(?:KEY|TOKEN|SECRET|PASSWORD|PASSWD|CREDENTIALS?|AUTH|PRIVATE|COOKIE|SESSION_ID)(?:$|_)|^(?:AWS_|OPENAI_|ANTHROPIC_|GEMINI_|GITHUB_|PYPI_|DATABASE_URL$)/i
static int is_sensitive_env_name(const char *name, size_t len) {
    char up[256];
    if (len == 0) return 0;
    size_t cl = len < sizeof(up) - 1 ? len : sizeof(up) - 1;
    for (size_t i = 0; i < cl; i++) up[i] = (char)toupper((unsigned char)name[i]);
    up[cl] = '\0';

    if (strncmp(up, "AWS_", 4) == 0 || strncmp(up, "OPENAI_", 7) == 0 ||
        strncmp(up, "ANTHROPIC_", 10) == 0 || strncmp(up, "GEMINI_", 7) == 0 ||
        strncmp(up, "GITHUB_", 7) == 0 || strncmp(up, "PYPI_", 5) == 0 ||
        strcmp(up, "DATABASE_URL") == 0) {
        return 1;
    }

    static const char *const kTokens[] = {
        "KEY", "TOKEN", "SECRET", "PASSWORD", "PASSWD",
        "CREDENTIAL", "CREDENTIALS", "AUTH", "PRIVATE", "COOKIE", "SESSION_ID"
    };
    for (size_t t = 0; t < sizeof(kTokens) / sizeof(kTokens[0]); t++) {
        const char *tok = kTokens[t];
        size_t tl = strlen(tok);
        const char *p = up;
        while ((p = strstr(p, tok)) != NULL) {
            int left_ok = (p == up || p[-1] == '_');
            int right_ok = (p[tl] == '\0' || p[tl] == '_');
            if (left_ok && right_ok) return 1;
            p += 1;
        }
    }
    return 0;
}

static const char *const kChromiumDisableFeatures =
    "--disable-features=AvoidUnnecessaryBeforeUnloadCheckSync,DestroyProfileOnBrowserClose,"
    "HttpsUpgrades,HttpsFirstBalancedModeAutoEnable,LensOverlay,MediaRouter,PaintHolding,"
    "SuppressFullscreenFromUnfocusedView,ThirdPartyStoragePartitioning,"
    "AvoidCorsURLLoaderRestartOnRedirect,OptimizationHints,NetworkTimeServiceQuerying,"
    "AimEnabled,PreconnectToSearch,TcpPortRandomizationWin,msForceBrowserSignIn,"
    "msEdgeUpdateLaunchServicesPreferredVersion,WebUIOmniboxPopup,WebUIOmniboxAimPopup,"
    "Translate,BackForwardCache,AcceptCHFrame";

#ifdef _WIN32
static char *build_sanitized_win_env(void) {
    LPCH raw = GetEnvironmentStringsA();
    if (!raw) return NULL;
    BwBuf out;
    bw_buf_init(&out, 4096);
    const char *p = raw;
    while (*p) {
        size_t elen = strlen(p);
        const char *eq = strchr(p, '=');
        int drop = 0;
        if (eq && eq > p) {
            drop = is_sensitive_env_name(p, (size_t)(eq - p));
        }
        if (!drop) {
            bw_buf_append(&out, p, elen + 1);
        }
        p += elen + 1;
    }
    FreeEnvironmentStringsA(raw);
    bw_buf_putc(&out, '\0');
    return out.data; // caller frees
}

static void append_win_arg(BwBuf *cmd, const char *arg) {
    if (cmd->len > 0) bw_buf_putc(cmd, ' ');
    int need_q = (arg[0] == '\0' || strchr(arg, ' ') || strchr(arg, '\t') || strchr(arg, '"'));
    if (!need_q) { bw_buf_puts(cmd, arg); return; }
    bw_buf_putc(cmd, '"');
    size_t bs = 0;
    for (const char *p = arg; *p; p++) {
        if (*p == '\\') {
            bs++;
        } else if (*p == '"') {
            for (size_t k = 0; k < bs * 2 + 1; k++) bw_buf_putc(cmd, '\\');
            bw_buf_putc(cmd, '"');
            bs = 0;
        } else {
            for (size_t k = 0; k < bs; k++) bw_buf_putc(cmd, '\\');
            bs = 0;
            bw_buf_putc(cmd, *p);
        }
    }
    for (size_t k = 0; k < bs * 2; k++) bw_buf_putc(cmd, '\\');
    bw_buf_putc(cmd, '"');
}
#else
static char **build_sanitized_posix_env(void) {
    size_t count = 0;
    if (environ) {
        while (environ[count]) count++;
    }
    char **out = (char **)malloc((count + 1) * sizeof(char *));
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < count; i++) {
        const char *entry = environ[i];
        const char *eq = strchr(entry, '=');
        if (eq && eq > entry && is_sensitive_env_name(entry, (size_t)(eq - entry))) continue;
        out[o++] = (char *)entry;
    }
    out[o] = NULL;
    return out;
}
#endif

static int launch_local_browser(BwCdp *c, const char *exe, int is_blood,
                                int headless, int low_memory,
                                const char *profile_root, const char *persistent_profile,
                                const char *initial_url,
                                int host_only_ws, char *out_ws_url, size_t ws_cap,
                                int timeout_ms, char *err_buf, size_t err_cap) {
    c->is_blood = is_blood;
    char rnd[17];
    bw_random_hex(rnd, 8);
#ifdef _WIN32
    if (persistent_profile && persistent_profile[0]) {
        if (!bw_resolve_persistent_profile(persistent_profile, c->profile_dir, sizeof(c->profile_dir), err_buf, err_cap)) {
            return 0;
        }
        c->owns_profile = 0;
    } else {
        char base[1024];
        if (profile_root && profile_root[0]) {
            snprintf(base, sizeof(base), "%s\\chromium-%lu-%s", profile_root, (unsigned long)GetCurrentProcessId(), rnd);
        } else {
            char td[512];
            DWORD tn = GetTempPathA((DWORD)sizeof(td), td);
            while (tn > 0 && (td[tn - 1] == '\\' || td[tn - 1] == '/')) td[--tn] = '\0';
            snprintf(base, sizeof(base), "%s\\bloodwright-%lu-%s", td, (unsigned long)GetCurrentProcessId(), rnd);
        }
        snprintf(c->profile_dir, sizeof(c->profile_dir), "%s\\profile", base);
        bw_mkdir_p(c->profile_dir);
        c->owns_profile = 1;
    }

    // Delete any stale DevToolsActivePort from a previous persistent-profile run before launching!
    {
        char stale_dap[4200];
        snprintf(stale_dap, sizeof(stale_dap), "%s\\DevToolsActivePort", c->profile_dir);
        DeleteFileA(stale_dap);
    }

    // Build argv with full Playwright Chromium automation & headless parity switches
    const char *args[96];
    int argc = 0;
    char ud_arg[4200];
    snprintf(ud_arg, sizeof(ud_arg), "--user-data-dir=%s", c->profile_dir);
    args[argc++] = exe;
    if (is_blood) {
        if (headless) args[argc++] = "--headless";
        args[argc++] = "--remote-debugging-address=127.0.0.1";
        args[argc++] = "--remote-debugging-port=0";
        args[argc++] = ud_arg;
        if (env_truthy("BLOODWRIGHT_NO_SANDBOX")) args[argc++] = "--no-sandbox";
        args[argc++] = "--no-startup-window";
    } else {
        int is_hs = path_is_headless_shell(exe);
        if (headless) args[argc++] = is_hs ? "--headless" : "--headless=new";
        args[argc++] = "--remote-debugging-address=127.0.0.1";
        args[argc++] = "--remote-debugging-port=0";
        args[argc++] = ud_arg;
        args[argc++] = "--no-first-run";
        args[argc++] = "--no-default-browser-check";
        args[argc++] = "--disable-background-timer-throttling";
        args[argc++] = "--disable-backgrounding-occluded-windows";
        args[argc++] = "--disable-renderer-backgrounding";
        args[argc++] = "--disable-ipc-flooding-protection";
        args[argc++] = "--disable-hang-monitor";
        args[argc++] = "--disable-breakpad";
        args[argc++] = "--disable-default-apps";
        args[argc++] = "--disable-extensions";
        args[argc++] = "--disable-popup-blocking";
        args[argc++] = "--disable-prompt-on-repost";
        args[argc++] = "--disable-search-engine-choice-screen";
        args[argc++] = "--disable-infobars";
        args[argc++] = "--allow-pre-commit-input";
        args[argc++] = "--force-color-profile=srgb";
        args[argc++] = "--metrics-recording-only";
        args[argc++] = "--password-store=basic";
        args[argc++] = "--use-mock-keychain";
        args[argc++] = "--no-service-autorun";
        args[argc++] = "--mute-audio";
        args[argc++] = "--no-pings";
        args[argc++] = "--disable-crash-reporter";
        args[argc++] = "--disable-domain-reliability";
        args[argc++] = kChromiumDisableFeatures;
        args[argc++] = "--window-size=1280,720";
        if (headless) {
            args[argc++] = "--disable-gpu";
            args[argc++] = "--disable-renderer-accessibility";
            args[argc++] = "--hide-scrollbars";
            args[argc++] = "--blink-settings=primaryHoverType=2,availableHoverTypes=2,primaryPointerType=4,availablePointerTypes=4";
        }
        if (low_memory) {
            args[argc++] = "--disable-background-networking";
            args[argc++] = "--disable-component-update";
            args[argc++] = "--disable-sync";
            args[argc++] = "--disable-component-extensions-with-background-pages";
            args[argc++] = "--disable-field-trial-config";
            args[argc++] = "--disable-back-forward-cache";
            args[argc++] = is_hs
                ? "--enable-features=SkipListAccountsWithoutGaiaCookies,NetworkServiceInProcess2"
                : "--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies,NetworkServiceInProcess2";
        } else {
            args[argc++] = is_hs
                ? "--enable-features=SkipListAccountsWithoutGaiaCookies"
                : "--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies";
        }
        if (env_truthy("BLOODWRIGHT_NO_SANDBOX")) args[argc++] = "--no-sandbox";
        args[argc++] = "--no-startup-window";
    }

    BwBuf cmd;
    bw_buf_init(&cmd, 2048);
    for (int i = 0; i < argc; i++) append_win_arg(&cmd, args[i]);

    // Serialize inheritable pipe creation + CreateProcessA across concurrent MCP workers!
    // Use an OVERLAPPED named pipe for stderr so we wake in <0.05ms on DevTools URL (zero 15.6ms polling!).
    InitOnceExecuteOnce(&g_launch_cs_once, init_launch_cs, NULL, NULL);
    EnterCriticalSection(&g_win_launch_cs);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    char pipe_name[128];
    char pipe_rnd[17];
    bw_random_hex(pipe_rnd, 8);
    snprintf(pipe_name, sizeof(pipe_name), "\\\\.\\pipe\\bw-err-%lu-%s", (unsigned long)GetCurrentProcessId(), pipe_rnd);
    HANDLE r_err = CreateNamedPipeA(
        pipe_name,
        PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 0, 16384, 0, NULL);
    HANDLE w_err = (r_err != INVALID_HANDLE_VALUE)
        ? CreateFileA(pipe_name, GENERIC_WRITE, 0, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL)
        : INVALID_HANDLE_VALUE;
    if (r_err == INVALID_HANDLE_VALUE || w_err == INVALID_HANDLE_VALUE) {
        if (r_err != INVALID_HANDLE_VALUE) CloseHandle(r_err);
        if (w_err != INVALID_HANDLE_VALUE) CloseHandle(w_err);
        LeaveCriticalSection(&g_win_launch_cs);
        bw_buf_free(&cmd);
        snprintf(err_buf, err_cap, "CreateNamedPipe failed");
        bw_cdp_close(c);
        return 0;
    }
    HANDLE h_nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = h_nul;
    si.hStdOutput = h_nul;
    si.hStdError = w_err;

    char *clean_env = build_sanitized_win_env();
    BOOL ok = CreateProcessA(NULL, cmd.data, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             clean_env, NULL, &si, &pi);
    DWORD launch_err = ok ? 0 : GetLastError();
    CloseHandle(w_err);
    if (h_nul != INVALID_HANDLE_VALUE) CloseHandle(h_nul);
    LeaveCriticalSection(&g_win_launch_cs);

    free(clean_env);
    bw_buf_free(&cmd);

    if (!ok) {
        CloseHandle(r_err);
        snprintf(err_buf, err_cap, "Failed to launch browser: %s (err=%lu)", exe, (unsigned long)launch_err);
        bw_cdp_close(c);
        return 0;
    }

    // Bind child to a Kill-On-Close Job Object + I/O Completion Port so ALL helpers exit cleanly!
    HANDLE job = CreateJobObjectA(NULL, NULL);
    HANDLE iocp = NULL;
    int job_assigned = 0;
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
        memset(&jeli, 0, sizeof(jeli));
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
            iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
            if (iocp) {
                JOBOBJECT_ASSOCIATE_COMPLETION_PORT jacp;
                jacp.CompletionKey = job;
                jacp.CompletionPort = iocp;
                if (!SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &jacp, sizeof(jacp))) {
                    CloseHandle(iocp);
                    iocp = NULL;
                }
            }
            if (AssignProcessToJobObject(job, pi.hProcess)) {
                job_assigned = 1;
            }
        }
        if (!job_assigned) {
            if (iocp) { CloseHandle(iocp); iocp = NULL; }
            CloseHandle(job);
            job = NULL;
        }
    }
    {
        FILETIME ft_exit, ft_kern, ft_user;
        if (GetProcessTimes(pi.hProcess, &c->proc_create_time, &ft_exit, &ft_kern, &ft_user)) {
            c->has_create_time = 1;
        }
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    c->owns_process = 1;
    c->proc_handle = pi.hProcess;
    c->job_handle = job;
    c->iocp_handle = iocp;
    c->job_assigned = job_assigned;
    c->pid = pi.dwProcessId;

    // Event-driven OVERLAPPED read of stderr "DevTools listening on ws://..." (zero polling latency!)
    char ws_url[8192] = {0};
    BwBuf errlog;
    bw_buf_init(&errlog, 4096);
    double until = bw_now_ms() + (timeout_ms > 0 ? timeout_ms : 15000);
    char dap_path[4200];
    snprintf(dap_path, sizeof(dap_path), "%s\\DevToolsActivePort", c->profile_dir);

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev) {
        CloseHandle(r_err);
        bw_buf_free(&errlog);
        snprintf(err_buf, err_cap, "CreateEvent failed");
        bw_cdp_close(c);
        return 0;
    }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = ev;
    char buf[2048];
    int io_pending = 0;

    while (!ws_url[0] && bw_now_ms() < until) {
        DWORD got = 0;
        if (!io_pending) {
            ResetEvent(ev);
            memset(&ov, 0, sizeof(ov));
            ov.hEvent = ev;
            if (ReadFile(r_err, buf, (DWORD)sizeof(buf), &got, &ov)) {
                if (got > 0) {
                    if (bw_buf_append(&errlog, buf, got) && errlog.data) {
                        const char *hit = strstr(errlog.data, "DevTools listening on ");
                        if (hit) {
                            hit += 22;
                            const char *nl = strpbrk(hit, "\r\n");
                            if (nl) {
                                size_t wl = (size_t)(nl - hit);
                                if (wl > 0 && wl < sizeof(ws_url)) {
                                    memcpy(ws_url, hit, wl);
                                    ws_url[wl] = '\0';
                                    break;
                                }
                            }
                        }
                    }
                    continue;
                }
                bw_sleep_ms(10);
                continue;
            } else {
                DWORD gle = GetLastError();
                if (gle == ERROR_IO_PENDING) {
                    io_pending = 1;
                } else {
                    // Pipe broken/EOF -> check DevToolsActivePort or process exit
                    FILE *f = fopen(dap_path, "rb");
                    if (f) {
                        char dbuf[512] = {0};
                        size_t dn = fread(dbuf, 1, sizeof(dbuf) - 1, f);
                        fclose(f);
                        if (dn > 0) {
                            char *nl = strchr(dbuf, '\n');
                            if (nl) {
                                *nl = '\0';
                                int port = atoi(dbuf);
                                char *pathp = nl + 1;
                                char *nl2 = strpbrk(pathp, "\r\n");
                                if (nl2) *nl2 = '\0';
                                if (port > 0 && pathp[0] == '/') {
                                    snprintf(ws_url, sizeof(ws_url), "ws://127.0.0.1:%d%s", port, pathp);
                                    break;
                                }
                            }
                        }
                    }
                    if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
                        snprintf(err_buf, err_cap, "Browser exited before DevTools became ready");
                        break;
                    }
                    bw_sleep_ms(10);
                    continue;
                }
            }
        }

        double rem = until - bw_now_ms();
        if (rem <= 0.0) break;
        if (c->cancel_cb && c->cancel_cb(c->cancel_ud)) {
            snprintf(err_buf, err_cap, "Operation cancelled");
            break;
        }
        DWORD slice = (rem > 50.0) ? 50 : (DWORD)rem;
        HANDLE wh[2] = { ev, pi.hProcess };
        DWORD wr = WaitForMultipleObjects(2, wh, FALSE, slice);
        if (wr == WAIT_OBJECT_0) {
            io_pending = 0;
            if (GetOverlappedResult(r_err, &ov, &got, FALSE) && got > 0) {
                if (bw_buf_append(&errlog, buf, got) && errlog.data) {
                    const char *hit = strstr(errlog.data, "DevTools listening on ");
                    if (hit) {
                        hit += 22;
                        const char *nl = strpbrk(hit, "\r\n");
                        if (nl) {
                            size_t wl = (size_t)(nl - hit);
                            if (wl > 0 && wl < sizeof(ws_url)) {
                                memcpy(ws_url, hit, wl);
                                ws_url[wl] = '\0';
                                break;
                            }
                        }
                    }
                }
            }
        } else if (wr == WAIT_OBJECT_0 + 1) {
            snprintf(err_buf, err_cap, "Browser exited before DevTools became ready");
            break;
        } else {
            // 50ms timeout fallback: check DevToolsActivePort file
            FILE *f = fopen(dap_path, "rb");
            if (f) {
                char dbuf[512] = {0};
                size_t dn = fread(dbuf, 1, sizeof(dbuf) - 1, f);
                fclose(f);
                if (dn > 0) {
                    char *nl = strchr(dbuf, '\n');
                    if (nl) {
                        *nl = '\0';
                        int port = atoi(dbuf);
                        char *pathp = nl + 1;
                        char *nl2 = strpbrk(pathp, "\r\n");
                        if (nl2) *nl2 = '\0';
                        if (port > 0 && pathp[0] == '/') {
                            snprintf(ws_url, sizeof(ws_url), "ws://127.0.0.1:%d%s", port, pathp);
                            break;
                        }
                    }
                }
            }
        }
    }
    if (io_pending) {
        CancelIoEx(r_err, &ov);
        DWORD dummy_got = 0;
        GetOverlappedResult(r_err, &ov, &dummy_got, TRUE);
    }
    if (ev) CloseHandle(ev);
    CloseHandle(r_err);
    bw_buf_free(&errlog);

    if (!ws_url[0]) {
        if (!err_buf[0]) snprintf(err_buf, err_cap, "Timed out waiting for browser DevTools URL");
        bw_cdp_close(c);
        return 0;
    }
    if (host_only_ws) {
        if (out_ws_url && ws_cap > 0) snprintf(out_ws_url, ws_cap, "%s", ws_url);
        c->connected = 0;
        c->disconnected = 0;
        return 1;
    }
    int rem = (int)(until - bw_now_ms());
    if (rem < 2000) rem = 2000;
    if (!ws_connect_url(c, ws_url, rem, err_buf, err_cap)) {
        bw_cdp_close(c);
        return 0;
    }
    return 1;
#else
    // Linux: use --remote-debugging-pipe (fd 3/4) for dedicated Chromium sessions; when
    // host_only_ws=1, bind loopback --remote-debugging-port=0 only so multiple concurrent
    // sessions can attach over WS without dual-transport conflicts.
    if (persistent_profile && persistent_profile[0]) {
        if (!bw_resolve_persistent_profile(persistent_profile, c->profile_dir, sizeof(c->profile_dir), err_buf, err_cap)) {
            return 0;
        }
        c->owns_profile = 0;
    } else {
        char base[3800];
        if (profile_root && profile_root[0]) {
            snprintf(base, sizeof(base), "%s/chromium-%d-%s", profile_root, (int)getpid(), rnd);
        } else {
            const char *td = getenv("TMPDIR");
            if (!td || !td[0]) td = "/tmp";
            snprintf(base, sizeof(base), "%s/bloodwright-%d-%s", td, (int)getpid(), rnd);
        }
        snprintf(c->profile_dir, sizeof(c->profile_dir), "%s/profile", base);
        bw_mkdir_p(c->profile_dir);
        c->owns_profile = 1;
    }

    int use_pipe = !host_only_ws;
    int need_stderr_ws = host_only_ws;
    int p_to_browser[2] = {-1, -1};
    int p_from_browser[2] = {-1, -1};
    int p_err[2] = {-1, -1};

    if (use_pipe) {
        if (pipe2(p_to_browser, O_CLOEXEC) != 0 || pipe2(p_from_browser, O_CLOEXEC) != 0) {
            if (p_to_browser[0] >= 0) { close(p_to_browser[0]); close(p_to_browser[1]); }
            if (p_from_browser[0] >= 0) { close(p_from_browser[0]); close(p_from_browser[1]); }
            snprintf(err_buf, err_cap, "pipe2() failed");
            bw_cdp_close(c);
            return 0;
        }
    }
    if (need_stderr_ws) {
        if (pipe2(p_err, O_CLOEXEC) != 0) {
            if (p_to_browser[0] >= 0) { close(p_to_browser[0]); close(p_to_browser[1]); }
            if (p_from_browser[0] >= 0) { close(p_from_browser[0]); close(p_from_browser[1]); }
            snprintf(err_buf, err_cap, "pipe2() failed");
            bw_cdp_close(c);
            return 0;
        }
    }

    {
        char stale_dap[4200];
        snprintf(stale_dap, sizeof(stale_dap), "%s/DevToolsActivePort", c->profile_dir);
        unlink(stale_dap);
    }

    char ud_arg[4200];
    snprintf(ud_arg, sizeof(ud_arg), "--user-data-dir=%s", c->profile_dir);
    const char *argv[96];
    int argc = 0;
    argv[argc++] = exe;
    if (is_blood) {
        if (headless) argv[argc++] = "--headless";
        if (host_only_ws) {
            argv[argc++] = "--remote-debugging-address=127.0.0.1";
            argv[argc++] = "--remote-debugging-port=0";
        } else {
            argv[argc++] = "--remote-debugging-pipe";
        }
        argv[argc++] = ud_arg;
        if (env_truthy("BLOODWRIGHT_NO_SANDBOX")) argv[argc++] = "--no-sandbox";
        argv[argc++] = "--no-startup-window";
    } else {
        int is_hs = path_is_headless_shell(exe);
        if (headless) argv[argc++] = is_hs ? "--headless" : "--headless=new";
        if (host_only_ws) {
            argv[argc++] = "--remote-debugging-address=127.0.0.1";
            argv[argc++] = "--remote-debugging-port=0";
        } else {
            argv[argc++] = "--remote-debugging-pipe";
        }
        argv[argc++] = ud_arg;
        argv[argc++] = "--no-first-run";
        argv[argc++] = "--no-default-browser-check";
        argv[argc++] = "--disable-background-timer-throttling";
        argv[argc++] = "--disable-backgrounding-occluded-windows";
        argv[argc++] = "--disable-renderer-backgrounding";
        argv[argc++] = "--disable-ipc-flooding-protection";
        argv[argc++] = "--disable-hang-monitor";
        argv[argc++] = "--disable-breakpad";
        argv[argc++] = "--disable-default-apps";
        argv[argc++] = "--disable-extensions";
        argv[argc++] = "--disable-popup-blocking";
        argv[argc++] = "--disable-prompt-on-repost";
        argv[argc++] = "--disable-search-engine-choice-screen";
        argv[argc++] = "--disable-infobars";
        argv[argc++] = "--allow-pre-commit-input";
        argv[argc++] = "--force-color-profile=srgb";
        argv[argc++] = "--metrics-recording-only";
        argv[argc++] = "--password-store=basic";
        argv[argc++] = "--use-mock-keychain";
        argv[argc++] = "--no-service-autorun";
        argv[argc++] = "--mute-audio";
        argv[argc++] = "--no-pings";
        argv[argc++] = "--disable-crash-reporter";
        argv[argc++] = "--disable-domain-reliability";
        argv[argc++] = kChromiumDisableFeatures;
        argv[argc++] = "--window-size=1280,720";
        if (headless) {
            argv[argc++] = "--disable-gpu";
            argv[argc++] = "--disable-renderer-accessibility";
            argv[argc++] = "--hide-scrollbars";
            argv[argc++] = "--blink-settings=primaryHoverType=2,availableHoverTypes=2,primaryPointerType=4,availablePointerTypes=4";
        }
        if (low_memory) {
            argv[argc++] = "--disable-background-networking";
            argv[argc++] = "--disable-component-update";
            argv[argc++] = "--disable-sync";
            argv[argc++] = "--disable-component-extensions-with-background-pages";
            argv[argc++] = "--disable-field-trial-config";
            argv[argc++] = "--disable-back-forward-cache";
            argv[argc++] = is_hs
                ? "--enable-features=SkipListAccountsWithoutGaiaCookies,NetworkServiceInProcess2"
                : "--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies,NetworkServiceInProcess2";
        } else {
            argv[argc++] = is_hs
                ? "--enable-features=SkipListAccountsWithoutGaiaCookies"
                : "--enable-features=CDPScreenshotNewSurface,SkipListAccountsWithoutGaiaCookies";
        }
        if (env_truthy("BLOODWRIGHT_NO_SANDBOX")) argv[argc++] = "--no-sandbox";
        argv[argc++] = "--no-startup-window";
    }
    argv[argc] = NULL;
    char **clean_env = build_sanitized_posix_env();

    pid_t parent_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        free(clean_env);
        if (use_pipe) {
            close(p_to_browser[0]); close(p_to_browser[1]);
            close(p_from_browser[0]); close(p_from_browser[1]);
        }
        if (need_stderr_ws) {
            close(p_err[0]); close(p_err[1]);
        }
        snprintf(err_buf, err_cap, "fork() failed");
        bw_cdp_close(c);
        return 0;
    }
    if (pid == 0) {
        setsid();
        // Only bind PR_SET_PDEATHSIG for dedicated single-owner sessions; shared hosts may outlive
        // the spawning thread (PR_SET_PDEATHSIG is per-TID on Linux!) and are managed by pool teardown.
        if (!host_only_ws) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent_pid) _exit(0);
        }
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            if (!need_stderr_ws) dup2(dn, STDERR_FILENO);
            else dup2(p_err[1], STDERR_FILENO);
            if (dn > 4) close(dn);
        }
        if (need_stderr_ws) {
            close(p_err[0]);
            if (p_err[1] > 2) close(p_err[1]);
        }
        if (use_pipe) {
            // Move p_to_browser[0] -> fd 3, p_from_browser[1] -> fd 4 carefully
            int rfd = p_to_browser[0];
            int wfd = p_from_browser[1];
            close(p_to_browser[1]);
            close(p_from_browser[0]);
            if (rfd == 4) { rfd = dup(rfd); close(4); }
            if (wfd == 3) { wfd = dup(wfd); close(3); }
            if (rfd != 3) { dup2(rfd, 3); close(rfd); }
            if (wfd != 4) { dup2(wfd, 4); close(wfd); }
            // Clear CLOEXEC on 3 and 4
            fcntl(3, F_SETFD, 0);
            fcntl(4, F_SETFD, 0);
        }
        if (clean_env) execve(exe, (char *const *)argv, clean_env);
        else execv(exe, (char *const *)argv);
        _exit(127);
    }
    free(clean_env);

    c->owns_process = 1;
    c->pid = (int)pid;

    if (use_pipe) {
        close(p_to_browser[0]);
        close(p_from_browser[1]);
        fcntl(p_to_browser[1], F_SETFD, FD_CLOEXEC);
        fcntl(p_from_browser[0], F_SETFD, FD_CLOEXEC);
        c->transport = BW_CDP_PIPE;
        c->pipe_wfd = p_to_browser[1];
        c->pipe_rfd = p_from_browser[0];
        if (!host_only_ws) {
            bw_buf_init(&c->rx_raw, 65536);
            c->rx_off = 0;
            bw_buf_init(&c->rx_msg, 8192);
            bw_buf_init(&c->tx_msg, 1024);
            c->connected = 1;
            c->disconnected = 0;
            return 1;
        }
    }

    // Event-driven poll() on stderr pipe for "DevTools listening on ws://..." (zero polling latency!)
    close(p_err[1]);
    fcntl(p_err[0], F_SETFL, O_NONBLOCK);
    int p_err_open = 1;
    char ws_url[8192] = {0};
    BwBuf errlog;
    bw_buf_init(&errlog, 4096);
    double until = bw_now_ms() + (timeout_ms > 0 ? timeout_ms : 15000);
    char dap_path[4200];
    snprintf(dap_path, sizeof(dap_path), "%s/DevToolsActivePort", c->profile_dir);

    while (!ws_url[0] && bw_now_ms() < until) {
        if (c->cancel_cb && c->cancel_cb(c->cancel_ud)) {
            snprintf(err_buf, err_cap, "Operation cancelled");
            break;
        }
        if (p_err_open) {
            char buf[2048];
            ssize_t n = read(p_err[0], buf, sizeof(buf));
            if (n > 0) {
                bw_buf_append(&errlog, buf, (size_t)n);
                const char *hit = strstr(errlog.data, "DevTools listening on ");
                if (hit) {
                    hit += 22;
                    const char *nl = strpbrk(hit, "\r\n");
                    if (nl) {
                        size_t wl = (size_t)(nl - hit);
                        if (wl > 0 && wl < sizeof(ws_url)) {
                            memcpy(ws_url, hit, wl);
                            ws_url[wl] = '\0';
                            break;
                        }
                    }
                }
                continue;
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                close(p_err[0]);
                p_err_open = 0;
            }
        }
        FILE *f = fopen(dap_path, "rb");
        if (f) {
            char dbuf[512] = {0};
            size_t dn = fread(dbuf, 1, sizeof(dbuf) - 1, f);
            fclose(f);
            if (dn > 0) {
                char *nl = strchr(dbuf, '\n');
                if (nl) {
                    *nl = '\0';
                    int port = atoi(dbuf);
                    char *pathp = nl + 1;
                    char *nl2 = strpbrk(pathp, "\r\n");
                    if (nl2) *nl2 = '\0';
                    if (port > 0 && pathp[0] == '/') {
                        snprintf(ws_url, sizeof(ws_url), "ws://127.0.0.1:%d%s", port, pathp);
                        break;
                    }
                }
            }
        }
        int status = 0;
        pid_t wr;
        do { wr = waitpid(pid, &status, WNOHANG); } while (wr < 0 && errno == EINTR);
        if (wr == pid) {
            c->pid = 0;
            snprintf(err_buf, err_cap, "Browser exited before DevTools became ready");
            break;
        }
        double rem_ms = until - bw_now_ms();
        if (rem_ms <= 0.0) break;
        int wait_slice = (rem_ms > 20.0) ? 20 : (int)rem_ms + 1;
        if (p_err_open) {
            struct pollfd pfd;
            pfd.fd = p_err[0];
            pfd.events = POLLIN;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, wait_slice);
            if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) && !(pfd.revents & POLLIN)) {
                close(p_err[0]);
                p_err_open = 0;
            }
        } else {
            bw_sleep_ms(wait_slice > 10 ? 10 : wait_slice);
        }
    }
    if (p_err_open) close(p_err[0]);
    bw_buf_free(&errlog);
    if (!ws_url[0]) {
        if (!err_buf[0]) snprintf(err_buf, err_cap, "Timed out waiting for browser DevTools URL");
        bw_cdp_close(c);
        return 0;
    }
    if (host_only_ws) {
        if (out_ws_url && ws_cap > 0) snprintf(out_ws_url, ws_cap, "%s", ws_url);
        c->connected = 0;
        c->disconnected = 0;
        return 1;
    }
    int rem = (int)(until - bw_now_ms());
    if (rem < 2000) rem = 2000;
    if (!ws_connect_url(c, ws_url, rem, err_buf, err_cap)) {
        bw_cdp_close(c);
        return 0;
    }
    return 1;
#endif
}

static int probe_devtools_port_file(const char *fpath, char *out_ws, size_t out_cap) {
    if (!fpath || !fpath[0]) return 0;
    FILE *f = fopen(fpath, "rb");
    if (!f) return 0;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return 0;
    buf[n] = '\0';
    char *nl = strchr(buf, '\n');
    char *line1 = buf;
    char *line2 = NULL;
    if (nl) {
        *nl = '\0';
        line2 = nl + 1;
        char *nl2 = strchr(line2, '\n');
        if (nl2) *nl2 = '\0';
    }
    // Trim CR/whitespace from line1 and line2
    size_t l1 = strlen(line1);
    while (l1 > 0 && (line1[l1 - 1] == '\r' || line1[l1 - 1] == ' ' || line1[l1 - 1] == '\t')) line1[--l1] = '\0';
    while (*line1 == ' ' || *line1 == '\t') line1++;
    if (!*line1) return 0;
    long port = 0;
    for (const char *p = line1; *p; p++) {
        if (!isdigit((unsigned char)*p)) return 0;
        port = port * 10 + (*p - '0');
        if (port > 65535) return 0;
    }
    if (port < 1 || port > 65535) return 0;

    // Verify loopback port is actively listening before returning (skips stale DevToolsActivePort files)
    bw_sock_t probe = tcp_connect_host("127.0.0.1", (int)port, 150);
    if (probe == BW_BAD_SOCK) return 0;
    sock_close(probe);

    if (line2) {
        size_t l2 = strlen(line2);
        while (l2 > 0 && (line2[l2 - 1] == '\r' || line2[l2 - 1] == ' ' || line2[l2 - 1] == '\t')) line2[--l2] = '\0';
        while (*line2 == ' ' || *line2 == '\t') line2++;
        if (strncmp(line2, "/devtools/", 10) == 0) {
            int wn = snprintf(out_ws, out_cap, "ws://127.0.0.1:%ld%s", port, line2);
            return (wn > 0 && (size_t)wn < out_cap) ? 1 : 0;
        }
    }
    char http_u[64], dummy[128];
    snprintf(http_u, sizeof(http_u), "http://127.0.0.1:%ld", port);
    return resolve_http_cdp_url(http_u, out_ws, out_cap, 300, dummy, sizeof(dummy));
}

static int resolve_auto_cdp_url(char *out_ws, size_t out_cap, char *err_buf, size_t err_cap) {
    // 1. Explicit server-side override for custom browser profiles / testing
    const char *env_file = getenv("BLOODWRIGHT_DEVTOOLS_PORT_FILE");
    if (env_file && env_file[0] && probe_devtools_port_file(env_file, out_ws, out_cap)) {
        return 1;
    }
    // 2. Standard Chrome / Edge / Brave / Chromium DevToolsActivePort files
    //    (works with Chrome 136+ chrome://inspect/#remote-debugging and --remote-debugging-port)
    char cand[4096];
#ifdef _WIN32
    const char *la = getenv("LOCALAPPDATA");
    if (la && la[0]) {
        static const char *WIN_DIRS[] = {
            "Google\\Chrome\\User Data\\DevToolsActivePort",
            "Microsoft\\Edge\\User Data\\DevToolsActivePort",
            "BraveSoftware\\Brave-Browser\\User Data\\DevToolsActivePort",
            "Chromium\\User Data\\DevToolsActivePort",
            NULL
        };
        for (int i = 0; WIN_DIRS[i]; i++) {
            snprintf(cand, sizeof(cand), "%s\\%s", la, WIN_DIRS[i]);
            if (probe_devtools_port_file(cand, out_ws, out_cap)) return 1;
        }
    }
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && home[0]) {
        static const char *MAC_DIRS[] = {
            "Library/Application Support/Google/Chrome/DevToolsActivePort",
            "Library/Application Support/Microsoft Edge/DevToolsActivePort",
            "Library/Application Support/BraveSoftware/Brave-Browser/DevToolsActivePort",
            "Library/Application Support/Chromium/DevToolsActivePort",
            NULL
        };
        for (int i = 0; MAC_DIRS[i]; i++) {
            snprintf(cand, sizeof(cand), "%s/%s", home, MAC_DIRS[i]);
            if (probe_devtools_port_file(cand, out_ws, out_cap)) return 1;
        }
    }
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char cfg_base[2048] = {0};
    if (xdg && xdg[0]) snprintf(cfg_base, sizeof(cfg_base), "%s", xdg);
    else if (home && home[0]) snprintf(cfg_base, sizeof(cfg_base), "%s/.config", home);
    if (cfg_base[0]) {
        static const char *LINUX_DIRS[] = {
            "google-chrome/DevToolsActivePort",
            "chromium/DevToolsActivePort",
            "microsoft-edge/DevToolsActivePort",
            "BraveSoftware/Brave-Browser/DevToolsActivePort",
            NULL
        };
        for (int i = 0; LINUX_DIRS[i]; i++) {
            snprintf(cand, sizeof(cand), "%s/%s", cfg_base, LINUX_DIRS[i]);
            if (probe_devtools_port_file(cand, out_ws, out_cap)) return 1;
        }
    }
#endif
    // 3. Conventional --remote-debugging-port=9222 loopback endpoint
    char dummy[128];
    if (resolve_http_cdp_url("http://127.0.0.1:9222", out_ws, out_cap, 250, dummy, sizeof(dummy))) {
        return 1;
    }
    snprintf(err_buf, err_cap,
             "No running local browser with remote debugging found (checked Chrome/Edge/Brave DevToolsActivePort and 127.0.0.1:9222). "
             "Enable remote debugging in chrome://inspect/#remote-debugging, launch Chrome with --remote-debugging-port=9222, or start bloodwright mcp with --profile <name>.");
    return 0;
}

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
                  char *err_buf, size_t err_cap) {
    int (*saved_cancel)(void *) = c->cancel_cb;
    void *saved_cancel_ud = c->cancel_ud;
    memset(c, 0, sizeof(*c));
    c->cancel_cb = saved_cancel;
    c->cancel_ud = saved_cancel_ud;
    c->sock = BW_BAD_SOCK;
    c->pipe_wfd = -1;
    c->pipe_rfd = -1;
    c->next_id = 1;
    if (err_buf && err_cap) err_buf[0] = '\0';

    if (cdp_url && cdp_url[0]) {
        char ws_url[8192];
        if (strcmp(cdp_url, "auto") == 0) {
            if (!resolve_auto_cdp_url(ws_url, sizeof(ws_url), err_buf, err_cap)) {
                return 0;
            }
        } else if (strncmp(cdp_url, "http://", 7) == 0 || strncmp(cdp_url, "https://", 8) == 0) {
            if (!resolve_http_cdp_url(cdp_url, ws_url, sizeof(ws_url),
                                      timeout_ms > 0 ? timeout_ms : 10000, err_buf, err_cap)) {
                return 0;
            }
        } else {
            snprintf(ws_url, sizeof(ws_url), "%s", cdp_url);
        }
        return ws_connect_url(c, ws_url, timeout_ms > 0 ? timeout_ms : 10000, err_buf, err_cap);
    }

    char exe[4096];
    int is_blood = 0;
    const char *eng = (engine && engine[0]) ? engine : "auto";
    if (strcmp(eng, "auto") != 0 && strcmp(eng, "chromium") != 0 && strcmp(eng, "blood") != 0) {
        snprintf(err_buf, err_cap, "Unknown engine: %s (expected auto, chromium, or blood)", eng);
        return 0;
    }
    if (!bw_discover_browser(eng, exec_override, headless, exe, sizeof(exe), &is_blood)) {
        snprintf(err_buf, err_cap, "No browser executable found for engine '%s'", eng);
        return 0;
    }
    return launch_local_browser(c, exe, is_blood, headless, low_memory,
                                profile_root, persistent_profile, initial_url,
                                0, NULL, 0, timeout_ms, err_buf, err_cap);
}

int bw_cdp_launch_shared_host(BwCdp *host,
                              const char *exe,
                              int is_blood,
                              int low_memory,
                              const char *profile_root,
                              int timeout_ms,
                              char *out_ws_url, size_t ws_cap,
                              char *err_buf, size_t err_cap) {
    int (*saved_cancel)(void *) = host->cancel_cb;
    void *saved_cancel_ud = host->cancel_ud;
    memset(host, 0, sizeof(*host));
    host->cancel_cb = saved_cancel;
    host->cancel_ud = saved_cancel_ud;
    host->sock = BW_BAD_SOCK;
    host->pipe_wfd = -1;
    host->pipe_rfd = -1;
    host->next_id = 1;
    if (out_ws_url && ws_cap) out_ws_url[0] = '\0';
    if (err_buf && err_cap) err_buf[0] = '\0';
    return launch_local_browser(host, exe, is_blood, 1, low_memory,
                                profile_root, NULL, NULL,
                                1, out_ws_url, ws_cap, timeout_ms, err_buf, err_cap);
}

int bw_cdp_host_alive(BwCdp *host) {
    if (!host || !host->owns_process) return 0;
#ifdef _WIN32
    if (!host->proc_handle) return 0;
    return WaitForSingleObject(host->proc_handle, 0) == WAIT_TIMEOUT ? 1 : 0;
#else
    if (host->pid <= 0) return 0;
    int st = 0;
    pid_t wr;
    do { wr = waitpid(host->pid, &st, WNOHANG); } while (wr < 0 && errno == EINTR);
    if (wr == host->pid || (wr < 0 && errno == ECHILD)) {
        host->pid = 0;
        return 0;
    }
    if (wr < 0) return 0;
    return (kill(host->pid, 0) == 0) ? 1 : 0;
#endif
}

#ifdef _WIN32
// Native <0.5ms process-tree terminator via Toolhelp32 (dynamically sized for busy >256-process
// Windows desktops, with FILETIME creation-time check + held proc_handle to prevent PID reuse!).
static void kill_process_tree_win(DWORD root_pid, const FILETIME *root_ct, int root_exited) {
    if (root_pid == 0) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    size_t cap = 512, count = 0;
    DWORD *pids = (DWORD *)malloc(cap * sizeof(DWORD));
    DWORD *ppids = (DWORD *)malloc(cap * sizeof(DWORD));
    if (!pids || !ppids) {
        free(pids); free(ppids);
        CloseHandle(snap);
        return;
    }
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) {
        do {
            if (count == cap) {
                size_t nc = cap * 2;
                DWORD *np = (DWORD *)realloc(pids, nc * sizeof(DWORD));
                DWORD *npp = (DWORD *)realloc(ppids, nc * sizeof(DWORD));
                if (!np || !npp) {
                    if (np) pids = np;
                    if (npp) ppids = npp;
                    break;
                }
                pids = np;
                ppids = npp;
                cap = nc;
            }
            pids[count] = pe.th32ProcessID;
            ppids[count] = pe.th32ParentProcessID;
            count++;
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);

    size_t tcap = 128, tlen = 0;
    DWORD *target_set = (DWORD *)malloc(tcap * sizeof(DWORD));
    if (!target_set) { free(pids); free(ppids); return; }
    target_set[tlen++] = root_pid;
    for (int depth = 0; depth < 8; depth++) {
        size_t before = tlen;
        for (size_t i = 0; i < count; i++) {
            if (pids[i] == 0) continue;
            int already = 0;
            for (size_t k = 0; k < tlen; k++) if (target_set[k] == pids[i]) { already = 1; break; }
            if (already) continue;
            for (size_t k = 0; k < before; k++) {
                if (ppids[i] == target_set[k]) {
                    if (tlen == tcap) {
                        size_t nc = tcap * 2;
                        DWORD *nt = (DWORD *)realloc(target_set, nc * sizeof(DWORD));
                        if (!nt) break;
                        target_set = nt;
                        tcap = nc;
                    }
                    target_set[tlen++] = pids[i];
                    break;
                }
            }
        }
        if (tlen == before) break;
    }
    free(pids);
    free(ppids);

    // Terminate children first (skipping root_pid if already exited; verify creation time >= root_ct!)
    size_t stop_idx = root_exited ? 1 : 0;
    for (size_t k = tlen; k > stop_idx; k--) {
        DWORD pid = target_set[k - 1];
        HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (ph) {
            int ok_to_kill = 1;
            if (root_ct) {
                FILETIME ct, et, kt, ut;
                if (GetProcessTimes(ph, &ct, &et, &kt, &ut)) {
                    if (CompareFileTime(&ct, root_ct) < 0) ok_to_kill = 0;
                }
            }
            if (ok_to_kill) {
                TerminateProcess(ph, 0);
                WaitForSingleObject(ph, 300);
            }
            CloseHandle(ph);
        }
    }
    free(target_set);
}
#endif

#define BW_RMDIR_Q_CAP 64

typedef struct {
    char paths[BW_RMDIR_Q_CAP][4096];
    int  head;
    int  count;
    int  running;
    int  stopping;
#ifdef _WIN32
    CRITICAL_SECTION   mu;
    CONDITION_VARIABLE cv;
    HANDLE             thread;
#else
    pthread_mutex_t    mu;
    pthread_cond_t     cv;
    pthread_t          thread;
#endif
} BwAsyncRmdir;

static BwAsyncRmdir g_async_rmdir;

#ifdef _WIN32
static DWORD WINAPI async_rmdir_worker(LPVOID arg)
#else
static void *async_rmdir_worker(void *arg)
#endif
{
    (void)arg;
    char path[4096];
    for (;;) {
#ifdef _WIN32
        EnterCriticalSection(&g_async_rmdir.mu);
        while (g_async_rmdir.count == 0 && !g_async_rmdir.stopping) {
            SleepConditionVariableCS(&g_async_rmdir.cv, &g_async_rmdir.mu, INFINITE);
        }
        if (g_async_rmdir.count == 0 && g_async_rmdir.stopping) {
            LeaveCriticalSection(&g_async_rmdir.mu);
            break;
        }
        snprintf(path, sizeof(path), "%s", g_async_rmdir.paths[g_async_rmdir.head]);
        g_async_rmdir.head = (g_async_rmdir.head + 1) % BW_RMDIR_Q_CAP;
        g_async_rmdir.count--;
        LeaveCriticalSection(&g_async_rmdir.mu);
#else
        pthread_mutex_lock(&g_async_rmdir.mu);
        while (g_async_rmdir.count == 0 && !g_async_rmdir.stopping) {
            pthread_cond_wait(&g_async_rmdir.cv, &g_async_rmdir.mu);
        }
        if (g_async_rmdir.count == 0 && g_async_rmdir.stopping) {
            pthread_mutex_unlock(&g_async_rmdir.mu);
            break;
        }
        snprintf(path, sizeof(path), "%s", g_async_rmdir.paths[g_async_rmdir.head]);
        g_async_rmdir.head = (g_async_rmdir.head + 1) % BW_RMDIR_Q_CAP;
        g_async_rmdir.count--;
        pthread_mutex_unlock(&g_async_rmdir.mu);
#endif
        bw_rmdir_rf(path);
#ifdef _WIN32
        for (int tries = 0; tries < 20 && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; tries++) {
            bw_sleep_ms(15);
            bw_rmdir_rf(path);
        }
#endif
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

void bw_async_rmdir_start(void) {
    if (g_async_rmdir.running) return;
    memset(&g_async_rmdir, 0, sizeof(g_async_rmdir));
#ifdef _WIN32
    InitializeCriticalSection(&g_async_rmdir.mu);
    InitializeConditionVariable(&g_async_rmdir.cv);
    g_async_rmdir.running = 1;
    g_async_rmdir.thread = CreateThread(NULL, 0, async_rmdir_worker, NULL, 0, NULL);
    if (!g_async_rmdir.thread) {
        g_async_rmdir.running = 0;
        DeleteCriticalSection(&g_async_rmdir.mu);
    }
#else
    if (pthread_mutex_init(&g_async_rmdir.mu, NULL) != 0) return;
    if (pthread_cond_init(&g_async_rmdir.cv, NULL) != 0) {
        pthread_mutex_destroy(&g_async_rmdir.mu);
        return;
    }
    g_async_rmdir.running = 1;
    if (pthread_create(&g_async_rmdir.thread, NULL, async_rmdir_worker, NULL) != 0) {
        g_async_rmdir.running = 0;
        pthread_cond_destroy(&g_async_rmdir.cv);
        pthread_mutex_destroy(&g_async_rmdir.mu);
    }
#endif
}

static int bw_async_rmdir_enqueue(const char *path) {
    if (!path || !path[0] || !g_async_rmdir.running) return 0;
    if (strlen(path) >= sizeof(g_async_rmdir.paths[0])) return 0;
    int queued = 0;
#ifdef _WIN32
    EnterCriticalSection(&g_async_rmdir.mu);
    if (!g_async_rmdir.stopping && g_async_rmdir.count < BW_RMDIR_Q_CAP) {
        int tail = (g_async_rmdir.head + g_async_rmdir.count) % BW_RMDIR_Q_CAP;
        snprintf(g_async_rmdir.paths[tail], sizeof(g_async_rmdir.paths[tail]), "%s", path);
        g_async_rmdir.count++;
        queued = 1;
        WakeConditionVariable(&g_async_rmdir.cv);
    }
    LeaveCriticalSection(&g_async_rmdir.mu);
#else
    pthread_mutex_lock(&g_async_rmdir.mu);
    if (!g_async_rmdir.stopping && g_async_rmdir.count < BW_RMDIR_Q_CAP) {
        int tail = (g_async_rmdir.head + g_async_rmdir.count) % BW_RMDIR_Q_CAP;
        snprintf(g_async_rmdir.paths[tail], sizeof(g_async_rmdir.paths[tail]), "%s", path);
        g_async_rmdir.count++;
        queued = 1;
        pthread_cond_signal(&g_async_rmdir.cv);
    }
    pthread_mutex_unlock(&g_async_rmdir.mu);
#endif
    return queued;
}

void bw_async_rmdir_drain_and_stop(void) {
    if (!g_async_rmdir.running) return;
#ifdef _WIN32
    EnterCriticalSection(&g_async_rmdir.mu);
    g_async_rmdir.stopping = 1;
    WakeAllConditionVariable(&g_async_rmdir.cv);
    LeaveCriticalSection(&g_async_rmdir.mu);
    if (g_async_rmdir.thread) {
        WaitForSingleObject(g_async_rmdir.thread, INFINITE);
        CloseHandle(g_async_rmdir.thread);
        g_async_rmdir.thread = NULL;
    }
    DeleteCriticalSection(&g_async_rmdir.mu);
#else
    pthread_mutex_lock(&g_async_rmdir.mu);
    g_async_rmdir.stopping = 1;
    pthread_cond_broadcast(&g_async_rmdir.cv);
    pthread_mutex_unlock(&g_async_rmdir.mu);
    pthread_join(g_async_rmdir.thread, NULL);
    pthread_cond_destroy(&g_async_rmdir.cv);
    pthread_mutex_destroy(&g_async_rmdir.mu);
#endif
    g_async_rmdir.running = 0;
    g_async_rmdir.stopping = 0;
    g_async_rmdir.head = 0;
    g_async_rmdir.count = 0;
}

void bw_cdp_close(BwCdp *c) {
    if (!c) return;
    c->batch_depth = 0;
    bw_buf_reset(&c->tx_batch);
    // CRITICAL: Only send Browser.close if WE spawned the browser!
    // Never terminate an external user browser attached via cdpUrl!
    // On Windows, ephemeral browsers bound to a Kill-On-Close Job Object skip the 60ms graceful
    // Browser.close wait so TerminateJobObject tears down front + all workers in 1 syscall (<5ms);
    // persistent user profiles (!owns_profile) keep the full graceful Browser.close flush window.
    int sent_browser_close = 0;
#ifdef _WIN32
    int skip_graceful = (c->owns_process && c->owns_profile && c->job_handle && c->job_assigned);
#else
    int skip_graceful = 0;
#endif
    if (c->owns_process && c->connected && !c->disconnected && !skip_graceful) {
        char dummy[64];
        int64_t bid = bw_cdp_send_async(c, NULL, "Browser.close", "{}", dummy, sizeof(dummy));
        if (bid > 0) { bw_cdp_forget_id(c, bid); sent_browser_close = 1; }
    }
    if (c->transport == BW_CDP_WS && c->sock != BW_BAD_SOCK) {
        sock_close(c->sock);
        c->sock = BW_BAD_SOCK;
    }
#ifndef _WIN32
    if (c->transport == BW_CDP_PIPE) {
        if (c->pipe_wfd >= 0) { close(c->pipe_wfd); c->pipe_wfd = -1; }
        if (c->pipe_rfd >= 0) { close(c->pipe_rfd); c->pipe_rfd = -1; }
    }
#endif
    c->connected = 0;
    c->disconnected = 1;

    if (c->owns_process) {
#ifdef _WIN32
        DWORD saved_pid = c->pid;
        int need_tree_fallback = !c->job_assigned;
        int root_exited = 0;
        // Keep c->proc_handle open until AFTER kill_process_tree_win so Windows cannot recycle saved_pid!
        // Fast-path for ephemeral shared/headless hosts (owns_profile && !sent_browser_close && job_assigned):
        // terminate the entire Job Object FIRST so root + GPU + network + renderer + crashpad exit in
        // parallel in 1 syscall, then wait up to 400ms on IOCP for ACTIVE_PROCESS_ZERO!
        // Persistent user profiles keep the full 500ms graceful Browser.close flush window.
        int fast_job_kill = (c->job_handle && c->job_assigned && c->owns_profile && !sent_browser_close);
        if (fast_job_kill) {
            if (!TerminateJobObject(c->job_handle, 0)) need_tree_fallback = 1;
            if (c->iocp_handle) {
                int zero_seen = 0;
                double until = bw_now_ms() + 400.0;
                for (;;) {
                    double rem = until - bw_now_ms();
                    if (rem <= 0.0) break;
                    DWORD msg = 0;
                    ULONG_PTR key = 0;
                    LPOVERLAPPED ov = NULL;
                    DWORD wait_ms = (rem < 1.0) ? 1 : (DWORD)(rem + 0.999999);
                    if (!GetQueuedCompletionStatus(c->iocp_handle, &msg, &key, &ov, wait_ms)) break;
                    if (msg == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO) { zero_seen = 1; break; }
                }
                if (!zero_seen) need_tree_fallback = 1;
                CloseHandle(c->iocp_handle);
                c->iocp_handle = NULL;
            } else {
                need_tree_fallback = 1;
            }
            CloseHandle(c->job_handle);
            c->job_handle = NULL;
            if (c->proc_handle) {
                if (WaitForSingleObject(c->proc_handle, 50) == WAIT_OBJECT_0) {
                    root_exited = 1;
                } else {
                    TerminateProcess(c->proc_handle, 0);
                    if (WaitForSingleObject(c->proc_handle, 200) == WAIT_OBJECT_0) root_exited = 1;
                    need_tree_fallback = 1;
                }
            }
        } else {
            DWORD grace_ms = sent_browser_close ? (c->owns_profile ? 60 : 500) : 0;
            if (c->proc_handle) {
                if (WaitForSingleObject(c->proc_handle, grace_ms) == WAIT_OBJECT_0) {
                    root_exited = 1;
                } else {
                    TerminateProcess(c->proc_handle, 0);
                    if (WaitForSingleObject(c->proc_handle, 1000) == WAIT_OBJECT_0) root_exited = 1;
                }
            }
            if (c->job_handle) {
                if (!TerminateJobObject(c->job_handle, 0)) need_tree_fallback = 1;
                if (c->iocp_handle) {
                    int zero_seen = 0;
                    double until = bw_now_ms() + 1000.0;
                    for (;;) {
                        double rem = until - bw_now_ms();
                        if (rem <= 0.0) break;
                        DWORD msg = 0;
                        ULONG_PTR key = 0;
                        LPOVERLAPPED ov = NULL;
                        DWORD wait_ms = (rem < 1.0) ? 1 : (DWORD)(rem + 0.999999);
                        if (!GetQueuedCompletionStatus(c->iocp_handle, &msg, &key, &ov, wait_ms)) break;
                        if (msg == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO) { zero_seen = 1; break; }
                    }
                    if (!zero_seen) need_tree_fallback = 1;
                    CloseHandle(c->iocp_handle);
                    c->iocp_handle = NULL;
                } else {
                    need_tree_fallback = 1;
                }
                CloseHandle(c->job_handle);
                c->job_handle = NULL;
            }
        }
        if (need_tree_fallback && saved_pid != 0) {
            kill_process_tree_win(saved_pid, c->has_create_time ? &c->proc_create_time : NULL, root_exited);
        }
        if (c->proc_handle) {
            CloseHandle(c->proc_handle);
            c->proc_handle = NULL;
        }
        c->job_assigned = 0;
        c->has_create_time = 0;
        c->pid = 0;
#else
        if (c->pid > 0) {
            kill(-c->pid, SIGTERM);
            double wait_until = bw_now_ms() + (c->owns_profile ? 250.0 : 500.0);
            int slp = 1;
            while (bw_now_ms() < wait_until) {
                int st = 0;
                if (waitpid(c->pid, &st, WNOHANG) == c->pid) { c->pid = 0; break; }
                bw_sleep_ms(slp);
                if (slp < 8) slp *= 2;
            }
            if (c->pid > 0) {
                kill(-c->pid, SIGKILL);
                int st = 0;
                waitpid(c->pid, &st, 0);
                c->pid = 0;
            }
        }
#endif
        c->owns_process = 0;
    }

    if (c->owns_profile && c->profile_dir[0]) {
        // Remove parent of ".../profile"
        char parent[4096];
        snprintf(parent, sizeof(parent), "%s", c->profile_dir);
        char *sep = strrchr(parent, '/');
        char *sep2 = strrchr(parent, '\\');
        if (sep2 && (!sep || sep2 > sep)) sep = sep2;
        if (sep && strcmp(sep + 1, "profile") == 0) *sep = '\0';
        if (!bw_async_rmdir_enqueue(parent)) {
            bw_rmdir_rf(parent);
#ifdef _WIN32
            // Cap synchronous Defender lock retry at 60ms (6x10ms); orphaned temp dirs are also swept on daemon boot
            for (int tries = 0; tries < 6 && GetFileAttributesA(parent) != INVALID_FILE_ATTRIBUTES; tries++) {
                bw_sleep_ms(10);
                bw_rmdir_rf(parent);
            }
#endif
        }
        c->owns_profile = 0;
    }

    for (size_t i = 0; i < c->pending_len; i++) {
        if (c->pending[i].result) bw_json_free(c->pending[i].result);
        free(c->pending[i].error_msg);
    }
    free(c->pending);
    c->pending = NULL;
    c->pending_len = 0;
    c->pending_cap = 0;
    bw_buf_free(&c->rx_raw);
    c->rx_off = 0;
    bw_buf_free(&c->rx_msg);
    bw_buf_free(&c->ws_frag);
    bw_buf_free(&c->tx_msg);
    bw_buf_free(&c->tx_batch);
    c->batch_depth = 0;
}

// ============================================================================
// Multiplexed RPC Send / Wait
// ============================================================================

int64_t bw_cdp_send_async(BwCdp *c, const char *session_id,
                          const char *method, const char *params_json,
                          char *err_buf, size_t err_cap) {
    if (!c || !c->connected || c->disconnected) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "CDP connection closed");
        return 0;
    }
    int64_t id = c->next_id++;
    if (c->pending_len == c->pending_cap) {
        size_t nc = c->pending_cap ? c->pending_cap * 2 : 32;
        BwCdpPending *np = (BwCdpPending *)realloc(c->pending, nc * sizeof(BwCdpPending));
        if (!np) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Out of memory");
            return 0;
        }
        c->pending = np;
        c->pending_cap = nc;
    }
    BwCdpPending *slot = &c->pending[c->pending_len++];
    memset(slot, 0, sizeof(*slot));
    slot->id = id;
    if (session_id && session_id[0]) {
        snprintf(slot->session_id, sizeof(slot->session_id), "%s", session_id);
    }

    if (!c->tx_msg.data) bw_buf_init(&c->tx_msg, 1024);
    else bw_buf_reset(&c->tx_msg);
    BwBuf *msg = &c->tx_msg;
    int build_ok = (msg->data != NULL) &&
                   bw_buf_puts(msg, "{\"id\":") &&
                   bw_buf_put_i64(msg, id);
    if (build_ok && session_id && session_id[0]) {
        build_ok = bw_buf_puts(msg, ",\"sessionId\":") &&
                   bw_buf_put_json_cstr(msg, session_id);
    }
    if (build_ok) {
        build_ok = bw_buf_puts(msg, ",\"method\":") &&
                   bw_buf_put_json_cstr(msg, method);
    }
    if (build_ok && params_json && params_json[0]) {
        build_ok = bw_buf_puts(msg, ",\"params\":") &&
                   bw_buf_puts(msg, params_json);
    }
    if (build_ok) build_ok = bw_buf_putc(msg, '}');
#ifndef _WIN32
    if (build_ok && c->transport == BW_CDP_PIPE) build_ok = bw_buf_putc(msg, '\0');
#endif
    if (!build_ok) {
        c->pending_len--;
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "Out of memory");
        return 0;
    }

    int ok = 0;
    if (c->transport == BW_CDP_WS) {
        ok = ws_send_frame(c, 1, (const uint8_t *)msg->data, msg->len);
    }
#ifndef _WIN32
    else if (c->transport == BW_CDP_PIPE) {
        if (c->batch_depth > 0) {
            if (!c->tx_batch.data) bw_buf_init(&c->tx_batch, 4096);
            ok = (c->tx_batch.data != NULL) && bw_buf_append(&c->tx_batch, msg->data, msg->len);
        } else {
            size_t sent = 0;
            ok = 1;
            while (sent < msg->len) {
                ssize_t w = write(c->pipe_wfd, msg->data + sent, msg->len - sent);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    ok = 0;
                    break;
                }
                if (w == 0) { ok = 0; break; }
                sent += (size_t)w;
            }
        }
    }
#endif
    if (!ok) {
        c->pending_len--;
        c->disconnected = 1;
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "CDP send failed");
        return 0;
    }
    return id;
}

static int find_pending_idx(BwCdp *c, int64_t id) {
    for (size_t i = 0; i < c->pending_len; i++) {
        if (c->pending[i].id == id) return (int)i;
    }
    return -1;
}

static void remove_pending_at(BwCdp *c, size_t idx) {
    if (idx >= c->pending_len) return;
    if (c->pending[idx].result) bw_json_free(c->pending[idx].result);
    free(c->pending[idx].error_msg);
    if (idx + 1 < c->pending_len) {
        c->pending[idx] = c->pending[c->pending_len - 1];
    }
    c->pending_len--;
}

void bw_cdp_forget_id(BwCdp *c, int64_t id) {
    int idx = find_pending_idx(c, id);
    if (idx >= 0) remove_pending_at(c, (size_t)idx);
}

void bw_cdp_fail_session(BwCdp *c, const char *session_id, const char *reason) {
    if (!c || !session_id || !session_id[0]) return;
    for (size_t i = 0; i < c->pending_len; i++) {
        if (!c->pending[i].done && strcmp(c->pending[i].session_id, session_id) == 0) {
            c->pending[i].error_msg = _strdup(reason ? reason : "Tab was closed");
            c->pending[i].done = 1;
        }
    }
}

BwJson *bw_cdp_wait_id(BwCdp *c, int64_t id, int timeout_ms,
                       char *err_buf, size_t err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    double until = (timeout_ms > 0) ? (bw_now_ms() + timeout_ms) : 0.0;
    for (;;) {
        int idx = find_pending_idx(c, id);
        if (idx < 0) {
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Internal error: unknown CDP request id");
            return NULL;
        }
        if (c->pending[idx].done) {
            BwJson *res = c->pending[idx].result;
            char *em = c->pending[idx].error_msg;
            c->pending[idx].result = NULL;
            c->pending[idx].error_msg = NULL;
            remove_pending_at(c, (size_t)idx);
            if (em) {
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s", em);
                free(em);
                if (res) bw_json_free(res);
                return NULL;
            }
            return res;
        }
        if (c->disconnected) {
            remove_pending_at(c, (size_t)idx);
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Browser disconnected");
            return NULL;
        }
        if (c->cancel_cb && c->cancel_cb(c->cancel_ud)) {
            remove_pending_at(c, (size_t)idx);
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "Operation cancelled");
            return NULL;
        }
        int wait_slice = 25;
        if (timeout_ms > 0) {
            double rem = until - bw_now_ms();
            if (rem <= 0.0) {
                remove_pending_at(c, (size_t)idx);
                if (err_buf && err_cap) snprintf(err_buf, err_cap, "Timed out waiting for CDP response");
                return NULL;
            }
            if (rem < wait_slice) wait_slice = (int)rem + 1;
        }
        bw_cdp_poll(c, wait_slice);
    }
}

BwJson *bw_cdp_call(BwCdp *c, const char *session_id,
                    const char *method, const char *params_json,
                    int timeout_ms, char *err_buf, size_t err_cap) {
    int64_t id = bw_cdp_send_async(c, session_id, method, params_json, err_buf, err_cap);
    if (id <= 0) return NULL;
    return bw_cdp_wait_id(c, id, timeout_ms, err_buf, err_cap);
}
