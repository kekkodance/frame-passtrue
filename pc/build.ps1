# Build and unit-test frame-passtrue Windows PC D3D11 shader proxy (d3d11.dll)
# Requires Visual Studio 2022 (MSVC x64) + Windows 10/11 SDK.
param([switch]$BuildOnly, [switch]$CI,
      [string]$SteamVRPath = "${env:ProgramFiles(x86)}\Steam\steamapps\common\SteamVR")
$ErrorActionPreference = "Stop"
$testArgs = if ($CI) { "--warp" } else { $SteamVRPath }

$PcDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$commit = 'local'
if (Get-Command git -ErrorAction SilentlyContinue) {
    $revision = git -C $PcDir rev-parse --verify --quiet --short=12 HEAD 2>$null
    if ($LASTEXITCODE -eq 0 -and $revision -match '^[0-9a-f]{12,40}$') { $commit = $revision }
}
$SrcDir = Join-Path $PcDir "src"
$TestDir = Join-Path $PcDir "tests"
$DistDir = Join-Path $PcDir "dist"
$ObjDir = Join-Path $PcDir "obj"

$VsWhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
$VsPath = $null
if (Test-Path $VsWhere) {
    $VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (-not $VsPath) {
    $VsPath = "C:\Program Files\Microsoft Visual Studio\2022\Community"
}
$VcVars = Join-Path $VsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $VcVars)) {
    throw "Could not locate vcvars64.bat at $VcVars"
}

New-Item -ItemType Directory -Force -Path $DistDir, $ObjDir | Out-Null

# Run MSVC build inside vcvars64 environment
$Cmd = @"
call "$VcVars" >nul
if errorlevel 1 exit /b 1

echo [build] Assembling d3d11_thunks.asm...
ml64 /nologo /c /Fo"$ObjDir\d3d11_thunks.obj" "$SrcDir\d3d11_thunks.asm"
if errorlevel 1 exit /b 1

echo [build] Compiling version.rc...
rc /nologo /i "$SrcDir" /fo"$ObjDir\version.res" "$SrcDir\version.rc"
if errorlevel 1 exit /b 1

echo [build] Compiling d3d11.dll (frame-passtrue proxy)...
cl /nologo /O2 /W4 /WX /external:anglebrackets /external:W0 /MT /DNDEBUG /DPASSTRUE_COMMIT=$commit /D_CRT_SECURE_NO_WARNINGS /LD ^
    /I"$SrcDir" ^
    /Fo"$ObjDir\\" ^
    "$SrcDir\d3d11_proxy.c" "$SrcDir\dxbc_verify.c" "$SrcDir\shader_patch.c" ^
    "$ObjDir\d3d11_thunks.obj" "$ObjDir\version.res" ^
    /Fe"$DistDir\d3d11.dll" ^
    /link /DEF:"$SrcDir\d3d11.def" /OPT:REF /OPT:ICF /IMPLIB:"$ObjDir\d3d11.lib" kernel32.lib
if errorlevel 1 exit /b 1

if "$BuildOnly"=="True" exit /b 0
echo [test] Compiling and running test_dxbc_patch...
cl /nologo /O2 /W4 /WX /external:anglebrackets /external:W0 /MT /D_CRT_SECURE_NO_WARNINGS ^
    /I"$SrcDir" ^
    /Fo"$ObjDir\\" ^
    "$TestDir\test_dxbc_patch.c" "$SrcDir\dxbc_verify.c" "$SrcDir\shader_patch.c" ^
    /Fe"$ObjDir\test_dxbc_patch.exe" ^
    /link kernel32.lib
if errorlevel 1 exit /b 1

"$ObjDir\test_dxbc_patch.exe" "$testArgs"
if errorlevel 1 exit /b 1
cl /nologo /O2 /W4 /WX /external:anglebrackets /external:W0 /EHsc /std:c++17 /MT ^
    /Fo"$ObjDir\\" "$TestDir\test_render.cpp" "$ObjDir\dxbc_verify.obj" "$ObjDir\shader_patch.obj" ^
    /Fe"$ObjDir\test_render.exe" /link d3d11.lib d3dcompiler.lib
if errorlevel 1 exit /b 1
"$ObjDir\test_render.exe" "$testArgs"
if errorlevel 1 exit /b 1
"@

$BuildBat = Join-Path $ObjDir "run_build.cmd"
Set-Content -Path $BuildBat -Value $Cmd -Encoding ASCII
& cmd.exe /c "`"$BuildBat`""
if ($LASTEXITCODE -ne 0) {
    throw "PC build/test failed with exit code $LASTEXITCODE"
}
if (!$BuildOnly -and !$CI) {
    & "$TestDir\test_proxy.ps1" -SteamVRPath $SteamVRPath
}

Write-Output "=== Verifying Windows DLL File Properties (VS_VERSION_INFO) ==="
$vi = (Get-Item (Join-Path $DistDir "d3d11.dll")).VersionInfo
Write-Output ("  ProductName      : " + $vi.ProductName)
Write-Output ("  FileDescription  : " + $vi.FileDescription)
Write-Output ("  CompanyName      : " + $vi.CompanyName)
Write-Output ("  OriginalFilename : " + $vi.OriginalFilename)
Write-Output ("  FileVersion      : " + $vi.FileVersion)
Write-Output ("  Comments         : " + $vi.Comments)
Write-Output ("  Size             : " + (Get-Item (Join-Path $DistDir "d3d11.dll")).Length + " bytes")
