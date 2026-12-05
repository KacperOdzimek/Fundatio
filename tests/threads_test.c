/*
Test for threads.h: API contract, statuses and contention of every primitive.
Run: gcc -std=c11 -Wall -Wextra -Wpedantic -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/threads_test.c -o threads_test -lpthread && ./threads_test
*/

#define FUNDATIO_THREADS_IMPL
#include "fundatio/platform/threads.h"
#include <stdio.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

#define WORKERS     8
#define ITERATIONS  20000

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// ===========================
// Thread

static FND_THR_THREAD_LOCAL int tls_value;

typedef struct thread_probe {
    uint64_t id;
    int      tls_seen;
} thread_probe;

static int probe_entry(void* user_data) {
    thread_probe* probe = user_data;
    probe->tls_seen = tls_value;            // fresh thread sees zero, not the main thread's value
    tls_value       = 7;
    probe->id       = fnd_thr_query_current_thread_id();
    return 42;
}

static int sleepy_entry(void* user_data) {
    fnd_thr_sleep_ms((uint64_t)(uintptr_t)user_data);
    return -3;
}

static fnd_thr_thread* self_thread;
static fnd_thr_status  self_join_status;
static fnd_thr_mutex*  self_gate;

static int self_join_entry(void* user_data) {
    (void)user_data;
    fnd_thr_mutex_lock(self_gate);          // wait until self_thread is published
    fnd_thr_mutex_unlock(self_gate);
    self_join_status = fnd_thr_thread_join(self_thread, NULL);
    return 0;
}

static void test_thread(void) {
    fnd_thr_thread* thread = (fnd_thr_thread*)1;

    // Parameter checks clear the out-param
    CHECK(fnd_thr_create_thread(NULL, &(fnd_thr_thread_create_info){.entry_point = probe_entry}) == fnd_thr_status_err_invalid_argument);
    CHECK(fnd_thr_create_thread(&thread, NULL) == fnd_thr_status_err_invalid_argument && thread == NULL);
    thread = (fnd_thr_thread*)1;
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){0}) == fnd_thr_status_err_invalid_argument && thread == NULL);
    thread = (fnd_thr_thread*)1;
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){.entry_point = probe_entry, .stack_size_bytes = SIZE_MAX})
          == fnd_thr_status_err_invalid_argument && thread == NULL);

    // Exit code, id and thread-local storage
    tls_value = 5;
    thread_probe probe = {0};
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){probe_entry, &probe, 0}) == fnd_thr_status_ok);
    int exit_code = 0;
    CHECK(fnd_thr_thread_join(thread, &exit_code) == fnd_thr_status_ok);
    CHECK(exit_code == 42 && probe.tls_seen == 0 && tls_value == 5);
    CHECK(probe.id == fnd_thr_thread_query_id(thread) && probe.id != fnd_thr_query_current_thread_id());

    // Second join and detach after join are state errors, out-param cleared
    exit_code = 1;
    CHECK(fnd_thr_thread_join(thread, &exit_code) == fnd_thr_status_err_invalid_state && exit_code == 0);
    CHECK(fnd_thr_thread_detach(thread) == fnd_thr_status_err_invalid_state);
    fnd_thr_free_thread(thread);

    // Small and odd stack sizes are rounded up, negative exit codes survive
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){sleepy_entry, (void*)(uintptr_t)1, 1}) == fnd_thr_status_ok);
    CHECK(fnd_thr_thread_join(thread, &exit_code) == fnd_thr_status_ok && exit_code == -3);
    fnd_thr_free_thread(thread);
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){sleepy_entry, NULL, 1024 * 1024 + 123}) == fnd_thr_status_ok);
    CHECK(fnd_thr_thread_join(thread, NULL) == fnd_thr_status_ok);
    fnd_thr_free_thread(thread);

    // Detach, then free while it still runs; join after detach is a state error
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){sleepy_entry, (void*)(uintptr_t)50, 0}) == fnd_thr_status_ok);
    CHECK(fnd_thr_thread_detach(thread) == fnd_thr_status_ok);
    CHECK(fnd_thr_thread_detach(thread) == fnd_thr_status_err_invalid_state);
    CHECK(fnd_thr_thread_join(thread, NULL) == fnd_thr_status_err_invalid_state);
    fnd_thr_free_thread(thread);

    // Free without join blocks until the thread finishes
    uint64_t begin = now_ms();
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){sleepy_entry, (void*)(uintptr_t)30, 0}) == fnd_thr_status_ok);
    fnd_thr_free_thread(thread);
    CHECK(now_ms() - begin >= 29);

    // Joining itself is a state error, not a deadlock
    CHECK(fnd_thr_create_mutex(&self_gate) == fnd_thr_status_ok);
    fnd_thr_mutex_lock(self_gate);
    CHECK(fnd_thr_create_thread(&self_thread, &(fnd_thr_thread_create_info){self_join_entry, NULL, 0}) == fnd_thr_status_ok);
    fnd_thr_mutex_unlock(self_gate);
    CHECK(fnd_thr_thread_join(self_thread, NULL) == fnd_thr_status_ok);
    CHECK(self_join_status == fnd_thr_status_err_invalid_state);
    fnd_thr_free_thread(self_thread);
    fnd_thr_free_mutex(self_gate);

    fnd_thr_free_thread(NULL);
}

