#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Publish client adapters, apart from client releases (docs/client.md,
# "Publishing adapters"). For the owner's computer: what is specific to a
# client is not in this repository, so CI cannot build adapters.
#
#   tools/adapters-release.sh [--publish] [--needs vX.Y.Z] [--out DIR] ID=VERSION...
#   tools/adapters-release.sh [--publish] --remove ID...
#
#   tools/adapters-release.sh vrc=1.0.2 vpilot=1.3.0            # build and check only
#   tools/adapters-release.sh --publish vrc=1.0.2               # and publish
#
# For each adapter it runs $OPENFSD_ADAPTERS_PRIVATE/ID/package.sh, checks
# what that built (tools/adapter-check.py: no debug symbols, nothing of the
# client's own), and makes DIR/openfsd-adapter-ID-VERSION-PLATFORM.zip and
# DIR/adapters.lines, the lines of the signed list with each file's hash.
# What the adapter works with is ID/supports beside package.sh; ID/builds may
# say how those versions are told where the client's program file does not say
# them (VERSION=WHAT, docs/adapters.md), and ID/ships may name more files it
# ships.
#
# --publish then uploads the zips to the release "adapters" and pushes an
# annotated tag adapters-N with those lines, N one more than the published
# list's serial. .github/workflows/adapters.yml takes it from there: it
# downloads the zips, checks them against the lines, signs the new list with
# the release key and publishes it. openfsd clients see it within the hour.
#
# Needs bash, git, python3, make, a C compiler, whatever the package.sh
# scripts need, and gh for --publish.
set -euo pipefail

die() { echo "adapters-release: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
publish='' needs='' out='' remove='' plat=windows-x86_64 repo=${OPENFSD_RELEASE_REPO:-renorris/openfsd}
args=()
while [ $# -gt 0 ]; do
    case $1 in
    --publish) publish=1 ;;
    --needs) needs=${2:?--needs vX.Y.Z}; shift ;;
    --out) out=${2:?--out DIR}; shift ;;
    --remove) remove=1 ;;
    -h | --help) sed -n '6,33s/^# \{0,1\}//p' "$0"; exit 0 ;;
    -*) die "unknown option $1" ;;
    *) args+=("$1") ;;
    esac
    shift
