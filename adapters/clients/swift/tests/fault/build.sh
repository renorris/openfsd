#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tests/fault/build.sh WORKTREE OUTDIR: the whole adapter plus the test commands of fault.c. For a test computer, never shipped.
set -eu
here=$(cd "$(dirname "$0")" && pwd); root=$1; out=$2
p=$(mktemp -d "${TMPDIR:-/tmp}/swift-fault.XXXXXX"); trap 'rm -rf "$p"' EXIT
mkdir -p "$p/swift/native"; cp "$here"/../../native/*.[ch] "$here/fault.c" "$p/swift/native/"
sed 's/^CFLAGS=.*/& -DSW_TEST_DO/' "$here/../../native/adapter.conf" > "$p/swift/native/adapter.conf"
cd "$root"; OPENFSD_ADAPTERS_DIR=$p adapters/native/build.sh --test-faults swift "$out" 0.0.0-swift-fault-test
