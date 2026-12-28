# frame-passtrue Windows PC status checker
param([string]$SteamVRPath = "")

$ErrorActionPreference = "Stop"

function Find-SteamVR {
    param([string]$Explicit)
    if ($Explicit) { return $Explicit }
    $saved = Join-Path $env:LOCALAPPDATA "frame-passtrue\steamvr-path.txt"
    if (Test-Path -LiteralPath $saved) { return (Get-Content -LiteralPath $saved -Raw).Trim() }
    $candidates = @(
        "C:\Program Files (x86)\Steam\steamapps\common\SteamVR",
        "C:\Program Files\Steam\steamapps\common\SteamVR"
    )
    try {
        $steamReg = (Get-ItemProperty "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
        if ($steamReg) {
            $steamReg = $steamReg -replace '/', '\'
            $candidates = @((Join-Path $steamReg "steamapps\common\SteamVR")) + $candidates
        }
    } catch {}
    foreach ($c in ($candidates | Select-Object -Unique)) {
        if (Test-Path (Join-Path $c "bin\win64\vrcompositor.exe")) { return $c }
    }
    return $null
}

Write-Host "=== frame-passtrue (Windows PC D3D11 Shader Proxy) ===" -ForegroundColor Cyan
$SteamVR = Find-SteamVR -Explicit $SteamVRPath
Write-Host "SteamVR path  : $(if ($SteamVR) { $SteamVR } else { 'NOT FOUND' })"

if ($SteamVR) {
    foreach ($rel in @("bin\win64\d3d11.dll", "drivers\vrlink\bin\win64\d3d11.dll")) {
        $p = Join-Path $SteamVR $rel
        if (Test-Path $p) {
            $vi = (Get-Item $p).VersionInfo
            $owned = ($vi.ProductName -eq "frame-passtrue")
            $tag = if ($owned) { "INSTALLED ($($vi.ProductName) v$($vi.FileVersion))" } else { "FOREIGN DLL ($($vi.ProductName))" }
            Write-Host ("{0,-38}: {1}" -f $rel, $tag) -ForegroundColor $(if ($owned) { "Green" } else { "Yellow" })
        } else {
            Write-Host ("{0,-38}: NOT INSTALLED" -f $rel)
        }
    }
}

$StateDir = Join-Path $env:LOCALAPPDATA "frame-passtrue"
$CfgPath = Join-Path $StateDir "config.ini"
if (Test-Path $CfgPath) {
    Write-Host "Config        : $((Get-Content $CfgPath -Raw).Trim()) ($CfgPath)"
} else {
    Write-Host "Config        : default (enabled=1)"
}

foreach ($sf in @("vrcompositor.state", "vrserver.state")) {
    $sp = Join-Path $StateDir $sf
    Write-Host ""
    if (Test-Path $sp) {
        Write-Host "--- $sf ---" -ForegroundColor Cyan
        Get-Content $sp | ForEach-Object { Write-Host "  $_" }
    } else {
        Write-Host "--- $sf : none yet ---"
    }
}
