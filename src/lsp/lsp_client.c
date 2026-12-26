#include "lsp.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../state.h"
#include "../command/message.h"
#include "../command/scheme_internal.h"
#include "../display/pane.h"
#include "../display/tab.h"
#include "../text/buffer.h"
#include "../text/buffer_type.h"

#define LSP_DEBOUNCE_MS 180

#ifndef __EMSCRIPTEN__

// ---- Queue of incoming JSON payloads (reader thread -> main thread) ---------

typedef struct LspMsgNode {
    char              *json;
    size_t             len;
    struct LspMsgNode *next;
} LspMsgNode;

typedef enum {
    LSP_REQ_INIT = 1,
    LSP_REQ_HOVER,
    LSP_REQ_DEFINITION,
    LSP_REQ_SHUTDOWN,
} LspReqKind;

typedef struct {
    int        id;
    LspReqKind kind;
    char      *uri;
} LspPendingReq;

typedef struct LspServer {
    char           *root;
    char           *root_uri;
    char           *command;
    char          **languages;
    size_t          lang_count;

    bool            initialized;
    SDL_AtomicInt   dead;
    SDL_AtomicInt   stop;

    int             next_id;
    LspPendingReq  *pending;
    size_t          pending_count;
    size_t          pending_cap;

    SDL_Process    *proc;
    SDL_IOStream   *stdin_stream;
    SDL_IOStream   *stdout_stream;
    SDL_Thread     *reader_thread;

    SDL_Mutex      *in_mutex;
    LspMsgNode     *in_head;
    LspMsgNode     *in_tail;
    SDL_AtomicInt   wakeup_pending;
} LspServer;

// ---- Helpers ----------------------------------------------------------------

static void push_lsp_event(void) {
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_USER;
    ev.user.code = LSP_EVENT;
    SDL_PushEvent(&ev);
}

static Uint32 lsp_debounce_timer_cb(void *ud, SDL_TimerID id, Uint32 interval) {
    (void)id; (void)interval;
    LspManager *mgr = ud;
    SDL_SetAtomicInt(&mgr->debounce_scheduled, 0);
    push_lsp_event();
    return 0; // one-shot
}

static char *resolve_abs_path(const char *path) {
    if (!path || !path[0]) return NULL;
    char *real = realpath(path, NULL);
    if (real) return real;
    if (path[0] == '/') return strdup(path);
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return strdup(path);
    size_t clen = strlen(cwd), plen = strlen(path);
    char *out = malloc(clen + 1 + plen + 1);
    if (!out) return NULL;
    memcpy(out, cwd, clen);
    out[clen] = '/';
    memcpy(out + clen + 1, path, plen + 1);
    return out;
}

static bool path_is_under_root(const char *path, const char *root) {
    if (!path || !root) return false;
    size_t rlen = strlen(root);
    if (rlen == 0) return false;
    if (rlen == 1 && root[0] == '/') return path[0] == '/';
    if (strncmp(path, root, rlen) != 0) return false;
    return path[rlen] == '/' || path[rlen] == '\0';
}

static void server_add_language(LspServer *srv, const char *lang) {
    if (!srv || !lang || !lang[0]) return;
    for (size_t i = 0; i < srv->lang_count; i++) {
        if (strcmp(srv->languages[i], lang) == 0) return;
    }
    char **nl = realloc(srv->languages, (srv->lang_count + 1) * sizeof(char *));
    if (!nl) return;
    srv->languages = nl;
    srv->languages[srv->lang_count] = strdup(lang);
    if (srv->languages[srv->lang_count])
        srv->lang_count++;
}

static bool server_handles_language(const LspServer *srv, const char *lang) {
    if (!srv || !lang) return false;
    for (size_t i = 0; i < srv->lang_count; i++) {
        if (strcmp(srv->languages[i], lang) == 0) return true;
    }
    return false;
}

// ---- Incoming queue ---------------------------------------------------------

static void server_enqueue_msg(LspServer *srv, char *json, size_t len) {
    LspMsgNode *node = malloc(sizeof(LspMsgNode));
    if (!node) {
        free(json);
        return;
    }
    node->json = json;
    node->len  = len;
    node->next = NULL;

    SDL_LockMutex(srv->in_mutex);
    if (srv->in_tail) srv->in_tail->next = node;
    else              srv->in_head = node;
    srv->in_tail = node;
    SDL_UnlockMutex(srv->in_mutex);

    if (SDL_CompareAndSwapAtomicInt(&srv->wakeup_pending, 0, 1))
        push_lsp_event();
}

static LspMsgNode *server_dequeue_all(LspServer *srv) {
    SDL_LockMutex(srv->in_mutex);
    LspMsgNode *head = srv->in_head;
    srv->in_head = NULL;
    srv->in_tail = NULL;
    SDL_SetAtomicInt(&srv->wakeup_pending, 0);
    SDL_UnlockMutex(srv->in_mutex);
    return head;
}

static void free_msg_list(LspMsgNode *head) {
    while (head) {
        LspMsgNode *next = head->next;
        free(head->json);
        free(head);
        head = next;
    }
}

// ---- Reader thread & I/O ----------------------------------------------------