done
[ ${#args[@]} -gt 0 ] || die "which adapters? ID=VERSION... (see --help)"
[ -z "$needs" ] || [[ $needs =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]] || die "--needs takes a version such as v2.1.0"
if [ -z "${ADAPTERS_RELEASE_DIRTY:-}" ] && [ -n "$(git status --porcelain)" ]; then
    die "this checkout has changes: publish from a clean one, so that the tag says what was built"
fi
out=${out:-$here/build/adapters-release}
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
make -s build/release-sign

lines=$work/lines
: >"$lines"
zips=()
for a in "${args[@]}"; do
    id=${a%%=*}
    case $id in vpilot | xpilot | swift | euroscope | vatsys | vrc) ;; *) die "$id: not a client (src/gui/adapters.c)" ;; esac
    if [ -n "$remove" ]; then
        echo "remove $id $plat" >>"$lines"
        continue
    fi
    version=${a#*=}
    [[ $a == *=* && $version =~ ^[0-9]+(\.[0-9]+){1,3}(-[0-9a-z.]+)?$ ]] || die "$a: give ID=VERSION, such as $id=1.0.2"
    p=${OPENFSD_ADAPTERS_PRIVATE:?where the private parts are}/$id
    export OPENFSD_ADAPTERS_PRIVATE # the check looks for its name in the package
    [ -x "$p/package.sh" ] || die "$id: no $p/package.sh"
    [ -s "$p/supports" ] || die "$id: no $p/supports (the client versions it works with)"
    supports=$(tr -s ' \t\r\n' ' ' <"$p/supports" | sed 's/^ //; s/ $//')
    [[ $supports =~ ^[0-9A-Za-z._\ -]+$ ]] || die "$id: $p/supports is not a list of versions"
    builds=
    if [ -s "$p/builds" ]; then
        builds=$(tr -s ' \t\r\n' ' ' <"$p/builds" | sed 's/^ //; s/ $//')
        for b in $builds; do
            [[ $b =~ ^([0-9A-Za-z.-]+)=#?[0-9A-Za-z.-]+$ ]] || die "$id: $p/builds: not VERSION=WHAT: $b"
            [[ " $supports " == *" ${BASH_REMATCH[1]} "* ]] || die "$id: $p/builds: ${BASH_REMATCH[1]} is not in $p/supports"
        done
    fi
    echo "adapters-release: building $id $version"
    mkdir "$work/$id"
    "$p/package.sh" "$work/$id" "$version" >"$out/$id.log" 2>&1 || {
        tail -20 "$out/$id.log" >&2
        die "$id: package.sh failed (all of it: $out/$id.log)"
    }
    clients=()
    [ -z "${OPENFSD_CLIENT_FILES:-}" ] || clients=(--clients "$OPENFSD_CLIENT_FILES")
    python3 -I tools/adapter-check.py dir "$work/$id" "$id" --allow "$p/ships" ${clients[@]+"${clients[@]}"} ||
        die "$id: not published"
    z=openfsd-adapter-$id-$version-$plat.zip
    python3 -I tools/adapter-check.py pack "$work/$id" "$out/$z"
    zips+=("$out/$z")
    read -r sum size < <(python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$out/$z")
    {
        echo "adapter $id $plat $version $z $sum $size"
        echo "supports $id $plat $supports"
        [ -z "$builds" ] || echo "builds $id $plat $builds"
        [ -z "$needs" ] || echo "needs $id $plat $needs"
    } >>"$lines"
done
[ -n "$remove" ] || build/release-sign adapters "$lines" >/dev/null || die "the lines are not a list"
[ -z "$(git status --porcelain)" ] || [ -n "${ADAPTERS_RELEASE_DIRTY:-}" ] || die "building changed this checkout"
cp "$lines" "$out/adapters.lines"
echo "adapters-release: $out/adapters.lines:"
sed 's/^/    /' "$out/adapters.lines"
if [ -z "$publish" ]; then
    echo "adapters-release: built and checked, not published (--publish does)"
    exit 0
fi

command -v gh >/dev/null || die "--publish needs gh"
[ -z "${ADAPTERS_RELEASE_DIRTY:-}" ] || die "not from a checkout with changes"
if gh release view adapters --repo "$repo" >/dev/null 2>&1; then
    # gone while the release is there: something is wrong, do not start over at 1
    gh release download adapters --repo "$repo" --pattern openfsd-adapters.manifest --dir "$work" ||
        [ -z "$(git ls-remote origin 'refs/tags/adapters-*')" ] ||
        die "the published list cannot be downloaded"
else
    [ -z "$(git ls-remote origin 'refs/tags/adapters-*')" ] || die "adapters were published before, but their release is gone"
    gh release create adapters --repo "$repo" --target "$(git rev-parse HEAD)" --prerelease --latest=false \
        --title "Client adapters" \
        --notes "The openfsd client downloads these by itself. There is nothing to install from here."
fi
serial=$(sed -n 's/^serial //p' "$work/openfsd-adapters.manifest" 2>/dev/null || true)
tag=adapters-$((${serial:-0} + 1))
# never over a file that is there: a version is published once
[ ${#zips[@]} -eq 0 ] || gh release upload adapters --repo "$repo" "${zips[@]}"
{
    echo "openfsd client adapters, list ${tag#adapters-}"
    echo
    cat "$lines"
} >"$work/message"
git tag -a "$tag" -F "$work/message"
git push origin "refs/tags/$tag"
echo "adapters-release: pushed $tag: the adapters workflow signs and publishes the list (gh run list --workflow adapters.yml)"
