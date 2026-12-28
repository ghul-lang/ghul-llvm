#!/bin/bash
# Builds what every executable is linked against apart from libghul
# itself: musl's start files and static C library, LLVM's
# compiler-rt builtins for the helper routines code generation can call
# (128-bit division, for instance), the Boehm garbage collector, built
# with marker threads against musl, LLVM's libunwind, which exceptions are
# thrown through, libtommath, which large bigints are computed with, and
# libbacktrace, which names the frames of a crash report. This is what ships
# in the release archive's lib/<triple> directory beside libghul.a.
#
# Does nothing when the sysroot is already there.

set -euo pipefail

. "$(dirname "$0")/common.sh"

if [ -f "${sysroot}/.complete" ]; then
    echo "sysroot already built in ${sysroot}"
    exit 0
fi

llvm_release

# musl's own build, with the system C compiler: no shared library, since
# every executable is linked statically. It stays installed, because
# musl-gcc and the headers are what the collector and libghul are
# compiled with.
if [ ! -f "${musl_prefix}/.complete" ]; then
    archive="$(fetch "${MUSL_URL}" "${MUSL_SHA256}")"
    build="${work}/musl-${MUSL_VERSION}"

    rm -rf "${build}" "${musl_prefix}"
    mkdir -p "${work}"
    tar -xzf "${archive}" -C "${work}"

    (
        cd "${build}"
        ./configure --prefix="${musl_prefix}" --disable-shared >/dev/null
        make -j "${jobs}" >/dev/null
        make install >/dev/null
    )

    cp "${build}/COPYRIGHT" "${musl_prefix}/COPYRIGHT"
    rm -rf "${build}"
    touch "${musl_prefix}/.complete"
fi

# The collector, built for threads and with marker threads
# (libgc-parallel.a), which every program links: it was no slower than the
# single-threaded build on any program measured, and faster on large heaps.
# Without the Java and C++ support the library also offers.
#
# build/patches/bdwgc-foreign-state.patch lets a thread in a foreign call go
# on running through a collection, rather than be stopped by a signal that
# would interrupt a system call it is making. build/patches/bdwgc-large-blocks.patch
# stops an allocation from growing the heap for ever.
#
# The collector's headers define HAVE_CLOCK_GETTIME for glibc but not for musl.
# Without it, a collection that stops other threads sleeps for 3 ms at a time
# until they have stopped, rather than waking as they do.
archive="$(fetch "${BDWGC_URL}" "${BDWGC_SHA256}")"
build="${work}/gc-${BDWGC_VERSION}"
staging="${work}/gc-${BDWGC_VERSION}-install"

rm -rf "${build}" "${staging}" "${sysroot}"
mkdir -p "${sysroot}"

# build_collector <prefix> <configure options...>
build_collector() {
    local prefix="$1"
    shift

    rm -rf "${build}"
    tar -xzf "${archive}" -C "${work}"

    (
        cd "${build}"
        patch -p1 --quiet <"${root}/build/patches/bdwgc-foreign-state.patch"
        patch -p1 --quiet <"${root}/build/patches/bdwgc-large-blocks.patch"
        CC="${musl_prefix}/bin/musl-gcc" CFLAGS="-O2 -fno-pie -DHAVE_CLOCK_GETTIME" LDFLAGS="-static -no-pie" ./configure \
            --prefix="${prefix}" \
            --disable-shared \
            --enable-static \
            --disable-gcj-support \
            --disable-java-finalization \
            --disable-docs \
            --with-libatomic-ops=none \
            "$@" \
            >/dev/null
        make -j "${jobs}" >/dev/null
        make install >/dev/null
    )
}

build_collector "${staging}" --enable-threads=posix --enable-parallel-mark --enable-thread-local-alloc

# libunwind, compiled directly rather than through LLVM's runtimes build:
# its sources need only C headers, which musl supplies, and the build
# defines nothing beyond what is spelt out here. Thread-safe: its FDE cache
# is guarded by a pthread rwlock, which static musl supplies.
source_archive="$(fetch "${LLVM_SOURCE_URL}" "${LLVM_SOURCE_SHA256}")"
unwind_build="${work}/libunwind-${LLVM_VERSION}"
unwind_source="${unwind_build}/llvm-project-${LLVM_VERSION}.src/libunwind"

rm -rf "${unwind_build}"
mkdir -p "${unwind_build}"
tar -xJf "${source_archive}" -C "${unwind_build}" "llvm-project-${LLVM_VERSION}.src/libunwind"

unwind_flags=(
    -nostdinc
    -isystem "${musl_prefix}/include"
    -isystem "$(gcc -print-file-name=include)"
    -I "${unwind_source}/include"
    -O2
    -fno-pie
    -funwind-tables
    -D_LIBUNWIND_IS_NATIVE_ONLY
    -D_GNU_SOURCE
)

unwind_objects=()