static int lsp_reader_thread_fn(void *data) {
    LspServer *srv = data;
    LspFrameBuf fb;
    lsp_frame_buf_init(&fb);
    char chunk[8192];

    while (!SDL_GetAtomicInt(&srv->stop)) {
        size_t n = SDL_ReadIO(srv->stdout_stream, chunk, sizeof(chunk));
        if (n > 0) {
            if (!lsp_frame_buf_push(&fb, chunk, n))
                break;
            for (;;) {
                size_t msg_len = 0;
                char *json = lsp_frame_buf_pop(&fb, &msg_len);
                if (!json) break;
                server_enqueue_msg(srv, json, msg_len);
            }
            continue;
        }
        SDL_IOStatus st = SDL_GetIOStatus(srv->stdout_stream);
        if (st == SDL_IO_STATUS_NOT_READY) {
            SDL_Delay(5);
            continue;
        }
        break;
    }

    lsp_frame_buf_free(&fb);
    SDL_SetAtomicInt(&srv->dead, 1);
    if (SDL_CompareAndSwapAtomicInt(&srv->wakeup_pending, 0, 1))
        push_lsp_event();
    return 0;
}

static bool server_send_json(LspServer *srv, const char *json) {
    if (!srv || !json || !srv->stdin_stream || SDL_GetAtomicInt(&srv->dead))
        return false;
    size_t frame_len = 0;
    char *frame = lsp_frame_encode(json, strlen(json), &frame_len);
    if (!frame) return false;

    size_t written = 0;
    Uint64 deadline = SDL_GetTicks() + 2000;
    bool ok = true;
    while (written < frame_len) {
        size_t n = SDL_WriteIO(srv->stdin_stream, frame + written, frame_len - written);
        if (n > 0) {
            written += n;
            continue;
        }
        SDL_IOStatus st = SDL_GetIOStatus(srv->stdin_stream);
        if (st == SDL_IO_STATUS_NOT_READY && SDL_GetTicks() < deadline) {
            SDL_Delay(2);
            continue;
        }
        ok = false;
        break;
    }
    if (ok) ok = SDL_FlushIO(srv->stdin_stream);
    if (!ok) {
        // A partial frame leaves the server waiting for the rest of its body.
        SDL_SetAtomicInt(&srv->dead, 1);
        push_lsp_event();
    }
    free(frame);
    return ok;
}

static int server_track_request(LspServer *srv, LspReqKind kind, const char *uri) {
    if (srv->next_id == INT_MAX) return 0;
    if (srv->pending_count == srv->pending_cap) {
        size_t new_cap = srv->pending_cap ? srv->pending_cap * 2 : 16;
        size_t bytes;
        if (new_cap <= srv->pending_cap ||
            !SDL_size_mul_check_overflow(new_cap, sizeof(*srv->pending), &bytes)) return 0;
        LspPendingReq *pending = realloc(srv->pending, bytes);
        if (!pending) return 0;
        srv->pending = pending;
        srv->pending_cap = new_cap;
    }
    char *request_uri = uri ? strdup(uri) : NULL;
    if (uri && !request_uri) return 0;
    int id = srv->next_id++;
    srv->pending[srv->pending_count++] = (LspPendingReq){ id, kind, request_uri };
    return id;
}

static bool server_pop_request(LspServer *srv, int id, LspPendingReq *out) {
    for (size_t i = 0; i < srv->pending_count; i++) {
        if (srv->pending[i].id == id) {
            *out = srv->pending[i];
            srv->pending[i] = srv->pending[--srv->pending_count];
            return true;
        }
    }
    return false;
}

// ---- Diagnostics storage ----------------------------------------------------

static LspDocDiagnostics *find_doc_diags(LspManager *mgr, const char *uri) {
    if (!uri) return NULL;
    for (size_t i = 0; i < mgr->diag_count; i++) {
        if (strcmp(mgr->diagnostics[i].uri, uri) == 0)
            return &mgr->diagnostics[i];
    }
    return NULL;
}

static void set_doc_diags(LspManager *mgr, LspDiagnosticsResult *res) {
    LspDocDiagnostics *slot = find_doc_diags(mgr, res->uri);
    if (!slot) {
        if (mgr->diag_count >= mgr->diag_cap) {
            size_t new_cap = mgr->diag_cap ? mgr->diag_cap * 2 : 8;
            LspDocDiagnostics *nd = realloc(mgr->diagnostics, new_cap * sizeof(LspDocDiagnostics));
            if (!nd) {
                lsp_free_diagnostics_result(res);
                return;
            }
            mgr->diagnostics = nd;
            mgr->diag_cap = new_cap;
        }
        slot = &mgr->diagnostics[mgr->diag_count++];
        slot->uri   = res->uri;
        res->uri    = NULL;
        slot->items = NULL;
        slot->count = 0;
    }
    for (size_t i = 0; i < slot->count; i++)
        free(slot->items[i].message);
    free(slot->items);
    slot->items = res->items;
    slot->count = res->count;
    res->items = NULL;
    res->count = 0;
    lsp_free_diagnostics_result(res);
    mgr->diag_gen++;
}

static void clear_doc_diags(LspManager *mgr, const char *uri) {
    for (size_t i = 0; i < mgr->diag_count; i++) {
        if (strcmp(mgr->diagnostics[i].uri, uri) == 0) {
            free(mgr->diagnostics[i].uri);
            for (size_t j = 0; j < mgr->diagnostics[i].count; j++)
                free(mgr->diagnostics[i].items[j].message);
            free(mgr->diagnostics[i].items);
            mgr->diagnostics[i] = mgr->diagnostics[--mgr->diag_count];
            mgr->diag_gen++;
            return;
        }
    }
}

