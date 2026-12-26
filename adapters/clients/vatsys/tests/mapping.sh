#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The translation's tests, with stand-ins for vatSys's types: no client code runs. From anywhere:
#   tests/mapping.sh MANAGED_DIR [WORK_DIR]      (MANAGED_DIR: adapters/managed of a checkout)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
managed=$(cd "$1" && pwd)
work=${2:-$(mktemp -d)}
mkdir -p "$work"
. "$managed/dotnet.sh"
make -s -C "$managed/../.." build/gen/text/cs/{adapters,vatsys}.cs # the words of locale/
"$DOTNET" build "$here/mapping/mapping.csproj" -c Release -nologo -v:quiet -p:OpenfsdManaged="$managed" \
    -p:BaseIntermediateOutputPath="$work/obj/" -p:MSBuildProjectExtensionsPath="$work/obj/" -p:OutputPath="$work/bin/"
"$DOTNET" "$work/bin/mapping.dll"
