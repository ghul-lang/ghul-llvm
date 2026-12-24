/*
 * Threads that help to mark, for a program whose own collector scans the stack.
 *
 * Work is ranges of memory to scan, each an address and a length. The thread
 * that collects and every marker have a stack of ranges of their own, in the
 * collector's memory. One that has plenty puts some in the queue here when
 * another has none, and one that has none takes from it. The mark is complete
 * when the queue is empty and nobody has any.
 *
 * A marker isn't one of the program's threads: it holds no reference between
 * collections, nothing stops it, and it must not allocate. Whoever marks counts
 * as idle until it takes work, so a marker that is asleep, or late in going back
 * to sleep, never keeps a collection waiting.
 */

#include "../collector.h"
#include "../internal.h"

#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "scan.h"

/* From linux/futex.h, which musl's headers don't include. */
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129

/* Marks from `count` ranges until none are left. `record` is the marker's
   memory. A program whose collector doesn't have it has no markers. */
extern void $libghul_collector_mark(uintptr_t record, uintptr_t ranges, int64_t count) __attribute__((weak));

enum {
    QUEUE = 512,
    TAKE = 32,     /* how many ranges one thread takes at a time */
    MOST = 64,     /* markers */
    SPINS = 400,   /* looks at the queue before sleeping: some 20 us */
    DEFAULT = 4,   /* threads that mark, unless the program says otherwise */
};

typedef struct {
    uintptr_t address;
    uintptr_t bytes;
} range;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* Changed only with the lock. */
static range queue[QUEUE];
static _Atomic int queued; /* the markers sleep until it isn't 0 */
static int idle = 1;       /* the thread that collects is, between collections */
static int all = 1;
static _Atomic int finished = 1;

/* How many of the markers sleep, and whether the collecting thread does. */
static _Atomic int sleeping;
static _Atomic int is_collector_asleep;

/* The collector's own word, which it reads as it marks: not 0 while somebody is
   idle and the queue has nothing for them. */
static _Atomic int64_t *is_wanted;

static void futex_wait(_Atomic int *at, int value, const struct timespec *most) {
    syscall(SYS_futex, at, FUTEX_WAIT_PRIVATE, value, most, NULL, 0);
}

static void futex_wake(_Atomic int *at, int count) {
    syscall(SYS_futex, at, FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0);
}

static void pause_briefly(void) {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("isb");
#endif
}

/* After a change, with the lock held. */
static void changed(void) {
    bool is_done = idle == all && queued == 0;

    if (is_wanted) {
        atomic_store_explicit(is_wanted, !is_done && idle > queued, memory_order_relaxed);
    }

    atomic_store(&finished, is_done);
}

/* Puts ranges in the queue, and returns how many there was room for. */
int64_t $libghul_marking_share(uintptr_t ranges, int64_t count) {
    pthread_mutex_lock(&lock);

    int already = queued;
    int added = count < QUEUE - already ? (int)count : QUEUE - already;

    memcpy(queue + already, (const void *)ranges, (size_t)added * sizeof(range));
    atomic_store(&queued, already + added);
    changed();
    pthread_mutex_unlock(&lock);

    int asleep = atomic_load(&sleeping);

    if (asleep > 0 && added > 0) {
        futex_wake(&queued, asleep < added ? asleep : added);
    }

    return added;
}

/* Copies up to TAKE ranges to `to` and returns how many. The caller has none
   left. `is_idle` is whether it is counted as idle, and is kept up to date. */
static int take(uintptr_t to, bool *is_idle) {
    pthread_mutex_lock(&lock);

    int count = queued < TAKE ? queued : TAKE;

    if (count > 0) {
        int left = queued - count;

        memcpy((void *)to, queue + left, (size_t)count * sizeof(range));
        atomic_store(&queued, left);
    }

    if (*is_idle != (count == 0)) {
        *is_idle = count == 0;
        idle += *is_idle ? 1 : -1;
    }

    changed();

    bool is_done = atomic_load(&finished);

    pthread_mutex_unlock(&lock);

    if (is_done && atomic_load(&is_collector_asleep)) {
        futex_wake(&finished, 1);
    }

    return count;
}

