/*
----------------------------------------------------------------
Contents:
This file implements virtual filesystem, allowing application to manage files in flexible and portable way.
Also provides portable cross platform mmap wrapper.

----------------------------------------------------------------
Code info:
- fnd_vfs prefix (internal symbols use fnd_vfs__)
- FUNDATIO_FILESYSTEM_IMPL macro to build
- Target OS is detected: Linux (__linux__) or Windows (_WIN32)
- Linux: needs POSIX 2008 (_POSIX_C_SOURCE >= 200809L or _DEFAULT_SOURCE) before the first libc header.
  Included first in the implementation file, this header defines _DEFAULT_SOURCE itself.
- Not thread safe: use each filesystem and each mmap registry from one thread at a time.

----------------------------------------------------------------
Usage:
- Create virtual filesystem with fnd_vfs_create_filesystem. Provide info mappings, virtual mounting slot to system path.
- Check what a virtual path names via fnd_vfs_filesystem_check
- Translate filesystem paths to system path via fnd_vfs_filesystem_system, do file operations with standard stdio
- Poll file changes with fnd_vfs_filesystem_update

----------------------------------------------------------------
Virtual Paths:
- Shall use right slashes '/' to mark a directory
- Shall include file extensions
- Shall begin with mount slot
- Example valid path: "assets/fruit_textures/apple/red_apple.png"
- Are UTF-8 and case sensitive on every OS (on Windows, an existing file addressed with the wrong case is not_existent)
- So that a path valid on one OS is valid on all, these are rejected as fnd_vfs_status_err_bad_filepath:
    - malformed UTF-8
    - empty components ("a//b", leading or trailing '/')
    - characters \ : * ? " < > | and control characters
    - components ending with '.' or ' ' (this includes ".")
    - Windows device names (CON, PRN, AUX, NUL, COM0-9, LPT0-9, CONIN$, CONOUT$), with or without extension
- ".." components are rejected as fnd_vfs_status_err_not_accessible
- Windows: translated system paths are UTF-8. Open them with wide APIs (e.g. _wfopen after
  MultiByteToWideChar(CP_UTF8, ...)) or build with a UTF-8 activeCodePage manifest; plain fopen uses the ANSI code page.

----------------------------------------------------------------
Sandboxing:
- Paths that resolve outside their mount (through symlinks, junctions or dangling links) are err_not_accessible,
  and fnd_vfs_filesystem_system refuses to translate them. So are devices, FIFOs and sockets. Paths that do not exist yet are checked through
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
- overflow: changes were lost (event queue overflowed, the OS watch limit was hit, on Linux see
  fs.inotify.max_user_watches, or memory ran out). filepath names the mount or directory to rescan.
  Changes are never lost silently.
- Renames are reported as removed (old path) + created (new path).
- Within one update, an event identical to the previous event for the same path is merged.
- Watching starts when fnd_vfs_create_filesystem returns. A watched mount root that does not exist then,
  or that is later deleted or moved, is not watched; on Linux a root moved away is reported as overflow of the mount.

----------------------------------------------------------------
File maps:
- An empty file maps successfully with *out_bytes == 0. Do not read the pointer, but do unmap it.
- Only regular files map; anything else is err_invalid_argument, or err_platform where the OS refuses to open it.
- Do not let a file be truncated or rewritten in place while it is mapped:
    - Linux: reading pages past the new end raises SIGBUS.
    - Windows: the writer's truncation fails while the view exists.
  For hot reload, unmap before reloading, or copy out what you need.

----------------------------------------------------------------
Failure:
- Fallible functions return fnd_vfs_status, out-params are cleared first so failure leaves them NULL / 0 / ""
- Object handles are trusted, parameters are checked

----------------------------------------------------------------
Dependencies:
- Linux: none beyond libc (inotify, mmap, dirent are all libc/syscall wrappers, no extra -l needed)
- Windows: kernel32 (linked by default), Windows Vista or newer (_WIN32_WINNT >= 0x0600)
*/

#if defined(FUNDATIO_FILESYSTEM_IMPL) && defined(__linux__)
    #if !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
        #define _DEFAULT_SOURCE // must come before the first libc header, see "Code info"
    #endif
#endif

#ifndef FUNDATIO_FILESYSTEM_H
#define FUNDATIO_FILESYSTEM_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

// ===========================
// Header Dependency

#include <stdint.h>
#include <stddef.h>

// ===========================
// Typedefs

typedef enum fnd_vfs_status {
    fnd_vfs_status_ok = 0,

    // Caller
    fnd_vfs_status_err_invalid_argument,    // parameter breaks the documented contract
    fnd_vfs_status_err_bad_filepath,        // virtual path breaks the path rules or names no mount
    fnd_vfs_status_err_not_accessible,      // path leads outside its mount or names a device; shall not be used

    // Resources
    fnd_vfs_status_err_out_of_host_memory,

    // Runtime
    fnd_vfs_status_err_not_existent,        // mapped file does not exist
    fnd_vfs_status_err_platform,            // OS refused (permissions, I/O error, limits)
} fnd_vfs_status;

typedef enum fnd_vfs_entry {
    fnd_vfs_entry_none,                     // nothing exists at the path
    fnd_vfs_entry_file,                     // regular file
    fnd_vfs_entry_directory,
} fnd_vfs_entry;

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

