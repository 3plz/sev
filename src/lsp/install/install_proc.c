#ifndef __EMSCRIPTEN__

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lsp_json.h"
#include "install_internal.h"

static void emit_log(LspLogFn fn, void *ud, const char *msg) {
    if (fn && msg) fn(ud, msg);
}

static void flush_lines(LspStrBuf *line_buf, const char *chunk, size_t n,
                        LspLogFn log_fn, void *log_ud) {
    if (!log_fn) return;
    for (size_t i = 0; i < n; i++) {
        char c = chunk[i];
        if (c == '\n') {
            if (line_buf->len > 0 && line_buf->data[line_buf->len - 1] == '\r')
                line_buf->len--;
            lsp_sb_append_char(line_buf, '\0');
            if (line_buf->data && line_buf->len > 1)
                log_fn(log_ud, line_buf->data);
            line_buf->len = 0;
        } else if (line_buf->len < 4096) {
            lsp_sb_append_char(line_buf, c);
        }
    }
}

static int run_proc_internal(const char *const *argv,
                             SDL_Environment *env,
                             const char *cwd,
                             SDL_AtomicInt *cancel,
                             LspLogFn log_fn,
                             void *log_ud,
                             char **out_stdout,
                             size_t *out_stdout_len,
                             const char *stdout_file_path) {
    if (out_stdout) *out_stdout = NULL;
    if (out_stdout_len) *out_stdout_len = 0;
    if (!argv || !argv[0]) return -1;

    FILE *out_fp = NULL;
    if (stdout_file_path) {
        out_fp = fopen(stdout_file_path, "wb");
        if (!out_fp) {
            emit_log(log_fn, log_ud, "Failed to open output file for extraction");
            return -1;
        }
    }

    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props) {
        if (out_fp) fclose(out_fp);
        return -1;
    }
    bool capture_raw = (out_stdout != NULL || out_fp != NULL);
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)argv);
    if (env)
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, env);
    if (cwd && cwd[0])
        SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, cwd);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    if (capture_raw) {
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    } else {
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    }

    SDL_Process *proc = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (!proc) {
        if (out_fp) fclose(out_fp);
        char msg[256];
        snprintf(msg, sizeof(msg), "Failed to spawn %s: %s", argv[0], SDL_GetError());
        emit_log(log_fn, log_ud, msg);
        return -1;
    }

    SDL_PropertiesID rprops = SDL_GetProcessProperties(proc);
    SDL_IOStream *stream = SDL_GetPointerProperty(rprops, SDL_PROP_PROCESS_STDOUT_POINTER, NULL);

    LspStrBuf cap_buf;
    lsp_sb_init(&cap_buf);
    LspStrBuf line_buf;
    lsp_sb_init(&line_buf);

    int exit_code = -1;
    bool cancelled = false;
    bool io_error = false;
    bool eof = (stream == NULL);
    char chunk[16384];

    for (;;) {
        if (cancel && SDL_GetAtomicInt(cancel)) {
            cancelled = true;
            SDL_KillProcess(proc, true);
            break;
        }

        size_t got = 0;
        if (!eof) {
            got = SDL_ReadIO(stream, chunk, sizeof(chunk));
            if (got > 0) {
                if (out_fp) {
                    if (fwrite(chunk, 1, got, out_fp) != got) {
                        io_error = true;
                        SDL_KillProcess(proc, true);
                        break;
                    }
                } else if (out_stdout) {
                    // Guard against runaway responses (max 32 MiB)
                    if (cap_buf.len + got <= 32u * 1024u * 1024u)
                        lsp_sb_append_mem(&cap_buf, chunk, got);
                    else {
                        io_error = true;
                        SDL_KillProcess(proc, true);
                        break;
                    }
                } else {
                    flush_lines(&line_buf, chunk, got, log_fn, log_ud);
                }
            } else {
                SDL_IOStatus st = SDL_GetIOStatus(stream);
                if (st == SDL_IO_STATUS_EOF || st == SDL_IO_STATUS_ERROR)
                    eof = true;
            }
        }

        if (eof && SDL_WaitProcess(proc, false, &exit_code))
            break;

        if (got == 0)
            SDL_Delay(10);
    }

    if (cancelled || io_error) {
        SDL_WaitProcess(proc, true, &exit_code);
        exit_code = -1;
    } else if (!eof) {
        SDL_WaitProcess(proc, true, &exit_code);
    }
    SDL_DestroyProcess(proc);

    if (!capture_raw && log_fn && line_buf.len > 0) {
        if (line_buf.data[line_buf.len - 1] == '\r')
            line_buf.len--;
        lsp_sb_append_char(&line_buf, '\0');
        if (line_buf.data && line_buf.len > 1)
            log_fn(log_ud, line_buf.data);
    }
    lsp_sb_free(&line_buf);

    if (out_fp) {
        if (fclose(out_fp) != 0) exit_code = -1;
    }

    if (out_stdout && exit_code == 0 && !cap_buf.oom) {
        size_t len = cap_buf.len;
        *out_stdout = lsp_sb_take(&cap_buf);
        if (out_stdout_len) *out_stdout_len = len;
    } else {
        lsp_sb_free(&cap_buf);
    }

    return exit_code;
}

