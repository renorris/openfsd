# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
<#
The sweatbox terminal on Windows's own consoles:

    powershell -ExecutionPolicy Bypass -File console.ps1

tests/gui/console-pack.sh made the folder this is in, and says more. Starts a server on 127.0.0.1 with a new database,
gives commands with -c, from a pipe and from a file, reads the exit codes as cmd and PowerShell see them, and types into
the terminal's own window. Everything is in out\: log.txt with one line for each check, the screens as text, a picture
of the terminal. Nothing outside this folder is used or changed, and what was started is ended. The exit code is 0
when every check passed. Lines with "note" are no checks: they say how this Windows does it.
#>
$ErrorActionPreference = "Stop"
$dir = $PSScriptRoot
$out = Join-Path $dir "out"
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory $out | Out-Null
Set-Location $out
$exe = Join-Path $dir "openfsd-client.exe"
$keys = Join-Path $dir "console-keys.exe"
$files = Join-Path $dir "files"
$conf = Join-Path $out "conf"
$log = Join-Path $out "log.txt"
$started = New-Object System.Collections.ArrayList
$checks = 0; $bad = 0; $n = 0; $window = 0
$end = (Get-Date).AddMinutes(5)

function Note($t) { Write-Host $t; Add-Content -Encoding UTF8 $log $t }
function Check($what, $good, $more = "") {
    $script:checks++
    if ($good) { Note "ok   $what"; return }
    $script:bad++
    Note ("FAIL $what" + $(if ($more) { ": " + (("$more" -replace "\s+", " ").Trim()) }))
}
# Of a file in out\: .NET does not know PowerShell's own directory.
function Text($file) {
    $f = if ([IO.Path]::IsPathRooted($file)) { $file } else { Join-Path $out $file }
    if (Test-Path $f) { [IO.File]::ReadAllText($f, [Text.Encoding]::UTF8) } else { "" }
}
function Begin($program, $arguments, $style = "Normal") {
    if ((Get-Date) -gt $end) { throw "it takes longer than five minutes" }
    $p = Start-Process -FilePath $program -ArgumentList $arguments -PassThru -WindowStyle $style -WorkingDirectory $out
    $null = $p.Handle # or its exit code is not known later
    [void]$started.Add($p)
    $p
}
function Finish($p, $seconds = 40) {
    if ($p.WaitForExit($seconds * 1000)) { return $p.ExitCode }
    Note "     it did not end: it is ended"
    try { $p.Kill() } catch { }
    -999
}
# A batch file, in a console of its own. {0} in a line is the terminal with this run's network and account.
function Batch($lines) {
    $script:n++
    $f = Join-Path $out "run$n.cmd"
    [IO.File]::WriteAllLines($f, @("@echo off") + $lines, (New-Object Text.UTF8Encoding $false))
    [void](Finish (Begin "cmd.exe" "/d /c `"$f`"" "Minimized") 60)
}
# Types into a process's console, and gives back what its screen shows then.
function Type-In($p, $wait, $what) {
    $script:n++
    $f = Join-Path $out "screen$n.txt"
    $a = "$($p.Id) `"$f`" $wait"
    foreach ($w in $what) { $a += " `"$w`"" }
    [void](Finish (Begin $keys $a "Hidden") 20)
    $t = Text $f
    $script:window = [long]("0" + ($t -split "`n")[0].Trim())
    $t.Substring($t.IndexOf("`n") + 1).TrimEnd()
}
function Until($p, $like, $seconds = 20) {
    $stop = (Get-Date).AddSeconds($seconds)
    do {
        $t = Type-In $p 200 @()
        if ($t -match $like) { return $t }
        Start-Sleep -Milliseconds 300
    } while ((Get-Date) -lt $stop)
    $t
}
function Last-Line($t) { ($t.TrimEnd() -split "`n")[-1].TrimEnd() }
function Picture($window, $name) {
    try {
        Add-Type -AssemblyName System.Drawing
        $r = New-Object W.U+RECT
        [void][W.U]::SetForegroundWindow([IntPtr]$window)
        Start-Sleep -Milliseconds 500
        [void][W.U]::GetWindowRect([IntPtr]$window, [ref]$r)
        $w = $r.R - $r.L; $h = $r.B - $r.T
        if ($w -lt 50 -or $h -lt 50) { $r.L = $r.T = 0; $w = [W.U]::GetSystemMetrics(0); $h = [W.U]::GetSystemMetrics(1) }
        $b = New-Object System.Drawing.Bitmap $w, $h
        $g = [System.Drawing.Graphics]::FromImage($b)
        $g.CopyFromScreen($r.L, $r.T, 0, 0, $b.Size)
        $b.Save((Join-Path $out "$name.png"), [System.Drawing.Imaging.ImageFormat]::Png)
        $g.Dispose(); $b.Dispose()
    } catch { Note "note no picture $name`: $_" }
}

Add-Type -Namespace W -Name U -MemberDefinition @'
public struct RECT { public int L, T, R, B; }
[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr w);
[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern bool GetWindowRect(System.IntPtr w, out RECT r);
'@

$was = $env:OPENFSD_CLIENT_KEYSTORE
$env:OPENFSD_CLIENT_KEYSTORE = "off" # never the key store of whoever runs this
try {
    Note ("Windows {0}, PowerShell {1}" -f [Environment]::OSVersion.Version, $PSVersionTable.PSVersion)

    # ---- a server of its own
    $t = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), 0; $t.Start(); $http = $t.LocalEndpoint.Port; $t.Stop()
    $u = New-Object Net.Sockets.UdpClient (New-Object Net.IPEndPoint ([Net.IPAddress]::Loopback), 0); $udp = $u.Client.LocalEndPoint.Port; $u.Close()
    $srv = Join-Path $out "server.log"
    $server = Start-Process -FilePath (Join-Path $dir "openfsd.exe") -PassThru -WindowStyle Hidden -WorkingDirectory $out `
        -RedirectStandardError $srv -RedirectStandardOutput (Join-Path $out "server.out") `
        -ArgumentList "--db `"$(Join-Path $out "openfsd.db")`" --http 127.0.0.1:$http --v2-listen 127.0.0.1:$udp --v2-public-host 127.0.0.1 --fsd-legacy off --sweatbox on --v2-logins-per-min 0"
    [void]$started.Add($server)
    $link = $null
    for ($i = 0; $i -lt 150 -and -not $link; $i++) {
        Start-Sleep -Milliseconds 100
        try { $s = [IO.StreamReader]::new([IO.File]::Open($srv, "Open", "Read", "ReadWrite")); $text = $s.ReadToEnd(); $s.Close() } catch { $text = "" }
        if ($text -match "v2 join link: (\S+)") { $link = $Matches[1] }
    }
    if (-not $link) { throw "the server did not start: $text" }
    if ($text -notmatch "created administrator: CID 1, password ([^\s,]+)") { throw "the server gave no password" }
    $password = $Matches[1]
    $env:SBX_PW = $password
    $on = "--config `"$conf`" --link `"$link`" --cid 1"
    $cli = "`"$exe`" --sweatbox-cli $on"

    # ---- cmd: files, a pipe, exit codes. In a batch file cmd waits for programs with windows
    [IO.File]::WriteAllText((Join-Path $out "lesson.txt"), "# a lesson`r`nadd i l j @101`r`nrename EIN12`r`ntaxi f b4 28l`r`nlist`r`n")
    [IO.File]::WriteAllText((Join-Path $out "piped.txt"), "EIN12, info`r`ntaxi zz`r`nlist`r`n")
    Batch @(
        "$cli --password-env SBX_PW -c `"use $files\EIDW.airport.json`" >c1.out 2>c1.err", ">c1.rc echo %ERRORLEVEL%",
        "$cli lesson.txt >c2.out 2>c2.err", ">c2.rc echo %ERRORLEVEL%",
        "type piped.txt | $cli >c3.out 2>c3.err", ">c3.rc echo %ERRORLEVEL%",
        "$cli <piped.txt >c4.out 2>c4.err", ">c4.rc echo %ERRORLEVEL%",
        "$cli -c `"nonsense`" >c5.out 2>c5.err", ">c5.rc echo %ERRORLEVEL%",
        "start `"`" /wait /b $cli -c `"nonsense`" >c6.out 2>c6.err", ">c6.rc echo %ERRORLEVEL%",
        "$cli --json -c `"list`" >c7.out 2>c7.err", ">c7.rc echo %ERRORLEVEL%",
        "echo wrong| `"$exe`" --sweatbox-cli --config `"$conf-2`" --link `"$link`" --cid 1 --password-stdin -c list >c8.out 2>c8.err", ">c8.rc echo %ERRORLEVEL%",
        "`"$exe`" --sweatbox-cli check `"$files\EIDW.airport.json`" `"$files\EIDW.scenario.json`" >c9.out 2>c9.err", ">c9.rc echo %ERRORLEVEL%",
        "`"$exe`" --sweatbox-cli convert `"$files\EIDW.airport.json`" new.apt >c10.out 2>c10.err", ">c10.rc echo %ERRORLEVEL%",
        "`"$exe`" --sweatbox-cli --help >c11.out 2>c11.err", ">c11.rc echo %ERRORLEVEL%")
    function Rc($i) { (Text "c$i.rc").Trim() }
    function Both($i) { "[" + (Rc $i) + "] " + (Text "c$i.out") + (Text "c$i.err") }
    Check "cmd, -c: an airport is sent and used" ((Rc 1) -eq "0" -and (Text c1.out) -match "21 stands") (Both 1)
    Check "cmd, a script from a file" ((Rc 2) -eq "0" -and (Text c2.out) -match "EIN12") (Both 2)
    Check "cmd, a script through a pipe" ((Rc 3) -eq "1" -and (Text c3.err) -match "stdin:2: error: EIN12.*ZZ" -and (Text c3.out) -match "Squawk") (Both 3)
    Check "cmd, standard input from a file" ((Rc 4) -eq "1" -and (Text c4.err) -match "stdin:2: error: EIN12.*ZZ") (Both 4)
    Check "cmd in a batch file sees the exit code" ((Rc 5) -eq "1" -and (Text c5.err) -match "nonsense") (Both 5)
    Check "start /wait gives the exit code" ((Rc 6) -eq "1") (Both 6)
    $j = $null
    try { $j = @((Text c7.out).Trim() -split "`r?`n" | ForEach-Object { ConvertFrom-Json $_ }) } catch { }
    Check "--json: every line is JSON" ((Rc 7) -eq "0" -and $j -and @($j | Where-Object { $_.event -eq "done" }).Count -eq 1) (Both 7)
    Check "a wrong password through a pipe: 3" ((Rc 8) -eq "3") (Both 8)
    Check "check" ((Rc 9) -eq "0" -and (Text c9.out) -match "6 aircraft at EIDW") (Both 9)
    Check "convert" ((Rc 10) -eq "0" -and (Test-Path new.apt)) (Both 10)
    Check "--help says how to wait" ((Rc 11) -eq "0" -and (Text c11.out) -match "start /wait") (Both 11)

    # ---- PowerShell
    $p = Start-Process $exe -ArgumentList "--sweatbox-cli $on -c nonsense" -PassThru -Wait -WindowStyle Hidden
    Check "PowerShell, Start-Process -Wait: the exit code" ($p.ExitCode -eq 1) $p.ExitCode
    $ErrorActionPreference = "Continue"
    $global:LASTEXITCODE = -1
    $z = (& $exe --sweatbox-cli --config $conf --link $link --cid 1 -c list | Out-String)
    Check "PowerShell, a pipe: it waits, and has the output" ($z -match "EIN12") $z
    Note "note PowerShell, a pipe: `$LASTEXITCODE is $LASTEXITCODE (0 is right)"
    $global:LASTEXITCODE = -1
    $w = Get-Date
    & $exe --sweatbox-cli --config $conf --link $link --cid 1 -c "wait 3"
    Note ("note PowerShell, without a pipe: back after {0:0.0} s of 3, `$LASTEXITCODE is {1}" -f ((Get-Date) - $w).TotalSeconds, $LASTEXITCODE)
    $ErrorActionPreference = "Stop"

    # ---- typed at the prompt of cmd: into that console
    $cmd = Begin "cmd.exe" "/d /k prompt `$G"
    [void](Until $cmd ">")
    $z = Type-In $cmd 3000 @("cls", "{ENTER}", "..\openfsd-client.exe --sweatbox-cli --config conf --link $link --cid 1 -c list", "{ENTER}")
    Check "it prints into the console it was started from" ($z -match "EIN12 \S+: ") $z
    $z = Type-In $cmd 300 @("cls", "{ENTER}", "start /wait ..\openfsd-client.exe --sweatbox-cli --config conf --link $link --cid 1 -c nonsense", "{ENTER}")
    $z = Until $cmd "error: (.|\n)*nonsense(.|\n)*\n>$" 15
    Check "start /wait at the prompt: the answer, then the prompt" ($z -match "error: ") $z
    $z = Type-In $cmd 500 @("echo code %ERRORLEVEL%.", "{ENTER}")
    Check "and the exit code" ($z -match "(?m)^code 1\.") $z
    [void](Type-In $cmd 100 @("exit", "{ENTER}"))
    [void](Finish $cmd 5)

    # ---- typed into the terminal: a console of its own
    $p = Begin $exe "--sweatbox-cli --config `"$conf-3`" --link `"$link`" --cid 1"
    $z = Until $p "Password of CID 1"
    Check "its own window asks for the password" ($z -match "Password of CID 1") $z
    $z = Type-In $p 500 @($password, "{ENTER}")
    Check "the password is not shown" (-not $z.Contains($password)) $z
    $z = Until $p "Connected as SBT1"
    Check "signed in" ($z -match "Connected as SBT1") $z
    $z = Until $p "EIDW.*>$"
    if ($z -notmatch "EIDW.*>$") { [void](Type-In $p 1000 @("join 1", "{ENTER}")); $z = Until $p "EIDW.*>$" }
    Check "the prompt has the session" ((Last-Line $z) -match "^EIDW.*>$") $z
    $z = Type-In $p 800 @("ein12", "{TAB}", "tax", "{TAB}")
    Check "Tab completes a callsign and a command" ((Last-Line $z) -match "EIN12, taxi$") $z
    $z = Type-In $p 500 @("{BACK}", "{BACK}", "{BACK}", "{BACK}", "{BACK}", "hodl", "{LEFT}", "{LEFT}", "{DELETE}", "{END}", "d")
    Check "Backspace, the arrows, Delete, End" ((Last-Line $z) -match "EIN12, hold$") $z
    $z = Type-In $p 1000 @("{ENTER}")
    Check "the line stays, and the aircraft is chosen" ($z -match "> EIN12, hold" -and (Last-Line $z) -match "EIN12>$") $z
    $z = Type-In $p 500 @("{UP}")
    Check "Up: the last line again" ((Last-Line $z) -match "EIN12, hold$") $z
    $z = Type-In $p 500 @("{CTRL+C}")
    Check "Ctrl+C: the line goes, the terminal stays" ((Last-Line $z) -match "EIN12>$") $z
    $z = Type-In $p 1000 @("say $([char]0x00E9)t$([char]0x00E9)")
    Check "letters with accents" ((Last-Line $z) -match "say $([char]0x00E9)t$([char]0x00E9)$") $z
    [void](Type-In $p 300 @("{CTRL+C}", "help taxi", "{ENTER}", "taxi zz", "{ENTER}"))
    $z = Until $p "error: "
    Check "a refusal" ($z -match "error: ") $z
    Picture $window "terminal"
    $z = Type-In $p 1500 @("watch", "{ENTER}")
    Check "the live list" ($z -match "CALLSIGN" -and $z -match "EIN12") $z
    Picture $window "watch"
    $z = Type-In $p 700 @("{ESC}")
    Check "and back" ($z -match "error: " -and (Last-Line $z) -match "EIN12>$") $z
    [void](Type-In $p 0 @("quit", "{ENTER}"))
    Check "quit: 0, and the window goes" ((Finish $p 10) -eq 0)
    $p = Begin $exe "--sweatbox-cli --config `"$conf-4`" --link openfsd://nonsense --cid 1"
    $z = Until $p "Any key closes"
    Check "what is wrong can be read before the window goes" ($z -match "join link" -and $z -match "Any key closes") $z
    [void](Type-In $p 0 @(" "))
    Check "its exit code: 2" ((Finish $p 10) -eq 2)
} catch {
    $bad++
    Note "FAIL this script: $_ $($_.ScriptStackTrace)"
} finally {
    foreach ($p in $started) { try { if (-not $p.HasExited) { $p.Kill(); [void]$p.WaitForExit(5000) } } catch { } }
    $env:OPENFSD_CLIENT_KEYSTORE = $was
    $env:SBX_PW = $null
    Set-Location $dir
}
Note "$checks checks, $bad failures"
exit $(if ($bad) { 1 } else { 0 })