// err_invalid_argument on bad or duplicate mount names
fnd_vfs_status fnd_vfs_create_filesystem(fnd_vfs_filesystem** filesystem, const fnd_vfs_filesystem_create_info* info);
void fnd_vfs_free_filesystem(fnd_vfs_filesystem*);

// What filepath names; a missing path is ok with fnd_vfs_entry_none
fnd_vfs_status fnd_vfs_filesystem_check(fnd_vfs_filesystem*, const char* filepath, fnd_vfs_entry* out_entry);

// Translates virtual to system path; buffer must hold it with terminating zero, else err_invalid_argument
fnd_vfs_status fnd_vfs_filesystem_system(fnd_vfs_filesystem*, const char* filepath, size_t buffer_bytes, char* out_buffer);

// Polls changes on watched mounts, out_infos are filesystem owned, valid till next update
fnd_vfs_status fnd_vfs_filesystem_update(fnd_vfs_filesystem*, uint32_t* out_count, const fnd_vfs_change_info** out_infos);

// ===========================
// File Map

typedef struct fnd_vfs_file_mmap_registry fnd_vfs_file_mmap_registry;
fnd_vfs_status fnd_vfs_create_file_mmap_registry(fnd_vfs_file_mmap_registry** registry);
void fnd_vfs_free_file_mmap_registry(fnd_vfs_file_mmap_registry*);   // unmaps every mapped file

// Maps regular file read-only for zero-copy reads, valid until unmapped
fnd_vfs_status fnd_vfs_file_mmap_registry_map(
    fnd_vfs_file_mmap_registry*, const char* system_filepath, uint64_t* out_bytes, const unsigned char** out_mapped
);

// Unmaps out_mapped of fnd_vfs_file_mmap_registry_map, null-able
void fnd_vfs_file_mmap_registry_unmap(fnd_vfs_file_mmap_registry*, const void* mapped);

#endif // FUNDATIO_FILESYSTEM_H

#if defined(FUNDATIO_FILESYSTEM_IMPL) && !defined(FUNDATIO_FILESYSTEM_IMPL_INCLUDED)
#define FUNDATIO_FILESYSTEM_IMPL_INCLUDED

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

#if defined(__linux__)
    #define FND_VFS__LINUX
#elif defined(_WIN32)
    #define FND_VFS__WINDOWS
#else
    #error "fnd_vfs: only Linux and Windows are supported"
#endif

#ifdef FND_VFS__LINUX
    #include <unistd.h>
    #include <fcntl.h>
    #include <errno.h>
    #include <sys/inotify.h>
    #include <sys/stat.h>
    #include <sys/mman.h>
    #include <dirent.h>

    // POSIX 2008 declares realpath only with XSI or default features; same signature, so any feature set compiles
    extern char* realpath(const char* restrict path, char* restrict resolved);
#endif

#ifdef FND_VFS__WINDOWS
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

