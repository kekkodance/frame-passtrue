param(
    [string]$SteamVRPath = '',
    [switch]$ForceStopSteamVR,
    [string]$PackageDir = $PSScriptRoot
)
$ErrorActionPreference = 'Stop'
# The one-line bootstrap runs in memory, including the shared helpers.
. ([scriptblock]::Create([IO.File]::ReadAllText("$PackageDir\common.ps1")))
$source = Join-Path $PackageDir 'dist\d3d11.dll'
if (!(Test-OwnedProxyDll $source)) { throw "Invalid or missing frame-passtrue proxy: $source" }
$steamVR = Find-SteamVR $SteamVRPath
$targets = @(Get-ProxyPaths $steamVR)
$stateDir = Join-Path $env:LOCALAPPDATA 'frame-passtrue'
Write-Host "[frame-passtrue] SteamVR: $steamVR"
Assert-SteamVRClosed -ForceStopSteamVR:$ForceStopSteamVR
foreach ($target in $targets) {
    if (!(Test-Path -LiteralPath (Split-Path $target) -PathType Container)) {
        throw "Missing SteamVR directory for $target"
    }
    if ((Test-Path -LiteralPath $target) -and !(Test-OwnedProxyDll $target)) {
        throw "Refusing to overwrite unrelated d3d11.dll at $target"
    }
}

# Stage on the destination volumes. Preserve the previous DLLs and maintenance
# tools until every replacement (including both post-install hashes) succeeds.
$id = [guid]::NewGuid().ToString('N')
$files = [ordered]@{}
foreach ($target in $targets) { $files[$target] = $source }
foreach ($name in 'common.ps1','uninstall.ps1','status.ps1','toggle.ps1') {
    $files["$stateDir\$name"] = Join-Path $PackageDir $name
}
$pathFile = "$stateDir\steamvr-path.txt"
$config = "$stateDir\config.ini"
$files[$pathFile] = $null
if (!(Test-Path -LiteralPath $config)) { $files[$config] = $null }
$newState = !(Test-Path -LiteralPath $stateDir)
$completed = @()
$success = $false
try {
    [void][IO.Directory]::CreateDirectory($stateDir)
    foreach ($dest in $files.Keys) {
        $temp = "$dest.$id.new"
        if ($dest -eq $pathFile) { [IO.File]::WriteAllText($temp, $steamVR, [Text.Encoding]::UTF8) }
        elseif ($dest -eq $config) { [IO.File]::WriteAllText($temp, 'enabled=1', [Text.Encoding]::ASCII) }
        else {
            [IO.File]::Copy($files[$dest], $temp)
            if ((Get-FileHash -LiteralPath $temp).Hash -ne (Get-FileHash -LiteralPath $files[$dest]).Hash) {
                throw "Failed to verify staged file for $dest"
            }
        }
    }
    Assert-SteamVRClosed
    foreach ($dest in $files.Keys) {
        if ([IO.File]::Exists($dest)) {
            if ($targets -contains $dest -and !(Test-OwnedProxyDll $dest)) {
                throw "Refusing to overwrite unrelated DLL at $dest"
            }
            [IO.File]::Replace("$dest.$id.new", $dest, "$dest.$id.bak")
        } else {
            [IO.File]::Move("$dest.$id.new", $dest)
        }
        $completed = @($dest) + $completed
    }
    $hash = (Get-FileHash -LiteralPath $source).Hash
    foreach ($target in $targets) {
        if ((Get-FileHash -LiteralPath $target).Hash -ne $hash) { throw "Installation failed verification: $target" }
    }
    $success = $true
} finally {
    if (!$success) {
        foreach ($dest in $completed) {
            try {
                if ([IO.File]::Exists("$dest.$id.bak")) {
                    [IO.File]::Replace("$dest.$id.bak", $dest, "$dest.$id.new")
                } else { [IO.File]::Delete($dest) }
            } catch { Write-Warning "Rollback failed for $dest. Check $dest.$id.bak. $_" }
        }
    }
    foreach ($dest in $files.Keys) {
        try {
            [IO.File]::Delete("$dest.$id.new")
            if ($success) { [IO.File]::Delete("$dest.$id.bak") }
        } catch { Write-Warning "Unable to clean temporary files for $dest. $_" }
    }
    if (!$success -and $newState -and (Test-Path -LiteralPath $stateDir) -and !(Get-ChildItem -LiteralPath $stateDir -Force)) {
        [IO.Directory]::Delete($stateDir)
    }
}
Write-Host "[frame-passtrue] Both SteamVR DLLs verified. Maintenance scripts: $stateDir"
if (Select-String -LiteralPath $config -Pattern '^enabled=0' -Quiet) {
    Write-Warning "Preserved your disabled setting. Run toggle.ps1 on in $stateDir and restart SteamVR to enable."
}
