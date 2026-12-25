#ifndef __EMSCRIPTEN__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lsp_json.h"
#include "install_internal.h"

// ---- Companion tool specs (not shown directly in language menus) ------------

static const LspServerSpec lsp_companion_specs[] = {
    {
        .id = "bacon",
        .display_name = "bacon",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "bacon",
        .gh = {
            .id = "bacon",
            .repo = "Canop/bacon",
            .asset_prefix = "bacon-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .reject_tokens = { "bacon-ls" },
            .bin_name = "bacon",
        },
    },
    {
        .id = "golangci-lint",
        .display_name = "golangci-lint",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "golangci-lint",
        .gh = {
            .id = "golangci-lint",
            .repo = "golangci/golangci-lint",
            .asset_prefix = "golangci-lint-",
            .match_style = LSP_MATCH_GO_LOWER,
            .reject_tokens = { "langserver", "source" },
            .bin_name = "golangci-lint",
        },
    },
};

// ---- Main server specs ------------------------------------------------------

static const LspServerSpec lsp_server_specs[] = {
    // C/C++
    {
        .id = "clangd",
        .display_name = "clangd",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "clangd",
        .gh = {
            .id = "clangd",
            .repo = "clangd/clangd",
            .asset_prefix = "clangd-",
            .match_style = LSP_MATCH_CLANGD,
            .reject_tokens = { "indexing_tools", "debug-symbols" },
            .bin_name = "clangd",
            .inner_bin_hint = "bin/clangd",
            .keep_full_dir = true,
        },
    },
    {
        .id = "ccls",
        .display_name = "ccls",
        .kind = LSP_INSTALL_KIND_MANUAL,
        .bin_name = "ccls",
        .manual_hint = "ccls has no prebuilt GitHub binaries; install via OS package manager (e.g. pacman/apt/brew)",
    },

    // Rust
    {
        .id = "rust-analyzer",
        .display_name = "rust-analyzer",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "rust-analyzer",
        .gh = {
            .id = "rust-analyzer",
            .repo = "rust-lang/rust-analyzer",
            .asset_prefix = "rust-analyzer-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .bin_name = "rust-analyzer",
        },
    },
    {
        .id = "bacon-ls",
        .display_name = "bacon-ls",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "bacon-ls",
        .gh = {
            .id = "bacon-ls",
            .repo = "crisidev/bacon-ls",
            .asset_prefix = "bacon-ls-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .bin_name = "bacon-ls",
            .companion_id = "bacon",
        },
    },

    // Python
    {
        .id = "pyright",
        .display_name = "pyright",
        .kind = LSP_INSTALL_KIND_NPM,
        .bin_name = "pyright-langserver",
        .npm_pkgs = { "pyright" },
        .npm_bin_rel = "pyright-langserver",
    },
    {
        .id = "basedpyright",
        .display_name = "basedpyright",
        .kind = LSP_INSTALL_KIND_PIP_VENV,
        .bin_name = "basedpyright-langserver",
        .pip_pkgs = { "basedpyright" },
        .pip_bin_name = "basedpyright-langserver",
    },
    {
        .id = "pylsp",
        .display_name = "pylsp",
        .kind = LSP_INSTALL_KIND_PIP_VENV,
        .bin_name = "pylsp",
        .pip_pkgs = { "python-lsp-server" },
        .pip_bin_name = "pylsp",
    },
    {
        .id = "ruff",
        .display_name = "ruff",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "ruff",
        .gh = {
            .id = "ruff",
            .repo = "astral-sh/ruff",
            .asset_prefix = "ruff-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .bin_name = "ruff",
        },
    },
    {
        .id = "ty",
        .display_name = "ty",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "ty",
        .gh = {
            .id = "ty",
            .repo = "astral-sh/ty",
            .asset_prefix = "ty-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .bin_name = "ty",
        },
    },
    {
        .id = "pyrefly",
        .display_name = "pyrefly",
        .kind = LSP_INSTALL_KIND_MANUAL,
        .bin_name = "pyrefly",
        .manual_hint = "pyrefly is not automated yet; install via: uv tool install pyrefly (or pip install pyrefly)",
    },

    // JavaScript / TypeScript
    {
        .id = "vtsls",
        .display_name = "vtsls",
        .kind = LSP_INSTALL_KIND_NPM,
        .bin_name = "vtsls",
        .npm_pkgs = { "@vtsls/language-server" },
        .npm_bin_rel = "vtsls",
    },
    {
        .id = "typescript-language-server",
        .display_name = "typescript-language-server",
        .kind = LSP_INSTALL_KIND_NPM,
        .bin_name = "typescript-language-server",
        .npm_pkgs = { "typescript-language-server", "typescript" },
        .npm_bin_rel = "typescript-language-server",
    },
    {
        .id = "tsgo",
        .display_name = "tsgo",
        .kind = LSP_INSTALL_KIND_MANUAL,
        .bin_name = "tsgo",
        .manual_hint = "tsgo is not automated yet; install via: npm i -g @typescript/native-preview",
    },
    {
        .id = "deno",
        .display_name = "deno",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "deno",
        .gh = {
            .id = "deno",
            .repo = "denoland/deno",
            .asset_prefix = "deno-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .reject_tokens = { "denort" },
            .bin_name = "deno",
        },
    },
    {
        .id = "eslint",
        .display_name = "eslint",
        .kind = LSP_INSTALL_KIND_NPM,
        .bin_name = "vscode-eslint-language-server",
        .npm_pkgs = { "vscode-langservers-extracted" },
        .npm_bin_rel = "vscode-eslint-language-server",
    },
    {
        .id = "biome",
        .display_name = "biome",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "biome",
        .gh = {
            .id = "biome",
            .repo = "biomejs/biome",
            .asset_prefix = "biome-",
            .match_style = LSP_MATCH_NODE_OS_ARCH,
            .bin_name = "biome",
            .raw_binary = true,
            .use_releases_list = true,
        },
    },

    // Go
    {
        .id = "gopls",
        .display_name = "gopls",
        .kind = LSP_INSTALL_KIND_MANUAL,
        .bin_name = "gopls",
        .manual_hint = "gopls has no prebuilt GitHub binaries; install via: go install golang.org/x/tools/gopls@latest",
    },
    {
        .id = "golangci-lint-langserver",
        .display_name = "golangci-lint-langserver",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "golangci-lint-langserver",
        .gh = {
            .id = "golangci-lint-langserver",
            .repo = "nametake/golangci-lint-langserver",
            .asset_prefix = "golangci-lint-langserver_",
            .match_style = LSP_MATCH_GO_TITLE,
            .bin_name = "golangci-lint-langserver",
            .companion_id = "golangci-lint",
        },
    },

    // Lua
    {
        .id = "lua-language-server",
        .display_name = "lua-language-server",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "lua-language-server",
        .gh = {
            .id = "lua-language-server",
            .repo = "LuaLS/lua-language-server",
            .asset_prefix = "lua-language-server-",
            .match_style = LSP_MATCH_NODE_OS_ARCH,
            .bin_name = "lua-language-server",
            .inner_bin_hint = "bin/lua-language-server",
            .keep_full_dir = true,
        },
    },
    {
        .id = "emmylua_ls",
        .display_name = "emmylua_ls",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "emmylua_ls",
        .gh = {
            .id = "emmylua_ls",
            .repo = "EmmyLuaLs/emmylua-analyzer-rust",
            .asset_prefix = "emmylua_ls-",
            .match_style = LSP_MATCH_EMMYLUA,
            .bin_name = "emmylua_ls",
        },
    },

    // Zig
    {
        .id = "zls",
        .display_name = "zls",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "zls",
        .gh = {
            .id = "zls",
            .repo = "zigtools/zls",
            .asset_prefix = "zls-",
            .match_style = LSP_MATCH_ZLS,
            .bin_name = "zls",
        },
    },
    {
        .id = "ast-grep",
        .display_name = "ast-grep",
        .kind = LSP_INSTALL_KIND_GH_RELEASE,
        .bin_name = "ast-grep",
        .gh = {
            .id = "ast-grep",
            .repo = "ast-grep/ast-grep",
            .asset_prefix = "app-",
            .match_style = LSP_MATCH_RUST_TRIPLE,
            .bin_name = "ast-grep",
        },
    },
};

