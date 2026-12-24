#include "lsp_protocol.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

// ---- Content-Length framing -------------------------------------------------

void lsp_frame_buf_init(LspFrameBuf *fb) {
    fb->data = NULL;
    fb->len  = 0;
    fb->cap  = 0;
}

void lsp_frame_buf_free(LspFrameBuf *fb) {
    free(fb->data);
    fb->data = NULL;
    fb->len  = 0;
    fb->cap  = 0;
}

bool lsp_frame_buf_push(LspFrameBuf *fb, const char *bytes, size_t n) {
    if (n == 0) return true;
    if (!bytes) return false;
    if (n > SIZE_MAX - fb->len - 1) return false;
    size_t needed = fb->len + n + 1;
    if (needed > fb->cap) {
        size_t new_cap = fb->cap ? fb->cap : 4096;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2) {
                new_cap = needed;
                break;
            }
            new_cap *= 2;
        }
        char *p = realloc(fb->data, new_cap);
        if (!p) return false;
        fb->data = p;
        fb->cap  = new_cap;
    }
    memcpy(fb->data + fb->len, bytes, n);
    fb->len += n;
    fb->data[fb->len] = '\0';
    return true;
}

static bool parse_content_length(const char *hdr, size_t hdr_len, size_t *out_len) {
    const char *p   = hdr;
    const char *end = hdr + hdr_len;
    while (p < end) {
        const char *line_end = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = line_end ? (size_t)(line_end - p) : (size_t)(end - p);
        if (line_len > 0 && p[line_len - 1] == '\r')
            line_len--;

        static const char key[] = "content-length:";
        size_t klen = sizeof(key) - 1;
        if (line_len >= klen && strncasecmp(p, key, klen) == 0) {
            const char *v = p + klen;
            const char *vend = p + line_len;
            while (v < vend && (*v == ' ' || *v == '\t')) v++;
            if (v >= vend || !isdigit((unsigned char)*v)) return false;
            size_t val = 0;
            while (v < vend && isdigit((unsigned char)*v)) {
                size_t digit = (size_t)(*v - '0');
                if (val > (SIZE_MAX - digit) / 10) return false;
                val = val * 10 + digit;
                v++;
            }
            while (v < vend && (*v == ' ' || *v == '\t')) v++;
            if (v != vend) return false;
            *out_len = val;
            return true;
        }
        if (!line_end) break;
        p = line_end + 1;
    }
    return false;
}

static void frame_buf_consume(LspFrameBuf *fb, size_t n) {
    if (n >= fb->len) {
        fb->len = 0;
        if (fb->data) fb->data[0] = '\0';
        return;
    }
    memmove(fb->data, fb->data + n, fb->len - n);
    fb->len -= n;
    fb->data[fb->len] = '\0';
}

char *lsp_frame_buf_pop(LspFrameBuf *fb, size_t *out_len) {
    while (fb->len > 0) {
        const char *sep = NULL;
        size_t sep_len = 0;
        for (size_t i = 0; i + 3 < fb->len; i++) {
            if (fb->data[i] == '\r' && fb->data[i + 1] == '\n' &&
                fb->data[i + 2] == '\r' && fb->data[i + 3] == '\n') {
                sep = fb->data + i;
                sep_len = 4;
                break;
            }
        }
        if (!sep) return NULL;

        size_t hdr_len = (size_t)(sep - fb->data);
        size_t content_len = 0;
        if (!parse_content_length(fb->data, hdr_len, &content_len)) {
            // Discard malformed header block and try next frame.
            frame_buf_consume(fb, hdr_len + sep_len);
            continue;
        }
        if (content_len > SIZE_MAX - (hdr_len + sep_len))
            return NULL;
        size_t total = hdr_len + sep_len + content_len;
        if (fb->len < total)
            return NULL;

        char *body = malloc(content_len + 1);
        if (!body) return NULL;
        memcpy(body, fb->data + hdr_len + sep_len, content_len);
        body[content_len] = '\0';
        if (out_len) *out_len = content_len;
        frame_buf_consume(fb, total);
        return body;
    }
    return NULL;
}

