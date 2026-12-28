# Keep the host SteamVR installation and user configuration out of the smoke test.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$tmp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$sandbox = $tmp
$oldLocal = $env:LOCALAPPDATA
$library = Join-Path $tmp 'Fake Steam'
$steam = Join-Path $library 'steamapps\common\SteamVR'
$kit = Join-Path $tmp 'Extracted kit'
$bin = Join-Path $steam 'bin\win64'
$driver = Join-Path $steam 'drivers\vrlink\bin\win64'
function Get-Process { } # Simulate a closed SteamVR for this script scope only.
function Test-Path {
    param([Alias('LiteralPath')]$Path, $PathType = 'Any')
    if ($Path -like '*\SteamVR\bin\win64\vrcompositor.exe' -and !$Path.StartsWith($sandbox)) {
        return $false
    }
    Microsoft.PowerShell.Management\Test-Path -LiteralPath $Path -PathType $PathType
}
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
    $state = Join-Path $env:LOCALAPPDATA 'frame-passtrue'
    # Allow verification but deny replacement of the second DLL.
    Copy-Item "$kit\dist\d3d11.dll" "$driver\d3d11.dll"
    $locked = [IO.File]::OpenRead("$driver\d3d11.dll")
    try {
        $failed = $false
        try { & "$kit\install.ps1" -SteamVRPath $steam }
        catch { $failed = $true }
        if (!$failed -or (Test-Path "$bin\d3d11.dll") -or (Test-Path $state)) { throw 'Partial install after locked DLL' }
    } finally { $locked.Dispose() }
    & "$kit\install.ps1" -SteamVRPath $steam
    [IO.File]::AppendAllText("$bin\d3d11.dll", 'previous version')
    $hashBefore = (Get-FileHash "$bin\d3d11.dll").Hash
    $locked = [IO.File]::OpenRead("$driver\d3d11.dll")
    try {
        $failed = $false
        try { & "$kit\install.ps1" -SteamVRPath $steam }
        catch { $failed = $true }
        if (!$failed -or (Get-FileHash "$bin\d3d11.dll").Hash -ne $hashBefore) { throw 'Update rollback failed' }
    } finally { $locked.Dispose() }
    if (Get-ChildItem $tmp -Recurse -Include '*.new','*.bak') { throw 'Transaction debris' }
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
    $bootstrap | Invoke-Expression
    & "$state\status.ps1"
    if ((Get-Content "$env:LOCALAPPDATA\frame-passtrue\config.ini") -ne 'enabled=0') { throw 'Toggle failed' }
    $newLibrary = Join-Path $tmp 'Moved Library'
    $newSteam = Join-Path $newLibrary 'steamapps\common\SteamVR'
    New-Item -ItemType Directory -Path (Split-Path $newSteam) -Force | Out-Null
    Move-Item -LiteralPath $steam -Destination $newSteam
    Set-Content "$library\steamapps\libraryfolders.vdf" ('"path" "' + $newLibrary.Replace('\','\\') + '"')
    Set-Content "$state\keep.txt" 'not managed'
    & "$state\uninstall.ps1"
    if ((Get-Content "$state\keep.txt") -ne 'not managed') { throw 'Removed unrelated data' }
    foreach ($path in "$newSteam\bin\win64\d3d11.dll", "$newSteam\drivers\vrlink\bin\win64\d3d11.dll", "$state\uninstall.ps1") {
        if (Test-Path $path) { throw "Uninstall left $path" }
    }
    Write-Output 'Windows package checks passed'
} finally {
    $env:LOCALAPPDATA = $oldLocal
    Remove-Item -LiteralPath $tmp -Recurse -Force
}
