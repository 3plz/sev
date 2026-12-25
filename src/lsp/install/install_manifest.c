#ifndef __EMSCRIPTEN__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lsp_json.h"
#include "install_internal.h"

static void manifest_path(const char *root_dir, char *out, size_t len) {
    lsp_install_path_join(out, len, root_dir, "installed.json");
}

bool lsp_manifest_load(const char *root_dir, LspManifest *m) {
    if (!root_dir || !m) return false;
    memset(m, 0, sizeof(*m));

    char path[LSP_INSTALL_PATH_MAX];
    manifest_path(root_dir, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return true; // missing manifest == empty manifest

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) { fclose(f); return sz == 0; }
    rewind(f);

    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return false; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nread] = '\0';

    LspJsonDoc doc;
    if (!lsp_json_parse(&doc, buf, nread) || !lsp_json_tok_is_obj(&doc, 0)) {
        lsp_json_free(&doc);
        free(buf);
        return false;
    }

    int servers_idx = lsp_json_obj_get(&doc, 0, "servers");
    if (servers_idx >= 0 && lsp_json_tok_is_obj(&doc, servers_idx)) {
        // Walk key/value pairs directly using jsmn subtree sizes
        int servers_end = servers_idx + lsp_json_subtree_size(&doc, servers_idx);
        int pos = servers_idx + 1;
        while (pos < servers_end && pos < doc.count && m->count < 32) {
            if (!lsp_json_tok_is_str(&doc, pos)) break;
            char *key = lsp_json_tok_strdup(&doc, pos);
            int val_idx = pos + 1;
            if (val_idx >= servers_end || val_idx >= doc.count) {
                free(key);
                break;
            }
            if (key && lsp_json_tok_is_obj(&doc, val_idx)) {
                char *ver  = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, val_idx, "version"));
                char *kind = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, val_idx, "kind"));
                char *bin  = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, val_idx, "bin"));
                char *dir  = lsp_json_tok_strdup(&doc, lsp_json_obj_get(&doc, val_idx, "dir"));
                lsp_manifest_set(m, key, ver ? ver : "", kind ? kind : "",
                                 bin ? bin : "", dir ? dir : "");
                free(ver);
                free(kind);
                free(bin);
                free(dir);
            }
            free(key);
            int skip = lsp_json_subtree_size(&doc, val_idx);
            if (skip <= 0) break;
            pos = val_idx + skip;
        }
    }

    lsp_json_free(&doc);
    free(buf);
    return true;
}

bool lsp_manifest_save(const char *root_dir, const LspManifest *m) {
    if (!root_dir || !m) return false;
    if (!lsp_install_mkdir_p(root_dir)) return false;

    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_str(&sb, "{\n  \"servers\": {");
    for (int i = 0; i < m->count; i++) {
        const LspManifestEntry *e = &m->entries[i];
        lsp_sb_append_str(&sb, i == 0 ? "\n    " : ",\n    ");
        lsp_sb_append_json_str(&sb, e->id);
        lsp_sb_append_str(&sb, ": { \"version\": ");
        lsp_sb_append_json_str(&sb, e->version);
        lsp_sb_append_str(&sb, ", \"kind\": ");
        lsp_sb_append_json_str(&sb, e->kind);
        lsp_sb_append_str(&sb, ", \"bin\": ");
        lsp_sb_append_json_str(&sb, e->bin);
        lsp_sb_append_str(&sb, ", \"dir\": ");
        lsp_sb_append_json_str(&sb, e->dir);
        lsp_sb_append_str(&sb, " }");
    }
    if (m->count > 0) lsp_sb_append_str(&sb, "\n  ");
    lsp_sb_append_str(&sb, "}\n}\n");

    char *json = lsp_sb_take(&sb);
    if (!json) return false;

    char path[LSP_INSTALL_PATH_MAX];
    char tmp[LSP_INSTALL_PATH_MAX + 8];
    manifest_path(root_dir, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *f = fopen(tmp, "wb");
    if (!f) {
        free(json);
        return false;
    }
    size_t len = strlen(json);
    bool ok = (fwrite(json, 1, len, f) == len);
    if (fclose(f) != 0) ok = false;
    free(json);
    if (!ok) {
        remove(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
#ifdef _WIN32
        remove(path);
        if (rename(tmp, path) == 0) return true;
#endif
        remove(tmp);
        return false;
    }
    return true;
}

void lsp_manifest_set(LspManifest *m, const char *id,
                      const char *version, const char *kind,
                      const char *bin, const char *dir) {
    if (!m || !id || !id[0]) return;
    int idx = -1;
    for (int i = 0; i < m->count; i++) {
        if (strcmp(m->entries[i].id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (m->count >= 32) return;
        idx = m->count++;
    }
    LspManifestEntry *e = &m->entries[idx];
    snprintf(e->id,      sizeof(e->id),      "%s", id);
    snprintf(e->version, sizeof(e->version), "%s", version ? version : "");
    snprintf(e->kind,    sizeof(e->kind),    "%s", kind ? kind : "");
    snprintf(e->bin,     sizeof(e->bin),     "%s", bin ? bin : "");
    snprintf(e->dir,     sizeof(e->dir),     "%s", dir ? dir : "");
}

bool lsp_manifest_has(const LspManifest *m, const char *id) {
    if (!m || !id || !id[0]) return false;
    for (int i = 0; i < m->count; i++) {
        if (strcmp(m->entries[i].id, id) == 0) return true;
    }
    return false;
}

#endif // __EMSCRIPTEN__
