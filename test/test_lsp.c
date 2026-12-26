#include <stdlib.h>
#include <string.h>

#include "unity/unity.h"

#include "../src/lsp/lsp_json.h"
#include "../src/lsp/lsp_protocol.h"

void setUp(void) {}
void tearDown(void) {}

// ---- JSON helpers & escaping ------------------------------------------------

void test_json_string_escaping(void) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_json_str(&sb, "a\"b\\c\nd\te\x01");
    char *s = lsp_sb_take(&sb);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_EQUAL_STRING("\"a\\\"b\\\\c\\nd\\te\\u0001\"", s);
    free(s);
}

void test_json_parse_unescape_and_surrogate_pair(void) {
    const char *raw = "{\"msg\":\"hi\\n\\u0041 \\uD83D\\uDE00\",\"num\":42,\"ok\":true}";
    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, raw, strlen(raw)));
    TEST_ASSERT_TRUE(lsp_json_tok_is_obj(&doc, 0));

    int msg_idx = lsp_json_obj_get(&doc, 0, "msg");
    char *msg = lsp_json_tok_strdup(&doc, msg_idx);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_EQUAL_STRING("hi\nA \xF0\x9F\x98\x80", msg);
    free(msg);

    int64_t num = 0;
    TEST_ASSERT_TRUE(lsp_json_tok_int(&doc, lsp_json_obj_get(&doc, 0, "num"), &num));
    TEST_ASSERT_EQUAL_INT64(42, num);

    bool ok = false;
    TEST_ASSERT_TRUE(lsp_json_tok_bool(&doc, lsp_json_obj_get(&doc, 0, "ok"), &ok));
    TEST_ASSERT_TRUE(ok);

    TEST_ASSERT_EQUAL_INT(-1, lsp_json_obj_get(&doc, 0, "missing"));
    lsp_json_free(&doc);
}

void test_json_dynamic_token_growth(void) {
    LspStrBuf sb;
    lsp_sb_init(&sb);
    lsp_sb_append_char(&sb, '[');
    for (int i = 0; i < 200; i++) {
        if (i > 0) lsp_sb_append_char(&sb, ',');
        lsp_sb_append_fmt(&sb, "%d", i);
    }
    lsp_sb_append_char(&sb, ']');
    char *arr = lsp_sb_take(&sb);
    TEST_ASSERT_NOT_NULL(arr);

    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, arr, strlen(arr)));
    TEST_ASSERT_EQUAL_INT(200, lsp_json_arr_len(&doc, 0));
    int64_t last = -1;
    TEST_ASSERT_TRUE(lsp_json_tok_int(&doc, lsp_json_arr_get(&doc, 0, 199), &last));
    TEST_ASSERT_EQUAL_INT64(199, last);

    lsp_json_free(&doc);
    free(arr);
}

void test_json_decode_empty_string(void) {
    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, "\"\"", 2));
    char *value = lsp_json_tok_strdup(&doc, 0);
    TEST_ASSERT_NOT_NULL(value);
    TEST_ASSERT_EQUAL_STRING("", value);
    free(value);
    lsp_json_free(&doc);
}

void test_json_value_types_and_nested_lookup(void) {
    const char *json = "{\"nested\":[{\"key\":[]},[1]],\"flag\":\"true\",\"value\":true}";
    LspJsonDoc doc;
    bool value = false;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, json, strlen(json)));
    int nested = lsp_json_obj_get(&doc, 0, "nested");
    TEST_ASSERT_TRUE(lsp_json_tok_is_arr(&doc, lsp_json_arr_get(&doc, nested, 1)));
    TEST_ASSERT_FALSE(lsp_json_tok_bool(&doc, lsp_json_obj_get(&doc, 0, "flag"), &value));
    int boolean = lsp_json_obj_get(&doc, 0, "value");
    TEST_ASSERT_TRUE(lsp_json_tok_bool(&doc, boolean, &value));
    TEST_ASSERT_TRUE(value);
    TEST_ASSERT_NULL(lsp_json_tok_strdup(&doc, boolean));
    lsp_json_free(&doc);

    TEST_ASSERT_FALSE(lsp_json_parse(&doc, " ", 1));
    TEST_ASSERT_NULL(doc.tokens);
}

// ---- Content-Length framing -------------------------------------------------

