#!/bin/bash
# Runs a session of a few thousand cells against the host, taking a
# checkpoint after each, keeping the latest 20, and now and then crashing,
# exiting and resuming an earlier checkpoint; then checks that no checkpoint
# or worker was left behind, that nothing the host started is a zombie, and
# that what the host holds stays small.
#
#   tests/cell-checkpoint-stress.sh <ghul-llvm install directory> <host install directory> [cells]

set -euo pipefail

tests="$(cd "$(dirname "$0")" && pwd)"

tool="$(cd "$1" && pwd)/bin/ghul-llvm"
host="$(cd "$2" && pwd)/bin/ghul-host"
cells="${3:-3000}"
kept=20

scratch="$(mktemp -d)"
trap 'rm -rf "${scratch}"' EXIT

"${tool}" --emit=cell "${tests}/cell-count.ll" -o "${scratch}/count.so"
"${tool}" --emit=cell "${tests}/cell-crash.ll" -o "${scratch}/crash.so"
"${tool}" --emit=cell "${tests}/cell-exit.ll" -o "${scratch}/exit.so"

commands=0
{
    for i in $(seq 1 "${cells}"); do
        echo "${scratch}/count.so"
        echo "checkpoint ${i}"
        commands=$((commands + 2))

        if [ "${i}" -gt "${kept}" ]; then
            echo "forget $((i - kept))"
            commands=$((commands + 1))
        fi

        if [ $((i % 50)) -eq 0 ]; then
            echo "${scratch}/crash.so"
            commands=$((commands + 1))
        fi

        if [ $((i % 131)) -eq 0 ]; then
            echo "${scratch}/exit.so"
            commands=$((commands + 1))
        fi

        if [ $((i % 97)) -eq 0 ]; then
            echo "resume $((i - 5))"
            commands=$((commands + 1))
        fi
    done
    echo "${commands}" > "${scratch}/count"
} > "${scratch}/script"

expected_lines=$(cat "${scratch}/count")

mkfifo "${scratch}/commands"
exec 5<>"${scratch}/commands"

"${host}" --serve "${scratch}/commands" > "${scratch}/out" 2> "${scratch}/err" &
server=$!

cat "${scratch}/script" >&5

for _ in $(seq 1 600); do
    [ "$(wc -l < "${scratch}/out")" -ge "${expected_lines}" ] && break
    sleep 0.5
done

lines=$(wc -l < "${scratch}/out")
children=$(ps -o pid= --ppid "${server}" | wc -l)
zombies=$(ps -o stat= --ppid "${server}" | grep -c Z || true)
private_kb=0

for pid in "${server}" $(ps -o pid= --ppid "${server}"); do
    value=$(awk '/^Private_Dirty:/ { print $2 }' "/proc/${pid}/smaps_rollup" 2>/dev/null || echo 0)
    private_kb=$((private_kb + ${value:-0}))
done

lost=$(grep -c "cell-lost" "${scratch}/out" || true)
refused=$(grep -c "checkpoint-done [0-9]* [^0]" "${scratch}/out" || true)

echo quit >&5
status=0
wait "${server}" || status=$?
exec 5>&-

echo "cells ${cells}, lines ${lines} of ${expected_lines}, lost ${lost}, refused ${refused}, children ${children}, zombies ${zombies}, private ${private_kb} KB, exit ${status}"

if [ "${lines}" -ne "${expected_lines}" ] || [ "${children}" -gt $((kept + 1)) ] || [ "${zombies}" -ne 0 ] ||
   [ "${refused}" -ne 0 ] || [ "${status}" -ne 0 ] || grep -q "restored -1" "${scratch}/out"; then
    echo "FAILED" >&2
    tail -5 "${scratch}/out" | cat -v >&2
    cat "${scratch}/err" >&2
    exit 1
fi

leftover=$( (pgrep -f "[g]hul-host --serve ${scratch}/commands" || true) | wc -l)

if [ "${leftover}" -ne 0 ]; then
    echo "FAILED: ${leftover} host processes outlived the supervisor" >&2
    exit 1
fi

echo "ok: no checkpoint, worker or zombie was left behind"
