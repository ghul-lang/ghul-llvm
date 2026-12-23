/*
 * Starting and joining threads.
 *
 * Every thread is started through the collector, so its stack and registers
 * are scanned. The collector does not scan thread-local storage, so anything
 * a thread keeps that points into the heap is held in a block from
 * GC_MALLOC_UNCOLLECTABLE, which it does scan, and freed as the thread ends.
 */

#define GC_THREADS
#include "../internal.h"

#include <gc.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>

/* Defined by the program: calls the function value `action`, which takes
   nothing and answers nothing. A program that starts no thread need not
   define it. */
extern void $ghul_thread_entry(void *action) __attribute__((weak));

/* Defined by a host that loads the program's code a piece at a time: false
   while nothing it has loaded defines how to run a thread's body. */
extern bool $libghul_can_start_threads(void) __attribute__((weak));

/* --- Starting and joining ------------------------------------------------- */

/* How many started threads haven't finished their body yet. */
_Atomic int64_t $libghul_running_threads;

#define DEFAULT_STACK_SIZE ((size_t)8 << 20)

typedef struct {
    pthread_t thread;
} handle;

/* What a new thread is handed. Uncollectable, so the action stays reachable
   until the thread holds it on its own stack. */
typedef struct {
    void *action;
    int64_t id;
} start;

static void *run(void *argument) {
    start *given = argument;
    void *action = given->action;
    $libghul_thread_id = given->id;
    GC_FREE(given);

    /* SIGINT is for the main thread to take. */
    sigset_t interrupt;
    sigemptyset(&interrupt);
    sigaddset(&interrupt, SIGINT);
    pthread_sigmask(SIG_BLOCK, &interrupt, NULL);

    void *signal_stack = $libghul_signal_stack_start();

    $ghul_thread_entry(action);

    $libghul_files_thread_exit();
    $libghul_spawn_thread_exit();

    $libghul_thread_slot_end();

    $libghul_signal_stack_end(signal_stack);

    atomic_fetch_sub_explicit(&$libghul_running_threads, 1, memory_order_release);
    return NULL;
}

void *$ghul_host_thread_start(void *action, int64_t stack_size) {
    if (!$ghul_thread_entry || ($libghul_can_start_threads && !$libghul_can_start_threads())) {
        return NULL;
    }

    handle *started = GC_MALLOC_ATOMIC(sizeof(handle));
    start *given = GC_MALLOC_UNCOLLECTABLE(sizeof(start));

    if (!started || !given) {
        $libghul_fail("Out of memory.\n");
    }

    given->action = action;
    given->id = $libghul_next_thread_id();

    $libghul_note_thread_started();

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);

    /* musl's own default is 128 KB, far less than a main thread has. */
    pthread_attr_setstacksize(&attributes, stack_size > 0 ? (size_t)stack_size : DEFAULT_STACK_SIZE);

    atomic_fetch_add_explicit(&$libghul_running_threads, 1, memory_order_acq_rel);

    int failed = GC_pthread_create(&started->thread, &attributes, run, given);
    pthread_attr_destroy(&attributes);

    if (failed) {
        atomic_fetch_sub_explicit(&$libghul_running_threads, 1, memory_order_release);
        GC_FREE(given);
        return NULL;
    }

    return started;
}

void $ghul_host_thread_join(void *thread) {
    GC_pthread_join(((handle *)thread)->thread, NULL);
}
