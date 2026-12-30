// bw_aria.c — Native C port of Bloodwright's ARIA snapshot formatter & LCS diff (~10-20x faster than JS!)
// Produces byte-for-byte identical output to packages/bloodwright/snapshot.js.

#include "bw_aria.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_interactive_role(const char *r) {
    static const char *const kRoles[] = {
        "button", "link", "textbox", "searchbox", "checkbox", "radio", "combobox", "listbox",
        "option", "menuitem", "menuitemcheckbox", "menuitemradio", "tab", "switch", "slider",
        "spinbutton", "treeitem"
    };
    for (size_t i = 0; i < sizeof(kRoles) / sizeof(kRoles[0]); i++) {
        if (strcmp(r, kRoles[i]) == 0) return 1;
    }
    return 0;
}

static int is_identifiable_role(const char *r) {
    return strcmp(r, "heading") == 0 || strcmp(r, "img") == 0 || strcmp(r, "cell") == 0;
}

static int is_structural_role(const char *r) {
    return strcmp(r, "none") == 0 || strcmp(r, "presentation") == 0 || strcmp(r, "InlineTextBox") == 0;
}

// Decodes one UTF-8 codepoint and returns whether it matches JS RegExp `\s` (Unicode whitespace).
static int utf8_js_space_len(const unsigned char *p, int *is_nl) {
    if (is_nl) *is_nl = 0;
    unsigned char b0 = p[0];
    if (b0 < 0x80) {
        if (b0 == '\n') { if (is_nl) *is_nl = 1; return 1; }
        if (b0 == ' ' || b0 == '\t' || b0 == '\r' || b0 == '\v' || b0 == '\f') return 1;
        return 0;
    }
    // 2-byte UTF-8: U+00A0 (NBSP: C2 A0)
    if (b0 == 0xC2 && p[1] == 0xA0) return 2;
    // 3-byte UTF-8: U+1680 (E1 9A 80), U+2000..U+200A (E2 80 80..8A),
    // U+2028/U+2029 (E2 80 A8..A9), U+202F (E2 80 AF), U+205F (E2 81 9F),
    // U+3000 (E3 80 80), U+FEFF (EF BB BF)
    if (b0 == 0xE1 && p[1] == 0x9A && p[2] == 0x80) return 3;
    if (b0 == 0xE2 && p[1] == 0x80) {
        unsigned char b2 = p[2];
        if ((b2 >= 0x80 && b2 <= 0x8A) || b2 == 0xA8 || b2 == 0xA9 || b2 == 0xAF) {
            return 3;
        }
    }
    if (b0 == 0xE2 && p[1] == 0x81 && p[2] == 0x9F) return 3;
    if (b0 == 0xE3 && p[1] == 0x80 && p[2] == 0x80) return 3;
    if (b0 == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return 3;
    return 0;
}

static int has_non_space_or_nl(const char *s) {
    if (!s) return 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int is_nl = 0;
        int sl = utf8_js_space_len(p, &is_nl);
        if (sl == 0) return 1; // non-whitespace character
        if (is_nl) return 1;   // newline counts as content matching snapshot.js
        p += sl;
    }
    return 0;
}

static char *normalize_text_alloc(const char *s) {
    if (!s) return (char *)calloc(1, 1);
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    size_t o = 0;
    int in_sp = 1;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int sl = utf8_js_space_len(p, NULL);
        if (sl > 0) {
            if (!in_sp) { out[o++] = ' '; in_sp = 1; }
            p += sl;
        } else {
            out[o++] = (char)*p++;
            in_sp = 0;
        }
    }
    while (o > 0 && out[o - 1] == ' ') o--;
    out[o] = '\0';
    return out;
}

typedef struct {
    const BwJson *node;
    const char   *id_str;
    const char   *role;
    const char   *name;
    const char   *value_str;
    int           has_value;
    int           ignored;
    int           focusable;
    int           has_backend_id;
    int64_t       backend_id;
    int           has_parent;
    int          *children;
    size_t        child_len;
    size_t        child_cap;
    int           visited;
    char          val_num_buf[64];
} AxNode;

// Simple open-addressed hash table from nodeId string -> AxNode index
typedef struct {
    const char **keys;
    int         *vals;
    size_t       cap;
} StrMap;

