/*
 * The interface between a ghūl program compiled for the LLVM target and the
 * native support library it is linked with (libghul.a). README.md describes it in
 * full; this header is the authority on the C signatures.
 *
 * Two directions:
 *
 * - The program defines $ghul_entry, $ghul_make_string, $ghul_make_bytes,
 *   $ghul_report_unhandled, $ghul_make_null_reference and $ghul_exit_sweep,
 *   which libghul calls.
 * - libghul defines main, $ghul_alloc, $ghul_alloc_atomic, $ghul_throw,
 *   $ghul_caught, $ghul_personality and one ghul_host_<operation> function per
 *   host operation the core library declares with
 *   @intrinsic("host.<operation>").
 *
 * A string crosses the boundary as a pointer to its UTF-16 code units and a
 * count of them, never as the program's own string object, so libghul
 * does not depend on how the program lays strings out.
 */

#ifndef GHUL_H
#define GHUL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The ABI version. A change to anything in this header that a compiled
 * program depends on raises it.
 */
#define GHUL_ABI_VERSION 4

/*
 * Defined by libghul, so a program can refer to it and fail to link
 * against a libghul of another ABI version rather than fail when it runs.
 * Version 2 added exceptions that a landing pad can catch; version 3 put a
 * `$` in front of every name on either side of the boundary, which no ghūl
 * identifier can contain; version 4 left an object's descriptor for the
 * program to store, so the optimiser sees every store that initialises one.
 */
extern const int32_t $ghul_abi_4;

/* --- Defined by the program -------------------------------------------- */

/*
 * The program's entry point. Its result is the process's exit status.
 * libghul has initialised the collector and kept the command-line arguments
 * before calling it. A program whose main is in C defines none.
 */
int32_t $ghul_entry(void);

/*
 * Builds one of the program's strings from `length` UTF-16 code units.
 * libghul calls it for every host operation that answers a string. The code
 * units are only valid for the duration of the call, so it copies them.
 */
void *$ghul_make_string(const uint16_t *chars, int32_t length);

/*
 * Builds one of the program's ubyte[] arrays from `length` bytes, for every
 * host operation that answers one. The bytes are only valid for the
 * duration of the call, so it copies them. A ubyte[] argument crosses the
 * other way as two parameters: `const uint8_t *bytes, int32_t length`.
 */
void *$ghul_make_bytes(const uint8_t *bytes, int32_t length);

/*
 * Writes the first line .NET prints for an exception nothing caught,
 * "Unhandled exception. <Type>: <message>" and a newline, through
 * $ghul_host_write to stream 2. libghul calls it before ending the
 * process, so libghul needs to know nothing of how an exception or its
 * message is laid out. A program that never throws need not define it.
 */
void $ghul_report_unhandled(void *exception);

/*
 * Flushes and closes what the program's core library still holds open: files
 * written and not disposed, descriptors not closed. libghul calls it once as
 * the program ends, on return from $ghul_entry, on exit, and after an
 * exception nothing caught has been reported, before standard output is
 * flushed. It is not called where a host takes an unhandled exception back
 * to carry on running. A program that keeps no such state need not define it.
 */
void $ghul_exit_sweep(void);

/*
 * Calls `action`, a function value that takes nothing and answers
 * nothing, on a thread $ghul_host_thread_start started, which ends when it
 * returns. An exception it lets escape is unhandled, as on the main thread,
 * so the program's own thread type catches everything first. A program that
 * starts no thread need not define it.
 */
void $ghul_thread_entry(void *action);

/*
 * Makes the exception a read through null throws. libghul calls it when a read
 * through null faults, and throws what it answers, so the program raises the
 * same exception it throws for null anywhere else. A program that does
 * not define it ends on a read through null with SIGSEGV.
 */
void *$ghul_make_null_reference(void);

/* --- Allocation -------------------------------------------------------- */

/*
 * Allocates an object of `size` bytes, header included, from the garbage
 * collected heap, which the collector scans for pointers. The memory is
 * zeroed, as the collector answers it; the program stores the object's
 * descriptor in its first word.
 */
