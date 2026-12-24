#include "c_highlight.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "buffer.h"
#include "buffer_type.h"
#include "line.h"

static void line_push_span(Line *line, uint32_t s, uint32_t e, HLKind kind) {
    if (e <= s || kind == HL_DEFAULT) return;
    if (line->hl_span_count == line->hl_span_cap) {
        uint32_t new_cap = line->hl_span_cap ? line->hl_span_cap * 2 : 8;
        HLSpan *ns = realloc(line->hl_spans, new_cap * sizeof(HLSpan));
        if (!ns) return;
        line->hl_spans    = ns;
        line->hl_span_cap = new_cap;
    }
    line->hl_spans[line->hl_span_count++] = (HLSpan){ s, e, (uint16_t)kind };
}

static void emit_span(LineTable *lt, size_t *line_hint, uint32_t s, uint32_t e, HLKind kind) {
    if (e <= s || kind == HL_DEFAULT || lt->count == 0) return;
    size_t idx = *line_hint;
    if (idx >= lt->count || lt->lines[idx].start > s || lt->lines[idx].end <= s)
        idx = line_index_at(lt, s);

    while (s < e && idx < lt->count) {
        Line *line = &lt->lines[idx];
        uint32_t line_end = (uint32_t)line->end;
        uint32_t seg_end  = line_end < e ? line_end : e;
        if (seg_end > s) {
            if (line->hl_span_count == 0 ||
                s >= line->hl_spans[line->hl_span_count - 1].end_byte) {
                line_push_span(line, s, seg_end, kind);
            }
        }
        s = seg_end;
        if (s >= line_end) idx++;
    }
    *line_hint = idx < lt->count ? idx : lt->count - 1;
}

static bool word_in_list(const char *w, size_t len, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (strlen(list[i]) == len && memcmp(list[i], w, len) == 0)
            return true;
    }
    return false;
}

static HLKind classify_ident(const char *w, size_t len) {
    static const char *const keywords[] = {
        "auto", "break", "case", "const", "continue", "default", "do", "else",
        "enum", "extern", "for", "goto", "if", "inline", "register", "restrict",
        "return", "sizeof", "static", "struct", "switch", "typedef", "union",
        "volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_Bool",
        "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert",
        "_Thread_local", "class", "namespace", "template", "typename",
        "public", "private", "protected", "virtual", "override", "final",
        "new", "delete", "using", "try", "catch", "throw", "constexpr",
        "noexcept", "decltype", "explicit", "friend", "operator", "this",
    };
    static const char *const builtins[] = {
        "void", "char", "short", "int", "long", "float", "double",
        "signed", "unsigned", "bool", "size_t", "ssize_t", "ptrdiff_t",
        "intptr_t", "uintptr_t", "int8_t", "int16_t", "int32_t", "int64_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t", "FILE",
    };
    static const char *const constants[] = {
        "NULL", "nullptr", "true", "false", "EOF",
    };

    if (word_in_list(w, len, keywords, sizeof(keywords) / sizeof(keywords[0])))
        return HL_KEYWORD;
    if (word_in_list(w, len, builtins, sizeof(builtins) / sizeof(builtins[0])))
        return HL_BUILTIN;
    if (word_in_list(w, len, constants, sizeof(constants) / sizeof(constants[0])))
        return HL_CONSTANT;
    return HL_DEFAULT;
}

static bool is_ident_start(unsigned char c) {
    return isalpha(c) || c == '_';
}

static bool is_ident_char(unsigned char c) {
    return isalnum(c) || c == '_';
}

static bool is_operator_char(unsigned char c) {
    return strchr("+-*/%=!<>&|^~?:", (int)c) != NULL;
}

static bool is_bracket_char(unsigned char c) {
    return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}';
}

