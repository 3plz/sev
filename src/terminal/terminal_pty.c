#include "terminal_pty.h"

#include <stdlib.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#define _XOPEN_SOURCE 600

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif

#include <SDL3/SDL.h>

#define PTY_RING_CAP (256 * 1024)

struct TerminalPty {
    int           master_fd;
    pid_t         pid;
    SDL_Thread   *reader;
    SDL_Mutex    *lock;
    SDL_Mutex    *write_lock;
    SDL_AtomicInt stop;
    SDL_AtomicInt exited;
    int           exit_status;
    int           wakeup_code;

    char  *ring;
    size_t ring_head;
    size_t ring_tail;
    size_t ring_len;
};

static void push_wakeup(int code) {
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_USER;
    ev.user.code = code;
    SDL_PushEvent(&ev);
}

static size_t ring_push(TerminalPty *pty, const char *data, size_t len) {
    if (len == 0) return 0;
    size_t avail = PTY_RING_CAP - pty->ring_len;
    if (len > avail) len = avail;
    size_t first = PTY_RING_CAP - pty->ring_head;
    if (first > len) first = len;
    memcpy(pty->ring + pty->ring_head, data, first);
    if (len > first)
        memcpy(pty->ring, data + first, len - first);
    pty->ring_head = (pty->ring_head + len) % PTY_RING_CAP;
    pty->ring_len += len;
    return len;
}

static size_t ring_pop(TerminalPty *pty, char *out, size_t cap) {
    if (cap == 0 || pty->ring_len == 0) return 0;
    size_t n = (cap < pty->ring_len) ? cap : pty->ring_len;
    size_t first = PTY_RING_CAP - pty->ring_tail;
    if (first > n) first = n;
    memcpy(out, pty->ring + pty->ring_tail, first);
    if (n > first)
        memcpy(out + first, pty->ring, n - first);
    pty->ring_tail = (pty->ring_tail + n) % PTY_RING_CAP;
    pty->ring_len -= n;
    return n;
}

static int pty_reader_main(void *ud) {
    TerminalPty *pty = ud;
    char buf[8192];

    while (!SDL_GetAtomicInt(&pty->stop)) {
        struct pollfd pfd = {
            .fd = pty->master_fd,
            .events = POLLIN,
        };
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            // Check whether child exited quietly with no trailing bytes.
            int status = 0;
            pid_t wp = waitpid(pty->pid, &status, WNOHANG);
            if (wp == pty->pid) {
                SDL_LockMutex(pty->lock);
                pty->exit_status = WIFEXITED(status) ? WEXITSTATUS(status)
                                 : WIFSIGNALED(status) ? (128 + WTERMSIG(status))
                                 : -1;
                SDL_UnlockMutex(pty->lock);
                SDL_SetAtomicInt(&pty->exited, 1);
                push_wakeup(pty->wakeup_code);
                break;
            }
            continue;
        }

        if (pfd.revents & POLLIN) {
            ssize_t n = read(pty->master_fd, buf, sizeof(buf));
            if (n > 0) {
                size_t offset = 0;
                while (offset < (size_t)n && !SDL_GetAtomicInt(&pty->stop)) {
                    SDL_LockMutex(pty->lock);
                    size_t pushed = ring_push(pty, buf + offset, (size_t)n - offset);
                    SDL_UnlockMutex(pty->lock);
                    if (pushed > 0) {
                        offset += pushed;
                        push_wakeup(pty->wakeup_code);
                    } else {
                        // Backpressure until the main thread drains the ring buffer.
                        SDL_Delay(2);
                    }
                }
            } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                break;
            }
        } else if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            break;
        }
    }

    if (!SDL_GetAtomicInt(&pty->exited) && pty->pid > 0) {
        int status = 0;
        pid_t wp = waitpid(pty->pid, &status, WNOHANG);
        if (wp == pty->pid) {
            SDL_LockMutex(pty->lock);
            pty->exit_status = WIFEXITED(status) ? WEXITSTATUS(status)
                             : WIFSIGNALED(status) ? (128 + WTERMSIG(status))
                             : -1;
            SDL_UnlockMutex(pty->lock);
            SDL_SetAtomicInt(&pty->exited, 1);
            push_wakeup(pty->wakeup_code);
        } else if (!SDL_GetAtomicInt(&pty->stop)) {
            // Slave side closed; reap child briefly so UI reports exit promptly.
            for (int i = 0; i < 20 && !SDL_GetAtomicInt(&pty->stop); i++) {
                wp = waitpid(pty->pid, &status, WNOHANG);
                if (wp == pty->pid) {
                    SDL_LockMutex(pty->lock);
                    pty->exit_status = WIFEXITED(status) ? WEXITSTATUS(status)
                                     : WIFSIGNALED(status) ? (128 + WTERMSIG(status))
                                     : -1;
                    SDL_UnlockMutex(pty->lock);
                    SDL_SetAtomicInt(&pty->exited, 1);
                    push_wakeup(pty->wakeup_code);
                    break;
                }
                SDL_Delay(10);
            }
        }
    }

    return 0;
}