void *$ghul_alloc(size_t size);

/*
 * As $ghul_alloc, for an object that holds no pointers to the heap, such as
 * an array of numbers or a string's code units. The collector does not scan
 * it, and the memory is not zeroed: the program stores everything the object
 * holds, its descriptor included.
 */
void *$ghul_alloc_atomic(size_t size);

/*
 * A shallow copy of `object`: every byte of its allocation, descriptor
 * included, in a new allocation of the same kind, so a copy of an atomic
 * object is atomic too. The collector may give the copy a larger block.
 */
void *$ghul_clone(const void *object);

/*
 * A hash of `object`'s identity, the same for as long as it lives, since
 * the collector never moves it.
 */
int32_t $ghul_identity_hash(const void *object);

/*
 * Has the collector call `finalizer` with `object` once the object is
 * unreachable, before its memory is reused. Everything the object refers to
 * is still in memory when it runs, and the finalizers of finalizable objects
 * it refers to run after it; finalizable objects in a cycle are never
 * finalized. A finalizer must not throw: it runs inside whatever allocation
 * started the collection.
 */
void $ghul_register_finalizer(void *object, void (*finalizer)(void *object));

/*
 * Runs `initialise` once, however many threads reach it, for the static
 * initialiser whose guard is `*flag`. The guard is 0 before it starts and 2
 * once it has finished, which the program tests inline with an acquire load
 * before calling this: only a first use, or a use while another thread is
 * still initialising, comes here. A thread that arrives while another runs
 * the initialiser waits for it to finish; the thread running it returns at
 * once, so the initialiser can use its own type. Where the initialiser
 * throws, the guard goes back to 0, so a later use runs it again.
 */
void $ghul_static_init(int32_t *flag, void (*initialise)(void));

/*
 * A program with a $ghul_entry refers to this, so that linking it with a main
 * in C is an error. Otherwise C's main takes the place of libghul's, and
 * nothing calls $ghul_entry.
 */
extern const char $ghul_own_main;

/* --- Calls from foreign code ------------------------------------------- */

/*
 * A function the program defines for foreign code to call by name calls
 * $ghul_foreign_enter before it runs any of the program's code, and passes
 * what that answers to $ghul_foreign_leave as it returns. In between, the
 * calling thread can allocate and is scanned by the collector, whoever started
 * it. Calls nest. No exception may pass out of such a function.
 *
 * A program that refers to $ghul_foreign_enter may have its main in C, and
 * then defines no $ghul_entry. The runtime starts before main, with no
 * command-line arguments.
 */
int32_t $ghul_foreign_enter(void);
void $ghul_foreign_leave(int32_t entered);

/* --- A collector of the program's own -------------------------------- */

/*
 * The address just past the oldest word of the calling thread's stack, or 0
 * where the system does not say. A collector that scans the stack reads from
 * $ghul_stack_low, which ghul-llvm defines, to here.
 */
uintptr_t $libghul_stack_high(void);

/* --- Calls to foreign code ------------------------------------------- */

/*
 * The program brackets each call to a foreign function with these. Before
 * the call, with its arguments worked out, it stores every argument that is
 * a pointer into `saved`, from GHUL_FOREIGN_SAVED_REGISTERS on, and calls
 * $ghul_foreign_call_begin(saved), which stores the callee-saved registers
 * in the words before them. `saved` is in the caller's frame, so the
 * collector, which does not scan the foreign function's frames while the
 * thread is in the call, still finds what the caller holds. After the call,
 * and after reading errno where it needs to, it passes what
 * $ghul_foreign_call_begin returned to $ghul_foreign_call_end, which can
 * wait for a collection to finish.
 */
#define GHUL_FOREIGN_SAVED_REGISTERS 12

/*
 * 0 until the program starts a thread or foreign code calls in on a thread
 * ghūl did not start, then 1. Until it is 1, no collection can stop a
 * thread with a signal, so the program can make its foreign calls without
 * $ghul_foreign_call_begin and $ghul_foreign_call_end.
 */
