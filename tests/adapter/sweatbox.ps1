# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
<#
Opens and uses the sweatbox's window of the client adapters, in sample programs of our own:

    powershell -ExecutionPolicy Bypass -File sweatbox.ps1 [-NoServer]

tests/adapter/sweatbox-pack.sh made the folder this is in, and says more. Needs a desktop that nobody uses
meanwhile, and no rights. -NoServer: with the stand-in library only, as with a pack that has no server.
What happened is in out\: log.txt, and for every case its pictures and logs. The exit code is 0 when every
check passed.
#>
param([switch]$NoServer)
if (-not (Test-Path (Join-Path $PSScriptRoot "openfsd.exe"))) { $NoServer = $true }
$ErrorActionPreference = "Stop"
$dir = $PSScriptRoot
$out = Join-Path $dir "out"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory $out | Out-Null
Add-Type -AssemblyName System.Drawing
$bad = 0

function Note($t) { Write-Host $t; Add-Content -Encoding UTF8 (Join-Path $out "log.txt") $t }
function Run($name, $exe, $arguments) {
    $ErrorActionPreference = "Continue" # a line on the error output is not the end
    Note "== $name"
    & $exe @arguments 2>&1 | ForEach-Object { Note "$_" }
    if ($LASTEXITCODE -ne 0) { $script:bad++; Note "== $name FAILED ($LASTEXITCODE)" }
}
# The pictures and logs of every case, small enough to send.
function Collect($from, $name) {
    if (-not (Test-Path $from)) { return }
    Get-ChildItem $from -Directory | ForEach-Object {
        $to = Join-Path $out "$name-$($_.Name)"
        New-Item -ItemType Directory -Force $to | Out-Null
        Get-ChildItem $_.FullName -File | Where-Object { $_.Extension -in ".log", ".txt", ".json" -and $_.Length -gt 0 -and $_.Length -lt 1000000 } | Copy-Item -Destination $to
        Get-ChildItem $_.FullName -Filter *.bmp | ForEach-Object {
            $b = [System.Drawing.Image]::FromFile($_.FullName)
            $b.Save((Join-Path $to ($_.BaseName + ".png")), [System.Drawing.Imaging.ImageFormat]::Png)
            $b.Dispose()
        }
    }
}

$v = [Environment]::OSVersion.Version
Add-Type -Namespace W -Name U -MemberDefinition '[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);'
Note ("Windows {0}, screen {1} x {2}" -f $v, [W.U]::GetSystemMetrics(0), [W.U]::GetSystemMetrics(1))

foreach ($arch in "x86", "x64") {
    $run = Join-Path $dir "native\$arch\run.exe"
    $state = Join-Path $dir "native\$arch\state"
    if (Test-Path $state) { Remove-Item -Recurse -Force $state }
    Run "native $arch, stand-in library" $run @("sweatbox")
    if (-not $NoServer) { Run "native $arch, a server" $run @("server", (Join-Path $dir "openfsd.exe"), (Join-Path $dir "files")) }
    Collect $state "native-$arch"
}
Note $(if ($bad) { "FAILED: $bad" } else { "passed" })
exit $(if ($bad) { 1 } else { 0 })
