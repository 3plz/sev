#include "explorer.h"

#include <SDL3/SDL.h>

#include "../command/message.h"
#include "../command/minibuf.h"
#include "../display/icon.h"
#include "../display/theme.h"
#include "../state.h"
#include "../text/buffer_type.h"

typedef struct ExplorerNode {
    char *path;
    Clay_String label;
    bool directory;
    bool expanded;
    struct ExplorerNode *children;
    size_t child_count;
} ExplorerNode;

typedef struct {
    ExplorerNode *node;
    unsigned depth;
} ExplorerRow;

struct Explorer {
    bool visible;
    ExplorerNode root;
    ExplorerRow *rows;
    size_t row_count;
    size_t row_capacity;
    float scroll;
    size_t first_row;
    float row_height;
    Clay_BoundingBox panel;
    Clay_BoundingBox viewport;
};

static void free_node(ExplorerNode *node);

static void clear_children(ExplorerNode *node) {
    for (size_t i = 0; i < node->child_count; i++)
        free_node(&node->children[i]);
    SDL_free(node->children);
    node->children = NULL;
    node->child_count = 0;
    node->expanded = false;
}

static void free_node(ExplorerNode *node) {
    clear_children(node);
    SDL_free(node->path);
}

static int compare_nodes(const void *a, const void *b) {
    const ExplorerNode *left = a;
    const ExplorerNode *right = b;
    if (left->directory != right->directory) return left->directory ? -1 : 1;
    int order = SDL_strcasecmp(left->label.chars, right->label.chars);
    return order ? order : SDL_strcmp(left->label.chars, right->label.chars);
}

typedef struct {
    ExplorerNode *parent;
    size_t capacity;
} DirectoryListing;

static SDL_EnumerationResult SDLCALL add_child(void *userdata, const char *dirname, const char *name) {
    DirectoryListing *listing = userdata;
    ExplorerNode *parent = listing->parent;
    if (SDL_strcmp(name, ".") == 0 || SDL_strcmp(name, "..") == 0)
        return SDL_ENUM_CONTINUE;

    char *path = NULL;
    if (SDL_asprintf(&path, "%s%s", dirname, name) < 0) {
        SDL_OutOfMemory();
        return SDL_ENUM_FAILURE;
    }

    SDL_PathInfo info;
    if (!SDL_GetPathInfo(path, &info) ||
            (info.type != SDL_PATHTYPE_DIRECTORY && info.type != SDL_PATHTYPE_FILE)) {
        SDL_free(path);
        return SDL_ENUM_CONTINUE;
    }

    if (parent->child_count == listing->capacity) {
        size_t capacity = listing->capacity ? listing->capacity * 2 : 32;
        size_t bytes;
        ExplorerNode *children = NULL;
        if (capacity > listing->capacity && SDL_size_mul_check_overflow(capacity, sizeof(*children), &bytes))
            children = SDL_realloc(parent->children, bytes);
        if (!children) {
            SDL_free(path);
            SDL_OutOfMemory();
            return SDL_ENUM_FAILURE;
        }
        parent->children = children;
        listing->capacity = capacity;
    }

    parent->children[parent->child_count++] = (ExplorerNode) {
        .path = path,
        .label = { .chars = path + SDL_strlen(dirname), .length = (int32_t)SDL_strlen(name) },
        .directory = info.type == SDL_PATHTYPE_DIRECTORY,
    };
    return SDL_ENUM_CONTINUE;
}

static void expand_directory(ExplorerNode *node) {
    DirectoryListing listing = {.parent = node};
    if (!SDL_EnumerateDirectory(node->path, add_child, &listing)) {
        clear_children(node);
        char message[256];
        SDL_snprintf(message, sizeof(message), "Cannot list %.*s: %s",
                     node->label.length, node->label.chars, SDL_GetError());
        message_echo(message);
        return;
    }
    if (node->child_count > 1)
        SDL_qsort(node->children, node->child_count, sizeof(*node->children), compare_nodes);
    node->expanded = true;
}

static bool append_rows(Explorer *explorer, ExplorerNode *node, unsigned depth) {
    if (explorer->row_count == explorer->row_capacity) {
        size_t capacity = explorer->row_capacity ? explorer->row_capacity * 2 : 64;
        size_t bytes;
        if (capacity <= explorer->row_capacity ||
            !SDL_size_mul_check_overflow(capacity, sizeof(*explorer->rows), &bytes)) return false;
        ExplorerRow *rows = SDL_realloc(explorer->rows, bytes);
        if (!rows) return false;
        explorer->rows = rows;
        explorer->row_capacity = capacity;
    }
    explorer->rows[explorer->row_count++] = (ExplorerRow){node, depth};
    for (size_t i = 0; i < node->child_count; i++) {
        if (!append_rows(explorer, &node->children[i], depth + 1)) return false;
    }
    return true;
}

