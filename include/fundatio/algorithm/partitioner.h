/*
----------------------------------------------------------------
Contents:
This file provides partitioner object, partitioning a memory region with TLSF algorithm and linear search fallback.

----------------------------------------------------------------
Code info:
- fnd_par prefix
- FUNDATIO_PARTITIONER_IMPL macro to build

----------------------------------------------------------------
Usage:
- Create partitioner object per partitioned memory.
    Partitioner only tracks offsets and never touches the memory, so it can manage inaccessible memory, like gpu vram
- Create partitions with fnd_par_partitioner_alloc_partition
- Free partitions with fnd_par_partitioner_free_partition
- Partitions are partitioner owned - freeing partitioner frees all partitions
- Grow partitioner with fnd_par_partitioner_grow, partitions stay valid

----------------------------------------------------------------
Failure:
- Fallible functions return fnd_par_status, out-params are cleared first so failure leaves them NULL
- Failure leaves the partitioner unchanged
- Object handles are trusted, parameters are checked

----------------------------------------------------------------
Notes:
- Alignment is relative to offset 0; managed memory base must be aligned to the largest requested alignment
- Alloc is O(1), falling back to linear search over free partitions only when alignment defeats binning; free is O(1)
*/

#ifndef FUNDATIO_PARTITIONER_H
#define FUNDATIO_PARTITIONER_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

#include <stddef.h>

// ===========================
// Status

typedef enum fnd_par_status {
    fnd_par_status_ok = 0,
    fnd_par_status_err_invalid_argument,        // parameter breaks the documented contract
    fnd_par_status_err_out_of_host_memory,      // bookkeeping allocation failed
    fnd_par_status_err_out_of_space,            // no free range fits the request
} fnd_par_status;

// ===========================
// Partitioner

typedef struct fnd_par_partitioner fnd_par_partitioner;
typedef struct fnd_par_partition fnd_par_partition;

typedef struct fnd_par_partitioner_create_info {
    size_t memory_bytes;    // managed memory size, at least 8
} fnd_par_partitioner_create_info;

fnd_par_status fnd_par_create_partitioner(fnd_par_partitioner** partitioner, const fnd_par_partitioner_create_info* info);
void fnd_par_free_partitioner(fnd_par_partitioner*);    // frees all its partitions too

// Grows managed memory to memory_bytes, never shrinks
fnd_par_status fnd_par_partitioner_grow(fnd_par_partitioner*, size_t memory_bytes);

// Partition of required_size at offset multiple of required_align (0 means 1)
fnd_par_status fnd_par_partitioner_alloc_partition(fnd_par_partitioner*, size_t required_size, size_t required_align, fnd_par_partition** out_partition);
void fnd_par_partitioner_free_partition(fnd_par_partitioner*, fnd_par_partition*);  // null-able partition, handle is invalid afterwards

// ===========================
// Partition Queries

size_t fnd_par_partition_query_offset(fnd_par_partition*);  // offset in managed memory
size_t fnd_par_partition_query_size  (fnd_par_partition*);  // at least the requested size

#endif

#if defined(FUNDATIO_PARTITIONER_IMPL) && !defined(FUNDATIO_PARTITIONER_IMPL_INCLUDED)
#define FUNDATIO_PARTITIONER_IMPL_INCLUDED

#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

// ===========================
// Constants

#define MAJOR_BINS_COUNT_SKIPPED 3
#define MINOR_BINS_COUNT_LOG2    3
#define NODE_CACHE_MAX           64     // Freed partition structs kept for reuse, avoids malloc/free per split/merge

// ===========================
// Auto Constants

// Major bin i holds sizes [2^(i+SKIPPED), 2^(i+SKIPPED+1)) - msb in [SKIPPED, bits-1]
#define MAJOR_BINS_COUNT ((sizeof(size_t) * 8) - MAJOR_BINS_COUNT_SKIPPED)
#define MINOR_BINS_COUNT ((size_t)1 << MINOR_BINS_COUNT_LOG2)
#define MINIMAL_ALLOC    ((size_t)1 << MAJOR_BINS_COUNT_SKIPPED)

