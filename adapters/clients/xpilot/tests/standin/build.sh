#!/bin/bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# build.sh OUT.exe: the X-Plane stand-in, with mingw-w64.
set -euo pipefail
cd "$(dirname "$0")"
x86_64-w64-mingw32-gcc -std=gnu99 -D__USE_MINGW_ANSI_STDIO=1 -O2 -Wall -Wextra -static -o "$1" xpsim.c plugmodel.c ../../native/follow.c -lws2_32 -lwinmm
