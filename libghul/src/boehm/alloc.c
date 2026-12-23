/*
 * The Boehm collector: allocation from its heap, and the rest of what
 * collector.h asks of a collector.
 */

#include "../collector.h"
#include "../internal.h"

#include <gc.h>
#include <gc/gc_inline.h>
#include <gc/gc_mark.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *checked(void *object) {
    if (!object) {
        $libghul_fail("Out of memory.\n");
    }

    return object;
}

void *$ghul_alloc(size_t size) {
    /* GC_MALLOC answers zeroed memory. */
    return checked(GC_MALLOC(size));
}

void *$ghul_alloc_atomic(size_t size) {
    /* GC_MALLOC_ATOMIC does not zero what it answers, and the program
       stores everything the object holds. */
    return checked(GC_MALLOC_ATOMIC(size));
}

void *$ghul_clone(const void *object) {
    size_t size = 0;
    int kind = GC_get_kind_and_size(object, &size);

    /* The copy is the same kind as the original, so an object the collector
       does not scan for pointers stays one it does not scan. */
    void *copy = kind == GC_I_PTRFREE ? GC_MALLOC_ATOMIC(size) : GC_MALLOC(size);

    if (!copy) {
        $libghul_fail("Out of memory.\n");
    }

    memcpy(copy, object, size);

    return copy;
}

static void run_finalizer(void *object, void *finalizer) {
    ((void (*)(void *))finalizer)(object);
}

void $ghul_register_finalizer(void *object, void (*finalizer)(void *object)) {
    /* Ordered, so everything the object refers to is kept in memory until
       its finalizer has run, which the no-order kind does not do in a
       collector built without Java-style finalization. A pointer from the
       object to itself is ignored, so an object that refers to itself is
       still finalized; finalizable objects in a longer cycle are not. */
    GC_REGISTER_FINALIZER_IGNORE_SELF(object, run_finalizer, (void *)finalizer, NULL, NULL);
}

double $ghul_host_heap_bytes(bool force_full_collection) {
    if (force_full_collection) {
        GC_gcollect();
    }

    /* The heap less its free blocks: what the program holds, and what the
       collector has not yet reclaimed unless it has just collected. */
    return (double)(GC_get_heap_size() - GC_get_free_bytes());
}

void $ghul_host_gc_set_free_space_divisor(int32_t divisor) {
    if (divisor > 0) {
        GC_set_free_space_divisor((GC_word)divisor);
    }
}

/* Defined only by the collector built with marker threads, and declared by
   gc.h only for a program built for threads, which libghul is not. */
extern void GC_set_markers_count(unsigned markers) __attribute__((weak));

/*
 * Under the collector built with marker threads, at most four markers unless
 * GC_MARKERS says otherwise: more than four gained little on the heaps
 * measured, and each costs a thread.
 */
void $libghul_collector_start(void) {
    if (GC_set_markers_count && !getenv("GC_MARKERS")) {
        long processors = sysconf(_SC_NPROCESSORS_ONLN);

        GC_set_markers_count(processors < 1 ? 1 : processors > 4 ? 4 : (unsigned)processors);
    }

    GC_INIT();
}

void $libghul_collector_start_markers(void) {
    GC_start_mark_threads();
}

void *$libghul_collector_alloc(size_t size) {
    return GC_MALLOC(size);
}

void *$libghul_collector_alloc_atomic(size_t size) {
    return GC_MALLOC_ATOMIC(size);
}

void *$libghul_collector_realloc(void *memory, size_t size) {
    return GC_REALLOC(memory, size);
}

void *$libghul_collector_alloc_root(size_t size) {
    return GC_MALLOC_UNCOLLECTABLE(size);
}

void $libghul_collector_free(void *memory) {
    GC_FREE(memory);
}

size_t $libghul_collector_bytes_since_collection(void) {
    return GC_get_bytes_since_gc();
}

bool $libghul_collector_try_collect(int (*stop)(void)) {
    return GC_try_to_collect(stop) != 0;
}

/* It scans the stack, so it finds them. */
void $libghul_collector_hold(void) {}
void $libghul_collector_release(void) {}
