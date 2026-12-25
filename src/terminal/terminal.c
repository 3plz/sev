#define EAZYTERM_IMPLEMENTATION
#include "../../vendored/eazyterm/eazyterm.h"

#include "terminal.h"
#include "terminal_pty.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "../command/message.h"
#include "../command/scheme_internal.h"
#include "../display/pane.h"
#include "../state.h"

#define TERM_DEFAULT_COLS 80
#define TERM_DEFAULT_ROWS 24
#define TERM_SCROLLBACK   2000

struct TerminalSession {
    int          id;
    eazyterm_t  *emu;
    TerminalPty *pty;
    bool         exited;
    int          exit_code;
};

static void pty_reply_cb(const char *data, size_t len, void *ud) {
    struct TerminalSession *s = ud;
    if (s && s->pty && !s->exited)
        terminal_pty_write(s->pty, data, len);
}

static struct TerminalSession *active_session(const TerminalManager *mgr) {
    if (!mgr || mgr->session_count <= 0) return NULL;
    if (mgr->active_idx < 0 || mgr->active_idx >= mgr->session_count) return NULL;
    return mgr->sessions[mgr->active_idx];
}

static struct TerminalSession *session_create(int id, int cols, int rows) {
    if (cols < 1) cols = TERM_DEFAULT_COLS;
    if (rows < 1) rows = TERM_DEFAULT_ROWS;

    struct TerminalSession *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->id = id;

    s->emu = eazyterm_create_ex(cols, rows, TERM_SCROLLBACK);
    if (!s->emu) {
        free(s);
        return NULL;
    }
    eazyterm_set_write_fn(s->emu, pty_reply_cb, s);

    s->pty = terminal_pty_spawn(NULL, cols, rows, TERMINAL_EVENT);
    if (!s->pty) {
        const char *msg = "Terminal unavailable on this platform.\r\n";
        eazyterm_write(s->emu, msg, strlen(msg));
        s->exited = true;
        s->exit_code = -1;
    }
    return s;
}

static void session_destroy(struct TerminalSession *s) {
    if (!s) return;
    if (s->pty) {
        terminal_pty_destroy(s->pty);
        s->pty = NULL;
    }
    if (s->emu) {
        eazyterm_destroy(s->emu);
        s->emu = NULL;
    }
    free(s);
}

static void reset_pending(TerminalManager *mgr) {
    mgr->pending_close_panel = false;
    mgr->pending_new_tab     = false;
    mgr->pending_select_idx  = -1;
    mgr->pending_close_idx   = -1;
}

static void destroy_all_sessions(TerminalManager *mgr) {
    for (int i = 0; i < mgr->session_count; i++)
        session_destroy(mgr->sessions[i]);
    free(mgr->sessions);
    mgr->sessions = NULL;
    mgr->session_count = 0;
    mgr->session_cap = 0;
    mgr->active_idx = 0;
}

bool terminal_manager_init(TerminalManager *mgr) {
    if (!mgr) return false;
    memset(mgr, 0, sizeof(*mgr));
    mgr->dock = TERM_DOCK_HORIZONTAL;
    mgr->h_ratio = 0.30f;
    mgr->v_ratio = 0.40f;
    mgr->next_tab_id = 1;
    reset_pending(mgr);
    mgr->initialized = true;
    return true;
}

void terminal_manager_shutdown(TerminalManager *mgr) {
    if (!mgr) return;
    destroy_all_sessions(mgr);
    mgr->visible = false;
    mgr->has_geometry = false;
    reset_pending(mgr);
    mgr->initialized = false;
}

static void restore_editor_focus(AppState *state) {
    if (!state) return;
    if (state->input.current_focus == FOCUS_TERMINAL)
        state->input.current_focus = pane_get_root() ? FOCUS_PANE : FOCUS_WELCOME;
}

static void desired_grid_size(const TerminalManager *mgr, int *out_cols, int *out_rows) {
    int cols = TERM_DEFAULT_COLS;
    int rows = TERM_DEFAULT_ROWS;
    if (mgr->has_geometry && mgr->cell_w > 0.0f && mgr->cell_h > 0.0f) {
        int c = (int)(mgr->grid_w / mgr->cell_w);
        int r = (int)(mgr->grid_h / mgr->cell_h);
        if (c >= 10) cols = c;
        if (r >= 4)  rows = r;
    }
    *out_cols = cols;
    *out_rows = rows;
}

