# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT
<#
The whole way in on Windows, as a new user goes it, with the real mouse and
keyboard: install the openfsd client, click a network's Join button in a
browser, sign in with a wrong and then the right password, look at the map,
press a client's button: its adapter's download breaks off, then comes slowly.
Then the second click on a link, the client closed and opened again, and the
uninstaller.

    powershell -ExecutionPolicy Bypass -File windows.ps1 -Dir DIR -Page http://127.0.0.1:8080/ -Cid 2 -Password PW [-Row 1 -Rows 5]

DIR is what tests/gui/windows-pack.sh made. Page is the overview page of a
running openfsd server with that account. -Rows says how many clients are
installed here, -Row which one's button to press, from 0, the first one. Run it on a desktop, as an
ordinary user, on a computer where that user has no openfsd client: it stops
if there are settings already. It needs Microsoft Edge, and one of the six
clients installed; that client is started only when DIR has its real adapter,
and closed again without connecting. -Then names a script of your own for that
client: it runs with "before" before its button is pressed, with "open" once the
client is open, for what the client asks then, with "close" to end it, and with
"again" when it is open for the second time. It can take pictures with Shot.
Screenshots and the outcome are in DIR\shots, with times.txt: what happened
when, as a user would see it.
#>
param([string]$Dir, [string]$Page, [string]$Cid, [string]$Password, [int]$Row = 0, [int]$Rows = 6, [int]$Serve = 0, [int]$Port = 8099,
      [string]$Then, [switch]$KeepClient, [switch]$Watch)
$ErrorActionPreference = 'Stop'
$settings = "$env:APPDATA\openfsd-client"; $inst = "$env:LOCALAPPDATA\Programs\openfsd-client"; $exe = "$inst\openfsd-client.exe"

if ($Serve) {
    # a release server: files under DIR\www, on loopback. DIR\how.txt is for the adapters: "cut" ends a file in its middle,
    # "slow" takes six seconds for it
    $l = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), $Serve
    $l.Start()
    while ($true) {
        $c = $l.AcceptTcpClient()
        try {
            $s = $c.GetStream(); $r = New-Object IO.StreamReader $s
            $line = $r.ReadLine(); while ($r.ReadLine()) { }
            $path = ($line -split ' ')[1].TrimStart('/').Split('?')[0]
            $file = Join-Path "$Dir\www" $path.Replace('/', '\')
            if ($path -notmatch '\.\.' -and (Test-Path -PathType Leaf $file)) { $code = '200 OK'; $b = [IO.File]::ReadAllBytes($file) }
            else { $code = '404 Not Found'; $b = [byte[]]@() }
            $h = [Text.Encoding]::ASCII.GetBytes("HTTP/1.1 $code`r`nContent-Length: $($b.Length)`r`nConnection: close`r`n`r`n")
            $s.Write($h, 0, $h.Length); $n = $b.Length; $how = ''
            if ($path -like '*.zip') { $how = "$(Get-Content "$Dir\how.txt" -ErrorAction SilentlyContinue)" }
            Add-Content "$Dir\shots\served.txt" ('{0:HH:mm:ss.fff}  {1}  {2}  {3}' -f [DateTime]::Now, $code, $path, $how)
            if ($how -eq 'cut') { $n = [int]($n * 0.4) }
            if ($how -eq 'slow') { $k = [int]($n / 30) + 1; for ($i = 0; $i -lt $n; $i += $k) { $s.Write($b, $i, [Math]::Min($k, $n - $i)); $s.Flush(); Start-Sleep -Milliseconds 200 } }
            else { $s.Write($b, 0, $n); $s.Flush() }
        } catch { } finally { $c.Close() }
    }
}

Add-Type @'
using System; using System.Runtime.InteropServices;
public static class W {
  [StructLayout(LayoutKind.Sequential)] public struct P { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref P p);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint x, uint y, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(P p);
}
'@
function Front-Id { $q = 0; [void][W]::GetWindowThreadProcessId([W]::GetForegroundWindow(), [ref]$q); $q }
function In-Front { (Get-Process -Id (Front-Id) -ErrorAction SilentlyContinue).ProcessName }

