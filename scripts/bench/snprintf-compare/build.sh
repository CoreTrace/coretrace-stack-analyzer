#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Builds the analyzer of /work/<variant> as the CI does on Linux (ci.yml), unit tests included.
#   build.sh <variant>
set -euo pipefail

variant=$1
cd "/work/${variant}"
start=$(date +%s)
cmake -S . -B build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_DIR=/usr/lib/llvm-20/lib/cmake/llvm \
    -DClang_DIR=/usr/lib/llvm-20/lib/cmake/clang \
    -DUSE_SHARED_LIB=OFF \
    -DBUILD_TESTS=OFF \
    -DBUILD_ANALYZER_UNIT_TESTS=ON \
    -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld
cmake --build build -j4
echo "built ${variant} in $(($(date +%s) - start)) s"
