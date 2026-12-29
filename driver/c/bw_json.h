#pragma once

#include <stddef.h>
#include <stdint.h>

// Growable byte/string buffer
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} BwBuf;

void bw_buf_init(BwBuf *b, size_t initial_cap);
void bw_buf_free(BwBuf *b);
void bw_buf_reset(BwBuf *b);
int  bw_buf_reserve(BwBuf *b, size_t extra);
int  bw_buf_append(BwBuf *b, const char *s, size_t n);
int  bw_buf_puts(BwBuf *b, const char *s);
int  bw_buf_putc(BwBuf *b, char c);
int  bw_buf_put_i64(BwBuf *b, int64_t v);
int  bw_buf_put_f64(BwBuf *b, double v);
int  bw_buf_put_json_str(BwBuf *b, const char *s, size_t n);
int  bw_buf_put_json_cstr(BwBuf *b, const char *s);

// Lightweight RFC-8259 JSON DOM
typedef enum {
    BW_J_NULL = 0,
    BW_J_BOOL,
    BW_J_NUM,
    BW_J_STR,
    BW_J_ARR,
    BW_J_OBJ
} BwJsonType;

typedef struct BwJson BwJson;

typedef struct {
    char   *key;
    BwJson *val;
} BwJsonKV;

struct BwJson {
    BwJsonType type;
    void      *arena; // non-NULL only on root (or detached result) owning the slab arena
    union {
        int      b;
        double   n;
        struct { char *s; size_t len; } str;
        struct { BwJson **items; size_t len; size_t cap; } arr;
        struct { BwJsonKV *pairs; size_t len; size_t cap; } obj;
    } u;
};

BwJson       *bw_json_parse(const char *src, size_t len);
void          bw_json_free(BwJson *v);
const BwJson *bw_json_get(const BwJson *obj, const char *key);
const char   *bw_json_str(const BwJson *v, const char *fallback);
int           bw_json_bool(const BwJson *v, int fallback);
int64_t       bw_json_i64(const BwJson *v, int64_t fallback);
double        bw_json_f64(const BwJson *v, double fallback);
int           bw_json_has(const BwJson *obj, const char *key);
void          bw_json_serialize(const BwJson *v, BwBuf *out);

// Base64 helpers (for WebSocket handshake & screenshot decoding)
size_t bw_base64_encode(const uint8_t *in, size_t in_len, char *out);
uint8_t *bw_base64_decode(const char *in, size_t in_len, size_t *out_len);
void   bw_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