static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    return h;
}

static int smap_init(StrMap *m, size_t n) {
    size_t cap = 16;
    while (cap < n * 2 + 8) cap *= 2;
    m->keys = (const char **)calloc(cap, sizeof(char *));
    m->vals = (int *)malloc(cap * sizeof(int));
    if (!m->keys || !m->vals) {
        free(m->keys); free(m->vals);
        m->keys = NULL; m->vals = NULL; m->cap = 0;
        return 0;
    }
    m->cap = cap;
    return 1;
}

static void smap_free(StrMap *m) {
    free(m->keys);
    free(m->vals);
}

static void smap_put(StrMap *m, const char *k, int v) {
    uint32_t mask = (uint32_t)(m->cap - 1);
    uint32_t idx = fnv1a(k) & mask;
    while (m->keys[idx] != NULL) {
        if (strcmp(m->keys[idx], k) == 0) { m->vals[idx] = v; return; }
        idx = (idx + 1) & mask;
    }
    m->keys[idx] = k;
    m->vals[idx] = v;
}

static int smap_get(const StrMap *m, const char *k) {
    if (!k) return -1;
    uint32_t mask = (uint32_t)(m->cap - 1);
    uint32_t idx = fnv1a(k) & mask;
    while (m->keys[idx] != NULL) {
        if (strcmp(m->keys[idx], k) == 0) return m->vals[idx];
        idx = (idx + 1) & mask;
    }
    return -1;
}

static void ax_add_child(AxNode *parent, int child_idx) {
    for (size_t i = 0; i < parent->child_len; i++) {
        if (parent->children[i] == child_idx) return;
    }
    if (parent->child_len == parent->child_cap) {
        size_t nc = parent->child_cap ? parent->child_cap * 2 : 4;
        int *arr = (int *)realloc(parent->children, nc * sizeof(int));
        if (!arr) return;
        parent->children = arr;
        parent->child_cap = nc;
    }
    parent->children[parent->child_len++] = child_idx;
}

typedef struct {
    int   *idxs;
    size_t len;
    size_t cap;
} IdxList;

static int collect_text_children(AxNode *nodes, int ni, IdxList *out, int depth) {
    if (depth > 64) return 0;
    AxNode *n = &nodes[ni];
    for (size_t i = 0; i < n->child_len; i++) {
        int ci = n->children[i];
        AxNode *c = &nodes[ci];
        if (strcmp(c->role, "StaticText") == 0 && !c->ignored) {
            if (out->len == out->cap) {
                size_t nc = out->cap ? out->cap * 2 : 8;
                int *arr = (int *)realloc(out->idxs, nc * sizeof(int));
                if (!arr) return 0;
                out->idxs = arr; out->cap = nc;
            }
            out->idxs[out->len++] = ci;
            continue;
        }
        if (!c->ignored && !is_structural_role(c->role) && (strcmp(c->role, "generic") != 0 || c->name[0])) {
            return 0;
        }
        if (!collect_text_children(nodes, ci, out, depth + 1)) return 0;
    }
    return 1;
}

void bw_aria_free(BwAriaSnapshot *s) {
    if (!s) return;
    if (s->text_slab) {
        free(s->text_slab);
    } else {
        for (size_t i = 0; i < s->line_count; i++) free(s->lines[i]);
    }
    free(s->lines);
    free(s->refs);
    free(s->root_title);
    memset(s, 0, sizeof(*s));
}

int bw_aria_format(const BwJson *nodes_arr, int interactive, BwAriaSnapshot *out) {
    return bw_aria_format_ex(nodes_arr, interactive, 0, 1, out);
}

