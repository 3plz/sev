#ifndef __EMSCRIPTEN__

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lsp_json.h"
#include "install_internal.h"

static void log_line(LspLogFn fn, void *ud, const char *msg) {
    if (fn && msg) fn(ud, msg);
}

static bool ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), fl = strlen(suf);
    return sl >= fl && strcmp(s + sl - fl, suf) == 0;
}

// Parse nodejs.org SHASUMS256.txt: "<64-hex>  <filename>"
bool lsp_install_pick_node_asset_from_shasums(LspPlatform plat,
                                              const char *text, size_t len,
                                              char *out_name, size_t name_len,
                                              char *out_sha256, size_t sha_len) {
    if (!text || len == 0 || !out_name || name_len == 0) return false;

    const char *want_tok = NULL;
    const char *want_ext = NULL;
    switch (plat.os) {
    case LSP_OS_LINUX:
        want_tok = (plat.arch == LSP_ARCH_ARM64) ? "-linux-arm64" :
                   (plat.arch == LSP_ARCH_X86_64) ? "-linux-x64" : NULL;
        want_ext = ".tar.gz";
        break;
    case LSP_OS_DARWIN:
        want_tok = (plat.arch == LSP_ARCH_ARM64) ? "-darwin-arm64" :
                   (plat.arch == LSP_ARCH_X86_64) ? "-darwin-x64" : NULL;
        want_ext = ".tar.gz";
        break;
    case LSP_OS_WINDOWS:
        want_tok = (plat.arch == LSP_ARCH_ARM64) ? "-win-arm64" :
                   (plat.arch == LSP_ARCH_X86_64) ? "-win-x64" : NULL;
        want_ext = ".zip";
        break;
    default:
        return false;
    }
    if (!want_tok || !want_ext) return false;

    const char *p = text;
    const char *end = text + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t llen = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (llen > 0 && p[llen - 1] == '\r') llen--;

        if (llen > 66 && llen < 512) {
            char line[512];
            memcpy(line, p, llen);
            line[llen] = '\0';

            char *sp = line;
            while (*sp && !isspace((unsigned char)*sp)) sp++;
            size_t hlen = (size_t)(sp - line);
            while (*sp && isspace((unsigned char)*sp)) sp++;

            if (hlen == 64 && strncmp(sp, "node-v", 6) == 0 &&
                strstr(sp, want_tok) != NULL && ends_with(sp, want_ext)) {
                snprintf(out_name, name_len, "%s", sp);
                if (out_sha256 && sha_len >= 65) {
                    memcpy(out_sha256, line, 64);
                    out_sha256[64] = '\0';
                }
                return true;
            }
        }

        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static bool python_target_triple(LspPlatform plat, char *out, size_t len) {
    if (plat.os == LSP_OS_LINUX) {
        if (plat.arch == LSP_ARCH_X86_64) {
            snprintf(out, len, "%s", plat.is_musl ? "x86_64-unknown-linux-musl"
                                                  : "x86_64-unknown-linux-gnu");
            return true;
        }
        if (plat.arch == LSP_ARCH_ARM64) {
            snprintf(out, len, "%s", plat.is_musl ? "aarch64-unknown-linux-musl"
                                                  : "aarch64-unknown-linux-gnu");
            return true;
        }
    } else if (plat.os == LSP_OS_DARWIN) {
        if (plat.arch == LSP_ARCH_X86_64) { snprintf(out, len, "x86_64-apple-darwin"); return true; }
        if (plat.arch == LSP_ARCH_ARM64) { snprintf(out, len, "aarch64-apple-darwin"); return true; }
    } else if (plat.os == LSP_OS_WINDOWS) {
        if (plat.arch == LSP_ARCH_X86_64) { snprintf(out, len, "x86_64-pc-windows-msvc"); return true; }
        if (plat.arch == LSP_ARCH_ARM64) { snprintf(out, len, "aarch64-pc-windows-msvc"); return true; }
    }
    return false;
}

bool lsp_install_pick_python_asset_from_json(LspPlatform plat,
                                             const char *json, size_t len,
                                             char *out_url, size_t url_len,
                                             char *out_name, size_t name_len,
                                             char *out_tag, size_t tag_len) {
    char triple[64];
    if (!python_target_triple(plat, triple, sizeof(triple))) return false;

    LspJsonDoc doc;
    if (!lsp_json_parse(&doc, json, len) || !lsp_json_tok_is_obj(&doc, 0)) {
        lsp_json_free(&doc);
        return false;
    }

    int assets_idx = lsp_json_obj_get(&doc, 0, "assets");
    if (assets_idx < 0 || !lsp_json_tok_is_arr(&doc, assets_idx)) {
        lsp_json_free(&doc);
        return false;
    }

    int best_score = 0;
    int best_idx = -1;
    int n = lsp_json_arr_len(&doc, assets_idx);
    for (int i = 0; i < n; i++) {
        int a_idx = lsp_json_arr_get(&doc, assets_idx, i);
        char *name = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, a_idx, "name"));
        if (!name) continue;

        int sc = 0;
        if (strncmp(name, "cpython-", 8) == 0 &&
            strstr(name, triple) != NULL &&
            ends_with(name, ".tar.gz")) {
            bool stripped = strstr(name, "install_only_stripped.tar.gz") != NULL;
            bool install_only = strstr(name, "install_only.tar.gz") != NULL;
            if (stripped || install_only) {
                if (strncmp(name, "cpython-3.12.", 13) == 0) sc = 100;
                else if (strncmp(name, "cpython-3.13.", 13) == 0) sc = 90;
                else if (strncmp(name, "cpython-3.11.", 13) == 0) sc = 80;
                else sc = 40;
                if (stripped) sc += 5;
            }
        }
        free(name);

        if (sc > best_score) {
            best_score = sc;
            best_idx = a_idx;
        }
    }

    bool ok = false;
    if (best_idx >= 0) {
        char *url  = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, best_idx, "browser_download_url"));
        char *name = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, best_idx, "name"));
        char *tag  = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, 0, "tag_name"));
        if (url && url[0] && name && name[0]) {
            snprintf(out_url,  url_len,  "%s", url);
            snprintf(out_name, name_len, "%s", name);
            if (out_tag && tag_len > 0) snprintf(out_tag, tag_len, "%s", tag ? tag : "");
            ok = true;
        }
        free(url);
        free(name);
        free(tag);
    }

    lsp_json_free(&doc);
    return ok;
}

