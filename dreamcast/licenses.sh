#!/bin/sh
# Writes the credits, followed by the licenses of everything that is in the program, which have to come with it.
#
#   licenses.sh <output>
here=$(dirname "$0")
{
  cat "$here/CREDITS.txt"
  for file in "$here/../LICENSE" "$here"/licenses/*.txt; do
    name=$(basename "$file" .txt)
    [ "$name" != LICENSE ] || name="Descent 3 and this port"
    printf '\n\n%s\nLICENSE OF: %s\n%s\n\n' ------------------------------------------------------------------------ "$name" \
      ------------------------------------------------------------------------
    cat "$file"
  done
} > "$1"
