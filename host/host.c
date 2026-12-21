/*
 * The cell host: a glibc executable that loads cells, shared objects
 * ghul-llvm --emit=cell writes, and runs each one's entry point.
 *
 * libghul, the collector, the unwinder and the big integer library are
 * linked into the host and every name they define is exported, so a cell
 * binds to them when it is loaded and carries none of them itself. A cell
 * defines what libghul calls back into ($ghul_entry, $ghul_make_string,
 * $ghul_make_bytes, $ghul_report_unhandled and $ghul_make_null_reference);
 * the host finds those in the cell it is running and forwards to them.
 *
 *     ghul-host <cell.so>... [-- <argument>...]
 *
 * runs each cell in turn in this one process, with the arguments after "--"
 * as the program's command line. The exit status is the last cell's entry
 * result.
 *
 *     ghul-host --serve <commands> [-- <argument>...]
 *
 * keeps the process, and so every cell's code and data, for as long as it
 * is asked to: it reads one line at a time from the file or named pipe
 * <commands>, and a line naming a cell loads it and runs it. The program's
 * standard input and output stay the program's, and what a cell writes to
 * standard output is written as it comes, as at a terminal, so a driver can
 * show it while the cell is still running. When a cell has run, the
 * host flushes what it printed and then writes a line to standard output
 * that begins with the byte 0x01, "cell-done" and the cell's status, so a
 * driver knows where that cell's output ends. An exception nothing in the
 * cell catches is reported, and ends that cell, not the session. A line
 * "quit", or the end of the commands, ends the host.
 *
 * "checkpoint <id>", "resume <id>" and "forget <id>" keep, return to and
 * drop copies of the session as it stood between two cells; README.md
 * describes them and what the host writes for each.
 */

#include "internal.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <gc.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <time.h>
#include <sched.h>
#include <unistd.h>

extern char **environ;

extern _Thread_local void *$libghul_unhandled_jump;

static int32_t (*cell_entry)(void);
static void *(*cell_make_string)(const uint16_t *, int32_t);
static void *(*cell_make_bytes)(const uint8_t *, int32_t);
static void (*cell_report_unhandled)(void *);
static void *(*cell_make_null_reference)(void);
static void (*cell_thread_entry)(void *);

int32_t $ghul_entry(void) { return cell_entry(); }

void *$ghul_make_string(const uint16_t *chars, int32_t length) {
    return cell_make_string(chars, length);
}

void *$ghul_make_bytes(const uint8_t *bytes, int32_t length) {
    return cell_make_bytes(bytes, length);
}

void $ghul_report_unhandled(void *exception) {
    if (cell_report_unhandled) {
        cell_report_unhandled(exception);
    }
}

void *$ghul_make_null_reference(void) { return cell_make_null_reference(); }

/* A thread a cell starts runs its body through the latest cell's entry: the
 * closure's layout is the compiler's. While no cell loaded so far gives one,
 * a thread doesn't start, and the cell that asked is told so. */
bool $libghul_can_start_threads(void) { return cell_thread_entry != NULL; }

void $ghul_thread_entry(void *action) {
    if (!cell_thread_entry) {
        $libghul_fail("ghul-host: a thread can't start: no cell loaded so far was compiled with support for threads\n");
    }

    cell_thread_entry(action);
}

/* A checkpoint and a fresh worker are copies made with fork, and the
 * collector, which keeps a record of threads, has to know before it starts:
 * this runs before any other constructor, foreign.c's included. */
__attribute__((constructor(101))) static void handle_fork(void) {
    GC_set_handle_fork(1);
}

static double elapsed_ms(struct timespec from, struct timespec to) {
    return (double)(to.tv_sec - from.tv_sec) * 1000.0 + (double)(to.tv_nsec - from.tv_nsec) / 1e6;
}

/* The status of a cell that did not load. */
enum { LOAD_FAILED = 127, UNHANDLED = 134, INTERRUPTED = 130 };

