// bw_json.c — Fast zero-dependency RFC-8259 JSON parser/serializer, BwBuf, Base64 & SHA-1.

#include "bw_json.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bw_buf_init(BwBuf *b, size_t initial_cap) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    if (initial_cap > 0 && bw_buf_reserve(b, initial_cap)) {
        b->data[0] = '\0';
    }
}

void bw_buf_free(BwBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void bw_buf_reset(BwBuf *b) {
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

int bw_buf_reserve(BwBuf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return 1;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < need) nc = nc < (1u << 20) ? nc * 2 : nc + (1u << 20);
    char *nb = (char *)realloc(b->data, nc);
    if (!nb) return 0;
    b->data = nb;
    b->cap = nc;
    return 1;
}

int bw_buf_append(BwBuf *b, const char *s, size_t n) {
    if (!bw_buf_reserve(b, n)) return 0;
    if (n > 0 && s) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 1;
}

int bw_buf_puts(BwBuf *b, const char *s) {
    if (!s) return 1;
    return bw_buf_append(b, s, strlen(s));
}

int bw_buf_putc(BwBuf *b, char c) {
    if (!bw_buf_reserve(b, 1)) return 0;
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
    return 1;
}

int bw_buf_put_i64(BwBuf *b, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    return n > 0 ? bw_buf_append(b, tmp, (size_t)n) : 0;
}

int bw_buf_put_f64(BwBuf *b, double v) {
    if (!isfinite(v)) return bw_buf_puts(b, "null");
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "%.15g", v);
    return n > 0 ? bw_buf_append(b, tmp, (size_t)n) : 0;
}

// Portable 64-bit SWAR scanner: returns non-zero iff any of the 8 bytes in `w` is
// < 0x20 (control char), '"' (0x22), or '\\' (0x5C). Exact for all 256 byte values including UTF-8!
static inline int swar_has_json_special(uint64_t w) {
    uint64_t lo    = (w - 0x2020202020202020ULL) & ~w & 0x8080808080808080ULL;
    uint64_t q     = w ^ 0x2222222222222222ULL;
    uint64_t has_q = (q - 0x0101010101010101ULL) & ~q & 0x8080808080808080ULL;
    uint64_t b     = w ^ 0x5C5C5C5C5C5C5C5CULL;
    uint64_t has_b = (b - 0x0101010101010101ULL) & ~b & 0x8080808080808080ULL;
    return (lo | has_q | has_b) != 0;
}

int bw_buf_put_json_str(BwBuf *b, const char *s, size_t n) {
    if (!bw_buf_reserve(b, n + 16)) return 0;
    if (!bw_buf_putc(b, '"')) return 0;
    size_t span_start = 0;
    size_t i = 0;
    while (i < n) {
        while (n - i >= 8) {
            uint64_t w;
            memcpy(&w, s + i, 8);
            if (swar_has_json_special(w)) break;
            i += 8;
        }
        if (i >= n) break;
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') { i++; continue; }
        if (i > span_start && !bw_buf_append(b, s + span_start, i - span_start)) return 0;
        int ok = 1;
        switch (c) {
        case '"':  ok = bw_buf_append(b, "\\\"", 2); break;
        case '\\': ok = bw_buf_append(b, "\\\\", 2); break;
        case '\b': ok = bw_buf_append(b, "\\b", 2); break;
        case '\f': ok = bw_buf_append(b, "\\f", 2); break;
        case '\n': ok = bw_buf_append(b, "\\n", 2); break;
        case '\r': ok = bw_buf_append(b, "\\r", 2); break;
        case '\t': ok = bw_buf_append(b, "\\t", 2); break;
        default: {
            char esc[8];
            snprintf(esc, sizeof(esc), "\\u%04x", c);
            ok = bw_buf_append(b, esc, 6);
            break;
        }
        }
        if (!ok) return 0;
        span_start = i + 1;
        i++;
    }
    if (n > span_start && !bw_buf_append(b, s + span_start, n - span_start)) return 0;
    return bw_buf_putc(b, '"');
}

int bw_buf_put_json_cstr(BwBuf *b, const char *s) {
    if (!s) return bw_buf_puts(b, "\"\"");
    return bw_buf_put_json_str(b, s, strlen(s));
}

