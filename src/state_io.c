#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <chibi/eval.h>
#include "state_io.h"
#include "command/message.h"
#include "command/scheme_internal.h"
#include "file_scanner.h"
#include "lsp/lsp_json.h"

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

// Build the state.json path, creating the directory tree if needed.
// Returns false if the path or its parent directories are unavailable.
static bool state_io_path(char *buf, size_t len) {
#ifdef __EMSCRIPTEN__
    // In WASM, use /tmp/ (always-present MEMFS); pre.js populates this from
    // localStorage before main() runs, and state_io_save() flushes it back.
    snprintf(buf, len, "/tmp/sev-state.json");
    return true;
#else
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;

    int n = snprintf(buf, len, "%s/.local/state/sev/state.json", home);
    if (n < 0 || (size_t)n >= len) return false;

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/.local", home);
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) return false;
    snprintf(dir, sizeof(dir), "%s/.local/state", home);
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) return false;
    snprintf(dir, sizeof(dir), "%s/.local/state/sev", home);
    return mkdir(dir, 0700) == 0 || errno == EEXIST;
#endif
}

static bool load_string(const LspJsonDoc *doc, int token, char *out, size_t capacity) {
    char *value = lsp_json_tok_strdup(doc, token);
    if (!value) return false;
    size_t len = strlen(value);
    bool valid = len > 0 && len < capacity;
    if (valid) memcpy(out, value, len + 1);
    free(value);
    return valid;
}

static void load_recent_projects(AppState *state, const LspJsonDoc *doc) {
    int projects = lsp_json_obj_get(doc, 0, "recent_projects");
    if (!lsp_json_tok_is_arr(doc, projects)) return;
    int end = projects + lsp_json_subtree_size(doc, projects);

    for (int entry = projects + 1; entry < end && state->recent_projects_count < RECENT_PROJECTS_MAX;
         entry += lsp_json_subtree_size(doc, entry)) {
        int path = lsp_json_obj_get(doc, entry, "path");
        RecentProject *rp = &state->recent_projects[state->recent_projects_count];
        if (!load_string(doc, path, rp->path, sizeof(rp->path))) continue;

        rp->last_opened = 0;
        lsp_json_tok_int(doc, lsp_json_obj_get(doc, entry, "last_opened"), &rp->last_opened);
        state->recent_projects_count++;
    }
}

