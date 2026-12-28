#!/bin/bash
# Checks a ghul-llvm install: that it builds programs that run, that it
# reports bad input as a failure, that its output is the same from one run to
# the next, and that both it and what it builds stand on their own.
#
#   tests/smoke.sh [install directory] [expected version]
#
# The install directory holds bin/ghul-llvm and lib/<triple>/, as out/ does
# after build/tool.sh and as the release archive does once unpacked. It
# defaults to out/.

set -euo pipefail

tests="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "${tests}")"

install="$(cd "${1:-${root}/out}" && pwd)"
expected_version="${2:-}"

tool="${install}/bin/ghul-llvm"
scratch="$(mktemp -d)"
trap 'rm -rf "${scratch}"' EXIT

failures=0

pass() { echo "ok: $1"; }

fail() {
    echo "FAILED: $1" >&2
    failures=$((failures + 1))
}

# expect_status <status> <description> <command...>: runs the command and
# checks how it exited.
expect_status() {
    local expected="$1" description="$2"
    shift 2

    local status=0
    "$@" >"${scratch}/stdout" 2>"${scratch}/stderr" || status=$?

    if [ "${status}" -eq "${expected}" ]; then
        pass "${description}"
    else
        fail "${description}: exited ${status}, expected ${expected}"
        sed 's/^/    /' "${scratch}/stderr" >&2
    fi
}

cd "${scratch}"

# The version line names the release and the LLVM it was built with.
version="$("${tool}" --version)"
echo "${version}"

if [ -n "${expected_version}" ] && [[ "${version}" != "ghul-llvm ${expected_version} "* ]]; then
    fail "reports version '${version}', expected ${expected_version}"
else
    pass "reports its version"
fi

# A program that calls into the C library builds, runs and prints.
expect_status 0 "links a program against the C library" \
    "${tool}" "${tests}/hello.ll" -o hello

if [ "$(./hello)" = "hello from ghul-llvm" ]; then
    pass "the program runs and prints"
else
    fail "the program printed '$(./hello || true)'"
fi

# 128-bit division is a call into the compiler-rt builtins.
expect_status 0 "links a program that needs the builtins" \
    "${tool}" "${tests}/builtins.ll" -o builtins

expect_status 42 "the builtins compute the right answer" ./builtins

# What the tool builds is statically linked: no interpreter, no dynamic
# section, nothing for the system to supply at run time.
if readelf -l hello | grep -q INTERP || readelf -d hello | grep -q NEEDED; then
    fail "the program is dynamically linked"
    readelf -d hello >&2 || true
else
    pass "the program is statically linked"
fi

# Every optimisation level builds the same program.
for level in -O0 -O1 -O3; do
    expect_status 0 "builds at ${level}" "${tool}" "${level}" "${tests}/hello.ll" -o "hello${level}"
    expect_status 0 "the ${level} program runs" "./hello${level}"
done

# The same input gives the same executable, byte for byte, whatever the
# temporary object happened to be called.
"${tool}" "${tests}/hello.ll" -o first
"${tool}" "${tests}/hello.ll" -o second

if cmp -s first second; then
    pass "builds are deterministic"
else
    fail "two builds of the same input differ"
fi

# Each --emit kind stops at its own point.
expect_status 0 "emits textual IR" "${tool}" --emit=ll "${tests}/hello.ll" -o hello.opt.ll
grep -q 'define' hello.opt.ll && pass "the IR is text" || fail "the IR output is not text IR"

expect_status 0 "emits bitcode" "${tool}" --emit=bc "${tests}/hello.ll" -o hello.bc
expect_status 0 "reads bitcode back" "${tool}" hello.bc -o from-bitcode
expect_status 0 "the program built from bitcode runs" ./from-bitcode

expect_status 0 "emits assembly" "${tool}" --emit=asm "${tests}/hello.ll" -o hello.s
grep -q 'main:' hello.s && pass "the assembly defines main" || fail "the assembly has no main"

expect_status 0 "emits assembly for the default CPU" "${tool}" --emit=asm "${tests}/shift.ll" -o shift.s
if [ "$(uname -m)" = "x86_64" ]; then
    # The x64 default CPU is x86-64-v3, whose shlx a generic build does not
    # use; the pair of assertions is how the --cpu default and its override
    # are told apart. There is no equivalent assertion for arm64.
    grep -q shlx shift.s && pass "code is generated for x86-64-v3 by default" || fail "shift.s does not use x86-64-v3's shlx"
    expect_status 0 "emits assembly for a named CPU" "${tool}" --emit=asm --cpu=x86-64 "${tests}/shift.ll" -o shift-generic.s
    grep -q shlx shift-generic.s && fail "--cpu=x86-64 still used shlx" || pass "--cpu names the CPU code is generated for"
else
    pass "the default CPU generates code (asserted for x86-64 only)"
fi

expect_status 0 "emits an object" "${tool}" --emit=obj "${tests}/hello.ll" -o hello.o
file hello.o | grep -q 'relocatable' && pass "the object is relocatable" || fail "hello.o is not an object"

# Code built separately reaches a program as an object named on the command
# line, or as an archive found through -L and -l, as a library will.
expect_status 0 "builds a separate object" "${tool}" --emit=obj "${tests}/answer.ll" -o answer.o
expect_status 0 "links a separate object" "${tool}" "${tests}/caller.ll" answer.o -o with-object
expect_status 42 "the program calls into the object" ./with-object

mkdir -p libs
ar rcs libs/libanswer.a answer.o
expect_status 0 "links an archive found with -L and -l" \
    "${tool}" "${tests}/caller.ll" -L libs -lanswer -o with-archive