char *lsp_frame_encode(const char *json, size_t json_len, size_t *out_len) {
    if (!json) return NULL;
    char hdr[64];
    int hlen = snprintf(hdr, sizeof(hdr), "Content-Length: %zu\r\n\r\n", json_len);
    if (hlen < 0) return NULL;
    size_t total = (size_t)hlen + json_len;
    char *out = malloc(total + 1);
    if (!out) return NULL;
    memcpy(out, hdr, (size_t)hlen);
    memcpy(out + hlen, json, json_len);
    out[total] = '\0';
    if (out_len) *out_len = total;
    return out;
}

// ---- URI <-> path -----------------------------------------------------------

static bool is_uri_unreserved(unsigned char c) {
    return isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
}

char *lsp_path_to_uri(const char *abs_path) {
    if (!abs_path || abs_path[0] == '\0') return NULL;
    static const char hex[] = "0123456789ABCDEF";
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "file://");
    if (abs_path[0] != '/')
        lsp_sb_append_char(&sb, '/');
    for (const unsigned char *p = (const unsigned char *)abs_path; *p; p++) {
        // Keep Windows drive letter colon unencoded (e.g. C:).
        if (is_uri_unreserved(*p) || (*p == ':' && p == (const unsigned char *)abs_path + 1)) {
            lsp_sb_append_char(&sb, (char)*p);
        } else {
            char enc[3] = { '%', hex[*p >> 4], hex[*p & 0x0F] };
            lsp_sb_append_mem(&sb, enc, 3);
        }
    }
    return lsp_sb_take(&sb);
}

static int from_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

char *lsp_uri_to_path(const char *uri) {
    if (!uri) return NULL;
    static const char prefix[] = "file://";
    size_t plen = sizeof(prefix) - 1;
    if (strncmp(uri, prefix, plen) != 0) return NULL;

    const char *p = uri + plen;
    if (strncmp(p, "localhost/", 10) == 0)
        p += 9;

    LspStrBuf sb;
    lsp_sb_init(&sb);
    while (*p) {
        if (*p == '%' && p[1] && p[2]) {
            int hi = from_hex(p[1]);
            int lo = from_hex(p[2]);
            if (hi >= 0 && lo >= 0) {
                lsp_sb_append_char(&sb, (char)((hi << 4) | lo));
                p += 3;
                continue;
            }
        }
        lsp_sb_append_char(&sb, *p++);
    }
    return lsp_sb_take(&sb);
}

// ---- UTF-16 <-> UTF-8 byte offsets ------------------------------------------

static size_t utf8_next_char(const char *s, size_t len, size_t pos, uint32_t *out_cp) {
    if (pos >= len) return len;
    unsigned char b0 = (unsigned char)s[pos];
    if (b0 < 0x80) {
        if (out_cp) *out_cp = b0;
        return pos + 1;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 1 < len) {
        if (out_cp) *out_cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)((unsigned char)s[pos + 1] & 0x3F);
        return pos + 2;
    }
    if ((b0 & 0xF0) == 0xE0 && pos + 2 < len) {
        if (out_cp) {
            *out_cp = ((uint32_t)(b0 & 0x0F) << 12) |
                      ((uint32_t)((unsigned char)s[pos + 1] & 0x3F) << 6) |
                      (uint32_t)((unsigned char)s[pos + 2] & 0x3F);
        }
        return pos + 3;
    }
    if ((b0 & 0xF8) == 0xF0 && pos + 3 < len) {
        if (out_cp) {
            *out_cp = ((uint32_t)(b0 & 0x07) << 18) |
                      ((uint32_t)((unsigned char)s[pos + 1] & 0x3F) << 12) |
                      ((uint32_t)((unsigned char)s[pos + 2] & 0x3F) << 6) |
                      (uint32_t)((unsigned char)s[pos + 3] & 0x3F);
        }
        return pos + 4;
    }
    if (out_cp) *out_cp = b0;
    return pos + 1;
}

