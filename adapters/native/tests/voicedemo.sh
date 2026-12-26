#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The voice window with made-up data (voicedemo.c), for Windows x86 and x64:
#   adapters/native/tests/voicedemo.sh [OUTDIR]
# makes OUTDIR/voicedemo-x86.exe and -x64.exe (build/adapters-native/voicedemo).
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
out=${1:-$root/build/adapters-native/voicedemo}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$root"
nat=adapters/native
codec=(src/core/slice.c src/core/text.c src/voice/codec.c src/v2/opus.c third_party/opus/celt/*.c third_party/opus/silk/*.c third_party/opus/silk/float/*.c
    third_party/opus/src/*.c)
for arch in x86 x64; do
    case $arch in
    x86) cc=i686-w64-mingw32-gcc flags='-msse2 -mfpmath=sse -mstackrealign' ;;
    x64) cc=x86_64-w64-mingw32-gcc flags='' ;;
    esac
    b=build/adapters-native/$arch
    objs=()
    for f in "${codec[@]}"; do objs+=("$b/${f%.c}.o"); done
    objs+=("$b"/gen/text/{langs,adapters}.o) # the words of locale/
    make -j4 BUILD="$b" CC=$cc CFLAGS="$flags" "${objs[@]}" >&2
    # shellcheck disable=SC2086 # flags are words
    $cc -std=c99 -O2 -g $flags -ffile-prefix-map="$root"=. -Wall -Wextra -Werror -D_WIN32_WINNT=0x0601 -Isrc -I"$b/gen" -I$nat -static \
        -o "$out/voicedemo-$arch.exe" $nat/tests/voicedemo.c $nat/voice*.c $nat/guard.c $nat/winutil.c "${objs[@]}" \
        -lgdi32 -luser32 -lcomdlg32 -lole32
    echo "$out/voicedemo-$arch.exe"
done