// ============================================================================
// Bump-Pointer Slab Arena + JSON Parser (1 free() per slab instead of 1000s!)
// ============================================================================

typedef struct BwJsonSlab {
    struct BwJsonSlab *next;
    size_t             used;
    size_t             cap;
    _Alignas(8) uint8_t data[];
} BwJsonSlab;

typedef struct {
    BwJsonSlab *head;
} BwJsonArena;

static void arena_free(BwJsonArena *a) {
    if (!a) return;
    BwJsonSlab *s = a->head;
    while (s) {
        BwJsonSlab *nxt = s->next;
        free(s);
        s = nxt;
    }
    free(a);
}

static void *arena_alloc(BwJsonArena *a, size_t n) {
    if (n == 0) n = 1;
    if (n > (SIZE_MAX - sizeof(BwJsonSlab) - 16)) return NULL;
    BwJsonSlab *s = a->head;
    if (s) {
        size_t aligned = (s->used + 7u) & ~(size_t)7u;
        if (aligned <= s->cap && n <= s->cap - aligned) {
            s->used = aligned + n;
            return s->data + aligned;
        }
    }
    size_t cap = (n > 16384u) ? ((n + 7u) & ~(size_t)7u) : 16384u;
    BwJsonSlab *ns = (BwJsonSlab *)malloc(sizeof(BwJsonSlab) + cap);
    if (!ns) return NULL;
    ns->next = a->head;
    ns->used = n;
    ns->cap = cap;
    a->head = ns;
    return ns->data;
}

static BwJson *arena_node(BwJsonArena *a, BwJsonType t) {
    BwJson *j = (BwJson *)arena_alloc(a, sizeof(BwJson));
    if (!j) return NULL;
    memset(j, 0, sizeof(*j));
    j->type = t;
    return j;
}

typedef struct {
    const char  *s;
    size_t       len;
    size_t       pos;
    int          depth;
    BwJsonArena *arena;
} JParser;

static void skip_ws(JParser *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void append_utf8(BwBuf *b, uint32_t cp) {
    if (cp < 0x80) {
        bw_buf_putc(b, (char)cp);
    } else if (cp < 0x800) {
        bw_buf_putc(b, (char)(0xC0 | (cp >> 6)));
        bw_buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        bw_buf_putc(b, (char)(0xE0 | (cp >> 12)));
        bw_buf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        bw_buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        bw_buf_putc(b, (char)(0xF0 | (cp >> 18)));
        bw_buf_putc(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        bw_buf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        bw_buf_putc(b, (char)(0x80 | (cp & 0x3F)));
    }
}

static int parse_hex4(JParser *p, uint32_t *out) {
    if (p->pos + 4 > p->len) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(p->s[p->pos + i]);
        if (h < 0) return 0;
        v = (v << 4) | (uint32_t)h;
    }
    p->pos += 4;
    *out = v;
    return 1;
}

static char *parse_string_raw(JParser *p, size_t *out_len) {
    if (p->pos >= p->len || p->s[p->pos] != '"') return NULL;
    p->pos++;
    size_t start = p->pos;
    // Fast 8-byte SWAR scan when no backslash escapes exist (4-6x faster on multi-MB base64/ARIA strings!)
    while (p->pos < p->len) {
        while (p->len - p->pos >= 8) {
            uint64_t w;
            memcpy(&w, p->s + p->pos, 8);
            if (swar_has_json_special(w)) break;
            p->pos += 8;
        }
        if (p->pos >= p->len) break;
        unsigned char c = (unsigned char)p->s[p->pos];
        if (c == '"') {
            size_t n = p->pos - start;
            char *r = (char *)arena_alloc(p->arena, n + 1);
            if (!r) return NULL;
            if (n > 0) memcpy(r, p->s + start, n);
            r[n] = '\0';
            p->pos++;
            if (out_len) *out_len = n;
            return r;
        }
        if (c == '\\') break;
        if (c < 0x20) return NULL;
        p->pos++;
    }
    BwBuf b;
    bw_buf_init(&b, (p->pos - start) + 32);
    if (p->pos > start && !bw_buf_append(&b, p->s + start, p->pos - start)) { bw_buf_free(&b); return NULL; }
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            char *r = (char *)arena_alloc(p->arena, b.len + 1);
            if (!r) { bw_buf_free(&b); return NULL; }
            if (b.len > 0 && b.data) memcpy(r, b.data, b.len);
            r[b.len] = '\0';
            if (out_len) *out_len = b.len;
            bw_buf_free(&b);
            return r;
        }
        if (c < 0x20) { bw_buf_free(&b); return NULL; }
        if (c == '\\') {
            if (p->pos >= p->len) { bw_buf_free(&b); return NULL; }
            char esc = p->s[p->pos++];
            switch (esc) {
            case '"':  bw_buf_putc(&b, '"'); break;
            case '\\': bw_buf_putc(&b, '\\'); break;
            case '/':  bw_buf_putc(&b, '/'); break;
            case 'b':  bw_buf_putc(&b, '\b'); break;
            case 'f':  bw_buf_putc(&b, '\f'); break;
            case 'n':  bw_buf_putc(&b, '\n'); break;
            case 'r':  bw_buf_putc(&b, '\r'); break;
            case 't':  bw_buf_putc(&b, '\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(p, &cp)) { bw_buf_free(&b); return NULL; }
                if (cp >= 0xD800 && cp <= 0xDBFF && p->pos + 6 <= p->len &&
                    p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                    size_t saved = p->pos;
                    p->pos += 2;
                    uint32_t lo = 0;
                    if (!parse_hex4(p, &lo)) { bw_buf_free(&b); return NULL; }
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    } else {
                        p->pos = saved;
                    }
                }
                append_utf8(&b, cp);
                break;
            }
            default: bw_buf_free(&b); return NULL;
            }
        } else {
            bw_buf_putc(&b, (char)c);
        }
    }
    bw_buf_free(&b);
    return NULL;
}