static void load_command_stats(AppState *state, const LspJsonDoc *doc) {
    int commands = lsp_json_obj_get(doc, 0, "commands");
    if (!lsp_json_tok_is_obj(doc, commands)) return;
    int end = commands + lsp_json_subtree_size(doc, commands);

    for (int key = commands + 1; key + 1 < end && state->command_stats_count < COMMAND_STATS_MAX;) {
        int entry = key + lsp_json_subtree_size(doc, key);
        if (entry >= end) break;
        CommandStat *stat = &state->command_stats[state->command_stats_count];

        if (lsp_json_tok_is_obj(doc, entry) && load_string(doc, key, stat->name, sizeof(stat->name))) {
            int64_t freq = 0;
            lsp_json_tok_int(doc, lsp_json_obj_get(doc, entry, "freq"), &freq);
            stat->freq = freq < 0 ? 0 : (freq > INT_MAX ? INT_MAX : (int)freq);
            stat->last_used = 0;
            lsp_json_tok_int(doc, lsp_json_obj_get(doc, entry, "last_used"), &stat->last_used);
            state->command_stats_count++;
        }
        key = entry + lsp_json_subtree_size(doc, entry);
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void state_io_record_command(AppState *state, const char *name) {
    for (int i = 0; i < state->command_stats_count; i++) {
        if (strcmp(state->command_stats[i].name, name) == 0) {
            if (state->command_stats[i].freq < INT_MAX)
                state->command_stats[i].freq++;
            state->command_stats[i].last_used = (int64_t)time(NULL);
            return;
        }
    }
    if (state->command_stats_count >= COMMAND_STATS_MAX) return;
    CommandStat *s = &state->command_stats[state->command_stats_count++];
    strncpy(s->name, name, sizeof(s->name) - 1);
    s->name[sizeof(s->name) - 1] = '\0';
    s->freq = 1;
    s->last_used = (int64_t)time(NULL);
}

bool state_io_save(const AppState *state) {
    char path[PATH_MAX];
    if (!state_io_path(path, sizeof(path))) return false;

    LspStrBuf json;
    lsp_sb_init(&json);
    lsp_sb_append_fmt(&json, "{\n  \"version\": 1,\n  \"first_launch\": %s,\n",
                      state->first_launch ? "true" : "false");

    lsp_sb_append_str(&json, "  \"recent_projects\": [");
    for (int i = 0; i < state->recent_projects_count; i++) {
        const RecentProject *rp = &state->recent_projects[i];
        lsp_sb_append_str(&json, i == 0 ? "\n    {\"path\": " : ",\n    {\"path\": ");
        lsp_sb_append_json_str(&json, rp->path);
        lsp_sb_append_fmt(&json, ", \"last_opened\": %lld}", (long long)rp->last_opened);
    }
    if (state->recent_projects_count > 0) lsp_sb_append_str(&json, "\n  ");
    lsp_sb_append_str(&json, "],\n  \"commands\": {");

    for (int i = 0; i < state->command_stats_count; i++) {
        const CommandStat *stat = &state->command_stats[i];
        lsp_sb_append_str(&json, i == 0 ? "\n    " : ",\n    ");
        lsp_sb_append_json_str(&json, stat->name);
        lsp_sb_append_fmt(&json, ": {\"freq\": %d, \"last_used\": %lld}",
                          stat->freq, (long long)stat->last_used);
    }
    if (state->command_stats_count > 0) lsp_sb_append_str(&json, "\n  ");
    lsp_sb_append_str(&json, "}\n}\n");

    char tmp[PATH_MAX + sizeof(".00000000.tmp")];
    snprintf(tmp, sizeof(tmp), "%s.%08x.tmp", path, (unsigned)SDL_rand_bits());
    FILE *f = json.oom ? NULL : fopen(tmp, "wbx");
    if (!f) {
        lsp_sb_free(&json);
        return false;
    }
    bool written = fwrite(json.data, 1, json.len, f) == json.len;
    if (fclose(f) != 0) written = false;
    lsp_sb_free(&json);
    if (!written || !SDL_RenamePath(tmp, path)) {
        remove(tmp);
        return false;
    }
#ifdef __EMSCRIPTEN__
    // Read the just-written file and persist it to localStorage.
    EM_ASM({
        sevFlushStateToLocalStorage();
    });
#endif
    return true;
}

bool state_io_load(AppState *state) {
    char path[PATH_MAX];
    if (!state_io_path(path, sizeof(path))) return false;

    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT) {
            state->first_launch = true;
#ifdef __EMSCRIPTEN__
            // Seed the demo project so it appears in recent-projects on first load.
            RecentProject *rp = &state->recent_projects[0];
            strncpy(rp->path, "/demo", sizeof(rp->path) - 1);
            rp->path[sizeof(rp->path) - 1] = '\0';
            rp->last_opened = (int64_t)time(NULL);
            state->recent_projects_count = 1;
#endif
            return true;
        }
        return false;
    }

    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size <= 0 || size > INT_MAX || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    char *json = malloc((size_t)size);
    if (!json) {
        fclose(f);
        return false;
    }
    bool complete = fread(json, 1, (size_t)size, f) == (size_t)size;
    fclose(f);

    LspJsonDoc doc;
    if (!complete || !lsp_json_parse(&doc, json, (size_t)size)) {
        free(json);
        return false;
    }
    bool valid = lsp_json_tok_is_obj(&doc, 0) && lsp_json_subtree_size(&doc, 0) == doc.count;
    if (valid) {
        state->first_launch = false;
        state->recent_projects_count = 0;
        state->command_stats_count = 0;
        load_recent_projects(state, &doc);
        load_command_stats(state, &doc);
    }
    lsp_json_free(&doc);
    free(json);
    return valid;
}

