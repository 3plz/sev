#include "terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../vendored/eazyterm/eazyterm.h"
#include "../clay/renderer.h"
#include "../terminal/terminal.h"
#include "icon.h"
#include "theme.h"
#include "tooltip.h"
#include "vline.h"

#define MAX(x, y) (((x) > (y)) ? (x) : (y))

#define MAX_TERM_TAB_CB 64
#define MAX_TERM_TAB_LABELS 64
#define TERM_TAB_LABEL_LEN 48

static TerminalRenderData term_render_data;
static struct { AppState *state; int idx; } term_tab_cb[MAX_TERM_TAB_CB];
static int term_tab_cb_count = 0;
static char term_tab_labels[MAX_TERM_TAB_LABELS][TERM_TAB_LABEL_LEN];

// Standard xterm 16-color palette (readable on dark themes).
static Clay_Color ansi_16_color(uint8_t idx) {
    static const Clay_Color pal[16] = {
        { 40,  44,  52,  255 }, // 0 black
        { 224, 108, 117, 255 }, // 1 red
        { 152, 195, 121, 255 }, // 2 green
        { 229, 192, 123, 255 }, // 3 yellow
        { 97,  175, 239, 255 }, // 4 blue
        { 198, 120, 221, 255 }, // 5 magenta
        { 86,  182, 194, 255 }, // 6 cyan
        { 171, 178, 191, 255 }, // 7 white
        { 92,  99,  112, 255 }, // 8 bright black
        { 235, 130, 140, 255 }, // 9 bright red
        { 172, 214, 144, 255 }, // 10 bright green
        { 240, 210, 150, 255 }, // 11 bright yellow
        { 125, 195, 250, 255 }, // 12 bright blue
        { 218, 148, 238, 255 }, // 13 bright magenta
        { 115, 205, 216, 255 }, // 14 bright cyan
        { 220, 223, 228, 255 }, // 15 bright white
    };
    return pal[idx & 15];
}

static Clay_Color resolve_palette_color(uint8_t idx) {
    if (idx < 16)
        return ansi_16_color(idx);
    if (idx < 232) {
        static const uint8_t levels[6] = { 0, 95, 135, 175, 215, 255 };
        uint8_t v = (uint8_t)(idx - 16);
        uint8_t r = levels[v / 36];
        uint8_t g = levels[(v / 6) % 6];
        uint8_t b = levels[v % 6];
        return (Clay_Color){ r, g, b, 255 };
    }
    uint8_t gray = (uint8_t)(8 + (idx - 232) * 10);
    return (Clay_Color){ gray, gray, gray, 255 };
}

static Clay_Color resolve_term_color(eazyterm_color_t c, Clay_Color fallback) {
    if (EAZYTERM_COLOR_IS_DEFAULT(c)) return fallback;
    if (EAZYTERM_COLOR_IS_PALETTE(c)) return resolve_palette_color(EAZYTERM_COLOR_GET_PALETTE(c));
    return (Clay_Color){
        EAZYTERM_COLOR_GET_R(c),
        EAZYTERM_COLOR_GET_G(c),
        EAZYTERM_COLOR_GET_B(c),
        255
    };
}

static void draw_span_text(Clay_SDL3RendererData *rd, FontID font_id, uint16_t font_size,
                           const char *utf8, int len, float x, float y, Clay_Color color) {
    if (len <= 0) return;
    TTF_Font *font = SDL_Clay_GetRenderFont(rd, font_id, (float)font_size);
    if (!font) return;
    TTF_Text *txt = TTF_CreateText(rd->textEngine, font, utf8, (size_t)len);
    if (!txt) return;
    TTF_SetTextColorFloat(txt,
        color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f);
    TTF_DrawRendererText(txt, x, y);
    TTF_DestroyText(txt);
}

