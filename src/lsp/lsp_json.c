#include "lsp_json.h"

#define JSMN_STATIC
#include "../../vendored/jsmn.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- LspStrBuf --------------------------------------------------------------

void lsp_sb_init(LspStrBuf *sb) {
    sb->data = NULL;
    sb->len  = 0;
    sb->cap  = 0;
    sb->oom  = false;
}

void lsp_sb_free(LspStrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len  = 0;
    sb->cap  = 0;
    sb->oom  = false;
}

static bool lsp_sb_reserve(LspStrBuf *sb, size_t extra) {
    if (sb->oom) return false;
    if (extra > SIZE_MAX - sb->len - 1) {
        sb->oom = true;
        return false;
    }
    size_t needed = sb->len + extra + 1;
    if (needed <= sb->cap) return true;
    size_t new_cap = sb->cap ? sb->cap : 128;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    char *p = realloc(sb->data, new_cap);
    if (!p) {
        sb->oom = true;
        return false;
    }
    sb->data = p;
    sb->cap  = new_cap;
    return true;
}

void lsp_sb_append_mem(LspStrBuf *sb, const char *mem, size_t n) {
    if (n == 0) return;
    if (!lsp_sb_reserve(sb, n)) return;
    memcpy(sb->data + sb->len, mem, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

void lsp_sb_append_str(LspStrBuf *sb, const char *s) {
    if (!s) return;
    lsp_sb_append_mem(sb, s, strlen(s));
}

void lsp_sb_append_char(LspStrBuf *sb, char c) {
    lsp_sb_append_mem(sb, &c, 1);
}

void lsp_sb_append_fmt(LspStrBuf *sb, const char *fmt, ...) {
    if (sb->oom) return;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        sb->oom = true;
        return;
    }
    if (!lsp_sb_reserve(sb, (size_t)n)) {
        va_end(ap2);
        return;
    }
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)n;
}

void lsp_sb_append_json_str(LspStrBuf *sb, const char *s) {
    lsp_sb_append_char(sb, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
            case '"':  lsp_sb_append_mem(sb, "\\\"", 2); break;
            case '\\': lsp_sb_append_mem(sb, "\\\\", 2); break;
            case '\b': lsp_sb_append_mem(sb, "\\b",  2); break;
            case '\f': lsp_sb_append_mem(sb, "\\f",  2); break;
            case '\n': lsp_sb_append_mem(sb, "\\n",  2); break;
            case '\r': lsp_sb_append_mem(sb, "\\r",  2); break;
            case '\t': lsp_sb_append_mem(sb, "\\t",  2); break;
            default:
                if (*p < 0x20)
                    lsp_sb_append_fmt(sb, "\\u%04x", (unsigned)*p);
                else
                    lsp_sb_append_char(sb, (char)*p);
                break;
            }
        }
    }
    lsp_sb_append_char(sb, '"');
}

char *lsp_sb_take(LspStrBuf *sb) {
    if (sb->oom) {
        lsp_sb_free(sb);
        return NULL;
    }
    if (!sb->data) {
        char *empty = malloc(1);
        if (empty) empty[0] = '\0';
        return empty;
    }
    char *out = sb->data;
    sb->data = NULL;
    sb->len  = 0;
    sb->cap  = 0;
    return out;
}

// ---- LspJsonDoc -------------------------------------------------------------

bool lsp_json_parse(LspJsonDoc *doc, const char *src, size_t len) {
    memset(doc, 0, sizeof(*doc));
    if (!src) return false;
    doc->src     = src;
    doc->src_len = len;

    int cap = 128;
    for (;;) {
        jsmntok_t *toks = realloc(doc->tokens, (size_t)cap * sizeof(jsmntok_t));
        if (!toks) {
            lsp_json_free(doc);
            return false;
        }
        doc->tokens = toks;
        doc->cap    = cap;

        jsmn_parser p;
        jsmn_init(&p);
        int r = jsmn_parse(&p, src, len, doc->tokens, (unsigned int)cap);
        if (r >= 0) {
            doc->count = r;
            return r > 0;
        }
        if (r == JSMN_ERROR_NOMEM) {
            if (cap > 1 << 22) {
                lsp_json_free(doc);
                return false;
            }
            cap *= 2;
            continue;
        }
        lsp_json_free(doc);
        return false;
    }
}

