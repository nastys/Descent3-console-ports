#!/bin/sh
# Makes disc images from the build output and the game data of a retail copy.
#
#   make_disc.sh <build directory> <output directory> [game data directory]
#
#   <output>/gdi/descent3.gdi   for emulators and optical drive replacements
#   <output>/cdr/descent3.cdi   to write a self-booting CD-R (see README.md)
#
# Needs Python, genisoimage (or mkisofs), a C++ compiler for this computer, and KallistiOS's makeip and scramble tools.
set -e
: "${KOS_BASE:?source the KallistiOS environ.sh first}"
[ $# -ge 2 ] || { sed -n '2,9s/^# \{0,1\}//p' "$0"; exit 1; }
build=$1 out=$2 data=$3
makeip=$KOS_BASE/utils/makeip/makeip scramble=$KOS_BASE/utils/scramble/scramble
iso=$(command -v genisoimage || command -v mkisofs) || { echo "genisoimage not found" >&2; exit 1; }
for tool in "$makeip" "$scramble"; do
  [ -x "$tool" ] || { echo "$tool is missing: run make in $(dirname "$tool")" >&2; exit 1; }
done
[ -f "$build/disc/descent3.bin" ] || { echo "$build/disc/descent3.bin is missing: build the disc target" >&2; exit 1; }

mkdir -p "$out/gdi" "$out/cdr" "$out/boot"
# The picture below the license screen: "Not licensed by SEGA, powered by KallistiOS". It comes with KallistiOS for this use.
"$makeip" -f -g "DESCENT 3" -c "HOMEBREW" -l "${LOGO:-$KOS_BASE/utils/makeip/rsrc/iplogos/kos.mr}" "$out/boot/IP.BIN" > /dev/null

sh "$(dirname "$0")/licenses.sh" "$out/boot/CREDITS.TXT"

# Headers of everything in the HOG files, so the game doesn't have to look for them all over the disc
mkdir -p "$out/boot/index"
for hog in "$build"/disc/*.hog ${data:+"$data"/*.hog}; do
  [ ! -f "$hog" ] || python3 "$(dirname "$0")/hog_index.py" "$hog" "$out/boot/index/$(basename "$hog").idx"
done

# Compressed versions of the textures, which look nearly the same in a fraction of the video memory. As this takes a while, they
# are kept in a directory from one time to the next.
src=$(dirname "$0")
cache=${VQ_CACHE:-$out/vq}
cxx=${HOST_CXX:-$(command -v c++ || command -v g++ || command -v clang++ || true)}
if command -v "$cxx" > /dev/null; then
  mkdir -p "$cache"
  if [ -z "$(find "$cache/vq_tool" -newer "$src/vq_tool.cpp" -newer "$src/vq_encode.cpp" -newer "$src/vq.h" 2> /dev/null)" ]; then
    rm -f "$cache"/*.vq
    "$cxx" -std=c++17 -O2 -pthread -o "$cache/vq_tool" "$src/vq_tool.cpp" "$src/vq_encode.cpp"
  fi
  for hog in ${data:+"$data"/*.hog "$data"/*.mn3 "$data"/missions/*.mn3}; do
    [ -f "$hog" ] || continue
    name=$(basename "$hog").vq
    made=$cache/$(wc -c < "$hog")-$name # the demo has files with the same names
    [ "$made" -nt "$hog" ] || "$cache/vq_tool" "$hog" "$made"
    case $hog in
      */missions/*) mkdir -p "$out/boot/index/missions" && cp -p "$made" "$out/boot/index/missions/$name" ;;
      *) cp -p "$made" "$out/boot/index/$name" ;;
    esac
  done
else
  echo "warning: no C++ compiler for this computer (set HOST_CXX), so the textures will not be compressed" >&2
fi

# image <start sector> <1ST_READ.BIN> <output file> <game data directory> [file to put first]
image() {
  start=$1 file=$3 data=$4 first=$5
  set -- 1ST_READ.BIN="$2" CREDITS.TXT="$out/boot/CREDITS.TXT" "$build/disc" "$out/boot/index" ${5:+"$5"}
  [ -z "$data" ] || set -- "$@" "$data"
  # Movies go last, so that they are what lies past the end of an oversized disc, and not something the game can't do without
  for movie in ${data:+"$data"/movies/*}; do
    [ ! -f "$movie" ] || case $movie in
      */dolby1.mv8 | */intro.mve) echo "$movie -1" ;;
      */level1.mve) echo "$movie -2" ;;
      *) echo "$movie -3" ;;
    esac
  done > "$out/boot/sort"
  [ -z "$first" ] || echo "$first 1000" >> "$out/boot/sort"
  "$iso" -quiet -f -V DESCENT3 -G "$out/boot/IP.BIN" -C "0,$start" -R -J -l -m descent3.bin -graft-points -sort "$out/boot/sort" \
    -o "$file" "$@"
}

