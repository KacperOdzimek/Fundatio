/*
Stress test for segmenter.h, verifies invariants after every operation.
Run: gcc -std=c99 -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/segmenter_test.c -o segmenter_test && ./segmenter_test
*/

#define FUNDATIO_SEGMENTER_IMPL
#include "fundatio/algorithm/segmenter.h"
#include <stdio.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s (iter %lu)\n", __FILE__, __LINE__, #c, iter); abort(); } } while (0)
static unsigned long iter;
static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

#define MAX_UPLOADS 4096
static unsigned char data[1 << 16];

// Expected stream state, uploads are handed out in FIFO order
typedef struct expect { uint64_t target, offset, bytes; const unsigned char* source; } expect;
static expect queue[MAX_UPLOADS];
static size_t q_first, q_count;

static void drain_one(fnd_seg_segmenter* s, uint64_t bandwidth, uint64_t gran) {
    uint64_t count = 77; fnd_seg_upload_request* out = (void*)1;
    CHECK(fnd_seg_segmenter_continue(s, &count, &out) == fnd_seg_status_ok);
    if (q_count == 0) { CHECK(count == 0); return; }
    CHECK(count >= 1); CHECK(out);
    uint64_t total = 0;
    for (uint64_t i = 0; i < count; ++i) {
        CHECK(q_count > 0);
        expect* e = &queue[q_first];
        CHECK(out[i].target == e->target);
        CHECK(out[i].offset == e->offset);
        CHECK(out[i].source == e->source);
        CHECK(out[i].bytes > 0 && out[i].bytes <= e->bytes);
        total += out[i].bytes;
        if (out[i].bytes == e->bytes) { q_first++; q_count--; }
        else {
            // Split: must be last piece of batch and whole granules
            CHECK(i == count - 1);
            CHECK(out[i].bytes % gran == 0);
            e->offset += out[i].bytes; e->source += out[i].bytes; e->bytes -= out[i].bytes;
        }
    }
    CHECK(total <= bandwidth);
    CHECK(fnd_seg_segmenter_query_empty(s) == (q_count == 0));
}

int main(void) {
    const fnd_seg_status invalid = fnd_seg_status_err_invalid_argument;
    fnd_seg_segmenter* s = (void*)1;
    CHECK(fnd_seg_create_segmenter(&s, &(fnd_seg_segmenter_create_info){.bandwidth = 0}) == invalid && !s);
    CHECK(fnd_seg_create_segmenter(&s, &(fnd_seg_segmenter_create_info){.bandwidth = 3, .split_granularity = 4}) == invalid && !s);

    // Boundary validation
    CHECK(fnd_seg_create_segmenter(&s, NULL) == invalid && !s);
    CHECK(fnd_seg_create_segmenter(NULL, &(fnd_seg_segmenter_create_info){.bandwidth = 8}) == invalid);
    CHECK(fnd_seg_create_segmenter(&s, &(fnd_seg_segmenter_create_info){.bandwidth = 8}) == fnd_seg_status_ok && s);
    { uint64_t c = 5; fnd_seg_upload_request* f = (void*)1; CHECK(fnd_seg_segmenter_continue(s, &c, NULL) == invalid && c == 0);
      CHECK(fnd_seg_segmenter_continue(s, NULL, &f) == invalid && f == NULL); }
    CHECK(fnd_seg_segmenter_upload(s, (fnd_seg_upload_request){.source = NULL, .bytes = 1}) == invalid);
    CHECK(fnd_seg_segmenter_upload(s, (fnd_seg_upload_request){.source = data, .offset = UINT64_MAX, .bytes = 1}) == invalid);
    CHECK(fnd_seg_segmenter_upload(s, (fnd_seg_upload_request){.source = NULL, .bytes = 0}) == fnd_seg_status_ok);
    CHECK(fnd_seg_segmenter_query_empty(s));
    for (int round = 0; round < 300; ++round) {
        uint64_t gran = (rnd() % 3 == 0) ? 0 : 1 + rnd() % 64;
        uint64_t g    = gran ? gran : 1;
        uint64_t bw   = g + rnd() % ((rnd() & 1) ? 64 : 20000);
        fnd_seg_segmenter* parent = s;
        CHECK(fnd_seg_create_segmenter(&s, &(fnd_seg_segmenter_create_info){.bandwidth = bw, .split_granularity = gran, .parent = parent}) == fnd_seg_status_ok);
        CHECK(s == parent); CHECK(fnd_seg_segmenter_query_empty(s));
        q_first = q_count = 0;
        size_t total_in = 0;
        for (iter = 0; iter < 5000; ++iter) {
            if (rnd() % 3 && q_first + q_count < MAX_UPLOADS) {
                uint64_t bytes = rnd() % ((rnd() & 1) ? 16 : 30000);
                uint64_t start = rnd() % (sizeof(data) - 30000);
                fnd_seg_upload_request r = {.target = rnd(), .offset = rnd() % 100000, .source = data + start, .bytes = bytes};
                CHECK(fnd_seg_segmenter_upload(s, r) == fnd_seg_status_ok);
                if (bytes) queue[q_first + q_count++] = (expect){r.target, r.offset, r.bytes, data + start};
                total_in += bytes;
            }
            else drain_one(s, bw, g);
        }
        // Drain fully, must terminate
        unsigned long guard = 0;
        while (!fnd_seg_segmenter_query_empty(s)) { drain_one(s, bw, g); CHECK(++guard < 100000000ul); }
        CHECK(q_count == 0);
        drain_one(s, bw, g);
        (void)total_in;
    }
    // Failed reuse consumes parent (checked by ASan leak detection)
    fnd_seg_segmenter* parent = s;
    CHECK(fnd_seg_create_segmenter(&s, &(fnd_seg_segmenter_create_info){.bandwidth = 0, .parent = parent}) == invalid && !s);
    fnd_seg_free_segmenter(NULL);
    printf("OK\n");
    return 0;
}
