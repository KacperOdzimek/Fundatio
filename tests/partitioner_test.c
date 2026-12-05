/*
Stress test for partitioner.h, verifies invariants after every operation.
Run: gcc -std=c11 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/partitioner_test.c -o partitioner_test && ./partitioner_test
*/

#define FUNDATIO_PARTITIONER_IMPL
#include "fundatio/algorithm/partitioner.h"
#include <stdio.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s (iter %lu)\n", __FILE__, __LINE__, #c, iter); abort(); } } while (0)
static unsigned long iter;
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

// Full invariant check, returns number of free bytes
static size_t verify(fnd_par_partitioner* p) {
    size_t off = 0, free_bytes = 0, free_count = 0;
    fnd_par_partition* prev = NULL;
    CHECK(p->physical_first_partition && p->physical_first_partition->prev_physical == NULL);
    for (fnd_par_partition* q = p->physical_first_partition; q; q = q->next_physical) {
        CHECK(q->prev_physical == prev);
        CHECK(q->phys_offset == off);
        CHECK(q->phys_size > 0);
        if (is_partition_free(q)) {
            CHECK(q->phys_size >= MINIMAL_ALLOC);
            CHECK(!prev || !is_partition_free(prev));
            free_bytes += q->phys_size; free_count++;
            // Must be findable in its bin
            locant l = binmap_down(q->phys_size);
            fnd_par_partition* h = p->minor_bins_free_partitions[l.major_bin_index][l.minor_bin_index];
            while (h && h != q) h = h->next_free;
            CHECK(h == q);
        }
        else {
            CHECK(q->offset >= q->phys_offset);
            CHECK(q->offset + q->size <= q->phys_offset + q->phys_size);
        }
        off += q->phys_size; prev = q;
    }
    CHECK(prev == p->physical_last_partition);
    CHECK(off == p->memory_bytes);
    // Bitmaps and list count agree
    size_t listed = 0;
    for (size_t ma = 0; ma < MAJOR_BINS_COUNT; ++ma) {
        CHECK(((p->major_bins_free_bitmap >> ma) & 1) == (p->minor_bins_free_bitmaps[ma] != 0));
        for (size_t mi = 0; mi < MINOR_BINS_COUNT; ++mi) {
            fnd_par_partition* h = p->minor_bins_free_partitions[ma][mi];
            CHECK(((p->minor_bins_free_bitmaps[ma] >> mi) & 1) == (h != NULL));
            CHECK(!h || h->prev_free == NULL);
            for (; h; h = h->next_free) {
                locant l = binmap_down(h->phys_size);
                CHECK(l.major_bin_index == ma && l.minor_bin_index == mi);
                CHECK(!h->next_free || h->next_free->prev_free == h);
                listed++;
            }
        }
    }
    CHECK(listed == free_count);
    return free_bytes;
}