static void terminal_draw_grid(Clay_SDL3RendererData *rd, const SDL_FRect *rect, void *ctx) {
    AppState *state = ctx;
    if (!state) return;

    TerminalManager *mgr = &state->terminal;
    const eazyterm_t *emu = terminal_get_emu(mgr);
    if (!emu) return;

    SDL_Renderer *r = rd->renderer;
    SDL_Rect old_clip;
    bool was_clipped = SDL_RenderClipEnabled(r);
    SDL_GetRenderClipRect(r, &old_clip);

    SDL_Rect clip = { (int)rect->x, (int)rect->y, (int)rect->w, (int)rect->h };
    if (was_clipped) {
        int x1 = SDL_max(clip.x, old_clip.x);
        int y1 = SDL_max(clip.y, old_clip.y);
        int x2 = SDL_min(clip.x + clip.w, old_clip.x + old_clip.w);
        int y2 = SDL_min(clip.y + clip.h, old_clip.y + old_clip.h);
        clip = (SDL_Rect){ x1, y1, SDL_max(0, x2 - x1), SDL_max(0, y2 - y1) };
    }
    SDL_SetRenderClipRect(r, &clip);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    Clay_Color default_fg = ui_resolve_color(state, state->ui.roles.text_primary);
    Clay_Color default_bg = ui_resolve_color(state, state->ui.roles.pane_bg);
    Clay_Color cursor_col = ui_resolve_color(state, state->ui.roles.border_active);

    float pad = 6.0f * state->ui.scale_factor;
    float ox  = rect->x + pad;
    float oy  = rect->y + pad;
    float cw  = mgr->cell_w > 0.0f ? mgr->cell_w : 8.0f;
    float ch  = mgr->cell_h > 0.0f ? mgr->cell_h : 16.0f;
    uint16_t fsize = mgr->font_size;

    int cols = eazyterm_cols(emu);
    int rows = eazyterm_rows(emu);

    char span_buf[2048];

    for (int row = 0; row < rows; row++) {
        float y = oy + (float)row * ch;
        int col = 0;
        while (col < cols) {
            const eazyterm_cell_t *c0 = eazyterm_cell(emu, col, row);
            if (!c0) break;
            if (c0->attrs & EAZYTERM_ATTR_WIDE_TAIL) {
                col++;
                continue;
            }

            eazyterm_color_t fg_raw = c0->fg;
            eazyterm_color_t bg_raw = c0->bg;
            uint16_t attrs = c0->attrs & (uint16_t)~(EAZYTERM_ATTR_WIDE | EAZYTERM_ATTR_WIDE_TAIL);
            bool is_wide = (c0->attrs & EAZYTERM_ATTR_WIDE) != 0;

            bool has_bg_override = !EAZYTERM_COLOR_IS_DEFAULT(bg_raw) || (attrs & EAZYTERM_ATTR_REVERSE);
            Clay_Color fg = resolve_term_color(fg_raw, default_fg);
            Clay_Color bg = resolve_term_color(bg_raw, default_bg);
            if (attrs & EAZYTERM_ATTR_REVERSE) {
                Clay_Color tmp = fg;
                fg = bg;
                bg = tmp;
            }
            if (attrs & EAZYTERM_ATTR_DIM) {
                fg.a = (float)(fg.a * 0.6f);
            }
            if (attrs & EAZYTERM_ATTR_HIDDEN) {
                fg = bg;
            }

            int start_col = col;
            int cell_span = is_wide ? 2 : 1;
            int len = 0;

            uint32_t cp = c0->codepoint ? c0->codepoint : ' ';
            size_t enc = terminal_encode_utf8(cp, span_buf + len, sizeof(span_buf) - (size_t)len);
            len += (int)enc;
            col += cell_span;

            // Batch consecutive single-width cells with identical style.
            while (!is_wide && col < cols && (size_t)len + 4 < sizeof(span_buf)) {
                const eazyterm_cell_t *cn = eazyterm_cell(emu, col, row);
                if (!cn) break;
                if (cn->attrs & (EAZYTERM_ATTR_WIDE | EAZYTERM_ATTR_WIDE_TAIL)) break;
                uint16_t na = cn->attrs & (uint16_t)~(EAZYTERM_ATTR_WIDE | EAZYTERM_ATTR_WIDE_TAIL);
                if (cn->fg != fg_raw || cn->bg != bg_raw || na != attrs) break;
                uint32_t ncp = cn->codepoint ? cn->codepoint : ' ';
                size_t nenc = terminal_encode_utf8(ncp, span_buf + len, sizeof(span_buf) - (size_t)len);
                len += (int)nenc;
                col++;
                cell_span++;
            }

            float x = ox + (float)start_col * cw;
            float w = (float)cell_span * cw;

            if (has_bg_override) {
                SDL_SetRenderDrawColor(r, (Uint8)bg.r, (Uint8)bg.g, (Uint8)bg.b, (Uint8)bg.a);
                SDL_FRect bg_rect = { x, y, w, ch };
                SDL_RenderFillRect(r, &bg_rect);
            }

            bool has_ink = false;
            for (int i = 0; i < len; i++) {
                if (span_buf[i] != ' ') { has_ink = true; break; }
            }
            if (has_ink) {
                FontID fid = FONT_BUF_NORMAL;
                if (attrs & EAZYTERM_ATTR_BOLD) fid = FONT_BUF_BOLD;
                else if (attrs & EAZYTERM_ATTR_ITALIC) fid = FONT_BUF_ITALIC;
                draw_span_text(rd, fid, fsize, span_buf, len, x, y, fg);
            }

            if (attrs & EAZYTERM_ATTR_UNDERLINE) {
                SDL_SetRenderDrawColor(r, (Uint8)fg.r, (Uint8)fg.g, (Uint8)fg.b, (Uint8)fg.a);
                SDL_FRect ul = { x, y + ch - MAX(1.0f, state->ui.scale_factor), w, MAX(1.0f, state->ui.scale_factor) };
                SDL_RenderFillRect(r, &ul);
            }
            if (attrs & EAZYTERM_ATTR_STRIKE) {
                SDL_SetRenderDrawColor(r, (Uint8)fg.r, (Uint8)fg.g, (Uint8)fg.b, (Uint8)fg.a);
                SDL_FRect st = { x, y + ch * 0.5f, w, MAX(1.0f, state->ui.scale_factor) };
                SDL_RenderFillRect(r, &st);
            }
        }
    }

    // Cursor overlay
    int cur_col = 0, cur_row = 0;
    bool cur_vis = false;
    eazyterm_cursor(emu, &cur_col, &cur_row, &cur_vis);
    bool focused = terminal_is_focused(state);
    bool blink_on = !focused || state->cursor_visible;

    if (cur_vis && blink_on && cur_col >= 0 && cur_col < cols && cur_row >= 0 && cur_row < rows) {
        const eazyterm_cell_t *cc = eazyterm_cell(emu, cur_col, cur_row);
        float cur_w = (cc && (cc->attrs & EAZYTERM_ATTR_WIDE)) ? cw * 2.0f : cw;
        float cx = ox + (float)cur_col * cw;
        float cy = oy + (float)cur_row * ch;
        float bw = MAX(1.0f, state->ui.scale_factor);

        SDL_SetRenderDrawColor(r, (Uint8)cursor_col.r, (Uint8)cursor_col.g, (Uint8)cursor_col.b, 255);
        if (!focused) {
            SDL_FRect top   = { cx, cy, cur_w, bw };
            SDL_FRect bot   = { cx, cy + ch - bw, cur_w, bw };
            SDL_FRect left  = { cx, cy, bw, ch };
            SDL_FRect right = { cx + cur_w - bw, cy, bw, ch };
            SDL_RenderFillRect(r, &top);
            SDL_RenderFillRect(r, &bot);
            SDL_RenderFillRect(r, &left);
            SDL_RenderFillRect(r, &right);
        } else {
            eazyterm_cursor_shape_t shape = eazyterm_cursor_shape(emu);
            if (shape == EAZYTERM_CURSOR_UNDERLINE_BLINK || shape == EAZYTERM_CURSOR_UNDERLINE_STEADY) {
                SDL_FRect ul = { cx, cy + ch - MAX(2.0f, bw * 2.0f), cur_w, MAX(2.0f, bw * 2.0f) };
                SDL_RenderFillRect(r, &ul);
            } else if (shape == EAZYTERM_CURSOR_BAR_BLINK || shape == EAZYTERM_CURSOR_BAR_STEADY) {
                SDL_FRect bar = { cx, cy, MAX(2.0f, bw * 2.0f), ch };
                SDL_RenderFillRect(r, &bar);
            } else {
                SDL_FRect blk = { cx, cy, cur_w, ch };
                SDL_RenderFillRect(r, &blk);
                if (cc && cc->codepoint && cc->codepoint != ' ') {
                    char ch_utf8[5];
                    size_t cl = terminal_encode_utf8(cc->codepoint, ch_utf8, sizeof(ch_utf8));
                    if (cl > 0)
                        draw_span_text(rd, FONT_BUF_NORMAL, fsize, ch_utf8, (int)cl, cx, cy, default_bg);
                }
            }
        }
    }

    SDL_SetRenderClipRect(r, was_clipped ? &old_clip : NULL);
}