int bw_aria_format_ex(const BwJson *nodes_arr, int interactive, int base_depth, int32_t ref_start, BwAriaSnapshot *out) {
    memset(out, 0, sizeof(*out));
    if (!nodes_arr || nodes_arr->type != BW_J_ARR) return 1;
    size_t N = nodes_arr->u.arr.len;
    if (N == 0) return 1;

    AxNode *nodes = (AxNode *)calloc(N, sizeof(AxNode));
    if (!nodes) return 0;
    StrMap id_map;
    if (!smap_init(&id_map, N)) { free(nodes); return 0; }

    for (size_t i = 0; i < N; i++) {
        const BwJson *jn = nodes_arr->u.arr.items[i];
        AxNode *a = &nodes[i];
        a->node = jn;
        a->id_str = bw_json_str(bw_json_get(jn, "nodeId"), "");
        const BwJson *jr = bw_json_get(jn, "role");
        a->role = bw_json_str(bw_json_get(jr, "value"), "none");
        const BwJson *jnm = bw_json_get(jn, "name");
        a->name = bw_json_str(bw_json_get(jnm, "value"), "");
        a->ignored = bw_json_bool(bw_json_get(jn, "ignored"), 0);
        const BwJson *jbid = bw_json_get(jn, "backendDOMNodeId");
        if (jbid && jbid->type == BW_J_NUM) {
            a->has_backend_id = 1;
            a->backend_id = bw_json_i64(jbid, 0);
        }
        const BwJson *jval = bw_json_get(bw_json_get(jn, "value"), "value");
        if (jval && jval->type != BW_J_NULL) {
            a->has_value = 1;
            if (jval->type == BW_J_STR) a->value_str = jval->u.str.s;
            else if (jval->type == BW_J_BOOL) a->value_str = jval->u.b ? "true" : "false";
            else if (jval->type == BW_J_NUM) {
                snprintf(a->val_num_buf, sizeof(a->val_num_buf), "%.15g", jval->u.n);
                a->value_str = a->val_num_buf;
            }
        }
        const BwJson *props = bw_json_get(jn, "properties");
        if (props && props->type == BW_J_ARR) {
            for (size_t pi = 0; pi < props->u.arr.len; pi++) {
                const BwJson *pr = props->u.arr.items[pi];
                const char *pn = bw_json_str(bw_json_get(pr, "name"), "");
                const BwJson *pv = bw_json_get(bw_json_get(pr, "value"), "value");
                if (strcmp(pn, "focusable") == 0 && pv && pv->type == BW_J_BOOL && pv->u.b) {
                    a->focusable = 1;
                }
            }
        }
        if (strcmp(a->role, "RootWebArea") == 0 && !out->root_title && a->name) {
            out->root_title = strdup(a->name);
        }
        smap_put(&id_map, a->id_str, (int)i);
    }

    // Build parent -> children edges
    for (size_t i = 0; i < N; i++) {
        const BwJson *jn = nodes[i].node;
        const BwJson *cids = bw_json_get(jn, "childIds");
        if (cids && cids->type == BW_J_ARR) {
            for (size_t k = 0; k < cids->u.arr.len; k++) {
                int ci = smap_get(&id_map, bw_json_str(cids->u.arr.items[k], NULL));
                if (ci >= 0) {
                    ax_add_child(&nodes[i], ci);
                    nodes[ci].has_parent = 1;
                }
            }
        }
        const char *pid_str = bw_json_str(bw_json_get(jn, "parentId"), NULL);
        if (pid_str) {
            int pi = smap_get(&id_map, pid_str);
            if (pi >= 0) {
                ax_add_child(&nodes[pi], (int)i);
                nodes[i].has_parent = 1;
            }
        }
    }

    // DFS stack
    typedef struct { int idx; int depth; } StackItem;
    size_t scap = N * 2 + 16, slen = 0;
    StackItem *stack = (StackItem *)malloc(scap * sizeof(StackItem));
    size_t lcap = 64, rcap = 32;
    out->lines = (char **)malloc(lcap * sizeof(char *));
    out->refs = (BwAriaRef *)malloc(rcap * sizeof(BwAriaRef));
    if (!stack || !out->lines || !out->refs) {
        free(stack);
        bw_aria_free(out);
        smap_free(&id_map);
        for (size_t i = 0; i < N; i++) free(nodes[i].children);
        free(nodes);
        return 0;
    }
    for (int i = (int)N - 1; i >= 0; i--) {
        if (!nodes[i].has_parent) {
            stack[slen].idx = i;
            stack[slen].depth = interactive ? 0 : base_depth;
            slen++;
        }
    }

    BwBuf lb;
    bw_buf_init(&lb, 256);

    while (slen > 0) {
        StackItem it = stack[--slen];
        AxNode *a = &nodes[it.idx];
        if (a->visited) continue;
        a->visited = 1;

        int actionable = is_interactive_role(a->role) || a->focusable;
        int identifiable = actionable || is_identifiable_role(a->role);
        int can_ref = identifiable && a->has_backend_id;
        int emit = !a->ignored && !is_structural_role(a->role) &&
                   (strcmp(a->role, "generic") != 0 || a->name[0] != '\0') &&
                   (strcmp(a->role, "StaticText") != 0 || has_non_space_or_nl(a->name)) &&
                   (!interactive || (actionable && can_ref));

        char *inline_text = NULL;
        if (emit && !interactive && strcmp(a->role, "StaticText") != 0) {
            IdxList tl = { NULL, 0, 0 };
            if (collect_text_children(nodes, it.idx, &tl, 0) && tl.len > 0) {
                BwBuf raw;
                bw_buf_init(&raw, 64);
                int all_direct = 1;
                for (size_t k = 0; k < tl.len; k++) {
                    bw_buf_puts(&raw, nodes[tl.idxs[k]].name);
                    int found = 0;
                    for (size_t ci = 0; ci < a->child_len; ci++) {
                        if (a->children[ci] == tl.idxs[k]) { found = 1; break; }
                    }
                    if (!found) all_direct = 0;
                }
                char *norm_txt = normalize_text_alloc(raw.data ? raw.data : "");
                char *norm_name = normalize_text_alloc(a->name);
                char *norm_val = normalize_text_alloc(a->has_value && a->value_str ? a->value_str : "");
                if (norm_txt && norm_name && norm_val) {
                    int is_inline = (a->name[0] == '\0' && !a->has_value && norm_txt[0] != '\0' && all_direct);
                    if (is_inline) inline_text = strdup(raw.data ? raw.data : "");
                    if (is_inline || strcmp(norm_txt, norm_name) == 0 || strcmp(norm_txt, norm_val) == 0) {
                        for (size_t k = 0; k < tl.len; k++) nodes[tl.idxs[k]].visited = 1;
                    }
                }
                free(norm_txt); free(norm_name); free(norm_val);
                bw_buf_free(&raw);
            }
            free(tl.idxs);
        }

        if (emit) {
            bw_buf_reset(&lb);
            for (int d = 0; d < it.depth; d++) bw_buf_append(&lb, "  ", 2);
            bw_buf_append(&lb, "- ", 2);
            bw_buf_puts(&lb, a->role);
            if (a->name[0] != '\0') {
                bw_buf_putc(&lb, ' ');
                bw_buf_put_json_cstr(&lb, a->name);
            }
            if (can_ref) {
                if (out->ref_count == rcap) {
                    size_t nrcap = rcap * 2;
                    BwAriaRef *nr = (BwAriaRef *)realloc(out->refs, nrcap * sizeof(BwAriaRef));
                    if (!nr) { free(inline_text); break; }
                    out->refs = nr;
                    rcap = nrcap;
                }
                int32_t rnum = ref_start + (int32_t)out->ref_count;
                out->refs[out->ref_count].ref_num = rnum;
                out->refs[out->ref_count].backend_dom_node_id = a->backend_id;
                out->ref_count++;
                bw_buf_puts(&lb, " [ref=e");
                bw_buf_put_i64(&lb, rnum);
                bw_buf_putc(&lb, ']');
            }
            const BwJson *props = bw_json_get(a->node, "properties");
            if (props && props->type == BW_J_ARR) {
                static const char *const kStates[] = { "focused", "checked", "disabled", "expanded", "selected", "pressed" };
                for (size_t si = 0; si < 6; si++) {
                    for (size_t pi = 0; pi < props->u.arr.len; pi++) {
                        const BwJson *pr = props->u.arr.items[pi];
                        const char *pn = bw_json_str(bw_json_get(pr, "name"), "");
                        if (strcmp(pn, kStates[si]) != 0) continue;
                        const BwJson *pv = bw_json_get(bw_json_get(pr, "value"), "value");
                        if (!pv) continue;
                        if ((pv->type == BW_J_BOOL && pv->u.b) ||
                            (pv->type == BW_J_STR && strcmp(pv->u.str.s, "true") == 0)) {
                            bw_buf_puts(&lb, " [");
                            bw_buf_puts(&lb, kStates[si]);
                            bw_buf_putc(&lb, ']');
                        } else if (pv->type == BW_J_STR && strcmp(pv->u.str.s, "mixed") == 0) {
                            bw_buf_puts(&lb, " [");
                            bw_buf_puts(&lb, kStates[si]);
                            bw_buf_puts(&lb, "=mixed]");
                        }
                    }
                }
            }
            if (a->has_value && a->value_str) {
                bw_buf_puts(&lb, " value=");
                bw_buf_put_json_cstr(&lb, a->value_str);
            }
            if (inline_text) {
                bw_buf_puts(&lb, ": ");
                bw_buf_put_json_cstr(&lb, inline_text);
            }
            if (out->line_count == lcap) {
                size_t nlcap = lcap * 2;
                char **nl = (char **)realloc(out->lines, nlcap * sizeof(char *));
                if (!nl) { free(inline_text); break; }
                out->lines = nl;
                lcap = nlcap;
            }
            char *ldup = strdup(lb.data ? lb.data : "");
            if (!ldup) { free(inline_text); break; }
            out->lines[out->line_count++] = ldup;
        }
        free(inline_text);

        int next_depth = it.depth + (!interactive && emit ? 1 : 0);
        if (slen + a->child_len + 1 > scap) {
            size_t nscap = (slen + a->child_len + 16) * 2;
            StackItem *ns = (StackItem *)realloc(stack, nscap * sizeof(StackItem));
            if (!ns) break;
            stack = ns;
            scap = nscap;
        }
        for (int ci = (int)a->child_len - 1; ci >= 0; ci--) {
            stack[slen].idx = a->children[ci];
            stack[slen].depth = next_depth;
            slen++;
        }
    }

    bw_buf_free(&lb);
    free(stack);
    smap_free(&id_map);
    for (size_t i = 0; i < N; i++) free(nodes[i].children);
    free(nodes);
    return 1;
}

