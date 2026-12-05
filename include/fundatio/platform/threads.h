/*
----------------------------------------------------------------
Contents:
This file provides cross-platform C11 threading primitives: thread, mutex, condition variable,
read-write lock, semaphore, and barrier objects. Each primitive wraps the native OS backend (win32 or pthreads).

----------------------------------------------------------------
Code info:
- fnd_thr prefix
- FUNDATIO_THREADS_IMPL macro to build
- Linux: needs POSIX 2008 (_POSIX_C_SOURCE >= 200809L or _DEFAULT_SOURCE) before the first libc header.
  Included first in the implementation file, this header defines _DEFAULT_SOURCE itself.
- Windows: Windows 8 or newer (SYNCHRONIZATION_BARRIER)

----------------------------------------------------------------
Usage:
- Fill the matching create info struct, create the object, use it, then free it
- fnd_thr_create_thread begins execution immediately, before the call returns

----------------------------------------------------------------
Failure:
- Fallible functions return fnd_thr_status, out-params are cleared first so failure leaves them NULL / 0
- Object handles are trusted, parameters are checked
- Lock, unlock, wait and signal of correctly used objects cannot fail and return nothing
- Timed waits and trylock return non-zero when they acquired or were woken, timing out is not an error

----------------------------------------------------------------
Notes:
- Mutexes are not recursive: locking a mutex the thread already holds deadlocks on every OS
- Objects must not be freed while another thread uses them
- Freeing a thread that was neither joined nor detached joins it first (blocks until it finishes);
  freed from its own thread, it is detached instead
- A detached thread can be freed at any time; the running thread never touches the object
- Free a barrier only after every participant has returned from fnd_thr_barrier_wait
- Condition waits may wake spuriously, recheck the predicate
- timeout_ms of 0 in a *_wait_for call polls once and returns immediately
- Timeouts are capped at ~68 years, so UINT64_MAX can be used as "effectively forever"
*/

#if defined(FUNDATIO_THREADS_IMPL) && defined(__linux__)
    #if !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
        #define _DEFAULT_SOURCE // must come before the first libc header, see "Code info"
    #endif
#endif

#ifndef FUNDATIO_THREADS_H
#define FUNDATIO_THREADS_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

#include <stddef.h>
#include <stdint.h>

// ===========================
// Status

typedef enum fnd_thr_status {
    fnd_thr_status_ok = 0,

    // Caller
    fnd_thr_status_err_invalid_argument,    // parameter breaks the documented contract
    fnd_thr_status_err_invalid_state,       // join of a joined, detached or the calling thread

    // Resources
    fnd_thr_status_err_out_of_host_memory,
    fnd_thr_status_err_limit_reached,       // OS thread limit, or semaphore count above max_count

    // Runtime
    fnd_thr_status_err_platform,            // any other OS failure
} fnd_thr_status;

// ===========================
// Thread-Local Storage

#define FND_THR_THREAD_LOCAL _Thread_local

// ===========================
// Thread

typedef int (*fnd_thr_entry_point)(void* user_data);

typedef struct fnd_thr_thread_create_info {
    fnd_thr_entry_point entry_point;
    void*               user_data;
    size_t              stack_size_bytes;   // 0 = platform default
} fnd_thr_thread_create_info;

typedef struct fnd_thr_thread fnd_thr_thread;
fnd_thr_status fnd_thr_create_thread(fnd_thr_thread** thread, const fnd_thr_thread_create_info* info);
void fnd_thr_free_thread(fnd_thr_thread*);  // joins first unless joined or detached, see Notes

fnd_thr_status fnd_thr_thread_join  (fnd_thr_thread*, int* out_exit_code);  // null-able out_exit_code
fnd_thr_status fnd_thr_thread_detach(fnd_thr_thread*);
uint64_t       fnd_thr_thread_query_id(fnd_thr_thread*);                    // equals fnd_thr_query_current_thread_id inside it

// ===========================
// Mutex

typedef struct fnd_thr_mutex fnd_thr_mutex;
fnd_thr_status fnd_thr_create_mutex(fnd_thr_mutex** mutex);
void fnd_thr_free_mutex(fnd_thr_mutex*);