// --- Tab bar hover callbacks (deferred until after Clay layout pass) ---

static void *alloc_tab_cb(AppState *state, int idx) {
    if (term_tab_cb_count >= MAX_TERM_TAB_CB) return NULL;
    int slot = term_tab_cb_count++;
    term_tab_cb[slot].state = state;
    term_tab_cb[slot].idx   = idx;
    return &term_tab_cb[slot];
}

static void HandleTermNewTab(Clay_ElementId id, Clay_PointerData pointerInfo, void *userData) {
    (void)id;
    if (pointerInfo.state != CLAY_POINTER_DATA_PRESSED_THIS_FRAME) return;
    AppState *state = userData;
    if (state) state->terminal.pending_new_tab = true;
}

static void HandleTermSelectTab(Clay_ElementId id, Clay_PointerData pointerInfo, void *userData) {
    (void)id;
    if (pointerInfo.state != CLAY_POINTER_DATA_PRESSED_THIS_FRAME) return;
    struct { AppState *state; int idx; } *d = userData;
    if (d && d->state) d->state->terminal.pending_select_idx = d->idx;
}

static void HandleTermCloseTab(Clay_ElementId id, Clay_PointerData pointerInfo, void *userData) {
    (void)id;
    if (pointerInfo.state != CLAY_POINTER_DATA_PRESSED_THIS_FRAME) return;
    struct { AppState *state; int idx; } *d = userData;
    if (d && d->state) d->state->terminal.pending_close_idx = d->idx;
}

