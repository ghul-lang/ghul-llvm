# ghul-llvm

The tool the [ghūl](https://ghul.dev) compiler runs to turn the LLVM IR it
writes into a native executable. It is an IR assembler, optimiser, code
generator and linker in one program, built from LLVM's and LLD's libraries.
It is not a C compiler, and it runs no other program.

```sh
ghul-llvm [options] program.ll -L <library dir> -l<library> -o program
```

1. Reads the input, as text IR or bitcode, and verifies it. Invalid IR is
   reported with LLVM's own message, and the tool exits with status 1.
2. Optimises it with LLVM's default pipeline for the optimisation level
   (`-O2` unless told otherwise), or with a pipeline given by `--passes`.
3. Generates an object for the target.
4. Links it with LLD, statically, against the libraries it is given and
   what ships with the tool: libghul (`libghul.a`), ghūl's native support
   library; libtommath (`libtommath.a`) for large bigints; the Boehm garbage
   collector, built to mark with several threads (`libgc-parallel.a`); LLVM's unwinder
   (`libunwind.a`); musl's start files and C library; and LLVM's compiler-rt
   builtins. Nothing is read from the system it runs on.

The executable it produces is statically linked and runs on any Linux of the
same architecture. With `--dynamic` it is linked against the system's glibc
and shared libraries instead (below).

## Options

| option | meaning |
|---|---|
| `-o <file>` | where to write the output |
| `-O0` ... `-O3` | optimisation level; `-O2` by default |
| `--passes=<pipeline>` | a new pass manager pipeline to run instead of the default, such as `function(mem2reg,instcombine)` |
| `--emit=<kind>` | stop early: `obj`, `asm`, `bc` or `ll` rather than `exe`; or `cell`, a shared object for the cell host, or `whole-obj`, an object for a C compiler to link (both below) |
| `--keep` | keep the optimised bitcode and the object, as `<output>.bc` and `<output>.o` |
| `--cpu=<cpu>` | the CPU to generate code for; `x86-64-v3` (AVX2, 2013 and later) by default |
| `-L <dir>`, `-l <name>` | where to look for libraries, and which to link (`lib<name>.a`, or with `--dynamic` the shared library `lib<name>.so`) |
| `--sysroot=<dir>` | where the C runtime is; by default `lib/<triple>` beside `bin/` |
| `--parallel-gc` | accepted, and does nothing: every link has the collector that marks with several threads (below) |
| `--collector=<name>` | `default` for the collector that ships with the tool, or `ghul` for a program with its own collector (below) |
| `--dynamic` | link dynamically against the system's glibc and shared libraries (below) |
| `--find-library=<name>` | print the shared library `--dynamic` links for `-l<name>`, and exit |
| `-v` | print the linker command line |
| `--abi-version` | print the version of the libghul ABI, below |
| `--version`, `--help` | |

Objects (`.o`) and archives (`.a`) named on the command line are linked as
they are. Exit status is 0 on success, 1 when the input could not be built,
and 2 for a usage error.

The collector is built for threads and marks with several. The program
starts the markers when it starts: as many as there are processors, up to
four, or `GC_MARKERS` of them where that is set. Against the single-threaded
build it was measured (Boehm GC 8.2.12, x86_64) as:

| Program | single-threaded | with markers |
|---|---|---|
| hello world | 0.00 s, 392 KB resident | 0.00 s, 400 KB |
| a word-list program (25,000 strings) | 0.06 s, 10.4 MB | 0.05 s, 11.1 MB |
| 1,000,000 bigints kept live | 2.50 s, 411 MB | 2.04 s, 432 MB |
| the ghūl compiler type-checking itself | 11.9 s, 1049 MB | 10.1 s, 1096 MB |

Many programs at once are no slower either: the ghūl compiler's llvm
integration tests, 377 programs built and run 36 at a time on 24 processors,
took the same wall time (49.3 s against 49.7 s) with either collector.

The collector is built from [a
fork](https://github.com/ghul-lang/bdwgc/tree/ghul-8.2.12) of release 8.2.12
with two changes.

The first is for calls to foreign code. A collection stops every other thread
with a signal, and the signal interrupts a system call the thread is making, so
a blocking call in C would fail with `EINTR`. With the change, a collection
leaves a thread that is in a call to foreign code running, and doesn't signal
it. "Calls to foreign code" below describes how a program makes those calls.

The second is for large objects. A false pointer is a value that only looks
like a pointer. The collector black-lists the free pages that false pointers
point to, and expands the heap rather than put a large object on one. If every
long enough run of pages has a black-listed page, the heap never stops
expanding. With the change, the collector uses black-listed pages after four
attempts. The false pointer can then keep the object alive.

## A program with its own collector

`--collector=ghul` builds a module that contains its own garbage collector,
and links it without the one that ships with the tool. You can use it only for a
statically linked executable.

The collector finds the references that functions hold in one of two ways:

- **It scans the stack**, as Boehm's collector does, if its code calls
  `$ghul_stack_low`.
- **It reads a linked list of frames** in which each function records its
  references, if its code doesn't call `$ghul_stack_low`.

The option is experimental, and off by default. `ghul-llvm` refuses it together
with `--dynamic`, `--parallel-gc`, a whole object file or a cell. The build
also fails if the module has a thread-local global that can hold a reference.

### Scanning the stack

A collector that scans the stack reads every aligned word from
`$ghul_stack_low()` to `$libghul_stack_high()`. In the function that calls
`$ghul_stack_low`, `ghul-llvm` saves the registers that a call preserves, so
their values are on the stack too. Read the stack before that function returns.

A word can point anywhere inside an object, or just past its end, and the
collector has to keep the object in both cases. Optimized code can hold a
reference in only that form. The scan doesn't find a reference that a function
holds only as separate parts, or as an address outside the object.

Optimized code can hold an object that way. LLVM can rewrite a loop over an
object so that the function holds only an address before the object while the
loop runs. If a collection starts inside that loop, the collector frees the
object while the loop still reads it. LLVM does this if the loop reads an
element behind its index, or steps by more than the object's header, and the
function doesn't hold another address inside the object. A collector that
scans the stack has to accept this. Boehm's collector frees the same objects.

`build/scan-gap.sh <module>` counts the places in an optimized module where
this could happen, for x86-64 and ARM64, and `list` prints each place. In the
ghūl compiler, which has 34,058 functions, the script reports 2 places for
x86-64 and 8 places for ARM64 that it can't prove safe. Each one keeps its address inside the
object. Run the script again after a change of LLVM's version.

Objects that a word on the stack points at must not move, because the word
might not be a reference.

### Programs with threads

A collector that scans the stack can support threads. libghul keeps a record
of each thread and defines these functions, which don't allocate:

| function | what it does |
|---|---|
| `void $libghul_threads_begin(uintptr_t cells)` | makes the calling thread the first one; call it once, before the first allocation |
| `void $libghul_heap_lock(void)`, `void $libghul_heap_unlock(void)` | take and release the lock on the collector's data |
| `void $libghul_threads_stop(void)`, `void $libghul_threads_resume(void)` | stop every other thread, and let them continue; call both with the lock held |
| `uintptr_t $libghul_threads_next(uintptr_t record)` | returns the record of the next thread, or of the first one for 0; returns 0 after the last |
| `uintptr_t $libghul_threads_current(void)` | returns the calling thread's record |
| `void $libghul_threads_unmap(uintptr_t address, size_t length)` | returns memory to the system without taking a lock |

A record starts with three words: `cells`, a value that belongs to the
collector, and the lowest and highest addresses of the thread's stack. The
lowest address is correct only while the thread is stopped, and the highest is
the address after the last word. The registers of a stopped thread are on its
stack, between those addresses.

`$ghul_thread_cells()` returns the calling thread's `cells`. `ghul-llvm` puts a
read of a thread-local variable in place of the call, so an allocator can use
it to find free memory without taking the lock.

While other threads are stopped, don't call a C function that can take a lock,
such as `malloc`. A stopped thread might hold that lock.

libghul stops a thread with the signal `SIGPWR`. It doesn't send the signal to
a thread that is in a foreign call, so the signal doesn't interrupt that call.
The thread waits if the call returns before the collection ends.

A collector that supports threads defines the functions that start and join
threads, and that enter and leave foreign code, with these:

- `$libghul_thread_new` returns a record for a thread that hasn't started. Its
  `cells` is 0 the first time libghul uses the record, and the collector
  has to set it.
- `$libghul_thread_start` and `$libghul_thread_join` start a thread with that
  record, and wait for a thread to end.
- `$libghul_thread_enter` runs when foreign code calls the program. If it
  returns 3, libghul doesn't have a record for the thread yet: call
  `$libghul_thread_register` with a new record.
- `$libghul_thread_leave` runs when the program returns to foreign code. Give
  it the value that `$libghul_thread_enter` or `$libghul_thread_register`
  returned.
- `$libghul_threads_before_fork` and `$libghul_threads_after_fork` go before
  and after a fork. Call the second one in both processes.

### Marking with several threads

libghul can start threads that help to mark, called markers. Work is ranges of
memory to scan. Each range is two words: an address and a length in bytes. The
thread that collects and every marker keep their own ranges, and share them
through a queue in libghul with these functions, which don't allocate:

| function | what it does |
|---|---|
| `int32_t $libghul_marking_start(int32_t wanted, uintptr_t flag, uintptr_t records, int64_t size)` | starts the markers the first time, and returns how many threads mark, including the one that collects |
| `void $libghul_marking_begin(void)` | call it before the thread that collects starts to mark |
| `int64_t $libghul_marking_share(uintptr_t ranges, int64_t count)` | gives ranges to the other threads, and returns how many it took |
| `int64_t $libghul_marking_take(uintptr_t to)` | copies up to 32 ranges to `to` and returns how many; returns 0 when every thread has finished |

`wanted` is how many threads should mark, or 0 to use as many as there are
processors, up to four. Each marker gets a record of `size` bytes, starting at
`records`, for the collector to use. libghul sets the 64-bit word at `flag`
when a thread has run out of ranges, so read it while you mark, and call
`$libghul_marking_share` when it isn't 0.

Call `$libghul_marking_start` before you stop the program's threads, because
starting a thread can take a lock.

The collector defines `void $libghul_collector_mark(uintptr_t record, uintptr_t
ranges, int64_t count)`. A marker calls it with ranges to scan, and it returns
when that marker doesn't have any left. If the collector doesn't define it, the markers don't start.

### Recording references in frames

After it optimizes the module, `ghul-llvm` gives a frame to each function that
holds a reference across a call that can collect. It stores the references in
the frame, and restores the list when the function returns or catches an
exception. An address inside an object, or just
past the end of one, is stored with the object it came from. An integer that
could be a reference on its way from one place in memory to another is stored
too. Objects must not move, because the function doesn't read its references
back from the frame.

The build fails if a function holds references in a block of the stack whose
size isn't fixed.

### What the module declares and defines

The module marks two kinds of function with LLVM string attributes:

- `ghul-collects`: a call to this function can collect. `ghul-llvm` doesn't
  inline it. A function that calls it can collect too, and so can a call
  through a pointer or a call to most functions outside the module.
- `ghul-no-allocate`: this function is part of the collector, so it can't
  allocate (see "Code that must not allocate").

The collector declares these functions, and `ghul-llvm` defines them:

| function | result |
|---|---|
| `ptr $ghul_root_frame()` | the newest frame: a pointer to the one before it, the number of words that follow, then the words |
| `ptr $ghul_stack_low()` | the lowest address that a scan of the stack has to read |
| `ptr $ghul_root_table()` | the globals that can hold a reference, each as an address and a number of words |
| `i64 $ghul_root_count()` | how many globals the table has |
| `void $ghul_run_finalizer(finalizer, object)` | calls the finalizer with the object |

libghul defines `$libghul_stack_high()`, which returns the address just past the
oldest word of the calling thread's stack, or 0 if the system doesn't provide it.

A word on the stack, in a frame or in a global can hold any value, including an address inside
an object, so the collector has to check that it is in its heap.

A program can hold a reference as an integer and compute with it. For a
collector that reads frames, `ghul-llvm` records the pointer or the word it was computed from. It refuses a function
that chooses between parts of references, or that puts one together from parts
it read separately, because the function doesn't hold anything that shows which object a
part belongs to. A global keeps an object only if its type has a
pointer in it.

The module defines the functions in `libghul/src/collector.h`, and the
functions in "What libghul provides" that allocate, start threads, or enter and
leave foreign code. libghul's own allocations go through
`$libghul_collector_alloc` and `$libghul_collector_alloc_atomic`. Those two
must not collect, because the C code that calls them can hold references that
the frames don't show.

## Code that must not allocate

You can mark a function that must not allocate, such as part of a collector or
an interrupt handler, with the string attribute `ghul-no-allocate`. The build
fails if the function can reach any of these, directly or through what it calls:

- an allocation
- a throw
- a call through a pointer
- a function outside the module that `ghul-llvm` doesn't know to be safe. Put
  the attribute on its declaration if it doesn't allocate or throw.

`ghul-llvm` looks for these after optimization, so a call that optimization removes
or makes direct is accepted. It doesn't inline a marked function.

A check that fails there stops the program instead of throwing. `ghul-llvm`
recognizes a check by the function that the module calls when it fails: either
`$ghul_throw_null_reference`, or one with the attribute
`"ghul-check-failed"="<what failed>"`. In marked code, `ghul-llvm` replaces the
call with one to:

```c
_Noreturn void $ghul_stop(const char *what);
```

If the module allocates something to throw, such as a message, before it
throws, it calls `void $ghul_check_failing(ptr what)` first, with the text as
UTF-8 that ends in a zero byte. `ghul-llvm` replaces that call with one to `$ghul_stop` in
marked code, and removes it elsewhere. `$ghul_check_failing` isn't defined anywhere.

libghul's own `$ghul_stop` writes the message and a backtrace to standard error, and exits with
status 134. A program can define its own. A check inside a `try` fails the
build, because the handler would never run.

If marked code calls an unmarked function, `ghul-llvm` makes a copy for the marked
code to call. The same function still throws when other code calls it. The marked
functions and the copies are in the section `ghul_no_allocate`. libghul uses
it to stop the program, instead of throwing, when that code reads through null.

## Linking dynamically

`--dynamic` links the program against the glibc of the machine it is built on,
and lets `-l` name the system's shared libraries, so a program can use a C
library its distribution packages without building it for musl first. Linking
still needs no C compiler, no C library development package and nothing of the
system's but its shared libraries:

- The C runtime is `lib/<arch>-unknown-linux-gnu/` beside `bin/`: libghul, the
  collector, the unwinder, libtommath, libbacktrace and the builtins, built
  against glibc, and `ghul-start.o`, the program's entry point. It stands in for
  the C library's start files, and for `atexit`, the one thing libghul takes from
  glibc's static `libc_nonshared.a`. None of glibc's own files ships.
- The C library is the machine's `libc.so.6` and `libm.so.6`, found where the
  dynamic loader finds them, and the dynamic loader the program names is the
  one the architecture's psABI fixes (`/lib64/ld-linux-x86-64.so.2`,
  `/lib/ld-linux-aarch64.so.1`).
- A library named with `-l<name>` is looked for in each `-L` directory, then in
  the dynamic loader's cache, `/etc/ld.so.cache`, then in the standard library
  directories. The file linked is the runtime file its soname names, such as
  `libz.so.1`, so the library's runtime package is enough (`zlib1g`, not
  `zlib1g-dev`). Where several versions are there, the highest soname wins. A
  library from a `-L` directory is recorded in the program's run path, so the
  program finds it when it runs.
