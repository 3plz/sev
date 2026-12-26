#include <stdlib.h>
#include <string.h>

#include "unity/unity.h"

#include "../src/lsp/lsp_json.h"
#include "../src/lsp/install/install_internal.h"

void setUp(void) {}
void tearDown(void) {}

static const LspPlatform LINUX_X64     = { LSP_OS_LINUX,   LSP_ARCH_X86_64, false };
static const LspPlatform LINUX_X64_M   = { LSP_OS_LINUX,   LSP_ARCH_X86_64, true  };
static const LspPlatform LINUX_ARM64   = { LSP_OS_LINUX,   LSP_ARCH_ARM64,  false };
static const LspPlatform DARWIN_X64    = { LSP_OS_DARWIN,  LSP_ARCH_X86_64, false };
static const LspPlatform DARWIN_ARM64  = { LSP_OS_DARWIN,  LSP_ARCH_ARM64,  false };
static const LspPlatform WIN_X64       = { LSP_OS_WINDOWS, LSP_ARCH_X86_64, false };
static const LspPlatform WIN_ARM64     = { LSP_OS_WINDOWS, LSP_ARCH_ARM64,  false };

static void assert_match(const char *id, bool is_companion, LspPlatform plat,
                         const char *asset, LspArchiveKind expected_kind) {
    const LspServerSpec *spec = is_companion
        ? lsp_install_find_companion(id)
        : lsp_install_find_spec(id);
    TEST_ASSERT_NOT_NULL_MESSAGE(spec, id);
    LspArchiveKind kind = LSP_ARCHIVE_AUTO;
    TEST_ASSERT_TRUE_MESSAGE(lsp_install_match_gh_asset(&spec->gh, plat, asset, &kind), asset);
    TEST_ASSERT_EQUAL_INT(expected_kind, kind);
}

static void assert_no_match(const char *id, bool is_companion, LspPlatform plat,
                            const char *asset) {
    const LspServerSpec *spec = is_companion
        ? lsp_install_find_companion(id)
        : lsp_install_find_spec(id);
    TEST_ASSERT_NOT_NULL_MESSAGE(spec, id);
    TEST_ASSERT_FALSE_MESSAGE(lsp_install_match_gh_asset(&spec->gh, plat, asset, NULL), asset);
}

void test_registry_languages_and_kinds(void) {
    TEST_ASSERT_EQUAL_INT(10, lsp_install_lang_count());
    TEST_ASSERT_EQUAL_STRING("C/C++", lsp_install_lang_at(0)->name);
    TEST_ASSERT_EQUAL_STRING("Java",  lsp_install_lang_at(9)->name);

    // Item 2 marked manual
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_MANUAL, lsp_install_find_spec("ccls")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_MANUAL, lsp_install_find_spec("gopls")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_MANUAL, lsp_install_find_spec("tsgo")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_MANUAL, lsp_install_find_spec("pyrefly")->kind);

    // Item 3 runtime-backed
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_NPM,      lsp_install_find_spec("pyright")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_PIP_VENV, lsp_install_find_spec("basedpyright")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_PIP_VENV, lsp_install_find_spec("pylsp")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_NPM,      lsp_install_find_spec("vtsls")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_NPM,      lsp_install_find_spec("typescript-language-server")->kind);
    TEST_ASSERT_EQUAL_INT(LSP_INSTALL_KIND_NPM,      lsp_install_find_spec("eslint")->kind);
}