void lsp_json_free(LspJsonDoc *doc) {
    free(doc->tokens);
    memset(doc, 0, sizeof(*doc));
}

bool lsp_json_tok_is_obj(const LspJsonDoc *doc, int tok_idx) {
    return doc && tok_idx >= 0 && tok_idx < doc->count &&
           doc->tokens[tok_idx].type == JSMN_OBJECT;
}

bool lsp_json_tok_is_arr(const LspJsonDoc *doc, int tok_idx) {
    return doc && tok_idx >= 0 && tok_idx < doc->count &&
           doc->tokens[tok_idx].type == JSMN_ARRAY;
}

bool lsp_json_tok_is_str(const LspJsonDoc *doc, int tok_idx) {
    return doc && tok_idx >= 0 && tok_idx < doc->count &&
           doc->tokens[tok_idx].type == JSMN_STRING;
}

int lsp_json_tok_len(const LspJsonDoc *doc, int tok_idx) {
    if (!doc || tok_idx < 0 || tok_idx >= doc->count) return 0;
    const jsmntok_t *t = &doc->tokens[tok_idx];
    return t->end >= t->start ? t->end - t->start : 0;
}

bool lsp_json_tok_eq(const LspJsonDoc *doc, int tok_idx, const char *s) {
    if (!doc || !s || tok_idx < 0 || tok_idx >= doc->count) return false;
    const jsmntok_t *t = &doc->tokens[tok_idx];
    if (t->type != JSMN_STRING && t->type != JSMN_PRIMITIVE) return false;
    int tlen = t->end - t->start;
    return (int)strlen(s) == tlen && memcmp(doc->src + t->start, s, (size_t)tlen) == 0;
}

int lsp_json_subtree_size(const LspJsonDoc *doc, int tok_idx) {
    if (!doc || tok_idx < 0 || tok_idx >= doc->count) return 0;
    const jsmntok_t *t = &doc->tokens[tok_idx];
    if (t->type == JSMN_OBJECT) {
        int pos = tok_idx + 1;
        for (int k = 0; k < t->size && pos < doc->count; k++) {
            pos += lsp_json_subtree_size(doc, pos); // key
            pos += lsp_json_subtree_size(doc, pos); // value
        }
        return pos - tok_idx;
    }
    if (t->type == JSMN_ARRAY) {
        int pos = tok_idx + 1;
        for (int k = 0; k < t->size && pos < doc->count; k++) {
            pos += lsp_json_subtree_size(doc, pos);
        }
        return pos - tok_idx;
    }
    return 1;
}

bool lsp_json_tok_int(const LspJsonDoc *doc, int tok_idx, int64_t *out) {
    if (!doc || !out || tok_idx < 0 || tok_idx >= doc->count) return false;
    const jsmntok_t *t = &doc->tokens[tok_idx];
    if (t->type != JSMN_PRIMITIVE) return false;
    int len = t->end - t->start;
    if (len <= 0 || len >= 64) return false;
    char buf[64];
    memcpy(buf, doc->src + t->start, (size_t)len);
    buf[len] = '\0';
    if (buf[0] != '-' && (buf[0] < '0' || buf[0] > '9')) return false;
    errno = 0;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (errno != 0 || end != buf + len) return false;
    *out = (int64_t)v;
    return true;
}