#define SLOTS 512
int main(void) {
    // Binning sanity: up never returns a bin holding smaller sizes
    for (size_t s = 1; s < 100000; ++s) {
        locant u = binmap_up(s);
        size_t lower = ((size_t)8 + u.minor_bin_index) << u.major_bin_index; // Spec of bin lower bound
        if (u.major_bin_index == 0) lower = 8 + u.minor_bin_index;
        CHECK(lower >= s || s < MINIMAL_ALLOC);
        locant d = binmap_down(s < 8 ? 8 : s);
        CHECK(d.major_bin_index < MAJOR_BINS_COUNT && d.minor_bin_index < MINOR_BINS_COUNT);
    }

    for (int round = 0; round < 40; ++round) {
        size_t mem = 1 + (size_t)(rnd() % (1u << 20)); if (mem < 8) mem = 8;
        fnd_par_partitioner* p = (void*)1;
        CHECK(fnd_par_create_partitioner(&p, &(fnd_par_partitioner_create_info){.memory_bytes = mem}) == fnd_par_status_ok && p);
        fnd_par_partition* slot[SLOTS] = {0};
        for (iter = 0; iter < 20000; ++iter) {
            size_t i = (size_t)(rnd() % SLOTS);
            if (slot[i]) {
                fnd_par_partitioner_free_partition(p, slot[i]); slot[i] = NULL;
            }
            else if (rnd() % 64 == 0) {
                // Grow
                size_t add = (size_t)(rnd() % 4096);
                CHECK(fnd_par_partitioner_grow(p, p->memory_bytes + add) == fnd_par_status_ok);
            }
            else {
                size_t sz = (size_t)(rnd() % ((rnd() & 1) ? 64 : 8192));
                size_t al;
                switch (rnd() % 4) {
                    case 0:  al = 0; break;
                    case 1:  al = (size_t)1 << (rnd() % 13); break;
                    case 2:  al = 1 + (size_t)(rnd() % 300); break;
                    default: al = (size_t)1 << (rnd() % 24); break;
                }
                fnd_par_partition* a = (void*)1;
                fnd_par_status st = fnd_par_partitioner_alloc_partition(p, sz, al, &a);
                CHECK((st == fnd_par_status_ok) == (a != NULL));
                CHECK(st != fnd_par_status_err_invalid_argument || sz == 0);
                if (a) {
                    size_t o = fnd_par_partition_query_offset(a), s = fnd_par_partition_query_size(a);
                    CHECK(s >= sz && s >= 1);
                    CHECK(al == 0 || o % al == 0);
                    CHECK(o + s <= p->memory_bytes);
                    // No overlap with other live partitions
                    for (size_t j = 0; j < SLOTS; ++j) if (slot[j]) {
                        size_t o2 = slot[j]->offset, s2 = slot[j]->size;
                        CHECK(o + s <= o2 || o2 + s2 <= o);
                    }
                    slot[i] = a;
                }
                else if (st == fnd_par_status_err_out_of_space && sz <= p->memory_bytes) {
                    // Completeness: no free partition may fit it
                    size_t ss = sz < 8 ? 8 : sz, aa = al ? al : 1;
                    for (fnd_par_partition* q = p->physical_first_partition; q; q = q->next_physical)
                        CHECK(!is_partition_free(q) || !partition_fits(q, ss, aa));
                }
            }
            verify(p);
        }
        for (size_t j = 0; j < SLOTS; ++j) fnd_par_partitioner_free_partition(p, slot[j]);
        CHECK(verify(p) == p->memory_bytes);
        CHECK(p->physical_first_partition == p->physical_last_partition);
        fnd_par_free_partitioner(p);
    }

    // Edge cases
    fnd_par_partitioner* p = (void*)1;
    CHECK(fnd_par_create_partitioner(NULL, &(fnd_par_partitioner_create_info){.memory_bytes = 8}) == fnd_par_status_err_invalid_argument);
    CHECK(fnd_par_create_partitioner(&p, NULL) == fnd_par_status_err_invalid_argument && !p);
    p = (void*)1;
    CHECK(fnd_par_create_partitioner(&p, &(fnd_par_partitioner_create_info){.memory_bytes = 7}) == fnd_par_status_err_invalid_argument && !p);
    CHECK(fnd_par_create_partitioner(&p, &(fnd_par_partitioner_create_info){.memory_bytes = 64}) == fnd_par_status_ok);
    fnd_par_partition* a = (void*)1;
    CHECK(fnd_par_partitioner_grow(p, 32) == fnd_par_status_err_invalid_argument && p->memory_bytes == 64);
    CHECK(fnd_par_partitioner_alloc_partition(p, 1, 1, NULL) == fnd_par_status_err_invalid_argument);
    CHECK(fnd_par_partitioner_alloc_partition(p, 0, 1, &a)   == fnd_par_status_err_invalid_argument && !a);
    CHECK(fnd_par_partitioner_alloc_partition(p, 65, 1, &a)  == fnd_par_status_err_out_of_space && !a);
    verify(p);
    fnd_par_free_partitioner(p);

    CHECK(fnd_par_create_partitioner(&p, &(fnd_par_partitioner_create_info){.memory_bytes = SIZE_MAX}) == fnd_par_status_ok);
    CHECK(fnd_par_partitioner_alloc_partition(p, SIZE_MAX, 1, &a) == fnd_par_status_ok);
    fnd_par_partition* b;
    CHECK(fnd_par_partitioner_alloc_partition(p, 1, 1, &b) == fnd_par_status_err_out_of_space && !b);
    fnd_par_partitioner_free_partition(p, a);
    fnd_par_partitioner_free_partition(p, NULL);
    CHECK(fnd_par_partitioner_alloc_partition(p, SIZE_MAX / 2, SIZE_MAX, &a) == fnd_par_status_ok && a->offset == 0);
    CHECK(fnd_par_partitioner_alloc_partition(p, 100, (size_t)1 << 62, &b) == fnd_par_status_ok && b->offset == (size_t)1 << 63);
    verify(p);
    fnd_par_free_partitioner(p);
    fnd_par_free_partitioner(NULL);
    printf("OK\n");
    return 0;
}
