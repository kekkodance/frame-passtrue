# Shared by the packaged installer and the installed maintenance scripts.
function Test-OwnedProxyDll([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    $info = (Get-Item -LiteralPath $Path).VersionInfo
    if ($info.ProductName -ne 'frame-passtrue') { return $false }
    return [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path)).Contains('frame-passtrue-d3d11-proxy:')
}

function Get-ProxyPaths([string]$Root) {
    Join-Path $Root 'bin\win64\d3d11.dll'
    Join-Path $Root 'drivers\vrlink\bin\win64\d3d11.dll'
}

function Find-SteamVR([string]$Explicit, [switch]$Installed) {
    $savedFile = Join-Path $env:LOCALAPPDATA 'frame-passtrue\steamvr-path.txt'
    $saved = if (Test-Path -LiteralPath $savedFile) {
        ([string](Get-Content -LiteralPath $savedFile -Raw -Encoding UTF8)).Trim()
    }
    if ($Explicit) {
        $candidates = @($Explicit)
    } else {
        $candidates = @()
        if ($saved) { $candidates += $saved }
        $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
        if ($steam) {
            $steam = $steam.Replace('/', '\')
            $candidates += Join-Path $steam 'steamapps\common\SteamVR'
            $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
            if (Test-Path -LiteralPath $vdf) {
                $content = Get-Content -LiteralPath $vdf -Raw -Encoding UTF8
                foreach ($match in [regex]::Matches([string]$content, '"path"\s+"([^"]+)"')) {
                    $library = $match.Groups[1].Value.Replace('\\', '\')
                    $candidates += Join-Path $library 'steamapps\common\SteamVR' -ErrorAction SilentlyContinue
                }
            }
        }
        $candidates += @(
            'C:\Program Files (x86)\Steam\steamapps\common\SteamVR',
            'C:\Program Files\Steam\steamapps\common\SteamVR'
        )
    }
    $valid = @()
    foreach ($candidate in ($candidates | Select-Object -Unique)) {
        if (!$candidate -or !(Test-Path -LiteralPath "$candidate\bin\win64\vrcompositor.exe" -PathType Leaf)) { continue }
        $path = (Resolve-Path -LiteralPath $candidate).ProviderPath
        if ($Explicit) { return $path }
        foreach ($dll in (Get-ProxyPaths $path)) {
            if (Test-OwnedProxyDll $dll) { return $path }
        }
        $valid += $path
    }
    if ($valid.Count -and (!$Installed -or !$saved -or $valid -contains $saved)) { return $valid[0] }
    throw "SteamVR installation not found. Pass -SteamVRPath '<current SteamVR folder>'."
}

function Assert-SteamVRClosed([switch]$ForceStopSteamVR) {
    $names = 'vrcompositor','vrserver','vrmonitor'
    $running = Get-Process -Name $names -ErrorAction SilentlyContinue
    if ($running -and $ForceStopSteamVR) {
        $running | Stop-Process -Force
        $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
        $running = Get-Process -Name $names -ErrorAction SilentlyContinue
    }
    if ($running) { throw 'Close SteamVR before changing frame-passtrue.' }
}
