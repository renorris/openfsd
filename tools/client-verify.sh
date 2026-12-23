#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Check a packaged client's signed manifest against the public key compiled
# into the client (src/gui/update_key.h) and the files it names (the client's
# and its adapters'), as an installed client will:
# tools/client-verify.sh DIST PLATFORM.
set -eu
dist=$1 plat=$2
here=$(cd "$(dirname "$0")/.." && pwd)
pub=${CLIENT_VERIFY_KEY:-$(sed -n 's/^ \* \([A-Za-z0-9+/]\{43\}=\)$/\1/p' "$here/src/gui/update_key.h")} # a test key
[ -n "$pub" ] || { echo "client-verify: no public key in src/gui/update_key.h" >&2; exit 1; }
m="$dist/openfsd-client-$plat.manifest"
"${RELEASE_SIGN:-$here/build/release-sign}" verify "$m" "$m.sig" "$pub"
# check PLATFORM FILE SHA256 SIZE
check() {
    [ "$1" = "$plat" ] || { echo "client-verify: $2 is for $1" >&2; exit 1; }
    f="$dist/$2"
    if command -v sha256sum >/dev/null; then sum=$(sha256sum "$f" | cut -d' ' -f1); else sum=$(shasum -a 256 "$f" | cut -d' ' -f1); fi
    [ "$sum" = "$3" ] || { echo "client-verify: $2 does not match its manifest" >&2; exit 1; }
    [ "$(wc -c <"$f" | tr -d ' ')" = "$4" ] || { echo "client-verify: $2 has the wrong size" >&2; exit 1; }
    echo "client-verify: $2 ok"
}
# shellcheck disable=SC2046 # the asset line is four words
check $(sed -n 's/^asset //p' "$m")
# adapter lines: ID PLATFORM FILE SHA256 SIZE
sed -n 's/^adapter [^ ]* //p' "$m" | while read -r p f s n; do check "$p" "$f" "$s" "$n"; done
if [ -n "${CLIENT_VERIFY_ADAPTERS:-}" ]; then
    for id in $CLIENT_VERIFY_ADAPTERS; do
        grep -q "^adapter $id $plat " "$m" || { echo "client-verify: the manifest names no $id adapter" >&2; exit 1; }
    done
fi