extern _Atomic bool $ghul_threads_started;

int32_t $ghul_foreign_call_begin(void **saved);
void $ghul_foreign_call_end(int32_t entered);

/* --- Forking --------------------------------------------------------------- */

/*
 * A program that calls fork calls the first of these before it, and then the
 * second in the parent and the third in the child, so the collector's own
 * threads are stopped around the fork and started again on both sides of it.
 * A program that calls exec at once in the child needs none of them.
 */
void $ghul_before_fork(void);
void $ghul_after_fork_in_parent(void);
void $ghul_after_fork_in_child(void);

/* --- Exceptions --------------------------------------------------------- */

/*
 * Throws `exception`, unwinding to the nearest landing pad for a call it is
 * thrown through. A landing pad that does not handle the exception throws it
 * again with $ghul_throw. Where there is no landing pad left, the exception
 * is unhandled: it is reported through $ghul_report_unhandled, output is
 * flushed, and the process exits with status 134, as a .NET process does.
 */
_Noreturn void $ghul_throw(void *exception);

/*
 * Throws the exception $ghul_make_null_reference makes, as $ghul_throw
 * does. Generated code calls it where a test for null finds one, so the
 * test costs one call on its cold path; libghul calls it when a read through
 * null faults.
 */
_Noreturn void $ghul_throw_null_reference(void);

/*
 * Reports that a check failed, on standard error, and ends the process with
 * status 134, without allocating. `what` says what failed, in UTF-8.
 * ghul-llvm calls it in place of the functions that throw, in code that must
 * not allocate. A program can define its own.
 */
_Noreturn void $ghul_stop(const char *what);

/*
 * The exception a landing pad was entered for, from the first value of its
 * landingpad instruction.
 */
void *$ghul_caught(void *unwind_header);

/*
 * $ghul_personality is the personality routine every function with a landing
 * pad names. Only the unwinder calls it, with the signature unwind.h gives
 * a personality routine, so it is not declared here.
 */

/* --- Host operations ----------------------------------------------------- */

/*
 * Writes `length` UTF-16 code units, as UTF-8, to standard output (stream
 * 1) or standard error (stream 2). Any other stream number is standard
 * output. Standard output is buffered and flushed at exit, before anything
 * is written to standard error, and before standard input is read.
 */
void $ghul_host_write(const uint16_t *chars, int32_t length, int32_t stream);

/* Writes what standard output holds; standard error (2) holds nothing. */
void $ghul_host_flush(int32_t stream);

/* The command-line arguments, not counting the program's own name. */
int32_t $ghul_host_argument_count(void);
void *$ghul_host_argument(int32_t index);

/*
 * The environment as it was when the program started. A lookup of a name
 * that is not set answers NULL.
 */
int32_t $ghul_host_environment_count(void);
void *$ghul_host_environment_name(int32_t index);
void *$ghul_host_environment_lookup(const uint16_t *name, int32_t length);

/*
 * Standard input, decoded from UTF-8. read and peek answer one UTF-16 code
 * unit, or -1 at the end of the input. read_line answers the next line
 * without its ending, which is \n, \r\n or \r, or NULL at the end of the
 * input. read_to_end answers everything left, which may be empty.
 */
int32_t $ghul_host_stdin_read(void);
int32_t $ghul_host_stdin_peek(void);
void *$ghul_host_stdin_read_line(void);
void *$ghul_host_stdin_read_to_end(void);

/*
 * Whether a read of standard input would return without waiting: a whole
 * line is there, or the input has ended and no read has answered so yet.
 * Never waits and takes nothing. wait waits up to the given number of
 * milliseconds for the same, zero or less waiting indefinitely, and answers
 * whether it came; it answers true at the end of the input every time.
 */
bool $ghul_host_stdin_pending(void);
bool $ghul_host_stdin_wait(int32_t timeout_ms);

