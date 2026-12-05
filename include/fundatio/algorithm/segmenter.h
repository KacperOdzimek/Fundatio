/*
----------------------------------------------------------------
Contents:
This file provides segmenter object, splitting multiple uploads into batches restricted by bandwidth.

----------------------------------------------------------------
Code info:
- fnd_seg prefix
- FUNDATIO_SEGMENTER_IMPL macro to build

----------------------------------------------------------------
Usage:
- Create segmenter object
- Request uploads with fnd_seg_segmenter_upload
- Get batches of upload pieces with fnd_seg_segmenter_continue
- Loop till fnd_seg_segmenter_query_empty

----------------------------------------------------------------
Notes:
- Uploads are handed out in request order; only the last piece of a batch may be split
- Split pieces (except last) are multiples of split_granularity
- Upload source must stay valid till its last piece is consumed
- Returned pieces are valid till next continue, free or parent reuse
- Parent reuse drops pending uploads, failed create frees parent

----------------------------------------------------------------
Failure:
- Fallible functions return fnd_seg_status, out-params are cleared first so failure leaves them NULL / 0
- Failure leaves the segmenter unchanged
- Object handles are trusted, parameters are checked
*/

#ifndef FUNDATIO_SEGMENTER_H
#define FUNDATIO_SEGMENTER_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

#include <stdint.h>

// ===========================
// Status

typedef enum fnd_seg_status {
    fnd_seg_status_ok = 0,
    fnd_seg_status_err_invalid_argument,        // parameter breaks the documented contract
    fnd_seg_status_err_out_of_host_memory,      // upload queue allocation failed
} fnd_seg_status;

// ===========================
// Upload Request

typedef struct fnd_seg_upload_request {
    uint64_t    target;     // User defined upload destination, passed through untouched
    uint64_t    offset;     // Byte offset in target
    const void* source;     // Upload data, must not be NULL; see Notes for lifetime
    uint64_t    bytes;      // Upload size
} fnd_seg_upload_request;

// ===========================
// Segmenter

typedef struct fnd_seg_segmenter fnd_seg_segmenter;
typedef struct fnd_seg_segmenter_create_info {
    uint64_t            bandwidth;          // Upload bandwidth - max bytes per batch, must be >= split_granularity
    fnd_seg_segmenter*  parent;             // null-able; segmenter to reuse, see Notes
    uint64_t            split_granularity;  // Split pieces are multiples of this, 0 or 1 - split anywhere
} fnd_seg_segmenter_create_info;

// Creates segmenter, or reuses info->parent
fnd_seg_status fnd_seg_create_segmenter(fnd_seg_segmenter** segmenter, const fnd_seg_segmenter_create_info* info);
void fnd_seg_free_segmenter(fnd_seg_segmenter*);

// Queues upload; zero-byte uploads are ignored
fnd_seg_status fnd_seg_segmenter_upload(fnd_seg_segmenter*, fnd_seg_upload_request upload);
// Hands out next batch; at least one piece unless empty
fnd_seg_status fnd_seg_segmenter_continue(fnd_seg_segmenter*, uint64_t* out_uploads_count, fnd_seg_upload_request** out_first_upload);
// Non-zero when no upload is pending
int fnd_seg_segmenter_query_empty(fnd_seg_segmenter*);

#endif

#if defined(FUNDATIO_SEGMENTER_IMPL) && !defined(FUNDATIO_SEGMENTER_IMPL_INCLUDED)
#define FUNDATIO_SEGMENTER_IMPL_INCLUDED
#include <stdlib.h>

// ===========================
// Constants

#define INITIAL_CAPACITY 16

// ===========================
// Objects

struct fnd_seg_segmenter {
    uint64_t                bandwidth;              // Upload bandwidth
    uint64_t                split_granularity;      // Always >= 1
    fnd_seg_upload_request* uploads;                // Uploads circular buffer, first one may be partially handed out already
    uint64_t                uploads_capacity;       // Buffer capacity
    uint64_t                uploads_first;          // First element index in buffer
    uint64_t                uploads_count;          // Uploads count in buffer
    fnd_seg_upload_request* out_buffer;             // Scratch array handing pieces to the caller, never empty
    uint64_t                out_buffer_capacity;    // Capacity of out_buffer, always >= 1
};

// ===========================
// Helpers

// Allocation size of count requests, 0 if it does not fit size_t
static size_t requests_bytes(uint64_t count) {
    if (count == 0 || count > SIZE_MAX / sizeof(fnd_seg_upload_request)) return 0;
    return (size_t)count * sizeof(fnd_seg_upload_request);
}

// Grows uploads circular buffer, linearizing it. Non-zero at success, buffer untouched at failure
static int grow_uploads(fnd_seg_segmenter* segmenter) {
    uint64_t cap = segmenter->uploads_capacity;
    uint64_t new_caps[2] = {
        cap ? cap * 2 : INITIAL_CAPACITY,
        cap ? cap + 1 : INITIAL_CAPACITY,
    };
    for (int i = 0; i < 2; i++) {
        size_t bytes = new_caps[i] > cap ? requests_bytes(new_caps[i]) : 0;
        if (!bytes) continue;
        fnd_seg_upload_request* new_upl = malloc(bytes);
        if (!new_upl) continue;

        uint64_t pos = segmenter->uploads_first;
        for (uint64_t j = 0; j < segmenter->uploads_count; j++) {
            new_upl[j] = segmenter->uploads[pos];
            if (++pos == cap) pos = 0;
        }
        free(segmenter->uploads);
        segmenter->uploads          = new_upl;
        segmenter->uploads_capacity = new_caps[i];
        segmenter->uploads_first    = 0;
        return 1;
    }
    return 0;
}

