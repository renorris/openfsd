#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Build the client adapters as a release has them (docs/client.md, "The adapters of a release"):
#
#   tools/adapters-build.sh VERSION OUTDIR [ID...]      without an ID: all in adapters/clients/
#
# VERSION is the release's (v2.1.0), and every adapter's. For each adapter it runs
# adapters/clients/ID/package.sh in a copy of the tracked files, so that nothing left over from another build
# is in it, checks the result (tools/adapter-check.py: no debug symbols, nothing of the client's own, every
# licence text), and leaves in OUTDIR (new or empty) what goes on the release:
#
#   openfsd-adapter-ID-windows-x86_64.zip   the packages
#   openfsd-adapters.manifest               the list of them (src/gui/update.h)
#   openfsd-adapters.manifest.sig           with OPENFSD_RELEASE_SIGNING_KEY set: its signature, checked
#                                           against the public key in the client (src/gui/update_key.h)
#
# What each build said is in build/adapters-logs/ID.log. In adapters/clients/ID/, one line each:
#
#   supports   the client versions the adapter works with
#   builds     optional: how those are told where the client's program file does not say them (VERSION=WHAT)
#   ships      optional: more files the package may have
#
# Needs bash, git, python3, make, a C compiler, mingw-w64 and the .NET SDK 8 or later. For tests:
# OPENFSD_ADAPTERS_DIR is another directory than adapters/clients/, CLIENT_VERIFY_KEY another public key.
set -euo pipefail

die() { echo "adapters-build: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
[ $# -ge 2 ] || { sed -n '5,26s/^# \{0,1\}//p' "$0"; exit 2; }
release=$1 out=$2 plat=windows-x86_64 list=openfsd-adapters.manifest
shift 2
[[ $release =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]] || die "not a release's version, such as v2.1.0: $release"
version=${release#v}
mkdir -p "$out"
out=$(cd "$out" && pwd)
[ -z "$(ls -A "$out")" ] || die "$out is not empty"
logs=$here/build/adapters-logs
mkdir -p "$logs"
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
make -s build/release-sign

mkdir "$work/src"
git ls-files -z | tar --null -cf - -T - | tar -xf - -C "$work/src"
dir=${OPENFSD_ADAPTERS_DIR:-$work/src/adapters/clients}
[ $# -gt 0 ] || for p in "$dir"/*/package.sh; do set -- "$@" "$(basename "$(dirname "$p")")"; done

# FILE: its words, on one line
words() { tr -s ' \t\r\n' ' ' <"$1" | sed 's/^ //; s/ $//'; }

for id; do
    p=$dir/$id
    case $id in vpilot | xpilot | swift | euroscope | vatsys | vrc) ;; *) die "$id: not a client (src/gui/adapters.c)" ;; esac
    [ -x "$p/package.sh" ] || die "$id: no $id/package.sh"
    [ -s "$p/supports" ] || die "$id: no $id/supports (the client versions it works with)"
    supports=$(words "$p/supports")
    [[ $supports =~ ^[0-9A-Za-z._\ -]+$ ]] || die "$id/supports is not a list of versions"
    builds=
    if [ -s "$p/builds" ]; then
        builds=$(words "$p/builds")
        for b in $builds; do
            [[ $b =~ ^([0-9A-Za-z.-]+)=#?[0-9A-Za-z.-]+$ ]] || die "$id/builds: not VERSION=WHAT: $b"
            [[ " $supports " == *" ${BASH_REMATCH[1]} "* ]] || die "$id/builds: ${BASH_REMATCH[1]} is not in $id/supports"
        done
    fi
    echo "adapters-build: $id $version"
    mkdir "$work/$id"
    (cd "$work/src" && env -u OPENFSD_ADAPTER_LIB -u OPENFSD_RELEASE_SIGNING_KEY "$p/package.sh" "$work/$id" "$version") \
        >"$logs/$id.log" 2>&1 || {
        tail -20 "$logs/$id.log" >&2
        die "$id: package.sh failed (all of it: $logs/$id.log)"
    }
    clients=()
    [ -z "${OPENFSD_CLIENT_FILES:-}" ] || clients=(--clients "$OPENFSD_CLIENT_FILES")
    python3 -I tools/adapter-check.py dir "$work/$id" "$id" --allow "$p/ships" ${clients[@]+"${clients[@]}"} ||
        die "$id: not fit to publish"
    z=openfsd-adapter-$id-$plat.zip
    python3 -I tools/adapter-check.py pack "$work/$id" "$out/$z"
    {
        echo "adapter $id $plat $version $z $(python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$out/$z")"
        echo "supports $id $plat $supports"
        [ -z "$builds" ] || echo "builds $id $plat $builds"
    } >>"$work/lines"
done
build/release-sign adapters "$release" "$work/lines" >"$out/$list" || die "the lines are not a list"
if [ -n "${OPENFSD_RELEASE_SIGNING_KEY:-}" ]; then
    pub=${CLIENT_VERIFY_KEY:-$(sed -n 's/^ \* \([A-Za-z0-9+/]\{43\}=\)$/\1/p' src/gui/update_key.h)}
    [ -n "$pub" ] || die "no public key in src/gui/update_key.h"
    build/release-sign sign "$out/$list" >"$out/$list.sig"
    build/release-sign verify "$out/$list" "$out/$list.sig" "$pub" || die "signed with another key than the client's"
fi
cat "$out/$list"
