#ifndef __EMSCRIPTEN__

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define PATH_SEP '\\'
#define PATH_LIST_SEP ';'
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#define PATH_SEP '/'
#define PATH_LIST_SEP ':'
#endif

#include "install_internal.h"

LspPlatform lsp_install_detect_platform(void) {
    LspPlatform p = { LSP_OS_UNKNOWN, LSP_ARCH_UNKNOWN, false };

#if defined(_WIN32)
    p.os = LSP_OS_WINDOWS;
#elif defined(__APPLE__)
    p.os = LSP_OS_DARWIN;
#elif defined(__linux__)
    p.os = LSP_OS_LINUX;
#endif

#if defined(__x86_64__) || defined(_M_X64)
    p.arch = LSP_ARCH_X86_64;
#elif defined(__aarch64__) || defined(_M_ARM64)
    p.arch = LSP_ARCH_ARM64;
#endif

#if defined(__linux__)
    // Heuristic: glibc systems expose /lib/ld-linux* or /lib64/ld-linux*;
    // Alpine/musl systems expose /lib/ld-musl-*.so.1 without glibc loader.
    if (lsp_install_file_exists("/lib/ld-musl-x86_64.so.1") ||
        lsp_install_file_exists("/lib/ld-musl-aarch64.so.1")) {
        if (!lsp_install_file_exists("/lib64/ld-linux-x86-64.so.2") &&
            !lsp_install_file_exists("/lib/ld-linux-aarch64.so.1") &&
            !lsp_install_file_exists("/lib/x86_64-linux-gnu/libc.so.6") &&
            !lsp_install_file_exists("/lib/aarch64-linux-gnu/libc.so.6")) {
            p.is_musl = true;
        }
    }
#endif

    return p;
}

const char *lsp_install_exe_ext(void) {
#ifdef _WIN32
    return ".exe";
#else
    return "";
#endif
}

void lsp_install_path_join(char *out, size_t len, const char *a, const char *b) {
    if (!out || len == 0) return;
    if (!a || !a[0]) {
        snprintf(out, len, "%s", b ? b : "");
        return;
    }
    if (!b || !b[0]) {
        snprintf(out, len, "%s", a);
        return;
    }
    size_t alen = strlen(a);
    bool has_sep = (a[alen - 1] == '/' || a[alen - 1] == '\\');
    bool b_sep = (b[0] == '/' || b[0] == '\\');
    if (has_sep && b_sep)
        snprintf(out, len, "%s%s", a, b + 1);
    else if (has_sep || b_sep)
        snprintf(out, len, "%s%s", a, b);
    else
        snprintf(out, len, "%s%c%s", a, PATH_SEP, b);
}

bool lsp_install_root_dir(char *out, size_t len) {
    if (!out || len == 0) return false;
#ifdef _WIN32
    const char *local = getenv("LOCALAPPDATA");
    if (!local || !local[0]) local = getenv("APPDATA");
    if (!local || !local[0]) return false;
    int n = snprintf(out, len, "%s\\sev\\lsp", local);
    return n > 0 && (size_t)n < len;
#else
    // XDG_DATA_HOME/sev/lsp on Linux & macOS (fallback ~/.local/share/sev/lsp)
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, len, "%s/sev/lsp", xdg);
        return n > 0 && (size_t)n < len;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, len, "%s/.local/share/sev/lsp", home);
    return n > 0 && (size_t)n < len;
#endif
}

bool lsp_install_file_exists(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

bool lsp_install_is_dir(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool lsp_install_is_executable(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    if (stat(path, &st) != 0 || S_ISDIR(st.st_mode)) return false;
    return access(path, X_OK) == 0;
#endif
}

bool lsp_install_chmod_exec(const char *path) {
    if (!path || !path[0]) return false;
#ifdef _WIN32
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    return chmod(path, st.st_mode | 0111) == 0;
#endif
}

bool lsp_install_mkdir_p(const char *path) {
    if (!path || !path[0]) return false;
    char tmp[LSP_INSTALL_PATH_MAX];
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) return false;
    memcpy(tmp, path, n + 1);

    // Trim trailing separators (except root)
    while (n > 1 && (tmp[n - 1] == '/' || tmp[n - 1] == '\\')) {
        tmp[--n] = '\0';
    }

    char *p = tmp;
#ifdef _WIN32
    if (n >= 2 && tmp[1] == ':') p = tmp + 2;
#endif
    if (*p == '/' || *p == '\\') p++;

    for (; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
#ifdef _WIN32
            if (_mkdir(tmp) != 0 && errno != EEXIST) {
                if (!lsp_install_is_dir(tmp)) return false;
            }
#else
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                if (!lsp_install_is_dir(tmp)) return false;
            }
#endif
            *p = saved;
        }
    }