/*
 * A SIGINT while a cell runs ends that cell, as an exception nothing catches
 * would, and leaves the session as the cell left it; one that arrives between
 * cells is ignored. The cell is abandoned where it stands, so whatever it was
 * in the middle of, including an allocation, is not finished.
 */
static void interrupt_cell(int signal_number) {
    (void)signal_number;

    if ($libghul_unhandled_jump) {
        siglongjmp(*(sigjmp_buf *)$libghul_unhandled_jump, 2);
    }
}

/*
 * Loads the cell at `path` and runs its entry point. A cell that has none,
 * one of definitions alone, has nothing to run. Lazy, so a call into a cell
 * loaded later binds when it is first made; global, so a later cell binds to
 * the names an earlier one defines. Every cell defines the entry points
 * above; those are looked up in the cell's own handle, and the host's
 * versions come first in the global scope.
 */
static int run_cell(const char *path, int timing) {
    struct timespec start, loaded, finished;

    clock_gettime(CLOCK_MONOTONIC, &start);

    void *cell = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);

    if (!cell) {
        fprintf(stderr, "ghul-host: %s\n", dlerror());
        return LOAD_FAILED;
    }

    void *found;

    /* What a cell does not define stays as the cell before it left it. */
    if ((found = dlsym(cell, "$ghul_make_string"))) cell_make_string = found;
    if ((found = dlsym(cell, "$ghul_make_bytes"))) cell_make_bytes = found;
    if ((found = dlsym(cell, "$ghul_report_unhandled"))) cell_report_unhandled = found;
    if ((found = dlsym(cell, "$ghul_make_null_reference"))) cell_make_null_reference = found;
    if ((found = dlsym(cell, "$ghul_thread_entry"))) cell_thread_entry = found;

    cell_entry = dlsym(cell, "$ghul_entry");

    clock_gettime(CLOCK_MONOTONIC, &loaded);

    int status = 0;
    sigjmp_buf boundary;

    /* An exception nothing catches comes back here once it is reported. */
    int jumped = sigsetjmp(boundary, 1);

    if (jumped == 0) {
        $libghul_unhandled_jump = &boundary;

        status = cell_entry ? $ghul_entry() : 0;
    } else {
        status = jumped == 2 ? INTERRUPTED : UNHANDLED;
    }

    $libghul_unhandled_jump = NULL;

    $libghul_flush_output();

    clock_gettime(CLOCK_MONOTONIC, &finished);

    if (timing) {
        fprintf(stderr, "ghul-host: %s: load %.3f ms, run %.3f ms, status %d\n", path,
                elapsed_ms(start, loaded), elapsed_ms(loaded, finished), status);
    }

    return status;
}

/*
 * Serving is three kinds of process. The supervisor is the process the
 * driver started: it reads the commands, never runs a cell, and writes every
 * line that begins 0x01. The worker loads and runs cells. A checkpoint is a
 * copy of the worker as it stood between two cells, stopped until it is told
 * to become the worker again or to go.
 *
 * Every checkpoint and every worker after the first is forked twice, so the
 * one in between exits at once and the new process becomes the supervisor's
 * child: the supervisor is a child subreaper, and it is the only process that
 * waits for any of them. A checkpoint ends when the supervisor does, since the
 * lifeline pipe's only writer is the supervisor.
 */

/* What the supervisor and the worker read and write between themselves. */
static int to_worker = -1, from_worker = -1, lifeline = -1;

/* The worker, which a SIGINT to the supervisor is passed on to. */
static volatile pid_t worker_pid;

/* The supervisor, which every worker and checkpoint ends with. */
static pid_t supervisor_pid;

/*
 * Has the kernel end this process when the supervisor ends, however it ends,
 * even while a cell is running and nothing here is reading. A process forked
 * through a short-lived middle process first waits to be handed to the
 * supervisor, its subreaper: asking any earlier would end it with the middle
 * process. One that finds the supervisor already gone ends now.
 *
 * - middle: the process this one was forked from, if that one is about to
 *   end; 0 for a process the supervisor forked itself
 */