// ---- Attachments ------------------------------------------------------------

static LspAttachment *find_attachment(LspManager *mgr, const Buffer *buf) {
    if (!buf) return NULL;
    for (size_t i = 0; i < mgr->att_count; i++) {
        if (mgr->attachments[i].buf == buf)
            return &mgr->attachments[i];
    }
    return NULL;
}

static void free_attachment_fields(LspAttachment *att) {
    free(att->uri);
    free(att->path);
    free(att->language_id);
    memset(att, 0, sizeof(*att));
}

static LspAttachment *add_attachment(LspManager *mgr, Buffer *buf, LspServer *srv,
                                     const char *abs_path, const char *uri,
                                     const char *language_id) {
    LspAttachment *existing = find_attachment(mgr, buf);
    if (existing) {
        existing->server = srv;
        return existing;
    }
    if (mgr->att_count >= mgr->att_cap) {
        size_t new_cap = mgr->att_cap ? mgr->att_cap * 2 : 8;
        LspAttachment *na = realloc(mgr->attachments, new_cap * sizeof(LspAttachment));
        if (!na) return NULL;
        mgr->attachments = na;
        mgr->att_cap = new_cap;
    }
    LspAttachment *att = &mgr->attachments[mgr->att_count++];
    memset(att, 0, sizeof(*att));
    att->buf           = buf;
    att->uri           = strdup(uri);
    att->path          = strdup(abs_path);
    att->language_id   = strdup(language_id);
    att->server        = srv;
    att->version       = 1;
    att->last_edit_seq = buf->edit_sequence;
    att->did_open_sent = false;
    return att;
}

static bool uri_still_attached(const LspManager *mgr, const char *uri) {
    for (size_t i = 0; i < mgr->att_count; i++) {
        if (mgr->attachments[i].uri && strcmp(mgr->attachments[i].uri, uri) == 0)
            return true;
    }
    return false;
}

static bool send_did_open(LspAttachment *att) {
    if (!att || !att->server || !att->server->initialized || att->did_open_sent)
        return false;
    char *text = buffer_text(att->buf);
    char *msg = lsp_build_did_open(att->uri, att->language_id, att->version, text ? text : "");
    free(text);
    bool ok = msg && server_send_json(att->server, msg);
    free(msg);
    if (ok) {
        att->did_open_sent     = true;
        att->last_edit_seq     = att->buf->edit_sequence;
        att->pending_change_ms = 0;
    }
    return ok;
}

static bool flush_did_change(LspAttachment *att) {
    if (!att || !att->server || !att->server->initialized || !att->did_open_sent)
        return false;
    if (att->buf->edit_sequence == att->last_edit_seq && att->pending_change_ms == 0)
        return false;
    att->version++;
    char *text = buffer_text(att->buf);
    char *msg = lsp_build_did_change_full(att->uri, att->version, text ? text : "");
    free(text);
    bool ok = msg && server_send_json(att->server, msg);
    free(msg);
    if (ok) {
        att->last_edit_seq     = att->buf->edit_sequence;
        att->pending_change_ms = 0;
    }
    return ok;
}

static void flush_pending_opens_for_server(LspManager *mgr, LspServer *srv) {
    for (size_t i = 0; i < mgr->att_count; i++) {
        if (mgr->attachments[i].server == srv && !mgr->attachments[i].did_open_sent)
            send_did_open(&mgr->attachments[i]);
    }
}

// ---- Hover & definition handling --------------------------------------------

static void show_hover_text(const char *text) {
    if (!text || !text[0]) {
        message_echo("No hover info");
        return;
    }
    const char *nl = strchr(text, '\n');
    size_t len = strlen(text);
    if (!nl && len <= 160) {
        message_echo(text);
        return;
    }

    Buffer *lsp_buf = buffer_get_by_name("*LSP*");
    if (!lsp_buf) lsp_buf = buffer_create("*LSP*");
    if (lsp_buf) {
        Buffer *saved = buffer_get_current();
        buffer_set_current(lsp_buf);
        buffer_clear(lsp_buf);
        insert_string(lsp_buf, text);
        insert_string(lsp_buf, "\n");
        point_set(buffer_start());
        buffer_set_current(saved);
    }

    size_t first_len = nl ? (size_t)(nl - text) : len;
    if (first_len > 140) first_len = 140;
    char preview[200];
    snprintf(preview, sizeof(preview), "%.*s... (see *LSP*)", (int)first_len, text);
    message_echo(preview);
}

static Buffer *find_buffer_by_path(const char *target_path) {
    char *target_abs = resolve_abs_path(target_path);
    Buffer *cur = buffer_get_current();
    if (!cur) {
        free(target_abs);
        return NULL;
    }
    // Walk doubly-linked buffer list via head
    Buffer *head = cur;
    while (head->prev) head = head->prev;
    for (Buffer *b = head; b; b = b->next) {
        if (!b->file_name[0]) continue;
        if (strcmp(b->file_name, target_path) == 0) {
            free(target_abs);
            return b;
        }
        char *b_abs = resolve_abs_path(b->file_name);
        bool match = target_abs && b_abs && strcmp(b_abs, target_abs) == 0;
        free(b_abs);
        if (match) {
            free(target_abs);
            return b;
        }
    }
    free(target_abs);
    return NULL;
}