// ---- Language menu tables (exposed to minibuf.c) ----------------------------

#define SRV_GH(id_, bin_)          { (id_), LSP_INSTALL_KIND_GH_RELEASE, (bin_), NULL }
#define SRV_NPM(id_, bin_)         { (id_), LSP_INSTALL_KIND_NPM,        (bin_), NULL }
#define SRV_PIP(id_, bin_)         { (id_), LSP_INSTALL_KIND_PIP_VENV,   (bin_), NULL }
#define SRV_MAN(id_, bin_, hint_)  { (id_), LSP_INSTALL_KIND_MANUAL,     (bin_), (hint_) }

static const LspInstallServerInfo lang_c_servers[] = {
    SRV_GH("clangd", "clangd"),
    SRV_MAN("ccls", "ccls", "install via OS package manager"),
};
static const LspInstallServerInfo lang_rust_servers[] = {
    SRV_GH("rust-analyzer", "rust-analyzer"),
    SRV_GH("bacon-ls", "bacon-ls"),
};
static const LspInstallServerInfo lang_python_servers[] = {
    SRV_NPM("pyright", "pyright-langserver"),
    SRV_PIP("basedpyright", "basedpyright-langserver"),
    SRV_PIP("pylsp", "pylsp"),
    SRV_GH("ruff", "ruff"),
    SRV_GH("ty", "ty"),
    SRV_MAN("pyrefly", "pyrefly", "uv tool install pyrefly"),
};
static const LspInstallServerInfo lang_js_servers[] = {
    SRV_NPM("vtsls", "vtsls"),
    SRV_NPM("typescript-language-server", "typescript-language-server"),
    SRV_GH("deno", "deno"),
    SRV_NPM("eslint", "vscode-eslint-language-server"),
    SRV_GH("biome", "biome"),
};
static const LspInstallServerInfo lang_ts_servers[] = {
    SRV_NPM("vtsls", "vtsls"),
    SRV_NPM("typescript-language-server", "typescript-language-server"),
    SRV_MAN("tsgo", "tsgo", "npm i -g @typescript/native-preview"),
    SRV_GH("deno", "deno"),
    SRV_NPM("eslint", "vscode-eslint-language-server"),
    SRV_GH("biome", "biome"),
};
static const LspInstallServerInfo lang_go_servers[] = {
    SRV_MAN("gopls", "gopls", "go install golang.org/x/tools/gopls@latest"),
    SRV_GH("golangci-lint-langserver", "golangci-lint-langserver"),
};
static const LspInstallServerInfo lang_lua_servers[] = {
    SRV_GH("lua-language-server", "lua-language-server"),
    SRV_GH("emmylua_ls", "emmylua_ls"),
};
static const LspInstallServerInfo lang_zig_servers[] = {
    SRV_GH("zls", "zls"),
    SRV_GH("ast-grep", "ast-grep"),
};

