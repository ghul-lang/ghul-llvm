/*
 * Foreign calls made as a compiled program makes them, between
 * $ghul_foreign_call_begin and $ghul_foreign_call_end, while the main thread
 * forces one collection after another. Six threads each build a list on the
 * collected heap, hand it to a foreign call that blocks in poll, and sort an
 * array with qsort, whose comparator calls back in through
 * $ghul_foreign_enter and allocates. Then each checks its list.
 *
 * A collection interrupting poll makes it fail with EINTR; a collection that
 * missed what a thread held shows up as a list that no longer checks out.
 * Runs for FOREIGN_CALL_SECONDS seconds, 3 by default. Writes "0 EINTR 0
 * corrupt" and exits with 0 when every call and every list was right.
 */
#define _DEFAULT_SOURCE

#include "ghul.h"

#include <errno.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define THREADS 6
#define NODES 64
#define VALUES 48

typedef struct node {
    struct node *next;
    uintptr_t check;
} node;

static atomic_bool stop;
static atomic_long interrupted, wrong, calls;

static uintptr_t expected(uintptr_t seed, int index) {
    return seed * 7919 + (uintptr_t)index;
}

static node *build(uintptr_t seed, int count) {
    node *head = NULL;

    for (int i = 0; i < count; i++) {
        node *added = $ghul_alloc(sizeof(node));
        added->next = head;
        added->check = expected(seed, i);
        head = added;
    }

    return head;
}

static long corrupt(const node *head, uintptr_t seed, int count) {
    for (int i = count - 1; i >= 0; i--, head = head->next) {
        if (!head || head->check != expected(seed, i)) {
            return 1;
        }
    }

    return 0;
}

/* Called by qsort, so from inside a foreign call. */
static int compare(const void *a, const void *b) {
    int32_t entered = $ghul_foreign_enter();

    uintptr_t seed = (uintptr_t)*(const int *)a;
    node *inner = build(seed, 8);
    atomic_fetch_add(&wrong, corrupt(inner, seed, 8));

    $ghul_foreign_leave(entered);

    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

/* The thread's action: its first word is the function the thread runs. */
typedef struct {
    void (*run)(void *self);
    uintptr_t id;
} action;

static void work(void *self) {
    uintptr_t id = ((action *)self)->id;

    for (uintptr_t round = 0; !atomic_load(&stop); round++) {
        uintptr_t seed = id * 1000003 + round;
        node *held = build(seed, NODES);

        /* The pointer a call is passed goes in the slot after the
           registers, as a compiled program puts it there. */
        void *saved[GHUL_FOREIGN_SAVED_REGISTERS + 1];
        ((void *volatile *)saved)[GHUL_FOREIGN_SAVED_REGISTERS] = held;

        int32_t entered = $ghul_foreign_call_begin(saved);
        int polled = poll(NULL, 0, 1);
        int error = errno;
        $ghul_foreign_call_end(entered);

        if (polled < 0 && error == EINTR) {
            atomic_fetch_add(&interrupted, 1);
        }

        int values[VALUES];

        for (int i = 0; i < VALUES; i++) {
            values[i] = (int)((round * 31 + (uintptr_t)i * 17) % 1000);
        }

        ((void *volatile *)saved)[GHUL_FOREIGN_SAVED_REGISTERS] = values;
        entered = $ghul_foreign_call_begin(saved);
        qsort(values, VALUES, sizeof(int), compare);
        $ghul_foreign_call_end(entered);

        for (int i = 1; i < VALUES; i++) {
            atomic_fetch_add(&wrong, values[i - 1] > values[i]);
        }

        atomic_fetch_add(&wrong, corrupt(held, seed, NODES));
        atomic_fetch_add(&calls, 2);
    }
}

static void say(const char *text) {
    size_t length = 0;

    while (text[length]) {
        length++;
    }

    (void)!write(1, text, length);
}

static char *decimal(long value, char *end) {
    *--end = 0;

    do {
        *--end = (char)('0' + value % 10);
        value /= 10;
    } while (value);

    return end;
}

static int seconds(void) {
    const char *given = getenv("FOREIGN_CALL_SECONDS");
    int result = 0;

    for (; given && *given >= '0' && *given <= '9'; given++) {
        result = result * 10 + (*given - '0');
    }

    return result > 0 ? result : 3;
}

int32_t $ghul_entry(void) {
    void *threads[THREADS];

    for (uintptr_t i = 0; i < THREADS; i++) {
        action *started = $ghul_alloc(sizeof(action));
        started->run = work;
        started->id = i;
        threads[i] = $ghul_host_thread_start(started, 0);

        if (!threads[i]) {
            say("could not start a thread\n");
            return 1;
        }
    }

    long collections = 0;
    time_t end = time(NULL) + seconds();

    while (time(NULL) < end) {
        $ghul_host_heap_bytes(true);
        collections++;
        usleep(1000);
    }

    atomic_store(&stop, true);

    for (int i = 0; i < THREADS; i++) {
        $ghul_host_thread_join(threads[i]);
    }

    char buffer[32];

    say(decimal(atomic_load(&interrupted), buffer + sizeof buffer));
    say(" EINTR ");
    say(decimal(atomic_load(&wrong), buffer + sizeof buffer));
    say(" corrupt\n");

    if (collections < 10 || atomic_load(&calls) < 100) {
        say("too few collections or calls to mean anything\n");
        return 1;
    }

    return atomic_load(&interrupted) || atomic_load(&wrong);
}