static void jump_to_location(AppState *state, const LspLocation *loc) {
    char *path = lsp_uri_to_path(loc->uri);
    if (!path) {
        message_echo("LSP: unsupported definition URI");
        return;
    }

    pane_push_jump();

    Buffer *target = find_buffer_by_path(path);
    if (!target) {
        target = buffer_get_by_name(path);
        if (!target) {
            target = buffer_create(path);
            if (!target) {
                free(path);
                message_echo("LSP: failed to create buffer for definition");
                return;
            }
            buffer_set_current(target);
            set_file_name(path);
            if (!buffer_read()) {
                free(path);
                message_echo("LSP: failed to open definition file");
                return;
            }
            lsp_on_buffer_open(state, target);
        }
    }

    Pane *pane = pane_get_active();
    if (pane && pane->type == PANE_CONTENT && pane->content.active_tab) {
        Tab *existing = pane_tab_for_buffer(pane, target);
        if (existing) {
            pane->content.active_tab = existing;
            sync_active_buffer();
        } else {
            display_tab_new(pane, target);
            sync_active_buffer();
        }
    } else {
        tab_new_with_buffer(buffer_get_name(target), false);
    }

    buffer_set_current(target);
    char *text = buffer_text(target);
    size_t len = text ? strlen(text) : 0;
    size_t byte_pos = lsp_line_col_to_byte(text ? text : "", len, loc->line, loc->character);
    free(text);
    point_set(count_to_location(byte_pos));

    char msg[PATH_MAX + 64];
    snprintf(msg, sizeof(msg), "%s:%u:%u", path, loc->line + 1u, loc->character + 1u);
    message_echo(msg);
    free(path);
}

// ---- Message dispatch -------------------------------------------------------

static void handle_server_message(AppState *state, LspServer *srv, const char *json, size_t len) {
    LspJsonDoc doc;
    if (!lsp_json_parse(&doc, json, len) || !lsp_json_tok_is_obj(&doc, 0)) {
        lsp_json_free(&doc);
        return;
    }

    int method_idx = lsp_json_obj_get(&doc, 0, "method");
    int id_idx     = lsp_json_obj_get(&doc, 0, "id");

    if (method_idx >= 0 && id_idx >= 0) {
        // Server-to-client request: reply null so server does not block.
        int64_t req_id = 0;
        if (lsp_json_tok_int(&doc, id_idx, &req_id)) {
            char *resp = lsp_build_null_response(req_id);
            if (resp) {
                server_send_json(srv, resp);
                free(resp);
            }
        }
        lsp_json_free(&doc);
        return;
    }

    if (method_idx >= 0) {
        // Notification
        if (lsp_json_tok_eq(&doc, method_idx, "textDocument/publishDiagnostics")) {
            int params_idx = lsp_json_obj_get(&doc, 0, "params");
            LspDiagnosticsResult res;
            if (lsp_parse_diagnostics_params(&doc, params_idx, &res))
                set_doc_diags(&state->lsp, &res);
        }
        lsp_json_free(&doc);
        return;
    }

    if (id_idx >= 0) {
        // Response to client request
        int64_t resp_id = 0;
        if (!lsp_json_tok_int(&doc, id_idx, &resp_id) || resp_id <= 0 || resp_id > INT_MAX) {
            lsp_json_free(&doc);
            return;
        }
        LspPendingReq req;
        if (!server_pop_request(srv, (int)resp_id, &req)) {
            lsp_json_free(&doc);
            return;
        }

        int err_idx = lsp_json_obj_get(&doc, 0, "error");
        int result_idx = lsp_json_obj_get(&doc, 0, "result");

        switch (req.kind) {
        case LSP_REQ_INIT:
            if (err_idx >= 0) {
                message_echo("LSP initialize failed");
                SDL_SetAtomicInt(&srv->dead, 1);
            } else {
                srv->initialized = true;
                char *init_note = lsp_build_initialized();
                if (init_note) {
                    server_send_json(srv, init_note);
                    free(init_note);
                }
                flush_pending_opens_for_server(&state->lsp, srv);
                char msg[256];
                snprintf(msg, sizeof(msg), "LSP ready: %s", srv->command);
                message_echo(msg);
            }
            break;
        case LSP_REQ_HOVER:
            if (err_idx >= 0 || result_idx < 0) {
                message_echo("No hover info");
            } else {
                char *text = lsp_parse_hover_result(&doc, result_idx);
                show_hover_text(text);
                free(text);
            }
            break;
        case LSP_REQ_DEFINITION:
            if (err_idx >= 0 || result_idx < 0) {
                message_echo("No definition found");
            } else {
                LspLocation loc;
                if (lsp_parse_definition_result(&doc, result_idx, &loc)) {
                    jump_to_location(state, &loc);
                    lsp_free_location(&loc);
                } else {
                    message_echo("No definition found");
                }
            }
            break;
        case LSP_REQ_SHUTDOWN:
            break;
        }
        free(req.uri);
    }

    lsp_json_free(&doc);
}

// ---- Server lifecycle -------------------------------------------------------

static LspServer *find_server(LspManager *mgr, const char *root, const char *command) {
    for (size_t i = 0; i < mgr->server_count; i++) {
        LspServer *s = mgr->servers[i];
        if (!SDL_GetAtomicInt(&s->dead) &&
            strcmp(s->root, root) == 0 &&
            strcmp(s->command, command) == 0)
            return s;
    }
    return NULL;
}