expect_status 42 "the program calls into the archive" ./with-archive

expect_status 1 "reports a library it cannot find" \
    "${tool}" "${tests}/caller.ll" -lmissing -o nothing

# --keep leaves the intermediate files beside the executable.
expect_status 0 "keeps intermediate files" "${tool}" --keep "${tests}/hello.ll" -o kept

if [ -f kept.bc ] && [ -f kept.o ]; then
    pass "kept the bitcode and the object"
else
    fail "--keep did not leave kept.bc and kept.o"
fi

# A pass pipeline can be named.
expect_status 0 "runs a named pass pipeline" \
    "${tool}" '--passes=function(mem2reg,instcombine)' "${tests}/hello.ll" -o piped

expect_status 1 "refuses a pipeline it cannot parse" \
    "${tool}" '--passes=no-such-pass' "${tests}/hello.ll" -o nothing

# Bad input is a failure with LLVM's own message, not a crash.
expect_status 1 "refuses invalid IR" "${tool}" "${tests}/invalid.ll" -o invalid

if grep -q "error:" "${scratch}/stderr"; then
    pass "says why the IR is invalid"
else
    fail "no error message for invalid IR"
fi

expect_status 1 "reports a missing input" "${tool}" no-such-file.ll -o nothing
expect_status 1 "reports a missing C runtime" \
    "${tool}" --sysroot=/no/such/dir "${tests}/hello.ll" -o nothing
expect_status 2 "rejects an unknown option" "${tool}" --no-such-option "${tests}/hello.ll" -o x
expect_status 2 "insists on an output" "${tool}" "${tests}/hello.ll"

# libghul: programs that define $ghul_entry rather than main, with
# tests/libghul/support.ll standing in for the rest of a compiled program.
libghul_tests="${tests}/libghul"

expect_status 0 "builds the libghul tests' support object" \
    "${tool}" --emit=obj "${libghul_tests}/support.ll" -o support.o

for program in output process process-path spawn spawn-missing clone identity-hash-spread memory heap lines flush pending pending-long-line raw-keys signal-watch characters collector idle-collection scalars unhandled unhandled-hint unhandled-names exit exceptions escaped bigint bigint-churn bigint-negative-exponent files listing null null-wild null-unhandled overflow finalizer sweep sweep-exit sweep-unhandled threads mutex condition static-init thread-overflow; do
    expect_status 0 "links ${program} with libghul" \
        "${tool}" "${libghul_tests}/${program}.ll" support.o -o "${program}"
done

# check <description> <expected> <actual>
check() {
    if [ "$2" = "$3" ]; then
        pass "$1"
    else
        fail "$1: expected '$2', got '$3'"
    fi
}

status=0
./output >output.out 2>output.err || status=$?
check "the entry's result is the exit status" 3 "${status}"
check "standard output is UTF-8, with an unpaired surrogate replaced" \
    "$(printf 'stdout  again\303\251\342\202\254\360\237\230\200\357\277\275\n\360\237\230\200\n' | od -An -c)" \
    "$(od -An -c output.out)"
check "standard error is written" "stderr" "$(cat output.err)"

check "arguments, environment names and a lookup reach the program" \
    "$(printf 'na\303\257ve \342\230\203\n\ntwo\nA\nGHUL_TEST\nh\303\251llo')" \
    "$(env -i A=b GHUL_TEST=héllo ./process "naïve ☃" "" two)"
check "a variable that is not set looks up as absent" "unset" "$(env -i ./process)"

status=0
spawned="$(./spawn)" || status=$?
check "a spawned command's output and error are captured" "$(printf 'out\nerr')" "${spawned}"
check "a spawned command's status is answered" 4 "${status}"

status=0
./spawn-missing || status=$?
check "a program that is not there is not found" 1 "${status}"

status=0
./clone || status=$?
check "a clone is a separate copy of the same kind, with its own identity" 0 "${status}"

status=0
./identity-hash-spread || status=$?
check "identity hashes of objects of one size spread across a map's buckets" 0 "${status}"

status=0
./heap || status=$?
check "the heap in use counts what is reachable, after a collection and without one" 0 "${status}"

status=0
./memory || status=$?
check "memcpy, memmove and memset are right at every size, alignment and overlap" 0 "${status}"

check "the process path is the executable, and the wall clock is set" \
    "$(printf '%s\nnow' "$(readlink -f ./process-path)")" \
    "$(./process-path)"

check "lines end at \\n, \\r\\n and \\r, and at the end of the input" \
    "$(printf '>one\n>two\n>three\n>last')" \
    "$(printf 'one\r\ntwo\rthree\nlast' | ./lines)"
check "an empty input has no lines" "" "$(./lines </dev/null)"

sleep 4 | ./flush > flush.out &
flushing=$!
sleep 0.7
check "output is written when the program flushes it" "flushed" "$(cat flush.out)"
sleep 1.5
check "output is written when the program polls standard input" "$(printf 'flushed\npolled')" "$(cat flush.out)"
wait "$flushing"

check "the end of an empty input is pending until it is read, and waited for every time" \
    "WPEpW" "$(./pending </dev/null)"
check "a line is pending once it is whole, and so is a last line cut off by the end" \
    "$(printf 'WP>one\nWP>two\nWPEpW')" "$(printf 'one\ntwo' | ./pending)"
check "a line arriving later is waited for, and a line split across writes is whole only when ended" \
    "$(printf 'WP>one\nWP>two\nWPEpW')" \
    "$( (printf 'one\n'; sleep 0.05; printf 'tw'; sleep 0.05; printf 'o\n') | ./pending)"
