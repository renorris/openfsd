# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

<#
.SYNOPSIS
  Builds the openfsd vPilot adapter (Windows, .NET SDK 8 or later; no Visual Studio needed).

.DESCRIPTION
  Restores the pinned NuGet packages in locked mode (packages.lock.json), builds the launcher
  and the adapter for .NET Framework 4.7.2 / x86 (vPilot's runtime and bitness), and puts them
  in -Out together with liblink's 32-bit DLL (from `make liblink-windows`:
  build/liblink-win32/link.dll). -Test adds the test-only synthetic simulator and the test driver.

.EXAMPLE
  .\build.ps1 -LinkDll ..\..\build\liblink-win32\link.dll
  .\build.ps1 -LinkDll C:\work\bin\link.dll -Test -Out C:\work\adapter
#>
param(
    [Parameter(Mandatory = $true)][string]$LinkDll,
    [string]$Out = (Join-Path $PSScriptRoot "out"),
    [switch]$Test,
    # Re-resolve the pinned versions and rewrite packages.lock.json (only when changing a version).
    [switch]$UpdateLock
)
$ErrorActionPreference = "Stop"
# relative paths are the caller's, not this script's directory
$LinkDll = (Resolve-Path $LinkDll).Path
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$env:DOTNET_CLI_TELEMETRY_OPTOUT = "1"
$env:DOTNET_NOLOGO = "1"

$projects = @("src\Openfsd.Vpilot.Launcher\Openfsd.Vpilot.Launcher.csproj")
if ($Test) {
    $projects += "tests\Openfsd.Vpilot.TestSim\Openfsd.Vpilot.TestSim.csproj"
    $projects += "tests\Openfsd.Vpilot.TestDriver\Openfsd.Vpilot.TestDriver.csproj"
}

Push-Location $PSScriptRoot
try {
    foreach ($p in $projects) {
        if ($UpdateLock) { dotnet restore $p --force-evaluate } else { dotnet restore $p --locked-mode }
        if ($LASTEXITCODE -ne 0) { throw "restore failed: $p" }
        dotnet build $p -c Release --no-restore -nologo -v:minimal
        if ($LASTEXITCODE -ne 0) { throw "build failed: $p" }
    }
    New-Item -ItemType Directory -Force $Out | Out-Null
    Copy-Item "src\Openfsd.Vpilot.Launcher\bin\Release\*" $Out -Recurse -Force
    Copy-Item $LinkDll (Join-Path $Out "link.dll") -Force
    if ($Test) {
        Copy-Item "tests\Openfsd.Vpilot.TestSim\bin\Release\Openfsd.Vpilot.TestSim.dll" $Out -Force
        Copy-Item "tests\Openfsd.Vpilot.TestSim\flight.txt" (Join-Path $Out "testsim-flight.txt") -Force
        $drv = Join-Path $Out "driver"
        New-Item -ItemType Directory -Force $drv | Out-Null
        Copy-Item "tests\Openfsd.Vpilot.TestDriver\bin\Release\*" $drv -Recurse -Force
    }
    Get-ChildItem $Out -File | Select-Object Name, Length | Format-Table -AutoSize
}
finally {
    Pop-Location
}
