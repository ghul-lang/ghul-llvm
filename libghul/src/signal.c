/*
 * Signals the program takes over, each reported as a byte on a descriptor the
 * program waits on.
 */

#include "internal.h"

#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>

/* The descriptor each signal is written to, plus one, so that zero is none. */
static atomic_int descriptors[NSIG];

/*
 * Runs on whichever thread the signal interrupts, so it does only what a
 * signal handler may: it calls write and keeps errno.
 */
static void report_signal(int signal) {
    int before = errno;
    int descriptor = atomic_load(&descriptors[signal]) - 1;
    unsigned char byte = (unsigned char)signal;

    if (descriptor >= 0) {
        while (write(descriptor, &byte, 1) < 0 && errno == EINTR) {
        }
    }

    errno = before;
}

bool $ghul_host_signal_watch(int32_t signal, int32_t descriptor) {
    if (signal <= 0 || signal >= NSIG || descriptor < 0) {
        return false;
    }

    int before = atomic_exchange(&descriptors[signal], descriptor + 1);

    struct sigaction handler = { .sa_handler = report_signal, .sa_flags = SA_RESTART };

    sigemptyset(&handler.sa_mask);

    if (sigaction(signal, &handler, NULL) != 0) {
        atomic_store(&descriptors[signal], before);
        return false;
    }

    return true;
}
