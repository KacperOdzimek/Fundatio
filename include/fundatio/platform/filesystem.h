/*
----------------------------------------------------------------
Contents:
This file implements virtual filesystem, allowing application to manage files in flexible and portable way.
Also provides portable cross platform mmap wrapper.

----------------------------------------------------------------
Code info:
- fnd_vfs prefix (internal symbols use fnd_vfs__)
- FUNDATIO_VIRTUAL_FILESYSTEM_IMPL macro to build
- User must pick exactly one target OS by using of the macros below:
    - FUNDATIO_VIRTUAL_FILESYSTEM_LINUX
    - FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS
- Linux: include this header before any other header in the implementation file. It defines _DEFAULT_SOURCE,
  so realpath/lstat/d_type are available even under strict -std=c99/-std=c11.
- Not thread safe: use each filesystem and each mmap registry from one thread at a time.

----------------------------------------------------------------
Usage:
- Create virtual filesystem with fnd_vfs_create_filesystem. Provide info mappings, virtual mounting slot to system path.
- Check filesystem files status via fnd_vfs_filesystem_check
- Translate filesystem paths to system path via fnd_vfs_filesystem_system, do file operations with standard stdio
- Poll file changes with fnd_vfs_filesystem_update

----------------------------------------------------------------
Virtual Paths:
- Shall use right slashes '/' to mark a directory
- Shall include file extensions
- Shall begin with mount slot
- Example valid path: "assets/fruit_textures/apple/red_apple.png"
- Are UTF-8 and case sensitive on every OS (on Windows, an existing file addressed with the wrong case is not_existent)
- So that a path valid on one OS is valid on all, these are rejected as fnd_vfs_status_bad_filepath:
    - empty components ("a//b", leading or trailing '/')
    - characters \ : * ? " < > | and control characters
    - components ending with '.' or ' ' (this includes ".")
    - Windows device names (CON, PRN, AUX, NUL, COM0-9, LPT0-9, CONIN$, CONOUT$), with or without extension
- ".." components are rejected as fnd_vfs_status_not_accessible
- Windows: translated system paths are UTF-8. Open them with wide APIs (e.g. _wfopen after
  MultiByteToWideChar(CP_UTF8, ...)) or build with a UTF-8 activeCodePage manifest; plain fopen uses the ANSI code page.

----------------------------------------------------------------
Sandboxing:
- Paths that resolve outside their mount (through symlinks, junctions or dangling links) are not_accessible,
  and fnd_vfs_filesystem_system refuses to translate them. Paths that do not exist yet are checked through
  their nearest existing parent, so files about to be created are covered too.
- This stops accidental escapes. It does not stop a hostile process that swaps a link between the check and your fopen.

----------------------------------------------------------------
Change watching:
- created: a file or directory appeared. A directory that appears with content (copied or moved in) is reported
  together with everything inside it. The same path may be reported created more than once; treat it as idempotent.
- removed: a file or directory disappeared. When a directory is moved away only the directory itself is reported;
  treat it as removal of everything beneath that path.
- modified: file content changed.
    - Linux: reported when the writer closes the file, so the content is complete. A program that writes
      without ever closing (e.g. a log kept open) is not reported until it closes.
    - Windows: there is no close notification, so it may arrive while the writer is still writing.
      If opening the file fails or the content looks truncated, retry on a later update.
- overflow: changes were lost (event queue overflowed, or the OS watch limit was hit, on Linux see
  fs.inotify.max_user_watches). filepath names the mount or directory to rescan.
- Renames are reported as removed (old path) + created (new path).
- Within one update, an event identical to the previous event for the same path is merged.
- Watching starts when fnd_vfs_create_filesystem returns. A watched mount root that does not exist then,
  or that is later deleted or moved, is not watched.

----------------------------------------------------------------
File maps:
- An empty file maps successfully with *out_bytes == 0. Do not read the pointer, but do unmap it.
- Do not let a file be truncated or rewritten in place while it is mapped:
    - Linux: reading pages past the new end raises SIGBUS.
    - Windows: the writer's truncation fails while the view exists.
  For hot reload, unmap before reloading, or copy out what you need.

----------------------------------------------------------------
Dependencies:
- each OS have own compilation requirements:
    - FUNDATIO_VIRTUAL_FILESYSTEM_LINUX
        - none beyond libc (inotify, mmap, dirent are all libc/syscall wrappers, no extra -l needed)
    - FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS
        - kernel32 (linked by default on Windows, no extra libs to add)
        - Windows Vista or newer (_WIN32_WINNT >= 0x0600)
*/

#if defined(FUNDATIO_VIRTUAL_FILESYSTEM_IMPL) && defined(FUNDATIO_VIRTUAL_FILESYSTEM_LINUX)
    #if !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
        #define _DEFAULT_SOURCE // must come before the first libc header, see "Code info"
    #endif
#endif

#ifndef FUNDATIO_VIRTUAL_FILESYSTEM_H
#define FUNDATIO_VIRTUAL_FILESYSTEM_H

// ===========================
// Header Dependency

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// ===========================
// Typedefs

typedef enum fnd_vfs_status {          // Errors returned in declaration order
    fnd_vfs_status_okay = 0,           // File can be read
    fnd_vfs_status_bad_filepath,       // Given filepath is incorrect (bad mount, bad syntax, etc)
    fnd_vfs_status_not_accessible,     // The file is outside mounted filesystem (for safety shall not be read)
    fnd_vfs_status_not_existent,       // File does not exist
    fnd_vfs_status_directory,          // Given filepath points to directory and not file
} fnd_vfs_status;

typedef enum fnd_vfs_change {
    fnd_vfs_change_created,            // File was just created
    fnd_vfs_change_removed,            // File was just removed
    fnd_vfs_change_modified,           // File was modified
    fnd_vfs_change_overflow            // Changes were lost, rescan the mount or directory given as filepath
} fnd_vfs_change;

typedef struct fnd_vfs_mount_info {
    int         watch_changes;      // Whether to watch over changes in directory
    const char* mount_name;         // Shall be single word like "assets" or "temp", unique within filesystem
    const char* system_path;        // System path like "/home/program/assets" or "C:/temp"
} fnd_vfs_mount_info;

typedef struct fnd_vfs_change_info {
    fnd_vfs_change change;          // Change type
    const char* filepath;           // Filepath inside virtual filesystem
} fnd_vfs_change_info;

// ===========================
// Filesystem

typedef struct fnd_vfs_filesystem_create_info {
    uint32_t                    mounted_directories_count;
    const fnd_vfs_mount_info*   mounted_directories;
} fnd_vfs_filesystem_create_info;

typedef struct fnd_vfs_filesystem fnd_vfs_filesystem;
fnd_vfs_filesystem* fnd_vfs_create_filesystem( // NULL on invalid or duplicate mount names, or out of memory
    const fnd_vfs_filesystem_create_info*
);
void fnd_vfs_free_filesystem(fnd_vfs_filesystem*);

fnd_vfs_status fnd_vfs_filesystem_check(  // Check file status in filesystem
    fnd_vfs_filesystem*, const char* filepath
);

int fnd_vfs_filesystem_system( // Translates virtual to system path, saves to given buffer, returns non-zero if path is usable and fitted (with terminating zero)
    fnd_vfs_filesystem*, const char* filepath, size_t system_path_buffer_bytes, char* system_path_buffer
);

void fnd_vfs_filesystem_update( // Polls changes on watched mount directories, out_infos are filesystem owned, valid till next update
    fnd_vfs_filesystem*, uint32_t* out_count, const fnd_vfs_change_info** out_infos
);

// ===========================
// File Map

