/*
Test for filesystem.h (Linux backend) on a temporary directory: path rules, sandboxing, change events, file maps.
Run: gcc -std=c11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/filesystem_test.c -o filesystem_test && ./filesystem_test
*/

#define FUNDATIO_FILESYSTEM_IMPL
#include "fundatio/platform/filesystem.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

#define CHECK(c)        do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)
#define CHECK_IS(e, s)  do { fnd_vfs_status r_ = (e); if (r_ != (s)) { fprintf(stderr, "FAIL %s:%d %s = %d, expected %d\n", __FILE__, __LINE__, #e, (int)r_, (int)(s)); abort(); } } while (0)

static char root[256];      // temporary directory

// Absolute path of rel; rotates buffers so two results can be passed to one call (rename)
static const char* at(const char* rel) {
    static char bufs[2][1024]; static int next;
    char* buf = bufs[next ^= 1];
    snprintf(buf, sizeof(bufs[0]), "%s/%s", root, rel);
    return buf;
}
static void write_file(const char* rel, const char* text) { FILE* f = fopen(at(rel), "wb"); CHECK(f); fputs(text, f); fclose(f); }

static fnd_vfs_entry entry_of(fnd_vfs_filesystem* fs, const char* path, fnd_vfs_status expect) {
    fnd_vfs_entry e = (fnd_vfs_entry)99;
    fnd_vfs_status got = fnd_vfs_filesystem_check(fs, path, &e);
    if (got != expect) fprintf(stderr, "path \"%s\": status %d, expected %d\n", path, (int)got, (int)expect);
    CHECK(got == expect);
    if (expect) CHECK(e == fnd_vfs_entry_none);
    return e;
}

// ---- Event log: last change per path, overflow count
#define MAX_PATHS 4096
static char  seen_path[MAX_PATHS][128];
static int   seen_change[MAX_PATHS];
static int   seen_count, overflows;

static int seen_find(const char* p) {
    for (int i = 0; i < seen_count; ++i) if (strcmp(seen_path[i], p) == 0) return i;
    return -1;
}

static void poll_events(fnd_vfs_filesystem* fs) {
    uint32_t count; const fnd_vfs_change_info* infos;
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok);
    CHECK(count == 0 || infos);
    for (uint32_t i = 0; i < count; ++i) {
        if (infos[i].change == fnd_vfs_change_overflow) { overflows++; continue; }
        if (infos[i].change == fnd_vfs_change_modified) continue;
        int k = seen_find(infos[i].filepath);
        if (k < 0) { CHECK(seen_count < MAX_PATHS); k = seen_count++; snprintf(seen_path[k], sizeof(seen_path[k]), "%s", infos[i].filepath); }
        seen_change[k] = infos[i].change;
    }
}

static void test_create(void) {
    fnd_vfs_filesystem* fs = (fnd_vfs_filesystem*)1;
    const fnd_vfs_status invalid = fnd_vfs_status_err_invalid_argument;
    fnd_vfs_mount_info m[2] = {{0, "a", root}, {0, "b", root}};

    CHECK_IS(fnd_vfs_create_filesystem(NULL, &(fnd_vfs_filesystem_create_info){1, m}), invalid);
    CHECK_IS(fnd_vfs_create_filesystem(&fs, NULL), invalid); CHECK(!fs);
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, NULL}), invalid);

    static const char* const bad_names[] = {"", "a/b", "..", ".", "con", "Nul.txt", "x:", "end.", "\xC0\x80", "\xED\xA0\x80", NULL};
    for (int i = 0; bad_names[i]; ++i) {
        fnd_vfs_mount_info bad = {0, bad_names[i], root};
        CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &bad}), invalid); CHECK(!fs);
    }
    fnd_vfs_mount_info dup[2] = {{0, "a", root}, {0, "a", root}};
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){2, dup}), invalid);
    fnd_vfs_mount_info empty = {0, "a", ""};
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &empty}), invalid);

    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){2, m}), fnd_vfs_status_ok); CHECK(fs);
    fnd_vfs_free_filesystem(fs);
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){0, NULL}), fnd_vfs_status_ok); CHECK(fs);
    fnd_vfs_free_filesystem(fs);
    fnd_vfs_free_filesystem(NULL);
    printf("create ok\n");
}

