#pragma once

#include <stdbool.h>

struct AppState;
typedef struct Explorer Explorer;

void explorer_toggle(struct AppState *state);
void explorer_render(struct AppState *state);
void explorer_layout_done(struct AppState *state);
bool explorer_click(struct AppState *state, float x, float y, bool activate);
bool explorer_scroll(struct AppState *state, float x, float y, float delta);
void explorer_destroy(Explorer *explorer);
