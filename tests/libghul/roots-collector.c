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

#include <pthread.h>
#include <stdatomic.h>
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

/* The same for a thread that is stopped, wherever it is, which can also hold a
   value in a register a call doesn't preserve. */
void $libghul_threads_begin(uintptr_t cells);
void $libghul_threads_stop(void);
void $libghul_threads_resume(void);
uintptr_t $libghul_threads_next(uintptr_t previous);
uintptr_t $libghul_threads_current(void);
void $libghul_heap_lock(void);
void $libghul_heap_unlock(void);
uintptr_t $libghul_thread_new(void);
int32_t $libghul_thread_register(uintptr_t record);
void $libghul_thread_leave(int32_t entered);

static atomic_int ready;
static atomic_int release;
static int which;

#if defined(__x86_64__)
#define SPIN(name)                                                            \
    __asm__ volatile("push %%" name "\n\tmov %1, %%" name "\n\tnot %%" name "\n\t" \
                     "movl $1, %0\n1:\tpause\n\tcmpl $0, %2\n\tje 1b\n\t"       \
                     "pop %%" name                                            \
                     : "+m"(ready) : "m"(wanted), "m"(release) : "cc", "memory");
#define SPIN_VECTOR(name)                                                     \
    __asm__ volatile("mov %1, %%rax\n\tnot %%rax\n\tmovq %%rax, %%" name "\n\t"   \
                     "xor %%eax, %%eax\n\tmovl $1, %0\n1:\tpause\n\t"          \
                     "cmpl $0, %2\n\tje 1b"                                   \
                     : "+m"(ready) : "m"(wanted), "m"(release) : "rax", name, "cc", "memory");
#define REGISTERS                                                             \
    X(1, SPIN("rax")) X(2, SPIN("rbx")) X(3, SPIN("rcx")) X(4, SPIN("rdx"))   \
    X(5, SPIN("rsi")) X(6, SPIN("rdi")) X(7, SPIN("rbp")) X(8, SPIN("r8"))    \
    X(9, SPIN("r9")) X(10, SPIN("r10")) X(11, SPIN("r11")) X(12, SPIN("r12")) \
    X(13, SPIN("r13")) X(14, SPIN("r14")) X(15, SPIN("r15"))                  \
    X(16, SPIN_VECTOR("xmm0")) X(17, SPIN_VECTOR("xmm7")) X(18, SPIN_VECTOR("xmm15"))
enum { REGISTER_COUNT = 18 };
#elif defined(__aarch64__)
/* The addresses are in x16 and x17 while `name` holds the value. */
#define SPIN(name)                                                            \
    __asm__ volatile("mov x16, %0\n\tmov x17, %2\n\tldr x9, %1\n\tmvn x9, x9\n\t" \
                     "mov " name ", x9\n\t" CLEAR_X9(name)                    \
                     "mov w15, #1\n\tstr w15, [x16]\n"                       \
                     "1:\tldr w15, [x17]\n\tcbz w15, 1b"                      \
                     : : "r"(&ready), "m"(wanted), "r"(&release)              \
                     : "x9", "x15", "x16", "x17", name, "cc", "memory");
#define CLEAR_X9(name) "mov x9, xzr\n\t"
#define SPIN_VECTOR(name)                                                     \
    __asm__ volatile("mov x16, %0\n\tmov x17, %2\n\tldr x9, %1\n\tmvn x9, x9\n\t" \
                     "fmov " name ", x9\n\tmov x9, xzr\n\t"                  \
                     "mov w15, #1\n\tstr w15, [x16]\n"                       \
                     "1:\tldr w15, [x17]\n\tcbz w15, 1b"                      \
                     : : "r"(&ready), "m"(wanted), "r"(&release)              \
                     : "x9", "x15", "x16", "x17", name, "cc", "memory");
#define REGISTERS                                                             \
    X(1, SPIN("x0")) X(2, SPIN("x1")) X(3, SPIN("x7")) X(4, SPIN("x8"))       \
    X(5, SPIN("x10")) X(6, SPIN("x14")) X(7, SPIN("x19")) X(8, SPIN("x24"))   \
    X(9, SPIN("x28")) X(10, SPIN("x30")) X(11, SPIN_VECTOR("d0"))             \
    X(12, SPIN_VECTOR("d8")) X(13, SPIN_VECTOR("d31"))
enum { REGISTER_COUNT = 13 };
#endif

static void *hold_and_spin(void *record) {
    int32_t entered = $libghul_thread_register((uintptr_t)record);

    switch (which) {
#define X(number, code) case number: code break;
        REGISTERS
#undef X
    }

    $libghul_thread_leave(entered);
    return NULL;
}

/* Answers the number of the first register whose value isn't found, or 0. */
int32_t check_stopped_registers(void) {
    $libghul_threads_begin(0);

    for (which = 1; which <= REGISTER_COUNT; ++which) {
        wanted = 0x2345678900 + which;
        found = false;
        atomic_store(&ready, 0);
        atomic_store(&release, 0);

        pthread_t thread;

        if (pthread_create(&thread, NULL, hold_and_spin, (void *)$libghul_thread_new()) != 0) {
            abort();
        }

        while (!atomic_load(&ready)) {
        }

        $libghul_heap_lock();
        $libghul_threads_stop();

        for (uintptr_t t = 0; (t = $libghul_threads_next(t)) != 0;) {
            const uintptr_t *stack = (const uintptr_t *)t;

            if (t != $libghul_threads_current()) {
                for (uintptr_t at = stack[1]; at < stack[2]; at += 8) {
                    found |= *(const uintptr_t *)at == ~wanted;
                }
            }
        }

        $libghul_threads_resume();
        $libghul_heap_unlock();
        atomic_store(&release, 1);
        pthread_join(thread, NULL);

        if (!found) {
            return which;
        }
    }

    return 0;
}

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