static LspServer *find_server_for_file(LspManager *mgr, const char *abs_path, const char *lang) {
    LspServer *best = NULL;
    size_t best_len = 0;
    for (size_t i = 0; i < mgr->server_count; i++) {
        LspServer *s = mgr->servers[i];
        if (SDL_GetAtomicInt(&s->dead)) continue;
        if (!server_handles_language(s, lang)) continue;
        if (!path_is_under_root(abs_path, s->root)) continue;
        size_t rlen = strlen(s->root);
        if (!best || rlen > best_len) {
            best = s;
            best_len = rlen;
        }
    }
    return best;
}

static void server_destroy(LspServer *srv, bool graceful) {
    if (!srv) return;
    if (graceful && srv->initialized && !SDL_GetAtomicInt(&srv->dead)) {
        int id = server_track_request(srv, LSP_REQ_SHUTDOWN, NULL);
        char *sd = id ? lsp_build_shutdown(id) : NULL;
        if (sd) { server_send_json(srv, sd); free(sd); }
        char *ex = lsp_build_exit();
        if (ex) { server_send_json(srv, ex); free(ex); }
        SDL_Delay(50);
    }

    SDL_SetAtomicInt(&srv->stop, 1);
    if (srv->proc) {
        SDL_KillProcess(srv->proc, false);
        SDL_WaitProcess(srv->proc, false, NULL);
    }
    if (srv->reader_thread) {
        SDL_WaitThread(srv->reader_thread, NULL);
        srv->reader_thread = NULL;
    }
    if (srv->proc) {
        SDL_KillProcess(srv->proc, true);
        SDL_WaitProcess(srv->proc, true, NULL);
        SDL_DestroyProcess(srv->proc);
        srv->proc = NULL;
    }
    srv->stdin_stream  = NULL;
    srv->stdout_stream = NULL;

    if (srv->in_mutex) {
        free_msg_list(server_dequeue_all(srv));
        SDL_DestroyMutex(srv->in_mutex);
    }

    for (size_t i = 0; i < srv->pending_count; i++)
        free(srv->pending[i].uri);
    free(srv->pending);
    for (size_t i = 0; i < srv->lang_count; i++)
        free(srv->languages[i]);
    free(srv->languages);
    free(srv->root);
    free(srv->root_uri);
    free(srv->command);
    free(srv);
}

static void remove_server_from_manager(LspManager *mgr, LspServer *srv, bool graceful) {
    // Drop attachments referencing srv
    for (size_t i = 0; i < mgr->att_count; ) {
        if (mgr->attachments[i].server == srv) {
            char *uri = strdup(mgr->attachments[i].uri);
            free_attachment_fields(&mgr->attachments[i]);
            mgr->attachments[i] = mgr->attachments[--mgr->att_count];
            if (uri && !uri_still_attached(mgr, uri))
                clear_doc_diags(mgr, uri);
            free(uri);
        } else {
            i++;
        }
    }

    for (size_t i = 0; i < mgr->server_count; i++) {
        if (mgr->servers[i] == srv) {
            mgr->servers[i] = mgr->servers[--mgr->server_count];
            break;
        }
    }
    server_destroy(srv, graceful);
}

static LspServer *spawn_server(const char *root, const char *cmdline) {
    int argc = 0;
    char **argv = NULL;
    if (!lsp_split_cmdline(cmdline, &argc, &argv))
        return NULL;

    char *resolved_bin = NULL;
    if (argc > 0 && argv[0]) {
        resolved_bin = lsp_install_resolve_bin(argv[0]);
        if (resolved_bin) {
            free(argv[0]);
            argv[0] = resolved_bin;
        }
    }

    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) {
        lsp_free_argv(argc, argv);
        return NULL;
    }
    SDL_Environment *env = lsp_install_build_env();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv);
    if (env)
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env);
    SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, root);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);

    SDL_Process *proc = SDL_CreateProcessWithProperties(props);
    if (env) SDL_DestroyEnvironment(env);
    SDL_DestroyProperties(props);
    lsp_free_argv(argc, argv);
    if (!proc) return NULL;

    SDL_PropertiesID rprops = SDL_GetProcessProperties(proc);
    SDL_IOStream *in_stream  = SDL_GetPointerProperty(rprops, SDL_PROP_PROCESS_STDIN_POINTER, NULL);
    SDL_IOStream *out_stream = SDL_GetPointerProperty(rprops, SDL_PROP_PROCESS_STDOUT_POINTER, NULL);
    if (!in_stream || !out_stream) {
        SDL_KillProcess(proc, true);
        SDL_WaitProcess(proc, true, NULL);
        SDL_DestroyProcess(proc);
        return NULL;
    }

    LspServer *srv = calloc(1, sizeof(LspServer));
    if (!srv) {
        SDL_KillProcess(proc, true);
        SDL_WaitProcess(proc, true, NULL);
        SDL_DestroyProcess(proc);
        return NULL;
    }
    srv->root          = strdup(root);
    srv->root_uri      = lsp_path_to_uri(root);
    srv->command       = strdup(cmdline);
    srv->next_id       = 1;
    srv->proc          = proc;
    srv->stdin_stream  = in_stream;
    srv->stdout_stream = out_stream;
    srv->in_mutex      = SDL_CreateMutex();
    SDL_SetAtomicInt(&srv->dead, 0);
    SDL_SetAtomicInt(&srv->stop, 0);
    SDL_SetAtomicInt(&srv->wakeup_pending, 0);

    if (!srv->root || !srv->root_uri || !srv->command || !srv->in_mutex) {
        server_destroy(srv, false);
        return NULL;
    }

    srv->reader_thread = SDL_CreateThread(lsp_reader_thread_fn, "lsp-reader", srv);
    if (!srv->reader_thread) {
        server_destroy(srv, false);
        return NULL;
    }

    int init_id = server_track_request(srv, LSP_REQ_INIT, NULL);
    char *init_msg = init_id ? lsp_build_initialize(init_id, srv->root_uri, (int)getpid()) : NULL;
    bool sent = init_msg && server_send_json(srv, init_msg);
    free(init_msg);
    if (!sent) {
        server_destroy(srv, false);
        return NULL;
    }
    return srv;
}