/*
 * Switches standard input between lines and keys. Reading keys, pending and
 * wait need only one code unit rather than a whole line, and a terminal on
 * standard input is put into raw mode: no echo, no line editing, Enter read
 * as \r. Answers whether a terminal was switched. Raw mode ends when this is
 * called with false, when the program exits, and on a signal that ends it.
 */
bool $ghul_host_stdin_raw(bool on);

/*
 * Takes over `signal`, one of the system's signal numbers, for the rest of
 * the program: it no longer does what the system does by default, and each
 * one that arrives writes a byte, its number, to `descriptor`. The descriptor
 * should not block, as the byte is written from the signal's handler. A later
 * call with the same signal replaces the descriptor. False where the signal
 * cannot be taken over.
 */
bool $ghul_host_signal_watch(int32_t signal, int32_t descriptor);

/* Milliseconds since the program started, from a clock that never goes back. */
double $ghul_host_monotonic_milliseconds(void);

/* Waits for at least the given number of milliseconds; zero or less returns at once. */
void $ghul_host_sleep(int32_t milliseconds);

/* Whether the given standard stream (0 input, 1 output, 2 error) is a terminal. */
bool $ghul_host_is_terminal(int32_t stream);

/* The bytes of memory the process occupies: its resident set. Collects
 * nothing; 0 where the system cannot say. */
double $ghul_host_working_set_bytes(void);

/* The bytes in use on the collected heap, collecting first where asked. */
double $ghul_host_heap_bytes(bool force_full_collection);

/*
 * A full collection for a program with nothing to do: it gives up as soon as
 * standard input has something to read, and does nothing where less than
 * 32 MB has been allocated since the last collection. True when it finished
 * or had nothing worth doing.
 */
bool $ghul_host_gc_collect_when_idle(void);

/*
 * How eagerly the collector grows the heap rather than collecting: it
 * collects after allocating about the heap's size divided by this. Larger
 * collects more often in a smaller heap; the collector's default is 3. Zero
 * or less changes nothing.
 */
void $ghul_host_gc_set_free_space_divisor(int32_t divisor);

/*
 * Running another program. process_begin starts a command with the program
 * to run, found on the PATH where it names no directory, and
 * process_add_argument adds each argument. process_run runs the command to
 * completion, sharing standard input and capturing standard output and
 * standard error, and answers its exit status, or -1 where it could not be
 * started, with the reason in process_failure: 1 the program was not found,
 * 2 any other. process_output and process_error answer what the last run
 * captured.
 */
void $ghul_host_process_begin(const uint16_t *file_name, int32_t length);
void $ghul_host_process_add_argument(const uint16_t *argument, int32_t length);
int32_t $ghul_host_process_run(void);
int32_t $ghul_host_process_failure(void);
void *$ghul_host_process_output(void);
void *$ghul_host_process_error(void);

/*
 * Threads. thread_start runs `action` through $ghul_thread_entry on a new
 * thread with a stack of `stack_size` bytes (8 MB where it is zero or less),
 * and answers a handle for thread_join, or NULL where no thread could be
 * started. The handle is in the collected heap, so the program keeps it in
 * an object the collector scans. thread_join waits for the thread to end.
 * thread_id answers the calling thread's number: 1 for the main thread, and
 * one more for each thread started after it.
 */
void *$ghul_host_thread_start(void *action, int64_t stack_size);
void $ghul_host_thread_join(void *thread);
int64_t $ghul_host_thread_id(void);

/*
 * One value per thread, which the collector keeps alive while the thread
 * runs: NULL until the thread sets it.
 */
void *$ghul_host_thread_state(void);
void $ghul_host_thread_set_state(void *state);

/*
 * Mutexes, which are not reentrant. mutex_new answers a handle in the
 * collected heap. mutex_lock waits for the mutex and answers true, or
 * answers false at once where the calling thread already holds it.
 * mutex_try_lock takes it only where no thread holds it. mutex_unlock
 * releases it, or answers false where the calling thread does not hold it.
 */