// Doubles out buffer. Non-zero at success, buffer untouched at failure
static int grow_out_buffer(fnd_seg_segmenter* segmenter) {
    uint64_t new_cap = segmenter->out_buffer_capacity * 2;
    size_t   bytes   = new_cap > segmenter->out_buffer_capacity ? requests_bytes(new_cap) : 0;
    if (!bytes) return 0;
    fnd_seg_upload_request* new_buf = realloc(segmenter->out_buffer, bytes);
    if (!new_buf) return 0;
    segmenter->out_buffer          = new_buf;
    segmenter->out_buffer_capacity = new_cap;
    return 1;
}

// ===========================
// API

fnd_seg_status fnd_seg_create_segmenter(fnd_seg_segmenter** out, const fnd_seg_segmenter_create_info* info) {
    if (!out)  return fnd_seg_status_err_invalid_argument;
    *out = NULL;
    if (!info) return fnd_seg_status_err_invalid_argument;
    uint64_t granularity = info->split_granularity ? info->split_granularity : 1;

    // Bandwidth below one granule could never make progress on a split (also rejects bandwidth 0)
    if (info->bandwidth < granularity) {fnd_seg_free_segmenter(info->parent); return fnd_seg_status_err_invalid_argument;}

    if (info->parent) {
        info->parent->uploads_count     = 0;
        info->parent->uploads_first     = 0;
        info->parent->bandwidth         = info->bandwidth;
        info->parent->split_granularity = granularity;
        *out = info->parent;
        return fnd_seg_status_ok;
    }

    fnd_seg_segmenter* segmenter = malloc(sizeof(fnd_seg_segmenter));
    fnd_seg_upload_request* out_buffer = malloc(requests_bytes(INITIAL_CAPACITY));
    if (!segmenter || !out_buffer) {free(segmenter); free(out_buffer); return fnd_seg_status_err_out_of_host_memory;}

    // Out buffer is allocated upfront, so continue can always hand out at least one piece
    *segmenter = (fnd_seg_segmenter){
        .bandwidth           = info->bandwidth,
        .split_granularity   = granularity,
        .out_buffer          = out_buffer,
        .out_buffer_capacity = INITIAL_CAPACITY,
    };
    *out = segmenter;
    return fnd_seg_status_ok;
}

void fnd_seg_free_segmenter(fnd_seg_segmenter* segmenter) {
    if (!segmenter) return;
    free(segmenter->uploads);
    free(segmenter->out_buffer);
    free(segmenter);
}

fnd_seg_status fnd_seg_segmenter_upload(fnd_seg_segmenter* segmenter, fnd_seg_upload_request upload) {
    if (upload.bytes == 0) return fnd_seg_status_ok;

    // Validate once here, continue relies on it
    if (!upload.source)                            return fnd_seg_status_err_invalid_argument;
    if (upload.bytes > UINT64_MAX - upload.offset) return fnd_seg_status_err_invalid_argument;

    if (segmenter->uploads_count == segmenter->uploads_capacity && !grow_uploads(segmenter)) return fnd_seg_status_err_out_of_host_memory;

    uint64_t pos = segmenter->uploads_first + segmenter->uploads_count;
    if (pos >= segmenter->uploads_capacity) pos -= segmenter->uploads_capacity;
    segmenter->uploads[pos] = upload;
    segmenter->uploads_count++;
    return fnd_seg_status_ok;
}

fnd_seg_status fnd_seg_segmenter_continue(fnd_seg_segmenter* segmenter, uint64_t* out_uploads_count, fnd_seg_upload_request** out_first_upload) {
    if (out_uploads_count) *out_uploads_count = 0;
    if (out_first_upload)  *out_first_upload  = NULL;
    if (!out_uploads_count || !out_first_upload) return fnd_seg_status_err_invalid_argument;

    uint64_t bytes_budget = segmenter->bandwidth;
    uint64_t pos          = segmenter->uploads_first;
    uint64_t consumed     = 0; // Uploads fully handed out, to be removed from the ring buffer
    uint64_t copy_count   = 0; // Pieces copied into out_buffer for the caller, including a trailing split one

    while (bytes_budget && consumed < segmenter->uploads_count) {
        fnd_seg_upload_request* upload = &segmenter->uploads[pos];

        // Cannot grow further - give back what we have; never happens for the first piece
        if (copy_count == segmenter->out_buffer_capacity && !grow_out_buffer(segmenter)) break;

        // Rest of upload fits - hand it out whole
        if (upload->bytes <= bytes_budget) {
            bytes_budget -= upload->bytes;
            segmenter->out_buffer[copy_count++] = *upload;
            consumed++;
            if (++pos == segmenter->uploads_capacity) pos = 0;
            continue;
        }

        // Split - largest whole number of granules that fits the budget
        uint64_t piece = bytes_budget - bytes_budget % segmenter->split_granularity;
        if (piece == 0) break; // Not even one granule fits, upload waits for next batch

        segmenter->out_buffer[copy_count] = *upload;
        segmenter->out_buffer[copy_count].bytes = piece;
        copy_count++;

        // Upload stays first in ring buffer, describing what is left
        // Cannot overflow, source and offset + bytes validated at upload
        upload->source  = (const unsigned char*)upload->source + piece;
        upload->offset += piece;
        upload->bytes  -= piece;
        break;
    }

    segmenter->uploads_count -= consumed;
    segmenter->uploads_first  = segmenter->uploads_count ? pos : 0;

    *out_uploads_count = copy_count;
    *out_first_upload  = segmenter->out_buffer;
    return fnd_seg_status_ok;
}

int fnd_seg_segmenter_query_empty(fnd_seg_segmenter* segmenter) {
    return segmenter->uploads_count == 0;
}

#undef INITIAL_CAPACITY
#endif