// ---- Cursor-line diagnostic echo -------------------------------------------

static void update_cursor_diag_echo(AppState *state) {
    LspManager *mgr = &state->lsp;
    if (state->minibuf.active || state->input.current_focus != FOCUS_PANE)
        return;
    Buffer *buf = buffer_get_current();
    if (!buf) return;

    size_t count = 0;
    const LspDiagnostic *diags = lsp_get_diagnostics(state, buf, &count);
    uint32_t line0 = (uint32_t)(point_get_line(buf) > 0 ? point_get_line(buf) - 1 : 0);

    if (buf == mgr->last_echo_buf && line0 == mgr->last_echo_line && mgr->diag_gen == mgr->last_echo_gen)
        return;
    mgr->last_echo_buf  = buf;
    mgr->last_echo_line = line0;
    mgr->last_echo_gen  = mgr->diag_gen;

    const LspDiagnostic *best = NULL;
    for (size_t i = 0; i < count; i++) {
        if (diags[i].start_line <= line0 && line0 <= diags[i].end_line) {
            if (!best || diags[i].severity < best->severity)
                best = &diags[i];
        }
    }

    if (best && best->message) {
        const char *tag = best->severity == 1 ? "Error" :
                          best->severity == 2 ? "Warn"  :
                          best->severity == 3 ? "Info"  : "Hint";
        char msg[512];
        snprintf(msg, sizeof(msg), "[%s] %s", tag, best->message);
        for (char *p = msg; *p; p++)
            if (*p == '\n' || *p == '\r') *p = ' ';
        message_echo(msg);
        mgr->echo_showing_diag = true;
    } else if (mgr->echo_showing_diag) {
        message_echo_clear();
        mgr->echo_showing_diag = false;
    }
}

// ---- Public API -------------------------------------------------------------

bool lsp_manager_init(LspManager *mgr) {
    memset(mgr, 0, sizeof(*mgr));
    SDL_SetAtomicInt(&mgr->debounce_scheduled, 0);
    return true;
}

void lsp_manager_shutdown(LspManager *mgr) {
    if (!mgr) return;
    if (mgr->debounce_timer) {
        SDL_RemoveTimer(mgr->debounce_timer);
        mgr->debounce_timer = 0;
    }
    while (mgr->server_count > 0)
        remove_server_from_manager(mgr, mgr->servers[mgr->server_count - 1], true);

    for (size_t i = 0; i < mgr->att_count; i++)
        free_attachment_fields(&mgr->attachments[i]);
    free(mgr->attachments);
    free(mgr->servers);

    for (size_t i = 0; i < mgr->diag_count; i++) {
        free(mgr->diagnostics[i].uri);
        for (size_t j = 0; j < mgr->diagnostics[i].count; j++)
            free(mgr->diagnostics[i].items[j].message);
        free(mgr->diagnostics[i].items);
    }
    free(mgr->diagnostics);
    memset(mgr, 0, sizeof(*mgr));
}

bool lsp_manager_tick(AppState *state) {
    LspManager *mgr = &state->lsp;
    bool changed = false;

    // Drain incoming messages from all live servers
    for (size_t i = 0; i < mgr->server_count; i++) {
        LspServer *srv = mgr->servers[i];
        LspMsgNode *list = server_dequeue_all(srv);
        for (LspMsgNode *n = list; n; n = n->next) {
            handle_server_message(state, srv, n->json, n->len);
            changed = true;
        }
        free_msg_list(list);
    }

    // Reap dead servers
    for (size_t i = 0; i < mgr->server_count; ) {
        LspServer *srv = mgr->servers[i];
        if (SDL_GetAtomicInt(&srv->dead)) {
            char msg[256];
            snprintf(msg, sizeof(msg), "LSP exited: %s", srv->command);
            message_echo(msg);
            remove_server_from_manager(mgr, srv, false);
            changed = true;
        } else {
            i++;
        }
    }

    // Debounced full-document didChange sync
    Uint64 now = SDL_GetTicks();
    bool need_timer = false;
    for (size_t i = 0; i < mgr->att_count; i++) {
        LspAttachment *att = &mgr->attachments[i];
        if (!att->did_open_sent || !att->server || !att->server->initialized)
            continue;
        if (att->buf->edit_sequence != att->last_edit_seq) {
            if (att->pending_change_ms == 0)
                att->pending_change_ms = now;
            if (now - att->pending_change_ms >= LSP_DEBOUNCE_MS)
                flush_did_change(att);
            else
                need_timer = true;
        }
    }
    if (need_timer && SDL_CompareAndSwapAtomicInt(&mgr->debounce_scheduled, 0, 1)) {
        mgr->debounce_timer = SDL_AddTimer(LSP_DEBOUNCE_MS, lsp_debounce_timer_cb, mgr);
        if (!mgr->debounce_timer)
            SDL_SetAtomicInt(&mgr->debounce_scheduled, 0);
    }

    update_cursor_diag_echo(state);
    return changed;
}

