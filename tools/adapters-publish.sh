#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Make and sign the adapter channel's next list
# (.github/workflows/adapters.yml, docs/client.md "Publishing adapters"):
#
#   tools/adapters-publish.sh SERIAL MESSAGE OUTDIR
#
# MESSAGE is a file with the lines tools/adapters-release.sh made (other
# lines in it are left out). Everything published before, and the zips the
# lines name, comes from the release "adapters" of $GITHUB_REPOSITORY, or
# from the directory $ADAPTERS_FROM in tests. It refuses
#
#   - a SERIAL that does not follow the published list's (1: there is none),
#   - a published list whose signature does not hold,
#   - a zip that is not the one the lines give the hash and size of, or that
#     tools/adapter-check.py refuses,
#   - other bytes under a version that is on the list already,
#
# and leaves openfsd-adapters.manifest and .manifest.sig in OUTDIR, signed
# with $OPENFSD_RELEASE_SIGNING_KEY and checked against the public key in the
# client (src/gui/update_key.h).
set -euo pipefail

die() { echo "adapters-publish: $*" >&2; exit 1; }
here=$(cd "$(dirname "$0")/.." && pwd)
serial=${1:?serial} message=${2:?message file} out=${3:?output directory}
rs=${RELEASE_SIGN:-$here/build/release-sign}
list=openfsd-adapters.manifest
pub=${CLIENT_VERIFY_KEY:-$(sed -n 's/^ \* \([A-Za-z0-9+/]\{43\}=\)$/\1/p' "$here/src/gui/update_key.h")} # a test key
[ -n "$pub" ] || die "no public key in src/gui/update_key.h"
[[ $serial =~ ^[1-9][0-9]{0,8}$ ]] || die "not a serial: $serial"
mkdir -p "$out"
out=$(cd "$out" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/new" "$work/old"

# fetch NAME DIR: a file of the release
fetch() {
    if [ -n "${ADAPTERS_FROM:-}" ]; then
        [ -f "$ADAPTERS_FROM/$1" ] && cp "$ADAPTERS_FROM/$1" "$2/"
    else
        gh release download adapters --repo "$GITHUB_REPOSITORY" --pattern "$1" --dir "$2"
    fi
}

tr -d '\r' <"$message" | grep -E '^(adapter|supports|builds|needs|remove) ' >"$work/lines" || die "no adapter lines"

old=()
if [ "$serial" = 1 ]; then
    if fetch "$list" "$work/old" 2>/dev/null; then die "there is a list already: its next serial is not 1"; fi
else
    fetch "$list" "$work/old" && fetch "$list.sig" "$work/old" || die "cannot download the published list"
    "$rs" verify "$work/old/$list" "$work/old/$list.sig" "$pub" || die "the published list's signature does not hold"
    was=$(sed -n 's/^serial //p' "$work/old/$list")
    [ "$((was + 1))" = "$serial" ] || die "the published list is number $was: the next is $((was + 1)), not $serial"
    old=("$work/old/$list")
fi
"$rs" adapters "$work/lines" ${old[@]+"${old[@]}"} >"$out/$list" || die "the lines do not make a list"

grep '^adapter ' "$work/lines" >"$work/adapters" || true
while read -r _ id plat version file sum size; do
    [ "$file" = "openfsd-adapter-$id-$version-$plat.zip" ] || die "$file: should be openfsd-adapter-$id-$version-$plat.zip"
    if [ ${#old[@]} -gt 0 ]; then
        had=$(awk -v i="$id" -v p="$plat" -v v="$version" \
            '$1 == "adapter" && $2 == i && $3 == p && $4 == v { print $6 }' "${old[0]}")
        [ -z "$had" ] || [ "$had" = "$sum" ] || die "$id $version is published with other bytes: give it a new version"
    fi
    fetch "$file" "$work/new" || die "$file is not on the release: upload it first"
    got=$(python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$work/new/$file")
    [ "$got" = "$sum $size" ] || die "$file is not the file the lines name"
    python3 -I "$here/tools/adapter-check.py" zip "$work/new/$file" "$id" || die "$file: not published"
done <"$work/adapters"

"$rs" sign "$out/$list" >"$out/$list.sig"
"$rs" verify "$out/$list" "$out/$list.sig" "$pub" || die "signed with another key than the client's"
grep -qx "serial $serial" "$out/$list" || die "the list has another serial"
cat "$out/$list"
