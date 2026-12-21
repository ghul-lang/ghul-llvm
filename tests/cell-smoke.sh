#!/bin/bash
# Checks the cell host against ghul-llvm: that a cell built with --emit=cell
# is loaded and run by the host, takes the host's names rather than carrying
# its own, and ends with the status its entry returned.
#
#   tests/cell-smoke.sh <ghul-llvm install directory> <host install directory>
#
# The first holds bin/ghul-llvm, as out/ and the release archive do; the
# second holds bin/ghul-host.

set -euo pipefail

tests="$(cd "$(dirname "$0")" && pwd)"

tool="$(cd "$1" && pwd)/bin/ghul-llvm"
host="$(cd "$2" && pwd)/bin/ghul-host"

scratch="$(mktemp -d)"
trap 'rm -rf "${scratch}"' EXIT

"${tool}" --emit=cell "${tests}/cell.ll" -o "${scratch}/cell.so"

# A cell carries no C library of its own: whatever it needs, the host
# supplies.
if readelf -d "${scratch}/cell.so" | grep -q NEEDED; then
    echo "FAILED: the cell names a library it needs" >&2
    exit 1
fi

status=0
output="$("${host}" "${scratch}/cell.so")" || status=$?

if [ "${output}" != "hello from a cell" ]; then
    echo "FAILED: the cell printed '${output}'" >&2
    exit 1
fi

if [ "${status}" -ne 7 ]; then
    echo "FAILED: the host exited ${status}, expected the entry's 7" >&2
    exit 1
fi

# Two cells in one process, and the arguments after --.
"${host}" "${scratch}/cell.so" "${scratch}/cell.so" -- one two >"${scratch}/twice" || true

if [ "$(grep -c 'hello from a cell' "${scratch}/twice")" -ne 2 ]; then
    echo "FAILED: the host did not run both cells" >&2
    exit 1
fi

# A cell with no entry point, and a cell that calls into it.
"${tool}" --emit=cell "${tests}/cell-library.ll" -o "${scratch}/library.so"
"${tool}" --emit=cell "${tests}/cell-user.ll" -o "${scratch}/user.so"

status=0
"${host}" "${scratch}/library.so" "${scratch}/user.so" || status=$?

if [ "${status}" -ne 42 ]; then
    echo "FAILED: a cell calling into the one before it exited ${status}, expected 42" >&2
    exit 1
fi

# The host kept running, taking a cell at a time: one that throws what nothing
# catches ends that cell and not the session.
"${tool}" --emit=cell "${tests}/cell-throw.ll" -o "${scratch}/throw.so"

mkfifo "${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/served" 2> /dev/null &
server=$!

{
    echo "${scratch}/library.so"
    echo "${scratch}/throw.so"
    echo "${scratch}/cell.so"
    echo "${scratch}/user.so"
    echo quit
} > "${scratch}/commands"

wait "${server}"

expected=$(printf '\001cell-done 0\n\001cell-done 134\nhello from a cell\n\001cell-done 7\n\001cell-done 42\n')

if [ "$(cat "${scratch}/served")" != "${expected}" ]; then
    echo "FAILED: the host in serve mode wrote:" >&2
    cat -v "${scratch}/served" >&2
    exit 1
fi

# A cell that never returns is ended by SIGINT, and the session goes on; a
# SIGINT between cells is ignored.
"${tool}" --emit=cell "${tests}/cell-loop.ll" -o "${scratch}/loop.so"

rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

exec 5<>"${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/interrupted" 2> /dev/null &
server=$!

sleep 1
kill -INT "${server}"
sleep 0.3

echo "${scratch}/loop.so" >&5
sleep 1
kill -INT "${server}"

echo "${scratch}/cell.so" >&5
echo quit >&5

wait "${server}"
exec 5>&-

expected=$(printf '\001cell-done 130\nhello from a cell\n\001cell-done 7\n')

if [ "$(cat "${scratch}/interrupted")" != "${expected}" ]; then
    echo "FAILED: the host interrupted wrote:" >&2
    cat -v "${scratch}/interrupted" >&2
    exit 1
fi

# What a running cell writes reaches the driver before the cell ends, though
# standard output is a file.
"${tool}" --emit=cell "${tests}/cell-write-loop.ll" -o "${scratch}/write-loop.so"

rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

exec 5<>"${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/as-written" 2> /dev/null &
server=$!

echo "${scratch}/write-loop.so" >&5
sleep 1

if [ "$(cat "${scratch}/as-written")" != "wrote" ]; then
    echo "FAILED: a running cell's output had not been written:" >&2
    cat -v "${scratch}/as-written" >&2
    kill "${server}"
    exit 1
