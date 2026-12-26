#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Compiles the glue and resolves every target in VRC.exe, read as data and never run,
# at three load addresses. check.sh PROGRAM NATIVE_DIR SRC_DIR [WORK_DIR]
set -euo pipefail
exe=$1 native=$2 src=$3 work=${4:-$(mktemp -d)}
here=$(cd "$(dirname "$0")/../native" && pwd)
gen=$src/../build/gen # the words of locale/
make -s -C "$src/.." build/gen/text/stamp
want=35fd844bc61104bc31741d395a15548b77d4c0d33c4af4728c8fe0d09d0fd70a
got=$(shasum -a 256 "$exe" | cut -d' ' -f1)
[ "$got" = "$want" ] || { echo "not the supported build: $got"; exit 3; }
grep -q "$want" "$here/product.c" || { echo "product.c names another build"; exit 1; }
for f in "$here"/*.c; do
    i686-w64-mingw32-gcc -std=c99 -O2 -g -Wall -Wextra -Werror -msse2 -mfpmath=sse -mstackrealign -D_WIN32_WINNT=0x0601 \
        -I"$src" -I"$gen" -I"$native" -DOA_USE_DLL -c "$f" -o "$work/$(basename "$f" .c).o"
done
{ echo '#include "client.h"'
  grep -E '^static const oan_step' "$here/targets.c"
  echo 'const oan_target vrc_targets[] = {'
  grep -E '^    \{"' "$here/targets.c" | sed -E 's/\(oan_fn\)[dr]_[a-z_]+/NULL/g; s/\(void \*\)&[a-z_]+/NULL/g'
  echo '};'; } > "$work/targets_host.c"
cc -std=c99 -O1 -fsanitize=address,undefined -I"$native" -I"$here" -I"$src" -I"$gen" -o "$work/check" "$work/targets_host.c" \
    "$(dirname "$0")/check_targets.c" "$native/scan.c" "$src/core/text.c" "$gen"/text/{langs,adapters}.c
# the engine's rules: every hook has a detour and a kind; a gate has a refusal, a pass a place for its original
! grep -E 'OAN_HOOK_(INLINE|POINTER)' "$here/targets.c" | grep -vE 'OAN_HOOK_[A-Z]+, \(oan_fn\)d_[a-z_]+, ((NULL|\(void \*\)&o_[a-z_]+), OAN_GATE, \(oan_fn\)r_[a-z_]+, |\(void \*\)&o_[a-z_]+, OAN_PASS, NULL, NULL)' || { echo "a hook without detour, kind, refusal or original"; exit 1; }
for base in 400000 1a30000 6f510000; do "$work/check" "$exe" "$base" > "$work/r-$base" || { grep FAIL "$work/r-$base"; exit 1; }; done
cmp <(sed '$d' "$work/r-400000") <(sed '$d' "$work/r-1a30000") && cmp <(sed '$d' "$work/r-400000") <(sed '$d' "$work/r-6f510000")
tail -1 "$work/r-400000"