- A library nothing refers to is not recorded as needed. A shared library's
  own dependencies are left to the dynamic loader when the program starts.

`--find-library=<name>` prints, tab separated, the file `--dynamic` would link
for `-l<name>`, its soname and the version its file name carries, either of the
last two possibly empty, and exits with status 1 when there is no such library.
The file name's version is the library's ABI version, which is its release's
version for some libraries (zlib's `libz.so.1.3.1`) and not for others
(SQLite 3's `libsqlite3.so.0.8.6`).

The code is generated for the gnu environment, still for a fixed load address,
and a program built this way needs glibc 2.35 or later, the build
environment's, and the libraries it was linked against. It runs on machines
like the one it was built on, where a statically linked program runs anywhere.
A dynamically linked program has the same collector, built against glibc.

## Objects for a C compiler

`--emit=whole-obj` writes one relocatable object that holds the program, the
objects and archives named on the command line, and the whole C runtime of a
`--dynamic` link: libghul, the collector, the unwinder and the rest. A C
compiler links it like any other object:

```sh
ghul-llvm --emit=whole-obj query.ll -o query.o
cc main.c query.o
```

- **What C can call** is every function the program defines with external
  linkage and no `$` in its name. Nothing else the object defines can be seen
  outside it, so its unwinder and its `memcpy` don't replace the C program's. A
  program with no such function is refused, and so is one that leaves a name
  with a `$` in it undefined, which no C compiler's link could supply. Each
  function makes its own call to `$ghul_foreign_enter`; see "Calls from foreign
  code".
- **The C library** is the C compiler's to link, and has to be glibc 2.35 or
  later. A program that uses libghul's `math` operations needs `-lm` too.
- **The code is position independent**, for an executable: the object links
  with `-no-pie` or without, but not into a shared library.
- **With `-static`,** pass `-Wl,--eh-frame-hdr` as well: GCC leaves the index
  the unwinder finds a function by out of a static executable, and an exception
  then ends the program instead of being caught.
- **One to a program.** Two would each have a collector, which use the same
  signals. Both define `$ghul_only_one_object_per_program`, so linking them
  together is an error that names it.
- **Null tests stay explicit**, as a cell's do, since nothing in the C
  compiler's link would bound the fault map.
- **Size.** The object holds the whole of libghul, and `cc` leaves nothing out
  unless told to: passing `-Wl,--gc-sections` takes about a fifth off a small program.

`-l` is refused: a library the program uses is named where the object is
linked.

## Releases

Each release carries one archive per target, named for the target's triple,
so a client downloads only the one for the machine it runs on:

```
ghul-llvm-x86_64-unknown-linux-musl.tar.gz
ghul-llvm-x86_64-unknown-linux-musl.tar.gz.sha256
```

The archive unpacks to a single directory:

```
ghul-llvm-x86_64-unknown-linux-musl/
  bin/ghul-llvm
  lib/x86_64-unknown-linux-musl/   libghul.a libtommath.a libgc-parallel.a libunwind.a crt1.o crti.o crtn.o libc.a libclang_rt.builtins.a
  lib/x86_64-unknown-linux-gnu/    libghul.a libtommath.a libgc-parallel.a libunwind.a libbacktrace.a libclang_rt.builtins.a ghul-start.o ghul.ld
  licenses/
```

`ghul-llvm` itself needs glibc 2.34 or later and nothing else, which covers
Ubuntu 22.04, Debian 12, RHEL 9 and their successors. x86-64 Linux is the
only target so far.

## Cells and the cell host

`--emit=cell` writes the program as a position independent shared object, a
*cell*, that a running host loads with `dlopen` instead of an executable that
is started. A cell is linked with nothing: no start files, no C library, no
libghul. Every name it leaves undefined, `$ghul_alloc`, `memcpy`, the host
operations, is bound to the host's when the cell is loaded, and the names it
defines for libghul to call, `$ghul_entry` and the rest of "What the program
provides", are looked up in the cell by the host. Its code is generated for the
same machine under the gnu environment, and its null checks stay explicit.

The host, `ghul-host`, is a glibc executable with libghul, the collector, the
unwinder and the big integer library linked into it whole and exported. It
starts the collector, loads each cell named on its command line, runs its
entry point, and exits with the last entry's status; arguments after `--` are
the program's. The collector scans a loaded cell's data, and exceptions unwind
through a cell's frames as through any other. It is released as a second
archive, `ghul-llvm-host-<arch>-unknown-linux-gnu.tar.gz`, built in Debian 12
so that glibc is its only dependency and 2.34 the oldest it runs on. Cells are
loaded with `RTLD_GLOBAL` and bound lazily, so a cell can call what an earlier
cell defines, and what a later one does, by name. A cell need not have an
entry point. Binding is lazy on purpose, so a name a later cell defines can be
called before that cell is loaded; the cost is that a call to a name no cell ever
defines ends the process, with the dynamic loader's message naming the symbol,
where an eager load would have refused the cell.

A cell can start threads. The host's collector is built with threads, as the
static libraries' is, but marks on one thread. A thread runs its body through
`$ghul_thread_entry` from the latest cell that defines one, and keeps running
after the cell that started it has ended. While no cell loaded so far defines
one, `host.thread_start` returns `NULL`. Foreign calls a cell makes, and
calls back into a cell from foreign code, work as in a program: the host
starts libghul as a program's constructor does.

`ghul-host --serve <commands>` keeps the process, and so every cell's code and
data, for as long as it is asked to. It reads one line at a time from the file or
named pipe `<commands>`; a line naming a cell loads and runs it, and `quit` ends
the host. The program's standard input and output stay the program's, and after
each cell the host flushes what it printed and writes `\x01cell-done <status>` to
standard output, so the driver knows where that cell's output ends. An exception
nothing in the cell catches is reported and ends that cell, with status 134, not
the session: libghul takes it back to the host instead of ending the process
when the host sets `$libghul_unhandled_jump`.

A SIGINT sent to the host while a cell runs ends that cell with status 130 and
leaves the session as the cell left it; one that arrives between cells is
ignored. The cell is abandoned where it stands, so work it was part way through,
an allocation included, is not finished.

The served host is a supervisor process that reads the commands, and a worker
process that runs the cells. A driver can ask it to keep checkpoints of the
session, each a stopped copy of the worker as it stood between two cells:

| command | what the host does | what it writes |
| --- | --- | --- |
| `checkpoint <id>` | copies the worker as it stands now | `\x01checkpoint-done <id> 0`, or a reason in place of `0`: `threads` if a thread a cell started is still running, `fork`, `limit` (1024 kept) or `duplicate` |
| `resume <id>` | ends the worker and carries on from that checkpoint, which stays | `\x01resume-done <id> 0`, or `unknown` |
| `forget <id>` | ends that checkpoint | `\x01forget-done <id>` |

Once a driver has asked for a checkpoint, a cell that takes the worker down,
by a signal or by calling `exit`, no longer ends the host. The host carries on
from the latest checkpoint the session reached, either by taking it or by
resuming it, and writes
`\x01cell-lost <signal|exit> <number> restored <id>` in place of
`cell-done`. With no checkpoint to go back to it writes `restored -1` and ends
with status 2. If the driver never asks for a checkpoint, the host ends when
that cell does, with the cell's exit status or, when a signal ends the cell, 128
plus the signal number.

A checkpoint shares open files and sockets with the worker. It uses extra
memory for each page that later cells change. The worker and the checkpoints end
when the supervisor does, however it ends, even while a cell is running. If
nothing reads the supervisor's standard output any more, as when the driver has
ended, the supervisor ends too, along with the worker and the checkpoints.

## The libghul ABI

**Version 4.** `ghul-llvm --abi-version` prints it, and a program can refer to
`$ghul_abi_4`, which libghul defines, to fail to link against a libghul of any
other ABI version. Version 4 left an object's descriptor for the program to
store, so the optimiser sees every store that initialises an object; version 3
put a `$` in front of every name on either side of the boundary; version 2 added exceptions that can be caught (the
landing-pad contract below, `$ghul_caught` and `$ghul_personality`); version 1
treated every exception as unhandled. A change to anything below that a
compiled program depends on raises it; adding an operation does not. `libghul/include/ghul.h` has the C
declarations.

**Names.** Every symbol libghul defines, and every symbol it expects the
program to export, starts with `$`: `$ghul_alloc`, `$ghul_host_write`,
`$ghul_entry` and the rest. `$` is an operator character in ghūl, so no ghūl
identifier can spell one of these names, and a program's own functions keep
their plain names. LLVM's text IR takes them unquoted, as `@$ghul_alloc`.
Generated code calls nothing outside the program but `$ghul_*` functions and
LLVM's own `llvm.*` intrinsics: anything it needs from the C library is a
`$ghul_` function in libghul.

libghul is ghūl's native support library: entry, allocation, throwing and the
host operations. It is not the standard library (`ghul-runtime`), which is
ghūl code compiled into the program. It is the native counterpart of the Wasm
target's JavaScript loader. It knows nothing of how the program lays out its objects or strings: a string
crosses the boundary as UTF-16 code units, and the program builds its own
string objects when libghul asks.

### What the program provides

| symbol | |
|---|---|
| `int32_t $ghul_entry(void)` | the program's entry; its result is the exit status. A program whose `main` is in C defines none. An entry that takes `string[]` is wrapped by one that builds the array through `$ghul_host_argument` |
| `void *$ghul_make_string(const uint16_t *chars, int32_t length)` | builds one of the program's strings; the code units are valid only during the call |
| `void *$ghul_make_bytes(const uint8_t *bytes, int32_t length)` | builds one of the program's `ubyte[]` arrays; the bytes are valid only during the call |
| `void $ghul_report_unhandled(void *exception)` | writes `Unhandled exception. <Type>: <message>` and a newline to stream 2 through `$ghul_host_write`; needed by a program that throws |
| `void *$ghul_make_null_reference(void)` | the exception a read through null throws; a program that does not define it ends with SIGSEGV on one, as without libghul |
| `void $ghul_thread_entry(void *action)` | calls `action`, a function value taking and answering nothing, on a thread `host.thread_start` started; an exception it lets escape is unhandled, so the program's thread type catches first; needed by a program that starts a thread |
| `const char $ghul_backtrace_hint[]` | text ending in a newline, written after a backtrace in which no frame has a file and line; a program need not define it |
| `void $ghul_exit_sweep(void)` | flushes and closes what the core library still holds open; called once as the program ends: on return from `$ghul_entry`, on exit, and after an unhandled exception is reported, before standard output is flushed; a program that keeps no such state need not define it |

### What libghul provides

- `main`, which starts the collector, keeps the arguments and environment,
  calls `$ghul_entry` and returns its result. Standard output is flushed on
  every way out: returning, `exit`, and an unhandled exception. A program
  linked with a `main` of its own, in C, gets that one instead. A program
  that defines `$ghul_entry` refers to `$ghul_own_main`, which makes the two
  together a link error.
- `void *$ghul_alloc(size_t size)`: `size` bytes, header included, from the
  collected heap, zeroed. The collector scans it for pointers. The program
  stores the object's descriptor in its first word.
- `void *$ghul_alloc_atomic(size_t size)`: the same, for an object holding no
  pointers (strings, arrays of numbers, boxed numbers), which the collector
  does not scan, and not zeroed: the program stores everything it holds.
- `void *$ghul_clone(const void *object)`: a shallow copy of the whole
  allocation, descriptor included, allocated as the same kind as the
  original, so a copy of an object the collector does not scan is not
  scanned either.
- `int32_t $ghul_identity_hash(const void *object)`: a hash of the object's
  identity, unchanged while it lives, since the collector never moves it.
- `void $ghul_register_finalizer(void *object, void (*finalizer)(void *))`:
  has the collector call `finalizer` with `object` once the object is
  unreachable. Everything the object refers to is still in memory when it
  runs, and the finalizers of finalizable objects it refers to run after it;
  finalizable objects in a cycle are never finalized. A finalizer runs inside
  the allocation that started the collection, so it must not throw. Nothing finalizes an object still reachable when the process ends,
  as on .NET.
- `_Noreturn void $ghul_throw(void *exception)`: throws the exception,
  unwinding to the nearest landing pad (below). Where no frame has one, the
  exception is unhandled: libghul calls `$ghul_report_unhandled`, flushes
  output and exits with status 134, as a .NET process does.
- `_Noreturn void $ghul_throw_null_reference(void)`: throws what
  `$ghul_make_null_reference` makes, for a test for null that found one
  (below).
- `_Noreturn void $ghul_stop(const char *what)`: reports a failed check and
  ends the process, for code that must not allocate (above).
- `void *$ghul_caught(void *header)`: the exception a landing pad was entered
  for.
- `void $ghul_static_init(int32_t *flag, void (*initialise)(void))`: runs a
  static initialiser once across threads. Its guard is 0 before it starts and
  2 once it has finished, which the program tests inline with an acquire load,
  calling this only otherwise. Another thread arriving waits for the
  initialiser to finish; the thread running it returns at once, so the
  initialiser can use its own type; one that throws leaves the guard at 0,
  so a later use runs it again.
- `$ghul_personality`: the personality routine, which only the unwinder
  calls.
- One `ghul_host_<name>` function for each operation the core library declares
  with `@intrinsic("host.<name>")`.

### Exceptions and landing pads

Exceptions are zero-cost: nothing runs on the normal path, and a throw
unwinds through LLVM's libunwind using the unwind tables LLVM emits.
libghul decides only *where* an exception stops, at the nearest landing pad;
generated code decides whether that landing pad handles it.

- **Personality.** Every function containing a `landingpad` names
  libghul's personality routine: `define ... personality ptr @$ghul_personality`.
  A function without a landing pad needs none, and must not be `nounwind` if
  an exception can pass through it.
- **Calls in a protected region** are `invoke`, with the unwind edge going to
  the region's landing pad. A call outside every protected region is a plain
  `call`, and an exception passes through the frame.
- **Landing pads.** `landingpad { ptr, i32 } catch ptr null` for a catch, and
  `landingpad { ptr, i32 } cleanup` for a finally or a disposal. libghul
  treats the two alike, entering any landing pad for any exception. The
  second value, the selector, carries nothing and is not read.
- **The exception.** The first value is the unwinder's header;
  `call ptr @$ghul_caught(ptr %header)` answers the exception it carries.
- **Not handling it.** A landing pad that does not handle the exception (no
  catch type matched, or a finally that has run) throws it on by calling
  `$ghul_throw` with the same exception: with `invoke` to an enclosing landing
  pad in the same function, or with `call` to leave the frame. `resume` is
  not used: an exception that `resume` carries past the last frame is ended
  by the unwinder with `abort`, before libghul can report it.
- **Unhandled.** An exception with no landing pad left is reported through
  `$ghul_report_unhandled` from inside `$ghul_throw`, so the frames it was
  thrown from are still there. libghul then writes those frames, as
  described under "Crash reports", and the process exits with status 134.

```llvm
define void @f() personality ptr @$ghul_personality {
entry:
  invoke void @g() to label %done unwind label %catch
done:
  ret void
catch:
  %landed = landingpad { ptr, i32 } catch ptr null
  %header = extractvalue { ptr, i32 } %landed, 0
  %exception = call ptr @$ghul_caught(ptr %header)
  ; test %exception's type; on a match, handle it and carry on, otherwise:
  call void @$ghul_throw(ptr %exception)
  unreachable
}
```

### Calls to foreign code

Once a second thread has started, the program makes each call to a foreign
function between `int32_t $ghul_foreign_call_begin(void **saved)` and
`void $ghul_foreign_call_end(int32_t entered)`, passing the result of the first
to the second. Until then, a program with one thread can skip both: the
collector never signals a thread when no other thread can run, and
`$ghul_threads_started`, a byte, is 0 until a thread starts.

- **What the collector scans.** While a thread is in the call, the collector
  scans its stack only down to the frame of `$ghul_foreign_call_begin`. So
  `saved` is an array in the caller's frame: `$ghul_foreign_call_begin` stores
  the callee-saved registers in its first `GHUL_FOREIGN_SAVED_REGISTERS`
  words, and the program stores every pointer it passes to the call in the
  words after them, before calling it.
- **After the call.** Read `errno` before calling `$ghul_foreign_call_end`,
  which can wait until a collection that is running has finished.
- **Calls back in.** When foreign code calls back into the program, through
  `$ghul_foreign_enter`, the thread leaves the foreign state while the
  program's code runs, so that code can allocate.
- **A gap.** If the program starts its first other thread from such a call
  back, the outer foreign call already running on that thread wasn't made in
  the foreign state, so a collection can still interrupt it.

### Calls from foreign code

A function foreign code calls by name calls `int32_t $ghul_foreign_enter(void)`
before it runs any of the program's code, and passes the result to
`void $ghul_foreign_leave(int32_t entered)` as it returns. It catches every
exception, since none can unwind through foreign frames.

- **Starting.** Referring to `$ghul_foreign_enter` links a constructor that
  starts the runtime on the main thread before `main`, so `main` can be in C.
  libghul's signal handlers are installed then, and the program has no
  command-line arguments. The marker threads start at the first call.
- **Threads.** A call can come from any thread. One ghūl did not start is
  registered with the collector for the length of the call, which costs under a
  microsecond, with the collector's two signals unblocked. What the thread
  keeps through `host.thread_set_state` lasts until it ends.
- **The main thread** stays registered, so a C `main` must not leave the
  collector's signals, SIGPWR and SIGXCPU, blocked while another thread calls
  in: the collector then ends the program with "Signals delivery fails
  constantly".
- **Output.** Standard output has a buffer of its own, apart from C's
  `stdout`, so the two are not written in the order the program wrote them
  unless each is flushed.

### Reading through null

A read through a null reference throws the exception
`$ghul_make_null_reference` makes, where the program defines it.

- **Tested reads.** Generated code tests the reference and branches to a
  block that calls `$ghul_throw_null_reference`, one call so the test adds
  little code, marking the branch so LLVM can fold the test into the read:
  `br i1 %is_null, label %throw, label %read, !make.implicit !{}`, with the
  read first in `%read`. At `-O1` and above the test costs nothing: the read
  is left to fault, and the fault map LLVM writes records `%throw` as where it
  resumes. A throw from `%throw` reaches a landing pad in the same function
  as any other. A test LLVM cannot fold stays a compare and a branch.
- **Untested reads.** A fault in the first 64KB at any other instruction
  throws as though that instruction had called `$ghul_throw_null_reference`: the exception
  passes out of the faulting function to its callers. LLVM takes a read
  through null to be undefined, so whether it still happens after
  optimisation is not guaranteed; generated code tests every read through a
  reference that can be null.
- **Anything else.** A fault further from null, or in a program that neither
  defines `$ghul_make_null_reference` nor calls `$ghul_throw_null_reference`, is
  reported as described under "Crash reports" and then goes to the handler
  installed before libghul's, which ends the process with SIGSEGV.

### Crash reports

An unhandled exception, a fault that is not a read through null, a bus
error, an arithmetic fault and an illegal instruction are reported on
stream 2 after standard output is flushed. A fault is described in one line,
`Stack overflow.` where the stack ran out and `Fatal error. <SIGNAL>: <what>`
otherwise; an exception by `$ghul_report_unhandled`. Then the frames follow,
innermost first, one `   at <name>` line each, with ` in <file>:line <n>`
where the program carries debug information. Frames inlined into another
appear only with debug information. libghul's own frames, those outside
`main`, and `$ghul_entry` where another frame is inside it are left out, and
past the hundredth frame the rest are counted.

A name is written without the marks the compiler puts in a symbol: the
`$global.` before a function outside every namespace, and a `$` before a
letter, so `$global.run.$closure` is written `run.closure`. `$ghul_entry` is
written `entry`. A `$` with no letter after it is an operator's name and is
kept. The number that tells apart two functions with the same name is left
out, so `$global.run.$closure.2` is written `run.closure` too.

A property's accessor is written as the property, so `Thing.$get_level` is
written `Thing.level`. An indexer's accessor is written `[...]` after its
type, so `Thing.get_Item` is written `Thing[...]`. A function the program
names `get_level` keeps its name.

The walk is libunwind's, from the frames still live when the report is made,
seeded from the interrupted registers for a signal; the names come from the
executable's own symbol table and debug information, read by libbacktrace.
Nothing of it runs before a report. The handler runs on a stack of its own,
so a stack that runs out is reported too, and ghul-llvm gives every function
an unwind table so that the walk can pass through any frame. A fault ends
the process with its signal, as it would without libghul.

### Host operations

A host operation's C signature follows from its declaration:

| ghūl | C |
|---|---|
| `int` | `int32_t` |
| `long` | `int64_t` |
| `double` | `double` |
| `char` | `uint16_t` |
| `bool` | `bool` |
| `string` argument | two parameters: `const uint16_t *chars, int32_t length` |
| `string` result | `void *`, made by `$ghul_make_string` |
| `string?` result | the same, or `NULL` when absent |
| `ubyte[]` argument | two parameters: `const uint8_t *bytes, int32_t length` |
| `ubyte[]` result | `void *`, made by `$ghul_make_bytes`, or `NULL` when absent |
| an object argument or result, such as a function value or a handle | `void *` |
| `bigint` argument or result | `void *`: a handle libghul makes and never changes, in the collected heap; a handle the program keeps must be in an object the collector scans |

| operation | C signature | notes |
|---|---|---|
| `host.write` | `void (const uint16_t *, int32_t, int32_t stream)` | UTF-8 to standard output (stream 1) or standard error (2); any other stream is standard output. Output is buffered and flushed before standard error is written and before input is read |
| `host.flush` | `void (int32_t stream)` | writes what standard output holds; standard error is never held |
| `host.argument_count` | `int32_t (void)` | not counting the program's name |
| `host.argument` | `void *(int32_t)` | |
| `host.environment_count` | `int32_t (void)` | the environment as it was at start |
| `host.environment_name` | `void *(int32_t)` | |
| `host.environment_lookup` | `void *(const uint16_t *, int32_t)` | `NULL` when not set |
| `host.stdin_read` | `int32_t (void)` | a UTF-16 code unit, or -1 at the end |
| `host.stdin_peek` | `int32_t (void)` | the same, without taking it |
| `host.stdin_read_line` | `void *(void)` | without its ending (`\n`, `\r\n` or `\r`); `NULL` at the end |
| `host.stdin_read_to_end` | `void *(void)` | everything left, possibly empty |
| `host.stdin_pending` | `bool (void)` | whether a read would not wait: a whole line is there (one code unit while reading keys), or the end is there and not yet read. Never waits |
| `host.stdin_wait` | `bool (int32_t)` | waits up to that many milliseconds (zero or less: indefinitely) for what `stdin_pending` answers; true at the end of the input every time |
| `host.stdin_raw` | `bool (bool)` | switches to reading keys (true) or lines (false); reading keys puts a terminal on standard input into raw mode, without echo or line editing, until it is switched back or the program ends, however it ends. Answers whether a terminal was switched |
| `host.signal_watch` | `bool (int32_t signal, int32_t descriptor)` | takes over the signal with that number for the rest of the program: each one that arrives writes its number as a byte to the descriptor, which should not block, instead of doing what the system does by default. False where the signal cannot be taken over |
| `host.monotonic_milliseconds` | `double (void)` | since the program started |
| `host.working_set_bytes` | `double (void)` | the resident set, read from `/proc/self/statm`; 0 where it cannot be read |
| `host.heap_bytes` | `double (bool)` | the bytes in use on the collected heap, after a full collection where the argument is true |
| `host.gc_collect_when_idle` | `bool (void)` | a full collection that gives up as soon as standard input has something to read, skipped where less than 32 MB has been allocated since the last; true when it finished or was skipped |
| `host.gc_set_free_space_divisor` | `void (int32_t)` | the collector collects after allocating about the heap's size divided by this (default 3); zero or less changes nothing |
| `host.sleep` | `void (int32_t)` | waits for at least that many milliseconds; zero or less returns at once |
| `host.is_terminal` | `bool (int32_t)` | whether standard stream 0, 1 or 2 is a terminal |
| `host.process_begin` | `void (file_name)` | starts a command; a name with no `/` is found on the `PATH` |
| `host.process_add_argument` | `void (argument)` | adds the next argument |
| `host.process_run` | `int32_t (void)` | runs the command to completion, standard input shared, standard output and error captured; the exit status, 128 plus the signal for one that was killed, or -1 where it could not start |
| `host.process_failure` | `int32_t (void)` | why the last run could not start: 0 it did, 1 the program was not found, 2 anything else |
| `host.process_output`, `host.process_error` | `void *(void)` | what the last run wrote to standard output and standard error |
| `host.thread_start` | `void *(void *action, int64_t stack_size)` | runs `action` through `$ghul_thread_entry` on a new thread, with an 8 MB stack where the size is zero or less; a handle in the collected heap, or `NULL` where no thread could start |
| `host.thread_join` | `void (void *thread)` | waits for the thread to end |
| `host.thread_id` | `int64_t (void)` | 1 for the main thread, one more for each thread started after it |
| `host.thread_state`, `host.thread_set_state` | `void *(void)`, `void (void *)` | one value per thread, kept alive while the thread runs; `NULL` until set |
| `host.mutex_new` | `void *(void)` | a mutex, which is not reentrant: a handle in the collected heap |
| `host.mutex_lock` | `bool (void *)` | waits for it; false at once where the calling thread already holds it |
| `host.mutex_try_lock` | `bool (void *)` | takes it only where nobody holds it |
| `host.mutex_unlock` | `bool (void *)` | false where the calling thread does not hold it |
| `host.condition_new` | `void *(void)` | a condition variable: a handle in the collected heap |
| `host.condition_wait` | `int32_t (void *, void *, int64_t)` | releases the mutex, waits for a signal or the timeout in milliseconds (negative: no timeout), and takes the mutex again; 1 woken (possibly without a signal), 0 timed out, -1 at once where the calling thread does not hold the mutex |
| `host.condition_signal` | `void (void *)` | wakes one waiting thread |
| `host.condition_broadcast` | `void (void *)` | wakes every waiting thread |
| `host.wall_clock_milliseconds` | `double (void)` | since 1970-01-01T00:00:00Z |
| `host.exit` | `void (int32_t)` | ends the process with that status, after flushing standard output |
| `host.process_path` | `void *(void)` | the running executable, from `/proc/self/exe`; `NULL` where it cannot be read |
| `host.random_u32` | `int32_t (void)` | 32 random bits |
| `host.math_<f>` | `double (double)` | `sqrt`, `cbrt`, `floor`, `ceiling`, `truncate`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `sinh`, `cosh`, `tanh`, `exp`, `log`, `log10`, `log2` |
| `host.math_atan2`, `host.math_pow` | `double (double, double)` | |
| `host.file_current_directory` | `void *(void)` | |
| `host.file_kind` | `int32_t (path)` | 0 nothing there, 1 a file, 2 a directory |
| `host.file_read` | `void *(path)` | the whole file as `ubyte[]`, or `NULL` with the reason in `file_last_error` |
| `host.file_last_error` | `int32_t (void)` | the code of the last failed `file_read`, `file_open_read` or `file_read_into` |
| `host.file_open_read` | `int32_t (path)` | a descriptor reading the file as it is asked for, or -1 with the reason in `file_last_error` |
| `host.file_read_into` | `int32_t (int32_t descriptor, bytes, int32_t offset, int32_t count)` | reads at most `count` bytes into `bytes` from `offset`: how many, 0 at the end, or -1 |
| `host.file_close` | `int32_t (int32_t descriptor)` | |
| `host.file_write` | `int32_t (path, bytes, bool append)` | replaces the content, or adds to its end |
| `host.file_delete` | `int32_t (path)` | a file that is not there is not an error |
| `host.file_rename` | `int32_t (from, to)` | a file or a directory; nothing may be at `to` already |
| `host.directory_set_current` | `int32_t (path)` | the process's current directory |
| `host.directory_create` | `int32_t (path)` | with every directory on the way |
| `host.directory_delete` | `int32_t (path, bool recursive)` | not empty and not recursive, or not there, is an error |
| `host.directory_entries` | `int32_t (path, bool directories)` | the number of files, or directories, directly in it, or a code negated |
| `host.directory_entry` | `void *(int32_t)` | each name from the last listing, sorted |

Input is decoded from UTF-8 and output encoded to it; a byte sequence that is
not UTF-8, or an unpaired surrogate, becomes U+FFFD.

Every `host.bigint_*` operation the core library declares is provided,
over libtommath, with the semantics of .NET's `BigInteger` as the Wasm
target gives them: division truncates, a remainder takes the dividend's
sign, shifts are arithmetic and a negative count shifts the other way,
the bitwise operations act on two's complement, `bigint_to_long` keeps
the low 64 bits, `bigint_to_double` truncates to the 53 bits a double
holds, and `bigint_to_hex` writes the fewest two's complement digits that
keep the sign. `bigint_hash` is the low 32 bits of
`value ^ (value >> 32)`, as on Wasm: .NET's own hash changes from one
process to the next, so nothing else can match it. Division by zero is for
the core library to check before calling; an argument an operation cannot
take, such as a double that is not finite or a negative exponent, ends the
process as an unhandled exception.

Files are the real file system, as on .NET. A path argument is a `string`,
which the core library makes full first. The file operations answer a code:
0 done, 1 the file is not there, 2 a directory on the way is not there, 3
access is denied, 4 any other I/O error; the core library throws
`FileNotFoundException`, `DirectoryNotFoundException`,
`UnauthorizedAccessException` or `IOException` for them, as .NET does.

`host.input_file_*` and `host.file_written` belong to the Wasm target's file
system, which is held in memory, and are not provided here.

## Building

Everything is built in a container, so the only requirements are Docker and
a network connection:

```sh
build/all.sh
```

That fetches LLVM's own release build for the pinned version (prebuilt static
libraries for LLVM and LLD, which are not compiled here), builds musl, the
collector, libunwind and libtommath, builds `ghul-llvm` and libghul into
`out/`, packs the release archive into `dist/` and runs `tests/smoke.sh`
against it. The first run downloads about 1.3GB; everything is cached under
`.cache/`, and a later run takes under a minute.

The pieces can be run on their own, inside the build environment:

```sh
build/docker.sh build/sysroot.sh   # musl, the builtins and the collector, into .cache/
build/docker.sh build/tool.sh      # ghul-llvm, into out/
build/docker.sh build/libghul.sh   # libghul.a, into out/
build/docker.sh build/package.sh   # the release archive, into dist/
build/host-docker.sh               # the cell host, into out/host/, in debian:bookworm
build/host-package.sh              # its release archive, into dist/
tests/smoke.sh                     # checks the build in out/
tests/cell-smoke.sh out out/host   # runs a cell in the host
```

The versions of LLVM, musl, the collector, libtommath and libbacktrace, and their checksums,
are pinned in `build/versions.sh`. `GHUL_LLVM_CACHE` moves the cache, so several
checkouts can share one copy of LLVM's release.

## Licence

ghul-llvm and libghul are MIT licensed. The release archive also carries
LLVM and LLD (Apache 2.0 with LLVM exceptions), musl (MIT), the Boehm
collector (MIT-style), libtommath (public domain), libbacktrace (BSD), zlib and zstd; their licences are in its `licenses/`
directory. Of those, only musl, the collector, libunwind, libtommath, libbacktrace and the compiler-rt
builtins are linked into the programs ghul-llvm builds.
