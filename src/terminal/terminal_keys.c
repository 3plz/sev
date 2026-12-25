#include "terminal.h"

#include <stdio.h>
#include <string.h>

size_t terminal_encode_utf8(uint32_t cp, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return 0;
    if (cp <= 0x7Fu) {
        if (out_sz < 1) return 0;
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        if (out_sz < 2) return 0;
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        if (out_sz < 3) return 0;
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        if (out_sz < 4) return 0;
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

static int csi_modifier(uint16_t mods) {
    int m = 1;
    if (mods & MOD_SHIFT) m += 1;
    if (mods & MOD_META)  m += 2;
    if (mods & MOD_CTRL)  m += 4;
    return m;
}

static size_t emit_str(const char *s, char *out, size_t out_sz) {
    size_t len = strlen(s);
    if (len > out_sz) return 0;
    memcpy(out, s, len);
    return len;
}

static size_t emit_cursor_key(char final_ch, uint16_t mods, bool app_cursor, char *out, size_t out_sz) {
    int mod = csi_modifier(mods);
    if (mod > 1) {
        int n = snprintf(out, out_sz, "\x1b[1;%d%c", mod, final_ch);
        return (n > 0 && (size_t)n < out_sz) ? (size_t)n : 0;
    }
    char seq[4] = { '\x1b', app_cursor ? 'O' : '[', final_ch, '\0' };
    return emit_str(seq, out, out_sz);
}

static size_t emit_tilde_key(int code, uint16_t mods, char *out, size_t out_sz) {
    int mod = csi_modifier(mods);
    int n = (mod > 1)
        ? snprintf(out, out_sz, "\x1b[%d;%d~", code, mod)
        : snprintf(out, out_sz, "\x1b[%d~", code);
    return (n > 0 && (size_t)n < out_sz) ? (size_t)n : 0;
}

static size_t emit_fn_key(int fnum, uint16_t mods, char *out, size_t out_sz) {
    int mod = csi_modifier(mods);
    if (fnum >= 1 && fnum <= 4) {
        static const char finals[4] = { 'P', 'Q', 'R', 'S' };
        if (mod > 1) {
            int n = snprintf(out, out_sz, "\x1b[1;%d%c", mod, finals[fnum - 1]);
            return (n > 0 && (size_t)n < out_sz) ? (size_t)n : 0;
        }
        char seq[4] = { '\x1b', 'O', finals[fnum - 1], '\0' };
        return emit_str(seq, out, out_sz);
    }
    static const int codes[] = {
        /* F5..F12 */ 15, 17, 18, 19, 20, 21, 23, 24
    };
    if (fnum >= 5 && fnum <= 12)
        return emit_tilde_key(codes[fnum - 5], mods, out, out_sz);
    return 0;
}

size_t terminal_encode_key(const KeyEvent *ev, bool app_cursor, char *out, size_t out_sz) {
    if (!ev || !out || out_sz == 0) return 0;

    if (ev->type == KEYEVENT_SPECIAL) {
        switch (ev->keycode) {
        case KEY_RETURN:
            if (ev->mods & MOD_META) return emit_str("\x1b\r", out, out_sz);
            return emit_str("\r", out, out_sz);
        case KEY_TAB:
            if (ev->mods & MOD_SHIFT) return emit_str("\x1b[Z", out, out_sz);
            return emit_str("\t", out, out_sz);
        case KEY_BACKSPACE:
            if (ev->mods & MOD_META) return emit_str("\x1b\x7f", out, out_sz);
            return emit_str("\x7f", out, out_sz);
        case KEY_ESC:
            return emit_str("\x1b", out, out_sz);
        case KEY_UP:        return emit_cursor_key('A', ev->mods, app_cursor, out, out_sz);
        case KEY_DOWN:      return emit_cursor_key('B', ev->mods, app_cursor, out, out_sz);
        case KEY_RIGHT:     return emit_cursor_key('C', ev->mods, app_cursor, out, out_sz);
        case KEY_LEFT:      return emit_cursor_key('D', ev->mods, app_cursor, out, out_sz);
        case KEY_HOME:      return emit_cursor_key('H', ev->mods, app_cursor, out, out_sz);
        case KEY_END:       return emit_cursor_key('F', ev->mods, app_cursor, out, out_sz);
        case KEY_INSERT:    return emit_tilde_key(2, ev->mods, out, out_sz);
        case KEY_DELETE:    return emit_tilde_key(3, ev->mods, out, out_sz);
        case KEY_PAGE_UP:   return emit_tilde_key(5, ev->mods, out, out_sz);
        case KEY_PAGE_DOWN: return emit_tilde_key(6, ev->mods, out, out_sz);
        default:
            if (ev->keycode >= KEY_F1 && ev->keycode <= KEY_F12)
                return emit_fn_key((int)(ev->keycode - KEY_F1) + 1, ev->mods, out, out_sz);
            return 0;
        }
    }

    // KEYEVENT_CHAR
    size_t pos = 0;
    if ((ev->mods & MOD_META) && out_sz > 1) {
        out[pos++] = '\x1b';
    }

    if (ev->mods & MOD_CTRL) {
        uint32_t cp = ev->codepoint;
        char ctrl_byte = 0;
        bool valid = false;
        if (cp >= 'a' && cp <= 'z')      { ctrl_byte = (char)(cp - 'a' + 1); valid = true; }
        else if (cp >= 'A' && cp <= 'Z') { ctrl_byte = (char)(cp - 'A' + 1); valid = true; }
        else if (cp == ' ' || cp == '@') { ctrl_byte = 0x00; valid = true; }
        else if (cp == '[')              { ctrl_byte = 0x1B; valid = true; }
        else if (cp == '\\')             { ctrl_byte = 0x1C; valid = true; }
        else if (cp == ']')              { ctrl_byte = 0x1D; valid = true; }
        else if (cp == '^' || cp == '6') { ctrl_byte = 0x1E; valid = true; }
        else if (cp == '_' || cp == '/') { ctrl_byte = 0x1F; valid = true; }
        else if (cp == '?')              { ctrl_byte = 0x7F; valid = true; }
        if (!valid) return 0;
        if (pos < out_sz) {
            out[pos++] = ctrl_byte;
            return pos;
        }
        return 0;
    }

    size_t n = terminal_encode_utf8(ev->codepoint, out + pos, out_sz - pos);
    return n > 0 ? pos + n : 0;
}
