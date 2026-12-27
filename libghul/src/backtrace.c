/*
 * The backtrace printed after an unhandled exception or a fatal signal: one
 * frame per line, innermost first, each named from the executable's own
 * symbol table, with its file and line where the program carries debug
 * information.
 *
 * The stack is walked with libunwind, from the frames still live when the
 * report is made: a raise that found no handler returns to $ghul_throw with
 * the stack as it was, and a signal handler is handed the interrupted
 * registers, which the walk is seeded with, since the unwinder cannot step
 * out of a signal frame on this target. libbacktrace names each address.
 * Nothing here runs until a report is made, and nothing allocates from the
 * collector or the C heap, so a report can be made from a signal handler.
 */

#include "internal.h"

#include <backtrace.h>
#include <errno.h>
#include <libunwind.h>
#include <pthread.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

/* How many frames are named before the rest are only counted. */
#define FRAME_LIMIT 100

static struct backtrace_state *state;

/* Text the program defines for a report in which no frame has a file and line,
   ending in a newline; a program need not define it. */
extern const char $ghul_backtrace_hint[] __attribute__((weak));

/* Whether any frame of the report had a file and line. */
static int had_lines;

static void write_error(const char *text, size_t length) {
    while (length > 0) {
        ssize_t written = write(2, text, length);

        /* The collector stops other threads with signals, which can
           interrupt a write. */
        if (written < 0 && errno == EINTR) {
            continue;
        }

        if (written <= 0) {
            return;
        }

        text += written;
        length -= (size_t)written;
    }
}

static void write_text(const char *text) {
    write_error(text, strlen(text));
}

static void write_number(uintptr_t value) {
    char digits[24];
    size_t at = sizeof digits;

    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value);

    write_error(digits + at, sizeof digits - at);
}

static void ignore_error(void *data, const char *message, int number) {
    (void)data;
    (void)message;
    (void)number;
}

typedef struct {
    const char *name;
    const char *file;
    int line;
    int lines;
} frame;

static void found_symbol(void *data, uintptr_t pc, const char *name, uintptr_t value, uintptr_t size) {
    (void)pc;
    (void)value;
    (void)size;

    ((frame *)data)->name = name;
}

static int is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

/* The end of `name`, or where the number after its last `.` starts. */
static const char *end_of_name(const char *name) {
    const char *end = name + strlen(name);
    const char *digits = end;

    while (digits > name && digits[-1] >= '0' && digits[-1] <= '9') {
        digits--;
    }

    return digits < end && digits > name + 1 && digits[-1] == '.' ? digits - 1 : end;
}

/*
 * The length of `get_` or `set_` if `text` starts with one of them, or 0.
 */
static size_t accessor_prefix(const char *text) {
    return !strncmp(text, "get_", 4) || !strncmp(text, "set_", 4) ? 4 : 0;
}

/*
 * Whether `part`, a part of a function's name, is the read or the assignment
 * of an indexer, with or without a mark: `get_Item` or `set_Item`.
 */
static int is_indexer(const char *part, const char *end) {
    if (*part == '$') {
        part++;
    }

    size_t length = accessor_prefix(part);

    if (!length || strncmp(part + length, "Item", 4)) {
        return 0;
    }

    part += length + 4;
    return part == end || *part == '.' || *part == '[';
}

/*
 * Writes a function's name without the marks the compiler puts in a symbol to
 * keep it apart from C's and from the program's own names: the `$global.`
 * before a function outside every namespace, and the `$` that starts a part
 * of the name the compiler made, as in `run.$closure` and `Thing.$get_size`.
 * A `$` with no letter after it is the operator of that name. The number that
 * tells apart two functions with the same name, as in `run.$closure.2`, is
 * left out too: a name the program gives never ends in one.
 *
 * A property's accessor is written as the property, `Thing.size`, and an
 * indexer's as `Thing[...]`, after any type arguments.
 */
static void write_name(const char *name) {
    static const char global[] = "$global.";

    if (!strcmp(name, "$ghul_entry")) {
        write_text("entry");
        return;
    }

    if (!strncmp(name, global, sizeof global - 1)) {
        name += sizeof global - 1;
    }

    const char *start = name;
    const char *end = end_of_name(name);

    while (name < end) {
        if (*name == '.' && is_indexer(name + 1, end)) {
            write_error(start, (size_t)(name - start));
            start = strstr(name, "Item") + 4;
            name = *start == '[' ? end : start;
            write_error(start, (size_t)(name - start));
            write_text("[...]");
            start = name;
        } else if (*name == '$' && is_letter(name[1])) {
            write_error(start, (size_t)(name - start));
            name++;
            name += accessor_prefix(name);
            start = name;
        } else {
            name++;
        }
    }

    write_error(start, (size_t)(name - start));
}

static void write_frame(const char *name, const char *file, int line) {
    write_text("   at ");
    write_name(name ? name : "???");

    if (file && line > 0) {
        write_text(" in ");
        write_text(file);
        write_text(":line ");
        write_number((uintptr_t)line);
        had_lines = 1;
    }

    write_text("\n");
}

/*
 * Called once for each function the address is in, the innermost inlined
 * function first, where there is line information; without it, once with
 * nothing known.
 */
static int found_line(void *data, uintptr_t pc, const char *file, int line, const char *function) {
    (void)pc;
    frame *f = data;

    if (!function) {
        f->file = file;
        f->line = line;
        return 0;
    }

    write_frame(function, file, line);
    f->lines++;
    return 0;
}