void test_frame_encode_and_partial_decode(void) {
    const char *m1 = "{\"jsonrpc\":\"2.0\",\"id\":1}";
    const char *m2 = "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}";
    size_t l1 = 0, l2 = 0;
    char *f1 = lsp_frame_encode(m1, strlen(m1), &l1);
    char *f2 = lsp_frame_encode(m2, strlen(m2), &l2);
    TEST_ASSERT_NOT_NULL(f1);
    TEST_ASSERT_NOT_NULL(f2);

    LspFrameBuf fb;
    lsp_frame_buf_init(&fb);

    // Push first frame split inside header and body
    TEST_ASSERT_TRUE(lsp_frame_buf_push(&fb, f1, 10));
    TEST_ASSERT_NULL(lsp_frame_buf_pop(&fb, NULL));
    TEST_ASSERT_TRUE(lsp_frame_buf_push(&fb, f1 + 10, l1 - 10));
    // Also append full second frame in the buffer
    TEST_ASSERT_TRUE(lsp_frame_buf_push(&fb, f2, l2));

    size_t out_len = 0;
    char *p1 = lsp_frame_buf_pop(&fb, &out_len);
    TEST_ASSERT_NOT_NULL(p1);
    TEST_ASSERT_EQUAL_UINT(strlen(m1), out_len);
    TEST_ASSERT_EQUAL_STRING(m1, p1);
    free(p1);

    char *p2 = lsp_frame_buf_pop(&fb, &out_len);
    TEST_ASSERT_NOT_NULL(p2);
    TEST_ASSERT_EQUAL_UINT(strlen(m2), out_len);
    TEST_ASSERT_EQUAL_STRING(m2, p2);
    free(p2);

    TEST_ASSERT_NULL(lsp_frame_buf_pop(&fb, NULL));

    lsp_frame_buf_free(&fb);
    free(f1);
    free(f2);
}

void test_frame_extra_headers_and_malformed_recovery(void) {
    const char *stream =
        "Bad-Header: nope\r\n\r\n"
        "content-length: 2\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n{}";
    LspFrameBuf fb;
    lsp_frame_buf_init(&fb);
    TEST_ASSERT_TRUE(lsp_frame_buf_push(&fb, stream, strlen(stream)));

    char *body = lsp_frame_buf_pop(&fb, NULL);
    TEST_ASSERT_NOT_NULL(body);
    TEST_ASSERT_EQUAL_STRING("{}", body);
    free(body);
    lsp_frame_buf_free(&fb);
}

// ---- URI <-> path -----------------------------------------------------------

void test_uri_path_roundtrip(void) {
    char *uri = lsp_path_to_uri("/home/user/my proj/a#b?.c");
    TEST_ASSERT_NOT_NULL(uri);
    TEST_ASSERT_EQUAL_STRING("file:///home/user/my%20proj/a%23b%3F.c", uri);

    char *path = lsp_uri_to_path(uri);
    TEST_ASSERT_NOT_NULL(path);
    TEST_ASSERT_EQUAL_STRING("/home/user/my proj/a#b?.c", path);
    free(path);
    free(uri);

    TEST_ASSERT_NULL(lsp_uri_to_path("https://example.com/a.c"));
}

// ---- UTF-16 <-> UTF-8 positions ---------------------------------------------

void test_utf16_utf8_conversions(void) {
    // "a" (1 byte, 1 u16) + "б" (2 bytes, 1 u16) + emoji U+1F600 (4 bytes, 2 u16) + "z"
    const char *line = "a\xD0\xB1\xF0\x9F\x98\x80z";
    size_t len = strlen(line);
    TEST_ASSERT_EQUAL_UINT32(0, lsp_utf8_byte_to_utf16_col(line, len, 0));
    TEST_ASSERT_EQUAL_UINT32(1, lsp_utf8_byte_to_utf16_col(line, len, 1));
    TEST_ASSERT_EQUAL_UINT32(2, lsp_utf8_byte_to_utf16_col(line, len, 3));
    TEST_ASSERT_EQUAL_UINT32(4, lsp_utf8_byte_to_utf16_col(line, len, 7));
    TEST_ASSERT_EQUAL_UINT32(5, lsp_utf8_byte_to_utf16_col(line, len, 8));

    TEST_ASSERT_EQUAL_UINT(0, lsp_utf16_col_to_utf8_byte(line, len, 0));
    TEST_ASSERT_EQUAL_UINT(1, lsp_utf16_col_to_utf8_byte(line, len, 1));
    TEST_ASSERT_EQUAL_UINT(3, lsp_utf16_col_to_utf8_byte(line, len, 2));
    TEST_ASSERT_EQUAL_UINT(7, lsp_utf16_col_to_utf8_byte(line, len, 4));
    TEST_ASSERT_EQUAL_UINT(8, lsp_utf16_col_to_utf8_byte(line, len, 5));
    // Clamps beyond EOL
    TEST_ASSERT_EQUAL_UINT(8, lsp_utf16_col_to_utf8_byte(line, len, 99));
}