static BwJson *parse_val(JParser *p);

static BwJson *parse_arr(JParser *p) {
    p->pos++; // '['
    BwJson *j = arena_node(p->arena, BW_J_ARR);
    if (!j) return NULL;
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return j; }
    while (p->pos < p->len) {
        BwJson *item = parse_val(p);
        if (!item) return NULL;
        if (j->u.arr.len == j->u.arr.cap) {
            size_t nc = j->u.arr.cap ? j->u.arr.cap * 2 : 8;
            BwJson **ni = (BwJson **)arena_alloc(p->arena, nc * sizeof(BwJson *));
            if (!ni) return NULL;
            if (j->u.arr.len > 0) memcpy(ni, j->u.arr.items, j->u.arr.len * sizeof(BwJson *));
            j->u.arr.items = ni;
            j->u.arr.cap = nc;
        }
        j->u.arr.items[j->u.arr.len++] = item;
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->s[p->pos] == ']') { p->pos++; return j; }
        break;
    }
    return NULL;
}

static BwJson *parse_obj(JParser *p) {
    p->pos++; // '{'
    BwJson *j = arena_node(p->arena, BW_J_OBJ);
    if (!j) return NULL;
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return j; }
    while (p->pos < p->len) {
        skip_ws(p);
        char *key = parse_string_raw(p, NULL);
        if (!key) return NULL;
        skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') return NULL;
        p->pos++;
        BwJson *val = parse_val(p);
        if (!val) return NULL;
        if (j->u.obj.len == j->u.obj.cap) {
            size_t nc = j->u.obj.cap ? j->u.obj.cap * 2 : 8;
            BwJsonKV *np = (BwJsonKV *)arena_alloc(p->arena, nc * sizeof(BwJsonKV));
            if (!np) return NULL;
            if (j->u.obj.len > 0) memcpy(np, j->u.obj.pairs, j->u.obj.len * sizeof(BwJsonKV));
            j->u.obj.pairs = np;
            j->u.obj.cap = nc;
        }
        j->u.obj.pairs[j->u.obj.len].key = key;
        j->u.obj.pairs[j->u.obj.len].val = val;
        j->u.obj.len++;
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->pos < p->len && p->s[p->pos] == '}') { p->pos++; return j; }
        break;
    }
    return NULL;
}