status=0
head -c 33554432 /dev/zero | tr '\0' x > long-line.in
echo >> long-line.in
timeout 10 ./pending-long-line < long-line.in || status=$?
check "a 32 MiB line polled for as it arrives is read in under ten seconds" 0 "${status}"

status=0
idle="$(sleep 2 | ./pending)" || status=$?
check "a wait with nothing to read times out with nothing pending" "wp" "${idle}"
check "reading keys, a key is read without waiting for a line ending" \
    "tWaWb" "$( (printf 'a'; sleep 0.2; printf 'b'; sleep 1.5) | ./raw-keys)"
check "reading keys, the end of the input is read after the last key" \
    "tWaWbWE" "$(printf 'ab' | ./raw-keys)"

# Two signals sent one after the other each arrive, and neither ends the
# program.
check "a signal taken over is reported on its descriptor" \
    "RSS 0" "$(./signal-watch > signals.out & pid=$!
        for _ in $(seq 50); do [ -s signals.out ] && break; sleep 0.1; done
        kill -TERM $pid; sleep 0.3; kill -TERM $pid; wait $pid; status=$?
        echo "$(cat signals.out) ${status}")"

# On a terminal, raw mode reads each key as it is typed, without echoing it,
# and the terminal is back in line mode once the program has exited.
if command -v script >/dev/null; then
    check "reading keys from a terminal switches it to raw mode, without echo" \
        "TWxWy" "$( (sleep 0.5; printf 'x'; sleep 0.2; printf 'y'; sleep 1.5) | script -qec ./raw-keys /dev/null)"
    check "the terminal is back in line mode with echo once the program exits" \
        "icanon echo" "$(sleep 0.3 | script -qec './raw-keys >/dev/null; stty -a' /dev/null | grep -o -- '-\?icanon\|-\?echo\b' | tr '\n' ' ' | sed 's/ $//')"
fi
check "a timed-out wait is answered as one" 3 "${status}"

status=0
rest="$(printf 'xab\342\202\254c' | ./characters)" || status=$?
check "peek and read agree, and the rest is read to the end" "0 ab€c" "${status} ${rest}"
status=0
./characters </dev/null >/dev/null || status=$?
check "an empty input reads as its end" 0 "${status}"

# Four gigabytes allocated under a one gigabyte limit: only a collector that
# reclaims garbage, and keeps what is still reachable, gets to the end.
status=0
(ulimit -v 1048576 && ./collector) || status=$?
check "the collector reclaims garbage and keeps what is reachable" 0 "${status}"

# The collector marks with several threads, which it starts as the program
# starts: one fewer than the markers, so none where GC_MARKERS is 1.
# --parallel-gc is still accepted, and links the same collector.
expect_status 0 "links collector with --parallel-gc" \
    "${tool}" --parallel-gc "${libghul_tests}/collector.ll" support.o -o collector-parallel
status=0
(ulimit -v 1048576 && ./collector-parallel) || status=$?
check "the parallel collector reclaims garbage and keeps what is reachable" 0 "${status}"
expect_status 0 "links characters with --parallel-gc" \
    "${tool}" --parallel-gc "${libghul_tests}/characters.ll" support.o -o characters-parallel
# threads_of <command...>: the threads the command runs, sampled while it
# waits for input.
threads_of() {
    "$@" < <(sleep 10) >/dev/null &
    local program=$!
    sleep 0.5
    ls "/proc/${program}/task" | wc -l
    kill "${program}" 2>/dev/null || true
    wait "${program}" 2>/dev/null || true
}
check "the parallel collector starts three markers beside the program where GC_MARKERS is 4" 4 \
    "$(threads_of env GC_MARKERS=4 ./characters-parallel)"
check "the parallel collector starts no markers where GC_MARKERS is 1" 1 \
    "$(threads_of env GC_MARKERS=1 ./characters-parallel)"
check "a link without --parallel-gc has the same collector" 4 \
    "$(threads_of env GC_MARKERS=4 ./characters)"

# A program with a collector of its own: every function records what it holds
# across a call that can collect. The test's collector collects at every
# allocation and overwrites what is not recorded. Without the frames the
# same programs have to fail, or they would show nothing.
cc -std=c11 -O2 -Wall -Wextra -Werror -fno-pie -fno-stack-protector -U_FORTIFY_SOURCE \
    -c "${libghul_tests}/roots-collector.c" -o roots-collector.o
for level in 0 1 2 3; do
    expect_status 0 "links a program with its own collector at -O${level}" \
        "${tool}" "-O${level}" --collector=ghul "${libghul_tests}/roots.ll" roots-collector.o -o "roots-${level}"
    status=0
    timeout 60 "./roots-${level}" || status=$?
    check "what a function holds across a collection is recorded at -O${level}" 0 "${status}"
    status=0
    ROOTS_IGNORE_FRAMES=1 timeout 60 "./roots-${level}" || status=$?
    check "the collection at -O${level} reclaims what is not recorded" 1 "${status}"
done

