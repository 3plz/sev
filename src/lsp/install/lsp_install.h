#pragma once

#include <stdbool.h>
#include <stddef.h>

#include <SDL3/SDL.h>

#define LSP_INSTALL_EVENT 5

struct AppState;
struct LspInstallJob;
struct LspInstallLogNode;

typedef enum {
    LSP_INSTALL_KIND_GH_RELEASE = 0,
    LSP_INSTALL_KIND_NPM,
    LSP_INSTALL_KIND_PIP_VENV,
    LSP_INSTALL_KIND_MANUAL,
} LspInstallKind;

typedef struct {
    const char    *id;
    LspInstallKind kind;
    const char    *bin_name;
    const char    *manual_hint;
} LspInstallServerInfo;

typedef struct {
    const char                 *name;
    const LspInstallServerInfo *servers;
    int                         server_count;
} LspInstallLangInfo;

typedef struct {
    struct LspInstallJob     *active_job;
    SDL_Thread               *worker;
    SDL_Mutex                *lock;
    struct LspInstallLogNode *log_head;
    struct LspInstallLogNode *log_tail;
    SDL_AtomicInt             cancel;
    SDL_AtomicInt             running;
    SDL_AtomicInt             done_pending;
    bool                      done_ok;
    char                      done_server[64];
    char                      done_msg[256];
    char                      active_server[64];
    char                      installed_ids[32][64];
    int                       installed_count;
    bool                      initialized;
} LspInstallManager;

// Lifecycle (call on main thread)
bool lsp_install_init(LspInstallManager *mgr);
void lsp_install_shutdown(LspInstallManager *mgr);
// Drain pending log lines into *LSP-Install* and emit completion echo.
// Returns true if UI should redraw.
bool lsp_install_tick(struct AppState *state);

// Registry & status queries (main thread)
int                        lsp_install_lang_count(void);
const LspInstallLangInfo  *lsp_install_lang_at(int index);
bool                       lsp_install_is_installed(const LspInstallManager *mgr,
                                                    const char *server_id);
bool                       lsp_install_is_busy(const LspInstallManager *mgr);

// Start async installation for server_id (returns false if busy/manual/unknown).
bool lsp_install_start(struct AppState *state, const char *server_id);

// Integration helpers for lsp_client.c spawn_server().
// Returns malloc'd absolute path to <lsp-root>/bin/<name>[.exe|.cmd], or NULL.
char            *lsp_install_resolve_bin(const char *name);
// Returns SDL_Environment with <lsp-root>/bin (+ isolated runtimes) prepended to PATH.
// Caller must free with SDL_DestroyEnvironment().
SDL_Environment *lsp_install_build_env(void);