static void rebuild_rows(Explorer *explorer) {
    explorer->row_count = 0;
    if (explorer->root.path && !append_rows(explorer, &explorer->root, 0))
        message_echo("Cannot display the file tree: out of memory");
}

static bool is_path_separator(char ch) {
#ifdef _WIN32
    if (ch == '\\') return true;
#endif
    return ch == '/';
}

static Clay_String root_label(const char *path) {
    size_t end = SDL_strlen(path);
    // SDL includes the trailing separator in the working directory path.
    if (end > 1 && is_path_separator(path[end - 1])) end--;
    size_t start = end;
    while (start > 0 && !is_path_separator(path[start - 1])) start--;
    if (start == end) start = 0;
    return (Clay_String){ .chars = path + start, .length = (int32_t)(end - start) };
}

static void sync_root(Explorer *explorer) {
    char *cwd = SDL_GetCurrentDirectory();
    if ((!cwd && !explorer->root.path) ||
        (cwd && explorer->root.path && SDL_strcmp(cwd, explorer->root.path) == 0)) {
        SDL_free(cwd);
        return;
    }

    free_node(&explorer->root);
    explorer->root = (ExplorerNode){.path = cwd, .directory = true};
    explorer->scroll = 0;
    if (cwd) {
        explorer->root.label = root_label(cwd);
        expand_directory(&explorer->root);
    }
    rebuild_rows(explorer);
}

void explorer_toggle(AppState *state) {
    if (!state->explorer) {
        state->explorer = SDL_calloc(1, sizeof(*state->explorer));
        if (!state->explorer) {
            message_echo("Cannot open the file tree: out of memory");
            return;
        }
    }
    state->explorer->visible = !state->explorer->visible;
    state->explorer->panel = (Clay_BoundingBox){0};
    state->explorer->viewport = (Clay_BoundingBox){0};
}

void explorer_destroy(Explorer *explorer) {
    if (!explorer) return;
    free_node(&explorer->root);
    SDL_free(explorer->rows);
    SDL_free(explorer);
}

static bool contains(Clay_BoundingBox box, float x, float y) {
    return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
}

static size_t row_at(const Explorer *explorer, float x, float y) {
    if (!contains(explorer->viewport, x, y) || explorer->row_height <= 0)
        return explorer->row_count;
    return explorer->first_row + (size_t)((y - explorer->viewport.y) / explorer->row_height);
}

bool explorer_click(AppState *state, float x, float y, bool activate) {
    Explorer *explorer = state->explorer;
    if (!explorer || !explorer->visible || !contains(explorer->panel, x, y)) return false;
    if (!activate) return true;

    size_t row = row_at(explorer, x, y);
    if (row >= explorer->row_count) return true;
    ExplorerNode *node = explorer->rows[row].node;
    if (node->directory) {
        if (node->expanded) clear_children(node);
        else expand_directory(node);
        rebuild_rows(explorer);
        explorer->viewport = (Clay_BoundingBox){0};
    } else {
        SDL_PathInfo info;
        if (SDL_strlen(node->path) >= SDL_min(FILE_NAME_MAX, BUFFER_NAME_MAX)) {
            message_echo("File path is too long to open");
        } else if (SDL_GetPathInfo(node->path, &info) && info.type == SDL_PATHTYPE_FILE) {
            if (terminal_is_focused(state)) terminal_unfocus(state);
            file_picker_open_path(state, node->path);
        } else {
            message_echo("File is no longer available");
        }
    }
    return true;
}

static float max_scroll(const Explorer *explorer) {
    if (explorer->row_height <= 0.0f) return 0.0f;
    float page = SDL_floorf(explorer->viewport.height / explorer->row_height);
    return SDL_max(0.0f, (float)explorer->row_count - SDL_max(1.0f, page));
}

bool explorer_scroll(AppState *state, float x, float y, float delta) {
    Explorer *explorer = state->explorer;
    if (!explorer || !explorer->visible || !contains(explorer->panel, x, y)) return false;
    if (!state->minibuf.active && delta != 0.0f)
        explorer->scroll = SDL_clamp(explorer->scroll - delta * 3.0f, 0.0f, max_scroll(explorer));
    return true;
}

