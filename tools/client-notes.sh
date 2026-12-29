#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# The openfsd client's lines of a release's notes: one per system, for the
# files that are there and no others (release.yml), and its adapters':
#   tools/client-notes.sh DIST
set -eu
dist=$1
line() { [ ! -f "$dist/$2" ] || printf -- '- openfsd client for %s: `%s`\n' "$1" "$2"; }
line Windows openfsd-client-setup-windows-x86_64.exe
line macOS openfsd-client-macos.dmg
line "Linux (x86_64)" openfsd-client-linux-x86_64.tar.gz
line "Linux (aarch64)" openfsd-client-linux-aarch64.tar.gz
[ ! -f "$dist/openfsd-adapters.manifest" ] ||
    printf '\nIt gets the adapters (`openfsd-adapter-*`) by itself: for vPilot, xPilot, swift, EuroScope, vatSys and VRC on Windows, and for xPilot on macOS.\n'