void fnd_thr_mutex_lock   (fnd_thr_mutex*);
int  fnd_thr_mutex_trylock(fnd_thr_mutex*);     // non-zero when acquired
void fnd_thr_mutex_unlock (fnd_thr_mutex*);     // only by the holding thread

// ===========================
// Condition Variable

typedef struct fnd_thr_cond fnd_thr_cond;
fnd_thr_status fnd_thr_create_cond(fnd_thr_cond** cond);
void fnd_thr_free_cond(fnd_thr_cond*);

// mutex must be held, it is released while waiting and held again on return
void fnd_thr_cond_wait     (fnd_thr_cond*, fnd_thr_mutex*);
int  fnd_thr_cond_wait_for (fnd_thr_cond*, fnd_thr_mutex*, uint64_t timeout_ms);  // non-zero when woken, 0 when timed out
void fnd_thr_cond_signal   (fnd_thr_cond*);
void fnd_thr_cond_broadcast(fnd_thr_cond*);

// ===========================
// Read-Write Lock

typedef struct fnd_thr_rwlock fnd_thr_rwlock;
fnd_thr_status fnd_thr_create_rwlock(fnd_thr_rwlock** rwlock);
void fnd_thr_free_rwlock(fnd_thr_rwlock*);

void fnd_thr_rwlock_lock_read   (fnd_thr_rwlock*);
void fnd_thr_rwlock_lock_write  (fnd_thr_rwlock*);
void fnd_thr_rwlock_unlock_read (fnd_thr_rwlock*);
void fnd_thr_rwlock_unlock_write(fnd_thr_rwlock*);

// ===========================
// Semaphore

#define FND_THR_SEMAPHORE_MAX_COUNT INT32_MAX   // native ceiling shared by every backend

typedef struct fnd_thr_semaphore_create_info {
    uint32_t initial_count;     // at most max_count
    uint32_t max_count;         // 0 = FND_THR_SEMAPHORE_MAX_COUNT, at most FND_THR_SEMAPHORE_MAX_COUNT
} fnd_thr_semaphore_create_info;

typedef struct fnd_thr_semaphore fnd_thr_semaphore;
fnd_thr_status fnd_thr_create_semaphore(fnd_thr_semaphore** semaphore, const fnd_thr_semaphore_create_info* info);
void fnd_thr_free_semaphore(fnd_thr_semaphore*);

void fnd_thr_semaphore_wait    (fnd_thr_semaphore*);
int  fnd_thr_semaphore_wait_for(fnd_thr_semaphore*, uint64_t timeout_ms);       // non-zero when acquired, 0 when timed out

// err_limit_reached when the count would pass max_count, count is unchanged then
fnd_thr_status fnd_thr_semaphore_signal(fnd_thr_semaphore*, uint32_t count);

// ===========================
// Barrier

typedef struct fnd_thr_barrier_create_info {
    uint32_t participant_count;     // 1 to INT32_MAX
} fnd_thr_barrier_create_info;

typedef struct fnd_thr_barrier fnd_thr_barrier;
fnd_thr_status fnd_thr_create_barrier(fnd_thr_barrier** barrier, const fnd_thr_barrier_create_info* info);
void fnd_thr_free_barrier(fnd_thr_barrier*);

int fnd_thr_barrier_wait(fnd_thr_barrier*);     // non-zero for exactly one participant per round

// ===========================
// Misc

void     fnd_thr_sleep_ms(uint64_t milliseconds);
void     fnd_thr_yield(void);
uint64_t fnd_thr_query_current_thread_id(void);
uint32_t fnd_thr_query_hardware_concurrency(void);   // at least 1

#endif // FUNDATIO_THREADS_H

#if defined(FUNDATIO_THREADS_IMPL) && !defined(FUNDATIO_THREADS_IMPL_INCLUDED)
#define FUNDATIO_THREADS_IMPL_INCLUDED

#include <stdlib.h>
#include <limits.h>

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <process.h>
    #include <errno.h>
#else
    #include <pthread.h>
    #include <sched.h>
    #include <time.h>
    #include <unistd.h>
    #include <errno.h>
