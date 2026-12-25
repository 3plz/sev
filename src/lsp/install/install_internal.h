#pragma once

#include <stdbool.h>
#include <stddef.h>

#include <SDL3/SDL.h>

#include "lsp_install.h"

#define LSP_INSTALL_PATH_MAX 1024

typedef enum {
    LSP_OS_LINUX = 0,
    LSP_OS_DARWIN,
    LSP_OS_WINDOWS,
    LSP_OS_UNKNOWN,
} LspOs;

typedef enum {
    LSP_ARCH_X86_64 = 0,
    LSP_ARCH_ARM64,
    LSP_ARCH_UNKNOWN,
} LspArch;

typedef enum {
    LSP_ARCHIVE_AUTO = 0,
    LSP_ARCHIVE_TAR_GZ,
    LSP_ARCHIVE_TAR_XZ,
    LSP_ARCHIVE_GZ,
    LSP_ARCHIVE_ZIP,
    LSP_ARCHIVE_RAW_BIN,
} LspArchiveKind;

typedef struct {
    LspOs   os;
    LspArch arch;
    bool    is_musl;
} LspPlatform;

typedef enum {
    LSP_MATCH_RUST_TRIPLE = 0,
    LSP_MATCH_CLANGD,
    LSP_MATCH_NODE_OS_ARCH,
    LSP_MATCH_EMMYLUA,
    LSP_MATCH_GO_TITLE,
    LSP_MATCH_GO_LOWER,
    LSP_MATCH_ZLS,
} LspGhMatchStyle;

typedef struct {
    const char     *id;
    const char     *repo;             // "owner/repo" on GitHub
    const char     *asset_prefix;     // required prefix (optional, may be NULL)
    LspGhMatchStyle match_style;      // platform token matching rule
    const char     *reject_tokens[6]; // reject asset if any substring matches
    const char     *bin_name;         // final executable name in <root>/bin/
    const char     *inner_bin_hint;   // optional subpath hint inside extracted archive
    bool            keep_full_dir;    // preserve whole extracted dir (e.g. clangd, lua-ls)
    bool            raw_binary;       // asset itself is an executable (e.g. biome)
    bool            use_releases_list;// query /releases?per_page=15 instead of /releases/latest
    const char     *companion_id;     // optional companion binary ID (e.g. "bacon")
} LspGhSpec;

typedef struct {
    const char *id;
    const char *display_name;
    LspInstallKind kind;
    const char *bin_name;
    const char *manual_hint;

    // GH_RELEASE
    LspGhSpec gh;

    // NPM
    const char *npm_pkgs[4];
    const char *npm_bin_rel;      // relative to node_modules/.bin/ (e.g. "pyright-langserver")

    // PIP_VENV
    const char *pip_pkgs[4];
    const char *pip_bin_name;     // executable inside venv bin/ (Scripts/ on Windows)
} LspServerSpec;

typedef struct {
    char id[64];
    char version[128];
    char kind[32];
    char bin[256];
    char dir[256];
} LspManifestEntry;

typedef struct {
    LspManifestEntry entries[32];
    int              count;
} LspManifest;

typedef void (*LspLogFn)(void *ud, const char *line);

typedef struct LspInstallJob {
    LspInstallManager    *mgr;
    const LspServerSpec  *spec;
    char                  root_dir[LSP_INSTALL_PATH_MAX];
    char                  bin_dir[LSP_INSTALL_PATH_MAX];
    char                  lib_dir[LSP_INSTALL_PATH_MAX];
    char                  runtime_dir[LSP_INSTALL_PATH_MAX];
    char                  staging_dir[LSP_INSTALL_PATH_MAX];
    LspPlatform           plat;
} LspInstallJob;

// ---- install_paths.c --------------------------------------------------------
LspPlatform lsp_install_detect_platform(void);
bool        lsp_install_root_dir(char *out, size_t len);
bool        lsp_install_ensure_layout(const char *root,
                                      char *bin_dir, size_t bin_len,
                                      char *lib_dir, size_t lib_len,
                                      char *rt_dir,  size_t rt_len,
                                      char *stg_dir, size_t stg_len);