// ===========================
// Mutex

typedef struct counter_shared {
    fnd_thr_mutex*  mutex;
    fnd_thr_rwlock* rwlock;
    uint64_t        value;
} counter_shared;

static int mutex_entry(void* user_data) {
    counter_shared* shared = user_data;
    for (int i = 0; i < ITERATIONS; i++) {
        if (i & 1) fnd_thr_mutex_lock(shared->mutex);
        else       while (!fnd_thr_mutex_trylock(shared->mutex)) fnd_thr_yield();
        shared->value++;
        fnd_thr_mutex_unlock(shared->mutex);
    }
    return 0;
}

static void run_workers(fnd_thr_entry_point entry, void* user_data) {
    fnd_thr_thread* threads[WORKERS];
    for (int i = 0; i < WORKERS; i++) CHECK(fnd_thr_create_thread(&threads[i], &(fnd_thr_thread_create_info){entry, user_data, 0}) == fnd_thr_status_ok);
    for (int i = 0; i < WORKERS; i++) { CHECK(fnd_thr_thread_join(threads[i], NULL) == fnd_thr_status_ok); fnd_thr_free_thread(threads[i]); }
}

static void test_mutex(void) {
    CHECK(fnd_thr_create_mutex(NULL) == fnd_thr_status_err_invalid_argument);

    counter_shared shared = {0};
    CHECK(fnd_thr_create_mutex(&shared.mutex) == fnd_thr_status_ok);

    // trylock fails while held, also from the holding thread (not recursive)
    fnd_thr_mutex_lock(shared.mutex);
    CHECK(!fnd_thr_mutex_trylock(shared.mutex));
    fnd_thr_mutex_unlock(shared.mutex);
    CHECK(fnd_thr_mutex_trylock(shared.mutex));
    fnd_thr_mutex_unlock(shared.mutex);

    run_workers(mutex_entry, &shared);
    CHECK(shared.value == (uint64_t)WORKERS * ITERATIONS);

    fnd_thr_free_mutex(shared.mutex);
    fnd_thr_free_mutex(NULL);
}

// ===========================
// Condition Variable

typedef struct queue_shared {
    fnd_thr_mutex* mutex;
    fnd_thr_cond*  cond;
    int            items;
    int            consumed;
    int            done;
} queue_shared;

static int consumer_entry(void* user_data) {
    queue_shared* shared = user_data;
    fnd_thr_mutex_lock(shared->mutex);
    for (;;) {
        while (shared->items == 0 && !shared->done) fnd_thr_cond_wait(shared->cond, shared->mutex);
        if (shared->items == 0) break;
        shared->items--;
        shared->consumed++;
    }
    fnd_thr_mutex_unlock(shared->mutex);
    return 0;
}