#endif

// ===========================
// Helpers

#define FND_THR__MAX_TIMEOUT_SEC 0x7FFFFFFFu // ~68 years, keeps every backend overflow-free

static fnd_thr_status fnd_thr__status_from_errno(int error) {
    switch (error) {
    case 0:                 return fnd_thr_status_ok;
    case ENOMEM:            return fnd_thr_status_err_out_of_host_memory;
    case EAGAIN:            return fnd_thr_status_err_limit_reached;
    case EINVAL:            return fnd_thr_status_err_invalid_argument;
    case EDEADLK: case ESRCH: return fnd_thr_status_err_invalid_state;
    default:                return fnd_thr_status_err_platform;
    }
}

#if defined(_WIN32)
static DWORD fnd_thr__win32_timeout(uint64_t timeout_ms) {
    // INFINITE (0xFFFFFFFF) must never come out of a finite timeout, nor may it wrap around
    return timeout_ms < (uint64_t)INFINITE ? (DWORD)timeout_ms : INFINITE - 1;
}

static fnd_thr_status fnd_thr__status_from_win32(DWORD error) {
    switch (error) {
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY:   return fnd_thr_status_err_out_of_host_memory;
    case ERROR_TOO_MANY_POSTS:                              return fnd_thr_status_err_limit_reached;
    case ERROR_INVALID_PARAMETER:                           return fnd_thr_status_err_invalid_argument;
    default:                                                return fnd_thr_status_err_platform;
    }
}
#else
// condition variables wait on CLOCK_MONOTONIC so timeouts ignore wall-clock changes;
// macOS has no pthread_condattr_setclock, so it stays on CLOCK_REALTIME
static int fnd_thr__posix_cond_init(pthread_cond_t* cond) {
#if defined(__APPLE__)
    return pthread_cond_init(cond, NULL);
#else
    pthread_condattr_t attr;
    int result = pthread_condattr_init(&attr);
    if (result != 0) return result;
    result = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (result == 0) result = pthread_cond_init(cond, &attr);
    pthread_condattr_destroy(&attr);
    return result;
#endif
}

static void fnd_thr__posix_deadline(struct timespec* ts, uint64_t timeout_ms) {
#if defined(__APPLE__)
    clock_gettime(CLOCK_REALTIME, ts);
#else
    clock_gettime(CLOCK_MONOTONIC, ts);
#endif
    const time_t max_sec = (time_t)(((uint64_t)1 << (sizeof(time_t) * 8 - 1)) - 1);

    uint64_t sec  = timeout_ms / 1000;
    long     nsec = ts->tv_nsec + (long)((timeout_ms % 1000) * 1000000);
    if (nsec >= 1000000000) { nsec -= 1000000000; sec += 1; }
    if (sec > FND_THR__MAX_TIMEOUT_SEC) sec = FND_THR__MAX_TIMEOUT_SEC;

    ts->tv_nsec = nsec;
    ts->tv_sec  = (sec > (uint64_t)(max_sec - ts->tv_sec)) ? max_sec : ts->tv_sec + (time_t)sec;
}
#endif

// ===========================
// Thread

struct fnd_thr_thread {
#if defined(_WIN32)
    HANDLE   handle;
    uint64_t id;
#else
    pthread_t handle;
#endif
    int joined_or_detached;
};

// owned by the new thread, which frees it on start; the exit code travels back through
// the native thread return value, so the thread never touches fnd_thr_thread
// (that object may already be freed if it was detached)
typedef struct fnd_thr__thread_start {
    fnd_thr_entry_point entry_point;
    void*               user_data;
} fnd_thr__thread_start;

#if defined(_WIN32)
static unsigned __stdcall fnd_thr__win32_trampoline(void* param) {
    fnd_thr__thread_start start = *(fnd_thr__thread_start*)param;
    free(param);
    return (unsigned)start.entry_point(start.user_data);
}
#else
static void* fnd_thr__posix_trampoline(void* param) {
    fnd_thr__thread_start start = *(fnd_thr__thread_start*)param;
    free(param);
    return (void*)(intptr_t)start.entry_point(start.user_data);
}