static void HandleTermClosePanel(Clay_ElementId id, Clay_PointerData pointerInfo, void *userData) {
    (void)id;
    if (pointerInfo.state != CLAY_POINTER_DATA_PRESSED_THIS_FRAME) return;
    AppState *state = userData;
    if (state) state->terminal.pending_close_panel = true;
}

void terminal_flush_pending_close(AppState *state) {
    if (!state) return;
    TerminalManager *mgr = &state->terminal;

    if (mgr->pending_close_panel) {
        mgr->pending_close_panel = false;
        terminal_close(state);
        return;
    }
    if (mgr->pending_close_idx >= 0) {
        int idx = mgr->pending_close_idx;
        mgr->pending_close_idx = -1;
        mgr->pending_select_idx = -1;
        terminal_close_tab(state, idx);
        return;
    }
    if (mgr->pending_select_idx >= 0) {
        int idx = mgr->pending_select_idx;
        mgr->pending_select_idx = -1;
        terminal_select_tab(state, idx);
        return;
    }
    if (mgr->pending_new_tab) {
        mgr->pending_new_tab = false;
        terminal_new_tab(state);
    }
}

static void format_tab_label(const TerminalManager *mgr, int idx, char *out, size_t out_sz) {
    int id = terminal_tab_id(mgr, idx);
    const char *raw = terminal_tab_title(mgr, idx);
    if (terminal_tab_has_exited(mgr, idx)) {
        snprintf(out, out_sz, "Terminal %d [exited]", id);
    } else if (raw && raw[0]) {
        if (strlen(raw) > 28)
            snprintf(out, out_sz, "%.25s...", raw);
        else
            snprintf(out, out_sz, "%s", raw);
    } else {
        snprintf(out, out_sz, "Terminal %d", id);
    }
}