static bool append_new_session(TerminalManager *mgr) {
    if (mgr->session_count == mgr->session_cap) {
        int new_cap = mgr->session_cap ? mgr->session_cap * 2 : 4;
        struct TerminalSession **arr = realloc(mgr->sessions, (size_t)new_cap * sizeof(*arr));
        if (!arr) return false;
        mgr->sessions = arr;
        mgr->session_cap = new_cap;
    }

    int cols = TERM_DEFAULT_COLS, rows = TERM_DEFAULT_ROWS;
    desired_grid_size(mgr, &cols, &rows);

    struct TerminalSession *s = session_create(mgr->next_tab_id++, cols, rows);
    if (!s) return false;

    mgr->sessions[mgr->session_count] = s;
    mgr->active_idx = mgr->session_count;
    mgr->session_count++;
    mgr->render_version++;
    return true;
}

static void remove_session_at(AppState *state, int idx) {
    TerminalManager *mgr = &state->terminal;
    if (idx < 0 || idx >= mgr->session_count) return;

    session_destroy(mgr->sessions[idx]);
    for (int i = idx; i + 1 < mgr->session_count; i++)
        mgr->sessions[i] = mgr->sessions[i + 1];
    mgr->session_count--;

    if (mgr->session_count == 0) {
        mgr->active_idx = 0;
        mgr->visible = false;
        mgr->dragging_divider = false;
        mgr->has_geometry = false;
        reset_pending(mgr);
        restore_editor_focus(state);
    } else if (mgr->active_idx > idx || mgr->active_idx >= mgr->session_count) {
        mgr->active_idx--;
        if (mgr->active_idx < 0) mgr->active_idx = 0;
    }
    state->needs_extra_frame = true;
    mgr->render_version++;
}

bool terminal_tick(AppState *state) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (!mgr->initialized || mgr->session_count <= 0) return false;

    bool changed = false;
    char buf[16384];

    for (int i = 0; i < mgr->session_count; ) {
        struct TerminalSession *s = mgr->sessions[i];
        if (!s->pty) {
            i++;
            continue;
        }

        for (int iter = 0; iter < 16; iter++) {
            size_t n = terminal_pty_read(s->pty, buf, sizeof(buf));
            if (n == 0) break;
            eazyterm_write(s->emu, buf, n);
            if (i == mgr->active_idx) changed = true;
            if (n < sizeof(buf)) break;
        }

        int status = 0;
        if (!s->exited && terminal_pty_has_exited(s->pty, &status)) {
            remove_session_at(state, i);
            changed = true;
            continue;
        }
        i++;
    }

    if (changed)
        mgr->render_version++;
    return changed;
}

bool terminal_open(AppState *state, TerminalDock dock) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (dock == TERM_DOCK_NONE)
        dock = (mgr->dock != TERM_DOCK_NONE) ? mgr->dock : TERM_DOCK_HORIZONTAL;

    if (mgr->session_count == 0 && !append_new_session(mgr)) {
        message_echo("Failed to start terminal");
        return false;
    }

    mgr->dock = dock;
    mgr->visible = true;
    mgr->has_geometry = false;
    state->input.current_focus = FOCUS_TERMINAL;
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_close(AppState *state) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    mgr->visible = false;
    mgr->dragging_divider = false;
    mgr->has_geometry = false;
    reset_pending(mgr);
    restore_editor_focus(state);
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_toggle(AppState *state, TerminalDock dock) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (dock == TERM_DOCK_NONE)
        dock = (mgr->dock != TERM_DOCK_NONE) ? mgr->dock : TERM_DOCK_HORIZONTAL;

    if (mgr->visible && mgr->dock == dock)
        return terminal_close(state);

    return terminal_open(state, dock);
}

bool terminal_kill(AppState *state) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    destroy_all_sessions(mgr);
    mgr->visible = false;
    mgr->dragging_divider = false;
    mgr->has_geometry = false;
    reset_pending(mgr);
    restore_editor_focus(state);
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_new_tab(AppState *state) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (!append_new_session(mgr)) {
        message_echo("Failed to create terminal tab");
        return false;
    }
    if (mgr->dock == TERM_DOCK_NONE)
        mgr->dock = TERM_DOCK_HORIZONTAL;
    mgr->visible = true;
    state->input.current_focus = FOCUS_TERMINAL;
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_close_tab(AppState *state, int index) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (index < 0 || index >= mgr->session_count) return false;
    remove_session_at(state, index);
    return true;
}

