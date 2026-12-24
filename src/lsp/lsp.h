#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <SDL3/SDL.h>
#include <chibi/sexp.h>

#include "lsp_protocol.h"

#define LSP_EVENT 4

struct AppState;
struct Buffer;
struct LspServer;

typedef struct {
    struct Buffer    *buf;
    char             *uri;
    char             *path;
    char             *language_id;
    struct LspServer *server;
    int               version;
    uint32_t          last_edit_seq;
    uint64_t          pending_change_ms;
    bool              did_open_sent;
} LspAttachment;

typedef struct {
    char          *uri;
    LspDiagnostic *items;
    size_t         count;
} LspDocDiagnostics;

typedef struct {
    struct LspServer **servers;
    size_t             server_count;
    size_t             server_cap;

    LspAttachment     *attachments;
    size_t             att_count;
    size_t             att_cap;

    LspDocDiagnostics *diagnostics;
    size_t             diag_count;
    size_t             diag_cap;

    SDL_TimerID        debounce_timer;
    SDL_AtomicInt      debounce_scheduled;

    struct Buffer     *last_echo_buf;
    uint32_t           last_echo_line;
    uint32_t           diag_gen;
    uint32_t           last_echo_gen;
    bool               echo_showing_diag;
} LspManager;

bool lsp_manager_init(LspManager *mgr);
void lsp_manager_shutdown(LspManager *mgr);
// Call once per SDL_AppIterate() on the main thread. Returns true if UI should redraw.
bool lsp_manager_tick(struct AppState *state);

bool lsp_start(struct AppState *state, const char *cmdline);
bool lsp_stop(struct AppState *state);
bool lsp_stop_all(struct AppState *state);
bool lsp_hover(struct AppState *state);
bool lsp_definition(struct AppState *state);

void lsp_on_buffer_open(struct AppState *state, struct Buffer *buf);
void lsp_on_buffer_save(struct AppState *state, struct Buffer *buf);
void lsp_on_buffer_close(struct AppState *state, struct Buffer *buf);

// Read-only view of diagnostics for buf (valid on main thread until next tick).
const LspDiagnostic *lsp_get_diagnostics(const struct AppState *state,
                                         const struct Buffer *buf,
                                         size_t *out_count);

// Scheme primitives
sexp scm_lsp_start(sexp ctx, sexp self, sexp n, sexp scmd);
sexp scm_lsp_stop(sexp ctx, sexp self, sexp n);
sexp scm_lsp_stop_all(sexp ctx, sexp self, sexp n);
sexp scm_lsp_hover(sexp ctx, sexp self, sexp n);
sexp scm_lsp_definition(sexp ctx, sexp self, sexp n);
