$ErrorActionPreference = 'SilentlyContinue'

# Watchdog is non-elevated; find it by its command line.
Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" |
    Where-Object { $_.CommandLine -like '*watchdog.ps1*' } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force }

Get-Process steamvr_overlay,camera_fs_diag -ErrorAction SilentlyContinue |
    Stop-Process -Force

Write-Output 'Passthrough stopped.'