// stack size rounded up to the minimum and to whole pages, which some targets require
static int fnd_thr__posix_set_stack_size(pthread_attr_t* attr, size_t stack_size_bytes) {
#if defined(PTHREAD_STACK_MIN)
    if (stack_size_bytes < (size_t)PTHREAD_STACK_MIN) stack_size_bytes = (size_t)PTHREAD_STACK_MIN;
#endif
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size > 0) {
        size_t page = (size_t)page_size;
        if (stack_size_bytes > SIZE_MAX - (page - 1)) return EINVAL;
        stack_size_bytes = (stack_size_bytes + page - 1) / page * page;
    }
    return pthread_attr_setstacksize(attr, stack_size_bytes);
}
#endif

fnd_thr_status fnd_thr_create_thread(fnd_thr_thread** out, const fnd_thr_thread_create_info* info) {
    if (!out)                       return fnd_thr_status_err_invalid_argument;
    *out = NULL;
    if (!info || !info->entry_point) return fnd_thr_status_err_invalid_argument;
#if defined(_WIN32)
    if (info->stack_size_bytes > UINT_MAX) return fnd_thr_status_err_invalid_argument;
#endif

    fnd_thr_thread*        thread = calloc(1, sizeof(fnd_thr_thread));
    fnd_thr__thread_start* start  = malloc(sizeof(fnd_thr__thread_start));
    if (!thread || !start) { free(thread); free(start); return fnd_thr_status_err_out_of_host_memory; }
    *start = (fnd_thr__thread_start){info->entry_point, info->user_data};

    fnd_thr_status status;
#if defined(_WIN32)
    unsigned int win32_id = 0;
    thread->handle = (HANDLE)_beginthreadex(NULL, (unsigned int)info->stack_size_bytes, fnd_thr__win32_trampoline, start, 0, &win32_id);
    status = thread->handle ? fnd_thr_status_ok : fnd_thr__status_from_errno(errno);
    thread->id = (uint64_t)win32_id;
#else
    pthread_attr_t attr;
    int result = pthread_attr_init(&attr);
    if (result == 0) {
        if (info->stack_size_bytes > 0) result = fnd_thr__posix_set_stack_size(&attr, info->stack_size_bytes);
        if (result == 0) result = pthread_create(&thread->handle, &attr, fnd_thr__posix_trampoline, start);
        pthread_attr_destroy(&attr);
    }
    status = fnd_thr__status_from_errno(result);
#endif

    if (status) {
        free(start); // the thread never started
        free(thread);
        return status;
    }
    *out = thread;
    return fnd_thr_status_ok;
}

static int fnd_thr__is_current(const fnd_thr_thread* thread) {
#if defined(_WIN32)
    return thread->id == (uint64_t)GetCurrentThreadId();
#else
    return pthread_equal(thread->handle, pthread_self());
#endif
}

void fnd_thr_free_thread(fnd_thr_thread* thread) {
    if (!thread) return;
    if (!thread->joined_or_detached && fnd_thr_thread_join(thread, NULL)) fnd_thr_thread_detach(thread); // see Notes
    free(thread);
}

fnd_thr_status fnd_thr_thread_join(fnd_thr_thread* thread, int* out_exit_code) {
    if (out_exit_code) *out_exit_code = 0;
    if (thread->joined_or_detached || fnd_thr__is_current(thread)) return fnd_thr_status_err_invalid_state;

    int exit_code = 0;
#if defined(_WIN32)
    if (WaitForSingleObject(thread->handle, INFINITE) != WAIT_OBJECT_0) return fnd_thr__status_from_win32(GetLastError());
    DWORD win32_exit_code = 0;
    if (GetExitCodeThread(thread->handle, &win32_exit_code)) exit_code = (int)win32_exit_code;
    CloseHandle(thread->handle);
    thread->handle = NULL;
#else
    void* exit_value = NULL;
    int   result     = pthread_join(thread->handle, &exit_value);
    if (result != 0) return fnd_thr__status_from_errno(result);
    exit_code = (int)(intptr_t)exit_value;
#endif
    thread->joined_or_detached = 1;
    if (out_exit_code) *out_exit_code = exit_code;
    return fnd_thr_status_ok;
}

