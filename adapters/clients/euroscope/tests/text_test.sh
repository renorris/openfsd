#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# text_test.sh NATIVE_DIR SRC_DIR GEN_DIR: session.c and out.c on this computer, under ASan and UBSan.
# GEN_DIR: where the words of locale/ are (make build/gen/text/stamp).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d)
trap 'rm -rf "$w"' EXIT
cc=${CC:-cc} but=alignment
! echo 'int x;' | "$cc" -fno-sanitize=function -fsyntax-only -x c - 2>/dev/null || but+=,function # clang has that one
"$cc" -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize=$but -Wall -Wno-unused-function \
    -I"$here/host" -I"$here/../native" -I"$1" -I"$2" -I"$3" -o "$w/t" "$here/text_test.c" "$here/../native/out.c" \
    "$2/core/text.c" "$3"/text/{langs,euroscope}.c -lm
"$w/t"