#ifdef _WIN32
    if (_mkdir(tmp) != 0 && errno != EEXIST)
        return lsp_install_is_dir(tmp);
#else
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return lsp_install_is_dir(tmp);
#endif
    return true;
}

bool lsp_install_ensure_layout(const char *root,
                               char *bin_dir, size_t bin_len,
                               char *lib_dir, size_t lib_len,
                               char *rt_dir,  size_t rt_len,
                               char *stg_dir, size_t stg_len) {
    if (!root || !root[0]) return false;
    lsp_install_path_join(bin_dir, bin_len, root, "bin");
    lsp_install_path_join(lib_dir, lib_len, root, "lib");
    lsp_install_path_join(rt_dir,  rt_len,  root, "runtime");
    lsp_install_path_join(stg_dir, stg_len, root, "staging");
    return lsp_install_mkdir_p(bin_dir) &&
           lsp_install_mkdir_p(lib_dir) &&
           lsp_install_mkdir_p(rt_dir) &&
           lsp_install_mkdir_p(stg_dir);
}

bool lsp_install_rm_rf(const char *path) {
    if (!path || !path[0]) return true;
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileA(path) != 0 || RemoveDirectoryA(path) != 0;
    }
    char pattern[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(pattern, sizeof(pattern), path, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
                continue;
            char child[LSP_INSTALL_PATH_MAX];
            lsp_install_path_join(child, sizeof(child), path, fd.cFileName);
            lsp_install_rm_rf(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return RemoveDirectoryA(path) != 0;
#else
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode))
        return unlink(path) == 0;

    DIR *d = opendir(path);
    if (!d) return false;
    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char child[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(child, sizeof(child), path, ent->d_name);
        if (!lsp_install_rm_rf(child)) ok = false;
    }
    closedir(d);
    if (rmdir(path) != 0) ok = false;
    return ok;
#endif
}

bool lsp_install_copy_file(const char *src, const char *dst, bool exec_bit) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    char buf[16384];
    size_t r;
    bool ok = true;
    while ((r = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, r, out) != r) {
            ok = false;
            break;
        }
    }
    if (ferror(in)) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    if (ok && exec_bit) lsp_install_chmod_exec(dst);
    return ok;
}

bool lsp_install_replace_dir(const char *stage_dir, const char *dest_dir) {
    if (!stage_dir || !dest_dir) return false;
    char bak[LSP_INSTALL_PATH_MAX];
    snprintf(bak, sizeof(bak), "%s.old", dest_dir);
    lsp_install_rm_rf(bak);

    bool had_dest = lsp_install_file_exists(dest_dir);
    if (had_dest && rename(dest_dir, bak) != 0) {
        if (!lsp_install_rm_rf(dest_dir)) return false;
        had_dest = false;
    }

    if (rename(stage_dir, dest_dir) != 0) {
        if (had_dest) rename(bak, dest_dir);
        return false;
    }

    if (had_dest) lsp_install_rm_rf(bak);
    return true;
}

bool lsp_install_find_on_path(const char *exe_name, char *out, size_t len) {
    if (!exe_name || !exe_name[0] || !out || len == 0) return false;
    const char *path_env = getenv("PATH");
    if (!path_env || !path_env[0]) return false;

    const char *p = path_env;
    while (*p) {
        const char *sep = strchr(p, PATH_LIST_SEP);
        size_t dlen = sep ? (size_t)(sep - p) : strlen(p);
        if (dlen > 0 && dlen < LSP_INSTALL_PATH_MAX) {
            char dir[LSP_INSTALL_PATH_MAX];
            memcpy(dir, p, dlen);
            dir[dlen] = '\0';

            char cand[LSP_INSTALL_PATH_MAX];
            lsp_install_path_join(cand, sizeof(cand), dir, exe_name);
            if (lsp_install_is_executable(cand)) {
                snprintf(out, len, "%s", cand);
                return true;
            }
#ifdef _WIN32
            static const char *const exts[] = { ".exe", ".cmd", ".bat" };
            for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
                char with_ext[LSP_INSTALL_PATH_MAX];
                snprintf(with_ext, sizeof(with_ext), "%s%s", exe_name, exts[i]);
                lsp_install_path_join(cand, sizeof(cand), dir, with_ext);
                if (lsp_install_is_executable(cand)) {
                    snprintf(out, len, "%s", cand);
                    return true;
                }
            }
#endif
        }
        if (!sep) break;
        p = sep + 1;
    }
    return false;
}