static const char *resolve_shell(void) {
    const char *sh = getenv("SHELL");
    if (sh && sh[0] != '\0' && access(sh, X_OK) == 0)
        return sh;
    if (access("/bin/bash", X_OK) == 0) return "/bin/bash";
    return "/bin/sh";
}

TerminalPty *terminal_pty_spawn(const char *cwd, int cols, int rows, int wakeup_event_code) {
    if (cols < 1) cols = 80;
    if (rows < 1) rows = 24;

    struct winsize ws = {
        .ws_col = (unsigned short)cols,
        .ws_row = (unsigned short)rows,
    };

    int master_fd = -1;
    int slave_fd  = -1;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &ws) != 0)
        return NULL;

    fcntl(master_fd, F_SETFD, FD_CLOEXEC);
    fcntl(slave_fd,  F_SETFD, FD_CLOEXEC);

    const char *shell = resolve_shell();

    pid_t pid = fork();
    if (pid < 0) {
        close(master_fd);
        close(slave_fd);
        return NULL;
    }

    if (pid == 0) {
        // Child process: attach slave PTY as controlling terminal and exec shell.
        close(master_fd);
        if (setsid() < 0) _exit(127);
        ioctl(slave_fd, TIOCSCTTY, 0);

        dup2(slave_fd, STDIN_FILENO);
        dup2(slave_fd, STDOUT_FILENO);
        dup2(slave_fd, STDERR_FILENO);
        if (slave_fd > STDERR_FILENO)
            close(slave_fd);

        if (cwd && cwd[0] != '\0') {
            if (chdir(cwd) != 0) {
                // Keep inherited cwd if target cannot be entered.
            }
        }

        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);

        execl(shell, shell, (char *)NULL);
        _exit(127);
    }

    close(slave_fd);

    int flags = fcntl(master_fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(master_fd, F_SETFL, flags | O_NONBLOCK);

    TerminalPty *pty = calloc(1, sizeof(*pty));
    if (!pty) {
        kill(pid, SIGHUP);
        waitpid(pid, NULL, 0);
        close(master_fd);
        return NULL;
    }

    pty->master_fd   = master_fd;
    pty->pid         = pid;
    pty->wakeup_code = wakeup_event_code;
    pty->exit_status = 0;
    pty->ring        = malloc(PTY_RING_CAP);
    pty->lock        = SDL_CreateMutex();
    pty->write_lock  = SDL_CreateMutex();
    SDL_SetAtomicInt(&pty->stop, 0);
    SDL_SetAtomicInt(&pty->exited, 0);

    if (!pty->ring || !pty->lock || !pty->write_lock) {
        kill(pid, SIGHUP);
        waitpid(pid, NULL, 0);
        close(master_fd);
        free(pty->ring);
        if (pty->lock) SDL_DestroyMutex(pty->lock);
        if (pty->write_lock) SDL_DestroyMutex(pty->write_lock);
        free(pty);
        return NULL;
    }

    pty->reader = SDL_CreateThread(pty_reader_main, "sev-term-pty", pty);
    if (!pty->reader) {
        kill(pid, SIGHUP);
        waitpid(pid, NULL, 0);
        close(master_fd);
        free(pty->ring);
        SDL_DestroyMutex(pty->lock);
        SDL_DestroyMutex(pty->write_lock);
        free(pty);
        return NULL;
    }

    return pty;
}