bool lsp_start(AppState *state, const char *cmdline) {
    Buffer *buf = buffer_get_current();
    if (!buf || !buf->file_name[0]) {
        message_echo("LSP: buffer has no associated file");
        return false;
    }
    const char *cmd = (cmdline && cmdline[0]) ? cmdline : "clangd";

    char *abs_path = resolve_abs_path(buf->file_name);
    if (!abs_path) {
        message_echo("LSP: failed to resolve file path");
        return false;
    }
    char cwd[PATH_MAX] = {0};
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = '\0';

    char root[PATH_MAX];
    if (!lsp_detect_root(abs_path, cwd, root, sizeof(root))) {
        free(abs_path);
        message_echo("LSP: failed to determine workspace root");
        return false;
    }
    const char *lang = lsp_infer_language_id(abs_path);
    char *uri = lsp_path_to_uri(abs_path);
    if (!uri) {
        free(abs_path);
        return false;
    }

    LspManager *mgr = &state->lsp;
    LspServer *srv = find_server(mgr, root, cmd);
    bool spawned = false;
    if (!srv) {
        srv = spawn_server(root, cmd);
        if (!srv) {
            free(uri);
            free(abs_path);
            char msg[256];
            snprintf(msg, sizeof(msg), "LSP: failed to start '%s'", cmd);
            message_echo(msg);
            return false;
        }
        if (mgr->server_count >= mgr->server_cap) {
            size_t new_cap = mgr->server_cap ? mgr->server_cap * 2 : 4;
            LspServer **ns = realloc(mgr->servers, new_cap * sizeof(LspServer *));
            if (!ns) {
                server_destroy(srv, false);
                free(uri);
                free(abs_path);
                return false;
            }
            mgr->servers = ns;
            mgr->server_cap = new_cap;
        }
        mgr->servers[mgr->server_count++] = srv;
        spawned = true;
    }

    server_add_language(srv, lang);
    LspAttachment *att = add_attachment(mgr, buf, srv, abs_path, uri, lang);
    free(uri);
    free(abs_path);
    if (!att) return false;

    if (srv->initialized) {
        if (!att->did_open_sent) send_did_open(att);
        char msg[256];
        snprintf(msg, sizeof(msg), "LSP attached: %s", cmd);
        message_echo(msg);
    } else if (spawned) {
        char msg[256];
        snprintf(msg, sizeof(msg), "LSP starting: %.64s (%.160s)", cmd, root);
        message_echo(msg);
    }
    return true;
}

bool lsp_stop(AppState *state) {
    Buffer *buf = buffer_get_current();
    LspAttachment *att = find_attachment(&state->lsp, buf);
    if (!att || !att->server) {
        message_echo("LSP: no server attached to current buffer");
        return false;
    }
    char cmd_copy[128];
    snprintf(cmd_copy, sizeof(cmd_copy), "%s", att->server->command);
    remove_server_from_manager(&state->lsp, att->server, true);
    char msg[200];
    snprintf(msg, sizeof(msg), "LSP stopped: %s", cmd_copy);
    message_echo(msg);
    return true;
}

bool lsp_stop_all(AppState *state) {
    size_t n = state->lsp.server_count;
    while (state->lsp.server_count > 0)
        remove_server_from_manager(&state->lsp, state->lsp.servers[state->lsp.server_count - 1], true);
    char msg[128];
    snprintf(msg, sizeof(msg), "LSP: stopped %zu server(s)", n);
    message_echo(msg);
    return n > 0;
}

static bool send_pos_command(AppState *state, LspReqKind kind) {
    Buffer *buf = buffer_get_current();
    LspAttachment *att = find_attachment(&state->lsp, buf);
    if (!att || !att->server) {
        message_echo("LSP: buffer is not attached (run lsp-start)");
        return false;
    }
    if (!att->server->initialized) {
        message_echo("LSP: server is still initializing");
        return false;
    }
    if (!att->did_open_sent) send_did_open(att);
    else                     flush_did_change(att);

    char *text = buffer_text(buf);
    size_t len = text ? strlen(text) : 0;
    uint32_t line0 = 0, char16 = 0;
    lsp_byte_to_line_col(text ? text : "", len, point_get(buf).pos, &line0, &char16);
    free(text);

    int id = server_track_request(att->server, kind, att->uri);
    if (!id) return false;
    char *req = (kind == LSP_REQ_HOVER)
        ? lsp_build_hover(id, att->uri, line0, char16)
        : lsp_build_definition(id, att->uri, line0, char16);
    bool ok = req && server_send_json(att->server, req);
    free(req);
    if (!ok) {
        LspPendingReq pending;
        if (server_pop_request(att->server, id, &pending)) free(pending.uri);
    }
    return ok;
}

bool lsp_hover(AppState *state) {
    return send_pos_command(state, LSP_REQ_HOVER);
}

bool lsp_definition(AppState *state) {
    return send_pos_command(state, LSP_REQ_DEFINITION);
}

