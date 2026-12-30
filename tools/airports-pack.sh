#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tools/airports-pack.sh AIRPORTS.BIN [OUTDIR]: the files of the release that
# holds X-Plane's airports for the sweatbox (docs/operations.md, "Airports for
# the sweatbox"): the pack, its licence, a README, and the tool that writes
# X-Plane's own file out of it again.
#
# Every server that has them fetches the pack once, not with each update, so
# it is in no bundle and has a release of its own. The input is what
# tools/airports.py --pack makes. It has to be the first one in PINS of
# src/app/airports.c, or no server would take it.
#
# This publishes nothing. It prints the commands that do.
set -eu
[ $# -ge 1 ] || { echo "usage: tools/airports-pack.sh AIRPORTS.BIN [OUTDIR]" >&2; exit 2; }
in=$1 out=${2:-dist/airports}
here=$(cd "$(dirname "$0")/.." && pwd)
no() { echo "airports-pack: $*" >&2; exit 1; }
sha() { if command -v sha256sum >/dev/null; then sha256sum; else shasum -a 256; fi | cut -d' ' -f1; }

# the first pin: {"NAME", "TITLE", "DATE", "URL", SIZE, "SHA-256"}
pin=$(tr '\n' ' ' <"$here/src/app/airports.c" | sed -n 's/.*airports_pin PINS\[\] = { *{\([^}]*\)}.*/\1/p')
field() { printf '%s\n' "$pin" | sed 's/^ *//; s/", *"/|/g; s/", */|/; s/, *"/|/; s/"//g' | cut -d'|' -f"$1"; }
name=$(field 1) title=$(field 2) date=$(field 3) url=$(field 4) size=$(field 5) want=$(field 6)
tag=${name%.bin}
[ -n "$tag" ] && [ -n "$title" ] && [ ${#want} = 64 ] || no "src/app/airports.c does not say which file it expects"
case $url in */"$tag/$name") ;; *) no "$name is not in a release $tag: $url" ;; esac

sum=$(sha <"$in")
[ "$sum" = "$want" ] && [ $(($(wc -c <"$in"))) = "$size" ] || no "$in ($sum) is not the file that servers expect ($want)"
said=$(python3 -I "$here/tools/airports.py" --check "$in") || no "$in cannot be read"
case $said in "$title, $date: "*) ;; *) no "$in says that it is something else: $said" ;; esac
airports=$(printf '%s\n' "$said" | sed -n 's/^.*: \([0-9]*\) airports, .*/\1/p')
bytes=$(printf '%s\n' "$said" | sed -n 's/^.* of \([0-9]*\) bytes, SHA-256.*/\1/p')
orig=$(printf '%s\n' "$said" | sed -n 's/^.*SHA-256 \([0-9a-f]*\)$/\1/p')
[ -n "$airports" ] && [ -n "$bytes" ] && [ ${#orig} = 64 ] || no "airports.py says something new: $said"

mkdir -p "$out"
cp "$in" "$out/$name.part" && mv "$out/$name.part" "$out/$name"
cp "$here/third_party/xplane-airports/COPYING" "$here/tools/airports.py" "$out/"
cat >"$out/README.md" <<README
# $title

This release holds one file of airport data, for the sweatbox (training simulator) of
[openfsd](https://github.com/renorris/openfsd) servers. It is not a version of openfsd.

| | |
|---|---|
| Data | all $airports airports of the file \`Global Scenery/Global Airports/Earth nav data/apt.dat\` of X-Plane ${title##*X-Plane } |
| Date of the data | $date |
| Authors | Laminar Research and the volunteers of the X-Plane Scenery Gateway. Where the author of an airport is known, its row \`1302 gw_credits\` has the name |
| Licence | GNU General Public License, version 2: \`COPYING\`, word for word as it comes with the data |
| Size | $size bytes, SHA-256 \`$sum\` |

Laminar Research does not make openfsd, does not support it and has no part in this release. X-Plane is their name
for their simulator, and is used here only to say where the data comes from.

## Licence

The README beside the data says: "The airport scenery packs in this package (and all airport scenery packs uploaded to the
X-Plane Scenery Gateway) are licensed under the terms of the GPL 2.0 - see the associated COPYING file for the full
licensing terms." You can use the data for everything. If you pass it on, changed or not, you have to keep to the licence.
It comes without any warranty.

## What was done to it

\`tools/airports.py\` of openfsd packed it, so that a server can read one airport without the rest: a list of the
airports, and each airport compressed by itself. Not a byte of the data was changed or left out. So
\`$name\` is also its complete source, and X-Plane's \`apt.dat\` comes out of it again as it was ($bytes bytes, SHA-256
\`$orig\`). With Python 3.8 or newer:

\`\`\`bash
python3 airports.py --unpack $name apt.dat
\`\`\`

The text at the top of \`airports.py\` describes the format.

## How to use it

A server downloads \`$name\` by itself, after an administrator has accepted the licence. For a server without internet
access, see ["Airports for the sweatbox"](https://github.com/renorris/openfsd/blob/dev/docs/operations.md#airports-for-the-sweatbox).
README
(cd "$out" && for f in "$name" COPYING README.md airports.py; do printf '%s  %s\n' "$(sha <"$f")" "$f"; done) >"$out/SHA256SUMS"
cat <<HOW
$out: $name ($size bytes), COPYING, README.md, airports.py, SHA256SUMS

To publish (once; nothing is ever changed in $tag: other data gets a new number):

  # a tag on a commit outside every branch, so that no version is counted from it
  git tag $tag "\$(git commit-tree -m 'airport data, no version of openfsd' HEAD:third_party/xplane-airports)"
  git push origin $tag
  # a pre-release, so that it never is GitHub's "latest"
  gh release create $tag "$out/$name" "$out/COPYING" "$out/README.md" "$out/airports.py" "$out/SHA256SUMS" \\
    --verify-tag --prerelease --latest=false --title "$title" --notes-file "$out/README.md"
HOW
