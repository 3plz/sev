#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct TerminalPty TerminalPty;

// Spawn an interactive shell attached to a PTY sized to (cols x rows).
// cwd may be NULL to inherit the current working directory.
// wakeup_event_code is pushed as SDL_EVENT_USER when output arrives or child exits.
TerminalPty *terminal_pty_spawn(const char *cwd, int cols, int rows, int wakeup_event_code);

// Non-blocking drain of bytes read by the PTY reader thread.
// Returns number of bytes copied into out (up to cap).
size_t terminal_pty_read(TerminalPty *pty, char *out, size_t cap);

// Write raw bytes to the PTY master fd. Returns true if all bytes were written.
bool terminal_pty_write(TerminalPty *pty, const char *data, size_t len);

// Notify the PTY kernel/child of a new grid size.
bool terminal_pty_resize(TerminalPty *pty, int cols, int rows);

// Check whether the child process has exited. If so, sets *out_status (wait exit code).
bool terminal_pty_has_exited(TerminalPty *pty, int *out_status);

// Terminate the child process, join the reader thread, and free all resources.
void terminal_pty_destroy(TerminalPty *pty);