void test_multiline_byte_line_col_roundtrip(void) {
    const char *doc = "first\r\na\xF0\x9F\x98\x80z\nlast";
    size_t len = strlen(doc);
    // Byte offset of 'z' on line 1: "first\r\n" (7) + "a" (1) + emoji (4) = 12
    uint32_t line0 = 0, col16 = 0;
    lsp_byte_to_line_col(doc, len, 12, &line0, &col16);
    TEST_ASSERT_EQUAL_UINT32(1, line0);
    TEST_ASSERT_EQUAL_UINT32(3, col16);
    TEST_ASSERT_EQUAL_UINT(12, lsp_line_col_to_byte(doc, len, 1, 3));
    TEST_ASSERT_EQUAL_UINT(14, lsp_line_col_to_byte(doc, len, 2, 0));
}

// ---- Helpers ----------------------------------------------------------------

void test_language_id_and_cmdline_split(void) {
    TEST_ASSERT_EQUAL_STRING("c", lsp_infer_language_id("/tmp/foo.c"));
    TEST_ASSERT_EQUAL_STRING("c", lsp_infer_language_id("/tmp/foo.h"));
    TEST_ASSERT_EQUAL_STRING("cpp", lsp_infer_language_id("/tmp/foo.cpp"));
    TEST_ASSERT_EQUAL_STRING("scheme", lsp_infer_language_id("/tmp/init.scm"));
    TEST_ASSERT_EQUAL_STRING("plaintext", lsp_infer_language_id("/tmp/README"));

    int argc = 0;
    char **argv = NULL;
    TEST_ASSERT_TRUE(lsp_split_cmdline("clangd --header-insertion=never \"--path=/my dir/x\"", &argc, &argv));
    TEST_ASSERT_EQUAL_INT(3, argc);
    TEST_ASSERT_EQUAL_STRING("clangd", argv[0]);
    TEST_ASSERT_EQUAL_STRING("--header-insertion=never", argv[1]);
    TEST_ASSERT_EQUAL_STRING("--path=/my dir/x", argv[2]);
    TEST_ASSERT_NULL(argv[3]);
    lsp_free_argv(argc, argv);
}

// ---- Outgoing builders produce valid JSON -----------------------------------

static void assert_valid_json_method(char *json, const char *expected_method) {
    TEST_ASSERT_NOT_NULL(json);
    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, json, strlen(json)));
    TEST_ASSERT_TRUE(lsp_json_tok_eq(&doc, lsp_json_obj_get(&doc, 0, "jsonrpc"), "2.0"));
    if (expected_method)
        TEST_ASSERT_TRUE(lsp_json_tok_eq(&doc, lsp_json_obj_get(&doc, 0, "method"), expected_method));
    lsp_json_free(&doc);
    free(json);
}

void test_message_builders(void) {
    assert_valid_json_method(lsp_build_initialize(1, "file:///proj", 1234), "initialize");
    assert_valid_json_method(lsp_build_initialized(), "initialized");
    assert_valid_json_method(lsp_build_did_open("file:///a.c", "c", 1, "int main(){return 0;}\n"),
                             "textDocument/didOpen");
    assert_valid_json_method(lsp_build_did_change_full("file:///a.c", 2, "int x;\n"),
                             "textDocument/didChange");
    assert_valid_json_method(lsp_build_did_save("file:///a.c", "int x;\n"),
                             "textDocument/didSave");
    assert_valid_json_method(lsp_build_did_close("file:///a.c"),
                             "textDocument/didClose");
    assert_valid_json_method(lsp_build_hover(2, "file:///a.c", 0, 4),
                             "textDocument/hover");
    assert_valid_json_method(lsp_build_definition(3, "file:///a.c", 0, 4),
                             "textDocument/definition");
    assert_valid_json_method(lsp_build_shutdown(4), "shutdown");
    assert_valid_json_method(lsp_build_exit(), "exit");
    assert_valid_json_method(lsp_build_null_response(9), NULL);
}

// ---- Incoming parsers -------------------------------------------------------