# The same programs with a collector that asks for the stack, which has no
# frames to read. Checks 9 and 10 hold only an address far from the object, or
# only parts of one, which a scan can't find. Nor can it always find the object
# in check 2: optimized for ARM64, its loop holds only an address before it.
cc -std=c11 -O2 -Wall -Wextra -Werror -fno-pie -fno-stack-protector -U_FORTIFY_SOURCE -DSCAN \
    -c "${libghul_tests}/roots-collector.c" -o scan-collector.o
{
    sed -e '/ghul_root_frame"()$/d' -e 's/^@llvm.used = .*//' \
        -e 's/call i1 @check_past_end(i32 4)/icmp eq i32 0, 0/' \
        -e 's/call i1 @check_computed(i64 1048576)/icmp eq i32 0, 0/' \
        -e 's/call i1 @check_made(i64 1048576)/icmp eq i32 0, 0/' "${libghul_tests}/roots.ll"
    sed -n -e '/^declare ptr @"$ghul_stack_low"/p' -e '/^@llvm.used/p' -e '/^declare void @scan_from/p' \
        -e '/^define void @scan_stack/,/^}/p' "${libghul_tests}/roots-scan.ll"
} >roots-scanned.ll
for level in 0 1 2 3; do
    for program in "${libghul_tests}/roots-scan.ll" roots-scanned.ll; do
        name="$(basename "${program}" .ll)-${level}"
        expect_status 0 "links ${name}, whose collector scans the stack" \
            "${tool}" "-O${level}" --collector=ghul "${program}" scan-collector.o -o "${name}"
        status=0
        timeout 60 "./${name}" || status=$?
        check "the scan finds what ${name} holds" 0 "${status}"
        status=0
        ROOTS_IGNORE_STACK=1 timeout 60 "./${name}" || status=$?
        check "${name} fails without the scan" no "$([ "${status}" = 0 ] && echo yes || echo no)"
    done
done
expect_status 0 "accepts a reference held in parts where the stack is scanned" \
    "${tool}" -O0 --collector=ghul --emit=obj <(sed 's/^define void @collect() /declare ptr @"$ghul_stack_low"()\ndefine ptr @low() {\n  %low = call ptr @"$ghul_stack_low"()\n  ret ptr %low\n}\n&/' "${libghul_tests}/roots-parts.ll") -o parts.o

# The threads that help a collector to mark, without a collector.
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -pthread -I "${root}/libghul/include" \
    "${root}/libghul/src/scan/markers.c" "${libghul_tests}/markers.c" -o markers
for threads in 1 2 4 8; do
    expect_status 0 "${threads} thread(s) mark everything, and in the child of a fork" \
        timeout 120 ./markers "${threads}" 2000 16
done

# The encoder everything a program writes goes through.
cc -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -Werror -I "${root}/libghul/include" \
    "${root}/libghul/src/text.c" "${libghul_tests}/encode.c" -o encode
expect_status 0 "encodes UTF-8 the same whole, split and beside ASCII" ./encode

expect_status 1 "refuses a collector that can allocate" \
    "${tool}" --collector=ghul "${libghul_tests}/collector-allocates.ll" -o collector-allocates
grep -qF 'collect must not allocate, but calls helper, which calls $ghul_alloc_atomic' stderr &&
    grep -qF 'sweep must not allocate, but makes a call through a pointer' stderr &&
    pass "says what the collector must not call" || fail "did not say what the collector must not call"
expect_status 1 "refuses functions that hold a reference in parts" \
    "${tool}" -O0 --collector=ghul "${libghul_tests}/roots-parts.ll" -o roots-parts
grep -qF 'choose chooses between parts of references' stderr &&
    grep -qF 'assemble puts a reference together from parts' stderr &&
    pass "says which functions hold a reference in parts" || fail "did not say which functions hold a reference in parts"
expect_status 1 "refuses --collector=ghul for a program with no collector" \
    "${tool}" --collector=ghul "${libghul_tests}/collector.ll" support.o -o no-collector
expect_status 2 "refuses an unknown collector" \
    "${tool}" --collector=other "${libghul_tests}/collector.ll" support.o -o no-collector
expect_status 2 "refuses --collector=ghul with --dynamic" \
    "${tool}" --collector=ghul --dynamic "${libghul_tests}/roots.ll" roots-collector.o -o no-collector
expect_status 2 "refuses --collector=ghul for a cell" \
    "${tool}" --collector=ghul --emit=cell "${libghul_tests}/roots.ll" -o no-collector

# Code that must not allocate, in a program with the usual collector. The same
# functions throw where other code calls them.
stops() {
    local level="$1" which="$2" description="$3" expected="$4"
    status=0
    STOP="${which}" sh -c "./stop-${level}; exit \$?" 2>stop.err || status=$?
    check "${description} stops the program at -O${level}" "134 ${expected}" "${status} $(head -n 1 stop.err)"
}
for level in 0 2; do
    expect_status 0 "links code that must not allocate at -O${level}" \
        "${tool}" "-O${level}" "${libghul_tests}/stop.ll" support.o -o "stop-${level}"
    status=0
    "./stop-${level}" || status=$?
    check "a check in a function that marked code also calls still throws at -O${level}" 0 "${status}"
    stops "${level}" 1 "a check in a function that marked code calls" "Fatal error. Division by zero."
    check "the report names the functions at -O${level}" "divide through marked" \
        "$(sed -n 's/^   at \([^ ]*\).*/\1/p' stop.err | xargs)"
    stops "${level}" 2 "an assertion with text" "Fatal error. Assertion failed: café is open"
    stops "${level}" 3 "a test for null" "Fatal error. Null reference."
    stops "${level}" 4 "a read through null that nothing tests" "Fatal error. Null reference."
done
expect_status 1 "refuses marked code that can allocate or throw" \
    "${tool}" "${libghul_tests}/stop-refused.ll" support.o -o stop-refused
for problem in 'allocates must not allocate, but calls between, which calls helper, which calls $ghul_alloc_atomic' \
    'calls_pointer must not allocate, but makes a call through a pointer' \
    'throws must not allocate, but throws an exception' \
    'catches must not allocate, but has a check inside a try' \
    'catches_assertion must not allocate, but has a check inside a try'; do
    grep -qF "${problem}" stderr && pass "says: ${problem}" || fail "did not say: ${problem}"
done