void *$ghul_host_mutex_new(void);
bool $ghul_host_mutex_lock(void *mutex);
bool $ghul_host_mutex_try_lock(void *mutex);
bool $ghul_host_mutex_unlock(void *mutex);

/*
 * Condition variables, waited on with a mutex the calling thread holds.
 * condition_new answers a handle in the collected heap. condition_wait
 * releases the mutex, waits until the condition is signalled or
 * timeout_ms milliseconds pass (a negative timeout waits indefinitely),
 * and takes the mutex again. It answers 1 where it was woken, which may
 * be without a signal, 0 where the timeout passed, and -1 at once where
 * the calling thread does not hold the mutex. condition_signal wakes one
 * waiting thread, and condition_broadcast wakes them all.
 */
void *$ghul_host_condition_new(void);
int32_t $ghul_host_condition_wait(void *condition, void *mutex, int64_t timeout_ms);
void $ghul_host_condition_signal(void *condition);
void $ghul_host_condition_broadcast(void *condition);

/* Milliseconds since 1970-01-01T00:00:00Z, from the system clock. */
double $ghul_host_wall_clock_milliseconds(void);

/* Ends the process with `code` as its status, after flushing standard output. */
_Noreturn void $ghul_host_exit(int32_t code);

/* The path of the running executable, or NULL where it cannot be read. */
void *$ghul_host_process_path(void);

/* 32 random bits from the operating system. */
int32_t $ghul_host_random_u32(void);

/* The floating-point functions the core library does not compute itself. */
double $ghul_host_math_sqrt(double value);
double $ghul_host_math_cbrt(double value);
double $ghul_host_math_floor(double value);
double $ghul_host_math_ceiling(double value);
double $ghul_host_math_truncate(double value);
double $ghul_host_math_sin(double angle);
double $ghul_host_math_cos(double angle);
double $ghul_host_math_tan(double angle);
double $ghul_host_math_asin(double value);
double $ghul_host_math_acos(double value);
double $ghul_host_math_atan(double value);
double $ghul_host_math_atan2(double y, double x);
double $ghul_host_math_sinh(double value);
double $ghul_host_math_cosh(double value);
double $ghul_host_math_tanh(double value);
double $ghul_host_math_exp(double value);
double $ghul_host_math_log(double value);
double $ghul_host_math_log10(double value);
double $ghul_host_math_log2(double value);
double $ghul_host_math_pow(double x, double y);

/*
 * bigint, with .NET's BigInteger semantics: division truncates, a remainder
 * takes the dividend's sign, shifts are arithmetic and a negative count
 * shifts the other way, and the bitwise operations act on two's complement.
 * A bigint crosses as a handle: a pointer into the collected heap that
 * libghul makes and never changes, kept alive by whatever refers to it. A
 * handle the program keeps must be in an object the collector scans.
 *
 * Division by zero is the caller's to check: the core library throws before
 * calling. An argument these cannot take (a double that is not finite, a
 * negative exponent, a zero modulus, text that is not a whole number) ends
 * the process as an unhandled exception.
 */
