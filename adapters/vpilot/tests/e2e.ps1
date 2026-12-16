# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

<#
.SYNOPSIS
  TEST ONLY: one end-to-end run of the vPilot adapter against a local openfsd test server.

.DESCRIPTION
  Runs as the (non-admin) user whose desktop shows vPilot, in the dedicated Windows test VM only
  (see docs/adapters.md, "Testing"). It:
    1. starts a fresh openfsd test server on loopback (v2 on UDP 6810, no plaintext FSD listener);
    2. prefiles a flight plan for VPT123 through the HTTP API;
    3. starts vPilot through the launcher with the synthetic simulator (OPENFSD_VPILOT_TEST=1) and
       connects it as VPT123 through vPilot's own Connect dialog (UI Automation);
    4. joins three scripted FSD clients through `openfsd link` (other v2 sessions): a pilot PRB1,
       a controller BOS_APP and a second pilot also labelled VPT123 (the duplicate-label case);
    5. exchanges private and frequency text both ways, has the controller fetch and amend the
       flight plan, reads vPilot's message pane and aircraft list, records connections;
    6. kills the server, restarts it on the same database, and checks the session resumed;
    7. disconnects vPilot through its UI and checks that others saw the logoff.
  Everything lands in -Out; tests/e2e-check.py evaluates it.

.EXAMPLE
  .\e2e.ps1 -Adapter C:\work\adapter -Server C:\work\server -Out C:\work\e2e\run1