typedef struct fnd_vfs_file_mmap_registry fnd_vfs_file_mmap_registry;
fnd_vfs_file_mmap_registry* fnd_vfs_create_file_mmap_registry(void);
void fnd_vfs_free_file_mmap_registry(fnd_vfs_file_mmap_registry*);

int fnd_vfs_file_mmap_registry_map( // Maps file to addressing space, allowing zero-copy read from file, non-zero at success
    fnd_vfs_file_mmap_registry*, const char* system_filepath, uint64_t* out_bytes, const unsigned char** out_mapped
);

void fnd_vfs_file_mmap_registry_unmap( // Unmaps mapped file from addressing space, must be given out_mapped from fnd_vfs_file_mmap_registry_map
    fnd_vfs_file_mmap_registry*, const void* mapped
);

#ifdef __cplusplus
}
#endif

#endif // FUNDATIO_VIRTUAL_FILESYSTEM_H

#if defined(FUNDATIO_VIRTUAL_FILESYSTEM_IMPL) && !defined(FUNDATIO_VIRTUAL_FILESYSTEM_IMPL_INCLUDED)
#define FUNDATIO_VIRTUAL_FILESYSTEM_IMPL_INCLUDED

/*
Implementation notes:
- Recursive directory watching:
    - Linux: inotify only watches a single directory non-recursively,
      so the implementation walks the directory tree at watch-setup time
      and installs one watch per directory, and installs additional
      watches on the fly whenever a new subdirectory appears.
      Each mount gets its own inotify instance, so overlapping mounts each receive their events.
      inotify follows inodes, not paths, so watches of a directory that moves away are removed.
      Symlinks are never followed while walking.
    - Windows: ReadDirectoryChangesW supports recursive subtree watching
      natively via the bWatchSubtree flag, so a single watch (running on
      its own worker thread per mount) is enough.
*/

#if defined(FUNDATIO_VIRTUAL_FILESYSTEM_LINUX) && defined(FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS)
    #error "fnd_vfs: define only one of FUNDATIO_VIRTUAL_FILESYSTEM_LINUX and FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS"
#elif !defined(FUNDATIO_VIRTUAL_FILESYSTEM_LINUX) && !defined(FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS)
    #error "fnd_vfs: define FUNDATIO_VIRTUAL_FILESYSTEM_LINUX or FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS"
#endif

#ifdef FUNDATIO_VIRTUAL_FILESYSTEM_LINUX
    #include <unistd.h>
    #include <fcntl.h>
    #include <errno.h>
    #include <sys/inotify.h>
    #include <sys/stat.h>
    #include <sys/mman.h>
    #include <dirent.h>
#endif

#ifdef FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef _WIN32_WINNT
        #define _WIN32_WINNT 0x0600
    #elif _WIN32_WINNT < 0x0600
        #error "fnd_vfs: requires _WIN32_WINNT >= 0x0600 (Windows Vista)"
    #endif
    #include <windows.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ===========================
// Shared: strings

static char* fnd_vfs__strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

// "a/b", skipping the separator when either side is empty. NULL when out of memory.
static char* fnd_vfs__join(const char* a, const char* b) {
    size_t al = strlen(a), bl = strlen(b);
    char* r = (char*)malloc(al + bl + 2);
    if (!r) return NULL;
    memcpy(r, a, al);
    size_t n = al;
    if (al && bl) r[n++] = '/';
    memcpy(r + n, b, bl);
    r[n + bl] = '\0';
    return r;
}

// Growable stack of heap pointers, used for iterative directory walks.
static int fnd_vfs__stack_push(void*** stack, size_t* count, size_t* cap, void* item) {
    if (*count == *cap) {
        size_t new_cap = *cap ? *cap * 2 : 16;
        void** grown = (void**)realloc(*stack, new_cap * sizeof(void*));
        if (!grown) return 0;
        *stack = grown;
        *cap = new_cap;
    }
    (*stack)[(*count)++] = item;
    return 1;
}

// ===========================
// Shared: virtual path validation

static int fnd_vfs__is_device_name(const char* s, size_t len) {
    static const char* const names[] = { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$" };
    char up[8];
    size_t base = 0;
    while (base < len && s[base] != '.') base++; // "nul.txt" is reserved too
    if (base >= sizeof(up)) return 0;
    for (size_t i = 0; i < base; ++i) up[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];
    up[base] = '\0';
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(up, names[i]) == 0) return 1;
    }
    return base == 4 && (memcmp(up, "COM", 3) == 0 || memcmp(up, "LPT", 3) == 0) && up[3] >= '0' && up[3] <= '9';
}

static fnd_vfs_status fnd_vfs__component_status(const char* s, size_t len) {
    if (len == 0) return fnd_vfs_status_bad_filepath;
    if (len == 2 && s[0] == '.' && s[1] == '.') return fnd_vfs_status_not_accessible;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || strchr("\\:*?\"<>|", c)) return fnd_vfs_status_bad_filepath; // '\' would also sneak ".." past on Windows
    }
    if (s[len - 1] == '.' || s[len - 1] == ' ') return fnd_vfs_status_bad_filepath; // Windows silently strips these
    if (fnd_vfs__is_device_name(s, len)) return fnd_vfs_status_bad_filepath;
    return fnd_vfs_status_okay;
}

// Validates the part of a virtual path after the mount name ("" is the mount root).
static fnd_vfs_status fnd_vfs__validate_rest(const char* rest) {
    if (rest[0] == '\0') return fnd_vfs_status_okay;
    fnd_vfs_status result = fnd_vfs_status_okay;
    const char* p = rest;
    for (;;) {
        const char* end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        fnd_vfs_status s = fnd_vfs__component_status(p, len);
        if (s == fnd_vfs_status_not_accessible) return s; // an escape attempt is reported as such, whatever else is wrong
        if (s != fnd_vfs_status_okay) result = s;
        if (!end) return result;
        p = end + 1;
    }
}

// ===========================
// Shared: mounts

typedef struct fnd_vfs__mount {
    char* name;
    char* system_path;      // without trailing separators
    int   watch_changes;
} fnd_vfs__mount;

static void fnd_vfs__free_mounts(fnd_vfs__mount* mounts, uint32_t count) {
    if (!mounts) return;
    for (uint32_t i = 0; i < count; ++i) {
        free(mounts[i].name);
        free(mounts[i].system_path);
    }
    free(mounts);
}

static int fnd_vfs__init_mounts(const fnd_vfs_filesystem_create_info* info, fnd_vfs__mount** out_mounts, uint32_t* out_count) {
    if (!info || (info->mounted_directories_count && !info->mounted_directories)) return 0;

    uint32_t count = info->mounted_directories_count;
    fnd_vfs__mount* mounts = (fnd_vfs__mount*)calloc(count ? count : 1, sizeof(fnd_vfs__mount));
    if (!mounts) return 0;

    for (uint32_t i = 0; i < count; ++i) {
        const fnd_vfs_mount_info* src = &info->mounted_directories[i];
        if (!src->mount_name || strchr(src->mount_name, '/') ||
            fnd_vfs__component_status(src->mount_name, strlen(src->mount_name)) != fnd_vfs_status_okay) goto fail;
        if (!src->system_path || !src->system_path[0]) goto fail;
        for (uint32_t j = 0; j < i; ++j) {
            if (strcmp(mounts[j].name, src->mount_name) == 0) goto fail;
        }

        mounts[i].name = fnd_vfs__strdup(src->mount_name);
        mounts[i].system_path = fnd_vfs__strdup(src->system_path);
        mounts[i].watch_changes = src->watch_changes;
        if (!mounts[i].name || !mounts[i].system_path) goto fail;

        char* sp = mounts[i].system_path;
        size_t len = strlen(sp);
        while (len > 1 && (sp[len - 1] == '/' || sp[len - 1] == '\\') && sp[len - 2] != ':') sp[--len] = '\0';
    }

    *out_mounts = mounts;
    *out_count = count;
    return 1;

fail:
    fnd_vfs__free_mounts(mounts, count);
    return 0;
}