// "a/b", skipping the separator when either side is empty or a already ends with one ("/" root:
// a doubled "//" would name a UNC server on Windows). NULL when out of memory.
static char* fnd_vfs__join(const char* a, const char* b) {
    size_t al = strlen(a), bl = strlen(b);
    char* r = (char*)malloc(al + bl + 2);
    if (!r) return NULL;
    memcpy(r, a, al);
    size_t n = al;
    if (al && bl && a[al - 1] != '/') r[n++] = '/';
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

// Well-formed UTF-8: no overlong forms, surrogates or code points above U+10FFFF (Windows cannot convert them)
static int fnd_vfs__utf8_valid(const unsigned char* s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        size_t   extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 4;
        uint32_t cp    = extra == 0 ? c : extra == 1 ? (c & 0x1Fu) : extra == 2 ? (c & 0x0Fu) : (c & 0x07u);
        if (extra == 4 || extra >= len - i) return 0;  // extra 0 never reaches the length check
        for (size_t k = 1; k <= extra; ++k) {
            if ((s[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }
        static const uint32_t min_cp[4] = {0, 0x80, 0x800, 0x10000};
        if (cp < min_cp[extra] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += extra + 1;
    }
    return 1;
}

static fnd_vfs_status fnd_vfs__component_status(const char* s, size_t len) {
    if (len == 0) return fnd_vfs_status_err_bad_filepath;
    if (len == 2 && s[0] == '.' && s[1] == '.') return fnd_vfs_status_err_not_accessible;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F || strchr("\\:*?\"<>|", c)) return fnd_vfs_status_err_bad_filepath; // '\' would also sneak ".." past on Windows
    }
    if (s[len - 1] == '.' || s[len - 1] == ' ') return fnd_vfs_status_err_bad_filepath; // Windows silently strips these
    if (fnd_vfs__is_device_name(s, len)) return fnd_vfs_status_err_bad_filepath;
    if (!fnd_vfs__utf8_valid((const unsigned char*)s, len)) return fnd_vfs_status_err_bad_filepath;
    return fnd_vfs_status_ok;
}

// Validates the part of a virtual path after the mount name ("" is the mount root).
static fnd_vfs_status fnd_vfs__validate_rest(const char* rest) {
    if (rest[0] == '\0') return fnd_vfs_status_ok;
    fnd_vfs_status result = fnd_vfs_status_ok;
    const char* p = rest;
    for (;;) {
        const char* end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        fnd_vfs_status s = fnd_vfs__component_status(p, len);
        if (s == fnd_vfs_status_err_not_accessible) return s; // an escape attempt is reported as such, whatever else is wrong
        if (s != fnd_vfs_status_ok) result = s;
        if (!end) return result;
        p = end + 1;
    }
}

// ===========================
// Shared: mounts

typedef struct fnd_vfs__mount {
    char* name;             // inside the filesystem's names block
    char* system_path;      // without trailing separators
    int   watch_changes;
    int   lost;             // changes were lost, reported as overflow of the mount at the end of update
} fnd_vfs__mount;

typedef struct fnd_vfs__mounts {
    fnd_vfs__mount* items;
    uint32_t        count;
    char*           names;          // every mount name, one block
    size_t          names_bytes;
} fnd_vfs__mounts;

static void fnd_vfs__free_mounts(fnd_vfs__mounts* m) {
    for (uint32_t i = 0; i < m->count && m->items; ++i) free(m->items[i].system_path);
    free(m->items);
    free(m->names);
}

static fnd_vfs_status fnd_vfs__init_mounts(const fnd_vfs_filesystem_create_info* info, fnd_vfs__mounts* out) {
    if (info->mounted_directories_count && !info->mounted_directories) return fnd_vfs_status_err_invalid_argument;

    // Validate before allocating
    uint32_t count = info->mounted_directories_count;
    size_t   names_bytes = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const fnd_vfs_mount_info* src = &info->mounted_directories[i];
        if (!src->mount_name || !src->system_path || !src->system_path[0]) return fnd_vfs_status_err_invalid_argument;
        size_t len = strlen(src->mount_name);
        if (memchr(src->mount_name, '/', len) || fnd_vfs__component_status(src->mount_name, len) != fnd_vfs_status_ok) {
            return fnd_vfs_status_err_invalid_argument;
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (strcmp(info->mounted_directories[j].mount_name, src->mount_name) == 0) return fnd_vfs_status_err_invalid_argument;
        }
        names_bytes += len + 1;
    }

    out->count       = count;
    out->names_bytes = names_bytes;
    out->items       = (fnd_vfs__mount*)calloc(count ? count : 1, sizeof(fnd_vfs__mount));
    out->names       = (char*)malloc(names_bytes ? names_bytes : 1);
    if (!out->items || !out->names) return fnd_vfs_status_err_out_of_host_memory;

    char* name = out->names;
    for (uint32_t i = 0; i < count; ++i) {
        const fnd_vfs_mount_info* src = &info->mounted_directories[i];
        size_t len = strlen(src->mount_name) + 1;
        memcpy(name, src->mount_name, len);
        out->items[i].name          = name;
        out->items[i].watch_changes = src->watch_changes;
        name += len;

        char* sp = fnd_vfs__strdup(src->system_path);
        if (!sp) return fnd_vfs_status_err_out_of_host_memory;
        out->items[i].system_path = sp;
        size_t sp_len = strlen(sp);
        while (sp_len > 1 && (sp[sp_len - 1] == '/' || sp[sp_len - 1] == '\\') && sp[sp_len - 2] != ':') sp[--sp_len] = '\0';
    }
    return fnd_vfs_status_ok;
}

static fnd_vfs__mount* fnd_vfs__find_mount(fnd_vfs__mount* mounts, uint32_t count, const char* filepath, const char** out_rest) {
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

// Invariant: cap >= count + reserve, so every mount can report its overflow without allocating
typedef struct fnd_vfs__changes {
    fnd_vfs_change_info* items;     // filepath strings are owned, except mount names borrowed from the names block
    uint32_t             count;
    uint32_t             returned;  // leading items handed out by the last update, freed by the next one
    uint32_t             cap;
    uint32_t             reserve;   // mount count
    const char*          borrowed;  // names block
    size_t               borrowed_bytes;
} fnd_vfs__changes;

static fnd_vfs_status fnd_vfs__changes_init(fnd_vfs__changes* c, const fnd_vfs__mounts* mounts) {
    c->reserve        = mounts->count;
    c->cap            = mounts->count + 16;
    c->borrowed       = mounts->names;
    c->borrowed_bytes = mounts->names_bytes;
    c->items          = (fnd_vfs_change_info*)malloc(c->cap * sizeof(fnd_vfs_change_info));
    return c->items ? fnd_vfs_status_ok : fnd_vfs_status_err_out_of_host_memory;
}

static void fnd_vfs__changes_release(const fnd_vfs__changes* c, const char* path) {
    uintptr_t p = (uintptr_t)path, b = (uintptr_t)c->borrowed;
    if (p < b || p >= b + c->borrowed_bytes) free((void*)path);
}

// Takes ownership of path. A NULL path (out of memory) or a full list marks the mount lost instead.
static void fnd_vfs__changes_push_owned(fnd_vfs__changes* c, fnd_vfs__mount* m, fnd_vfs_change change, char* path) {
    if (!path) { m->lost = 1; return; }

    uint32_t stop = (c->count - c->returned > FND_VFS__MERGE_WINDOW) ? c->count - FND_VFS__MERGE_WINDOW : c->returned;
    for (uint32_t i = c->count; i > stop; --i) {
        if (strcmp(c->items[i - 1].filepath, path) == 0) {
            if (c->items[i - 1].change == change) { free(path); return; }
            break;
        }
    }

    if (c->count + c->reserve >= c->cap) {
        uint32_t new_cap = c->cap <= UINT32_MAX / 2 ? c->cap * 2 : 0;
        fnd_vfs_change_info* grown = new_cap ? (fnd_vfs_change_info*)realloc(c->items, (size_t)new_cap * sizeof(fnd_vfs_change_info)) : NULL;
        if (!grown) { free(path); m->lost = 1; return; }
        c->items = grown;
        c->cap = new_cap;
    }
    c->items[c->count].change = change;
    c->items[c->count].filepath = path;
    c->count++;
}

static void fnd_vfs__changes_begin(fnd_vfs__changes* c) {
    for (uint32_t i = 0; i < c->returned; ++i) fnd_vfs__changes_release(c, c->items[i].filepath);
    if (c->count > c->returned) {
        memmove(c->items, c->items + c->returned, (c->count - c->returned) * sizeof(fnd_vfs_change_info));
    }
    c->count -= c->returned;
    c->returned = 0;
}

// Lost mounts report overflow into the reserved room
static void fnd_vfs__changes_end(fnd_vfs__changes* c, fnd_vfs__mounts* mounts, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    for (uint32_t i = 0; i < mounts->count; ++i) {
        if (!mounts->items[i].lost) continue;
        mounts->items[i].lost = 0;
        c->items[c->count++] = (fnd_vfs_change_info){fnd_vfs_change_overflow, mounts->items[i].name};
    }
    c->returned = c->count;
    *out_count  = c->count;
    *out_infos  = c->items;
}

static void fnd_vfs__changes_free(fnd_vfs__changes* c) {
    for (uint32_t i = 0; i < c->count; ++i) fnd_vfs__changes_release(c, c->items[i].filepath);
    free(c->items);
}

// ===========================
// Per OS primitives, used by the shared API at the bottom

// 1 when sys_path stays inside root_path after resolving links, 0 when it escapes,
// 2 when it exists but with different letter case than rest asks for (Windows only).
static int fnd_vfs__inside(const char* root_path, const char* sys_path, const char* rest);
static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path, fnd_vfs_entry* out_entry);
static fnd_vfs_status fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr); // empty file: size 0
static void fnd_vfs__os_unmap(const unsigned char* ptr, uint64_t size);

