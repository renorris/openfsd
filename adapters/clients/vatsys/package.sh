#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The vatSys adapter, ready to ship: adapters/clients/vatsys/package.sh OUTDIR VERSION
# OUTDIR (empty or not there yet) gets exactly the files to ship. Needs the .NET SDK 8 or later (set DOTNET, or
# `dotnet` in the PATH or ~/.dotnet) and mingw-w64 (i686) for the network library, or OPENFSD_ADAPTER_LIB=FILE
# with a built x86 openfsd_adapter.dll. No file of vatSys is needed: the glue is compiled against standin/, which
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

work=$root/build/managed/vatsys-standin
rm -rf "$work"
mkdir -p "$work"
"$DOTNET" build "$here/standin/RossCarlson.Vatsim.Network.csproj" -c Release -nologo -v:quiet -p:ImportDirectoryBuildProps=false \
    -p:BaseIntermediateOutputPath="$work/obj/" -p:MSBuildProjectExtensionsPath="$work/obj/" -p:OutputPath="$work/bin/"

bash "$root/adapters/managed/voice/standin.sh" "$work/voice"

export VatsysNetwork=$work/bin VoiceStandIn=$work/voice
more=()
[ -z "${OPENFSD_ADAPTER_LIB:-}" ] || more=(--lib "$OPENFSD_ADAPTER_LIB")
# VATSYS_TEST_MODULE: tests/build.sh, never for a package.
[ -z "${VATSYS_TEST_MODULE:-}" ] || more+=(--test-module "$VATSYS_TEST_MODULE" --symbols)
"$root/adapters/managed/build.sh" --id vatsys --glue "$here/glue/vatsys.csproj" --arch x86 --version "$2" --out "$out" ${more[@]+"${more[@]}"}