static void end_with_supervisor(pid_t middle) {
    while (middle > 0 && getppid() == middle) {
        sched_yield();
    }

    prctl(PR_SET_PDEATHSIG, SIGKILL);

    if (getppid() != supervisor_pid) {
        _exit(0);
    }
}

enum { MOST_CHECKPOINTS = 1024 };

static void pass_interrupt_on(int signal_number) {
    (void)signal_number;

    if (worker_pid > 0) {
        kill(worker_pid, SIGINT);
    }
}

/* Reads one line from `fd` a byte at a time, so nothing past it is taken
 * from a pipe a later process reads. Returns its length, or -1 at the end. */
static ssize_t read_line(int fd, char *line, size_t capacity) {
    size_t length = 0;

    for (;;) {
        char c;
        ssize_t got = read(fd, &c, 1);

        if (got < 0 && errno == EINTR) {
            continue;
        }

        if (got <= 0) {
            return length > 0 ? (ssize_t)length : -1;
        }

        if (c == '\n') {
            break;
        }

        if (length + 1 < capacity) {
            line[length++] = c;
        }
    }

    line[length] = '\0';

    return (ssize_t)length;
}

static void write_all(int fd, const char *text) {
    size_t length = strlen(text);

    while (length > 0) {
        ssize_t written = write(fd, text, length);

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

static void tell_supervisor(const char *format, ...) {
    char line[128];
    va_list arguments;

    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);

    write_all(from_worker, line);
}

static void work(int timing);
static void end_all(void);

/*
 * A checkpoint: waits until the supervisor sends SIGUSR1, then forks a worker
 * that carries on from here, and waits again; ends when the supervisor does.
 * SIGUSR1 was blocked before this process was forked, so one sent before the
 * descriptor below exists is still delivered to it.
 */
static void stand_by(long id, int timing) {
    sigset_t wake;

    sigemptyset(&wake);
    sigaddset(&wake, SIGUSR1);

    int woken = signalfd(-1, &wake, SFD_CLOEXEC);

    tell_supervisor("checkpoint %ld %ld\n", id, (long)getpid());

    if (woken < 0) {
        _exit(0);
    }

    for (;;) {
        struct pollfd waiting[2] = {{lifeline, POLLIN, 0}, {woken, POLLIN, 0}};

        if (poll(waiting, 2, -1) < 0) {
            continue;
        }

        if (waiting[0].revents) {
            _exit(0);
        }

        if (waiting[1].revents & POLLIN) {
            struct signalfd_siginfo received;

            if (read(woken, &received, sizeof received) != sizeof received) {
                continue;
            }

            pid_t between = fork();

            if (between == 0) {
                pid_t middle = getpid();

                if (fork() == 0) {
                    end_with_supervisor(middle);
                    close(woken);
                    sigprocmask(SIG_UNBLOCK, &wake, NULL);
                    tell_supervisor("started %ld\n", (long)getpid());
                    work(timing);
                    exit(0);
                }

                _exit(0);
            }

            if (between > 0) {
                waitpid(between, NULL, 0);
            } else {
                tell_supervisor("started -1\n");
            }
        }
    }
}

/*
 * Copies the worker as it stands into a checkpoint. Only between cells, with
 * nothing of a cell on the stack, and only while no thread a cell started is
 * still running, so the copy has the one thread, no thread is in a foreign
 * call and the collector is not stopped mid-way. A thread that has finished
 * is gone from the copy, and the collector forgets it there.
 */
static void take_checkpoint(long id, int timing) {
    if (atomic_load_explicit(&$libghul_running_threads, memory_order_acquire) > 0) {
        tell_supervisor("checkpoint %ld refused threads\n", id);
        return;
    }

    $libghul_flush_output();
    fflush(NULL);

    sigset_t wake, previous;

    sigemptyset(&wake);
    sigaddset(&wake, SIGUSR1);
    sigprocmask(SIG_BLOCK, &wake, &previous);

    pid_t between = fork();

    if (between == 0) {
        pid_t middle = getpid();
        pid_t checkpoint = fork();

        if (checkpoint == 0) {
            end_with_supervisor(middle);
            stand_by(id, timing);
        }

        if (checkpoint < 0) {
            tell_supervisor("checkpoint %ld refused fork\n", id);
        }

        _exit(0);
    }

    sigprocmask(SIG_SETMASK, &previous, NULL);

    if (between < 0) {
        tell_supervisor("checkpoint %ld refused fork\n", id);
        return;
    }

    waitpid(between, NULL, 0);
}

/* The worker: runs what the supervisor passes on until told to quit. */
static void work(int timing) {
    char line[4096];

    while (read_line(to_worker, line, sizeof line) >= 0) {
        if (strcmp(line, "quit") == 0) {
            return;
        }

        if (strncmp(line, "checkpoint ", 11) == 0) {
            take_checkpoint(strtol(line + 11, NULL, 10), timing);
            continue;
        }

        int status = run_cell(line, timing);

        /* What the cell wrote reaches standard output before the
         * supervisor's line after it. */
        $libghul_flush_output();
        fflush(NULL);

        tell_supervisor("done %d\n", status);
    }
}

struct checkpoint {
    long id;
    pid_t pid;
};

static struct checkpoint checkpoints[MOST_CHECKPOINTS];
static int checkpoint_count;

static int find_checkpoint(long id) {
    for (int i = 0; i < checkpoint_count; i++) {
        if (checkpoints[i].id == id) {
            return i;
        }
    }

    return -1;
}

static void drop_checkpoint_at(int i) {
    checkpoints[i] = checkpoints[--checkpoint_count];
}

/* Writes one line for the driver, after whatever a cell wrote. */
static void mark(const char *format, ...) {
    va_list arguments;

    $libghul_flush_output();

    va_start(arguments, format);
    vprintf(format, arguments);
    va_end(arguments);

    fflush(stdout);
}

/* What ended a worker, waited for already. */
struct loss {
    const char *kind;
    int value;
};

/*
 * Waits for the next line from the worker. Children that end meanwhile are
 * waited for: a checkpoint is forgotten, anything else a cell started is
 * let go, and the worker ending is returned through `lost`.
 */
static int await_worker(int dead_children, pid_t watched, char *line, size_t capacity, struct loss *lost) {
    int watched_ended = 0;

    for (;;) {
        /* Standard output is watched as well: a driver that has gone, however
         * it went, no longer reads it, and nothing a cell does is wanted
         * then. */
        struct pollfd waiting[3] = {
            {from_worker, POLLIN, 0}, {dead_children, POLLIN, 0}, {STDOUT_FILENO, 0, 0}};

        if (poll(waiting, 3, -1) < 0) {
            continue;
        }

        if (waiting[2].revents & (POLLERR | POLLHUP)) {
            end_all();
            _exit(2);
        }

        if (waiting[1].revents & POLLIN) {
            struct signalfd_siginfo received;

            while (read(dead_children, &received, sizeof received) == sizeof received) {
            }

            int status;
            pid_t ended;

            while ((ended = waitpid(-1, &status, WNOHANG)) > 0) {
                if (ended == worker_pid) {
                    worker_pid = 0;
                    lost->kind = WIFSIGNALED(status) ? "signal" : "exit";
                    lost->value = WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status);
                    continue;
                }

                if (ended == watched) {
                    watched_ended = 1;
                }

                for (int i = 0; i < checkpoint_count; i++) {
                    if (checkpoints[i].pid == ended) {
                        drop_checkpoint_at(i);
                        break;
                    }
                }
            }
        }

        if (waiting[0].revents & POLLIN) {
            return read_line(from_worker, line, capacity) >= 0;
        }

        if (worker_pid == 0 || watched_ended) {
            return 0;
        }
    }
}

