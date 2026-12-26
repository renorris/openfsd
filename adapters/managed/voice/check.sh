#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Do the hooks in the voice engine fit a client's files? adapters/managed/voice/check.sh CLIENT_DIR [WORK_DIR]
# CLIENT_DIR: where the unpacked client has its GeoVR.*.dll. Nothing of it is run.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
bin=$(cd "$1" && pwd)
work=${2:-$(mktemp -d)}
mkdir -p "$work"
work=$(cd "$work" && pwd)
. "$here/../dotnet.sh"
bash "$here/standin.sh" "$work/standin"
"$DOTNET" build "$here/check/check.csproj" -c Release -nologo -v:quiet -clp:NoSummary -p:ImportDirectoryBuildProps=false \
    -p:BaseIntermediateOutputPath="$work/check/obj/" -p:MSBuildProjectExtensionsPath="$work/check/obj/" -p:OutputPath="$work/check/bin/"
"$DOTNET" "$work/check/bin/check.dll" "$bin" "$work/standin" "$here"