#ifdef FND_VFS__LINUX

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
    fnd_vfs__mounts         mounts;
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

// Frees every watch node, the inotify instance is left as it is
static void fnd_vfs__clear_watches(fnd_vfs__watch_table* t) {
    for (uint32_t b = 0; b < t->bucket_count; ++b) {
        fnd_vfs__watch* n = t->buckets[b];
        while (n) {
            fnd_vfs__watch* next = n->next;
            free(n->rel_path);
            free(n);
            n = next;
        }
        t->buckets[b] = NULL;
    }
    t->count = 0;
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
    fnd_vfs__mount* m = &fs->mounts.items[mount_index];
    fnd_vfs__watch_table* t = &fs->tables[mount_index];

    void** stack = NULL;
    size_t depth = 0, cap = 0;
    char* first = fnd_vfs__strdup(rel_path);
    if (!first || !fnd_vfs__stack_push(&stack, &depth, &cap, first)) {
        free(first);
        fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel_path));
        return;
    }

    while (depth) {
        char* rel = (char*)stack[--depth];
        char* sys = fnd_vfs__join(m->system_path, rel);
        int wd = -1;
        if (sys) {
            // The mount root itself may be a symlink; only the root reports being moved away
            uint32_t mask = FND_VFS__WATCH_MASK | (rel[0] ? IN_DONT_FOLLOW : IN_MOVE_SELF);
            wd = inotify_add_watch(t->fd, sys, mask);
        }

        if (wd < 0) {
            // ENOENT/ENOTDIR: vanished or not a directory, nothing to watch. Anything else means a blind spot.
            if (!sys || (errno != ENOENT && errno != ENOTDIR)) {
                fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel));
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
            fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_overflow, fnd_vfs__join(m->name, rel));
            free(sys);
            free(rel);
            continue;
        }

        DIR* dir = opendir(sys);
        if (!dir && errno != ENOENT && errno != ENOTDIR) m->lost = 1;   // watched but unreadable, its content is a blind spot
        if (dir) {
            struct dirent* entry;
            while ((entry = readdir(dir)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;

                char* child = fnd_vfs__join(rel, entry->d_name);
                if (!child) { m->lost = 1; continue; }

            #ifdef DT_DIR
                int is_dir = entry->d_type == DT_DIR, known = entry->d_type != DT_UNKNOWN;
            #else
                int is_dir = 0, known = 0;
            #endif
                if (!known) { // d_type unavailable or not filled by this filesystem
                    char* child_sys = fnd_vfs__join(sys, entry->d_name);
                    struct stat st;
                    is_dir = child_sys && lstat(child_sys, &st) == 0 && S_ISDIR(st.st_mode);
                    if (!child_sys) m->lost = 1;
                    free(child_sys);
                }

                if (report) fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_created, fnd_vfs__join(m->name, child));

                if (is_dir && !fnd_vfs__stack_push(&stack, &depth, &cap, child)) {
                    fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_overflow, fnd_vfs__join(m->name, child));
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

fnd_vfs_status fnd_vfs_create_filesystem(fnd_vfs_filesystem** out, const fnd_vfs_filesystem_create_info* info) {
    if (!out)  return fnd_vfs_status_err_invalid_argument;
    *out = NULL;
    if (!info) return fnd_vfs_status_err_invalid_argument;

    fnd_vfs_filesystem* fs = (fnd_vfs_filesystem*)calloc(1, sizeof(fnd_vfs_filesystem));
    if (!fs) return fnd_vfs_status_err_out_of_host_memory;

    fnd_vfs_status status = fnd_vfs__init_mounts(info, &fs->mounts);
    if (!status) status = fnd_vfs__changes_init(&fs->changes, &fs->mounts);
    if (!status) {
        fs->tables = (fnd_vfs__watch_table*)calloc(fs->mounts.count ? fs->mounts.count : 1, sizeof(fnd_vfs__watch_table));
        if (!fs->tables) status = fnd_vfs_status_err_out_of_host_memory;
    }
    if (status) { fnd_vfs_free_filesystem(fs); return status; }

    for (uint32_t i = 0; i < fs->mounts.count; ++i) fs->tables[i].fd = -1;  // set all first, free closes fds >= 0

    // A mount that cannot be watched reports overflow at the first update
    for (uint32_t i = 0; i < fs->mounts.count; ++i) {
        if (!fs->mounts.items[i].watch_changes) continue;
        int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (fd < 0) { fs->mounts.items[i].lost = 1; continue; } // EMFILE: fs.inotify.max_user_instances reached
        fs->tables[i].fd = fd;
        fnd_vfs__watch_tree(fs, i, "", 0);
    }

    *out = fs;
    return fnd_vfs_status_ok;
}

void fnd_vfs_free_filesystem(fnd_vfs_filesystem* fs) {
    if (!fs) return;

    for (uint32_t i = 0; i < fs->mounts.count && fs->tables; ++i) {
        fnd_vfs__watch_table* t = &fs->tables[i];
        fnd_vfs__clear_watches(t);
        free(t->buckets);
        if (t->fd >= 0) close(t->fd); // closing the instance removes all of its watches
    }
    free(fs->tables);

    fnd_vfs__changes_free(&fs->changes);
    fnd_vfs__free_mounts(&fs->mounts);
    free(fs);
}

static void fnd_vfs__handle_event(fnd_vfs_filesystem* fs, uint32_t mount_index, const struct inotify_event* ev) {
    fnd_vfs__mount* m = &fs->mounts.items[mount_index];
    fnd_vfs__watch_table* t = &fs->tables[mount_index];

    fnd_vfs__watch* w = fnd_vfs__find_watch(t, ev->wd);
    if (ev->mask & IN_IGNORED) { // directory deleted, its filesystem unmounted, or watch removed by us
        if (w) fnd_vfs__erase_watch(t, ev->wd);
        return;
    }
    if (w && (ev->mask & IN_MOVE_SELF)) { // mount root moved away: its content is gone from the mount, stop watching
        fnd_vfs__clear_watches(t);
        close(t->fd);   // drops every watch at once; later events of this read find no watch and are ignored
        t->fd = -1;
        m->lost = 1;
        return;
    }
    if (!w || ev->len == 0) return; // stale watch, or event about the watched directory itself

    char* rel = fnd_vfs__join(w->rel_path, ev->name); // w may be freed below, don't touch it after this
    if (!rel) { m->lost = 1; return; }
    int is_dir = (ev->mask & IN_ISDIR) != 0;

    if (ev->mask & (IN_CREATE | IN_MOVED_TO)) {
        fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_created, fnd_vfs__join(m->name, rel));
        if (is_dir) fnd_vfs__watch_tree(fs, mount_index, rel, 1);
    } else if (ev->mask & (IN_DELETE | IN_MOVED_FROM)) {
        fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_removed, fnd_vfs__join(m->name, rel));
        if (is_dir && (ev->mask & IN_MOVED_FROM)) fnd_vfs__erase_subtree(t, rel);
    } else if (ev->mask & IN_CLOSE_WRITE) {
        fnd_vfs__changes_push_owned(&fs->changes, m, fnd_vfs_change_modified, fnd_vfs__join(m->name, rel));
    }
    free(rel);
}

