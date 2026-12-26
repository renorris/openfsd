#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# test.sh NATIVE_DIR SRC_DIR GEN_DIR: the voice part of the glue on this computer, without swift, under ASan and UBSan.
# GEN_DIR: build/gen, after make build/gen/text/stamp.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
cc=${CC:-cc} but=alignment
! echo 'int x;' | "$cc" -fno-sanitize=function -fsyntax-only -x c - 2>/dev/null || but+=,function # clang has that one
"$cc" -std=gnu99 -g -O1 -fsanitize=address,undefined -fno-sanitize=$but -Wall -Wextra -Werror -Wno-missing-field-initializers \
    -pthread -I"$here/host" -I"$here" -I"$here/../../native" -I"$1" -I"$2" -I"$3" -include "$here/host/guard.h" -o "$w/t" \
    "$here/voice_test.c" "$here/standin.c" "$here/../../native/sw_voice.c" "$here/../../native/sw_find.c" "$here/../../native/sw_refuse.c" "$here/../../native/sw_pure.c" \
    "$2/core/text.c" "$3/text/langs.c" "$3/text/swift.c" -lm
"$w/t"
"$w/t" fault
"$w/t" next
"$w/t" radios
