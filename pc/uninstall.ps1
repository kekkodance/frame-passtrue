param([string]$SteamVRPath = '', [switch]$ForceStopSteamVR)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
$steamVR = Find-SteamVR $SteamVRPath -Installed
$targets = @(Get-ProxyPaths $steamVR)
Assert-SteamVRClosed -ForceStopSteamVR:$ForceStopSteamVR
foreach ($target in $targets) {
    if (Test-OwnedProxyDll $target) {
        Remove-Item -LiteralPath $target -Force
        Write-Host "[frame-passtrue] Removed $target"
    } elseif (Test-Path -LiteralPath $target) {
        Write-Warning "Leaving unrelated file untouched: $target"
    }
}
foreach ($target in $targets) {
    if (Test-OwnedProxyDll $target) { throw "Could not remove $target. Run uninstall again with SteamVR closed." }
}
$stateDir = Join-Path $env:LOCALAPPDATA 'frame-passtrue'
foreach ($name in 'config.ini','vrcompositor.state','vrserver.state','status.ps1','toggle.ps1',
                  'steamvr-path.txt','uninstall.ps1','common.ps1') {
    if ([IO.File]::Exists("$stateDir\$name")) { [IO.File]::Delete("$stateDir\$name") }
}
if ((Test-Path -LiteralPath $stateDir) -and !(Get-ChildItem -LiteralPath $stateDir -Force)) {
    [IO.Directory]::Delete($stateDir)
}
Write-Host "[frame-passtrue] Uninstall complete for $steamVR."