fnd_thr_status fnd_thr_thread_detach(fnd_thr_thread* thread) {
    if (thread->joined_or_detached) return fnd_thr_status_err_invalid_state;
#if defined(_WIN32)
    if (!CloseHandle(thread->handle)) return fnd_thr__status_from_win32(GetLastError());
    thread->handle = NULL;
#else
    int result = pthread_detach(thread->handle);
    if (result != 0) return fnd_thr__status_from_errno(result);
#endif
    thread->joined_or_detached = 1;
    return fnd_thr_status_ok;
}

uint64_t fnd_thr_thread_query_id(fnd_thr_thread* thread) {
#if defined(_WIN32)
    return thread->id;
#else
    return (uint64_t)(uintptr_t)thread->handle;
#endif
}

// ===========================
// Mutex

struct fnd_thr_mutex {
#if defined(_WIN32)
    SRWLOCK handle;
#else
    pthread_mutex_t handle;
#endif
};

fnd_thr_status fnd_thr_create_mutex(fnd_thr_mutex** out) {
    if (!out) return fnd_thr_status_err_invalid_argument;
    *out = NULL;

    fnd_thr_mutex* mutex = malloc(sizeof(fnd_thr_mutex));
    if (!mutex) return fnd_thr_status_err_out_of_host_memory;
#if defined(_WIN32)
    InitializeSRWLock(&mutex->handle);
#else
    int result = pthread_mutex_init(&mutex->handle, NULL);
    if (result != 0) { free(mutex); return fnd_thr__status_from_errno(result); }
#endif
    *out = mutex;
    return fnd_thr_status_ok;
}

void fnd_thr_free_mutex(fnd_thr_mutex* mutex) {
    if (!mutex) return;
#if !defined(_WIN32)
    pthread_mutex_destroy(&mutex->handle);
#endif
    free(mutex);
}

void fnd_thr_mutex_lock(fnd_thr_mutex* mutex) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&mutex->handle);
#else
    pthread_mutex_lock(&mutex->handle);
#endif
}

int fnd_thr_mutex_trylock(fnd_thr_mutex* mutex) {
#if defined(_WIN32)
    return TryAcquireSRWLockExclusive(&mutex->handle) != 0;
#else
    return pthread_mutex_trylock(&mutex->handle) == 0;
#endif
}

void fnd_thr_mutex_unlock(fnd_thr_mutex* mutex) {
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&mutex->handle);
#else
    pthread_mutex_unlock(&mutex->handle);
#endif
}

// ===========================
// Condition Variable

struct fnd_thr_cond {
#if defined(_WIN32)
    CONDITION_VARIABLE handle;
#else
    pthread_cond_t handle;
#endif
};

fnd_thr_status fnd_thr_create_cond(fnd_thr_cond** out) {
    if (!out) return fnd_thr_status_err_invalid_argument;
    *out = NULL;

    fnd_thr_cond* cond = malloc(sizeof(fnd_thr_cond));
    if (!cond) return fnd_thr_status_err_out_of_host_memory;
#if defined(_WIN32)
    InitializeConditionVariable(&cond->handle);
#else
    int result = fnd_thr__posix_cond_init(&cond->handle);
    if (result != 0) { free(cond); return fnd_thr__status_from_errno(result); }
#endif
    *out = cond;
    return fnd_thr_status_ok;
}

void fnd_thr_free_cond(fnd_thr_cond* cond) {
    if (!cond) return;
#if !defined(_WIN32)
    pthread_cond_destroy(&cond->handle);
#endif
    free(cond);
}

void fnd_thr_cond_wait(fnd_thr_cond* cond, fnd_thr_mutex* mutex) {
#if defined(_WIN32)
    SleepConditionVariableSRW(&cond->handle, &mutex->handle, INFINITE, 0);
#else
    pthread_cond_wait(&cond->handle, &mutex->handle);
#endif
}

