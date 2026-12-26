#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lsp_install.h"
#include "../../command/message.h"
#include "../../state.h"

#ifndef __EMSCRIPTEN__

#include "../../text/buffer.h"
#include "install_internal.h"

typedef struct LspInstallLogNode {
    char                     *line;
    struct LspInstallLogNode *next;
} LspInstallLogNode;

static void push_install_event(void) {
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_USER;
    ev.user.code = LSP_INSTALL_EVENT;
    SDL_PushEvent(&ev);
}

static void push_log(void *ud, const char *line) {
    LspInstallManager *mgr = ud;
    if (!mgr || !line) return;
    LspInstallLogNode *node = malloc(sizeof(*node));
    if (!node) return;
    node->line = strdup(line);
    if (!node->line) {
        free(node);
        return;
    }
    node->next = NULL;

    SDL_LockMutex(mgr->lock);
    if (mgr->log_tail) mgr->log_tail->next = node;
    else mgr->log_head = node;
    mgr->log_tail = node;
    SDL_UnlockMutex(mgr->lock);

    push_install_event();
}

static void install_logf(LspInstallManager *mgr, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    push_log(mgr, buf);
}

static void append_lines_to_install_buffer(LspInstallLogNode *list) {
    if (!list) return;
    Buffer *buf = buffer_get_by_name("*LSP-Install*");
    if (!buf) buf = buffer_create("*LSP-Install*");
    if (!buf) return;

    Buffer *saved = buffer_get_current();
    buffer_set_current(buf);
    point_set(buffer_end());
    for (LspInstallLogNode *n = list; n; n = n->next) {
        insert_string(buf, n->line);
        insert_string(buf, "\n");
    }
    buffer_set_current(saved);
}

static void free_log_list(LspInstallLogNode *list) {
    while (list) {
        LspInstallLogNode *next = list->next;
        free(list->line);
        free(list);
        list = next;
    }
}

static void sync_installed_cache_from_disk(LspInstallManager *mgr) {
    char root[LSP_INSTALL_PATH_MAX];
    if (!lsp_install_root_dir(root, sizeof(root))) return;

    LspManifest m;
    if (!lsp_manifest_load(root, &m)) return;

    SDL_LockMutex(mgr->lock);
    mgr->installed_count = 0;
    for (int i = 0; i < m.count && mgr->installed_count < 32; i++) {
        snprintf(mgr->installed_ids[mgr->installed_count++],
                 sizeof(mgr->installed_ids[0]), "%s", m.entries[i].id);
    }
    SDL_UnlockMutex(mgr->lock);
}

static void record_manifest_entry(LspInstallJob *job,
                                  const char *id,
                                  const char *version,
                                  const char *kind,
                                  const char *bin,
                                  const char *dir) {
    LspManifest m;
    if (!lsp_manifest_load(job->root_dir, &m)) {
        install_logf(job->mgr, "Cannot read installation manifest for %s", id);
        return;
    }
    lsp_manifest_set(&m, id, version, kind, bin, dir);
    if (!lsp_manifest_save(job->root_dir, &m))
        install_logf(job->mgr, "Cannot save installation manifest for %s", id);
}

// ---- Install recipes --------------------------------------------------------

