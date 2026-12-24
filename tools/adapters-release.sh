#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Publish client adapters, apart from client releases (docs/client.md,
# "Publishing adapters"). For the owner's computer: what is specific to a
# client is not in this repository, so CI cannot build adapters.
#
#   tools/adapters-release.sh [--publish] [--needs vX.Y.Z] [--out DIR] ID=VERSION...
#   tools/adapters-release.sh [--publish] --from DIR
#   tools/adapters-release.sh [--publish] --remove ID...
#
#   tools/adapters-release.sh --out DIR vrc=1.0.2 vpilot=1.3.0  # build and check only
#   tools/adapters-release.sh --publish --from DIR              # publish exactly those files
#   tools/adapters-release.sh --publish vrc=1.0.2               # build and publish at once
#
# For each adapter it runs $OPENFSD_ADAPTERS_PRIVATE/ID/package.sh in a fresh
# copy of the commit, checks what that built (tools/adapter-check.py: no debug
# symbols, nothing of the client's own, every licence text), and makes
# DIR/openfsd-adapter-ID-VERSION-PLATFORM.zip, DIR/adapters.lines, the lines
# of the signed list with each file's hash, and DIR/adapters.built, which says
# from which commit. DIR is new or empty (without --out: build/adapters-release,
# emptied first). What the adapter works with is ID/supports beside package.sh;
# ID/builds may say how those versions are told where the client's program file
# does not say them (VERSION=WHAT, docs/adapters.md), and ID/ships may name
# more files it ships.
#
# --from builds nothing: no two builds give the same bytes, so files that were
# tested are published from where they are. It refuses a DIR where anything is
# missing, extra or changed, and files built from a commit that is not this
# checkout's or before it. Without --publish it only checks.
#
# --publish uploads the zips to the release "adapters" and pushes an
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
publish='' needs='' out='' from='' remove='' plat=windows-x86_64 repo=${OPENFSD_RELEASE_REPO:-renorris/openfsd}
args=()
while [ $# -gt 0 ]; do
    case $1 in
    --publish) publish=1 ;;
    --needs) needs=${2:?--needs vX.Y.Z}; shift ;;
    --out) out=${2:?--out DIR}; shift ;;
    --from) from=${2:?--from DIR}; shift ;;
    --remove) remove=1 ;;
    -h | --help) sed -n '6,40s/^# \{0,1\}//p' "$0"; exit 0 ;;
    -*) die "unknown option $1" ;;
    *) args+=("$1") ;;
    esac
    shift
done
[ -z "$from" ] || [ "${#args[@]}$needs$out$remove" = 0 ] ||
    die "--from takes what an earlier run built as it is: no ID=VERSION, --needs, --out or --remove with it"
[ -n "$from" ] || [ ${#args[@]} -gt 0 ] || die "which adapters? ID=VERSION... (see --help)"
[ -z "$needs" ] || [[ $needs =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.]+)?$ ]] || die "--needs takes a version such as v2.1.0"
if [ -z "${ADAPTERS_RELEASE_DIRTY:-}" ] && [ -n "$(git status --porcelain)" ]; then
    die "this checkout has changes: publish from a clean one, so that the tag says what was built"
fi
head=$(git rev-parse HEAD)
commit=$head # what the packages were built from
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
make -s build/release-sign

lines=$work/lines
: >"$lines"
zips=()

known() { case $1 in vpilot | xpilot | swift | euroscope | vatsys | vrc) ;; *) die "$1: not a client (src/gui/adapters.c)" ;; esac; }
is_version() { [[ $1 =~ ^[0-9]+(\.[0-9]+){1,3}(-[0-9a-z.]+)?$ ]]; }
# "SHA-256 SIZE" of a file
sum_size() {
    python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$1"
}