fnd_vfs_status fnd_vfs_filesystem_update(fnd_vfs_filesystem* fs, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    if (out_count) *out_count = 0;
    if (out_infos) *out_infos = NULL;
    if (!out_count || !out_infos) return fnd_vfs_status_err_invalid_argument;

    fnd_vfs__changes_begin(&fs->changes);

    uint32_t buf[4096]; // 16 KiB, aligned for struct inotify_event
    for (uint32_t i = 0; i < fs->mounts.count; ++i) {
        fnd_vfs__watch_table* t = &fs->tables[i];
        while (t->fd >= 0) {
            ssize_t len = read(t->fd, buf, sizeof(buf));
            if (len < 0 && errno == EINTR) continue;
            if (len < 0 && errno != EAGAIN) fs->mounts.items[i].lost = 1; // events may be missing
            if (len <= 0) break; // EAGAIN: nothing more to read

            ssize_t off = 0;
            while (off < len) {
                const struct inotify_event* ev = (const struct inotify_event*)((const char*)buf + off);
                off += (ssize_t)(sizeof(struct inotify_event) + ev->len);
                if (ev->mask & IN_Q_OVERFLOW) {
                    // Directories created while events were dropped have no watch: start a fresh instance and walk again.
                    // Closing drops every watch at once, without an IN_IGNORED event each that could overflow the queue again;
                    // the rest of buf belongs to the closed instance, whose watch descriptors mean nothing now.
                    fs->mounts.items[i].lost = 1;
                    fnd_vfs__clear_watches(t);
                    close(t->fd);
                    t->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
                    if (t->fd >= 0) fnd_vfs__watch_tree(fs, i, "", 0);
                    break;
                }
                fnd_vfs__handle_event(fs, i, ev);
            }
        }
    }

    fnd_vfs__changes_end(&fs->changes, &fs->mounts, out_count, out_infos);
    return fnd_vfs_status_ok;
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

static fnd_vfs_status fnd_vfs__status_from_errno(int error) {
    switch (error) {
    case ENOENT: case ENOTDIR:  return fnd_vfs_status_err_not_existent;
    case ENOMEM:                return fnd_vfs_status_err_out_of_host_memory;
    default:                    return fnd_vfs_status_err_platform;
    }
}

static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path, fnd_vfs_entry* out_entry) {
    struct stat st;
    if (stat(sys_path, &st) != 0) {
        fnd_vfs_status status = fnd_vfs__status_from_errno(errno);
        return status == fnd_vfs_status_err_not_existent ? fnd_vfs_status_ok : status; // entry stays none
    }
    if (S_ISDIR(st.st_mode)) *out_entry = fnd_vfs_entry_directory;
    else if (S_ISREG(st.st_mode)) *out_entry = fnd_vfs_entry_file;
    else return fnd_vfs_status_err_not_accessible; // device, FIFO or socket
    return fnd_vfs_status_ok;
}

