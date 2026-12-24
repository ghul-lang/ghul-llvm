/*
 * What libghul's own C asks of the garbage collector, beside the operations
 * the program calls, which ghul.h declares. The files in boehm/ define both,
 * and the foreign calls and threads, which depend on how a collector finds
 * and stops threads. No other file here names a collector.
 */

#ifndef LIBGHUL_COLLECTOR_H
#define LIBGHUL_COLLECTOR_H

#include <stdbool.h>
#include <stddef.h>

/* Called once, on the main thread, before anything is allocated. */
void $libghul_collector_start(void);

/* Starts the collector's own threads, where it has any. */
void $libghul_collector_start_markers(void);

/* Memory the collector scans and reclaims, zeroed. NULL where there is no
   more, as for the others here. */
void *$libghul_collector_alloc(size_t size);

/* The same, holding no references, and not zeroed. */
void *$libghul_collector_alloc_atomic(size_t size);

/* Resizes memory either of those answered, keeping its kind. */
void *$libghul_collector_realloc(void *memory, size_t size);

/* Memory the collector scans but never reclaims, zeroed: a root, until it is
   passed to $libghul_collector_free. */
void *$libghul_collector_alloc_root(size_t size);

/* Frees memory any of those answered. */
void $libghul_collector_free(void *memory);

/* What has been allocated since the last collection. */
size_t $libghul_collector_bytes_since_collection(void);

/* Collects, giving up where `stop` answers other than 0 part of the way
   through. Answers whether the collection finished. */
bool $libghul_collector_try_collect(int (*stop)(void));

/* Between these, nothing is collected. The exception for a read through null
   is made while the callers of the function that read it hold references they
   have had no reason to record. */
void $libghul_collector_hold(void);
void $libghul_collector_release(void);

/* The calling thread runs foreign code between these, and holds no reference
   below `sp` on its stack. A collection doesn't interrupt it, and the second
   waits for one to end. */
void $libghul_collector_enter_foreign(void *sp);
void $libghul_collector_leave_foreign(void);

#endif
