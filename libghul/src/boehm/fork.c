/*
 * The Boehm collector around a fork: its marker threads are stopped before
 * it, and started again on both sides of it.
 */

#define GC_THREADS
#include "../internal.h"

#include <gc.h>

void $ghul_before_fork(void) {
    GC_atfork_prepare();
}

void $ghul_after_fork_in_parent(void) {
    GC_atfork_parent();
}

void $ghul_after_fork_in_child(void) {
    GC_atfork_child();
}
