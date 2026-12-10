# Experiment T7 (student 4): a fresh server for every N so the initial state is identical.
param([int]$Port = 50707, [int]$Repeats = 3, [int]$Requests = 50, [string]$Name = 'bench')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$data = Join-Path $root "out\$Name"
if (Test-Path $data) { Remove-Item $data -Recurse -Force }
New-Item -ItemType Directory -Force $data | Out-Null

foreach ($n in 1, 5, 10) {
    for ($run = 1; $run -le $Repeats; $run++) {
        $psi = New-Object Diagnostics.ProcessStartInfo
        $psi.FileName = Join-Path $root 'bin\server.exe'
        $psi.Arguments = "--port $Port --data `"$data\server`""
        $psi.WorkingDirectory = $root
        $psi.UseShellExecute = $false
        $psi.RedirectStandardInput = $true
        $psi.RedirectStandardOutput = $true
        $server = [Diagnostics.Process]::Start($psi)
        try {
            $line = $server.StandardOutput.ReadLine()
            if (-not ($line -match 'SERVER PID=(\d+)')) { throw 'server did not start' }
            & (Join-Path $root 'bin\loadtest.exe') --port $Port --clients $n --requests $Requests --server-pid $Matches[1] --data $data
            $server.StandardInput.WriteLine('stop')
            [void]$server.WaitForExit(15000)
        }
        finally { if (-not $server.HasExited) { $server.Kill() } }
    }
}
Write-Host "Results: $data\t7_results.csv"