# An idle collection runs to the end while standard input has nothing to
# read, and gives up when it has.
status=0
./idle-collection < <(sleep 10) || status=$?
check "an idle collection finishes while no input is waiting" 0 "${status}"
status=0
echo waiting | ./idle-collection abandon || status=$?
check "an idle collection gives up when input is waiting" 0 "${status}"

status=0
./scalars || status=$?
check "math, the clock, random numbers and the ABI version answer as they should" 0 "${status}"

status=0
./unhandled >unhandled.out 2>unhandled.err || status=$?
check "an unhandled exception exits with 134" 134 "${status}"
check "output written before the exception is flushed" "before" "$(cat unhandled.out)"
check "the program describes the exception, then the frames it was thrown through" \
    "$(printf 'Unhandled exception. Test.Failure: it broke\n   at Test.thrower')" \
    "$(cat unhandled.err)"

status=0
./unhandled-hint 2>unhandled-hint.err || status=$?
check "a program's hint follows a backtrace with no files or lines" \
    "134 $(printf 'Unhandled exception. Test.Failure: it broke\n   at Test.thrower\n   (a hint)')" \
    "${status} $(cat unhandled-hint.err)"

status=0
./unhandled-names 2>unhandled-names.err || status=$?
check "a backtrace names properties and indexers, and leaves out the marks and numbers in names the compiler made" \
    "134 $(printf 'Unhandled exception. Test.Failure: it broke\n   at Test.$\n   at Thing.size\n   at run.closure\n   at Box.get_level\n   at Box.level[int]\n   at Box[int][...]\n   at List[...]\n   at List.get_Items\n   at List[...].closure\n   at generic[string]\n   at entry')" \
    "${status} $(cat unhandled-names.err)"

status=0
./finalizer >finalizer.out || status=$?
check "an unreachable object's finalizer runs once the collector has run" \
    "0 finalized" "${status} $(cat finalizer.out)"

status=0
./exit >exit.out || status=$?
check "leaving through the exit host operation keeps its status" 5 "${status}"
check "leaving through the exit host operation flushes output" "written, no end." "$(cat exit.out)"

status=0
./sweep >sweep.out || status=$?
check "the exit sweep runs once on return from the entry" "0 $(printf 'body\nswept')" "${status} $(cat sweep.out)"

status=0
./sweep-exit >sweep-exit.out || status=$?
check "the exit sweep runs once on leaving through the exit host operation" "7 $(printf 'body\nswept')" "${status} $(cat sweep-exit.out)"

status=0
./sweep-unhandled >sweep-unhandled.out 2>/dev/null || status=$?
check "the exit sweep runs once after an unhandled exception" "134 $(printf 'body\nswept')" "${status} $(cat sweep-unhandled.out)"

# Exceptions thrown through landing pads, unoptimised and optimised: what
# the unwinder does depends on the code it unwinds through.
expected_catches="$(printf 'caught red\nfinally (normal)\nfinally (unwinding)\ninner saw it\nouter caught blue')"

expect_status 0 "links the exception test unoptimised" \
    "${tool}" -O0 "${libghul_tests}/exceptions.ll" support.o -o exceptions-O0

for build in exceptions exceptions-O0; do
    status=0
    output="$(./${build} 2>&1)" || status=$?
    check "${build}: catch, finally and nested regions see the exception in order" \
        "0 ${expected_catches}" "${status} ${output}"
done

status=0
./escaped >escaped.out 2>escaped.err || status=$?
check "an exception that passes every landing pad is unhandled, with 134" 134 "${status}"
check "the landing pads it passed ran first" "$(printf 'catch: pass\nfinally')" "$(cat escaped.out)"
check "and it is reported, with the frame it was thrown from" \
    "$(printf 'Unhandled exception. Test.Escaped: got out\n   at entry')" "$(cat escaped.err)"

# Every bigint operation, against what the Wasm target's loader answers for
# the same operations.
check "bigint operations answer as the Wasm target's do" \
    "$(cat "${libghul_tests}/bigint.expected")" "$(./bigint)"

status=0
./bigint-negative-exponent 2>negative-exponent.err || status=$?
check "mod_pow refuses a negative exponent, as .NET does" \
    "134 Unhandled exception. Ghul.ArgumentOutOfRangeException: The exponent must not be negative." \
    "${status} $(cat negative-exponent.err)"

# A gigabyte of bigints under half that limit: the digits are collected.
status=0
(ulimit -v 524288 && ./bigint-churn) || status=$?
check "bigint digits are collected" 0 "${status}"

# Files and directories on the real file system, in a directory of the
# test's own. Codes: 0 done, 1 no file, 2 no directory, 3 denied, 4 I/O.
mkdir files-test
expected_files="$(printf '%s\n' "${scratch}" 2 0 0 0 1 "hello world" 0 replaced 3 3 2 0 -1 0 1 3 null 1 null 2 2 null 3 \
    0 2 0 4 0 1 a.txt 1 p -2 4 0 0 2 \
    0 0 hello 0 4 0 0 2 1 0 0 \
    0 0 0 2 \
    0 2 0)"
check "files are written, read, listed and deleted as .NET does" "${expected_files}" "$(./files)"

mkdir -p listing-test/directory
: > listing-test/file
ln -s directory listing-test/link-to-directory
ln -s file listing-test/link-to-file
ln -s nowhere listing-test/broken-link
check "a link to a directory lists as a directory, and any other entry as a file" \
    "$(printf '%s\n' 2 directory link-to-directory 3 broken-link file link-to-file)" "$(./listing)"

# Reads through null: a test folded into the read and a read nothing tested
# both throw the program's null-reference exception, unoptimised and
# optimised. Other faults end the process as they would without libghul.
expect_status 0 "links the null test unoptimised" \
    "${tool}" -O0 "${libghul_tests}/null.ll" support.o -o null-O0