size_t terminal_pty_read(TerminalPty *pty, char *out, size_t cap) {
    if (!pty || !out || cap == 0) return 0;
    SDL_LockMutex(pty->lock);
    size_t n = ring_pop(pty, out, cap);
    SDL_UnlockMutex(pty->lock);
    return n;
}

bool terminal_pty_write(TerminalPty *pty, const char *data, size_t len) {
    if (!pty || !data || len == 0) return false;
    if (SDL_GetAtomicInt(&pty->exited) || pty->master_fd < 0) return false;

    SDL_LockMutex(pty->write_lock);
    size_t sent = 0;
    int retries = 0;
    while (sent < len) {
        ssize_t n = write(pty->master_fd, data + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            retries = 0;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && retries < 20) {
            struct pollfd pfd = { .fd = pty->master_fd, .events = POLLOUT };
            poll(&pfd, 1, 5);
            retries++;
        } else {
            break;
        }
    }
    SDL_UnlockMutex(pty->write_lock);
    return sent == len;
}

bool terminal_pty_resize(TerminalPty *pty, int cols, int rows) {
    if (!pty || pty->master_fd < 0 || cols < 1 || rows < 1) return false;
    struct winsize ws = {
        .ws_col = (unsigned short)cols,
        .ws_row = (unsigned short)rows,
    };
    return ioctl(pty->master_fd, TIOCSWINSZ, &ws) == 0;
}

bool terminal_pty_has_exited(TerminalPty *pty, int *out_status) {
    if (!pty) return true;
    if (!SDL_GetAtomicInt(&pty->exited)) return false;
    if (out_status) {
        SDL_LockMutex(pty->lock);
        *out_status = pty->exit_status;
        SDL_UnlockMutex(pty->lock);
    }
    return true;
}

void terminal_pty_destroy(TerminalPty *pty) {
    if (!pty) return;
    SDL_SetAtomicInt(&pty->stop, 1);

    if (pty->pid > 0 && !SDL_GetAtomicInt(&pty->exited)) {
        kill(pty->pid, SIGHUP);
    }

    if (pty->reader) {
        SDL_WaitThread(pty->reader, NULL);
        pty->reader = NULL;
    }

    if (pty->pid > 0 && !SDL_GetAtomicInt(&pty->exited)) {
        int status = 0;
        pid_t wp = waitpid(pty->pid, &status, WNOHANG);
        if (wp == 0) {
            SDL_Delay(50);
            wp = waitpid(pty->pid, &status, WNOHANG);
        }
        if (wp == 0) {
            kill(pty->pid, SIGKILL);
            waitpid(pty->pid, &status, 0);
        }
    }

    if (pty->master_fd >= 0) {
        close(pty->master_fd);
        pty->master_fd = -1;
    }

    free(pty->ring);
    if (pty->lock) SDL_DestroyMutex(pty->lock);
    if (pty->write_lock) SDL_DestroyMutex(pty->write_lock);
    free(pty);
}

#else

// Stub backend for WASM / Windows until a native ConPTY backend is added.
TerminalPty *terminal_pty_spawn(const char *cwd, int cols, int rows, int wakeup_event_code) {
    (void)cwd; (void)cols; (void)rows; (void)wakeup_event_code;
    return NULL;
}
size_t terminal_pty_read(TerminalPty *pty, char *out, size_t cap) {
    (void)pty; (void)out; (void)cap;
    return 0;
}
bool terminal_pty_write(TerminalPty *pty, const char *data, size_t len) {
    (void)pty; (void)data; (void)len;
    return false;
}
bool terminal_pty_resize(TerminalPty *pty, int cols, int rows) {
    (void)pty; (void)cols; (void)rows;
    return false;
}
bool terminal_pty_has_exited(TerminalPty *pty, int *out_status) {
    (void)pty;
    if (out_status) *out_status = -1;
    return true;
}
void terminal_pty_destroy(TerminalPty *pty) {
    (void)pty;
}

#endif