static void end_worker(void) {
    if (worker_pid > 0) {
        pid_t ending = worker_pid;

        worker_pid = 0;
        kill(ending, SIGKILL);
        waitpid(ending, NULL, 0);
    }
}

/* Throws away anything a worker that has gone wrote and nobody read. */
static void drain_worker(void) {
    int flags = fcntl(from_worker, F_GETFL);

    fcntl(from_worker, F_SETFL, flags | O_NONBLOCK);

    char discard[256];

    while (read(from_worker, discard, sizeof discard) > 0) {
    }

    fcntl(from_worker, F_SETFL, flags);
}

/* Makes checkpoint `i` fork a new worker. Returns whether it started. */
static int resume_from(int i, int dead_children) {
    end_worker();
    drain_worker();

    pid_t checkpoint = checkpoints[i].pid;

    kill(checkpoint, SIGUSR1);

    char line[128];
    struct loss lost = {"exit", 0};

    for (;;) {
        worker_pid = -1;

        if (!await_worker(dead_children, checkpoint, line, sizeof line, &lost)) {
            worker_pid = 0;
            return 0;
        }

        long pid;

        if (sscanf(line, "started %ld", &pid) == 1) {
            worker_pid = pid > 0 ? (pid_t)pid : 0;
            return pid > 0;
        }
    }
}

