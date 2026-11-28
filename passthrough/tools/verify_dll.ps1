$ErrorActionPreference = 'SilentlyContinue'

$stock  = '34404979F32AC310922C8AC725DE2B4A4C83D24ABFD667917702B16B45A4A4C2'
$broken = 'DABB1A3B91E16D51E9C017AD3FC6112F8BAADAB4E5E795E074BD74A3B5C91525'

$base = $env:OculusBase
if (-not $base) { $base = 'D:\Meta Horizon\' }
$dll = Join-Path $base 'Support\oculus-runtime\server-plugins\RiftS.dll'

if (-not (Test-Path $dll)) {
    Write-Host "Warning: RiftS.dll not found at $dll" -ForegroundColor Yellow
    exit 0
}

$hash = (Get-FileHash $dll -Algorithm SHA256).Hash
if ($hash -eq $broken) {
    Write-Host 'ABORT: the installed RiftS.dll is the known-bad patched version.' -ForegroundColor Red
    Write-Host 'Controller tracking will break. Restore the stock DLL from your Oculus installer.' -ForegroundColor Red
    exit 2
}
if ($hash -eq $stock) {
    Write-Host 'RiftS.dll: stock (OK).'
    exit 0
}
Write-Host "Warning: RiftS.dll hash is unknown ($hash). If tracking misbehaves, restore the stock DLL." -ForegroundColor Yellow
exit 0
