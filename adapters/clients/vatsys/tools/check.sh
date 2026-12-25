#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Does the glue fit this vatSys? tools/check.sh VATSYS_BIN MANAGED_DIR [WORK_DIR]
# VATSYS_BIN: the bin directory of an unpacked vatSys. Nothing of it is run. MANAGED_DIR: adapters/managed.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$1" && pwd)
managed=$(cd "$2" && pwd)
work=${3:-$(mktemp -d)}
mkdir -p "$work"
. "$managed/dotnet.sh"
one() {
    "$DOTNET" build "$1" -c Release -nologo -v:quiet -p:ImportDirectoryBuildProps=false -p:BaseIntermediateOutputPath="$work/$2/obj/" \
        -p:MSBuildProjectExtensionsPath="$work/$2/obj/" -p:OutputPath="$work/$2/bin/" >"$work/$2.log" || { cat "$work/$2.log" >&2; exit 1; }
}
one "$here/../standin/RossCarlson.Vatsim.Network.csproj" standin
one "$here/check/check.csproj" check
"$DOTNET" "$(ls "$work"/check/bin/check.dll "$work"/check/bin/*/check.dll 2>/dev/null | head -1)" "$bin" "$work/standin/bin/RossCarlson.Vatsim.Network.dll" "$here/../glue"