uint32_t lsp_utf8_byte_to_utf16_col(const char *line, size_t line_len, size_t byte_col) {
    if (!line) return 0;
    if (byte_col > line_len) byte_col = line_len;
    size_t pos = 0;
    uint32_t u16 = 0;
    while (pos < byte_col) {
        uint32_t cp = 0;
        size_t next = utf8_next_char(line, line_len, pos, &cp);
        if (next > byte_col) break;
        u16 += (cp > 0xFFFF) ? 2u : 1u;
        pos = next;
    }
    return u16;
}

size_t lsp_utf16_col_to_utf8_byte(const char *line, size_t line_len, uint32_t utf16_col) {
    if (!line) return 0;
    size_t pos = 0;
    uint32_t u16 = 0;
    while (pos < line_len && u16 < utf16_col) {
        uint32_t cp = 0;
        size_t next = utf8_next_char(line, line_len, pos, &cp);
        uint32_t width = (cp > 0xFFFF) ? 2u : 1u;
        if (u16 + width > utf16_col) break;
        u16 += width;
        pos = next;
    }
    return pos;
}

size_t lsp_line_col_to_byte(const char *text, size_t text_len, uint32_t line0, uint32_t utf16_col) {
    if (!text) return 0;
    size_t pos = 0;
    uint32_t cur_line = 0;
    while (pos < text_len && cur_line < line0) {
        if (text[pos] == '\n') cur_line++;
        pos++;
    }
    size_t line_start = pos;
    size_t line_end = line_start;
    while (line_end < text_len && text[line_end] != '\n')
        line_end++;
    if (line_end > line_start && text[line_end - 1] == '\r')
        line_end--;
    return line_start + lsp_utf16_col_to_utf8_byte(text + line_start, line_end - line_start, utf16_col);
}

void lsp_byte_to_line_col(const char *text, size_t text_len, size_t byte_pos,
                          uint32_t *out_line0, uint32_t *out_utf16_col) {
    if (out_line0) *out_line0 = 0;
    if (out_utf16_col) *out_utf16_col = 0;
    if (!text) return;
    if (byte_pos > text_len) byte_pos = text_len;

    uint32_t line0 = 0;
    size_t line_start = 0;
    for (size_t i = 0; i < byte_pos; i++) {
        if (text[i] == '\n') {
            line0++;
            line_start = i + 1;
        }
    }
    if (out_line0) *out_line0 = line0;
    if (out_utf16_col) {
        *out_utf16_col = lsp_utf8_byte_to_utf16_col(
            text + line_start, byte_pos - line_start, byte_pos - line_start);
    }
}

// ---- Language / root / cmdline helpers --------------------------------------

const char *lsp_file_extension(const char *file_path) {
    if (!file_path) return "";
    const char *slash = strrchr(file_path, '/');
    const char *base  = slash ? slash + 1 : file_path;
    const char *dot   = strrchr(base, '.');
    if (!dot || dot == base || !dot[1]) return "";
    return dot + 1;
}

const char *lsp_infer_language_id(const char *file_path) {
    const char *ext = lsp_file_extension(file_path);
    if (!ext[0]) return "plaintext";

    static const struct { const char *ext; const char *lang; } map[] = {
        { "c",    "c" },
        { "h",    "c" },
        { "cc",   "cpp" },
        { "cpp",  "cpp" },
        { "cxx",  "cpp" },
        { "hpp",  "cpp" },
        { "hh",   "cpp" },
        { "hxx",  "cpp" },
        { "m",    "objective-c" },
        { "mm",   "objective-cpp" },
        { "py",   "python" },
        { "rs",   "rust" },
        { "go",   "go" },
        { "js",   "javascript" },
        { "mjs",  "javascript" },
        { "cjs",  "javascript" },
        { "jsx",  "javascriptreact" },
        { "ts",   "typescript" },
        { "mts",  "typescript" },
        { "cts",  "typescript" },
        { "tsx",  "typescriptreact" },
        { "scm",  "scheme" },
        { "sld",  "scheme" },
        { "json", "json" },
        { "lua",  "lua" },
        { "sh",   "shellscript" },
        { "md",   "markdown" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(ext, map[i].ext) == 0)
            return map[i].lang;
    }
    return "plaintext";
}

