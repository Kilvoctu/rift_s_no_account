$ErrorActionPreference = 'Stop'
$Bin = $env:RIFT_PASSTHROUGH_BIN
$LogDir = $env:RIFT_PASSTHROUGH_LOGDIR

if (-not $Bin -or -not $LogDir) {
    $cfg = Join-Path $env:TEMP 'RiftSPassthrough\paths.txt'
    if (Test-Path $cfg) {
        $lines = @(Get-Content $cfg)
        if ($lines.Count -ge 2) { $Bin = $lines[0]; $LogDir = $lines[1] }
    }
}
if (-not $Bin -or -not $LogDir) {
    Write-Error 'Overlay paths are not available (run Passthrough.cmd first).'
    exit 1
}

if (Get-Process steamvr_overlay -ErrorAction SilentlyContinue) {
    Write-Output 'Overlay already running.'
    exit 0
}

$exe = Join-Path $Bin 'steamvr_overlay.exe'
$p = Start-Process -FilePath $exe -WorkingDirectory $Bin `
        -RedirectStandardOutput (Join-Path $LogDir 'overlay.log') `
        -RedirectStandardError (Join-Path $LogDir 'overlay.err') -PassThru
Write-Output "Overlay started elevated (PID $($p.Id))."
