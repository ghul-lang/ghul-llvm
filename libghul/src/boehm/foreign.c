/*
 * Functions of the program that foreign code calls by name: what runs as such
 * a call arrives and as it returns.
 *
 * The program's main may be in C, so the runtime is started by a constructor,
 * on the main thread and before main: the collector takes the thread that
 * starts it for the main thread, and knows it from then on. Any other thread
 * ghūl did not start is known to the collector only while it is inside a call.
 * In between, the collector neither stops it nor scans its stack, so it may
 * block signals, or end, as it likes.
 *
 * Only a program that refers to $ghul_foreign_enter links this file.
 */

#define GC_THREADS
#include "../internal.h"

#include <gc.h>
#include <pthread.h>
#include <signal.h>

/* What a thread ghūl did not start keeps from one call to the next. */
static _Thread_local bool prepared;
static _Thread_local struct GC_stack_base stack_base;
static _Thread_local sigset_t signals;

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t ending;

static bool enter(void) {
    if (GC_thread_is_registered()) {
        return false;
    }

    if (!prepared) {
        GC_get_stack_base(&stack_base);
    }

    /* The collector stops and restarts a thread with two signals, which
       waits for ever for a thread that blocks them. */
    sigset_t needed;
    sigemptyset(&needed);
    sigaddset(&needed, GC_get_suspend_signal());
    sigaddset(&needed, GC_get_thr_restart_signal());
    pthread_sigmask(SIG_UNBLOCK, &needed, &signals);

    GC_register_my_thread(&stack_base);

    /* The program's own threads now make their foreign calls in the
       collector's foreign state, which a thread that only calls in has no
       need of: it is never inside one of the program's calls to foreign code
       when it arrives. */
    $libghul_note_thread_started();

    if (!prepared) {
        prepared = true;

        /* Any value but NULL has end_thread called as the thread ends. */
        pthread_setspecific(ending, &once);
    }

    return true;
}

static void leave(void) {
    $libghul_forget_thread_handle();
    GC_unregister_my_thread();
    pthread_sigmask(SIG_SETMASK, &signals, NULL);
}

/* Frees what the thread kept for itself, as thread.c does for one ghūl
   started. */
static void end_thread(void *unused) {
    (void)unused;

    bool entered = enter();

    $libghul_files_thread_exit();
    $libghul_spawn_thread_exit();
    $libghul_thread_slot_end();

    if (entered) {
        leave();
    }

    /* Another destructor may call in again. */
    prepared = false;
}

static void allow_threads(void) {
    if (pthread_key_create(&ending, end_thread) != 0) {
        $libghul_fail("Could not prepare for calls from foreign code.\n");
    }

    /* Starts the marker threads too, so a process that forks before its first
       call has none to lose. */
    GC_allow_register_threads();
}

/* Called by main where it is ghūl's, before a second thread can allocate. */
void $libghul_foreign_init(void) {
    pthread_once(&once, allow_threads);
}

__attribute__((constructor)) static void start(void) {
    $libghul_start();
}

/* What $ghul_foreign_enter answers. */
enum {
    NOTHING_TO_UNDO = 0,
    REGISTERED = 1,
    LEFT_FOREIGN_CALL = 2,
};

int32_t $ghul_foreign_enter(void) {
    /* A call back from foreign code the program called: the thread leaves
       the collector's foreign state while it runs the program's code. */
    if ($libghul_in_foreign) {
        GC_foreign_leave($libghul_thread_handle());
        $libghul_in_foreign = false;

        return LEFT_FOREIGN_CALL;
    }

    /* Where another constructor calls in before start has run. */
    $libghul_start();
    $libghul_foreign_init();

    return enter() ? REGISTERED : NOTHING_TO_UNDO;
}

void $ghul_foreign_leave(int32_t entered) {
    if (entered == REGISTERED) {
        leave();
    } else if (entered == LEFT_FOREIGN_CALL) {
        /* Back into the foreign call. A foreign call the program made in
           between began lower down the stack, so the point recorded is at
           or below where this one began: the collector scans no less than
           it must. */
        $libghul_in_foreign = true;
        GC_foreign_enter($libghul_thread_handle(), $libghul_foreign_sp);
    }
}
