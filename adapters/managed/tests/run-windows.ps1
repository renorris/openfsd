# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# TEST ONLY: the part of the shared .NET adapter code that needs Windows. Copy build/managed/ci (made by
# ci.sh) to a Windows machine, and run this there on a desktop:
#   powershell -ExecutionPolicy Bypass -File run-windows.ps1
param([int]$Restarts = 1) # each kind of restart this many times: what can go wrong there does so rarely
$ErrorActionPreference = "Stop"
$dir = $PSScriptRoot
$bad = 0
function Check($name, $ok, $detail = "") {
    if (-not $ok) { $script:bad++ }
    Write-Host ("{0}  {1}{2}" -f $(if ($ok) { "PASS" } else { "FAIL" }), $name, $(if ($ok -or -not $detail) { "" } else { "  ($detail)" }))
}
function Hashes($d) { (Get-ChildItem $d -Recurse -File | Sort-Object FullName | ForEach-Object { $_.FullName + (Get-FileHash $_.FullName).Hash }) -join "`n" }

# Start-Process has no way to give a program one line of input without a file.
function Launch($arch, $state, $extra, $line, $client = "`"$dir\client`"", $dialogs = "--no-dialogs") {
    $i = New-Object System.Diagnostics.ProcessStartInfo (Join-Path $dir "$arch\openfsd-sample.exe")
    $i.Arguments = "--headless $dialogs --join openfsd://test.example:6810#key --state `"$state`" --p2p off --cid 7 --name `"Ann`" --client $client --password-stdin $extra"
    $i.UseShellExecute = $false
    $i.RedirectStandardInput = $true
    $i.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($i)
    $p.StandardInput.WriteLine($line)
    $p.StandardInput.Close()
    if (-not $p.WaitForExit(30000)) { $p.Kill(); throw "the launcher did not end" }
    $p
}