#define LANG_ENTRY(name_, arr_) { (name_), (arr_), (int)(sizeof(arr_) / sizeof((arr_)[0])) }

static const LspInstallLangInfo lsp_install_langs[] = {
    LANG_ENTRY("C/C++",      lang_c_servers),
    LANG_ENTRY("Rust",       lang_rust_servers),
    LANG_ENTRY("Python",     lang_python_servers),
    LANG_ENTRY("JavaScript", lang_js_servers),
    LANG_ENTRY("TypeScript", lang_ts_servers),
    LANG_ENTRY("Go",         lang_go_servers),
    LANG_ENTRY("Lua",        lang_lua_servers),
    LANG_ENTRY("Zig",        lang_zig_servers),
    { "Bash", NULL, 0 },
    { "Java", NULL, 0 },
};

int lsp_install_lang_count(void) {
    return (int)(sizeof(lsp_install_langs) / sizeof(lsp_install_langs[0]));
}

const LspInstallLangInfo *lsp_install_lang_at(int index) {
    int n = lsp_install_lang_count();
    if (index < 0 || index >= n) return NULL;
    return &lsp_install_langs[index];
}

const LspServerSpec *lsp_install_find_spec(const char *id) {
    if (!id) return NULL;
    size_t n = sizeof(lsp_server_specs) / sizeof(lsp_server_specs[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(lsp_server_specs[i].id, id) == 0)
            return &lsp_server_specs[i];
    }
    return NULL;
}

const LspServerSpec *lsp_install_find_companion(const char *id) {
    if (!id) return NULL;
    size_t n = sizeof(lsp_companion_specs) / sizeof(lsp_companion_specs[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(lsp_companion_specs[i].id, id) == 0)
            return &lsp_companion_specs[i];
    }
    return NULL;
}

// ---- Asset matching helpers -------------------------------------------------

