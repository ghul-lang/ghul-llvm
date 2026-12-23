/*
 * main, for a program whose entry is ghūl's. It is alone in this file so that
 * the linker leaves it out of a program that has a main of its own, in C.
 */

#include "collector.h"
#include "internal.h"


/* Defined in a program with functions that foreign code calls by name. */
extern void $libghul_foreign_init(void) __attribute__((weak));

/* Referring to it links this file whatever else defines main, so that two
   entries are a link error rather than one of them going unused. */
const char $ghul_own_main = 0;

int main(int argc, char **argv) {
    $libghul_start();
    $libghul_arguments_init(argc, argv);

    /* The collector's marker threads start here rather than at the program's
       first pthread_create, which a ghūl program never calls. Under the
       single-threaded collector, starting them does nothing. */
    $libghul_collector_start_markers();

    if ($libghul_foreign_init) {
        $libghul_foreign_init();
    }

    return $ghul_entry();
}
