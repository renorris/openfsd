#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# How the sweatbox terminal (openfsd-client --sweatbox-cli) gets on with Windows's consoles can only be tried there.
# This builds what that takes and puts it in DIR:
#
#   tests/gui/console-pack.sh DIR
#
# Copy DIR to a Windows computer (10 or later), and run there, on a desktop, as an ordinary user:
#
#   powershell -ExecutionPolicy Bypass -File DIR\console.ps1
#
# It needs nobody, ends by itself within five minutes, and uses nothing outside its folder. Needs mingw-w64 here.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
dir=${1:?usage: tests/gui/console-pack.sh DIR}
[ ! -e "$dir" ] || [ -e "$dir/console.ps1" ] || { echo "console-pack.sh: $dir is there and not from an earlier run" >&2; exit 1; }
rm -rf "$dir"
mkdir -p "$dir/files"
dir=$(cd "$dir" && pwd)
cd "$here"
make -s -j3 client-windows windows >/dev/null
cp openfsd-client.exe openfsd.exe "$dir/"
x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -Werror -O2 -s -municode -mwindows -o "$dir/console-keys.exe" tests/gui/console-keys.c
cp tests/gui/console.ps1 "$dir/"
cp tests/fixtures/sweatbox/EIDW.* "$dir/files/"
echo "$dir is ready: copy it to a Windows computer and run console.ps1 there"
