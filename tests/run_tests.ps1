# Integration tests T1-T6 (student 4). Synchronisation is done by waiting for real output lines.
param([int]$Port = 50707)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root 'bin'
$data = Join-Path $root 'out\tests'
if (Test-Path $data) { Remove-Item $data -Recurse -Force }
New-Item -ItemType Directory -Force $data | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
try { [Console]::InputEncoding = $utf8 } catch {}

$script:transcript = New-Object System.Collections.ArrayList
$script:failed = 0
$script:apps = New-Object System.Collections.ArrayList

function Start-App([string]$name, [string]$exe, [string]$arguments) {
    $psi = New-Object Diagnostics.ProcessStartInfo
    $psi.FileName = Join-Path $bin $exe
    $psi.Arguments = $arguments
    $psi.WorkingDirectory = $root
    $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.StandardOutputEncoding = $utf8
    $app = @{ name = $name; p = [Diagnostics.Process]::Start($psi); task = $null
              pending = New-Object System.Collections.ArrayList }
    [void]$script:apps.Add($app)
    return $app
}

# Returns the first unconsumed output line matching the pattern, or $null after the timeout.
function Wait-Line($app, [string]$pattern, [int]$timeoutMs = 12000) {
    for ($i = 0; $i -lt $app.pending.Count; $i++) {
        if ($app.pending[$i] -match $pattern) { $line = $app.pending[$i]; $app.pending.RemoveAt($i); return $line }
    }
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.ElapsedMilliseconds -lt $timeoutMs) {
        if (-not $app.task) { $app.task = $app.p.StandardOutput.ReadLineAsync() }
        if (-not $app.task.Wait([int]($timeoutMs - $watch.ElapsedMilliseconds) + 1)) { break }
        $line = $app.task.Result
        $app.task = $null
        if ($null -eq $line) { break }
        [void]$script:transcript.Add("$($app.name)< $line")
        if ($line -match $pattern) { return $line }
        [void]$app.pending.Add($line)
    }
    return $null
}

function Send-Cmd($app, [string]$command) {
    [void]$script:transcript.Add("$($app.name)> $command")
    $app.p.StandardInput.WriteLine($command)
    $app.p.StandardInput.Flush()
}

# Sends a command and waits for the RES line.
function Invoke-Cmd($app, [string]$command) {
    Send-Cmd $app $command
    return Wait-Line $app '^RES;'
}

function Check([string]$name, [bool]$condition) {
    if ($condition) { $text = "PASS  $name" } else { $text = "FAIL  $name"; $script:failed++ }
    Write-Host $text
    [void]$script:transcript.Add($text)
}

