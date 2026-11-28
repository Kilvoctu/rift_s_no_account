$ErrorActionPreference = 'SilentlyContinue'
$Root = $env:RIFT_PASSTHROUGH_ROOT
$Bin = $env:RIFT_PASSTHROUGH_BIN
$LogDir = $env:RIFT_PASSTHROUGH_LOGDIR
if (-not $Bin -or -not $LogDir) { exit 1 }

$ovLog = Join-Path $LogDir 'overlay.log'
$fsOut = Join-Path $LogDir 'camera_fs_diag.log'
$fsErr = Join-Path $LogDir 'camera_fs_diag.err'
$fsExe = Join-Path $Bin 'camera_fs_diag.exe'

function Restart-FrameServer($reason) {
    Write-Output "$(Get-Date -Format s) watchdog: $reason - restarting frame server"
    Get-Process camera_fs_diag -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep -Seconds 3
    Start-Process -FilePath $fsExe `
        -ArgumentList '--dump','--nohid','--nofmt','--norekick' `
        -WorkingDirectory $Bin `
        -RedirectStandardOutput $fsOut -RedirectStandardError $fsErr | Out-Null
}

$lastSeq = $null
$stable = 0
while ($true) {
    Start-Sleep -Seconds 5

    if (-not (Get-Process steamvr_overlay -ErrorAction SilentlyContinue)) { continue }

    if (-not (Get-Process camera_fs_diag -ErrorAction SilentlyContinue)) {
        Restart-FrameServer 'frame server died'
        $stable = 0; $lastSeq = $null
        Start-Sleep -Seconds 15
        continue
    }

    if (-not (Test-Path $ovLog)) { continue }
    $lines = Get-Content $ovLog -Tail 40
    $tick = $lines | Where-Object { $_ -match '\[tick\].*seq=(\d+)' } | Select-Object -Last 1
    if (-not $tick) { continue }
    $m = [regex]::Match($tick, 'seq=(\d+)')
    if (-not $m.Success) { continue }
    $seq = [int64]$m.Groups[1].Value

    if ($null -ne $lastSeq -and $seq -eq $lastSeq) { $stable++ } else { $stable = 0 }
    $lastSeq = $seq

    if ($stable -ge 3) {
        Restart-FrameServer "shm seq frozen at $seq"
        $stable = 0; $lastSeq = $null
        Start-Sleep -Seconds 15
    }
}
