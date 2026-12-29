#!/bin/sh
# Configures the Dreamcast build. Needs the KallistiOS environment (environ.sh), a host build of HogMaker
# (HogMaker_DIR), and plog and zlib for the target (PLOG_INCLUDE_DIR, ZLIB_ROOT).
set -e
: "${KOS_BASE:?source the KallistiOS environ.sh first}"
src=$(cd "$(dirname "$0")/.." && pwd)
cmake -G Ninja -S "$src" -B "${1:-$src/builds/dreamcast}" \
  -DCMAKE_TOOLCHAIN_FILE="$KOS_CMAKE_TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release \
  -DHogMaker_DIR="$HogMaker_DIR" -DPLOG_INCLUDE_DIR="$PLOG_INCLUDE_DIR" \
  -DZLIB_INCLUDE_DIR="$ZLIB_ROOT" -DZLIB_LIBRARY="$ZLIB_ROOT/libz.a" -DBUILD_TESTING=OFF