if ($Watch) {
    # beside the test, until DIR\shots\end is there: every change a user would notice, with its time
    $was = @{}; $me = (Get-Process -Id $PID).SessionId
    function Now-Is($what, $v) { if ($was[$what] -ne $v) { $was[$what] = $v; Add-Content -Encoding UTF8 "$Dir\shots\times.txt" ('{0:HH:mm:ss.fff}  {1}: {2}' -f [DateTime]::Now, $what, $v) } }
    while (-not (Test-Path "$Dir\shots\end")) {
        try {
            foreach ($f in @(Get-Item "$inst\adapters\*\current" -ErrorAction SilentlyContinue)) { Now-Is "adapter $($f.Directory.Name)" "$(Get-Content $f)" }
            foreach ($f in @(Get-Item "$settings\*\status.json" -ErrorAction SilentlyContinue)) {
                $x = Get-Content -Raw $f | ConvertFrom-Json
                $v = if ($x.stopped) { 'ended' } elseif ($x.online) { "online as $($x.callsign)" } elseif ($x.reconnecting) { 'reconnecting' } elseif ($x.client_connected) { 'signing in' } elseif ($x.preparing) { 'preparing' } else { 'open, not connected' }
                Now-Is "status $($f.Directory.Name)" $(if ($x.error) { "$v, error: $($x.error)" } else { $v })
            }
            $w = @(Get-Process | ? { $_.SessionId -eq $me -and $_.MainWindowHandle -ne 0 -and $_.ProcessName -notmatch '^(msedge|explorer|powershell|cmd|conhost|TextInputHost|ApplicationFrameHost)$' } | % { "$($_.ProcessName) `"$($_.MainWindowTitle)`"" } | Sort-Object)
            Now-Is 'windows' ($w -join ', '); Now-Is 'in front' (In-Front)
        } catch { }
        Start-Sleep -Milliseconds 100
    }
    exit 0
}

Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Drawing, System.Windows.Forms
[void][W]::SetProcessDPIAware()
$shots = "$Dir\shots"; New-Item -ItemType Directory -Force $shots | Out-Null
$script:fails = 0; $script:clicked = 0; $script:n = 0; $sw = [Diagnostics.Stopwatch]::StartNew()
function Say($t) { $l = '{0,6:n1}s  {1}' -f $sw.Elapsed.TotalSeconds, $t; Add-Content -Encoding UTF8 "$shots\log.txt" $l; Write-Host $l }
function Is($what, $ok) { if ($ok) { Say "ok    $what" } else { $script:fails++; Say "FAIL  $what" } }
function Shot($name) {
    $script:n++; $b = [Windows.Forms.SystemInformation]::VirtualScreen
    $m = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($m)
    $g.CopyFromScreen($b.Left, $b.Top, 0, 0, $m.Size); $m.Save(('{0}\{1:00}-{2}.png' -f $shots, $script:n, $name)); $g.Dispose(); $m.Dispose()
}
function Wait-For([scriptblock]$f, [int]$s = 20) {
    $t = [Diagnostics.Stopwatch]::StartNew()
    while ($t.Elapsed.TotalSeconds -lt $s) { try { $r = & $f; if ($r) { return $r } } catch { }; Start-Sleep -Milliseconds 200 }
    return $null
}
# a control of another program by its name, through UI Automation
function Control([string]$name, $type, [int]$s = 20) {
    $c = New-Object Windows.Automation.AndCondition (
        (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name),
        (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), $type))
    Wait-For { [Windows.Automation.AutomationElement]::RootElement.FindFirst([Windows.Automation.TreeScope]::Descendants, $c) } $s
}
function Click-At([int]$x, [int]$y, [int]$hold = 60) {
    [void][W]::SetCursorPos($x, $y); Start-Sleep -Milliseconds 120
    [W]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds $hold; [W]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
    $script:clicked++
}
function Click-On($e) { $r = $e.Current.BoundingRectangle; if (-not ($r.Width -gt 0 -and $r.Width -lt 1e5)) { return } # gone meanwhile
    Click-At ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2)) }
$session = (Get-Process -Id $PID).SessionId
# its window by its title: a message box of the client's is not the client
function Launchers { @(Get-Process openfsd-client -ErrorAction SilentlyContinue | ? { $_.SessionId -eq $session -and $_.MainWindowTitle -eq 'openfsd' }) }
function Maps { $r = @(Get-Process openfsd-client -ErrorAction SilentlyContinue | ? { $_.SessionId -eq $session -and $_.MainWindowHandle -ne 0 -and $_.MainWindowTitle -like 'OBS*' }); if ($r.Count) { $r } }
# the adapters this client started, and with what those started: the real clients (one of .NET runs in its adapter's process)
function Adapters { Get-Process | ? { $_.SessionId -eq $session -and $_.Path -like "$inst\adapters\*" } }
function Clients {
    $all = @(Get-CimInstance Win32_Process | ? { $_.SessionId -eq $session })
    $in = @($all | ? { $_.ExecutablePath -like "$inst\adapters\*" }); $ids = @($in.ProcessId)
    for ($k = 0; $k -lt 4 -and $in.Count; $k++) { $in = @($all | ? { $in.ProcessId -contains $_.ParentProcessId -and $ids -notcontains $_.ProcessId -and $_.Name -ne 'conhost.exe' }); $ids += @($in.ProcessId) }
    $ids | ? { $_ } | % { Get-Process -Id $_ -ErrorAction SilentlyContinue }
}
function Open-Clients { @(Clients | ? { $_.MainWindowHandle -ne 0 }) }
# the status file of the client that is open
function Opened([int]$s) {
    Wait-For { Get-ChildItem "$settings\*\status.json" -ErrorAction SilentlyContinue |
        ? { $x = Get-Content -Raw $_ | ConvertFrom-Json; -not $x.stopped -and ($x.online -or $x.attached -or (Open-Clients).Count) } } $s
}
function Client-Front { @(Clients | % { $_.Id }) -contains (Front-Id) }
function Zips { @(Get-Content "$shots\served.txt" -ErrorAction SilentlyContinue | ? { $_ -like '*.zip *' }).Count } # adapters asked for so far
function Close-Client {
    if ($Then -and @(Clients).Count) { . $Then close | % { Say "      $_" } }
    foreach ($c in @(Open-Clients)) {
        [void]$c.CloseMainWindow()
        if ($c.WaitForExit(6000)) { Say "      $($c.ProcessName) closed" } else { Shot 'closing'; $c.Kill(); Say "      $($c.ProcessName) asked something: ended" }
    }
}
function In-Launcher([double]$x, [double]$y) { # its own units: 920 x 680 at 100 %
    $h = (Launchers)[0].MainWindowHandle; $p = New-Object W+P; [void][W]::ClientToScreen($h, [ref]$p); $k = [W]::GetDpiForWindow($h) / 96.0
    Click-At ([int]($p.X + $x * $k)) ([int]($p.Y + $y * $k)) 15 # quick fingers: shorter than a frame the processor draws
}
# the browser's empty page, at an edge that no other window covers
function Click-Browser {
    $b = @(Get-Process msedge -ErrorAction SilentlyContinue | ? { $_.SessionId -eq $session -and $_.MainWindowHandle -ne 0 })
    if (-not $b.Count) { return $false }
    $r = [Windows.Automation.AutomationElement]::FromHandle($b[0].MainWindowHandle).Current.BoundingRectangle
    foreach ($at in (0.03, 0.96), (0.97, 0.96), (0.97, 0.6), (0.03, 0.6), (0.5, 0.96)) {
        $p = New-Object W+P; $p.X = [int]($r.X + $r.Width * $at[0]); $p.Y = [int]($r.Y + $r.Height * $at[1]); $q = 0
        if ($p.Y -ge [Windows.Forms.Screen]::PrimaryScreen.WorkingArea.Bottom) { continue } # the taskbar, or off the screen
        [void][W]::GetWindowThreadProcessId([W]::WindowFromPoint($p), [ref]$q)
        if ((Get-Process -Id $q -ErrorAction SilentlyContinue).ProcessName -eq 'msedge') { Click-At $p.X $p.Y; return $null -ne (Wait-For { (In-Front) -eq 'msedge' } 2) }
    }
    return $false
}
function To-Front { if ((In-Front) -ne 'openfsd-client') { Start-Process $exe; [void](Wait-For { (In-Front) -eq 'openfsd-client' } 5); Start-Sleep -Milliseconds 500 } } # one more start only brings it there
function Press-Client {
    To-Front
    for ($k = 0; $k -lt 8; $k++) { [W]::mouse_event(0x800, 0, 0, 120, [UIntPtr]::Zero) }; Start-Sleep -Milliseconds 500 # its page may be scrolled down
    In-Launcher 771 (273 + 56 * $Row); Add-Content -Encoding UTF8 "$shots\times.txt" ('{0:HH:mm:ss.fff}  the button is pressed' -f [DateTime]::Now)
}
function Saved { @(cmdkey /list | Select-String 'target=(openfsd\S*)' | % { $_.Matches[0].Groups[1].Value }) } # passwords in the key store
# the client's files that hold this text (the lock's file cannot be read)
function Holds([string]$text) { Get-ChildItem -Recurse -File $settings -Exclude *.lock | Select-String -List -SimpleMatch $text | % { $_.Path } }
function Conf([string]$re) { (Test-Path "$settings\client.conf") -and (Select-String -Quiet -Path "$settings\client.conf" -Pattern $re) }

if ((Test-Path $settings) -or (Test-Path $inst)) { throw "this user has an openfsd client already ($settings or $inst): not touching it" }
Remove-Item "$shots\*", "$Dir\how.txt" -ErrorAction SilentlyContinue
$secrets = Saved
$env:OPENFSD_CLIENT_UPDATE_URL = "http://127.0.0.1:$Port"
$env:OPENFSD_CLIENT_UPDATE_KEY = (Get-Content "$Dir\key.txt" -TotalCount 1)
$www = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Dir `"$Dir`" -Serve $Port"
$eyes = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Dir `"$Dir`" -Watch"
$edge = $null
$button = [Windows.Automation.ControlType]::Button; $hyper = [Windows.Automation.ControlType]::Hyperlink
try {
    # ---- install
    $setup = Start-Process "$Dir\setup.exe" -PassThru
    $b = Control 'Install' $button; Is 'the installer opens' ($null -ne $b); Shot 'installer'
    Click-On $b
    $b = Control 'Finish' $button 60; Is 'one click installs it' ($null -ne $b); Shot 'installed'
    Click-On $b
    $up = $null -ne (Wait-For { Launchers })
    Is 'the client starts from the installer' $up
    if (-not $up) { Shot 'no-client'; throw 'without the client there is nothing more to try' }
    Start-Sleep 2; Shot 'first-start'
    $cmd = (Get-ItemProperty 'HKCU:\Software\Classes\openfsd\shell\open\command' -ErrorAction SilentlyContinue).'(default)'
    Is 'links are registered to it' ($cmd -eq "`"$exe`" --url `"%1`"")

    # ---- the browser
    $before = $script:clicked
    $edge = Start-Process 'msedge.exe' -PassThru -ArgumentList "--no-first-run --no-default-browser-check --disable-sync --user-data-dir=`"$Dir\edge`" --window-size=1100,800 --window-position=60,60 $Page"
    $b = Control 'Join this network' $hyper 90; Is 'the network''s page has a Join button' ($null -ne $b); Start-Sleep 1; Shot 'browser'
    Click-On $b
    $b = Wait-For { foreach ($t in 'Open', 'Open openfsd client') { $e = Control $t $button 1; if ($e) { return $e } } }
    Is 'the browser asks' ($null -ne $b); Shot 'browser-asks'
    Start-Sleep -Milliseconds 1500 # browsers ignore clicks right after a prompt appears
    Click-On $b
    Start-Sleep 1
    if (Control 'Cancel' $button 1) { Say '      the prompt is still there: clicking again'; $was = $script:clicked; Click-On $b; $script:clicked = $was }
    $front = Wait-For { (In-Front) -eq 'openfsd-client' } 8
    Start-Sleep 1; Shot 'join-page'
    Is 'the client comes to the front' ($front)
    if (-not $front) { throw "in front is $(In-Front): not typing a password into that" }
    Is 'one client runs, not two' ((Launchers).Count -eq 1)
    Is 'nothing is saved before the user says so' (-not (Conf '^net 1 link'))

    # ---- sign in, by keyboard alone; the first try with a slip in the password
    [Windows.Forms.SendKeys]::SendWait($Cid + '{TAB}a slip{ENTER}') # in one go, as a password manager does
    Is 'a wrong password is refused' ($null -ne (Wait-For { Conf '^net 1 signed off' } 20))
    Start-Sleep 1; Shot 'wrong-password'
    Is 'nothing of it is in the key store' (-not (Saved | ? { $secrets -notcontains $_ }))
    Is 'nor in the settings' ((-not (Conf '^net 1 saved')) -and $null -eq (Holds 'a slip'))
    # the password's field is empty and has the keyboard again
    [Windows.Forms.SendKeys]::SendWait(($Password -replace '([+^%~(){}\[\]])', '{$1}')); Start-Sleep -Milliseconds 300
    Shot 'typed'
    [Windows.Forms.SendKeys]::SendWait('{ENTER}')
    Is 'signed in' ($null -ne (Wait-For { Conf '^net 1 signed on' } 20))
    Start-Sleep 2; Shot 'signed-in'
    Is 'the password is in the key store' (@(Saved | ? { $secrets -notcontains $_ }).Count -eq 1)
    Is 'and not in the settings' ($null -eq (Holds $Password) -and $null -ne (Holds 'openfsd://'))

    # ---- the map: below the clients. On a computer without a graphics driver it may say that it is too slow
    $mark = $script:clicked
    In-Launcher 773 (314 + 56 * $Rows)
    $map = Wait-For { Maps } 10; Is 'the map window opens' ($null -ne $map)
    if ($map) {
        $m = $map[0]; $m.Refresh(); $cpu = $m.TotalProcessorTime; $t = [Diagnostics.Stopwatch]::StartNew()
        Start-Sleep 4; Shot 'map'
        for ($k = 0; $k -lt 12; $k++) { [W]::mouse_event(0x800, 0, 0, $(if ($k % 4 -lt 2) { 120 } else { 4294967176 }), [UIntPtr]::Zero); Start-Sleep -Milliseconds 250 }
        Shot 'map-zoomed'
        $m.Refresh(); $share = ($m.TotalProcessorTime - $cpu).TotalSeconds / $t.Elapsed.TotalSeconds
        $j = Get-Content -Raw "$settings\run\map-*.json" | ConvertFrom-Json
        Say ('      the map is {0}; a frame takes {1} ms (0: a graphics driver draws it); {2:p0} of one processor' -f $j.state, [int]$j.draw_ms, $share)
        Is 'it is online, or says that it is too slow here' ($j.state -in 'online', 'slow')
        [void]$m.CloseMainWindow(); Is 'it closes' ($m.WaitForExit(5000))
        Start-Sleep 1
    }
    $script:clicked = $mark

    # ---- the client. The first download of its adapter breaks off; the second is slow enough to read what is said
    if ($Then) { . $Then before | % { Say "      $_" } }
    Set-Content "$Dir\how.txt" cut; $mark = $script:clicked
    Press-Client; $asked = Wait-For { (Zips) -gt 0 } 10; Is 'its button asks for its adapter' ($asked)
    Start-Sleep 2; Shot 'broken-off'
    Is 'half a file installs and starts nothing' (-not (Test-Path "$inst\adapters\*\current") -and -not (Adapters))
    $script:clicked = $mark # a user whose line holds presses once
    Set-Content "$Dir\how.txt" slow
    Press-Client; Start-Sleep 2; Shot 'download'; Start-Sleep 2; Shot 'download-2'
    $st = @(Opened 60 | ? { $_ }); Remove-Item "$Dir\how.txt"; $count = $script:clicked - $before; Shot 'client-opens'; Start-Sleep 4; Shot 'client'
    Is 'pressed again, it gets the adapter and opens the client' ($st.Count -gt 0)
    if (-not $st.Count) { $st = $null }
    Say "from the browser to the open client: $count clicks"
    if ($st) {
        $first = $st[0].Directory.Name; $a = @(Get-Content "$($st[0].Directory.FullName)\args.txt" -ErrorAction SilentlyContinue)
        if ($a) {
            Say "      it is the stand-in for $first"
            Is 'it is online' ((Get-Content -Raw $st[0] | ConvertFrom-Json).online)
            Is 'it was given the password' ($a -contains 'password: given')
            Is 'not on its command line' (-not ($a -match [regex]::Escape($Password)))
            $k = $a.IndexOf('--client'); Is "it was told where the client is: $(if ($k -ge 0) { $a[$k + 1] })" ($k -ge 0 -and (Test-Path $a[$k + 1]))
        } else {
            Say "      it is $first itself: $((Get-Content -Raw $st[0]).Trim())"
            Is 'its window is there' ((Open-Clients).Count -gt 0)
            Is 'in front of the app' (Client-Front)
            if ($Then) { . $Then open | % { Say "      $_" } }
            $c = @(Clients); $c | % { Say "      $($_.Path), window `"$($_.MainWindowTitle)`"" }
            $all = Get-CimInstance Win32_Process | ? { $_.CommandLine -and $_.CommandLine.Contains($Password) -and $_.ProcessId -ne $PID -and $_.CommandLine -notlike '*windows.ps1*' }
            Is 'the password is on no command line' ($null -eq $all)
        }
    }

    # ---- the client starts again, as if a newer adapter had come while this one runs, and one from before were still there
    $run = Adapters | Select-Object -First 1
    if ($run) {
        $d = Split-Path $run.Path; $ver = Split-Path -Leaf $d; $ad = Split-Path $d; $files = @(Get-ChildItem -Recurse -File $d).Count
        Launchers | % { [void]$_.CloseMainWindow(); [void]$_.WaitForExit(5000) }
        Is 'the adapter runs on without the launcher' ($null -ne (Adapters))
        foreach ($v in '0.0.0', '99.0.0') { [void](New-Item -ItemType Directory "$ad\$v"); Set-Content "$ad\$v\readme.txt" 'made up' }
        [IO.File]::WriteAllText("$ad\current", "99.0.0`n"); [IO.File]::WriteAllText("$ad\old", "$ver`n0.0.0`n")
        Start-Process $exe -RedirectStandardError "$shots\app.log" # what it says about the next two starts
        Is 'an old adapter that nothing runs is removed' ($null -ne (Wait-For { -not (Test-Path "$ad\0.0.0") } 10))
        Start-Sleep 2
        Is "one that runs keeps its $files files" ((Test-Path $d) -and @(Get-ChildItem -Recurse -File $d).Count -eq $files)
        Is 'and stays on the list' ((Get-Content "$ad\old" -ErrorAction SilentlyContinue) -contains $ver)
        Shot 'started-again'
        [IO.File]::WriteAllText("$ad\current", "$ver`n"); Remove-Item "$ad\old" -ErrorAction SilentlyContinue; Remove-Item -Recurse "$ad\99.0.0"
    }

    # ---- a second click on a link
    $link = (Select-String -Path "$settings\client.conf" -Pattern '^net 1 link (.*)$').Matches[0].Groups[1].Value
    Start-Process $link; Start-Sleep 3
    Is 'a link to a saved network opens no second client' ((Launchers).Count -eq 1)
    Shot 'link-again'
    Start-Process ($link + '%22%20--config%20C:\x'); Start-Sleep 3
    Is 'nor does a crooked link' ((Launchers).Count -eq 1); Shot 'crooked-link'

    # ---- closed, and opened again: the adapter is there
    if ($st -and -not $KeepClient) {
        Close-Client
        if ($a) { Adapters | % { $_.Kill() } } # the stand-in has no window
        Is 'nothing of it runs on' ($null -ne (Wait-For { -not (Adapters) } 15))
        To-Front; In-Launcher 348 137 # OK, on the page about the crooked link
        Start-Sleep 2; Shot 'client-closed'
        $had = Zips; Press-Client; Start-Sleep -Milliseconds 700; Shot 'second-press'
        Is 'it opens a second time' ($null -ne (Opened 60)); Start-Sleep 4
        Is 'without a download' ((Zips) -eq $had)
        if (-not $a) { Is 'again in front of the app' (Client-Front) }
        if ($Then) { . $Then again | % { Say "      $_" } }
        Shot 'second-start'
        Close-Client; if ($a) { Adapters | % { $_.Kill() } }
        [void](Wait-For { -not (Adapters) } 15); To-Front; Start-Sleep 2; Shot 'closed-again'
        # a third time, and the user reads the browser meanwhile: the app must not bring the client up. The client may do so itself
        if (-not $a) {
            Press-Client; Start-Sleep -Milliseconds 300
            Is 'the user goes to the browser while it starts' (Click-Browser)
            [void](Opened 60); Start-Sleep 5; Shot 'user-elsewhere'; Say "      in front once it is open: $(In-Front)"
            Close-Client; [void](Wait-For { -not (Adapters) } 15)
        }
    }
} catch { $script:fails++; Say "FAIL  $_ (line $($_.InvocationInfo.ScriptLineNumber))"; Shot 'stopped' }
finally {
    # ---- away again
    if (-not $KeepClient) {
        # the real client first: its adapter's program ends with it
        try { Close-Client } catch { Say "      $_" }
        Start-Sleep 2
        Adapters | % { [void]$_.CloseMainWindow(); if (-not $_.WaitForExit(3000)) { $_.Kill(); Say "      $($_.ProcessName) ended" } }
        Maps | ? { $_ } | % { [void]$_.CloseMainWindow() }
    }
    Launchers | % { [void]$_.CloseMainWindow() }; Start-Sleep 2
    # the browser this run started, known by its profile directory, and no other
    Get-CimInstance Win32_Process -Filter "Name='msedge.exe'" | ? { $_.CommandLine -like "*$Dir\edge*" } |
        % { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Set-Content "$shots\end" 1; if (-not $eyes.WaitForExit(4000)) { Stop-Process -Id $eyes.Id -Force }; Remove-Item "$shots\end"
    if ($www) { Stop-Process -Id $www.Id -Force -ErrorAction SilentlyContinue }
    if (Test-Path "$inst\uninstall.exe") {
        Start-Process "$inst\uninstall.exe" "/S _?=$inst" -Wait
        Is 'the uninstaller takes the client away' (-not (Test-Path $exe))
        Is 'and its links' (-not (Test-Path 'HKCU:\Software\Classes\openfsd'))
        Remove-Item -Recurse -Force $inst -ErrorAction SilentlyContinue
    }
    # what this run saved: the settings, and the password in the key store
    Saved | ? { $secrets -notcontains $_ } | % { cmdkey "/delete:$_" } | Out-Null
    if (Test-Path $settings) { Copy-Item "$settings\client.conf" "$shots\client.conf.txt" -ErrorAction SilentlyContinue; Remove-Item -Recurse -Force $settings }
    Remove-Item -Recurse -Force "$Dir\edge" -ErrorAction SilentlyContinue
}
Say "$($script:fails) failures"
exit [int]($script:fails -gt 0)
