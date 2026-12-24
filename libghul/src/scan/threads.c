/*
 * Threads, for a program whose own collector scans the stack: which threads
 * there are, stopping them for a collection, and where each one's stack is to
 * be read. The collector calls these by the names below. Only a program with a
 * collector of its own links this file.
 *
 * A thread is stopped with a signal. The kernel puts its registers on its own
 * stack, above the frame of the handler, which records where that is and waits.
 * A thread in a foreign call isn't signalled: it has recorded where its stack is
 * to be read, and waits if it comes back before the collection ends.
 *
 * While others are stopped, the thread that stopped them must not call anything
 * that takes a lock one of them could hold, malloc and stdio included.
 */

#include "../collector.h"
#include "../internal.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "scan.h"

/* The same signal Boehm's collector uses, so a program sees no difference. */
#define STOP_SIGNAL SIGPWR

/* From linux/futex.h, which musl's headers don't include. */
#define FUTEX_WAIT_PRIVATE 128
#define FUTEX_WAKE_PRIVATE 129

extern void $ghul_thread_entry(void *action) __attribute__((weak));
extern uintptr_t $libghul_stack_high(void);
extern _Noreturn void $libghul_out_of_memory(void);
extern int32_t $ghul_foreign_enter(void);
extern void $ghul_foreign_leave(int32_t entered);

enum {
    RUNNING,
    SIGNALLED, /* sent the signal, and not yet in the handler */
    STOPPED,   /* waiting in the handler */
    FOREIGN,   /* in a foreign call */
    CLAIMED,   /* the same, and can't leave it until the collection ends */
};

/* The collector reads the first three fields by their offsets. A record is used
   again once its thread has ended, and never freed. */
typedef struct thread {
    uintptr_t cells; /* the collector's own memory for the thread */
    uintptr_t low;   /* the stack to read, while the thread is stopped */
    uintptr_t high;
    struct thread *next;
    pthread_t id;
    _Atomic int state;
} thread;

/* What the allocator reads, through $ghul_thread_cells. */
_Thread_local uintptr_t $libghul_thread_cells;

static _Thread_local thread *current;

static thread *registered;
static thread *spare;

static pthread_mutex_t heap = PTHREAD_MUTEX_INITIALIZER;

/* How many signalled threads haven't answered. */
static _Atomic int unanswered;

static thread main_thread;

static void wait_while(_Atomic int *at, int value) {
    while (atomic_load(at) == value) {
        syscall(SYS_futex, at, FUTEX_WAIT_PRIVATE, value, NULL, NULL, 0);
    }
}

