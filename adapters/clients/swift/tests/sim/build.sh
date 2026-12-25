#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tests/sim/build.sh WORKTREE OUTDIR: simtest.exe, with the adapter library from the worktree's build/adapter-win64.
set -eu
here=$(cd "$(dirname "$0")" && pwd); mkdir -p "$2"
x86_64-w64-mingw32-gcc -std=gnu99 -O2 -Wall -Wextra -Wno-format-security -DOA_USE_DLL -I"$1/src" -o "$2/simtest.exe" "$here/simtest.c" "$1/build/adapter-win64/libopenfsd_adapter.dll.a" -static -lws2_32 -lwinmm
cp "$1/build/adapter-win64/openfsd_adapter.dll" "$2/"
x86_64-w64-mingw32-gcc -std=gnu99 -O2 -Wall -Wextra -Wno-format-security -shared -o "$2/SimConnect.MSFS.dll" "$here/simc.c" -static -lwinmm