static bool dir_has_marker(const char *dir) {
    static const char *const markers[] = {
        ".git",
        "compile_commands.json",
        "CMakeLists.txt",
        "pyproject.toml",
        "Cargo.toml",
        "go.mod",
    };
    size_t dlen = strlen(dir);
    for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
        size_t mlen = strlen(markers[i]);
        char *probe = malloc(dlen + 1 + mlen + 1);
        if (!probe) return false;
        memcpy(probe, dir, dlen);
        probe[dlen] = '/';
        memcpy(probe + dlen + 1, markers[i], mlen + 1);
        struct stat st;
        bool exists = (stat(probe, &st) == 0);
        free(probe);
        if (exists) return true;
    }
    return false;
}

bool lsp_detect_root(const char *file_path, const char *cwd, char *out_buf, size_t out_size) {
    if (!out_buf || out_size == 0) return false;
    out_buf[0] = '\0';

    if (file_path && file_path[0]) {
        char *dir = strdup(file_path);
        if (dir) {
            char *slash = strrchr(dir, '/');
            if (slash) {
                if (slash == dir) slash[1] = '\0';
                else *slash = '\0';

                for (;;) {
                    if (dir_has_marker(dir)) {
                        snprintf(out_buf, out_size, "%s", dir);
                        free(dir);
                        return true;
                    }
                    if (strcmp(dir, "/") == 0) break;
                    char *parent = strrchr(dir, '/');
                    if (!parent) break;
                    if (parent == dir) parent[1] = '\0';
                    else *parent = '\0';
                }
            }
            free(dir);
        }
    }

    if (cwd && cwd[0]) {
        snprintf(out_buf, out_size, "%s", cwd);
        return true;
    }
    return false;
}

bool lsp_split_cmdline(const char *cmdline, int *out_argc, char ***out_argv) {
    if (!cmdline || !out_argc || !out_argv) return false;
    *out_argc = 0;
    *out_argv = NULL;

    char **argv = NULL;
    int argc = 0;
    int cap  = 0;

    const char *p = cmdline;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        LspStrBuf tok;
        lsp_sb_init(&tok);
        char quote = 0;
        while (*p && (quote || !isspace((unsigned char)*p))) {
            if (!quote && (*p == '\'' || *p == '"')) {
                quote = *p++;
                continue;
            }
            if (quote && *p == quote) {
                quote = 0;
                p++;
                continue;
            }
            if (*p == '\\' && quote != '\'' && p[1]) {
                p++;
            }
            lsp_sb_append_char(&tok, *p++);
        }
        char *s = lsp_sb_take(&tok);
        if (!s) {
            lsp_free_argv(argc, argv);
            return false;
        }
        if (argc + 2 > cap) {
            int new_cap = cap ? cap * 2 : 8;
            char **np = realloc(argv, (size_t)new_cap * sizeof(char *));
            if (!np) {
                free(s);
                lsp_free_argv(argc, argv);
                return false;
            }
            argv = np;
            cap  = new_cap;
        }
        argv[argc++] = s;
        argv[argc]   = NULL;
    }

    if (argc == 0) {
        free(argv);
        return false;
    }
    *out_argc = argc;
    *out_argv = argv;
    return true;
}

void lsp_free_argv(int argc, char **argv) {
    if (!argv) return;
    for (int i = 0; i < argc; i++)
        free(argv[i]);
    free(argv);
}

// ---- Outgoing JSON-RPC builders ---------------------------------------------