expected_nulls="$(printf 'read value\ncaught folded\nfinally\ncaught untested')"

for build in null null-O0; do
    status=0
    output="$(./${build} 2>&1)" || status=$?
    check "${build}: reads through null throw, to the same frame and to a caller" \
        "0 ${expected_nulls}" "${status} ${output}"
done

if readelf -S null | grep -q llvm_faultmaps; then
    pass "the fault map is kept"
else
    fail "the fault map was dropped from the executable"
fi

status=0
sh -c './null-wild 2>null-wild.err; exit $?' 2>/dev/null || status=$?
check "a fault away from null is not a null reference" 139 "${status}"
check "a fault away from null is reported, with the frame it happened in" \
    "$(printf 'Fatal error. SIGSEGV: invalid memory access at address 0x10000000000\n   at entry')" \
    "$(head -n 2 null-wild.err)"

# Threads: the collector and the unwinder with eight threads running, a
# mutex, a static initialiser reached by eight at once, and a stack running
# out on a thread rather than the main one.
status=0
./threads >threads.out 2>threads.err || status=$?
check "threads allocate, collect, throw and catch together, and are joined" \
    "0 $(printf '      1 joined\n      8 worker ok')" "${status} $(sort threads.out | uniq -c)"
check "joined comes after every worker" "joined" "$(tail -n 1 threads.out)"

status=0
./mutex >mutex.out 2>mutex.err || status=$?
check "a mutex keeps eight threads' counting exact, and is not reentrant" \
    "0 $(printf 'count right\nsecond lock refused: 1\nunlocking a free one: 0\ntry_lock when free: 1\ntry_lock when held: 0')" \
    "${status} $(cat mutex.out)"

status=0
./condition >condition.out 2>condition.err || status=$?
check "a condition variable releases its mutex while waiting, wakes on a signal or a broadcast, times out holding it, and refuses a wait without it" \
    "0 $(printf 'signal woke it\nbroadcast woke all 4\ntimed out still holding it\nwait without it refused')" \
    "${status} $(cat condition.out)"

status=0
./static-init >static-init.out 2>static-init.err || status=$?
check "a static initialiser runs once, and every thread sees what it stored" \
    "0 $(printf '      8 saw 42')" "${status} $(head -n 8 static-init.out | sort | uniq -c)"
check "one that throws runs again on the next use" \
    "$(printf 'ran once\ncaught\nran again')" "$(tail -n 3 static-init.out)"

# Functions foreign code calls by name, with main in foreign code and with the
# program's own entry: on the main thread and on threads ghūl did not start,
# which block every signal, while the collector runs.
for object in foreign foreign-caller; do
    expect_status 0 "builds ${object}" "${tool}" --emit=obj "${libghul_tests}/${object}.ll" -o "${object}.o"
done

expect_status 0 "builds foreign-main" "${tool}" --emit=obj "${libghul_tests}/foreign-main.ll" -o foreign-main.o
expect_status 1 "refuses an entry of the program's own beside a main in foreign code" \
    "${tool}" "${libghul_tests}/foreign-entry.ll" foreign-main.o foreign.o foreign-caller.o support.o -o two-mains
grep -q "duplicate symbol: main" "${scratch}/stderr" && pass "says main is defined twice" || fail "does not say main is defined twice"

for link in static dynamic; do
    for program in foreign-main foreign-entry; do
        linking=()
        [ "${link}" = dynamic ] && linking=(--dynamic)

        expect_status 0 "links ${program} with foreign code (${link})" \
            "${tool}" "${linking[@]}" "${libghul_tests}/${program}.ll" foreign.o foreign-caller.o support.o -o "${program}"

        status=0
        timeout 60 "./${program}" >foreign.out 2>foreign.err || status=$?
        check "${program} (${link}): calls from any thread answer, and the exit sweep runs" \
            "0 swept" "${status} $(cat foreign.out foreign.err)"

        status=0
        timeout 60 "./${program}" leave >foreign.out 2>foreign.err || status=$?
        check "${program} (${link}): a thread ghūl did not start can end the program" \
            "5 swept" "${status} $(cat foreign.out foreign.err)"
    done
done

# Calls to foreign code made in the collector's foreign state, as a compiled
# program makes them: a blocking call must not fail with EINTR while other
# threads force collections, and what the callers hold must survive them.
# FOREIGN_CALL_SECONDS runs it for longer by hand.
expect_status 0 "builds the foreign call test" \
    cc -std=c11 -O2 -Wall -Wextra -Werror -fno-stack-protector -U_FORTIFY_SOURCE \
    -I "${root}/libghul/include" -c "${libghul_tests}/foreign-call.c" -o foreign-call.o

for link in static dynamic; do
    linking=()
    [ "${link}" = dynamic ] && linking=(--dynamic)

    expect_status 0 "links the foreign call test (${link})" \
        "${tool}" "${linking[@]}" "${libghul_tests}/support.ll" foreign-call.o -o "foreign-call-${link}"

    status=0
    timeout 120 "./foreign-call-${link}" >foreign-call.out 2>&1 || status=$?
    check "foreign calls go on through collections, on every thread (${link})" \
        "0 0 EINTR 0 corrupt" "${status} $(cat foreign-call.out)"
done

# A large allocation finishes when every long enough run of pages has a
# black-listed page. Without build/patches/bdwgc-large-blocks.patch the
# collector expands the heap for ever.
expect_status 0 "builds the false pointer test" \
    cc -std=c11 -O2 -Wall -Wextra -Werror -fno-stack-protector -U_FORTIFY_SOURCE \
    -I "${root}/libghul/include" -c "${libghul_tests}/false-pointers.c" -o false-pointers.o