static void test_cond(void) {
    CHECK(fnd_thr_create_cond(NULL) == fnd_thr_status_err_invalid_argument);

    queue_shared shared = {0};
    CHECK(fnd_thr_create_mutex(&shared.mutex) == fnd_thr_status_ok);
    CHECK(fnd_thr_create_cond(&shared.cond) == fnd_thr_status_ok);

    // Timeouts: 0 polls, short waits time out after roughly their duration
    fnd_thr_mutex_lock(shared.mutex);
    CHECK(fnd_thr_cond_wait_for(shared.cond, shared.mutex, 0) == 0);
    uint64_t begin = now_ms();
    CHECK(fnd_thr_cond_wait_for(shared.cond, shared.mutex, 40) == 0);
    uint64_t elapsed = now_ms() - begin;
    CHECK(elapsed >= 39 && elapsed < 1000);
    fnd_thr_mutex_unlock(shared.mutex);

    // Producer and consumers
    fnd_thr_thread* threads[WORKERS];
    for (int i = 0; i < WORKERS; i++) CHECK(fnd_thr_create_thread(&threads[i], &(fnd_thr_thread_create_info){consumer_entry, &shared, 0}) == fnd_thr_status_ok);
    for (int i = 0; i < ITERATIONS; i++) {
        fnd_thr_mutex_lock(shared.mutex);
        shared.items++;
        fnd_thr_mutex_unlock(shared.mutex);
        fnd_thr_cond_signal(shared.cond);
    }
    fnd_thr_mutex_lock(shared.mutex);
    shared.done = 1;
    fnd_thr_mutex_unlock(shared.mutex);
    fnd_thr_cond_broadcast(shared.cond);
    for (int i = 0; i < WORKERS; i++) { CHECK(fnd_thr_thread_join(threads[i], NULL) == fnd_thr_status_ok); fnd_thr_free_thread(threads[i]); }
    CHECK(shared.consumed == ITERATIONS && shared.items == 0);

    fnd_thr_free_cond(shared.cond);
    fnd_thr_free_mutex(shared.mutex);
    fnd_thr_free_cond(NULL);
}

typedef struct wake_shared {
    fnd_thr_mutex* mutex;
    fnd_thr_cond*  cond;
    int            flag;
} wake_shared;

static int waker_entry(void* user_data) {
    wake_shared* shared = user_data;
    fnd_thr_sleep_ms(30);
    fnd_thr_mutex_lock(shared->mutex);
    shared->flag = 1;
    fnd_thr_mutex_unlock(shared->mutex);
    fnd_thr_cond_signal(shared->cond);
    return 0;
}

// UINT64_MAX timeout must not overflow into an immediate return
static void test_cond_huge_timeout(void) {
    wake_shared shared = {0};
    CHECK(fnd_thr_create_mutex(&shared.mutex) == fnd_thr_status_ok);
    CHECK(fnd_thr_create_cond(&shared.cond) == fnd_thr_status_ok);

    fnd_thr_thread* thread = NULL;
    fnd_thr_mutex_lock(shared.mutex);
    CHECK(fnd_thr_create_thread(&thread, &(fnd_thr_thread_create_info){waker_entry, &shared, 0}) == fnd_thr_status_ok);
    while (!shared.flag) CHECK(fnd_thr_cond_wait_for(shared.cond, shared.mutex, UINT64_MAX) || shared.flag);
    fnd_thr_mutex_unlock(shared.mutex);
    fnd_thr_free_thread(thread);

    fnd_thr_free_cond(shared.cond);
    fnd_thr_free_mutex(shared.mutex);
}

// ===========================
// Read-Write Lock

static int rwlock_entry(void* user_data) {
    counter_shared* shared = user_data;
    for (int i = 0; i < ITERATIONS; i++) {
        if (i % 4 == 0) {
            fnd_thr_rwlock_lock_write(shared->rwlock);
            shared->value += 2;
            fnd_thr_rwlock_unlock_write(shared->rwlock);
        }
        else {
            fnd_thr_rwlock_lock_read(shared->rwlock);
            CHECK(shared->value % 2 == 0);
            fnd_thr_rwlock_unlock_read(shared->rwlock);
        }
    }
    return 0;
}

static void test_rwlock(void) {
    CHECK(fnd_thr_create_rwlock(NULL) == fnd_thr_status_err_invalid_argument);

    counter_shared shared = {0};
    CHECK(fnd_thr_create_rwlock(&shared.rwlock) == fnd_thr_status_ok);

    // Readers share the lock
    fnd_thr_rwlock_lock_read(shared.rwlock);
    fnd_thr_rwlock_lock_read(shared.rwlock);
    fnd_thr_rwlock_unlock_read(shared.rwlock);
    fnd_thr_rwlock_unlock_read(shared.rwlock);

    run_workers(rwlock_entry, &shared);
    CHECK(shared.value == (uint64_t)WORKERS * (ITERATIONS / 4) * 2);

    fnd_thr_free_rwlock(shared.rwlock);
    fnd_thr_free_rwlock(NULL);
}

