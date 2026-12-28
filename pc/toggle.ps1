# Quick enable/disable toggle for frame-passtrue on Windows PC (takes effect on next SteamVR start)
param(
    [ValidateSet("on", "off", "status")]
    [string]$Mode = "status"
)

$StateDir = Join-Path $env:LOCALAPPDATA "frame-passtrue"
$CfgPath = Join-Path $StateDir "config.ini"

if ($Mode -eq "status") {
    if (Test-Path $CfgPath) { Get-Content $CfgPath } else { Write-Output "enabled=1 (default)" }
    exit 0
}

New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
$val = if ($Mode -eq "on") { "1" } else { "0" }
Set-Content -Path $CfgPath -Value "enabled=$val" -Encoding ASCII
Write-Host "[frame-passtrue] Set enabled=$val in $CfgPath (restart SteamVR to apply)." -ForegroundColor Cyan
