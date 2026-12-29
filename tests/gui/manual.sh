#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
#
# The pictures of docs/sweatbox-manual.md, taken again: make manual-pictures. Look at each one afterwards, beside its text.
#   manual.sh PROGRAM DIR   PROGRAM: build/sbxui. DIR: docs/images/sweatbox
# It does the manual's lesson and opens no window. Without a change of the window the files stay as they are, byte by byte.
set -eu
prog=$1
dir=$2
command -v pngquant >/dev/null || { echo "manual.sh: pngquant is missing: brew install pngquant, or apt-get install pngquant" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
SBXUI_ONLY=manual "$prog" "$tmp" >"$tmp/log" || { cat "$tmp/log"; exit 1; }
for f in "$tmp"/*.png; do
    pngquant --speed 1 --strip --force --output "$dir/$(basename "$f")" 256 "$f"
done
ls -l "$dir"
