/*
 * The threads that help a collector to mark, with a small marker in place of
 * the collector's. A range here stands for a tree: its address is the depth,
 * and scanning it leaves the two trees below it to scan. Every round must
 * count the same nodes, whichever threads take them.
 *
 *   markers <threads> <rounds> <depth>
 */

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int32_t $libghul_marking_start(int32_t wanted, uintptr_t flag, uintptr_t records, int64_t size);
void $libghul_marking_begin(void);
int64_t $libghul_marking_share(uintptr_t ranges, int64_t count);
int64_t $libghul_marking_take(uintptr_t to);
void $libghul_marking_after_fork(void);
void $libghul_collector_mark(uintptr_t record, uintptr_t ranges, int64_t count);

typedef struct {
    uintptr_t depth;
    uintptr_t unused;
} range;

typedef struct {
    int64_t found;
    int64_t top;
    range stack[2048];
} record;

static record records[8];
static _Atomic int64_t is_wanted;

static void scan(record *own) {
    int64_t bottom = 0;

    while (own->top > bottom) {
        range next = own->stack[--own->top];

        own->found++;

        if (next.depth > 0) {
            /* One side is deeper, so that the threads run out at different times. */
            own->stack[own->top++].depth = next.depth - 1;
            own->stack[own->top++].depth = next.depth > 2 ? next.depth - 3 : 0;
        }

        if (atomic_load_explicit(&is_wanted, memory_order_relaxed) && own->top - bottom > 1) {
            bottom += $libghul_marking_share((uintptr_t)(own->stack + bottom), (own->top - bottom) / 2);
        }
    }

    own->top = 0;
}

void $libghul_collector_mark(uintptr_t at, uintptr_t ranges, int64_t count) {
    record *own = (record *)at;

    memcpy(own->stack, (const void *)ranges, (size_t)count * sizeof(range));
    own->top = count;
    scan(own);
}

static int64_t count_nodes(int threads, uintptr_t depth) {
    range taken[32];
    int64_t result = 0;

    $libghul_marking_begin();
    records[0].stack[0].depth = depth;
    records[0].top = 1;
    scan(&records[0]);

    for (int64_t count; (count = $libghul_marking_take((uintptr_t)taken)) > 0;) {
        $libghul_collector_mark((uintptr_t)&records[0], (uintptr_t)taken, count);
    }

    for (int i = 0; i < threads; i++) {
        result += records[i].found;
        records[i].found = 0;
    }

    return result;
}

static int64_t nodes_of(int64_t depth) {
    return depth <= 0 ? 1 : 1 + nodes_of(depth - 1) + nodes_of(depth > 2 ? depth - 3 : 0);
}

static int run(int wanted, int rounds, int depth) {
    int threads = $libghul_marking_start(wanted, (uintptr_t)&is_wanted, (uintptr_t)&records[1], sizeof(record));
    int64_t expected = nodes_of(depth);

    if (threads != wanted) {
        printf("%d threads mark, not %d\n", threads, wanted);
        return 1;
    }

    for (int i = 0; i < rounds; i++) {
        int64_t found = count_nodes(threads, (uintptr_t)depth);

        if (found != expected) {
            printf("round %d found %lld nodes, not %lld\n", i, (long long)found, (long long)expected);
            return 1;
        }
    }

    return 0;
}

int main(int count, char **arguments) {
    if (count != 4) {
        return 2;
    }

    int threads = atoi(arguments[1]), rounds = atoi(arguments[2]), depth = atoi(arguments[3]);

    if (run(threads, rounds, depth) != 0) {
        return 1;
    }

    /* A child has none of the markers, and starts its own. */
    pid_t child = fork();

    if (child == 0) {
        $libghul_marking_after_fork();
        _exit(run(threads, rounds, depth));
    }

    int status = 0;

    waitpid(child, &status, 0);

    return status != 0;
}
