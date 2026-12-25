#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tests/typetest/build.sh WORKTREE OUTDIR: an openfsd-swift.exe that only checks swift's value types (selftest.c).
set -eu
here=$(cd "$(dirname "$0")" && pwd); root=$1; out=$2
p=$(mktemp -d "${TMPDIR:-/tmp}/swift-typetest.XXXXXX"); trap 'rm -rf "$p"' EXIT
n=$p/swift/native; mkdir -p "$n"
cp "$here"/../../native/{product.c,sw_abi.c,sw_abi.h,sw_types.c,sw_glue.h,sw_pure.c,sw_pure.h,sw_targets.h} "$here"/{selftest.c,glue.c} "$n/"
printf 'ARCH=x64\nLIBS=\nCFLAGS=-Werror -DSW_TYPES_ONLY\n' > "$n/adapter.conf"
OPENFSD_ADAPTERS_DIR=$p "$root/adapters/native/build.sh" --stub swift "$out" typetest