int fnd_thr_cond_wait_for(fnd_thr_cond* cond, fnd_thr_mutex* mutex, uint64_t timeout_ms) {
#if defined(_WIN32)
    return SleepConditionVariableSRW(&cond->handle, &mutex->handle, fnd_thr__win32_timeout(timeout_ms), 0) != 0;
#else
    struct timespec ts;
    fnd_thr__posix_deadline(&ts, timeout_ms);
    return pthread_cond_timedwait(&cond->handle, &mutex->handle, &ts) == 0;
#endif
}

void fnd_thr_cond_signal(fnd_thr_cond* cond) {
#if defined(_WIN32)
    WakeConditionVariable(&cond->handle);
#else
    pthread_cond_signal(&cond->handle);
#endif
}

void fnd_thr_cond_broadcast(fnd_thr_cond* cond) {
#if defined(_WIN32)
    WakeAllConditionVariable(&cond->handle);
#else
    pthread_cond_broadcast(&cond->handle);
#endif
}

// ===========================
// Read-Write Lock

struct fnd_thr_rwlock {
#if defined(_WIN32)
    SRWLOCK handle;
#else
    pthread_rwlock_t handle;
#endif
};

fnd_thr_status fnd_thr_create_rwlock(fnd_thr_rwlock** out) {
    if (!out) return fnd_thr_status_err_invalid_argument;
    *out = NULL;

    fnd_thr_rwlock* rwlock = malloc(sizeof(fnd_thr_rwlock));
    if (!rwlock) return fnd_thr_status_err_out_of_host_memory;
#if defined(_WIN32)
    InitializeSRWLock(&rwlock->handle);
#else
    int result = pthread_rwlock_init(&rwlock->handle, NULL);
    if (result != 0) { free(rwlock); return fnd_thr__status_from_errno(result); }
#endif
    *out = rwlock;
    return fnd_thr_status_ok;
}

void fnd_thr_free_rwlock(fnd_thr_rwlock* rwlock) {
    if (!rwlock) return;
#if !defined(_WIN32)
    pthread_rwlock_destroy(&rwlock->handle);
#endif
    free(rwlock);
}

void fnd_thr_rwlock_lock_read(fnd_thr_rwlock* rwlock) {
#if defined(_WIN32)
    AcquireSRWLockShared(&rwlock->handle);
#else
    pthread_rwlock_rdlock(&rwlock->handle);
#endif
}

void fnd_thr_rwlock_lock_write(fnd_thr_rwlock* rwlock) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&rwlock->handle);
#else
    pthread_rwlock_wrlock(&rwlock->handle);
#endif
}

void fnd_thr_rwlock_unlock_read(fnd_thr_rwlock* rwlock) {
#if defined(_WIN32)
    ReleaseSRWLockShared(&rwlock->handle);
#else
    pthread_rwlock_unlock(&rwlock->handle);
#endif
}

void fnd_thr_rwlock_unlock_write(fnd_thr_rwlock* rwlock) {
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&rwlock->handle);
#else
    pthread_rwlock_unlock(&rwlock->handle);
#endif
}

// ===========================
// Semaphore
// win32 uses the native kernel semaphore; posix uses a mutex+cond counter,
// since unnamed sem_t timed-waits are not reliably portable (notably on macOS)

struct fnd_thr_semaphore {
#if defined(_WIN32)
    HANDLE handle;
#else
    pthread_mutex_t mutex;
    pthread_cond_t  cond;
    uint32_t        count;      // never above max_count
    uint32_t        max_count;
#endif
};