static void wake(_Atomic int *at) {
    syscall(SYS_futex, at, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

/* --- The heap's lock ------------------------------------------------------ */

/* Threads waiting for the lock or to leave a foreign call, and how many have
   had their turn. A thread that collects over and over would otherwise start
   again before any of them woke. */
static _Atomic int waiting;
static _Atomic int turns;

/* Set by a collection, and read as its thread gives up the lock. */
static bool collected;

static void begin_waiting(void) {
    atomic_fetch_add(&waiting, 1);
}

static void end_waiting(void) {
    atomic_fetch_sub(&waiting, 1);
    atomic_fetch_add(&turns, 1);
    wake(&turns);
}

void $libghul_heap_lock(void) {
    if (pthread_mutex_trylock(&heap) != 0) {
        begin_waiting();
        pthread_mutex_lock(&heap);
        end_waiting();
    }
}

void $libghul_heap_unlock(void) {
    bool give_way = collected && atomic_load(&waiting) > 0;
    int before = atomic_load(&turns);

    collected = false;
    pthread_mutex_unlock(&heap);

    if (give_way) {
        /* The one waiting may be stopped by another collection, or have
           nothing left to wait for, so this doesn't wait for long. */
        struct timespec most = {.tv_nsec = 1000000};
        syscall(SYS_futex, &turns, FUTEX_WAIT_PRIVATE, before, &most, NULL, 0);
    }
}

/* --- Stopping ------------------------------------------------------------- */

static void on_stop(int signal) {
    (void)signal;

    int before = errno;
    thread *me = current;

    if (me && atomic_load(&me->state) == SIGNALLED) {
        me->low = (uintptr_t)__builtin_frame_address(0) & ~(uintptr_t)7;
        atomic_store(&me->state, STOPPED);

        if (atomic_fetch_sub(&unanswered, 1) == 1) {
            wake(&unanswered);
        }

        wait_while(&me->state, STOPPED);

        if (atomic_fetch_sub(&unanswered, 1) == 1) {
            wake(&unanswered);
        }
    }

    errno = before;
}

static void wait_for_answers(void) {
    for (int left; (left = atomic_load(&unanswered)) != 0;) {
        syscall(SYS_futex, &unanswered, FUTEX_WAIT_PRIVATE, left, NULL, NULL, 0);
    }
}

/* Called with the heap's lock held. */
void $libghul_threads_stop(void) {
    for (thread *other = registered; other; other = other->next) {
        if (other == current) {
            continue;
        }

        for (;;) {
            int state = RUNNING;

            if (atomic_compare_exchange_strong(&other->state, &state, SIGNALLED)) {
                atomic_fetch_add(&unanswered, 1);

                if (pthread_kill(other->id, STOP_SIGNAL) != 0) {
                    $libghul_fail("Could not stop a thread for a collection.\n");
                }

                break;
            }

            state = FOREIGN;

            if (atomic_compare_exchange_strong(&other->state, &state, CLAIMED)) {
                break;
            }
        }
    }

    wait_for_answers();
}

/* Returns once every thread that was signalled is running, so that none is
   signalled again before it has left the handler's wait. */
void $libghul_threads_resume(void) {
    for (thread *other = registered; other; other = other->next) {
        if (other == current) {
            continue;
        }

        if (atomic_load(&other->state) == CLAIMED) {
            atomic_store(&other->state, FOREIGN);
        } else {
            atomic_fetch_add(&unanswered, 1);
            atomic_store(&other->state, RUNNING);
        }

        wake(&other->state);
    }

    wait_for_answers();
    collected = true;
}

/* musl's munmap can wait for a lock that a stopped thread holds. */
void $libghul_threads_unmap(uintptr_t address, size_t length) {
    syscall(SYS_munmap, address, length);
}

/* The thread after `previous`, or the first for 0; 0 after the last. */
uintptr_t $libghul_threads_next(uintptr_t previous) {
    return (uintptr_t)(previous ? ((thread *)previous)->next : registered);
}

uintptr_t $libghul_threads_current(void) {
    return (uintptr_t)current;
}

/* --- Foreign calls -------------------------------------------------------- */

void $libghul_collector_enter_foreign(void *sp) {
    thread *me = current;

    me->low = (uintptr_t)sp & ~(uintptr_t)7;

    /* A signal that has been sent has to arrive before the foreign call, which
       it could interrupt. */
    for (;;) {
        int state = RUNNING;

        if (atomic_compare_exchange_strong(&me->state, &state, FOREIGN)) {
            return;
        }

        wait_while(&me->state, SIGNALLED);

        /* The handler recorded an address of its own. */
        me->low = (uintptr_t)sp & ~(uintptr_t)7;
    }
}

void $libghul_collector_leave_foreign(void) {
    bool waited = false;

    for (;;) {
        int state = FOREIGN;

        if (atomic_compare_exchange_strong(&current->state, &state, RUNNING)) {
            break;
        }

        if (!waited) {
            begin_waiting();
            waited = true;
        }

        wait_while(&current->state, CLAIMED);
    }

    if (waited) {
        end_waiting();
    }
}

/* --- Registering ---------------------------------------------------------- */

static void add(thread *me, uintptr_t cells) {
    me->cells = cells;
    me->high = $libghul_stack_high();
    me->id = pthread_self();
    atomic_store(&me->state, RUNNING);

    if (!me->high) {
        $libghul_fail("Could not find a thread's stack.\n");
    }

    $libghul_heap_lock();
    current = me;
    $libghul_thread_cells = cells;
    me->next = registered;
    registered = me;
    $libghul_heap_unlock();
}

/* The thread's free cells are found again by the next collection, since
   nothing marks them. */
static void drop(void) {
    $libghul_heap_lock();

    thread **at = &registered;

    while (*at != current) {
        at = &(*at)->next;
    }

    *at = current->next;
    current->next = spare;
    spare = current;
    current = NULL;
    $libghul_thread_cells = 0;

    $libghul_heap_unlock();
}

/* Called once, on the main thread, before anything is allocated. */
void $libghul_threads_begin(uintptr_t cells) {
    struct sigaction handler = {.sa_handler = on_stop, .sa_flags = SA_RESTART};

    sigfillset(&handler.sa_mask);
    sigaction(STOP_SIGNAL, &handler, NULL);

    add(&main_thread, cells);
}

/* The memory a thread that has ended left for another, or 0 where none did.
   Its record goes with it, and is found again by $libghul_thread_register. */
static thread *take_spare(void) {
    $libghul_heap_lock();

    thread *found = spare;

    if (found) {
        spare = found->next;
    }

    $libghul_heap_unlock();

    return found;
}

/* A record for a thread that isn't running yet. Its `cells` is 0 the first time
   it is used, and the collector then supplies the memory. */
uintptr_t $libghul_thread_new(void) {
    thread *made = take_spare();

    if (!made) {
        made = calloc(1, sizeof(thread));

        if (!made) {
            $libghul_out_of_memory();
        }
    }

    return (uintptr_t)made;
}

/* --- Starting and joining ------------------------------------------------- */

_Atomic int64_t $libghul_running_threads;

#define DEFAULT_STACK_SIZE ((size_t)8 << 20)

typedef struct {
    pthread_t thread;
} handle;

/* A root, so the action is kept until the thread holds it on its own stack. */
typedef struct {
    void *action;
    int64_t id;
    thread *record;
} start;

static void allow_stop(sigset_t *before) {
    sigset_t needed;

    sigemptyset(&needed);
    sigaddset(&needed, STOP_SIGNAL);
    pthread_sigmask(SIG_UNBLOCK, &needed, before);
}

static void *run(void *argument) {
    start *given = argument;

    allow_stop(NULL);
    add(given->record, given->record->cells);

    void *action = given->action;

    $libghul_thread_id = given->id;
    $libghul_collector_free(given);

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

    drop();

    atomic_fetch_sub_explicit(&$libghul_running_threads, 1, memory_order_release);
    return NULL;
}

/* Starts a thread with `record`, whose `cells` the collector has supplied. */
void *$libghul_thread_start(void *action, int64_t stack_size, uintptr_t record) {
    if (!$ghul_thread_entry) {
        return NULL;
    }

    handle *started = $libghul_collector_alloc_atomic(sizeof(handle));
    start *given = $libghul_collector_alloc_root(sizeof(start));

    if (!started || !given) {
        $libghul_out_of_memory();
    }

    given->action = action;
    given->id = $libghul_next_thread_id();
    given->record = (thread *)record;

    $libghul_note_thread_started();

    pthread_attr_t attributes;
    pthread_attr_init(&attributes);

    /* musl's own default is 128 KB, far less than a main thread has. */
    pthread_attr_setstacksize(&attributes, stack_size > 0 ? (size_t)stack_size : DEFAULT_STACK_SIZE);

    atomic_fetch_add_explicit(&$libghul_running_threads, 1, memory_order_acq_rel);

    int failed = pthread_create(&started->thread, &attributes, run, given);
    pthread_attr_destroy(&attributes);

    if (failed) {
        atomic_fetch_sub_explicit(&$libghul_running_threads, 1, memory_order_release);
        $libghul_collector_free(given);

        $libghul_heap_lock();
        ((thread *)record)->next = spare;
        spare = (thread *)record;
        $libghul_heap_unlock();

        return NULL;
    }

    return started;
}

void $libghul_thread_join(void *joined) {
    pthread_join(((handle *)joined)->thread, NULL);
}

/* --- Calls from foreign code ---------------------------------------------- */

/* The program's main may be in C, and its first call from another thread. The
   collector takes the thread that starts the runtime for the main one. */
__attribute__((constructor)) static void start_on_main_thread(void) {
    $libghul_start();
}

/* What a thread the program didn't start keeps from one call to the next. */
static _Thread_local bool prepared;
static _Thread_local sigset_t signals;

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t ending;

/* What the collector's functions for these answer. */
enum {
    NOTHING_TO_UNDO = 0,
    REGISTERED = 1,
    LEFT_FOREIGN_CALL = 2,
    NOT_REGISTERED = 3,
};

/* Frees what the thread kept for itself, as `run` does for one the program
   started. */
static void end_thread(void *unused) {
    (void)unused;

    int32_t entered = $ghul_foreign_enter();

    $libghul_files_thread_exit();
    $libghul_spawn_thread_exit();
    $libghul_thread_slot_end();

    if (entered) {
        $ghul_foreign_leave(entered);
    }

    /* Another destructor may call in again. */
    prepared = false;
}

static void make_key(void) {
    if (pthread_key_create(&ending, end_thread) != 0) {
        $libghul_fail("Could not prepare for calls from foreign code.\n");
    }
}

/* As foreign code calls the program: NOT_REGISTERED where the collector is to
   call $libghul_thread_register next. */
int32_t $libghul_thread_enter(void) {
    if ($libghul_in_foreign) {
        $libghul_collector_leave_foreign();
        $libghul_in_foreign = false;

        return LEFT_FOREIGN_CALL;
    }

    return current ? NOTHING_TO_UNDO : NOT_REGISTERED;
}

int32_t $libghul_thread_register(uintptr_t record) {
    allow_stop(&signals);
    $libghul_note_thread_started();
    add((thread *)record, ((thread *)record)->cells);

    if (!prepared) {
        prepared = true;

        /* Any value but NULL has end_thread called as the thread ends. */
        pthread_once(&once, make_key);
        pthread_setspecific(ending, &once);
    }

    return REGISTERED;
}

void $libghul_thread_leave(int32_t entered) {
    if (entered == REGISTERED) {
        drop();
        pthread_sigmask(SIG_SETMASK, &signals, NULL);
    } else if (entered == LEFT_FOREIGN_CALL) {
        /* A foreign call the program made in between began lower down the
           stack, so this reads no less than it must. */
        $libghul_in_foreign = true;
        $libghul_collector_enter_foreign($libghul_foreign_sp);
    }
}

/* --- Forking -------------------------------------------------------------- */

/* The child has only the thread that forked, and a heap no other was changing. */
static pid_t forking;

void $libghul_threads_before_fork(void) {
    pthread_mutex_lock(&heap);
    forking = getpid();
}

void $libghul_threads_after_fork(void) {
    if (getpid() != forking) {
        while (registered) {
            thread *one = registered;

            registered = one->next;

            if (one != current) {
                one->next = spare;
                spare = one;
            }
        }

        atomic_store(&waiting, 0);
        $libghul_marking_after_fork();
        current->next = NULL;
        current->id = pthread_self();
        registered = current;
    }

    pthread_mutex_unlock(&heap);
}
