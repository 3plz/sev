// Regression test: the first `j` keypress after opening a file is a no-op.
//
// After buffer_read(), the status bar's line indicator shows a stale value
// (e.g. "178") even though the cursor is drawn at line 1. The first `j`
// doesn't visually move the cursor, but the indicator snaps to "1:1". The
// second `j` then behaves normally.
//
// Symptom trace points at point_move_by_line() in src/text/point.c:
// the clamp `count >= num_lines - cur_line` zeros the motion when cur_line
// is stale, while the trailing `cur_line = line_index + count + 1` write
// snaps cur_line to 1 as a side effect.
//
// This test reproduces it at the text-subsystem level only — no scheme,
// no SDL, no command dispatch.

#include <stdio.h>

#include "unity/unity.h"

#include "test_stubs.h"
#include "../src/text/buffer.h"
#include "../src/text/change.h"
#include "../src/text/location.h"
#include "../src/text/search.h"

static const char *FIXTURE_PATH = "/tmp/sev_test_dead_key.txt";

static void write_fixture(const char *path, int n_lines) {
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    for (int i = 0; i < n_lines; i++) fprintf(f, "line %d\n", i);
    fclose(f);
}

void setUp(void) {
    test_stubs_init_minimal_chibi();
    buffer_list_init();
}

void tearDown(void) {
    buffer_list_quit();
}

void test_first_j_after_file_load_moves_point(void) {
    write_fixture(FIXTURE_PATH, 10);

    Buffer *buf = buffer_create(FIXTURE_PATH);
    TEST_ASSERT_NOT_NULL(buf);
    buffer_set_current(buf);
    set_file_name((char *)FIXTURE_PATH);

    TEST_ASSERT_TRUE(buffer_read());

    // Precondition: point is at the top of the file.
    TEST_ASSERT_EQUAL_UINT(0, point_get(buf).pos);

    // Act: the first `j` — this is what vim-motion-j calls.
    point_move_by_line(1);

    // SANITY CHECK: the second call should advance normally. If this fails,
    // the harness is broken rather than the bug being reproduced.
    size_t pos_after_first = point_get(buf).pos;
    point_move_by_line(1);
    TEST_ASSERT_TRUE_MESSAGE(point_get(buf).pos > pos_after_first,
        "sanity: second j did not advance — harness is broken, not the bug");

    // Assert: the first `j` should have advanced point to the start of line 2.
    TEST_ASSERT_TRUE_MESSAGE(pos_after_first > 0,
        "first j after buffer_read() did not advance point");
}

static Buffer *seed_buffer(const char *text, size_t point) {
    Buffer *buf = buffer_create("edit-test");
    TEST_ASSERT_NOT_NULL(buf);
    buffer_set_current(buf);
    insert_string(buf, text);
    point_set((Location){.pos = point});
    return buf;
}

static void assert_two_lines(Buffer *buf, size_t first_end, size_t second_end) {
    const LineTable *lines = buffer_get_line_table(buf);
    TEST_ASSERT_EQUAL_UINT(2, lines->count);
    TEST_ASSERT_EQUAL_UINT(0, lines->lines[0].start);
    TEST_ASSERT_EQUAL_UINT(first_end, lines->lines[0].end);
    TEST_ASSERT_EQUAL_UINT(first_end, lines->lines[1].start);
    TEST_ASSERT_EQUAL_UINT(second_end, lines->lines[1].end);
}

static void test_forward_delete_uses_the_target_buffer_and_merges_lines(void) {
    Buffer *buf = seed_buffer("ab\ncd\nef", 1);
    Buffer *other = seed_buffer("unrelated", 0);

    TEST_ASSERT_TRUE(delete_chars(buf, -3));

    TEST_ASSERT_EQUAL_PTR(other, buffer_get_current());
    TEST_ASSERT_EQUAL_STRING("unrelated", buffer_text_cached(other));
    TEST_ASSERT_EQUAL_STRING("ad\nef", buffer_text_cached(buf));
    assert_two_lines(buf, 3, 5);
    TEST_ASSERT_EQUAL_UINT(1, point_get(buf).pos);
}

static void test_backward_delete_keeps_the_following_line_offsets(void) {
    Buffer *buf = seed_buffer("ab\ncd\nef", 5);

    TEST_ASSERT_TRUE(delete_chars(buf, 4));

    TEST_ASSERT_EQUAL_STRING("a\nef", buffer_text_cached(buf));
    assert_two_lines(buf, 2, 4);
    TEST_ASSERT_EQUAL_UINT(1, point_get(buf).pos);
    TEST_ASSERT_EQUAL_INT(2, get_column(buf));
}

static void test_forward_delete_undo_restores_utf8_in_byte_order(void) {
    Buffer *buf = seed_buffer("aé\nb", 1);

    change_begin(buf);
    TEST_ASSERT_TRUE(delete_chars(buf, -2));
    change_end(buf);
    TEST_ASSERT_EQUAL_STRING("a\nb", buffer_text_cached(buf));

    change_undo(buf, NULL);
    TEST_ASSERT_EQUAL_STRING("aé\nb", buffer_text_cached(buf));
    assert_two_lines(buf, 4, 5);

    change_redo(buf, NULL);
    TEST_ASSERT_EQUAL_STRING("a\nb", buffer_text_cached(buf));
    assert_two_lines(buf, 2, 3);
}

static void test_replace_all_keeps_first_hit_and_adjacent_hits(void) {
    SearchSession search = {0};
    const char *text = "aaa aaaa";
    search_session_recompute(&search, text, 8, "aa", 2, 0, 8);
    TEST_ASSERT_EQUAL_UINT(5, search.match_count);

    size_t count = search_matches_remove_overlaps(search.matches, search.match_count);

    TEST_ASSERT_EQUAL_UINT(3, count);
    TEST_ASSERT_EQUAL_UINT(0, search.matches[0].start);
    TEST_ASSERT_EQUAL_UINT(2, search.matches[0].end);
    TEST_ASSERT_EQUAL_UINT(4, search.matches[1].start);
    TEST_ASSERT_EQUAL_UINT(6, search.matches[1].end);
    TEST_ASSERT_EQUAL_UINT(6, search.matches[2].start);
    TEST_ASSERT_EQUAL_UINT(8, search.matches[2].end);
    search_session_free(&search);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_first_j_after_file_load_moves_point);
    RUN_TEST(test_forward_delete_uses_the_target_buffer_and_merges_lines);
    RUN_TEST(test_backward_delete_keeps_the_following_line_offsets);
    RUN_TEST(test_forward_delete_undo_restores_utf8_in_byte_order);
    RUN_TEST(test_replace_all_keeps_first_hit_and_adjacent_hits);
    return UNITY_END();
}
