#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file_scanner.h"

// ---- Queue ------------------------------------------------------------------

static void push_wakeup(void) {
    SDL_Event ev = {0};
    ev.type = SDL_EVENT_USER;
    SDL_PushEvent(&ev);
}

static void queue_push(FileScanner *scanner, char *path) {
    PathQueue *q = &scanner->queue;
    PathNode *node = malloc(sizeof(PathNode));
    if (!node) {
        free(path);
        return;
    }
    node->path = path;
    node->next = NULL;

    SDL_LockMutex(q->mutex);
    if (q->tail) q->tail->next = node;
    else         q->head = node;
    q->tail = node;
    SDL_UnlockMutex(q->mutex);

    if (SDL_CompareAndSwapAtomicInt(&scanner->wakeup_pending, 0, 1))
        push_wakeup();
}

static char *queue_pop(PathQueue *q) {
    SDL_LockMutex(q->mutex);
    PathNode *node = q->head;
    if (!node) {
        SDL_UnlockMutex(q->mutex);
        return NULL;
    }
    q->head = node->next;
    if (!q->head) q->tail = NULL;
    SDL_UnlockMutex(q->mutex);

    char *path = node->path;
    free(node);
    return path;
}

static bool queue_has_items(PathQueue *q) {
    SDL_LockMutex(q->mutex);
    bool has = q->head != NULL;
    SDL_UnlockMutex(q->mutex);
    return has;
}

// ---- Directory scanner ------------------------------------------------------

static bool should_skip_dir(const char *name) {
    if (strcmp(name, "node_modules") == 0) return true;
    if (strcmp(name, "vendored") == 0)     return true;
    if (strcmp(name, "build") == 0)        return true;
    if (strncmp(name, "build-", 6) == 0)   return true;
    if (strcmp(name, "out") == 0)          return true;
    if (strcmp(name, "dist") == 0)         return true;
    if (strcmp(name, "target") == 0)       return true;
    return false;
}

static void scan_dir(FileScanner *scanner, const char *dir_path, int depth) {
    if (depth > 32) return;
    if (SDL_GetAtomicInt(&scanner->stop)) return;

    DIR *d = opendir(dir_path);
    if (!d) return;

    size_t root_len = strlen(scanner->root);
    struct dirent *entry;

    while ((entry = readdir(d)) != NULL) {
        if (SDL_GetAtomicInt(&scanner->stop)) break;
        if (entry->d_name[0] == '.') continue; // hidden files/dirs and "." ".."

        // Build absolute path for this entry
        size_t dir_len  = strlen(dir_path);
        size_t name_len = strlen(entry->d_name);
        char *abs = malloc(dir_len + 1 + name_len + 1);
        if (!abs) continue;
        memcpy(abs, dir_path, dir_len);
        abs[dir_len] = '/';
        memcpy(abs + dir_len + 1, entry->d_name, name_len + 1);

        // Determine type (handle DT_UNKNOWN via stat)
        int is_dir = 0, is_reg = 0;
        if (entry->d_type == DT_DIR) {
            is_dir = 1;
        } else if (entry->d_type == DT_REG) {
            is_reg = 1;
        } else if (entry->d_type == DT_UNKNOWN || entry->d_type == DT_LNK) {
            struct stat st;
            if (stat(abs, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                is_reg = S_ISREG(st.st_mode);
            }
        }

        if (is_dir) {
            if (!should_skip_dir(entry->d_name))
                scan_dir(scanner, abs, depth + 1);
            free(abs);
        } else if (is_reg) {
            // Build relative path by stripping the root prefix (and trailing slash)
            const char *rel_start = abs + root_len;
            if (*rel_start == '/') rel_start++;

            char *rel = strdup(rel_start);
            free(abs);
            if (!rel) continue;

            // queue_push takes ownership of rel; basename is recomputed on drain
            queue_push(scanner, rel);
        } else {
            free(abs);
        }
    }

    closedir(d);
}

static int scanner_thread_fn(void *data) {
    FileScanner *scanner = data;
    scan_dir(scanner, scanner->root, 0);
    return 0;
}

// ---- Public API -------------------------------------------------------------

bool scanner_init(FileScanner *scanner) {
    memset(scanner, 0, sizeof(*scanner));
    SDL_SetAtomicInt(&scanner->stop, 0);
    SDL_SetAtomicInt(&scanner->wakeup_pending, 0);
    scanner->queue.mutex = SDL_CreateMutex();
    return scanner->queue.mutex != NULL;
}

void scanner_restart(FileScanner *scanner) {
    // Stop any running thread
    SDL_SetAtomicInt(&scanner->stop, 1);
    if (scanner->thread) {
        SDL_WaitThread(scanner->thread, NULL);
        scanner->thread = NULL;
    }

    // Free existing index
    for (size_t i = 0; i < scanner->index.count; i++)
        free(scanner->index.entries[i].path);
    free(scanner->index.entries);
    scanner->index.entries  = NULL;
    scanner->index.count    = 0;
    scanner->index.capacity = 0;

    // Drain any leftover queue items
    char *path;
    while ((path = queue_pop(&scanner->queue)) != NULL)
        free(path);

    // Reset flags and capture new root from cwd
    SDL_SetAtomicInt(&scanner->stop, 0);
    SDL_SetAtomicInt(&scanner->wakeup_pending, 0);
    if (!getcwd(scanner->root, sizeof(scanner->root)))
        scanner->root[0] = '\0';

    if (scanner->root[0])
        scanner->thread = SDL_CreateThread(scanner_thread_fn, "file-scanner", scanner);
}

bool scanner_drain(FileScanner *scanner) {
    bool added = false;
    for (int i = 0; i < DRAIN_PER_FRAME; i++) {
        char *path = queue_pop(&scanner->queue);
        if (!path) break;

        // Grow the index if needed
        if (scanner->index.count >= scanner->index.capacity) {
            size_t new_cap = scanner->index.capacity == 0 ? 256 : scanner->index.capacity * 2;
            FileEntry *new_entries = realloc(scanner->index.entries,
                                             new_cap * sizeof(FileEntry));
            if (!new_entries) { free(path); continue; }
            scanner->index.entries  = new_entries;
            scanner->index.capacity = new_cap;
        }

        FileEntry *e = &scanner->index.entries[scanner->index.count++];
        e->path     = path;
        char *bn    = strrchr(path, '/');
        e->basename = bn ? bn + 1 : path;
        added = true;
    }

    SDL_SetAtomicInt(&scanner->wakeup_pending, 0);
    if (queue_has_items(&scanner->queue) &&
        SDL_CompareAndSwapAtomicInt(&scanner->wakeup_pending, 0, 1)) {
        push_wakeup();
    }
    return added;
}

void scanner_shutdown(FileScanner *scanner) {
    SDL_SetAtomicInt(&scanner->stop, 1);
    if (scanner->thread) {
        SDL_WaitThread(scanner->thread, NULL);
        scanner->thread = NULL;
    }
}

void scanner_free(FileScanner *scanner) {
    // Free index entries
    for (size_t i = 0; i < scanner->index.count; i++)
        free(scanner->index.entries[i].path);
    free(scanner->index.entries);
    scanner->index.entries  = NULL;
    scanner->index.count    = 0;
    scanner->index.capacity = 0;

    // Drain and free any remaining queue items
    char *path;
    while ((path = queue_pop(&scanner->queue)) != NULL)
        free(path);

    if (scanner->queue.mutex) {
        SDL_DestroyMutex(scanner->queue.mutex);
        scanner->queue.mutex = NULL;
    }
}