// Minor index is extracted with shift (msb - MINOR_BINS_COUNT_LOG2), it must not go negative
typedef char fnd_par_check_bin_constants[(MAJOR_BINS_COUNT_SKIPPED >= MINOR_BINS_COUNT_LOG2) ? 1 : -1];

// ===========================
// Typedefs

// Invariant: Partitions have stable pointers, since they are heap allocated
// Invariant: if prev_free != self, then partition is free
// Invariant: Offset is aligned
// Invariant: Physical chain is gap-free and sorted - first->phys_offset == 0,
//            phys_offset + phys_size == next_physical->phys_offset, last ends at memory_bytes
// Invariant: No two physically adjacent partitions are both free
// Invariant: Free partitions have phys_size >= MINIMAL_ALLOC
struct fnd_par_partition {
    // Allocated region, as reported by queries
    size_t              size;
    size_t              offset;
    // Physical region owned by this node, used for binning and merging.
    // Contains allocated region plus align padding / tail slack too small to become free partition.
    size_t              phys_size;
    size_t              phys_offset;
    fnd_par_partition*  next_free;
    fnd_par_partition*  prev_free;
    fnd_par_partition*  next_physical;
    fnd_par_partition*  prev_physical;
};

struct fnd_par_partitioner {
    size_t              memory_bytes;
    size_t              major_bins_free_bitmap;
    size_t              minor_bins_free_bitmaps[MAJOR_BINS_COUNT];
    fnd_par_partition*  minor_bins_free_partitions[MAJOR_BINS_COUNT][MINOR_BINS_COUNT];
    fnd_par_partition*  physical_first_partition;
    fnd_par_partition*  physical_last_partition;
    fnd_par_partition*  node_cache;         // Singly linked through next_free
    size_t              node_cache_count;
};

// ===========================
// Helpers

static inline size_t bit_scan_msb(size_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return (sizeof(size_t) == 8)
        ? (size_t)(63 - __builtin_clzll((unsigned long long)x))
        : (size_t)(31 - __builtin_clz((unsigned)x));
#elif defined(_MSC_VER)
    unsigned long r;
  #if defined(_WIN64)
    _BitScanReverse64(&r, x);
  #else
    _BitScanReverse(&r, x);
  #endif
    return (size_t)r;
#else
    size_t r = 0; while (x >>= 1) ++r; return r;
#endif
}

static inline size_t bit_scan_lsb(size_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return (sizeof(size_t) == 8)
        ? (size_t)__builtin_ctzll((unsigned long long)x)
        : (size_t)__builtin_ctz((unsigned)x);
#elif defined(_MSC_VER)
    unsigned long r;
  #if defined(_WIN64)
    _BitScanForward64(&r, x);
  #else
    _BitScanForward(&r, x);
  #endif
    return (size_t)r;
#else
    size_t r = 0; while ((x & 1) == 0) {++r; x >>= 1;} return r;
#endif
}

static inline void bitmap_set(size_t* bitmap, size_t idx, int val) {
    size_t mask = (size_t)1 << idx;
    *bitmap = (val ? (*bitmap | mask) : (*bitmap & (~mask)));
}

// Bytes needed to move offset up to multiple of align, align >= 1; cannot overflow
static inline size_t align_pad(size_t offset, size_t align) {
    size_t rem = ((align & (align - 1)) == 0) ? (offset & (align - 1)) : (offset % align);
    return rem ? align - rem : 0;
}

// ===========================
// Indexing

// Free list location - major and minor bin
typedef struct locant {
    size_t  major_bin_index;
    size_t  minor_bin_index;
} locant;