static void test_paths(void) {
    // Layout: mount/  file.txt  dir/  inner_link -> dir  escape -> /  dangling -> missing  fifo
    CHECK(mkdir(at("mount"), 0700) == 0 && mkdir(at("mount/dir"), 0700) == 0 && mkdir(at("outside"), 0700) == 0);
    write_file("mount/file.txt", "hello");
    write_file("outside/secret.txt", "secret");
    CHECK(symlink("dir", at("mount/inner_link")) == 0);
    CHECK(symlink("../outside", at("mount/escape")) == 0);
    CHECK(symlink("../nowhere", at("mount/dangling")) == 0);
    CHECK(mkfifo(at("mount/fifo"), 0600) == 0);

    char mount_path[512]; snprintf(mount_path, sizeof(mount_path), "%s/mount/", root);   // trailing slash is stripped
    fnd_vfs_mount_info m = {0, "assets", mount_path};
    fnd_vfs_filesystem* fs;
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &m}), fnd_vfs_status_ok);

    const fnd_vfs_status ok = fnd_vfs_status_ok, bad = fnd_vfs_status_err_bad_filepath, denied = fnd_vfs_status_err_not_accessible;
    CHECK(entry_of(fs, "assets", ok)                    == fnd_vfs_entry_directory);
    CHECK(entry_of(fs, "assets/file.txt", ok)           == fnd_vfs_entry_file);
    CHECK(entry_of(fs, "assets/dir", ok)                == fnd_vfs_entry_directory);
    CHECK(entry_of(fs, "assets/missing.txt", ok)        == fnd_vfs_entry_none);
    CHECK(entry_of(fs, "assets/dir/new/deep.txt", ok)   == fnd_vfs_entry_none);
    CHECK(entry_of(fs, "assets/inner_link", ok)         == fnd_vfs_entry_directory);
    CHECK(entry_of(fs, "assets/zażółć 😀.txt", ok)       == fnd_vfs_entry_none);

    static const char* const bad_paths[] = {
        "", "other/file.txt", "assets/", "assets//file.txt", "assets/a\\b", "assets/a:b", "assets/a*b", "assets/tab\t",
        "assets/x.", "assets/x ", "assets/.", "assets/nul.txt", "assets/COM1", "assets/LPT9.log", "assets/CONOUT$",
        "assets/\xC0\xAF", "assets/\xED\xA0\x80", "assets/\xF4\x90\x80\x80", "assets/\xE2\x82", "assets/\x80", "assets/\x7F", NULL
    };
    for (int i = 0; bad_paths[i]; ++i) { if (entry_of(fs, bad_paths[i], bad) != fnd_vfs_entry_none) CHECK(0); }

    entry_of(fs, "assets/..", denied);
    entry_of(fs, "assets/dir/../../outside/secret.txt", denied);
    entry_of(fs, "assets/dir/../x:", denied);                   // escape reported over other faults
    entry_of(fs, "assets/escape/secret.txt", denied);
    entry_of(fs, "assets/escape/new.txt", denied);              // missing file below an escaping link
    entry_of(fs, "assets/dangling", denied);
    entry_of(fs, "assets/dangling/new.txt", denied);
    entry_of(fs, "assets/fifo", denied);

    fnd_vfs_entry e;
    CHECK_IS(fnd_vfs_filesystem_check(fs, NULL, &e), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_filesystem_check(fs, "assets", NULL), fnd_vfs_status_err_invalid_argument);

    // System path translation
    char buf[512]; char expect[512]; snprintf(expect, sizeof(expect), "%s/mount/dir/x.png", root);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/dir/x.png", sizeof(buf), buf), ok); CHECK(strcmp(buf, expect) == 0);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/dir/x.png", strlen(expect) + 1, buf), ok);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/dir/x.png", strlen(expect), buf), fnd_vfs_status_err_invalid_argument); CHECK(buf[0] == 0);
    strcpy(buf, "junk");
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/escape/secret.txt", sizeof(buf), buf), denied); CHECK(buf[0] == 0);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/a//b", sizeof(buf), buf), bad);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/x", 0, buf), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "assets/x", sizeof(buf), NULL), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_filesystem_system(fs, NULL, sizeof(buf), buf), fnd_vfs_status_err_invalid_argument);

    // Unwatched mount reports nothing
    uint32_t count = 7; const fnd_vfs_change_info* infos = (const fnd_vfs_change_info*)1;
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, NULL), fnd_vfs_status_err_invalid_argument); CHECK(count == 0);
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), ok); CHECK(count == 0);
    fnd_vfs_free_filesystem(fs);

    // Filesystem root mount translates without a doubled separator
    fnd_vfs_mount_info top = {0, "top", "/"};
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &top}), ok);
    CHECK_IS(fnd_vfs_filesystem_system(fs, "top/tmp", sizeof(buf), buf), ok); CHECK(strcmp(buf, "/tmp") == 0);
    CHECK(entry_of(fs, "top/tmp", ok) == fnd_vfs_entry_directory);
    fnd_vfs_free_filesystem(fs);
    printf("paths ok\n");
}