function Start-Client([string]$id, [string]$label = $id) {
    $c = Start-App $label 'client.exe' "--port $Port --id $id --data `"$data`""
    [void](Wait-Line $c '^RES;')
    return $c
}

# True if no pending line of the client matches. Call after a PROBE round trip.
function Has-No($app, [string]$pattern) {
    return -not ($app.pending | Where-Object { $_ -match $pattern })
}

try {
    $server = Start-App 'server' 'server.exe' "--port $Port --data `"$data`""
    $hello = Wait-Line $server '^SERVER PID='
    if (-not ($hello -match 'SERVER PID=(\d+) HISTORY PID=(\d+)')) { throw 'server did not start' }
    $serverPid = [int]$Matches[1]; $historyPid = [int]$Matches[2]

    Write-Host '--- T1: three clients, PROBE through both IPC'
    $a = Start-Client 'A'; $b = Start-Client 'B'; $c = Start-Client 'C'
    Check 'T1 probe A' ((Invoke-Cmd $a 'probe tokA') -match ';OK;tokA')
    Check 'T1 probe B' ((Invoke-Cmd $b 'probe tokB') -match ';OK;tokB')
    Check 'T1 probe C' ((Invoke-Cmd $c 'probe tokC') -match ';OK;tokC')
    $pids = "server=$serverPid history=$historyPid A=$($a.p.Id) B=$($b.p.Id) C=$($c.p.Id)"
    Write-Host "PIDs: $pids"; [void]$script:transcript.Add("PIDs: $pids")

    Write-Host '--- T2: control scenario of variant 6'
    Check 'A join study' ((Invoke-Cmd $a 'join study') -match ';OK;study')
    Check 'B join study' ((Invoke-Cmd $b 'join study') -match ';OK;study')
    Check 'A gets EVT JOIN B' ([bool](Wait-Line $a '^EVT;JOIN;study;B'))
    Check 'C join dev' ((Invoke-Cmd $c 'join dev') -match ';OK;dev')
    Check 'A send M1' ((Invoke-Cmd $a 'send M1 study Hello') -match ';OK;M1')
    Check 'B receives M1' ([bool](Wait-Line $b '^EVT;MESSAGE;M1;study;A;Hello'))
    Check 'B send M2' ((Invoke-Cmd $b 'send M2 study Reply') -match ';OK;M2')
    Check 'A receives M2' ([bool](Wait-Line $a '^EVT;MESSAGE;M2;study;B;Reply'))
    Check 'C send M3' ((Invoke-Cmd $c 'send M3 dev Code') -match ';OK;M3')
    # Round trips act as a barrier: any M3 event would arrive before these replies.
    [void](Invoke-Cmd $c 'probe barrier'); [void](Invoke-Cmd $a 'probe barrier'); [void](Invoke-Cmd $b 'probe barrier')
    Check 'A and B did not receive M3' ((Has-No $a 'MESSAGE;M3') -and (Has-No $b 'MESSAGE;M3'))
    Check 'A join dev' ((Invoke-Cmd $a 'join dev') -match ';OK;dev')
    Check 'A history dev -> M3' ((Invoke-Cmd $a 'history dev') -match ';OK;1;M3;C;Code')
    Check 'B history dev -> CONFLICT' ((Invoke-Cmd $b 'history dev') -match ';ERR;CONFLICT')

    Write-Host '--- T5: close client B without QUIT'
    $b.p.Kill(); [void]$b.p.WaitForExit(5000)
    Check 'A gets EVT LEAVE study B' ([bool](Wait-Line $a '^EVT;LEAVE;study;B'))
    Check 'other clients keep working' ((Invoke-Cmd $c 'probe afterB') -match ';OK;afterB')
    $b = Start-Client 'B' 'B2'
    Check 'reconnected B is not a member: M4 -> CONFLICT' ((Invoke-Cmd $b 'send M4 study Bye') -match ';ERR;CONFLICT')
    Check 'A history study -> M1,M2' ((Invoke-Cmd $a 'history study') -match ';OK;2;M1;A;Hello;M2;B;Reply$')
    $csv = Join-Path $data 'history.csv'
    $stream = New-Object IO.StreamReader((New-Object IO.FileStream($csv, 'Open', 'Read', 'ReadWrite')))
    $rows = @($stream.ReadToEnd() -split "`n" | Where-Object { $_ }); $stream.Close()
    Check 'history.csv has exactly M1, M2, M3' ($rows.Count -eq 4 -and $rows[1] -like 'M1,*' -and $rows[2] -like 'M2,*' -and $rows[3] -like 'M3,*')
    $rows | Set-Content -Encoding utf8 (Join-Path $data 'history_after_T2.csv')

    Write-Host '--- T3: concurrent requests'
    Check 'B rejoins study' ((Invoke-Cmd $b 'join study') -match ';OK;study')
    Send-Cmd $a 'send T3A study from-A'
    Send-Cmd $b 'send T3B study from-B'
    Send-Cmd $c 'probe during'
    Check 'A accepted' ([bool](Wait-Line $a '^RES;\d+;OK;T3A'))
    Check 'B accepted' ([bool](Wait-Line $b '^RES;\d+;OK;T3B'))
    Check 'C probe answered' ([bool](Wait-Line $c '^RES;\d+;OK;during'))
    Check 'cross delivery' ([bool](Wait-Line $a 'MESSAGE;T3B') -and [bool](Wait-Line $b 'MESSAGE;T3A'))
    $h = Invoke-Cmd $a 'history study'
    Check 'consistent history (4 messages)' ($h -match ';OK;4;' -and $h -match 'T3A' -and $h -match 'T3B')

    Write-Host '--- T4: validation'
    Check 'unknown operation' ((Invoke-Cmd $c 'raw DANCE') -match ';ERR;UNKNOWN_OP')
    Check 'unknown room' ((Invoke-Cmd $c 'join kitchen') -match ';ERR;NOT_FOUND')
    Check 'bad argument count' ((Invoke-Cmd $c 'raw SEND;X1') -match ';ERR;BAD_REQUEST')
    Check 'text longer than 80' ((Invoke-Cmd $c ('send X2 dev ' + ('x' * 81))) -match ';ERR;BAD_REQUEST')
    Check 'duplicate message id' ((Invoke-Cmd $c 'send M1 dev again') -match ';ERR;DUPLICATE')
    $dup = Start-Client 'A' 'A-dup'
    Check 'duplicate client id rejected' ($dup.p.WaitForExit(5000) -and $dup.p.ExitCode -eq 1 -and [bool]($script:transcript -match '^A-dup< RES;1;ERR;DUPLICATE'))
    Check 'valid sessions still work' ((Invoke-Cmd $a 'probe still') -match ';OK;still')

    Write-Host '--- T6: helper process terminated'
    Stop-Process -Id $historyPid -Force -Confirm:$false
    Wait-Process -Id $historyPid -ErrorAction SilentlyContinue
    Check 'PROBE -> HELPER_ERROR' ((Invoke-Cmd $a 'probe dead') -match ';ERR;HELPER_ERROR')
    Check 'SEND -> HELPER_ERROR' ((Invoke-Cmd $a 'send M9 study lost') -match ';ERR;HELPER_ERROR')
    Check 'safe operation still works' ((Invoke-Cmd $c 'leave dev') -match ';OK;dev')

    foreach ($client in @($a, $b, $c)) { Send-Cmd $client 'quit' }
    Check 'clients exit' ($a.p.WaitForExit(15000) -and $b.p.WaitForExit(15000) -and $c.p.WaitForExit(15000))
    Send-Cmd $server 'stop'
    Check 'server exits cleanly' ($server.p.WaitForExit(15000) -and $server.p.ExitCode -eq 0)
}
finally {
    # Only processes started by this script are terminated.
    foreach ($app in $script:apps) { if (-not $app.p.HasExited) { $app.p.Kill() } }
    $script:transcript | Set-Content -Encoding utf8 (Join-Path $data 'transcript.txt')
}
Write-Host "Failed checks: $script:failed"
exit $script:failed