fnd_thr_status fnd_thr_create_semaphore(fnd_thr_semaphore** out, const fnd_thr_semaphore_create_info* info) {
    if (!out)  return fnd_thr_status_err_invalid_argument;
    *out = NULL;
    if (!info) return fnd_thr_status_err_invalid_argument;

    uint32_t max_count = info->max_count ? info->max_count : FND_THR_SEMAPHORE_MAX_COUNT;
    if (max_count > FND_THR_SEMAPHORE_MAX_COUNT || info->initial_count > max_count) return fnd_thr_status_err_invalid_argument;

    fnd_thr_semaphore* semaphore = malloc(sizeof(fnd_thr_semaphore));
    if (!semaphore) return fnd_thr_status_err_out_of_host_memory;

#if defined(_WIN32)
    semaphore->handle = CreateSemaphoreW(NULL, (LONG)info->initial_count, (LONG)max_count, NULL);
    if (!semaphore->handle) { DWORD e = GetLastError(); free(semaphore); return fnd_thr__status_from_win32(e); }
#else
    int result = pthread_mutex_init(&semaphore->mutex, NULL);
    if (result != 0) { free(semaphore); return fnd_thr__status_from_errno(result); }
    result = fnd_thr__posix_cond_init(&semaphore->cond);
    if (result != 0) { pthread_mutex_destroy(&semaphore->mutex); free(semaphore); return fnd_thr__status_from_errno(result); }
    semaphore->count     = info->initial_count;
    semaphore->max_count = max_count;
#endif

    *out = semaphore;
    return fnd_thr_status_ok;
}

void fnd_thr_free_semaphore(fnd_thr_semaphore* semaphore) {
    if (!semaphore) return;
#if defined(_WIN32)
    CloseHandle(semaphore->handle);
#else
    pthread_cond_destroy(&semaphore->cond);
    pthread_mutex_destroy(&semaphore->mutex);
#endif
    free(semaphore);
}

void fnd_thr_semaphore_wait(fnd_thr_semaphore* semaphore) {
#if defined(_WIN32)
    WaitForSingleObject(semaphore->handle, INFINITE);
#else
    pthread_mutex_lock(&semaphore->mutex);
    while (semaphore->count == 0) pthread_cond_wait(&semaphore->cond, &semaphore->mutex);
    semaphore->count--;
    pthread_mutex_unlock(&semaphore->mutex);
#endif
}

int fnd_thr_semaphore_wait_for(fnd_thr_semaphore* semaphore, uint64_t timeout_ms) {
#if defined(_WIN32)
    return WaitForSingleObject(semaphore->handle, fnd_thr__win32_timeout(timeout_ms)) == WAIT_OBJECT_0;
#else
    struct timespec ts;
    fnd_thr__posix_deadline(&ts, timeout_ms);

    pthread_mutex_lock(&semaphore->mutex);
    int result = 0;
    while (semaphore->count == 0 && result == 0) {
        result = pthread_cond_timedwait(&semaphore->cond, &semaphore->mutex, &ts);
    }
    // re-check after a timeout: a signal that raced the timeout must still be consumed,
    // otherwise its wakeup is lost and other waiters sleep while count > 0
    int acquired = semaphore->count > 0;
    if (acquired) semaphore->count--;
    pthread_mutex_unlock(&semaphore->mutex);
    return acquired;
#endif
}

fnd_thr_status fnd_thr_semaphore_signal(fnd_thr_semaphore* semaphore, uint32_t count) {
    if (count == 0)                             return fnd_thr_status_ok;
    if (count > FND_THR_SEMAPHORE_MAX_COUNT)    return fnd_thr_status_err_limit_reached;
#if defined(_WIN32)
    if (!ReleaseSemaphore(semaphore->handle, (LONG)count, NULL)) return fnd_thr__status_from_win32(GetLastError());
#else
    pthread_mutex_lock(&semaphore->mutex);
    int fits = count <= semaphore->max_count - semaphore->count;   // count <= max_count always holds
    if (fits) semaphore->count += count;
    pthread_mutex_unlock(&semaphore->mutex);
    if (!fits) return fnd_thr_status_err_limit_reached;

    if (count == 1) pthread_cond_signal(&semaphore->cond);
    else            pthread_cond_broadcast(&semaphore->cond);
#endif
    return fnd_thr_status_ok;
}

// ===========================
// Barrier
// win32 uses the native SYNCHRONIZATION_BARRIER; posix uses a generation-counting
// mutex+cond barrier, since pthread_barrier_t is absent on some posix targets (e.g. macOS)

struct fnd_thr_barrier {
#if defined(_WIN32)
    SYNCHRONIZATION_BARRIER handle;
#else
    pthread_mutex_t mutex;
    pthread_cond_t  cond;
    uint32_t        participant_count;
    uint32_t        waiting_count;
    uint32_t        generation;
#endif
};