static bool TermTabCloseButton(AppState *state, int tab_idx, bool is_active) {
    float scale = state->ui.scale_factor;
    void *cb = alloc_tab_cb(state, tab_idx);
    bool hovered = false;
    CLAY_AUTO_ID({
        .layout = {
            .sizing = {
                .width  = CLAY_SIZING_FIXED(15.0f * scale),
                .height = CLAY_SIZING_FIXED(15.0f * scale),
            },
            .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
        },
        .cornerRadius = CLAY_CORNER_RADIUS(8.0f * scale),
        .backgroundColor = Clay_Hovered()
            ? ui_resolve_color(state, state->ui.roles.tab_close)
            : (Clay_Color){0},
    }) {
        SDL_Texture *icon = icon_get("tab-close", state, 7, 7);
        CLAY_AUTO_ID({
            .layout = {
                .sizing = {
                    .width  = CLAY_SIZING_FIXED(7.0f * scale),
                    .height = CLAY_SIZING_FIXED(7.0f * scale),
                }
            },
            .image = { .imageData = icon },
        }) {}
        if (cb) Clay_OnHover(HandleTermCloseTab, cb);
        hovered = Clay_Hovered();
    }
    TextTooltip(state, hovered, 0x7E00 + tab_idx + (is_active ? 100 : 0), "Close Terminal");
    return hovered;
}