bool lsp_json_tok_bool(const LspJsonDoc *doc, int tok_idx, bool *out) {
    if (!doc || !out || tok_idx < 0 || tok_idx >= doc->count) return false;
    if (lsp_json_tok_eq(doc, tok_idx, "true"))  { *out = true;  return true; }
    if (lsp_json_tok_eq(doc, tok_idx, "false")) { *out = false; return true; }
    return false;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool parse_hex4(const char *p, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(p[i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

static void append_utf8(LspStrBuf *sb, uint32_t cp) {
    char tmp[4];
    if (cp <= 0x7F) {
        tmp[0] = (char)cp;
        lsp_sb_append_mem(sb, tmp, 1);
    } else if (cp <= 0x7FF) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        lsp_sb_append_mem(sb, tmp, 2);
    } else if (cp <= 0xFFFF) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        lsp_sb_append_mem(sb, tmp, 3);
    } else if (cp <= 0x10FFFF) {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        lsp_sb_append_mem(sb, tmp, 4);
    }
}

char *lsp_json_tok_strdup(const LspJsonDoc *doc, int tok_idx) {
    if (!doc || tok_idx < 0 || tok_idx >= doc->count) return NULL;
    const jsmntok_t *t = &doc->tokens[tok_idx];
    const char *p   = doc->src + t->start;
    const char *end = doc->src + t->end;
    if (end < p) return NULL;

    LspStrBuf sb;
    lsp_sb_init(&sb);
    if (!lsp_sb_reserve(&sb, (size_t)(end - p)))
        return NULL;

    while (p < end) {
        if (*p == '\\' && p + 1 < end) {
            p++;
            switch (*p) {
            case '"':  lsp_sb_append_char(&sb, '"');  break;
            case '\\': lsp_sb_append_char(&sb, '\\'); break;
            case '/':  lsp_sb_append_char(&sb, '/');  break;
            case 'b':  lsp_sb_append_char(&sb, '\b'); break;
            case 'f':  lsp_sb_append_char(&sb, '\f'); break;
            case 'n':  lsp_sb_append_char(&sb, '\n'); break;
            case 'r':  lsp_sb_append_char(&sb, '\r'); break;
            case 't':  lsp_sb_append_char(&sb, '\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (p + 4 < end && parse_hex4(p + 1, &cp)) {
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 < end &&
                        p[1] == '\\' && p[2] == 'u') {
                        uint32_t low = 0;
                        if (parse_hex4(p + 3, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            p += 6;
                        }
                    }
                    append_utf8(&sb, cp);
                } else {
                    lsp_sb_append_char(&sb, 'u');
                }
                break;
            }
            default:
                lsp_sb_append_char(&sb, *p);
                break;
            }
            p++;
        } else {
            lsp_sb_append_char(&sb, *p++);
        }
    }
    return lsp_sb_take(&sb);
}

int lsp_json_obj_get(const LspJsonDoc *doc, int obj_idx, const char *key) {
    if (!doc || !key || obj_idx < 0 || obj_idx >= doc->count) return -1;
    const jsmntok_t *obj = &doc->tokens[obj_idx];
    if (obj->type != JSMN_OBJECT) return -1;
    int pos = obj_idx + 1;
    for (int k = 0; k < obj->size && pos < doc->count; k++) {
        int val_idx = pos + lsp_json_subtree_size(doc, pos);
        if (val_idx >= doc->count) return -1;
        if (lsp_json_tok_eq(doc, pos, key))
            return val_idx;
        pos = val_idx + lsp_json_subtree_size(doc, val_idx);
    }
    return -1;
}

int lsp_json_arr_len(const LspJsonDoc *doc, int arr_idx) {
    if (!doc || arr_idx < 0 || arr_idx >= doc->count) return 0;
    const jsmntok_t *arr = &doc->tokens[arr_idx];
    return arr->type == JSMN_ARRAY ? arr->size : 0;
}

int lsp_json_arr_get(const LspJsonDoc *doc, int arr_idx, int elem_idx) {
    if (!doc || arr_idx < 0 || arr_idx >= doc->count) return -1;
    const jsmntok_t *arr = &doc->tokens[arr_idx];
    if (arr->type != JSMN_ARRAY || elem_idx < 0 || elem_idx >= arr->size) return -1;
    int pos = arr_idx + 1;
    for (int k = 0; k < elem_idx && pos < doc->count; k++) {
        pos += lsp_json_subtree_size(doc, pos);
    }
    return pos < doc->count ? pos : -1;
}
