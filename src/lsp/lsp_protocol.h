#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lsp_json.h"

// ---- Content-Length framing -------------------------------------------------

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} LspFrameBuf;

void lsp_frame_buf_init(LspFrameBuf *fb);
void lsp_frame_buf_free(LspFrameBuf *fb);
bool lsp_frame_buf_push(LspFrameBuf *fb, const char *bytes, size_t n);
// Pops one complete JSON body if available. Returns malloc'd NUL-terminated string
// (and writes its byte length to *out_len if non-NULL), or NULL if incomplete.
char *lsp_frame_buf_pop(LspFrameBuf *fb, size_t *out_len);
// Encodes json into "Content-Length: N\r\n\r\n<json>". Returns malloc'd buffer.
char *lsp_frame_encode(const char *json, size_t json_len, size_t *out_len);

// ---- URI <-> path -----------------------------------------------------------

// Converts an absolute path to a file:// URI (percent-encoding reserved bytes).
// Caller must free().
char *lsp_path_to_uri(const char *abs_path);
// Converts a file:// URI to a local path. Returns NULL if not a file:// URI.
// Caller must free().
char *lsp_uri_to_path(const char *uri);

// ---- UTF-16 <-> UTF-8 byte offsets ------------------------------------------

uint32_t lsp_utf8_byte_to_utf16_col(const char *line, size_t line_len, size_t byte_col);
size_t   lsp_utf16_col_to_utf8_byte(const char *line, size_t line_len, uint32_t utf16_col);
size_t   lsp_line_col_to_byte(const char *text, size_t text_len, uint32_t line0, uint32_t utf16_col);
void     lsp_byte_to_line_col(const char *text, size_t text_len, size_t byte_pos,
                              uint32_t *out_line0, uint32_t *out_utf16_col);

// ---- Language / root / cmdline helpers --------------------------------------

const char *lsp_file_extension(const char *file_path);
const char *lsp_infer_language_id(const char *file_path);
// Walks parent directories from file_path looking for project markers, falling back to cwd.
bool lsp_detect_root(const char *file_path, const char *cwd, char *out_buf, size_t out_size);
// Splits a command string (respecting single/double quotes and backslash escapes) into argv.
// Caller must free via lsp_free_argv(argc, argv).
bool lsp_split_cmdline(const char *cmdline, int *out_argc, char ***out_argv);
void lsp_free_argv(int argc, char **argv);

// ---- Outgoing JSON-RPC builders (caller must free) --------------------------

char *lsp_build_initialize(int id, const char *root_uri, int pid);
char *lsp_build_initialized(void);
char *lsp_build_did_open(const char *uri, const char *language_id, int version, const char *text);
char *lsp_build_did_change_full(const char *uri, int version, const char *text);
char *lsp_build_did_save(const char *uri, const char *text);
char *lsp_build_did_close(const char *uri);
char *lsp_build_hover(int id, const char *uri, uint32_t line0, uint32_t char16);
char *lsp_build_definition(int id, const char *uri, uint32_t line0, uint32_t char16);
char *lsp_build_shutdown(int id);
char *lsp_build_exit(void);
char *lsp_build_null_response(int64_t id);

// ---- Parsed message types ---------------------------------------------------

typedef struct {
    uint32_t start_line;
    uint32_t start_char;
    uint32_t end_line;
    uint32_t end_char;
    int      severity;  // 1=Error, 2=Warning, 3=Info, 4=Hint (default 1)
    char    *message;
} LspDiagnostic;

typedef struct {
    char          *uri;
    LspDiagnostic *items;
    size_t         count;
} LspDiagnosticsResult;

typedef struct {
    char    *uri;
    uint32_t line;
    uint32_t character;
} LspLocation;

bool lsp_parse_diagnostics_params(const LspJsonDoc *doc, int params_idx,
                                  LspDiagnosticsResult *out);
void lsp_free_diagnostics_result(LspDiagnosticsResult *res);

// Returns malloc'd plain-text hover description, or NULL if empty/null.
char *lsp_parse_hover_result(const LspJsonDoc *doc, int result_idx);

// Extracts the first Location or LocationLink from a definition result.
bool lsp_parse_definition_result(const LspJsonDoc *doc, int result_idx,
                                 LspLocation *out);
void lsp_free_location(LspLocation *loc);
