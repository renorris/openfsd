#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The xPilot adapter for macOS, ready to ship: adapters/clients/xpilot/macos/package.sh OUTDIR VERSION
# OUTDIR (empty or not there yet) gets exactly the files to ship. Needs what adapters/coreclr/build.sh says. No file of
# xPilot is needed: the glue is compiled against standin/, which has declarations and no code. tests/real.py needs
# another build: --driver adapters/clients/xpilot/macos/tests/Driver.cs after VERSION, never for a package.
set -euo pipefail
[ $# -ge 2 ] || { echo "usage: package.sh OUTDIR VERSION" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
out=$1 version=$2
shift 2
[ $# -gt 0 ] || [ -z "$(ls -A "$out" 2>/dev/null)" ] || { echo "package.sh: $out is not empty" >&2; exit 2; }
. "$root/adapters/managed/dotnet.sh"
work=$root/build/coreclr/xpilot-standin
rm -rf "$work"
for lib in xPilot AFV.Sdk.Net; do
    "$DOTNET" build "$here/standin/standin.ilproj" -c Release -nologo -v:quiet -p:StandIn="$lib" \
        -p:BaseIntermediateOutputPath="$work/$lib/" -p:MSBuildProjectExtensionsPath="$work/$lib/" -p:OutputPath="$work/bin/"
done
also=() # what both xPilots have
for f in conf follow ground talk; do also+=(--also "$here/../native/$f.c"); done
members=$root/adapters/coreclr/tools/members/members.csproj
"$DOTNET" build "$members" -c Release -nologo -v:quiet -p:BaseIntermediateOutputPath="$work/members-obj/" \
    -p:MSBuildProjectExtensionsPath="$work/members-obj/" -p:OutputPath="$work/members/"
"$root/adapters/coreclr/build.sh" --id xpilot --native "$here/native" "${also[@]}" \
    --glue "$here/glue/xpilot.csproj" --assemblies "$work/bin" --out "$out" --version "$version" "$@"

# xPilot has only the parts of .NET that it uses itself. uses.txt was compared with it: a glue that needs something else
# (after a change, or from another compiler) could fail in the middle of a flight.
case " $* " in *" --driver "*) exit 0 ;; esac
DOTNET_ROLL_FORWARD=Major "$DOTNET" "$work/members/members.dll" --list "$out/Openfsd.Adapter.xpilot.dll" >"$work/uses.txt"
if ! diff <(grep -v '^#' "$here/uses.txt") "$work/uses.txt" >"$work/uses.diff"; then
    echo "package.sh: the glue uses other parts of .NET or xPilot than uses.txt says. On a Mac with xPilot: tests/fits.sh --write" >&2
    head -20 "$work/uses.diff" >&2
    exit 1
fi