static bool ends_with(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t flen = strlen(suffix);
    return slen >= flen && strcmp(s + slen - flen, suffix) == 0;
}

static bool starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool is_rejected_meta(const char *name) {
    static const char *const bad_suffixes[] = {
        ".sha256", ".sha256sum", ".sha512", ".sha512sum",
        ".minisig", ".sig", ".asc", ".sbom", ".vsix",
        ".json", ".txt", ".pem", ".crt", ".spdx",
        ".deb", ".rpm", ".pkg", ".msi", ".7z",
        ".dwp", ".pdb", ".sum", ".md", ".tar.zst",
    };
    for (size_t i = 0; i < sizeof(bad_suffixes) / sizeof(bad_suffixes[0]); i++) {
        if (ends_with(name, bad_suffixes[i])) return true;
    }
    return false;
}

static LspArchiveKind detect_archive_kind(const char *name, bool raw_binary) {
    if (raw_binary) return LSP_ARCHIVE_RAW_BIN;
    if (ends_with(name, ".tar.gz") || ends_with(name, ".tgz")) return LSP_ARCHIVE_TAR_GZ;
    if (ends_with(name, ".tar.xz") || ends_with(name, ".txz")) return LSP_ARCHIVE_TAR_XZ;
    if (ends_with(name, ".zip")) return LSP_ARCHIVE_ZIP;
    if (ends_with(name, ".gz")) return LSP_ARCHIVE_GZ;
    return LSP_ARCHIVE_AUTO;
}

