#pragma once

typedef struct Buffer Buffer;

// Rebuilds Line.hl_spans across the entire buffer using a basic C/C++ lexer.
void c_buffer_highlight(Buffer *buf);