static void node_paths_in_root(const char *node_root,
                               char *out_node, size_t node_len,
                               char *out_npm,  size_t npm_len,
                               char *out_bin,  size_t bin_len) {
#ifdef _WIN32
    snprintf(out_bin, bin_len, "%s", node_root);
    lsp_install_path_join(out_node, node_len, node_root, "node.exe");
    lsp_install_path_join(out_npm,  npm_len,  node_root, "npm.cmd");
#else
    lsp_install_path_join(out_bin,  bin_len,  node_root, "bin");
    lsp_install_path_join(out_node, node_len, out_bin,   "node");
    lsp_install_path_join(out_npm,  npm_len,  out_bin,   "npm");
#endif
}

bool lsp_install_ensure_node(LspInstallJob *job,
                             char *out_node, size_t node_len,
                             char *out_npm,  size_t npm_len,
                             char *out_bin_dir, size_t bin_dir_len,
                             LspLogFn log_fn, void *log_ud) {
    // 1. Check system PATH
    if (lsp_install_find_on_path("node", out_node, node_len) &&
        lsp_install_find_on_path("npm",  out_npm,  npm_len)) {
        out_bin_dir[0] = '\0';
        log_line(log_fn, log_ud, "Using system Node.js / npm");
        return true;
    }

    // 2. Check isolated runtime
    char node_dest[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(node_dest, sizeof(node_dest), job->runtime_dir, "node");
    node_paths_in_root(node_dest, out_node, node_len, out_npm, npm_len, out_bin_dir, bin_dir_len);
    if (lsp_install_is_executable(out_node) && lsp_install_file_exists(out_npm)) {
        log_line(log_fn, log_ud, "Using isolated Node.js runtime");
        return true;
    }

    // 3. Download portable Node.js LTS
    log_line(log_fn, log_ud, "System Node.js/npm not found; downloading portable Node.js LTS...");
    char *shasums = NULL;
    size_t slen = 0;
    const char *shasums_url = "https://nodejs.org/dist/latest-v22.x/SHASUMS256.txt";
    if (!lsp_install_http_get_mem(shasums_url, false, &job->mgr->cancel,
                                  log_fn, log_ud, &shasums, &slen)) {
        return false;
    }

    char fname[256] = {0};
    char sha256[65] = {0};
    bool picked = lsp_install_pick_node_asset_from_shasums(
        job->plat, shasums, slen, fname, sizeof(fname), sha256, sizeof(sha256));
    free(shasums);
    if (!picked) {
        log_line(log_fn, log_ud, "No matching Node.js archive found for this platform");
        return false;
    }

    char stage_root[LSP_INSTALL_PATH_MAX];
    char archive_path[LSP_INSTALL_PATH_MAX];
    char extract_dir[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(stage_root, sizeof(stage_root), job->staging_dir, "rt-node");
    lsp_install_rm_rf(stage_root);
    if (!lsp_install_mkdir_p(stage_root)) return false;

    lsp_install_path_join(archive_path, sizeof(archive_path), stage_root, fname);
    lsp_install_path_join(extract_dir,  sizeof(extract_dir),  stage_root, "extract");

    char dl_url[512];
    snprintf(dl_url, sizeof(dl_url), "https://nodejs.org/dist/latest-v22.x/%s", fname);
    char msg[600];
    snprintf(msg, sizeof(msg), "Downloading %s...", fname);
    log_line(log_fn, log_ud, msg);

    if (!lsp_install_http_download(dl_url, archive_path, &job->mgr->cancel, log_fn, log_ud))
        return false;
    if (!lsp_install_verify_sha256(archive_path, sha256, &job->mgr->cancel, log_fn, log_ud))
        return false;

    LspArchiveKind akind = ends_with(fname, ".zip") ? LSP_ARCHIVE_ZIP : LSP_ARCHIVE_TAR_GZ;
    if (!lsp_install_extract_archive(archive_path, extract_dir, akind, NULL,
                                     &job->mgr->cancel, log_fn, log_ud))
        return false;

    char inner[LSP_INSTALL_PATH_MAX];
    const char *src_dir = lsp_install_single_subdir(extract_dir, inner, sizeof(inner))
                        ? inner : extract_dir;

    if (!lsp_install_mkdir_p(job->runtime_dir) ||
        !lsp_install_replace_dir(src_dir, node_dest)) {
        log_line(log_fn, log_ud, "Failed to install portable Node.js into runtime/node");
        return false;
    }

    lsp_install_rm_rf(stage_root);
    node_paths_in_root(node_dest, out_node, node_len, out_npm, npm_len, out_bin_dir, bin_dir_len);
    log_line(log_fn, log_ud, "Portable Node.js installed");
    return lsp_install_is_executable(out_node) && lsp_install_file_exists(out_npm);
}

static void python_paths_in_root(const char *py_root,
                                 char *out_py, size_t py_len,
                                 char *out_bin, size_t bin_len) {
#ifdef _WIN32
    snprintf(out_bin, bin_len, "%s", py_root);
    lsp_install_path_join(out_py, py_len, py_root, "python.exe");
#else
    lsp_install_path_join(out_bin, bin_len, py_root, "bin");
    lsp_install_path_join(out_py,  py_len,  out_bin, "python3");
#endif
}

static bool python_has_venv_and_pip(const char *py_exe, SDL_AtomicInt *cancel) {
    const char *argv[] = { py_exe, "-c", "import venv, pip", NULL };
    return lsp_install_run_proc(argv, NULL, NULL, cancel, NULL, NULL, NULL, NULL) == 0;
}

bool lsp_install_ensure_python(LspInstallJob *job,
                               char *out_python, size_t py_len,
                               char *out_bin_dir, size_t bin_dir_len,
                               LspLogFn log_fn, void *log_ud) {
    // 1. Check system PATH (must have venv + pip working)
    const char *names[] = {
#ifdef _WIN32
        "python", "python3"
#else
        "python3", "python"
#endif
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char cand[LSP_INSTALL_PATH_MAX];
        if (lsp_install_find_on_path(names[i], cand, sizeof(cand)) &&
            python_has_venv_and_pip(cand, &job->mgr->cancel)) {
            snprintf(out_python, py_len, "%s", cand);
            out_bin_dir[0] = '\0';
            log_line(log_fn, log_ud, "Using system Python (with venv + pip)");
            return true;
        }
    }

    // 2. Check isolated runtime
    char py_dest[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(py_dest, sizeof(py_dest), job->runtime_dir, "python");
    python_paths_in_root(py_dest, out_python, py_len, out_bin_dir, bin_dir_len);
    if (lsp_install_is_executable(out_python) &&
        python_has_venv_and_pip(out_python, &job->mgr->cancel)) {
        log_line(log_fn, log_ud, "Using isolated Python runtime");
        return true;
    }

    // 3. Download portable python-build-standalone
    log_line(log_fn, log_ud, "System Python (with venv+pip) not found; downloading portable Python...");
    char *json = NULL;
    size_t jlen = 0;
    const char *api_url = "https://api.github.com/repos/astral-sh/python-build-standalone/releases/latest";
    if (!lsp_install_http_get_mem(api_url, true, &job->mgr->cancel,
                                  log_fn, log_ud, &json, &jlen)) {
        return false;
    }

    char dl_url[1024] = {0};
    char fname[256] = {0};
    char tag[64] = {0};
    bool picked = lsp_install_pick_python_asset_from_json(
        job->plat, json, jlen, dl_url, sizeof(dl_url),
        fname, sizeof(fname), tag, sizeof(tag));
    free(json);
    if (!picked) {
        log_line(log_fn, log_ud, "No matching portable Python archive found for this platform");
        return false;
    }

    char stage_root[LSP_INSTALL_PATH_MAX];
    char archive_path[LSP_INSTALL_PATH_MAX];
    char extract_dir[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(stage_root, sizeof(stage_root), job->staging_dir, "rt-python");
    lsp_install_rm_rf(stage_root);
    if (!lsp_install_mkdir_p(stage_root)) return false;

    lsp_install_path_join(archive_path, sizeof(archive_path), stage_root, fname);
    lsp_install_path_join(extract_dir,  sizeof(extract_dir),  stage_root, "extract");

    char msg[600];
    snprintf(msg, sizeof(msg), "Downloading %s...", fname);
    log_line(log_fn, log_ud, msg);

    if (!lsp_install_http_download(dl_url, archive_path, &job->mgr->cancel, log_fn, log_ud))
        return false;
    if (!lsp_install_extract_archive(archive_path, extract_dir, LSP_ARCHIVE_TAR_GZ, NULL,
                                     &job->mgr->cancel, log_fn, log_ud))
        return false;

    char inner[LSP_INSTALL_PATH_MAX];
    const char *src_dir = lsp_install_single_subdir(extract_dir, inner, sizeof(inner))
                        ? inner : extract_dir;

    if (!lsp_install_mkdir_p(job->runtime_dir) ||
        !lsp_install_replace_dir(src_dir, py_dest)) {
        log_line(log_fn, log_ud, "Failed to install portable Python into runtime/python");
        return false;
    }

    lsp_install_rm_rf(stage_root);
    python_paths_in_root(py_dest, out_python, py_len, out_bin_dir, bin_dir_len);
    log_line(log_fn, log_ud, "Portable Python installed");
    return lsp_install_is_executable(out_python);
}

#endif // __EMSCRIPTEN__
