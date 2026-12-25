#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# fault_build.sh OUTDIR, from the root of an openfsd checkout: a TEST build of the adapter that faults once: with
# OPENFSD_TEST_FAULT=before-ready|online|after-logoff in the launcher's environment (the generic part), or when the file
# STATE/fault-connect or STATE/fault-dialog exists. Never shipped: package.sh builds from the real directory.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir "$t/vrc"; cp -R "$here/native" "$t/vrc/"; echo "CFLAGS=-DVRC_TEST_FAULT" >> "$t/vrc/native/adapter.conf"
OPENFSD_ADAPTERS_DIR=$t adapters/native/build.sh --test-faults vrc "$1" fault-test
