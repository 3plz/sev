#include <string.h>

#include "unity/unity.h"

#include "../src/terminal/terminal.h"

void setUp(void) {}
void tearDown(void) {}

static void assert_encoded(const KeyEvent *ev, bool app_cursor, const char *expected) {
    char buf[32];
    memset(buf, 0, sizeof(buf));
    size_t n = terminal_encode_key(ev, app_cursor, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_size_t(strlen(expected), n);
    TEST_ASSERT_EQUAL_MEMORY(expected, buf, n);
}

void test_encode_utf8(void) {
    char buf[8];
    TEST_ASSERT_EQUAL_size_t(1, terminal_encode_utf8('A', buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_CHAR('A', buf[0]);

    // Cyrillic 'Д' = U+0414 -> D0 94
    TEST_ASSERT_EQUAL_size_t(2, terminal_encode_utf8(0x0414, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_HEX8(0xD0, (unsigned char)buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0x94, (unsigned char)buf[1]);

    // Euro sign U+20AC -> E2 82 AC
    TEST_ASSERT_EQUAL_size_t(3, terminal_encode_utf8(0x20AC, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_HEX8(0xE2, (unsigned char)buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0x82, (unsigned char)buf[1]);
    TEST_ASSERT_EQUAL_HEX8(0xAC, (unsigned char)buf[2]);
}

void test_encode_ctrl_and_meta(void) {
    KeyEvent ctrl_c = { .type = KEYEVENT_CHAR, .mods = MOD_CTRL, .codepoint = 'c' };
    assert_encoded(&ctrl_c, false, "\x03");

    KeyEvent ctrl_l = { .type = KEYEVENT_CHAR, .mods = MOD_CTRL, .codepoint = 'l' };
    assert_encoded(&ctrl_l, false, "\x0c");

    KeyEvent alt_x = { .type = KEYEVENT_CHAR, .mods = MOD_META, .codepoint = 'x' };
    assert_encoded(&alt_x, false, "\x1bx");

    KeyEvent alt_ctrl_a = { .type = KEYEVENT_CHAR, .mods = MOD_META | MOD_CTRL, .codepoint = 'a' };
    assert_encoded(&alt_ctrl_a, false, "\x1b\x01");
}

void test_encode_special_keys(void) {
    KeyEvent ret = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_RETURN };
    assert_encoded(&ret, false, "\r");

    KeyEvent bs = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_BACKSPACE };
    assert_encoded(&bs, false, "\x7f");

    KeyEvent stab = { .type = KEYEVENT_SPECIAL, .mods = MOD_SHIFT, .keycode = KEY_TAB };
    assert_encoded(&stab, false, "\x1b[Z");

    KeyEvent up = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_UP };
    assert_encoded(&up, false, "\x1b[A");
    assert_encoded(&up, true,  "\x1bOA");

    KeyEvent ctrl_right = { .type = KEYEVENT_SPECIAL, .mods = MOD_CTRL, .keycode = KEY_RIGHT };
    assert_encoded(&ctrl_right, false, "\x1b[1;5C");

    KeyEvent del = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_DELETE };
    assert_encoded(&del, false, "\x1b[3~");

    KeyEvent pgup = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_PAGE_UP };
    assert_encoded(&pgup, false, "\x1b[5~");

    KeyEvent f1 = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_F1 };
    assert_encoded(&f1, false, "\x1bOP");

    KeyEvent f5 = { .type = KEYEVENT_SPECIAL, .mods = MOD_NONE, .keycode = KEY_F5 };
    assert_encoded(&f5, false, "\x1b[15~");
}

void test_encode_respects_output_size(void) {
    char buf[6];
    KeyEvent meta = { .type = KEYEVENT_CHAR, .mods = MOD_META, .codepoint = 'x' };
    TEST_ASSERT_EQUAL_size_t(0, terminal_encode_key(&meta, false, buf, 1));
    TEST_ASSERT_EQUAL_size_t(2, terminal_encode_key(&meta, false, buf, 2));
    TEST_ASSERT_EQUAL_MEMORY("\x1bx", buf, 2);

    KeyEvent right = { .type = KEYEVENT_SPECIAL, .mods = MOD_CTRL, .keycode = KEY_RIGHT };
    TEST_ASSERT_EQUAL_size_t(0, terminal_encode_key(&right, false, buf, sizeof(buf) - 1));
    TEST_ASSERT_EQUAL_size_t(6, terminal_encode_key(&right, false, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_MEMORY("\x1b[1;5C", buf, 6);

    KeyEvent del = { .type = KEYEVENT_SPECIAL, .keycode = KEY_DELETE };
    TEST_ASSERT_EQUAL_size_t(4, terminal_encode_key(&del, false, buf, 4));
    TEST_ASSERT_EQUAL_MEMORY("\x1b[3~", buf, 4);
    TEST_ASSERT_EQUAL_size_t(0, terminal_encode_utf8(0xD800, buf, sizeof(buf)));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_encode_utf8);
    RUN_TEST(test_encode_ctrl_and_meta);
    RUN_TEST(test_encode_special_keys);
    RUN_TEST(test_encode_respects_output_size);
    return UNITY_END();
}