static fnd_vfs__mount* fnd_vfs__find_mount(fnd_vfs__mount* mounts, uint32_t count, const char* filepath, const char** out_rest) {
    if (!filepath) return NULL;
    const char* slash = strchr(filepath, '/');
    size_t name_len = slash ? (size_t)(slash - filepath) : strlen(filepath);

    for (uint32_t i = 0; i < count; ++i) {
        size_t mlen = strlen(mounts[i].name);
        if (mlen == name_len && strncmp(mounts[i].name, filepath, name_len) == 0) {
            *out_rest = slash ? slash + 1 : "";
            return &mounts[i];
        }
    }
    return NULL;
}

// ===========================
// Shared: change list

#define FND_VFS__MERGE_WINDOW 256 // how far back to look for an identical event to merge with

typedef struct fnd_vfs__changes {
    fnd_vfs_change_info* items;     // filepath strings are owned
    uint32_t             count;
    uint32_t             returned;  // leading items handed out by the last update, freed by the next one
    uint32_t             cap;
} fnd_vfs__changes;

// Takes ownership of path. A NULL path (out of memory) is dropped.
static void fnd_vfs__changes_push_owned(fnd_vfs__changes* c, fnd_vfs_change change, char* path) {
    if (!path) return;

    uint32_t stop = (c->count - c->returned > FND_VFS__MERGE_WINDOW) ? c->count - FND_VFS__MERGE_WINDOW : c->returned;
    for (uint32_t i = c->count; i > stop; --i) {
        if (strcmp(c->items[i - 1].filepath, path) == 0) {
            if (c->items[i - 1].change == change) { free(path); return; }
            break;
        }
    }

    if (c->count == c->cap) {
        uint32_t new_cap = c->cap ? c->cap * 2 : 16;
        fnd_vfs_change_info* grown = (fnd_vfs_change_info*)realloc(c->items, new_cap * sizeof(fnd_vfs_change_info));
        if (!grown) { free(path); return; }
        c->items = grown;
        c->cap = new_cap;
    }
    c->items[c->count].change = change;
    c->items[c->count].filepath = path;
    c->count++;
}

static void fnd_vfs__changes_begin(fnd_vfs__changes* c) {
    for (uint32_t i = 0; i < c->returned; ++i) free((void*)c->items[i].filepath);
    if (c->count > c->returned) {
        memmove(c->items, c->items + c->returned, (c->count - c->returned) * sizeof(fnd_vfs_change_info));
    }
    c->count -= c->returned;
    c->returned = 0;
}

static void fnd_vfs__changes_end(fnd_vfs__changes* c, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    c->returned = c->count;
    if (out_count) *out_count = c->count;
    if (out_infos) *out_infos = c->items;
}

static void fnd_vfs__changes_free(fnd_vfs__changes* c) {
    for (uint32_t i = 0; i < c->count; ++i) free((void*)c->items[i].filepath);
    free(c->items);
}

// ===========================
// Per OS primitives, used by the shared API at the bottom

// 1 when sys_path stays inside root_path after resolving links, 0 when it escapes,
// 2 when it exists but with different letter case than rest asks for (Windows only).
static int fnd_vfs__inside(const char* root_path, const char* sys_path, const char* rest);
static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path);
static int  fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr); // empty file: size 0
static void fnd_vfs__os_unmap(const unsigned char* ptr, uint64_t size);

#ifdef FUNDATIO_VIRTUAL_FILESYSTEM_LINUX

// ===========================
// Linux: internal types

#define FND_VFS__WATCH_MASK (IN_CREATE | IN_DELETE | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR)

typedef struct fnd_vfs__watch {
    int                     wd;
    char*                   rel_path;   // relative to mount root, "" for the root, no leading/trailing slash
    struct fnd_vfs__watch*  next;
} fnd_vfs__watch;

typedef struct fnd_vfs__watch_table {
    int                 fd;             // inotify instance of this mount, -1 when not watched
    fnd_vfs__watch**    buckets;        // keyed by wd
    uint32_t            bucket_count;
    uint32_t            count;
} fnd_vfs__watch_table;

struct fnd_vfs_filesystem {
    fnd_vfs__mount*         mounts;
    uint32_t                mount_count;
    fnd_vfs__watch_table*   tables;     // one per mount
    fnd_vfs__changes        changes;
};

// ===========================
// Linux: watch table

static fnd_vfs__watch* fnd_vfs__find_watch(fnd_vfs__watch_table* t, int wd) {
    if (!t->bucket_count) return NULL;
    for (fnd_vfs__watch* n = t->buckets[(uint32_t)wd % t->bucket_count]; n; n = n->next) {
        if (n->wd == wd) return n;
    }
    return NULL;
}

static int fnd_vfs__insert_watch(fnd_vfs__watch_table* t, int wd, const char* rel_path) {
    if (t->count >= t->bucket_count * 2) {
        uint32_t new_count = t->bucket_count ? t->bucket_count * 2 + 1 : 31;
        fnd_vfs__watch** grown = (fnd_vfs__watch**)calloc(new_count, sizeof(fnd_vfs__watch*));
        if (grown) {
            for (uint32_t b = 0; b < t->bucket_count; ++b) {
                fnd_vfs__watch* n = t->buckets[b];
                while (n) {
                    fnd_vfs__watch* next = n->next;
                    uint32_t nb = (uint32_t)n->wd % new_count;
                    n->next = grown[nb];
                    grown[nb] = n;
                    n = next;
                }
            }
            free(t->buckets);
            t->buckets = grown;
            t->bucket_count = new_count;
        } else if (!t->bucket_count) {
            return 0;
        }
    }

    fnd_vfs__watch* node = (fnd_vfs__watch*)malloc(sizeof(fnd_vfs__watch));
    char* rel = fnd_vfs__strdup(rel_path);
    if (!node || !rel) { free(node); free(rel); return 0; }

    uint32_t b = (uint32_t)wd % t->bucket_count;
    node->wd = wd;
    node->rel_path = rel;
    node->next = t->buckets[b];
    t->buckets[b] = node;
    t->count++;
    return 1;
}

static void fnd_vfs__erase_watch(fnd_vfs__watch_table* t, int wd) {
    if (!t->bucket_count) return;
    fnd_vfs__watch** pp = &t->buckets[(uint32_t)wd % t->bucket_count];
    while (*pp) {
        if ((*pp)->wd == wd) {
            fnd_vfs__watch* dead = *pp;
            *pp = dead->next;
            free(dead->rel_path);
            free(dead);
            t->count--;
            return;
        }
        pp = &(*pp)->next;
    }
}

// Stops watching rel_path and everything below it. Used when a directory moves away: inotify follows the
// inode, so its old watches would keep reporting changes from wherever it went, under its old path.
static void fnd_vfs__erase_subtree(fnd_vfs__watch_table* t, const char* rel_path) {
    size_t len = strlen(rel_path);
    for (uint32_t b = 0; b < t->bucket_count; ++b) {
        fnd_vfs__watch** pp = &t->buckets[b];
        while (*pp) {
            fnd_vfs__watch* n = *pp;
            if (strncmp(n->rel_path, rel_path, len) == 0 && (n->rel_path[len] == '\0' || n->rel_path[len] == '/')) {
                inotify_rm_watch(t->fd, n->wd);
                *pp = n->next;
                free(n->rel_path);
                free(n);
                t->count--;
            } else {
                pp = &n->next;
            }
        }
    }
}