// ===========================
// Semaphore

typedef struct semaphore_shared {
    fnd_thr_semaphore* items;
    fnd_thr_semaphore* slots;
    fnd_thr_mutex*     mutex;
    int                inside;
    int                max_inside;
    int                consumed;
} semaphore_shared;

static int semaphore_entry(void* user_data) {
    semaphore_shared* shared = user_data;
    for (int i = 0; i < ITERATIONS / WORKERS; i++) {
        if (i & 1) fnd_thr_semaphore_wait(shared->slots);
        else       while (!fnd_thr_semaphore_wait_for(shared->slots, 1)) {}
        fnd_thr_mutex_lock(shared->mutex);
        shared->inside++;
        if (shared->inside > shared->max_inside) shared->max_inside = shared->inside;
        shared->consumed++;
        shared->inside--;
        fnd_thr_mutex_unlock(shared->mutex);
        CHECK(fnd_thr_semaphore_signal(shared->slots, 1) == fnd_thr_status_ok);
    }
    return 0;
}

static void test_semaphore(void) {
    fnd_thr_semaphore* semaphore = (fnd_thr_semaphore*)1;

    // Parameter checks clear the out-param
    CHECK(fnd_thr_create_semaphore(NULL, &(fnd_thr_semaphore_create_info){0}) == fnd_thr_status_err_invalid_argument);
    CHECK(fnd_thr_create_semaphore(&semaphore, NULL) == fnd_thr_status_err_invalid_argument && semaphore == NULL);
    semaphore = (fnd_thr_semaphore*)1;
    CHECK(fnd_thr_create_semaphore(&semaphore, &(fnd_thr_semaphore_create_info){3, 2}) == fnd_thr_status_err_invalid_argument && semaphore == NULL);
    CHECK(fnd_thr_create_semaphore(&semaphore, &(fnd_thr_semaphore_create_info){0, (uint32_t)FND_THR_SEMAPHORE_MAX_COUNT + 1})
          == fnd_thr_status_err_invalid_argument);

    // Counting, timeouts and the max_count limit
    CHECK(fnd_thr_create_semaphore(&semaphore, &(fnd_thr_semaphore_create_info){2, 3}) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_wait_for(semaphore, 0));
    CHECK(fnd_thr_semaphore_wait_for(semaphore, 0));
    CHECK(!fnd_thr_semaphore_wait_for(semaphore, 0));
    uint64_t begin = now_ms();
    CHECK(!fnd_thr_semaphore_wait_for(semaphore, 30));
    CHECK(now_ms() - begin >= 29);
    CHECK(fnd_thr_semaphore_signal(semaphore, 0) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_signal(semaphore, 4) == fnd_thr_status_err_limit_reached);
    CHECK(fnd_thr_semaphore_signal(semaphore, UINT32_MAX) == fnd_thr_status_err_limit_reached);
    CHECK(fnd_thr_semaphore_signal(semaphore, 2) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_signal(semaphore, 2) == fnd_thr_status_err_limit_reached);  // count unchanged
    CHECK(fnd_thr_semaphore_signal(semaphore, 1) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_signal(semaphore, 1) == fnd_thr_status_err_limit_reached);
    for (int i = 0; i < 3; i++) fnd_thr_semaphore_wait(semaphore);
    CHECK(!fnd_thr_semaphore_wait_for(semaphore, 0));
    fnd_thr_free_semaphore(semaphore);

    // Default max_count
    CHECK(fnd_thr_create_semaphore(&semaphore, &(fnd_thr_semaphore_create_info){0, 0}) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_signal(semaphore, FND_THR_SEMAPHORE_MAX_COUNT) == fnd_thr_status_ok);
    CHECK(fnd_thr_semaphore_signal(semaphore, 1) == fnd_thr_status_err_limit_reached);
    fnd_thr_free_semaphore(semaphore);

    // At most 3 workers inside at once
    semaphore_shared shared = {0};
    CHECK(fnd_thr_create_mutex(&shared.mutex) == fnd_thr_status_ok);
    CHECK(fnd_thr_create_semaphore(&shared.slots, &(fnd_thr_semaphore_create_info){3, 3}) == fnd_thr_status_ok);
    run_workers(semaphore_entry, &shared);
    CHECK(shared.consumed == (ITERATIONS / WORKERS) * WORKERS && shared.max_inside <= 3);
    fnd_thr_free_semaphore(shared.slots);
    fnd_thr_free_mutex(shared.mutex);

    fnd_thr_free_semaphore(NULL);
}