bool terminal_select_tab(AppState *state, int index) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (index < 0 || index >= mgr->session_count) return false;
    mgr->active_idx = index;
    state->input.current_focus = FOCUS_TERMINAL;
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_next_tab(AppState *state) {
    if (!state || state->terminal.session_count <= 1) return false;
    TerminalManager *mgr = &state->terminal;
    mgr->active_idx = (mgr->active_idx + 1) % mgr->session_count;
    mgr->render_version++;
    return true;
}

bool terminal_prev_tab(AppState *state) {
    if (!state || state->terminal.session_count <= 1) return false;
    TerminalManager *mgr = &state->terminal;
    mgr->active_idx = (mgr->active_idx - 1 + mgr->session_count) % mgr->session_count;
    mgr->render_version++;
    return true;
}

bool terminal_restart(AppState *state) {
    if (!state) return false;
    TerminalManager *mgr = &state->terminal;
    if (mgr->session_count == 0)
        return terminal_open(state, mgr->dock);

    int idx = mgr->active_idx;
    if (idx < 0 || idx >= mgr->session_count) idx = 0;
    int cols = TERM_DEFAULT_COLS, rows = TERM_DEFAULT_ROWS;
    desired_grid_size(mgr, &cols, &rows);
    int old_id = mgr->sessions[idx]->id;

    struct TerminalSession *fresh = session_create(old_id, cols, rows);
    if (!fresh) return false;

    session_destroy(mgr->sessions[idx]);
    mgr->sessions[idx] = fresh;
    mgr->visible = true;
    state->input.current_focus = FOCUS_TERMINAL;
    state->needs_extra_frame = true;
    mgr->render_version++;
    return true;
}

bool terminal_clear(AppState *state) {
    if (!state) return false;
    struct TerminalSession *s = active_session(&state->terminal);
    if (!s || !s->emu) return false;

    eazyterm_scrollback_clear(s->emu);
    if (s->pty && !s->exited)
        terminal_pty_write(s->pty, "\x0c", 1);
    else
        eazyterm_reset(s->emu);

    state->terminal.render_version++;
    return true;
}

void terminal_focus(AppState *state) {
    if (!state) return;
    if (!state->terminal.visible) {
        terminal_open(state, state->terminal.dock);
        return;
    }
    state->input.current_focus = FOCUS_TERMINAL;
    state->terminal.render_version++;
}

void terminal_unfocus(AppState *state) {
    if (!state) return;
    restore_editor_focus(state);
    state->terminal.render_version++;
}

bool terminal_focus_toggle(AppState *state) {
    if (!state) return false;
    if (!state->terminal.visible)
        return terminal_open(state, state->terminal.dock);
    if (state->input.current_focus == FOCUS_TERMINAL)
        terminal_unfocus(state);
    else
        terminal_focus(state);
    return true;
}

bool terminal_is_focused(const AppState *state) {
    return state && state->terminal.visible && state->input.current_focus == FOCUS_TERMINAL;
}

void terminal_resize_cells(TerminalManager *mgr, int cols, int rows) {
    if (!mgr || mgr->session_count <= 0) return;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;

    bool any_changed = false;
    for (int i = 0; i < mgr->session_count; i++) {
        struct TerminalSession *s = mgr->sessions[i];
        if (!s || !s->emu) continue;
        if (eazyterm_cols(s->emu) == cols && eazyterm_rows(s->emu) == rows)
            continue;
        if (eazyterm_resize(s->emu, cols, rows)) {
            if (s->pty && !s->exited)
                terminal_pty_resize(s->pty, cols, rows);
            any_changed = true;
        }
    }
    if (any_changed)
        mgr->render_version++;
}

void terminal_scroll(TerminalManager *mgr, int delta_lines) {
    struct TerminalSession *s = active_session(mgr);
    if (!s || !s->emu || delta_lines == 0) return;
    eazyterm_scroll_viewport(s->emu, delta_lines);
    mgr->render_version++;
}

static void paste_clipboard(AppState *state) {
    struct TerminalSession *s = active_session(&state->terminal);
    if (!s || !s->pty || s->exited) return;

    char *clip = SDL_GetClipboardText();
    if (!clip || clip[0] == '\0') {
        SDL_free(clip);
        return;
    }

    eazyterm_set_viewport_offset(s->emu, 0);
    bool bracketed = eazyterm_bracketed_paste(s->emu);
    if (bracketed)
        terminal_pty_write(s->pty, "\x1b[200~", 6);
    terminal_pty_write(s->pty, clip, strlen(clip));
    if (bracketed)
        terminal_pty_write(s->pty, "\x1b[201~", 6);

    SDL_free(clip);
    state->terminal.render_version++;
}

