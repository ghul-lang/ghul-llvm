/*
 * Where the calling thread's stack ends, for a collector that scans it. Only a
 * program that has a collector of its own links this.
 */

#include <pthread.h>
#include <stdint.h>

#include "internal.h"

uintptr_t $libghul_stack_high(void) {
    pthread_attr_t attributes;
    void *lowest;
    size_t size;

    if (pthread_getattr_np(pthread_self(), &attributes) != 0) {
        return 0;
    }

    int found = pthread_attr_getstack(&attributes, &lowest, &size) == 0;
    pthread_attr_destroy(&attributes);

    return found ? (uintptr_t)lowest + size : 0;
}