// Bin holding partition of this size (rounds down), for inserts. size >= MINIMAL_ALLOC
static inline locant binmap_down(size_t size) {
    assert(size >= MINIMAL_ALLOC);
    size_t msb = bit_scan_msb(size);
    locant loc;
    loc.major_bin_index = msb - MAJOR_BINS_COUNT_SKIPPED;
    loc.minor_bin_index = (size >> (msb - MINOR_BINS_COUNT_LOG2)) & (MINOR_BINS_COUNT - 1);
    return loc;
}

// First bin whose every partition is >= size (rounds up), for find queries
// major_bin_index == MAJOR_BINS_COUNT means there is no such bin.
static inline locant binmap_up(size_t size) {
    if (size < MINIMAL_ALLOC) size = MINIMAL_ALLOC;
    size_t msb  = bit_scan_msb(size);
    size_t mask = ((size_t)1 << (msb - MINOR_BINS_COUNT_LOG2)) - 1;
    if (size > SIZE_MAX - mask) {
        locant none = {MAJOR_BINS_COUNT, 0};
        return none;
    }
    // Rounding up to next bin boundary, then binning down, gives bin with lower bound >= size
    return binmap_down(size + mask);
}

// ===========================
// Partition Operations

static inline int is_partition_free(const fnd_par_partition* partition) {
    return partition->prev_free != partition;
}

static inline void mark_partition_used(fnd_par_partition* partition) {
    partition->prev_free = partition;
    partition->next_free = NULL;
}

static inline void mark_partition_free(fnd_par_partition* partition) {
    partition->prev_free = NULL;
    partition->next_free = NULL;
}

// Can free partition hold size bytes at align
static inline int partition_fits(const fnd_par_partition* partition, size_t size, size_t align) {
    size_t pad = align_pad(partition->phys_offset, align);
    return pad <= partition->phys_size && partition->phys_size - pad >= size;
}

// ===========================
// Node Storage

static inline fnd_par_partition* node_acquire(fnd_par_partitioner* partitioner) {
    fnd_par_partition* node = partitioner->node_cache;
    if (!node) return malloc(sizeof(fnd_par_partition));
    partitioner->node_cache = node->next_free;
    partitioner->node_cache_count--;
    return node;
}

static inline void node_release(fnd_par_partitioner* partitioner, fnd_par_partition* node) {
    if (!node) return;
    if (partitioner->node_cache_count >= NODE_CACHE_MAX) { free(node); return; }
    node->next_free = partitioner->node_cache;
    partitioner->node_cache = node;
    partitioner->node_cache_count++;
}

// ===========================
// Partitioner Operations

// Pushes partition onto free list - cannot fail; partition must be physically linked
static inline void push_to_free_list(fnd_par_partitioner* partitioner, fnd_par_partition* partition) {
    locant loc = binmap_down(partition->phys_size);

    // Make partition new free list head
    fnd_par_partition** head = &partitioner->minor_bins_free_partitions[loc.major_bin_index][loc.minor_bin_index];
    partition->prev_free = NULL;
    partition->next_free = *head;
    if (*head) (*head)->prev_free = partition;
    *head = partition;

    // Mark bins free
    bitmap_set(&partitioner->major_bins_free_bitmap, loc.major_bin_index, 1);
    bitmap_set(&partitioner->minor_bins_free_bitmaps[loc.major_bin_index], loc.minor_bin_index, 1);
}

// Removes partition from free list - cannot fail
static inline void remove_from_free_list(fnd_par_partitioner* partitioner, fnd_par_partition* partition) {
    if (partition->next_free) partition->next_free->prev_free = partition->prev_free;

    // Not head
    if (partition->prev_free) {
        partition->prev_free->next_free = partition->next_free;
        return;
    }

    // Was head, now the next one is head
    locant loc = binmap_down(partition->phys_size);
    partitioner->minor_bins_free_partitions[loc.major_bin_index][loc.minor_bin_index] = partition->next_free;

    // If there was no next, mark free list owning minor bin empty
    if (!partition->next_free) {
        size_t* minor_bitmap = &partitioner->minor_bins_free_bitmaps[loc.major_bin_index];
        bitmap_set(minor_bitmap, loc.minor_bin_index, 0);
        bitmap_set(&partitioner->major_bins_free_bitmap, loc.major_bin_index, *minor_bitmap != 0);
    }
}

