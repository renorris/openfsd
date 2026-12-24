#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Writes build/managed/harmony/Openfsd.Harmony.dll, the adapters' own copy of Harmony (Program.cs says
# why). The same input gives the same file. Needs the .NET SDK 8 or later.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
. "$here/../dotnet.sh"
mkdir -p "$root/build/managed/harmony"
"$DOTNET" restore "$here/OwnHarmony.csproj" --locked-mode -v:quiet
"$DOTNET" build "$here/OwnHarmony.csproj" -c Release --no-restore -nologo -v:quiet -p:OwnHarmonyOut="$root/build/managed/harmony/Openfsd.Harmony.dll"