static fnd_vfs_status fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr) {
    int fd = open(sys_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK); // O_NONBLOCK: don't hang opening a FIFO
    if (fd < 0) return fnd_vfs__status_from_errno(errno);

    struct stat st;
    if (fstat(fd, &st) != 0)   { int e = errno; close(fd); return fnd_vfs__status_from_errno(e); }
    if (!S_ISREG(st.st_mode))  { close(fd); return fnd_vfs_status_err_invalid_argument; }
    if (st.st_size == 0)       { close(fd); return fnd_vfs_status_ok; }    // empty: size 0, nothing mapped

    void* mapped = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);  // 64-bit, any size fits
    int   error  = errno;
    close(fd); // the mapping keeps its own reference to the file
    if (mapped == MAP_FAILED) return error == ENOMEM ? fnd_vfs_status_err_out_of_host_memory : fnd_vfs_status_err_platform;

    *out_size = (uint64_t)st.st_size;
    *out_ptr = (const unsigned char*)mapped;
    return fnd_vfs_status_ok;
}

static void fnd_vfs__os_unmap(const unsigned char* ptr, uint64_t size) {
    munmap((void*)ptr, (size_t)size);
}

#endif // FND_VFS__LINUX

#ifdef FND_VFS__WINDOWS

// ===========================
// Windows: internal types

#define FND_VFS__MAX_QUEUED 65536 // changes held for update() before reporting overflow

typedef struct fnd_vfs__queued {
    fnd_vfs_change          change;
    uint32_t                mount_index;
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
    fnd_vfs__mounts     mounts;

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

static fnd_vfs_status fnd_vfs__status_from_win(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND:       return fnd_vfs_status_err_not_existent;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY:       return fnd_vfs_status_err_out_of_host_memory;
    default:                                                    return fnd_vfs_status_err_platform;
    }
}

static fnd_vfs_status fnd_vfs__os_stat(const char* sys_path, fnd_vfs_entry* out_entry) {
    wchar_t* w = fnd_vfs__win_path(sys_path);
    if (!w) return fnd_vfs_status_err_out_of_host_memory;   // UTF-8 was validated, conversion fails only on memory
    DWORD attrs = GetFileAttributesW(w);
    DWORD err = GetLastError();
    free(w);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        fnd_vfs_status status = fnd_vfs__status_from_win(err);
        return status == fnd_vfs_status_err_not_existent ? fnd_vfs_status_ok : status; // entry stays none
    }
    *out_entry = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? fnd_vfs_entry_directory : fnd_vfs_entry_file;
    return fnd_vfs_status_ok;
}

static fnd_vfs_status fnd_vfs__os_map(const char* sys_path, uint64_t* out_size, const unsigned char** out_ptr) {
    wchar_t* w = fnd_vfs__win_path(sys_path);
    if (!w) return fnd_vfs_status_err_invalid_argument;     // not UTF-8, or out of memory
    // Share everything, so editors can still save over the file while it's mapped
    HANDLE file = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (file == INVALID_HANDLE_VALUE) return fnd_vfs__status_from_win(GetLastError());

    // Only regular files: devices and pipes are refused here, directories already failed to open
    LARGE_INTEGER size;
    if (GetFileType(file) != FILE_TYPE_DISK) { CloseHandle(file); return fnd_vfs_status_err_invalid_argument; }
    if (!GetFileSizeEx(file, &size))         { DWORD e = GetLastError(); CloseHandle(file); return fnd_vfs__status_from_win(e); }
    if (size.QuadPart == 0)                  { CloseHandle(file); return fnd_vfs_status_ok; }    // empty: size 0, nothing mapped

    HANDLE mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    DWORD  error   = GetLastError();
    CloseHandle(file); // the mapping keeps its own reference to the file
    if (!mapping) return fnd_vfs__status_from_win(error);

    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    error = GetLastError();
    CloseHandle(mapping); // the view keeps its own reference to the mapping
    if (!view) return fnd_vfs__status_from_win(error);

    *out_size = (uint64_t)size.QuadPart;
    *out_ptr = (const unsigned char*)view;
    return fnd_vfs_status_ok;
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
        node->mount_index = w->mount_index;
        node->filepath = path;
        node->next = NULL;
        if (fs->queue_tail) fs->queue_tail->next = node;
        else                fs->queue_head = node;
        fs->queue_tail = node;
        fs->queue_len++;
    }
    LeaveCriticalSection(&fs->queue_lock);
}

