# frame-passtrue Windows PC installer
# Installs the ownership-marked d3d11.dll shader proxy to SteamVR without modifying
# any Valve files on disk. Survives SteamVR updates automatically.
param(
    [string]$SteamVRPath = "",
    [switch]$ForceStopSteamVR
)

$ErrorActionPreference = "Stop"

$PcDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$SrcDll = Join-Path $PcDir "dist\d3d11.dll"

function Find-SteamVR {
    param([string]$Explicit)
    if ($Explicit) {
        if (Test-Path (Join-Path $Explicit "bin\win64\vrcompositor.exe")) { return $Explicit }
        throw "SteamVR not found at explicit path: $Explicit"
    }
    $candidates = @(
        "C:\Program Files (x86)\Steam\steamapps\common\SteamVR",
        "C:\Program Files\Steam\steamapps\common\SteamVR"
    )
    try {
        $steamReg = (Get-ItemProperty "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
        if ($steamReg) {
            $steamReg = $steamReg -replace '/', '\'
            $candidates = @((Join-Path $steamReg "steamapps\common\SteamVR")) + $candidates
            $vdf = Join-Path $steamReg "steamapps\libraryfolders.vdf"
            if (Test-Path $vdf) {
                $content = Get-Content $vdf -Raw
                foreach ($m in [regex]::Matches($content, '"path"\s+"([^"]+)"')) {
                    $lib = $m.Groups[1].Value -replace '\\\\', '\'
                    $candidates += (Join-Path $lib "steamapps\common\SteamVR")
                }
            }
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
        $bytes = [IO.File]::ReadAllBytes($Path)
        $marker = [Text.Encoding]::ASCII.GetBytes("frame-passtrue-d3d11-proxy:")
        $text = [Text.Encoding]::ASCII.GetString($bytes)
        return $text.Contains("frame-passtrue-d3d11-proxy:")
    } catch {
        return $false
    }
}

if (-not (Test-Path $SrcDll)) {
    throw "Missing built DLL at $SrcDll. Run pc\build.ps1 first."
}
if (-not (Test-OwnedProxyDll $SrcDll)) {
    throw "Source DLL failed frame-passtrue ownership verification: $SrcDll"
}

$SteamVR = Find-SteamVR -Explicit $SteamVRPath
Write-Host "[frame-passtrue] SteamVR: $SteamVR" -ForegroundColor Cyan

$Targets = @(
    (Join-Path $SteamVR "bin\win64\d3d11.dll"),
    (Join-Path $SteamVR "drivers\vrlink\bin\win64\d3d11.dll")
)

foreach ($t in $Targets) {
    $parent = Split-Path -Parent $t
    if (-not (Test-Path $parent)) {
        throw "Expected SteamVR directory missing: $parent"
    }
    if ((Test-Path $t) -and (-not (Test-OwnedProxyDll $t))) {
        throw "Refusing to overwrite unrelated d3d11.dll at $t (not owned by frame-passtrue)."
    }
}

# Check for running SteamVR processes that would lock d3d11.dll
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
    Copy-Item -Path $SrcDll -Destination $t -Force
    Write-Host "[frame-passtrue] Installed $t" -ForegroundColor Green
}

$StateDir = Join-Path $env:LOCALAPPDATA "frame-passtrue"
New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
$CfgPath = Join-Path $StateDir "config.ini"
if (-not (Test-Path $CfgPath)) {
    Set-Content -Path $CfgPath -Value "enabled=1" -Encoding ASCII
}

$vi = (Get-Item $Targets[0]).VersionInfo
Write-Host "[frame-passtrue] Verified DLL Properties: $($vi.ProductName) v$($vi.FileVersion) - $($vi.FileDescription)" -ForegroundColor Green
Write-Host "[frame-passtrue] Zero Valve files modified. Run pc\status.ps1 after launching SteamVR." -ForegroundColor Cyan