// Installs watches on rel_path and every real (non-symlink) directory beneath it.
// With report set, everything found beneath rel_path is reported as created: used for directories that appear
// after setup, so files copied or moved in together with their directory are not missed.
static void fnd_vfs__watch_tree(fnd_vfs_filesystem* fs, uint32_t mount_index, const char* rel_path, int report) {
    fnd_vfs__mount* m = &fs->mounts[mount_index];
    fnd_vfs__watch_table* t = &fs->tables[mount_index];

    void** stack = NULL;
    size_t depth = 0, cap = 0;
    char* first = fnd_vfs__strdup(rel_path);
    if (!first || !fnd_vfs__stack_push(&stack, &depth, &cap, first)) {
        free(first);
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel_path));
        return;
    }

    while (depth) {
        char* rel = (char*)stack[--depth];
        char* sys = fnd_vfs__join(m->system_path, rel);
        int wd = -1;
        if (sys) {
            uint32_t mask = FND_VFS__WATCH_MASK | (rel[0] ? IN_DONT_FOLLOW : 0); // the mount root itself may be a symlink
            wd = inotify_add_watch(t->fd, sys, mask);
        }

        if (wd < 0) {
            // ENOENT/ENOTDIR: vanished or not a directory, nothing to watch. Anything else means a blind spot.
            if (!sys || (errno != ENOENT && errno != ENOTDIR)) {
                fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel));
            }
            free(sys);
            free(rel);
            continue;
        }

        if (fnd_vfs__find_watch(t, wd)) { // same directory reachable twice (bind mount): don't walk it again
            free(sys);
            free(rel);
            continue;
        }

        if (!fnd_vfs__insert_watch(t, wd, rel)) {
            inotify_rm_watch(t->fd, wd);
            fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel));
            free(sys);
            free(rel);
            continue;
        }

        DIR* dir = opendir(sys);
        if (dir) {
            struct dirent* entry;
            while ((entry = readdir(dir)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;

                char* child = fnd_vfs__join(rel, entry->d_name);
                if (!child) continue;

                int is_dir = entry->d_type == DT_DIR;
                if (entry->d_type == DT_UNKNOWN) { // some filesystems don't fill d_type
                    char* child_sys = fnd_vfs__join(sys, entry->d_name);
                    struct stat st;
                    is_dir = child_sys && lstat(child_sys, &st) == 0 && S_ISDIR(st.st_mode);
                    free(child_sys);
                }

                if (report) fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_created, fnd_vfs__join(m->name, child));

                if (is_dir && !fnd_vfs__stack_push(&stack, &depth, &cap, child)) {
                    fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__join(m->name, child));
                    free(child);
                } else if (!is_dir) {
                    free(child);
                }
            }
            closedir(dir);
        }

        free(sys);
        free(rel);
    }
    free(stack);
}

// ===========================
// Linux: filesystem API

fnd_vfs_filesystem* fnd_vfs_create_filesystem(const fnd_vfs_filesystem_create_info* info) {
    fnd_vfs_filesystem* fs = (fnd_vfs_filesystem*)calloc(1, sizeof(fnd_vfs_filesystem));
    if (!fs) return NULL;

    if (!fnd_vfs__init_mounts(info, &fs->mounts, &fs->mount_count)) {
        free(fs);
        return NULL;
    }

    fs->tables = (fnd_vfs__watch_table*)calloc(fs->mount_count ? fs->mount_count : 1, sizeof(fnd_vfs__watch_table));
    if (!fs->tables) {
        fnd_vfs__free_mounts(fs->mounts, fs->mount_count);
        free(fs);
        return NULL;
    }

    for (uint32_t i = 0; i < fs->mount_count; ++i) {
        fs->tables[i].fd = -1;
        if (!fs->mounts[i].watch_changes) continue;

        int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd < 0) { // EMFILE: fs.inotify.max_user_instances reached
            fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__strdup(fs->mounts[i].name));
            continue;
        }
        fs->tables[i].fd = fd;
        fnd_vfs__watch_tree(fs, i, "", 0);
    }

    return fs;
}

void fnd_vfs_free_filesystem(fnd_vfs_filesystem* fs) {
    if (!fs) return;

    for (uint32_t i = 0; i < fs->mount_count; ++i) {
        fnd_vfs__watch_table* t = &fs->tables[i];
        for (uint32_t b = 0; b < t->bucket_count; ++b) {
            fnd_vfs__watch* n = t->buckets[b];
            while (n) {
                fnd_vfs__watch* next = n->next;
                free(n->rel_path);
                free(n);
                n = next;
            }
        }
        free(t->buckets);
        if (t->fd >= 0) close(t->fd); // closing the instance removes all of its watches
    }
    free(fs->tables);

    fnd_vfs__changes_free(&fs->changes);
    fnd_vfs__free_mounts(fs->mounts, fs->mount_count);
    free(fs);
}

static void fnd_vfs__handle_event(fnd_vfs_filesystem* fs, uint32_t mount_index, const struct inotify_event* ev) {
    fnd_vfs__mount* m = &fs->mounts[mount_index];
    fnd_vfs__watch_table* t = &fs->tables[mount_index];

    if (ev->mask & IN_Q_OVERFLOW) {
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__strdup(m->name));
        return;
    }

    fnd_vfs__watch* w = fnd_vfs__find_watch(t, ev->wd);
    if (ev->mask & IN_IGNORED) { // directory deleted, its filesystem unmounted, or watch removed by us
        if (w) fnd_vfs__erase_watch(t, ev->wd);
        return;
    }
    if (!w || ev->len == 0) return; // stale watch, or event about the watched directory itself

    char* rel = fnd_vfs__join(w->rel_path, ev->name); // w may be freed below, don't touch it after this
    if (!rel) return;
    int is_dir = (ev->mask & IN_ISDIR) != 0;

    if (ev->mask & (IN_CREATE | IN_MOVED_TO)) {
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_created, fnd_vfs__join(m->name, rel));
        if (is_dir) fnd_vfs__watch_tree(fs, mount_index, rel, 1);
    } else if (ev->mask & (IN_DELETE | IN_MOVED_FROM)) {
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_removed, fnd_vfs__join(m->name, rel));
        if (is_dir && (ev->mask & IN_MOVED_FROM)) fnd_vfs__erase_subtree(t, rel);
    } else if (ev->mask & IN_CLOSE_WRITE) {
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_modified, fnd_vfs__join(m->name, rel));
    }
    free(rel);
}

void fnd_vfs_filesystem_update(fnd_vfs_filesystem* fs, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    if (!fs) {
        if (out_count) *out_count = 0;
        if (out_infos) *out_infos = NULL;
        return;
    }

    fnd_vfs__changes_begin(&fs->changes);

    uint32_t buf[4096]; // 16 KiB, aligned for struct inotify_event
    for (uint32_t i = 0; i < fs->mount_count; ++i) {
        if (fs->tables[i].fd < 0) continue;
        for (;;) {
            ssize_t len = read(fs->tables[i].fd, buf, sizeof(buf));
            if (len < 0 && errno == EINTR) continue;
            if (len <= 0) break; // EAGAIN: nothing more to read

            ssize_t off = 0;
            while (off < len) {
                const struct inotify_event* ev = (const struct inotify_event*)((const char*)buf + off);
                off += (ssize_t)(sizeof(struct inotify_event) + ev->len);
                fnd_vfs__handle_event(fs, i, ev);
            }
        }
    }

    fnd_vfs__changes_end(&fs->changes, out_count, out_infos);
}