for link in static dynamic; do
    linking=()
    [ "${link}" = dynamic ] && linking=(--dynamic)

    expect_status 0 "links the false pointer test (${link})" \
        "${tool}" "${linking[@]}" "${libghul_tests}/support.ll" false-pointers.o -o "false-pointers-${link}"

    expect_status 0 "a large block is allocated among black-listed pages (${link})" \
        timeout 20 "./false-pointers-${link}"
done

# An object with the runtime in it, linked by each C compiler the machine has.
for level in 0 2; do
    expect_status 0 "builds an object with the runtime in it (-O${level})" \
        "${tool}" "-O${level}" --emit=whole-obj "${tests}/whole-object.ll" -o whole-object.o

    for compiler in cc clang g++; do
        if ! command -v "${compiler}" >/dev/null; then
            echo "skipped: no ${compiler} here"
            continue
        fi

        source=("${tests}/whole-object.c")
        [ "${compiler}" = g++ ] && source=(-x c++ "${source[0]}" -x none)

        for mode in "" -no-pie "-static -Wl,--eh-frame-hdr"; do
            described="${compiler}${mode:+ ${mode}} (-O${level})"

            # shellcheck disable=SC2086 # the mode is several options
            expect_status 0 "${described} links the object" \
                "${compiler}" ${mode} "${source[@]}" whole-object.o -o whole-object
            check "${described}: says nothing about the object" "" "$(cat "${scratch}/stderr")"

            status=0
            timeout 60 ./whole-object >whole-object.out 2>&1 || status=$?
            check "${described}: calls from any thread answer, throw and catch" \
                "0 0 wrong" "${status} $(cat whole-object.out)"
        done
    done
done

check "the object's functions are all that can be seen outside it" \
    '$ghul_only_one_object_per_program catches churn reads' \
    "$(nm -g --defined-only whole-object.o | awk '{print $3}' | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')"

sed 's/@\(churn\|catches\|reads\)(/@other_\1(/' "${tests}/whole-object.ll" >other-object.ll
expect_status 0 "builds a second object" "${tool}" --emit=whole-obj other-object.ll -o other-object.o
expect_status 1 "two objects in one program fail to link" \
    cc "${tests}/whole-object.c" whole-object.o other-object.o -o two-objects
grep -q 'ghul_only_one_object_per_program' "${scratch}/stderr" && pass "says only one object can be linked" || fail "does not say only one object can be linked"

printf 'define void @$ghul_exit_sweep() {\n  ret void\n}\n' >none.ll
expect_status 1 "refuses a program with nothing for C to call" "${tool}" --emit=whole-obj none.ll -o none.o
sed 's/@$ghul_make_string(/@$test_make_string(/' "${tests}/whole-object.ll" >incomplete.ll
expect_status 1 "refuses a program without what the runtime calls in it" "${tool}" --emit=whole-obj incomplete.ll -o incomplete.o
check "says what is missing" 'ghul-llvm: undefined symbol: $ghul_make_string' "$(cat "${scratch}/stderr")"
expect_status 2 "refuses a library with --emit=whole-obj" \
    "${tool}" --emit=whole-obj "${tests}/whole-object.ll" -lz -o none.o

status=0
sh -c './thread-overflow 2>thread-overflow.err; exit $?' 2>/dev/null || status=$?
check "a thread's stack running out ends the process with the signal" 139 "${status}"
check "a thread's stack running out is reported, with the frames" \
    "$(printf 'Stack overflow.\n   at Test.deep\n   at Test.deep')" \
    "$(head -n 3 thread-overflow.err)"

status=0
sh -c './overflow >overflow.out 2>overflow.err; exit $?' 2>/dev/null || status=$?
check "a stack that runs out ends the process with the signal" 139 "${status}"
check "output written before the stack runs out is flushed" "before" "$(cat overflow.out)"
check "the stack running out is reported, with the frames" \
    "$(printf 'Stack overflow.\n   at Test.deep\n   at Test.deep')" \
    "$(head -n 3 overflow.err)"
check "frames past the first hundred are counted, not written" \
    1 "$(grep -c 'more frames$' overflow.err)"

status=0
sh -c './null-unhandled; exit $?' 2>/dev/null || status=$?
check "a program that makes no null-reference exception faults as before" 139 "${status}"

check "reports the ABI version" 4 "$("${tool}" --abi-version)"

# ghul-llvm itself needs nothing from the system but the C library.
needed="$(readelf -d "${tool}" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | sort | tr '\n' ' ')"

for library in ${needed}; do
    case "${library}" in
    libc.so.6 | libm.so.6 | ld-linux-x86-64.so.2 | ld-linux-aarch64.so.1) ;;
    *) fail "ghul-llvm needs ${library}" ;;
    esac
done

pass "ghul-llvm needs only: ${needed:-nothing}"

# --dynamic links against the system's glibc rather than musl, with the C
# runtime from lib/<arch>-unknown-linux-gnu and nothing else of the system's
# but its shared libraries.
expect_status 0 "links a program dynamically" "${tool}" --dynamic "${tests}/hello.ll" -o hello-dynamic
check "the dynamically linked program runs and prints" "hello from ghul-llvm" "$(./hello-dynamic)"

loader="$(readelf -l hello-dynamic | sed -n 's/.*Requesting program interpreter: \(.*\)]/\1/p')"
case "$(uname -m)" in
x86_64) check "the program names the psABI's dynamic loader" /lib64/ld-linux-x86-64.so.2 "${loader}" ;;
aarch64) check "the program names the psABI's dynamic loader" /lib/ld-linux-aarch64.so.1 "${loader}" ;;
esac

