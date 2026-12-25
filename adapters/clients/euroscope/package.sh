#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The EuroScope adapter, ready to ship: adapters/clients/euroscope/package.sh OUTDIR VERSION
# OUTDIR (empty or not there yet) gets exactly the files to ship. Needs make and mingw-w64 (i686-w64-mingw32);
# nothing of EuroScope is needed or included. The adapter library is taken from build/adapter-win32/ when it is there.
set -euo pipefail
[ $# = 2 ] || { echo "usage: package.sh OUTDIR VERSION" >&2; exit 2; }
root=$(cd "$(dirname "$0")/../../.." && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
[ -z "$(ls -A "$out")" ] || { echo "package.sh: $out is not empty" >&2; exit 2; }
cd "$root"
[ -f build/adapter-win32/libopenfsd_adapter.dll.a ] || make adapter-windows VERSION="$2" >&2
adapters/native/build.sh euroscope "$out" "$2"