fi

kill -INT "${server}"
echo quit >&5

wait "${server}"
exec 5>&-

# A checkpoint keeps the session as it stood after a cell. Resuming it brings
# that state back; a cell that takes the worker down, by a signal or by
# exiting, brings back the latest checkpoint; and with that one forgotten
# there is none to come back to, so the host ends.
"${tool}" --emit=cell "${tests}/cell-count.ll" -o "${scratch}/count.so"
"${tool}" --emit=cell "${tests}/cell-crash.ll" -o "${scratch}/crash.so"
"${tool}" --emit=cell "${tests}/cell-exit.ll" -o "${scratch}/exit.so"

rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/checkpoints" 2> /dev/null &
server=$!

{
    echo "${scratch}/count.so"
    echo "checkpoint 1"
    echo "${scratch}/count.so"
    echo "${scratch}/count.so"
    echo "resume 1"
    echo "${scratch}/count.so"
    echo "${scratch}/crash.so"
    echo "${scratch}/count.so"
    echo "${scratch}/exit.so"
    echo "${scratch}/count.so"
    echo "resume 7"
    echo "forget 1"
    echo "${scratch}/crash.so"
} > "${scratch}/commands"

status=0
wait "${server}" || status=$?

expected=$(printf '\001cell-done 1\n\001checkpoint-done 1 0\n\001cell-done 2\n\001cell-done 3\n\001resume-done 1 0\n\001cell-done 2\n\001cell-lost signal 9 restored 1\n\001cell-done 2\n\001cell-lost exit 3 restored 1\n\001cell-done 2\n\001resume-done 7 unknown\n\001forget-done 1\n\001cell-lost signal 9 restored -1\n')

if [ "$(cat "${scratch}/checkpoints")" != "${expected}" ] || [ "${status}" -ne 2 ]; then
    echo "FAILED: the host with checkpoints exited ${status} and wrote:" >&2
    cat -v "${scratch}/checkpoints" >&2
    exit 1
fi

# A driver that never asks for a checkpoint has the host end with the cell
# that took the worker down, as a single process would.
rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/unchecked" 2> /dev/null &
server=$!

{
    echo "${scratch}/count.so"
    echo "${scratch}/exit.so"
    echo "${scratch}/count.so"
} > "${scratch}/commands"

status=0
wait "${server}" || status=$?

if [ "$(cat "${scratch}/unchecked")" != "$(printf '\001cell-done 1\n')" ] || [ "${status}" -ne 3 ]; then
    echo "FAILED: the host without checkpoints exited ${status} and wrote:" >&2
    cat -v "${scratch}/unchecked" >&2
    exit 1
fi

"${tool}" --emit=cell "${tests}/cell-static.ll" -o "${scratch}/static.so"

status=0
"${host}" "${scratch}/static.so" || status=$?

if [ "${status}" -ne 5 ]; then
    echo "FAILED: a cell's static initialiser exited ${status}, expected 5" >&2
    exit 1
fi

"${tool}" --emit=cell "${tests}/cell-sync.ll" -o "${scratch}/sync.so"

status=0
"${host}" "${scratch}/sync.so" || status=$?

if [ "${status}" -ne 7 ]; then
    echo "FAILED: a cell using the per-thread slot, a mutex and a condition variable exited ${status}, expected 7" >&2
    exit 1
fi

# A cell can start a thread: both threads allocate across forced collections
# and keep what they hold. A checkpoint is taken once the thread has
# finished, and refused while a thread a cell started is still running.
"${tool}" --emit=cell "${tests}/cell-thread.ll" -o "${scratch}/thread.so"
"${tool}" --emit=cell "${tests}/cell-thread-running.ll" -o "${scratch}/running.so"

# A cell that asks for a thread where no cell loaded defines how to run one
# is told it didn't start, and the host carries on.
"${tool}" --emit=cell "${tests}/cell-thread-no-entry.ll" -o "${scratch}/no-entry.so"

status=0
"${host}" "${scratch}/no-entry.so" || status=$?

if [ "${status}" -ne 3 ]; then
    echo "FAILED: a thread asked for with no cell defining how to run one exited ${status}, expected 3" >&2
    exit 1
fi

status=0
"${host}" "${scratch}/thread.so" || status=$?

if [ "${status}" -ne 11 ]; then
    echo "FAILED: a cell that starts a thread exited ${status}, expected 11" >&2
    exit 1
fi

rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/threaded" 2> /dev/null &
server=$!