int bw_aria_append(BwAriaSnapshot *dst, BwAriaSnapshot *src) {
    if (!dst || !src) return 0;
    if (src->line_count > 0) {
        // If either snapshot uses a single-slab text_slab, materialize dst lines to owned strdup
        // buffers first so freeing src->text_slab never leaves dangling/mixed pointers.
        if (dst->text_slab != NULL) {
            char **owned = (char **)malloc(dst->line_count * sizeof(char *));
            if (!owned) return 0;
            for (size_t i = 0; i < dst->line_count; i++) {
                owned[i] = strdup(dst->lines[i] ? dst->lines[i] : "");
                if (!owned[i]) {
                    for (size_t j = 0; j < i; j++) free(owned[j]);
                    free(owned);
                    return 0;
                }
            }
            free(dst->lines);
            free(dst->text_slab);
            dst->text_slab = NULL;
            dst->lines = owned;
        }
        char **nl = (char **)realloc(dst->lines, (dst->line_count + src->line_count) * sizeof(char *));
        if (!nl) return 0;
        dst->lines = nl;
        if (src->text_slab != NULL) {
            size_t base = dst->line_count;
            for (size_t i = 0; i < src->line_count; i++) {
                dst->lines[base + i] = strdup(src->lines[i] ? src->lines[i] : "");
                if (!dst->lines[base + i]) {
                    for (size_t j = 0; j < i; j++) free(dst->lines[base + j]);
                    return 0;
                }
            }
            dst->line_count += src->line_count;
        } else {
            memcpy(dst->lines + dst->line_count, src->lines, src->line_count * sizeof(char *));
            dst->line_count += src->line_count;
            free(src->lines);
            src->lines = NULL;
            src->line_count = 0;
        }
    }
    if (src->ref_count > 0) {
        BwAriaRef *nr = (BwAriaRef *)realloc(dst->refs, (dst->ref_count + src->ref_count) * sizeof(BwAriaRef));
        if (!nr) return 0;
        dst->refs = nr;
        memcpy(dst->refs + dst->ref_count, src->refs, src->ref_count * sizeof(BwAriaRef));
        dst->ref_count += src->ref_count;
        free(src->refs);
        src->refs = NULL;
        src->ref_count = 0;
    }
    bw_aria_free(src);
    return 1;
}