# The client's own settings, as a normal start leaves them.
$build = (Get-FileHash (Join-Path $dir "client\SampleClient.exe")).Hash.ToLower()
$plain = Join-Path $env:TEMP ("openfsd-sample-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory $plain | Out-Null
Start-Process (Join-Path $dir "client\SampleClient.exe") -ArgumentList "`"$plain`" 1 settings" -Wait
$own, $base = Get-Content (Join-Path $plain "sample-client.log")
$ownHash = (Get-FileHash $own).Hash
$places = @()

foreach ($arch in "x86", "x64") {
    $env:SAMPLE_CLIENT_SHA256 = $build
    & (Join-Path $dir "tests-$arch\Openfsd.Adapters.Tests.exe") (Join-Path $dir "layout.tsv")
    Check "$arch unit tests" ($LASTEXITCODE -eq 0)

    $state = Join-Path $env:TEMP ("openfsd-sample-" + [guid]::NewGuid().ToString("N"))
    $before = Hashes (Join-Path $dir "client")
    $p = Launch $arch $state "-- 3" "secret"
    Check "$arch the client's own exit code" ($p.ExitCode -eq 7) ("exit " + $p.ExitCode + ": " + $p.StandardError.ReadToEnd())
    $log = "" + (Get-Content (Join-Path $state "sample-client.log") -Raw -ErrorAction SilentlyContinue)
    Check "$arch events reach the client on its own thread" ($log -match "connected" -and $log -match "appeared PEER7" -and $log -match "text ECHO: hello" -and $log -notmatch "WRONG|TWICE|UNKNOWN") $log
    Check "$arch a connect while the client ends does not reach its own code" ($log -match "(?m)^(exit|unload)\r?$" -and $log -notmatch "WRONG") $log
    $st = Get-Content (Join-Path $state "status.json") -Raw | ConvertFrom-Json
    Check "$arch the last status says stopped" ($st.stopped -and -not $st.error) ($st | ConvertTo-Json -Compress)
    Check "$arch no password in any file" (-not (Select-String -Path (Join-Path $state "*") -Pattern "secret" -SimpleMatch -Quiet))
    Check "$arch the client's directory is unchanged" ((Hashes (Join-Path $dir "client")) -eq $before)

    $m = [regex]::Match($log, "settings note \[(.*)\] in (.*)")
    $places += $m.Groups[2].Value.Trim()
    Check "$arch the client's own settings are not read" ($m.Success -and $m.Groups[1].Value -ne "normal") $log
    Check "$arch and not written" ((Get-FileHash $own).Hash -eq $ownHash)
    Check "$arch the client finds its folder as in a normal start" ($base.EndsWith("\") -and $log -match ("(?m)^base " + [regex]::Escape($base) + "\r?$")) "$base, $log"

    # The client at the root of a drive.
    $drive = "ZYXWVU".ToCharArray() | ForEach-Object { "${_}:" } | Where-Object { -not (Test-Path "$_\") } | Select-Object -First 1
    subst $drive (Join-Path $dir "client")
    try {
        $p = Launch $arch "$state-root" "-- 2" "secret" "$drive\"
        $log = "" + (Get-Content (Join-Path "$state-root" "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        $m = [regex]::Match($log, "settings note \[(.*)\] in (.*)")
        $places += $m.Groups[2].Value.Trim()
        Check "$arch a client at the root of a drive" ($p.ExitCode -eq 7 -and $log -match "(?m)^base ${drive}\\\r?$" -and $log -match "text ECHO: hello") ("exit " + $p.ExitCode + ": " + $log)
    } finally { subst $drive /d }
    Remove-Item -Recurse -Force "$state-root"

    foreach ($how in @("restart", "restart-catch", "restart-com", "restart-stuck") * $Restarts) {
        $again = "$state-again"
        $clock = [System.Diagnostics.Stopwatch]::StartNew()
        $p = Launch $arch $again "-- 3 $how" "secret"
        $took = $clock.Elapsed.TotalSeconds
        $log = "" + (Get-Content (Join-Path $again "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        Check "$arch a $how ends with the new start's exit code" ($p.ExitCode -eq 7) ("exit " + $p.ExitCode + ": " + $p.StandardError.ReadToEnd())
        Check "$arch ${how}: the client starts again, once, with nothing left of the first" (([regex]::Matches($log, "(?m)^connected")).Count -eq 2 -and $log -notmatch "WRONG|TWICE|UNKNOWN") $log
        $noted = "" + (Get-Content (Join-Path $again "adapter.log") -Raw) -match "did not end cleanly"
        if ($how -eq "restart-stuck") { Check "$arch ${how}: after a limited wait, and the log says so" ($took -lt 25 -and $noted) ("{0:0.0} s, {1}" -f $took, $noted) }
        else { Check "$arch ${how}: at once" ($took -lt 15 -and -not $noted) ("{0:0.0} s, {1}" -f $took, $noted) }
        Check "$arch no password in any file after a $how" (-not (Select-String -Path (Join-Path $again "*") -Pattern "secret" -SimpleMatch -Quiet))
        Remove-Item -Recurse -Force $again
    }

    # The client ends while the network keeps its session: the library must not log off. In every other end it does.
    foreach ($how in "crash", "quit") {
        $p = Launch $arch "$state-end" "-- 2 $how" "secret"
        $log = "" + (Get-Content (Join-Path "$state-end" "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        $kept = "" + (Get-Content (Join-Path "$state-end" "adapter.log") -Raw)
        $st = Get-Content (Join-Path "$state-end" "status.json") -Raw | ConvertFrom-Json
        $off = $kept -match "adapter: logging off" -and $kept -match "debug: logging off"
        Check "$arch ${how}: the client ends as it always does" ($p.ExitCode -eq 7 -and $log -notmatch "WRONG" -and $log -match "(?m)^connected" -and $st.stopped -and -not $st.error) ("exit " + $p.ExitCode + ": " + $log)
        if ($how -eq "quit") { Check "$arch ${how}: it is logged off" $off $kept }
        else { Check "$arch ${how}: it is not logged off, and the log says so" (-not $off -and $kept -match "not logged off" -and $log -match "(?m)^disconnected: abandoned") ($kept + $log) }
        Remove-Item -Recurse -Force "$state-end"
    }

    # The adapter fails before the client runs, before it is online, online and after logging off; the user
    # presses Connect again and again. The client's own code must not run, and each press is answered with
    # the sentence.
    foreach ($when in "start", "early", "online", "after") {
        $env:OPENFSD_SAMPLE_BREAK = $when
        $broken = "$state-$when"
        $p = Launch $arch $broken "-- 6 press" "secret"
        $log = "" + (Get-Content (Join-Path $broken "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        $st = Get-Content (Join-Path $broken "status.json") -Raw | ConvertFrom-Json
        $said = ([regex]::Matches($log, "SAY openfsd has stopped working in this window\. Close it and start Sample client again from the openfsd app\.")).Count
        $pressed = ([regex]::Matches($log, "(?m)^press")).Count
        Check "$arch a fault, ${when}: the client's own code does not run" ($p.ExitCode -eq 7 -and $log -notmatch "WRONG") ("exit " + $p.ExitCode + ": " + $log)
        Check "$arch a fault, ${when}: it is told that it is offline only if it was online" (([regex]::Matches($log, "(?m)^disconnected")).Count -eq ([regex]::Matches($log, "(?m)^connected")).Count) $log
        Check "$arch a fault, ${when}: every later press is refused with the sentence" ($pressed -ge 4 -and $said -ge $pressed - 2 -and $said -ge 2) "$said of $pressed; $log"
        Check "$arch a fault, ${when}: the status says so" ($st.stopped -and -not $st.online -and $st.error -match "^openfsd has stopped working") ($st | ConvertTo-Json -Compress)
        Remove-Item -Recurse -Force $broken
    }
    # A plug-in takes all hooks away. The client may get through until the next look, which is within a
    # second; then never again, and it ends. No message box may keep it, also not in a start by hand.
    $env:OPENFSD_SAMPLE_BREAK = "unpatch"
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $p = Launch $arch "$state-unpatch" "-- 25 press" "secret" "`"$dir\client`"" ""
    $took = $clock.Elapsed.TotalSeconds
    $why = $p.StandardError.ReadToEnd()
    $log = "" + (Get-Content (Join-Path "$state-unpatch" "sample-client.log") -Raw -ErrorAction SilentlyContinue)
    $st = Get-Content (Join-Path "$state-unpatch" "status.json") -Raw | ConvertFrom-Json
    $parts = $log -split "(?m)^disconnected: the adapter has stopped.*$"
    Check "$arch hooks taken away: they were gone, and the next look saw it" ($parts.Count -eq 2 -and $parts[0] -match "WRONG" -and ([regex]::Matches($parts[0], "(?m)^press")).Count -le 3) $log
    Check "$arch hooks taken away: from then on the client's own code does not run" ($parts.Count -eq 2 -and $parts[1] -notmatch "WRONG") $log
    Check "$arch hooks taken away: the client ends, and the user is told why" ($p.ExitCode -eq 4 -and $took -lt 6 -and $why -match "a plug-in in it switched openfsd off" -and $st.stopped -and $st.error -match "a plug-in in it switched openfsd off") ("exit {0}, {1:0.0} s, {2}, {3}" -f $p.ExitCode, $took, $why, $st.error)
    $kept = "" + (Get-Content (Join-Path "$state-unpatch" "adapter.log") -Raw)
    Check "$arch hooks taken away: the log names the gate and has the sentence" ($kept -match "took the hooks of SampleClient\.Network\.\w+ away" -and $kept -match "a plug-in in it switched openfsd off") $kept
    Remove-Item -Recurse -Force "$state-unpatch"
    $env:OPENFSD_SAMPLE_BREAK = ""

    # A plug-in brings its own Harmony, older or newer than ours, and hooks a gate too.
    foreach ($v in Get-ChildItem (Join-Path $dir "plugins") -Directory | ForEach-Object Name) {
        if ("$arch $v" -eq "x86 2.2.2") { continue } # it loops for ever in this client, also without the adapter
        $env:SAMPLE_CLIENT_PLUGIN = Join-Path $dir "plugins\$v\SamplePlugin.dll"
        $p = Launch $arch "$state-plugin" "-- 3 press" "secret"
        $log = "" + (Get-Content (Join-Path "$state-plugin" "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        Check "$arch a plug-in with Harmony ${v}: it gets its own" ($log -match "(?m)^plugin: Harmony $([regex]::Escape($v))\.0, its own\r?$") $log
        Check "$arch a plug-in with Harmony ${v}: its hooks work, and so do ours" ($p.ExitCode -eq 7 -and $log -match "(?m)^connected" -and $log -notmatch "WRONG" -and
            ([regex]::Matches($log, "(?m)^plugin: press")).Count -eq ([regex]::Matches($log, "(?m)^press")).Count -and
            ([regex]::Matches($log, "(?m)^plugin: connect")).Count -ge ([regex]::Matches($log, "(?m)^press")).Count) ("exit " + $p.ExitCode + ": " + $log)
        Remove-Item -Recurse -Force "$state-plugin"
        $env:SAMPLE_PLUGIN_TAKES = "1"
        $p = Launch $arch "$state-plugin" "-- 25 press" "secret"
        $log = "" + (Get-Content (Join-Path "$state-plugin" "sample-client.log") -Raw -ErrorAction SilentlyContinue)
        $kept = "" + (Get-Content (Join-Path "$state-plugin" "adapter.log") -Raw)
        Check "$arch a plug-in with Harmony ${v} takes everybody's hooks: seen at the next look, and the client ends" ($p.ExitCode -eq 4 -and $kept -match "took the hooks of \S+ away" -and
            ([regex]::Matches($log, "(?m)^press")).Count -le 5) ("exit " + $p.ExitCode + ": " + $log)
        $env:SAMPLE_PLUGIN_TAKES = ""
        Remove-Item -Recurse -Force "$state-plugin"
    }
    $env:SAMPLE_CLIENT_PLUGIN = ""
    $env:OPENFSD_SAMPLE_BREAK = "gate"
    $p = Launch $arch "$state-gate" "-- 1" "secret"
    $why = $p.StandardError.ReadToEnd()
    Check "$arch a gate that cannot be placed: the client does not start" ($p.ExitCode -ne 0 -and $p.ExitCode -ne 7 -and $why -match "a gate: " -and -not (Test-Path "$state-gate\sample-client.log")) ("exit " + $p.ExitCode + ": " + $why)
    Remove-Item -Recurse -Force "$state-gate"
    $env:OPENFSD_SAMPLE_BREAK = ""

    $p = Launch $arch $state "-- 1 --server x" ""
    Check "$arch a refused client option" ($p.ExitCode -eq 2) $p.ExitCode
    $env:SAMPLE_CLIENT_SHA256 = "00"
    $p = Launch $arch $state "-- 1" ""
    $st = Get-Content (Join-Path $state "status.json") -Raw | ConvertFrom-Json
    Check "$arch an unknown build: exit code 3 and the supported versions" ($p.ExitCode -eq 3 -and $st.stopped -and $st.error -match "1\.0") ("exit " + $p.ExitCode + " " + $st.error)
    Remove-Item -Recurse -Force $state
}
# Named after the client's id alone. If this name changes, everyone's settings of openfsd starts are lost.
Check "one place for the settings of openfsd starts, wherever the adapter and the client are" ($places.Count -eq 4 -and @($places | Select-Object -Unique).Count -eq 1 -and $places[0] -ne $own -and
    (Split-Path (Split-Path (Split-Path $places[0])) -Leaf) -eq "openfsd-sample_Url_t00tc3orgdsveiqk2s1onsvizrl1fkrk") ($places -join " | ")
Remove-Item -Recurse -Force $plain, (Split-Path (Split-Path $own)), (Split-Path (Split-Path $places[0])) -ErrorAction SilentlyContinue
Write-Host "$bad failed"
exit $bad
