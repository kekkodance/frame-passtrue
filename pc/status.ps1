param([string]$SteamVRPath = '')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\common.ps1"
$steamVR = Find-SteamVR $SteamVRPath -Installed
Write-Host "SteamVR: $steamVR"
foreach ($path in (Get-ProxyPaths $steamVR)) {
    if (Test-OwnedProxyDll $path) {
        $bytes = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path))
        $build = [regex]::Match($bytes, 'frame-passtrue-d3d11-proxy:([a-zA-Z0-9.+-]+)').Groups[1].Value
        Write-Host "${path}: installed ($build)"
    } elseif (Test-Path -LiteralPath $path) { Write-Warning "Unrelated DLL: $path" }
    else { Write-Host "${path}: not installed" }
}
$stateDir = Join-Path $env:LOCALAPPDATA 'frame-passtrue'
if (Test-Path -LiteralPath "$stateDir\config.ini") { Get-Content -LiteralPath "$stateDir\config.ini" }
foreach ($role in 'vrcompositor','vrserver') {
    $file = "$stateDir\$role.state"
    if (!(Test-Path -LiteralPath $file)) { Write-Host "${role}: no runtime state"; continue }
    $lines = Get-Content -LiteralPath $file
    $live = Get-Process -Name $role -ErrorAction SilentlyContinue | Where-Object {
        $lines -contains "pid=$($_.Id)" -and $_.StartTime -le (Get-Item -LiteralPath $file).LastWriteTime
    }
    if (!$live) { Write-Warning "${role}: stale state from an earlier session"; continue }
    Write-Host "--- $role ---"
    $lines
}
