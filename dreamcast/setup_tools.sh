#!/bin/sh
# Builds everything the port needs from source: KallistiOS with its compiler, zlib, plog and HogMaker. The versions are those the
# port has been tested with. Takes about 3 GB of space while it works, and up to an hour or two.
#
# usage: setup_tools.sh <directory>
#
# Afterwards:
#   . <directory>/environ.sh
#   dreamcast/build.sh builds/dreamcast
#   ninja -C builds/dreamcast release
#
# On Debian and Ubuntu this needs: build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev libpng-dev
# curl git python3 cmake ninja-build, and genisoimage to make discs. Set JOBS to limit how many compilers run at once.
set -e
[ $# -eq 1 ] || { sed -n '2,13s/^# \{0,1\}//p' "$0"; exit 1; }
KOS_COMMIT=40dd3b48f9362deadc6651bd6ed296b790325c9b
PLOG_COMMIT=e21baecd4753f14da64ede979c5a19302618b752 # 1.1.10
ZLIB=zlib-1.3.1
ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23

src=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
dir=$(cd "$1" && pwd)
jobs=${JOBS:-$(nproc)}

fetch() { # <directory> <address> <commit>
  [ -d "$1/.git" ] || git init -q "$1"
  git -C "$1" fetch -q --depth 1 "$2" "$3"
  git -C "$1" checkout -q FETCH_HEAD
}

fetch "$dir/kos" https://github.com/KallistiOS/KallistiOS "$KOS_COMMIT"
fetch "$dir/plog" https://github.com/SergiusTheBest/plog "$PLOG_COMMIT"

# The compiler. What is only needed to build it gets deleted.
if [ ! -f "$dir/sh-elf/finished" ]; then
  make -C "$dir/kos/utils/kos-chain" build platform=dreamcast toolchain_profile=stable toolchain_path="$dir/sh-elf" makejobs="$jobs"
  git -C "$dir/kos" clean -fdxq utils/kos-chain
  touch "$dir/sh-elf/finished"
fi

sed -e "s|^export KOS_BASE=.*|export KOS_BASE=\"$dir/kos\"|" -e "s|^export KOS_CC_BASE=.*|export KOS_CC_BASE=\"$dir/sh-elf\"|" \
  "$dir/kos/doc/environ.sh.sample" > "$dir/environ.sh"
cat >> "$dir/environ.sh" << END

export HogMaker_DIR="$dir/hogmaker"
export PLOG_INCLUDE_DIR="$dir/plog/include"
export ZLIB_ROOT="$dir/$ZLIB"
END
. "$dir/environ.sh"
# Only these of KallistiOS's tools are used. A static libpng needs -lm.
for part in bin2c genromfs scramble; do
  make -C "$KOS_BASE/utils/$part"
done
make -C "$KOS_BASE/utils/makeip" LDFLAGS="-lpng -lz -lm"
make -C "$KOS_BASE/kernel" -j"$jobs"
make -C "$KOS_BASE/addons" -j"$jobs"

if [ ! -f "$dir/$ZLIB/libz.a" ]; then
  curl -fsSL -o "$dir/$ZLIB.tar.gz" "https://github.com/madler/zlib/releases/download/v1.3.1/$ZLIB.tar.gz"
  echo "$ZLIB_SHA256  $dir/$ZLIB.tar.gz" | sha256sum -c -
  tar -xzf "$dir/$ZLIB.tar.gz" -C "$dir"
  (cd "$dir/$ZLIB" && CC=kos-cc AR=kos-ar RANLIB=kos-ranlib CFLAGS=-O2 ./configure --static && make -j"$jobs" libz.a)
fi

# A tool of the game's own build, for this computer
mkdir -p "$dir/hogmaker"
"${HOST_CXX:-c++}" -std=c++17 -O2 -I"$src/lib" -o "$dir/hogmaker/HogMaker" "$src"/tools/HogMaker/*.cpp
cat > "$dir/hogmaker/HogMakerConfig.cmake" << 'END'
add_executable(HogMaker IMPORTED GLOBAL)
set_target_properties(HogMaker PROPERTIES IMPORTED_LOCATION "${CMAKE_CURRENT_LIST_DIR}/HogMaker")
END
echo "Done. Next: . $dir/environ.sh"
