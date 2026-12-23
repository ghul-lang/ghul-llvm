/*
 * The program's calls to foreign functions, once a second thread can run.
 *
 * The collector stops a thread for a collection with a signal, which
 * interrupts a system call the thread is making in foreign code: a blocking
 * call fails with EINTR. So, once a second thread has started, each foreign
 * call is made in the collector's foreign state. The thread records how far
 * down its stack the collector must scan, with the callee-saved registers
 * stored above that point, and the collector claims it instead of sending
 * the signal. The thread can go on running foreign code while a collection
 * runs; it cannot leave the foreign state until the collection is over.
 *
 * A program with one thread is never stopped by a signal, so until a second
 * thread starts the program skips these, and $ghul_foreign_call_begin
 * returns at once if it is called.
 */

#define GC_THREADS
#include "../internal.h"

#include <gc.h>
#include <stdatomic.h>

_Atomic bool $ghul_threads_started;

_Thread_local bool $libghul_in_foreign;
_Thread_local void *$libghul_foreign_sp;

/* The collector's record of the calling thread, while it is registered. */
static _Thread_local void *thread_handle;

void *$libghul_thread_handle(void) {
    if (!thread_handle) {
        struct GC_stack_base base;
        thread_handle = GC_get_my_stackbottom(&base);
    }

    return thread_handle;
}

void $libghul_forget_thread_handle(void) {
    thread_handle = NULL;
}

void $libghul_note_thread_started(void) {
    atomic_store_explicit(&$ghul_threads_started, true, memory_order_relaxed);
}

/* Reached from $ghul_foreign_call_begin once the registers are stored. */
__attribute__((used, noinline)) int32_t $libghul_foreign_call_begin(void) {
    if (!atomic_load_explicit(&$ghul_threads_started, memory_order_relaxed)) {
        return 0;
    }

    /* Everything of the caller's is above this frame. */
    void *sp = __builtin_frame_address(0);

    $libghul_foreign_sp = sp;
    $libghul_in_foreign = true;

    GC_foreign_enter($libghul_thread_handle(), sp);

    return 1;
}

void $ghul_foreign_call_end(int32_t entered) {
    if (entered) {
        GC_foreign_leave(thread_handle);
        $libghul_in_foreign = false;
    }
}

/*
 * Stores the caller's callee-saved registers in `saved`, in the caller's
 * frame, where the collector scans them, before anything can change them,
 * then continues in $libghul_foreign_call_begin.
 */
#if defined(__x86_64__)
__asm__(
    ".section .text.$ghul_foreign_call_begin,\"ax\",@progbits\n"
    ".globl \"$ghul_foreign_call_begin\"\n"
    ".type \"$ghul_foreign_call_begin\",@function\n"
    "\"$ghul_foreign_call_begin\":\n"
    "    movq %rbx, 0(%rdi)\n"
    "    movq %rbp, 8(%rdi)\n"
    "    movq %r12, 16(%rdi)\n"
    "    movq %r13, 24(%rdi)\n"
    "    movq %r14, 32(%rdi)\n"
    "    movq %r15, 40(%rdi)\n"
    "    jmp \"$libghul_foreign_call_begin\"\n"
    ".size \"$ghul_foreign_call_begin\", .-\"$ghul_foreign_call_begin\"\n"
    ".text\n");
#elif defined(__aarch64__)
__asm__(
    ".section .text.$ghul_foreign_call_begin,\"ax\",@progbits\n"
    ".globl \"$ghul_foreign_call_begin\"\n"
    ".type \"$ghul_foreign_call_begin\",%function\n"
    "\"$ghul_foreign_call_begin\":\n"
    "    stp x19, x20, [x0]\n"
    "    stp x21, x22, [x0, #16]\n"
    "    stp x23, x24, [x0, #32]\n"
    "    stp x25, x26, [x0, #48]\n"
    "    stp x27, x28, [x0, #64]\n"
    "    str x29, [x0, #80]\n"
    "    b \"$libghul_foreign_call_begin\"\n"
    ".size \"$ghul_foreign_call_begin\", .-\"$ghul_foreign_call_begin\"\n"
    ".text\n");
#else
#error "no $ghul_foreign_call_begin for this architecture"
#endif
