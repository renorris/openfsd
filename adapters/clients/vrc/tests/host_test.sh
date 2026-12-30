#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# host_test.sh NATIVE_DIR SRC_DIR GEN_DIR: glue.c, radio.c and profile.c on this computer, under ASan and UBSan.
# GEN_DIR: where the words of locale/ are (make build/gen/text/stamp).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); w=$(mktemp -d); trap 'rm -rf "$w"' EXIT; mkdir "$w/Zoë"
cc=${CC:-cc} but=alignment
! echo 'int x;' | "$cc" -fno-sanitize=function -fsyntax-only -x c - 2>/dev/null || but+=,function # clang has that one
"$cc" -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize=$but -Wall -Wno-unused-function -DVRC_HOST_TEST \
    -I"$here/host" -I"$here/../native" -I"$1" -I"$2" -I"$3" -o "$w/t" "$here/host_test.c" "$here/../native/glue.c" "$here/../native/profile.c" \
    "$here/../native/radio.c" "$1/voicelist.c" "$2/core/thread.c" "$2/core/slice.c" "$2/core/text.c" "$3"/text/{langs,vrc}.c
VRC_TEST_STATE=$w/Zoë "$w/t" # a user whose name is not ASCII