// Head of first non-empty bin at or above locant, NULL if none - O(1)
static inline fnd_par_partition* first_free_from(const fnd_par_partitioner* partitioner, locant loc) {
    if (loc.major_bin_index >= MAJOR_BINS_COUNT) return NULL;

    // Within major bin
    size_t minor_bins_bitmap = partitioner->minor_bins_free_bitmaps[loc.major_bin_index] & (~(size_t)0 << loc.minor_bin_index);
    if (minor_bins_bitmap) {
        return partitioner->minor_bins_free_partitions[loc.major_bin_index][bit_scan_lsb(minor_bins_bitmap)];
    }

    // Within higher major bins
    if (loc.major_bin_index + 1 >= MAJOR_BINS_COUNT) return NULL;
    size_t major_bins_bitmap = partitioner->major_bins_free_bitmap & (~(size_t)0 << (loc.major_bin_index + 1));
    if (!major_bins_bitmap) return NULL;
    size_t major = bit_scan_lsb(major_bins_bitmap);
    return partitioner->minor_bins_free_partitions[major][bit_scan_lsb(partitioner->minor_bins_free_bitmaps[major])];
}

// Merges neighbour free partitions into this partition, partition itself survives
// Shall be called before inserting partition to free list
static inline void merge_neighbour_free(fnd_par_partitioner* partitioner, fnd_par_partition* partition) {
    // Try merging previous
    fnd_par_partition* prev = partition->prev_physical;
    if (prev && is_partition_free(prev)) {
        remove_from_free_list(partitioner, prev);
        partition->phys_offset   = prev->phys_offset;
        partition->phys_size    += prev->phys_size;
        partition->prev_physical = prev->prev_physical;
        if (prev->prev_physical) prev->prev_physical->next_physical = partition;
        else                     partitioner->physical_first_partition = partition;
        node_release(partitioner, prev);
    }

    // Try merging next
    fnd_par_partition* next = partition->next_physical;
    if (next && is_partition_free(next)) {
        remove_from_free_list(partitioner, next);
        partition->phys_size    += next->phys_size;
        partition->next_physical = next->next_physical;
        if (next->next_physical) next->next_physical->prev_physical = partition;
        else                     partitioner->physical_last_partition = partition;
        node_release(partitioner, next);
    }
}

// Finds free partition holding size bytes at align, NULL if none
static inline fnd_par_partition* find_free_partition_for_size(const fnd_par_partitioner* partitioner, size_t size, size_t align) {
    // 1. O(1) - smallest size class that can hold size, take its head if its offset happens to align.
    //    Always succeeds for align 1, gives the tightest fit.
    fnd_par_partition* part = first_free_from(partitioner, binmap_up(size));
    if (!part) goto _fallback_down_bin; // Nothing >= size above, only size's own bin may still fit
    if (partition_fits(part, size, align)) return part;

    // 2. O(1) - any partition >= size + align - 1 fits, whatever its offset
    if (size <= SIZE_MAX - (align - 1)) {
        part = first_free_from(partitioner, binmap_up(size + (align - 1)));
        if (part) return part;
    }

    // 3. O(free partitions) - check every partition in bins that may hold partitions >= size.
    //    Bins below binmap_down(size) are too small, bins found empty above are skipped by bitmaps.
_fallback_down_bin: {
    locant lo = binmap_down(size);
    size_t major_bins_bitmap = partitioner->major_bins_free_bitmap & (~(size_t)0 << lo.major_bin_index);
    while (major_bins_bitmap) {
        size_t major = bit_scan_lsb(major_bins_bitmap); major_bins_bitmap &= major_bins_bitmap - 1;
        size_t minor_bins_bitmap = partitioner->minor_bins_free_bitmaps[major];
        if (major == lo.major_bin_index) minor_bins_bitmap &= ~(size_t)0 << lo.minor_bin_index;
        while (minor_bins_bitmap) {
            size_t minor = bit_scan_lsb(minor_bins_bitmap); minor_bins_bitmap &= minor_bins_bitmap - 1;
            for (part = partitioner->minor_bins_free_partitions[major][minor]; part; part = part->next_free) {
                if (partition_fits(part, size, align)) return part;
            }
        }
    }
    return NULL; // No free partition fits
}
}