static void end_all(void) {
    end_worker();

    for (int i = 0; i < checkpoint_count; i++) {
        kill(checkpoints[i].pid, SIGKILL);
        waitpid(checkpoints[i].pid, NULL, 0);
    }

    checkpoint_count = 0;
}

static int serve(const char *commands, int timing) {
    FILE *input = fopen(commands, "r");

    if (!input) {
        perror(commands);
        return 2;
    }

    int down[2], up[2], life[2];

    if (pipe(down) < 0 || pipe(up) < 0 || pipe(life) < 0) {
        perror("ghul-host");
        return 2;
    }

    prctl(PR_SET_CHILD_SUBREAPER, 1);
    supervisor_pid = getpid();

    sigset_t children;

    sigemptyset(&children);
    sigaddset(&children, SIGCHLD);
    sigprocmask(SIG_BLOCK, &children, NULL);

    pid_t first = fork();

    if (first < 0) {
        perror("ghul-host");
        return 2;
    }

    if (first == 0) {
        end_with_supervisor(0);
        sigprocmask(SIG_UNBLOCK, &children, NULL);
        fclose(input);
        close(down[1]);
        close(up[0]);
        close(life[1]);

        to_worker = down[0];
        from_worker = up[1];
        lifeline = life[0];

        work(timing);
        exit(0);
    }

    close(down[0]);
    close(up[1]);
    close(life[0]);

    to_worker = down[1];
    from_worker = up[0];
    worker_pid = first;

    struct sigaction passing;

    memset(&passing, 0, sizeof passing);
    passing.sa_handler = pass_interrupt_on;
    passing.sa_flags = SA_RESTART;
    sigemptyset(&passing.sa_mask);
    sigaction(SIGINT, &passing, NULL);

    int dead_children = signalfd(-1, &children, SFD_NONBLOCK | SFD_CLOEXEC);

    /* A driver that never asks for a checkpoint gets the host it always
     * had: one that ends when a cell takes the worker down. */
    int checkpointing = 0;
    long latest = -1;
    int exit_status = 0;

    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;

    while ((length = getline(&line, &capacity, input)) >= 0) {
        while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
            line[--length] = '\0';
        }

        if (length == 0) {
            continue;
        }

        if (strcmp(line, "quit") == 0) {
            break;
        }

        if (strncmp(line, "forget ", 7) == 0) {
            long id = strtol(line + 7, NULL, 10);
            int i = find_checkpoint(id);

            if (i >= 0) {
                pid_t pid = checkpoints[i].pid;

                drop_checkpoint_at(i);
                kill(pid, SIGKILL);
                waitpid(pid, NULL, 0);
            }

            if (id == latest) {
                latest = -1;
            }

            mark("\001" "forget-done %ld\n", id);
            continue;
        }

        if (strncmp(line, "resume ", 7) == 0) {
            long id = strtol(line + 7, NULL, 10);
            int i = find_checkpoint(id);

            if (i < 0) {
                mark("\001" "resume-done %ld %s\n", id, "unknown");
                continue;
            }

            if (!resume_from(i, dead_children)) {
                mark("\001" "resume-done %ld %s\n", id, "failed");
                exit_status = 2;
                break;
            }

            latest = id;
            mark("\001" "resume-done %ld %s\n", id, "0");
            continue;
        }

        int is_checkpoint = strncmp(line, "checkpoint ", 11) == 0;
        long id = is_checkpoint ? strtol(line + 11, NULL, 10) : 0;

        if (is_checkpoint) {
            checkpointing = 1;

            if (checkpoint_count == MOST_CHECKPOINTS || find_checkpoint(id) >= 0) {
                mark("\001" "checkpoint-done %ld %s\n", id, checkpoint_count == MOST_CHECKPOINTS ? "limit" : "duplicate");
                continue;
            }
        }

        write_all(to_worker, line);
        write_all(to_worker, "\n");

        char reply[256];
        struct loss lost = {"exit", 0};

        if (await_worker(dead_children, 0, reply, sizeof reply, &lost)) {
            long first_value, second_value;
            char refusal[64];

            if (sscanf(reply, "done %ld", &first_value) == 1) {
                mark("\001" "cell-done %ld\n", first_value);
            } else if (sscanf(reply, "checkpoint %ld refused %63s", &first_value, refusal) == 2) {
                mark("\001" "checkpoint-done %ld %s\n", first_value, refusal);
            } else if (sscanf(reply, "checkpoint %ld %ld", &first_value, &second_value) == 2) {
                checkpoints[checkpoint_count].id = first_value;
                checkpoints[checkpoint_count].pid = (pid_t)second_value;
                checkpoint_count++;
                latest = first_value;
                mark("\001" "checkpoint-done %ld %s\n", first_value, "0");
            }

            continue;
        }

        /* The worker has gone, whatever it was doing. */
        if (!checkpointing) {
            exit_status = lost.kind && strcmp(lost.kind, "signal") == 0 ? 128 + lost.value : lost.value;
            break;
        }

        int restored = latest >= 0 ? find_checkpoint(latest) : -1;

        if (restored >= 0 && resume_from(restored, dead_children)) {
            mark("\001" "cell-lost %s %d restored %ld\n", lost.kind, lost.value, latest);
            continue;
        }

        mark("\001" "cell-lost %s %d restored -1\n", lost.kind, lost.value);
        exit_status = 2;
        break;
    }

    free(line);
    fclose(input);

    if (worker_pid > 0) {
        write_all(to_worker, "quit\n");

        pid_t ending = worker_pid;

        worker_pid = 0;
        waitpid(ending, NULL, 0);
    }

    end_all();

    return exit_status;
}