static void render_row(AppState *state, ExplorerRow row, size_t index, size_t hover, float width) {
    ExplorerNode *node = row.node;
    float scale = state->ui.scale_factor;
    float inset = SDL_min((8.0f + row.depth * 14.0f) * scale, width * 0.55f);
    Clay_Color text = ui_resolve_color(state, state->ui.roles.text_primary);
    Clay_Color faded = ui_resolve_color(state, state->ui.roles.text_faded);
    CLAY(CLAY_IDI("Explorer Row", index), {
        .layout = {
            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(state->explorer->row_height) },
            .padding = { .left = (uint16_t)inset },
            .childGap = (uint16_t)(5.0f * scale),
            .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
        },
        .backgroundColor = index == hover ? ui_resolve_color(state, state->ui.roles.tab_hover)
                                         : (Clay_Color){0},
    }) {
        CLAY_AUTO_ID({
            .layout = {
                .sizing = { .width = CLAY_SIZING_FIXED(11.0f * scale) },
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
        }) {
            if (node->directory)
                CLAY_TEXT(node->expanded ? CLAY_STRING("-") : CLAY_STRING("+"),
                    CLAY_TEXT_CONFIG({ .fontId = FONT_UI_BOLD, .fontSize = 12.0f * scale,
                                       .textColor = faded }));
        }
        int size = SDL_max(1, (int)(12.0f * scale));
        const char *icon_name = node->directory ? "open-icon" : "icon-unknown-extension";
        CLAY_AUTO_ID({
            .layout = { .sizing = { CLAY_SIZING_FIXED(size), CLAY_SIZING_FIXED(size) } },
            .image = { .imageData = icon_get(icon_name, state, size, size) },
        }) {}
        CLAY_TEXT(node->label, CLAY_TEXT_CONFIG({
            .fontId = node->directory ? FONT_UI_BOLD : FONT_UI_NORMAL,
            .fontSize = 12.0f * scale,
            .textColor = text,
            .wrapMode = CLAY_TEXT_WRAP_NONE,
        }));
    }
}

void explorer_render(AppState *state) {
    Explorer *explorer = state->explorer;
    if (!explorer || !explorer->visible) return;
    sync_root(explorer);

    int win_w = 0, win_h = 0;
    SDL_GetRenderOutputSize(state->rendererData.renderer, &win_w, &win_h);
    float scale = state->ui.scale_factor;
    float width = SDL_min(240.0f * scale, win_w * 0.35f);
    float row_height = SDL_max(1.0f, SDL_roundf(21.0f * scale));
    explorer->row_height = row_height;
    explorer->first_row = (size_t)explorer->scroll;
    size_t hover = row_at(explorer, state->input.mouse_x, state->input.mouse_y);
    if (hover < explorer->row_count && !state->minibuf.active)
        state->input.desired_cursor = SDL_SYSTEM_CURSOR_POINTER;
    else
        hover = explorer->row_count;
    size_t end = SDL_min(explorer->row_count, explorer->first_row + (size_t)(win_h / row_height) + 1);

    CLAY(CLAY_ID("Explorer Panel"), {
        .layout = {
            .sizing = { CLAY_SIZING_FIXED(width), CLAY_SIZING_GROW(0) },
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
        },
        .backgroundColor = ui_resolve_color(state, state->ui.roles.bar_bg),
        .border = { .width = { .right = 1 }, .color = ui_resolve_color(state, state->ui.roles.border_inactive) },
    }) {
        CLAY(CLAY_ID("Explorer Header"), {
            .layout = {
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(27.0f * scale) },
                .padding = { .left = (uint16_t)(8.0f * scale) },
                .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
            },
            .clip = { .horizontal = true },
        }) {
            CLAY_TEXT(CLAY_STRING("FILES"), CLAY_TEXT_CONFIG({
                .fontId = FONT_UI_BOLD, .fontSize = 11.0f * scale,
                .textColor = ui_resolve_color(state, state->ui.roles.text_faded),
            }));
        }
        CLAY(CLAY_ID("Explorer Tree"), {
            .layout = {
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) },
                .layoutDirection = CLAY_TOP_TO_BOTTOM,
            },
            .clip = { .horizontal = true, .vertical = true },
        }) {
            if (!explorer->root.path) {
                CLAY_TEXT(CLAY_STRING("Working directory unavailable"), CLAY_TEXT_CONFIG({
                    .fontId = FONT_UI_NORMAL, .fontSize = 12.0f * scale,
                    .textColor = ui_resolve_color(state, state->ui.roles.text_faded),
                }));
            }
            for (size_t i = explorer->first_row; i < end; i++)
                render_row(state, explorer->rows[i], i, hover, width);
        }
    }
}

void explorer_layout_done(AppState *state) {
    Explorer *explorer = state->explorer;
    if (!explorer || !explorer->visible) return;
    explorer->panel = Clay_GetElementData(CLAY_ID("Explorer Panel")).boundingBox;
    Clay_BoundingBox previous = explorer->viewport;
    explorer->viewport = Clay_GetElementData(CLAY_ID("Explorer Tree")).boundingBox;
    if (previous.x != explorer->viewport.x || previous.y != explorer->viewport.y ||
        previous.width != explorer->viewport.width || previous.height != explorer->viewport.height)
        state->needs_extra_frame = true;
    float limit = max_scroll(explorer);
    if (explorer->scroll > limit) {
        explorer->scroll = limit;
        state->needs_extra_frame = true;
    }
}