void *$ghul_host_bigint_from_int(int32_t value);
void *$ghul_host_bigint_from_long(int64_t value);
void *$ghul_host_bigint_from_ulong(uint64_t value);
void *$ghul_host_bigint_from_double(double value);
bool $ghul_host_bigint_fits_long(const void *value);
int64_t $ghul_host_bigint_to_long(const void *value);
double $ghul_host_bigint_to_double(const void *value);
void *$ghul_host_bigint_add(const void *a, const void *b);
void *$ghul_host_bigint_subtract(const void *a, const void *b);
void *$ghul_host_bigint_multiply(const void *a, const void *b);
void *$ghul_host_bigint_divide(const void *a, const void *b);
void *$ghul_host_bigint_remainder(const void *a, const void *b);
void *$ghul_host_bigint_negate(const void *a);
void *$ghul_host_bigint_not(const void *a);
void *$ghul_host_bigint_and(const void *a, const void *b);
void *$ghul_host_bigint_or(const void *a, const void *b);
void *$ghul_host_bigint_xor(const void *a, const void *b);
void *$ghul_host_bigint_shift_left(const void *a, int32_t places);
void *$ghul_host_bigint_shift_right(const void *a, int32_t places);
void *$ghul_host_bigint_pow(const void *value, int32_t exponent);
void *$ghul_host_bigint_mod_pow(const void *value, const void *exponent, const void *modulus);
void *$ghul_host_bigint_gcd(const void *a, const void *b);
int32_t $ghul_host_bigint_compare(const void *a, const void *b);
bool $ghul_host_bigint_equals(const void *a, const void *b);
int32_t $ghul_host_bigint_hash(const void *value);
int32_t $ghul_host_bigint_bit_length(const void *value);
bool $ghul_host_bigint_is_integer_text(const uint16_t *chars, int32_t length);
void *$ghul_host_bigint_parse(const uint16_t *chars, int32_t length);
void *$ghul_host_bigint_to_string(const void *value);
void *$ghul_host_bigint_to_hex(const void *value, bool upper);

/*
 * Files and directories on the real file system. Paths are as the program
 * gives them; the core library makes them full first. An operation that can
 * fail answers one of these codes, and file_read, which answers the bytes,
 * leaves its code for file_last_error:
 *
 *   0 done, 1 the file is not there, 2 a directory on the way is not there,
 *   3 access is denied, 4 any other I/O error
 *
 * from which the core library throws FileNotFoundException,
 * DirectoryNotFoundException, UnauthorizedAccessException or IOException,
 * as .NET does.
 */
void *$ghul_host_file_current_directory(void);

/* 0 for nothing there, 1 for a file, 2 for a directory. */
int32_t $ghul_host_file_kind(const uint16_t *path, int32_t length);

/* The whole of the file, or NULL with the reason in file_last_error. */
void *$ghul_host_file_read(const uint16_t *path, int32_t length);
int32_t $ghul_host_file_last_error(void);

/*
 * A file opened for reading as it is asked for, as a stream over it reads:
 * open answers a descriptor, or -1 with the reason in file_last_error;
 * read_into reads at most `wanted` bytes into `bytes` from `offset`,
 * answering how many, 0 at the end of the file, or -1 with the reason in
 * file_last_error; close answers 0, or a code.
 */
int32_t $ghul_host_file_open_read(const uint16_t *path, int32_t length);
int32_t $ghul_host_file_read_into(int32_t descriptor, uint8_t *bytes, int32_t count, int32_t offset,
                                 int32_t wanted);
int32_t $ghul_host_file_close(int32_t descriptor);

/* Replaces the file's content with `bytes`, or adds them to its end. */
int32_t $ghul_host_file_write(const uint16_t *path, int32_t length, const uint8_t *bytes,
                             int32_t count, bool append);

/* Deletes the file; one that is not there is not an error. */
int32_t $ghul_host_file_delete(const uint16_t *path, int32_t length);

/* Moves a file or directory; nothing may be at the destination already. */
int32_t $ghul_host_file_rename(const uint16_t *from, int32_t from_length, const uint16_t *to,
                              int32_t to_length);

/* Makes the directory the process's current directory. */
int32_t $ghul_host_directory_set_current(const uint16_t *path, int32_t length);

/* Creates the directory and every directory on the way to it. */
int32_t $ghul_host_directory_create(const uint16_t *path, int32_t length);

/* Deletes the directory: with what is in it, or only when it is empty. */
int32_t $ghul_host_directory_delete(const uint16_t *path, int32_t length, bool recursive);

/*
 * Lists the files, or the directories, directly in the directory, answering
 * how many, or a code negated. Each name, without the directory, is then
 * answered by directory_entry. Names are sorted, so a listing is the same
 * from one run to the next.
 */
int32_t $ghul_host_directory_entries(const uint16_t *path, int32_t length, bool directories);
void *$ghul_host_directory_entry(int32_t index);

#endif
