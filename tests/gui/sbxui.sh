#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
#
# All parts of the sweatbox window's test, side by side, each a process of its own.
#   sbxui.sh PROGRAM [DIR]   DIR: pictures are left there. JOBS=N: so many at once, 4 without it.
# What a part prints is shown when it failed; the last line adds up the checks of all.
prog=$1
dir=${2:-}
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT
export prog dir tmp
echo world busy along panel lost moment more manual air draw fms any clear ways apt xp control nav frame map places press page wind | tr ' ' '\n' | xargs -P "${JOBS:-4}" -I '{}' sh -c '
    SBXUI_ONLY={} "$prog" ${dir:+"$dir"} >"$tmp/{}.log" 2>&1 || echo {} >>"$tmp/failed"'
if [ -s "$tmp/failed" ]; then
    while read -r part; do
        echo "--- $part"
        cat "$tmp/$part.log"
    done <"$tmp/failed"
fi
cat "$tmp"/*.log | awk '/^sbxui: [0-9]+ checks, [0-9]+ failures$/ { n++; c += $2; f += $4 }
    END { printf "sbxui: %d checks, %d failures, %d parts\n", c, f, n; exit f > 0 || n != 24 }' && [ ! -s "$tmp/failed" ]