# The console unscrambles the program when it starts from a CD-R, but not from a GD-ROM
cp "$build/disc/descent3.bin" "$out/boot/1ST_READ.gdi"
"$scramble" "$build/disc/descent3.bin" "$out/boot/1ST_READ.cdr"
original=$data
image 45000 "$out/boot/1ST_READ.gdi" "$out/gdi/track03.iso" "$original"
# The last track of a GD-ROM has room for this many sectors
if [ "$(stat -c %s "$out/gdi/track03.iso")" -gt $((504150 * 2048)) ]; then
  if [ -z "$OVERSIZE" ]; then
    echo "too much data for a GD-ROM: leave out movies, put Mercenary (extra.hog, merc.mn3) on a disc of its own, or set" >&2
    echo "OVERSIZE=1 to make a larger image. Those only work if the drive replacement reads past the end of a real disc." >&2
    exit 1
  fi
  echo "warning: this is larger than a GD-ROM" >&2
fi

# A CD-R of 80 minutes has 359845 sectors, of which the first session takes 11702
rm -f "$out/cdr/descent3.cdi"
size=$(($(stat -c %s "$out/gdi/track03.iso") / 2048))
room=$((359845 - 11702 - 2))
small=$original
# If only the movies are too much, make them smaller
movies=0
for movie in ${original:+"$original"/movies/*}; do
  [ ! -f "$movie" ] || movies=$((movies + ($(stat -c %s "$movie") + 2047) / 2048))
done
if [ "$size" -gt "$room" ] && [ $((room - size + movies)) -gt $((movies * 3 / 10)) ] && command -v "$cxx" > /dev/null; then
  bytes=$(((room - size + movies) * 2048))
  if [ -z "$(find "$cache/movie_tool" -newer "$src/movie_tool.cpp" 2> /dev/null)" ]; then
    rm -rf "$cache"/movies-*
    "$cxx" -std=c++17 -O3 -ffp-contract=off -pthread -o "$cache/movie_tool" "$src/movie_tool.cpp"
  fi
  # This takes some minutes, so these are kept too
  made=$cache/movies-$bytes
  if [ ! -d "$made" ] || [ -n "$(find -L "$original/movies" -type f -newer "$made" 2> /dev/null)" ]; then
    rm -rf "$made" "$made.part"
    mkdir "$made.part"
    if "$cache/movie_tool" "$bytes" "$made.part" "$original"/movies/*; then mv "$made.part" "$made"; else rm -r "$made.part"; fi
  fi
  if [ -d "$made" ]; then
    small=$out/boot/data
    mkdir "$small"
    for f in "$(cd "$original" && pwd)"/*; do
      [ "${f##*/}" = movies ] || ln -s "$f" "$small/"
    done
    ln -s "$(cd "$made" && pwd)" "$small/movies"
    size=$room
  fi
fi
if [ "$size" -gt "$room" ]; then
  echo "$(((size - 348141) / 512 + 1)) MB too much for a CD-R, so there is no image for one: see README.md for what to leave out" >&2
elif ! command -v "$cxx" > /dev/null; then
  echo "no image for a CD-R without a C++ compiler for this computer (set HOST_CXX)" >&2
else
  # The outer part of a disc is read more than twice as fast as the inner one, so if there is room, zeros go first. They end
  # at 74 minutes as the outermost part is the first one that worn drives can't read.
  room=$((333000 - 11702 - size))
  pad=
  if [ "$room" -gt 512 ] && [ -z "$CDR_NO_PADDING" ]; then
    pad=$out/boot/zeros.bin
    truncate -s $((room * 2048)) "$pad"
  fi
  image 11702 "$out/boot/1ST_READ.cdr" "$out/boot/cdr.iso" "$small" "$pad"
  "$cxx" -std=c++17 -O2 -o "$out/boot/cdi_tool" "$src/cdi_tool.cpp"
  "$out/boot/cdi_tool" "$out/boot/cdr.iso" "$out/cdr/descent3.cdi"
fi

# A GD-ROM starts with a small data track and an audio track, which nothing here reads
dd if=/dev/zero of="$out/gdi/track01.iso" bs=2048 count=600 2> /dev/null
dd if=/dev/zero of="$out/gdi/track02.raw" bs=2352 count=600 2> /dev/null
printf '3\n1 0 4 2048 track01.iso 0\n2 750 0 2352 track02.raw 0\n3 45000 4 2048 track03.iso 0\n' > "$out/gdi/descent3.gdi"
rm -r "$out/boot"
ls -l "$out/gdi" "$out/cdr"