void test_gh_asset_matchers_all_item1(void) {
    // clangd
    assert_match("clangd", false, LINUX_X64,   "clangd-linux-21.1.0.zip", LSP_ARCHIVE_ZIP);
    assert_match("clangd", false, DARWIN_ARM64,"clangd-mac-21.1.0.zip",   LSP_ARCHIVE_ZIP);
    assert_match("clangd", false, WIN_X64,     "clangd-windows-21.1.0.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("clangd", false, LINUX_X64, "clangd_indexing_tools-linux-21.1.0.zip");
    assert_no_match("clangd", false, WIN_X64,   "clangd-debug-symbols-windows-21.1.0.7z");
    assert_no_match("clangd", false, LINUX_ARM64, "clangd-linux-21.1.0.zip");

    // rust-analyzer
    assert_match("rust-analyzer", false, LINUX_X64,    "rust-analyzer-x86_64-unknown-linux-gnu.gz", LSP_ARCHIVE_GZ);
    assert_match("rust-analyzer", false, DARWIN_ARM64, "rust-analyzer-aarch64-apple-darwin.gz", LSP_ARCHIVE_GZ);
    assert_match("rust-analyzer", false, WIN_X64,      "rust-analyzer-x86_64-pc-windows-msvc.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("rust-analyzer", false, LINUX_X64, "rust-analyzer.vsix");

    // bacon-ls + bacon companion
    assert_match("bacon-ls", false, LINUX_X64, "bacon-ls-0.25.0-x86_64-unknown-linux-gnu.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("bacon",    true,  LINUX_X64, "bacon-3.16.0-x86_64-unknown-linux-gnu.tar.gz",    LSP_ARCHIVE_TAR_GZ);
    assert_match("bacon",    true,  WIN_X64,   "bacon-3.16.0-x86_64-pc-windows-gnu.zip",            LSP_ARCHIVE_ZIP);
    assert_no_match("bacon", true,  LINUX_X64, "bacon-ls-0.25.0-x86_64-unknown-linux-gnu.tar.gz");

    // ruff & ty
    assert_match("ruff", false, LINUX_X64,   "ruff-x86_64-unknown-linux-gnu.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("ruff", false, LINUX_X64_M, "ruff-x86_64-unknown-linux-musl.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_no_match("ruff", false, LINUX_X64_M, "ruff-x86_64-unknown-linux-gnu.tar.gz");
    assert_match("ty",   false, DARWIN_X64,  "ty-x86_64-apple-darwin.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("ty",   false, WIN_ARM64,   "ty-aarch64-pc-windows-msvc.zip", LSP_ARCHIVE_ZIP);

    // deno
    assert_match("deno", false, LINUX_ARM64, "deno-aarch64-unknown-linux-gnu.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("deno", false, LINUX_ARM64, "denort-aarch64-unknown-linux-gnu.zip");
    assert_no_match("deno", false, LINUX_ARM64, "deno-aarch64-unknown-linux-gnu.zip.sha256sum");

    // biome (raw binary)
    assert_match("biome", false, LINUX_X64,    "biome-linux-x64", LSP_ARCHIVE_RAW_BIN);
    assert_match("biome", false, DARWIN_ARM64, "biome-darwin-arm64", LSP_ARCHIVE_RAW_BIN);
    assert_match("biome", false, WIN_X64,      "biome-win32-x64.exe", LSP_ARCHIVE_RAW_BIN);
    assert_no_match("biome", false, LINUX_X64, "biome-win32-x64.exe");
    assert_no_match("biome", false, LINUX_X64, "biome-linux-x64.sha256");

    // golangci-lint-langserver + golangci-lint companion
    assert_match("golangci-lint-langserver", false, LINUX_X64,   "golangci-lint-langserver_Linux_x86_64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("golangci-lint-langserver", false, DARWIN_ARM64,"golangci-lint-langserver_Darwin_arm64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("golangci-lint-langserver", false, WIN_X64,     "golangci-lint-langserver_Windows_x86_64.zip", LSP_ARCHIVE_ZIP);
    assert_match("golangci-lint", true, LINUX_X64,   "golangci-lint-2.1.0-linux-amd64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("golangci-lint", true, DARWIN_X64,  "golangci-lint-2.1.0-darwin-amd64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("golangci-lint", true, WIN_ARM64,   "golangci-lint-2.1.0-windows-arm64.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("golangci-lint", true, LINUX_X64, "golangci-lint-langserver_Linux_x86_64.tar.gz");

    // lua-language-server
    assert_match("lua-language-server", false, LINUX_X64,   "lua-language-server-3.15.0-linux-x64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("lua-language-server", false, DARWIN_ARM64,"lua-language-server-3.15.0-darwin-arm64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("lua-language-server", false, WIN_X64,     "lua-language-server-3.15.0-win32-x64.zip", LSP_ARCHIVE_ZIP);

    // emmylua_ls
    assert_match("emmylua_ls", false, LINUX_X64,   "emmylua_ls-linux-x64-glibc.2.17.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("emmylua_ls", false, LINUX_ARM64, "emmylua_ls-linux-aarch64.tar.gz", LSP_ARCHIVE_TAR_GZ);
    assert_match("emmylua_ls", false, WIN_X64,     "emmylua_ls-windows-x64.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("emmylua_ls", false, LINUX_X64, "emmylua_check-linux-x64.tar.gz");

    // zls (modern + legacy)
    assert_match("zls", false, LINUX_X64,    "zls-x86_64-linux.tar.xz", LSP_ARCHIVE_TAR_XZ);
    assert_match("zls", false, LINUX_X64,    "zls-linux-x86_64.tar.xz", LSP_ARCHIVE_TAR_XZ);
    assert_match("zls", false, DARWIN_ARM64, "zls-aarch64-macos.tar.xz", LSP_ARCHIVE_TAR_XZ);
    assert_match("zls", false, WIN_X64,      "zls-x86_64-windows.zip", LSP_ARCHIVE_ZIP);
    assert_no_match("zls", false, LINUX_X64, "zls-x86_64-linux.tar.xz.minisig");

    // ast-grep
    assert_match("ast-grep", false, LINUX_X64,   "app-x86_64-unknown-linux-gnu.zip", LSP_ARCHIVE_ZIP);
    assert_match("ast-grep", false, DARWIN_ARM64,"app-aarch64-apple-darwin.zip", LSP_ARCHIVE_ZIP);
    assert_match("ast-grep", false, WIN_X64,     "app-x86_64-pc-windows-msvc.zip", LSP_ARCHIVE_ZIP);
}

void test_pick_gh_prefers_glibc_over_musl_and_skips_prerelease(void) {
    const LspServerSpec *ruff = lsp_install_find_spec("ruff");
    const char *json =
        "["
        "  {\"tag_name\":\"v9.9.9-rc1\",\"draft\":false,\"prerelease\":true,\"assets\":["
        "    {\"name\":\"ruff-x86_64-unknown-linux-gnu.tar.gz\",\"browser_download_url\":\"https://bad\"}"
        "  ]},"
        "  {\"tag_name\":\"v0.12.0\",\"draft\":false,\"prerelease\":false,\"assets\":["
        "    {\"name\":\"ruff-x86_64-unknown-linux-musl.tar.gz\",\"browser_download_url\":\"https://musl\"},"
        "    {\"name\":\"ruff-x86_64-unknown-linux-gnu.tar.gz\",\"browser_download_url\":\"https://gnu\"}"
        "  ]}"
        "]";
    char url[256], name[128], tag[64];
    LspArchiveKind kind;
    TEST_ASSERT_TRUE(lsp_install_pick_gh_asset_from_json(
        &ruff->gh, LINUX_X64, json, strlen(json), true,
        url, sizeof(url), name, sizeof(name), tag, sizeof(tag), &kind));
    TEST_ASSERT_EQUAL_STRING("https://gnu", url);
    TEST_ASSERT_EQUAL_STRING("ruff-x86_64-unknown-linux-gnu.tar.gz", name);
    TEST_ASSERT_EQUAL_STRING("v0.12.0", tag);
    TEST_ASSERT_EQUAL_INT(LSP_ARCHIVE_TAR_GZ, kind);
}

void test_pick_biome_from_releases_array_skips_js_release(void) {
    const LspServerSpec *biome = lsp_install_find_spec("biome");
    const char *json =
        "["
        "  {\"tag_name\":\"@biomejs/js-api@1.0.0\",\"draft\":false,\"prerelease\":false,\"assets\":[]},"
        "  {\"tag_name\":\"cli/v2.0.0\",\"draft\":false,\"prerelease\":false,\"assets\":["
        "    {\"name\":\"biome-linux-x64-musl\",\"browser_download_url\":\"https://musl\"},"
        "    {\"name\":\"biome-linux-x64\",\"browser_download_url\":\"https://glibc\"},"
        "    {\"name\":\"biome-linux-x64.sha256\",\"browser_download_url\":\"https://sha\"}"
        "  ]}"
        "]";
    char url[256], name[128], tag[64];
    LspArchiveKind kind;
    TEST_ASSERT_TRUE(lsp_install_pick_gh_asset_from_json(
        &biome->gh, LINUX_X64, json, strlen(json), true,
        url, sizeof(url), name, sizeof(name), tag, sizeof(tag), &kind));
    TEST_ASSERT_EQUAL_STRING("https://glibc", url);
    TEST_ASSERT_EQUAL_STRING("biome-linux-x64", name);
    TEST_ASSERT_EQUAL_STRING("cli/v2.0.0", tag);
    TEST_ASSERT_EQUAL_INT(LSP_ARCHIVE_RAW_BIN, kind);
}

void test_pick_node_from_shasums(void) {
    const char *shasums =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  node-v22.14.0-darwin-arm64.tar.gz\n"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  node-v22.14.0-linux-x64.tar.gz\n"
        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc  node-v22.14.0-win-x64.zip\n";
    char name[128], sha[65];

    TEST_ASSERT_TRUE(lsp_install_pick_node_asset_from_shasums(
        LINUX_X64, shasums, strlen(shasums), name, sizeof(name), sha, sizeof(sha)));
    TEST_ASSERT_EQUAL_STRING("node-v22.14.0-linux-x64.tar.gz", name);
    TEST_ASSERT_EQUAL_STRING("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", sha);

    TEST_ASSERT_TRUE(lsp_install_pick_node_asset_from_shasums(
        DARWIN_ARM64, shasums, strlen(shasums), name, sizeof(name), sha, sizeof(sha)));
    TEST_ASSERT_EQUAL_STRING("node-v22.14.0-darwin-arm64.tar.gz", name);

    TEST_ASSERT_TRUE(lsp_install_pick_node_asset_from_shasums(
        WIN_X64, shasums, strlen(shasums), name, sizeof(name), sha, sizeof(sha)));
    TEST_ASSERT_EQUAL_STRING("node-v22.14.0-win-x64.zip", name);
}

void test_pick_python_asset_prefers_312_stripped(void) {
    const char *json =
        "{\"tag_name\":\"20261201\",\"assets\":["
        "  {\"name\":\"cpython-3.13.1+20261201-x86_64-unknown-linux-gnu-install_only.tar.gz\",\"browser_download_url\":\"https://313\"},"
        "  {\"name\":\"cpython-3.12.8+20261201-x86_64-unknown-linux-gnu-install_only.tar.gz\",\"browser_download_url\":\"https://312full\"},"
        "  {\"name\":\"cpython-3.12.8+20261201-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz\",\"browser_download_url\":\"https://312strip\"},"
        "  {\"name\":\"cpython-3.12.8+20261201-x86_64-unknown-linux-gnu-full.tar.zst\",\"browser_download_url\":\"https://zst\"}"
        "]}";
    char url[256], name[160], tag[64];
    TEST_ASSERT_TRUE(lsp_install_pick_python_asset_from_json(
        LINUX_X64, json, strlen(json), url, sizeof(url), name, sizeof(name), tag, sizeof(tag)));
    TEST_ASSERT_EQUAL_STRING("https://312strip", url);
    TEST_ASSERT_EQUAL_STRING("20261201", tag);
}

void test_manifest_roundtrip_and_root_dir(void) {
    const char *tmp_dir = "/tmp/sev_lsp_install_test_manifest";
    lsp_install_rm_rf(tmp_dir);
    TEST_ASSERT_TRUE(lsp_install_mkdir_p(tmp_dir));

    LspManifest loaded;
    TEST_ASSERT_TRUE(lsp_manifest_load(tmp_dir, &loaded));
    TEST_ASSERT_EQUAL_INT(0, loaded.count);

    LspManifest m;
    memset(&m, 0, sizeof(m));
    lsp_manifest_set(&m, "ruff", "v0.12.0", "gh-release", "ruff", "ruff");
    TEST_ASSERT_TRUE(lsp_manifest_save(tmp_dir, &m));
    lsp_manifest_set(&m, "pyright", "npm-latest", "npm", "pyright-langserver", "pyright");
    TEST_ASSERT_TRUE(lsp_manifest_save(tmp_dir, &m));

    TEST_ASSERT_TRUE(lsp_manifest_load(tmp_dir, &loaded));
    TEST_ASSERT_EQUAL_INT(2, loaded.count);
    TEST_ASSERT_TRUE(lsp_manifest_has(&loaded, "ruff"));
    TEST_ASSERT_TRUE(lsp_manifest_has(&loaded, "pyright"));
    TEST_ASSERT_FALSE(lsp_manifest_has(&loaded, "zls"));
    TEST_ASSERT_EQUAL_STRING("v0.12.0", loaded.entries[0].version);

    lsp_install_rm_rf(tmp_dir);

    char root[LSP_INSTALL_PATH_MAX];
    TEST_ASSERT_TRUE(lsp_install_root_dir(root, sizeof(root)));
    TEST_ASSERT_NOT_NULL(strstr(root, "sev"));
    TEST_ASSERT_NOT_NULL(strstr(root, "lsp"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_registry_languages_and_kinds);
    RUN_TEST(test_gh_asset_matchers_all_item1);
    RUN_TEST(test_pick_gh_prefers_glibc_over_musl_and_skips_prerelease);
    RUN_TEST(test_pick_biome_from_releases_array_skips_js_release);
    RUN_TEST(test_pick_node_from_shasums);
    RUN_TEST(test_pick_python_asset_prefers_312_stripped);
    RUN_TEST(test_manifest_roundtrip_and_root_dir);
    return UNITY_END();
}
