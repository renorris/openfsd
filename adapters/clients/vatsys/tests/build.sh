#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The adapter with the test module, for runs on a test computer: tests/build.sh OUTDIR.
# As package.sh, whose settings it takes. OUTDIR is emptied first when it holds an earlier build.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
[ ! -f "$1/openfsd-vatsys.exe" ] || rm -r "$1"
VATSYS_TEST_MODULE=$here/module/VatsysTest.csproj "$here/../package.sh" "$1" 0.0.1-test