char *lsp_build_initialize(int id, const char *root_uri, int pid) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_fmt(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"initialize\",\"params\":{", id);
    if (pid > 0)
        lsp_sb_append_fmt(&sb, "\"processId\":%d,", pid);
    else
        lsp_sb_append_str(&sb, "\"processId\":null,");
    lsp_sb_append_str(&sb, "\"rootUri\":");
    if (root_uri)
        lsp_sb_append_json_str(&sb, root_uri);
    else
        lsp_sb_append_str(&sb, "null");
    lsp_sb_append_str(&sb,
        ",\"capabilities\":{"
        "\"textDocument\":{"
        "\"synchronization\":{\"didSave\":true,\"dynamicRegistration\":false},"
        "\"hover\":{\"contentFormat\":[\"plaintext\",\"markdown\"]},"
        "\"definition\":{\"linkSupport\":true},"
        "\"publishDiagnostics\":{}"
        "}"
        "}}}");
    return lsp_sb_take(&sb);
}

char *lsp_build_initialized(void) {
    return strdup("{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}");
}

char *lsp_build_did_open(const char *uri, const char *language_id, int version, const char *text) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":");
    lsp_sb_append_json_str(&sb, uri);
    lsp_sb_append_str(&sb, ",\"languageId\":");
    lsp_sb_append_json_str(&sb, language_id ? language_id : "plaintext");
    lsp_sb_append_fmt(&sb, ",\"version\":%d,\"text\":", version);
    lsp_sb_append_json_str(&sb, text ? text : "");
    lsp_sb_append_str(&sb, "}}}");
    return lsp_sb_take(&sb);
}

char *lsp_build_did_change_full(const char *uri, int version, const char *text) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":");
    lsp_sb_append_json_str(&sb, uri);
    lsp_sb_append_fmt(&sb, ",\"version\":%d},\"contentChanges\":[{\"text\":", version);
    lsp_sb_append_json_str(&sb, text ? text : "");
    lsp_sb_append_str(&sb, "}]}}");
    return lsp_sb_take(&sb);
}

char *lsp_build_did_save(const char *uri, const char *text) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didSave\",\"params\":{\"textDocument\":{\"uri\":");
    lsp_sb_append_json_str(&sb, uri);
    lsp_sb_append_char(&sb, '}');
    if (text) {
        lsp_sb_append_str(&sb, ",\"text\":");
        lsp_sb_append_json_str(&sb, text);
    }
    lsp_sb_append_str(&sb, "}}");
    return lsp_sb_take(&sb);
}

char *lsp_build_did_close(const char *uri) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didClose\",\"params\":{\"textDocument\":{\"uri\":");
    lsp_sb_append_json_str(&sb, uri);
    lsp_sb_append_str(&sb, "}}}");
    return lsp_sb_take(&sb);
}

static char *build_pos_request(int id, const char *method, const char *uri, uint32_t line0, uint32_t char16) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_fmt(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":", id);
    lsp_sb_append_json_str(&sb, method);
    lsp_sb_append_str(&sb, ",\"params\":{\"textDocument\":{\"uri\":");
    lsp_sb_append_json_str(&sb, uri);
    lsp_sb_append_fmt(&sb, "},\"position\":{\"line\":%u,\"character\":%u}}}", line0, char16);
    return lsp_sb_take(&sb);
}

char *lsp_build_hover(int id, const char *uri, uint32_t line0, uint32_t char16) {
    return build_pos_request(id, "textDocument/hover", uri, line0, char16);
}

char *lsp_build_definition(int id, const char *uri, uint32_t line0, uint32_t char16) {
    return build_pos_request(id, "textDocument/definition", uri, line0, char16);
}

char *lsp_build_shutdown(int id) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_fmt(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"shutdown\",\"params\":null}", id);
    return lsp_sb_take(&sb);
}

char *lsp_build_exit(void) {
    return strdup("{\"jsonrpc\":\"2.0\",\"method\":\"exit\",\"params\":null}");
}

