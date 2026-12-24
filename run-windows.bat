@REM SPDX-FileCopyrightText: 2026 Reese Norris
@REM SPDX-License-Identifier: MIT

@echo off
rem An openfsd server on Windows. Put this file in a folder of its own, or in the
rem folder of your older openfsd, and start it by double click.
rem
rem  - The first time it gets the server program, openfsd.exe, from GitHub and
rem    checks it. For a newer version later: delete openfsd.exe, start this again.
rem  - The database is openfsd.db in this folder. One written by an older openfsd
rem    is converted; the old file is kept beside it, unchanged.
rem  - What you add is passed on: run-windows.bat --http 127.0.0.1:8000
rem
rem To stop the server: Ctrl-C, or close the window.
setlocal
cd /d "%~dp0"
title openfsd
if not exist "openfsd.exe" (
    set "OPENFSD_SELF=%~f0"
    powershell -NoProfile -ExecutionPolicy Bypass -Command "$t = Get-Content -LiteralPath $env:OPENFSD_SELF -Raw; Invoke-Expression $t.Substring($t.LastIndexOf('#powershell#'))"
)
if not exist "openfsd.exe" (
    pause
    exit /b 1
)
"%~dp0openfsd.exe" --db "%~dp0openfsd.db" %*
if not "%errorlevel%"=="0" (
    echo.
    echo openfsd has stopped; the reason is above.
    pause
    exit /b 1
)
exit /b 0

#powershell#
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$name = 'openfsd-windows-x86_64.exe'
try {
    Write-Host 'Getting the server program from GitHub (only the first time) ...'
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $all = Invoke-RestMethod -UseBasicParsing 'https://api.github.com/repos/renorris/openfsd/releases?per_page=100'
    # the newest release; before the first one, the newest release candidate; before that, the newest development build
    $rel = $all | ForEach-Object { $_ } | Where-Object { -not $_.draft -and $_.assets.name -contains $name } | Sort-Object `
        @{ e = { if (-not $_.prerelease) { 0 } elseif ($_.tag_name -notmatch '[.-]dev\.\d+$') { 1 } else { 2 } } }, `
        @{ e = { [version]($_.tag_name -replace '^v' -replace '-.*') }; Descending = $true }, `
        @{ e = { [datetime]$_.published_at }; Descending = $true } | Select-Object -First 1
    if (-not $rel) { throw 'there is no release with a server for Windows' }
    $from = 'https://github.com/renorris/openfsd/releases/download/' + $rel.tag_name + '/'
    Invoke-WebRequest -UseBasicParsing ($from + $name) -OutFile 'openfsd.exe.part'
    Invoke-WebRequest -UseBasicParsing ($from + 'SHA256SUMS') -OutFile 'openfsd.exe.sums'
    $want = (Get-Content 'openfsd.exe.sums' | Where-Object { $_ -match ('^[0-9a-f]{64} [ *]' + [regex]::Escape($name) + '$') }) -replace ' .*'
    if (-not $want -or (Get-FileHash 'openfsd.exe.part' -Algorithm SHA256).Hash -ne $want) { throw 'the file that arrived is damaged' }
    Move-Item 'openfsd.exe.part' 'openfsd.exe'
    Write-Host ('This is openfsd ' + $rel.tag_name + '. Windows may ask whether it may use the network: allow it, or nobody can connect.')
    Write-Host ''
} catch {
    Write-Host ('That did not work: ' + $_.Exception.Message)
    Write-Host 'Start this file again to try once more. Or do it by hand: download'
    Write-Host ('  ' + $name + '  from  https://github.com/renorris/openfsd/releases')
    Write-Host 'into this folder, rename it to  openfsd.exe  and start this file again.'
} finally {
    Remove-Item 'openfsd.exe.part', 'openfsd.exe.sums' -ErrorAction SilentlyContinue
}
