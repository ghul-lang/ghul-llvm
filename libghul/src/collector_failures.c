/*
 * How a program with a collector of its own ends where the collector cannot
 * go on. The collector cannot throw there, since an exception is allocated.
 */

#include "internal.h"

_Noreturn void $libghul_out_of_memory(void) {
    $libghul_fail("Out of memory.\n");
}

_Noreturn void $libghul_refuse_foreign_thread(void) {
    $libghul_fail("Foreign code called the program on a thread of its own, which a program with this garbage collector does not support.\n");
}
