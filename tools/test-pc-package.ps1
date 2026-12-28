# Keep the host SteamVR installation and user configuration out of the smoke test.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$tmp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$oldLocal = $env:LOCALAPPDATA
$steam = Join-Path $tmp 'Fake SteamVR'
$kit = Join-Path $tmp 'Extracted kit'
$bin = Join-Path $steam 'bin\win64'
$driver = Join-Path $steam 'drivers\vrlink\bin\win64'
function Get-Process { } # Simulate a closed SteamVR for this script scope only.
try {
    $env:LOCALAPPDATA = Join-Path $tmp 'local'
    New-Item -ItemType Directory -Path $bin, $driver, $env:LOCALAPPDATA -Force | Out-Null
    New-Item -ItemType File -Path "$bin\vrcompositor.exe" | Out-Null
    Expand-Archive -LiteralPath "$root\release\frame-passtrue-windows.zip" -DestinationPath $kit
    Set-Content "$driver\d3d11.dll" 'unrelated'
    try { & "$kit\install.ps1" -SteamVRPath $steam }
    catch { if ($_ -notmatch 'Refusing to overwrite') { throw } }
    if ((Test-Path "$bin\d3d11.dll") -or (Get-Content "$driver\d3d11.dll") -ne 'unrelated') {
        throw 'Overwrote an unrelated DLL or performed a partial install'
    }
    Remove-Item "$driver\d3d11.dll"
    & "$kit\install.ps1" -SteamVRPath $steam
    & "$kit\install.ps1" -SteamVRPath $steam
    foreach ($path in $bin, $driver) {
        if ((Get-FileHash "$path\d3d11.dll").Hash -ne (Get-FileHash "$kit\dist\d3d11.dll").Hash) {
            throw "Wrong DLL at $path"
        }
    }
    & "$kit\toggle.ps1" off
    & "$kit\status.ps1" -SteamVRPath $steam
    if ((Get-Content "$env:LOCALAPPDATA\frame-passtrue\config.ini") -ne 'enabled=0') { throw 'Toggle failed' }
    & "$kit\uninstall.ps1" -SteamVRPath $steam
    foreach ($path in "$bin\d3d11.dll", "$driver\d3d11.dll", "$env:LOCALAPPDATA\frame-passtrue") {
        if (Test-Path $path) { throw "Uninstall left $path" }
    }
    Write-Output 'Windows package checks passed'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
