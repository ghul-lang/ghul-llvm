#!/bin/bash
# Counts the places in a module where a collector that scans the stack could
# miss an object: optimized code holds only an address outside the object
# across a call (README.md, "Scanning the stack"). Run it on a large program
# after a change of LLVM's version, and read each place it lists.
#
#   build/scan-gap.sh <module> [list]
#
# The module is LLVM IR or bitcode that ghul-llvm has optimized, from
# `ghul-llvm -O2 --emit=bc`. It is counted as generated for x86-64 and for
# ARM64. With `list`, each place is printed as well.

set -euo pipefail

. "$(dirname "$0")/common.sh"

if [ $# -lt 1 ]; then
    echo "usage: build/scan-gap.sh <module> [list]" >&2
    exit 2
fi

module="$1"
list="${2:-}"

llvm_release

# llc and opt come from the same release, which the build doesn't unpack.
tools="${cache}/${LLVM_RELEASE}-tools"

if [ ! -x "${tools}/bin/llc" ] || [ ! -x "${tools}/bin/opt" ]; then
    archive="$(fetch "${LLVM_URL}" "${LLVM_SHA256}")"

    rm -rf "${tools}"
    mkdir -p "${tools}"

    zstd --long=31 -dc "${archive}" | tar -x -C "${tools}" --strip-components=1 \
        "${LLVM_RELEASE}/bin/llc" "${LLVM_RELEASE}/bin/opt"
fi

build="${work}/scan-gap"
mkdir -p "${build}"

if [ ! -x "${build}/scan-gap" ] || [ "${root}/tools/scan-gap.cpp" -nt "${build}/scan-gap" ]; then
    c++ -std=c++17 -O1 -fno-rtti -I"${llvm_prefix}/include" "${root}/tools/scan-gap.cpp" -o "${build}/scan-gap" \
        -Wl,--start-group \
        "${llvm_prefix}"/lib/libLLVM{IRReader,AsmParser,BitReader,Core,Support,Demangle,Remarks,BitstreamReader,BinaryFormat,TargetParser}.a \
        -Wl,--end-group -lpthread -ldl -lz
fi

# Without its processor and triple the module can be generated for either.
"${tools}/bin/opt" -S "${module}" -o - |
    sed -E -e 's/"target-(cpu|features)"="[^"]*"//g' -e 's/^target (triple|datalayout).*//' >"${build}/any.ll"

for arch in x86_64 aarch64; do
    "${tools}/bin/llc" -O2 -mtriple="${arch}-unknown-linux-musl" -mcpu=generic -stop-after=loop-reduce \
        "${build}/any.ll" -o - | sed -n '/^--- |/,/^\.\.\./p' | sed '1d;$d' >"${build}/${arch}.ll"

    echo "${arch}:"
    "${build}/scan-gap" "${build}/${arch}.ll" ${list:+list}
    rm -f "${build}/${arch}.ll"
done

rm -f "${build}/any.ll"
