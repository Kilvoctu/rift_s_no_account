$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Bin = Join-Path $Root 'bin'
$Tools = Join-Path $Root 'tools'
$LogDir = Join-Path $env:TEMP 'RiftSPassthrough'
New-Item -ItemType Directory -Force $LogDir | Out-Null

$env:RIFT_PASSTHROUGH_ROOT = $Root
$env:RIFT_PASSTHROUGH_BIN = $Bin
$env:RIFT_PASSTHROUGH_LOGDIR = $LogDir
# Elevated children do not inherit these variables, so persist them.
@($Bin, $LogDir) | Set-Content (Join-Path $LogDir 'paths.txt')

Write-Host '=== Rift S passthrough ==='
Write-Host ''

Write-Host 'Checking tracking DLL...'
& (Join-Path $Tools 'verify_dll.ps1')
if ($LASTEXITCODE -eq 2) { Write-Host 'Startup aborted.' -ForegroundColor Red; exit 1 }

Write-Host ''
if (-not (Get-Process vrserver -ErrorAction SilentlyContinue)) {
    $steamPaths = @()
    $steamReg = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -Name SteamPath -ErrorAction SilentlyContinue).SteamPath
    if ($steamReg) { $steamPaths += (Join-Path $steamReg 'steamapps\common\SteamVR\bin\win64\vrstartup.exe') }
    $steamPaths += (Join-Path $env:ProgramFiles 'Steam\steamapps\common\SteamVR\bin\win64\vrstartup.exe')
    $steamPaths += (Join-Path ${env:ProgramFiles(x86)} 'Steam\steamapps\common\SteamVR\bin\win64\vrstartup.exe')
    $steamPaths += 'D:\Program Files\Steam\steamapps\common\SteamVR\bin\win64\vrstartup.exe'
    $vrExe = $steamPaths | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $vrExe) { Write-Host 'SteamVR not found. Install SteamVR first.' -ForegroundColor Red; exit 1 }
    Write-Host "Starting SteamVR: $vrExe"
    Start-Process -FilePath $vrExe | Out-Null
    Write-Host 'Waiting 30 s for SteamVR to settle...'
    Start-Sleep -Seconds 30
} else {
    Write-Host 'SteamVR already running.'
}

Write-Host ''
if (-not (Get-Process camera_fs_diag -ErrorAction SilentlyContinue)) {
    $fs = Join-Path $Bin 'camera_fs_diag.exe'
    $p = Start-Process -FilePath $fs `
            -ArgumentList '--dump','--nohid','--nofmt','--norekick' `
            -WorkingDirectory $Bin `
            -RedirectStandardOutput (Join-Path $LogDir 'camera_fs_diag.log') `
            -RedirectStandardError (Join-Path $LogDir 'camera_fs_diag.err') -PassThru
    Write-Host "Frame server started (PID $($p.Id))."
    Start-Sleep -Seconds 8
} else {
    Write-Host 'Frame server already running.'
}

Write-Host ''
if (-not (Get-Process steamvr_overlay -ErrorAction SilentlyContinue)) {
    Write-Host 'UAC incoming - the SteamVR overlay needs elevation.' -ForegroundColor Yellow
    & (Join-Path $Tools 'request_elevation.ps1') -Script (Join-Path $Tools 'start_overlay.ps1')
} else {
    Write-Host 'Overlay already running.'
}

Write-Host ''
$watchdog = Join-Path $Tools 'watchdog.ps1'
$runningWatchdog = Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" |
    Where-Object { $_.CommandLine -like '*watchdog.ps1*' }
if (-not $runningWatchdog) {
    Start-Process powershell -ArgumentList @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass',
        '-File', ('"' + $watchdog + '"')
    ) -WindowStyle Hidden `
      -RedirectStandardOutput (Join-Path $LogDir 'watchdog.log') `
      -RedirectStandardError (Join-Path $LogDir 'watchdog.err') | Out-Null
    Write-Host 'Watchdog started (restarts the frame server if it freezes).'
} else {
    Write-Host 'Watchdog already running.'
}

Write-Host ''
Write-Host 'Done. Press the Oculus button for the SteamVR environment.' -ForegroundColor Green
Write-Host 'Passthrough starts OFF - CLAP the controllers together to toggle it.' -ForegroundColor Green
Write-Host 'Logs: ' $LogDir