char *lsp_build_null_response(int64_t id) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_fmt(&sb, "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":null}", (long long)id);
    return lsp_sb_take(&sb);
}

// ---- Message parsers --------------------------------------------------------

static bool parse_position(const LspJsonDoc *doc, int pos_idx, uint32_t *line_out, uint32_t *char_out) {
    if (pos_idx < 0) return false;
    int line_idx = lsp_json_obj_get(doc, pos_idx, "line");
    int char_idx = lsp_json_obj_get(doc, pos_idx, "character");
    int64_t line = 0, ch = 0;
    if (!lsp_json_tok_int(doc, line_idx, &line) || !lsp_json_tok_int(doc, char_idx, &ch))
        return false;
    *line_out = line > 0 ? (uint32_t)line : 0u;
    *char_out = ch   > 0 ? (uint32_t)ch   : 0u;
    return true;
}

bool lsp_parse_diagnostics_params(const LspJsonDoc *doc, int params_idx,
                                  LspDiagnosticsResult *out) {
    memset(out, 0, sizeof(*out));
    if (!doc || params_idx < 0) return false;

    int uri_idx = lsp_json_obj_get(doc, params_idx, "uri");
    if (uri_idx < 0) return false;
    out->uri = lsp_json_tok_strdup(doc, uri_idx);
    if (!out->uri) return false;

    int arr_idx = lsp_json_obj_get(doc, params_idx, "diagnostics");
    int n = lsp_json_arr_len(doc, arr_idx);
    if (n <= 0) return true;

    out->items = calloc((size_t)n, sizeof(LspDiagnostic));
    if (!out->items) {
        lsp_free_diagnostics_result(out);
        return false;
    }

    size_t count = 0;
    for (int i = 0; i < n; i++) {
        int d_idx = lsp_json_arr_get(doc, arr_idx, i);
        if (d_idx < 0) continue;
        int range_idx = lsp_json_obj_get(doc, d_idx, "range");
        int start_idx = lsp_json_obj_get(doc, range_idx, "start");
        int end_idx   = lsp_json_obj_get(doc, range_idx, "end");
        LspDiagnostic *d = &out->items[count];
        if (!parse_position(doc, start_idx, &d->start_line, &d->start_char))
            continue;
        if (!parse_position(doc, end_idx, &d->end_line, &d->end_char)) {
            d->end_line = d->start_line;
            d->end_char = d->start_char + 1;
        }
        int64_t sev = 1;
        int sev_idx = lsp_json_obj_get(doc, d_idx, "severity");
        if (sev_idx >= 0) lsp_json_tok_int(doc, sev_idx, &sev);
        d->severity = (sev >= 1 && sev <= 4) ? (int)sev : 1;

        int msg_idx = lsp_json_obj_get(doc, d_idx, "message");
        d->message = msg_idx >= 0 ? lsp_json_tok_strdup(doc, msg_idx) : strdup("");
        if (!d->message) continue;
        count++;
    }
    out->count = count;
    return true;
}

void lsp_free_diagnostics_result(LspDiagnosticsResult *res) {
    if (!res) return;
    free(res->uri);
    for (size_t i = 0; i < res->count; i++)
        free(res->items[i].message);
    free(res->items);
    memset(res, 0, sizeof(*res));
}

static void append_hover_item(LspStrBuf *sb, const LspJsonDoc *doc, int idx) {
    if (idx < 0 || idx >= doc->count) return;
    const jsmntok_t *t = &doc->tokens[idx];
    if (t->type == JSMN_STRING) {
        char *s = lsp_json_tok_strdup(doc, idx);
        if (s && s[0]) {
            if (sb->len > 0) lsp_sb_append_str(sb, "\n\n");
            lsp_sb_append_str(sb, s);
        }
        free(s);
    } else if (t->type == JSMN_OBJECT) {
        int val_idx = lsp_json_obj_get(doc, idx, "value");
        if (val_idx >= 0 && doc->tokens[val_idx].type == JSMN_STRING) {
            char *s = lsp_json_tok_strdup(doc, val_idx);
            if (s && s[0]) {
                if (sb->len > 0) lsp_sb_append_str(sb, "\n\n");
                lsp_sb_append_str(sb, s);
            }
            free(s);
        }
    }
}

