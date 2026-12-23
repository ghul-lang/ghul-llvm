/* Starting the runtime, and leaving. main itself is in main.c. */

#include "collector.h"
#include "internal.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

const int32_t $ghul_abi_4 = GHUL_ABI_VERSION;

/* Defined by a program whose core library keeps state that has to be flushed
   or closed as the program ends; absent from one that keeps none. */
extern void $ghul_exit_sweep(void) __attribute__((weak));

/* Defined in a program with functions that foreign code calls by name. */
extern int32_t $ghul_foreign_enter(void) __attribute__((weak));
extern void $ghul_foreign_leave(int32_t entered) __attribute__((weak));

void $libghul_exit_sweep(void) {
    static atomic_int swept;

    /* Once, whichever thread ends the program: the sweep can end in an
       exception nothing catches, whose path out sweeps too. */
    if (!$ghul_exit_sweep || atomic_exchange(&swept, 1)) {
        return;
    }

    /* Foreign code can end the program on a thread of its own. */
    int32_t entered = $ghul_foreign_enter ? $ghul_foreign_enter() : 0;

    $ghul_exit_sweep();

    if (entered) {
        $ghul_foreign_leave(entered);
    }
}

void $libghul_start(void) {
    static bool started;

    if (started) {
        return;
    }

    started = true;

    $libghul_collector_start();

    /* This is the main thread. */
    $libghul_thread_id = 1;

    $libghul_fault_init();
    $libghul_output_init();
    $libghul_clock_init();
    $libghul_environment_init(environ);

    /* A program that ends by calling exit still has its output written, after
       the sweep has written what the program left open: atexit runs the two
       in the reverse of this order. */
    atexit($libghul_flush_output);
    atexit($libghul_exit_sweep);
}

_Noreturn void $libghul_fail(const char *message) {
    $libghul_flush_output();

    size_t length = strlen(message);

    while (length > 0) {
        ssize_t written = write(2, message, length);

        if (written < 0 && errno == EINTR) {
            continue;
        }

        if (written <= 0) {
            break;
        }

        message += written;
        length -= (size_t)written;
    }

    $libghul_restore_terminal();
    _exit(LIBGHUL_FAILURE_STATUS);
}