// ===========================
// Linux: primitives

static int fnd_vfs__has_prefix(const char* path, const char* root) {
    size_t n = strlen(root);
    if (n == 1 && root[0] == '/') return 1;
    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static int fnd_vfs__inside(const char* root_path, const char* sys_path, const char* rest) {
    (void)rest; // letter case needs no check, Linux filesystems are case sensitive
    char* root = realpath(root_path, NULL);
    if (!root) return 1; // mount root missing: nothing below it exists, so nothing can lead outside

    char* cur = fnd_vfs__strdup(sys_path);
    int inside = 0;
    while (cur) {
        char* real = realpath(cur, NULL);
        if (real) {
            inside = fnd_vfs__has_prefix(real, root);
            free(real);
            break;
        }
        if (errno != ENOENT && errno != ENOTDIR) break; // ELOOP, EACCES, ...: cannot prove it stays inside

        struct stat st;
        if (lstat(cur, &st) == 0) break; // exists but does not resolve: dangling symlink, may point anywhere

        char* slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0'; // not there yet: check the parent it would be created in
    }
    free(cur);
    free(root);
    return inside;
}

static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path) {
    struct stat st;
    if (stat(sys_path, &st) != 0) {
        return (errno == ENOENT || errno == ENOTDIR) ? fnd_vfs_status_not_existent : fnd_vfs_status_bad_filepath;
    }
    return S_ISDIR(st.st_mode) ? fnd_vfs_status_directory : fnd_vfs_status_okay;
}

static int fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr) {
    int fd = open(sys_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK); // O_NONBLOCK: don't hang opening a FIFO
    if (fd < 0) return 0;

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return 0; }
    if (st.st_size == 0) {
        close(fd);
        *out_size = 0;
        *out_ptr = NULL;
        return 1;
    }
#if SIZE_MAX < UINT64_MAX
    if ((uint64_t)st.st_size > (uint64_t)SIZE_MAX) { close(fd); return 0; } // doesn't fit 32-bit address space
#endif

    void* mapped = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd); // the mapping keeps its own reference to the file
    if (mapped == MAP_FAILED) return 0;

    *out_size = (uint64_t)st.st_size;
    *out_ptr = (const unsigned char*)mapped;
    return 1;
}

static void fnd_vfs__os_unmap(const unsigned char* ptr, uint64_t size) {
    munmap((void*)ptr, (size_t)size);
}

#endif // FUNDATIO_VIRTUAL_FILESYSTEM_LINUX

#ifdef FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS

// ===========================
// Windows: internal types

#define FND_VFS__MAX_QUEUED 65536 // changes held for update() before reporting overflow

typedef struct fnd_vfs__queued {
    fnd_vfs_change          change;
    char*                   filepath;
    struct fnd_vfs__queued* next;
} fnd_vfs__queued;

typedef struct fnd_vfs__watcher {
    struct fnd_vfs_filesystem*  fs;
    uint32_t                    mount_index;
    wchar_t*                    root;       // "\\?\" long-name path of the mount root
    size_t                      root_len;
    HANDLE                      dir_handle;
    HANDLE                      stop_event;
    HANDLE                      ready_event;
    HANDLE                      thread;
    int                         overflowed; // guarded by fs->queue_lock
} fnd_vfs__watcher;

struct fnd_vfs_filesystem {
    fnd_vfs__mount*     mounts;
    uint32_t            mount_count;

    fnd_vfs__watcher*   watchers;
    uint32_t            watcher_count;

    CRITICAL_SECTION    queue_lock;     // guards queue_* and watcher overflowed flags, shared with watcher threads
    fnd_vfs__queued*    queue_head;
    fnd_vfs__queued*    queue_tail;
    uint32_t            queue_len;

    fnd_vfs__changes    changes;
};

// ===========================
// Windows: wide strings and paths

static wchar_t* fnd_vfs__widen(const char* s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t* w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (w) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n);
    return w;
}

static char* fnd_vfs__narrow(const wchar_t* w, size_t len) {
    int n = len ? WideCharToMultiByte(CP_UTF8, 0, w, (int)len, NULL, 0, NULL, NULL) : 0;
    if (len && n <= 0) return NULL;
    char* s = (char*)malloc((size_t)n + 1);
    if (!s) return NULL;
    if (n) WideCharToMultiByte(CP_UTF8, 0, w, (int)len, s, n, NULL, NULL);
    s[n] = '\0';
    return s;
}

// a + '\' + b (no separator added after a trailing '\', e.g. a drive root)
static wchar_t* fnd_vfs__wjoin(const wchar_t* a, size_t al, const wchar_t* b, size_t bl) {
    size_t sep = (al && a[al - 1] != L'\\') ? 1 : 0;
    wchar_t* r = (wchar_t*)malloc((al + sep + bl + 1) * sizeof(wchar_t));
    if (!r) return NULL;
    memcpy(r, a, al * sizeof(wchar_t));
    if (sep) r[al] = L'\\';
    memcpy(r + al + sep, b, bl * sizeof(wchar_t));
    r[al + sep + bl] = L'\0';
    return r;
}

// UTF-8 system path -> absolute "\\?\" wide path, which lifts the MAX_PATH limit.
static wchar_t* fnd_vfs__win_path(const char* utf8) {
    wchar_t* w = fnd_vfs__widen(utf8);
    if (!w) return NULL;
    for (wchar_t* p = w; *p; ++p) if (*p == L'/') *p = L'\\';
    if (wcsncmp(w, L"\\\\?\\", 4) == 0) return w;

    DWORD n = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t* full = n ? (wchar_t*)malloc(n * sizeof(wchar_t)) : NULL;
    DWORD got = full ? GetFullPathNameW(w, n, full, NULL) : 0;
    free(w);
    if (!got || got >= n) { free(full); return NULL; }

    int unc = full[0] == L'\\' && full[1] == L'\\';
    const wchar_t* prefix = unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
    const wchar_t* tail = unc ? full + 2 : full;
    size_t pl = wcslen(prefix), tl = wcslen(tail);
    wchar_t* r = (wchar_t*)malloc((pl + tl + 1) * sizeof(wchar_t));
    if (r) {
        memcpy(r, prefix, pl * sizeof(wchar_t));
        memcpy(r + pl, tail, (tl + 1) * sizeof(wchar_t));
    }
    free(full);
    return r;
}

// Path with all links and junctions resolved, NULL (and *out_err set) when it can't be opened.
static wchar_t* fnd_vfs__final_path(const wchar_t* path, DWORD* out_err) {
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) { *out_err = GetLastError(); return NULL; }

    DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, flags);
    wchar_t* r = n ? (wchar_t*)malloc((n + 1) * sizeof(wchar_t)) : NULL;
    if (r && GetFinalPathNameByHandleW(h, r, n + 1, flags) == 0) { free(r); r = NULL; }
    *out_err = r ? 0 : ERROR_GEN_FAILURE;
    CloseHandle(h);
    return r;
}

static int fnd_vfs__has_prefix_w(const wchar_t* path, const wchar_t* root, size_t root_len) {
    if (wcslen(path) < root_len) return 0;
    if (CompareStringOrdinal(path, (int)root_len, root, (int)root_len, TRUE) != CSTR_EQUAL) return 0;
    return path[root_len] == L'\0' || path[root_len] == L'\\' || (root_len && root[root_len - 1] == L'\\');
}