void test_parse_publish_diagnostics(void) {
    const char *raw =
        "{\"uri\":\"file:///tmp/test.c\",\"diagnostics\":["
        "{\"range\":{\"start\":{\"line\":2,\"character\":4},\"end\":{\"line\":2,\"character\":9}},"
        "\"severity\":1,\"message\":\"use of undeclared identifier \\\"foo\\\"\"},"
        "{\"range\":{\"start\":{\"line\":5,\"character\":0},\"end\":{\"line\":5,\"character\":3}},"
        "\"message\":\"default severity warning/error\"}"
        "]}";
    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, raw, strlen(raw)));
    LspDiagnosticsResult res;
    TEST_ASSERT_TRUE(lsp_parse_diagnostics_params(&doc, 0, &res));
    TEST_ASSERT_EQUAL_STRING("file:///tmp/test.c", res.uri);
    TEST_ASSERT_EQUAL_UINT(2, res.count);
    TEST_ASSERT_EQUAL_UINT32(2, res.items[0].start_line);
    TEST_ASSERT_EQUAL_UINT32(4, res.items[0].start_char);
    TEST_ASSERT_EQUAL_UINT32(9, res.items[0].end_char);
    TEST_ASSERT_EQUAL_INT(1, res.items[0].severity);
    TEST_ASSERT_EQUAL_STRING("use of undeclared identifier \"foo\"", res.items[0].message);
    TEST_ASSERT_EQUAL_INT(1, res.items[1].severity);
    lsp_free_diagnostics_result(&res);
    lsp_json_free(&doc);
}

void test_parse_hover_variants(void) {
    // MarkupContent
    const char *markup = "{\"contents\":{\"kind\":\"markdown\",\"value\":\"  int foo(void)  \\n\"}}";
    LspJsonDoc doc;
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, markup, strlen(markup)));
    char *h1 = lsp_parse_hover_result(&doc, 0);
    TEST_ASSERT_NOT_NULL(h1);
    TEST_ASSERT_EQUAL_STRING("int foo(void)", h1);
    free(h1);
    lsp_json_free(&doc);

    // Array of MarkedString
    const char *arr = "{\"contents\":[\"line one\",{\"language\":\"c\",\"value\":\"int x;\"}]}";
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, arr, strlen(arr)));
    char *h2 = lsp_parse_hover_result(&doc, 0);
    TEST_ASSERT_NOT_NULL(h2);
    TEST_ASSERT_EQUAL_STRING("line one\n\nint x;", h2);
    free(h2);
    lsp_json_free(&doc);
}

void test_parse_definition_variants(void) {
    LspJsonDoc doc;
    LspLocation loc;

    // Single Location
    const char *single =
        "{\"uri\":\"file:///src/a.c\",\"range\":{\"start\":{\"line\":10,\"character\":3},\"end\":{\"line\":10,\"character\":7}}}";
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, single, strlen(single)));
    TEST_ASSERT_TRUE(lsp_parse_definition_result(&doc, 0, &loc));
    TEST_ASSERT_EQUAL_STRING("file:///src/a.c", loc.uri);
    TEST_ASSERT_EQUAL_UINT32(10, loc.line);
    TEST_ASSERT_EQUAL_UINT32(3, loc.character);
    lsp_free_location(&loc);
    lsp_json_free(&doc);

    // Array of LocationLink
    const char *link =
        "[{\"targetUri\":\"file:///src/b.h\","
        "\"targetRange\":{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":3,\"character\":1}},"
        "\"targetSelectionRange\":{\"start\":{\"line\":2,\"character\":5},\"end\":{\"line\":2,\"character\":9}}}]";
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, link, strlen(link)));
    TEST_ASSERT_TRUE(lsp_parse_definition_result(&doc, 0, &loc));
    TEST_ASSERT_EQUAL_STRING("file:///src/b.h", loc.uri);
    TEST_ASSERT_EQUAL_UINT32(2, loc.line);
    TEST_ASSERT_EQUAL_UINT32(5, loc.character);
    lsp_free_location(&loc);
    lsp_json_free(&doc);

    // Null result
    const char *nul = "null";
    TEST_ASSERT_TRUE(lsp_json_parse(&doc, nul, strlen(nul)));
    TEST_ASSERT_FALSE(lsp_parse_definition_result(&doc, 0, &loc));
    lsp_json_free(&doc);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_json_string_escaping);
    RUN_TEST(test_json_parse_unescape_and_surrogate_pair);
    RUN_TEST(test_json_dynamic_token_growth);
    RUN_TEST(test_json_decode_empty_string);
    RUN_TEST(test_json_value_types_and_nested_lookup);
    RUN_TEST(test_frame_encode_and_partial_decode);
    RUN_TEST(test_frame_extra_headers_and_malformed_recovery);
    RUN_TEST(test_uri_path_roundtrip);
    RUN_TEST(test_utf16_utf8_conversions);
    RUN_TEST(test_multiline_byte_line_col_roundtrip);
    RUN_TEST(test_language_id_and_cmdline_split);
    RUN_TEST(test_message_builders);
    RUN_TEST(test_parse_publish_diagnostics);
    RUN_TEST(test_parse_hover_variants);
    RUN_TEST(test_parse_definition_variants);
    return UNITY_END();
}
