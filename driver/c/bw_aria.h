#pragma once

#include "bw_json.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t ref_num;            // 1-based -> "e1", "e2", ...
    int64_t backend_dom_node_id;
} BwAriaRef;

typedef struct {
    char       *text_slab;      // Optional single contiguous NUL-separated buffer owning all lines[]
    char      **lines;
    size_t      line_count;
    BwAriaRef  *refs;
    size_t      ref_count;
    char       *root_title;     // RootWebArea name (document title) if present
} BwAriaSnapshot;

void bw_aria_free(BwAriaSnapshot *s);

// Exact native C port of packages/bloodwright/snapshot.js formatAriaTree(nodes, { interactive }).
int bw_aria_format(const BwJson *nodes_arr, int interactive, BwAriaSnapshot *out);
int bw_aria_format_ex(const BwJson *nodes_arr, int interactive, int base_depth, int32_t ref_start, BwAriaSnapshot *out);
int bw_aria_append(BwAriaSnapshot *dst, BwAriaSnapshot *src);

// Exact native C port of packages/bloodwright/snapshot.js diffSnapshots(prev, curr).
// Returns 1 if changed, 0 if "(no changes)". Appends formatted output into `out_text`.
int bw_aria_diff(char *const *prev, size_t prev_n,
                 char *const *curr, size_t curr_n,
                 BwBuf *out_text);

// Joins lines with '\n' into out_text.
void bw_aria_join(char *const *lines, size_t n, BwBuf *out_text);