{
    echo "${scratch}/thread.so"
    echo "checkpoint 1"
    echo "${scratch}/count.so"
    echo "resume 1"
    echo "${scratch}/thread.so"
    echo "${scratch}/running.so"
    echo "checkpoint 2"
} > "${scratch}/commands"

status=0
wait "${server}" || status=$?

expected=$(printf '\001cell-done 11\n\001checkpoint-done 1 0\n\001cell-done 1\n\001resume-done 1 0\n\001cell-done 11\n\001cell-done 0\n\001checkpoint-done 2 threads\n')

if [ "$(cat "${scratch}/threaded")" != "${expected}" ] || [ "${status}" -ne 0 ]; then
    echo "FAILED: the host with a threaded cell exited ${status} and wrote:" >&2
    cat -v "${scratch}/threaded" >&2
    exit 1
fi

# Calls to foreign code made in the collector's foreign state, from threads a
# cell started: libghul's foreign call test, built as a shared object with no
# libraries of its own and loaded after a cell that supplies what it needs, in
# a served host that keeps a checkpoint after it and resumes it. The static
# libgcc supplies the helpers gcc calls for atomics on some processors.
"${tool}" --emit=cell "${tests}/libghul/support.ll" -o "${scratch}/support.so"
cc -std=c11 -O2 -fPIC -Wall -Wextra -Werror -fno-stack-protector -U_FORTIFY_SOURCE \
    -I "${tests}/../libghul/include" -c "${tests}/libghul/foreign-call.c" -o "${scratch}/foreign-call.o"
cc -shared -nostdlib -o "${scratch}/foreign-call.so" "${scratch}/foreign-call.o" -lgcc

rm -f "${scratch}/commands"
mkfifo "${scratch}/commands"

FOREIGN_CALL_SECONDS=2 "${host}" --serve "${scratch}/commands" > "${scratch}/foreign" 2>&1 &
server=$!

{
    echo "${scratch}/support.so"
    echo "${scratch}/foreign-call.so"
    echo "checkpoint 1"
    echo "${scratch}/count.so"
    echo "resume 1"
    echo "${scratch}/foreign-call.so"
} > "${scratch}/commands"

status=0
wait "${server}" || status=$?

expected=$(printf '\001cell-done 0\n0 EINTR 0 corrupt\n\001cell-done 0\n\001checkpoint-done 1 0\n\001cell-done 1\n\001resume-done 1 0\n0 EINTR 0 corrupt\n\001cell-done 0\n')

if [ "$(cat "${scratch}/foreign")" != "${expected}" ] || [ "${status}" -ne 0 ]; then
    echo "FAILED: the foreign call test in a served host exited ${status} and wrote:" >&2
    cat -v "${scratch}/foreign" >&2
    exit 1
fi

# Nothing of a served host may outlive it, however it ends, while a cell
# spins and a checkpoint is kept: the supervisor killed by a signal, or the
# driver reading its output gone.
for way in KILL TERM HUP reader; do
    commands="${scratch}/orphan-${way}"
    output="${scratch}/orphan-${way}.out"
    mkfifo "${commands}" "${output}.pipe"
    exec 5<>"${commands}"

    cat "${output}.pipe" > "${output}" &
    reader=$!
    "${host}" --serve "${commands}" > "${output}.pipe" 2> /dev/null &
    server=$!

    printf '%s\n' "${scratch}/cell.so" "checkpoint 1" "${scratch}/loop.so" >&5

    for _ in $(seq 1 100); do
        grep -q "checkpoint-done 1 0" "${output}" 2>/dev/null && break
        sleep 0.1
    done
    sleep 0.5

    if [ "${way}" = reader ]; then
        kill "${reader}"
    else
        kill -"${way}" "${server}"
    fi

    left=1
    for _ in $(seq 1 50); do
        left=$( (pgrep -f "[g]hul-host --serve ${commands}\$" || true) | wc -l)
        [ "${left}" -eq 0 ] && break
        sleep 0.1
    done

    { wait "${server}" || true; } 2>/dev/null
    kill "${reader}" 2>/dev/null || true
    wait "${reader}" 2>/dev/null || true
    exec 5>&-

    if [ "${left}" -ne 0 ]; then
        echo "FAILED: ${left} host processes outlived a supervisor ended by ${way}:" >&2
        pgrep -af "[g]hul-host --serve ${commands}\$" >&2 || true
        pkill -KILL -f "[g]hul-host --serve ${commands}\$" || true
        exit 1
    fi
done

echo "ok: a cell is loaded and run by the host"