int lsp_install_run_proc(const char *const *argv,
                         SDL_Environment *env,
                         const char *cwd,
                         SDL_AtomicInt *cancel,
                         LspLogFn log_fn,
                         void *log_ud,
                         char **out_stdout,
                         size_t *out_stdout_len) {
    return run_proc_internal(argv, env, cwd, cancel, log_fn, log_ud,
                             out_stdout, out_stdout_len, NULL);
}

static bool find_curl(char *out, size_t len) {
#ifdef _WIN32
    if (lsp_install_find_on_path("curl.exe", out, len)) return true;
#endif
    return lsp_install_find_on_path("curl", out, len);
}

bool lsp_install_http_get_mem(const char *url,
                              bool github_headers,
                              SDL_AtomicInt *cancel,
                              LspLogFn log_fn,
                              void *log_ud,
                              char **out_buf,
                              size_t *out_len) {
    char curl[LSP_INSTALL_PATH_MAX];
    if (!find_curl(curl, sizeof(curl))) {
        emit_log(log_fn, log_ud, "Missing required tool: curl");
        return false;
    }

    const char *argv[16];
    int i = 0;
    argv[i++] = curl;
    argv[i++] = "-fsSL";
    argv[i++] = "--connect-timeout";
    argv[i++] = "15";
    argv[i++] = "--max-time";
    argv[i++] = "60";
    argv[i++] = "-H";
    argv[i++] = "User-Agent: sev-lsp-installer";
    if (github_headers) {
        argv[i++] = "-H";
        argv[i++] = "Accept: application/vnd.github+json";
    }
    argv[i++] = url;
    argv[i] = NULL;

    int rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, out_buf, out_len);
    if (rc != 0) {
        char msg[512];
        snprintf(msg, sizeof(msg), "curl failed (exit %d) for %s", rc, url);
        emit_log(log_fn, log_ud, msg);
        return false;
    }
    return *out_buf != NULL;
}

bool lsp_install_http_download(const char *url,
                               const char *dest_path,
                               SDL_AtomicInt *cancel,
                               LspLogFn log_fn,
                               void *log_ud) {
    char curl[LSP_INSTALL_PATH_MAX];
    if (!find_curl(curl, sizeof(curl))) {
        emit_log(log_fn, log_ud, "Missing required tool: curl");
        return false;
    }

    const char *argv[] = {
        curl, "-fsSL",
        "--retry", "2",
        "--connect-timeout", "15",
        "-H", "User-Agent: sev-lsp-installer",
        "-o", dest_path,
        url,
        NULL
    };
    int rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, NULL, NULL);
    if (rc != 0) {
        char msg[512];
        snprintf(msg, sizeof(msg), "Download failed (exit %d): %s", rc, url);
        emit_log(log_fn, log_ud, msg);
        return false;
    }
    return lsp_install_file_exists(dest_path);
}

static bool find_tar(char *out, size_t len) {
#ifdef _WIN32
    if (lsp_install_find_on_path("tar.exe", out, len)) return true;
#endif
    return lsp_install_find_on_path("tar", out, len);
}