static void test_watch(void) {
    CHECK(mkdir(at("watched"), 0700) == 0 && mkdir(at("watched/sub"), 0700) == 0);
    CHECK(mkdir(at("staging"), 0700) == 0 && mkdir(at("staging/pack"), 0700) == 0 && mkdir(at("staging/pack/deep"), 0700) == 0);
    write_file("staging/pack/deep/a.txt", "a");

    char mount_path[512]; snprintf(mount_path, sizeof(mount_path), "%s/watched", root);
    fnd_vfs_mount_info m = {1, "w", mount_path};
    fnd_vfs_filesystem* fs;
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &m}), fnd_vfs_status_ok);

    // Basic events, including the pre-existing subdirectory
    write_file("watched/one.txt", "1");
    write_file("watched/sub/two.txt", "2");
    poll_events(fs);
    CHECK(seen_find("w/one.txt") >= 0 && seen_change[seen_find("w/one.txt")] == fnd_vfs_change_created);
    CHECK(seen_find("w/sub/two.txt") >= 0);

    // Directory moved in with content reports everything inside; new directories are watched
    CHECK(rename(at("staging/pack"), at("watched/pack")) == 0);
    poll_events(fs);
    CHECK(seen_find("w/pack") >= 0 && seen_find("w/pack/deep") >= 0 && seen_find("w/pack/deep/a.txt") >= 0);
    write_file("watched/pack/deep/b.txt", "b");
    poll_events(fs);
    CHECK(seen_find("w/pack/deep/b.txt") >= 0);

    // Moved away: only the directory reported, and it stops reporting from its new place
    CHECK(rename(at("watched/pack"), at("staging/gone")) == 0);
    poll_events(fs);
    CHECK(seen_change[seen_find("w/pack")] == fnd_vfs_change_removed);
    write_file("staging/gone/deep/c.txt", "c");
    poll_events(fs);
    CHECK(seen_find("w/pack/deep/c.txt") < 0);
    CHECK(overflows == 0);

    // Random operations: the last reported change of every path matches what exists
    static char names[64][64]; int exists[64] = {0}; int is_dir[64];
    for (int i = 0; i < 64; ++i) { snprintf(names[i], sizeof(names[i]), i < 8 ? "sub/d%d" : "sub/f%d", i); is_dir[i] = i < 8; }
    srand(7);
    for (int step = 0; step < 3000; ++step) {
        int i = rand() % 64;
        char rel[96]; snprintf(rel, sizeof(rel), "watched/%s", names[i]);
        if (is_dir[i]) {
            if (!exists[i])                    exists[i] = mkdir(at(rel), 0700) == 0;
            else if (rmdir(at(rel)) == 0)      exists[i] = 0;
        }
        else if (!exists[i] || rand() % 2)   { write_file(rel, "x"); exists[i] = 1; }
        else                                 { CHECK(unlink(at(rel)) == 0); exists[i] = 0; }
        if (rand() % 50 == 0) poll_events(fs);
    }
    poll_events(fs);
    CHECK(overflows == 0);
    for (int i = 0; i < 64; ++i) {
        char v[96]; snprintf(v, sizeof(v), "w/%.63s", names[i]);
        int k = seen_find(v);
        if (exists[i]) CHECK(k >= 0 && seen_change[k] == fnd_vfs_change_created);
        else           CHECK(k < 0 || seen_change[k] == fnd_vfs_change_removed);
    }

    // Kernel queue overflow is reported as overflow of the mount, never silently lost
    for (int i = 0; i < 20000; ++i) { char rel[64]; snprintf(rel, sizeof(rel), "watched/flood%d", i % 100); write_file(rel, "z"); }
    CHECK(mkdir(at("watched/late"), 0700) == 0);   // its event is dropped by the full queue
    uint32_t count; const fnd_vfs_change_info* infos;
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok);
    int mount_overflow = 0;
    for (uint32_t i = 0; i < count; ++i) mount_overflow |= infos[i].change == fnd_vfs_change_overflow && strcmp(infos[i].filepath, "w") == 0;
    CHECK(mount_overflow);
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok);  // frees the borrowed name safely

    // Directories created while events were lost are watched after the overflow
    write_file("watched/late/x.txt", "x");
    poll_events(fs);
    CHECK(seen_find("w/late/x.txt") >= 0);

    fnd_vfs_free_filesystem(fs);

    // Missing watched root is not an error
    fnd_vfs_mount_info missing = {1, "m", at("does_not_exist")};
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &missing}), fnd_vfs_status_ok);
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok); CHECK(count == 0);
    fnd_vfs_free_filesystem(fs);

    // Root moved away: reported as overflow, and nothing from its new place is reported under the mount
    CHECK(mkdir(at("roaming"), 0700) == 0 && mkdir(at("roaming/sub"), 0700) == 0);
    fnd_vfs_mount_info roaming = {1, "r", at("roaming")};
    CHECK_IS(fnd_vfs_create_filesystem(&fs, &(fnd_vfs_filesystem_create_info){1, &roaming}), fnd_vfs_status_ok);
    CHECK(rename(at("roaming"), at("roamed")) == 0);
    write_file("roamed/x.txt", "x");
    write_file("roamed/sub/y.txt", "y");
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok);
    int root_overflow = 0;
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(infos[i].change == fnd_vfs_change_overflow);
        root_overflow |= strcmp(infos[i].filepath, "r") == 0;
    }
    CHECK(root_overflow);
    write_file("roamed/sub/z.txt", "z");
    CHECK_IS(fnd_vfs_filesystem_update(fs, &count, &infos), fnd_vfs_status_ok); CHECK(count == 0);
    fnd_vfs_free_filesystem(fs);
    printf("watch ok\n");
}

