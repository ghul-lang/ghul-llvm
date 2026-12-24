/*
 * A collector for the root tests, standing in for the one written in ghūl.
 * It collects at every allocation, from the recorded roots alone, and
 * overwrites what they do not reach, so a reference that was not recorded
 * is read back as 0x5D bytes. ROOTS_IGNORE_FRAMES has it pass over the
 * frames, which has to make the tests fail.
 *
 * With SCAN defined it scans the stack instead, for the same programs built
 * with a collector that asks for the stack. ROOTS_IGNORE_STACK then has it
 * pass over the stack, which has to make them fail too.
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

/* In roots-scan.ll. Calls scan_from with the lowest address to read. */
void scan_stack(void);
uintptr_t $libghul_stack_high(void);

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

#ifdef SCAN
/* What the tests of registers look for, and whether a scan came across it. */
static uintptr_t wanted;
static bool found;

void scan_from(const uintptr_t *low) {
    const uintptr_t *high = (const uintptr_t *)$libghul_stack_high();

    if ((uintptr_t)low % 8 != 0 || low >= high) {
        abort();
    }

    /* The two lowest words can be this function's own saved registers, which
       would hide that scan_stack has not saved them. */
    for (const uintptr_t *at = low + 2; at < high; ++at) {
        found |= *at == ~wanted;

        /* An address just past an object counts as one inside it. */
        uintptr_t words[] = {*at, *at - 1};
        mark(words, 2);
    }
}

/* Has each register a call preserves hold the only copy of a value, in turn.
   Answers the number of the first the scan misses, or 0. */
#define TRY(name)                                                             \
    ++tried;                                                                  \
    wanted = 0x1234567800 + tried;                                            \
    found = false;                                                            \
    HOLD(name);                                                               \
    if (!found) {                                                             \
        return tried;                                                         \
    }

#if defined(__x86_64__)
#define HOLD(name)                                                            \
    __asm__ volatile("push %%" name "\n\tpush %%rax\n\t"                      \
                     "mov %0, %%" name "\n\tnot %%" name "\n\t"               \
                     "call scan_stack\n\t"                                    \
                     "pop %%rax\n\tpop %%" name                               \
                     : : "m"(wanted)                                          \
                     : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "cc", "memory")

__attribute__((noinline)) int32_t check_registers(void) {
    int tried = 0;

    /* A call the C compiler sees, so that it aligns the stack for one and
       keeps nothing below it. */
    scan_stack();

    TRY("rbx") TRY("r12") TRY("r13") TRY("r14") TRY("r15") TRY("rbp")
    return 0;
}
#elif defined(__aarch64__)
#define HOLD(name)                                                            \
    __asm__ volatile("ldr x9, %0\n\tmvn x9, x9\n\tfmov " name ", x9\n\t"      \
                     "mov x9, xzr\n\tbl scan_stack"                           \
                     : : "m"(wanted) : CLOBBERED)
#define CLOBBERED                                                             \
    "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", \
        "x12", "x13", "x14", "x15", "x16", "x17", "x19", "x20", "x21", "x22", \
        "x23", "x24", "x25", "x26", "x27", "x28", "x30", "v0", "v1", "v2",    \
        "v3", "v4", "v5", "v6", "v7", "d8", "d9", "d10", "d11", "d12", "d13", \
        "d14", "d15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", \
        "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", "cc", "memory"

__attribute__((noinline)) int32_t check_registers(void) {
    int tried = 0;

    /* A call the C compiler sees, so that it aligns the stack for one and
       keeps nothing below it. */
    scan_stack();

    TRY("d8") TRY("d9") TRY("d10") TRY("d11") TRY("d12") TRY("d13") TRY("d14") TRY("d15")
#undef HOLD
#define HOLD(name)                                                            \
    __asm__ volatile("ldr " name ", %0\n\tmvn " name ", " name "\n\t"         \
                     "bl scan_stack"                                          \
                     : : "m"(wanted) : CLOBBERED)
    TRY("x19") TRY("x20") TRY("x21") TRY("x22") TRY("x23")
    TRY("x24") TRY("x25") TRY("x26") TRY("x27") TRY("x28")
    return 0;
}
#endif

static void mark_stack(void) {
    if (!getenv("ROOTS_IGNORE_STACK")) {
        scan_stack();
    }
}
#else
static void mark_stack(void) {
    if (!getenv("ROOTS_IGNORE_FRAMES")) {
        for (frame *f = $ghul_root_frame(); f; f = f->previous) {
            mark(f->words, f->count);
        }
    }
}
#endif

static void collect(void) {
    for (int i = 0; i < count; ++i) {
        objects[i].marked = false;
    }

    global *table = $ghul_root_table();

    for (size_t i = 0; i < $ghul_root_count(); ++i) {
        mark(table[i].words, table[i].count);
    }

    mark_stack();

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
