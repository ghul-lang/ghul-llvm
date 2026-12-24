/*
 * What a failed check does in code that must not allocate: it ends the
 * program, with a report that allocates nothing from the collected heap.
 *
 * In a file of its own, so that a program can define $ghul_stop itself.
 */

#include "internal.h"

_Noreturn __attribute__((cold, noinline)) void $ghul_stop(const char *what) {
    $libghul_stop_report(what, NULL);
}
