#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# run.sh NATIVE_DIR SRC_DIR: what needs neither Windows nor the program, under ASan and UBSan.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
"${CC:-cc}" -std=c99 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wpedantic \
    -I"$here/../native" -I"$1" -I"$2" -o "$w/t" "$here/radio_test.c" "$here/../native/radio_rows.c" "$1/voicelist.c" -lm
"$w/t"