#>
param(
    [Parameter(Mandatory = $true)][string]$Adapter,
    [Parameter(Mandatory = $true)][string]$Server,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Join = "",
    [string]$VpilotPassword = "testpass-1234",
    [string]$AdminPassword = ""
)
$ErrorActionPreference = "Stop"
$drv = Join-Path $Adapter "driver\Openfsd.Vpilot.TestDriver.exe"
$exe = Join-Path $Server "openfsd.exe"
$state = Join-Path $env:APPDATA "openfsd-vpilot"
New-Item -ItemType Directory -Force $Out | Out-Null
$cue = Join-Path $Out "cue"
New-Item -ItemType Directory -Force $cue | Out-Null
function Note($s) { $l = "{0:HH:mm:ss.fff} [{1}] {2}" -f (Get-Date), [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(), $s; Write-Host $l; Add-Content (Join-Path $Out "e2e.log") $l }
function Cue($name) { Set-Content (Join-Path $cue $name) "x"; Note "cue $name" }
function Drv { $o = & $drv @args 2>&1 | Out-String; Note ("driver " + ($args -join " ") + ":`n" + $o.TrimEnd()); $o }
function Shot($name) { & $drv shot (Join-Path $Out "$name.png") | Out-Null }

function Start-Server {
    $p = Start-Process $exe -WorkingDirectory $Server -WindowStyle Hidden -PassThru -ArgumentList @(
        "--db", (Join-Path $Server "openfsd.db"), "--v2-listen", "127.0.0.1:6810", "--v2-public-host", "127.0.0.1",
        "--fsd-legacy", "off", "--http", "127.0.0.1:8000", "--v2-logins-per-min", "0",
        "--log-file", (Join-Path $Server "server.log"))
    for ($i = 0; $i -lt 50; $i++) {
        try { Invoke-RestMethod http://127.0.0.1:8000/readyz -TimeoutSec 2 | Out-Null; break } catch { Start-Sleep -Milliseconds 200 }
    }
    Note "server started (pid $($p.Id))"
    $p
}

function Api($method, $path, $body, $token) {
    $h = @{}
    if ($token) { $h["Authorization"] = "Bearer $token" }
    $json = if ($body) { $body | ConvertTo-Json -Compress } else { $null }
    Invoke-RestMethod -Method $method -Uri "http://127.0.0.1:8000$path" -Headers $h -ContentType "application/json" -Body $json
}

# ---- clean slate ----
Get-Process OpenfsdVpilot, Openfsd.Vpilot.TestDriver -ErrorAction SilentlyContinue | Stop-Process -Force
Get-Process openfsd -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 1
Remove-Item (Join-Path $state "resume.state"), (Join-Path $state "testsim*"), (Join-Path $state "status.json"), (Join-Path $state "adapter.log") -ErrorAction SilentlyContinue
if (Test-Path (Join-Path $Server "server.log")) { Move-Item -Force (Join-Path $Server "server.log") (Join-Path $Server "server-previous.log") }
$srv = Start-Server

# ---- the flight plan, prefiled for VPT123 (account 2) ----
$tok = (Api POST /api/v1/auth/login @{ cid = 2; password = $VpilotPassword }).data.access_token
$fp = Api POST /api/v1/flightplans @{ callsign = "VPT123"; flight_rules = "I"; aircraft = "A320/L"; cruise_tas = "450";
    departure = "KBOS"; deptime = "2200"; altitude = "FL350"; arrival = "KJFK"; route = "SSOXS5 SSOXS DCT BUZRD"; remarks = "/v/ e2e prefiled" } $tok
Note ("prefiled: " + ($fp.data | ConvertTo-Json -Compress))

# ---- vPilot ----
$env:OPENFSD_VPILOT_TEST = "1"
$launcher = Start-Process (Join-Path $Adapter "OpenfsdVpilot.exe") -PassThru -ArgumentList @(
    "--start", "--no-dialogs", "--join", $Join, "--test-sim", (Join-Path $Adapter "testsim-flight.txt"), "--", "-dbgwin", "-netlog")
Note "launcher pid $($launcher.Id)"
Start-Sleep 12
Drv uia dismiss | Out-Null
Drv uia connect VPT123 A320 | Out-Null
Start-Sleep 6
Drv uia state | Out-Null
Shot "01-online"

# ---- the other sessions: links on loopback ports (never 6809) and scripted FSD clients ----
$links = @()
$probes = @()
foreach ($p in @(@{ n = "a"; port = 7001 }, @{ n = "c"; port = 7002 }, @{ n = "d"; port = 7003 })) {
    $ld = Join-Path $Out ("link-" + $p.n)
    New-Item -ItemType Directory -Force $ld | Out-Null
    $links += Start-Process $exe -WindowStyle Hidden -PassThru -RedirectStandardError (Join-Path $Out ("link-" + $p.n + ".log")) `
        -RedirectStandardOutput (Join-Path $Out ("link-" + $p.n + ".out")) -ArgumentList (@(
            "link", $Join, "--listen", ("127.0.0.1:" + $p.port), "--state", $ld, "--p2p", "off", "--device-name", ("e2e-" + $p.n)))
}
Start-Sleep 2
@"
login pilot PRB1 3 testpass-1234 Probe One
pos 42.4000 -70.9500 3000 270 120
wait 40 @N:VPT123:
sleep 3
send #TMPRB1:VPT123:private hello from PRB1
send #TMPRB1:@22800:frequency hello from PRB1
wait 90 #TMVPT123:PRB1:private hello from vpilot
wait 90 #TMVPT123:@22800:frequency hello from vpilot
waitfile 600 $cue\logoff
wait 30 #DPVPT123
quit
"@ | Set-Content (Join-Path $Out "probe-a.txt")
@"
login atc BOS_APP 6 testpass-1234 Ctl Tester
freq 24900
pos 42.3600 -71.0000 0 0 0
wait 40 #APVPT123
sleep 5
send `$CQBOS_APP:SERVER:FP:VPT123
wait 20 `$FPVPT123
send `$AMBOS_APP:SERVER:VPT123:I:A320/L:460:KBOS:2200:2200:FL360:KJFK:01:10:03:00:KPVD:/v/ e2e amended by BOS_APP:SSOXS5 SSOXS DCT BUZRD DCT CCC
sleep 3
send #TMBOS_APP:VPT123:atc private to vpilot
waitfile 600 $cue\logoff
wait 30 #DPVPT123
quit
"@ | Set-Content (Join-Path $Out "probe-c.txt")
@"
login pilot VPT123 4 testpass-1234 Probe Two
pos 42.3000 -70.8000 4000 180 140
wait 40 VPT123_2
wait 90 #TMVPT123_2:VPT123:hi alias from vpilot
send #TMVPT123:VPT123_2:hi back from the other VPT123
waitfile 600 $cue\logoff
wait 30 #DPVPT123_2
quit
"@ | Set-Content (Join-Path $Out "probe-d.txt")
foreach ($p in @(@{ n = "a"; port = 7001 }, @{ n = "c"; port = 7002 }, @{ n = "d"; port = 7003 })) {
    $probes += Start-Process $drv -WindowStyle Hidden -PassThru -ArgumentList @("fsd", $p.port,
        (Join-Path $Out ("probe-" + $p.n + ".txt")), (Join-Path $Out ("probe-" + $p.n + ".log")))
}
Note "links and probes started"
Start-Sleep 25

# ---- proof: no FSD socket; the session's traffic is UDP to the v2 port ----
$vp = (Get-Process OpenfsdVpilot).Id
"== TCP of the vPilot process (pid $vp) ==" | Set-Content (Join-Path $Out "net.txt")
Get-NetTCPConnection -OwningProcess $vp -ErrorAction SilentlyContinue | Format-Table LocalAddress, LocalPort, RemoteAddress, RemotePort, State -AutoSize | Out-String -Width 200 | Add-Content (Join-Path $Out "net.txt")
"== UDP of the vPilot process ==" | Add-Content (Join-Path $Out "net.txt")
Get-NetUDPEndpoint -OwningProcess $vp -ErrorAction SilentlyContinue | Format-Table LocalAddress, LocalPort -AutoSize | Out-String | Add-Content (Join-Path $Out "net.txt")
"== any TCP on port 6809, system-wide ==" | Add-Content (Join-Path $Out "net.txt")
(Get-NetTCPConnection -ErrorAction SilentlyContinue | Where-Object { $_.LocalPort -eq 6809 -or $_.RemotePort -eq 6809 } | Measure-Object).Count | Add-Content (Join-Path $Out "net.txt")
"== netstat -ano (vPilot pid) ==" | Add-Content (Join-Path $Out "net.txt")
netstat -ano | Select-String "\s$vp$" | Out-String | Add-Content (Join-Path $Out "net.txt")
"== UDP endpoints of the server ==" | Add-Content (Join-Path $Out "net.txt")
Get-NetUDPEndpoint -OwningProcess $srv.Id -ErrorAction SilentlyContinue | Format-Table LocalAddress, LocalPort -AutoSize | Out-String | Add-Content (Join-Path $Out "net.txt")

# ---- text from vPilot, both kinds; to the duplicate label's alias ----
Drv uia command ".msg PRB1 private hello from vpilot" | Out-Null
Start-Sleep 2
Drv uia command "frequency hello from vpilot" | Out-Null
Start-Sleep 2
Drv uia command ".msg VPT123_2 hi alias from vpilot" | Out-Null
Start-Sleep 15
Drv uia messages | Out-File (Join-Path $Out "messages-1.txt")
Drv uia aircraft | Out-File (Join-Path $Out "aircraft-1.txt")
Shot "02-traffic"
Copy-Item (Join-Path $state "status.json") (Join-Path $Out "status-1.json")
Invoke-RestMethod http://127.0.0.1:8000/api/v1/data/openfsd-data.json | ConvertTo-Json -Depth 6 | Out-File (Join-Path $Out "datafeed-1.json")
Start-Sleep 30

# ---- the server goes away and comes back: the session resumes ----
Stop-Process -Id $srv.Id -Force
Note "server killed"
Start-Sleep 5
Copy-Item (Join-Path $state "status.json") (Join-Path $Out "status-down.json")
Shot "03-server-down"
$srv = Start-Server
Start-Sleep 30
Copy-Item (Join-Path $state "status.json") (Join-Path $Out "status-2.json")
Drv uia state | Out-File (Join-Path $Out "state-2.txt")
Drv uia command ".msg PRB1 after the restart" | Out-Null
Start-Sleep 5
Shot "04-resumed"
Start-Sleep 75 # positions well after the restart, for e2e-check.py
$fp2 = Api GET /api/v1/flightplans/VPT123 $null $tok
Note ("stored plan after amendment: " + ($fp2.data | ConvertTo-Json -Compress))
$fp2.data | ConvertTo-Json | Out-File (Join-Path $Out "flightplan.json")

# ---- clean logoff from vPilot's UI ----
Drv uia disconnect | Out-Null
Start-Sleep 5
Drv uia state | Out-File (Join-Path $Out "state-3.txt")
Copy-Item (Join-Path $state "status.json") (Join-Path $Out "status-3.json")
Cue logoff
$probes | ForEach-Object { $_.WaitForExit(60000) | Out-Null }
Drv uia messages | Out-File (Join-Path $Out "messages-2.txt")
Shot "05-offline"

# ---- collect, stop ----
Get-Process OpenfsdVpilot -ErrorAction SilentlyContinue | Stop-Process -Force
$links | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
Stop-Process -Id $srv.Id -Force -ErrorAction SilentlyContinue
Copy-Item (Join-Path $state "adapter.log"), (Join-Path $state "testsim.log"), (Join-Path $state "testsim-track.csv") $Out -ErrorAction SilentlyContinue
Copy-Item (Join-Path $Server "server.log") $Out
$traffic = Get-ChildItem ([Environment]::GetFolderPath("MyDocuments") + "\vPilot Files") -Filter "NetworkTraffic*" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | Select-Object -Last 1
if ($traffic) { Copy-Item $traffic.FullName (Join-Path $Out "vpilot-network.log") }
Note "run complete"