static bool locate_exe_in_dir(const char *dir, const char *bin_name,
                              const char *hint, char *out, size_t len) {
    char target[128];
    snprintf(target, sizeof(target), "%s%s", bin_name, lsp_install_exe_ext());

    if (hint && hint[0]) {
        char hname[160];
        snprintf(hname, sizeof(hname), "%s%s", hint, lsp_install_exe_ext());
        lsp_install_path_join(out, len, dir, hname);
        if (lsp_install_file_exists(out)) return true;
        // Also try without appending ext in case hint already had it
        lsp_install_path_join(out, len, dir, hint);
        if (lsp_install_file_exists(out)) return true;
    }

    // Try direct root / bin/
    lsp_install_path_join(out, len, dir, target);
    if (lsp_install_file_exists(out)) return true;

    char bin_sub[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(bin_sub, sizeof(bin_sub), dir, "bin");
    lsp_install_path_join(out, len, bin_sub, target);
    if (lsp_install_file_exists(out)) return true;

    return lsp_install_find_file_recursive(dir, target, 4, out, len);
}

static bool install_gh_spec(LspInstallJob *job,
                            const LspServerSpec *spec,
                            char *out_version, size_t ver_len) {
    LspInstallManager *mgr = job->mgr;

    // Install companion binary first if declared and missing everywhere.
    if (spec->gh.companion_id && spec->gh.companion_id[0]) {
        const LspServerSpec *comp = lsp_install_find_companion(spec->gh.companion_id);
        if (comp) {
            char existing[LSP_INSTALL_PATH_MAX];
            char local_bin[LSP_INSTALL_PATH_MAX];
            char comp_exe[128];
            snprintf(comp_exe, sizeof(comp_exe), "%s%s", comp->bin_name, lsp_install_exe_ext());
            lsp_install_path_join(local_bin, sizeof(local_bin), job->bin_dir, comp_exe);
            if (!lsp_install_file_exists(local_bin) &&
                !lsp_install_find_on_path(comp->bin_name, existing, sizeof(existing))) {
                install_logf(mgr, "Installing required companion: %s", comp->display_name);
                char cver[128] = {0};
                if (!install_gh_spec(job, comp, cver, sizeof(cver))) {
                    install_logf(mgr, "Failed to install companion %s", comp->display_name);
                    return false;
                }
                record_manifest_entry(job, comp->id, cver, "gh-release", comp->bin_name, comp->id);
            } else {
                install_logf(mgr, "Companion %s already available", comp->display_name);
            }
        }
    }

    if (SDL_GetAtomicInt(&mgr->cancel)) return false;

    char api_url[512];
    snprintf(api_url, sizeof(api_url),
             spec->gh.use_releases_list
                 ? "https://api.github.com/repos/%s/releases?per_page=15"
                 : "https://api.github.com/repos/%s/releases/latest",
             spec->gh.repo);
    install_logf(mgr, "Fetching release metadata: %s", spec->gh.repo);

    char *json = NULL;
    size_t jlen = 0;
    if (!lsp_install_http_get_mem(api_url, true, &mgr->cancel, push_log, mgr, &json, &jlen))
        return false;

    char dl_url[1024] = {0};
    char asset_name[256] = {0};
    char tag[128] = {0};
    LspArchiveKind akind = LSP_ARCHIVE_AUTO;
    bool picked = lsp_install_pick_gh_asset_from_json(
        &spec->gh, job->plat, json, jlen, spec->gh.use_releases_list,
        dl_url, sizeof(dl_url), asset_name, sizeof(asset_name),
        tag, sizeof(tag), &akind);
    free(json);

    if (!picked) {
        install_logf(mgr, "No prebuilt release asset for %s on this OS/arch", spec->display_name);
        return false;
    }

    char stage_root[LSP_INSTALL_PATH_MAX];
    char archive_path[LSP_INSTALL_PATH_MAX];
    char extract_dir[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(stage_root, sizeof(stage_root), job->staging_dir, spec->id);
    lsp_install_rm_rf(stage_root);
    if (!lsp_install_mkdir_p(stage_root)) return false;

    lsp_install_path_join(archive_path, sizeof(archive_path), stage_root, asset_name);
    lsp_install_path_join(extract_dir,  sizeof(extract_dir),  stage_root, "extract");

    install_logf(mgr, "Downloading %s (%s)...", asset_name, tag[0] ? tag : "latest");
    if (!lsp_install_http_download(dl_url, archive_path, &mgr->cancel, push_log, mgr)) {
        lsp_install_rm_rf(stage_root);
        return false;
    }

    char raw_name[128];
    snprintf(raw_name, sizeof(raw_name), "%s%s", spec->gh.bin_name, lsp_install_exe_ext());
    install_logf(mgr, "Extracting %s...", asset_name);
    if (!lsp_install_extract_archive(archive_path, extract_dir, akind, raw_name,
                                     &mgr->cancel, push_log, mgr)) {
        lsp_install_rm_rf(stage_root);
        return false;
    }

    char lib_dest[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(lib_dest, sizeof(lib_dest), job->lib_dir, spec->id);

    char final_exe[LSP_INSTALL_PATH_MAX] = {0};
    if (spec->gh.keep_full_dir) {
        char inner[LSP_INSTALL_PATH_MAX];
        const char *src_dir = lsp_install_single_subdir(extract_dir, inner, sizeof(inner))
                            ? inner : extract_dir;
        if (!lsp_install_replace_dir(src_dir, lib_dest)) {
            install_logf(mgr, "Failed to move %s into lib/", spec->id);
            lsp_install_rm_rf(stage_root);
            return false;
        }
        if (!locate_exe_in_dir(lib_dest, spec->gh.bin_name, spec->gh.inner_bin_hint,
                               final_exe, sizeof(final_exe))) {
            install_logf(mgr, "Could not locate binary '%s' in %s", spec->gh.bin_name, lib_dest);
            lsp_install_rm_rf(stage_root);
            return false;
        }
        lsp_install_chmod_exec(final_exe);
    } else {
        char found[LSP_INSTALL_PATH_MAX];
        if (!locate_exe_in_dir(extract_dir, spec->gh.bin_name, spec->gh.inner_bin_hint,
                               found, sizeof(found))) {
            install_logf(mgr, "Could not locate binary '%s' in extracted archive", spec->gh.bin_name);
            lsp_install_rm_rf(stage_root);
            return false;
        }
        char pkg_dir[LSP_INSTALL_PATH_MAX];
        char pkg_exe[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(pkg_dir, sizeof(pkg_dir), stage_root, "pkg");
        if (!lsp_install_mkdir_p(pkg_dir)) {
            lsp_install_rm_rf(stage_root);
            return false;
        }
        lsp_install_path_join(pkg_exe, sizeof(pkg_exe), pkg_dir, raw_name);
        if (!lsp_install_copy_file(found, pkg_exe, true)) {
            install_logf(mgr, "Failed to copy binary for %s", spec->id);
            lsp_install_rm_rf(stage_root);
            return false;
        }
        if (!lsp_install_replace_dir(pkg_dir, lib_dest)) {
            install_logf(mgr, "Failed to move %s into lib/", spec->id);
            lsp_install_rm_rf(stage_root);
            return false;
        }
        lsp_install_path_join(final_exe, sizeof(final_exe), lib_dest, raw_name);
    }

    const char *extra_path = spec->gh.companion_id ? job->bin_dir : NULL;
    if (!lsp_install_create_bin_link(job->bin_dir, spec->gh.bin_name, final_exe, extra_path)) {
        install_logf(mgr, "Failed to create bin entry for %s", spec->gh.bin_name);
        lsp_install_rm_rf(stage_root);
        return false;
    }

    lsp_install_rm_rf(stage_root);
    if (out_version && ver_len > 0) snprintf(out_version, ver_len, "%s", tag);
    return true;
}

static bool install_npm_spec(LspInstallJob *job,
                             const LspServerSpec *spec,
                             char *out_version, size_t ver_len) {
    LspInstallManager *mgr = job->mgr;
    char node_exe[LSP_INSTALL_PATH_MAX] = {0};
    char npm_exe[LSP_INSTALL_PATH_MAX] = {0};
    char rt_bin[LSP_INSTALL_PATH_MAX] = {0};

    if (!lsp_install_ensure_node(job, node_exe, sizeof(node_exe),
                                 npm_exe, sizeof(npm_exe),
                                 rt_bin, sizeof(rt_bin),
                                 push_log, mgr)) {
        return false;
    }
    if (SDL_GetAtomicInt(&mgr->cancel)) return false;

    char stage_dir[LSP_INSTALL_PATH_MAX];
    char lib_dest[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(stage_dir, sizeof(stage_dir), job->staging_dir, spec->id);
    lsp_install_path_join(lib_dest,  sizeof(lib_dest),  job->lib_dir,     spec->id);
    lsp_install_rm_rf(stage_dir);
    if (!lsp_install_mkdir_p(stage_dir)) return false;

    SDL_Environment *env = SDL_CreateEnvironment(true);
    if (env && rt_bin[0]) lsp_install_append_path_env(env, rt_bin);

    const char *argv[16];
    int i = 0;
    argv[i++] = npm_exe;
    argv[i++] = "install";
    argv[i++] = "--prefix";
    argv[i++] = stage_dir;
    argv[i++] = "--no-audit";
    argv[i++] = "--no-fund";
    for (size_t p = 0; p < 4 && spec->npm_pkgs[p]; p++)
        argv[i++] = spec->npm_pkgs[p];
    argv[i] = NULL;

    install_logf(mgr, "Running npm install for %s...", spec->display_name);
    int rc = lsp_install_run_proc(argv, env, stage_dir, &mgr->cancel, push_log, mgr, NULL, NULL);
    if (env) SDL_DestroyEnvironment(env);
    if (rc != 0) {
        install_logf(mgr, "npm install failed (exit %d)", rc);
        lsp_install_rm_rf(stage_dir);
        return false;
    }

    if (!lsp_install_replace_dir(stage_dir, lib_dest)) {
        install_logf(mgr, "Failed to move %s into lib/", spec->id);
        lsp_install_rm_rf(stage_dir);
        return false;
    }

    char nm_bin[LSP_INSTALL_PATH_MAX];
    char bin_entry[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(nm_bin, sizeof(nm_bin), lib_dest, "node_modules");
    lsp_install_path_join(nm_bin, sizeof(nm_bin), nm_bin,   ".bin");
#ifdef _WIN32
    char rel_cmd[160];
    snprintf(rel_cmd, sizeof(rel_cmd), "%s.cmd", spec->npm_bin_rel);
    lsp_install_path_join(bin_entry, sizeof(bin_entry), nm_bin, rel_cmd);
#else
    lsp_install_path_join(bin_entry, sizeof(bin_entry), nm_bin, spec->npm_bin_rel);
#endif
    if (!lsp_install_file_exists(bin_entry)) {
        install_logf(mgr, "Expected npm binary not found: %s", bin_entry);
        return false;
    }

    if (!lsp_install_create_bin_link(job->bin_dir, spec->bin_name, bin_entry,
                                     rt_bin[0] ? rt_bin : NULL)) {
        install_logf(mgr, "Failed to create bin wrapper for %s", spec->bin_name);
        return false;
    }

    if (out_version && ver_len > 0) snprintf(out_version, ver_len, "npm-latest");
    return true;
}

static bool install_pip_venv_spec(LspInstallJob *job,
                                  const LspServerSpec *spec,
                                  char *out_version, size_t ver_len) {
    LspInstallManager *mgr = job->mgr;
    char py_exe[LSP_INSTALL_PATH_MAX] = {0};
    char rt_bin[LSP_INSTALL_PATH_MAX] = {0};

    if (!lsp_install_ensure_python(job, py_exe, sizeof(py_exe),
                                   rt_bin, sizeof(rt_bin),
                                   push_log, mgr)) {
        return false;
    }
    if (SDL_GetAtomicInt(&mgr->cancel)) return false;

    // Create venv directly at lib/<id> so embedded shebangs stay valid.
    char lib_dest[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(lib_dest, sizeof(lib_dest), job->lib_dir, spec->id);
    lsp_install_rm_rf(lib_dest);

    install_logf(mgr, "Creating Python venv for %s...", spec->display_name);
    const char *venv_argv[] = { py_exe, "-m", "venv", lib_dest, NULL };
    int rc = lsp_install_run_proc(venv_argv, NULL, NULL, &mgr->cancel, push_log, mgr, NULL, NULL);
    if (rc != 0) {
        install_logf(mgr, "Failed to create venv (exit %d)", rc);
        lsp_install_rm_rf(lib_dest);
        return false;
    }

    char venv_bin[LSP_INSTALL_PATH_MAX];
    char venv_py[LSP_INSTALL_PATH_MAX];
#ifdef _WIN32
    lsp_install_path_join(venv_bin, sizeof(venv_bin), lib_dest, "Scripts");
    lsp_install_path_join(venv_py,  sizeof(venv_py),  venv_bin, "python.exe");
#else
    lsp_install_path_join(venv_bin, sizeof(venv_bin), lib_dest, "bin");
    lsp_install_path_join(venv_py,  sizeof(venv_py),  venv_bin, "python");
#endif

    const char *pip_argv[16];
    int i = 0;
    pip_argv[i++] = venv_py;
    pip_argv[i++] = "-m";
    pip_argv[i++] = "pip";
    pip_argv[i++] = "install";
    pip_argv[i++] = "--upgrade";
    for (size_t p = 0; p < 4 && spec->pip_pkgs[p]; p++)
        pip_argv[i++] = spec->pip_pkgs[p];
    pip_argv[i] = NULL;

    install_logf(mgr, "Installing Python package(s) for %s...", spec->display_name);
    rc = lsp_install_run_proc(pip_argv, NULL, NULL, &mgr->cancel, push_log, mgr, NULL, NULL);
    if (rc != 0) {
        install_logf(mgr, "pip install failed (exit %d)", rc);
        lsp_install_rm_rf(lib_dest);
        return false;
    }

    char target_bin[LSP_INSTALL_PATH_MAX];
    char bname[160];
    snprintf(bname, sizeof(bname), "%s%s", spec->pip_bin_name, lsp_install_exe_ext());
    lsp_install_path_join(target_bin, sizeof(target_bin), venv_bin, bname);
    if (!lsp_install_file_exists(target_bin)) {
        install_logf(mgr, "Expected venv binary not found: %s", target_bin);
        lsp_install_rm_rf(lib_dest);
        return false;
    }

    if (!lsp_install_create_bin_link(job->bin_dir, spec->bin_name, target_bin,
                                     rt_bin[0] ? rt_bin : NULL)) {
        install_logf(mgr, "Failed to create bin wrapper for %s", spec->bin_name);
        lsp_install_rm_rf(lib_dest);
        return false;
    }

    if (out_version && ver_len > 0) snprintf(out_version, ver_len, "pip-latest");
    return true;
}

static int install_worker_fn(void *data) {
    LspInstallJob *job = data;
    LspInstallManager *mgr = job->mgr;
    const LspServerSpec *spec = job->spec;

    install_logf(mgr, "=== Installing %s ===", spec->display_name);
    char version[128] = {0};
    const char *kind_str = "manual";
    bool ok = false;

    if (!lsp_install_ensure_layout(job->root_dir,
                                   job->bin_dir, sizeof(job->bin_dir),
                                   job->lib_dir, sizeof(job->lib_dir),
                                   job->runtime_dir, sizeof(job->runtime_dir),
                                   job->staging_dir, sizeof(job->staging_dir))) {
        install_logf(mgr, "Failed to create directory layout at %s", job->root_dir);
    } else {
        switch (spec->kind) {
        case LSP_INSTALL_KIND_GH_RELEASE:
            kind_str = "gh-release";
            ok = install_gh_spec(job, spec, version, sizeof(version));
            break;
        case LSP_INSTALL_KIND_NPM:
            kind_str = "npm";
            ok = install_npm_spec(job, spec, version, sizeof(version));
            break;
        case LSP_INSTALL_KIND_PIP_VENV:
            kind_str = "pip-venv";
            ok = install_pip_venv_spec(job, spec, version, sizeof(version));
            break;
        default:
            ok = false;
            break;
        }
    }

    if (ok) {
        record_manifest_entry(job, spec->id, version, kind_str, spec->bin_name, spec->id);
        install_logf(mgr, "=== Done: %s (%s) ===", spec->display_name, version[0] ? version : "ok");
    } else if (SDL_GetAtomicInt(&mgr->cancel)) {
        install_logf(mgr, "=== Cancelled: %s ===", spec->display_name);
    } else {
        install_logf(mgr, "=== Failed: %s (see *LSP-Install*) ===", spec->display_name);
    }

    SDL_LockMutex(mgr->lock);
    mgr->done_ok = ok;
    snprintf(mgr->done_server, sizeof(mgr->done_server), "%s", spec->id);
    if (ok)
        snprintf(mgr->done_msg, sizeof(mgr->done_msg), "LSP installed: %s", spec->display_name);
    else if (SDL_GetAtomicInt(&mgr->cancel))
        snprintf(mgr->done_msg, sizeof(mgr->done_msg), "LSP install cancelled: %s", spec->display_name);
    else
        snprintf(mgr->done_msg, sizeof(mgr->done_msg), "LSP install failed: %s (see *LSP-Install*)", spec->display_name);
    SDL_UnlockMutex(mgr->lock);

    SDL_SetAtomicInt(&mgr->running, 0);
    SDL_SetAtomicInt(&mgr->done_pending, 1);
    push_install_event();
    return ok ? 0 : 1;
}

// ---- Public API -------------------------------------------------------------

bool lsp_install_init(LspInstallManager *mgr) {
    if (!mgr) return false;
    memset(mgr, 0, sizeof(*mgr));
    mgr->lock = SDL_CreateMutex();
    if (!mgr->lock) return false;
    SDL_SetAtomicInt(&mgr->cancel, 0);
    SDL_SetAtomicInt(&mgr->running, 0);
    SDL_SetAtomicInt(&mgr->done_pending, 0);
    mgr->initialized = true;
    sync_installed_cache_from_disk(mgr);
    return true;
}

void lsp_install_shutdown(LspInstallManager *mgr) {
    if (!mgr || !mgr->initialized) return;
    SDL_SetAtomicInt(&mgr->cancel, 1);
    if (mgr->worker) {
        SDL_WaitThread(mgr->worker, NULL);
        mgr->worker = NULL;
    }
    free(mgr->active_job);
    mgr->active_job = NULL;

    SDL_LockMutex(mgr->lock);
    LspInstallLogNode *list = mgr->log_head;
    mgr->log_head = mgr->log_tail = NULL;
    SDL_UnlockMutex(mgr->lock);
    free_log_list(list);

    SDL_DestroyMutex(mgr->lock);
    memset(mgr, 0, sizeof(*mgr));
}

bool lsp_install_tick(AppState *state) {
    if (!state) return false;
    LspInstallManager *mgr = &state->lsp_install;
    if (!mgr->initialized) return false;

    bool changed = false;

    SDL_LockMutex(mgr->lock);
    LspInstallLogNode *list = mgr->log_head;
    mgr->log_head = mgr->log_tail = NULL;
    SDL_UnlockMutex(mgr->lock);

    if (list) {
        append_lines_to_install_buffer(list);
        free_log_list(list);
        changed = true;
    }

    if (SDL_CompareAndSwapAtomicInt(&mgr->done_pending, 1, 0)) {
        if (mgr->worker) {
            SDL_WaitThread(mgr->worker, NULL);
            mgr->worker = NULL;
        }
        free(mgr->active_job);
        mgr->active_job = NULL;
        mgr->active_server[0] = '\0';

        char msg[256];
        SDL_LockMutex(mgr->lock);
        snprintf(msg, sizeof(msg), "%s", mgr->done_msg);
        SDL_UnlockMutex(mgr->lock);

        sync_installed_cache_from_disk(mgr);
        message_echo(msg);
        changed = true;
    }

    return changed;
}

bool lsp_install_is_installed(const LspInstallManager *mgr, const char *server_id) {
    if (!mgr || !mgr->initialized || !server_id) return false;
    bool found = false;
    SDL_LockMutex(mgr->lock);
    for (int i = 0; i < mgr->installed_count; i++) {
        if (strcmp(mgr->installed_ids[i], server_id) == 0) {
            found = true;
            break;
        }
    }
    SDL_UnlockMutex(mgr->lock);
    return found;
}

bool lsp_install_is_busy(const LspInstallManager *mgr) {
    if (!mgr || !mgr->initialized) return false;
    return SDL_GetAtomicInt((SDL_AtomicInt *)&mgr->running) != 0;
}

bool lsp_install_start(AppState *state, const char *server_id) {
    if (!state || !server_id) return false;
    LspInstallManager *mgr = &state->lsp_install;
    if (!mgr->initialized) return false;

    const LspServerSpec *spec = lsp_install_find_spec(server_id);
    if (!spec) {
        message_echo("LSP install: unknown server");
        return false;
    }
    if (spec->kind == LSP_INSTALL_KIND_MANUAL) {
        message_echo(spec->manual_hint ? spec->manual_hint : "Manual installation required");
        return false;
    }
    if (SDL_GetAtomicInt(&mgr->running)) {
        char msg[160];
        snprintf(msg, sizeof(msg), "LSP install already running: %s", mgr->active_server);
        message_echo(msg);
        return false;
    }

    char root[LSP_INSTALL_PATH_MAX];
    if (!lsp_install_root_dir(root, sizeof(root))) {
        message_echo("LSP install: failed to determine data directory");
        return false;
    }

    // Reap previous finished worker if tick hasn't run yet.
    if (mgr->worker) {
        SDL_WaitThread(mgr->worker, NULL);
        mgr->worker = NULL;
    }
    free(mgr->active_job);

    LspInstallJob *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->mgr = mgr;
    job->spec = spec;
    job->plat = lsp_install_detect_platform();
    snprintf(job->root_dir, sizeof(job->root_dir), "%s", root);

    SDL_SetAtomicInt(&mgr->cancel, 0);
    SDL_SetAtomicInt(&mgr->done_pending, 0);
    SDL_SetAtomicInt(&mgr->running, 1);
    mgr->active_job = job;
    snprintf(mgr->active_server, sizeof(mgr->active_server), "%s", spec->id);

    mgr->worker = SDL_CreateThread(install_worker_fn, "lsp-install", job);
    if (!mgr->worker) {
        SDL_SetAtomicInt(&mgr->running, 0);
        mgr->active_job = NULL;
        mgr->active_server[0] = '\0';
        free(job);
        message_echo("LSP install: failed to start background thread");
        return false;
    }

    char msg[160];
    snprintf(msg, sizeof(msg), "Installing %s... (see *LSP-Install*)", spec->display_name);
    message_echo(msg);
    return true;
}

char *lsp_install_resolve_bin(const char *name) {
    if (!name || !name[0]) return NULL;
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL) return NULL;

    char root[LSP_INSTALL_PATH_MAX];
    if (!lsp_install_root_dir(root, sizeof(root))) return NULL;

    char bin_dir[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(bin_dir, sizeof(bin_dir), root, "bin");

    char cand[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(cand, sizeof(cand), bin_dir, name);
    if (lsp_install_is_executable(cand)) return strdup(cand);

#ifdef _WIN32
    static const char *const exts[] = { ".cmd", ".exe", ".bat" };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        char with_ext[LSP_INSTALL_PATH_MAX];
        snprintf(with_ext, sizeof(with_ext), "%s%s", name, exts[i]);
        lsp_install_path_join(cand, sizeof(cand), bin_dir, with_ext);
        if (lsp_install_is_executable(cand)) return strdup(cand);
    }
#endif
    return NULL;
}

SDL_Environment *lsp_install_build_env(void) {
    SDL_Environment *env = SDL_CreateEnvironment(true);
    if (!env) return NULL;

    char root[LSP_INSTALL_PATH_MAX];
    if (!lsp_install_root_dir(root, sizeof(root))) return env;

    char rt_dir[LSP_INSTALL_PATH_MAX];
    char node_bin[LSP_INSTALL_PATH_MAX];
    char py_bin[LSP_INSTALL_PATH_MAX];
    char bin_dir[LSP_INSTALL_PATH_MAX];

    lsp_install_path_join(rt_dir, sizeof(rt_dir), root, "runtime");
    lsp_install_path_join(bin_dir, sizeof(bin_dir), root, "bin");

#ifdef _WIN32
    lsp_install_path_join(node_bin, sizeof(node_bin), rt_dir, "node");
    lsp_install_path_join(py_bin,   sizeof(py_bin),   rt_dir, "python");
#else
    lsp_install_path_join(node_bin, sizeof(node_bin), rt_dir, "node/bin");
    lsp_install_path_join(py_bin,   sizeof(py_bin),   rt_dir, "python/bin");
#endif

    // Prepend in reverse priority order so lsp/bin ends up first in PATH.
    if (lsp_install_is_dir(py_bin))   lsp_install_append_path_env(env, py_bin);
    if (lsp_install_is_dir(node_bin)) lsp_install_append_path_env(env, node_bin);
    if (lsp_install_is_dir(bin_dir))  lsp_install_append_path_env(env, bin_dir);
    return env;
}

#else // __EMSCRIPTEN__

bool lsp_install_init(LspInstallManager *mgr) {
    if (mgr) memset(mgr, 0, sizeof(*mgr));
    return true;
}

void lsp_install_shutdown(LspInstallManager *mgr) { (void)mgr; }
bool lsp_install_tick(AppState *state) { (void)state; return false; }

int lsp_install_lang_count(void) { return 0; }
const LspInstallLangInfo *lsp_install_lang_at(int index) { (void)index; return NULL; }
bool lsp_install_is_installed(const LspInstallManager *mgr, const char *server_id) {
    (void)mgr; (void)server_id; return false;
}
bool lsp_install_is_busy(const LspInstallManager *mgr) { (void)mgr; return false; }

bool lsp_install_start(AppState *state, const char *server_id) {
    (void)state; (void)server_id;
    message_echo("LSP install is not supported in browser builds");
    return false;
}

char *lsp_install_resolve_bin(const char *name) { (void)name; return NULL; }
SDL_Environment *lsp_install_build_env(void) { return NULL; }

#endif // __EMSCRIPTEN__