static char *trim_whitespace_inplace(char *s) {
    if (!s) return NULL;
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) start++;
    size_t len = strlen(s + start);
    while (len > 0 && isspace((unsigned char)s[start + len - 1])) len--;
    if (len == 0) {
        free(s);
        return NULL;
    }
    if (start > 0) memmove(s, s + start, len);
    s[len] = '\0';
    return s;
}

char *lsp_parse_hover_result(const LspJsonDoc *doc, int result_idx) {
    if (!doc || result_idx < 0 || result_idx >= doc->count) return NULL;
    if (doc->tokens[result_idx].type != JSMN_OBJECT) return NULL;

    int contents_idx = lsp_json_obj_get(doc, result_idx, "contents");
    if (contents_idx < 0 || contents_idx >= doc->count) return NULL;

    LspStrBuf sb;
    lsp_sb_init(&sb);
    const jsmntok_t *ct = &doc->tokens[contents_idx];
    if (ct->type == JSMN_ARRAY) {
        int n = lsp_json_arr_len(doc, contents_idx);
        for (int i = 0; i < n; i++)
            append_hover_item(&sb, doc, lsp_json_arr_get(doc, contents_idx, i));
    } else {
        append_hover_item(&sb, doc, contents_idx);
    }
    return trim_whitespace_inplace(lsp_sb_take(&sb));
}

static bool parse_single_location(const LspJsonDoc *doc, int obj_idx, LspLocation *out) {
    if (obj_idx < 0 || obj_idx >= doc->count) return false;
    if (doc->tokens[obj_idx].type != JSMN_OBJECT) return false;

    // LocationLink has targetUri + targetSelectionRange/targetRange
    int uri_idx = lsp_json_obj_get(doc, obj_idx, "targetUri");
    int range_idx = -1;
    if (uri_idx >= 0) {
        range_idx = lsp_json_obj_get(doc, obj_idx, "targetSelectionRange");
        if (range_idx < 0)
            range_idx = lsp_json_obj_get(doc, obj_idx, "targetRange");
    } else {
        // Plain Location has uri + range
        uri_idx   = lsp_json_obj_get(doc, obj_idx, "uri");
        range_idx = lsp_json_obj_get(doc, obj_idx, "range");
    }
    if (uri_idx < 0 || range_idx < 0) return false;

    int start_idx = lsp_json_obj_get(doc, range_idx, "start");
    uint32_t line = 0, ch = 0;
    if (!parse_position(doc, start_idx, &line, &ch)) return false;

    char *uri = lsp_json_tok_strdup(doc, uri_idx);
    if (!uri) return false;

    out->uri       = uri;
    out->line      = line;
    out->character = ch;
    return true;
}

bool lsp_parse_definition_result(const LspJsonDoc *doc, int result_idx,
                                 LspLocation *out) {
    memset(out, 0, sizeof(*out));
    if (!doc || result_idx < 0 || result_idx >= doc->count) return false;

    const jsmntok_t *rt = &doc->tokens[result_idx];
    if (rt->type == JSMN_OBJECT)
        return parse_single_location(doc, result_idx, out);
    if (rt->type == JSMN_ARRAY) {
        int n = lsp_json_arr_len(doc, result_idx);
        for (int i = 0; i < n; i++) {
            int item_idx = lsp_json_arr_get(doc, result_idx, i);
            if (parse_single_location(doc, item_idx, out))
                return true;
        }
    }
    return false;
}

void lsp_free_location(LspLocation *loc) {
    if (!loc) return;
    free(loc->uri);
    memset(loc, 0, sizeof(*loc));
}
