/*
 * A collector for the root tests, standing in for the one written in ghūl.
 * It collects at every allocation, from the recorded roots alone, and
 * overwrites what they do not reach, so a reference that was not recorded
 * is read back as 0x5D bytes. ROOTS_IGNORE_FRAMES has it pass over the
 * frames, which has to make the tests fail.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { MAXIMUM = 65536 };

typedef struct {
    uintptr_t address;
    size_t size;
    bool marked;
    bool freed;
} object;

typedef struct frame {
    struct frame *previous;
    size_t count;
    uintptr_t words[];
} frame;

typedef struct {
    uintptr_t *words;
    size_t count;
} global;

global *$ghul_root_table(void);
size_t $ghul_root_count(void);
frame *$ghul_root_frame(void);

static object objects[MAXIMUM];
static int count;
static int held;

static void mark(const uintptr_t *words, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        for (int j = 0; j < count; ++j) {
            object *o = &objects[j];

            if (words[i] >= o->address && words[i] < o->address + o->size && !o->marked) {
                o->marked = true;
                mark((const uintptr_t *)o->address, o->size / 8);
            }
        }
    }
}

static void collect(void) {
    for (int i = 0; i < count; ++i) {
        objects[i].marked = false;
    }

    global *table = $ghul_root_table();

    for (size_t i = 0; i < $ghul_root_count(); ++i) {
        mark(table[i].words, table[i].count);
    }

    if (!getenv("ROOTS_IGNORE_FRAMES")) {
        for (frame *f = $ghul_root_frame(); f; f = f->previous) {
            mark(f->words, f->count);
        }
    }

    for (int i = 0; i < count; ++i) {
        if (!objects[i].marked && !objects[i].freed) {
            objects[i].freed = true;
            memset((void *)objects[i].address, 0x5D, objects[i].size);
        }
    }
}

static void *allocate(size_t size) {
    if (count == MAXIMUM) {
        abort();
    }

    object *o = &objects[count++];

    o->address = (uintptr_t)calloc(1, size);
    o->size = size;

    return (void *)o->address;
}

void *$ghul_alloc(size_t size) {
    if (!held) {
        collect();
    }

    return allocate(size);
}

void *$ghul_alloc_atomic(size_t size) { return $ghul_alloc(size); }

/* Calls back into the program, as foreign code can, then reads the marker of
   what it was given. */
uint64_t call_back(const uint64_t *given, void (*action)(void)) {
    action();
    return given[3];
}

void $libghul_collector_start(void) {}
void $libghul_collector_start_markers(void) {}
void *$libghul_collector_alloc(size_t size) { return allocate(size); }
void *$libghul_collector_alloc_atomic(size_t size) { return allocate(size); }
void *$libghul_collector_alloc_root(size_t size) { return calloc(1, size); }
void $libghul_collector_free(void *memory) { (void)memory; }
void $libghul_collector_hold(void) { ++held; }
void $libghul_collector_release(void) { --held; }
void *$libghul_collector_realloc(void *memory, size_t size) {
    void *larger = allocate(size);

    for (int i = 0; i < count; ++i) {
        if (objects[i].address == (uintptr_t)memory) {
            memcpy(larger, memory, objects[i].size < size ? objects[i].size : size);
        }
    }

    return larger;
}

size_t $libghul_collector_bytes_since_collection(void) { return 0; }
bool $libghul_collector_try_collect(int (*stop)(void)) { return !stop(); }
int32_t $ghul_foreign_enter(void) { return 0; }
void $ghul_foreign_leave(int32_t entered) { (void)entered; }
