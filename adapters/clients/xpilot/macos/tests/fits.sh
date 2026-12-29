#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Does an adapter fit the xPilot that it is for? Without running that:
#
#   adapters/clients/xpilot/macos/tests/fits.sh [--write] ADAPTER_DIR TEST_BUILD_DIR [xPilot.app]
#
# - what the glue uses has to be in the client, on both kinds of processor (a program that is one file has only the
#   parts of .NET that it uses itself);
# - standin/ has to say what the client's libraries say;
# - uses.txt has to list what the glue uses: ../package.sh compares it, where there is no xPilot.
# --write writes the last two anew. The directories are from ../package.sh, the second one with tests/Driver.cs, which
# uses more than the adapter itself. For a new version of xPilot: put its SHA-256 and version into native/product.c and
# supports, then run this and real.py.
# The client's libraries are unpacked into a temporary directory and removed again. Needs the .NET SDK 10.
set -euo pipefail
write=0
[ "${1:-}" != --write ] || { write=1; shift; }
[ $# -ge 2 ] || { echo "usage: fits.sh [--write] ADAPTER_DIR TEST_BUILD_DIR [xPilot.app]" >&2; exit 2; }
adapter=$(cd "$1" && pwd) tested=$(cd "$2" && pwd) app=${3:-/Applications/xPilot.app}
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../.." && pwd)
. "$root/adapters/managed/dotnet.sh"
export DOTNET_ROLL_FORWARD=Major
t=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$t"' EXIT
mkdir "$t/client"
tool() { # PROJECT
    "$DOTNET" build "$root/$1" -c Release -nologo -v:quiet -p:BaseIntermediateOutputPath="$t/$2-obj/" \
        -p:MSBuildProjectExtensionsPath="$t/$2-obj/" -p:OutputPath="$t/$2/" >"$t/$2.log" || { cat "$t/$2.log" >&2; exit 1; }
}
tool adapters/coreclr/tools/members/members.csproj members &
tool adapters/clients/vpilot/tools/refgen/refgen.csproj refgen &
python3 -I "$root/adapters/coreclr/tools/bundle.py" "$app/Contents/MacOS/xPilot" "$t/client"
wait
dll=Openfsd.Adapter.xpilot.dll bad=0
for d in "$adapter" "$tested"; do
    "$DOTNET" "$t/members/members.dll" "$d/$dll" "$t/client/arm64" "$t/client/x86_64" || bad=1
done
[ $bad = 0 ] || exit 1
same() { # FILE OURS: what it is now, and the file here
    if [ $write = 1 ]; then cp "$1" "$here/../$2"
    elif ! diff "$here/../$2" "$1" >"$t/diff"; then
        echo "fits: $2 is not what it should be:"
        head -20 "$t/diff"
        bad=1
    fi
}
{ echo "# What the glue uses of .NET and xPilot, all of which is in the xPilot of supports. From tests/fits.sh --write."
  "$DOTNET" "$t/members/members.dll" --list "$adapter/$dll"; } >"$t/uses.txt"
same "$t/uses.txt" uses.txt
for lib in xPilot AFV.Sdk.Net; do
    "$DOTNET" "$t/refgen/refgen.dll" declare "$tested/$dll" "$t/client/arm64" "$lib" >"$t/$lib.il"
    same "$t/$lib.il" "standin/$lib.il"
done
[ $bad = 0 ] && echo "fits: ok"
exit $bad
