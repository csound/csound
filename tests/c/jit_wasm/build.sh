#!/usr/bin/env bash
# Build ../jit_test.cpp for WebAssembly, for run.mjs next to this.
#
#   build.sh BUILD_DIR GOOGLETEST_DIR LIBRARIES...
#
# BUILD_DIR has a browser build of Csound with USE_JIT, and GOOGLETEST_DIR the source of
# googletest (the directory with include and src). LIBRARIES are what that build links, such as
# -lsndfile and -lsamplerate. CXX is that build's compiler, as in the
# shell that this gives:
#
#   nix-shell platform/wasm-wasi/src/csound.nix --argstr moduleKind browser --arg useJit true
set -euo pipefail
build=$(cd "$1" && pwd)
gtest=$(cd "$2" && pwd)
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=$build/jit_wasm
shift 2
mkdir -p "$out"

flags=(-O2 -std=c++17 -fno-exceptions -fno-rtti "-I$gtest/include" -DGTEST_HAS_RTTI=0
  -DGTEST_HAS_EXCEPTIONS=0 -DGTEST_HAS_PTHREAD=0 -DGTEST_HAS_STREAM_REDIRECTION=0
  -DGTEST_NO_LLVM_SUPPORT=1) # the last is for LLVM's copy of googletest
csound=(-DUSE_JIT -DUSE_DOUBLE -DCSOUND_WASI_BROWSER "-I$build/include" "-I$build"
  "-I$root/include" "-I$root/H" "-I$root/Engine" "-I$root/tests/c" "-I$root")

if [ ! -f "$out/gtest.o" ]; then
  "$CXX" "${flags[@]}" "-I$gtest" -c "$gtest/src/gtest-all.cc" -o "$out/gtest.o"
fi
"$CXX" "${flags[@]}" -c "$here/main.cpp" -o "$out/main.o"
"$CXX" "${flags[@]}" "${csound[@]}" -c "$here/../jit_test.cpp" -o "$out/jit_test.o"
"$CXX" -O2 -mexec-model=reactor -Wl,--export=run_tests \
  "$build/Frontends/CMakeFiles/csound-bin.dir/__/platform/wasm-wasi/src/csound_wasm.c.obj" \
  "$out/jit_test.o" "$out/gtest.o" "$out/main.o" -o "$out/tests.wasm" \
  "$build/libcsound64.a" "$@"
echo "$out/tests.wasm"