// Windows filesystems ignore case, Linux ones don't. Treat "assets/A.png" as missing when the file is "a.png"
// on both, so code that works on one OS keeps working on the other.
static int fnd_vfs__case_matches(const wchar_t* real, size_t root_len, const char* rest) {
    const wchar_t* tail = real + root_len;
    if (*tail == L'\\') tail++;
    wchar_t* want = fnd_vfs__widen(rest);
    if (!want) return 1;
    for (wchar_t* p = want; *p; ++p) if (*p == L'/') *p = L'\\';

    int ok = 1;
    size_t tl = wcslen(tail), wl = wcslen(want);
    if (tl && tl == wl && CompareStringOrdinal(tail, (int)tl, want, (int)wl, TRUE) == CSTR_EQUAL) {
        ok = wcscmp(tail, want) == 0;
    }
    free(want);
    return ok;
}

// ===========================
// Windows: primitives

static int fnd_vfs__inside(const char* root_path, const char* sys_path, const char* rest) {
    DWORD err = 0;
    wchar_t* root_w = fnd_vfs__win_path(root_path);
    wchar_t* root = root_w ? fnd_vfs__final_path(root_w, &err) : NULL;
    free(root_w);
    if (!root) return 1; // mount root missing: nothing below it exists, so nothing can lead outside
    size_t root_len = wcslen(root);

    wchar_t* cur = fnd_vfs__win_path(sys_path);
    int result = 0, first = 1;
    while (cur) {
        wchar_t* real = fnd_vfs__final_path(cur, &err);
        if (real) {
            result = fnd_vfs__has_prefix_w(real, root, root_len);
            if (result && first && !fnd_vfs__case_matches(real, root_len, rest)) result = 2;
            free(real);
            break;
        }
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) break; // cannot prove it stays inside
        if (GetFileAttributesW(cur) != INVALID_FILE_ATTRIBUTES) break;      // exists but does not resolve: dangling link

        wchar_t* slash = wcsrchr(cur, L'\\');
        if (!slash || slash - cur <= 6) break; // keep the "\\?\X:" part
        *slash = L'\0'; // not there yet: check the parent it would be created in
        first = 0;
    }
    free(cur);
    free(root);
    return result;
}

static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path) {
    wchar_t* w = fnd_vfs__win_path(sys_path);
    if (!w) return fnd_vfs_status_bad_filepath;
    DWORD attrs = GetFileAttributesW(w);
    DWORD err = GetLastError();
    free(w);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? fnd_vfs_status_not_existent : fnd_vfs_status_bad_filepath;
    }
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? fnd_vfs_status_directory : fnd_vfs_status_okay;
}

static int fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr) {
    wchar_t* w = fnd_vfs__win_path(sys_path);
    if (!w) return 0;
    // Share everything, so editors can still save over the file while it's mapped
    HANDLE file = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (file == INVALID_HANDLE_VALUE) return 0;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size)) { CloseHandle(file); return 0; }
    if (size.QuadPart == 0) {
        CloseHandle(file);
        *out_size = 0;
        *out_ptr = NULL;
        return 1;
    }
#if SIZE_MAX < UINT64_MAX
    if ((uint64_t)size.QuadPart > (uint64_t)SIZE_MAX) { CloseHandle(file); return 0; } // doesn't fit 32-bit address space
#endif

    HANDLE mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(file); // the mapping keeps its own reference to the file
    if (!mapping) return 0;

    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(mapping); // the view keeps its own reference to the mapping
    if (!view) return 0;

    *out_size = (uint64_t)size.QuadPart;
    *out_ptr = (const unsigned char*)view;
    return 1;
}

static void fnd_vfs__os_unmap(const unsigned char* ptr, uint64_t size) {
    (void)size;
    UnmapViewOfFile((LPCVOID)ptr);
}

// ===========================
// Windows: watcher threads

// Takes ownership of path. NULL (out of memory) or a full queue marks the mount as overflowed instead.
static void fnd_vfs__enqueue(fnd_vfs__watcher* w, fnd_vfs_change change, char* path) {
    fnd_vfs_filesystem* fs = w->fs;
    fnd_vfs__queued* node = path ? (fnd_vfs__queued*)malloc(sizeof(fnd_vfs__queued)) : NULL;

    EnterCriticalSection(&fs->queue_lock);
    if (!node || fs->queue_len >= FND_VFS__MAX_QUEUED) {
        w->overflowed = 1;
        free(node);
        free(path);
    } else {
        node->change = change;
        node->filepath = path;
        node->next = NULL;
        if (fs->queue_tail) fs->queue_tail->next = node;
        else                fs->queue_head = node;
        fs->queue_tail = node;
        fs->queue_len++;
    }
    LeaveCriticalSection(&fs->queue_lock);
}

// "\\?\C:\game\assets\a\b.png" -> "assets/a/b.png"
static char* fnd_vfs__virtual_from_full(fnd_vfs__watcher* w, const wchar_t* full) {
    const wchar_t* rel = full + w->root_len;
    if (*rel == L'\\') rel++;
    char* r = fnd_vfs__narrow(rel, wcslen(rel));
    if (!r) return NULL;
    for (char* p = r; *p; ++p) if (*p == '\\') *p = '/';
    char* v = fnd_vfs__join(w->fs->mounts[w->mount_index].name, r);
    free(r);
    return v;
}

// ReadDirectoryChangesW may report 8.3 short names ("LONGFI~1.PNG"); swap in the long name when it can be found.
static void fnd_vfs__use_long_name(fnd_vfs__watcher* w, wchar_t** full) {
    DWORD n = GetLongPathNameW(*full, NULL, 0);
    if (!n) return;
    wchar_t* lp = (wchar_t*)malloc(n * sizeof(wchar_t));
    if (!lp) return;
    DWORD got = GetLongPathNameW(*full, lp, n);
    if (got && got < n && fnd_vfs__has_prefix_w(lp, w->root, w->root_len)) {
        free(*full);
        *full = lp;
    } else {
        free(lp);
    }
}

// A directory that appears with content (copied or moved in) only reports itself; report everything inside too.
static void fnd_vfs__report_tree(fnd_vfs__watcher* w, const wchar_t* dir) {
    void** stack = NULL;
    size_t depth = 0, cap = 0;
    wchar_t* first = fnd_vfs__wjoin(dir, wcslen(dir), L"", 0);
    if (!first || !fnd_vfs__stack_push(&stack, &depth, &cap, first)) {
        free(first);
        fnd_vfs__enqueue(w, fnd_vfs_change_overflow, fnd_vfs__virtual_from_full(w, dir));
        return;
    }

    while (depth) {
        wchar_t* cur = (wchar_t*)stack[--depth];
        size_t cur_len = wcslen(cur);
        wchar_t* pattern = fnd_vfs__wjoin(cur, cur_len, L"*", 1);
        WIN32_FIND_DATAW fd;
        HANDLE h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
        free(pattern);

        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                wchar_t* child = fnd_vfs__wjoin(cur, cur_len, fd.cFileName, wcslen(fd.cFileName));
                if (!child) continue;

                fnd_vfs__enqueue(w, fnd_vfs_change_created, fnd_vfs__virtual_from_full(w, child));

                int descend = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
                if (descend && fnd_vfs__stack_push(&stack, &depth, &cap, child)) continue;
                if (descend) fnd_vfs__enqueue(w, fnd_vfs_change_overflow, fnd_vfs__virtual_from_full(w, child));
                free(child);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        free(cur);
    }
    free(stack);
}

