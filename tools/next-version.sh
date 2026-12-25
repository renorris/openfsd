#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The version of the next pre-release that CI publishes:
#
#   tools/next-version.sh dev N [TAGS...]    a development build: a green push to dev
#   tools/next-version.sh rc [TAGS...]       a release candidate: a green push to beta
#
# N counts up from build to build (CI's run number). TAGS are the versions
# published so far, from the arguments or else from git.
#
# Both are of the version in progress: the one with the newest candidate, or
# a higher `version` in deploy/release.conf (or NEXT):
#
#   version=2.0.0, no candidate yet    v2.0.0-dev.N         v2.0.0-rc.1
#   after v2.0.0-rc.1                  v2.0.0-rc.1.dev.N    v2.0.0-rc.2
#   after v2.0.0                       exit 3: which one is next is the engineer's to say
#   after v2.0.0, version=2.1.0        v2.1.0-dev.N         v2.1.0-rc.1
#
# .githooks/pre-push asks for it before a push that would end there.
set -eu
usage() { echo "usage: tools/next-version.sh dev N [TAGS...] | rc [TAGS...]" >&2; exit 2; }
kind=${1:-}
[ $# -eq 0 ] || shift
n=
case $kind in
dev)
    n=${1:-}
    case $n in *[!0-9]* | "") usage ;; esac
    shift
    ;;
rc) ;;
*) usage ;;
esac
if [ $# -gt 0 ]; then
    tags=$(printf '%s\n' "$@")
else
    tags=$(git tag -l 'v[0-9]*')
fi
next=${NEXT:-$(sed -n 's/^version=//p' "$(dirname "$0")/../deploy/release.conf")}
printf '%s\n' "$next" | grep -qE '^[0-9]+\.[0-9]+\.[0-9]+$' ||
    { echo "'$next' is no version X.Y.Z (version in deploy/release.conf)" >&2; exit 1; }

released=$(printf '%s\n' "$tags" | sed -nE 's/^v([0-9]+\.[0-9]+\.[0-9]+)$/\1/p' | sort -V | tail -n1)
candidates=$(printf '%s\n' "$tags" | sed -nE 's/^v([0-9]+\.[0-9]+\.[0-9]+)-rc\.([0-9]+)$/\1 \2/p')
v=$({ echo "$next"; printf '%s\n' "$candidates" | cut -d' ' -f1; } | sort -V | tail -n1)
if [ -n "$released" ] && [ "$(printf '%s\n' "$released" "$v" | sort -V | tail -n1)" = "$released" ]; then
    echo "v$released is released, and no version above it is in progress: $next is not" >&2
    exit 3
fi
rc=$(printf '%s\n' "$candidates" | awk -v v="$v" '$1 == v && $2 + 0 > n { n = $2 + 0 } END { print n + 0 }')

case $kind in
rc) echo "v$v-rc.$((rc + 1))" ;;
dev) if [ "$rc" -gt 0 ]; then echo "v$v-rc.$rc.dev.$n"; else echo "v$v-dev.$n"; fi ;;
esac
