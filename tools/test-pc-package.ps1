# Keep the host SteamVR installation and user configuration out of the smoke test.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$tmp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$oldLocal = $env:LOCALAPPDATA
$library = Join-Path $tmp 'Fake Steam'
$steam = Join-Path $library 'steamapps\common\SteamVR'
$kit = Join-Path $tmp 'Extracted kit'
$bin = Join-Path $steam 'bin\win64'
$driver = Join-Path $steam 'drivers\vrlink\bin\win64'
function Get-Process { } # Simulate a closed SteamVR for this script scope only.
function Get-ItemProperty {
    param($Path)
    if ($Path -eq 'HKCU:\Software\Valve\Steam') { return @{ SteamPath = $library } }
    Microsoft.PowerShell.Management\Get-ItemProperty -Path $Path
}
function Invoke-WebRequest {
    param($Uri, $OutFile, [switch]$UseBasicParsing)
    if ($Uri -notlike 'https://raw.githubusercontent.com/kekkodance/frame-passtrue/builds/*') {
        throw "Unexpected URL: $Uri"
    }
    $name = ([uri]$Uri).Segments[-1]
    Copy-Item -LiteralPath (Join-Path $fixture $name) -Destination $OutFile
}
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
    $state = Join-Path $env:LOCALAPPDATA 'frame-passtrue'
    & "$state\uninstall.ps1"

    # Test the same pipeline as the README against a disposable build.
    $fixture = Join-Path $tmp 'fixture'
    New-Item -ItemType Directory -Path $fixture | Out-Null
    $asset = 'frame-passtrue-windows.zip'
    Copy-Item -LiteralPath "$root\release\$asset" -Destination $fixture
    $hash = (Get-FileHash "$fixture\$asset").Hash.ToLowerInvariant()
    $manifest = "$fixture\SHA256SUMS.txt"
    [IO.File]::WriteAllText($manifest, "# frame-passtrue test`n$hash  $asset`n")
    $bootstrap = Get-Content -LiteralPath "$root\install.ps1" -Raw
    [IO.File]::AppendAllText("$fixture\$asset", 'tampered')
    try { $bootstrap | Invoke-Expression; throw 'Corrupt Windows ZIP accepted' }
    catch { if ($_ -notmatch 'Windows download failed verification') { throw } }
    Copy-Item -LiteralPath "$root\release\$asset" -Destination $fixture -Force
    [IO.File]::AppendAllText($manifest, "$hash  $asset`n")
    try { $bootstrap | Invoke-Expression; throw 'Duplicate checksum accepted' }
    catch { if ($_ -notmatch 'Missing or ambiguous Windows checksum') { throw } }
    [IO.File]::WriteAllText($manifest, "# frame-passtrue test`n$hash  $asset`n")
    if (Test-Path "$bin\d3d11.dll") { throw 'Failed verification changed the installation' }
    $bootstrap | Invoke-Expression
    $bootstrap | Invoke-Expression
    foreach ($path in $bin, $driver) {
        if ((Get-FileHash "$path\d3d11.dll").Hash -ne (Get-FileHash "$kit\dist\d3d11.dll").Hash) {
            throw "Wrong DLL at $path"
        }
    }
    & "$state\toggle.ps1" off
    & "$state\status.ps1"
    if ((Get-Content "$env:LOCALAPPDATA\frame-passtrue\config.ini") -ne 'enabled=0') { throw 'Toggle failed' }
    & "$state\uninstall.ps1"
    foreach ($path in "$bin\d3d11.dll", "$driver\d3d11.dll", "$env:LOCALAPPDATA\frame-passtrue") {
        if (Test-Path $path) { throw "Uninstall left $path" }
    }
    Write-Output 'Windows package checks passed'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
