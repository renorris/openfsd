#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The stand-ins for the clients' voice libraries, to compile a glue against: adapters/managed/voice/standin.sh OUTDIR
# (absolute). No file of a client is needed, and none of these is ever shipped.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/../dotnet.sh"
mkdir -p "$1"
for part in Shared Connection Engine; do
    "$DOTNET" build "$here/standin/standin.csproj" -c Release -nologo -v:quiet -clp:NoSummary -p:StandIn=$part -p:ImportDirectoryBuildProps=false \
        -p:BaseIntermediateOutputPath="$1/obj/$part/" -p:MSBuildProjectExtensionsPath="$1/obj/$part/" -p:OutputPath="$1/"
done