static void fnd_vfs__report(fnd_vfs__watcher* w, DWORD action, const WCHAR* name, size_t name_len) {
    fnd_vfs_change change;
    switch (action) {
        case FILE_ACTION_ADDED:
        case FILE_ACTION_RENAMED_NEW_NAME:  change = fnd_vfs_change_created;  break;
        case FILE_ACTION_REMOVED:
        case FILE_ACTION_RENAMED_OLD_NAME:  change = fnd_vfs_change_removed;  break;
        case FILE_ACTION_MODIFIED:          change = fnd_vfs_change_modified; break;
        default: return;
    }

    // FileName is relative to the watched (mount) root, subdirectories included, because bWatchSubtree is TRUE.
    wchar_t* full = fnd_vfs__wjoin(w->root, w->root_len, name, name_len);
    if (!full) {
        fnd_vfs__enqueue(w, fnd_vfs_change_overflow, fnd_vfs__strdup(w->fs->mounts[w->mount_index].name));
        return;
    }

    DWORD attrs = INVALID_FILE_ATTRIBUTES;
    if (change != fnd_vfs_change_removed) {
        for (size_t i = 0; i < name_len; ++i) {
            if (name[i] == L'~') { fnd_vfs__use_long_name(w, &full); break; }
        }
        attrs = GetFileAttributesW(full);
        if (change == fnd_vfs_change_modified && attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            free(full); // a directory's timestamp changed because its content did, the files report themselves
            return;
        }
    }

    fnd_vfs__enqueue(w, change, fnd_vfs__virtual_from_full(w, full));

    if (change == fnd_vfs_change_created && attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        fnd_vfs__report_tree(w, full);
    }
    free(full);
}

static DWORD WINAPI fnd_vfs__watch_thread(LPVOID param) {
    fnd_vfs__watcher* w = (fnd_vfs__watcher*)param;
    const char* mount_name = w->fs->mounts[w->mount_index].name;

    DWORD buffer[16 * 1024]; // 64 KiB (the limit for network shares), DWORD aligned as ReadDirectoryChangesW requires

    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) {
        SetEvent(w->ready_event);
        return 0;
    }

    for (;;) {
        ResetEvent(ov.hEvent);
        BOOL ok = ReadDirectoryChangesW(
            w->dir_handle, buffer, sizeof(buffer), TRUE, // TRUE = watch subtree recursively
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE,
            NULL, &ov, NULL);
        SetEvent(w->ready_event); // from here on changes are recorded, so create() may return
        if (!ok && GetLastError() != ERROR_IO_PENDING) break;

        HANDLE wait_handles[2];
        wait_handles[0] = ov.hEvent;
        wait_handles[1] = w->stop_event;
        DWORD wait_result = WaitForMultipleObjects(2, wait_handles, FALSE, INFINITE);

        DWORD transferred = 0;
        if (wait_result != WAIT_OBJECT_0) {
            CancelIoEx(w->dir_handle, &ov);
            GetOverlappedResult(w->dir_handle, &ov, &transferred, TRUE); // the kernel owns buffer and ov until the cancelled read completes
            break;
        }

        if (!GetOverlappedResult(w->dir_handle, &ov, &transferred, FALSE)) {
            if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) {
                fnd_vfs__enqueue(w, fnd_vfs_change_overflow, fnd_vfs__strdup(mount_name));
                continue;
            }
            break; // directory gone or unusable: stop watching this mount
        }
        if (transferred == 0) { // more changes than the buffer holds: they were dropped
            fnd_vfs__enqueue(w, fnd_vfs_change_overflow, fnd_vfs__strdup(mount_name));
            continue;
        }

        BYTE* p = (BYTE*)buffer;
        for (;;) {
            FILE_NOTIFY_INFORMATION* info = (FILE_NOTIFY_INFORMATION*)p;
            fnd_vfs__report(w, info->Action, info->FileName, info->FileNameLength / sizeof(WCHAR));
            if (info->NextEntryOffset == 0) break;
            p += info->NextEntryOffset;
        }
    }

    CloseHandle(ov.hEvent);
    return 0;
}

static int fnd_vfs__start_watcher(fnd_vfs__watcher* w) {
    fnd_vfs__mount* m = &w->fs->mounts[w->mount_index];

    wchar_t* root = fnd_vfs__win_path(m->system_path);
    if (!root) return 0;
    DWORD n = GetLongPathNameW(root, NULL, 0); // event names come back long, so the root must be long too
    if (n) {
        wchar_t* lp = (wchar_t*)malloc(n * sizeof(wchar_t));
        DWORD got = lp ? GetLongPathNameW(root, lp, n) : 0;
        if (got && got < n) { free(root); root = lp; }
        else                { free(lp); }
    }
    w->root = root;
    w->root_len = wcslen(root);

    w->dir_handle = CreateFileW(root, FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (w->dir_handle == INVALID_HANDLE_VALUE) { w->dir_handle = NULL; return 0; }

    w->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    w->ready_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!w->stop_event || !w->ready_event) return 0;

    w->thread = CreateThread(NULL, 0, fnd_vfs__watch_thread, w, 0, NULL);
    if (!w->thread) return 0;

    WaitForSingleObject(w->ready_event, INFINITE);
    return 1;
}

static void fnd_vfs__stop_watcher(fnd_vfs__watcher* w) {
    if (w->thread) {
        SetEvent(w->stop_event);
        WaitForSingleObject(w->thread, INFINITE);
        CloseHandle(w->thread);
    }
    if (w->stop_event) CloseHandle(w->stop_event);
    if (w->ready_event) CloseHandle(w->ready_event);
    if (w->dir_handle) CloseHandle(w->dir_handle);
    free(w->root);
    memset(w, 0, sizeof(*w));
}

// ===========================
// Windows: filesystem API

fnd_vfs_filesystem* fnd_vfs_create_filesystem(const fnd_vfs_filesystem_create_info* info) {
    fnd_vfs_filesystem* fs = (fnd_vfs_filesystem*)calloc(1, sizeof(fnd_vfs_filesystem));
    if (!fs) return NULL;

    if (!fnd_vfs__init_mounts(info, &fs->mounts, &fs->mount_count)) {
        free(fs);
        return NULL;
    }

    fs->watchers = (fnd_vfs__watcher*)calloc(fs->mount_count ? fs->mount_count : 1, sizeof(fnd_vfs__watcher));
    if (!fs->watchers) {
        fnd_vfs__free_mounts(fs->mounts, fs->mount_count);
        free(fs);
        return NULL;
    }

    InitializeCriticalSection(&fs->queue_lock);

    for (uint32_t i = 0; i < fs->mount_count; ++i) {
        if (!fs->mounts[i].watch_changes) continue;

        fnd_vfs__watcher* w = &fs->watchers[fs->watcher_count];
        w->fs = fs;
        w->mount_index = i;
        if (fnd_vfs__start_watcher(w)) fs->watcher_count++;
        else                           fnd_vfs__stop_watcher(w); // skip mounts that can't be watched
    }

    return fs;
}

void fnd_vfs_free_filesystem(fnd_vfs_filesystem* fs) {
    if (!fs) return;

    for (uint32_t i = 0; i < fs->watcher_count; ++i) fnd_vfs__stop_watcher(&fs->watchers[i]);
    free(fs->watchers);

    fnd_vfs__queued* n = fs->queue_head;
    while (n) {
        fnd_vfs__queued* next = n->next;
        free(n->filepath);
        free(n);
        n = next;
    }

    DeleteCriticalSection(&fs->queue_lock);
    fnd_vfs__changes_free(&fs->changes);
    fnd_vfs__free_mounts(fs->mounts, fs->mount_count);
    free(fs);
}

