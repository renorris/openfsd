#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The version of a development build (a green CI build of the main branch,
# published as a pre-release): above the newest release or release
# candidate, below the next one.
#
#   tools/dev-version.sh N [TAGS...]
#
# N counts up from build to build (CI's run number). The base is the highest
# vX.Y.Z or vX.Y.Z-PRE tag, development builds' own tags left out, from the
# arguments or else from git:
#
#   no such tag      v2.0.0-dev.N
#   v2.0.0           v2.0.1-dev.N         (below v2.0.1-rc.1, v2.0.1, v2.1.0)
#   v2.1.0-rc.1      v2.1.0-rc.1.dev.N    (above rc.1, below rc.2 and v2.1.0)
set -eu
n=${1:-}
case $n in *[!0-9]* | "") echo "usage: tools/dev-version.sh N [TAGS...]" >&2; exit 2 ;; esac
shift
if [ $# -gt 0 ]; then
    tags=$(printf '%s\n' "$@")
else
    tags=$(git tag -l 'v[0-9]*')
fi
# sort -V puts "~" before everything, so v2.1.0~rc.1 sorts before v2.1.0
base=$(printf '%s\n' "$tags" |
    grep -E '^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$' |
    grep -Ev '[.-]dev\.[0-9]+$' |
    sed 's/-/~/' | sort -V | tail -n1 | sed 's/~/-/') || true
case $base in
"") echo "v2.0.0-dev.$n" ;;
*-*) echo "$base.dev.$n" ;;
*)
    core=${base#v}
    major=${core%%.*} rest=${core#*.}
    minor=${rest%%.*} patch=${rest#*.}
    echo "v$major.$minor.$((patch + 1))-dev.$n"
    ;;
esac