static void TerminalTabBar(AppState *state) {
    TerminalManager *mgr = &state->terminal;
    float scale = state->ui.scale_factor;
    float tab_h = 26.0f * scale;
    float pad_x = 12.0f * scale;
    float close_slot_w = 20.0f * scale;
    Clay_Color active_color   = ui_resolve_color(state, state->ui.roles.tab_active);
    Clay_Color inactive_color = ui_resolve_color(state, state->ui.roles.tab_inactive);
    Clay_Color border_inact   = ui_resolve_color(state, state->ui.roles.border_inactive);
    Clay_Color text_col       = ui_resolve_color(state, state->ui.roles.text_primary);

    term_tab_cb_count = 0;

    CLAY(CLAY_ID("Terminal Tab Bar"), {
        .layout = { .sizing = { .width = CLAY_SIZING_GROW(0) } },
        .clip = { .horizontal = true },
        .backgroundColor = ui_resolve_color(state, state->ui.roles.bar_bg),
        .border = {
            .width = { .betweenChildren = 1 },
            .color = border_inact,
        }
    }) {
        // "+" button on the left to open a new terminal tab.
        bool plus_hovered = false;
        CLAY(CLAY_ID("Terminal New Tab Btn"), {
            .layout = {
                .sizing = {
                    .width  = CLAY_SIZING_FIXED(tab_h),
                    .height = CLAY_SIZING_FIXED(tab_h),
                },
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = Clay_Hovered()
                ? ui_resolve_color(state, state->ui.roles.tab_hover)
                : ui_resolve_color(state, state->ui.roles.bar_bg),
            .border = {
                .width = { .bottom = 2 },
                .color = border_inact,
            }
        }) {
            SDL_Texture *plus_icon = icon_get("new-icon", state, 10, 10);
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {
                        .width  = CLAY_SIZING_FIXED(10.0f * scale),
                        .height = CLAY_SIZING_FIXED(10.0f * scale),
                    }
                },
                .image = { .imageData = plus_icon },
            }) {}
            Clay_OnHover(HandleTermNewTab, state);
            plus_hovered = Clay_Hovered();
            if (plus_hovered) state->input.desired_cursor = SDL_SYSTEM_CURSOR_POINTER;
        }
        TextTooltip(state, plus_hovered, 0x7EFF, "New Terminal");

        // Tabs matching TabBar() styling.
        int count = terminal_tab_count(mgr);
        int active_idx = terminal_active_tab(mgr);
        for (int i = 0; i < count; i++) {
            bool is_active = (i == active_idx);
            char *label = (i < MAX_TERM_TAB_LABELS) ? term_tab_labels[i] : term_tab_labels[0];
            format_tab_label(mgr, i, label, TERM_TAB_LABEL_LEN);

            Clay_String tab_name = {
                .chars = label,
                .length = (int32_t)strlen(label),
                .isStaticallyAllocated = true,
            };

            CLAY(CLAY_IDI_LOCAL("Terminal Tab", i + 1), {
                .layout = {
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                },
                .backgroundColor = is_active ? active_color : inactive_color,
                .border = {
                    .width = { .bottom = is_active ? 0 : 2 },
                    .color = border_inact,
                }
            }) {
                CLAY(CLAY_IDI_LOCAL("Term Tab Pad", i + 1), {
                    .layout = { .sizing = { .width = CLAY_SIZING_FIXED(pad_x) } },
                }) {}

                CLAY(CLAY_IDI_LOCAL("Term Tab Name", i + 1), {
                    .layout = {
                        .sizing = {
                            .width  = CLAY_SIZING_FIT(0),
                            .height = CLAY_SIZING_FIXED(tab_h),
                        },
                        .padding = { .bottom = 4 },
                        .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    }
                }) {
                    CLAY_TEXT(tab_name, CLAY_TEXT_CONFIG({
                        .fontId    = FONT_UI_NORMAL,
                        .fontSize  = (uint16_t)(12.0f * scale),
                        .textColor = is_active
                            ? text_col
                            : ui_resolve_color(state, state->ui.roles.text_faded),
                    }));
                }

                void *sel_cb = alloc_tab_cb(state, i);
                bool show_cross = Clay_Hovered();
                bool block_click = false;

                CLAY(CLAY_IDI_LOCAL("Term Tab Close Slot", i + 1), {
                    .layout = {
                        .sizing = { .width = CLAY_SIZING_FIXED(close_slot_w) },
                        .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
                    }
                }) {
                    if (show_cross)
                        block_click = TermTabCloseButton(state, i, is_active);
                }

                if (show_cross && state->input.middle_pressed_this_frame) {
                    mgr->pending_close_idx = i;
                } else if (sel_cb) {
                    Clay_OnHover(block_click ? NULL : HandleTermSelectTab, sel_cb);
                }
            }
        }

        // Empty filler area (double-click creates a new terminal tab).
        CLAY(CLAY_ID("Terminal Tab bar space"), {
            .layout = {
                .sizing = {
                    .width  = CLAY_SIZING_GROW(0),
                    .height = CLAY_SIZING_GROW(0),
                }
            },
            .border = {
                .width = { .bottom = 2 },
                .color = border_inact,
            }
        }) {
            if (Clay_Hovered() && state->input.left_double_click_this_frame)
                mgr->pending_new_tab = true;
        }

        // Right-side button to hide the terminal panel (keeps sessions alive).
        bool hide_hovered = false;
        CLAY(CLAY_ID("Terminal Hide Btn"), {
            .layout = {
                .sizing = {
                    .width  = CLAY_SIZING_FIXED(tab_h),
                    .height = CLAY_SIZING_FIXED(tab_h),
                },
                .childAlignment = { .x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = Clay_Hovered()
                ? ui_resolve_color(state, state->ui.roles.tab_hover)
                : ui_resolve_color(state, state->ui.roles.bar_bg),
            .border = {
                .width = { .bottom = 2 },
                .color = border_inact,
            }
        }) {
            SDL_Texture *icon = icon_get("tab-close", state, 7, 7);
            CLAY_AUTO_ID({
                .layout = {
                    .sizing = {
                        .width  = CLAY_SIZING_FIXED(7.0f * scale),
                        .height = CLAY_SIZING_FIXED(7.0f * scale),
                    }
                },
                .image = { .imageData = icon },
            }) {}
            Clay_OnHover(HandleTermClosePanel, state);
            hide_hovered = Clay_Hovered();
            if (hide_hovered) state->input.desired_cursor = SDL_SYSTEM_CURSOR_POINTER;
        }
        TextTooltip(state, hide_hovered, 0x7EFE, "Hide Terminal");
    }
}

