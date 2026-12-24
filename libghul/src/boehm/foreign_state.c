/*
 * The Boehm collector's foreign state, which ../foreign_call.c puts a thread
 * in while it runs foreign code.
 */

#define GC_THREADS
#include "../collector.h"
#include "../internal.h"

#include <gc.h>

/* The collector's record of the calling thread, while it is registered. */
static _Thread_local void *thread_handle;

void *$libghul_thread_handle(void) {
    if (!thread_handle) {
        struct GC_stack_base base;
        thread_handle = GC_get_my_stackbottom(&base);
    }

    return thread_handle;
}

void $libghul_forget_thread_handle(void) {
    thread_handle = NULL;
}

void $libghul_collector_enter_foreign(void *sp) {
    GC_foreign_enter($libghul_thread_handle(), sp);
}

void $libghul_collector_leave_foreign(void) {
    GC_foreign_leave($libghul_thread_handle());
}