void lsp_on_buffer_open(AppState *state, Buffer *buf) {
    if (!state || !buf || !buf->file_name[0]) return;
    LspManager *mgr = &state->lsp;
    LspAttachment *existing = find_attachment(mgr, buf);
    if (existing) {
        if (existing->server->initialized) {
            if (!existing->did_open_sent) send_did_open(existing);
            else                          flush_did_change(existing);
        }
        return;
    }

    char *abs_path = resolve_abs_path(buf->file_name);
    if (!abs_path) return;
    const char *lang = lsp_infer_language_id(abs_path);
    LspServer *srv = find_server_for_file(mgr, abs_path, lang);
    if (srv) {
        char *uri = lsp_path_to_uri(abs_path);
        if (uri) {
            LspAttachment *att = add_attachment(mgr, buf, srv, abs_path, uri, lang);
            if (att && srv->initialized)
                send_did_open(att);
            free(uri);
        }
    }
    free(abs_path);
}

void lsp_on_buffer_save(AppState *state, Buffer *buf) {
    if (!state || !buf) return;
    LspAttachment *att = find_attachment(&state->lsp, buf);
    if (!att || !att->server || !att->server->initialized) return;
    if (!att->did_open_sent) {
        send_did_open(att);
        return;
    }
    flush_did_change(att);
    char *text = buffer_text(buf);
    char *msg = lsp_build_did_save(att->uri, text);
    free(text);
    if (msg) {
        server_send_json(att->server, msg);
        free(msg);
    }
}

void lsp_on_buffer_close(AppState *state, Buffer *buf) {
    if (!state || !buf) return;
    LspManager *mgr = &state->lsp;
    for (size_t i = 0; i < mgr->att_count; i++) {
        if (mgr->attachments[i].buf != buf) continue;
        LspAttachment *att = &mgr->attachments[i];
        if (att->did_open_sent && att->server && !SDL_GetAtomicInt(&att->server->dead)) {
            char *msg = lsp_build_did_close(att->uri);
            if (msg) {
                server_send_json(att->server, msg);
                free(msg);
            }
        }
        char *uri = strdup(att->uri);
        free_attachment_fields(att);
        mgr->attachments[i] = mgr->attachments[--mgr->att_count];
        if (uri && !uri_still_attached(mgr, uri))
            clear_doc_diags(mgr, uri);
        free(uri);
        if (mgr->last_echo_buf == buf) {
            mgr->last_echo_buf = NULL;
            if (mgr->echo_showing_diag) {
                message_echo_clear();
                mgr->echo_showing_diag = false;
            }
        }
        return;
    }
}

const LspDiagnostic *lsp_get_diagnostics(const AppState *state,
                                         const Buffer *buf,
                                         size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!state || !buf) return NULL;
    const LspManager *mgr = &state->lsp;
    for (size_t i = 0; i < mgr->att_count; i++) {
        if (mgr->attachments[i].buf != buf) continue;
        const char *uri = mgr->attachments[i].uri;
        for (size_t j = 0; j < mgr->diag_count; j++) {
            if (strcmp(mgr->diagnostics[j].uri, uri) == 0) {
                if (out_count) *out_count = mgr->diagnostics[j].count;
                return mgr->diagnostics[j].items;
            }
        }
        return NULL;
    }
    return NULL;
}

#else // __EMSCRIPTEN__

bool lsp_manager_init(LspManager *mgr) {
    memset(mgr, 0, sizeof(*mgr));
    return true;
}

void lsp_manager_shutdown(LspManager *mgr) { (void)mgr; }
bool lsp_manager_tick(AppState *state) { (void)state; return false; }

bool lsp_start(AppState *state, const char *cmdline) {
    (void)state; (void)cmdline;
    message_echo("LSP is not supported in browser builds");
    return false;
}

bool lsp_stop(AppState *state) { (void)state; return false; }
bool lsp_stop_all(AppState *state) { (void)state; return false; }
bool lsp_hover(AppState *state) { (void)state; return false; }
bool lsp_definition(AppState *state) { (void)state; return false; }
void lsp_on_buffer_open(AppState *state, Buffer *buf) { (void)state; (void)buf; }
void lsp_on_buffer_save(AppState *state, Buffer *buf) { (void)state; (void)buf; }
void lsp_on_buffer_close(AppState *state, Buffer *buf) { (void)state; (void)buf; }

const LspDiagnostic *lsp_get_diagnostics(const AppState *state,
                                         const Buffer *buf,
                                         size_t *out_count) {
    (void)state; (void)buf;
    if (out_count) *out_count = 0;
    return NULL;
}

#endif // __EMSCRIPTEN__

// ---- Scheme primitives ------------------------------------------------------

sexp scm_lsp_start(sexp ctx, sexp self, sexp n, sexp scmd) {
    (void)self; (void)n;
    const char *cmd = (sexp_stringp(scmd) && sexp_string_size(scmd) > 0)
        ? sexp_string_data(scmd)
        : "clangd";
    return lsp_start(G, cmd) ? SEXP_TRUE : SEXP_FALSE;
}

sexp scm_lsp_stop(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    return lsp_stop(G) ? SEXP_TRUE : SEXP_FALSE;
}

sexp scm_lsp_stop_all(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    return lsp_stop_all(G) ? SEXP_TRUE : SEXP_FALSE;
}

sexp scm_lsp_hover(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    return lsp_hover(G) ? SEXP_TRUE : SEXP_FALSE;
}

sexp scm_lsp_definition(sexp ctx, sexp self, sexp n) {
    (void)ctx; (void)self; (void)n;
    return lsp_definition(G) ? SEXP_TRUE : SEXP_FALSE;
}