void fnd_vfs_filesystem_update(fnd_vfs_filesystem* fs, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    if (!fs) {
        if (out_count) *out_count = 0;
        if (out_infos) *out_infos = NULL;
        return;
    }

    fnd_vfs__changes_begin(&fs->changes);

    EnterCriticalSection(&fs->queue_lock);
    fnd_vfs__queued* n = fs->queue_head;
    fs->queue_head = fs->queue_tail = NULL;
    fs->queue_len = 0;
    for (uint32_t i = 0; i < fs->watcher_count; ++i) {
        fnd_vfs__watcher* w = &fs->watchers[i];
        if (!w->overflowed) continue;
        w->overflowed = 0;
        fnd_vfs__changes_push_owned(&fs->changes, fnd_vfs_change_overflow, fnd_vfs__strdup(fs->mounts[w->mount_index].name));
    }
    LeaveCriticalSection(&fs->queue_lock);

    while (n) {
        fnd_vfs__queued* next = n->next;
        fnd_vfs__changes_push_owned(&fs->changes, n->change, n->filepath); // ownership transferred
        free(n);
        n = next;
    }

    fnd_vfs__changes_end(&fs->changes, out_count, out_infos);
}

#endif // FUNDATIO_VIRTUAL_FILESYSTEM_WINDOWS

// ===========================
// Shared: path API

// Resolves a virtual path to a heap allocated system path, or says why it can't be used.
static fnd_vfs_status fnd_vfs__resolve(fnd_vfs_filesystem* fs, const char* filepath, char** out_sys) {
    *out_sys = NULL;
    if (!fs) return fnd_vfs_status_bad_filepath;

    const char* rest;
    fnd_vfs__mount* m = fnd_vfs__find_mount(fs->mounts, fs->mount_count, filepath, &rest);
    if (!m) return fnd_vfs_status_bad_filepath;

    fnd_vfs_status status = fnd_vfs__validate_rest(rest);
    if (status != fnd_vfs_status_okay) return status;

    char* sys = fnd_vfs__join(m->system_path, rest);
    if (!sys) return fnd_vfs_status_bad_filepath;

    int inside = fnd_vfs__inside(m->system_path, sys, rest);
    if (inside != 1) {
        free(sys);
        return inside == 0 ? fnd_vfs_status_not_accessible : fnd_vfs_status_not_existent;
    }

    *out_sys = sys;
    return fnd_vfs_status_okay;
}

fnd_vfs_status fnd_vfs_filesystem_check(fnd_vfs_filesystem* fs, const char* filepath) {
    char* sys;
    fnd_vfs_status status = fnd_vfs__resolve(fs, filepath, &sys);
    if (status != fnd_vfs_status_okay) return status;
    status = fnd_vfs__os_stat(sys);
    free(sys);
    return status;
}

int fnd_vfs_filesystem_system(fnd_vfs_filesystem* fs, const char* filepath, size_t system_path_buffer_bytes, char* system_path_buffer) {
    if (!system_path_buffer || !system_path_buffer_bytes) return 0;

    char* sys;
    if (fnd_vfs__resolve(fs, filepath, &sys) != fnd_vfs_status_okay) return 0;

    size_t len = strlen(sys);
    int fits = len < system_path_buffer_bytes;
    if (fits) memcpy(system_path_buffer, sys, len + 1);
    free(sys);
    return fits;
}

// ===========================
// Shared: file map registry

typedef struct fnd_vfs__mapping {
    const unsigned char*        ptr;
    uint64_t                    size;
    struct fnd_vfs__mapping*    next;
} fnd_vfs__mapping;

struct fnd_vfs_file_mmap_registry {
    fnd_vfs__mapping**  buckets;
    size_t              bucket_count;
    size_t              count;
};

static const unsigned char fnd_vfs__empty_file[1] = { 0 }; // handed out for empty files, never really mapped

static size_t fnd_vfs__hash_ptr(const void* p, size_t bucket_count) {
    uintptr_t v = (uintptr_t)p;
    v = (v >> 4) ^ (v >> 12) ^ (v >> 20); // mapped views are page aligned; spread the low bits out
    return (size_t)(v % bucket_count);
}

fnd_vfs_file_mmap_registry* fnd_vfs_create_file_mmap_registry(void) {
    fnd_vfs_file_mmap_registry* reg = (fnd_vfs_file_mmap_registry*)calloc(1, sizeof(fnd_vfs_file_mmap_registry));
    if (!reg) return NULL;
    reg->bucket_count = 61;
    reg->buckets = (fnd_vfs__mapping**)calloc(reg->bucket_count, sizeof(fnd_vfs__mapping*));
    if (!reg->buckets) { free(reg); return NULL; }
    return reg;
}

void fnd_vfs_free_file_mmap_registry(fnd_vfs_file_mmap_registry* reg) {
    if (!reg) return;

    for (size_t i = 0; i < reg->bucket_count; ++i) {
        fnd_vfs__mapping* n = reg->buckets[i];
        while (n) {
            fnd_vfs__mapping* next = n->next;
            fnd_vfs__os_unmap(n->ptr, n->size);
            free(n);
            n = next;
        }
    }

    free(reg->buckets);
    free(reg);
}

int fnd_vfs_file_mmap_registry_map(fnd_vfs_file_mmap_registry* reg, const char* system_filepath, uint64_t* out_bytes, const unsigned char** out_mapped) {
    if (!reg || !system_filepath || !out_bytes || !out_mapped) return 0;

    uint64_t size;
    const unsigned char* ptr;
    if (!fnd_vfs__os_map(system_filepath, &size, &ptr)) return 0;

    if (size == 0) {
        *out_bytes = 0;
        *out_mapped = fnd_vfs__empty_file;
        return 1;
    }

    if (reg->count >= reg->bucket_count * 2) { // keep chains short when many files are mapped
        size_t new_count = reg->bucket_count * 2 + 1;
        fnd_vfs__mapping** grown = (fnd_vfs__mapping**)calloc(new_count, sizeof(fnd_vfs__mapping*));
        if (grown) {
            for (size_t i = 0; i < reg->bucket_count; ++i) {
                fnd_vfs__mapping* n = reg->buckets[i];
                while (n) {
                    fnd_vfs__mapping* next = n->next;
                    size_t b = fnd_vfs__hash_ptr(n->ptr, new_count);
                    n->next = grown[b];
                    grown[b] = n;
                    n = next;
                }
            }
            free(reg->buckets);
            reg->buckets = grown;
            reg->bucket_count = new_count;
        }
    }

    fnd_vfs__mapping* node = (fnd_vfs__mapping*)malloc(sizeof(fnd_vfs__mapping));
    if (!node) {
        fnd_vfs__os_unmap(ptr, size);
        return 0;
    }
    node->ptr = ptr;
    node->size = size;

    size_t bucket = fnd_vfs__hash_ptr(ptr, reg->bucket_count);
    node->next = reg->buckets[bucket];
    reg->buckets[bucket] = node;
    reg->count++;

    *out_bytes = size;
    *out_mapped = ptr;
    return 1;
}

void fnd_vfs_file_mmap_registry_unmap(fnd_vfs_file_mmap_registry* reg, const void* mapped) {
    if (!reg || !mapped || mapped == (const void*)fnd_vfs__empty_file) return;

    size_t bucket = fnd_vfs__hash_ptr(mapped, reg->bucket_count);
    fnd_vfs__mapping** pp = &reg->buckets[bucket];

    while (*pp) {
        if ((const void*)(*pp)->ptr == mapped) {
            fnd_vfs__mapping* dead = *pp;
            *pp = dead->next;
            fnd_vfs__os_unmap(dead->ptr, dead->size);
            free(dead);
            reg->count--;
            return;
        }
        pp = &(*pp)->next;
    }
}

#endif // FUNDATIO_VIRTUAL_FILESYSTEM_IMPL