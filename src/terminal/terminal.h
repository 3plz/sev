#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../command/keyevent.h"

#define TERMINAL_EVENT 6

struct AppState;
struct TerminalSession;
struct eazyterm;

typedef enum {
    TERM_DOCK_NONE = 0,
    TERM_DOCK_HORIZONTAL,
    TERM_DOCK_VERTICAL,
} TerminalDock;

typedef struct TerminalManager {
    struct TerminalSession **sessions;
    int          session_count;
    int          session_cap;
    int          active_idx;
    int          next_tab_id;

    bool         visible;
    TerminalDock dock;
    float        h_ratio;          // bottom panel height fraction [0.15, 0.80]
    float        v_ratio;          // right panel width fraction   [0.15, 0.80]
    bool         dragging_divider;

    // Deferred UI actions executed after Clay layout pass.
    bool         pending_close_panel;
    bool         pending_new_tab;
    int          pending_select_idx; // -1 = none
    int          pending_close_idx;  // -1 = none

    // Last rendered geometry (render px), updated during layout/render.
    bool     has_geometry;
    float    panel_x, panel_y, panel_w, panel_h;
    float    grid_x, grid_y, grid_w, grid_h;
    float    divider_x, divider_y, divider_w, divider_h;
    float    cell_w, cell_h;
    uint16_t font_id, font_size;

    uint64_t render_version;
    uint64_t last_rendered_version;
    bool     last_rendered_cursor_vis;
    bool     last_rendered_focused;
    bool     initialized;
} TerminalManager;

// Lifecycle (call on main thread)
bool terminal_manager_init(TerminalManager *mgr);
void terminal_manager_shutdown(TerminalManager *mgr);
// Drain PTY output queue across all tabs into eazyterm and close exited tabs.
// Returns true if UI should wake/redraw.
bool terminal_tick(struct AppState *state);

// Visibility & session/tab control
bool terminal_open(struct AppState *state, TerminalDock dock);
bool terminal_toggle(struct AppState *state, TerminalDock dock);
bool terminal_close(struct AppState *state);
bool terminal_kill(struct AppState *state);
bool terminal_restart(struct AppState *state);
bool terminal_clear(struct AppState *state);

bool terminal_new_tab(struct AppState *state);
bool terminal_close_tab(struct AppState *state, int index);
bool terminal_select_tab(struct AppState *state, int index);
bool terminal_next_tab(struct AppState *state);
bool terminal_prev_tab(struct AppState *state);

void terminal_focus(struct AppState *state);
void terminal_unfocus(struct AppState *state);
bool terminal_focus_toggle(struct AppState *state);
bool terminal_is_focused(const struct AppState *state);

// Grid sizing & scrollback
void terminal_resize_cells(TerminalManager *mgr, int cols, int rows);
void terminal_scroll(TerminalManager *mgr, int delta_lines);

// Input handling
bool   terminal_handle_key_event(struct AppState *state, const KeyEvent *ev);
size_t terminal_encode_utf8(uint32_t cp, char *out, size_t out_sz);
size_t terminal_encode_key(const KeyEvent *ev, bool app_cursor, char *out, size_t out_sz);

// Mouse hit-testing & divider resize
bool terminal_point_in_panel(const TerminalManager *mgr, float x, float y);
bool terminal_point_in_divider(const TerminalManager *mgr, float x, float y);
void terminal_divider_drag_update(TerminalManager *mgr, float x, float y,
                                  float win_w, float win_h,
                                  float header_h, float status_h);

// Read-only queries for renderer (src/display/terminal.c)
const struct eazyterm *terminal_get_emu(const TerminalManager *mgr);
int         terminal_tab_count(const TerminalManager *mgr);
int         terminal_active_tab(const TerminalManager *mgr);
int         terminal_tab_id(const TerminalManager *mgr, int index);
const char *terminal_tab_title(const TerminalManager *mgr, int index);
bool        terminal_tab_has_exited(const TerminalManager *mgr, int index);
int         terminal_tab_exit_code(const TerminalManager *mgr, int index);
bool        terminal_is_running(const TerminalManager *mgr);
bool        terminal_has_exited(const TerminalManager *mgr);
int         terminal_exit_code(const TerminalManager *mgr);
const char *terminal_get_title(const TerminalManager *mgr);