// Given free partition (already removed from free list) and its required params, trims align padding
// and extra space. Trimmed bytes >= MINIMAL_ALLOC become free partitions, smaller ones stay in
// this partition's physical region, so they come back on free.
// Fails only if trimmed partition nodes fail to allocate - then partition is untouched and shall return to free list
static inline int trim_partition(fnd_par_partitioner* partitioner, fnd_par_partition* partition, size_t size, size_t align) {
    size_t trim_begin   = align_pad(partition->phys_offset, align);
    size_t final_offset = partition->phys_offset + trim_begin;
    size_t trim_end     = partition->phys_size - trim_begin - size;

    // Allocate partitions
    fnd_par_partition* begin = NULL, *end = NULL;
    if (trim_begin >= MINIMAL_ALLOC) {
        begin = node_acquire(partitioner);
        if (!begin) return 0;
    }
    if (trim_end >= MINIMAL_ALLOC) {
        end = node_acquire(partitioner);
        if (!end) {node_release(partitioner, begin); return 0;}
    }

    // Neighbours of free partition are used, so trimmed partitions need no merging
    // Setup and physically link begin partition
    if (begin) {
        begin->phys_offset   = partition->phys_offset;
        begin->phys_size     = trim_begin;
        begin->prev_physical = partition->prev_physical;
        begin->next_physical = partition;
        if (partition->prev_physical) partition->prev_physical->next_physical = begin;
        else                          partitioner->physical_first_partition   = begin;
        partition->prev_physical = begin;
        partition->phys_offset  += trim_begin;
        partition->phys_size    -= trim_begin;
        push_to_free_list(partitioner, begin);
    }

    // Setup and physically link end partition
    if (end) {
        end->phys_offset   = final_offset + size;
        end->phys_size     = trim_end;
        end->prev_physical = partition;
        end->next_physical = partition->next_physical;
        if (partition->next_physical) partition->next_physical->prev_physical = end;
        else                          partitioner->physical_last_partition    = end;
        partition->next_physical = end;
        partition->phys_size    -= trim_end;
        push_to_free_list(partitioner, end);
    }

    // Update partition
    partition->offset = final_offset;
    partition->size   = size;
    return 1;
}

// ===========================
// API

fnd_par_status fnd_par_create_partitioner(fnd_par_partitioner** out, const fnd_par_partitioner_create_info* info) {
    if (!out)                                       return fnd_par_status_err_invalid_argument;
    *out = NULL;
    if (!info || info->memory_bytes < MINIMAL_ALLOC) return fnd_par_status_err_invalid_argument;

    fnd_par_partitioner* partitioner = calloc(1, sizeof(fnd_par_partitioner));
    fnd_par_partition*   partition   = calloc(1, sizeof(fnd_par_partition));
    if (!partitioner || !partition) {
        free(partitioner); free(partition); return fnd_par_status_err_out_of_host_memory;
    }

    partition->phys_offset = 0;
    partition->phys_size   = info->memory_bytes;
    mark_partition_free(partition);

    partitioner->memory_bytes             = info->memory_bytes;
    partitioner->physical_first_partition = partition;
    partitioner->physical_last_partition  = partition;
    push_to_free_list(partitioner, partition);

    *out = partitioner;
    return fnd_par_status_ok;
}