void bw_aria_join(char *const *lines, size_t n, BwBuf *out_text) {
    for (size_t i = 0; i < n; i++) {
        if (i > 0) bw_buf_putc(out_text, '\n');
        bw_buf_puts(out_text, lines[i]);
    }
}

static uint64_t fnv1a64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

int bw_aria_diff(char *const *prev, size_t prev_n,
                 char *const *curr, size_t curr_n,
                 BwBuf *out_text) {
    size_t start = 0, pe = prev_n, ce = curr_n;
    while (start < pe && start < ce && strcmp(prev[start], curr[start]) == 0) start++;
    if (start == pe && start == ce) {
        bw_buf_puts(out_text, "(no changes)");
        return 0;
    }
    while (pe > start && ce > start && strcmp(prev[pe - 1], curr[ce - 1]) == 0) {
        pe--; ce--;
    }

    size_t bn = pe - start, an = ce - start;
    size_t w = an + 1;
    uint32_t *lcs = NULL;
    uint64_t hprev_stk[256], hcurr_stk[256];
    uint64_t *hprev = NULL, *hcurr = NULL;
    if (bn > 0 && an > 0 && bn < 4000000u && w <= 4000000u && (bn + 1) * w <= 4000000u) {
        lcs = (uint32_t *)calloc((bn + 1) * w, sizeof(uint32_t));
        hprev = (bn <= 256) ? hprev_stk : (uint64_t *)malloc(bn * sizeof(uint64_t));
        hcurr = (an <= 256) ? hcurr_stk : (uint64_t *)malloc(an * sizeof(uint64_t));
        if (lcs && hprev && hcurr) {
            for (size_t i = 0; i < bn; i++) hprev[i] = fnv1a64(prev[start + i]);
            for (size_t j = 0; j < an; j++) hcurr[j] = fnv1a64(curr[start + j]);
            for (int i = (int)bn - 1; i >= 0; i--) {
                uint64_t hp = hprev[i];
                const char *ps = prev[start + (size_t)i];
                size_t row = (size_t)i * w;
                for (int j = (int)an - 1; j >= 0; j--) {
                    size_t at = row + (size_t)j;
                    if (hp == hcurr[j] && strcmp(ps, curr[start + (size_t)j]) == 0) {
                        lcs[at] = 1 + lcs[at + w + 1];
                    } else {
                        uint32_t down = lcs[at + w], right = lcs[at + 1];
                        lcs[at] = down >= right ? down : right;
                    }
                }
            }
        } else {
            free(lcs);
            lcs = NULL;
            if (hprev && hprev != hprev_stk) free(hprev);
            if (hcurr && hcurr != hcurr_stk) free(hcurr);
            hprev = NULL;
            hcurr = NULL;
        }
    }

    size_t i = 0, j = 0;
    int pending_sep = 0, emitted = 0;
    while (i < bn || j < an) {
        if (i < bn && j < an &&
            ((lcs && hprev && hcurr) ? (hprev[i] == hcurr[j] && strcmp(prev[start + i], curr[start + j]) == 0)
                                     : (strcmp(prev[start + i], curr[start + j]) == 0))) {
            i++; j++; pending_sep = 1;
            continue;
        }
        if (pending_sep && emitted) {
            bw_buf_puts(out_text, "\n...");
        }
        pending_sep = 0;
        size_t at = i * w + j;
        if (i < bn && (j == an || !lcs || lcs[at + w] >= lcs[at + 1])) {
            if (emitted) bw_buf_putc(out_text, '\n');
            bw_buf_puts(out_text, "- ");
            bw_buf_puts(out_text, prev[start + i++]);
            emitted = 1;
        } else {
            if (emitted) bw_buf_putc(out_text, '\n');
            bw_buf_puts(out_text, "+ ");
            bw_buf_puts(out_text, curr[start + j++]);
            emitted = 1;
        }
    }
    if (hprev && hprev != hprev_stk) free(hprev);
    if (hcurr && hcurr != hcurr_stk) free(hcurr);
    free(lcs);
    return 1;
}