// Changes of the mount were lost, reported as overflow of the mount at the next update
static void fnd_vfs__mark_overflow(fnd_vfs__watcher* w) {
    EnterCriticalSection(&w->fs->queue_lock);
    w->overflowed = 1;
    LeaveCriticalSection(&w->fs->queue_lock);
}

// "\\?\C:\game\assets\a\b.png" -> "assets/a/b.png"
static char* fnd_vfs__virtual_from_full(fnd_vfs__watcher* w, const wchar_t* full) {
    const wchar_t* rel = full + w->root_len;
    if (*rel == L'\\') rel++;
    char* r = fnd_vfs__narrow(rel, wcslen(rel));
    if (!r) return NULL;
    for (char* p = r; *p; ++p) if (*p == '\\') *p = '/';
    char* v = fnd_vfs__join(w->fs->mounts.items[w->mount_index].name, r);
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
    if (!full) { fnd_vfs__mark_overflow(w); return; }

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
            if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) { fnd_vfs__mark_overflow(w); continue; }
            break; // directory gone or unusable: stop watching this mount
        }
        if (transferred == 0) { fnd_vfs__mark_overflow(w); continue; } // more changes than the buffer holds: they were dropped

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
    fnd_vfs__mount* m = &w->fs->mounts.items[w->mount_index];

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

fnd_vfs_status fnd_vfs_create_filesystem(fnd_vfs_filesystem** out, const fnd_vfs_filesystem_create_info* info) {
    if (!out)  return fnd_vfs_status_err_invalid_argument;
    *out = NULL;
    if (!info) return fnd_vfs_status_err_invalid_argument;

    fnd_vfs_filesystem* fs = (fnd_vfs_filesystem*)calloc(1, sizeof(fnd_vfs_filesystem));
    if (!fs) return fnd_vfs_status_err_out_of_host_memory;
    InitializeCriticalSection(&fs->queue_lock);

    fnd_vfs_status status = fnd_vfs__init_mounts(info, &fs->mounts);
    if (!status) status = fnd_vfs__changes_init(&fs->changes, &fs->mounts);
    if (!status) {
        fs->watchers = (fnd_vfs__watcher*)calloc(fs->mounts.count ? fs->mounts.count : 1, sizeof(fnd_vfs__watcher));
        if (!fs->watchers) status = fnd_vfs_status_err_out_of_host_memory;
    }
    if (status) { fnd_vfs_free_filesystem(fs); return status; }

    // A mount that cannot be watched reports overflow at the first update
    for (uint32_t i = 0; i < fs->mounts.count; ++i) {
        if (!fs->mounts.items[i].watch_changes) continue;

        fnd_vfs__watcher* w = &fs->watchers[fs->watcher_count];
        w->fs = fs;
        w->mount_index = i;
        if (fnd_vfs__start_watcher(w)) fs->watcher_count++;
        else { fnd_vfs__stop_watcher(w); fs->mounts.items[i].lost = 1; }
    }

    *out = fs;
    return fnd_vfs_status_ok;
}

void fnd_vfs_free_filesystem(fnd_vfs_filesystem* fs) {
    if (!fs) return;

    for (uint32_t i = 0; i < fs->watcher_count && fs->watchers; ++i) fnd_vfs__stop_watcher(&fs->watchers[i]);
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
    fnd_vfs__free_mounts(&fs->mounts);
    free(fs);
}

fnd_vfs_status fnd_vfs_filesystem_update(fnd_vfs_filesystem* fs, uint32_t* out_count, const fnd_vfs_change_info** out_infos) {
    if (out_count) *out_count = 0;
    if (out_infos) *out_infos = NULL;
    if (!out_count || !out_infos) return fnd_vfs_status_err_invalid_argument;

    fnd_vfs__changes_begin(&fs->changes);

    EnterCriticalSection(&fs->queue_lock);
    fnd_vfs__queued* n = fs->queue_head;
    fs->queue_head = fs->queue_tail = NULL;
    fs->queue_len = 0;
    for (uint32_t i = 0; i < fs->watcher_count; ++i) {
        fnd_vfs__watcher* w = &fs->watchers[i];
        if (!w->overflowed) continue;
        w->overflowed = 0;
        fs->mounts.items[w->mount_index].lost = 1;
    }
    LeaveCriticalSection(&fs->queue_lock);

    while (n) {
        fnd_vfs__queued* next = n->next;
        fnd_vfs__changes_push_owned(&fs->changes, &fs->mounts.items[n->mount_index], n->change, n->filepath); // ownership transferred
        free(n);
        n = next;
    }

    fnd_vfs__changes_end(&fs->changes, &fs->mounts, out_count, out_infos);
    return fnd_vfs_status_ok;
}