check "the program needs only the C library" "libc.so.6" \
    "$(readelf -d hello-dynamic | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ' | sed 's/ $//')"

expect_status 0 "a dynamic build of the same input is deterministic" \
    "${tool}" --dynamic "${tests}/hello.ll" -o hello-dynamic-again
cmp -s hello-dynamic hello-dynamic-again && pass "dynamic builds are deterministic" || fail "two dynamic builds of the same input differ"

# libghul's programs behave the same linked either way: output, math,
# exceptions, null references, big integers, the collector and an
# unhandled exception's report.
for program in output scalars exceptions null bigint collector characters unhandled threads mutex condition; do
    expect_status 0 "links ${program} dynamically with libghul" \
        "${tool}" --dynamic "${libghul_tests}/${program}.ll" support.o -o "${program}-dynamic"

    static_status=0
    (ulimit -v 1048576 && "./${program}") </dev/null >"${program}.static.out" 2>"${program}.static.err" || static_status=$?
    dynamic_status=0
    (ulimit -v 1048576 && "./${program}-dynamic") </dev/null >"${program}.dynamic.out" 2>"${program}.dynamic.err" || dynamic_status=$?

    if [ "${static_status}" = "${dynamic_status}" ] && cmp -s "${program}.static.out" "${program}.dynamic.out" &&
        cmp -s "${program}.static.err" "${program}.dynamic.err"; then
        pass "${program} behaves the same linked dynamically"
    else
        fail "${program} linked dynamically exited ${dynamic_status}, statically ${static_status}, or wrote something else"
        diff "${program}.static.err" "${program}.dynamic.err" >&2 || true
    fi
done

check "a libghul program needs only the C library and libm" "libc.so.6 libm.so.6" \
    "$(readelf -d scalars-dynamic | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | sort | tr '\n' ' ' | sed 's/ $//')"

newest="$(readelf -W --dyn-syms collector-dynamic scalars-dynamic output-dynamic | grep -oE 'GLIBC_[0-9.]+' | sort -V -u | tail -n 1)"
if [ "$(printf '%s\nGLIBC_2.35\n' "${newest}" | sort -V | tail -n 1)" = "GLIBC_2.35" ]; then
    pass "a dynamically linked program needs no newer glibc than 2.35 (${newest})"
else
    fail "a dynamically linked program needs ${newest}, newer than the build environment's 2.35"
fi

# A shared library of the system's is found by name, through the runtime
# file its soname names, so only the runtime package need be installed.
status=0
found="$("${tool}" --find-library=z)" || status=$?

if [ "${status}" -eq 0 ]; then
    IFS=$'\t' read -r zlib_path zlib_soname zlib_version <<<"${found}"
    check "--find-library names zlib's runtime file by its soname" "libz.so.1" "$(basename "${zlib_path}")"
    check "--find-library gives zlib's soname" "libz.so.1" "${zlib_soname}"

    expect_status 0 "links a program against the system's zlib" \
        "${tool}" --dynamic "${tests}/zlib-version.ll" -lz -o zlib-version
    check "the program runs against zlib, whose version is the one --find-library gives" \
        "${zlib_version}" "$(./zlib-version)"
    readelf -d zlib-version | grep -q 'NEEDED.*\[libz.so.1\]' && pass "the program needs libz.so.1" ||
        fail "the program does not record libz.so.1 as needed"
else
    echo "skipped: no zlib on this machine for the shared library checks"
fi

expect_status 1 "--find-library reports a library that is not there" "${tool}" --find-library=no-such-library
expect_status 1 "reports a shared library it cannot find" \
    "${tool}" --dynamic "${tests}/caller.ll" -lno-such-library -o nothing

# A library in a -L directory is linked, and the program says where it is.
expect_status 0 "builds a shared library to link against" \
    "${tool}" --emit=obj "${tests}/answer.ll" -o answer-shared.o
mkdir -p shared
if ld.lld -shared -soname libanswer.so.2 answer-shared.o -o shared/libanswer.so.2.1 2>/dev/null ||
    ld -shared -soname libanswer.so.2 answer-shared.o -o shared/libanswer.so.2.1 2>/dev/null; then
    ln -sf libanswer.so.2.1 shared/libanswer.so.2
    expect_status 0 "links a shared library found with -L and -l" \
        "${tool}" --dynamic "${tests}/caller.ll" -L shared -lanswer -o with-shared
    expect_status 42 "the program finds the shared library where it was linked from" ./with-shared
    check "--find-library gives the version the file name carries" \
        "$(readlink -f shared)/libanswer.so.2	libanswer.so.2	2.1" "$("${tool}" --find-library=answer -L "$(readlink -f shared)")"
else
    echo "skipped: no linker on this machine to build a shared library with"
fi

expect_status 0 "accepts --parallel-gc with --dynamic" \
    "${tool}" --dynamic --parallel-gc "${tests}/hello.ll" -o hello-dynamic-parallel
cmp -s hello-dynamic hello-dynamic-parallel && pass "--parallel-gc changes nothing about a dynamic link" ||
    fail "--parallel-gc changed a dynamic link"
check "a dynamically linked program has the collector's markers" 4 \
    "$(threads_of env GC_MARKERS=4 ./characters-dynamic)"

glibc="$(objdump -T "${tool}" | grep -oE 'GLIBC_[0-9.]+' | sort -V -u | tail -n 1)"
echo "ghul-llvm needs ${glibc} or later"

if [ "${failures}" -ne 0 ]; then
    echo "${failures} check(s) failed" >&2
    exit 1
fi

echo "all checks passed"
