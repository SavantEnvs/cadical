#!/usr/bin/env bash
#
# mayhem/build.sh — build CaDiCaL's fuzz targets and its functional-test solver.
#
# CaDiCaL's own './configure' writes 'build/makefile' (and a root 'makefile' proxy), both
# gitignored upstream. The two builds share 'build/' and run in sequence:
#   1) the oracle build (upstream's default Release flags) -> build/oracle/cadical, used by test.sh
#   2) the fuzz build (ASan+UBSan halting, SanCov, assertions on via '-c', DWARF 3) ->
#      build/libcadical.a, then mobical and the libFuzzer harnesses in mayhem/.
# Reconfiguring regenerates build/makefile, which every object depends on, so step 2 always
# recompiles everything; re-running the script is safe (idempotent, no network).
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${STANDALONE_FUZZ_MAIN:?STANDALONE_FUZZ_MAIN must point at the run-once driver (set by the base image)}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"

# 1) Oracle build: upstream's normal Release configuration (plus optional coverage flags).
if [ -n "$COVERAGE_FLAGS" ]; then
  CXX="$CXX" CC="$CC" CXXFLAGS="-O3 -DNDEBUG $COVERAGE_FLAGS" ./configure
else
  env -u CXXFLAGS -u CFLAGS CXX="$CXX" CC="$CC" ./configure
fi
make -C build -j"$MAYHEM_JOBS" cadical
mkdir -p build/oracle
cp build/cadical build/oracle/cadical

# 2) Fuzz build: the library itself is instrumented (sanitizers + SanCov) with assertions on.
# UBSan 'nonnull-attribute' is relaxed (only that check): Format::enlarge (src/format.cpp)
# memcpy()s from a NULL buffer with count 0 the first time any error message is formatted,
# so every malformed input would stop on the same benign report. ASan and the rest of UBSan
# stay on and halting.
RELAX_FLAGS=""
case "$SANITIZER_FLAGS" in *undefined*) RELAX_FLAGS="-fno-sanitize=nonnull-attribute" ;; esac
FUZZ_CXXFLAGS="$SANITIZER_FLAGS $RELAX_FLAGS -fsanitize=fuzzer-no-link $DEBUG_FLAGS"
CXX="$CXX" CC="$CC" CXXFLAGS="$FUZZ_CXXFLAGS" CFLAGS="$FUZZ_CXXFLAGS" ./configure -c
make -C build -j"$MAYHEM_JOBS" libcadical.a

HFLAGS="$SANITIZER_FLAGS $RELAX_FLAGS $DEBUG_FLAGS -O1 -std=c++11 -Isrc"
$CXX $SANITIZER_FLAGS $DEBUG_FLAGS -c mayhem/lsan_off.cc -o build/lsan_off.o

# The model-based tester replays API traces (file-input target 'mobical'). Its entry point is
# mayhem/mobical_driver.cc, which checks each CaDiCaL API call mobical makes against that call's
# documented contract (the REQUIRE conditions of src/solver.cpp, read from the solver's own state)
# and rejects the trace with exit 1 before a call that would break it, then calls mobical's own
# main: src/mobical.cpp is compiled again, with the makefile's flags, as build/mobical_lib.o with
# 'main' renamed to 'mobical_main' (no upstream edit). The driver reads solver internals, so it is
# compiled with the same flags as the library. Each Solver member it guards is routed to its
# wrapper with '-Wl,--wrap=<symbol>'; the list is the driver's own '__wrap_' definitions.
# Linked with the LeakSanitizer-off hook like every other target.
MOBICAL_CXXFLAGS="$(sed -n 's/^CXXFLAGS=//p' build/makefile)"
$CXX $MOBICAL_CXXFLAGS -Ibuild -Isrc -Dmain=mobical_main -c src/mobical.cpp -o build/mobical_lib.o
$CXX $MOBICAL_CXXFLAGS -Wno-return-type-c-linkage -Ibuild -Isrc -c mayhem/mobical_driver.cc \
  -o build/mobical_driver.o
WRAP_FLAGS=""
MOBICAL_UNDEF=" $(nm -u build/mobical_lib.o | awk '{print $NF}' | tr '\n' ' ') "
for sym in $(nm build/mobical_driver.o | sed -n 's/^[0-9a-f]* T __wrap_//p'); do
  [[ "$MOBICAL_UNDEF" == *" $sym "* ]] \
    || { echo "mobical_driver.cc wraps $sym, which mobical does not call" >&2; exit 1; }
  WRAP_FLAGS="$WRAP_FLAGS -Wl,--wrap=$sym"
done
[ -n "$WRAP_FLAGS" ] || { echo "no API wrappers found in build/mobical_driver.o" >&2; exit 1; }
$CXX $FUZZ_CXXFLAGS $WRAP_FLAGS -o /mayhem/mobical build/mobical_driver.o build/mobical_lib.o \
  build/lsan_off.o build/libcadical.a
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c -x c "$STANDALONE_FUZZ_MAIN" -o build/standalone_main.o

build_harness() { # <name> <source> [extra flags]
  local name="$1" src="$2"; shift 2
  $CXX $HFLAGS "$@" $LIB_FUZZING_ENGINE "$src" build/lsan_off.o build/libcadical.a -o "/mayhem/$name"
  $CXX $HFLAGS "$@" "$src" build/standalone_main.o build/lsan_off.o build/libcadical.a \
    -o "/mayhem/$name-standalone"
}
build_harness cadical_dimacs mayhem/fuzz_dimacs.cc
build_harness cadical_lrat   mayhem/fuzz_dimacs.cc -DCADICAL_FUZZ_LRAT
build_harness cadical_api    mayhem/fuzz_api.cc

ls -l /mayhem/cadical_dimacs /mayhem/cadical_lrat /mayhem/cadical_api /mayhem/mobical build/oracle/cadical