#endif // FND_VFS__WINDOWS

// ===========================
// Shared: path API

// Resolves a virtual path to a heap allocated system path, or says why it can't be used.
// *out_case_mismatch is set when the path exists only with other letter case (Windows), sys is not returned then.
static fnd_vfs_status fnd_vfs__resolve(fnd_vfs_filesystem* fs, const char* filepath, char** out_sys, int* out_case_mismatch) {
    *out_sys = NULL;
    *out_case_mismatch = 0;

    const char* rest;
    fnd_vfs__mount* m = fnd_vfs__find_mount(fs->mounts.items, fs->mounts.count, filepath, &rest);
    if (!m || (rest[0] == '\0' && filepath[strlen(m->name)] == '/')) return fnd_vfs_status_err_bad_filepath; // "mount/" is a trailing '/'

    fnd_vfs_status status = fnd_vfs__validate_rest(rest);
    if (status) return status;

    char* sys = fnd_vfs__join(m->system_path, rest);
    if (!sys) return fnd_vfs_status_err_out_of_host_memory;

    int inside = fnd_vfs__inside(m->system_path, sys, rest);
    if (inside != 1) {
        free(sys);
        *out_case_mismatch = inside == 2;
        return inside == 0 ? fnd_vfs_status_err_not_accessible : fnd_vfs_status_ok;
    }

    *out_sys = sys;
    return fnd_vfs_status_ok;
}

fnd_vfs_status fnd_vfs_filesystem_check(fnd_vfs_filesystem* fs, const char* filepath, fnd_vfs_entry* out_entry) {
    if (!out_entry) return fnd_vfs_status_err_invalid_argument;
    *out_entry = fnd_vfs_entry_none;
    if (!filepath)  return fnd_vfs_status_err_invalid_argument;

    char* sys; int case_mismatch;
    fnd_vfs_status status = fnd_vfs__resolve(fs, filepath, &sys, &case_mismatch);
    if (status || case_mismatch) return status;     // other letter case counts as missing

    status = fnd_vfs__os_stat(sys, out_entry);
    free(sys);
    return status;
}

fnd_vfs_status fnd_vfs_filesystem_system(fnd_vfs_filesystem* fs, const char* filepath, size_t buffer_bytes, char* out_buffer) {
    if (!out_buffer || !buffer_bytes) return fnd_vfs_status_err_invalid_argument;
    out_buffer[0] = '\0';
    if (!filepath)                    return fnd_vfs_status_err_invalid_argument;

    // Other letter case would open the existing file on Windows, under a name the path rules call missing
    char* sys; int case_mismatch;
    fnd_vfs_status status = fnd_vfs__resolve(fs, filepath, &sys, &case_mismatch);
    if (status)        return status;
    if (case_mismatch) return fnd_vfs_status_err_not_accessible;

    size_t len = strlen(sys);
    if (len < buffer_bytes) memcpy(out_buffer, sys, len + 1);
    else                    status = fnd_vfs_status_err_invalid_argument;
    free(sys);
    return status;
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

fnd_vfs_status fnd_vfs_create_file_mmap_registry(fnd_vfs_file_mmap_registry** out) {
    if (!out) return fnd_vfs_status_err_invalid_argument;
    *out = NULL;

    fnd_vfs_file_mmap_registry* reg = (fnd_vfs_file_mmap_registry*)calloc(1, sizeof(fnd_vfs_file_mmap_registry));
    if (!reg) return fnd_vfs_status_err_out_of_host_memory;
    reg->bucket_count = 61;
    reg->buckets = (fnd_vfs__mapping**)calloc(reg->bucket_count, sizeof(fnd_vfs__mapping*));
    if (!reg->buckets) { free(reg); return fnd_vfs_status_err_out_of_host_memory; }

    *out = reg;
    return fnd_vfs_status_ok;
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

fnd_vfs_status fnd_vfs_file_mmap_registry_map(fnd_vfs_file_mmap_registry* reg, const char* system_filepath, uint64_t* out_bytes, const unsigned char** out_mapped) {
    if (out_bytes)  *out_bytes  = 0;
    if (out_mapped) *out_mapped = NULL;
    if (!system_filepath || !out_bytes || !out_mapped) return fnd_vfs_status_err_invalid_argument;

    uint64_t size = 0;
    const unsigned char* ptr = NULL;
    fnd_vfs_status status = fnd_vfs__os_map(system_filepath, &size, &ptr);
    if (status) return status;

    if (size == 0) {
        *out_mapped = fnd_vfs__empty_file;
        return fnd_vfs_status_ok;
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
        return fnd_vfs_status_err_out_of_host_memory;
    }
    node->ptr = ptr;
    node->size = size;

    size_t bucket = fnd_vfs__hash_ptr(ptr, reg->bucket_count);
    node->next = reg->buckets[bucket];
    reg->buckets[bucket] = node;
    reg->count++;

    *out_bytes = size;
    *out_mapped = ptr;
    return fnd_vfs_status_ok;
}

void fnd_vfs_file_mmap_registry_unmap(fnd_vfs_file_mmap_registry* reg, const void* mapped) {
    if (!mapped || mapped == (const void*)fnd_vfs__empty_file) return;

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

#endif // FUNDATIO_FILESYSTEM_IMPL