bool lsp_install_single_subdir(const char *dir, char *out, size_t len) {
    if (!dir || !out || len == 0) return false;
#ifdef _WIN32
    char pattern[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(pattern, sizeof(pattern), dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    int entries = 0;
    char only[LSP_INSTALL_PATH_MAX] = {0};
    bool only_dir = false;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        entries++;
        if (entries == 1) {
            only_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            lsp_install_path_join(only, sizeof(only), dir, fd.cFileName);
        } else {
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (entries == 1 && only_dir) {
        snprintf(out, len, "%s", only);
        return true;
    }
    return false;
#else
    DIR *d = opendir(dir);
    if (!d) return false;
    int entries = 0;
    char only[LSP_INSTALL_PATH_MAX] = {0};
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        entries++;
        if (entries == 1)
            lsp_install_path_join(only, sizeof(only), dir, ent->d_name);
        else
            break;
    }
    closedir(d);
    if (entries == 1 && lsp_install_is_dir(only)) {
        snprintf(out, len, "%s", only);
        return true;
    }
    return false;
#endif
}

bool lsp_install_find_file_recursive(const char *dir,
                                     const char *target_name,
                                     int max_depth,
                                     char *out, size_t len) {
    if (!dir || !target_name || max_depth < 0) return false;
#ifdef _WIN32
    char pattern[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(pattern, sizeof(pattern), dir, "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
            continue;
        char child[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(child, sizeof(child), dir, fd.cFileName);
        bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!is_dir && _stricmp(fd.cFileName, target_name) == 0) {
            snprintf(out, len, "%s", child);
            found = true;
            break;
        }
        if (is_dir && max_depth > 0 &&
            lsp_install_find_file_recursive(child, target_name, max_depth - 1, out, len)) {
            found = true;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
#else
    DIR *d = opendir(dir);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        char child[LSP_INSTALL_PATH_MAX];
        lsp_install_path_join(child, sizeof(child), dir, ent->d_name);
        struct stat st;
        if (lstat(child, &st) != 0) continue;
        if (!S_ISDIR(st.st_mode) && strcmp(ent->d_name, target_name) == 0) {
            snprintf(out, len, "%s", child);
            found = true;
            break;
        }
        if (S_ISDIR(st.st_mode) && max_depth > 0 &&
            lsp_install_find_file_recursive(child, target_name, max_depth - 1, out, len)) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
#endif
}

bool lsp_install_create_bin_link(const char *bin_dir,
                                 const char *bin_name,
                                 const char *target_exe,
                                 const char *extra_path_dir) {
    if (!bin_dir || !bin_name || !target_exe) return false;
    if (!lsp_install_mkdir_p(bin_dir)) return false;

#ifdef _WIN32
    char link_path[LSP_INSTALL_PATH_MAX];
    snprintf(link_path, sizeof(link_path), "%s\\%s.cmd", bin_dir, bin_name);
    FILE *f = fopen(link_path, "wb");
    if (!f) return false;
    fprintf(f, "@echo off\r\n");
    if (extra_path_dir && extra_path_dir[0])
        fprintf(f, "set \"PATH=%s;%%PATH%%\"\r\n", extra_path_dir);
    fprintf(f, "\"%s\" %%*\r\n", target_exe);
    return fclose(f) == 0;
#else
    char link_path[LSP_INSTALL_PATH_MAX];
    lsp_install_path_join(link_path, sizeof(link_path), bin_dir, bin_name);
    unlink(link_path);

    if (!extra_path_dir || !extra_path_dir[0]) {
        // Simple symlink for standalone binaries
        if (symlink(target_exe, link_path) == 0)
            return true;
    }

    // Escape single quotes for POSIX sh wrapper script
    FILE *f = fopen(link_path, "wb");
    if (!f) return false;
    fputs("#!/bin/sh\n", f);
    if (extra_path_dir && extra_path_dir[0]) {
        fputs("export PATH='", f);
        for (const char *p = extra_path_dir; *p; p++) {
            if (*p == '\'') fputs("'\\''", f);
            else fputc(*p, f);
        }
        fputs("':\"$PATH\"\n", f);
    }
    fputs("exec '", f);
    for (const char *p = target_exe; *p; p++) {
        if (*p == '\'') fputs("'\\''", f);
        else fputc(*p, f);
    }
    fputs("' \"$@\"\n", f);
    if (fclose(f) != 0) return false;
    return chmod(link_path, 0755) == 0;
#endif
}

void lsp_install_append_path_env(SDL_Environment *env, const char *prepend_dir) {
    if (!env || !prepend_dir || !prepend_dir[0]) return;
    const char *cur = SDL_GetEnvironmentVariable(env, "PATH");
    if (!cur || !cur[0]) {
        SDL_SetEnvironmentVariable(env, "PATH", prepend_dir, true);
        return;
    }
    size_t plen = strlen(prepend_dir);
    size_t clen = strlen(cur);
    char *next = malloc(plen + 1 + clen + 1);
    if (!next) return;
    snprintf(next, plen + 1 + clen + 1, "%s%c%s", prepend_dir, PATH_LIST_SEP, cur);
    SDL_SetEnvironmentVariable(env, "PATH", next, true);
    free(next);
}

#endif // __EMSCRIPTEN__
