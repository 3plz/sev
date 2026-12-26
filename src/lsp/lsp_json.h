#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Growable dynamic string buffer for building JSON-RPC payloads.
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    bool   oom;
} LspStrBuf;

void lsp_sb_init(LspStrBuf *sb);
void lsp_sb_free(LspStrBuf *sb);
void lsp_sb_append_mem(LspStrBuf *sb, const char *mem, size_t n);
void lsp_sb_append_str(LspStrBuf *sb, const char *s);
void lsp_sb_append_char(LspStrBuf *sb, char c);
void lsp_sb_append_fmt(LspStrBuf *sb, const char *fmt, ...);
// Appends s wrapped in double quotes with JSON escaping.
void lsp_sb_append_json_str(LspStrBuf *sb, const char *s);
// Transfers ownership of internal NUL-terminated buffer to caller (NULL on OOM).
char *lsp_sb_take(LspStrBuf *sb);

struct jsmntok;

// Parsed JSON document backed by jsmn with dynamically resized token array.
typedef struct {
    const char     *src;
    size_t          src_len;
    struct jsmntok *tokens;
    int             count;
    int             cap;
} LspJsonDoc;

bool lsp_json_parse(LspJsonDoc *doc, const char *src, size_t len);
void lsp_json_free(LspJsonDoc *doc);

bool lsp_json_tok_is_obj(const LspJsonDoc *doc, int tok_idx);
bool lsp_json_tok_is_arr(const LspJsonDoc *doc, int tok_idx);
bool lsp_json_tok_is_str(const LspJsonDoc *doc, int tok_idx);
int  lsp_json_tok_len(const LspJsonDoc *doc, int tok_idx);
bool lsp_json_tok_eq(const LspJsonDoc *doc, int tok_idx, const char *s);
int  lsp_json_subtree_size(const LspJsonDoc *doc, int tok_idx);
bool lsp_json_tok_int(const LspJsonDoc *doc, int tok_idx, int64_t *out);
bool lsp_json_tok_bool(const LspJsonDoc *doc, int tok_idx, bool *out);
// Returns malloc'd unescaped string (handles \n, \r, \t, \", \\, \/, \b, \f, \uXXXX).
// Caller must free(). Returns NULL if tok_idx is not a string or on OOM.
char *lsp_json_tok_strdup(const LspJsonDoc *doc, int tok_idx);
// Returns value token index for key in object tok obj_idx, or -1 if missing.
int  lsp_json_obj_get(const LspJsonDoc *doc, int obj_idx, const char *key);
// Returns number of elements in array tok arr_idx, or 0 if not an array.
int  lsp_json_arr_len(const LspJsonDoc *doc, int arr_idx);
// Returns token index of element elem_idx inside array tok arr_idx, or -1.
int  lsp_json_arr_get(const LspJsonDoc *doc, int arr_idx, int elem_idx);