void c_buffer_highlight(Buffer *buf) {
    if (!buf) return;
    LineTable *lt = (LineTable *)buffer_get_line_table(buf);
    for (size_t i = 0; i < lt->count; i++) {
        lt->lines[i].hl_span_count = 0;
        lt->lines[i].hl_dirty = false;
    }

    const char *text = buffer_text_cached(buf);
    if (!text) return;
    size_t len = get_char_count(buf);
    size_t i = 0;
    size_t line_hint = 0;
    bool at_line_start = true;

    while (i < len) {
        unsigned char c = (unsigned char)text[i];

        if (c == '\n') {
            at_line_start = true;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            i++;
            continue;
        }

        // Line comment: // ...
        if (c == '/' && i + 1 < len && text[i + 1] == '/') {
            size_t start = i;
            i += 2;
            while (i < len && text[i] != '\n') i++;
            emit_span(lt, &line_hint, (uint32_t)start, (uint32_t)i, HL_COMMENT);
            continue;
        }

        // Block comment: /* ... */
        if (c == '/' && i + 1 < len && text[i + 1] == '*') {
            size_t start = i;
            i += 2;
            while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) i++;
            i = (i + 1 < len) ? i + 2 : len;
            emit_span(lt, &line_hint, (uint32_t)start, (uint32_t)i, HL_COMMENT);
            at_line_start = false;
            continue;
        }

        // Preprocessor directive at start of line
        if (c == '#' && at_line_start) {
            size_t dir_start = i++;
            while (i < len && (text[i] == ' ' || text[i] == '\t')) i++;
            size_t kw_start = i;
            while (i < len && is_ident_char((unsigned char)text[i])) i++;
            bool is_include = (i - kw_start == 7 && memcmp(text + kw_start, "include", 7) == 0);
            emit_span(lt, &line_hint, (uint32_t)dir_start, (uint32_t)i, HL_KEYWORD);

            if (is_include) {
                while (i < len && (text[i] == ' ' || text[i] == '\t')) i++;
                if (i < len && (text[i] == '<' || text[i] == '"')) {
                    char close = (text[i] == '<') ? '>' : '"';
                    size_t inc_start = i++;
                    while (i < len && text[i] != '\n' && text[i] != close) i++;
                    if (i < len && text[i] == close) i++;
                    emit_span(lt, &line_hint, (uint32_t)inc_start, (uint32_t)i, HL_STRING);
                }
            }
            at_line_start = false;
            continue;
        }

        at_line_start = false;

        // String or char literal
        if (c == '"' || c == '\'') {
            char quote = (char)c;
            size_t start = i++;
            while (i < len) {
                if (text[i] == '\\' && i + 1 < len) {
                    i += 2;
                    continue;
                }
                if (text[i] == quote) {
                    i++;
                    break;
                }
                if (text[i] == '\n') break;
                i++;
            }
            emit_span(lt, &line_hint, (uint32_t)start, (uint32_t)i, HL_STRING);
            continue;
        }

        // Number literal
        if (isdigit(c) || (c == '.' && i + 1 < len && isdigit((unsigned char)text[i + 1]))) {
            size_t start = i++;
            while (i < len && (isalnum((unsigned char)text[i]) || text[i] == '.' || text[i] == '_')) {
                if ((text[i] == 'e' || text[i] == 'E' || text[i] == 'p' || text[i] == 'P') &&
                    i + 1 < len && (text[i + 1] == '+' || text[i + 1] == '-')) {
                    i += 2;
                    continue;
                }
                i++;
            }
            emit_span(lt, &line_hint, (uint32_t)start, (uint32_t)i, HL_NUMBER);
            continue;
        }

        // Identifier / keyword / builtin / constant / function call
        if (is_ident_start(c)) {
            size_t start = i++;
            while (i < len && is_ident_char((unsigned char)text[i])) i++;
            HLKind kind = classify_ident(text + start, i - start);
            if (kind == HL_DEFAULT) {
                size_t j = i;
                while (j < len && (text[j] == ' ' || text[j] == '\t')) j++;
                if (j < len && text[j] == '(')
                    kind = HL_FUNCTION;
            }
            emit_span(lt, &line_hint, (uint32_t)start, (uint32_t)i, kind);
            continue;
        }

        if (is_bracket_char(c)) {
            emit_span(lt, &line_hint, (uint32_t)i, (uint32_t)(i + 1), HL_BRACKET);
            i++;
            continue;
        }

        if (is_operator_char(c)) {
            emit_span(lt, &line_hint, (uint32_t)i, (uint32_t)(i + 1), HL_OPERATOR);
            i++;
            continue;
        }

        i++;
    }
}