fnd_par_status fnd_par_partitioner_grow(fnd_par_partitioner* partitioner, size_t memory_bytes) {
    if (memory_bytes <  partitioner->memory_bytes) return fnd_par_status_err_invalid_argument;
    if (memory_bytes == partitioner->memory_bytes) return fnd_par_status_ok;

    fnd_par_partition* last  = partitioner->physical_last_partition;
    size_t             extra = memory_bytes - partitioner->memory_bytes;

    if (is_partition_free(last)) {
        // Extend free last partition
        remove_from_free_list(partitioner, last);
        last->phys_size += extra;
        push_to_free_list(partitioner, last);
    }
    else if (extra < MINIMAL_ALLOC) {
        // Too small to be free partition, becomes slack of used last partition
        last->phys_size += extra;
    }
    else {
        // Add partition with extra space at the end
        fnd_par_partition* extra_space = node_acquire(partitioner);
        if (!extra_space) return fnd_par_status_err_out_of_host_memory;
        extra_space->phys_offset   = partitioner->memory_bytes;
        extra_space->phys_size     = extra;
        extra_space->prev_physical = last;
        extra_space->next_physical = NULL;
        last->next_physical = extra_space;
        partitioner->physical_last_partition = extra_space;
        push_to_free_list(partitioner, extra_space);
    }

    partitioner->memory_bytes = memory_bytes;
    return fnd_par_status_ok;
}

void fnd_par_free_partitioner(fnd_par_partitioner* partitioner) {
    if (!partitioner) return;
    fnd_par_partition* part = partitioner->physical_first_partition;
    while (part) {
        fnd_par_partition* next = part->next_physical;
        free(part); part = next;
    }
    part = partitioner->node_cache;
    while (part) {
        fnd_par_partition* next = part->next_free;
        free(part); part = next;
    }
    free(partitioner);
}

fnd_par_status fnd_par_partitioner_alloc_partition(fnd_par_partitioner* partitioner, size_t required_size, size_t required_align, fnd_par_partition** out) {
    if (!out)                                       return fnd_par_status_err_invalid_argument;
    *out = NULL;
    if (required_size == 0)                         return fnd_par_status_err_invalid_argument;
    if (required_size > partitioner->memory_bytes)  return fnd_par_status_err_out_of_space;
    fnd_par_partition* part = NULL;

    // Apply minimum allocation size and alignment
    if (required_size  < MINIMAL_ALLOC) required_size = MINIMAL_ALLOC;
    if (required_align == 0)            required_align = 1;

    // Only offset 0 is aligned within memory - check only first partition
    if (required_align >= partitioner->memory_bytes) {
        part = partitioner->physical_first_partition;
        if (!is_partition_free(part) || part->phys_size < required_size) return fnd_par_status_err_out_of_space;
    }
    else {
        part = find_free_partition_for_size(partitioner, required_size, required_align);
        if (!part) return fnd_par_status_err_out_of_space;
    }

    // Take out of free list before trimming
    remove_from_free_list(partitioner, part);

    // Trim partition
    if (!trim_partition(partitioner, part, required_size, required_align)) {
        push_to_free_list(partitioner, part); return fnd_par_status_err_out_of_host_memory;
    }

    mark_partition_used(part);
    *out = part;
    return fnd_par_status_ok;
}

void fnd_par_partitioner_free_partition(fnd_par_partitioner* partitioner, fnd_par_partition* partition) {
    if (!partition) return;

    mark_partition_free(partition);
    merge_neighbour_free(partitioner, partition);
    push_to_free_list(partitioner, partition);
}

// ===========================
// Partition Queries

size_t fnd_par_partition_query_offset(fnd_par_partition* partition) {
    return partition->offset;
}

size_t fnd_par_partition_query_size(fnd_par_partition* partition) {
    return partition->size;
}

#endif