static int score_asset(const LspGhSpec *gh, LspPlatform plat,
                       const char *name, LspArchiveKind *out_kind) {
    if (!gh || !name || !name[0]) return 0;
    if (gh->asset_prefix && !starts_with(name, gh->asset_prefix)) return 0;
    if (is_rejected_meta(name)) return 0;

    for (size_t i = 0; i < sizeof(gh->reject_tokens) / sizeof(gh->reject_tokens[0]); i++) {
        if (gh->reject_tokens[i] && strstr(name, gh->reject_tokens[i]) != NULL)
            return 0;
    }

    LspArchiveKind kind = detect_archive_kind(name, gh->raw_binary);
    if (!gh->raw_binary && kind == LSP_ARCHIVE_AUTO) return 0;

    // For raw binaries on Windows, require .exe; on Unix reject .exe.
    if (gh->raw_binary) {
        if (plat.os == LSP_OS_WINDOWS && !ends_with(name, ".exe")) return 0;
        if (plat.os != LSP_OS_WINDOWS && ends_with(name, ".exe")) return 0;
    }

    int score = 0;
    switch (gh->match_style) {
    case LSP_MATCH_RUST_TRIPLE:
        if (plat.os == LSP_OS_LINUX) {
            if (plat.arch == LSP_ARCH_X86_64) {
                if (plat.is_musl) {
                    if (strstr(name, "x86_64-unknown-linux-musl")) score = 100;
                } else {
                    if (strstr(name, "x86_64-unknown-linux-gnu")) score = 100;
                    else if (strstr(name, "x86_64-unknown-linux-musl")) score = 60;
                }
            } else if (plat.arch == LSP_ARCH_ARM64) {
                if (plat.is_musl) {
                    if (strstr(name, "aarch64-unknown-linux-musl")) score = 100;
                } else {
                    if (strstr(name, "aarch64-unknown-linux-gnu")) score = 100;
                    else if (strstr(name, "aarch64-unknown-linux-musl")) score = 60;
                }
            }
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "x86_64-apple-darwin")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "aarch64-apple-darwin")) score = 100;
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64) {
                if (strstr(name, "x86_64-pc-windows-msvc")) score = 100;
                else if (strstr(name, "x86_64-pc-windows-gnu")) score = 80;
            } else if (plat.arch == LSP_ARCH_ARM64) {
                if (strstr(name, "aarch64-pc-windows-msvc")) score = 100;
                else if (strstr(name, "aarch64-pc-windows-gnu")) score = 80;
            }
        }
        break;

    case LSP_MATCH_CLANGD:
        if (kind != LSP_ARCHIVE_ZIP) return 0;
        if (plat.os == LSP_OS_LINUX && plat.arch == LSP_ARCH_X86_64 && starts_with(name, "clangd-linux-"))
            score = 100;
        else if (plat.os == LSP_OS_DARWIN && starts_with(name, "clangd-mac-"))
            score = 100;
        else if (plat.os == LSP_OS_WINDOWS && plat.arch == LSP_ARCH_X86_64 && starts_with(name, "clangd-windows-"))
            score = 100;
        break;

    case LSP_MATCH_NODE_OS_ARCH:
        if (plat.os == LSP_OS_LINUX) {
            bool has_musl = strstr(name, "-musl") != NULL;
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "linux-x64")) {
                if (plat.is_musl) score = has_musl ? 100 : 0;
                else              score = has_musl ? 60  : 100;
            } else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "linux-arm64")) {
                if (plat.is_musl) score = has_musl ? 100 : 0;
                else              score = has_musl ? 60  : 100;
            }
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "darwin-x64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "darwin-arm64")) score = 100;
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "win32-x64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "win32-arm64")) score = 100;
        }
        break;

    case LSP_MATCH_EMMYLUA:
        if (plat.os == LSP_OS_LINUX) {
            bool has_musl = strstr(name, "musl") != NULL;
            bool has_glibc = strstr(name, "glibc") != NULL;
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "linux-x64")) {
                if (plat.is_musl) score = has_musl ? 100 : 0;
                else if (has_musl) score = 60;
                else score = has_glibc ? 95 : 100;
            } else if (plat.arch == LSP_ARCH_ARM64 &&
                       (strstr(name, "linux-aarch64") || strstr(name, "linux-arm64"))) {
                if (plat.is_musl) score = has_musl ? 100 : 0;
                else if (has_musl) score = 60;
                else score = has_glibc ? 95 : 100;
            }
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "darwin-x64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "darwin-arm64")) score = 100;
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64 &&
                (strstr(name, "win32-x64") || strstr(name, "windows-x64"))) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 &&
                     (strstr(name, "win32-arm64") || strstr(name, "windows-arm64"))) score = 100;
        }
        break;

    case LSP_MATCH_GO_TITLE:
        if (plat.os == LSP_OS_LINUX) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "Linux_x86_64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "Linux_arm64")) score = 100;
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "Darwin_x86_64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "Darwin_arm64")) score = 100;
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "Windows_x86_64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "Windows_arm64")) score = 100;
        }
        break;

    case LSP_MATCH_GO_LOWER:
        if (plat.os == LSP_OS_LINUX) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "linux-amd64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "linux-arm64")) score = 100;
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "darwin-amd64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "darwin-arm64")) score = 100;
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64 && strstr(name, "windows-amd64")) score = 100;
            else if (plat.arch == LSP_ARCH_ARM64 && strstr(name, "windows-arm64")) score = 100;
        }
        break;

    case LSP_MATCH_ZLS:
        if (plat.os == LSP_OS_LINUX) {
            if (plat.arch == LSP_ARCH_X86_64) {
                if (strstr(name, "zls-x86_64-linux")) score = 100;
                else if (strstr(name, "zls-linux-x86_64")) score = 90;
            } else if (plat.arch == LSP_ARCH_ARM64) {
                if (strstr(name, "zls-aarch64-linux")) score = 100;
                else if (strstr(name, "zls-linux-aarch64")) score = 90;
            }
        } else if (plat.os == LSP_OS_DARWIN) {
            if (plat.arch == LSP_ARCH_X86_64) {
                if (strstr(name, "zls-x86_64-macos")) score = 100;
                else if (strstr(name, "zls-macos-x86_64")) score = 90;
            } else if (plat.arch == LSP_ARCH_ARM64) {
                if (strstr(name, "zls-aarch64-macos")) score = 100;
                else if (strstr(name, "zls-macos-aarch64")) score = 90;
            }
        } else if (plat.os == LSP_OS_WINDOWS) {
            if (plat.arch == LSP_ARCH_X86_64) {
                if (strstr(name, "zls-x86_64-windows")) score = 100;
                else if (strstr(name, "zls-windows-x86_64")) score = 90;
            } else if (plat.arch == LSP_ARCH_ARM64) {
                if (strstr(name, "zls-aarch64-windows")) score = 100;
                else if (strstr(name, "zls-windows-aarch64")) score = 90;
            }
        }
        break;
    }

    if (score == 0) return 0;

    // Slight preference for native archive format
    if (plat.os == LSP_OS_WINDOWS) {
        if (kind == LSP_ARCHIVE_ZIP) score += 5;
    } else {
        if (kind == LSP_ARCHIVE_TAR_GZ || kind == LSP_ARCHIVE_TAR_XZ || kind == LSP_ARCHIVE_GZ)
            score += 5;
    }

    if (out_kind) *out_kind = kind;
    return score;
}

