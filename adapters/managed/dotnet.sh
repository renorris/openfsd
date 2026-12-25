#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Sourced: sets DOTNET to a dotnet that has an SDK. $DOTNET if set, else the first of `dotnet` and
# ~/.dotnet/dotnet whose --list-sdks prints something (a runtime alone has none).
if [ -z "${DOTNET:-}" ]; then
    for d in dotnet "$HOME/.dotnet/dotnet"; do
        if command -v "$d" >/dev/null 2>&1 && [ -n "$("$d" --list-sdks 2>/dev/null)" ]; then
            DOTNET=$d
            break
        fi
    done
fi
if [ -z "${DOTNET:-}" ]; then
    echo "no .NET SDK found (looked for dotnet and ~/.dotnet/dotnet; set DOTNET to one): https://dot.net" >&2
    exit 1
fi
export DOTNET DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
# MSBuild takes an environment variable for a property of that name: a release's VERSION (v2.1.0) would be every
# project's, and with its v it is none that NuGet accepts. --version says which one an adapter gets.
unset VERSION