bool terminal_handle_key_event(AppState *state, const KeyEvent *ev) {
    if (!state || !ev) return false;
    TerminalManager *mgr = &state->terminal;

    // Always allow opening Command Palette so terminal: * commands stay reachable.
    if (ev->type == KEYEVENT_CHAR &&
        (ev->mods & MOD_CTRL) && (ev->mods & MOD_SHIFT) &&
        !(ev->mods & MOD_META) &&
        (ev->codepoint == 'p' || ev->codepoint == 'P')) {
        sexp ctx = state->chibi.ctx;
        sexp sym = sexp_intern(ctx, "command-palette", -1);
        sexp res = sexp_apply(ctx, state->chibi.call_interactively, sexp_list1(ctx, sym));
        if (sexp_exceptionp(res))
            sexp_print_exception(ctx, res, sexp_current_error_port(ctx));
        return true;
    }

    // Ctrl+Shift+Esc returns keyboard focus to the editor.
    if (ev->type == KEYEVENT_SPECIAL && ev->keycode == KEY_ESC &&
        (ev->mods & MOD_CTRL) && (ev->mods & MOD_SHIFT)) {
        terminal_unfocus(state);
        return true;
    }

    // Ctrl+Shift+T opens a new terminal tab.
    if (ev->type == KEYEVENT_CHAR &&
        (ev->mods & MOD_CTRL) && (ev->mods & MOD_SHIFT) &&
        !(ev->mods & MOD_META) &&
        (ev->codepoint == 't' || ev->codepoint == 'T')) {
        terminal_new_tab(state);
        return true;
    }

    // Ctrl+Tab / Ctrl+Shift+Tab cycles terminal tabs.
    if (ev->type == KEYEVENT_SPECIAL && ev->keycode == KEY_TAB &&
        (ev->mods & MOD_CTRL) && !(ev->mods & MOD_META)) {
        if (ev->mods & MOD_SHIFT) terminal_prev_tab(state);
        else                      terminal_next_tab(state);
        return true;
    }

    // Ctrl+Shift+V pastes clipboard (respecting bracketed paste mode).
    if (ev->type == KEYEVENT_CHAR &&
        (ev->mods & MOD_CTRL) && (ev->mods & MOD_SHIFT) &&
        !(ev->mods & MOD_META) &&
        (ev->codepoint == 'v' || ev->codepoint == 'V')) {
        paste_clipboard(state);
        return true;
    }

    struct TerminalSession *s = active_session(mgr);
    if (!s || !s->emu) return true;

    // Shift+PageUp / Shift+PageDown navigates scrollback history.
    if (ev->type == KEYEVENT_SPECIAL && (ev->mods & MOD_SHIFT)) {
        int step = eazyterm_rows(s->emu) / 2;
        if (step < 1) step = 1;
        if (ev->keycode == KEY_PAGE_UP) {
            terminal_scroll(mgr, step);
            return true;
        }
        if (ev->keycode == KEY_PAGE_DOWN) {
            terminal_scroll(mgr, -step);
            return true;
        }
    }

    if (s->exited) {
        if (ev->type == KEYEVENT_SPECIAL && ev->keycode == KEY_RETURN) {
            terminal_restart(state);
            return true;
        }
        if (ev->type == KEYEVENT_SPECIAL && ev->keycode == KEY_ESC) {
            terminal_close_tab(state, mgr->active_idx);
            return true;
        }
        return true;
    }

    char seq[32];
    size_t n = terminal_encode_key(ev, false, seq, sizeof(seq));
    if (n > 0 && s->pty) {
        eazyterm_set_viewport_offset(s->emu, 0);
        terminal_pty_write(s->pty, seq, n);
        mgr->render_version++;
    }
    return true;
}

bool terminal_point_in_panel(const TerminalManager *mgr, float x, float y) {
    return mgr && mgr->visible && mgr->has_geometry
        && x >= mgr->panel_x && x < mgr->panel_x + mgr->panel_w
        && y >= mgr->panel_y && y < mgr->panel_y + mgr->panel_h;
}

bool terminal_point_in_divider(const TerminalManager *mgr, float x, float y) {
    if (!mgr || !mgr->visible || !mgr->has_geometry) return false;
    const float grab = 4.0f;
    return x >= mgr->divider_x - grab && x <= mgr->divider_x + mgr->divider_w + grab
        && y >= mgr->divider_y - grab && y <= mgr->divider_y + mgr->divider_h + grab;
}

