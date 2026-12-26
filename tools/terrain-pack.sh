#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# tools/terrain-pack.sh TERRAIN.BIN [OUTDIR]: openfsd-terrain.bin.gz, the only
# file of the release that holds terrain (docs/install.md, "Terrain").
#
# Every server fetches it once, not with each update, so it is in no bundle
# and has a release of its own: the tag is TERRAIN_TAG in install.sh.
# The input is what tools/terrain.py makes. It has to have the SHA-256 that
# install.sh expects, or no server would take it. The same gzip makes the same
# bytes from it every time; servers check what is inside, so another gzip's
# bytes are as good.
#
# This publishes nothing. It prints the commands that do.
set -eu
[ $# -ge 1 ] || { echo "usage: tools/terrain-pack.sh TERRAIN.BIN [OUTDIR]" >&2; exit 2; }
in=$1 out=${2:-dist/terrain}
here=$(cd "$(dirname "$0")/.." && pwd)
pin() { sed -n "s/^ *$1=\([a-z0-9.-]*\).*/\1/p" "$here/install.sh"; } # from terrain_pin()
tag=$(pin TERRAIN_TAG) name=$(pin T_NAME) want=$(pin T_SHA)
[ -n "$tag" ] && [ -n "$name" ] && [ -n "$want" ] || { echo "terrain-pack: install.sh does not say which file it expects" >&2; exit 1; }
sha() { if command -v sha256sum >/dev/null; then sha256sum; else shasum -a 256; fi | cut -d' ' -f1; }

sum=$(sha <"$in")
[ "$sum" = "$want" ] || { echo "terrain-pack: $in ($sum) is not the file install.sh expects ($want)" >&2; exit 1; }
mkdir -p "$out"
gzip -n -9 -c <"$in" >"$out/$name.part"
[ "$(gzip -dc <"$out/$name.part" | sha)" = "$sum" ] || { echo "terrain-pack: $name does not unpack to $in" >&2; exit 1; }
mv "$out/$name.part" "$out/$name"
cat >"$out/notes.md" <<NOTES
The heights of the whole earth, for openfsd servers: hills block radio in the voice system.
This release holds only this data. It is not a version of openfsd.

A server installed with \`install.sh\` fetches the file by itself. For Docker, Windows and macOS see
["Terrain" in the installation guide](https://github.com/renorris/openfsd/blob/dev/docs/install.md#terrain).

SHA-256 of the unpacked file: \`$sum\`

Made by \`tools/terrain.py\` from GMTED2010, which is in the public domain. Credit: U.S. Geological Survey.
NOTES
cat <<HOW
$out/$name: $(($(wc -c <"$out/$name"))) bytes, unpacked $(($(wc -c <"$in")))

To publish (once; nothing is ever changed in $tag: other data gets a new number):

  # a tag on a commit outside every branch, so that no version is counted from it
  git tag $tag "\$(git commit-tree -m 'terrain data, no version of openfsd' HEAD:third_party/gmted2010)"
  git push origin $tag
  # a pre-release, so that it never is GitHub's "latest"
  gh release create $tag "$out/$name" --verify-tag --prerelease --latest=false \\
    --title "Terrain data ${tag#terrain-}" --notes-file "$out/notes.md"
HOW
