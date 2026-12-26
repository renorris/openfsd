#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Compiles the glue and resolves every target in EuroScope.exe, read as data and never run.
# check.sh PROGRAM NATIVE_DIR SRC_DIR [WORK_DIR]
set -euo pipefail
exe=$1 native=$2 src=$3 work=${4:-$(mktemp -d)}
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$work"
got=$(shasum -a 256 "$exe" | cut -d' ' -f1)
grep -q "$got" "$here/native/product.c" || { echo "not a supported build: $got"; exit 3; }
for f in "$here"/native/*.c; do
    i686-w64-mingw32-gcc -std=c99 -O2 -g -Wall -Wextra -Werror -msse2 -mfpmath=sse -mstackrealign -D_WIN32_WINNT=0x0601 \
        -I"$src" -I"$native" -DOA_USE_DLL -c "$f" -o "$work/$(basename "$f" .c).o"
done
# the table on this computer: what it points to is not called, so anything will do
cc=${CC:-cc}
"$cc" -std=gnu99 -w -I"$native" -I"$src" -I"$here/native" -c "$here/native/targets.c" -o "$work/table.o"
nm -u "$work/table.o" | awk '{print $NF}' | sort -u | sed -E 's/^(.*)$/.globl \1\n.balign 16\n\1: .byte 0/' > "$work/rest.s"
"$cc" -c "$work/rest.s" -o "$work/rest.o"
"$cc" -std=gnu99 -O1 -g -I"$native" -I"$src" -o "$work/check" "$here/tools/check.c" "$native/scan.c" "$work/table.o" "$work/rest.o"
"$work/check" "$exe" > "$work/found" || { grep FAIL "$work/found"; exit 1; }
tail -n 1 "$work/found"
