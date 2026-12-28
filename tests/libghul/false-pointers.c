/*
 * Allocates 1 MB blocks when one page in every 1 MB of the heap has a false
 * pointer to it, so that no block fits between two of them.
 *
 * The false pointers go into a free block of a little over 1 GB, which is
 * never written to, so it takes address space and almost no memory. The
 * collector's record of pages with false pointers repeats every 1 GB, so new
 * pages have them at the same distances. Only one collection sees the false
 * pointers before the first allocation: the collector's estimate of how far
 * apart they are is then still from before they were there.
 *
 * Exits with 0 when every block was allocated, and with 1 when there was no
 * free block to point to.
 */
#include "ghul.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAGE 4096ul
#define PERIOD (1ul << 18)
#define GAP 256ul
#define BLOCKS 1000

/* Volatile, so that the compiler keeps the writes to it: only the collector
   reads it. */
static volatile uintptr_t false_pointers[PERIOD / GAP];

/* The free block's address, inverted so that it doesn't keep the block
   alive. */
static uintptr_t hidden;

static __attribute__((noinline)) void allocate_region(void) {
    hidden = ~(uintptr_t)$ghul_alloc_atomic((PERIOD + GAP - 1) * PAGE - 64);
}

/* Overwrites what allocate_region left on the stack. */
static __attribute__((noinline)) void clear_stack(void) {
    volatile char bytes[16384];

    for (size_t i = 0; i < sizeof bytes; i++) {
        bytes[i] = 0;
    }
}

/* Leaves a free block, or gives false if the collector still keeps it. In a
   dynamically linked program, an address the loader no longer uses can be in
   the block. */
static bool make_region(void) {
    double before = $ghul_host_heap_bytes(true);

    allocate_region();
    clear_stack();

    return $ghul_host_heap_bytes(true) - before < 64e6;
}

int32_t $ghul_entry(void) {
    int attempts = 0;

    while (!make_region()) {
        if (++attempts == 5) {
            return 1;
        }
    }

    $ghul_host_heap_bytes(true);

    for (size_t i = 0; i < PERIOD / GAP; i++) {
        false_pointers[i] = ~hidden + ((i + 1) * GAP - 1) * PAGE + 8;
    }

    $ghul_host_heap_bytes(true);

    for (int i = 0; i < BLOCKS; i++) {
        volatile char *block = $ghul_alloc_atomic(GAP * PAGE - 64);
        block[0] = 1;
    }

    return 0;
}