# What an earlier run left in $from: into $lines, $zips (copies, so that what is checked is what is
# uploaded) and $commit.
take_built() {
    local f kind id p version file sum size more names=" adapters.lines adapters.built .DS_Store "
    from=$(cd "$from" 2>/dev/null && pwd) || die "--from: no such directory"
    for f in adapters.built adapters.lines; do
        [ -f "$from/$f" ] && [ ! -L "$from/$f" ] || die "$from has no $f: a run of this script without --publish leaves it, once all is built"
    done
    cp "$from/adapters.lines" "$lines"
    commit=$(sed -n 's/^commit //p' "$from/adapters.built")
    [[ $commit =~ ^[0-9a-f]{40,64}$ ]] || die "$from was built from a checkout with changes"
    [ "$(sed -n 's/^lines //p' "$from/adapters.built")" = "$(sum_size "$lines")" ] || die "$from/adapters.lines has been changed"
    git merge-base --is-ancestor "$commit" "$head" 2>/dev/null ||
        die "$from was built from $commit, which is not this checkout's commit or one before it"
    while read -r kind id p version file sum size more; do
        [ "$kind" = adapter ] || continue
        known "$id"
        [ "$p" = "$plat" ] && is_version "$version" && [ "$file" = "openfsd-adapter-$id-$version-$plat.zip" ] && [ -z "$more" ] ||
            die "$from/adapters.lines: not a line of this script's: $kind $id $p $version $file"
        [[ $names != *" $id.log "* ]] || die "$from/adapters.lines has $id twice"
        names+="$file $id.log "
        [ -f "$from/$file" ] && [ ! -L "$from/$file" ] || die "$from/$file is missing"
        cp "$from/$file" "$work/"
        [ "$(sum_size "$work/$file")" = "$sum $size" ] || die "$from/$file is not the file that was built"
        python3 -I tools/adapter-check.py zip "$work/$file" "$id" || die "$id: not published"
        zips+=("$work/$file")
    done <"$lines"
    [ ${#zips[@]} -gt 0 ] || die "$from has no adapters"
    for f in "$from"/* "$from"/.[!.]*; do
        [ -e "$f" ] || [ -L "$f" ] || continue
        [[ $names == *" ${f##*/} "* ]] || die "$f: not in adapters.lines, and nothing this script made"
    done
    [ -z "${OPENFSD_ADAPTERS_PRIVATE:-}" ] || export OPENFSD_ADAPTERS_PRIVATE
}

if [ -n "$from" ]; then
    take_built
elif [ -n "$out" ]; then
    mkdir -p "$out"
    out=$(cd "$out" && pwd)
    [ -z "$(ls -A "$out")" ] || die "$out is not empty: what an earlier run built there may be what was tested"
else
    out=$here/build/adapters-release
    rm -rf "$out"
    mkdir -p "$out"
fi
if [ -z "$from$remove" ]; then # nothing left over from another build, and nothing that is not in the commit
    mkdir "$work/src"
    if [ -z "${ADAPTERS_RELEASE_DIRTY:-}" ]; then git archive "$commit"; else git ls-files -z | tar --null -cf - -T -; fi |
        tar -xf - -C "$work/src"
fi
built=
for a in ${args[@]+"${args[@]}"}; do
    id=${a%%=*}
    known "$id"
    if [ -n "$remove" ]; then
        echo "remove $id $plat" >>"$lines"
        continue
    fi
    version=${a#*=}
    [[ $a == *=* ]] && is_version "$version" || die "$a: give ID=VERSION, such as $id=1.0.2"
    OPENFSD_ADAPTERS_PRIVATE=$(cd "${OPENFSD_ADAPTERS_PRIVATE:?where the private parts are}" && pwd)
    export OPENFSD_ADAPTERS_PRIVATE # the check looks for its name in the package
    p=$OPENFSD_ADAPTERS_PRIVATE/$id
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
    # the adapter library says its version, and is built only when it is not there
    [ "$version" = "$built" ] || rm -rf "$work/src/build/adapter-win32" "$work/src/build/adapter-win64"
    built=$version
    (cd "$work/src" && env -u OPENFSD_ADAPTER_LIB "$p/package.sh" "$work/$id" "$version") >"$out/$id.log" 2>&1 || {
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
    {
        echo "adapter $id $plat $version $z $(sum_size "$out/$z")"
        echo "supports $id $plat $supports"
        [ -z "$builds" ] || echo "builds $id $plat $builds"
        [ -z "$needs" ] || echo "needs $id $plat $needs"
    } >>"$lines"
done
[ -n "$remove" ] || build/release-sign adapters "$lines" >/dev/null || die "the lines are not a list"
if [ -z "$from" ]; then
    cp "$lines" "$out/adapters.lines"
    [ -z "${ADAPTERS_RELEASE_DIRTY:-}" ] || commit="none: a checkout with changes"
    printf 'commit %s\nlines %s\n' "$commit" "$(sum_size "$lines")" >"$out/adapters.built"
fi
echo "adapters-release: ${from:-$out}/adapters.lines, commit $commit:"
sed 's/^/    /' "$lines"
if [ -z "$publish" ]; then
    if [ -n "$from" ]; then echo "adapters-release: as it was built, not published (--publish does)"
    elif [ -n "$remove" ]; then echo "adapters-release: not published (--publish does)"
    else echo "adapters-release: built and checked, not published. To publish these files: $0 --publish --from $out"; fi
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
    gh release create adapters --repo "$repo" --target "$head" --prerelease --latest=false \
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
    [ -n "$remove" ] || printf 'Built from commit %s.\n\n' "$commit"
    cat "$lines"
} >"$work/message"
git tag -a "$tag" -F "$work/message" "$head"
git push origin "refs/tags/$tag"
echo "adapters-release: pushed $tag: the adapters workflow signs and publishes the list (gh run list --workflow adapters.yml)"