// ===========================
// Barrier

#define BARRIER_ROUNDS 200

typedef struct barrier_shared {
    fnd_thr_barrier* barrier;
    fnd_thr_mutex*   mutex;
    int              arrived[BARRIER_ROUNDS];
    int              serial[BARRIER_ROUNDS];
} barrier_shared;

static int barrier_entry(void* user_data) {
    barrier_shared* shared = user_data;
    for (int round = 0; round < BARRIER_ROUNDS; round++) {
        fnd_thr_mutex_lock(shared->mutex);
        shared->arrived[round]++;
        fnd_thr_mutex_unlock(shared->mutex);

        int serial = fnd_thr_barrier_wait(shared->barrier);

        // Everyone arrived before anyone passed
        fnd_thr_mutex_lock(shared->mutex);
        CHECK(shared->arrived[round] == WORKERS);
        if (serial) shared->serial[round]++;
        fnd_thr_mutex_unlock(shared->mutex);
    }
    return 0;
}

static void test_barrier(void) {
    fnd_thr_barrier* barrier = (fnd_thr_barrier*)1;
    CHECK(fnd_thr_create_barrier(NULL, &(fnd_thr_barrier_create_info){1}) == fnd_thr_status_err_invalid_argument);
    CHECK(fnd_thr_create_barrier(&barrier, NULL) == fnd_thr_status_err_invalid_argument && barrier == NULL);
    barrier = (fnd_thr_barrier*)1;
    CHECK(fnd_thr_create_barrier(&barrier, &(fnd_thr_barrier_create_info){0}) == fnd_thr_status_err_invalid_argument && barrier == NULL);
    CHECK(fnd_thr_create_barrier(&barrier, &(fnd_thr_barrier_create_info){(uint32_t)INT32_MAX + 1}) == fnd_thr_status_err_invalid_argument);

    // Single participant never blocks and is always serial
    CHECK(fnd_thr_create_barrier(&barrier, &(fnd_thr_barrier_create_info){1}) == fnd_thr_status_ok);
    CHECK(fnd_thr_barrier_wait(barrier) && fnd_thr_barrier_wait(barrier));
    fnd_thr_free_barrier(barrier);

    barrier_shared* shared = calloc(1, sizeof(barrier_shared));
    CHECK(shared);
    CHECK(fnd_thr_create_mutex(&shared->mutex) == fnd_thr_status_ok);
    CHECK(fnd_thr_create_barrier(&shared->barrier, &(fnd_thr_barrier_create_info){WORKERS}) == fnd_thr_status_ok);
    run_workers(barrier_entry, shared);
    for (int round = 0; round < BARRIER_ROUNDS; round++) CHECK(shared->serial[round] == 1);
    fnd_thr_free_barrier(shared->barrier);
    fnd_thr_free_mutex(shared->mutex);
    free(shared);

    fnd_thr_free_barrier(NULL);
}

// ===========================
// Misc

static void test_misc(void) {
    CHECK(fnd_thr_query_hardware_concurrency() >= 1);
    CHECK(fnd_thr_query_current_thread_id() == fnd_thr_query_current_thread_id());

    uint64_t begin = now_ms();
    fnd_thr_sleep_ms(0);
    fnd_thr_sleep_ms(25);
    uint64_t elapsed = now_ms() - begin;
    CHECK(elapsed >= 24 && elapsed < 1000);
    fnd_thr_yield();
}

int main(void) {
    test_thread();
    test_mutex();
    test_cond();
    test_cond_huge_timeout();
    test_rwlock();
    test_semaphore();
    test_barrier();
    test_misc();
    printf("threads_test: all passed (%u hardware threads)\n", fnd_thr_query_hardware_concurrency());
    return 0;
}
