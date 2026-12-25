#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# What tests/gui/windows.ps1 needs, built here and put in DIR to copy to a
# Windows computer: the client's installer, a server, and a release tree with
# an adapter list signed by a key made for this run. Adapters are the fake
# one (fake-adapter.c) for all six clients, finished packages, or exactly the
# zips that tools/adapters-build.sh left in its directory (or a CI run's, or
# a release's):
#
#   tests/gui/windows-pack.sh DIR [ID=DIRECTORY-OF-A-BUILT-ADAPTER]...
#   tests/gui/windows-pack.sh DIR --from DIRECTORY
#
# Needs mingw-w64, makensis and python3.
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
dir=${1:?usage: tests/gui/windows-pack.sh DIR [ID=DIRECTORY]... | DIR --from DIRECTORY}
shift
from=
if [ "${1:-}" = --from ]; then from=$(cd "${2:?--from DIRECTORY}" && pwd); fi
cd "$here"
list=openfsd-adapters.manifest
if [ -n "$from" ]; then # as they were built
    while read -r _ _ _ _ zip sha size; do
        [ "$(shasum -a 256 "$from/$zip" | cut -d' ' -f1) $(wc -c <"$from/$zip" | tr -d ' ')" = "$sha $size" ] ||
            { echo "windows-pack.sh: $zip is not the file its list names" >&2; exit 1; }
    done < <(grep '^adapter ' "$from/$list")
fi
v=v2.0.0-test.1
rm -rf "$dir"
mkdir -p "$dir/www/download/$v" "$dir/pk"
dir=$(cd "$dir" && pwd)
www=$dir/www/download/$v
# an object keeps the version it was built with: build those again, now and by the next make
forget_version() {
    local f
    for f in $(grep -rl OPENFSD_VERSION src); do
        case $f in
        *.c) rm -f "build/win/${f%.c}.o" ;;
        *.h) { grep -rlF --include='*.d' "$f" build/win || true; } | sed 's/\.d$/.o/' | xargs rm -f ;;
        esac
    done
}
[ ! -d build/win ] || forget_version
trap forget_version EXIT
make -j3 VERSION=$v client-windows windows build/release-sign
unset OPENFSD_RELEASE_SIGNING_KEY
tools/client-dist.sh windows-x86_64 $v openfsd-client.exe "$dir/pk/dist" >/dev/null 2>&1
cp "$dir/pk/dist/openfsd-client-setup-windows-x86_64.exe" "$dir/setup.exe"
cp openfsd.exe "$dir/openfsd.exe"
x86_64-w64-mingw32-gcc -std=c99 -Wall -Wextra -Werror -O2 -s -mwindows -o "$dir/pk/fake.exe" tests/gui/fake-adapter.c
eval "$(build/release-sign keygen | awk '$1 == "secret" { print "sec=" $2 } $1 == "public" { print "pub=" $2 }')"
echo "$pub" >"$dir/key.txt"
echo '[]' >"$dir/www/releases"
if [ -n "$from" ]; then
    cp "$from"/*.zip "$www/"
    grep -E '^(adapter|supports|builds) ' "$from/$list" >"$dir/pk/lines"
else for id in vpilot xpilot swift euroscope vatsys vrc; do
    d=$dir/pk/$id
    mkdir "$d"
    real=
    for a in "$@"; do [ "${a%%=*}" != "$id" ] || real=${a#*=}; done
    prog=openfsd-$id.exe
    [ "$id" != vpilot ] || prog=OpenfsdVpilot.exe
    if [ -n "$real" ]; then cp -R "$real/." "$d/"; else cp "$dir/pk/fake.exe" "$d/$prog"; cp LICENSE "$d/LICENSE.txt"; fi
    python3 -I tools/adapter-check.py dir "$d" "$id"
    z=openfsd-adapter-$id-windows-x86_64.zip
    python3 -I tools/adapter-check.py pack "$d" "$www/$z"
    echo "adapter $id windows-x86_64 0.0.1 $z $(python3 -I -c 'import hashlib,sys
d=open(sys.argv[1],"rb").read()
print(hashlib.sha256(d).hexdigest(),len(d))' "$www/$z")"
done >"$dir/pk/lines"; fi
build/release-sign adapters "$v" "$dir/pk/lines" >"$www/$list"
OPENFSD_RELEASE_SIGNING_KEY=$sec build/release-sign sign "$www/$list" >"$www/$list.sig"
rm -rf "$dir/pk"
cp tests/gui/windows.ps1 "$dir/"
ls -l "$dir"