// ---------------------------------------------------------------------------
// Scheme bindings
// ---------------------------------------------------------------------------

sexp scm_record_command_usage(sexp ctx, sexp self, sexp n, sexp sym) {
    if (!sexp_symbolp(sym)) return SEXP_VOID;
    const char *name = sexp_string_data(sexp_symbol_to_string(ctx, sym));
    state_io_record_command(G, name);
    return SEXP_VOID;
}

void state_io_update_recent_project(AppState *state, const char *path) {
    int64_t now = (int64_t)time(NULL);

    for (int i = 0; i < state->recent_projects_count; i++) {
        if (strcmp(state->recent_projects[i].path, path) == 0) {
            state->recent_projects[i].last_opened = now;
            return;
        }
    }

    if (state->recent_projects_count < RECENT_PROJECTS_MAX) {
        RecentProject *rp = &state->recent_projects[state->recent_projects_count++];
        strncpy(rp->path, path, sizeof(rp->path) - 1);
        rp->path[sizeof(rp->path) - 1] = '\0';
        rp->last_opened = now;
    } else {
        int oldest = 0;
        for (int i = 1; i < state->recent_projects_count; i++) {
            if (state->recent_projects[i].last_opened <
                    state->recent_projects[oldest].last_opened)
                oldest = i;
        }
        strncpy(state->recent_projects[oldest].path, path,
                sizeof(state->recent_projects[oldest].path) - 1);
        state->recent_projects[oldest].path[sizeof(state->recent_projects[oldest].path) - 1] = '\0';
        state->recent_projects[oldest].last_opened = now;
    }
#ifdef __EMSCRIPTEN__
    // Eagerly persist recent-project changes — SDL_AppQuit is unreliable in the browser.
    state_io_save(state);
#endif
}

// (%update-recent-project! path) — Scheme binding
sexp scm_update_recent_project(sexp ctx, sexp self, sexp n, sexp spath) {
    (void)ctx; (void)self; (void)n;
    if (!sexp_stringp(spath)) return SEXP_VOID;
    state_io_update_recent_project(G, sexp_string_data(spath));
    return SEXP_VOID;
}

// (%chdir path) — change the process working directory.
// Returns #t on success, #f on failure.
sexp scm_chdir(sexp ctx, sexp self, sexp n, sexp spath) {
    (void)ctx; (void)self; (void)n;
    if (!sexp_stringp(spath)) return SEXP_FALSE;
    if (chdir(sexp_string_data(spath)) == 0)
        return SEXP_TRUE;
    return SEXP_FALSE;
}

// (%open-recent-project! n) — open the nth (1-based) most recently accessed
// project in display order (sorted by last_opened desc). Returns #f silently
// if n is out of range or chdir fails.
sexp scm_open_recent_project(sexp ctx, sexp self, sexp n, sexp sidx) {
    (void)ctx; (void)self; (void)n;
    if (!sexp_fixnump(sidx)) return SEXP_FALSE;
    int idx = (int)sexp_unbox_fixnum(sidx);
    AppState *state = G;
    int count = state->recent_projects_count;
    if (idx < 1 || idx > count) return SEXP_FALSE;

    int order[RECENT_PROJECTS_MAX];
    for (int i = 0; i < count; i++) order[i] = i;
    for (int i = 1; i < count; i++) {
        int tmp = order[i], j = i - 1;
        while (j >= 0 && state->recent_projects[order[j]].last_opened <
                         state->recent_projects[tmp].last_opened) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = tmp;
    }

    const char *path = state->recent_projects[order[idx - 1]].path;
    if (chdir(path) != 0) return SEXP_FALSE;
    state_io_update_recent_project(state, path);
    scanner_restart(&state->scanner);
    static char msg[PATH_MAX + 32];
    snprintf(msg, sizeof(msg), "Opened project %s", path);
    message_echo(msg);
    return SEXP_TRUE;
}