static const char *symbol_name(uintptr_t pc) {
    frame f = {0};
    backtrace_syminfo(state, pc, found_symbol, ignore_error, &f);
    return f.name;
}

/* The throw or stop and libghul's own frames, above the frame that threw or faulted. */
static int is_library_frame(const char *name) {
    return name && (!strncmp(name, "$ghul_throw", 11) || !strcmp(name, "$ghul_stop") || !strncmp(name, "$libghul_", 9));
}

static int is_outermost(const char *name) {
    return name && !strcmp(name, "main");
}

/*
 * Writes the frames from the cursor outwards. `exact` says the first frame's
 * address is the instruction that was running rather than a return
 * address; every later frame's is a return address, so the address one
 * before it is the call.
 */
static void create_state(void) {
    state = backtrace_create_state(NULL, 1, ignore_error, NULL);
}

static void write_frames(unw_cursor_t *cursor, int exact) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, create_state);

    int named = 0;
    uintptr_t more = 0;
    int leading = 1;

    had_lines = 0;

    do {
        unw_word_t ip;

        if (unw_get_reg(cursor, UNW_REG_IP, &ip) != 0 || ip == 0) {
            break;
        }

        uintptr_t pc = exact ? (uintptr_t)ip : (uintptr_t)ip - 1;
        exact = 0;

        const char *name = state ? symbol_name(pc) : NULL;

        // The entry wrapper is shown only where everything was inlined into
        // it, leaving no other frame.
        if (is_outermost(name) || (named > 0 && name && !strcmp(name, "$ghul_entry"))) {
            break;
        }

        if (leading && is_library_frame(name)) {
            continue;
        }

        leading = 0;

        if (named >= FRAME_LIMIT) {
            more++;
            continue;
        }

        named++;

        frame f = {0};

        if (state) {
            backtrace_pcinfo(state, pc, found_line, ignore_error, &f);
        }

        if (!f.lines) {
            write_frame(name, f.file, f.line);
        }
    } while (unw_step(cursor) > 0);

    if (more) {
        write_text("   ... ");
        write_number(more);
        write_text(" more frames\n");
    }

    if (named > 0 && !had_lines && $ghul_backtrace_hint) {
        write_text($ghul_backtrace_hint);
    }
}

void $libghul_write_backtrace(void) {
    unw_context_t context;
    unw_cursor_t cursor;

    if (unw_getcontext(&context) != 0 || unw_init_local(&cursor, &context) != 0) {
        return;
    }

    write_frames(&cursor, 0);
}

void $libghul_write_signal_backtrace(void *signal_context) {
    unw_context_t context;
    unw_cursor_t cursor;

    if (unw_getcontext(&context) != 0 || unw_init_local(&cursor, &context) != 0) {
        return;
    }

#if defined(__x86_64__)

    greg_t *registers = ((ucontext_t *)signal_context)->uc_mcontext.gregs;

    static const struct {
        int unwind;
        int signal;
    } map[] = {
        {UNW_X86_64_RAX, REG_RAX}, {UNW_X86_64_RDX, REG_RDX}, {UNW_X86_64_RCX, REG_RCX},
        {UNW_X86_64_RBX, REG_RBX}, {UNW_X86_64_RSI, REG_RSI}, {UNW_X86_64_RDI, REG_RDI},
        {UNW_X86_64_RBP, REG_RBP}, {UNW_X86_64_R8, REG_R8},   {UNW_X86_64_R9, REG_R9},
        {UNW_X86_64_R10, REG_R10}, {UNW_X86_64_R11, REG_R11}, {UNW_X86_64_R12, REG_R12},
        {UNW_X86_64_R13, REG_R13}, {UNW_X86_64_R14, REG_R14}, {UNW_X86_64_R15, REG_R15},
    };

    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        unw_set_reg(&cursor, map[i].unwind, (unw_word_t)registers[map[i].signal]);
    }

    unw_set_reg(&cursor, UNW_REG_SP, (unw_word_t)registers[REG_RSP]);

    /* Last, since setting it looks up the frame the address is in. */
    if (unw_set_reg(&cursor, UNW_REG_IP, (unw_word_t)registers[REG_RIP]) != 0) {
        return;
    }

#elif defined(__aarch64__)

    /* musl's mcontext on arm64 is struct sigcontext: the 31 general
     * registers in regs[], then sp and pc separately. libunwind numbers
     * x0..x30 as UNW_AARCH64_X0 + n, which covers fp (x29) and lr (x30). */
    mcontext_t *m = &((ucontext_t *)signal_context)->uc_mcontext;

    for (int i = 0; i <= 30; i++) {
        unw_set_reg(&cursor, UNW_AARCH64_X0 + i, (unw_word_t)m->regs[i]);
    }

    unw_set_reg(&cursor, UNW_REG_SP, (unw_word_t)m->sp);

    /* Last, since setting it looks up the frame the address is in. The
     * unwinder takes the frame for a call's and looks its rules up at the
     * address before this one, which for a fault in a prologue is the rule
     * from before the stack was adjusted. One past the faulting instruction
     * makes it look up the faulting instruction's own. */
    if (unw_set_reg(&cursor, UNW_REG_IP, (unw_word_t)m->pc + 1) != 0) {
        return;
    }

    write_frames(&cursor, 0);
    return;

#else
#error "no signal register map for this architecture"
#endif

    write_frames(&cursor, 1);
}