bool lsp_install_extract_archive(const char *archive_path,
                                 const char *dest_dir,
                                 LspArchiveKind kind,
                                 const char *raw_out_name,
                                 SDL_AtomicInt *cancel,
                                 LspLogFn log_fn,
                                 void *log_ud) {
    if (!lsp_install_mkdir_p(dest_dir)) return false;

    if (kind == LSP_ARCHIVE_RAW_BIN) {
        if (!raw_out_name || !raw_out_name[0]) return false;
        char dst[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(dst, sizeof(dst), dest_dir, raw_out_name);
        return lsp_install_copy_file(archive_path, dst, true);
    }

    if (kind == LSP_ARCHIVE_GZ) {
        if (!raw_out_name || !raw_out_name[0]) return false;
        char gzip[LSP_INSTALL_PATH_MAX];
        if (!lsp_install_find_on_path("gzip", gzip, sizeof(gzip))) {
            emit_log(log_fn, log_ud, "Missing required tool: gzip");
            return false;
        }
        char dst[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(dst, sizeof(dst), dest_dir, raw_out_name);
        const char *argv[] = { gzip, "-dc", archive_path, NULL };
        int rc = run_proc_internal(argv, NULL, NULL, cancel, log_fn, log_ud, NULL, NULL, dst);
        if (rc != 0) {
            emit_log(log_fn, log_ud, "gzip extraction failed");
            return false;
        }
        return lsp_install_chmod_exec(dst);
    }

    if (kind == LSP_ARCHIVE_TAR_GZ || kind == LSP_ARCHIVE_TAR_XZ) {
        char tar[LSP_INSTALL_PATH_MAX];
        if (!find_tar(tar, sizeof(tar))) {
            emit_log(log_fn, log_ud, "Missing required tool: tar");
            return false;
        }
        const char *flag = (kind == LSP_ARCHIVE_TAR_XZ) ? "-xJf" : "-xzf";
        const char *argv[] = { tar, flag, archive_path, "-C", dest_dir, NULL };
        int rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, NULL, NULL);
        if (rc != 0) {
            emit_log(log_fn, log_ud, "tar extraction failed");
            return false;
        }
        return true;
    }

    if (kind == LSP_ARCHIVE_ZIP) {
        char unzip[LSP_INSTALL_PATH_MAX];
        if (lsp_install_find_on_path("unzip", unzip, sizeof(unzip))) {
            const char *argv[] = { unzip, "-qo", archive_path, "-d", dest_dir, NULL };
            int rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, NULL, NULL);
            if (rc == 0) return true;
        }
        char tar[LSP_INSTALL_PATH_MAX];
        if (find_tar(tar, sizeof(tar))) {
            const char *argv[] = { tar, "-xf", archive_path, "-C", dest_dir, NULL };
            int rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, NULL, NULL);
            if (rc == 0) return true;
        }
        emit_log(log_fn, log_ud, "Missing required tool: unzip (or bsdtar with zip support)");
        return false;
    }

    emit_log(log_fn, log_ud, "Unsupported archive format");
    return false;
}

static bool hex_eq_prefix(const char *out, const char *expected) {
    if (!out || !expected) return false;
    while (*out && isspace((unsigned char)*out)) out++;
    for (size_t i = 0; i < 64; i++) {
        if (!expected[i] || !out[i]) return false;
        if (tolower((unsigned char)out[i]) != tolower((unsigned char)expected[i]))
            return false;
    }
    return true;
}

bool lsp_install_verify_sha256(const char *file_path,
                               const char *expected_hex,
                               SDL_AtomicInt *cancel,
                               LspLogFn log_fn,
                               void *log_ud) {
    if (!expected_hex || strlen(expected_hex) < 64) return true;

    char tool[LSP_INSTALL_PATH_MAX];
    char *out = NULL;
    size_t out_len = 0;
    int rc = -1;

    if (lsp_install_find_on_path("sha256sum", tool, sizeof(tool))) {
        const char *argv[] = { tool, file_path, NULL };
        rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, &out, &out_len);
    } else if (lsp_install_find_on_path("shasum", tool, sizeof(tool))) {
        const char *argv[] = { tool, "-a", "256", file_path, NULL };
        rc = lsp_install_run_proc(argv, NULL, NULL, cancel, log_fn, log_ud, &out, &out_len);
    } else {
        // Checksum utility unavailable; skip verification cleanly.
        return true;
    }

    if (rc != 0 || !out) {
        free(out);
        emit_log(log_fn, log_ud, "SHA-256 check failed to execute");
        return false;
    }
    bool ok = hex_eq_prefix(out, expected_hex);
    free(out);
    if (!ok) emit_log(log_fn, log_ud, "SHA-256 checksum mismatch!");
    return ok;
}

#endif // __EMSCRIPTEN__