static void test_map(void) {
    fnd_vfs_file_mmap_registry* reg = (fnd_vfs_file_mmap_registry*)1;
    CHECK_IS(fnd_vfs_create_file_mmap_registry(NULL), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_create_file_mmap_registry(&reg), fnd_vfs_status_ok); CHECK(reg);

    uint64_t bytes = 9; const unsigned char* mapped = (const unsigned char*)1;
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("nope.bin"), &bytes, &mapped), fnd_vfs_status_err_not_existent);
    CHECK(bytes == 0 && mapped == NULL);
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("mount/dir"), &bytes, &mapped), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("mount/fifo"), &bytes, &mapped), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, NULL, &bytes, &mapped), fnd_vfs_status_err_invalid_argument);
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("mount/file.txt"), NULL, &mapped), fnd_vfs_status_err_invalid_argument);

    write_file("empty.bin", "");
    CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("empty.bin"), &bytes, &mapped), fnd_vfs_status_ok);
    CHECK(bytes == 0 && mapped);
    fnd_vfs_file_mmap_registry_unmap(reg, mapped);
    fnd_vfs_file_mmap_registry_unmap(reg, NULL);

    // Many live maps force rehashing, unmap half, free the registry with the rest still mapped
    static const unsigned char* maps[300];
    for (int i = 0; i < 300; ++i) {
        CHECK_IS(fnd_vfs_file_mmap_registry_map(reg, at("mount/file.txt"), &bytes, &maps[i]), fnd_vfs_status_ok);
        CHECK(bytes == 5 && memcmp(maps[i], "hello", 5) == 0);
    }
    for (int i = 0; i < 300; i += 2) fnd_vfs_file_mmap_registry_unmap(reg, maps[i]);
    for (int i = 1; i < 300; i += 2) CHECK(memcmp(maps[i], "hello", 5) == 0);
    fnd_vfs_free_file_mmap_registry(reg);
    fnd_vfs_free_file_mmap_registry(NULL);
    printf("map ok\n");
}

int main(void) {
    const char* tmp = getenv("TMPDIR");
    snprintf(root, sizeof(root), "%s/fnd_vfs_test_XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
    CHECK(mkdtemp(root));

    test_create();
    test_paths();
    test_watch();
    test_map();

    char cmd[512]; snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    CHECK(system(cmd) == 0);
    printf("OK\n");
    return 0;
}