void TerminalPanel(AppState *state) {
    TerminalManager *mgr = &state->terminal;
    if (!mgr->visible) return;

    float scale = state->ui.scale_factor;
    bool horiz = (mgr->dock == TERM_DOCK_HORIZONTAL);
    float ratio = horiz ? mgr->h_ratio : mgr->v_ratio;
    if (ratio < 0.15f) ratio = 0.15f;
    if (ratio > 0.80f) ratio = 0.80f;

    uint16_t font_size = (uint16_t)(13.0f * scale);
    if (font_size < 8) font_size = 8;
    TTF_Font *font = SDL_Clay_GetRenderFont(&state->rendererData, FONT_BUF_NORMAL, (float)font_size);
    int mw = 0, mh = 0;
    if (font) TTF_GetStringSize(font, "M", 1, &mw, &mh);
    int lh = vline_get_line_height(&state->rendererData, FONT_BUF_NORMAL, font_size);
    mgr->font_id   = FONT_BUF_NORMAL;
    mgr->font_size = font_size;
    mgr->cell_w    = mw > 0 ? (float)mw : (float)font_size * 0.6f;
    mgr->cell_h    = lh > 0 ? (float)lh : (float)font_size * 1.3f;

    Clay_ElementId panel_id = CLAY_ID("Terminal Panel");
    Clay_ElementId body_id  = CLAY_ID("Terminal Body");

    Clay_ElementData pdata = Clay_GetElementData(panel_id);
    Clay_ElementData bdata = Clay_GetElementData(body_id);
    if (pdata.found && bdata.found && bdata.boundingBox.width > 0.0f && bdata.boundingBox.height > 0.0f) {
        Clay_BoundingBox pb = pdata.boundingBox;
        Clay_BoundingBox bb = bdata.boundingBox;
        mgr->has_geometry = true;
        mgr->panel_x = pb.x;
        mgr->panel_y = pb.y;
        mgr->panel_w = pb.width;
        mgr->panel_h = pb.height;
        mgr->grid_x  = bb.x;
        mgr->grid_y  = bb.y;
        mgr->grid_w  = bb.width;
        mgr->grid_h  = bb.height;
        if (horiz) {
            mgr->divider_x = pb.x;
            mgr->divider_y = pb.y;
            mgr->divider_w = pb.width;
            mgr->divider_h = 2.0f;
        } else {
            mgr->divider_x = pb.x;
            mgr->divider_y = pb.y;
            mgr->divider_w = 2.0f;
            mgr->divider_h = pb.height;
        }

        float pad = 6.0f * scale;
        int cols = (int)((bb.width - 2.0f * pad) / mgr->cell_w);
        int rows = (int)((bb.height - 2.0f * pad) / mgr->cell_h);
        if (cols < 1) cols = 1;
        if (rows < 1) rows = 1;
        terminal_resize_cells(mgr, cols, rows);
    } else {
        state->needs_extra_frame = true;
    }

    term_render_data.type = CUSTOM_TYPE_TERMINAL;
    term_render_data.draw = terminal_draw_grid;
    term_render_data.ctx  = state;

    Clay_Color border_col = terminal_is_focused(state)
        ? ui_resolve_color(state, state->ui.roles.border_active)
        : ui_resolve_color(state, state->ui.roles.border_inactive);

    CLAY(panel_id, {
        .layout = {
            .sizing = {
                .width  = horiz ? CLAY_SIZING_GROW(0) : CLAY_SIZING_PERCENT(ratio),
                .height = horiz ? CLAY_SIZING_PERCENT(ratio) : CLAY_SIZING_GROW(0),
            },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
        .backgroundColor = ui_resolve_color(state, state->ui.roles.pane_bg),
        .border = {
            .width = {
                .top  = horiz ? 1 : 0,
                .left = horiz ? 0 : 1,
            },
            .color = border_col,
        }
    }) {
        TerminalTabBar(state);

        // Terminal grid canvas
        CLAY(body_id, {
            .layout = {
                .sizing = {
                    .width  = CLAY_SIZING_GROW(0),
                    .height = CLAY_SIZING_GROW(0),
                },
            },
            .custom = { .customData = &term_render_data },
        }) {}
    }
}