bool        lsp_install_mkdir_p(const char *path);
bool        lsp_install_rm_rf(const char *path);
bool        lsp_install_file_exists(const char *path);
bool        lsp_install_is_dir(const char *path);
bool        lsp_install_is_executable(const char *path);
bool        lsp_install_chmod_exec(const char *path);
bool        lsp_install_copy_file(const char *src, const char *dst, bool exec_bit);
bool        lsp_install_replace_dir(const char *stage_dir, const char *dest_dir);
bool        lsp_install_find_on_path(const char *exe_name, char *out, size_t len);
bool        lsp_install_find_file_recursive(const char *dir,
                                            const char *target_name,
                                            int max_depth,
                                            char *out, size_t len);
bool        lsp_install_single_subdir(const char *dir, char *out, size_t len);
bool        lsp_install_create_bin_link(const char *bin_dir,
                                        const char *bin_name,
                                        const char *target_exe,
                                        const char *extra_path_dir);
void        lsp_install_path_join(char *out, size_t len, const char *a, const char *b);
const char *lsp_install_exe_ext(void);
void        lsp_install_append_path_env(SDL_Environment *env, const char *prepend_dir);

// ---- install_registry.c -----------------------------------------------------
const LspServerSpec *lsp_install_find_spec(const char *id);
const LspServerSpec *lsp_install_find_companion(const char *id);
bool                 lsp_install_match_gh_asset(const LspGhSpec *gh,
                                                LspPlatform plat,
                                                const char *asset_name,
                                                LspArchiveKind *out_kind);
// Helper exposed for unit tests
bool lsp_install_pick_gh_asset_from_json(const LspGhSpec *gh,
                                         LspPlatform plat,
                                         const char *json, size_t json_len,
                                         bool is_array,
                                         char *out_url, size_t url_len,
                                         char *out_name, size_t name_len,
                                         char *out_tag, size_t tag_len,
                                         LspArchiveKind *out_kind);

// ---- install_proc.c ---------------------------------------------------------
int  lsp_install_run_proc(const char *const *argv,
                          SDL_Environment *env,
                          const char *cwd,
                          SDL_AtomicInt *cancel,
                          LspLogFn log_fn,
                          void *log_ud,
                          char **out_stdout,
                          size_t *out_stdout_len);
bool lsp_install_http_get_mem(const char *url,
                              bool github_headers,
                              SDL_AtomicInt *cancel,
                              LspLogFn log_fn,
                              void *log_ud,
                              char **out_buf,
                              size_t *out_len);
bool lsp_install_http_download(const char *url,
                               const char *dest_path,
                               SDL_AtomicInt *cancel,
                               LspLogFn log_fn,
                               void *log_ud);
bool lsp_install_extract_archive(const char *archive_path,
                                 const char *dest_dir,
                                 LspArchiveKind kind,
                                 const char *raw_out_name,
                                 SDL_AtomicInt *cancel,
                                 LspLogFn log_fn,
                                 void *log_ud);
bool lsp_install_verify_sha256(const char *file_path,
                               const char *expected_hex,
                               SDL_AtomicInt *cancel,
                               LspLogFn log_fn,
                               void *log_ud);

// ---- install_runtime.c ------------------------------------------------------
bool lsp_install_ensure_node(LspInstallJob *job,
                             char *out_node, size_t node_len,
                             char *out_npm,  size_t npm_len,
                             char *out_bin_dir, size_t bin_dir_len,
                             LspLogFn log_fn, void *log_ud);
bool lsp_install_ensure_python(LspInstallJob *job,
                               char *out_python, size_t py_len,
                               char *out_bin_dir, size_t bin_dir_len,
                               LspLogFn log_fn, void *log_ud);
// Pure parsers exposed for unit tests
bool lsp_install_pick_node_asset_from_shasums(LspPlatform plat,
                                              const char *text, size_t len,
                                              char *out_name, size_t name_len,
                                              char *out_sha256, size_t sha_len);
bool lsp_install_pick_python_asset_from_json(LspPlatform plat,
                                             const char *json, size_t len,
                                             char *out_url, size_t url_len,
                                             char *out_name, size_t name_len,
                                             char *out_tag, size_t tag_len);

// ---- install_manifest.c -----------------------------------------------------
bool lsp_manifest_load(const char *root_dir, LspManifest *m);
bool lsp_manifest_save(const char *root_dir, const LspManifest *m);
void lsp_manifest_set(LspManifest *m, const char *id,
                      const char *version, const char *kind,
                      const char *bin, const char *dir);
bool lsp_manifest_has(const LspManifest *m, const char *id);
