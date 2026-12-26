#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# win64-vectors.sh OBJDUMP FILE...: fails if a Windows x64 program or DLL has a 32 or 64 byte move that needs aligned
# memory. GCC keeps the stack aligned to 16 bytes there, and still puts AVX registers on it with such moves
# (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=54412): the program ends with an access violation, or not,
# depending on where its stack lies. WIN64_ASM in the Makefile has the assembler write the other kind instead.
set -eu
dump=$1
shift
out=$(mktemp)
trap 'rm -f "$out"' EXIT
bad=0
for f in "$@"; do
    "$dump" -d "$f" >"$out" # not in the pipe below: its failure must count
    n=$(awk '/^[0-9a-f]+ <.*>:$/ { fn = $2 }
        /vmov(aps|apd|dqa|dqa32|dqa64)[ \t]/ && /%[yz]mm/ && /\(/ { print fn, $0 >"/dev/stderr"; n++ }
        END { print n + 0 }' "$out")
    if [ "$n" -ne 0 ]; then
        echo "$f: $n wide moves need aligned memory, which GCC does not provide on Windows x64 (tools/win64-vectors.sh)" >&2
        bad=1
    fi
done
exit $bad
