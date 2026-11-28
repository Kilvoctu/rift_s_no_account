param(
    [Parameter(Mandatory = $true)][string]$Script,
    [switch]$Wait
)

$arguments = @(
    '-NoProfile',
    '-ExecutionPolicy', 'Bypass',
    '-File', ('"' + $Script + '"')
)

if ($Wait) {
    Start-Process powershell -Verb RunAs -ArgumentList $arguments -Wait
} else {
    Start-Process powershell -Verb RunAs -ArgumentList $arguments | Out-Null
}