bool lsp_install_match_gh_asset(const LspGhSpec *gh,
                                LspPlatform plat,
                                const char *asset_name,
                                LspArchiveKind *out_kind) {
    return score_asset(gh, plat, asset_name, out_kind) > 0;
}

static bool pick_from_release_obj(const LspGhSpec *gh,
                                  LspPlatform plat,
                                  const LspJsonDoc *doc,
                                  int rel_idx,
                                  char *out_url, size_t url_len,
                                  char *out_name, size_t name_len,
                                  char *out_tag, size_t tag_len,
                                  LspArchiveKind *out_kind) {
    if (!lsp_json_tok_is_obj(doc, rel_idx)) return false;

    bool is_draft = false, is_pre = false;
    lsp_json_tok_bool(doc, lsp_json_obj_get(doc, rel_idx, "draft"), &is_draft);
    lsp_json_tok_bool(doc, lsp_json_obj_get(doc, rel_idx, "prerelease"), &is_pre);
    if (is_draft || is_pre) return false;

    int assets_idx = lsp_json_obj_get(doc, rel_idx, "assets");
    if (assets_idx < 0 || !lsp_json_tok_is_arr(doc, assets_idx)) return false;

    int best_score = 0;
    int best_idx = -1;
    LspArchiveKind best_kind = LSP_ARCHIVE_AUTO;

    int n = lsp_json_arr_len(doc, assets_idx);
    for (int i = 0; i < n; i++) {
        int a_idx = lsp_json_arr_get(doc, assets_idx, i);
        char *name = lsp_json_tok_strdup(doc, lsp_json_obj_get(doc, a_idx, "name"));
        if (!name) continue;
        LspArchiveKind kind = LSP_ARCHIVE_AUTO;
        int sc = score_asset(gh, plat, name, &kind);
        free(name);
        if (sc > best_score) {
            best_score = sc;
            best_idx = a_idx;
            best_kind = kind;
        }
    }

    if (best_idx < 0) return false;

    char *url  = lsp_json_tok_strdup(doc, lsp_json_obj_get(doc, best_idx, "browser_download_url"));
    char *name = lsp_json_tok_strdup(doc, lsp_json_obj_get(doc, best_idx, "name"));
    char *tag  = lsp_json_tok_strdup(doc, lsp_json_obj_get(doc, rel_idx, "tag_name"));
    bool ok = (url && url[0] && name && name[0]);
    if (ok) {
        snprintf(out_url,  url_len,  "%s", url);
        snprintf(out_name, name_len, "%s", name);
        if (out_tag && tag_len > 0) snprintf(out_tag, tag_len, "%s", tag ? tag : "");
        if (out_kind) *out_kind = best_kind;
    }
    free(url);
    free(name);
    free(tag);
    return ok;
}

bool lsp_install_pick_gh_asset_from_json(const LspGhSpec *gh,
                                         LspPlatform plat,
                                         const char *json, size_t json_len,
                                         bool is_array,
                                         char *out_url, size_t url_len,
                                         char *out_name, size_t name_len,
                                         char *out_tag, size_t tag_len,
                                         LspArchiveKind *out_kind) {
    if (!gh || !json || json_len == 0) return false;
    LspJsonDoc doc;
    if (!lsp_json_parse(&doc, json, json_len)) {
        lsp_json_free(&doc);
        return false;
    }

    bool ok = false;
    if (is_array && lsp_json_tok_is_arr(&doc, 0)) {
        int n = lsp_json_arr_len(&doc, 0);
        for (int i = 0; i < n; i++) {
            int rel_idx = lsp_json_arr_get(&doc, 0, i);
            if (pick_from_release_obj(gh, plat, &doc, rel_idx,
                                      out_url, url_len, out_name, name_len,
                                      out_tag, tag_len, out_kind)) {
                ok = true;
                break;
            }
        }
    } else if (lsp_json_tok_is_obj(&doc, 0)) {
        ok = pick_from_release_obj(gh, plat, &doc, 0,
                                   out_url, url_len, out_name, name_len,
                                   out_tag, tag_len, out_kind);
    }

    lsp_json_free(&doc);
    return ok;
}

#endif // __EMSCRIPTEN__
