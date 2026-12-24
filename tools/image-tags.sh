#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The tags of a container image (ghcr.io/renorris/openfsd), one per line.
#
#   tools/image-tags.sh VERSION [TAGS...]
#
# TAGS are the versions published so far, from the arguments or else from
# git. A moving tag only ever moves forward: publishing v2.0.5 after v2.1.0
# leaves 2 and latest on v2.1.0.
#
#   v2.1.3          2.1.3 2.1 2 latest beta dev
#   v2.2.0-rc.1     2.2.0-rc.1 beta dev
#   v2.1.4-dev.42   dev
#
# docker-compose.yml runs :2. Like the installer, it takes the newest there
# is until the first release: 2 follows the release candidates while there is
# no release 2.x, and the development builds while there is neither.
#
# The older servers' two images, fsd-latest and web-latest (and fsd-v1.0-...),
# keep their tags: operators who have not upgraded still pull them.
set -eu
v=${1:-}
printf '%s\n' "$v" | grep -qE '^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$' ||
    { echo "usage: tools/image-tags.sh vX.Y.Z[-PRE] [TAGS...]" >&2; exit 2; }
shift
if [ $# -gt 0 ]; then
    tags=$(printf '%s\n' "$@")
else
    tags=$(git tag -l 'v[0-9]*')
fi
all=$(printf '%s\n' "$tags" "$v" | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$' | sort -u)
core=${v#v}
core=${core%%-*}
major=${core%%.*}
minor=${core%.*}

kind_of() { case $1 in *[.-]dev.*) echo dev ;; *-*) echo rc ;; *) echo release ;; esac; }
# published KINDS PREFIX: the versions of those kinds that start with PREFIX
published() {
    printf '%s\n' "$all" | while read -r t; do
        case " $1 " in *" $(kind_of "$t") "*) ;; *) continue ;; esac
        case $t in "$2"*) echo "$t" ;; esac
    done
}
# newest KINDS PREFIX: v is the highest of them ("~" sorts a pre-release first)
newest() { [ "$(published "$1" "$2" | sed 's/-/~/' | sort -V | tail -n1 | sed 's/~/-/')" = "$v" ]; }

kind=$(kind_of "$v")
[ "$kind" = dev ] || echo "${v#v}"
case $kind in
release)
    if newest release "v$minor."; then echo "$minor"; fi
    if newest release "v$major."; then echo "$major"; fi
    if newest release v; then echo latest; fi
    ;;
rc) if [ -z "$(published release "v$major.")" ] && newest rc "v$major."; then echo "$major"; fi ;;
dev) if [ -z "$(published "release rc" "v$major.")" ] && newest dev "v$major."; then echo "$major"; fi ;;
esac
if [ "$kind" != dev ] && newest "release rc" v; then echo beta; fi
if newest "release rc dev" v; then echo dev; fi