for source in libunwind.cpp UnwindLevel1.c UnwindLevel1-gcc-ext.c UnwindRegistersRestore.S UnwindRegistersSave.S; do
    object="${unwind_build}/${source}.o"

    case "${source}" in
    *.cpp) g++ "${unwind_flags[@]}" -nostdinc++ -std=c++17 -fno-exceptions -fno-rtti -c "${unwind_source}/src/${source}" -o "${object}" ;;
    *.c) gcc "${unwind_flags[@]}" -std=c99 -c "${unwind_source}/src/${source}" -o "${object}" ;;
    *.S) gcc "${unwind_flags[@]}" -c "${unwind_source}/src/${source}" -o "${object}" ;;
    esac

    unwind_objects+=("${object}")
done

mkdir -p "${sysroot}/include"

ar rcsD "${sysroot}/libunwind.a" "${unwind_objects[@]}"

# libtommath, compiled directly. Its allocator is libghul's, which takes the
# digits from the collector: a bigint's digits are then freed with it, and
# libghul needs no finaliser.
tommath_archive="$(fetch "${LIBTOMMATH_URL}" "${LIBTOMMATH_SHA256}")"
tommath_build="${work}/libtommath-${LIBTOMMATH_VERSION}"

rm -rf "${tommath_build}"
mkdir -p "${tommath_build}"
tar -xJf "${tommath_archive}" -C "${tommath_build}" --strip-components=1

tommath_objects=()

for source in "${tommath_build}"/bn_*.c; do
    object="${source%.c}.o"
    "${musl_prefix}/bin/musl-gcc" -O2 -fno-pie -funwind-tables -ffunction-sections -fdata-sections \
        -DMP_MALLOC='$libghul_mp_malloc' \
        -DMP_REALLOC='$libghul_mp_realloc' \
        -DMP_CALLOC='$libghul_mp_calloc' \
        -DMP_FREE='$libghul_mp_free' \
        -I "${tommath_build}" -c "${source}" -o "${object}"
    tommath_objects+=("${object}")
done

ar rcsD "${sysroot}/libtommath.a" "${tommath_objects[@]}"

# libbacktrace, which libghul's crash reports name frames with. Built
# against musl through its own configure, which then finds no compression
# library to read compressed debug sections with: none is wanted. It reads
# the executable it is in, so it is never linked into a program that does
# not report a crash's backtrace, and it allocates with mmap, which a signal
# handler may do.
backtrace_archive="$(fetch "${LIBBACKTRACE_URL}" "${LIBBACKTRACE_SHA256}")"
backtrace_build="${work}/libbacktrace-${LIBBACKTRACE_COMMIT}"
backtrace_staging="${work}/libbacktrace-install"

rm -rf "${backtrace_build}" "${backtrace_staging}"
mkdir -p "${backtrace_build}"
tar -xzf "${backtrace_archive}" -C "${backtrace_build}" --strip-components=1

(
    cd "${backtrace_build}"
    CC="${musl_prefix}/bin/musl-gcc" CFLAGS="-O2 -fno-pie -funwind-tables -ffunction-sections -fdata-sections" \
        LDFLAGS="-static -no-pie" \
        ./configure --prefix="${backtrace_staging}" --disable-shared --enable-static --with-pic=no \
        >/dev/null
    make -j "${jobs}" libbacktrace.la >/dev/null
    mkdir -p "${backtrace_staging}"
    cp .libs/libbacktrace.a "${backtrace_staging}/"
    cp backtrace.h "${backtrace_staging}/"
    cp LICENSE "${backtrace_staging}/"
)

cp "${backtrace_staging}/libbacktrace.a" "${sysroot}/libbacktrace.a"
cp "${backtrace_staging}/backtrace.h" "${sysroot}/include/"
cp "${backtrace_staging}/LICENSE" "${sysroot}/libbacktrace-LICENSE"
rm -rf "${backtrace_build}" "${backtrace_staging}"
cp "${unwind_source}/include/unwind.h" "${unwind_source}/include/libunwind.h" "${unwind_source}/include/__libunwind_config.h" "${sysroot}/include/"
cp "${unwind_source}/include/"unwind_*.h "${sysroot}/include/"
cp "${tommath_build}/tommath.h" "${sysroot}/include/"
cp "${tommath_build}/LICENSE" "${sysroot}/libtommath-LICENSE"
rm -rf "${unwind_build}" "${tommath_build}"

for file in crt1.o crti.o crtn.o libc.a; do
    cp "${musl_prefix}/lib/${file}" "${sysroot}/${file}"
done

cp "${llvm_prefix}/${LLVM_BUILTINS}" "${sysroot}/libclang_rt.builtins.a"
cp "${staging}/lib/libgc.a" "${sysroot}/libgc-parallel.a"
cp -r "${staging}/include/." "${sysroot}/include/"
cp "${musl_prefix}/COPYRIGHT" "${sysroot}/musl-COPYRIGHT"
cp "${build}/README.QUICK" "${sysroot}/bdwgc-README.QUICK"

rm -rf "${build}" "${staging}"
touch "${sysroot}/.complete"
