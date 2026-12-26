#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The vPilot adapter, ready to ship: adapters/clients/vpilot/package.sh OUTDIR VERSION
# OUTDIR (empty or not there yet) gets exactly the files to ship. Needs the .NET SDK 8 or later (set DOTNET, or
# `dotnet` in the PATH or ~/.dotnet) and mingw-w64 (i686) for the network library, or OPENFSD_ADAPTER_LIB=FILE
# with a built x86 openfsd_adapter.dll. No file of vPilot is needed: the glue is compiled against standin/, which
# has declarations and no code. JOBS sets make's jobs (3).
set -euo pipefail
[ $# = 2 ] || { echo "usage: package.sh OUTDIR VERSION" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
mkdir -p "$1"
out=$(cd "$1" && pwd)
[ -z "$(ls -A "$out")" ] || { echo "package.sh: $out is not empty" >&2; exit 2; }
. "$root/adapters/managed/dotnet.sh"
cd "$root" # its NuGet settings, not those of where this was started

work=$root/build/managed/vpilot-standin
rm -rf "$work"
mkdir -p "$work"
for lib in vPilot abacus Microsoft.FlightSimulator.SimConnect; do
    "$DOTNET" build "$here/standin/standin.ilproj" -c Release -nologo -v:quiet -p:StandIn="$lib" \
        -p:BaseIntermediateOutputPath="$work/$lib/" -p:MSBuildProjectExtensionsPath="$work/$lib/" -p:OutputPath="$work/bin/"
done

bash "$root/adapters/managed/voice/standin.sh" "$work/voice"

export VpilotStandIn=$work/bin VoiceStandIn=$work/voice
more=()
[ -z "${OPENFSD_ADAPTER_LIB:-}" ] || more=(--lib "$OPENFSD_ADAPTER_LIB")
# VPILOT_TEST_MODULE: tests/build.sh, never for a package.
[ -z "${VPILOT_TEST_MODULE:-}" ] || more+=(--test-module "$VPILOT_TEST_MODULE" --symbols)
"$root/adapters/managed/build.sh" --id vpilot --program OpenfsdVpilot --glue "$here/glue/vpilot.csproj" --arch x86 \
    --version "$2" --out "$out" ${more[@]+"${more[@]}"}