static BwJson *parse_val(JParser *p) {
    if (p->depth > 128) return NULL;
    skip_ws(p);
    if (p->pos >= p->len) return NULL;
    char c = p->s[p->pos];
    if (c == '{') { p->depth++; BwJson *r = parse_obj(p); p->depth--; return r; }
    if (c == '[') { p->depth++; BwJson *r = parse_arr(p); p->depth--; return r; }
    if (c == '"') {
        size_t sl = 0;
        char *s = parse_string_raw(p, &sl);
        if (!s) return NULL;
        BwJson *j = arena_node(p->arena, BW_J_STR);
        if (!j) return NULL;
        j->u.str.s = s;
        j->u.str.len = sl;
        return j;
    }
    if (c == 't' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "true", 4) == 0) {
        p->pos += 4;
        BwJson *j = arena_node(p->arena, BW_J_BOOL);
        if (j) j->u.b = 1;
        return j;
    }
    if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->s + p->pos, "false", 5) == 0) {
        p->pos += 5;
        BwJson *j = arena_node(p->arena, BW_J_BOOL);
        if (j) j->u.b = 0;
        return j;
    }
    if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->s + p->pos, "null", 4) == 0) {
        p->pos += 4;
        return arena_node(p->arena, BW_J_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t start = p->pos;
        if (p->s[p->pos] == '-') p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        if (p->pos < p->len && p->s[p->pos] == '.') {
            p->pos++;
            while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
            p->pos++;
            if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
            while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        size_t nl = p->pos - start;
        if (nl == 0 || nl > 1024) return NULL;
        char stack_tmp[128];
        char *tmp = (nl < sizeof(stack_tmp)) ? stack_tmp : (char *)malloc(nl + 1);
        if (!tmp) return NULL;
        memcpy(tmp, p->s + start, nl);
        tmp[nl] = '\0';
        char *ep = NULL;
        double val = strtod(tmp, &ep);
        int ok = (ep == tmp + nl);
        if (tmp != stack_tmp) free(tmp);
        if (!ok) return NULL;
        BwJson *j = arena_node(p->arena, BW_J_NUM);
        if (j) j->u.n = val;
        return j;
    }
    return NULL;
}

BwJson *bw_json_parse(const char *src, size_t len) {
    if (!src || len == 0) return NULL;
    BwJsonArena *arena = (BwJsonArena *)calloc(1, sizeof(BwJsonArena));
    if (!arena) return NULL;
    JParser p = { src, len, 0, 0, arena };
    BwJson *v = parse_val(&p);
    if (!v) { arena_free(arena); return NULL; }
    skip_ws(&p);
    if (p.pos != p.len) { arena_free(arena); return NULL; }
    v->arena = arena;
    return v;
}

void bw_json_free(BwJson *v) {
    if (!v) return;
    if (v->arena) {
        BwJsonArena *a = (BwJsonArena *)v->arena;
        arena_free(a);
    }
}

const BwJson *bw_json_get(const BwJson *obj, const char *key) {
    if (!obj || obj->type != BW_J_OBJ || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; i++) {
        if (strcmp(obj->u.obj.pairs[i].key, key) == 0) return obj->u.obj.pairs[i].val;
    }
    return NULL;
}

int bw_json_has(const BwJson *obj, const char *key) {
    return bw_json_get(obj, key) != NULL;
}

const char *bw_json_str(const BwJson *v, const char *fallback) {
    return (v && v->type == BW_J_STR && v->u.str.s) ? v->u.str.s : fallback;
}

int bw_json_bool(const BwJson *v, int fallback) {
    return (v && v->type == BW_J_BOOL) ? v->u.b : fallback;
}

int64_t bw_json_i64(const BwJson *v, int64_t fallback) {
    if (!v || v->type != BW_J_NUM) return fallback;
    double d = v->u.n;
    if (!isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0) return fallback;
    return (int64_t)d;
}

double bw_json_f64(const BwJson *v, double fallback) {
    return (v && v->type == BW_J_NUM) ? v->u.n : fallback;
}

void bw_json_serialize(const BwJson *v, BwBuf *out) {
    if (!v || v->type == BW_J_NULL) { bw_buf_puts(out, "null"); return; }
    switch (v->type) {
    case BW_J_BOOL: bw_buf_puts(out, v->u.b ? "true" : "false"); break;
    case BW_J_NUM:  bw_buf_put_f64(out, v->u.n); break;
    case BW_J_STR:  bw_buf_put_json_str(out, v->u.str.s, v->u.str.len); break;
    case BW_J_ARR:
        bw_buf_putc(out, '[');
        for (size_t i = 0; i < v->u.arr.len; i++) {
            if (i > 0) bw_buf_putc(out, ',');
            bw_json_serialize(v->u.arr.items[i], out);
        }
        bw_buf_putc(out, ']');
        break;
    case BW_J_OBJ:
        bw_buf_putc(out, '{');
        for (size_t i = 0; i < v->u.obj.len; i++) {
            if (i > 0) bw_buf_putc(out, ',');
            bw_buf_put_json_cstr(out, v->u.obj.pairs[i].key);
            bw_buf_putc(out, ':');
            bw_json_serialize(v->u.obj.pairs[i].val, out);
        }
        bw_buf_putc(out, '}');
        break;
    default: bw_buf_puts(out, "null"); break;
    }
}

// ============================================================================
// Base64 & SHA-1 (RFC 6455 WebSocket Handshake + PNG decoding)
// ============================================================================

size_t bw_base64_encode(const uint8_t *in, size_t in_len, char *out) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, o = 0;
    while (i + 2 < in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i+1] << 8) | in[i+2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = tbl[(v >> 6) & 63];
        out[o++] = tbl[v & 63];
        i += 3;
    }
    if (i < in_len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < in_len) v |= (uint32_t)in[i+1] << 8;
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < in_len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}