void terminal_divider_drag_update(TerminalManager *mgr, float x, float y,
                                  float win_w, float win_h,
                                  float header_h, float status_h) {
    if (!mgr || !mgr->visible) return;
    if (mgr->dock == TERM_DOCK_HORIZONTAL) {
        float avail_h = win_h - header_h - status_h;
        if (avail_h > 1.0f) {
            float r = ((header_h + avail_h) - y) / avail_h;
            if (r < 0.15f) r = 0.15f;
            if (r > 0.80f) r = 0.80f;
            mgr->h_ratio = r;
            mgr->render_version++;
        }
    } else if (mgr->dock == TERM_DOCK_VERTICAL) {
        if (win_w > 1.0f) {
            float r = (win_w - x) / win_w;
            if (r < 0.15f) r = 0.15f;
            if (r > 0.80f) r = 0.80f;
            mgr->v_ratio = r;
            mgr->render_version++;
        }
    }
}

const struct eazyterm *terminal_get_emu(const TerminalManager *mgr) {
    struct TerminalSession *s = active_session(mgr);
    return s ? s->emu : NULL;
}

int terminal_tab_count(const TerminalManager *mgr) {
    return mgr ? mgr->session_count : 0;
}

int terminal_active_tab(const TerminalManager *mgr) {
    return mgr ? mgr->active_idx : 0;
}

int terminal_tab_id(const TerminalManager *mgr, int index) {
    if (!mgr || index < 0 || index >= mgr->session_count) return 0;
    return mgr->sessions[index]->id;
}

const char *terminal_tab_title(const TerminalManager *mgr, int index) {
    if (!mgr || index < 0 || index >= mgr->session_count) return "";
    struct TerminalSession *s = mgr->sessions[index];
    return (s && s->emu) ? eazyterm_title(s->emu) : "";
}

bool terminal_tab_has_exited(const TerminalManager *mgr, int index) {
    if (!mgr || index < 0 || index >= mgr->session_count) return false;
    return mgr->sessions[index]->exited;
}

int terminal_tab_exit_code(const TerminalManager *mgr, int index) {
    if (!mgr || index < 0 || index >= mgr->session_count) return 0;
    return mgr->sessions[index]->exit_code;
}

bool terminal_is_running(const TerminalManager *mgr) {
    struct TerminalSession *s = active_session(mgr);
    return s && s->pty && !s->exited;
}

bool terminal_has_exited(const TerminalManager *mgr) {
    struct TerminalSession *s = active_session(mgr);
    return s && s->exited;
}

int terminal_exit_code(const TerminalManager *mgr) {
    struct TerminalSession *s = active_session(mgr);
    return s ? s->exit_code : 0;
}

const char *terminal_get_title(const TerminalManager *mgr) {
    struct TerminalSession *s = active_session(mgr);
    return (s && s->emu) ? eazyterm_title(s->emu) : "";
}

// --- Scheme bindings ---

sexp scm_terminal_toggle_horizontal(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_toggle(G, TERM_DOCK_HORIZONTAL);
    return SEXP_VOID;
}

sexp scm_terminal_toggle_vertical(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_toggle(G, TERM_DOCK_VERTICAL);
    return SEXP_VOID;
}

sexp scm_terminal_open_horizontal(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_open(G, TERM_DOCK_HORIZONTAL);
    return SEXP_VOID;
}

sexp scm_terminal_open_vertical(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_open(G, TERM_DOCK_VERTICAL);
    return SEXP_VOID;
}

sexp scm_terminal_close(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_close(G);
    return SEXP_VOID;
}

sexp scm_terminal_kill(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_kill(G);
    return SEXP_VOID;
}

sexp scm_terminal_restart(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_restart(G);
    return SEXP_VOID;
}

sexp scm_terminal_clear(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_clear(G);
    return SEXP_VOID;
}

sexp scm_terminal_focus(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_focus(G);
    return SEXP_VOID;
}

sexp scm_terminal_focus_editor(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_unfocus(G);
    return SEXP_VOID;
}

sexp scm_terminal_new_tab(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_new_tab(G);
    return SEXP_VOID;
}

sexp scm_terminal_close_tab(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_close_tab(G, G->terminal.active_idx);
    return SEXP_VOID;
}

sexp scm_terminal_next_tab(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_next_tab(G);
    return SEXP_VOID;
}

sexp scm_terminal_prev_tab(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    terminal_prev_tab(G);
    return SEXP_VOID;
}
