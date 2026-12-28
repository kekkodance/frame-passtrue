# frame-passtrue Windows PC uninstaller
# Removes only d3d11.dll copies verified as owned by frame-passtrue.
param(
    [string]$SteamVRPath = "",
    [switch]$ForceStopSteamVR
)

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
    throw "Could not auto-detect SteamVR. Pass -SteamVRPath '<path>'."
}

function Test-OwnedProxyDll {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return $false }
    try {
        $vi = (Get-Item $Path).VersionInfo
        if ($vi.ProductName -ne "frame-passtrue") { return $false }
        $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path))
        return $text.Contains("frame-passtrue-d3d11-proxy:")
    } catch {
        return $false
    }
}

$SteamVR = Find-SteamVR -Explicit $SteamVRPath
$Targets = @(
    (Join-Path $SteamVR "bin\win64\d3d11.dll"),
    (Join-Path $SteamVR "drivers\vrlink\bin\win64\d3d11.dll")
)

$vrProcs = Get-Process -Name "vrcompositor","vrserver","vrmonitor" -ErrorAction SilentlyContinue
if ($vrProcs) {
    if ($ForceStopSteamVR) {
        Write-Host "[frame-passtrue] Stopping running SteamVR processes..." -ForegroundColor Yellow
        $vrProcs | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 2
    } else {
        throw "SteamVR is currently running ($($vrProcs.Name -join ', ')). Close SteamVR first or re-run with -ForceStopSteamVR."
    }
}

foreach ($t in $Targets) {
    if (Test-Path $t) {
        if (Test-OwnedProxyDll $t) {
            Remove-Item -Path $t -Force
            Write-Host "[frame-passtrue] Removed $t" -ForegroundColor Green
        } else {
            Write-Host "[frame-passtrue] WARNING: Leaving $t untouched (not owned by frame-passtrue)." -ForegroundColor Yellow
        }
    } else {
        Write-Host "[frame-passtrue] Not present: $t"
    }
}

$StateDir = Join-Path $env:LOCALAPPDATA "frame-passtrue"
if (Test-Path $StateDir) {
    Remove-Item -Path $StateDir -Recurse -Force -ErrorAction SilentlyContinue
    Write-Host "[frame-passtrue] Cleaned $StateDir"
}

Write-Host "[frame-passtrue] Uninstall complete. PC SteamVR is back to 100% stock." -ForegroundColor Cyan