int main(int argc, char **argv) {
    int first = 1;
    int serving = argc > 2 && strcmp(argv[1], "--serve") == 0;

    if (serving) {
        first = 3;
    }

    int cells = first;

    while (cells < argc && strcmp(argv[cells], "--") != 0) {
        cells++;
    }

    if (!serving && cells < 2) {
        fprintf(stderr, "usage: ghul-host <cell.so>... [-- <argument>...]\n"
                        "       ghul-host --serve <commands> [-- <argument>...]\n");
        return 2;
    }

    int first_argument = cells < argc ? cells + 1 : argc;

    /* The collector and the rest of libghul, once: foreign.c may already
       have started them from its constructor. */
    $libghul_start();

    struct sigaction action;

    memset(&action, 0, sizeof action);
    action.sa_handler = interrupt_cell;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);

    if (serving) {
        $libghul_output_immediate();
    }

    /* The entry before the first argument stands for the program name. */
    $libghul_arguments_init(argc - first_argument + 1, argv + first_argument - 1);

    int timing = getenv("GHUL_HOST_TIMING") != NULL;

    if (serving) {
        return serve(argv[2], timing);
    }

    int status = 0;

    for (int i = 1; i < cells; i++) {
        status = run_cell(argv[i], timing);

        if (status == LOAD_FAILED) {
            return 2;
        }
    }

    return status;
}