fnd_thr_status fnd_thr_create_barrier(fnd_thr_barrier** out, const fnd_thr_barrier_create_info* info) {
    if (!out)  return fnd_thr_status_err_invalid_argument;
    *out = NULL;
    if (!info || info->participant_count == 0 || info->participant_count > INT32_MAX) return fnd_thr_status_err_invalid_argument;

    fnd_thr_barrier* barrier = calloc(1, sizeof(fnd_thr_barrier));
    if (!barrier) return fnd_thr_status_err_out_of_host_memory;

#if defined(_WIN32)
    if (!InitializeSynchronizationBarrier(&barrier->handle, (LONG)info->participant_count, -1)) {
        DWORD e = GetLastError(); free(barrier); return fnd_thr__status_from_win32(e);
    }
#else
    int result = pthread_mutex_init(&barrier->mutex, NULL);
    if (result != 0) { free(barrier); return fnd_thr__status_from_errno(result); }
    result = pthread_cond_init(&barrier->cond, NULL);
    if (result != 0) { pthread_mutex_destroy(&barrier->mutex); free(barrier); return fnd_thr__status_from_errno(result); }
    barrier->participant_count = info->participant_count;
#endif

    *out = barrier;
    return fnd_thr_status_ok;
}

void fnd_thr_free_barrier(fnd_thr_barrier* barrier) {
    if (!barrier) return;
#if defined(_WIN32)
    DeleteSynchronizationBarrier(&barrier->handle);
#else
    pthread_cond_destroy(&barrier->cond);
    pthread_mutex_destroy(&barrier->mutex);
#endif
    free(barrier);
}

int fnd_thr_barrier_wait(fnd_thr_barrier* barrier) {
#if defined(_WIN32)
    // no NO_DELETE flag: that flag is only valid for barriers that are never deleted,
    // and without it DeleteSynchronizationBarrier waits for all threads to leave
    return EnterSynchronizationBarrier(&barrier->handle, 0) ? 1 : 0;
#else
    pthread_mutex_lock(&barrier->mutex);
    uint32_t local_generation = barrier->generation;

    if (++barrier->waiting_count == barrier->participant_count) {
        barrier->generation++;
        barrier->waiting_count = 0;
        pthread_cond_broadcast(&barrier->cond);
        pthread_mutex_unlock(&barrier->mutex);
        return 1;
    }

    while (local_generation == barrier->generation) pthread_cond_wait(&barrier->cond, &barrier->mutex);
    pthread_mutex_unlock(&barrier->mutex);
    return 0;
#endif
}

// ===========================
// Misc

void fnd_thr_sleep_ms(uint64_t milliseconds) {
#if defined(_WIN32)
    Sleep(fnd_thr__win32_timeout(milliseconds));
#else
    uint64_t sec = milliseconds / 1000;
    struct timespec ts, remaining;
    ts.tv_sec  = (time_t)(sec < FND_THR__MAX_TIMEOUT_SEC ? sec : FND_THR__MAX_TIMEOUT_SEC);
    ts.tv_nsec = (long)((milliseconds % 1000) * 1000000);
    while (nanosleep(&ts, &remaining) != 0 && errno == EINTR) ts = remaining; // signals cut sleeps short
#endif
}

void fnd_thr_yield(void) {
#if defined(_WIN32)
    SwitchToThread();
#else
    sched_yield();
#endif
}

uint64_t fnd_thr_query_current_thread_id(void) {
#if defined(_WIN32)
    return (uint64_t)GetCurrentThreadId();
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}

uint32_t fnd_thr_query_hardware_concurrency(void) {
#if defined(_WIN32)
    // GetSystemInfo only counts the calling thread's processor group (max 64)
    DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return count > 0 ? (uint32_t)count : 1;
#else
    long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count > 0 ? (count > (long)UINT32_MAX ? UINT32_MAX : (uint32_t)count) : 1;
#endif
}

#undef FND_THR__MAX_TIMEOUT_SEC
#endif // FUNDATIO_THREADS_IMPL