uint8_t *bw_base64_decode(const char *in, size_t in_len, size_t *out_len) {
    static const int8_t dec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    uint8_t *out = (uint8_t *)malloc((in_len / 4) * 3 + 4);
    if (!out) return NULL;
    size_t o = 0;
    size_t i = 0;
    // Fast 4-char -> 3-byte unrolled loop for contiguous base64 payloads (screenshots, blobs)
    while (in_len - i >= 4) {
        int8_t v0 = dec[(unsigned char)in[i]];
        int8_t v1 = dec[(unsigned char)in[i + 1]];
        int8_t v2 = dec[(unsigned char)in[i + 2]];
        int8_t v3 = dec[(unsigned char)in[i + 3]];
        if ((v0 | v1 | v2 | v3) < 0) break;
        uint32_t v = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
        out[o++] = (uint8_t)(v >> 16);
        out[o++] = (uint8_t)(v >> 8);
        out[o++] = (uint8_t)v;
        i += 4;
    }
    uint32_t acc = 0;
    int bits = 0;
    for (; i < in_len; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch == '=') break;
        int8_t v = dec[ch];
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    if (out_len) *out_len = o;
    return out;
}

static inline uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void bw_sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    size_t bit_len = len * 8;
    size_t padded = ((len + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(1, padded);
    if (!buf) return;
    memcpy(buf, data, len);
    buf[len] = 0x80;
    for (int i = 0; i < 8; i++) buf[padded - 1 - i] = (uint8_t)((bit_len >> (i * 8)) & 0xFF);
    for (size_t off = 0; off < padded; off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)buf[off + i*4] << 24) | ((uint32_t)buf[off + i*4 + 1] << 16) |
                   ((uint32_t)buf[off + i*4 + 2] << 8) | buf[off + i*4 + 3];
        }
        for (int i = 16; i < 80; i++) w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ d;            k = 0xCA62C1D6u; }
            uint32_t t = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = t;
        }
        h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
    }
    free(buf);
    uint32_t hs[5] = { h0, h1, h2, h3, h4 };
    for (int i = 0; i < 5; i++) {
        out[i*4+0] = (uint8_t)(hs[i] >> 24);
        out[i*4+1] = (uint8_t)(hs[i] >> 16);
        out[i*4+2] = (uint8_t)(hs[i] >> 8);
        out[i*4+3] = (uint8_t)(hs[i]);
    }
}