/* For the thread that collects, before it marks. */
void $libghul_marking_begin(void) {
    pthread_mutex_lock(&lock);
    idle--;
    changed();
    pthread_mutex_unlock(&lock);
}

/* For the thread that collects, once it has no ranges left. Copies more to `to`
   and returns how many, or returns 0 when the mark is complete. */
int64_t $libghul_marking_take(uintptr_t to) {
    /* Another marker can take what woke this thread, or what would have. */
    static const struct timespec most = {.tv_nsec = 200000};
    bool is_idle = false;

    for (;;) {
        int count = take(to, &is_idle);

        if (count > 0) {
            return count;
        }

        for (int i = 0; i < SPINS && !atomic_load(&finished) && atomic_load(&queued) == 0; i++) {
            pause_briefly();
        }

        if (atomic_load(&finished)) {
            return 0;
        }

        if (atomic_load(&queued) == 0) {
            atomic_store(&is_collector_asleep, 1);
            futex_wait(&finished, 0, &most);
            atomic_store(&is_collector_asleep, 0);
        }
    }
}

static void *run(void *record) {
    range own[TAKE];
    bool is_idle = true;

    for (;;) {
        for (int i = 0; i < SPINS && atomic_load(&queued) == 0; i++) {
            pause_briefly();
        }

        while (atomic_load(&queued) == 0) {
            atomic_fetch_add(&sleeping, 1);
            futex_wait(&queued, 0, NULL);
            atomic_fetch_sub(&sleeping, 1);
        }

        for (int count; (count = take((uintptr_t)own, &is_idle)) > 0;) {
            $libghul_collector_mark((uintptr_t)record, (uintptr_t)own, count);
        }
    }

    return NULL;
}

/* Has `wanted` threads mark, the calling one included, or as many as suit the
   machine for 0, and returns how many do: fewer if some can't be started. Does
   nothing if they already run. Each marker is given a record of `size` bytes,
   from `records` on, and `flag` is the address of the word described above. Call
   it with no thread stopped: starting one takes locks. */
int32_t $libghul_marking_start(int32_t wanted, uintptr_t flag, uintptr_t records, int64_t size) {
    if (all > 1 || wanted == 1 || !$libghul_collector_mark) {
        return all;
    }

    if (wanted <= 0) {
        long processors = sysconf(_SC_NPROCESSORS_ONLN);

        wanted = processors < 1 ? 1 : processors > DEFAULT ? DEFAULT : (int32_t)processors;
    }

    if (wanted > MOST) {
        wanted = MOST;
    }

    is_wanted = (_Atomic int64_t *)flag;

    /* The program's signals are for its own threads. */
    sigset_t every, before;

    sigfillset(&every);
    pthread_sigmask(SIG_BLOCK, &every, &before);

    pthread_attr_t attributes;

    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);

    for (int i = 0; i < wanted - 1; i++) {
        pthread_t marker;

        pthread_mutex_lock(&lock);
        idle++;
        all++;
        pthread_mutex_unlock(&lock);

        if (pthread_create(&marker, &attributes, run, (void *)(records + (uintptr_t)i * (uintptr_t)size)) != 0) {
            pthread_mutex_lock(&lock);
            idle--;
            all--;
            pthread_mutex_unlock(&lock);
            break;
        }
    }

    pthread_attr_destroy(&attributes);
    pthread_sigmask(SIG_SETMASK, &before, NULL);

    return all;
}

/* In the child of a fork, which has none of the markers. The next collection
   that wants them starts them again. */
void $libghul_marking_after_fork(void) {
    static const pthread_mutex_t unlocked = PTHREAD_MUTEX_INITIALIZER;

    lock = unlocked;
    idle = 1;
    all = 1;
    atomic_store(&queued, 0);
    atomic_store(&finished, 1);
    atomic_store(&sleeping, 0);
    atomic_store(&is_collector_asleep, 0);
}
